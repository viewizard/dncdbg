// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/stackmachine/handler_invocation.h"
#include "debugger/evaluation/evalhelpers/debuginfo.h"
#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/evalresolver.h"
#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "metadata/helpers.h"
#include "utils/hresult.h"
#include "utils/int_to_string.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <utility>
#include <vector>

namespace DNCDbg::EvalStackMachine
{

namespace
{

// The largest built-in value type boxed below is 8 bytes (e.g. System.Int64 or System.Double), so such values
// fit into a stack buffer and no heap allocation is needed in the common case.
constexpr uint32_t boxedValueBufferSize = 8;

// Lazily collected imports and aliases of the current frame. Collecting them requires several
// debugger, module and PDB calls, so they are fetched only when a type lookup actually needs them.
class LazyImportsAndAliases
{
  public:

    LazyImportsAndAliases(ICorDebugThread *pThread, FrameLevel frameLevel)
        : m_pThread(pThread),
          m_frameLevel(frameLevel)
    {
    }

    [[nodiscard]] const PDB::ImportsAndAliases &Get()
    {
        if (!m_collected)
        {
            EvalDebugInfoHelpers::GetImportsAndAliases(m_pThread, m_frameLevel, m_imports);
            m_collected = true;
        }

        return m_imports;
    }

  private:

    ICorDebugThread *m_pThread;
    FrameLevel m_frameLevel;
    PDB::ImportsAndAliases m_imports;
    bool m_collected{false};
};

// Replace the value with its boxed copy, since methods can be walked only on a boxed value type.
HRESULT BoxValue(ToRelease<ICorDebugValue> &trValue, ICorDebugClass *pClass, ICorDebugThread *pThread)
{
    HRESULT hr = S_OK;
    uint32_t cbSize = 0;
    IfFailRet(trValue->GetSize(&cbSize));

    std::array<uint8_t, boxedValueBufferSize> stackBuffer{};
    std::vector<uint8_t> heapBuffer;
    uint8_t *pValueData = stackBuffer.data();
    if (cbSize > boxedValueBufferSize)
    {
        heapBuffer.resize(cbSize);
        pValueData = heapBuffer.data();
    }

    ToRelease<ICorDebugGenericValue> trGenericValue;
    IfFailRet(trValue->QueryInterface(IID_ICorDebugGenericValue, reinterpret_cast<void **>(&trGenericValue)));
    IfFailRet(trGenericValue->GetValue(pValueData));

    trValue.Free();
    return EvalExec::CreateValueType(pThread, pClass, pValueData, &trValue);
}

// Get the type to walk methods on for a value: arrays need a proper System.Array type, built-in element
// types need boxing (the value itself is replaced by the boxed copy), everything else uses the exact type.
HRESULT GetValueLookupType(ToRelease<ICorDebugValue> &trValue, CorElementType elemType, ICorDebugThread *pThread,
                           ICorDebugType **ppType)
{
    HRESULT hr = S_OK;
    if (elemType == ELEMENT_TYPE_SZARRAY || elemType == ELEMENT_TYPE_ARRAY)
    {
        // Create a proper System.Array type in order to walk methods.
        ToRelease<ICorDebugClass> trClass;
        IfFailRet(SystemTypes::GetClass(SystemTypes::SystemType::Array, &trClass));
        ToRelease<ICorDebugClass2> trClass2;
        IfFailRet(trClass->QueryInterface(IID_ICorDebugClass2, reinterpret_cast<void **>(&trClass2)));
        IfFailRet(trClass2->GetParameterizedType(ELEMENT_TYPE_CLASS, 0, nullptr, ppType));
    }
    else
    {
        // Box a built-in element type into a value type in order to call methods.
        // Note, ELEMENT_TYPE_STRING is a reference type and does not need boxing.
        if (elemType != ELEMENT_TYPE_STRING)
        {
            ToRelease<ICorDebugClass> trClass;
            if (SUCCEEDED(SystemTypes::GetClass(elemType, &trClass)))
            {
                IfFailRet(BoxValue(trValue, trClass, pThread));
            }
        }

        ToRelease<ICorDebugValue2> trValue2;
        IfFailRet(trValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trValue2)));
        IfFailRet(trValue2->GetExactType(ppType));
    }

