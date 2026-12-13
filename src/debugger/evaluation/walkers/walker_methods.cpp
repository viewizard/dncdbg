// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/walkers/walkers.h"
#include "metadata/enumerations.h"
#include "metadata/helpers.h"
#include "metadata/metadataname.h"
#include "metadata/sigparse.h"
#include "utils/hresult.h"
#include "utils/torelease.h"

namespace dncdbg::Walkers
{

namespace
{

constexpr WCHAR maxAsciiChar = 0x7F;

// Assigns the UTF-8 form of a metadata name to `nameUtf8`, reusing its storage.
// ASCII names, which are the vast majority, are narrowed in place, so no temporary string is created.
void AssignUtf8Name(const WCHAR *name, std::size_t length, std::string &nameUtf8)
{
    nameUtf8.resize(length);
    for (std::size_t i = 0; i < length; ++i)
    {
        if (name[i] > maxAsciiChar)
        {
            nameUtf8 = to_utf8(name);
            return;
        }
        nameUtf8.at(i) = static_cast<char>(name[i]);
    }
}

} // unnamed namespace

HRESULT WalkMethods(ICorDebugValue *pInputTypeValue, bool walkBaseType, const WalkMethodsCallback &cb)
{
    HRESULT hr = S_OK;
    ToRelease<ICorDebugValue2> trValue2;
    IfFailRet(pInputTypeValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trValue2)));
    ToRelease<ICorDebugType> trType;
    IfFailRet(trValue2->GetExactType(&trType));

    // The caller does not need the type the walk stops at, so the result type is not requested.
    return WalkMethods(trType, walkBaseType, nullptr, cb);
}

HRESULT WalkMethods(ICorDebugType *pInputType, bool walkBaseType, ICorDebugType **ppResultType,
                    const WalkMethodsCallback &cb)
{
    HRESULT hr = S_OK;
    pInputType->AddRef();
    ToRelease<ICorDebugType> trInputType(pInputType);

    // Generic parameters are collected for each type in the base chain, because a base type's VAR numbers
    // refer to its own type arguments, not to the type arguments of the derived type.
    // The vector is cleared and refilled for each type, keeping its storage.
    std::vector<SigElementType> genericTypeParameters;
    // Reused for every method to avoid allocating new containers and strings per method.
    // ParseMethodSig() clears both outputs before parsing, so no state leaks from the previous method.
    SigElementType returnElementType;
    std::vector<SigElementType> argElementTypes;
    std::string funcName;
    const auto assignFuncName = [&funcName](const WCHAR *name, std::size_t length)
    {
        AssignUtf8Name(name, length, funcName);
    };

    while (trInputType != nullptr)
    {
        ToRelease<ICorDebugClass> trClass;
        IfFailRet(trInputType->GetClass(&trClass));
        ToRelease<ICorDebugModule> trModule;
        IfFailRet(trClass->GetModule(&trModule));
        mdTypeDef currentTypeDef = mdTypeDefNil;
        IfFailRet(trClass->GetToken(&currentTypeDef));
        ToRelease<IMetaDataImport> trMDImport;
        IfFailRet(trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

        genericTypeParameters.clear();
        IfFailRet(MetadataHelpers::GetGenericTypeParameters(trInputType, genericTypeParameters));

        IfFailRet(MetadataEnumerations::ForEachMethod(trMDImport, currentTypeDef,
            [&](mdMethodDef methodDef) -> HRESULT
            {
                DWORD methodAttr = 0;
                PCCOR_SIGNATURE pSig = nullptr;
                ULONG cbSig = 0;
                const auto readMethodName = [&](WCHAR *buf, ULONG size, ULONG *pNeeded) -> HRESULT
                {
                    return trMDImport->GetMethodProps(methodDef, nullptr, buf, size, pNeeded,
                                                      &methodAttr, &pSig, &cbSig, nullptr, nullptr);
                };
                if (FAILED(MetadataName::ReadName(readMethodName, assignFuncName)))
                {
                    return S_OK;
                }

                uint32_t methodGenParamCount = 0;
                if (FAILED(ParseMethodSig(trMDImport, methodDef, pSig, pSig + cbSig, returnElementType,
                                          argElementTypes, false, &methodGenParamCount)) ||
                    FAILED(ApplyGenericTypeParameters(genericTypeParameters, returnElementType)))
                {
                    return S_OK; // Return success to continue walking.
                }

                for (auto &argType : argElementTypes)
                {
                    if (FAILED(ApplyGenericTypeParameters(genericTypeParameters, argType)))
                    {
                        return S_OK; // Return success to continue walking.
                    }
                }

                const bool isStatic = ((methodAttr & mdStatic) != 0U);

                const auto getFunction = [&](ICorDebugFunction **ppResultFunction) -> HRESULT
                {
                    return trModule->GetFunctionFromToken(methodDef, ppResultFunction);
                };

                return cb(isStatic, funcName, returnElementType, argElementTypes,
                          methodGenParamCount, getFunction);
            }));

        if (hr == S_CAN_EXIT)
        {
            if (ppResultType != nullptr)
            {
                *ppResultType = trInputType.Detach();
            }
            return S_OK;
        }

        ToRelease<ICorDebugType> trBaseType;
        if (walkBaseType &&
            SUCCEEDED(trInputType->GetBase(&trBaseType)) && trBaseType != nullptr)
        {
            trInputType = trBaseType.Detach();
        }
        else
        {
            trInputType.Free();
        }
    }

    return S_OK;
}

} // namespace dncdbg::Walkers
