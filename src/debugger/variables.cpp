// Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/variables.h"
#include "config/config.h"
#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/formatspecifier.h"
#include "debugger/evaluation/evalhelpers/textwitheval.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/stackmachine/stackmachine.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/valueprint.h"
#include "metadata/helpers.h"
#include "types/types.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <limits>
#include <mutex>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace DNCDbg::Variables
{

namespace
{

struct VariableReference
{
    std::string evaluateName;

    ToRelease<ICorDebugValue> trValue;
    FrameId frameId;
    uint32_t skipToChildIndex{0};
    FormatSpecifier specifier{FormatSpecifier::None};
    ValueKind valueKind;

    VariableReference(std::string evaluateName_, FrameId frameId_, ICorDebugValue *pValue, ValueKind valueKind_,
                      FormatSpecifier specifier_, uint32_t skipToChildIndex_)
        : evaluateName(std::move(evaluateName_)),
          trValue(pValue),
          frameId(frameId_),
          skipToChildIndex(skipToChildIndex_),
          specifier(specifier_),
          valueKind(valueKind_)
    {
    }

    explicit VariableReference(FrameId frameId_)
        : frameId(frameId_),
          valueKind(ValueKind::Scope)
    {
    }

    [[nodiscard]] bool IsScope() const
    {
        return valueKind == ValueKind::Scope;
    }

    VariableReference(const VariableReference &other)
        : evaluateName(other.evaluateName),
          trValue(other.trValue.GetPtr()),
          frameId(other.frameId),
          skipToChildIndex(other.skipToChildIndex),
          specifier(other.specifier),
          valueKind(other.valueKind)
    {
        if (trValue != nullptr)
        {
            trValue->AddRef();
        }
    }

    VariableReference(VariableReference &&) noexcept = default;
    VariableReference &operator=(VariableReference &&) = delete;
    VariableReference &operator=(const VariableReference &) = delete;
    ~VariableReference() = default;
};

// State shared by all Variables functions. The references are addressed by variablesReference and survive
// across break sessions, so they must be guarded by the mutex and cleared on every continue (see Cleanup()).
struct State
{
    // The mutex is recursive, since GetVariables() holds it while GetChildren() adds new references
    // through AddVariableReference(), which locks it again.
    std::recursive_mutex referencesMutex;
    // References are numbered sequentially starting from 1, so a vector is used instead of a map;
    // the element index is variablesReference minus one.
    std::vector<VariableReference> references;
};

State &GetState()
{
    static State state;
    return state;
}

[[nodiscard]] const VariableReference *FindReference(const std::vector<VariableReference> &references,
                                                     uint32_t variablesReference)
{
    if (variablesReference == 0 || variablesReference > references.size())
    {
        return nullptr;
    }

    return references.data() + (variablesReference - 1);
}

struct VariableMember
{
    std::string name;
    std::string realDisplayTypeName;
    std::string customDisplayTextWithEval;
    ToRelease<ICorDebugValue> trValue;
    ToRelease<ICorDebugType> trOwnerType;
    uint32_t skipToChildIndex;
    bool extendEntry;

    VariableMember(std::string name_, std::string realDisplayTypeName_, std::string customDisplayTextWithEval_,
                   ICorDebugValue *pValue, ICorDebugType *pOwnerType, uint32_t skipToChildIndex_ = 0,
                   bool extendEntry_ = false)
        : name(std::move(name_)),
          realDisplayTypeName(std::move(realDisplayTypeName_)),
          customDisplayTextWithEval(std::move(customDisplayTextWithEval_)),
          trValue(pValue),
          trOwnerType(pOwnerType),
          skipToChildIndex(skipToChildIndex_),
          extendEntry(extendEntry_)
    {
    }

    VariableMember(VariableMember &&) noexcept = default;
    VariableMember(const VariableMember &) = delete;
    VariableMember &operator=(VariableMember &&) = delete;
    VariableMember &operator=(const VariableMember &) = delete;
    ~VariableMember() = default;
};

HRESULT FillValueAndType(ICorDebugThread *pThread, FormatSpecifier specifier, const VariableMember &member,
                         Variable &var)
{
    if (member.trValue == nullptr)
    {
        // A "SUCCEEDED" result: the variable was found, but there was an error obtaining the value itself.
        // For example, with the `evalNoFuncEval` eval flag and a property.
        var.value = "<error>";
        return S_FALSE;
    }

    // Note, the walk could provide a more accurate type name than the type of the obtained value
    // (for example, for literal fields), so the value type name is resolved only if the walk did not provide one.
    if (member.realDisplayTypeName.empty())
    {
        MetadataHelpers::GetFQDisplayTypeName(member.trValue, var.type);
    }

    // Note, in case of `DebuggerDisplayAttribute` on field or property, build display text from attribute
    // and ignore `specifier`, since attribute text takes precedence over format specifiers (same as for type-level
    // attribute).
    if (!member.customDisplayTextWithEval.empty())
    {
        std::vector<std::pair<std::string, bool>> textWithEvalParts;
        EvalTextHelpers::CreateTextWithEvalParts(member.customDisplayTextWithEval, textWithEvalParts);
        EvalTextHelpers::BuildTextWithEval(pThread, member.trValue, textWithEvalParts, var.value);
        return S_OK;
    }

    if (FAILED(PrintValue(pThread, member.trValue, specifier, var.value)))
    {
        var.value = "<error>";
    }
    return S_OK;
}

HRESULT FetchFieldsAndProperties(ICorDebugThread *pThread, const VariableReference &ref,
                                 std::vector<VariableMember> &members, bool &hasStaticMembers)
{
    hasStaticMembers = false;
    HRESULT hr = S_OK;

    uint32_t count = 0;
    bool hasMore = false;

    // Members per page before a "[More]" entry is added; a zero limit would produce an endless number of "[More]"
    // entries.
    const uint32_t maxCount = std::max<uint32_t>(Config::GetMembersPerPageLimit(), 1);

    // The "Static members" entry is reported for the first page only (see GetChildren()), and the static members can
    // be reported after the instance members, so the walk continues past the page until a static member is found.
    // Note, an array reports its elements only, without the members of the type, so the walk of an array stops at the
    // page instead of visiting every element.
    bool detectStaticMembers = ref.valueKind == ValueKind::Variable && ref.skipToChildIndex == 0;
    if (detectStaticMembers)
    {
        CorElementType elemType = ELEMENT_TYPE_MAX;
        if (SUCCEEDED(ref.trValue->GetType(&elemType)) &&
            (elemType == ELEMENT_TYPE_ARRAY || elemType == ELEMENT_TYPE_SZARRAY))
        {
            detectStaticMembers = false;
        }
    }

    IfFailRet(Walkers::WalkMembers(ref.trValue, pThread, ref.frameId.GetLevel(), false, ref.specifier,
                                   [&](ICorDebugType *pType, bool isStatic, const std::string &name,
                                       const Walkers::GetValueCallback &getValue, Walkers::SetterData *,
                                       std::string *pCustomDisplayTextWithEval) -> HRESULT
    {
        if (isStatic)
        {
            hasStaticMembers = true;
        }

        const bool addMember = ref.valueKind == ValueKind::Static ? isStatic : !isStatic;
        if (!addMember)
        {
            return S_OK; // Return success to continue walking.
        }

        count++;

        if (count <= ref.skipToChildIndex)
        {
            return S_OK; // Return success to continue walking.
        }

        if (count - ref.skipToChildIndex > maxCount)
        {
            hasMore = true;
            if (!detectStaticMembers || hasStaticMembers)
            {
                return S_CAN_EXIT; // Fast exit from the loop.
            }
            return S_OK; // Return success to continue walking.
        }

        // Note, an error here is not fatal, but if the protocol side needs to
        // cancel command execution, stop the walk and return the error to the caller.
        ToRelease<ICorDebugValue> trResultValue;
        std::string realDisplayTypeName;
        if (getValue(&trResultValue, &realDisplayTypeName) == COR_E_OPERATIONCANCELED)
        {
            return COR_E_OPERATIONCANCELED;
        }

        if (pType != nullptr)
        {
            pType->AddRef();
        }

        members.emplace_back(name, std::move(realDisplayTypeName),
                             pCustomDisplayTextWithEval != nullptr ? *pCustomDisplayTextWithEval : std::string{},
                             trResultValue.Detach(), pType);
        return S_OK; // Return success to continue walking.
    }));

    if (hasMore)
    {
        ref.trValue->AddRef();
        members.emplace_back("[More]", std::string{}, std::string{}, ref.trValue, nullptr,
                             ref.skipToChildIndex + maxCount, true);
    }

    return S_OK;
}

void FixupInheritedNames(std::vector<VariableMember> &members)
{
    // Note, the views stay valid, since only duplicate names are modified and they are never stored in the set.
    std::unordered_set<std::string_view> usedNames;
    usedNames.reserve(members.size());

    for (auto &member : members)
    {
        if (usedNames.insert(member.name).second || member.trOwnerType == nullptr)
        {
            continue;
        }

        std::string ownerDisplayTypeName;
        if (SUCCEEDED(MetadataHelpers::GetFQDisplayTypeName(member.trOwnerType, ownerDisplayTypeName)) &&
            !ownerDisplayTypeName.empty())
        {
            member.name += " (";
            member.name += ownerDisplayTypeName;
            member.name += ')';
        }
    }
}

HRESULT CreatePinnedHandle(ICorDebugValue *pValue, ICorDebugHandleValue **ppHandleValue)
{
    if (!Config::GetSupportsMemoryReferences())
    {
        return E_NOTIMPL;
    }

    HRESULT hr = S_OK;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    IfFailRet(pValue->GetType(&elemType));

    // Note, reference objects (class, array, szarray, byref) may be moved or invalidated by the GC/runtime during
    // evaluations (which happen during break), so pin heap values via a GC handle that survives across
    // continue-break cycles (same behavior as MS vsdbg).
    // EvalValueHelpers::DereferenceAndUnboxValue produces the inner heap object in trValue, so ICorDebugHeapValue2 must
    // be queried on it (not on pValue, which may be a byref/ELEMENT_TYPE_BYREF and does not support
    // IID_ICorDebugHeapValue2).
    if (elemType == ELEMENT_TYPE_CLASS ||
        elemType == ELEMENT_TYPE_ARRAY ||
        elemType == ELEMENT_TYPE_SZARRAY ||
        elemType == ELEMENT_TYPE_BYREF)
    {
        BOOL isNull = FALSE;
        ToRelease<ICorDebugValue> trValue;
        IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(pValue, &trValue, &isNull));
        ToRelease<ICorDebugHeapValue2> trHeapValue2;
        if (isNull == FALSE && trValue != nullptr)
        {
            IfFailRet(trValue->QueryInterface(IID_ICorDebugHeapValue2, reinterpret_cast<void **>(&trHeapValue2)));
            IfFailRet(trHeapValue2->CreateHandle(CorDebugHandleType::HANDLE_PINNED, ppHandleValue));
            return S_OK;
        }
    }

    return E_FAIL;
}

HRESULT GetMemoryReference(ICorDebugValue *pInputValue, std::string &memoryReference)
{
    // Note, in case of error during evaluation, pInputValue could be nullptr. Memory references are
    // also skipped when the client does not support them, returning success without a reference.
    if (pInputValue == nullptr || !Config::GetSupportsMemoryReferences())
    {
        return S_OK;
    }

    HRESULT hr = S_OK;

    ToRelease<ICorDebugReferenceValue> trReferenceValue;
    CORDB_ADDRESS addr = 0;
    if (FAILED(pInputValue->QueryInterface(IID_ICorDebugReferenceValue, reinterpret_cast<void **>(&trReferenceValue))))
    {
        IfFailRet(pInputValue->GetAddress(&addr));
    }
    else
    {
        IfFailRet(trReferenceValue->GetValue(&addr));
    }

    memoryReference = MetadataHelpers::AddrToString(addr);

    return S_OK;
}

HRESULT SetValue(ICorDebugThread *pThread, FrameLevel frameLevel, ToRelease<ICorDebugValue> &trPrevValue,
                 const Walkers::GetValueCallback *pGetValue, const Walkers::SetterData *pSetterData,
                 const std::string &value, std::string &output)
{
    // Note, the walk and the evaluation report no value when the value of the variable or of the member cannot be
    // obtained, so there is nothing to assign.
    if (pThread == nullptr || trPrevValue == nullptr)
    {
        return E_FAIL;
    }

    HRESULT hr = S_OK;

    CorElementType valueElemType = ELEMENT_TYPE_MAX;
    std::string metadataTypeName;
    if (SUCCEEDED(trPrevValue->GetType(&valueElemType)) && valueElemType == ELEMENT_TYPE_VALUETYPE)
    {
        MetadataHelpers::GetFQMDTypeNameByICorValue(trPrevValue, metadataTypeName);
    }
    if (metadataTypeName == "System.Nullable`1") // System.Nullable<T>
    {
        ToRelease<ICorDebugValue> trValueValue;
        ToRelease<ICorDebugValue> trHasValueValue;
        IfFailRet(EvalValueHelpers::GetNullableValue(trPrevValue, &trValueValue, &trHasValueValue));

        if (value == "null")
        {
            // Note, System.Nullable<T> can only wrap value types, so the value field cannot be assigned
            // null; zero its storage to reset it to default(T).
            ToRelease<ICorDebugValue> trEditableValue;
            IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(trValueValue, &trEditableValue, nullptr));
            ToRelease<ICorDebugGenericValue> trGenericValue;
            IfFailRet(
                trEditableValue->QueryInterface(IID_ICorDebugGenericValue, reinterpret_cast<void **>(&trGenericValue)));
            uint32_t cbSize = 0;
            IfFailRet(trEditableValue->GetSize(&cbSize));

            constexpr uint32_t stackBufferSize = 32;
            std::array<uint8_t, stackBufferSize> stackBuffer{};
            std::vector<uint8_t> heapBuffer;
            uint8_t *pBuffer = stackBuffer.data();
            if (cbSize > stackBuffer.size())
            {
                heapBuffer.resize(cbSize, 0);
                pBuffer = heapBuffer.data();
            }
            IfFailRet(trGenericValue->SetValue(pBuffer));

            IfFailRet(EvalStackMachine::SetValueByExpression(pThread, frameLevel, trHasValueValue, "false", output));
        }
        else
        {
            IfFailRet(EvalStackMachine::SetValueByExpression(pThread, frameLevel, trValueValue, value, output));
            IfFailRet(EvalStackMachine::SetValueByExpression(pThread, frameLevel, trHasValueValue, "true", output));
        }
        if (pGetValue != nullptr)
        {
            trPrevValue.Free();
            IfFailRet((*pGetValue)(&trPrevValue, nullptr));
        }
        return S_OK;
    }

    // If this is not a property, just change the value itself.
    if (pSetterData == nullptr)
    {
        if (value == "null")
        {
            // For reference types, set the reference to null directly instead of evaluating an expression.
            ToRelease<ICorDebugReferenceValue> trReferenceValue;
            if (SUCCEEDED(trPrevValue->QueryInterface(IID_ICorDebugReferenceValue,
                                                      reinterpret_cast<void **>(&trReferenceValue))))
            {
                constexpr CORDB_ADDRESS addr = 0;
                return trReferenceValue->SetValue(addr);
            }
        }

        return EvalStackMachine::SetValueByExpression(pThread, frameLevel, trPrevValue, value, output);
    }

    trPrevValue->AddRef();
    ToRelease<ICorDebugValue> trValue(trPrevValue.GetPtr());
    CorElementType elemType = ELEMENT_TYPE_MAX;
    IfFailRet(trValue->GetType(&elemType));

    ToRelease<ICorDebugReferenceValue> trReferenceValue;
    if (value == "null" &&
        SUCCEEDED(trValue->QueryInterface(IID_ICorDebugReferenceValue, reinterpret_cast<void **>(&trReferenceValue))))
    {
        // For reference types, set the reference to null directly instead of evaluating an expression.
        constexpr CORDB_ADDRESS addr = 0;
        IfFailRet(trReferenceValue->SetValue(addr));
    }
    else if (elemType == ELEMENT_TYPE_STRING)
    {
        // FIXME: investigate why we can't use ICorDebugReferenceValue::SetValue() for a string in trValue in this case
        trValue.Free();
        IfFailRet(EvalStackMachine::EvaluateExpression(pThread, frameLevel, value, FormatSpecifier::None, nullptr,
                                                       &trValue, nullptr, output));
        if (trValue == nullptr)
        {
            return E_FAIL;
        }

        IfFailRet(trValue->GetType(&elemType));
        if (elemType != ELEMENT_TYPE_STRING)
        {
            return E_INVALIDARG;
        }
    }
    else // Allow the stack machine to decide what types are supported.
    {
        IfFailRet(EvalStackMachine::SetValueByExpression(pThread, frameLevel, trValue.GetPtr(), value, output));
    }

    // Call setter.
    if (pSetterData->trThisValue == nullptr)
    {
        return EvalExec::CallFunction(pThread, pSetterData->trSetterFunction, pSetterData->trPropertyType.GetPtr(),
                                      nullptr, trValue.GetRef(), 1, FormatSpecifier::None, nullptr);
    }
    else
    {
        std::array<ICorDebugValue *, 2> argsValue{pSetterData->trThisValue, trValue};
        return EvalExec::CallFunction(pThread, pSetterData->trSetterFunction, pSetterData->trPropertyType.GetPtr(),
                                      nullptr, argsValue.data(), 2, FormatSpecifier::None, nullptr);
    }
}

