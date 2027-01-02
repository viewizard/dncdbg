// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// POSIX behavior of the Diagnostic IPC transport on macOS and Linux (utils/diagnostic_ipc_unix.cpp):
// endpoint discovery, stream connect, and the read / write loops with their timeouts.
#if defined(__APPLE__) || defined(__linux__)

#include "utils/diagnostic_ipc.h"
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <future>
#include <gtest/gtest.h>
#include <limits>
#include <palrt.h> // S_OK, E_FAIL, FAILED, HRESULT_FROM_WIN32 (via pal.h chain)
#include <random>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace
{

namespace fs = std::filesystem;
namespace ipc = DNCDbg::DiagnosticIpc;

using ipc::invalidIpcHandle;
using ipc::IpcHandle;

// sockaddr_un::sun_path capacity, including the terminating NUL. Longer paths are rejected by the implementation.
constexpr size_t sunPathSize = sizeof(sockaddr_un::sun_path);

// Listen backlog for the test servers.
constexpr int backlog = 8;

// Read and write timeout of an accepted connection, so that a peer side stalled by a broken implementation
// fails the test instead of hanging the whole run: the timeout ends the wait well before the 10-second test
// watchdog (see gtest_main.cpp) fires.
constexpr time_t peerTimeoutSec = 5;

// Payload big enough to overflow the socket buffers of both Linux and macOS.
constexpr size_t largePayloadSize = 8U * 1024U * 1024U;

// Size of the alphabet that MakePayload() builds the payload bytes from.
constexpr size_t alphabetSize = 26;

// Value that the tests store in an output handle before the call, so that a handle the call leaves alone is
// easy to spot.
constexpr IpcHandle staleHandleValue = 42;

// Size of the read buffer of the test whose peer closes the connection after sending fewer bytes than the read
// asks for.
constexpr size_t smallReadBufferSize = 10;

// Chunk size and delay between chunks for the payloads that the tests write in pieces.
constexpr size_t payloadChunkSize = 100;
constexpr int chunkDelayMs = 20;

// Delay of the peer before it starts serving the connection in the tests where the transport layer must wait
// for the peer instead of failing. The delay is well below ioTimeoutMs, so the wait ends and the call succeeds.
constexpr std::chrono::milliseconds peerDelay{300};

// Lower bound of the wait for the I/O timeout of the transport layer. The implementation waits ioTimeoutMs, and the
// margin below that value keeps the check stable when the wait ends a little early.
constexpr std::chrono::milliseconds minIoTimeoutWait{1500};

// Creates a uniquely named directory under /tmp. The macOS temporary directory is too long for socket
// paths (sun_path holds only 104 bytes there), so /tmp is used for every socket file. The process id
// keeps the name unique across concurrent test runs.
fs::path CreateTestDirectory()
{
    std::random_device randomDevice;
    const std::string name = "dncdbg_ipc_test_" + std::to_string(::getpid()) + "_" + std::to_string(randomDevice());
    const fs::path dir = fs::path("/tmp") / name;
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

// Builds the address of a Unix domain socket. The caller guarantees that the path fits into sun_path.
sockaddr_un MakeAddress(const std::string &path)
{
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.data(), path.size()); // NOLINT(cppcoreguidelines-pro-bounds-array-to-pointer-decay)
    return addr;
}

// Creates an AF_UNIX socket of `type` bound to `path`. The returned descriptor is invalid on failure.
FileDescriptor BindSocket(int type, const std::string &path)
{
    FileDescriptor bound(::socket(AF_UNIX, type, 0));
    if (bound.Get() < 0)
    {
        ADD_FAILURE() << "socket() failed, errno=" << errno;
        return bound;
    }

    const sockaddr_un addr = MakeAddress(path);
    if (::bind(bound.Get(), reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0)
    {
        ADD_FAILURE() << "bind() failed for " << path << ", errno=" << errno;
        bound.Reset();
    }
    return bound;
}

// Creates a listening socket bound to `path`. The returned descriptor is invalid on failure.
FileDescriptor Listen(const std::string &path)
{
    FileDescriptor listener = BindSocket(SOCK_STREAM, path);
    if (listener.Get() >= 0 && ::listen(listener.Get(), backlog) != 0)
    {
        ADD_FAILURE() << "listen() failed, errno=" << errno;
        listener.Reset();
    }
    return listener;
}

// Accepts one pending connection. Reads and writes on the accepted socket time out, so a broken
// implementation cannot hang the test.
FileDescriptor Accept(const FileDescriptor &listener)
{
    FileDescriptor connection(::accept(listener.Get(), nullptr, nullptr));
    if (connection.Get() < 0)
    {
        ADD_FAILURE() << "accept() failed, errno=" << errno;
        return connection;
    }

    timeval timeout{};
    timeout.tv_sec = peerTimeoutSec;
    ::setsockopt(connection.Get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    ::setsockopt(connection.Get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    return connection;
}

// Creates a socket file at `path`, as the runtime does for its diagnostic endpoint. The listener is closed
// again right away; the file itself stays in the file system.
void CreateSocketFile(const fs::path &path)
{
    Listen(path.string());
}

// Verifies that `handle` is a closed descriptor. No descriptor is opened between the call under test and this
// check, so the number cannot have been reused in the meantime.
void ExpectDescriptorClosed(IpcHandle handle)
{
    errno = 0;
    const int descriptorFlags = ::fcntl(handle, F_GETFD, 0);
    const int error = errno;
    EXPECT_EQ(descriptorFlags, -1);
    EXPECT_EQ(error, EBADF);
}

// Returns the number of the lowest free descriptor at the moment of the call. The probe socket is closed again
// before the return, so the returned number is free for the next caller as well: a descriptor that the code under
// test did not release takes this number away and moves the next free number above it.
int LowestFreeDescriptor()
{
    const FileDescriptor probe(::socket(AF_UNIX, SOCK_STREAM, 0));
    return probe.Get();
}

// Blocking write from the peer side of the connection. Returns false on failure.
bool WriteBytes(int fd, std::string_view data)
{
    size_t sent = 0;
    while (sent < data.size())
    {
        const ssize_t written = ::write(fd, data.data() + sent, data.size() - sent);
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

// Reads up to `size` bytes on the peer side. Stops early on EOF or timeout, so the caller compares the
// result instead of blocking.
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

std::vector<uint8_t> ToBytes(const std::string &text)
{
    return {text.cbegin(), text.cend()};
}

std::string ToString(const std::vector<uint8_t> &bytes)
{
    return {bytes.cbegin(), bytes.cend()};
}

// Fixture: every test gets its own directory under /tmp. TMPDIR is restored after each test, and a socket
// file created in the real /tmp is removed.
class DiagnosticIpcUnixTest : public ::testing::Test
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
    }

    void TearDown() override
    {
        if (m_hadTmpDir)
        {
            ::setenv("TMPDIR", m_savedTmpDir.c_str(), 1);
        }
        else
        {
            ::unsetenv("TMPDIR");
        }

        if (!m_defaultTmpSocket.empty())
        {
            ExpectEndpointRemoved(m_defaultTmpSocket);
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

    [[nodiscard]] std::string SocketPath(const std::string &name) const
    {
        return (m_dir / name).string();
    }

    void SetDefaultTmpSocket(fs::path path)
    {
        m_defaultTmpSocket = std::move(path);
    }

  private:

    fs::path m_dir;
    bool m_hadTmpDir = false;
    std::string m_savedTmpDir;
    fs::path m_defaultTmpSocket;
};

// ---------------------------------------------------------------------------
// IpcEndpointResolve: endpoint discovery in the temp directory
// ---------------------------------------------------------------------------

TEST_F(DiagnosticIpcUnixTest, EndpointResolveReturnsNotFoundWhenTempDirHasNoEntries)
{
    UseTempDir(Dir().string());

    std::string endpoint = "stale";
    EXPECT_EQ(ipc::IpcEndpointResolve(1234, endpoint), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    EXPECT_TRUE(endpoint.empty());
}

TEST_F(DiagnosticIpcUnixTest, EndpointResolveClosesTempDirectoryDescriptor)
{
    // The scan opens the temp directory, so every outcome of the lookup must release that descriptor as well:
    // a leaked descriptor would move the next free descriptor above the value it has now.
    const int expectedDescriptor = LowestFreeDescriptor();
    ASSERT_GE(expectedDescriptor, 0);
    UseTempDir(Dir().string());

    std::string endpoint;
    EXPECT_EQ(ipc::IpcEndpointResolve(1234, endpoint), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    EXPECT_EQ(LowestFreeDescriptor(), expectedDescriptor);

    const std::string name = "dotnet-diagnostic-1234-5-socket";
    CreateSocketFile(Dir() / name);
    EXPECT_EQ(ipc::IpcEndpointResolve(1234, endpoint), S_OK);
    EXPECT_EQ(LowestFreeDescriptor(), expectedDescriptor);
}

TEST_F(DiagnosticIpcUnixTest, EndpointResolveReturnsNotFoundWhenTempDirDoesNotExist)
{
    UseTempDir((Dir() / "missing").string());

    std::string endpoint = "stale";
    EXPECT_EQ(ipc::IpcEndpointResolve(1234, endpoint), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    EXPECT_TRUE(endpoint.empty());
}

TEST_F(DiagnosticIpcUnixTest, EndpointResolveReturnsNotFoundWhenTempDirIsAFile)
{
    // A regular file instead of a directory cannot hold endpoints, and must not be mistaken for an empty one.
    CreateRegularFile(Dir() / "temp");
    UseTempDir((Dir() / "temp").string());

    std::string endpoint = "stale";
    EXPECT_EQ(ipc::IpcEndpointResolve(1234, endpoint), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    EXPECT_TRUE(endpoint.empty());
}

TEST_F(DiagnosticIpcUnixTest, EndpointResolveFindsSocketForPid)
{
    const std::string name = "dotnet-diagnostic-1234-1700000000000-socket";
    CreateSocketFile(Dir() / name);
    UseTempDir(Dir().string());

    std::string endpoint = "stale";
    EXPECT_EQ(ipc::IpcEndpointResolve(1234, endpoint), S_OK);
    EXPECT_EQ(endpoint, (Dir() / name).string());
}

TEST_F(DiagnosticIpcUnixTest, EndpointResolveDoesNotDuplicateSeparatorForTrailingSlash)
{
    // macOS sets TMPDIR with a trailing slash, so both forms must produce a single separator.
    const std::string name = "dotnet-diagnostic-1234-1700000000000-socket";
    CreateSocketFile(Dir() / name);
    UseTempDir(Dir().string() + "/");

    std::string endpoint = "stale";
    EXPECT_EQ(ipc::IpcEndpointResolve(1234, endpoint), S_OK);
    EXPECT_EQ(endpoint, (Dir() / name).string());
}

TEST_F(DiagnosticIpcUnixTest, EndpointResolveIgnoresSocketsOfOtherPids)
{
    // Prefix-related PIDs (123, 12345, 4123) must not match 1234.
    CreateSocketFile(Dir() / "dotnet-diagnostic-123-1-socket");
    CreateSocketFile(Dir() / "dotnet-diagnostic-12345-1-socket");
    CreateSocketFile(Dir() / "dotnet-diagnostic-4123-1-socket");
    UseTempDir(Dir().string());

    std::string endpoint = "stale";
    EXPECT_EQ(ipc::IpcEndpointResolve(1234, endpoint), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    EXPECT_TRUE(endpoint.empty());

    const std::string name = "dotnet-diagnostic-1234-1-socket";
    CreateSocketFile(Dir() / name);
    EXPECT_EQ(ipc::IpcEndpointResolve(1234, endpoint), S_OK);
    EXPECT_EQ(endpoint, (Dir() / name).string());
}

TEST_F(DiagnosticIpcUnixTest, EndpointResolveRejectsEntriesThatAreNotSockets)
{
    CreateRegularFile(Dir() / "dotnet-diagnostic-1234-5-socket");
    std::error_code ec;
    fs::create_directories(Dir() / "dotnet-diagnostic-1234-6-socket", ec);
    ASSERT_FALSE(ec) << ec.message();
    UseTempDir(Dir().string());

    std::string endpoint = "stale";
    EXPECT_EQ(ipc::IpcEndpointResolve(1234, endpoint), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    EXPECT_TRUE(endpoint.empty());
}

TEST_F(DiagnosticIpcUnixTest, EndpointResolveRejectsMalformedSocketNames)
{
    // Every name below has the shape of a diagnostic socket name but breaks one rule of the format. Each name is
    // added and checked on its own, so a name that the lookup accepts is reported with the offending name.
    const std::array<std::string, 17> malformed{
        "dotnet-diagnostic--socket",              // prefix and suffix with nothing in between
        "dotnet-diagnostic-",                     // prefix only
        "dotnet-diagnostic-1234-12345678",        // missing suffix
        "dotnet-diagnostic-1234-socket",          // no disambiguation key
        "dotnet-diagnostic-1234--socket",         // empty disambiguation key
        "dotnet-diagnostic-1234-abc-socket",      // non-numeric disambiguation key
        "dotnet-diagnostic-1234-567abc-socket",   // letters after the digits of the disambiguation key
        "dotnet-diagnostic-1234-5-6-socket",      // second dash inside the disambiguation key
        "dotnet-diagnostic-1234-5-sockets",       // wrong suffix
        "dotnet-diagnostic-1234-5-SOCKET",        // suffix is case-sensitive
        "dotnet-diagnostic-1234-5-socket-x",      // trailing characters
        "xdotnet-diagnostic-1234-5-socket",       // wrong prefix
        "dotnet-diagnostic-1234x-5-socket",       // non-digit right after the PID
        "dotnet-diagnostic-+1234-5-socket",       // plus sign in the PID
        "dotnet-diagnostic-01234-5-socket",       // leading zero: the runtime never writes one
        "dotnet-diagnostic-12345678901-5-socket", // PID longer than uint32_t can hold
        "dotnet-diagnostic--5-socket",            // empty PID
    };
    UseTempDir(Dir().string());

    for (const std::string &name : malformed)
    {
        SCOPED_TRACE(name);

        CreateSocketFile(Dir() / name);

        std::string endpoint = "stale";
        EXPECT_EQ(ipc::IpcEndpointResolve(1234, endpoint), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
        EXPECT_TRUE(endpoint.empty());
    }
}

TEST_F(DiagnosticIpcUnixTest, EndpointResolveAcceptsPidZeroAndRejectsLeadingZeros)
{
    CreateSocketFile(Dir() / "dotnet-diagnostic-00-7-socket");
    UseTempDir(Dir().string());

    std::string endpoint = "stale";
    EXPECT_EQ(ipc::IpcEndpointResolve(0, endpoint), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    EXPECT_TRUE(endpoint.empty());

    const std::string name = "dotnet-diagnostic-0-7-socket";
    CreateSocketFile(Dir() / name);
    EXPECT_EQ(ipc::IpcEndpointResolve(0, endpoint), S_OK);
    EXPECT_EQ(endpoint, (Dir() / name).string());
}

TEST_F(DiagnosticIpcUnixTest, EndpointResolveAcceptsDisambiguationKeyWithLeadingZeros)
{
    // Only the PID must be canonical: the disambiguation key is opaque to this client, so a key with a leading
    // zero still matches.
    const std::string name = "dotnet-diagnostic-1234-007-socket";
    CreateSocketFile(Dir() / name);
    UseTempDir(Dir().string());

    std::string endpoint = "stale";
    EXPECT_EQ(ipc::IpcEndpointResolve(1234, endpoint), S_OK);
    EXPECT_EQ(endpoint, (Dir() / name).string());
}

TEST_F(DiagnosticIpcUnixTest, EndpointResolveAcceptsMaximumPid)
{
    // 4294967296 does not fit into uint32_t and must not be mistaken for UINT32_MAX. The 11-digit name starts with
    // the digits of UINT32_MAX, so a parser that cut the digit run at the maximum PID length would match it.
    CreateSocketFile(Dir() / "dotnet-diagnostic-4294967296-7-socket");
    CreateSocketFile(Dir() / "dotnet-diagnostic-42949672950-7-socket");
    UseTempDir(Dir().string());

    std::string endpoint = "stale";
    EXPECT_EQ(ipc::IpcEndpointResolve(std::numeric_limits<uint32_t>::max(), endpoint),
              HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    EXPECT_TRUE(endpoint.empty());

    const std::string name = "dotnet-diagnostic-" + std::to_string(std::numeric_limits<uint32_t>::max()) + "-7-socket";
    CreateSocketFile(Dir() / name);
    EXPECT_EQ(ipc::IpcEndpointResolve(std::numeric_limits<uint32_t>::max(), endpoint), S_OK);
    EXPECT_EQ(endpoint, (Dir() / name).string());
}

TEST_F(DiagnosticIpcUnixTest, EndpointResolvePicksLexicallySmallestNameWhenSeveralMatch)
{
    // A directory lists its entries in no particular file system order, so the lookup must not depend on it: the
    // lexically smallest name wins, and "...-10-..." sorts before "...-100-...", which sorts before "...-9-...",
    // although 9 is the smallest key numerically.
    CreateSocketFile(Dir() / "dotnet-diagnostic-42-300-socket");
    CreateSocketFile(Dir() / "dotnet-diagnostic-42-100-socket");
    CreateSocketFile(Dir() / "dotnet-diagnostic-42-200-socket");
    CreateSocketFile(Dir() / "dotnet-diagnostic-42-9-socket");
    CreateSocketFile(Dir() / "dotnet-diagnostic-42-10-socket");
    UseTempDir(Dir().string());

    std::string endpoint = "stale";
    EXPECT_EQ(ipc::IpcEndpointResolve(42, endpoint), S_OK);
    EXPECT_EQ(endpoint, (Dir() / "dotnet-diagnostic-42-10-socket").string());
}

TEST_F(DiagnosticIpcUnixTest, EndpointResolveRejectsPathLongerThanSunPath)
{
    // The socket name matches, but the full path does not fit into sockaddr_un::sun_path. A regular file stands in
    // for the socket: no socket can be bound to a path the kernel refuses as an address in the first place.
    const fs::path longDir = Dir() / std::string(120, 'a') / std::string(120, 'b');
    std::error_code ec;
    fs::create_directories(longDir, ec);
    ASSERT_FALSE(ec) << ec.message();
    CreateRegularFile(longDir / "dotnet-diagnostic-1234-5-socket");
    UseTempDir(longDir.string());

    std::string endpoint = "stale";
    EXPECT_EQ(ipc::IpcEndpointResolve(1234, endpoint), E_FAIL);
    EXPECT_TRUE(endpoint.empty());
}

TEST_F(DiagnosticIpcUnixTest, EndpointResolveAcceptsPathJustUnderSunPathLimit)
{
    // The longest endpoint the discovery must accept: a full path of sun_path bytes without the terminating NUL.
    const std::string name = "dotnet-diagnostic-1234-5-socket";
    const std::string dir = Dir().string();
    // Two separators: one between the fixture directory and the subdirectory, one before the socket name.
    constexpr size_t separatorCount = 2;
    ASSERT_GT(sunPathSize - 1U, dir.size() + name.size() + separatorCount);
    const std::string subdir(sunPathSize - 1U - dir.size() - name.size() - separatorCount, 'a');
    const fs::path endpointDir = Dir() / subdir;
    std::error_code ec;
    fs::create_directories(endpointDir, ec);
    ASSERT_FALSE(ec) << ec.message();
    CreateSocketFile(endpointDir / name);
    UseTempDir(endpointDir.string());

    std::string endpoint = "stale";
    EXPECT_EQ(ipc::IpcEndpointResolve(1234, endpoint), S_OK);
    ASSERT_EQ(endpoint.size(), sunPathSize - 1U);
    EXPECT_EQ(endpoint, (endpointDir / name).string());
}

TEST_F(DiagnosticIpcUnixTest, EndpointResolveRejectsPathAtSunPathLimit)
{
    // One byte above the accepted path length: a full path of sun_path bytes does not fit into
    // sockaddr_un::sun_path with its terminating NUL. The length is checked before the entry type is looked at, so
    // a regular file stands in for the socket: no socket can be bound to a path the kernel refuses as an address.
    const std::string name = "dotnet-diagnostic-1234-5-socket";
    const std::string dir = Dir().string();
    constexpr size_t separatorCount = 2;
    ASSERT_GT(sunPathSize, dir.size() + name.size() + separatorCount + 1U);
    const std::string subdir(sunPathSize - dir.size() - name.size() - separatorCount, 'a');
    const fs::path endpointDir = Dir() / subdir;
    std::error_code ec;
    fs::create_directories(endpointDir, ec);
    ASSERT_FALSE(ec) << ec.message();
    CreateRegularFile(endpointDir / name);
    UseTempDir(endpointDir.string());

    std::string endpoint = "stale";
    EXPECT_EQ(ipc::IpcEndpointResolve(1234, endpoint), E_FAIL);
    EXPECT_TRUE(endpoint.empty());
}

TEST_F(DiagnosticIpcUnixTest, EndpointResolveUsesTmpWhenTempDirIsUnsetOrEmpty)
{
    // Without TMPDIR (or with an empty one) the lookup happens in /tmp. A PID far above pid_max keeps the
    // test socket from colliding with a real process.
    std::random_device randomDevice;
    const uint32_t pid = 3000000000U + static_cast<uint32_t>(randomDevice() % 1000000U);
    const std::string name = "dotnet-diagnostic-" + std::to_string(pid) + "-5-socket";
    SetDefaultTmpSocket(fs::path("/tmp") / name);
    CreateSocketFile(fs::path("/tmp") / name);

    ::unsetenv("TMPDIR");
    std::string endpoint = "stale";
    EXPECT_EQ(ipc::IpcEndpointResolve(pid, endpoint), S_OK);
    EXPECT_EQ(endpoint, "/tmp/" + name);

    UseTempDir("");
    endpoint.clear();
    EXPECT_EQ(ipc::IpcEndpointResolve(pid, endpoint), S_OK);
    EXPECT_EQ(endpoint, "/tmp/" + name);
}

// ---------------------------------------------------------------------------
// IpcStreamOpen / IpcStreamClose / IpcStreamGuard
// ---------------------------------------------------------------------------

TEST_F(DiagnosticIpcUnixTest, StreamOpenRejectsPathAtSunPathLimit)
{
    // A path of sun_path bytes does not fit into sockaddr_un::sun_path with its terminating NUL: it is rejected
    // up front, so no descriptor is opened and the lowest free descriptor stays free.
    const int expectedDescriptor = LowestFreeDescriptor();
    ASSERT_GE(expectedDescriptor, 0);

    IpcHandle handle = staleHandleValue;
    EXPECT_EQ(ipc::IpcStreamOpen(std::string(sunPathSize, 'a'), handle), E_FAIL);
    EXPECT_EQ(handle, invalidIpcHandle);

    EXPECT_EQ(LowestFreeDescriptor(), expectedDescriptor);
}

TEST_F(DiagnosticIpcUnixTest, StreamOpenAcceptsPathJustUnderSunPathLimit)
{
    // The longest path the transport must accept: sun_path without the terminating NUL.
    const std::string prefix = Dir().string() + "/";
    ASSERT_LT(prefix.size(), sunPathSize - 1U);
    const std::string path = prefix + std::string(sunPathSize - 1U - prefix.size(), 'a');
    ASSERT_EQ(path.size(), sunPathSize - 1U);

    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    EXPECT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    EXPECT_NE(handle, invalidIpcHandle);
}

TEST_F(DiagnosticIpcUnixTest, StreamOpenFailsWhenNoSocketExists)
{
    IpcHandle handle = invalidIpcHandle;
    EXPECT_EQ(ipc::IpcStreamOpen(SocketPath("missing.sock"), handle), E_FAIL);
    EXPECT_EQ(handle, invalidIpcHandle);
}

TEST_F(DiagnosticIpcUnixTest, StreamOpenFailsWhenEndpointIsEmpty)
{
    // An empty path is not a valid socket address: it is rejected up front, so no descriptor is opened and the
    // lowest free descriptor stays free.
    const int expectedDescriptor = LowestFreeDescriptor();
    ASSERT_GE(expectedDescriptor, 0);

    IpcHandle handle = staleHandleValue;
    EXPECT_EQ(ipc::IpcStreamOpen(std::string(), handle), E_FAIL);
    EXPECT_EQ(handle, invalidIpcHandle);

    EXPECT_EQ(LowestFreeDescriptor(), expectedDescriptor);
}

TEST_F(DiagnosticIpcUnixTest, StreamOpenFailsWhenPathIsRegularFile)
{
    const std::string path = SocketPath("not_a_socket");
    CreateRegularFile(path);

    IpcHandle handle = invalidIpcHandle;
    EXPECT_EQ(ipc::IpcStreamOpen(path, handle), E_FAIL);
    EXPECT_EQ(handle, invalidIpcHandle);
}

TEST_F(DiagnosticIpcUnixTest, StreamOpenFailsWhenEndpointIsNotAStreamSocket)
{
    // A datagram socket is a socket file as well, but a stream connection to it is refused.
    const std::string path = SocketPath("datagram.sock");
    const FileDescriptor datagram = BindSocket(SOCK_DGRAM, path);
    ASSERT_GE(datagram.Get(), 0);

    IpcHandle handle = staleHandleValue;
    EXPECT_EQ(ipc::IpcStreamOpen(path, handle), E_FAIL);
    EXPECT_EQ(handle, invalidIpcHandle);
}

TEST_F(DiagnosticIpcUnixTest, StreamOpenFailsWhenSocketFileHasNoListener)
{
    // A socket file left behind by a dead runtime: the path exists, but connect() is refused.
    const std::string path = SocketPath("stale.sock");
    CreateSocketFile(path);

    IpcHandle handle = staleHandleValue;
    EXPECT_EQ(ipc::IpcStreamOpen(path, handle), E_FAIL);
    EXPECT_EQ(handle, invalidIpcHandle);
}

TEST_F(DiagnosticIpcUnixTest, StreamOpenReleasesDescriptorWhenConnectFails)
{
    // The socket descriptor is created before connect() discovers that no endpoint listens at the path. The error
    // path must close it, so no descriptor is left behind: the next socket() call has to receive the same lowest
    // free number again.
    const int expectedDescriptor = LowestFreeDescriptor();
    ASSERT_GE(expectedDescriptor, 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(SocketPath("no_listener.sock"), handle), E_FAIL);
    EXPECT_EQ(handle, invalidIpcHandle);

    EXPECT_EQ(LowestFreeDescriptor(), expectedDescriptor);
}

TEST_F(DiagnosticIpcUnixTest, StreamOpenConnectsToListeningSocket)
{
    const std::string path = SocketPath("connect.sock");
    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    EXPECT_NE(handle, invalidIpcHandle);

    const FileDescriptor peer = Accept(listener);
    EXPECT_GE(peer.Get(), 0);
}

TEST_F(DiagnosticIpcUnixTest, StreamCloseReleasesDescriptor)
{
    const std::string path = SocketPath("close.sock");
    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    ipc::IpcStreamClose(handle);

    ExpectDescriptorClosed(handle);
}

TEST_F(DiagnosticIpcUnixTest, StreamGuardClosesDescriptorOnScopeExit)
{
    const std::string path = SocketPath("guard.sock");
    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    {
        const ipc::IpcStreamGuard guard(handle);
    }

    ExpectDescriptorClosed(handle);
}

TEST_F(DiagnosticIpcUnixTest, StreamCloseAcceptsInvalidHandle)
{
    // Must be a no-op, not a close(-1) call, which would set errno.
    errno = 0;
    ipc::IpcStreamClose(invalidIpcHandle);
    const int error = errno;
    EXPECT_EQ(error, 0);
}

// ---------------------------------------------------------------------------
// IpcStreamReadAll / IpcStreamWriteAll
// ---------------------------------------------------------------------------

TEST_F(DiagnosticIpcUnixTest, ReadAllAndWriteAllZeroLengthSucceedWithoutTouchingHandle)
{
    // The handle is invalid on purpose: a zero-length transfer must not reach the descriptor at all.
    EXPECT_EQ(ipc::IpcStreamReadAll(invalidIpcHandle, nullptr, 0), S_OK);
    EXPECT_EQ(ipc::IpcStreamWriteAll(invalidIpcHandle, nullptr, 0), S_OK);

    // On a valid handle a zero-length transfer must not send or consume a byte either: the connection still
    // works afterwards.
    const std::string path = SocketPath("zero_length.sock");
    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    const FileDescriptor peer = Accept(listener);
    ASSERT_GE(peer.Get(), 0);

    EXPECT_EQ(ipc::IpcStreamWriteAll(handle, nullptr, 0), S_OK);
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, nullptr, 0), S_OK);

    const std::vector<uint8_t> request = ToBytes("ping");
    ASSERT_EQ(ipc::IpcStreamWriteAll(handle, request.data(), request.size()), S_OK);
    EXPECT_EQ(ReadBytes(peer.Get(), request.size()), "ping");
}

TEST_F(DiagnosticIpcUnixTest, ReadAllAndWriteAllFailOnInvalidHandle)
{
    std::array<uint8_t, 4> buffer{};
    const std::array<uint8_t, 4> data{1, 2, 3, 4};
    EXPECT_EQ(ipc::IpcStreamReadAll(invalidIpcHandle, buffer.data(), buffer.size()), E_FAIL);
    EXPECT_EQ(ipc::IpcStreamWriteAll(invalidIpcHandle, data.data(), data.size()), E_FAIL);
}

TEST_F(DiagnosticIpcUnixTest, RoundTripTransfersDataInBothDirections)
{
    const std::string path = SocketPath("roundtrip.sock");
    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    const FileDescriptor peer = Accept(listener);
    ASSERT_GE(peer.Get(), 0);

    const std::vector<uint8_t> request = ToBytes("ping");
    ASSERT_EQ(ipc::IpcStreamWriteAll(handle, request.data(), request.size()), S_OK);
    EXPECT_EQ(ReadBytes(peer.Get(), request.size()), "ping");

    ASSERT_TRUE(WriteBytes(peer.Get(), "pong"));
    std::vector<uint8_t> response(4);
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, response.data(), response.size()), S_OK);
    EXPECT_EQ(ToString(response), "pong");
}

TEST_F(DiagnosticIpcUnixTest, ReadAllDoesNotReadBeyondRequestedLength)
{
    const std::string path = SocketPath("exact.sock");
    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    const FileDescriptor peer = Accept(listener);
    ASSERT_GE(peer.Get(), 0);

    ASSERT_TRUE(WriteBytes(peer.Get(), "abcdef"));

    std::vector<uint8_t> first(3);
    std::vector<uint8_t> second(3);
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, first.data(), first.size()), S_OK);
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, second.data(), second.size()), S_OK);
    EXPECT_EQ(ToString(first), "abc");
    EXPECT_EQ(ToString(second), "def");
}

TEST_F(DiagnosticIpcUnixTest, ReadAllAssemblesDataArrivingInPieces)
{
    const std::string path = SocketPath("pieces.sock");
    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    const FileDescriptor peer = Accept(listener);
    ASSERT_GE(peer.Get(), 0);

    // The peer sends the data in small pieces, so the reader most likely sees several partial reads.
    const std::string payload = MakePayload(300);
    auto writer = std::async(std::launch::async, [fd = peer.Get(), &payload]
    {
        for (size_t offset = 0; offset < payload.size(); offset += payloadChunkSize)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds{chunkDelayMs});
            if (!WriteBytes(fd, std::string_view(payload).substr(offset, payloadChunkSize)))
            {
                return false;
            }
        }
        return true;
    });

    std::vector<uint8_t> received(payload.size());
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, received.data(), received.size()), S_OK);
    EXPECT_TRUE(writer.get());
    EXPECT_EQ(ToString(received), payload);
}

TEST_F(DiagnosticIpcUnixTest, ReadAllWaitsForDataThatArrivesLater)
{
    // The first read() finds no data and returns EAGAIN, so the reader has to wait for the peer and must not
    // fail as long as the data arrives within the I/O timeout.
    const std::string path = SocketPath("delayed_read.sock");
    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    const FileDescriptor peer = Accept(listener);
    ASSERT_GE(peer.Get(), 0);

    auto writer = std::async(std::launch::async, [fd = peer.Get()]
    {
        std::this_thread::sleep_for(peerDelay);
        return WriteBytes(fd, "late");
    });

    std::vector<uint8_t> received(4);
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, received.data(), received.size()), S_OK);
    EXPECT_TRUE(writer.get());
    EXPECT_EQ(ToString(received), "late");
}

TEST_F(DiagnosticIpcUnixTest, ReadAllSucceedsWhenPeerClosesRightAfterTheData)
{
    // EOF is only an error while bytes are missing: once the requested length has arrived, the closed peer does
    // not fail the call.
    const std::string path = SocketPath("eof_after_data.sock");
    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    FileDescriptor peer = Accept(listener);
    ASSERT_GE(peer.Get(), 0);

    ASSERT_TRUE(WriteBytes(peer.Get(), "abc"));
    peer.Reset();

    std::vector<uint8_t> received(3);
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, received.data(), received.size()), S_OK);
    EXPECT_EQ(ToString(received), "abc");
}

