// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Windows behavior of the Diagnostic IPC transport (utils/diagnostic_ipc_win32.cpp): the runtime endpoint is the
// named pipe \\.\pipe\dotnet-diagnostic-{pid}.
#ifdef _WIN32

#include "utils/diagnostic_ipc.h"
#include <chrono>
#include <future>
#include <gtest/gtest.h>
#include <limits>
#include <random>
#include <thread>
#include <windows.h>

namespace
{

namespace ipc = DNCDbg::DiagnosticIpc;

using ipc::invalidIpcHandle;
using ipc::IpcHandle;

// How long the second open must stay pending while the first client holds the only pipe instance.
constexpr std::chrono::milliseconds quietPeriod{300};

// Lower bound of the wait for the connect timeout of the transport layer. The implementation waits connectTimeoutMs,
// and the margin below that value keeps the check stable when the wait ends a little early.
constexpr std::chrono::milliseconds minConnectTimeoutWait{1500};

// Upper bound of a connect that must fail without waiting for the timeout. The failure is reported at once, while an
// implementation that retried until the timeout would spend connectTimeoutMs, so the bound tells the two apart.
constexpr std::chrono::milliseconds maxImmediateFailureWait{1500};

// Pause between the two pieces the fake server sends, so the client most likely sees two partial reads.
constexpr std::chrono::milliseconds piecePause{100};

// Payload much larger than a pipe buffer, so that the write does not fit into the pipe at once.
constexpr size_t largePayloadSize = 64U * 1024U;

// Size of the alphabet that MakePayload() builds the payload bytes from.
constexpr size_t alphabetSize = 26;

// PIDs far above the usual range keep the test pipes apart from real debuggees.
constexpr uint32_t testPidBase = 0x7F000000U;

// Returns a PID that is unlikely to be used by a real process.
uint32_t RandomTestPid()
{
    std::random_device randomDevice;
    return testPidBase + static_cast<uint32_t>(randomDevice() % 0xFFFFU);
}

// Deterministic payload without NUL characters.
std::string MakePayload(size_t size)
{
    std::string data(size, '\0');
    for (size_t i = 0; i < size; ++i)
    {
        data.at(i) = static_cast<char>('a' + (i % alphabetSize));
    }
    return data;
}

// Parameters of the test pipe instances: byte mode, a single instance, 4 KiB buffers.
constexpr DWORD pipeMode = PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT;
constexpr DWORD pipeBufferSize = 4096;

// How long the release check waits for the system to delete a pipe instance whose last handle was closed,
// and the pause between two attempts.
constexpr std::chrono::milliseconds pipeReleaseTimeout{1000};
constexpr std::chrono::milliseconds pipeReleasePoll{1};

// Verifies that the system no longer has a pipe instance for `name`. The system deletes an instance after its
// last handle is closed, but that deletion can be postponed briefly when an I/O operation was still pending at
// that moment, so the check retries until pipeReleaseTimeout elapses. While an instance still holds the name, the
// probe fails with ERROR_ACCESS_DENIED (the single instance the name allows is already taken) or with
// ERROR_PIPE_BUSY (an instance is still being created). The instance the check creates has no client and no
// pending I/O, so closing it releases the name again right away.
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
        const bool nameStillInUse = error == ERROR_ACCESS_DENIED || error == ERROR_PIPE_BUSY;
        if (!nameStillInUse || std::chrono::steady_clock::now() >= deadline)
        {
            ADD_FAILURE() << "pipe name is not released: '" << name << "', GetLastError=" << error;
            return;
        }

        std::this_thread::sleep_for(pipeReleasePoll);
    }
}

