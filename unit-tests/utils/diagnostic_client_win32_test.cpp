// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Windows behavior of the Diagnostic IPC client (utils/diagnostic_client.cpp together with
// utils/diagnostic_ipc_win32.cpp). The runtime endpoint is the named pipe \\.\pipe\dotnet-diagnostic-{pid};
// a fake runtime creates that pipe, so every ResumeRuntime() call runs the real connect, request, response
// and payload handling.
#ifdef _WIN32

#include "unit-tests/utils/diagnostic_client_test_util.h"
#include "utils/diagnostic_client.h"
#include <chrono>
#include <future>
#include <gtest/gtest.h>
#include <limits>
#include <random>
#include <string_view>
#include <thread>
#include <utility>
#include <windows.h>

namespace
{

namespace client = DNCDbg::DiagnosticClient;
namespace ipc = DNCDbg::DiagnosticIpc;
using DiagnosticClientTestUtil::chunkDelayMs;
using DiagnosticClientTestUtil::drainFrameSize;
using DiagnosticClientTestUtil::DrainingPayload;
using DiagnosticClientTestUtil::drainPayloadFiller;
using DiagnosticClientTestUtil::ErrorFrame;
using DiagnosticClientTestUtil::errorFrameSize;
using DiagnosticClientTestUtil::ExpectedRequest;
using DiagnosticClientTestUtil::Int32Bytes;
using DiagnosticClientTestUtil::MakeFrame;
using DiagnosticClientTestUtil::OkFrame;
using DiagnosticClientTestUtil::okFrameSize;
using DiagnosticClientTestUtil::serverCommandSet;
using DiagnosticClientTestUtil::serverErrorCodes;
using DiagnosticClientTestUtil::serverErrorCommandId;
using DiagnosticClientTestUtil::serverOkCommandId;
using DiagnosticClientTestUtil::TruncatedErrorFrame;

// PIDs far above the usual range keep the fake runtime pipes apart from real debuggees.
constexpr uint32_t testPidBase = 0x7E000000U;

// Number of PIDs available to this test file. One exchange consumes one PID, so even a full run of all
// tests never needs a pipe name twice.
constexpr uint32_t testPidRange = 0xFFFFU;

// Returns a PID that no other exchange of this test file uses. Every exchange needs a pipe name of its own:
// the system releases a pipe name only asynchronously after the last handle to its instance is closed (a
// pending I/O keeps the instance alive for a short time), so creating the same name again right away fails
// with ERROR_PIPE_BUSY (231). The first PID is random, so a pipe still held by another run of the tests does
// not collide with this one either.
uint32_t NextTestPid()
{
    static uint32_t nextPid = static_cast<uint32_t>(std::random_device{}()) % testPidRange;
    return testPidBase + (nextPid++ % testPidRange);
}

// Named pipe the runtime creates for `pid`.
std::string PipeName(uint32_t pid)
{
    return R"(\\.\pipe\dotnet-diagnostic-)" + std::to_string(pid);
}

// Parameters of the fake runtime's pipe instance: byte mode, a single instance, 4 KiB buffers.
constexpr DWORD pipeMode = PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT;
constexpr DWORD pipeBufferSize = 4096;

// How long the release check waits for the system to delete a pipe instance whose last handle was closed,
// and the pause between two attempts.
constexpr std::chrono::milliseconds pipeReleaseTimeout{1000};
constexpr std::chrono::milliseconds pipeReleasePoll{1};

// Verifies that the system no longer has a pipe instance for `name`. The system deletes an instance after its
// last handle is closed, but that deletion can be postponed briefly when an I/O was still pending at that
// moment, so the check retries until pipeReleaseTimeout elapses. The instance the check creates has no client
// and no pending I/O, so closing it releases the name again right away.
void ExpectPipeNameReleased(const std::string &name)
{
    const auto deadline = std::chrono::steady_clock::now() + pipeReleaseTimeout;
    while (true)
    {
        const HANDLE probe =
            CreateNamedPipeA(name.c_str(), PIPE_ACCESS_DUPLEX, pipeMode, 1, pipeBufferSize, pipeBufferSize, 0, nullptr);
        if (probe != INVALID_HANDLE_VALUE)
        {
            CloseHandle(probe);
            return;
        }

        const DWORD error = GetLastError();
        if (error != ERROR_PIPE_BUSY || std::chrono::steady_clock::now() >= deadline)
        {
            ADD_FAILURE() << "pipe name is not released: '" << name << "', GetLastError=" << error;
            return;
        }

        std::this_thread::sleep_for(pipeReleasePoll);
    }
}

// RAII owner of a Win32 handle: closes it on scope exit, so that no handle is left open when a test ends
// early on a failed assertion.
class UniqueHandle
{
  public:

