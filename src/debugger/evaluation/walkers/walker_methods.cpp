// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/walkers/walkers.h"
#include "metadata/enumerations.h"
#include "metadata/helpers.h"
#include "metadata/metadataname.h"
#include "metadata/sigparse.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include <utility>

namespace DNCDbg::Walkers
{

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
    const auto assignFuncName = [&funcName](const WCHAR *pName, size_t length)
    {
        AssignUtf8Name(WSTRING_VIEW(pName, length), funcName);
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

        IfFailRet(MetadataEnumerations::ForEachMethod(trMDImport, currentTypeDef, [&](mdMethodDef methodDef) -> HRESULT
        {
            DWORD methodAttr = 0;
            PCCOR_SIGNATURE pSig = nullptr;
            ULONG cbSig = 0;
            const auto readMethodName = [&](WCHAR *pBuffer, ULONG size, ULONG *pNeeded) -> HRESULT
            {
                return trMDImport->GetMethodProps(methodDef, nullptr, pBuffer, size, pNeeded, &methodAttr, &pSig,
                                                  &cbSig, nullptr, nullptr);
            };
            if (FAILED(MetadataName::ReadName(readMethodName, assignFuncName)))
            {
                return S_OK; // Return success to continue walking.
            }

            // The signature provides the return type and the parameters, so a method without one is skipped.
            if (pSig == nullptr || cbSig == 0)
            {
                return S_OK; // Return success to continue walking.
            }

            uint32_t methodGenParamCount = 0;
            if (FAILED(ParseMethodSig(trMDImport, methodDef, pSig, pSig + cbSig, returnElementType, argElementTypes,
                                      false, &methodGenParamCount)) ||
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

            return cb(isStatic, funcName, returnElementType, argElementTypes, methodGenParamCount, getFunction);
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
        if (walkBaseType && SUCCEEDED(trInputType->GetBase(&trBaseType)) && trBaseType != nullptr)
        {
            trInputType = std::move(trBaseType);
        }
        else
        {
            trInputType.Free();
        }
    }

    return S_OK;
}

} // namespace DNCDbg::Walkers