TEST_F(DiagnosticIpcUnixTest, WriteAllDeliversLargePayloadWhilePeerReads)
{
    // Much larger than the socket buffers: WriteAll must wait for the reader and not fail.
    const std::string path = SocketPath("large.sock");
    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    const FileDescriptor peer = Accept(listener);
    ASSERT_GE(peer.Get(), 0);

    const std::string payload = MakePayload(largePayloadSize);
    auto reader =
        std::async(std::launch::async, [fd = peer.Get(), size = payload.size()] { return ReadBytes(fd, size); });

    EXPECT_EQ(ipc::IpcStreamWriteAll(handle, reinterpret_cast<const uint8_t *>(payload.data()), payload.size()), S_OK);
    const std::string received = reader.get();
    EXPECT_EQ(received.size(), payload.size());
    // A failing EXPECT_EQ would print both payloads in full, so only the comparison result is reported.
    EXPECT_TRUE(received == payload);
}

TEST_F(DiagnosticIpcUnixTest, WriteAllWaitsWhilePeerStartsReadingLate)
{
    // The payload overflows the socket buffers, so send() finds no room and returns EAGAIN: the writer has to
    // wait for the peer and must not fail as long as the peer starts draining within the I/O timeout.
    const std::string path = SocketPath("late_read.sock");
    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    const FileDescriptor peer = Accept(listener);
    ASSERT_GE(peer.Get(), 0);

    const std::string payload = MakePayload(largePayloadSize);
    auto reader = std::async(std::launch::async, [fd = peer.Get(), size = payload.size()]
    {
        std::this_thread::sleep_for(peerDelay);
        return ReadBytes(fd, size);
    });

    EXPECT_EQ(ipc::IpcStreamWriteAll(handle, reinterpret_cast<const uint8_t *>(payload.data()), payload.size()), S_OK);
    const std::string received = reader.get();
    EXPECT_EQ(received.size(), payload.size());
    // A failing EXPECT_EQ would print both payloads in full, so only the comparison result is reported.
    EXPECT_TRUE(received == payload);
}