    if (*ppType == nullptr)
    {
        return E_NOTIMPL;
    }

    return S_OK;
}

// Determine the type to walk methods on: the type resolved from the identifiers (a static lookup),
// or the type of the value (an instance lookup).
HRESULT GetInvocationLookupType(ToRelease<ICorDebugType> &trType, ToRelease<ICorDebugValue> &trValue,
                                CorElementType &elemType, bool &searchStatic, ICorDebugThread *pThread)
{
    HRESULT hr = S_OK;
    if (trType != nullptr)
    {
        searchStatic = true;
        return trType->GetType(&elemType);
    }

    IfFailRet(trValue->GetType(&elemType));
    return GetValueLookupType(trValue, elemType, pThread, &trType);
}

// Get the identifiers of the type that encloses the code of the current frame. They are used as the
// invocation target when the stack entry holds no identifiers of its own (e.g. the unqualified call `Calc()`).
HRESULT GetEnclosingTypeIdentifiers(const EvalData &ed, bool &isInstance, std::vector<std::string> &identifiers)
{
    HRESULT hr = S_OK;
    std::string displayTypeName;
    IfFailRet(EvalMetadataHelpers::GetFQDisplayTypeName(ed.pThread, ed.frameLevel, displayTypeName, isInstance));

    identifiers.clear();
    if (isInstance)
    {
        identifiers.emplace_back("this");
    }
    else
    {
        identifiers = MetadataHelpers::SplitFQDisplayTypeName(displayTypeName);
    }

    return S_OK;
}

} // unnamed namespace

