// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UTILS_DIAGNOSTIC_IPC_H
#define UTILS_DIAGNOSTIC_IPC_H

#include "utils/hresult.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace DNCDbg::DiagnosticIpc
{

// Internal machinery of the .NET Diagnostic IPC protocol client (protocol
// version DOTNET_IPC_V1): wire types, framing constants and the platform
// transport layer. The public entry point is DiagnosticClient (see
// utils/diagnostic_client.h).

// Opaque transport handle. Defined here so the header stays platform-neutral.
#ifdef _WIN32
using IpcHandle = void *; // HANDLE; nullptr == invalid
#else
using IpcHandle = int; // file descriptor; -1 == invalid
#endif

#ifdef _WIN32
inline constexpr IpcHandle invalidIpcHandle = nullptr;
#else
inline constexpr IpcHandle invalidIpcHandle = -1;
#endif

// Connect timeout and per-phase I/O timeout for reads / writes.
inline constexpr unsigned connectTimeoutMs = 2000;
inline constexpr unsigned ioTimeoutMs = 2000;

// Wire header size in bytes and magic size in bytes.
inline constexpr size_t headerSize = 20;
inline constexpr size_t magicSize = 14;

// Command sets and command / response identifiers on the wire.
inline constexpr uint8_t commandSetServer = 0xFF;
inline constexpr uint8_t commandSetProcess = 0x04;
inline constexpr uint8_t serverResponseIdOk = 0x00;
inline constexpr uint8_t serverResponseIdError = 0xFF;
inline constexpr uint8_t processCommandIdResumeRuntime = 0x01;

// Server -> client error HRESULTs carried in the payload of an error response
// (command set 0xFF, command id 0xFF, payload: little-endian int32_t HRESULT).
inline constexpr HRESULT DS_IPC_E_BAD_ENCODING = static_cast<HRESULT>(0x80131384);
inline constexpr HRESULT DS_IPC_E_UNKNOWN_COMMAND = static_cast<HRESULT>(0x80131385);
inline constexpr HRESULT DS_IPC_E_UNKNOWN_MAGIC = static_cast<HRESULT>(0x80131386);
inline constexpr HRESULT DS_IPC_E_NOTSUPPORTED = static_cast<HRESULT>(0x80131515);
inline constexpr HRESULT DS_IPC_E_FAIL = static_cast<HRESULT>(0x80004005);
inline constexpr HRESULT DS_IPC_E_NOT_YET_AVAILABLE = static_cast<HRESULT>(0x8013135b);
inline constexpr HRESULT DS_IPC_E_RUNTIME_UNINITIALIZED = static_cast<HRESULT>(0x80131371);
inline constexpr HRESULT DS_IPC_E_INVALIDARG = static_cast<HRESULT>(0x80070057);
inline constexpr HRESULT DS_IPC_E_INSUFFICIENT_BUFFER = static_cast<HRESULT>(0x8007007A);
inline constexpr HRESULT DS_IPC_E_ENVVAR_NOT_FOUND = static_cast<HRESULT>(0x800000CB);

// Wire header: 20 bytes on the wire, all integers little-endian.
// Serialize manually field-by-field with explicit little-endian encoding (see
// diagnostic_ipc.cpp); do NOT memcpy the struct (padding / endianness pitfalls).
struct IpcHeader
{
    std::array<uint8_t, magicSize> magic; // ASCII "DOTNET_IPC_V1" + '\0'
    uint16_t size;                        // total packet size = sizeof(header) + payload size
    uint8_t commandSet;
    uint8_t commandId;
    uint16_t reserved; // must be 0x0000 in V1
};
static_assert(sizeof(IpcHeader) == headerSize, "IpcHeader must be 20 bytes");

// Platform layer. Implemented in diagnostic_ipc_win32.cpp / diagnostic_ipc_unix.cpp.

// Resolves the default diagnostic endpoint for `pid` into `outEndpoint`
// (pipe name on Windows, absolute socket path on Unix). Returns
// HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) when no endpoint exists for `pid`.
[[nodiscard]] HRESULT IpcEndpointResolve(uint32_t pid, std::string &outEndpoint);

// Opens a duplex byte-stream connection to `endpoint`, honoring
// connectTimeoutMs. The transport is a plain byte stream: there is no
// length-prefix or datagram framing; the header `size` field is the only
// framing on top of it.
[[nodiscard]] HRESULT IpcStreamOpen(const std::string &endpoint, IpcHandle &outHandle);

// Closes the handle. Must accept any handle returned by IpcStreamOpen(),
// including an invalid one.
void IpcStreamClose(IpcHandle handle);

// Reads exactly `length` bytes or fails. Loops on partial reads / EINTR.
[[nodiscard]] HRESULT IpcStreamReadAll(IpcHandle handle, uint8_t *pBuffer, size_t length);

// Writes exactly `length` bytes or fails. Loops on partial writes / EINTR.
[[nodiscard]] HRESULT IpcStreamWriteAll(IpcHandle handle, const uint8_t *pBuffer, size_t length);

// RAII guard closing the transport stream on scope exit, including error paths.
// Must be declared after IpcStreamClose (the in-class destructor body calls it).
class IpcStreamGuard
{
  public:

    explicit IpcStreamGuard(IpcHandle handle)
        : m_handle(handle)
    {
    }

    ~IpcStreamGuard()
    {
        IpcStreamClose(m_handle);
    }

    IpcStreamGuard(const IpcStreamGuard &) = delete;
    IpcStreamGuard &operator=(const IpcStreamGuard &) = delete;
    IpcStreamGuard(IpcStreamGuard &&) = delete;
    IpcStreamGuard &operator=(IpcStreamGuard &&) = delete;

  private:

    IpcHandle m_handle;
};

// Shared header (de)serialization and response validation helpers.
// Implemented in diagnostic_ipc.cpp.

// Fills `outHeader` for a payload-less command request: wire magic, total size
// = headerSize, `commandSet` / `commandId`, reserved = 0.
void MakeRequestHeader(uint8_t commandSet, uint8_t commandId, IpcHeader &outHeader);

// Serializes `header` into `out` using explicit little-endian encoding.
void SerializeHeader(const IpcHeader &header, std::array<uint8_t, headerSize> &out);

// Decodes a little-endian wire header from `bytes` and validates it (wire
// magic match, size >= headerSize). Returns S_OK or DS_IPC_E_BAD_ENCODING.
// On success `outHeader` holds the decoded fields and `outPayloadSize` holds
// the payload size (header.size - headerSize).
[[nodiscard]] HRESULT DecodeResponseHeader(const std::array<uint8_t, headerSize> &bytes, IpcHeader &outHeader,
                                           size_t &outPayloadSize);

// Decodes a little-endian int32_t value (server HRESULT in an error response
// payload). The .NET HRESULT is a 4-byte signed type, which this matches.
[[nodiscard]] int32_t DecodeInt32LE(const uint8_t *pData);

} // namespace DNCDbg::DiagnosticIpc

#endif // UTILS_DIAGNOSTIC_IPC_H