TEST_F(DiagnosticIpcUnixTest, ReadAllDeliversLargePayloadWhilePeerWrites)
{
    // Much larger than the socket buffers: ReadAll must wait for the peer and not fail.
    const std::string path = SocketPath("large_read.sock");
    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    const FileDescriptor peer = Accept(listener);
    ASSERT_GE(peer.Get(), 0);

    const std::string payload = MakePayload(largePayloadSize);
    auto writer = std::async(std::launch::async, [fd = peer.Get(), &payload] { return WriteBytes(fd, payload); });

    std::vector<uint8_t> received(payload.size());
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, received.data(), received.size()), S_OK);
    EXPECT_TRUE(writer.get());
    EXPECT_EQ(received.size(), payload.size());
    // A failing EXPECT_EQ would print both payloads in full, so only the comparison result is reported.
    EXPECT_TRUE(ToString(received) == payload);
}

TEST_F(DiagnosticIpcUnixTest, ReadAllFailsWhenPeerClosesEarly)
{
    const std::string path = SocketPath("eof.sock");
    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    FileDescriptor peer = Accept(listener);
    ASSERT_GE(peer.Get(), 0);

    ASSERT_TRUE(WriteBytes(peer.Get(), "abc"));
    peer.Reset();

    std::vector<uint8_t> buffer(smallReadBufferSize, 0);
    EXPECT_EQ(ipc::IpcStreamReadAll(handle, buffer.data(), buffer.size()), E_FAIL);

    // The bytes that did arrive are handed to the caller before the missing ones are reported.
    EXPECT_EQ(buffer.at(0), 'a');
    EXPECT_EQ(buffer.at(1), 'b');
    EXPECT_EQ(buffer.at(2), 'c');
}

