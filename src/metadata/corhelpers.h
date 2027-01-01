// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Licensed to the .NET Foundation under one or more agreements.
// The .NET Foundation licenses this file to you under the MIT license.
// See the LICENSE file in the project root for more information.

#ifndef METADATA_CORHELPERS_H
#define METADATA_CORHELPERS_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "utils/hresult.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace DNCDbg
{

// Checks that the signature pointer `pSig` has bytes left in the buffer that ends at `pSigEnd`, and returns
// META_E_BAD_SIGNATURE when there is nothing left to read. The readers below call it before they read the
// first byte of a value.
inline HRESULT CheckBounds(PCCOR_SIGNATURE pSig, PCCOR_SIGNATURE pSigEnd)
{
    if (pSig >= pSigEnd)
    {
        return META_E_BAD_SIGNATURE;
    }
    return S_OK;
}

// Advances the signature pointer past one byte that the caller does not need. The byte is not interpreted, so a
// byte that starts a compressed value elsewhere is skipped as a single byte.
inline HRESULT CorSigUncompressSkipOneByte_EndPtr(PCCOR_SIGNATURE &pSig, PCCOR_SIGNATURE pSigEnd)
{
    HRESULT hr = S_OK;
    IfFailRet(CheckBounds(pSig, pSigEnd));

    pSig++;
    return S_OK;
}

// Reads the calling convention of a method or field signature into `convOut` and advances the signature
// pointer. The calling convention is stored as a plain byte and not as a compressed value, so the whole byte
// is the value.
inline HRESULT CorSigUncompressCallingConv_EndPtr(PCCOR_SIGNATURE &pSig, PCCOR_SIGNATURE pSigEnd, ULONG &convOut)
{
    HRESULT hr = S_OK;
    IfFailRet(CheckBounds(pSig, pSigEnd));

    // Read the calling convention flags as a single byte
    convOut = static_cast<ULONG>(*pSig);
    pSig++;

    return S_OK;
}

// Based on diagnostics/src/shared/inc/corhlprpriv.h `CorSigUncompressData_EndPtr()`.
// Reads a compressed unsigned integer (ECMA-335 II.23.2) into `dataOut` and advances the signature pointer
// past the bytes that encode the value.
inline HRESULT CorSigUncompressData_EndPtr(PCCOR_SIGNATURE &pSig, PCCOR_SIGNATURE pSigEnd, DWORD &dataOut)
{
    HRESULT hr = S_OK;
    IfFailRet(CheckBounds(pSig, pSigEnd));

    // Fast path: any compressed value below 0x80 is stored as a single byte, which is the most
    // common case in signatures (generic parameter numbers, counts, ranks and so on).
    constexpr DWORD oneByteValueLimit = 0x80U;
    const auto firstByte = static_cast<DWORD>(*pSig);
    if (firstByte < oneByteValueLimit)
    {
        dataOut = firstByte;
        pSig++;
        return S_OK;
    }

    // Compressed integer cannot be bigger than 4 bytes
    const auto dwDataSize = static_cast<DWORD>(std::min<std::ptrdiff_t>(4, pSigEnd - pSig));

    ULONG cbDataOutLength = 0;
    IfFailRet(CorSigUncompressData(pSig, dwDataSize, &dataOut, &cbDataOutLength));
    pSig += cbDataOutLength;

    return S_OK;
}

// Based on diagnostics/src/shared/inc/corhlprpriv.h `CorSigUncompressElementType_EndPtr()`.
// Reads the element type byte of a signature into `typeOut` and advances the signature pointer by one byte. A byte
// that is neither a base element type (below ELEMENT_TYPE_MAX, the first invalid element type) nor a modifier
// element type (up to ELEMENT_TYPE_PINNED) is rejected, since casting it to the CorElementType enumeration is
// undefined behavior.
inline HRESULT CorSigUncompressElementType_EndPtr(PCCOR_SIGNATURE &pSig, PCCOR_SIGNATURE pSigEnd,
                                                  CorElementType &typeOut)
{
    HRESULT hr = S_OK;
    IfFailRet(CheckBounds(pSig, pSigEnd));

    // Read the element type as a single byte.
    const uint8_t elemType = *pSig;
    if ((elemType >= static_cast<uint8_t>(ELEMENT_TYPE_MAX) &&
         elemType < static_cast<uint8_t>(ELEMENT_TYPE_MODIFIER)) ||
        elemType > static_cast<uint8_t>(ELEMENT_TYPE_PINNED))
    {
        return E_INVALIDARG;
    }

    typeOut = static_cast<CorElementType>(elemType);
    pSig++;

    return S_OK;
}

// Based on diagnostics/src/shared/inc/corhlprpriv.h `CorSigUncompressToken_EndPtr()`.
// Reads a compressed type token into `tokenOut` and advances the signature pointer past the bytes that encode
// the token.
inline HRESULT CorSigUncompressToken_EndPtr(PCCOR_SIGNATURE &pSig, PCCOR_SIGNATURE pSigEnd, mdToken &tokenOut)
{
    HRESULT hr = S_OK;
    IfFailRet(CheckBounds(pSig, pSigEnd));

    // Compressed token cannot be bigger than 4 bytes
    const auto dwDataSize = static_cast<DWORD>(std::min<std::ptrdiff_t>(4, pSigEnd - pSig));

    uint32_t cbTokenOutLength = 0;
    IfFailRet(CorSigUncompressToken(pSig, dwDataSize, &tokenOut, &cbTokenOutLength));
    pSig += cbTokenOutLength;

    return S_OK;
}

// Reads a compressed signed integer (ECMA-335 II.23.2) into `intOut` and advances the signature pointer past
// the bytes that encode the value. The reader follows `CorSigUncompressSignedInt()` from cor.h, but reports
// META_E_BAD_SIGNATURE when the value does not fit the buffer instead of reading behind its end.
inline HRESULT CorSigUncompressSignedInt_EndPtr(PCCOR_SIGNATURE &pSig, PCCOR_SIGNATURE pSigEnd, int &intOut)
{
    HRESULT hr = S_OK;
    IfFailRet(CheckBounds(pSig, pSigEnd));

    ULONG dataLength = 0;
    ULONG value = 0;

    // Fast path: any compressed value below 0x80 is stored as a single byte.
    constexpr ULONG oneByteValueLimit = 0x80U;
    const auto firstByte = static_cast<ULONG>(*pSig);
    if (firstByte < oneByteValueLimit)
    {
        value = firstByte;
        dataLength = 1;
        pSig++;
    }
    else
    {
        // Compressed integer cannot be bigger than 4 bytes
        const auto dataSize = static_cast<DWORD>(std::min<std::ptrdiff_t>(4, pSigEnd - pSig));

        IfFailRet(CorSigUncompressData(pSig, dataSize, &value, &dataLength));
        pSig += dataLength;
    }

    // The lowest bit holds the sign, the remaining bits hold the magnitude.
    const ULONG signBit = value & 0x1U;
    value = value >> 1U;
    if (signBit != 0U)
    {
        if (dataLength == 1)
        {
            value |= SIGN_MASK_ONEBYTE;
        }
        else if (dataLength == 2)
        {
            value |= SIGN_MASK_TWOBYTE;
        }
        else
        {
            value |= SIGN_MASK_FOURBYTE;
        }
    }

    intOut = static_cast<int>(value);
    return S_OK;
}

} // namespace DNCDbg

#endif // METADATA_CORHELPERS_H