    explicit UniqueHandle(HANDLE handle)
        : m_handle(handle)
    {
    }

    ~UniqueHandle()
    {
        Close();
    }

    UniqueHandle(const UniqueHandle &) = delete;
    UniqueHandle &operator=(const UniqueHandle &) = delete;
    UniqueHandle(UniqueHandle &&) = delete;
    UniqueHandle &operator=(UniqueHandle &&) = delete;

    [[nodiscard]] HANDLE Get() const noexcept
    {
        return m_handle;
    }

    void Close()
    {
        if (m_handle != INVALID_HANDLE_VALUE)
        {
            CloseHandle(m_handle);
            m_handle = INVALID_HANDLE_VALUE;
        }
    }

  private:

    HANDLE m_handle;
};

// Fake runtime endpoint: one byte-mode duplex named pipe instance with the name the runtime uses.
class PipeServer
{
  public:

    explicit PipeServer(const std::string &name)
        : m_name(name),
          m_pipe(CreateNamedPipeA(name.c_str(), PIPE_ACCESS_DUPLEX, pipeMode, 1, pipeBufferSize, pipeBufferSize, 0,
                                  nullptr)),
          m_created(m_pipe != INVALID_HANDLE_VALUE)
    {
    }

    // Ends the client connection, closes the instance and verifies that the system released the pipe name, so
    // that nothing the test created is left behind once the test is over. Every test owns its pipe in a local
    // object, so this runs on the way out of the test body, on success and on failure alike.
    ~PipeServer()
    {
        Close();
        if (m_created)
        {
            ExpectPipeNameReleased(m_name);
        }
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
        FlushFileBuffers(m_pipe);
        DisconnectNamedPipe(m_pipe);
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

    // Ends the client connection, if there still is one, and closes the handle. The destructor verifies that
    // the system released the pipe name afterwards.
    void Close()
    {
        if (m_pipe != INVALID_HANDLE_VALUE)
        {
            // The client may have closed its end already, so a failure here changes nothing.
            DisconnectNamedPipe(m_pipe);
            CloseHandle(m_pipe);
            m_pipe = INVALID_HANDLE_VALUE;
        }
    }

  private:

    std::string m_name;
    HANDLE m_pipe;
    // The instance exists only if CreateNamedPipeA succeeded: a failed creation leaves nothing to release.
    bool m_created;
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
    // true: keep the pipe connected until the exchange is over, so the client cannot rely on seeing EOF.
    bool holdConnection = false;
};

// Script that answers with `response` and nothing else.
ServerScript Respond(std::string response)
{
    ServerScript script;
    script.response = std::move(response);
    return script;
}

// Fake runtime: waits for the client, reads the request, sends the scripted response, waits for `hold` when the
// script asks for it and ends the connection, as the runtime does after every command. Returns the request bytes
// that were received.
std::string RunServer(PipeServer &server, const ServerScript &script, const std::shared_future<void> &hold)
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
                std::this_thread::sleep_for(std::chrono::milliseconds{chunkDelayMs});
                if (!server.Write(std::string_view(script.response).substr(offset, script.chunkSize)))
                {
                    break;
                }
            }
        }
    }

    if (script.holdConnection)
    {
        hold.wait();
    }
    server.FlushAndDisconnect();
    return request;
}

// Runs one ResumeRuntime exchange against a fake runtime that follows `script`, with the runtime's pipe
// named for `pid`. The request bytes the fake runtime received are returned in `pReceivedRequest`, if given.
HRESULT ResumeExchange(uint32_t pid, const ServerScript &script, std::string *pReceivedRequest = nullptr)
{
    const std::string name = PipeName(pid);
    PipeServer server(name);
    if (!server.IsValid())
    {
        ADD_FAILURE() << "CreateNamedPipeA failed, GetLastError=" << GetLastError();
        return E_FAIL;
    }

    // The promise releases the fake runtime once the exchange is over, so a script that asks for it keeps the pipe
    // connected while the client works and the client has to finish on the announced frame size alone.
    std::promise<void> release;
    const std::shared_future<void> hold = release.get_future().share();
    auto pending = std::async(std::launch::async, [&server, &script, hold] { return RunServer(server, script, hold); });

    const HRESULT hr = client::ResumeRuntime(pid);
    release.set_value();
    std::string request = pending.get();
    if (pReceivedRequest != nullptr)
    {
        *pReceivedRequest = std::move(request);
    }
    return hr;
}