HRESULT SetStackVariable(const VariableReference &ref, ICorDebugThread *pThread, const std::string &name,
                         const std::string &value, std::string &output)
{
    HRESULT hr = S_OK;
    bool found = false;
    IfFailRet(
        Walkers::WalkStackVars(pThread, ref.frameId.GetLevel(),
                               [&](const std::string &varName, const Walkers::GetValueCallback &getValue) -> HRESULT
    {
        if (varName != name)
        {
            return S_OK; // Return success to continue walking.
        }

        found = true;
        ToRelease<ICorDebugValue> trValue;
        IfFailRet(getValue(&trValue, nullptr));
        IfFailRet(SetValue(pThread, ref.frameId.GetLevel(), trValue, &getValue, nullptr, value, output));
        IfFailRet(PrintValue(pThread, trValue, FormatSpecifier::None, output));
        return S_CAN_EXIT; // Fast exit from the loop.
    }));

    if (!found)
    {
        output = "Variable name not found.";
        return E_FAIL;
    }
    return S_OK;
}

HRESULT SetChild(const VariableReference &ref, ICorDebugThread *pThread, const std::string &name,
                 const std::string &value, std::string &output)
{
    if (ref.IsScope())
    {
        return E_INVALIDARG;
    }

    if (ref.trValue == nullptr)
    {
        return S_OK;
    }

    HRESULT hr = S_OK;
    bool found = false;
    IfFailRet(Walkers::WalkMembers(ref.trValue, pThread, ref.frameId.GetLevel(), true, ref.specifier,
                                   [&](ICorDebugType *, bool /*isStatic*/, const std::string &varName,
                                       const Walkers::GetValueCallback &getValue, Walkers::SetterData *pSetterData,
                                       std::string *) -> HRESULT
    {
        if (varName != name)
        {
            return S_OK; // Return success to continue walking.
        }

        if (pSetterData != nullptr && !pSetterData->trSetterFunction)
        {
            return E_FAIL;
        }

        found = true;
        ToRelease<ICorDebugValue> trValue;
        IfFailRet(getValue(&trValue, nullptr));
        IfFailRet(SetValue(pThread, ref.frameId.GetLevel(), trValue, &getValue, pSetterData, value, output));
        IfFailRet(PrintValue(pThread, trValue, ref.specifier, output));
        return S_CAN_EXIT; // Fast exit from the loop.
    }));

    if (!found)
    {
        output = "Variable name not found.";
        return E_FAIL;
    }
    return S_OK;
}

