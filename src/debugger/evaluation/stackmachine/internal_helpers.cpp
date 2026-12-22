// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/stackmachine/internal_helpers.h"
#include "debugger/evaluation/evalhelpers/debuginfo.h"
#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/evalresolver.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "metadata/helpers.h"
#include "utils/hresult.h"
#include <array>
#include <cstddef>
#include <utility>

namespace DNCDbg::EvalStackMachine
{

namespace
{

// Fragments of the error messages for unresolved names and for variables used as types.
constexpr std::string_view unknownNamePrefix = "error: The name '";
constexpr std::string_view unknownNameSuffix = "' does not exist in the current context";
constexpr std::string_view unknownTypePrefix = "error: The type or namespace name '";
constexpr std::string_view unknownTypeSuffix = "' couldn't be found";
constexpr std::string_view variableAsTypePrefix = "error: '";
constexpr std::string_view variableAsTypeSuffix = "' is a variable but is used like a type";
// The temporary replacements of internal names share this prefix.
constexpr std::string_view internalReplacementPrefix = "__INTERNAL_DNCDBG_";

// The internal variable names and their temporary replacements used during the C# syntax analysis.
using InternalNamePair = std::pair<std::string_view, std::string_view>;
constexpr std::array internalNamesMap{InternalNamePair{"$exception", "__INTERNAL_DNCDBG_EXCEPTION_VARIABLE"},
                                      InternalNamePair{"$pid", "__INTERNAL_DNCDBG_PID_VARIABLE"},
                                      InternalNamePair{"$tid", "__INTERNAL_DNCDBG_TID_VARIABLE"}};

// Writes the prefix, the dot-separated identifiers and the suffix to the output, reserving the buffer once.
void BuildIdentifiersMessage(std::string &output, std::string_view prefix, const std::vector<std::string> &identifiers,
                             std::string_view suffix)
{
    size_t messageSize = prefix.size() + suffix.size();
    for (const std::string &identifier : identifiers)
    {
        messageSize += identifier.size() + 1;
    }

    output.clear();
    output.reserve(messageSize);
    output.append(prefix);
    bool isFirst = true;
    for (const std::string &identifier : identifiers)
    {
        if (!isFirst)
        {
            output.push_back('.');
        }
        isFirst = false;
        output.append(identifier);
    }
    output.append(suffix);
}

void ReplaceAllSubstring(std::string &str, std::string_view from, std::string_view to)
{
    size_t start = 0;
    while (true)
    {
        start = str.find(from, start);
        if (start == std::string::npos)
        {
            break;
        }

        str.replace(start, from.size(), to);
        // Continue after the replacement, so it is never scanned again.
        start += to.size();
    }
}

} // unnamed namespace

HRESULT GetFrontStackEntryValue(std::list<EvalStackEntry> &evalStack, const EvalData &ed,
                                ICorDebugValue **ppResultValue, std::unique_ptr<Walkers::SetterData> *pResultSetterData,
                                std::string &output)
{
    HRESULT hr = S_OK;
    EvalStackEntry &entry = evalStack.front();
    Walkers::SetterData *pInputPropertyData = nullptr;
    if (entry.editable)
    {
        pInputPropertyData = entry.setterData.get();
    }
    else
    {
        pResultSetterData = nullptr;
    }

    ICorDebugValue *pForcedThisValue = entry.trValue == nullptr ? ed.pForcedThisValue : entry.trValue;
    if (SUCCEEDED(hr = EvalResolver::ResolveIdentifiers(ed.pThread, ed.frameLevel, pForcedThisValue, pInputPropertyData,
                                                        entry.identifiers, ed.specifier, ppResultValue,
                                                        &entry.realDisplayTypeName, pResultSetterData, nullptr)))
    {
        return S_OK;
    }

    if (pForcedThisValue == nullptr && !entry.identifiers.empty())
    {
        PDB::ImportsAndAliases pdbImports;
        EvalDebugInfoHelpers::GetImportsAndAliases(ed.pThread, ed.frameLevel, pdbImports);

        const auto importType = pdbImports.find(PDB::ImportsKind::ImportType);
        if (importType != pdbImports.cend())
        {
            // The lookup may modify its list (imports are expanded), so a new list is built for every import.
            for (const auto &importEntry : importType->second)
            {
                std::vector<std::string> testIdentifiers =
                    MetadataHelpers::SplitFQDisplayTypeName(importEntry.displayName);
                testIdentifiers.reserve(testIdentifiers.size() + entry.identifiers.size());
                testIdentifiers.insert(testIdentifiers.end(), entry.identifiers.cbegin(), entry.identifiers.cend());

                if (SUCCEEDED(EvalResolver::ResolveIdentifiers(
                        ed.pThread, ed.frameLevel, pForcedThisValue, pInputPropertyData, testIdentifiers, ed.specifier,
                        ppResultValue, &entry.realDisplayTypeName, pResultSetterData, nullptr)))
                {
                    return S_OK;
                }
            }
        }
    }

    if (!entry.identifiers.empty())
    {
        BuildIdentifiersMessage(output, unknownNamePrefix, entry.identifiers, unknownNameSuffix);
    }

    return hr;
}

HRESULT GetFrontStackEntryType(std::list<EvalStackEntry> &evalStack, const EvalData &ed, ICorDebugType **ppResultType,
                               std::string &output)
{
    HRESULT hr = S_OK;
    EvalStackEntry &entry = evalStack.front();
    ToRelease<ICorDebugValue> trValue;
    ICorDebugValue *pForcedThisValue = entry.trValue == nullptr ? ed.pForcedThisValue : entry.trValue;
    // ResolveIdentifiers may succeed without producing a type (e.g. when only a
    // value or `this` is resolved and no type identifier is left), leaving *ppResultType
    // null. Treat that as a failure too, otherwise callers would dereference a null pointer.
    if (SUCCEEDED(hr = EvalResolver::ResolveIdentifiers(ed.pThread, ed.frameLevel, pForcedThisValue, nullptr,
                                                        entry.identifiers, ed.specifier, &trValue, nullptr, nullptr,
                                                        ppResultType)) &&
        *ppResultType != nullptr)
    {
        return S_OK;
    }

    if (!entry.identifiers.empty())
    {
        const std::string_view messagePrefix = trValue == nullptr ? unknownTypePrefix : variableAsTypePrefix;
        const std::string_view messageSuffix = trValue == nullptr ? unknownTypeSuffix : variableAsTypeSuffix;
        BuildIdentifiersMessage(output, messagePrefix, entry.identifiers, messageSuffix);
    }

    if (SUCCEEDED(hr))
    {
        hr = E_FAIL;
    }

    return hr;
}

HRESULT GetArgData(ICorDebugValue *pTypeValue, std::string &metadataTypeName, CorElementType &elemType)
{
    HRESULT hr = S_OK;
    IfFailRet(pTypeValue->GetType(&elemType));
    // Only class, value type and array elements have a metadata name, so other types return before any debugger or
    // metadata call.
    if (elemType != ELEMENT_TYPE_CLASS &&
        elemType != ELEMENT_TYPE_VALUETYPE &&
        elemType != ELEMENT_TYPE_SZARRAY &&
        elemType != ELEMENT_TYPE_ARRAY)
    {
        return S_OK;
    }

    ToRelease<ICorDebugValue2> trTypeValue2;
    IfFailRet(pTypeValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trTypeValue2)));
    ToRelease<ICorDebugType> trType;
    IfFailRet(trTypeValue2->GetExactType(&trType));
    return MetadataHelpers::GetFQMDTypeNameByICorType(trType, metadataTypeName);
}

