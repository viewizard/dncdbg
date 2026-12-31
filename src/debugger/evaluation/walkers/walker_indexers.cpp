// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/walkers/walkers.h"
#include "metadata/enumerations.h"
#include "metadata/helpers.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include <utility>

namespace DNCDbg::Walkers
{

HRESULT WalkIndexers(ICorDebugType *pInputType, const WalkIndexersCallback &cb)
{
    HRESULT hr = S_OK;
    pInputType->AddRef();
    ToRelease<ICorDebugType> trInputType(pInputType);

    // Generic parameters are collected for each type in the base chain, because a base type's VAR numbers
    // refer to its own type arguments, not to the type arguments of the derived type.
    // The vector is cleared and refilled for each type, keeping its storage.
    std::vector<SigElementType> genericTypeParameters;
    // Reused for every property to avoid allocating new containers per property.
    // ParseMethodSig() clears both outputs before parsing, so no state leaks from the previous property.
    SigElementType returnElementType;
    std::vector<SigElementType> argElementTypes;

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

        IfFailRet(MetadataEnumerations::ForEachProperty(trMDImport, currentTypeDef,
                                                        [&](mdProperty propertyDef) -> HRESULT
        {
            mdMethodDef mdGetter = mdMethodDefNil;
            if (FAILED(trMDImport->GetPropertyProps(propertyDef, nullptr, nullptr, 0, nullptr, nullptr, nullptr,
                                                    nullptr, nullptr, nullptr, nullptr, nullptr, &mdGetter, nullptr, 0,
                                                    nullptr)))
            {
                return S_OK; // Return success to continue walking.
            }

            // A property without a getter has nothing to read, so it is not an indexer.
            if (mdGetter == mdMethodDefNil)
            {
                return S_OK; // Return success to continue walking.
            }

            DWORD getterAttr = 0;
            PCCOR_SIGNATURE pSig = nullptr;
            ULONG cbSig = 0;
            // The signature provides the parameters of the indexer, so a getter without one is skipped.
            if (FAILED(trMDImport->GetMethodProps(mdGetter, nullptr, nullptr, 0, nullptr, &getterAttr, &pSig, &cbSig,
                                                  nullptr, nullptr)) ||
                pSig == nullptr ||
                cbSig == 0)
            {
                return S_OK; // Return success to continue walking.
            }

            // Note, indexers cannot be static in C#.
            if ((getterAttr & mdStatic) != 0U)
            {
                return S_OK; // Return success to continue walking.
            }

            // A bit hacky, but a fast way to detect an indexer:
            // an instance property getter that takes arguments is an indexer for sure.
            uint32_t argCount = 0;
            if (FAILED(GetMethodArgCount(pSig, pSig + cbSig, argCount)) || argCount == 0)
            {
                return S_OK; // Return success to continue walking.
            }

            if (FAILED(ParseMethodSig(trMDImport, mdGetter, pSig, pSig + cbSig, returnElementType, argElementTypes,
                                      false, nullptr)))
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

            const auto getFunction = [&](ICorDebugFunction **ppResultFunction) -> HRESULT
            {
                return trModule->GetFunctionFromToken(mdGetter, ppResultFunction);
            };

            return cb(argElementTypes, getFunction);
        }));
        if (hr == S_CAN_EXIT)
        {
            return S_CAN_EXIT;
        }

        ToRelease<ICorDebugType> trBaseType;
        if (SUCCEEDED(trInputType->GetBase(&trBaseType)) && trBaseType != nullptr)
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