// Fast check whether a walk over the members of the value can report any member.
[[nodiscard]] bool CanHaveMembers(ICorDebugValue *pValue, FormatSpecifier specifier)
{
    if (pValue == nullptr)
    {
        return false;
    }

    CorElementType elemType = ELEMENT_TYPE_MAX;
    if (FAILED(pValue->GetType(&elemType)))
    {
        return true; // The type is unknown, so let the walk decide.
    }

    switch (elemType)
    {
        case ELEMENT_TYPE_VOID:
        case ELEMENT_TYPE_BOOLEAN:
        case ELEMENT_TYPE_CHAR:
        case ELEMENT_TYPE_I1:
        case ELEMENT_TYPE_U1:
        case ELEMENT_TYPE_I2:
        case ELEMENT_TYPE_U2:
        case ELEMENT_TYPE_I4:
        case ELEMENT_TYPE_U4:
        case ELEMENT_TYPE_I8:
        case ELEMENT_TYPE_U8:
        case ELEMENT_TYPE_R4:
        case ELEMENT_TYPE_R8:
        case ELEMENT_TYPE_I:
        case ELEMENT_TYPE_U:
        case ELEMENT_TYPE_FNPTR:
            return false;
        case ELEMENT_TYPE_STRING:
            // Note, string members are reported only when container members are walked.
            return (specifier & FormatSpecifier::WalkContainerMembers) != FormatSpecifier::None;
        default:
            return true;
    }
}

