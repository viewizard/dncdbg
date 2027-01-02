// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// POSIX behavior of the Diagnostic IPC client on macOS and Linux (utils/diagnostic_client.cpp together with
// utils/diagnostic_ipc_unix.cpp). A fake runtime server listens on a Unix domain socket placed in a private
// TMPDIR, so every ResumeRuntime() call runs the real endpoint lookup, connect, request, response and
// payload handling.
#if defined(__APPLE__) || defined(__linux__)

#include "unit-tests/utils/diagnostic_client_test_util.h"
#include "utils/diagnostic_client.h"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <gtest/gtest.h>
#include <iterator>
#include <limits>
#include <palrt.h> // S_OK, E_FAIL, FAILED, HRESULT_FROM_WIN32, ERROR_FILE_NOT_FOUND (via pal.h chain)
#include <poll.h>
#include <random>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <utility>

namespace
{

namespace fs = std::filesystem;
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

// PID of the fake runtime. Its endpoint lives in a private temp directory, so it cannot collide with the endpoint
// of a real process.
constexpr uint32_t testPid = 4242;
// Disambiguation key of the endpoint name. The runtime uses a decimal value here.
constexpr const char *pTestKey = "1700000000000";

// Listen backlog of the fake runtime.
constexpr int backlog = 8;
// sockaddr_un::sun_path capacity, including the terminating NUL. Every socket file of the tests is placed in the
// test directory, whose path stays below this limit.
constexpr size_t sunPathMax = sizeof(sockaddr_un::sun_path);
// Upper bound for the fake runtime to wait for a client, so that a broken client fails the test instead of
// hanging it. It stays below the 10-second watchdog of the test executable, so the test itself reports the
// failure instead of being terminated by the watchdog.
constexpr int peerTimeoutMs = 5000;
// Upper bound for every blocking read on the fake runtime side. It stays below the 10-second watchdog of the test
// executable, so the test itself reports the failure instead of being terminated by the watchdog.
constexpr time_t peerTimeoutSec = 5;

// Assembles an endpoint name from the decimal spellings of the PID and of the disambiguation key, the way the
// runtime names its diagnostic socket.
std::string SocketName(const std::string &pidDigits, const std::string &keyDigits)
{
    return "dotnet-diagnostic-" + pidDigits + "-" + keyDigits + "-socket";
}

// Name of the diagnostic socket of the runtime for testPid.
std::string EndpointName()
{
    return SocketName(std::to_string(testPid), pTestKey);
}

// RAII owner of a file descriptor. Movable, not copyable.
class FileDescriptor
{
  public:

    FileDescriptor() = default;

    explicit FileDescriptor(int fd)
        : m_fd(fd)
    {
    }

    ~FileDescriptor()
    {
        Reset();
    }

    FileDescriptor(const FileDescriptor &) = delete;
    FileDescriptor &operator=(const FileDescriptor &) = delete;

    FileDescriptor(FileDescriptor &&other) noexcept
        : m_fd(std::exchange(other.m_fd, -1))
    {
    }

    FileDescriptor &operator=(FileDescriptor &&other) noexcept
    {
        if (this != &other)
        {
            Reset();
            m_fd = std::exchange(other.m_fd, -1);
        }
        return *this;
    }

    [[nodiscard]] int Get() const noexcept
    {
        return m_fd;
    }

    void Reset() noexcept
    {
        if (m_fd >= 0)
        {
            ::close(m_fd);
            m_fd = -1;
        }
    }

  private:

    int m_fd = -1;
};

// Creates a uniquely named directory under /tmp. The macOS temporary directory is too long for socket
// paths (sun_path holds only 104 bytes there), so /tmp is used for every socket file. The PID of the test
// process keeps concurrent runs of the tests apart.
fs::path CreateTestDirectory()
{
    std::random_device randomDevice;
    const fs::path dir =
        fs::path("/tmp") / ("dncdbg_client_test_" + std::to_string(::getpid()) + "_" + std::to_string(randomDevice()));
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
    {
        ADD_FAILURE() << "Failed to create directory " << dir.string() << ": " << ec.message();
    }
    return dir;
}

// Removes the endpoint file at `path` and verifies that it is gone, so that no endpoint created by the test is
// left behind in the file system. The caller guarantees that no socket is bound to `path` anymore.
void ExpectEndpointRemoved(const fs::path &path)
{
    std::error_code ec;
    fs::remove(path, ec);
    const bool stillExists = !ec && fs::exists(path, ec);
    if (ec || stillExists)
    {
        ADD_FAILURE() << "endpoint file is still in the file system: '" << path.string() << "', error='" << ec.message()
                      << "'";
    }
}

// Removes the test directory, including every socket file the test created in it, and verifies that it is
// gone, whether the test passed or failed.
void RemoveTestDirectory(const fs::path &dir)
{
    std::error_code ec;
    fs::remove_all(dir, ec);
    const bool stillExists = !ec && fs::exists(dir, ec);
    if (ec || stillExists)
    {
        ADD_FAILURE() << "test directory is still in the file system: '" << dir.string() << "', error='" << ec.message()
                      << "'";
    }
}

// Creates an empty regular file.
void CreateRegularFile(const fs::path &path)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.close();
    if (out.fail())
    {
        ADD_FAILURE() << "Failed to create file " << path.string();
    }
}

// Builds the address of a Unix domain socket. The path must fit into sun_path, which Listen() verifies.
sockaddr_un MakeAddress(const std::string &path)
{
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    // sun_path is a fixed-size char array, so the path is copied through an iterator over it: the array stays
    // zero-initialized past the path, which keeps the address NUL-terminated.
    std::copy(path.cbegin(), path.cend(), std::begin(addr.sun_path));
    return addr;
}