// Runs one ResumeRuntime exchange against a fake runtime that follows `script`. The fake runtime gets a PID
// of its own, so the exchange cannot collide with the pipe name of another exchange.
HRESULT Resume(const ServerScript &script, std::string *pReceivedRequest = nullptr)
{
    return ResumeExchange(NextTestPid(), script, pReceivedRequest);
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

TEST(DiagnosticClientWin32Test, ResumeRuntimeSucceedsWhenOkResponseCarriesShortPayload)
{
    // The success response has no defined payload: a payload shorter than the HRESULT the client inspects is read
    // and ignored, and the call still succeeds.
    const std::string frame = MakeFrame(static_cast<uint16_t>(ipc::headerSize + 1), serverCommandSet, serverOkCommandId,
                                        std::string(1, drainPayloadFiller));
    EXPECT_EQ(Resume(Respond(frame)), S_OK);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeSucceedsWhenOkResponseCarriesPayload)
{
    // The success response has no defined payload. Even an HRESULT-shaped payload followed by more bytes than the
    // client's drain chunk is drained and ignored, and the call still succeeds.
    const std::string frame =
        MakeFrame(drainFrameSize, serverCommandSet, serverOkCommandId, DrainingPayload(ipc::DS_IPC_E_FAIL));
    EXPECT_EQ(Resume(Respond(frame)), S_OK);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeSucceedsWhenOkResponseCarriesHResultSizedPayload)
{
    // The success response has no defined payload. Even a payload with the exact size of the HRESULT the client
    // would inspect in an error response is read and ignored, and the call still succeeds.
    const std::string frame = MakeFrame(static_cast<uint16_t>(ipc::headerSize + sizeof(int32_t)), serverCommandSet,
                                        serverOkCommandId, Int32Bytes(ipc::DS_IPC_E_FAIL));
    EXPECT_EQ(Resume(Respond(frame)), S_OK);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeSucceedsWhenResponseIsDeliveredInPieces)
{
    ServerScript script = Respond(OkFrame());
    script.chunkSize = 3;
    EXPECT_EQ(Resume(script), S_OK);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeIgnoresBytesBeyondTheAnnouncedFrameSize)
{
    // The client consumes exactly the announced frame. Bytes past it stay unread, and the call still succeeds.
    EXPECT_EQ(Resume(Respond(OkFrame() + std::string(16, drainPayloadFiller))), S_OK);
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

TEST(DiagnosticClientWin32Test, ResumeRuntimeReturnsEdgeFailureHResultsVerbatim)
{
    // A failure HRESULT outside the protocol list must reach the caller unchanged. The smallest int32 value has
    // only the severity bit set and -1 sets every bit, so both expose a sign or byte-order mistake.
    for (const HRESULT code : {static_cast<HRESULT>(std::numeric_limits<int32_t>::min()), static_cast<HRESULT>(-1)})
    {
        EXPECT_EQ(Resume(Respond(ErrorFrame(code))), code) << std::hex << static_cast<uint32_t>(code);
    }
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeDrainsOversizedErrorPayloadAndReturnsHResult)
{
    // The HRESULT is followed by more payload than the client interprets; the remainder must be drained.
    const std::string frame =
        MakeFrame(drainFrameSize, serverCommandSet, serverErrorCommandId, DrainingPayload(ipc::DS_IPC_E_INVALIDARG));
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
    // An error response must carry the whole 4-byte HRESULT, so a payload of zero to three bytes is rejected.
    for (size_t payloadSize = 0; payloadSize < sizeof(int32_t); ++payloadSize)
    {
        EXPECT_EQ(Resume(Respond(TruncatedErrorFrame(payloadSize))), ipc::DS_IPC_E_BAD_ENCODING)
            << "payload size " << payloadSize;
    }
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
    // A response must use command set 0xFF with command id 0x00 or 0xFF. Any other combination, including the
    // identifiers of the command itself, is a protocol violation.
    EXPECT_EQ(Resume(Respond(MakeFrame(okFrameSize, 0x00, 0x00))), ipc::DS_IPC_E_BAD_ENCODING);
    EXPECT_EQ(Resume(Respond(MakeFrame(okFrameSize, serverCommandSet, 0x01))), ipc::DS_IPC_E_BAD_ENCODING);
    EXPECT_EQ(Resume(Respond(MakeFrame(okFrameSize, serverCommandSet, 0x02))), ipc::DS_IPC_E_BAD_ENCODING);
    EXPECT_EQ(Resume(Respond(MakeFrame(okFrameSize, ipc::commandSetProcess, 0x01))), ipc::DS_IPC_E_BAD_ENCODING);
    // A command set 0x04 response with an error payload is not an error response either.
    EXPECT_EQ(Resume(Respond(MakeFrame(errorFrameSize, ipc::commandSetProcess, serverErrorCommandId,
                                       Int32Bytes(ipc::DS_IPC_E_FAIL)))),
              ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsMalformedHeaders)
{
    std::string badMagic = OkFrame();
    badMagic.at(0) = 'X';
    std::string missingTerminator = OkFrame();
    missingTerminator.at(ipc::magicSize - 1) = 'x'; // the NUL terminating the magic
    const std::array<std::string, 4> malformed{
        badMagic,
        missingTerminator,
        MakeFrame(0, serverCommandSet, serverOkCommandId),
        MakeFrame(static_cast<uint16_t>(ipc::headerSize - 1), serverCommandSet, serverOkCommandId),
    };

    for (size_t i = 0; i < malformed.size(); ++i)
    {
        EXPECT_EQ(Resume(Respond(malformed.at(i))), ipc::DS_IPC_E_BAD_ENCODING) << "malformed frame " << i;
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
    const std::string frame =
        MakeFrame(static_cast<uint16_t>(ipc::headerSize + sizeof(int32_t) + 100), serverCommandSet,
                  serverErrorCommandId, Int32Bytes(ipc::DS_IPC_E_FAIL) + std::string(10, drainPayloadFiller));
    EXPECT_EQ(Resume(Respond(frame)), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsOkResponseWithIncompletePayload)
{
    // The payload is read before the status of the response is trusted, so an OK response that announces a payload
    // and then ends the connection before the payload is complete is a protocol error, not a success.
    const std::string truncated =
        MakeFrame(errorFrameSize, serverCommandSet, serverOkCommandId, Int32Bytes(ipc::DS_IPC_E_FAIL))
            .substr(0, ipc::headerSize + 2);
    EXPECT_EQ(Resume(Respond(truncated)), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeRejectsPayloadAnnouncedAtMaximumSize)
{
    // The header announces the largest payload of the protocol, but only one byte of it arrives. The announced
    // size never drives an allocation, so the call fails as soon as the missing bytes are detected.
    const std::string frame = MakeFrame(std::numeric_limits<uint16_t>::max(), serverCommandSet, serverOkCommandId,
                                        std::string(1, drainPayloadFiller));
    EXPECT_EQ(Resume(Respond(frame)), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeDrainsPayloadAnnouncedAtMaximumSize)
{
    // The header announces the largest payload of the protocol, and every byte of it arrives: the drain loop
    // consumes all of it and the call still succeeds.
    constexpr size_t maxFrameSize = std::numeric_limits<uint16_t>::max();
    constexpr size_t maxPayloadSize = maxFrameSize - ipc::headerSize;
    const std::string frame = MakeFrame(static_cast<uint16_t>(maxFrameSize), serverCommandSet, serverOkCommandId,
                                        std::string(maxPayloadSize, drainPayloadFiller));
    EXPECT_EQ(Resume(Respond(frame)), S_OK);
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
    const uint32_t pid = NextTestPid();
    const std::string name = PipeName(pid);
    PipeServer server(name);
    ASSERT_TRUE(server.IsValid()) << "GetLastError=" << GetLastError();

    const UniqueHandle busyClient(
        CreateFileA(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr));
    ASSERT_NE(busyClient.Get(), INVALID_HANDLE_VALUE) << "GetLastError=" << GetLastError();
    ASSERT_TRUE(server.WaitForClient());

    const auto start = std::chrono::steady_clock::now();
    const HRESULT hr = client::ResumeRuntime(pid);
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_EQ(hr, HRESULT_FROM_WIN32(ERROR_PIPE_BUSY));
    EXPECT_GE(elapsed, std::chrono::milliseconds{1500});
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeSucceedsWithoutWaitingForServerToClose)
{
    // The runtime ends the connection after the response, but the client must finish as soon as the response is
    // complete. The server keeps the pipe connected here, so a client that waited for EOF would block until the
    // watchdog instead of succeeding.
    ServerScript script = Respond(OkFrame());
    script.holdConnection = true;
    EXPECT_EQ(Resume(script), S_OK);
}

// ---------------------------------------------------------------------------
// Endpoint discovery
// ---------------------------------------------------------------------------

TEST(DiagnosticClientWin32Test, ResumeRuntimeReportsNotFoundWhenPipeDoesNotExist)
{
    // The PID is fresh, so no fake runtime ever created a pipe for it.
    EXPECT_EQ(client::ResumeRuntime(NextTestPid()), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

TEST(DiagnosticClientWin32Test, ResumeRuntimeIgnoresPipeOfAnotherPid)
{
    PipeServer other(PipeName(NextTestPid()));
    ASSERT_TRUE(other.IsValid()) << "GetLastError=" << GetLastError();

    EXPECT_EQ(client::ResumeRuntime(NextTestPid()), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

} // unnamed namespace

#endif // _WIN32