HRESULT AddVariableReference(ICorDebugThread *pThread, Variable &variable, FrameId frameId, ICorDebugValue *pValue,
                             ValueKind valueKind, FormatSpecifier specifier, uint32_t skipToChildIndex)
{
    if (!CanHaveMembers(pValue, specifier))
    {
        return S_OK;
    }

    bool hasChildren = false;
    // Note, FrameLevel{0} is used here, since we only need to check whether the value has children.
    Walkers::WalkMembers(pValue, pThread, FrameLevel{0}, false, specifier,
                         [&](ICorDebugType *, bool isStatic, const std::string &, const Walkers::GetValueCallback &,
                             Walkers::SetterData *, std::string *) -> HRESULT
    {
        // Note, for ValueKind::Static (the "Static members" node) only static members are children.
        // For other kinds both static and instance members count, since static members are packed
        // into a separate "Static members" entry (see GetChildren()).
        if (!isStatic && valueKind == ValueKind::Static)
        {
            return S_OK; // Return success to continue walking.
        }

        hasChildren = true;
        return S_CAN_EXIT;
    });
    if (!hasChildren)
    {
        return S_OK;
    }

    State &state = GetState();
    const std::scoped_lock lock(state.referencesMutex);

    auto &references = state.references;
    if (references.size() == std::numeric_limits<uint32_t>::max())
    {
        return E_FAIL;
    }

#ifdef BIT64
    assert(references.size() <= static_cast<size_t>(std::numeric_limits<uint32_t>::max()));
#endif

    variable.variablesReference = static_cast<uint32_t>(references.size()) + 1;

    ToRelease<ICorDebugHandleValue> trHandleValue;
    if (SUCCEEDED(CreatePinnedHandle(pValue, &trHandleValue)))
    {
        // Note, ICorDebugHandleValue derives from ICorDebugValue, so it can be stored in VariableReference.
        references.emplace_back(variable.evaluateName, frameId, trHandleValue.Detach(), valueKind, specifier,
                                skipToChildIndex);
    }
    else
    {
        // Fallback for value types, null references, or if pinning failed - store the raw pValue.
        pValue->AddRef();
        references.emplace_back(variable.evaluateName, frameId, pValue, valueKind, specifier, skipToChildIndex);
    }

    return S_OK;
}