// Creates a listening socket bound to `path`. The returned descriptor is invalid on failure.
FileDescriptor Listen(const std::string &path)
{
    if (path.size() >= sunPathMax)
    {
        ADD_FAILURE() << "socket path does not fit into sockaddr_un::sun_path: '" << path << "'";
        return FileDescriptor{};
    }

    FileDescriptor listener(::socket(AF_UNIX, SOCK_STREAM, 0));
    if (listener.Get() < 0)
    {
        ADD_FAILURE() << "socket() failed, errno=" << errno;
        return listener;
    }

    const sockaddr_un addr = MakeAddress(path);
    if (::bind(listener.Get(), reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0)
    {
        ADD_FAILURE() << "bind() failed for " << path << ", errno=" << errno;
        listener.Reset();
        return listener;
    }

    if (::listen(listener.Get(), backlog) != 0)
    {
        ADD_FAILURE() << "listen() failed, errno=" << errno;
        listener.Reset();
    }
    return listener;
}

// Creates a socket file at `path`, as the runtime does for its diagnostic endpoint. The listener is closed
// again right away; the file itself stays in the file system.
void CreateSocketFile(const fs::path &path)
{
    Listen(path.string());
}

// Flags for the fake runtime's send(): Linux suppresses SIGPIPE per call, macOS uses SO_NOSIGPIPE (see Accept()).
#ifdef MSG_NOSIGNAL
constexpr int sendFlags = MSG_NOSIGNAL;
#else
constexpr int sendFlags = 0;
#endif

// Accepts one client. Gives up after peerTimeoutMs, and reads on the accepted socket time out after
// peerTimeoutSec, so a broken client cannot hang the test. The returned descriptor is invalid on failure.
FileDescriptor Accept(int listenFd)
{
    pollfd pfd{};
    pfd.fd = listenFd;
    pfd.events = POLLIN;
    if (::poll(&pfd, 1, peerTimeoutMs) <= 0)
    {
        ADD_FAILURE() << "no client connected to the fake runtime";
        return FileDescriptor{};
    }

    FileDescriptor connection(::accept(listenFd, nullptr, nullptr));
    if (connection.Get() < 0)
    {
        ADD_FAILURE() << "accept() failed, errno=" << errno;
        return connection;
    }

    timeval timeout{};
    timeout.tv_sec = peerTimeoutSec;
    ::setsockopt(connection.Get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
#ifdef SO_NOSIGPIPE
    // macOS: a write to a closed client must fail with EPIPE, not raise SIGPIPE.
    const int noSigPipe = 1;
    ::setsockopt(connection.Get(), SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, sizeof(noSigPipe));
#endif
    return connection;
}

// Blocking write from the fake runtime side. Returns false on failure.
bool WriteBytes(int fd, std::string_view data)
{
    size_t sent = 0;
    while (sent < data.size())
    {
        const ssize_t written = ::send(fd, data.data() + sent, data.size() - sent, sendFlags);
        if (written < 0 && errno == EINTR)
        {
            continue;
        }
        if (written <= 0)
        {
            return false;
        }
        sent += static_cast<size_t>(written);
    }
    return true;
}

// Reads up to `size` bytes on the fake runtime side. Stops early on EOF or timeout.
std::string ReadBytes(int fd, size_t size)
{
    std::string data(size, '\0');
    size_t total = 0;
    while (total < size)
    {
        const ssize_t received = ::read(fd, data.data() + total, size - total);
        if (received < 0 && errno == EINTR)
        {
            continue;
        }
        if (received <= 0)
        {
            break;
        }
        total += static_cast<size_t>(received);
    }
    data.resize(total);
    return data;
}

// Waits for the client to close its side of the connection. The client sends one request per connection and has to
// close the stream before it returns, so the test fails on data past the request and on a connection that stays open
// until the read timeout of peerTimeoutSec elapses.
void ExpectClientClosedConnection(int fd)
{
    char byte = 0;
    ssize_t received = 0;
    do
    {
        received = ::read(fd, &byte, 1);
    }
    while (received < 0 && errno == EINTR);

    if (received > 0)
    {
        ADD_FAILURE() << "the client sent data past the ResumeRuntime request";
    }
    else if (received < 0)
    {
        ADD_FAILURE() << "the client kept the connection open, errno=" << errno;
    }
}

// Behavior of the fake runtime for one ResumeRuntime exchange.
struct ServerScript
{
    // Bytes sent after the request has been read.
    std::string response;
    // 0: send the response at once; otherwise send it in pieces of this size, with a short pause between pieces.
    size_t chunkSize = 0;
    // false: close the connection right after accept(), without reading the request.
    bool readRequest = true;
    // true: keep the connection open until the exchange is over, so the client cannot rely on seeing EOF.
    bool holdConnection = false;
    // true: after the response, require the client to have closed its side of the connection already.
    bool expectClientClose = false;
};

// Script that answers with `response` and nothing else.
ServerScript Respond(std::string response)
{
    ServerScript script;
    script.response = std::move(response);
    return script;
}

// Fake runtime: accepts one connection, reads the request and sends the scripted response. A script that asks for
// it also verifies that the client closed its side of the connection and waits for `hold` before the connection is
// closed. Returns the request bytes that were received.
std::string RunServer(FileDescriptor listener, const ServerScript &script, const std::shared_future<void> &hold)
{
    const FileDescriptor connection = Accept(listener.Get());
    if (connection.Get() < 0 || !script.readRequest)
    {
        return {};
    }

    std::string request = ReadBytes(connection.Get(), ipc::headerSize);

    if (script.chunkSize == 0)
    {
        WriteBytes(connection.Get(), script.response);
    }
    else
    {
        for (size_t offset = 0; offset < script.response.size(); offset += script.chunkSize)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds{chunkDelayMs});
            if (!WriteBytes(connection.Get(), std::string_view(script.response).substr(offset, script.chunkSize)))
            {
                break;
            }
        }
    }

    if (script.expectClientClose)
    {
        ExpectClientClosedConnection(connection.Get());
    }

    if (script.holdConnection)
    {
        hold.wait();
    }
    return request;
}

