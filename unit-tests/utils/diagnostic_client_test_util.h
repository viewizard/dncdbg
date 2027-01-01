// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_UTILS_DIAGNOSTIC_CLIENT_TEST_UTIL_H
#define UNIT_TESTS_UTILS_DIAGNOSTIC_CLIENT_TEST_UTIL_H

#include "utils/diagnostic_ipc.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

// Helpers shared by the DiagnosticClient unit tests of macOS, Linux and Windows: the ResumeRuntime
// request and the wire frames that the fake runtime answers with.
namespace DiagnosticClientTestUtil
{

namespace ipc = DNCDbg::DiagnosticIpc;

// Frame sizes announced by the fake runtime: header only, and header plus the 4-byte HRESULT.
inline constexpr uint16_t okFrameSize = static_cast<uint16_t>(ipc::headerSize);
inline constexpr uint16_t errorFrameSize = static_cast<uint16_t>(ipc::headerSize + sizeof(int32_t));

// Payload size larger than the client's drain chunk (64 bytes), so that the drain loop runs several times.
inline constexpr size_t drainPayloadSize = 300;

// Number of bits in a byte and the mask of a byte, used to encode and decode the little-endian header fields.
inline constexpr uint32_t bitsPerByte = 8;
inline constexpr uint32_t byteMask = 0xFFU;

// Command set and command ids of the runtime: the runtime answers on command set 0xFF with command id 0x00 for
// success and command id 0xFF for an error.
inline constexpr uint8_t serverCommandSet = 0xFF;
inline constexpr uint8_t serverOkCommandId = 0x00;
inline constexpr uint8_t serverErrorCommandId = 0xFF;

// Server-side HRESULTs from the .NET Diagnostic IPC protocol, as they are carried in an error response.
inline constexpr std::array<HRESULT, 10> serverErrorCodes{ipc::DS_IPC_E_BAD_ENCODING,
                                                          ipc::DS_IPC_E_UNKNOWN_COMMAND,
                                                          ipc::DS_IPC_E_UNKNOWN_MAGIC,
                                                          ipc::DS_IPC_E_NOTSUPPORTED,
                                                          ipc::DS_IPC_E_FAIL,
                                                          ipc::DS_IPC_E_NOT_YET_AVAILABLE,
                                                          ipc::DS_IPC_E_RUNTIME_UNINITIALIZED,
                                                          ipc::DS_IPC_E_INVALIDARG,
                                                          ipc::DS_IPC_E_INSUFFICIENT_BUFFER,
                                                          ipc::DS_IPC_E_ENVVAR_NOT_FOUND};

// The exact ResumeRuntime request: "DOTNET_IPC_V1\0", size 20, command set 0x04, command id 0x01, reserved 0.
inline std::string ExpectedRequest()
{
    std::string request("DOTNET_IPC_V1", ipc::magicSize); // 13 characters plus the terminating NUL
    request.append({'\x14', '\x00', '\x04', '\x01', '\x00', '\x00'});
    return request;
}

// Encodes an int32_t as four little-endian bytes.
inline std::string Int32Bytes(int32_t value)
{
    const auto unsignedValue = static_cast<uint32_t>(value);
    std::string bytes(sizeof(int32_t), '\0');
    for (size_t i = 0; i < bytes.size(); ++i)
    {
        bytes.at(i) = static_cast<char>((unsignedValue >> (bitsPerByte * i)) & byteMask);
    }
    return bytes;
}

// Builds one frame as the runtime sends it: a 20-byte header followed by the payload. `size` is written as
// given, so a test can announce a size that does not match the payload.
inline std::string MakeFrame(uint16_t size, uint8_t commandSet, uint8_t commandId, const std::string &payload = {})
{
    std::string frame("DOTNET_IPC_V1", ipc::magicSize); // magic with the terminating NUL
    frame.push_back(static_cast<char>(size & byteMask));
    frame.push_back(static_cast<char>((size >> bitsPerByte) & byteMask));
    frame.push_back(static_cast<char>(commandSet));
    frame.push_back(static_cast<char>(commandId));
    frame.push_back('\0'); // reserved, low byte
    frame.push_back('\0'); // reserved, high byte
    frame += payload;
    return frame;
}

// Success response: command set 0xFF, command id 0x00, no payload.
inline std::string OkFrame()
{
    return MakeFrame(okFrameSize, serverCommandSet, serverOkCommandId);
}

// Error response: command set 0xFF, command id 0xFF, payload is the little-endian server HRESULT.
inline std::string ErrorFrame(HRESULT status)
{
    return MakeFrame(errorFrameSize, serverCommandSet, serverErrorCommandId, Int32Bytes(static_cast<int32_t>(status)));
}

} // namespace DiagnosticClientTestUtil

#endif // UNIT_TESTS_UTILS_DIAGNOSTIC_CLIENT_TEST_UTIL_H