// Server end of a byte-mode named pipe with one instance, created with the name the runtime uses.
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

    // Waits for a client. ERROR_PIPE_CONNECTED means the client connected before this call, which is success.
    [[nodiscard]] bool WaitForClient() const
    {
        return ConnectNamedPipe(m_pipe, nullptr) != 0 || GetLastError() == ERROR_PIPE_CONNECTED;
    }

    // Releases the current client, so that the instance can accept another one.
    [[nodiscard]] bool Disconnect() const
    {
        return DisconnectNamedPipe(m_pipe) != 0;
    }

    // Sends all of `data` to the connected client.
    [[nodiscard]] bool Write(const std::string &data) const
    {
        DWORD written = 0;
        return WriteFile(m_pipe, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) != 0 &&
               written == data.size();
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

std::string PipeNameFor(uint32_t pid)
{
    std::string endpoint;
    static_cast<void>(ipc::IpcEndpointResolve(pid, endpoint));
    return endpoint;
}

// Verifies that `handle` is a closed handle. No handle is opened between the call under test and this check, so
// the value cannot have been reused in the meantime.
void ExpectHandleClosed(IpcHandle handle)
{
    DWORD flags = 0;
    EXPECT_EQ(GetHandleInformation(handle, &flags), FALSE);
    EXPECT_EQ(GetLastError(), static_cast<DWORD>(ERROR_INVALID_HANDLE));
}

// ---------------------------------------------------------------------------
// IpcEndpointResolve: deterministic pipe name
// ---------------------------------------------------------------------------

TEST(DiagnosticIpcWin32Test, EndpointResolveFormatsPipeNameForPid)
{
    std::string endpoint = "stale";
    EXPECT_EQ(ipc::IpcEndpointResolve(1234, endpoint), S_OK);
    EXPECT_EQ(endpoint, R"(\\.\pipe\dotnet-diagnostic-1234)");
}

TEST(DiagnosticIpcWin32Test, EndpointResolveFormatsBoundaryPids)
{
    std::string endpoint;
    EXPECT_EQ(ipc::IpcEndpointResolve(0, endpoint), S_OK);
    EXPECT_EQ(endpoint, R"(\\.\pipe\dotnet-diagnostic-0)");

    EXPECT_EQ(ipc::IpcEndpointResolve(std::numeric_limits<uint32_t>::max(), endpoint), S_OK);
    EXPECT_EQ(endpoint, R"(\\.\pipe\dotnet-diagnostic-4294967295)");
}

// ---------------------------------------------------------------------------
// IpcStreamOpen / IpcStreamClose / IpcStreamGuard
// ---------------------------------------------------------------------------

TEST(DiagnosticIpcWin32Test, StreamOpenFailsWhenPipeDoesNotExist)
{
    const std::string name = R"(\\.\pipe\dncdbg-ipc-missing-)" + std::to_string(RandomTestPid());

    IpcHandle handle = invalidIpcHandle;
    EXPECT_EQ(ipc::IpcStreamOpen(name, handle), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    EXPECT_EQ(handle, invalidIpcHandle);
}

TEST(DiagnosticIpcWin32Test, StreamOpenReportsMissingPipeWithoutWaitingForTimeout)
{
    // A pipe that does not exist fails right away: a runtime that is not there is reported without a connect
    // timeout wait, unlike a pipe whose instances are all busy.
    const std::string name = R"(\\.\pipe\dncdbg-ipc-missing-)" + std::to_string(RandomTestPid());

    const auto start = std::chrono::steady_clock::now();
    IpcHandle handle = invalidIpcHandle;
    EXPECT_EQ(ipc::IpcStreamOpen(name, handle), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_EQ(handle, invalidIpcHandle);
    EXPECT_LT(elapsed, maxImmediateFailureWait);
}

TEST(DiagnosticIpcWin32Test, StreamOpenFailsWhenPipeNameIsEmpty)
{
    // An empty name is not a valid Win32 object name: CreateFileA() fails with an error that is neither
    // ERROR_FILE_NOT_FOUND nor ERROR_PIPE_BUSY.
    IpcHandle handle = invalidIpcHandle;
    EXPECT_EQ(ipc::IpcStreamOpen(std::string(), handle), E_FAIL);
    EXPECT_EQ(handle, invalidIpcHandle);
}

TEST(DiagnosticIpcWin32Test, StreamRoundTripTransfersDataInBothDirections)
{
    const std::string name = PipeNameFor(RandomTestPid());
    PipeServer server(name);
    ASSERT_TRUE(server.IsValid()) << "GetLastError=" << GetLastError();

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(name, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    ASSERT_TRUE(server.WaitForClient());

    const std::string request = "ping";
    ASSERT_EQ(ipc::IpcStreamWriteAll(handle, reinterpret_cast<const uint8_t *>(request.data()), request.size()), S_OK);
    EXPECT_EQ(server.Read(request.size()), request);

    ASSERT_TRUE(server.Write("pong"));
    std::string response(4, '\0');
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, reinterpret_cast<uint8_t *>(response.data()), response.size()), S_OK);
    EXPECT_EQ(response, "pong");
}

TEST(DiagnosticIpcWin32Test, StreamReadAllFailsWhenServerCloses)
{
    const std::string name = PipeNameFor(RandomTestPid());
    PipeServer server(name);
    ASSERT_TRUE(server.IsValid()) << "GetLastError=" << GetLastError();

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(name, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    ASSERT_TRUE(server.WaitForClient());

    ASSERT_TRUE(server.Write("abc"));
    std::string first(3, '\0');
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, reinterpret_cast<uint8_t *>(first.data()), first.size()), S_OK);
    EXPECT_EQ(first, "abc");

    server.Close();
    std::string second(1, '\0');
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, reinterpret_cast<uint8_t *>(second.data()), second.size()), E_FAIL);
}

