// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "utils/diagnostic_ipc.h"
#include <algorithm>
#include <cstring>

#ifdef FEATURE_PAL
#include <palrt.h> // S_OK, E_FAIL, FAILED, HRESULT_FROM_WIN32 (via pal.h chain)
#endif

namespace DNCDbg::DiagnosticIpc
{

namespace
{

// Wire magic: ASCII "DOTNET_IPC_V1" + '\0' (13 chars + NUL = magicSize bytes).
constexpr std::array<uint8_t, magicSize> magicFull{'D', 'O', 'T', 'N', 'E', 'T', '_',
                                                   'I', 'P', 'C', '_', 'V', '1', 0x00};

// Field offsets in the little-endian wire representation of IpcHeader.
constexpr size_t offsetSize = magicSize;                               // uint16_t size
constexpr size_t offsetCommandSet = offsetSize + sizeof(uint16_t);     // uint8_t commandSet
constexpr size_t offsetCommandId = offsetCommandSet + sizeof(uint8_t); // uint8_t commandId
constexpr size_t offsetReserved = offsetCommandId + sizeof(uint8_t);   // uint16_t reserved

static_assert(offsetReserved + sizeof(uint16_t) == headerSize, "Unexpected wire header layout");

// Bit shifts for the individual bytes of little-endian 16- and 32-bit fields.
constexpr uint32_t byteShiftLow = 8U;
constexpr uint32_t byteShiftMid = 16U;
constexpr uint32_t byteShiftHigh = 24U;

// Mask to extract the low byte of a multi-byte little-endian field.
constexpr uint32_t byteMask = 0xFFU;

} // unnamed namespace

// Fills `outHeader` for a payload-less command request: wire magic, total size
// equal to the header size, given command set / command id, reserved = 0.
void MakeRequestHeader(uint8_t commandSet, uint8_t commandId, IpcHeader &outHeader)
{
    // Assigns the fixed-size magic array directly, without iterator-based copying.
    outHeader.magic = magicFull;
    outHeader.size = static_cast<uint16_t>(headerSize);
    outHeader.commandSet = commandSet;
    outHeader.commandId = commandId;
    outHeader.reserved = 0;
}

// Serializes `header` into `out` byte-by-byte with explicit little-endian
// encoding; the struct must never be memcpy'ed to the wire (padding and
// host endianness pitfalls).
void SerializeHeader(const IpcHeader &header, std::array<uint8_t, headerSize> &out)
{
    std::copy(header.magic.cbegin(), header.magic.cend(), out.begin());

    uint8_t *pBytes = out.data();
    pBytes[offsetSize] = static_cast<uint8_t>(static_cast<uint32_t>(header.size) & byteMask);
    pBytes[offsetSize + 1] = static_cast<uint8_t>((static_cast<uint32_t>(header.size) >> byteShiftLow) & byteMask);
    pBytes[offsetCommandSet] = header.commandSet;
    pBytes[offsetCommandId] = header.commandId;
    pBytes[offsetReserved] = static_cast<uint8_t>(static_cast<uint32_t>(header.reserved) & byteMask);
    pBytes[offsetReserved + 1] =
        static_cast<uint8_t>((static_cast<uint32_t>(header.reserved) >> byteShiftLow) & byteMask);
}

// Decodes a little-endian wire header from `bytes` and validates it:
// - the magic must match "DOTNET_IPC_V1" + '\0';
// - the total size field must not be smaller than the header itself
//   (`size` counts header + payload).
// Returns S_OK or DS_IPC_E_BAD_ENCODING. On success `outHeader` holds the
// decoded fields and `outPayloadSize` holds the payload size
// (header.size - headerSize, can be 0 for payload-less responses).
HRESULT DecodeResponseHeader(const std::array<uint8_t, headerSize> &bytes, IpcHeader &outHeader, size_t &outPayloadSize)
{
    outPayloadSize = 0;

    const uint8_t *pBytes = bytes.data();

    // Validate the frame against the receive buffer itself, before decoding
    // anything into `outHeader`: a malformed frame must not leave partially
    // decoded fields behind for the caller.
    if (std::memcmp(pBytes, magicFull.data(), magicSize) != 0)
    {
        return DS_IPC_E_BAD_ENCODING;
    }

    const size_t totalSize =
        static_cast<size_t>(pBytes[offsetSize]) | (static_cast<size_t>(pBytes[offsetSize + 1]) << byteShiftLow);

    if (totalSize < headerSize)
    {
        return DS_IPC_E_BAD_ENCODING;
    }

    // The magic has just been verified to equal magicFull, so the constant is
    // assigned instead of copying those bytes out of the receive buffer.
    outHeader.magic = magicFull;
    outHeader.size = static_cast<uint16_t>(totalSize);
    outHeader.commandSet = pBytes[offsetCommandSet];
    outHeader.commandId = pBytes[offsetCommandId];
    outHeader.reserved = static_cast<uint16_t>(static_cast<uint32_t>(pBytes[offsetReserved]) |
                                               (static_cast<uint32_t>(pBytes[offsetReserved + 1]) << byteShiftLow));

    outPayloadSize = totalSize - headerSize;
    return S_OK;
}

// Decodes a little-endian int32_t value (server HRESULT in an error response
// payload). HRESULT is a 4-byte signed type in .NET; rely on that.
int32_t DecodeInt32LE(const uint8_t *pData)
{
    const uint32_t value = static_cast<uint32_t>(pData[0]) |
                           (static_cast<uint32_t>(pData[1]) << byteShiftLow) |
                           (static_cast<uint32_t>(pData[2]) << byteShiftMid) |
                           (static_cast<uint32_t>(pData[3]) << byteShiftHigh);

    return static_cast<int32_t>(value);
}

} // namespace DNCDbg::DiagnosticIpc