TEST_F(DiagnosticIpcUnixTest, WriteAllFailsWithoutRaisingSigPipeWhenPeerIsGone)
{
    // Writing to a closed socket must return an error. A raised SIGPIPE would terminate this test binary.
    const std::string path = SocketPath("sigpipe.sock");
    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    FileDescriptor peer = Accept(listener);
    ASSERT_GE(peer.Get(), 0);
    peer.Reset();

    const std::vector<uint8_t> data = ToBytes("payload");
    EXPECT_EQ(ipc::IpcStreamWriteAll(handle, data.data(), data.size()), E_FAIL);
}

// The two tests below wait for the full I/O timeout (ioTimeoutMs, 2 seconds each) and check that the call does
// not give up before it elapses.
TEST_F(DiagnosticIpcUnixTest, ReadAllFailsOnIoTimeoutWhenPeerSendsNothing)
{
    // The peer stays connected and silent: the read must give up after the I/O timeout.
    const std::string path = SocketPath("read_timeout.sock");
    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    const FileDescriptor peer = Accept(listener);
    ASSERT_GE(peer.Get(), 0);

    std::vector<uint8_t> buffer(1);
    const auto start = std::chrono::steady_clock::now();
    const HRESULT hr = ipc::IpcStreamReadAll(handle, buffer.data(), buffer.size());
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_EQ(hr, E_FAIL);
    EXPECT_GE(elapsed, minIoTimeoutWait);
}

TEST_F(DiagnosticIpcUnixTest, WriteAllFailsOnIoTimeoutWhenPeerNeverReads)
{
    // The payload overflows the socket buffers and the peer never reads: send() returns EAGAIN, and the
    // write must give up after the I/O timeout.
    const std::string path = SocketPath("write_timeout.sock");
    const FileDescriptor listener = Listen(path);
    ASSERT_GE(listener.Get(), 0);

    IpcHandle handle = invalidIpcHandle;
    ASSERT_EQ(ipc::IpcStreamOpen(path, handle), S_OK);
    const ipc::IpcStreamGuard guard(handle);
    const FileDescriptor peer = Accept(listener);
    ASSERT_GE(peer.Get(), 0);

    const std::vector<uint8_t> payload(largePayloadSize, 0x5A);
    const auto start = std::chrono::steady_clock::now();
    const HRESULT hr = ipc::IpcStreamWriteAll(handle, payload.data(), payload.size());
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_EQ(hr, E_FAIL);
    EXPECT_GE(elapsed, minIoTimeoutWait);
}

} // unnamed namespace

#endif // defined(__APPLE__) || defined(__linux__)