TEST(DiagnosticIpcWin32Test, StreamWriteAllFailsWhenServerCloses)
{
    // Writing to a pipe whose server end is gone must fail instead of blocking the caller.
    const std::string name = PipeNameFor(RandomTestPid());
    PipeServer server(name);
    ASSERT_TRUE(server.IsValid()) << "GetLastError=" << GetLastError();

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(name, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    ASSERT_TRUE(server.WaitForClient());

    server.Close();

    const std::string data = "payload";
    EXPECT_EQ(ipc::IpcStreamWriteAll(handle, reinterpret_cast<const uint8_t *>(data.data()), data.size()), E_FAIL);
}

TEST(DiagnosticIpcWin32Test, StreamOpenWaitsForBusyPipeInstanceToBecomeFree)
{
    // A single instance is held by the first client. The second open gets ERROR_PIPE_BUSY, waits, and
    // succeeds once the first client releases the instance.
    const std::string name = PipeNameFor(RandomTestPid());
    PipeServer server(name);
    ASSERT_TRUE(server.IsValid()) << "GetLastError=" << GetLastError();

    IpcHandle first = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(name, first), S_OK);
    const bool firstClientConnected = server.WaitForClient();
    if (!firstClientConnected)
    {
        // The client handle is closed before the assertion stops the test, so that no handle is left open. The
        // instance itself is released by the server destructor.
        ipc::IpcStreamClose(first);
        first = invalidIpcHandle;
    }
    ASSERT_TRUE(firstClientConnected);

    IpcHandle second = invalidIpcHandle;
    auto pending = std::async(std::launch::async, [&name, &second] { return ipc::IpcStreamOpen(name, second); });

    // The second open must still be blocked while the only pipe instance is held by the first client.
    EXPECT_EQ(pending.wait_for(quietPeriod), std::future_status::timeout);

    // The instance is disconnected while the first client is still connected, so DisconnectNamedPipe() succeeds;
    // the client handle is released afterwards.
    const bool disconnected = server.Disconnect();
    ipc::IpcStreamClose(first);
    const bool secondClientConnected = disconnected && server.WaitForClient();

    // The result of the pending open and the handle it produces are collected before any assertion, so that a
    // failed assertion neither leaves the handle open nor lets the open outlive this scope.
    const HRESULT secondResult = pending.get();
    const ipc::IpcStreamGuard guard(second);

    ASSERT_TRUE(disconnected);
    ASSERT_TRUE(secondClientConnected);
    ASSERT_EQ(secondResult, S_OK);
    EXPECT_NE(second, invalidIpcHandle);
}

