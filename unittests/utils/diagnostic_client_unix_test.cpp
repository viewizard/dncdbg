// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// POSIX behavior of the Diagnostic IPC client on macOS and Linux (utils/diagnostic_client.cpp together with
// utils/diagnostic_ipc_unix.cpp). A fake runtime server listens on a Unix domain socket placed in a private
// TMPDIR, so every ResumeRuntime() call runs the real endpoint lookup, connect, request, response and
// payload handling.
#if defined(__APPLE__) || defined(__linux__)

#include "utils/diagnostic_client.h"
#include "utils/diagnostic_ipc.h"
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <gtest/gtest.h>
#include <limits>
#include <palrt.h> // S_OK, E_FAIL, FAILED, HRESULT_FROM_WIN32 (via pal.h chain)
#include <poll.h>
#include <random>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <utility>

namespace
{

namespace fs = std::filesystem;
namespace client = dncdbg::DiagnosticClient;
namespace ipc = dncdbg::DiagnosticIpc;

// PID of the fake runtime. Its endpoint lives in a private temp directory, so it cannot collide with a real process.
constexpr uint32_t testPid = 4242;
// Disambiguation key of the endpoint name. The runtime uses a decimal value here.
constexpr const char *testKey = "1700000000000";

// Listen backlog of the fake runtime.
constexpr int backlog = 8;
// Upper bound for the fake runtime to wait for a client, so that a broken client fails the test instead of hanging it.
constexpr int peerTimeoutMs = 10000;
// Upper bound for every blocking read on the fake runtime side.
constexpr time_t peerTimeoutSec = 10;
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

// Name of the runtime's default diagnostic socket for testPid.
std::string EndpointName()
{
    return "dotnet-diagnostic-" + std::to_string(testPid) + "-" + testKey + "-socket";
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
            static_cast<void>(::close(m_fd));
            m_fd = -1;
        }
    }

  private:

    int m_fd = -1;
};

// Creates a uniquely named directory under /tmp. The macOS temporary directory is too long for socket
// paths (sun_path holds only 104 bytes there), so /tmp is used for every socket file.
fs::path CreateTestDirectory()
{
    std::random_device randomDevice;
    const fs::path dir = fs::path("/tmp") / ("dncdbg_client_test_" + std::to_string(randomDevice()));
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
    {
        ADD_FAILURE() << "Failed to create directory " << dir.string() << ": " << ec.message();
    }
    return dir;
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

// Builds the address of a Unix domain socket. The caller guarantees that the path fits into sun_path.
sockaddr_un MakeAddress(const std::string &path)
{
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.data(), path.size()); // NOLINT(cppcoreguidelines-pro-bounds-array-to-pointer-decay)
    return addr;
}

