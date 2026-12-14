// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// RemoteServer uses the Winsock implementation (utils/remote_server_win32.cpp) on Windows.
#ifdef _WIN32

#include "utils/remote_server.h"
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <gtest/gtest.h>
#include <istream>
#include <limits>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <winsock2.h>
#include <ws2tcpip.h>

namespace
{

using dncdbg::RemoteServer;

// Upper bound for every step that waits for the other side, so a broken implementation fails
// the test instead of hanging the whole test run.
constexpr std::chrono::milliseconds ioTimeout{10000};
// Time given to the server to make progress when a test checks that something has NOT happened yet.
constexpr std::chrono::milliseconds quietPeriod{200};

// Winsock is started once for the whole test process. The test sockets need it too, and
// RemoteServer reference-counts its own WSAStartup() / WSACleanup() pair on top of this one.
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
        static_cast<void>(::WSACleanup());
    }
};

// GoogleTest takes ownership of the environment object.
[[maybe_unused]] const ::testing::Environment *const winsockEnvironment =
    ::testing::AddGlobalTestEnvironment(new WinsockEnvironment);

[[noreturn]] void ThrowSocketError(const char *what)
{
    throw std::system_error(WSAGetLastError(), std::system_category(), what);
}

// send() and recv() take an int length, so a larger request is clamped to one call's maximum.
int ToSocketLength(size_t size) noexcept
{
    return static_cast<int>(std::min(size, static_cast<size_t>(std::numeric_limits<int>::max())));
}

