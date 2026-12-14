// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Windows behavior of the Diagnostic IPC client (utils/diagnostic_client.cpp together with
// utils/diagnostic_ipc_win32.cpp). The runtime endpoint is the named pipe \\.\pipe\dotnet-diagnostic-{pid};
// a fake runtime creates that pipe, so every ResumeRuntime() call runs the real connect, request, response
// and payload handling.
#ifdef _WIN32

#include "utils/diagnostic_client.h"
#include "utils/diagnostic_ipc.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <future>
#include <gtest/gtest.h>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <windows.h>

namespace
{

namespace client = dncdbg::DiagnosticClient;
namespace ipc = dncdbg::DiagnosticIpc;

// PID of the fake runtime. Its pipe name is unique enough not to collide with a real process.
constexpr uint32_t testPid = 0x7F00CAFEU;
// Frame sizes announced by the fake runtime: header only, and header plus the 4-byte HRESULT.
constexpr auto okFrameSize = static_cast<uint16_t>(ipc::headerSize);
constexpr auto errorFrameSize = static_cast<uint16_t>(ipc::headerSize + sizeof(int32_t));
// Payload size larger than the client's drain chunk (64 bytes), so that the drain loop runs several times.
constexpr size_t drainPayloadSize = 300;

// Server-side HRESULTs from the .NET Diagnostic IPC protocol, as they are carried in an error response.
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

// Named pipe the runtime creates for testPid.
std::string PipeName(uint32_t pid)
{
    return R"(\\.\pipe\dotnet-diagnostic-)" + std::to_string(pid);
}

// The exact ResumeRuntime request: "DOTNET_IPC_V1\0", size 20, command set 0x04, command id 0x01, reserved 0.
std::string ExpectedRequest()
{
    std::string request("DOTNET_IPC_V1", 14); // 13 characters plus the terminating NUL
    request.append({'\x14', '\x00', '\x04', '\x01', '\x00', '\x00'});
    return request;
}

// Encodes an int32_t as four little-endian bytes.
std::string Int32Bytes(int32_t value)
{
    const auto unsignedValue = static_cast<uint32_t>(value);
    std::string bytes(sizeof(int32_t), '\0');
    for (size_t i = 0; i < bytes.size(); ++i)
    {
        bytes[i] = static_cast<char>((unsignedValue >> (8U * i)) & 0xFFU);
    }
    return bytes;
}

// Builds one frame as the runtime sends it: a 20-byte header followed by the payload. `size` is written as
// given, so a test can announce a size that does not match the payload.
std::string MakeFrame(uint16_t size, uint8_t commandSet, uint8_t commandId, const std::string &payload = {})
{
    std::string frame("DOTNET_IPC_V1", 14); // magic with the terminating NUL
    frame.push_back(static_cast<char>(size & 0xFFU));
    frame.push_back(static_cast<char>((size >> 8U) & 0xFFU));
    frame.push_back(static_cast<char>(commandSet));
    frame.push_back(static_cast<char>(commandId));
    frame.push_back('\0'); // reserved, low byte
    frame.push_back('\0'); // reserved, high byte
    frame += payload;
    return frame;
}

// Success response: command set 0xFF, command id 0x00, no payload.
std::string OkFrame()
{
    return MakeFrame(okFrameSize, 0xFF, 0x00);
}

// Error response: command set 0xFF, command id 0xFF, payload is the little-endian server HRESULT.
std::string ErrorFrame(HRESULT status)
{
    return MakeFrame(errorFrameSize, 0xFF, 0xFF, Int32Bytes(static_cast<int32_t>(status)));
}

// Fake runtime endpoint: one byte-mode duplex named pipe instance with the name the runtime uses.
class PipeServer
{
  public:

    explicit PipeServer(const std::string &name)
        : m_pipe(CreateNamedPipeA(name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1,
                                  4096, 4096, 0, nullptr))
    {
    }

    ~PipeServer()
    {
        Close();
    }

    PipeServer(const PipeServer &) = delete;
    PipeServer &operator=(const PipeServer &) = delete;
    PipeServer(PipeServer &&) = delete;
    PipeServer &operator=(PipeServer &&) = delete;

    [[nodiscard]] bool IsValid() const noexcept
    {
        return m_pipe != INVALID_HANDLE_VALUE;
    }

    // Waits for the client. ERROR_PIPE_CONNECTED means the client connected before this call, which is success.
    [[nodiscard]] bool WaitForClient() const
    {
        return ConnectNamedPipe(m_pipe, nullptr) != 0 || GetLastError() == ERROR_PIPE_CONNECTED;
    }

