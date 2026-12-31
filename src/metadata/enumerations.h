// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef METADATA_ENUMERATIONS_H
#define METADATA_ENUMERATIONS_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "utils/hresult.h"
#include "utils/utf.h"
#include <array>

namespace DNCDbg::MetadataEnumerations
{

// Number of metadata tokens fetched per enumeration call.
inline constexpr ULONG enumBatchSize = 64;
// Number of items fetched per enumeration call when only a few results are expected,
// for example, generic parameters and interface implementations.
inline constexpr ULONG enumSmallBatchSize = 8;

namespace Detail
{

// Generic driver for metadata enumerations.
// EnumFn is invoked as enumFn(HCORENUM *, Item *, ULONG batchSize, ULONG *pCount).
// Callbacks may return S_CAN_EXIT to stop the enumeration early.
// The metadata API signals the end of an enumeration with S_FALSE and an empty batch. S_FALSE is a success code,
// so the driver also checks the batch count. It stops when a call fails or returns no items,
// or when a callback fails or returns S_CAN_EXIT.
template <typename Item, ULONG BatchSize, typename Owner, typename EnumFn, typename Callback>
HRESULT ForEachEnum(Owner *pOwner, const EnumFn &enumFn, const Callback &cb)
{
    HRESULT hr = S_OK;
    ULONG count = 0;
    HCORENUM hEnum = nullptr;
    std::array<Item, BatchSize> items{};
    while (true)
    {
        hr = enumFn(&hEnum, items.data(), BatchSize, &count);
        if (FAILED(hr) || count == 0)
        {
            break;
        }

        for (ULONG i = 0; i < count; ++i)
        {
            hr = cb(items.at(i));
            if (FAILED(hr) || hr == S_CAN_EXIT)
            {
                pOwner->CloseEnum(hEnum);
                return hr;
            }
        }
    }
    pOwner->CloseEnum(hEnum);
    return FAILED(hr) ? hr : S_OK;
}

} // namespace Detail

template <typename Callback>
HRESULT ForEachField(IMetaDataImport *pMDImport, mdTypeDef typeDef, const Callback &cb)
{
    return Detail::ForEachEnum<mdFieldDef, enumBatchSize>(
        pMDImport, [&](HCORENUM *pEnum, mdFieldDef *pBuffer, ULONG batchSize, ULONG *pCount)
    { return pMDImport->EnumFields(pEnum, typeDef, pBuffer, batchSize, pCount); }, cb);
}

template <typename Callback>
HRESULT ForEachProperty(IMetaDataImport *pMDImport, mdTypeDef typeDef, const Callback &cb)
{
    return Detail::ForEachEnum<mdProperty, enumBatchSize>(
        pMDImport, [&](HCORENUM *pEnum, mdProperty *pBuffer, ULONG batchSize, ULONG *pCount)
    { return pMDImport->EnumProperties(pEnum, typeDef, pBuffer, batchSize, pCount); }, cb);
}

template <typename Callback>
HRESULT ForEachTypeDef(IMetaDataImport *pMDImport, const Callback &cb)
{
    return Detail::ForEachEnum<mdTypeDef, enumBatchSize>(
        pMDImport, [&](HCORENUM *pEnum, mdTypeDef *pBuffer, ULONG batchSize, ULONG *pCount)
    { return pMDImport->EnumTypeDefs(pEnum, pBuffer, batchSize, pCount); }, cb);
}

template <typename Callback>
HRESULT ForEachMethod(IMetaDataImport *pMDImport, mdTypeDef typeDef, const Callback &cb)
{
    return Detail::ForEachEnum<mdMethodDef, enumBatchSize>(
        pMDImport, [&](HCORENUM *pEnum, mdMethodDef *pBuffer, ULONG batchSize, ULONG *pCount)
    { return pMDImport->EnumMethods(pEnum, typeDef, pBuffer, batchSize, pCount); }, cb);
}

template <typename Callback>
HRESULT ForEachMethodWithName(IMetaDataImport *pMDImport, const WCHAR *pMethodName, mdTypeDef typeDef,
                              const Callback &cb)
{
    return Detail::ForEachEnum<mdMethodDef, enumSmallBatchSize>(
        pMDImport, [&](HCORENUM *pEnum, mdMethodDef *pBuffer, ULONG batchSize, ULONG *pCount)
    { return pMDImport->EnumMethodsWithName(pEnum, typeDef, pMethodName, pBuffer, batchSize, pCount); }, cb);
}

template <typename Callback>
HRESULT ForEachGenericParam(IMetaDataImport2 *pMDImport2, mdToken token, const Callback &cb)
{
    return Detail::ForEachEnum<mdGenericParam, enumSmallBatchSize>(
        pMDImport2, [&](HCORENUM *pEnum, mdGenericParam *pBuffer, ULONG batchSize, ULONG *pCount)
    { return pMDImport2->EnumGenericParams(pEnum, token, pBuffer, batchSize, pCount); }, cb);
}

template <typename Callback>
HRESULT ForEachInterfaceImpl(IMetaDataImport *pMDImport, mdTypeDef typeDef, const Callback &cb)
{
    return Detail::ForEachEnum<mdInterfaceImpl, enumSmallBatchSize>(
        pMDImport, [&](HCORENUM *pEnum, mdInterfaceImpl *pBuffer, ULONG batchSize, ULONG *pCount)
    { return pMDImport->EnumInterfaceImpls(pEnum, typeDef, pBuffer, batchSize, pCount); }, cb);
}

} // namespace DNCDbg::MetadataEnumerations

#endif // METADATA_ENUMERATIONS_H