// Waits for the full connect timeout (connectTimeoutMs, 2 seconds): the first client holds the only pipe instance for
// the whole budget, so the second open must give up on its own.
TEST(DiagnosticIpcWin32Test, StreamOpenGivesUpWhenPipeStaysBusyUntilTimeout)
{
    const std::string name = PipeNameFor(RandomTestPid());
    PipeServer server(name);
    ASSERT_TRUE(server.IsValid()) << "GetLastError=" << GetLastError();

    IpcHandle first = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(name, first), S_OK);
    const ipc::IpcStreamGuard firstGuard(first);
    ASSERT_TRUE(server.WaitForClient());

    IpcHandle second = invalidIpcHandle;
    const auto start = std::chrono::steady_clock::now();
    const HRESULT hr = ipc::IpcStreamOpen(name, second);
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_EQ(hr, HRESULT_FROM_WIN32(ERROR_PIPE_BUSY));
    EXPECT_EQ(second, invalidIpcHandle);
    EXPECT_GE(elapsed, minConnectTimeoutWait);
}

TEST(DiagnosticIpcWin32Test, StreamCloseAcceptsInvalidHandle)
{
    // Must be a no-op, not a CloseHandle(nullptr) call, which would set the last error.
    SetLastError(0);
    ipc::IpcStreamClose(invalidIpcHandle);
    EXPECT_EQ(GetLastError(), static_cast<DWORD>(0));
}

TEST(DiagnosticIpcWin32Test, StreamCloseReleasesHandle)
{
    const std::string name = PipeNameFor(RandomTestPid());
    PipeServer server(name);
    ASSERT_TRUE(server.IsValid()) << "GetLastError=" << GetLastError();

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(name, handle), S_OK);
    ASSERT_TRUE(server.WaitForClient());
    ipc::IpcStreamClose(handle);

    ExpectHandleClosed(handle);
}

TEST(DiagnosticIpcWin32Test, StreamGuardClosesHandleOnScopeExit)
{
    const std::string name = PipeNameFor(RandomTestPid());
    PipeServer server(name);
    ASSERT_TRUE(server.IsValid()) << "GetLastError=" << GetLastError();

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(name, handle), S_OK);
    ASSERT_TRUE(server.WaitForClient());
    {
        const ipc::IpcStreamGuard guard(handle);
    }

    ExpectHandleClosed(handle);
}

// ---------------------------------------------------------------------------
// IpcStreamReadAll / IpcStreamWriteAll
// ---------------------------------------------------------------------------

TEST(DiagnosticIpcWin32Test, ReadAllAndWriteAllZeroLengthSucceedWithoutTouchingHandle)
{
    // The handle is invalid on purpose: a zero-length transfer must not reach the handle at all.
    EXPECT_EQ(ipc::IpcStreamReadAll(invalidIpcHandle, nullptr, 0), S_OK);
    EXPECT_EQ(ipc::IpcStreamWriteAll(invalidIpcHandle, nullptr, 0), S_OK);

    // On a valid handle a zero-length transfer must not send or consume a byte either: the connection still
    // works afterwards.
    const std::string name = PipeNameFor(RandomTestPid());
    PipeServer server(name);
    ASSERT_TRUE(server.IsValid()) << "GetLastError=" << GetLastError();

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(name, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    ASSERT_TRUE(server.WaitForClient());

    EXPECT_EQ(ipc::IpcStreamWriteAll(handle, nullptr, 0), S_OK);
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, nullptr, 0), S_OK);

    const std::string request = "ping";
    ASSERT_EQ(ipc::IpcStreamWriteAll(handle, reinterpret_cast<const uint8_t *>(request.data()), request.size()), S_OK);
    EXPECT_EQ(server.Read(request.size()), request);
}

TEST(DiagnosticIpcWin32Test, ReadAllAndWriteAllFailOnInvalidHandle)
{
    std::array<uint8_t, 4> buffer{};
    const std::array<uint8_t, 4> data{1, 2, 3, 4};
    EXPECT_EQ(ipc::IpcStreamReadAll(invalidIpcHandle, buffer.data(), buffer.size()), E_FAIL);
    EXPECT_EQ(ipc::IpcStreamWriteAll(invalidIpcHandle, data.data(), data.size()), E_FAIL);
}

