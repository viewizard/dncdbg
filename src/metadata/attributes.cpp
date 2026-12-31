// Copyright (c) 2022-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "metadata/attributes.h"
#include "metadata/helpers.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>

namespace DNCDbg
{

namespace
{

// Calls `cb(displayAttrName, pBlob, cbBlob)` for each custom attribute of `tok` until the callback returns true.
template <typename Callback>
bool ForEachAttribute(IMetaDataImport *pMDImport, mdToken tok, const Callback &cb)
{
    // Number of custom attribute tokens fetched per enumeration call.
    constexpr ULONG enumBatchSize = 8;

    HCORENUM hEnum = nullptr;
    std::array<mdCustomAttribute, enumBatchSize> customAttrs{};
    std::string displayAttrName; // Reused between iterations to avoid repeated allocations.
    HRESULT hr = S_OK;
    ULONG numAttributes = 0;
    while (SUCCEEDED(hr = pMDImport->EnumCustomAttributes(&hEnum, tok, 0, customAttrs.data(), enumBatchSize,
                                                          &numAttributes)) &&
           numAttributes != 0)
    {
        for (ULONG i = 0; i < numAttributes; ++i)
        {
            mdToken attrToken = mdTokenNil;
            void const *pBlob = nullptr;
            ULONG cbBlob = 0;
            if (FAILED(pMDImport->GetCustomAttributeProps(customAttrs.at(i), nullptr, &attrToken, &pBlob, &cbBlob)) ||
                FAILED(MetadataHelpers::GetFQDisplayNameForToken(attrToken, pMDImport, displayAttrName, nullptr)))
            {
                continue;
            }

            if (cb(displayAttrName, pBlob, cbBlob))
            {
                pMDImport->CloseEnum(hEnum);
                return true;
            }
        }
    }
    pMDImport->CloseEnum(hEnum);
    return false;
}

// Returns the number of bytes between the cursor and the end of the blob, or 0 if the cursor is already past the end.
inline size_t RemainingBytes(const uint8_t *pCursor, const uint8_t *pEnd)
{
    return (pCursor <= pEnd) ? static_cast<size_t>(pEnd - pCursor) : 0;
}

bool UncompressUint(const uint8_t *&pBlob, const uint8_t *pEnd, uint32_t &length)
{
    // ECMA-335 compressed unsigned integer encoding constants (II.23.2)
    constexpr uint8_t compressedUint1ByteMask = 0x80;
    constexpr uint8_t compressedUint2ByteMask = 0xC0;
    constexpr uint8_t compressedUint2ByteMarker = 0x80;
    constexpr uint8_t compressedUint2ByteBitsMask = 0x3F;
    constexpr uint8_t compressedUint4ByteMask = 0xE0;
    constexpr uint8_t compressedUint4ByteMarker = 0xC0;
    constexpr uint8_t compressedUint4ByteBitsMask = 0x1F;
    constexpr uint8_t bitShift1Byte = 8;
    constexpr uint8_t bitShift2Bytes = 16;
    constexpr uint8_t bitShift3Bytes = 24;
    // The string encoding (II.23.3) encodes a null string as 0xFF in place of the compressed length. The length is
    // reported as a value that no blob can hold, so the string readers reject a null string.
    constexpr uint8_t compressedUintSentinelMarker = 0xFF;
    constexpr uint32_t compressedUintSentinelValue = 0xFFFFFFFF;

    if (pBlob >= pEnd)
    {
        return false;
    }

    const uint8_t b1 = *pBlob++;
    if (b1 == compressedUintSentinelMarker)
    {
        length = compressedUintSentinelValue;
        return true;
    }
    if ((b1 & compressedUint1ByteMask) == 0)
    {
        length = b1;
        return true;
    }

    if (pBlob >= pEnd)
    {
        return false;
    }
    const uint8_t b2 = *pBlob++;
    if ((b1 & compressedUint2ByteMask) == compressedUint2ByteMarker)
    {
        length = (static_cast<uint32_t>(b1 & compressedUint2ByteBitsMask) << bitShift1Byte) | b2;
        return true;
    }

    if (RemainingBytes(pBlob, pEnd) < 2)
    {
        return false;
    }
    const uint8_t b3 = *pBlob++;
    const uint8_t b4 = *pBlob++;
    if ((b1 & compressedUint4ByteMask) == compressedUint4ByteMarker)
    {
        length = (static_cast<uint32_t>(b1 & compressedUint4ByteBitsMask) << bitShift3Bytes) |
                 (static_cast<uint32_t>(b2) << bitShift2Bytes) |
                 (static_cast<uint32_t>(b3) << bitShift1Byte) |
                 b4;
        return true;
    }

    return false;
}

bool ReadString(const uint8_t **ppCursor, const uint8_t *pEnd, std::string_view &result)
{
    uint32_t size = 0;
    if (!UncompressUint(*ppCursor, pEnd, size))
    {
        return false;
    }

    // Ensure there are enough bytes for the string. Compare distances instead of forming a pointer
    // past the end, which would be undefined behavior.
    if (*ppCursor > pEnd || RemainingBytes(*ppCursor, pEnd) < size)
    {
        return false;
    }

    result = std::string_view(reinterpret_cast<const char *>(*ppCursor), size);
    *ppCursor += size;

    return true;
}

// Ensures the blob begins with the standard custom attribute prolog 0x0001 and advances
// the cursor past it. Metadata blobs are always little-endian, so the prolog is stored
// as the two bytes {0x01, 0x00}; checking the bytes directly avoids endianness and
// alignment issues.
bool SkipBlobProlog(const uint8_t **ppCursor, const uint8_t *pEnd)
{
    const uint8_t *pCursor = *ppCursor;
    // Ensure there are enough bytes for the prolog before accessing it.
    if (RemainingBytes(pCursor, pEnd) < sizeof(uint16_t))
    {
        return false;
    }

    if (pCursor[0] != 0x01 || pCursor[1] != 0x00)
    {
        return false;
    }

    *ppCursor = pCursor + sizeof(uint16_t);
    return true;
}

// Reads a 2-byte little-endian value (for example, the named arguments count) and
// advances the cursor past it.
bool ReadUInt16LE(const uint8_t **ppCursor, const uint8_t *pEnd, uint16_t &value)
{
    // Metadata blobs are always little-endian, so the low byte comes first.
    constexpr uint8_t bitShift1Byte = 8;

    const uint8_t *pCursor = *ppCursor;
    // Ensure there are enough bytes remaining before accessing them.
    if (RemainingBytes(pCursor, pEnd) < sizeof(uint16_t))
    {
        return false;
    }

    value =
        static_cast<uint16_t>(pCursor[0]) | static_cast<uint16_t>(static_cast<uint16_t>(pCursor[1]) << bitShift1Byte);
    *ppCursor = pCursor + sizeof(uint16_t);
    return true;
}

} // unnamed namespace

bool HasAttribute(IMetaDataImport *pMDImport, mdToken tok, const WSTRING &attrName)
{
    // Note, in case the attribute is not found, GetCustomAttributeByName() returns S_FALSE or an error code.
    return S_OK == pMDImport->GetCustomAttributeByName(tok, attrName.c_str(), nullptr, nullptr);
}

bool HasAttribute(IMetaDataImport *pMDImport, mdToken tok, const std::vector<WSTRING> &attrNames)
{
    return std::any_of(attrNames.cbegin(), attrNames.cend(),
                       [&](const WSTRING &name) { return HasAttribute(pMDImport, tok, name); });
}

bool HasAttribute(IMetaDataImport *pMDImport, mdToken tok, const WSTRING &attrName, std::string &attrText)
{
    attrText.clear();

    const void *pBlob = nullptr;
    ULONG cbBlob = 0;
    // Note, in case the attribute is not found, GetCustomAttributeByName() returns S_FALSE or an error code.
    if (S_OK != pMDImport->GetCustomAttributeByName(tok, attrName.c_str(), &pBlob, &cbBlob))
    {
        return false;
    }

    const auto *pCursor = static_cast<const uint8_t *>(pBlob);
    PCCOR_SIGNATURE pEnd = pCursor + cbBlob;

    // For an attribute with a single string argument, the blob format is:
    // 2 bytes - blob prolog 0x0001
    // 1-4 bytes - text string length (compressed unsigned integer)
    // N bytes - text string data (UTF-8)
    if (!SkipBlobProlog(&pCursor, pEnd))
    {
        return false;
    }

    std::string_view text;
    if (!ReadString(&pCursor, pEnd, text))
    {
        return false;
    }

    attrText = text;
    return true;
}

DebuggerBrowsableState GetDebuggerBrowsableAttributeState(IMetaDataImport *pMDImport, mdToken tok)
{
    // https://docs.microsoft.com/en-us/dotnet/api/system.diagnostics.debuggerbrowsableattribute
    // Determines if and how a member is displayed in the debugger variable windows.

    const void *pBlob = nullptr;
    ULONG cbBlob = 0;
    if (S_OK !=
        pMDImport->GetCustomAttributeByName(tok, DebuggerAttribute::GetDebuggerBrowsable().c_str(), &pBlob, &cbBlob))
    {
        return DebuggerBrowsableState::Collapsed;
    }

    // In case of DebuggerBrowsableAttribute, blob size must be 8 bytes:
    // 2 bytes - blob prolog 0x0001
    // 4 bytes - data (DebuggerBrowsableState), a C# enum with the default int underlying type
    // 2 bytes - named arguments count (0, since the attribute has no named arguments)
    constexpr ULONG debuggerBrowsableAttributeBlobSize = 8;
    if (cbBlob != debuggerBrowsableAttributeBlobSize)
    {
        return DebuggerBrowsableState::Collapsed;
    }

    const auto *pCursor = static_cast<const uint8_t *>(pBlob);
    const uint8_t *pEnd = pCursor + cbBlob;
    if (!SkipBlobProlog(&pCursor, pEnd))
    {
        return DebuggerBrowsableState::Collapsed;
    }

    // Read the 4-byte data value in little-endian order, since metadata blobs are
    // always little-endian regardless of the host platform byte order.
    const uint32_t data = static_cast<uint32_t>(pCursor[0]) |
                          static_cast<uint32_t>(pCursor[1]) << 8U |
                          static_cast<uint32_t>(pCursor[2]) << 16U |
                          static_cast<uint32_t>(pCursor[3]) << 24U;

    return static_cast<DebuggerBrowsableState>(data);
}

bool HasDebuggerAttribute(IMetaDataImport *pMDImport, mdToken tok, std::string_view attrName, std::string &output)
{
    assert(attrName == DebuggerAttribute::TypeProxy || attrName == DebuggerAttribute::Display);

    output.clear();

    return ForEachAttribute(pMDImport, tok,
                            [&](const std::string &displayAttrName, const void *pBlob, ULONG cbBlob) -> bool
    {
        if (displayAttrName != attrName)
        {
            return false;
        }

        const auto *pCursor = static_cast<const uint8_t *>(pBlob);
        PCCOR_SIGNATURE pEnd = pCursor + cbBlob;

        // In case of DebuggerTypeProxyAttribute and DebuggerDisplayAttribute, blob format is:
        // 2 bytes - blob prolog 0x0001
        // 1-4 bytes - text string length (compressed unsigned integer)
        // N bytes - text string data (UTF-8)
        // 2 bytes - named arguments count
        // ... named arguments are not provided in this case
        if (!SkipBlobProlog(&pCursor, pEnd))
        {
            return false;
        }

        std::string_view text;
        if (!ReadString(&pCursor, pEnd, text))
        {
            return false;
        }

        uint16_t namedArguments = 0;
        if (!ReadUInt16LE(&pCursor, pEnd, namedArguments) || namedArguments != 0)
        {
            return false;
        }

        output = text;
        return true;
    });
}

bool HasAssemblyDebuggerAttribute(IMetaDataImport *pMDImport, mdToken tok, std::string_view attrName,
                                  const std::string &detectTypeName, std::string &output)
{
    assert(attrName == DebuggerAttribute::TypeProxy || attrName == DebuggerAttribute::Display);

    output.clear();

    return ForEachAttribute(pMDImport, tok,
                            [&](const std::string &displayAttrName, const void *pBlob, ULONG cbBlob) -> bool
    {
        if (displayAttrName != attrName)
        {
            return false;
        }

        const auto *pCursor = static_cast<const uint8_t *>(pBlob);
        PCCOR_SIGNATURE pEnd = pCursor + cbBlob;
        // clang-format off
        // In case of DebuggerTypeProxyAttribute and DebuggerDisplayAttribute with named arguments, blob format is:
        // 2 bytes - blob prolog 0x0001
        // 1-4 bytes - text string length (compressed unsigned integer)
        // N bytes - text string data (UTF-8)
        // 2 bytes - named arguments count
        // For each named argument:
        //   1 byte - CorSerializationType (SERIALIZATION_TYPE_FIELD, SERIALIZATION_TYPE_PROPERTY)
        //   1 byte - CorSerializationType (SERIALIZATION_TYPE_STRING for TargetTypeName, SERIALIZATION_TYPE_TYPE for Target)
        //   1-4 bytes - argument name length (compressed unsigned integer)
        //   K bytes - argument name string data (UTF-8)
        //   1-4 bytes - argument value length (compressed unsigned integer)
        //   M bytes - argument value string data (UTF-8)
        // clang-format on
        if (!SkipBlobProlog(&pCursor, pEnd))
        {
            return false;
        }

        std::string_view text;
        if (!ReadString(&pCursor, pEnd, text))
        {
            return false;
        }

        uint16_t namedArguments = 0;
        if (!ReadUInt16LE(&pCursor, pEnd, namedArguments) || namedArguments != 1)
        {
            return false;
        }

        // Ensure there are enough bytes remaining.
        if (RemainingBytes(pCursor, pEnd) < sizeof(uint8_t))
        {
            return false;
        }

        if (pCursor[0] != SERIALIZATION_TYPE_FIELD && pCursor[0] != SERIALIZATION_TYPE_PROPERTY)
        {
            return false;
        }
        pCursor += sizeof(uint8_t);

        // Ensure there are enough bytes remaining.
        if (RemainingBytes(pCursor, pEnd) < sizeof(uint8_t))
        {
            return false;
        }

        const auto sType = static_cast<CorSerializationType>(pCursor[0]);
        if (sType != SERIALIZATION_TYPE_STRING && sType != SERIALIZATION_TYPE_TYPE)
        {
            return false;
        }
        pCursor += sizeof(uint8_t);

        std::string_view argumentName;
        if (!ReadString(&pCursor, pEnd, argumentName))
        {
            return false;
        }

        if ((sType == SERIALIZATION_TYPE_STRING && argumentName != "TargetTypeName") ||
            (sType == SERIALIZATION_TYPE_TYPE && argumentName != "Target"))
        {
            return false;
        }

        std::string_view argumentValue;
        if (!ReadString(&pCursor, pEnd, argumentValue))
        {
            return false;
        }

        if (detectTypeName != argumentValue)
        {
            return false;
        }

        output = text;
        return true;
    });
}

} // namespace DNCDbg