HRESULT GetExceptionVariable(FrameId frameId, ICorDebugThread *pThread, Variable &var)
{
    ToRelease<ICorDebugValue> trExceptionValue;
    if (SUCCEEDED(pThread->GetCurrentException(&trExceptionValue)) && trExceptionValue != nullptr)
    {
        var.name = "$exception";
        var.evaluateName = var.name;

        HRESULT hr = S_OK;
        IfFailRet(PrintValue(pThread, trExceptionValue, FormatSpecifier::None, var.value));
        IfFailRet(MetadataHelpers::GetFQDisplayTypeName(trExceptionValue, var.type));
        IfFailRet(GetMemoryReference(trExceptionValue, var.memoryReference));

        return AddVariableReference(pThread, var, frameId, trExceptionValue, ValueKind::Variable, FormatSpecifier::None,
                                    0);
    }

    return E_FAIL;
}

HRESULT GetStackVariables(FrameId frameId, ICorDebugThread *pThread, std::vector<Variable> &variables)
{
    Variable exceptionVariable;
    if (SUCCEEDED(GetExceptionVariable(frameId, pThread, exceptionVariable)))
    {
        variables.push_back(std::move(exceptionVariable));
    }

    return Walkers::WalkStackVars(pThread, frameId.GetLevel(),
                                  [&](const std::string &name, const Walkers::GetValueCallback &getValue) -> HRESULT
    {
        Variable var;
        var.name = name;
        var.evaluateName = var.name;
        ToRelease<ICorDebugValue> trValue;
        HRESULT hr = S_OK;
        std::string fallbackTypeName;
        // If we fail to parse one variable, don't skip the remaining variables.
        if (FAILED(hr = getValue(&trValue, &fallbackTypeName)) ||
            FAILED(MetadataHelpers::GetFQDisplayTypeName(trValue, var.type)) ||
            FAILED(PrintValue(pThread, trValue, FormatSpecifier::None, var.value)) ||
            FAILED(GetMemoryReference(trValue, var.memoryReference)) ||
            FAILED(AddVariableReference(pThread, var, frameId, trValue, ValueKind::Variable, FormatSpecifier::None, 0)))
        {
            if (hr == CORDBG_E_IL_VAR_NOT_AVAILABLE)
            {
                var.type = fallbackTypeName.empty() ? "unknown" : fallbackTypeName;
                var.value = "Cannot obtain value of the local variable or argument because it is not available at this "
                            "instruction pointer, possibly because it has been optimized away.";

                if (FAILED(AddVariableReference(pThread, var, frameId, trValue, ValueKind::Variable,
                                                FormatSpecifier::None, 0)))
                {
                    return S_OK; // Return success to continue walking.
                }
            }
            else
            {
                return S_OK; // Return success to continue walking.
            }
        }

        if (!fallbackTypeName.empty())
        {
            var.type = std::move(fallbackTypeName);
        }

        variables.push_back(std::move(var));
        return S_OK; // Return success to continue walking.
    });
}