// Fixture: every test gets its own directory under /tmp, which is also the TMPDIR of the client. TMPDIR is
// restored after each test.
class DiagnosticClientUnixTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        m_dir = CreateTestDirectory();
        if (const char *pTmp = std::getenv("TMPDIR"); pTmp != nullptr)
        {
            m_hadTmpDir = true;
            m_savedTmpDir = pTmp;
        }
        UseTempDir(m_dir.string());
    }

    void TearDown() override
    {
        if (m_hadTmpDir)
        {
            UseTempDir(m_savedTmpDir);
        }
        else
        {
            ::unsetenv("TMPDIR");
        }

        RemoveTestDirectory(m_dir);
    }

    // Points the endpoint discovery at `dir`, the way a user sets TMPDIR.
    static void UseTempDir(const std::string &dir)
    {
        ::setenv("TMPDIR", dir.c_str(), 1);
    }

    [[nodiscard]] const fs::path &Dir() const
    {
        return m_dir;
    }

    // Path of the diagnostic socket the runtime creates for `pid` in the test directory.
    [[nodiscard]] std::string EndpointPath(uint32_t pid) const
    {
        return (m_dir / SocketName(std::to_string(pid), pTestKey)).string();
    }

    // Path of the diagnostic socket of the runtime for testPid.
    [[nodiscard]] std::string EndpointPath() const
    {
        return EndpointPath(testPid);
    }

    // Runs one ResumeRuntime exchange for testPid against a fake runtime that follows `script`.
    HRESULT Resume(const ServerScript &script, std::string *pReceivedRequest = nullptr)
    {
        return ResumeForPid(testPid, script, pReceivedRequest);
    }

    // Runs one ResumeRuntime exchange for `pid` against a fake runtime that follows `script`. The socket file of
    // the previous exchange is removed first, so the endpoint can be bound again.
    HRESULT ResumeForPid(uint32_t pid, const ServerScript &script, std::string *pReceivedRequest = nullptr)
    {
        const std::string endpointPath = EndpointPath(pid);
        std::error_code ec;
        fs::remove(endpointPath, ec);

        FileDescriptor listener = Listen(endpointPath);
        if (listener.Get() < 0)
        {
            // A failed listen() may still have created the socket file.
            ExpectEndpointRemoved(endpointPath);
            return E_FAIL;
        }

        // The promise releases the fake runtime once the exchange is over, so a script that asks for it holds the
        // connection open while the client works and the client has to finish on the announced frame size alone.
        std::promise<void> release;
        auto server =
            std::async(std::launch::async, RunServer, std::move(listener), script, release.get_future().share());

        const HRESULT hr = client::ResumeRuntime(pid);
        release.set_value();
        std::string request = server.get();
        // Closing the listener leaves the socket file in the file system, so the endpoint of this exchange is
        // removed right away: it does not outlive the exchange.
        ExpectEndpointRemoved(endpointPath);
        if (pReceivedRequest != nullptr)
        {
            *pReceivedRequest = std::move(request);
        }
        return hr;
    }

  private:

    fs::path m_dir;
    bool m_hadTmpDir = false;
    std::string m_savedTmpDir;
};

// ---------------------------------------------------------------------------
// Successful exchange
// ---------------------------------------------------------------------------

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeSucceedsOnOkResponseAndSendsExactRequest)
{
    std::string request;
    EXPECT_EQ(Resume(Respond(OkFrame()), &request), S_OK);
    EXPECT_EQ(request, ExpectedRequest());
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeSucceedsWhenOkResponseCarriesShortPayload)
{
    // The success response has no defined payload: a payload shorter than the HRESULT the client inspects is read
    // and ignored, and the call still succeeds.
    const std::string frame = MakeFrame(static_cast<uint16_t>(ipc::headerSize + 1), serverCommandSet, serverOkCommandId,
                                        std::string(1, drainPayloadFiller));
    EXPECT_EQ(Resume(Respond(frame)), S_OK);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeSucceedsWhenOkResponseCarriesPayload)
{
    // The success response has no defined payload. Even an HRESULT-shaped payload followed by more bytes than the
    // client's drain chunk is drained and ignored, and the call still succeeds.
    const std::string frame =
        MakeFrame(drainFrameSize, serverCommandSet, serverOkCommandId, DrainingPayload(ipc::DS_IPC_E_FAIL));
    EXPECT_EQ(Resume(Respond(frame)), S_OK);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeSucceedsWhenOkResponseCarriesHResultSizedPayload)
{
    // The success response has no defined payload. Even a payload with the exact size of the HRESULT the client
    // would inspect in an error response is read and ignored, and the call still succeeds.
    const std::string frame = MakeFrame(static_cast<uint16_t>(ipc::headerSize + sizeof(int32_t)), serverCommandSet,
                                        serverOkCommandId, Int32Bytes(ipc::DS_IPC_E_FAIL));
    EXPECT_EQ(Resume(Respond(frame)), S_OK);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeSucceedsWhenResponseIsDeliveredInPieces)
{
    ServerScript script = Respond(OkFrame());
    script.chunkSize = 3;
    EXPECT_EQ(Resume(script), S_OK);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeIgnoresBytesBeyondTheAnnouncedFrameSize)
{
    // The client consumes exactly the announced frame. Bytes past it stay unread, and the call still succeeds.
    EXPECT_EQ(Resume(Respond(OkFrame() + std::string(16, drainPayloadFiller))), S_OK);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeIsRepeatableAcrossCalls)
{
    EXPECT_EQ(Resume(Respond(OkFrame())), S_OK);
    EXPECT_EQ(Resume(Respond(ErrorFrame(ipc::DS_IPC_E_FAIL))), ipc::DS_IPC_E_FAIL);
    EXPECT_EQ(Resume(Respond(OkFrame())), S_OK);
}

