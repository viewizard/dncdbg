// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Windows behavior of the Diagnostic IPC client (utils/diagnostic_client.cpp together with
// utils/diagnostic_ipc_win32.cpp). The runtime endpoint is the named pipe \\.\pipe\dotnet-diagnostic-{pid};
// a fake runtime creates that pipe, so every ResumeRuntime() call runs the real connect, request, response
// and payload handling.
#ifdef _WIN32

#include "diagnostic_client_test_util.h"
#include "utils/diagnostic_client.h"
#include <chrono>
#include <future>
#include <gtest/gtest.h>
#include <limits>
#include <string_view>
#include <thread>
#include <utility>
#include <windows.h>

namespace
{

namespace client = dncdbg::DiagnosticClient;
namespace ipc = dncdbg::DiagnosticIpc;
using diagnostic_client_test::drainPayloadSize;
using diagnostic_client_test::ErrorFrame;
using diagnostic_client_test::errorFrameSize;
using diagnostic_client_test::ExpectedRequest;
using diagnostic_client_test::Int32Bytes;
using diagnostic_client_test::MakeFrame;
using diagnostic_client_test::OkFrame;
using diagnostic_client_test::okFrameSize;
using diagnostic_client_test::serverErrorCodes;

// PID of the fake runtime. Its pipe name is unique enough not to collide with a real process.
constexpr uint32_t testPid = 0x7F00CAFEU;

// Named pipe the runtime creates for `pid`.
std::string PipeName(uint32_t pid)
{
    return R"(\\.\pipe\dotnet-diagnostic-)" + std::to_string(pid);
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
    // 0: send the response at once; otherwise send it in pieces of this size, with a short pause between pieces.
    size_t chunkSize = 0;
    // false: close the pipe right after the client connects, without reading the request.
    bool readRequest = true;
};

// Script that answers with `response` and nothing else.
ServerScript Respond(std::string response)
{
    ServerScript script;
    script.response = std::move(response);
    return script;
}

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
        if (script.chunkSize == 0)
        {
            static_cast<void>(server.Write(script.response));
        }
        else
        {
            for (size_t offset = 0; offset < script.response.size(); offset += script.chunkSize)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds{5});
                if (!server.Write(std::string_view(script.response).substr(offset, script.chunkSize)))
                {
                    break;
                }
            }
        }
    }
    server.FlushAndDisconnect();
    return request;
}

// Runs one ResumeRuntime exchange against a fake runtime that follows `script`. A named pipe is created
// with the runtime's name for testPid, and the request bytes the fake runtime received are returned in
// `pReceivedRequest`, if given.
HRESULT Resume(const ServerScript &script, std::string *pReceivedRequest = nullptr)
{
    const std::string name = PipeName(testPid);
    PipeServer server(name);
    if (!server.IsValid())
    {
        ADD_FAILURE() << "CreateNamedPipeA failed, GetLastError=" << GetLastError();
        return E_FAIL;
    }

    auto pending = std::async(std::launch::async, [&server, &script]
    {
        return RunServer(server, script);
    });

    const HRESULT hr = client::ResumeRuntime(testPid);
    std::string request = pending.get();
    if (pReceivedRequest != nullptr)
    {
        *pReceivedRequest = std::move(request);
    }
    return hr;
}

// ---------------------------------------------------------------------------
// Successful exchange
// ---------------------------------------------------------------------------

TEST(DiagnosticClientWin32Test, ResumeRuntimeSucceedsOnOkResponseAndSendsExactRequest)
{
    std::string request;
    EXPECT_EQ(Resume(Respond(OkFrame()), &request), S_OK);
    EXPECT_EQ(request, ExpectedRequest());
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeSucceedsWhenOkResponseCarriesPayload)
{
    // The success response has no defined payload. Even an HRESULT-shaped payload followed by more bytes
    // than the client's drain chunk is drained, ignored, and the call still succeeds.
    const std::string frame =
        MakeFrame(static_cast<uint16_t>(ipc::headerSize + sizeof(int32_t) + drainPayloadSize), 0xFF, 0x00,
                  Int32Bytes(ipc::DS_IPC_E_FAIL) + std::string(drainPayloadSize, 'x'));
    EXPECT_EQ(Resume(Respond(frame)), S_OK);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeSucceedsWhenResponseIsDeliveredInPieces)
{
    ServerScript script = Respond(OkFrame());
    script.chunkSize = 3;
    EXPECT_EQ(Resume(script), S_OK);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeIsRepeatableAcrossCalls)
{
    EXPECT_EQ(Resume(Respond(OkFrame())), S_OK);
    EXPECT_EQ(Resume(Respond(ErrorFrame(ipc::DS_IPC_E_FAIL))), ipc::DS_IPC_E_FAIL);
    EXPECT_EQ(Resume(Respond(OkFrame())), S_OK);
}

// ---------------------------------------------------------------------------
// Error response from the server
// ---------------------------------------------------------------------------