HRESULT GetChildren(const VariableReference &ref, ICorDebugThread *pThread, std::vector<Variable> &variables)
{
    if (ref.IsScope())
    {
        return E_INVALIDARG;
    }

    if (ref.trValue == nullptr)
    {
        return S_OK;
    }

    HRESULT hr = S_OK;
    std::vector<VariableMember> members;
    bool hasStaticMembers = false;

    IfFailRet(FetchFieldsAndProperties(pThread, ref, members, hasStaticMembers));

    FixupInheritedNames(members);

    const bool addStaticMembers = ref.valueKind == ValueKind::Variable && hasStaticMembers && ref.skipToChildIndex == 0;

    variables.reserve(variables.size() + members.size() + (addStaticMembers ? 1 : 0));

    // Note, the caller (GetVariables()) already holds the references mutex, and the number of references
    // is used as the variablesReference, so new references are always added at the end.
    auto &references = GetState().references;

#ifdef BIT64
    assert(references.size() <= static_cast<size_t>(std::numeric_limits<uint32_t>::max()));
#endif

    for (auto &member : members)
    {
        Variable var;
        var.name = std::move(member.name);

        if (member.extendEntry)
        {
            var.evaluateName = ref.evaluateName;
            var.variablesReference = static_cast<uint32_t>(references.size()) + 1;

            ToRelease<ICorDebugHandleValue> trHandleValue;
            if (SUCCEEDED(CreatePinnedHandle(member.trValue, &trHandleValue)))
            {
                // Note, ICorDebugHandleValue derives from ICorDebugValue, so it can be stored in VariableReference.
                references.emplace_back(var.evaluateName, ref.frameId, trHandleValue.Detach(), ref.valueKind,
                                        ref.specifier, member.skipToChildIndex);
            }
            else
            {
                // Fallback for value types, null references, or if pinning failed - store the raw member.trValue.
                references.emplace_back(var.evaluateName, ref.frameId, member.trValue.Detach(), ref.valueKind,
                                        ref.specifier, member.skipToChildIndex);
            }
        }
        else
        {
            const bool isIndex = !var.name.empty() && var.name.at(0) == '[';
            if (var.name.find('(') == std::string::npos) // expression evaluator does not support typecasts
            {
                var.evaluateName.reserve(ref.evaluateName.size() + var.name.size() + 1);
                var.evaluateName += ref.evaluateName;
                if (!isIndex)
                {
                    var.evaluateName += '.';
                }
                var.evaluateName += var.name;
            }
            IfFailRet(FillValueAndType(pThread, ref.specifier, member, var));
            if (!member.realDisplayTypeName.empty())
            {
                var.type = std::move(member.realDisplayTypeName);
            }
            IfFailRet(GetMemoryReference(member.trValue, var.memoryReference));
            IfFailRet(AddVariableReference(pThread, var, ref.frameId, member.trValue, ValueKind::Variable,
                                           ref.specifier, member.skipToChildIndex));
        }

        variables.push_back(std::move(var));
    }

    if (addStaticMembers)
    {
        Variable var;
        var.name = "Static members";
        // Note, the fake variable reports no type of its own.
        IfFailRet(MetadataHelpers::GetFQDisplayTypeName(ref.trValue, var.evaluateName));
        IfFailRet(AddVariableReference(pThread, var, ref.frameId, ref.trValue, ValueKind::Static, ref.specifier, 0));
        variables.push_back(std::move(var));
    }

    return S_OK;
}

} // unnamed namespace