// Creates a listening socket bound to `path`. The returned descriptor is invalid on failure.
FileDescriptor Listen(const std::string &path)
{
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
    static_cast<void>(::setsockopt(connection.Get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));
#ifdef SO_NOSIGPIPE
    // macOS: a write to a closed client must fail with EPIPE, not raise SIGPIPE.
    const int noSigPipe = 1;
    static_cast<void>(::setsockopt(connection.Get(), SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, sizeof(noSigPipe)));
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

// Behavior of the fake runtime for one ResumeRuntime exchange.
struct ServerScript
{
    // Bytes sent after the request has been read.
    std::string response;
    // 0: send the response at once; otherwise send it in pieces of this size, with a short pause between pieces.
    size_t chunkSize = 0;
    // false: close the connection right after accept(), without reading the request.
    bool readRequest = true;
    // When valid, keep the connection open until this future becomes ready (the client then sees silence).
    std::shared_future<void> hold;
};

// Script that answers with `response` and nothing else.
ServerScript Respond(std::string response)
{
    ServerScript script;
    script.response = std::move(response);
    return script;
}

// Fake runtime: accepts one connection, reads the request, sends the scripted response and closes.
// Returns the request bytes that were received.
std::string RunServer(FileDescriptor listener, ServerScript script)
{
    const FileDescriptor connection = Accept(listener.Get());
    if (connection.Get() < 0 || !script.readRequest)
    {
        return {};
    }

    std::string request = ReadBytes(connection.Get(), ipc::headerSize);

    if (script.chunkSize == 0)
    {
        static_cast<void>(WriteBytes(connection.Get(), script.response));
    }
    else
    {
        for (size_t offset = 0; offset < script.response.size(); offset += script.chunkSize)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds{5});
            if (!WriteBytes(connection.Get(), std::string_view(script.response).substr(offset, script.chunkSize)))
            {
                break;
            }
        }
    }

    if (script.hold.valid())
    {
        script.hold.wait();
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
        if (const char *tmp = std::getenv("TMPDIR"); tmp != nullptr)
        {
            m_hadTmpDir = true;
            m_savedTmpDir = tmp;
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
            static_cast<void>(::unsetenv("TMPDIR"));
        }

        std::error_code ec;
        fs::remove_all(m_dir, ec);
    }

    // Points the endpoint discovery at `dir`, the way a user sets TMPDIR.
    static void UseTempDir(const std::string &dir)
    {
        static_cast<void>(::setenv("TMPDIR", dir.c_str(), 1));
    }

    [[nodiscard]] const fs::path &Dir() const
    {
        return m_dir;
    }

    [[nodiscard]] std::string EndpointPath() const
    {
        return (m_dir / EndpointName()).string();
    }

    // Runs one ResumeRuntime exchange against a fake runtime that follows `script`. The socket file of the
    // previous exchange is removed first, so the endpoint can be bound again.
    HRESULT Resume(const ServerScript &script, std::string *receivedRequest = nullptr)
    {
        std::error_code ec;
        fs::remove(EndpointPath(), ec);

        FileDescriptor listener = Listen(EndpointPath());
        if (listener.Get() < 0)
        {
            return E_FAIL;
        }

        auto server = std::async(std::launch::async, RunServer, std::move(listener), script);
        const HRESULT hr = client::ResumeRuntime(testPid);
        std::string request = server.get();
        if (receivedRequest != nullptr)
        {
            *receivedRequest = std::move(request);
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

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeSucceedsWhenOkResponseCarriesPayload)
{
    // The success response has no defined payload. Any payload is drained and ignored, and the call still succeeds.
    const std::string frame = MakeFrame(24, 0xFF, 0x00, Int32Bytes(ipc::DS_IPC_E_FAIL));
    EXPECT_EQ(Resume(Respond(frame)), S_OK);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeSucceedsWhenResponseIsDeliveredInPieces)
{
    ServerScript script = Respond(OkFrame());
    script.chunkSize = 3;
    EXPECT_EQ(Resume(script), S_OK);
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

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeDrainsOversizedErrorPayloadAndReturnsHResult)
{
    // The HRESULT is followed by more payload than the client interprets; the remainder must be drained.
    const std::string frame =
        MakeFrame(static_cast<uint16_t>(ipc::headerSize + sizeof(int32_t) + drainPayloadSize), 0xFF, 0xFF,
                  Int32Bytes(ipc::DS_IPC_E_INVALIDARG) + std::string(drainPayloadSize, 'x'));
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
    // An error response must carry the whole 4-byte HRESULT.
    EXPECT_EQ(Resume(Respond(MakeFrame(okFrameSize, 0xFF, 0xFF))), ipc::DS_IPC_E_BAD_ENCODING);
    EXPECT_EQ(Resume(Respond(MakeFrame(22, 0xFF, 0xFF, std::string(2, '\0')))), ipc::DS_IPC_E_BAD_ENCODING);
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
    EXPECT_EQ(Resume(Respond(MakeFrame(okFrameSize, 0xFF, 0x02))), ipc::DS_IPC_E_BAD_ENCODING);
    EXPECT_EQ(Resume(Respond(MakeFrame(okFrameSize, 0xFF, 0x01))), ipc::DS_IPC_E_BAD_ENCODING);
    EXPECT_EQ(Resume(Respond(MakeFrame(okFrameSize, 0x04, 0x01))), ipc::DS_IPC_E_BAD_ENCODING);
    // A command set 0x04 response with an error payload is not an error response either.
    EXPECT_EQ(Resume(Respond(MakeFrame(errorFrameSize, 0x04, 0xFF, Int32Bytes(ipc::DS_IPC_E_FAIL)))),
              ipc::DS_IPC_E_BAD_ENCODING);
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeRejectsMalformedHeaders)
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

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeRejectsServerClosingWhileDrainingPayload)
{
    // The header announces 100 bytes after the HRESULT, but only 10 arrive.
    const std::string frame = MakeFrame(static_cast<uint16_t>(ipc::headerSize + sizeof(int32_t) + 100), 0xFF, 0xFF,
                                        Int32Bytes(ipc::DS_IPC_E_FAIL) + std::string(10, 'x'));
    EXPECT_EQ(Resume(Respond(frame)), ipc::DS_IPC_E_BAD_ENCODING);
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
    std::error_code ec;
    fs::remove(EndpointPath(), ec);
    static_cast<void>(Listen(EndpointPath()));

    EXPECT_EQ(client::ResumeRuntime(testPid), E_FAIL);
}

// Waits for the full I/O timeout (ioTimeoutMs, 2 seconds): the server accepts and reads the request, then stays silent.
TEST_F(DiagnosticClientUnixTest, ResumeRuntimeFailsWhenServerNeverAnswers)
{
    std::promise<void> release;
    ServerScript script;
    script.hold = release.get_future().share();

    std::error_code ec;
    fs::remove(EndpointPath(), ec);
    FileDescriptor listener = Listen(EndpointPath());
    ASSERT_GE(listener.Get(), 0);
    auto server = std::async(std::launch::async, RunServer, std::move(listener), script);

    const auto start = std::chrono::steady_clock::now();
    const HRESULT hr = client::ResumeRuntime(testPid);
    const auto elapsed = std::chrono::steady_clock::now() - start;

    release.set_value();
    static_cast<void>(server.get());

    EXPECT_EQ(hr, ipc::DS_IPC_E_BAD_ENCODING);
    EXPECT_GE(elapsed, std::chrono::milliseconds{1500});
}

// ---------------------------------------------------------------------------
// Endpoint discovery as seen through ResumeRuntime
// ---------------------------------------------------------------------------

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeReportsNotFoundWhenTempDirIsEmpty)
{
    EXPECT_EQ(client::ResumeRuntime(testPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeReportsNotFoundWhenTempDirDoesNotExist)
{
    UseTempDir((Dir() / "missing").string());
    EXPECT_EQ(client::ResumeRuntime(testPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

TEST_F(DiagnosticClientUnixTest, ResumeRuntimeIgnoresEndpointOfAnotherPid)
{
    const std::string other = "dotnet-diagnostic-" + std::to_string(testPid + 1) + "-" + testKey + "-socket";
    static_cast<void>(Listen((Dir() / other).string()));

    EXPECT_EQ(client::ResumeRuntime(testPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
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