TEST(DiagnosticIpcWin32Test, StreamReadAllReadsOnlyRequestedLength)
{
    // Two consecutive reads must split the data at the requested length, so a read never consumes the bytes that
    // belong to the next one.
    const std::string name = PipeNameFor(RandomTestPid());
    PipeServer server(name);
    ASSERT_TRUE(server.IsValid()) << "GetLastError=" << GetLastError();

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(name, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    ASSERT_TRUE(server.WaitForClient());

    ASSERT_TRUE(server.Write("abcdef"));

    std::string first(3, '\0');
    std::string second(3, '\0');
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, reinterpret_cast<uint8_t *>(first.data()), first.size()), S_OK);
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, reinterpret_cast<uint8_t *>(second.data()), second.size()), S_OK);
    EXPECT_EQ(first, "abc");
    EXPECT_EQ(second, "def");
}

TEST(DiagnosticIpcWin32Test, StreamReadAllAssemblesDataArrivingInPieces)
{
    const std::string name = PipeNameFor(RandomTestPid());
    PipeServer server(name);
    ASSERT_TRUE(server.IsValid()) << "GetLastError=" << GetLastError();

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(name, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    ASSERT_TRUE(server.WaitForClient());

    const std::string payload = "abcdef";
    const size_t splitAt = payload.size() / 2;

    // Two writes with a pause between them, so the first ReadFile() most likely returns only the first piece.
    auto writer = std::async(std::launch::async, [&server, &payload, splitAt]
    {
        const bool firstWritten = server.Write(payload.substr(0, splitAt));
        std::this_thread::sleep_for(piecePause);
        return firstWritten && server.Write(payload.substr(splitAt));
    });

    std::string received(payload.size(), '\0');
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, reinterpret_cast<uint8_t *>(received.data()), received.size()), S_OK);
    EXPECT_TRUE(writer.get());
    EXPECT_EQ(received, payload);
}

TEST(DiagnosticIpcWin32Test, StreamWriteAllDeliversLargePayloadWhileServerReads)
{
    // Much larger than the pipe buffers: the write must wait for the server to drain the pipe and not fail.
    const std::string name = PipeNameFor(RandomTestPid());
    PipeServer server(name);
    ASSERT_TRUE(server.IsValid()) << "GetLastError=" << GetLastError();

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(name, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    ASSERT_TRUE(server.WaitForClient());

    const std::string payload = MakePayload(largePayloadSize);
    auto reader = std::async(std::launch::async, [&server, size = payload.size()] { return server.Read(size); });

    EXPECT_EQ(ipc::IpcStreamWriteAll(handle, reinterpret_cast<const uint8_t *>(payload.data()), payload.size()), S_OK);
    const std::string received = reader.get();
    EXPECT_EQ(received.size(), payload.size());
    // A failing EXPECT_EQ would print both payloads in full, so only the comparison result is reported.
    EXPECT_TRUE(received == payload);
}

TEST(DiagnosticIpcWin32Test, StreamReadAllDeliversLargePayloadWhileServerWrites)
{
    // Much larger than the pipe buffers: the read must wait for the server to send the rest and not fail.
    const std::string name = PipeNameFor(RandomTestPid());
    PipeServer server(name);
    ASSERT_TRUE(server.IsValid()) << "GetLastError=" << GetLastError();

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(name, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    ASSERT_TRUE(server.WaitForClient());

    const std::string payload = MakePayload(largePayloadSize);
    auto writer = std::async(std::launch::async, [&server, &payload] { return server.Write(payload); });

    std::string received(payload.size(), '\0');
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, reinterpret_cast<uint8_t *>(received.data()), received.size()), S_OK);
    EXPECT_TRUE(writer.get());
    EXPECT_EQ(received.size(), payload.size());
    // A failing EXPECT_EQ would print both payloads in full, so only the comparison result is reported.
    EXPECT_TRUE(received == payload);
}

} // unnamed namespace

#endif // _WIN32