// The caller must guarantee that pProcess is not null.
HRESULT GetVariables(ICorDebugProcess *pProcess, uint32_t variablesReference, std::vector<Variable> &variables)
{
    State &state = GetState();
    const std::scoped_lock lock(state.referencesMutex);

    const VariableReference *pReference = FindReference(state.references, variablesReference);
    if (pReference == nullptr)
    {
        return E_FAIL;
    }

    // Note, the reference is copied, since GetChildren() adds new references and the container
    // reallocation invalidates pointers to its elements.
    const VariableReference ref(*pReference);

    HRESULT hr = S_OK;

    ToRelease<ICorDebugThread> trThread;
    IfFailRet(pProcess->GetThread(static_cast<int>(ref.frameId.GetThread()), &trThread));

    if (ref.IsScope())
    {
        IfFailRet(GetStackVariables(ref.frameId, trThread, variables));
    }
    else
    {
        IfFailRet(GetChildren(ref, trThread, variables));
    }
    return S_OK;
}

HRESULT GetScopes(ICorDebugProcess *pProcess, FrameId frameId, std::vector<Scope> &scopes)
{
    const ThreadId threadId = frameId.GetThread();
    if (!threadId)
    {
        return E_FAIL;
    }

    HRESULT hr = S_OK;
    ToRelease<ICorDebugThread> trThread;
    IfFailRet(pProcess->GetThread(static_cast<int>(threadId), &trThread));

    // A thrown exception is reported as a variable of the scope (see GetExceptionVariable()).
    bool haveVariables = false;
    ToRelease<ICorDebugValue> trExceptionValue;
    if (SUCCEEDED(trThread->GetCurrentException(&trExceptionValue)) && trExceptionValue != nullptr)
    {
        haveVariables = true;
    }
    trExceptionValue.Free();

    if (!haveVariables)
    {
        IfFailRet(Walkers::WalkStackVars(trThread, frameId.GetLevel(),
                                         [&](const std::string & /*name*/, const Walkers::GetValueCallback &) -> HRESULT
        {
            haveVariables = true;
            return S_CAN_EXIT;
        }));
    }

    uint32_t variablesReference = 0;
    if (haveVariables)
    {
        State &state = GetState();
        const std::scoped_lock lock(state.referencesMutex);

        auto &references = state.references;
        if (references.size() == std::numeric_limits<uint32_t>::max())
        {
            return E_FAIL;
        }

#ifdef BIT64
        assert(references.size() <= static_cast<size_t>(std::numeric_limits<uint32_t>::max()));
#endif

        variablesReference = static_cast<uint32_t>(references.size()) + 1;
        references.emplace_back(frameId);
    }

    scopes.emplace_back(variablesReference, "Locals");

    return S_OK;
}

