// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Platform-neutral part of the Diagnostic IPC transport (utils/diagnostic_ipc.cpp and the RAII stream guard
// of utils/diagnostic_ipc.h): request header construction, little-endian serialization, response header
// validation and int32 decoding. Built on all platforms.

#include "utils/diagnostic_ipc.h"
#include <algorithm>
#include <gtest/gtest.h>
#include <limits>
#include <type_traits>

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

// Byte extraction for the little-endian serialization of a multi-byte field: the mask keeps one byte of the value,
// the shifts move the second, third and fourth byte of the value into the low position.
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

// Header content that differs from every field that the calls under test write, so that a field left alone by a call
// is easy to spot.
ipc::IpcHeader MakeSentinelHeader()
{
    constexpr uint8_t sentinelMagicByte = 0x5A;
    constexpr uint16_t sentinelSize = 0x7777;
    constexpr uint8_t sentinelCommandSet = 0x12;
    constexpr uint8_t sentinelCommandId = 0x34;
    constexpr uint16_t sentinelReserved = 0x5678;

    ipc::IpcHeader sentinel{};
    sentinel.magic.fill(sentinelMagicByte);
    sentinel.size = sentinelSize;
    sentinel.commandSet = sentinelCommandSet;
    sentinel.commandId = sentinelCommandId;
    sentinel.reserved = sentinelReserved;
    return sentinel;
}

// Verifies that DecodeResponseHeader() rejects `bytes`, leaves every header field as it was before the call, and
// reports a zero payload size, so that a malformed frame can never leave a partially decoded response behind.
void ExpectDecodeRejected(const WireBytes &bytes, const ipc::IpcHeader &sentinel, const std::string &label)
{
    SCOPED_TRACE(label);

    ipc::IpcHeader header = sentinel;
    size_t payloadSize = sentinelPayloadSize;
    EXPECT_EQ(ipc::DecodeResponseHeader(bytes, header, payloadSize), ipc::DS_IPC_E_BAD_ENCODING);
    EXPECT_EQ(header.magic, sentinel.magic);
    EXPECT_EQ(header.size, sentinel.size);
    EXPECT_EQ(header.commandSet, sentinel.commandSet);
    EXPECT_EQ(header.commandId, sentinel.commandId);
    EXPECT_EQ(header.reserved, sentinel.reserved);
    EXPECT_EQ(payloadSize, 0U);
}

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

