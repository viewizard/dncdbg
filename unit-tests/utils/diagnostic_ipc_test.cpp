// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Platform-neutral part of the Diagnostic IPC transport (utils/diagnostic_ipc.cpp): request header
// construction, little-endian serialization, response header validation and int32 decoding.
// Built on all platforms.

#include "utils/diagnostic_ipc.h"
#include <algorithm>
#include <gtest/gtest.h>
#include <limits>

#ifndef _WIN32
#include <palrt.h> // S_OK for the HRESULT checks (the Windows build gets it from winerror.h)
#endif

namespace
{

namespace ipc = DNCDbg::DiagnosticIpc;

using WireBytes = std::array<uint8_t, ipc::headerSize>;

// Wire magic: "DOTNET_IPC_V1" followed by a NUL byte.
constexpr std::array<uint8_t, ipc::magicSize> expectedMagic{'D', 'O', 'T', 'N', 'E', 'T', '_',
                                                            'I', 'P', 'C', '_', 'V', '1', 0x00};

// Byte offsets of the header fields on the wire, written out independently of the implementation.
constexpr size_t sizeOffset = 14;
constexpr size_t commandSetOffset = 16;
constexpr size_t commandIdOffset = 17;
constexpr size_t reservedOffset = 18;

// The bits of a byte in the little-endian serialization of a multi-byte field: the mask of a byte and the shift of
// the second, third and fourth byte of the value.
constexpr uint32_t byteMask = 0xFFU;
constexpr uint32_t secondByteShift = 8U;
constexpr uint32_t thirdByteShift = 16U;
constexpr uint32_t fourthByteShift = 24U;

// The payload size that the tests store in the output before the call: DecodeResponseHeader() must overwrite it
// with the size of the payload of the response, or with zero when it rejects the header.
constexpr size_t sentinelPayloadSize = 99;

// Builds a complete wire header from raw field values, as a server would send it.
WireBytes MakeWireBytes(uint16_t size, uint8_t commandSet, uint8_t commandId, uint16_t reserved)
{
    WireBytes bytes{};
    std::copy(expectedMagic.cbegin(), expectedMagic.cend(), bytes.begin());
    bytes.at(sizeOffset) = static_cast<uint8_t>(size & byteMask);
    bytes.at(sizeOffset + 1) = static_cast<uint8_t>((size >> secondByteShift) & byteMask);
    bytes.at(commandSetOffset) = commandSet;
    bytes.at(commandIdOffset) = commandId;
    bytes.at(reservedOffset) = static_cast<uint8_t>(reserved & byteMask);
    bytes.at(reservedOffset + 1) = static_cast<uint8_t>((reserved >> secondByteShift) & byteMask);
    return bytes;
}

// Encodes an int32_t as four little-endian bytes.
std::array<uint8_t, 4> EncodeInt32LE(int32_t value)
{
    const auto unsignedValue = static_cast<uint32_t>(value);
    return {static_cast<uint8_t>(unsignedValue & byteMask),
            static_cast<uint8_t>((unsignedValue >> secondByteShift) & byteMask),
            static_cast<uint8_t>((unsignedValue >> thirdByteShift) & byteMask),
            static_cast<uint8_t>((unsignedValue >> fourthByteShift) & byteMask)};
}

// Server -> client error HRESULTs from the .NET Diagnostic IPC protocol, as they are carried in the payload
// of an error response (command set 0xFF, command id 0xFF).
constexpr std::array<HRESULT, 10> serverErrorCodes{ipc::DS_IPC_E_BAD_ENCODING,
                                                   ipc::DS_IPC_E_UNKNOWN_COMMAND,
                                                   ipc::DS_IPC_E_UNKNOWN_MAGIC,
                                                   ipc::DS_IPC_E_NOTSUPPORTED,
                                                   ipc::DS_IPC_E_FAIL,
                                                   ipc::DS_IPC_E_NOT_YET_AVAILABLE,
                                                   ipc::DS_IPC_E_RUNTIME_UNINITIALIZED,
                                                   ipc::DS_IPC_E_INVALIDARG,
                                                   ipc::DS_IPC_E_INSUFFICIENT_BUFFER,
                                                   ipc::DS_IPC_E_ENVVAR_NOT_FOUND};

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------

TEST(DiagnosticIpcConstantsTest, WireSizesMatchProtocol)
{
    EXPECT_EQ(ipc::headerSize, 20U);
    EXPECT_EQ(ipc::magicSize, 14U);
    EXPECT_EQ(sizeof(ipc::IpcHeader), ipc::headerSize);
}

TEST(DiagnosticIpcConstantsTest, CommandIdentifiersMatchProtocol)
{
    EXPECT_EQ(ipc::commandSetServer, 0xFF);
    EXPECT_EQ(ipc::commandSetProcess, 0x04);
    EXPECT_EQ(ipc::serverResponseIdOk, 0x00);
    EXPECT_EQ(ipc::serverResponseIdError, 0xFF);
    EXPECT_EQ(ipc::processCommandIdResumeRuntime, 0x01);
}

TEST(DiagnosticIpcConstantsTest, TimeoutsMatchCSharpClient)
{
    EXPECT_EQ(ipc::connectTimeoutMs, 2000U);
    EXPECT_EQ(ipc::ioTimeoutMs, 2000U);
}

TEST(DiagnosticIpcConstantsTest, ServerErrorCodesHaveProtocolValues)
{
    EXPECT_EQ(ipc::DS_IPC_E_BAD_ENCODING, static_cast<HRESULT>(0x80131384));
    EXPECT_EQ(ipc::DS_IPC_E_UNKNOWN_COMMAND, static_cast<HRESULT>(0x80131385));
    EXPECT_EQ(ipc::DS_IPC_E_UNKNOWN_MAGIC, static_cast<HRESULT>(0x80131386));
    EXPECT_EQ(ipc::DS_IPC_E_NOTSUPPORTED, static_cast<HRESULT>(0x80131515));
    EXPECT_EQ(ipc::DS_IPC_E_FAIL, static_cast<HRESULT>(0x80004005));
    EXPECT_EQ(ipc::DS_IPC_E_NOT_YET_AVAILABLE, static_cast<HRESULT>(0x8013135b));
    EXPECT_EQ(ipc::DS_IPC_E_RUNTIME_UNINITIALIZED, static_cast<HRESULT>(0x80131371));
    EXPECT_EQ(ipc::DS_IPC_E_INVALIDARG, static_cast<HRESULT>(0x80070057));
    EXPECT_EQ(ipc::DS_IPC_E_INSUFFICIENT_BUFFER, static_cast<HRESULT>(0x8007007A));
    EXPECT_EQ(ipc::DS_IPC_E_ENVVAR_NOT_FOUND, static_cast<HRESULT>(0x800000CB));
}

TEST(DiagnosticIpcConstantsTest, ServerErrorCodesAreDistinct)
{
    for (size_t i = 0; i < serverErrorCodes.size(); ++i)
    {
        for (size_t j = i + 1; j < serverErrorCodes.size(); ++j)
        {
            EXPECT_NE(serverErrorCodes.at(i), serverErrorCodes.at(j)) << "indices " << i << " and " << j;
        }
    }
}

// ---------------------------------------------------------------------------
// Request header
// ---------------------------------------------------------------------------

TEST(DiagnosticIpcHeaderTest, MakeRequestHeaderFillsAllFields)
{
    ipc::IpcHeader header{};
    ipc::MakeRequestHeader(ipc::commandSetProcess, ipc::processCommandIdResumeRuntime, header);

    EXPECT_EQ(header.magic, expectedMagic);
    EXPECT_EQ(header.size, ipc::headerSize);
    EXPECT_EQ(header.commandSet, ipc::commandSetProcess);
    EXPECT_EQ(header.commandId, ipc::processCommandIdResumeRuntime);
    EXPECT_EQ(header.reserved, 0U);
}

TEST(DiagnosticIpcHeaderTest, MakeRequestHeaderOverwritesPreviousContent)
{
    // The previous content differs from every field that MakeRequestHeader() writes, so a field that the call
    // leaves alone is easy to spot.
    constexpr uint8_t previousMagicByte = 0xAA;
    constexpr uint16_t previousSize = 0xFFFF;
    constexpr uint8_t previousCommandSet = 0x11;
    constexpr uint8_t previousCommandId = 0x22;
    constexpr uint16_t previousReserved = 0x3333;
    ipc::IpcHeader header{};
    header.magic.fill(previousMagicByte);
    header.size = previousSize;
    header.commandSet = previousCommandSet;
    header.commandId = previousCommandId;
    header.reserved = previousReserved;

    ipc::MakeRequestHeader(ipc::commandSetServer, ipc::serverResponseIdOk, header);

    EXPECT_EQ(header.magic, expectedMagic);
    EXPECT_EQ(header.size, ipc::headerSize);
    EXPECT_EQ(header.commandSet, ipc::commandSetServer);
    EXPECT_EQ(header.commandId, ipc::serverResponseIdOk);
    EXPECT_EQ(header.reserved, 0U);
}

TEST(DiagnosticIpcHeaderTest, SerializeRequestHeaderMatchesResumeRuntimeWireBytes)
{
    ipc::IpcHeader header{};
    ipc::MakeRequestHeader(ipc::commandSetProcess, ipc::processCommandIdResumeRuntime, header);

    std::array<uint8_t, ipc::headerSize> bytes{};
    ipc::SerializeHeader(header, bytes);

    // "DOTNET_IPC_V1\0", size 20 (0x0014) little-endian, command set 0x04, command id 0x01, reserved 0x0000.
    const WireBytes expected{'D', 'O', 'T', 'N',  'E',  'T',  '_',  'I',  'P',  'C',
                             '_', 'V', '1', 0x00, 0x14, 0x00, 0x04, 0x01, 0x00, 0x00};
    EXPECT_EQ(bytes, expected);
}

TEST(DiagnosticIpcHeaderTest, SerializeEncodesMultiByteFieldsLittleEndian)
{
    // Every multi-byte field has different low and high bytes, so the byte order of the fields is visible in the
    // serialized header.
    constexpr uint16_t testSize = 0x1234;
    constexpr uint8_t testCommandSet = 0xFF;
    constexpr uint8_t testCommandId = 0x80;
    constexpr uint16_t testReserved = 0xABCD;
    ipc::IpcHeader header{};
    header.magic = expectedMagic;
    header.size = testSize;
    header.commandSet = testCommandSet;
    header.commandId = testCommandId;
    header.reserved = testReserved;

    std::array<uint8_t, ipc::headerSize> bytes{};
    ipc::SerializeHeader(header, bytes);

    EXPECT_EQ(bytes.at(sizeOffset), 0x34);
    EXPECT_EQ(bytes.at(sizeOffset + 1), 0x12);
    EXPECT_EQ(bytes.at(commandSetOffset), testCommandSet);
    EXPECT_EQ(bytes.at(commandIdOffset), testCommandId);
    EXPECT_EQ(bytes.at(reservedOffset), 0xCD);
    EXPECT_EQ(bytes.at(reservedOffset + 1), 0xAB);
}

TEST(DiagnosticIpcHeaderTest, SerializeHandlesExtremeSizeValues)
{
    ipc::IpcHeader header{};
    header.magic = expectedMagic;
    header.size = std::numeric_limits<uint16_t>::max();
    header.reserved = std::numeric_limits<uint16_t>::max();

    std::array<uint8_t, ipc::headerSize> bytes{};
    ipc::SerializeHeader(header, bytes);

    EXPECT_EQ(bytes.at(sizeOffset), 0xFF);
    EXPECT_EQ(bytes.at(sizeOffset + 1), 0xFF);
    EXPECT_EQ(bytes.at(reservedOffset), 0xFF);
    EXPECT_EQ(bytes.at(reservedOffset + 1), 0xFF);
}

TEST(DiagnosticIpcHeaderTest, SerializeCopiesMagicVerbatim)
{
    constexpr uint8_t firstMagicByte = 0x40;
    ipc::IpcHeader header{};
    for (size_t i = 0; i < header.magic.size(); ++i)
    {
        header.magic.at(i) = static_cast<uint8_t>(firstMagicByte + i);
    }

    std::array<uint8_t, ipc::headerSize> bytes{};
    ipc::SerializeHeader(header, bytes);

    for (size_t i = 0; i < header.magic.size(); ++i)
    {
        EXPECT_EQ(bytes.at(i), header.magic.at(i)) << "magic byte " << i;
    }
}

// ---------------------------------------------------------------------------
// Response header decoding
// ---------------------------------------------------------------------------

TEST(DiagnosticIpcHeaderTest, DecodeAcceptsValidHeaderAndReturnsPayloadSize)
{
    const WireBytes bytes = MakeWireBytes(0x0100, ipc::commandSetServer, ipc::serverResponseIdError, 0xBEEF);

    ipc::IpcHeader header{};
    size_t payloadSize = 0;
    ASSERT_EQ(ipc::DecodeResponseHeader(bytes, header, payloadSize), S_OK);

    EXPECT_EQ(header.magic, expectedMagic);
    EXPECT_EQ(header.size, 0x0100);
    EXPECT_EQ(header.commandSet, ipc::commandSetServer);
    EXPECT_EQ(header.commandId, ipc::serverResponseIdError);
    EXPECT_EQ(header.reserved, 0xBEEF);
    EXPECT_EQ(payloadSize, 0x0100U - ipc::headerSize);
}

TEST(DiagnosticIpcHeaderTest, DecodeAcceptsHeaderOnlyResponse)
{
    // The smallest legal total size is the header itself: the response has no payload.
    const WireBytes bytes =
        MakeWireBytes(static_cast<uint16_t>(ipc::headerSize), ipc::commandSetServer, ipc::serverResponseIdOk, 0);

    ipc::IpcHeader header{};
    size_t payloadSize = sentinelPayloadSize;
    ASSERT_EQ(ipc::DecodeResponseHeader(bytes, header, payloadSize), S_OK);
    EXPECT_EQ(payloadSize, 0U);
    EXPECT_EQ(header.size, ipc::headerSize);
}

TEST(DiagnosticIpcHeaderTest, DecodeAcceptsMaximumTotalSize)
{
    const WireBytes bytes =
        MakeWireBytes(std::numeric_limits<uint16_t>::max(), ipc::commandSetServer, ipc::serverResponseIdOk, 0);

    ipc::IpcHeader header{};
    size_t payloadSize = 0;
    ASSERT_EQ(ipc::DecodeResponseHeader(bytes, header, payloadSize), S_OK);
    EXPECT_EQ(payloadSize, 65535U - ipc::headerSize);
}

TEST(DiagnosticIpcHeaderTest, DecodeReadsSizeFromLittleEndianBytes)
{
    // 0x0123 is stored as 0x23 0x01: the high byte must not be read as the low one.
    const WireBytes bytes = MakeWireBytes(0x0123, ipc::commandSetServer, ipc::serverResponseIdOk, 0);

    ipc::IpcHeader header{};
    size_t payloadSize = 0;
    ASSERT_EQ(ipc::DecodeResponseHeader(bytes, header, payloadSize), S_OK);
    EXPECT_EQ(header.size, 0x0123);
    EXPECT_EQ(payloadSize, 0x0123U - ipc::headerSize);
}

TEST(DiagnosticIpcHeaderTest, DecodeRoundTripsRequestHeader)
{
    ipc::IpcHeader request{};
    ipc::MakeRequestHeader(ipc::commandSetProcess, ipc::processCommandIdResumeRuntime, request);

    std::array<uint8_t, ipc::headerSize> bytes{};
    ipc::SerializeHeader(request, bytes);

    ipc::IpcHeader decoded{};
    size_t payloadSize = sentinelPayloadSize;
    ASSERT_EQ(ipc::DecodeResponseHeader(bytes, decoded, payloadSize), S_OK);
    EXPECT_EQ(decoded.magic, request.magic);
    EXPECT_EQ(decoded.size, request.size);
    EXPECT_EQ(decoded.commandSet, request.commandSet);
    EXPECT_EQ(decoded.commandId, request.commandId);
    EXPECT_EQ(decoded.reserved, request.reserved);
    EXPECT_EQ(payloadSize, 0U);
}

TEST(DiagnosticIpcHeaderTest, DecodeRejectsMagicMismatchAtEveryByte)
{
    for (size_t i = 0; i < ipc::magicSize; ++i)
    {
        WireBytes bytes =
            MakeWireBytes(static_cast<uint16_t>(ipc::headerSize), ipc::commandSetServer, ipc::serverResponseIdOk, 0);
        bytes.at(i) = static_cast<uint8_t>(bytes.at(i) ^ byteMask);

        ipc::IpcHeader header{};
        size_t payloadSize = sentinelPayloadSize;
        EXPECT_EQ(ipc::DecodeResponseHeader(bytes, header, payloadSize), ipc::DS_IPC_E_BAD_ENCODING)
            << "magic byte " << i;
        EXPECT_EQ(payloadSize, 0U) << "magic byte " << i;
    }
}

TEST(DiagnosticIpcHeaderTest, DecodeRejectsMagicWithoutTrailingNul)
{
    // "DOTNET_IPC_V1" with a missing terminator must not match the 14-byte magic.
    WireBytes bytes =
        MakeWireBytes(static_cast<uint16_t>(ipc::headerSize), ipc::commandSetServer, ipc::serverResponseIdOk, 0);
    bytes.at(ipc::magicSize - 1) = 'x';

    ipc::IpcHeader header{};
    size_t payloadSize = 0;
    EXPECT_EQ(ipc::DecodeResponseHeader(bytes, header, payloadSize), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticIpcHeaderTest, DecodeRejectsSizeSmallerThanHeader)
{
    for (const uint16_t size :
         {static_cast<uint16_t>(0), static_cast<uint16_t>(1), static_cast<uint16_t>(ipc::headerSize - 1)})
    {
        const WireBytes bytes = MakeWireBytes(size, ipc::commandSetServer, ipc::serverResponseIdOk, 0);

        ipc::IpcHeader header{};
        size_t payloadSize = sentinelPayloadSize;
        EXPECT_EQ(ipc::DecodeResponseHeader(bytes, header, payloadSize), ipc::DS_IPC_E_BAD_ENCODING) << "size " << size;
        EXPECT_EQ(payloadSize, 0U) << "size " << size;
    }
}

TEST(DiagnosticIpcHeaderTest, DecodeFailureLeavesHeaderUntouched)
{
    // A malformed frame must not leave partially decoded fields behind.
    constexpr uint8_t sentinelMagicByte = 0x5A;
    constexpr uint16_t sentinelSize = 0x7777;
    constexpr uint8_t sentinelCommandSet = 0x12;
    constexpr uint8_t sentinelCommandId = 0x34;
    constexpr uint16_t sentinelReserved = 0x5678;
    // The total size of the frame is one that the validation accepts, so only the magic decides the result.
    constexpr uint16_t validTotalSize = 0x0030;
    ipc::IpcHeader sentinel{};
    sentinel.magic.fill(sentinelMagicByte);
    sentinel.size = sentinelSize;
    sentinel.commandSet = sentinelCommandSet;
    sentinel.commandId = sentinelCommandId;
    sentinel.reserved = sentinelReserved;

    WireBytes badMagic = MakeWireBytes(validTotalSize, 0x04, 0x01, 0x0000);
    badMagic.at(0) = 'X';
    ipc::IpcHeader header = sentinel;
    size_t payloadSize = sentinelPayloadSize;
    EXPECT_EQ(ipc::DecodeResponseHeader(badMagic, header, payloadSize), ipc::DS_IPC_E_BAD_ENCODING);
    EXPECT_EQ(header.magic, sentinel.magic);
    EXPECT_EQ(header.size, sentinel.size);
    EXPECT_EQ(header.commandSet, sentinel.commandSet);
    EXPECT_EQ(header.commandId, sentinel.commandId);
    EXPECT_EQ(header.reserved, sentinel.reserved);
    EXPECT_EQ(payloadSize, 0U);

    const WireBytes badSize = MakeWireBytes(0, 0x04, 0x01, 0x0000);
    header = sentinel;
    payloadSize = sentinelPayloadSize;
    EXPECT_EQ(ipc::DecodeResponseHeader(badSize, header, payloadSize), ipc::DS_IPC_E_BAD_ENCODING);
    EXPECT_EQ(header.magic, sentinel.magic);
    EXPECT_EQ(header.size, sentinel.size);
    EXPECT_EQ(header.commandSet, sentinel.commandSet);
    EXPECT_EQ(header.commandId, sentinel.commandId);
    EXPECT_EQ(header.reserved, sentinel.reserved);
    EXPECT_EQ(payloadSize, 0U);
}

// ---------------------------------------------------------------------------
// int32 decoding (server HRESULT in an error payload)
// ---------------------------------------------------------------------------

TEST(DiagnosticIpcDecodeInt32Test, DecodesLittleEndianBytes)
{
    // 0x12345678 is stored as 0x78 0x56 0x34 0x12: each byte holds a distinct value.
    const std::array<uint8_t, 4> bytes{0x78, 0x56, 0x34, 0x12};
    EXPECT_EQ(ipc::DecodeInt32LE(bytes.data()), 0x12345678);
}

TEST(DiagnosticIpcDecodeInt32Test, DecodesBoundaryValues)
{
    const std::array<uint8_t, 4> zero{0x00, 0x00, 0x00, 0x00};
    const std::array<uint8_t, 4> one{0x01, 0x00, 0x00, 0x00};
    const std::array<uint8_t, 4> minusOne{0xFF, 0xFF, 0xFF, 0xFF};
    const std::array<uint8_t, 4> minValue{0x00, 0x00, 0x00, 0x80};
    const std::array<uint8_t, 4> maxValue{0xFF, 0xFF, 0xFF, 0x7F};

    EXPECT_EQ(ipc::DecodeInt32LE(zero.data()), 0);
    EXPECT_EQ(ipc::DecodeInt32LE(one.data()), 1);
    EXPECT_EQ(ipc::DecodeInt32LE(minusOne.data()), -1);
    EXPECT_EQ(ipc::DecodeInt32LE(minValue.data()), std::numeric_limits<int32_t>::min());
    EXPECT_EQ(ipc::DecodeInt32LE(maxValue.data()), std::numeric_limits<int32_t>::max());
}

TEST(DiagnosticIpcDecodeInt32Test, RoundTripsEveryServerErrorCode)
{
    for (const HRESULT code : serverErrorCodes)
    {
        const auto bytes = EncodeInt32LE(static_cast<int32_t>(code));
        EXPECT_EQ(ipc::DecodeInt32LE(bytes.data()), static_cast<int32_t>(code)) << std::hex << code;
    }
}

} // unnamed namespace