HRESULT Evaluate(ICorDebugProcess *pProcess, FrameId frameId, const std::string &expressionWithFormat,
                 Variable &variable, std::string &output)
{
    const ThreadId threadId = frameId.GetThread();
    if (!threadId)
    {
        return E_FAIL;
    }

    HRESULT hr = S_OK;
    ToRelease<ICorDebugThread> trThread;
    IfFailRet(pProcess->GetThread(static_cast<int>(threadId), &trThread));

    FormatSpecifier specifier = FormatSpecifier::None;
    std::string expression;
    EvalFormatSpecifiers::ParseFormatSpecifier(expressionWithFormat, expression, specifier);

    ToRelease<ICorDebugValue> trResultValue;
    const FrameLevel frameLevel = frameId.GetLevel();
    std::string realDisplayTypeName;
    IfFailRet(EvalStackMachine::EvaluateExpression(trThread, frameLevel, expression, specifier, nullptr, &trResultValue,
                                                   &realDisplayTypeName, output));

    variable.evaluateName = std::move(expression);
    if (realDisplayTypeName.empty())
    {
        IfFailRet(MetadataHelpers::GetFQDisplayTypeName(trResultValue, variable.type));
    }
    else
    {
        variable.type = std::move(realDisplayTypeName);
    }
    IfFailRet(PrintValue(trThread, trResultValue, specifier, variable.value));
    IfFailRet(GetMemoryReference(trResultValue, variable.memoryReference));

    return AddVariableReference(trThread, variable, frameId, trResultValue, ValueKind::Variable, specifier, 0);
}

HRESULT SetVariable(ICorDebugProcess *pProcess, const std::string &name, const std::string &value, uint32_t ref,
                    std::string &output)
{
    State &state = GetState();
    const std::scoped_lock lock(state.referencesMutex);

    const VariableReference *pReference = FindReference(state.references, ref);
    if (pReference == nullptr)
    {
        return E_FAIL;
    }

    // Note, the reference is copied, so it stays valid in case the container is modified below.
    const VariableReference varRef(*pReference);
    HRESULT hr = S_OK;

    ToRelease<ICorDebugThread> trThread;
    IfFailRet(pProcess->GetThread(static_cast<int>(varRef.frameId.GetThread()), &trThread));

    if (varRef.IsScope())
    {
        IfFailRet(SetStackVariable(varRef, trThread, name, value, output));
    }
    else
    {
        IfFailRet(SetChild(varRef, trThread, name, value, output));
    }

    return S_OK;
}

HRESULT SetExpression(ICorDebugProcess *pProcess, FrameId frameId, const std::string &expressionWithFormat,
                      const std::string &value, std::string &output)
{
    const ThreadId threadId = frameId.GetThread();
    if (!threadId)
    {
        return E_FAIL;
    }

    HRESULT hr = S_OK;
    ToRelease<ICorDebugThread> trThread;
    IfFailRet(pProcess->GetThread(static_cast<int>(threadId), &trThread));

    FormatSpecifier specifier = FormatSpecifier::None;
    std::string expression;
    EvalFormatSpecifiers::ParseFormatSpecifier(expressionWithFormat, expression, specifier);

    ToRelease<ICorDebugValue> trValue;
    bool editable = false;
    std::unique_ptr<Walkers::SetterData> setterData;
    IfFailRet(EvalStackMachine::EvaluateExpression(trThread, frameId.GetLevel(), expression, specifier, nullptr,
                                                   &trValue, nullptr, output, &editable, &setterData));
    if (!editable ||
        (setterData != nullptr && setterData->trSetterFunction == nullptr)) // property that doesn't have a setter
    {
        output = "'" + expression + "' cannot be assigned to";
        return E_INVALIDARG;
    }

    IfFailRet(SetValue(trThread, frameId.GetLevel(), trValue, nullptr, setterData.get(), value, output));
    IfFailRet(PrintValue(trThread, trValue, specifier, output));
    return S_OK;
}

void Cleanup()
{
    State &state = GetState();
    const std::scoped_lock lock(state.referencesMutex);
    state.references.clear();
}

} // namespace DNCDbg::Variables