TEST(DiagnosticIpcConstantsTest, ServerErrorCodesAreFailures)
{
    // Callers test the returned HRESULT with FAILED(), so every protocol error code must be a failure code.
    for (const HRESULT code : serverErrorCodes)
    {
        EXPECT_TRUE(FAILED(code)) << std::hex << code;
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
    ipc::IpcHeader header = MakeSentinelHeader();

    ipc::MakeRequestHeader(ipc::commandSetProcess, ipc::processCommandIdResumeRuntime, header);

    EXPECT_EQ(header.magic, expectedMagic);
    EXPECT_EQ(header.size, ipc::headerSize);
    EXPECT_EQ(header.commandSet, ipc::commandSetProcess);
    EXPECT_EQ(header.commandId, ipc::processCommandIdResumeRuntime);
    EXPECT_EQ(header.reserved, 0U);
}

TEST(DiagnosticIpcHeaderTest, MakeRequestHeaderUsesGivenCommandBytes)
{
    // The command set and command id are caller input, so no command may be hard-coded inside the call.
    constexpr uint8_t otherCommandSet = 0x00;
    constexpr uint8_t otherCommandId = 0xFE;

    ipc::IpcHeader header{};
    ipc::MakeRequestHeader(ipc::commandSetServer, ipc::serverResponseIdError, header);
    EXPECT_EQ(header.commandSet, ipc::commandSetServer);
    EXPECT_EQ(header.commandId, ipc::serverResponseIdError);
    EXPECT_EQ(header.size, ipc::headerSize);

    ipc::MakeRequestHeader(ipc::commandSetServer, ipc::serverResponseIdOk, header);
    EXPECT_EQ(header.commandSet, ipc::commandSetServer);
    EXPECT_EQ(header.commandId, ipc::serverResponseIdOk);
    EXPECT_EQ(header.size, ipc::headerSize);

    ipc::MakeRequestHeader(otherCommandSet, otherCommandId, header);
    EXPECT_EQ(header.commandSet, otherCommandSet);
    EXPECT_EQ(header.commandId, otherCommandId);
    EXPECT_EQ(header.size, ipc::headerSize);
}

TEST(DiagnosticIpcHeaderTest, SerializeRequestHeaderMatchesResumeRuntimeWireBytes)
{
    ipc::IpcHeader header{};
    ipc::MakeRequestHeader(ipc::commandSetProcess, ipc::processCommandIdResumeRuntime, header);

    // The output buffer starts filled with a value that differs from every byte of the expected header, so a byte
    // that SerializeHeader() leaves alone is easy to spot.
    constexpr uint8_t prefillByte = 0xEE;
    WireBytes bytes{};
    bytes.fill(prefillByte);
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

    WireBytes bytes{};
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

    WireBytes bytes{};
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

    WireBytes bytes{};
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
    // The reserved field is not validated (the reference client ignores it), so a frame that carries a non-zero
    // value in it is still accepted and its value is reported back.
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
    EXPECT_EQ(header.size, std::numeric_limits<uint16_t>::max());
    EXPECT_EQ(payloadSize, 65535U - ipc::headerSize);
}

TEST(DiagnosticIpcHeaderTest, DecodeAcceptsAnyCommandSetAndCommandId)
{
    // The command set and the command id give a response its meaning at the client layer (see
    // diagnostic_client.cpp), so the header decoder itself accepts arbitrary values for both of them.
    constexpr uint8_t testCommandSet = 0x00;
    constexpr uint8_t testCommandId = 0x7F;
    const WireBytes bytes = MakeWireBytes(static_cast<uint16_t>(ipc::headerSize), testCommandSet, testCommandId, 0);

    ipc::IpcHeader header{};
    size_t payloadSize = sentinelPayloadSize;
    ASSERT_EQ(ipc::DecodeResponseHeader(bytes, header, payloadSize), S_OK);
    EXPECT_EQ(header.commandSet, testCommandSet);
    EXPECT_EQ(header.commandId, testCommandId);
    EXPECT_EQ(payloadSize, 0U);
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

    WireBytes bytes{};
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

TEST(DiagnosticIpcHeaderTest, DecodeRoundTripsMaximumSizeHeader)
{
    // The reserved field is not validated, so an arbitrary value must survive the round trip.
    constexpr uint16_t testReserved = 0xBEEF;
    ipc::IpcHeader request{};
    ipc::MakeRequestHeader(ipc::commandSetServer, ipc::serverResponseIdOk, request);
    request.size = std::numeric_limits<uint16_t>::max();
    request.reserved = testReserved;

    WireBytes bytes{};
    ipc::SerializeHeader(request, bytes);

    ipc::IpcHeader decoded{};
    size_t payloadSize = sentinelPayloadSize;
    ASSERT_EQ(ipc::DecodeResponseHeader(bytes, decoded, payloadSize), S_OK);
    EXPECT_EQ(decoded.magic, request.magic);
    EXPECT_EQ(decoded.size, request.size);
    EXPECT_EQ(decoded.commandSet, request.commandSet);
    EXPECT_EQ(decoded.commandId, request.commandId);
    EXPECT_EQ(decoded.reserved, request.reserved);
    EXPECT_EQ(payloadSize, static_cast<size_t>(request.size) - ipc::headerSize);
}

TEST(DiagnosticIpcHeaderTest, DecodeRejectsMagicMismatchAtEveryByte)
{
    // Every single magic byte takes part in the comparison: flipping one of them makes the frame invalid.
    const ipc::IpcHeader sentinel = MakeSentinelHeader();
    for (size_t i = 0; i < ipc::magicSize; ++i)
    {
        WireBytes bytes =
            MakeWireBytes(static_cast<uint16_t>(ipc::headerSize), ipc::commandSetServer, ipc::serverResponseIdOk, 0);
        bytes.at(i) = static_cast<uint8_t>(bytes.at(i) ^ byteMask);

        ExpectDecodeRejected(bytes, sentinel, "magic byte " + std::to_string(i));
    }
}

TEST(DiagnosticIpcHeaderTest, DecodeRejectsMagicWithoutTrailingNul)
{
    // "DOTNET_IPC_V1" with a missing terminator must not match the 14-byte magic.
    WireBytes bytes =
        MakeWireBytes(static_cast<uint16_t>(ipc::headerSize), ipc::commandSetServer, ipc::serverResponseIdOk, 0);
    bytes.at(ipc::magicSize - 1) = 'x';

    ExpectDecodeRejected(bytes, MakeSentinelHeader(), "missing magic terminator");
}

TEST(DiagnosticIpcHeaderTest, DecodeRejectsSizeSmallerThanHeader)
{
    const ipc::IpcHeader sentinel = MakeSentinelHeader();
    for (const uint16_t size :
         {static_cast<uint16_t>(0), static_cast<uint16_t>(1), static_cast<uint16_t>(ipc::headerSize - 1)})
    {
        const WireBytes bytes = MakeWireBytes(size, ipc::commandSetServer, ipc::serverResponseIdOk, 0);

        ExpectDecodeRejected(bytes, sentinel, "size " + std::to_string(size));
    }
}

TEST(DiagnosticIpcHeaderTest, DecodeFailureLeavesHeaderUntouched)
{
    // A malformed frame must not leave partially decoded fields behind.
    const ipc::IpcHeader sentinel = MakeSentinelHeader();
    // The total size of the frame is one that the validation accepts, so only the magic decides the result.
    constexpr uint16_t validTotalSize = 0x0030;

    WireBytes badMagic =
        MakeWireBytes(validTotalSize, ipc::commandSetProcess, ipc::processCommandIdResumeRuntime, 0x0000);
    badMagic.at(0) = 'X';
    ExpectDecodeRejected(badMagic, sentinel, "magic mismatch");

    const WireBytes badSize = MakeWireBytes(0, ipc::commandSetProcess, ipc::processCommandIdResumeRuntime, 0x0000);
    ExpectDecodeRejected(badSize, sentinel, "size below the header size");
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

TEST(DiagnosticIpcDecodeInt32Test, DecodesUnalignedBytes)
{
    // A response payload is decoded in place, so the source pointer must not be assumed to be aligned.
    const std::array<uint8_t, 5> bytes{0xAA, 0x78, 0x56, 0x34, 0x12};
    EXPECT_EQ(ipc::DecodeInt32LE(bytes.data() + 1), 0x12345678);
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

TEST(DiagnosticIpcDecodeInt32Test, DecodesEveryByteValueAtEveryPosition)
{
    // Each of the four bytes takes part in the decoding with its own shift: every byte value placed at one
    // position must contribute exactly that value shifted to the result, with the other bytes at zero.
    for (size_t position = 0; position < sizeof(int32_t); ++position)
    {
        for (uint32_t byte = 0; byte <= byteMask; ++byte)
        {
            std::array<uint8_t, 4> bytes{};
            bytes.at(position) = static_cast<uint8_t>(byte);

            const uint32_t unsignedExpected = byte << (secondByteShift * position);
            EXPECT_EQ(ipc::DecodeInt32LE(bytes.data()), static_cast<int32_t>(unsignedExpected))
                << "position " << position << ", byte " << byte;
        }
    }
}

TEST(DiagnosticIpcDecodeInt32Test, RoundTripsEveryServerErrorCode)
{
    for (const HRESULT code : serverErrorCodes)
    {
        const auto bytes = EncodeInt32LE(static_cast<int32_t>(code));
        EXPECT_EQ(ipc::DecodeInt32LE(bytes.data()), static_cast<int32_t>(code)) << std::hex << code;
    }
}

// ---------------------------------------------------------------------------
// Stream guard
// ---------------------------------------------------------------------------

TEST(DiagnosticIpcStreamGuardTest, ConstructorIsExplicit)
{
    // The guard takes over an open transport handle, so an implicit conversion from a raw handle would hide the
    // ownership transfer at the call site.
    EXPECT_TRUE((std::is_constructible_v<ipc::IpcStreamGuard, ipc::IpcHandle>));
    EXPECT_FALSE((std::is_convertible_v<ipc::IpcHandle, ipc::IpcStreamGuard>));
}

TEST(DiagnosticIpcStreamGuardTest, IsNeitherCopyableNorMovable)
{
    // The guard owns the transport handle and closes it on scope exit, so a second copy of it would close the
    // same handle twice.
    EXPECT_FALSE(std::is_copy_constructible_v<ipc::IpcStreamGuard>);
    EXPECT_FALSE(std::is_copy_assignable_v<ipc::IpcStreamGuard>);
    EXPECT_FALSE(std::is_move_constructible_v<ipc::IpcStreamGuard>);
    EXPECT_FALSE(std::is_move_assignable_v<ipc::IpcStreamGuard>);
}

} // unnamed namespace
