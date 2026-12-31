// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/evalhelpers/evalresolver.h"
#include "debugger/evaluation/evalhelpers/debuginfo.h"
#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/frames.h"
#include "debuginfo/pdb.h"
#include "metadata/helpers.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include <cassert>
#include <limits>

namespace DNCDbg::EvalResolver
{

namespace
{

HRESULT FollowNestedFindType(ICorDebugThread *pThread, const std::string &displayTypeName,
                             const PDB::ImportsAndAliases &pdbImports, const std::vector<std::string> &identifiers,
                             ICorDebugType **ppResultType)
{
    HRESULT hr = S_OK;

    std::vector<std::string> classIdentifiers = MetadataHelpers::SplitFQDisplayTypeName(displayTypeName);

    ToRelease<ICorDebugModule> trModule;
    IfFailRet(EvalMetadataHelpers::FindTypeModule(classIdentifiers, pThread, pdbImports, &trModule));

    // The full path is rebuilt on every iteration (FindType may modify it), so the buffer is reserved once
    // and only its capacity is reused.
    std::vector<std::string> fullpath;
    fullpath.reserve(classIdentifiers.size() + identifiers.size());

    bool trim = false;
    while (!classIdentifiers.empty())
    {
        if (trim)
        {
            classIdentifiers.pop_back();
        }

        fullpath.assign(classIdentifiers.cbegin(), classIdentifiers.cend());
        fullpath.insert(fullpath.end(), identifiers.cbegin(), identifiers.cend());

        int nextClassIdentifier = 0;
        ToRelease<ICorDebugType> trType;
        if (FAILED(
                EvalMetadataHelpers::FindType(fullpath, nextClassIdentifier, pThread, trModule, pdbImports, &trType)))
        {
            break;
        }

        assert(fullpath.size() <= static_cast<size_t>(std::numeric_limits<int>::max()));
        if (nextClassIdentifier == static_cast<int>(fullpath.size()))
        {
            *ppResultType = trType.Detach();
            return S_OK;
        }

        // Drop the last class component and retry with a shorter type name (the empty prefix is tried too).
        trim = true;
    }

    return E_FAIL;
}

// Follows the identifiers through the members of pValue or, for ValueKind::Static, through the static members
// of pType (no instance value is needed in this case; only the first identifier is resolved as a static member).
HRESULT FollowIdentifiers(ICorDebugThread *pThread, FrameLevel frameLevel, ICorDebugValue *pValue, ICorDebugType *pType,
                          ValueKind valueKind, const std::vector<std::string> &identifiers, int nextIdentifier,
                          FormatSpecifier specifier, ICorDebugValue **ppResult, std::string *pRealDisplayTypeName,
                          std::unique_ptr<Walkers::SetterData> *pResultSetterData)
{
    HRESULT hr = S_OK;

    // Note, when (nextIdentifier == identifiers.size()) and pValue is provided, the result is pValue itself,
    // so we are fine here.
    assert(identifiers.size() <= static_cast<size_t>(std::numeric_limits<int>::max()));
    const int identifiersCount = static_cast<int>(identifiers.size());
    if (nextIdentifier > identifiersCount || (valueKind == ValueKind::Static ? pType == nullptr : pValue == nullptr))
    {
        return E_FAIL;
    }

    const bool provideSetterData = (pResultSetterData != nullptr);

    // Note, for ValueKind::Static the members are walked through the type; no instance value is needed.
    ToRelease<ICorDebugValue> trResultValue;
    if (valueKind != ValueKind::Static && pValue != nullptr)
    {
        pValue->AddRef();
        trResultValue = pValue;
    }

    for (int i = nextIdentifier; i < identifiersCount; i++)
    {
        // Note, the reference stays valid, since `identifiers` is not modified by the walks below.
        const std::string &identifier = identifiers.at(i);
        if (identifier.empty())
        {
            return E_FAIL;
        }

        if (valueKind == ValueKind::Static)
        {
            IfFailRet(Walkers::WalkStaticMembers(pType, pThread, frameLevel, provideSetterData, specifier,
                                                 [&](ICorDebugType * /*pType*/, const std::string &memberName,
                                                     const Walkers::GetValueCallback &getValue,
                                                     Walkers::SetterData *pSetterData, std::string *) -> HRESULT
            {
                if (memberName != identifier)
                {
                    return S_OK;
                }

                const HRESULT hr = getValue(&trResultValue, pRealDisplayTypeName);
                if (FAILED(hr))
                {
                    if (pRealDisplayTypeName != nullptr)
                    {
                        pRealDisplayTypeName->clear();
                    }
                    return hr;
                }
                if (pSetterData != nullptr && provideSetterData)
                {
                    *pResultSetterData = std::make_unique<Walkers::SetterData>(*pSetterData);
                }

                return S_CAN_EXIT; // Fast exit from the loop.
            }));
        }
        else
        {
            const ToRelease<ICorDebugValue> trClassValue(trResultValue.Detach());

            IfFailRet(Walkers::WalkMembers(trClassValue, pThread, frameLevel, provideSetterData, specifier,
                                           [&](ICorDebugType * /*pType*/, bool isStatic, const std::string &memberName,
                                               const Walkers::GetValueCallback &getValue,
                                               Walkers::SetterData *pSetterData, std::string *) -> HRESULT
            {
                if (isStatic || memberName != identifier)
                {
                    return S_OK;
                }

                const HRESULT hr = getValue(&trResultValue, pRealDisplayTypeName);
                if (FAILED(hr))
                {
                    if (pRealDisplayTypeName != nullptr)
                    {
                        pRealDisplayTypeName->clear();
                    }
                    return hr;
                }
                if (pSetterData != nullptr && provideSetterData)
                {
                    *pResultSetterData = std::make_unique<Walkers::SetterData>(*pSetterData);
                }

                return S_CAN_EXIT; // Fast exit from the loop.
            }));
        }

        if (trResultValue == nullptr)
        {
            return E_FAIL;
        }

        valueKind = ValueKind::Variable; // We can only follow through instance fields.
    }

    if (trResultValue == nullptr)
    {
        return E_FAIL;
    }

    *ppResult = trResultValue.Detach();
    return S_OK;
}

HRESULT FollowNestedFindValue(ICorDebugThread *pThread, FrameLevel frameLevel, const std::string &displayTypeName,
                              const std::vector<std::string> &identifiers, FormatSpecifier specifier,
                              const PDB::ImportsAndAliases &pdbImports, ICorDebugValue **ppResult,
                              std::string *pRealDisplayTypeName,
                              std::unique_ptr<Walkers::SetterData> *pResultSetterData)
{
    HRESULT hr = S_OK;

    if (identifiers.empty())
    {
        return E_INVALIDARG;
    }

    std::vector<std::string> classIdentifiers = MetadataHelpers::SplitFQDisplayTypeName(displayTypeName);
    assert(identifiers.size() <= static_cast<size_t>(std::numeric_limits<int>::max()));
    // The last identifier is a member name, the rest are type name components.
    const int typeIdentifiersCount = static_cast<int>(identifiers.size()) - 1;

    ToRelease<ICorDebugModule> trModule;
    IfFailRet(EvalMetadataHelpers::FindTypeModule(classIdentifiers, pThread, pdbImports, &trModule));

    // Buffers reused between iterations: the paths are rebuilt every time (FindType may modify them),
    // so only the capacity is reused.
    const size_t pathSize = classIdentifiers.size() + identifiers.size();
    std::vector<std::string> fullpath;
    fullpath.reserve(pathSize);
    std::vector<std::string> staticName;
    staticName.reserve(pathSize);

    bool trim = false;
    while (!classIdentifiers.empty())
    {
        if (trim)
        {
            classIdentifiers.pop_back();
        }

        fullpath.assign(classIdentifiers.cbegin(), classIdentifiers.cend());
        fullpath.insert(fullpath.end(), identifiers.cbegin(), identifiers.cbegin() + typeIdentifiersCount);

        // The trimmed class name can become empty. A single-identifier expression has no type
        // identifiers left to look up, so the empty path is skipped instead of being passed to FindType().
        if (fullpath.empty())
        {
            break;
        }

        int nextClassIdentifier = 0;
        ToRelease<ICorDebugType> trType;
        if (FAILED(
                EvalMetadataHelpers::FindType(fullpath, nextClassIdentifier, pThread, trModule, pdbImports, &trType)))
        {
            break;
        }

        assert(fullpath.size() <= static_cast<size_t>(std::numeric_limits<int>::max()));
        // The last identifier is a member name: look it up in the rest of the path or in the type itself.
        if (nextClassIdentifier < static_cast<int>(fullpath.size()))
        {
            // Look for non-static fields inside a static member.
            staticName.assign(fullpath.cbegin() + nextClassIdentifier, fullpath.cend());
            staticName.push_back(identifiers.back());
            if (SUCCEEDED(FollowIdentifiers(pThread, frameLevel, nullptr, trType, ValueKind::Static, staticName, 0,
                                            specifier, ppResult, pRealDisplayTypeName, pResultSetterData)))
            {
                return S_OK;
            }
        }
        else if (SUCCEEDED(FollowIdentifiers(pThread, frameLevel, nullptr, trType, ValueKind::Static, identifiers,
                                             typeIdentifiersCount, specifier, ppResult, pRealDisplayTypeName,
                                             pResultSetterData)))
        {
            return S_OK;
        }

        // Drop the last class component and retry with a shorter type name (the empty prefix is tried too).
        trim = true;
    }

    return E_FAIL;
}

} // unnamed namespace

HRESULT ResolveIdentifiers(ICorDebugThread *pThread, FrameLevel frameLevel, ICorDebugValue *pForcedThisValue,
                           Walkers::SetterData *pInputSetterData, std::vector<std::string> &identifiers,
                           FormatSpecifier specifier, ICorDebugValue **ppResultValue, std::string *pRealDisplayTypeName,
                           std::unique_ptr<Walkers::SetterData> *pResultSetterData, ICorDebugType **ppResultType)
{
    if (pForcedThisValue != nullptr && identifiers.empty())
    {
        pForcedThisValue->AddRef();
        *ppResultValue = pForcedThisValue;
        if (pInputSetterData != nullptr && pResultSetterData != nullptr)
        {
            *pResultSetterData = std::make_unique<Walkers::SetterData>(*pInputSetterData);
        }
        return S_OK;
    }
    else if (pForcedThisValue != nullptr)
    {
        return FollowIdentifiers(pThread, frameLevel, pForcedThisValue, nullptr, ValueKind::Variable, identifiers, 0,
                                 specifier, ppResultValue, pRealDisplayTypeName, pResultSetterData);
    }

    if (identifiers.empty())
    {
        return E_INVALIDARG;
    }

    HRESULT hr = S_OK;
    int nextIdentifier = 0;
    ToRelease<ICorDebugValue> trResolvedValue;
    ToRelease<ICorDebugValue> trThisValue;
    // Note, the reference must not be used after the type lookups below, which may modify `identifiers`.
    const std::string &firstIdentifier = identifiers.at(nextIdentifier);

    if (firstIdentifier == "$exception")
    {
        IfFailRet(pThread->GetCurrentException(&trResolvedValue));
        if (trResolvedValue == nullptr)
        {
            return E_FAIL;
        }
    }
    else if (firstIdentifier == "$pid")
    {
        ToRelease<ICorDebugProcess> trProcess;
        IfFailRet(pThread->GetProcess(&trProcess));
        DWORD processId = 0;
        IfFailRet(trProcess->GetID(&processId));

        ToRelease<ICorDebugEval> trEval;
        IfFailRet(pThread->CreateEval(&trEval));
        IfFailRet(trEval->CreateValue(ELEMENT_TYPE_U4, nullptr, &trResolvedValue));

#ifdef DEBUG_INTERNAL_TESTS
        uint32_t cbSize = 0;
        IfFailRet(trResolvedValue->GetSize(&cbSize));
        assert(cbSize == 4);
#endif // DEBUG_INTERNAL_TESTS

        ToRelease<ICorDebugGenericValue> trGenericValue;
        IfFailRet(
            trResolvedValue->QueryInterface(IID_ICorDebugGenericValue, reinterpret_cast<void **>(&trGenericValue)));
        IfFailRet(trGenericValue->SetValue(static_cast<void *>(&processId)));
    }
    else if (firstIdentifier == "$tid")
    {
        DWORD threadId = 0;
        IfFailRet(pThread->GetID(&threadId));

        ToRelease<ICorDebugEval> trEval;
        IfFailRet(pThread->CreateEval(&trEval));
        IfFailRet(trEval->CreateValue(ELEMENT_TYPE_U4, nullptr, &trResolvedValue));

#ifdef DEBUG_INTERNAL_TESTS
        uint32_t cbSize = 0;
        IfFailRet(trResolvedValue->GetSize(&cbSize));
        assert(cbSize == 4);
#endif // DEBUG_INTERNAL_TESTS

        ToRelease<ICorDebugGenericValue> trGenericValue;
        IfFailRet(
            trResolvedValue->QueryInterface(IID_ICorDebugGenericValue, reinterpret_cast<void **>(&trGenericValue)));
        IfFailRet(trGenericValue->SetValue(static_cast<void *>(&threadId)));
    }
    else
    {
        IfFailRet(Walkers::WalkStackVars(
            pThread, frameLevel, [&](const std::string &name, const Walkers::GetValueCallback &getValue) -> HRESULT
        {
            if (name == "this")
            {
                if (FAILED(getValue(&trThisValue, pRealDisplayTypeName)) || (trThisValue == nullptr))
                {
                    if (pRealDisplayTypeName != nullptr)
                    {
                        pRealDisplayTypeName->clear();
                    }
                    return S_OK;
                }

                if (name == firstIdentifier)
                {
                    return S_CAN_EXIT; // Fast way to exit from stack vars walk routine.
                }
            }
            else if (name == firstIdentifier)
            {
                if (FAILED(getValue(&trResolvedValue, pRealDisplayTypeName)) || (trResolvedValue == nullptr))
                {
                    if (pRealDisplayTypeName != nullptr)
                    {
                        pRealDisplayTypeName->clear();
                    }
                    return S_OK;
                }

                return S_CAN_EXIT; // Fast way to exit from stack vars walk routine.
            }

            return S_OK;
        }));
    }

    if ((trResolvedValue == nullptr) && (trThisValue != nullptr)) // check this/this.*
    {
        // Note, the "this" lookup works with a local copy of the start index, so a failed member lookup does not
        // change the index that the type lookups below start from.
        int nextThisIdentifier = nextIdentifier;
        if (firstIdentifier == "this")
        {
            nextThisIdentifier++; // skip the "this" identifier, since the value of "this" is in trThisValue
        }

        if (SUCCEEDED(FollowIdentifiers(pThread, frameLevel, trThisValue, nullptr, ValueKind::Variable, identifiers,
                                        nextThisIdentifier, specifier, &trResolvedValue, pRealDisplayTypeName,
                                        pResultSetterData)))
        {
            *ppResultValue = trResolvedValue.Detach();
            return S_OK;
        }
    }

    ValueKind valueKind = ValueKind::Variable;
    ToRelease<ICorDebugType> trType;

    if (trResolvedValue != nullptr)
    {
        nextIdentifier++;
        assert(identifiers.size() <= static_cast<size_t>(std::numeric_limits<int>::max()));
        if (nextIdentifier == static_cast<int>(identifiers.size()))
        {
            *ppResultValue = trResolvedValue.Detach();
            return S_OK;
        }
    }
    else
    {
        // Imports and aliases are required only by the type lookups below, so they are collected on demand.
        // The stack variable and the "this" member paths above do not need them.
        PDB::ImportsAndAliases pdbImports;
        EvalDebugInfoHelpers::GetImportsAndAliases(pThread, frameLevel, pdbImports);

        // check statics in nested classes
        ToRelease<ICorDebugFrame> trFrame;
        IfFailRet(GetFrameAt(pThread, frameLevel, &trFrame));
        if (trFrame == nullptr)
        {
            return E_FAIL;
        }

        std::string displayTypeName;
        EvalMetadataHelpers::GetFQDisplayRealCodeTypeName(trFrame, displayTypeName);

        if (SUCCEEDED(FollowNestedFindValue(pThread, frameLevel, displayTypeName, identifiers, specifier, pdbImports,
                                            &trResolvedValue, pRealDisplayTypeName, pResultSetterData)))
        {
            *ppResultValue = trResolvedValue.Detach();
            return S_OK;
        }

        if (ppResultType != nullptr &&
            SUCCEEDED(FollowNestedFindType(pThread, displayTypeName, pdbImports, identifiers, ppResultType)))
        {
            return S_OK;
        }

        IfFailRet(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, pThread, nullptr, pdbImports, &trType));

        // Identifiers resolved into a type, not a value. If the type could be the result, provide the type directly as
        // the result. This way the caller will know that there is no object instance here (it should operate with
        // static members/methods only).
        assert(identifiers.size() <= static_cast<size_t>(std::numeric_limits<int>::max()));
        if ((ppResultType != nullptr) && nextIdentifier == static_cast<int>(identifiers.size()))
        {
            *ppResultType = trType.Detach();
            return S_OK;
        }

        if (nextIdentifier == static_cast<int>(identifiers.size())) // no more identifiers to resolve into members
        {
            return E_INVALIDARG;
        }

        valueKind = ValueKind::Static;
    }

    ToRelease<ICorDebugValue> trResultValue;
    // Note, exactly one of trResolvedValue and trType is provided here, depending on the valueKind.
    IfFailRet(FollowIdentifiers(pThread, frameLevel, trResolvedValue, trType, valueKind, identifiers, nextIdentifier,
                                specifier, &trResultValue, pRealDisplayTypeName, pResultSetterData));

    *ppResultValue = trResultValue.Detach();
    return S_OK;
}

} // namespace DNCDbg::EvalResolver
