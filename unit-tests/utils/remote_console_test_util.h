// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_UTILS_REMOTE_CONSOLE_TEST_UTIL_H
#define UNIT_TESTS_UTILS_REMOTE_CONSOLE_TEST_UTIL_H

#include "utils/remote_console.h"
#include <algorithm>
#include <chrono>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#if defined(_WIN32)
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

// Helpers shared by the RemoteConsoleServer unit tests on all platforms.
namespace RemoteConsoleTestUtil
{

using DNCDbg::RemoteConsoleServer;

// Upper bound for every step that waits for the other side, so a broken implementation fails
// the test instead of hanging the whole test run.
inline constexpr std::chrono::milliseconds ioTimeout{10000};
// Time given to the server to make progress when a test checks that something has NOT happened yet.
inline constexpr std::chrono::milliseconds quietPeriod{200};
// Polling step used by WaitUntil().
inline constexpr std::chrono::milliseconds pollInterval{5};
// Mirrors RemoteConsoleServer::readBufferSize (private), i.e. the largest chunk the callback can get.
inline constexpr size_t readBufferSize = 4096;
// Fixed-size record used by the concurrent-writer test, so that interleaving can be detected.
inline constexpr size_t recordSize = 32;

#if defined(_WIN32)

// Winsock is started once for the whole test process. The test sockets need it too, and
// RemoteConsoleServer reference-counts its own WSAStartup() / WSACleanup() pair on top of this one.
class WinsockEnvironment final : public ::testing::Environment
{
  public:

    void SetUp() override
    {
        WSADATA wsaData{};
        const int rc = ::WSAStartup(MAKEWORD(2, 2), &wsaData);
        ASSERT_EQ(rc, 0) << "WSAStartup failed, rc=" << rc;
    }

    void TearDown() override
    {
        ::WSACleanup();
    }
};

// GoogleTest takes ownership of the environment object.
[[maybe_unused]] inline const ::testing::Environment *const pWinsockEnvironment =
    ::testing::AddGlobalTestEnvironment(new WinsockEnvironment);

// Socket descriptor type and the value that marks a closed descriptor.
using SocketHandle = SOCKET;
inline constexpr SocketHandle invalidSocket = INVALID_SOCKET;

[[noreturn]] inline void ThrowSocketError(const char *pWhat)
{
    throw std::system_error(WSAGetLastError(), std::system_category(), pWhat);
}

inline SocketHandle CreateSocket()
{
    return ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
}

inline void CloseSocket(SocketHandle socket) noexcept
{
    ::closesocket(socket);
}

// send() and recv() take an int length, so a larger request is clamped to one call's maximum.
inline int ToSocketLength(size_t size) noexcept
{
    return static_cast<int>(std::min(size, static_cast<size_t>(std::numeric_limits<int>::max())));
}

// Sends all of the data. A peer that has gone away is reported as an error here instead of
// being silently ignored.
inline void SendSocketData(SocketHandle socket, std::string_view data)
{
    size_t sent = 0;
    while (sent < data.size())
    {
        const int n = ::send(socket, data.data() + sent, ToSocketLength(data.size() - sent), 0);
        if (n <= 0)
        {
            ThrowSocketError("send() failed");
        }
        sent += static_cast<size_t>(n);
    }
}

// Receives up to 'size' bytes. Stops early on EOF, error or timeout, so the caller compares the
// result with the expected data instead of blocking forever.
inline std::string ReceiveSocketData(SocketHandle socket, size_t size)
{
    std::string data(size, '\0');
    size_t received = 0;
    while (received < size)
    {
        const int n = ::recv(socket, data.data() + received, ToSocketLength(size - received), 0);
        if (n <= 0)
        {
            break;
        }
        received += static_cast<size_t>(n);
    }
    data.resize(received);
    return data;
}

// True if data is waiting to be read. Does not block and does not consume the data.
inline bool HasPendingSocketData(SocketHandle socket)
{
    u_long available = 0;
    if (::ioctlsocket(socket, FIONREAD, &available) == SOCKET_ERROR)
    {
        return false;
    }
    return available > 0;
}

// Unlike POSIX, SO_RCVTIMEO takes the timeout in milliseconds as a DWORD.
inline void SetReceiveTimeout(SocketHandle socket, std::chrono::milliseconds timeout)
{
    const DWORD timeoutMs = static_cast<DWORD>(timeout.count());
    if (::setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeoutMs), sizeof(timeoutMs)) ==
        SOCKET_ERROR)
    {
        ThrowSocketError("setsockopt(SO_RCVTIMEO) failed");
    }
}

#else

// Socket descriptor type and the value that marks a closed descriptor.
using SocketHandle = int;
inline constexpr SocketHandle invalidSocket = -1;

[[noreturn]] inline void ThrowSocketError(const char *pWhat)
{
    throw std::system_error(errno, std::system_category(), pWhat);
}

inline SocketHandle CreateSocket()
{
    return ::socket(AF_INET, SOCK_STREAM, 0);
}

inline void CloseSocket(SocketHandle socket) noexcept
{
    ::close(socket);
}

