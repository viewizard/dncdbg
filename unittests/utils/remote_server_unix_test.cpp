// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// RemoteServer uses the POSIX implementation (utils/remote_server_unix.cpp) on macOS and Linux.
#if defined(__APPLE__) || defined(__linux__)

#include "utils/remote_server.h"
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <future>
#include <gtest/gtest.h>
#include <istream>
#include <limits>
#include <memory>
#include <netinet/in.h>
#include <ostream>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <system_error>
#include <thread>
#include <unistd.h>

namespace
{

using dncdbg::RemoteServer;

// Upper bound for every step that waits for the other side, so a broken implementation fails
// the test instead of hanging the whole test run.
constexpr std::chrono::seconds ioTimeout{10};
// Time given to the server to make progress when a test checks that something has NOT happened yet.
constexpr std::chrono::milliseconds quietPeriod{200};

[[noreturn]] void ThrowSystemError(const char *what)
{
    throw std::system_error(errno, std::system_category(), what);
}

sockaddr_in LoopbackAddress(uint16_t port)
{
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return addr;
}

// RAII owner of a TCP socket descriptor.
class Socket
{
  public:

    Socket()
        : m_fd(::socket(AF_INET, SOCK_STREAM, 0))
    {
        if (m_fd < 0)
        {
            ThrowSystemError("socket() failed");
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

    int Get() const noexcept
    {
        return m_fd;
    }

    void Close() noexcept
    {
        if (m_fd >= 0)
        {
            static_cast<void>(::close(m_fd));
            m_fd = -1;
        }
    }

  private:

    int m_fd;
};

// Returns a loopback port that is free at the time of the call. The port is released again,
// so another process may take it before the test uses it; the window is small.
uint16_t FindFreePort()
{
    Socket probe;
    sockaddr_in addr = LoopbackAddress(0);
    if (::bind(probe.Get(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0)
    {
        ThrowSystemError("bind() failed");
    }

    socklen_t length = sizeof(addr);
    if (::getsockname(probe.Get(), reinterpret_cast<sockaddr *>(&addr), &length) < 0)
    {
        ThrowSystemError("getsockname() failed");
    }
    return ntohs(addr.sin_port);
}

// Keeps a loopback port in the listening state, so that RemoteServer cannot bind to it.
class PortOccupier
{
  public:

    explicit PortOccupier(uint16_t port)
    {
        sockaddr_in addr = LoopbackAddress(port);
        if (::bind(m_socket.Get(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0)
        {
            ThrowSystemError("bind() failed");
        }
        if (::listen(m_socket.Get(), 1) < 0)
        {
            ThrowSystemError("listen() failed");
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
        if (::connect(m_socket.Get(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0)
        {
            ThrowSystemError("connect() failed");
        }

        // A reply that never arrives must fail the test instead of hanging it.
        timeval timeout{};
        timeout.tv_sec = static_cast<time_t>(ioTimeout.count());
        if (::setsockopt(m_socket.Get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0)
        {
            ThrowSystemError("setsockopt(SO_RCVTIMEO) failed");
        }
    }

    // Sends all of the data. RemoteServer ignores SIGPIPE once it is initialized, so a peer
    // that has gone away is reported as an error here instead of terminating the test.
    void Send(std::string_view data) const
    {
        size_t sent = 0;
        while (sent < data.size())
        {
            const ssize_t n = ::send(m_socket.Get(), data.data() + sent, data.size() - sent, 0);
            if (n < 0 && errno == EINTR)
            {
                continue;
            }
            if (n <= 0)
            {
                ThrowSystemError("send() failed");
            }
            sent += static_cast<size_t>(n);
        }
    }

    // Receives up to 'size' bytes. Stops early on EOF or timeout, so the caller compares the
    // result with the expected data instead of blocking forever.
    std::string Receive(size_t size) const
    {
        std::string data(size, '\0');
        size_t received = 0;
        while (received < size)
        {
            const ssize_t n = ::recv(m_socket.Get(), data.data() + received, size - received, 0);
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
    bool HasPendingData() const
    {
        char byte = 0;
        const ssize_t n = ::recv(m_socket.Get(), &byte, 1, MSG_PEEK | MSG_DONTWAIT);
        return n > 0;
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
    // 65535 is the upper edge of the valid range. Binding to low ports usually needs root,
    // so the lower edge (1) is only checked by the validation tests above.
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

#endif // defined(__APPLE__) || defined(__linux__)