HRESULT InvocationExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                             const EvalData &ed)
{
    const uint32_t argCount = opcode.count;
    assert(evalStack.size() >
           argCount); // The entry the invocation is bound to must be on the stack, below the arguments.

    HRESULT hr = S_OK;
    std::vector<ToRelease<ICorDebugValue>> trArgs(argCount);
    // The front stack entry holds the last argument, so the argument values are collected back to front.
    for (uint32_t argIndex = argCount; argIndex > 0; --argIndex)
    {
        IfFailRet(GetFrontStackEntryValue(evalStack, ed, &trArgs.at(argIndex - 1), nullptr, output));
        evalStack.pop_front();
    }

    if (evalStack.front().preventBinding)
    {
        return S_OK;
    }

    assert(!evalStack.front().identifiers.empty()); // We must have at least a method name (identifier).

    // Note, the method name is not needed in the entry anymore, so it is moved out instead of copied.
    // TODO: support locally defined functions (the compiler creates such functions with names like
    // `<Calc1>g__Calc2|0_0`).
    const std::string methodDisplayName = std::move(evalStack.front().identifiers.back());
    evalStack.front().identifiers.pop_back();

    std::string funcName;
    const std::vector<std::string> genericMethodFQDisplayTypeNames =
        MetadataHelpers::ConvertDisplayToMetadataName(methodDisplayName, funcName);
    const size_t pos = funcName.find('`');
    if (pos != std::string::npos)
    {
        funcName.resize(pos);
    }

    // The imports and aliases are needed only by the type lookups below, so they are collected on demand.
    LazyImportsAndAliases imports(ed.pThread, ed.frameLevel);

    bool idsEmpty = false;
    bool isInstance = true;
    ICorDebugValue *pForcedThisValue =
        evalStack.front().trValue == nullptr ? ed.pForcedThisValue : evalStack.front().trValue;

    std::vector<SigElementType> funcArgs(argCount);
    for (uint32_t i = 0; i < argCount; ++i)
    {
        ToRelease<ICorDebugValue> trValueArg;
        IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(trArgs.at(i), &trValueArg, nullptr));
        IfFailRet(GetArgData(trValueArg, funcArgs.at(i).metadataTypeName, funcArgs.at(i).elemType));
    }

    // The generic method parameters are resolved lazily: looking up a display type name searches all modules,
    // so it is done only when a method candidate with a matching name and generic arity is found.
    std::vector<SigElementType> genericMethodParameters;
    bool genericMethodParametersCollected = false;
    const auto getGenericMethodParameters = [&]() -> const std::vector<SigElementType> &
    {
        if (!genericMethodParametersCollected)
        {
            genericMethodParameters.reserve(genericMethodFQDisplayTypeNames.size());
            for (const auto &genericMethodFQDisplayTypeName : genericMethodFQDisplayTypeNames)
            {
                genericMethodParameters.emplace_back(EvalMetadataHelpers::GetSigElementTypeByDisplayTypeName(
                    ed.pThread, genericMethodFQDisplayTypeName, imports.Get()));
            }
            genericMethodParametersCollected = true;
        }

        return genericMethodParameters;
    };

    const auto expectedMethodGenParamCount = static_cast<uint32_t>(evalStack.front().trGenericTypeCache.size());
    ToRelease<ICorDebugFunction> trFunc;
    ToRelease<ICorDebugValue> trValue;
    ToRelease<ICorDebugType> trType;
    const auto resolveFunc = [&](std::vector<std::string> &testIdentifiers) -> HRESULT
    {
        trValue.Free();
        trType.Free();
        if (FAILED(hr = EvalResolver::ResolveIdentifiers(ed.pThread, ed.frameLevel, pForcedThisValue, nullptr,
                                                         testIdentifiers, ed.specifier, &trValue, nullptr, nullptr,
                                                         &trType)))
        {
            if (pForcedThisValue == nullptr && !testIdentifiers.empty())
            {
                const auto &pdbImports = imports.Get();
                const auto importType = pdbImports.find(PDB::ImportsKind::ImportType);
                if (importType != pdbImports.cend())
                {
                    for (const auto &entry : importType->second)
                    {
                        // Skip entries whose target type display name could not be resolved.
                        if (entry.displayName.empty())
                        {
                            continue;
                        }

                        // The identifiers of the import come first, followed by the identifiers being resolved.
                        std::vector<std::string> testIdents =
                            MetadataHelpers::SplitFQDisplayTypeName(entry.displayName);
                        testIdents.insert(testIdents.end(), testIdentifiers.cbegin(), testIdentifiers.cend());

                        if (SUCCEEDED(EvalResolver::ResolveIdentifiers(ed.pThread, ed.frameLevel, pForcedThisValue,
                                                                       nullptr, testIdents, ed.specifier, &trValue,
                                                                       nullptr, nullptr, &trType)))
                        {
                            break;
                        }
                    }
                }
            }

            if (trType == nullptr && trValue == nullptr)
            {
                return hr;
            }
        }

        CorElementType elemType = ELEMENT_TYPE_MAX;
        bool searchStatic = false;
        IfFailRet(GetInvocationLookupType(trType, trValue, elemType, searchStatic, ed.pThread));

        ToRelease<ICorDebugType> trResultType;
        IfFailRet(Walkers::WalkMethods(trType, true, &trResultType,
                                       [&](bool isStatic, const std::string &methodName, Walkers::ReturnElementType &,
                                           std::vector<SigElementType> &methodArgs, uint32_t methodGenParamCount,
                                           const Walkers::GetFunctionCallback &getFunction) -> HRESULT
        {
            if ((searchStatic && !isStatic) ||
                (!searchStatic && isStatic && !idsEmpty) ||
                funcName != methodName ||
                funcArgs.size() != methodArgs.size() ||
                methodGenParamCount != expectedMethodGenParamCount)
            {
                return S_OK; // Return success to continue walking.
            }

            for (size_t i = 0; i < funcArgs.size(); ++i)
            {
                if (FAILED(ApplyGenericMethodParameters(getGenericMethodParameters(), methodArgs.at(i))) ||
                    // TODO: implicit casts must be handled here.
                    funcArgs.at(i) != methodArgs.at(i))
                {
                    return S_OK; // Return success to continue walking.
                }
            }

            IfFailRet(getFunction(&trFunc));
            isInstance = !isStatic;

            return S_CAN_EXIT; // Fast exit from the loop.
        }));

        if (trFunc == nullptr && !searchStatic)
        {
            // Restore the initial array type, since we need the proper type name in WalkExtensionMethods().
            // Note, in case of a generic extension method call, we also need the proper type parameters.
            if (trValue != nullptr && (elemType == ELEMENT_TYPE_SZARRAY || elemType == ELEMENT_TYPE_ARRAY))
            {
                trType.Free();
                ToRelease<ICorDebugValue2> trValue2;
                IfFailRet(trValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trValue2)));
                IfFailRet(trValue2->GetExactType(&trType));
            }

            bool hasThisTypeParams = false;
            IfFailRet(Walkers::WalkExtensionMethods(
                trType, elemType,
                [&](bool isStatic, const std::string &methodName, Walkers::ReturnElementType &,
                    std::vector<SigElementType> &methodArgs, uint32_t methodGenParamCount,
                    const Walkers::GetFunctionCallback &getFunction) -> HRESULT
            {
                // Extension methods must provide `this` as the first argument.
                assert(!isStatic);

                // Note, extension methods explicitly provide `this` as the first argument in methodArgs.
                if ((funcArgs.size() + 1) != methodArgs.size() || funcName != methodName)
                {
                    return S_OK; // Return success to continue walking.
                }

                // Determine whether the `this` parameter type is itself generic (e.g. `IEnumerable<T>`)
                // or its enclosing types are. In that case, the source type's generic parameters are used
                // to fill the method's generic parameter slots; otherwise trType is dropped to avoid
                // injecting the wrong parameters.
                hasThisTypeParams = false;
                if (!methodArgs.at(0).metadataTypeName.empty())
                {
                    hasThisTypeParams =
                        (MetadataHelpers::ParseTotalGenericArity(methodArgs.at(0).metadataTypeName) != 0);
                }

                if (!hasThisTypeParams && methodGenParamCount != expectedMethodGenParamCount)
                {
                    return S_OK; // Return success to continue walking.
                }

                for (size_t i = 0; i < funcArgs.size(); ++i)
                {
                    if (FAILED(ApplyGenericMethodParameters(getGenericMethodParameters(), methodArgs.at(i + 1))) ||
                        // TODO: implicit casts must be handled here.
                        funcArgs.at(i) != methodArgs.at(i + 1))
                    {
                        return S_OK; // Return success to continue walking.
                    }
                }

                IfFailRet(getFunction(&trFunc));
                // Extension methods are invoked as instance methods.
                isInstance = true;

                return S_CAN_EXIT; // Fast exit from the loop.
            }));

            if (!hasThisTypeParams)
            {
                trType.Free();
            }
        }
        else if (trFunc != nullptr && trResultType != nullptr)
        {
            // The walk may stop at the input type itself, so the result may be the type that trType already holds.
            // Move instead of Detach(), so the previous reference is released by the move assignment itself.
            trType = std::move(trResultType);
        }

        return trFunc != nullptr ? S_OK : E_INVALIDARG;
    };

    // The identifiers of the entry are consumed by the lookup, so they are moved out instead of copied.
    std::vector<std::string> testIdentifiers = std::move(evalStack.front().identifiers);
    idsEmpty = (pForcedThisValue == nullptr) && testIdentifiers.empty();

    // Note, empty identifiers cannot be resolved, so the enclosing type is used instead. The lookup result is
    // checked by trFunc below.
    if (!idsEmpty)
    {
        resolveFunc(testIdentifiers);
    }
    else
    {
        IfFailRet(GetEnclosingTypeIdentifiers(ed, isInstance, testIdentifiers));

        if (FAILED(resolveFunc(testIdentifiers)) && !isInstance)
        {
            // Try the types imported by the current file (e.g. `using System.Text;` for `StringBuilder`).
            const auto &pdbImports = imports.Get();
            const auto importType = pdbImports.find(PDB::ImportsKind::ImportType);
            if (importType != pdbImports.cend())
            {
                for (const auto &entry : importType->second)
                {
                    // Skip entries whose target type display name could not be resolved.
                    if (entry.displayName.empty())
                    {
                        continue;
                    }

                    testIdentifiers = MetadataHelpers::SplitFQDisplayTypeName(entry.displayName);
                    if (testIdentifiers.empty())
                    {
                        continue;
                    }

                    if (SUCCEEDED(resolveFunc(testIdentifiers)))
                    {
                        break;
                    }
                }
            }
        }
    }

    if (trFunc == nullptr)
    {
        return E_INVALIDARG;
    }

    const uint32_t realArgsCount = argCount + (isInstance ? 1 : 0);
    std::vector<ICorDebugValue *> pValueArgs;
    pValueArgs.reserve(realArgsCount);

    // Place the instance value ("this") for extension or non-static methods.
    if (isInstance)
    {
        pValueArgs.emplace_back(trValue.GetPtr());
    }

    // Add argument values.
    for (uint32_t i = 0; i < argCount; i++)
    {
        pValueArgs.emplace_back(trArgs.at(i).GetPtr());
    }

    // Prepare the method's generic types, if any. Note, the cache is stored in reverse order, so it is taken over
    // and reversed in place. ResetEntry() would clear it anyway.
    std::vector<ToRelease<ICorDebugType>> trMethodGenericTypes = std::move(evalStack.front().trGenericTypeCache);
    std::reverse(trMethodGenericTypes.begin(), trMethodGenericTypes.end());

    evalStack.front().ResetEntry();
    hr = EvalExec::CallFunction(ed.pThread, trFunc, trType,
                                trMethodGenericTypes.empty() ? nullptr : &trMethodGenericTypes,
                                pValueArgs.empty() ? nullptr : pValueArgs.data(),
                                static_cast<uint32_t>(pValueArgs.size()), ed.specifier, &evalStack.front().trValue);

    // CORDBG_S_FUNC_EVAL_HAS_NO_RESULT: Some Func evals will lack a return value, such as those whose return type is
    // void.
    if (hr == CORDBG_S_FUNC_EVAL_HAS_NO_RESULT)
    {
        // We can't create ELEMENT_TYPE_VOID, so we are forced to use System.Void instead.
        ToRelease<ICorDebugClass> trClass;
        IfFailRet(SystemTypes::GetClass(SystemTypes::SystemType::Void, &trClass));
        IfFailRet(EvalExec::CreateValueType(ed.pThread, trClass, nullptr, &evalStack.front().trValue));
    }

    return hr;
}