// Sends all of the data. RemoteConsoleServer ignores SIGPIPE once it is initialized, so a peer that
// has gone away is reported as an error here instead of terminating the test process.
inline void SendSocketData(SocketHandle socket, std::string_view data)
{
    size_t sent = 0;
    while (sent < data.size())
    {
        const auto n = ::send(socket, data.data() + sent, data.size() - sent, 0);
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n <= 0)
        {
            ThrowSocketError("send() failed");
        }
        sent += static_cast<size_t>(n);
    }
}

// Receives up to 'size' bytes. Stops early on EOF or timeout, so the caller compares the result
// with the expected data instead of blocking forever.
inline std::string ReceiveSocketData(SocketHandle socket, size_t size)
{
    std::string data(size, '\0');
    size_t received = 0;
    while (received < size)
    {
        const auto n = ::recv(socket, data.data() + received, size - received, 0);
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n <= 0)
        {
            break;
        }
        received += static_cast<size_t>(n);
    }
    data.resize(received);
    return data;
}

// True if data is waiting to be read. Does not block and does not consume the data.
inline bool HasPendingSocketData(SocketHandle socket)
{
    char byte = 0;
    const auto n = ::recv(socket, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
    return n > 0;
}

// Unlike Windows, SO_RCVTIMEO takes a timeval value.
inline void SetReceiveTimeout(SocketHandle socket, std::chrono::milliseconds timeout)
{
    const auto timeoutSeconds = std::chrono::duration_cast<std::chrono::seconds>(timeout);
    const auto timeoutUsec = std::chrono::duration_cast<std::chrono::microseconds>(timeout - timeoutSeconds);
    timeval timeoutValue{};
    timeoutValue.tv_sec = static_cast<decltype(timeoutValue.tv_sec)>(timeoutSeconds.count());
    timeoutValue.tv_usec = static_cast<decltype(timeoutValue.tv_usec)>(timeoutUsec.count());
    if (::setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeoutValue, sizeof(timeoutValue)) < 0)
    {
        ThrowSocketError("setsockopt(SO_RCVTIMEO) failed");
    }
}

#endif

// Returns the IPv4 loopback address with the given port (zero for any free port).
inline sockaddr_in LoopbackAddress(uint16_t port) noexcept
{
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return addr;
}

// RAII owner of a TCP socket.
class Socket
{
  public:

    Socket()
        : m_socket(CreateSocket())
    {
        if (m_socket == invalidSocket)
        {
            ThrowSocketError("socket() failed");
        }
    }

    ~Socket()
    {
        Close();
    }

    Socket(const Socket &) = delete;
    Socket &operator=(const Socket &) = delete;
    Socket(Socket &&) = delete;
    Socket &operator=(Socket &&) = delete;

    [[nodiscard]] SocketHandle Get() const noexcept
    {
        return m_socket;
    }

    void Close() noexcept
    {
        if (m_socket != invalidSocket)
        {
            CloseSocket(m_socket);
            m_socket = invalidSocket;
        }
    }

  private:

    SocketHandle m_socket;
};