    // Sends all of `data` to the connected client.
    [[nodiscard]] bool Write(std::string_view data) const
    {
        DWORD written = 0;
        return WriteFile(m_pipe, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) != 0 &&
               written == data.size();
    }

    // Blocks until the client has read everything written so far, then ends the connection, so the client
    // sees EOF after the last byte instead of waiting for more.
    void FlushAndDisconnect() const
    {
        static_cast<void>(FlushFileBuffers(m_pipe));
        static_cast<void>(DisconnectNamedPipe(m_pipe));
    }

    // Reads up to `size` bytes from the client. Stops early on EOF or error.
    [[nodiscard]] std::string Read(size_t size) const
    {
        std::string data(size, '\0');
        size_t total = 0;
        while (total < size)
        {
            DWORD received = 0;
            const DWORD chunk = static_cast<DWORD>(size - total);
            if (ReadFile(m_pipe, data.data() + total, chunk, &received, nullptr) == 0 || received == 0)
            {
                break;
            }
            total += received;
        }
        data.resize(total);
        return data;
    }

    void Close()
    {
        if (m_pipe != INVALID_HANDLE_VALUE)
        {
            static_cast<void>(CloseHandle(m_pipe));
            m_pipe = INVALID_HANDLE_VALUE;
        }
    }

  private:

    HANDLE m_pipe;
};

// Behavior of the fake runtime for one ResumeRuntime exchange.
struct ServerScript
{
    // Bytes sent after the request has been read. Empty: send nothing.
    std::string response;
    // false: close the pipe right after the client connects, without reading the request.
    bool readRequest = true;
};

// Fake runtime: waits for the client, reads the request, sends the scripted response and ends the connection,
// as the runtime does after every command. Returns the request bytes that were received.
std::string RunServer(PipeServer &server, const ServerScript &script)
{
    if (!server.WaitForClient())
    {
        return {};
    }

    if (!script.readRequest)
    {
        server.FlushAndDisconnect();
        return {};
    }

    std::string request = server.Read(ipc::headerSize);
    if (!script.response.empty())
    {
        static_cast<void>(server.Write(script.response));
    }
    server.FlushAndDisconnect();
    return request;
}

// Runs one ResumeRuntime exchange against a fake runtime that follows `script`. A named pipe is created
// with the runtime's name for testPid, and the request bytes the fake runtime received are returned in
// `receivedRequest`, if given.
HRESULT Resume(const ServerScript &script, std::string *receivedRequest = nullptr)
{
    const std::string name = PipeName(testPid);
    PipeServer server(name);
    if (!server.IsValid())
    {
        ADD_FAILURE() << "CreateNamedPipeA failed, GetLastError=" << GetLastError();
        return E_FAIL;
    }

    auto pending = std::async(std::launch::async,
                              [&server, &script]
                              {
                                  return RunServer(server, script);
                              });

    const HRESULT hr = client::ResumeRuntime(testPid);
    std::string request = pending.get();
    if (receivedRequest != nullptr)
    {
        *receivedRequest = std::move(request);
    }
    return hr;
}

// ---------------------------------------------------------------------------
// Successful exchange
// ---------------------------------------------------------------------------

TEST(DiagnosticClientWin32Test, ResumeRuntimeSucceedsOnOkResponseAndSendsExactRequest)
{
    std::string request;
    ServerScript script;
    script.response = OkFrame();
    EXPECT_EQ(Resume(script, &request), S_OK);
    EXPECT_EQ(request, ExpectedRequest());
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeSucceedsWhenOkResponseCarriesPayload)
{
    // The success response has no defined payload. Any payload is drained and ignored, and the call still succeeds.
    ServerScript script;
    script.response = MakeFrame(24, 0xFF, 0x00, Int32Bytes(ipc::DS_IPC_E_FAIL));
    EXPECT_EQ(Resume(script), S_OK);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeIsRepeatableAcrossCalls)
{
    ServerScript ok;
    ok.response = OkFrame();
    EXPECT_EQ(Resume(ok), S_OK);

    ServerScript error;
    error.response = ErrorFrame(ipc::DS_IPC_E_FAIL);
    EXPECT_EQ(Resume(error), ipc::DS_IPC_E_FAIL);

    EXPECT_EQ(Resume(ok), S_OK);
}

// ---------------------------------------------------------------------------
// Error response from the server
// ---------------------------------------------------------------------------

TEST(DiagnosticClientWin32Test, ResumeRuntimeReturnsEachServerHResultVerbatim)
{
    for (const HRESULT code : serverErrorCodes)
    {
        ServerScript script;
        script.response = ErrorFrame(code);
        EXPECT_EQ(Resume(script), code) << std::hex << static_cast<uint32_t>(code);
    }
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeDrainsOversizedErrorPayloadAndReturnsHResult)
{
    // The HRESULT is followed by more payload than the client interprets; the remainder must be drained.
    ServerScript script;
    script.response = MakeFrame(static_cast<uint16_t>(ipc::headerSize + sizeof(int32_t) + drainPayloadSize), 0xFF, 0xFF,
                                Int32Bytes(ipc::DS_IPC_E_INVALIDARG) + std::string(drainPayloadSize, 'x'));
    EXPECT_EQ(Resume(script), ipc::DS_IPC_E_INVALIDARG);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsErrorResponseWithTooSmallPayload)
{
    // An error response must carry the whole 4-byte HRESULT.
    ServerScript script;
    script.response = MakeFrame(okFrameSize, 0xFF, 0xFF);
    EXPECT_EQ(Resume(script), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsErrorResponseWithNonFailureHResult)
{
    // An error response carrying a success or positive code would make a failed resume look successful.
    for (const int32_t value : {static_cast<int32_t>(S_OK), 1, std::numeric_limits<int32_t>::max()})
    {
        ServerScript script;
        script.response = ErrorFrame(static_cast<HRESULT>(value));
        EXPECT_EQ(Resume(script), ipc::DS_IPC_E_BAD_ENCODING) << "payload value " << value;
    }
}

// ---------------------------------------------------------------------------
// Protocol violations and transport failures
// ---------------------------------------------------------------------------

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsUnexpectedCommandIdentifiers)
{
    ServerScript unknownId;
    unknownId.response = MakeFrame(okFrameSize, 0xFF, 0x02);
    EXPECT_EQ(Resume(unknownId), ipc::DS_IPC_E_BAD_ENCODING);

    ServerScript wrongSet;
    wrongSet.response = MakeFrame(okFrameSize, 0x04, 0x01);
    EXPECT_EQ(Resume(wrongSet), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsMalformedHeaders)
{
    std::string badMagic = OkFrame();
    badMagic[0] = 'X';
    const std::array<std::string, 2> malformed{
        badMagic,
        MakeFrame(static_cast<uint16_t>(ipc::headerSize - 1), 0xFF, 0x00),
    };

    for (size_t i = 0; i < malformed.size(); ++i)
    {
        ServerScript script;
        script.response = malformed[i];
        EXPECT_EQ(Resume(script), ipc::DS_IPC_E_BAD_ENCODING) << "malformed frame " << i;
    }
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsServerClosingBeforeHeaderIsComplete)
{
    ServerScript script;
    script.response = OkFrame().substr(0, 10);
    EXPECT_EQ(Resume(script), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsServerClosingWithoutResponse)
{
    EXPECT_EQ(Resume(ServerScript{}), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsServerClosingBeforePayloadIsComplete)
{
    // The header announces a 4-byte HRESULT, but only 2 of its bytes arrive.
    ServerScript script;
    script.response = ErrorFrame(ipc::DS_IPC_E_INVALIDARG).substr(0, ipc::headerSize + 2);
    EXPECT_EQ(Resume(script), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsServerClosingWhileDrainingPayload)
{
    // The header announces 100 bytes after the HRESULT, but only 10 arrive.
    ServerScript script;
    script.response = MakeFrame(static_cast<uint16_t>(ipc::headerSize + sizeof(int32_t) + 100), 0xFF, 0xFF,
                                Int32Bytes(ipc::DS_IPC_E_FAIL) + std::string(10, 'x'));
    EXPECT_EQ(Resume(script), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeFailsWhenServerDisconnectsBeforeReadingRequest)
{
    ServerScript script;
    script.readRequest = false;
    EXPECT_TRUE(FAILED(Resume(script)));
}

// ---------------------------------------------------------------------------
// Endpoint discovery
// ---------------------------------------------------------------------------

TEST(DiagnosticClientWin32Test, ResumeRuntimeReportsNotFoundWhenPipeDoesNotExist)
{
    EXPECT_EQ(client::ResumeRuntime(testPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeIgnoresPipeOfAnotherPid)
{
    PipeServer other(PipeName(testPid + 1));
    ASSERT_TRUE(other.IsValid()) << "GetLastError=" << GetLastError();

    EXPECT_EQ(client::ResumeRuntime(testPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

} // unnamed namespace

#endif // _WIN32