// ObjectCreationExpression (e.g. `new Guid("...")`, `new Point(1, 2)`) --
// plain constructor calls only, no object/collection initializers (see the
// object_creation_expression parser handler in parser.cpp, which rejects
// those before this ever runs).
HRESULT ObjectCreationExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack,
                                 std::string &output, const EvalData &ed)
{
    const uint32_t argCount = opcode.count;
    assert(evalStack.size() >
           argCount); // The type entry the creation is bound to must be on the stack, below the arguments.

    HRESULT hr = S_OK;
    std::vector<ToRelease<ICorDebugValue>> trArgs(argCount);
    // The front stack entry holds the last argument, so the argument values are collected back to front.
    for (uint32_t argIndex = argCount; argIndex > 0; --argIndex)
    {
        IfFailRet(GetFrontStackEntryValue(evalStack, ed, &trArgs.at(argIndex - 1), nullptr, output));
        evalStack.pop_front();
    }

    // The type identifier(s) (e.g. "Guid", "System.Guid", "List<int>") are
    // what's left in the front entry once all constructor arguments have
    // been popped -- the same shape InvocationExpression relies on for its
    // "function" entry above, resolved as a *type* rather than a value via
    // GetFrontStackEntryType (the same helper SizeOfExpression uses).
    ToRelease<ICorDebugType> trType;
    IfFailRet(GetFrontStackEntryType(evalStack, ed, &trType, output));

    CorElementType elemType = ELEMENT_TYPE_MAX;
    IfFailRet(trType->GetType(&elemType));
    if (elemType != ELEMENT_TYPE_CLASS && elemType != ELEMENT_TYPE_VALUETYPE)
    {
        output = "error: 'new' is only supported for class and struct types";
        return E_NOTIMPL;
    }

    std::vector<SigElementType> funcArgs(argCount);
    for (uint32_t i = 0; i < argCount; ++i)
    {
        ToRelease<ICorDebugValue> trValueArg;
        IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(trArgs.at(i), &trValueArg, nullptr));
        IfFailRet(GetArgData(trValueArg, funcArgs.at(i).metadataTypeName, funcArgs.at(i).elemType));
    }

    // Constructors aren't inherited in C# -- unlike the InvocationExpression
    // method lookup above, this never walks to a base type.
    ToRelease<ICorDebugFunction> trFunc;
    IfFailRet(Walkers::WalkMethods(trType, false, nullptr,
                                   [&](bool isStatic, const std::string &methodName, Walkers::ReturnElementType &,
                                       std::vector<SigElementType> &methodArgs, uint32_t /*methodGenParamCount*/,
                                       const Walkers::GetFunctionCallback &getFunction) -> HRESULT
    {
        if (isStatic || methodName != ".ctor" || funcArgs.size() != methodArgs.size())
        {
            return S_OK; // Return success to continue walking.
        }

        for (size_t i = 0; i < funcArgs.size(); ++i)
        {
            // TODO: implicit casts must be handled here.
            if (funcArgs.at(i) != methodArgs.at(i))
            {
                return S_OK; // Return success to continue walking.
            }
        }

        IfFailRet(getFunction(&trFunc));
        return S_CAN_EXIT; // Fast exit from the loop.
    }));

    if (trFunc == nullptr)
    {
        std::string typeName;
        MetadataHelpers::GetFQDisplayTypeName(trType, typeName);
        // Note, the argument count is appended directly to the output, since IntegerToString() creates a temporary
        // string.
        output = "error: '";
        output += typeName;
        output += "' has no accessible constructor taking ";
        AppendInteger(output, argCount);
        output += (argCount == 1) ? " argument" : " arguments";
        return E_INVALIDARG;
    }

    // Generic type arguments for the type itself (e.g. the `int` in
    // `List<int>`) -- constructor func-evals need these even though the
    // constructor method itself isn't generic.
    std::vector<ToRelease<ICorDebugType>> trTypeParams;
    EvalMetadataHelpers::EnumerateTypeParameters(trType, trTypeParams);

    std::vector<ICorDebugValue *> pValueArgs;
    pValueArgs.reserve(argCount);
    for (uint32_t i = 0; i < argCount; i++)
    {
        pValueArgs.emplace_back(trArgs.at(i).GetPtr());
    }

    evalStack.front().ResetEntry();
    return EvalExec::CallConstructor(ed.pThread, trFunc, trTypeParams, pValueArgs.empty() ? nullptr : pValueArgs.data(),
                                     static_cast<uint32_t>(pValueArgs.size()), &evalStack.front().trValue);
}

} // namespace DNCDbg::EvalStackMachine