// Returns a loopback port that is free at the time of the call. The port is released again,
// so another process may take it before the test uses it; the window is small.
inline uint16_t FindFreePort()
{
    const Socket probe;
    sockaddr_in addr = LoopbackAddress(0);
    if (::bind(probe.Get(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0)
    {
        ThrowSocketError("bind() failed");
    }

#if defined(_WIN32)
    int length = static_cast<int>(sizeof(addr));
#else
    socklen_t length = sizeof(addr);
#endif
    if (::getsockname(probe.Get(), reinterpret_cast<sockaddr *>(&addr), &length) != 0)
    {
        ThrowSocketError("getsockname() failed");
    }
    return ntohs(addr.sin_port);
}

// Keeps a loopback port in the listening state, so that RemoteConsoleServer cannot bind to it.
class PortOccupier
{
  public:

    explicit PortOccupier(uint16_t port)
    {
#if defined(_WIN32)
        // SO_EXCLUSIVEADDRUSE makes the port unavailable to other sockets, so the server cannot
        // bind to it, just as on POSIX.
        const BOOL exclusive = TRUE;
        if (::setsockopt(m_socket.Get(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&exclusive),
                         sizeof(exclusive)) == SOCKET_ERROR)
        {
            ThrowSocketError("setsockopt(SO_EXCLUSIVEADDRUSE) failed");
        }
#endif
        sockaddr_in addr = LoopbackAddress(port);
        if (::bind(m_socket.Get(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0)
        {
            ThrowSocketError("bind() failed");
        }
        if (::listen(m_socket.Get(), 1) != 0)
        {
            ThrowSocketError("listen() failed");
        }
    }

  private:

    Socket m_socket;
};

// Blocking loopback TCP client that plays the role of the remote console (e.g. netcat).
class TestClient
{
  public:

    explicit TestClient(uint16_t port)
    {
        sockaddr_in addr = LoopbackAddress(port);
        if (::connect(m_socket.Get(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0)
        {
            ThrowSocketError("connect() failed");
        }

        // A reply that never arrives must fail the test instead of hanging it.
        SetReceiveTimeout(m_socket.Get(), ioTimeout);
    }

    // Sends all of the data to the server.
    void Send(std::string_view data) const
    {
        SendSocketData(m_socket.Get(), data);
    }

    // Receives up to 'size' bytes. Stops early on EOF or timeout, so the caller compares the
    // result with the expected data instead of blocking forever.
    [[nodiscard]] std::string Receive(size_t size) const
    {
        return ReceiveSocketData(m_socket.Get(), size);
    }

    // True if data is waiting to be read. Does not block and does not consume the data.
    [[nodiscard]] bool HasPendingData() const
    {
        return HasPendingSocketData(m_socket.Get());
    }

    void Disconnect() noexcept
    {
        m_socket.Close();
    }

  private:

    Socket m_socket;
};

// Polls 'predicate' until it returns true or ioTimeout expires. Returns whether the predicate
// became true.
template <typename Predicate>
bool WaitUntil(Predicate predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + ioTimeout;
    while (!predicate())
    {
        if (std::chrono::steady_clock::now() >= deadline)
        {
            return false;
        }
        std::this_thread::sleep_for(pollInterval);
    }
    return true;
}

inline gsl::span<const char> AsSpan(std::string_view data) noexcept
{
    return {data.data(), data.size()};
}

// SendData() with an empty span returns true only while a client is connected, and it never
// writes anything. It is therefore used here as a side-effect-free connection probe.
inline bool IsClientConnected(RemoteConsoleServer &server)
{
    return server.SendData(AsSpan(""));
}

inline bool WaitForConnection(RemoteConsoleServer &server)
{
    return WaitUntil([&server] { return IsClientConnected(server); });
}

inline bool WaitForDisconnect(RemoteConsoleServer &server)
{
    return WaitUntil([&server] { return !IsClientConnected(server); });
}

// Thread-safe sink for the data passed to the callback. The callback runs on the server's worker
// thread, so the test thread reads the data through the same mutex.
class Recorder
{
  public:

    void Append(gsl::span<char> text)
    {
        const std::scoped_lock guard(m_mutex);
        m_data.append(text.data(), text.size());
        ++m_calls;
        m_maxChunk = std::max(m_maxChunk, text.size());
    }

    [[nodiscard]] std::string Data() const
    {
        const std::scoped_lock guard(m_mutex);
        return m_data;
    }

    [[nodiscard]] size_t Size() const
    {
        const std::scoped_lock guard(m_mutex);
        return m_data.size();
    }

    [[nodiscard]] size_t Calls() const
    {
        const std::scoped_lock guard(m_mutex);
        return m_calls;
    }

    [[nodiscard]] size_t MaxChunk() const
    {
        const std::scoped_lock guard(m_mutex);
        return m_maxChunk;
    }

  private:

    mutable std::mutex m_mutex;
    std::string m_data;
    size_t m_calls = 0;
    size_t m_maxChunk = 0;
};

// The callback shares ownership of the recorder, so the recorder outlives the server's use of it.
inline RemoteConsoleServer::DataCallback RecordTo(const std::shared_ptr<Recorder> &recorder)
{
    return [recorder](gsl::span<char> text)
    {
        recorder->Append(text);
    };
}

// Deterministic payload that contains no NUL characters.
inline std::string MakePayload(size_t size)
{
    constexpr size_t alphabetSize = 26;
    std::string payload(size, '\0');
    for (size_t i = 0; i < payload.size(); ++i)
    {
        payload.at(i) = static_cast<char>('a' + (i % alphabetSize));
    }
    return payload;
}

// Fixed-size record that identifies its writer and sequence number.
inline std::string MakeRecord(size_t writer, size_t seq)
{
    std::string record = "w" + std::to_string(writer) + ":" + std::to_string(seq) + ";";
    record.resize(recordSize, '.');
    return record;
}

// Waits until the recorder has received at least 'size' bytes.
inline bool WaitForBytes(const Recorder &recorder, size_t size)
{
    return WaitUntil([&recorder, size] { return recorder.Size() >= size; });
}

// Base fixture: every test gets its own server instance, and the server is closed when the test
// ends, whether the test called Close() or not.
class RemoteConsoleTest : public ::testing::Test
{
  protected:

    // Closes the server and verifies that it released its sockets, so that a test that failed
    // before calling Close() does not keep the listening port bound after the test. Close() is
    // idempotent, so a test that already closed the server only verifies that the release succeeded.
    void TearDown() override
    {
        EXPECT_TRUE(Server().Close());
    }

    // Initializes the server on a free loopback port and returns that port.
    uint16_t StartServer(RemoteConsoleServer::DataCallback callback = RecordTo(std::make_shared<Recorder>()))
    {
        const uint16_t port = FindFreePort();
        EXPECT_TRUE(Server().Initialize(port, std::move(callback)));
        return port;
    }

    [[nodiscard]] RemoteConsoleServer &Server()
    {
        return m_server;
    }

  private:

    // A fresh instance for every test, closed by TearDown() and by the destructor after it.
    RemoteConsoleServer m_server;
};

} // namespace RemoteConsoleTestUtil

#endif // UNIT_TESTS_UTILS_REMOTE_CONSOLE_TEST_UTIL_H