sockaddr_in LoopbackAddress(uint16_t port)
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
        : m_socket(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP))
    {
        if (m_socket == INVALID_SOCKET)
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

    SOCKET Get() const noexcept
    {
        return m_socket;
    }

    void Close() noexcept
    {
        if (m_socket != INVALID_SOCKET)
        {
            static_cast<void>(::closesocket(m_socket));
            m_socket = INVALID_SOCKET;
        }
    }

  private:

    SOCKET m_socket;
};
// Returns a loopback port that is free at the time of the call. The port is released again,
// so another process may take it before the test uses it; the window is small.
uint16_t FindFreePort()
{
    Socket probe;
    sockaddr_in addr = LoopbackAddress(0);
    if (::bind(probe.Get(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == SOCKET_ERROR)
    {
        ThrowSocketError("bind() failed");
    }

    int length = static_cast<int>(sizeof(addr));
    if (::getsockname(probe.Get(), reinterpret_cast<sockaddr *>(&addr), &length) == SOCKET_ERROR)
    {
        ThrowSocketError("getsockname() failed");
    }
    return ntohs(addr.sin_port);
}

// Keeps a loopback port in the listening state, so that RemoteServer cannot bind to it.
class PortOccupier
{
  public:

    explicit PortOccupier(uint16_t port)
    {
        // RemoteServer sets SO_REUSEADDR, which on Windows would let it bind to a port that is
        // in use. SO_EXCLUSIVEADDRUSE keeps other sockets off the port, so the port is busy for
        // RemoteServer just as it is on POSIX.
        const BOOL exclusive = TRUE;
        if (::setsockopt(m_socket.Get(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&exclusive),
                         sizeof(exclusive)) == SOCKET_ERROR)
        {
            ThrowSocketError("setsockopt(SO_EXCLUSIVEADDRUSE) failed");
        }

        sockaddr_in addr = LoopbackAddress(port);
        if (::bind(m_socket.Get(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == SOCKET_ERROR)
        {
            ThrowSocketError("bind() failed");
        }
        if (::listen(m_socket.Get(), 1) == SOCKET_ERROR)
        {
            ThrowSocketError("listen() failed");
        }
    }

  private:

    Socket m_socket;
};

// Blocking loopback TCP client that plays the role of the remote debugger.
class TestClient
{
  public:

    explicit TestClient(uint16_t port)
    {
        sockaddr_in addr = LoopbackAddress(port);
        if (::connect(m_socket.Get(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == SOCKET_ERROR)
        {
            ThrowSocketError("connect() failed");
        }

        // A reply that never arrives must fail the test instead of hanging it. Unlike POSIX,
        // SO_RCVTIMEO takes the timeout in milliseconds as a DWORD.
        const DWORD timeoutMs = static_cast<DWORD>(ioTimeout.count());
        if (::setsockopt(m_socket.Get(), SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeoutMs),
                         sizeof(timeoutMs)) == SOCKET_ERROR)
        {
            ThrowSocketError("setsockopt(SO_RCVTIMEO) failed");
        }
    }

    // Sends all of the data. A peer that has gone away is reported as an error here instead of
    // being silently ignored.
    void Send(std::string_view data) const
    {
        size_t sent = 0;
        while (sent < data.size())
        {
            const int n = ::send(m_socket.Get(), data.data() + sent, ToSocketLength(data.size() - sent), 0);
            if (n <= 0)
            {
                ThrowSocketError("send() failed");
            }
            sent += static_cast<size_t>(n);
        }
    }

    // Receives up to 'size' bytes. Stops early on EOF, error or timeout, so the caller compares
    // the result with the expected data instead of blocking forever.
    std::string Receive(size_t size) const
    {
        std::string data(size, '\0');
        size_t received = 0;
        while (received < size)
        {
            const int n = ::recv(m_socket.Get(), data.data() + received, ToSocketLength(size - received), 0);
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
    bool HasPendingData() const
    {
        u_long available = 0;
        if (::ioctlsocket(m_socket.Get(), FIONREAD, &available) == SOCKET_ERROR)
        {
            return false;
        }
        return available > 0;
    }

    void Disconnect() noexcept
    {
        m_socket.Close();
    }

  private:

    Socket m_socket;
};

// Reads exactly 'size' bytes, or fewer if the stream reaches EOF first.
std::string ReadExactly(std::istream &in, size_t size)
{
    std::string data(size, '\0');
    static_cast<void>(in.read(data.data(), static_cast<std::streamsize>(size)));
    data.resize(static_cast<size_t>(in.gcount()));
    return data;
}

// Deterministic payload without NUL characters.
std::string MakePayload(size_t size)
{
    std::string data(size, '\0');
    for (size_t i = 0; i < size; ++i)
    {
        data[i] = static_cast<char>('a' + (i % 26));
    }
    return data;
}

class RemoteServerTest : public ::testing::Test
{
  protected:

    // Initializes the server on a free loopback port and returns that port.
    uint16_t StartServer()
    {
        const uint16_t port = FindFreePort();
        EXPECT_TRUE(server.Initialize(port));
        return port;
    }

    // Waits for an asynchronous operation. On timeout the server is closed, which releases a
    // blocked reader thread, and the test fails instead of hanging.
    template <typename T>
    bool WaitReady(std::future<T> &future)
    {
        if (future.wait_for(ioTimeout) == std::future_status::ready)
        {
            return true;
        }
        static_cast<void>(server.Close());
        ADD_FAILURE() << "timed out waiting for the asynchronous operation";
        return false;
    }

    // A fresh instance for every test. Its destructor closes it if the test did not.
    RemoteServer server;
};

// ---------------------------------------------------------------------------
// Initialize / Close lifecycle
// ---------------------------------------------------------------------------

TEST_F(RemoteServerTest, InitializeRejectsPortZero)
{
    EXPECT_FALSE(server.Initialize(0));
}

TEST_F(RemoteServerTest, InitializeRejectsPortAboveValidRange)
{
    EXPECT_FALSE(server.Initialize(65536));
    EXPECT_FALSE(server.Initialize(std::numeric_limits<uint32_t>::max()));
}

TEST_F(RemoteServerTest, InitializeAcceptsHighestValidPort)
{
    // 65535 is the upper edge of the valid range. Binding to low ports usually needs
    // administrator rights, so the lower edge (1) is only checked by the validation tests above.
    EXPECT_TRUE(server.Initialize(65535));
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, InitializeSucceedsOnFreePort)
{
    StartServer();
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, InitializeFailsWhenPortIsInUse)
{
    const uint16_t port = FindFreePort();
    PortOccupier occupier(port);

    EXPECT_FALSE(server.Initialize(port));

    // The failed attempt must not leave the object in a state that breaks the next one.
    EXPECT_TRUE(server.Close());
    EXPECT_TRUE(server.Initialize(FindFreePort()));
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, InitializeFailsWhenCalledTwice)
{
    const uint16_t port = StartServer();

    EXPECT_FALSE(server.Initialize(port));
    EXPECT_FALSE(server.Initialize(FindFreePort()));

    // The first session must still work after the rejected calls.
    TestClient client(port);
    client.Send("ping");
    EXPECT_EQ(ReadExactly(server.GetInputStream(), 4), "ping");
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, CloseWithoutInitializeSucceeds)
{
    EXPECT_TRUE(server.Close());
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, CloseIsIdempotent)
{
    StartServer();

    EXPECT_TRUE(server.Close());
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, CloseReleasesListeningPort)
{
    const uint16_t port = StartServer();
    ASSERT_TRUE(server.Close());

    // Once closed, the port must be bindable again by another server.
    RemoteServer other;
    EXPECT_TRUE(other.Initialize(port));
    EXPECT_TRUE(other.Close());
}

TEST_F(RemoteServerTest, ServerIsReusableAfterClose)
{
    const uint16_t port = StartServer();
    {
        TestClient client(port);
        client.Send("first");
        EXPECT_EQ(ReadExactly(server.GetInputStream(), 5), "first");
    }
    ASSERT_TRUE(server.Close());

    ASSERT_TRUE(server.Initialize(port));
    TestClient client(port);
    client.Send("again");
    EXPECT_EQ(ReadExactly(server.GetInputStream(), 5), "again");
    EXPECT_TRUE(server.Close());
}

TEST(RemoteServerLifetimeTest, DestructorClosesServerWhileClientIsConnected)
{
    const uint16_t port = FindFreePort();
    auto scoped = std::make_unique<RemoteServer>();
    ASSERT_TRUE(scoped->Initialize(port));

    TestClient client(port);
    client.Send("x");
    EXPECT_EQ(ReadExactly(scoped->GetInputStream(), 1), "x");

    // Destroyed without Close(), while the client is still connected.
    scoped.reset();

    RemoteServer other;
    EXPECT_TRUE(other.Initialize(port));
    EXPECT_TRUE(other.Close());
}

// ---------------------------------------------------------------------------
// Input stream
// ---------------------------------------------------------------------------

TEST_F(RemoteServerTest, ZeroLengthReadReturnsWithoutWaitingForClient)
{
    StartServer();

    // No client is connected: a zero-length read must not wait for one.
    std::istream &in = server.GetInputStream();
    char byte = 0;
    in.read(&byte, 0);
    EXPECT_TRUE(in.good());
    EXPECT_EQ(in.gcount(), 0);
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, InputBlocksUntilClientConnects)
{
    const uint16_t port = StartServer();

    std::future<std::string> pending = std::async(std::launch::async,
                                                  [this]
                                                  {
                                                      return ReadExactly(server.GetInputStream(), 5);
                                                  });

    std::this_thread::sleep_for(quietPeriod);
    EXPECT_EQ(pending.wait_for(std::chrono::milliseconds{0}), std::future_status::timeout);

    TestClient client(port);
    client.Send("hello");
    ASSERT_TRUE(WaitReady(pending));
    EXPECT_EQ(pending.get(), "hello");
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, InputReadsLineSentByClient)
{
    const uint16_t port = StartServer();

    TestClient client(port);
    client.Send("hello\n");

    std::string line;
    EXPECT_TRUE(std::getline(server.GetInputStream(), line));
    EXPECT_EQ(line, "hello");
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, InputReadsPayloadLargerThanInternalBuffer)
{
    const uint16_t port = StartServer();

    // The read asks for far more than the 4096-byte internal buffer holds, so it takes the direct recv() path.
    const std::string payload = MakePayload(20000);
    TestClient client(port);
    client.Send(payload);

    const std::string received = ReadExactly(server.GetInputStream(), payload.size());
    EXPECT_EQ(received.size(), payload.size());
    EXPECT_TRUE(received == payload);
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, InputReadsMixedChunkSizesInOrder)
{
    const uint16_t port = StartServer();

    // Spans several buffer refills.
    constexpr size_t payloadSize = 4 * 4096 + 123;
    const std::string payload = MakePayload(payloadSize);
    TestClient client(port);
    client.Send(payload);

    // Covers: a single byte, a read smaller than the buffer, a read just below and just at the
    // buffer size, and a read that bypasses the buffer. The remainder is read last.
    constexpr size_t chunks[] = {1, 100, 4095, 4096, 5000};
    std::istream &in = server.GetInputStream();
    std::string received;
    for (const size_t chunk : chunks)
    {
        received += ReadExactly(in, chunk);
    }
    received += ReadExactly(in, payload.size() - received.size());

    EXPECT_EQ(received.size(), payload.size());
    EXPECT_TRUE(received == payload);
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, InputReportsEofAfterClientDisconnects)
{
    const uint16_t port = StartServer();

    TestClient client(port);
    client.Send("abc");
    client.Disconnect();

    std::istream &in = server.GetInputStream();
    EXPECT_EQ(ReadExactly(in, 3), "abc");
    EXPECT_EQ(in.get(), std::istream::traits_type::eof());
    EXPECT_TRUE(in.eof());
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, InputEofIsStickyAndLaterClientsAreNotServed)
{
    const uint16_t port = StartServer();

    {
        TestClient first(port);
        first.Send("bye");
    }

    std::istream &in = server.GetInputStream();
    EXPECT_EQ(ReadExactly(in, 3), "bye");
    EXPECT_EQ(in.get(), std::istream::traits_type::eof());
    EXPECT_TRUE(in.eof());

    // The server serves exactly one client, so a second connection is never read from.
    TestClient second(port);
    second.Send("hi");

    in.clear();
    EXPECT_EQ(in.get(), std::istream::traits_type::eof());
    EXPECT_TRUE(in.eof());
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, PendingReadReturnsEofWhenServerClosesBeforeClientConnects)
{
    StartServer();

    std::future<int> pending = std::async(std::launch::async,
                                          [this]
                                          {
                                              return server.GetInputStream().get();
                                          });

    std::this_thread::sleep_for(quietPeriod);
    EXPECT_TRUE(server.Close());

    ASSERT_TRUE(WaitReady(pending));
    EXPECT_EQ(pending.get(), std::istream::traits_type::eof());
}

TEST_F(RemoteServerTest, PendingReadReturnsEofWhenServerClosesWhileClientIsConnected)
{
    const uint16_t port = StartServer();

    TestClient client(port);
    client.Send("ping");
    EXPECT_EQ(ReadExactly(server.GetInputStream(), 4), "ping");

    std::future<int> pending = std::async(std::launch::async,
                                          [this]
                                          {
                                              return server.GetInputStream().get();
                                          });

    std::this_thread::sleep_for(quietPeriod);
    EXPECT_TRUE(server.Close());

    ASSERT_TRUE(WaitReady(pending));
    EXPECT_EQ(pending.get(), std::istream::traits_type::eof());
}

// ---------------------------------------------------------------------------
// Output stream
// ---------------------------------------------------------------------------

TEST_F(RemoteServerTest, OutputBeforeClientConnectsIsDroppedAndStreamStaysGood)
{
    const uint16_t port = StartServer();

    std::ostream &out = server.GetOutputStream();
    out << "dropped" << std::flush;
    EXPECT_TRUE(out.good());

    TestClient client(port);
    client.Send("ping");
    // Reading the request proves that the connection is established on the server side.
    EXPECT_EQ(ReadExactly(server.GetInputStream(), 4), "ping");

    out << "kept" << std::flush;
    EXPECT_TRUE(out.good());
    // The dropped data must not arrive, so the first bytes the client sees are "kept".
    EXPECT_EQ(client.Receive(4), "kept");
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, FlushedOutputIsDeliveredInOrder)
{
    const uint16_t port = StartServer();

    TestClient client(port);
    client.Send("ping");
    EXPECT_EQ(ReadExactly(server.GetInputStream(), 4), "ping");

    std::ostream &out = server.GetOutputStream();
    out << "a" << "bc" << 'd' << std::flush;
    EXPECT_TRUE(out.good());
    EXPECT_EQ(client.Receive(4), "abcd");
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, UnflushedOutputIsNotSentUntilFlush)
{
    const uint16_t port = StartServer();

    TestClient client(port);
    client.Send("ping");
    EXPECT_EQ(ReadExactly(server.GetInputStream(), 4), "ping");

    std::ostream &out = server.GetOutputStream();
    out << "pending";
    std::this_thread::sleep_for(quietPeriod);
    EXPECT_FALSE(client.HasPendingData());

    out << std::flush;
    EXPECT_EQ(client.Receive(7), "pending");
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, OutputCharacterWritesOverflowBufferInOrder)
{
    const uint16_t port = StartServer();

    TestClient client(port);
    client.Send("ping");
    EXPECT_EQ(ReadExactly(server.GetInputStream(), 4), "ping");

    // More than the 4096-byte internal buffer, written one character at a time (overflow() path).
    constexpr size_t count = 10000;
    const std::string expected = MakePayload(count);
    std::ostream &out = server.GetOutputStream();
    for (const char c : expected)
    {
        out.put(c);
    }
    out << std::flush;
    EXPECT_TRUE(out.good());
    EXPECT_EQ(client.Receive(count), expected);
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, LargeOutputWriteIsSentAfterBufferedDataInOrder)
{
    const uint16_t port = StartServer();

    TestClient client(port);
    client.Send("ping");
    EXPECT_EQ(ReadExactly(server.GetInputStream(), 4), "ping");

    // "head" is buffered, the large body bypasses the buffer, and "tail" is buffered again.
    const std::string head = "head-";
    const std::string body = MakePayload(5000);
    const std::string tail = "-tail";

    std::ostream &out = server.GetOutputStream();
    out << head;
    out.write(body.data(), static_cast<std::streamsize>(body.size()));
    out << tail << std::flush;
    EXPECT_TRUE(out.good());

    const std::string expected = head + body + tail;
    EXPECT_EQ(client.Receive(expected.size()), expected);
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, ZeroLengthWriteSendsNothing)
{
    const uint16_t port = StartServer();

    TestClient client(port);
    client.Send("ping");
    EXPECT_EQ(ReadExactly(server.GetInputStream(), 4), "ping");

    std::ostream &out = server.GetOutputStream();
    out.write("", 0);
    out << std::flush;
    EXPECT_TRUE(out.good());
    EXPECT_FALSE(client.HasPendingData());

    out << "x" << std::flush;
    EXPECT_EQ(client.Receive(1), "x");
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteServerTest, OutputAfterClientDisconnectIsDroppedAndStreamStaysGood)
{
    const uint16_t port = StartServer();

    TestClient client(port);
    client.Send("ping");
    EXPECT_EQ(ReadExactly(server.GetInputStream(), 4), "ping");

    client.Disconnect();
    // EOF on the input side means the server has already registered the disconnect.
    std::istream &in = server.GetInputStream();
    EXPECT_EQ(in.get(), std::istream::traits_type::eof());

    std::ostream &out = server.GetOutputStream();
    // Both a direct write (larger than the buffer) and a buffered write are dropped silently.
    out << MakePayload(10000) << std::flush;
    EXPECT_TRUE(out.good());

    out << "x" << std::flush;
    EXPECT_TRUE(out.good());
    EXPECT_TRUE(server.Close());
}

// ---------------------------------------------------------------------------
// Protocol-like exchange
// ---------------------------------------------------------------------------

TEST_F(RemoteServerTest, RequestResponseRoundTripUsesHeaderAndBodyFraming)
{
    const uint16_t port = StartServer();

    // Same framing as the DAP protocol: header lines, a blank line, then the body.
    const std::string body = R"({"seq":1})";
    TestClient client(port);
    client.Send("Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);

    std::istream &in = server.GetInputStream();
    std::string header;
    EXPECT_TRUE(std::getline(in, header));
    EXPECT_EQ(header, "Content-Length: " + std::to_string(body.size()) + "\r");

    std::string blank;
    EXPECT_TRUE(std::getline(in, blank));
    EXPECT_EQ(blank, "\r");

    EXPECT_EQ(ReadExactly(in, body.size()), body);

    const std::string response = R"({"seq":2,"success":true})";
    std::ostream &out = server.GetOutputStream();
    out << "Content-Length: " << response.size() << "\r\n\r\n" << response << std::flush;
    EXPECT_TRUE(out.good());

    const std::string expected = "Content-Length: " + std::to_string(response.size()) + "\r\n\r\n" + response;
    EXPECT_EQ(client.Receive(expected.size()), expected);
    EXPECT_TRUE(server.Close());
}

} // unnamed namespace

#endif // _WIN32