TEST(DiagnosticClientWin32Test, ResumeRuntimeReturnsEachServerHResultVerbatim)
{
    for (const HRESULT code : serverErrorCodes)
    {
        EXPECT_EQ(Resume(Respond(ErrorFrame(code))), code) << std::hex << static_cast<uint32_t>(code);
    }
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeDrainsOversizedErrorPayloadAndReturnsHResult)
{
    // The HRESULT is followed by more payload than the client interprets; the remainder must be drained.
    const std::string frame =
        MakeFrame(static_cast<uint16_t>(ipc::headerSize + sizeof(int32_t) + drainPayloadSize), 0xFF, 0xFF,
                  Int32Bytes(ipc::DS_IPC_E_INVALIDARG) + std::string(drainPayloadSize, 'x'));
    EXPECT_EQ(Resume(Respond(frame)), ipc::DS_IPC_E_INVALIDARG);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeReturnsHResultWhenErrorResponseIsDeliveredInPieces)
{
    ServerScript script = Respond(ErrorFrame(ipc::DS_IPC_E_NOT_YET_AVAILABLE));
    script.chunkSize = 1;
    EXPECT_EQ(Resume(script), ipc::DS_IPC_E_NOT_YET_AVAILABLE);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsErrorResponseWithTooSmallPayload)
{
    // An error response must carry the whole 4-byte HRESULT.
    EXPECT_EQ(Resume(Respond(MakeFrame(okFrameSize, 0xFF, 0xFF))), ipc::DS_IPC_E_BAD_ENCODING);
    EXPECT_EQ(Resume(Respond(MakeFrame(22, 0xFF, 0xFF, std::string(2, '\0')))), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsErrorResponseWithNonFailureHResult)
{
    // An error response carrying a success or positive code would make a failed resume look successful.
    for (const int32_t value : {static_cast<int32_t>(S_OK), 1, std::numeric_limits<int32_t>::max()})
    {
        EXPECT_EQ(Resume(Respond(ErrorFrame(static_cast<HRESULT>(value)))), ipc::DS_IPC_E_BAD_ENCODING)
            << "payload value " << value;
    }
}

// ---------------------------------------------------------------------------
// Protocol violations
// ---------------------------------------------------------------------------

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsUnexpectedCommandIdentifiers)
{
    EXPECT_EQ(Resume(Respond(MakeFrame(okFrameSize, 0xFF, 0x02))), ipc::DS_IPC_E_BAD_ENCODING);
    EXPECT_EQ(Resume(Respond(MakeFrame(okFrameSize, 0xFF, 0x01))), ipc::DS_IPC_E_BAD_ENCODING);
    EXPECT_EQ(Resume(Respond(MakeFrame(okFrameSize, 0x04, 0x01))), ipc::DS_IPC_E_BAD_ENCODING);
    // A command set 0x04 response with an error payload is not an error response either.
    EXPECT_EQ(Resume(Respond(MakeFrame(errorFrameSize, 0x04, 0xFF, Int32Bytes(ipc::DS_IPC_E_FAIL)))),
              ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsMalformedHeaders)
{
    std::string badMagic = OkFrame();
    badMagic[0] = 'X';
    std::string missingTerminator = OkFrame();
    missingTerminator[13] = 'x'; // the NUL terminating the magic
    const std::array<std::string, 4> malformed{
        badMagic,
        missingTerminator,
        MakeFrame(0, 0xFF, 0x00),
        MakeFrame(static_cast<uint16_t>(ipc::headerSize - 1), 0xFF, 0x00),
    };

    for (size_t i = 0; i < malformed.size(); ++i)
    {
        EXPECT_EQ(Resume(Respond(malformed[i])), ipc::DS_IPC_E_BAD_ENCODING) << "malformed frame " << i;
    }
}

// ---------------------------------------------------------------------------
// Transport failures
// ---------------------------------------------------------------------------

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsServerClosingBeforeHeaderIsComplete)
{
    EXPECT_EQ(Resume(Respond(OkFrame().substr(0, 10))), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsServerClosingWithoutResponse)
{
    EXPECT_EQ(Resume(Respond({})), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsServerClosingBeforePayloadIsComplete)
{
    // The header announces a 4-byte HRESULT, but only 2 of its bytes arrive.
    EXPECT_EQ(Resume(Respond(ErrorFrame(ipc::DS_IPC_E_INVALIDARG).substr(0, ipc::headerSize + 2))),
              ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsServerClosingWhileDrainingPayload)
{
    // The header announces 100 bytes after the HRESULT, but only 10 arrive.
    const std::string frame = MakeFrame(static_cast<uint16_t>(ipc::headerSize + sizeof(int32_t) + 100), 0xFF, 0xFF,
                                        Int32Bytes(ipc::DS_IPC_E_FAIL) + std::string(10, 'x'));
    EXPECT_EQ(Resume(Respond(frame)), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeFailsWhenServerClosesBeforeReadingRequest)
{
    ServerScript script;
    script.readRequest = false;
    EXPECT_TRUE(FAILED(Resume(script)));
}

// Waits for the full connect timeout (connectTimeoutMs, 2 seconds): the only pipe instance stays busy.
TEST(DiagnosticClientWin32Test, ResumeRuntimeFailsWhenPipeStaysBusy)
{
    const std::string name = PipeName(testPid);
    PipeServer server(name);
    ASSERT_TRUE(server.IsValid()) << "GetLastError=" << GetLastError();

    const HANDLE busyHandle =
        CreateFileA(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    ASSERT_NE(busyHandle, INVALID_HANDLE_VALUE) << "GetLastError=" << GetLastError();
    ASSERT_TRUE(server.WaitForClient());

    const auto start = std::chrono::steady_clock::now();
    const HRESULT hr = client::ResumeRuntime(testPid);
    const auto elapsed = std::chrono::steady_clock::now() - start;

    static_cast<void>(CloseHandle(busyHandle));

    EXPECT_EQ(hr, HRESULT_FROM_WIN32(ERROR_PIPE_BUSY));
    EXPECT_GE(elapsed, std::chrono::milliseconds{1500});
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