HRESULT GetRealValueWithType(ICorDebugValue *pValue, ICorDebugValue **ppResultValue, CorElementType *pElemType)
{
    HRESULT hr = S_OK;
    // Dereference and unbox value, since we need the real value.
    ToRelease<ICorDebugValue> trRealValue;
    IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(pValue, &trRealValue));
    CorElementType elemType = ELEMENT_TYPE_MAX;
    IfFailRet(trRealValue->GetType(&elemType));
    // Note, in case of a class (string is a class), we must use a reference instead.
    if (elemType == ELEMENT_TYPE_STRING || elemType == ELEMENT_TYPE_CLASS)
    {
        pValue->AddRef();
        *ppResultValue = pValue;
    }
    else
    {
        *ppResultValue = trRealValue.Detach();
    }

    if (pElemType != nullptr)
    {
        *pElemType = elemType;
    }

    return S_OK;
}

HRESULT CallCastOperator(std::string_view opName, ICorDebugValue *pValue, CorElementType elemRetType,
                         std::string_view typeRetName, ICorDebugValue *pTypeValue, ICorDebugValue **ppResultValue,
                         const EvalData &ed)
{
    HRESULT hr = S_OK;
    std::string typeName;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    IfFailRet(GetArgData(pTypeValue, typeName, elemType));

    ToRelease<ICorDebugFunction> trFunc;
    IfFailRet(
        Walkers::WalkMethods(pValue, true,
                             [&](bool isStatic, const std::string &methodName, Walkers::ReturnElementType &methodRet,
                                 std::vector<SigElementType> &methodArgs, uint32_t /*methodGenParamCount*/,
                                 const Walkers::GetFunctionCallback &getFunction) -> HRESULT
    {
        // Cheap checks go first, so names are compared only for methods that already match
        // the static flag and the signature.
        if (!isStatic ||
            methodArgs.size() != 1 ||
            elemRetType != methodRet.elemType ||
            elemType != methodArgs.at(0).elemType ||
            opName != methodName ||
            typeRetName != methodRet.metadataTypeName ||
            typeName != methodArgs.at(0).metadataTypeName)
        {
            return S_OK; // Return success to continue walking.
        }

        IfFailRet(getFunction(&trFunc));

        return S_CAN_EXIT; // Fast exit from the loop.
    }));

    if (trFunc == nullptr)
    {
        return E_FAIL;
    }

    return EvalExec::CallFunction(ed.pThread, trFunc, nullptr, nullptr, &pTypeValue, 1, ed.specifier, ppResultValue);
}

HRESULT CallCastOperator(std::string_view opName, ICorDebugValue *pValue, ICorDebugValue *pTypeRetValue,
                         ICorDebugValue *pTypeValue, ICorDebugValue **ppResultValue, const EvalData &ed)
{
    HRESULT hr = S_OK;
    std::string typeRetName;
    CorElementType elemRetType = ELEMENT_TYPE_MAX;
    IfFailRet(GetArgData(pTypeRetValue, typeRetName, elemRetType));

    return CallCastOperator(opName, pValue, elemRetType, typeRetName, pTypeValue, ppResultValue, ed);
}

void ReplaceInternalNames(std::string &expression, bool restore)
{
    // Most expressions contain no internal names or replacements, so the substring searches
    // are skipped after a single check for the corresponding marker.
    const bool hasMarkers = restore ? expression.find(internalReplacementPrefix) != std::string::npos
                                    : expression.find(internalNameMarker) != std::string::npos;
    if (!hasMarkers)
    {
        return;
    }

    for (const auto &[internalVariable, tmpReplacement] : internalNamesMap)
    {
        if (restore)
        {
            ReplaceAllSubstring(expression, tmpReplacement, internalVariable);
        }
        else
        {
            ReplaceAllSubstring(expression, internalVariable, tmpReplacement);
        }
    }
}

} // namespace DNCDbg::EvalStackMachine