// ---------------------------------------------------------------------------
// Error response from the server
// ---------------------------------------------------------------------------

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeReturnsEachServerHResultVerbatim)
{
    for (const HRESULT code : serverErrorCodes)
    {
        EXPECT_EQ(Resume(Respond(ErrorFrame(code))), code) << std::hex << static_cast<uint32_t>(code);
    }
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeReturnsEdgeFailureHResultsVerbatim)
{
    // A failure HRESULT outside the protocol list must reach the caller unchanged. The smallest int32 value has
    // only the severity bit set and -1 sets every bit, so both expose a sign or byte-order mistake.
    for (const HRESULT code : {static_cast<HRESULT>(std::numeric_limits<int32_t>::min()), static_cast<HRESULT>(-1)})
    {
        EXPECT_EQ(Resume(Respond(ErrorFrame(code))), code) << std::hex << static_cast<uint32_t>(code);
    }
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeDrainsOversizedErrorPayloadAndReturnsHResult)
{
    // The HRESULT is followed by more payload than the client interprets; the remainder must be drained.
    const std::string frame =
        MakeFrame(drainFrameSize, serverCommandSet, serverErrorCommandId, DrainingPayload(ipc::DS_IPC_E_INVALIDARG));
    EXPECT_EQ(Resume(Respond(frame)), ipc::DS_IPC_E_INVALIDARG);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeReturnsHResultWhenErrorResponseIsDeliveredInPieces)
{
    ServerScript script = Respond(ErrorFrame(ipc::DS_IPC_E_NOT_YET_AVAILABLE));
    script.chunkSize = 1;
    EXPECT_EQ(Resume(script), ipc::DS_IPC_E_NOT_YET_AVAILABLE);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeRejectsErrorResponseWithTooSmallPayload)
{
    // An error response must carry the whole 4-byte HRESULT, so a payload of zero to three bytes is rejected.
    for (size_t payloadSize = 0; payloadSize < sizeof(int32_t); ++payloadSize)
    {
        EXPECT_EQ(Resume(Respond(TruncatedErrorFrame(payloadSize))), ipc::DS_IPC_E_BAD_ENCODING)
            << "payload size " << payloadSize;
    }
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeRejectsErrorResponseWithNonFailureHResult)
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

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeRejectsUnexpectedCommandIdentifiers)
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

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeRejectsMalformedHeaders)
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

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeRejectsServerClosingBeforeHeaderIsComplete)
{
    EXPECT_EQ(Resume(Respond(OkFrame().substr(0, 10))), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeRejectsServerClosingWithoutResponse)
{
    EXPECT_EQ(Resume(Respond({})), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeRejectsServerClosingBeforePayloadIsComplete)
{
    // The header announces a 4-byte HRESULT, but only 2 of its bytes arrive.
    EXPECT_EQ(Resume(Respond(ErrorFrame(ipc::DS_IPC_E_INVALIDARG).substr(0, ipc::headerSize + 2))),
              ipc::DS_IPC_E_BAD_ENCODING);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeRejectsOkResponseWithIncompletePayload)
{
    // The payload is read before the status of the response is trusted, so an OK response that announces a payload
    // and then closes the connection before the payload is complete is a protocol error, not a success.
    const std::string truncated =
        MakeFrame(errorFrameSize, serverCommandSet, serverOkCommandId, Int32Bytes(ipc::DS_IPC_E_FAIL))
            .substr(0, ipc::headerSize + 2);
    EXPECT_EQ(Resume(Respond(truncated)), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeRejectsServerClosingWhileDrainingPayload)
{
    // The header announces 100 bytes after the HRESULT, but only 10 arrive.
    const std::string frame =
        MakeFrame(static_cast<uint16_t>(ipc::headerSize + sizeof(int32_t) + 100), serverCommandSet,
                  serverErrorCommandId, Int32Bytes(ipc::DS_IPC_E_FAIL) + std::string(10, drainPayloadFiller));
    EXPECT_EQ(Resume(Respond(frame)), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeRejectsPayloadAnnouncedAtMaximumSize)
{
    // The header announces the largest payload of the protocol, but only one byte of it arrives. The announced
    // size never drives an allocation, so the call fails as soon as the missing bytes are detected.
    const std::string frame = MakeFrame(std::numeric_limits<uint16_t>::max(), serverCommandSet, serverOkCommandId,
                                        std::string(1, drainPayloadFiller));
    EXPECT_EQ(Resume(Respond(frame)), ipc::DS_IPC_E_BAD_ENCODING);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeDrainsPayloadAnnouncedAtMaximumSize)
{
    // The header announces the largest payload of the protocol, and every byte of it arrives: the drain loop
    // consumes all of it and the call still succeeds.
    constexpr size_t maxFrameSize = std::numeric_limits<uint16_t>::max();
    constexpr size_t maxPayloadSize = maxFrameSize - ipc::headerSize;
    const std::string frame = MakeFrame(static_cast<uint16_t>(maxFrameSize), serverCommandSet, serverOkCommandId,
                                        std::string(maxPayloadSize, drainPayloadFiller));
    EXPECT_EQ(Resume(Respond(frame)), S_OK);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeFailsWhenServerClosesBeforeReadingRequest)
{
    // The client may fail while writing or while reading the reply. Either way the call must fail, and
    // SIGPIPE must not be raised, which would terminate this test binary.
    ServerScript script;
    script.readRequest = false;
    EXPECT_TRUE(FAILED(Resume(script)));
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeFailsWhenEndpointHasNoListener)
{
    // A socket file left behind by a dead runtime: the file exists but connect() is refused.
    CreateSocketFile(EndpointPath());
    EXPECT_EQ(client::ResumeRuntime(testPid), E_FAIL);
}

// Waits for the full I/O timeout (ioTimeoutMs, 2 seconds): the server accepts and reads the request, then stays silent.
TEST_F(DiagnosticClientUnixTest, ResumeRuntimeFailsWhenServerNeverAnswers)
{
    ServerScript script;
    script.holdConnection = true;

    const auto start = std::chrono::steady_clock::now();
    const HRESULT hr = Resume(script);
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_EQ(hr, ipc::DS_IPC_E_BAD_ENCODING);
    EXPECT_GE(elapsed, std::chrono::milliseconds{1500});
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeSucceedsWithoutWaitingForServerToClose)
{
    // The runtime closes the connection after the response, but the client must finish as soon as the response
    // is complete. The server keeps the connection open here, so a client that waited for EOF would hit the I/O
    // timeout and fail.
    ServerScript script = Respond(OkFrame());
    script.holdConnection = true;
    EXPECT_EQ(Resume(script), S_OK);
}

// ---------------------------------------------------------------------------
// Connection lifecycle
// ---------------------------------------------------------------------------

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeClosesTheConnectionOnEveryOutcome)
{
    // The runtime serves one command per connection, so the client has to close its side as soon as the exchange
    // is over, whatever its outcome: a success, a server error or a rejected response. A connection that stayed
    // open would hold a descriptor of the client until the runtime closes its end, and anything sent past the
    // request would be a second command on a connection that serves one.
    ServerScript okScript = Respond(OkFrame());
    okScript.expectClientClose = true;
    EXPECT_EQ(Resume(okScript), S_OK);

    ServerScript errorScript = Respond(ErrorFrame(ipc::DS_IPC_E_FAIL));
    errorScript.expectClientClose = true;
    EXPECT_EQ(Resume(errorScript), ipc::DS_IPC_E_FAIL);

    ServerScript rejectedScript = Respond(MakeFrame(okFrameSize, 0x00, 0x00));
    rejectedScript.expectClientClose = true;
    EXPECT_EQ(Resume(rejectedScript), ipc::DS_IPC_E_BAD_ENCODING);
}

// ---------------------------------------------------------------------------
// Endpoint discovery as seen through ResumeRuntime
// ---------------------------------------------------------------------------

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeReportsNotFoundWhenTempDirHasNoEndpoint)
{
    // The temp directory exists, but it holds no socket of the runtime for this PID.
    EXPECT_EQ(client::ResumeRuntime(testPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeReportsNotFoundWhenTempDirDoesNotExist)
{
    UseTempDir((Dir() / "missing").string());
    EXPECT_EQ(client::ResumeRuntime(testPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeReportsNotFoundWhenTempDirIsNotADirectory)
{
    // A TMPDIR that names a regular file cannot hold any endpoint, so the lookup reports no endpoint.
    const fs::path notADirectory = Dir() / "not_a_directory";
    CreateRegularFile(notADirectory);
    UseTempDir(notADirectory.string());

    EXPECT_EQ(client::ResumeRuntime(testPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeFallsBackToDefaultTempDirWhenTempDirIsEmptyOrUnset)
{
    // An empty TMPDIR value is treated as an unset one: both fall back to the default temp directory. The PID
    // cannot belong to any process, so the default directory holds no endpoint for it, no matter which runtimes
    // are running on the machine.
    constexpr uint32_t impossiblePid = std::numeric_limits<uint32_t>::max();
    UseTempDir("");
    EXPECT_EQ(client::ResumeRuntime(impossiblePid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));

    ::unsetenv("TMPDIR");
    EXPECT_EQ(client::ResumeRuntime(impossiblePid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeSucceedsWithTrailingSlashInTempDir)
{
    // macOS sets TMPDIR with a trailing slash, so the endpoint path must still be joined correctly.
    UseTempDir(Dir().string() + "/");
    EXPECT_EQ(Resume(Respond(OkFrame())), S_OK);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeIgnoresEndpointOfAnotherPid)
{
    CreateSocketFile(Dir() / SocketName(std::to_string(testPid + 1), pTestKey));

    EXPECT_EQ(client::ResumeRuntime(testPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeSucceedsForPidZero)
{
    // The socket name of PID 0 holds the shortest PID the runtime can write. Its single zero digit must not be
    // taken for a leading zero, so a complete exchange has to work for this PID as well.
    EXPECT_EQ(ResumeForPid(0U, Respond(OkFrame())), S_OK);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeSucceedsForMaximumPid)
{
    // The largest 32-bit PID is ten digits long, the longest PID that an endpoint name can hold. A complete
    // exchange has to work for this PID as well.
    EXPECT_EQ(ResumeForPid(std::numeric_limits<uint32_t>::max(), Respond(OkFrame())), S_OK);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeIgnoresMalformedEndpointNames)
{
    // Only a name that parses as "dotnet-diagnostic-{pid}-{key}-socket" is an endpoint of the runtime, no matter
    // how close a socket file name comes to it: wrong prefix, empty or malformed PID, missing, empty or
    // non-numeric key, or text after the suffix. Every one of these names is ignored, and the lookup reports no
    // endpoint.
    const std::array<std::string, 10> malformedNames{
        "xdotnet-diagnostic-" + std::to_string(testPid) + "-" + pTestKey + "-socket",
        SocketName("", pTestKey),
        SocketName("0" + std::to_string(testPid), pTestKey),
        SocketName(std::to_string(testPid) + "1234567", pTestKey),
        SocketName(std::to_string(testPid) + "1", pTestKey),
        SocketName(std::to_string(testPid) + "x", pTestKey),
        "dotnet-diagnostic-" + std::to_string(testPid) + "-socket",
        SocketName(std::to_string(testPid), ""),
        SocketName(std::to_string(testPid), "key"),
        SocketName(std::to_string(testPid), pTestKey) + "x",
    };

    for (const std::string &name : malformedNames)
    {
        CreateSocketFile(Dir() / name);
        EXPECT_EQ(client::ResumeRuntime(testPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) << name;
    }
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeUsesLexicallySmallestEndpointWhenSeveralMatch)
{
    // Two socket files match the PID, but only the lexically smallest one has a listening server, so a
    // client that picks the other endpoint fails to connect.
    CreateSocketFile(Dir() / SocketName(std::to_string(testPid), "1800000000000"));
    EXPECT_EQ(Resume(Respond(OkFrame())), S_OK);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeFailsWhenLexicallySmallestEndpointHasNoListener)
{
    // Two socket files match the PID, but only the lexically larger one has a listening server: the client
    // must use the lexically smallest endpoint and fail, without falling back to the second candidate.
    CreateSocketFile(Dir() / SocketName(std::to_string(testPid), "1600000000000"));
    FileDescriptor listener = Listen(EndpointPath());
    ASSERT_GE(listener.Get(), 0);

    EXPECT_EQ(client::ResumeRuntime(testPid), E_FAIL);

    // Closing the listener leaves the socket file in the file system, so the endpoint is removed right away.
    listener.Reset();
    ExpectEndpointRemoved(EndpointPath());
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeSendsRequestOnlyToLexicallySmallestEndpoint)
{
    // Two endpoints match the PID and both have a listening server: the request must go to the lexically
    // smallest one, so the other server is not contacted at all.
    const FileDescriptor otherListener =
        Listen((Dir() / SocketName(std::to_string(testPid), "1800000000000")).string());
    ASSERT_GE(otherListener.Get(), 0);

    EXPECT_EQ(Resume(Respond(OkFrame())), S_OK);

    // No connection may arrive at the lexically larger endpoint.
    pollfd pfd{};
    pfd.fd = otherListener.Get();
    pfd.events = POLLIN;
    EXPECT_EQ(::poll(&pfd, 1, 100), 0) << "a connection arrived at the lexically larger endpoint";
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeReportsNotFoundWhenLexicallySmallestEndpointIsNotASocket)
{
    // Two names match the PID, but the lexically smallest one is a regular file: the client inspects only the
    // lexically smallest candidate and reports it as not found, without falling back to the socket under the
    // lexically larger name.
    CreateRegularFile(Dir() / SocketName(std::to_string(testPid), "1600000000000"));
    FileDescriptor listener = Listen(EndpointPath());
    ASSERT_GE(listener.Get(), 0);

    EXPECT_EQ(client::ResumeRuntime(testPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));

    // Closing the listener leaves the socket file in the file system, so the endpoint is removed right away.
    listener.Reset();
    ExpectEndpointRemoved(EndpointPath());
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeRejectsRegularFileAsEndpoint)
{
    CreateRegularFile(EndpointPath());
    EXPECT_EQ(client::ResumeRuntime(testPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeFailsWhenEndpointPathIsTooLong)
{
    // The socket name matches, but the full path does not fit into sockaddr_un::sun_path.
    const fs::path longDir = Dir() / std::string(120, 'a') / std::string(120, 'b');
    std::error_code ec;
    fs::create_directories(longDir, ec);
    ASSERT_FALSE(ec) << ec.message();
    CreateRegularFile(longDir / EndpointName());
    UseTempDir(longDir.string());

    EXPECT_EQ(client::ResumeRuntime(testPid), E_FAIL);
}

} // unnamed namespace

#endif // defined(__APPLE__) || defined(__linux__)
