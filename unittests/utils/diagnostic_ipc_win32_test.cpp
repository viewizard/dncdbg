// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Windows implementation of utils/diagnostic_ipc_win32.cpp: the runtime endpoint is a named pipe.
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

namespace ipc = dncdbg::DiagnosticIpc;

using ipc::invalidIpcHandle;
using ipc::IpcHandle;

// How long the second open must stay pending while the first client holds the only pipe instance.
constexpr std::chrono::milliseconds quietPeriod{300};

// Pause between the two pieces the fake server sends, so the client most likely sees two partial reads.
constexpr std::chrono::milliseconds piecePause{100};

// PIDs far above the usual range keep the test pipes apart from real debuggees.
constexpr uint32_t testPidBase = 0x7F000000U;

// Returns a PID that is unlikely to be used by a real process.
uint32_t RandomTestPid()
{
    std::random_device randomDevice;
    return testPidBase + static_cast<uint32_t>(randomDevice() % 0xFFFFU);
}

// Server end of a byte-mode named pipe with one instance, created with the name the runtime uses.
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

std::string PipeNameFor(uint32_t pid)
{
    std::string endpoint;
    static_cast<void>(ipc::IpcEndpointResolve(pid, endpoint));
    return endpoint;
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

TEST(DiagnosticIpcWin32Test, StreamOpenWaitsForBusyPipeInstanceToBecomeFree)
{
    // A single instance is held by the first client. The second open gets ERROR_PIPE_BUSY, waits, and
    // succeeds once the first client releases the instance.
    const std::string name = PipeNameFor(RandomTestPid());
    PipeServer server(name);
    ASSERT_TRUE(server.IsValid()) << "GetLastError=" << GetLastError();

    IpcHandle first = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(name, first), S_OK);
    ASSERT_TRUE(server.WaitForClient());

    IpcHandle second = invalidIpcHandle;
    auto pending = std::async(std::launch::async, [&name, &second]
    {
        return ipc::IpcStreamOpen(name, second);
    });

    // The second open must still be blocked while the only pipe instance is held by the first client.
    EXPECT_EQ(pending.wait_for(quietPeriod), std::future_status::timeout);

    ipc::IpcStreamClose(first);
    ASSERT_TRUE(server.Disconnect());
    ASSERT_TRUE(server.WaitForClient());

    ASSERT_EQ(pending.get(), S_OK);
    const ipc::IpcStreamGuard guard(second);
    EXPECT_NE(second, invalidIpcHandle);
}

TEST(DiagnosticIpcWin32Test, StreamCloseAcceptsInvalidHandle)
{
    // Must be a no-op, not a CloseHandle(nullptr) call, which would set the last error.
    SetLastError(0);
    ipc::IpcStreamClose(invalidIpcHandle);
    EXPECT_EQ(GetLastError(), static_cast<DWORD>(0));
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

    DWORD flags = 0;
    EXPECT_EQ(GetHandleInformation(handle, &flags), FALSE);
    EXPECT_EQ(GetLastError(), static_cast<DWORD>(ERROR_INVALID_HANDLE));
}

// ---------------------------------------------------------------------------
// IpcStreamReadAll / IpcStreamWriteAll
// ---------------------------------------------------------------------------

TEST(DiagnosticIpcWin32Test, ReadAllAndWriteAllZeroLengthSucceedWithoutTouchingHandle)
{
    EXPECT_EQ(ipc::IpcStreamReadAll(invalidIpcHandle, nullptr, 0), S_OK);
    EXPECT_EQ(ipc::IpcStreamWriteAll(invalidIpcHandle, nullptr, 0), S_OK);
}

TEST(DiagnosticIpcWin32Test, ReadAllAndWriteAllFailOnInvalidHandle)
{
    std::array<uint8_t, 4> buffer{};
    const std::array<uint8_t, 4> data{1, 2, 3, 4};
    EXPECT_EQ(ipc::IpcStreamReadAll(invalidIpcHandle, buffer.data(), buffer.size()), E_FAIL);
    EXPECT_EQ(ipc::IpcStreamWriteAll(invalidIpcHandle, data.data(), data.size()), E_FAIL);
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

} // unnamed namespace

#endif // _WIN32
