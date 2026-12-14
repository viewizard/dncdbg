// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// RemoteConsoleServer uses the Winsock implementation (utils/remote_console_win32.cpp) on Windows.
#ifdef _WIN32

#include "utils/remote_console.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <gsl/span>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>
#include <winsock2.h>
#include <ws2tcpip.h>

namespace
{

using dncdbg::RemoteConsoleServer;

// Upper bound for every step that waits for the other side, so a broken implementation fails
// the test instead of hanging the whole test run.
constexpr std::chrono::milliseconds ioTimeout{10000};
// Time given to the server to make progress when a test checks that something has NOT happened yet.
constexpr std::chrono::milliseconds quietPeriod{200};
// Polling step used by WaitUntil().
constexpr std::chrono::milliseconds pollInterval{5};
// Mirrors RemoteConsoleServer::readBufferSize (private), i.e. the largest chunk the callback can get.
constexpr size_t readBufferSize = 4096;
// Fixed-size record used by the concurrent-writer test, so that interleaving can be detected.
constexpr size_t recordSize = 32;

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

// Keeps a loopback port in the listening state, so that RemoteConsoleServer cannot bind to it.
class PortOccupier
{
  public:

    explicit PortOccupier(uint16_t port)
    {
        // RemoteConsoleServer sets SO_REUSEADDR, which on Windows would let it bind to a port that is
        // in use. SO_EXCLUSIVEADDRUSE keeps other sockets off the port, so the port is busy for
        // RemoteConsoleServer just as it is on POSIX.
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

// Blocking loopback TCP client that plays the role of the remote console (e.g. netcat).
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

// Polls 'predicate' until it returns true or ioTimeout expires.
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

gsl::span<const char> AsSpan(std::string_view data) noexcept
{
    return gsl::span<const char>(data.data(), data.size());
}

// SendData() with an empty span returns true only while a client is connected, and it never
// writes anything. It is therefore used here as a side-effect-free connection probe.
bool IsClientConnected(RemoteConsoleServer &server)
{
    return server.SendData(AsSpan(""));
}

bool WaitForConnection(RemoteConsoleServer &server)
{
    return WaitUntil(
        [&server]
        {
            return IsClientConnected(server);
        });
}

bool WaitForDisconnect(RemoteConsoleServer &server)
{
    return WaitUntil(
        [&server]
        {
            return !IsClientConnected(server);
        });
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

    std::string Data() const
    {
        const std::scoped_lock guard(m_mutex);
        return m_data;
    }

    size_t Size() const
    {
        const std::scoped_lock guard(m_mutex);
        return m_data.size();
    }

    size_t Calls() const
    {
        const std::scoped_lock guard(m_mutex);
        return m_calls;
    }

    size_t MaxChunk() const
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
RemoteConsoleServer::DataCallback RecordTo(const std::shared_ptr<Recorder> &recorder)
{
    return [recorder](gsl::span<char> text)
    {
        recorder->Append(text);
    };
}

// Deterministic payload that contains no NUL characters.
std::string MakePayload(size_t size)
{
    std::string data(size, '\0');
    for (size_t i = 0; i < size; ++i)
    {
        data[i] = static_cast<char>('a' + (i % 26));
    }
    return data;
}

// Fixed-size record that identifies its writer and sequence number.
std::string MakeRecord(size_t writer, size_t seq)
{
    std::string record = "w" + std::to_string(writer) + ":" + std::to_string(seq) + ";";
    record.resize(recordSize, '.');
    return record;
}

// Waits until the recorder has received at least 'size' bytes.
bool WaitForBytes(const Recorder &recorder, size_t size)
{
    return WaitUntil(
        [&recorder, size]
        {
            return recorder.Size() >= size;
        });
}

class RemoteConsoleTest : public ::testing::Test
{
  protected:

    // Initializes the server on a free loopback port and returns that port.
    uint16_t StartServer(RemoteConsoleServer::DataCallback callback = RecordTo(std::make_shared<Recorder>()))
    {
        const uint16_t port = FindFreePort();
        EXPECT_TRUE(server.Initialize(port, std::move(callback)));
        return port;
    }

    // A fresh instance for every test. Its destructor closes it if the test did not.
    RemoteConsoleServer server;
};

// ---------------------------------------------------------------------------
// Initialize / Close lifecycle
// ---------------------------------------------------------------------------

TEST_F(RemoteConsoleTest, InitializeRejectsPortZero)
{
    EXPECT_FALSE(server.Initialize(0, {}));
}

TEST_F(RemoteConsoleTest, InitializeRejectsPortAboveValidRange)
{
    EXPECT_FALSE(server.Initialize(65536, {}));
    EXPECT_FALSE(server.Initialize(std::numeric_limits<uint32_t>::max(), {}));
}

TEST_F(RemoteConsoleTest, InitializeAcceptsHighestValidPort)
{
    // 65535 is the upper edge of the valid range. Binding to low ports usually needs
    // administrator rights, so the lower edge (1) is only checked by the validation tests above.
    EXPECT_TRUE(server.Initialize(65535, {}));
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, InitializeSucceedsOnFreePort)
{
    StartServer();
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, InitializeWithEmptyCallbackSucceeds)
{
    EXPECT_TRUE(server.Initialize(FindFreePort(), {}));
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, InitializeFailsWhenPortIsInUse)
{
    const uint16_t port = FindFreePort();
    PortOccupier occupier(port);

    EXPECT_FALSE(server.Initialize(port, {}));

    // The failed attempt must not leave the object in a state that breaks the next one.
    EXPECT_TRUE(server.Close());
    EXPECT_TRUE(server.Initialize(FindFreePort(), {}));
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, SecondServerCannotInitializeOnPortOfActiveServer)
{
    const uint16_t port = StartServer();

    RemoteConsoleServer other;
    EXPECT_FALSE(other.Initialize(port, {}));
    EXPECT_TRUE(other.Close());

    // The first server is unaffected by the rejected attempt.
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, InitializeFailsWhenCalledTwiceAndKeepsFirstCallback)
{
    auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(RecordTo(recorder));

    // The rejected calls must not replace the callback that was installed first.
    EXPECT_FALSE(server.Initialize(port, {}));
    EXPECT_FALSE(server.Initialize(FindFreePort(), RecordTo(std::make_shared<Recorder>())));

    TestClient client(port);
    client.Send("ping");
    ASSERT_TRUE(WaitForBytes(*recorder, 4));
    EXPECT_EQ(recorder->Data(), "ping");
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, CloseWithoutInitializeSucceeds)
{
    EXPECT_TRUE(server.Close());
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, CloseIsIdempotent)
{
    StartServer();

    EXPECT_TRUE(server.Close());
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, CloseReleasesListeningPort)
{
    const uint16_t port = StartServer();
    ASSERT_TRUE(server.Close());

    // Once closed, the port must be bindable again by another server.
    RemoteConsoleServer other;
    EXPECT_TRUE(other.Initialize(port, {}));
    EXPECT_TRUE(other.Close());
}

TEST_F(RemoteConsoleTest, CloseReleasesCallbackState)
{
    auto token = std::make_shared<int>(42);
    const std::weak_ptr<int> observer = token;

    ASSERT_TRUE(server.Initialize(FindFreePort(),
                                  [token](gsl::span<char>)
                                  {
                                  }));
    token.reset();

    // The server keeps the callback (and what it captured) alive while it is initialized.
    EXPECT_FALSE(observer.expired());
    EXPECT_TRUE(server.Close());
    EXPECT_TRUE(observer.expired());
}

TEST_F(RemoteConsoleTest, ServerIsReusableAfterClose)
{
    auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(RecordTo(recorder));
    {
        TestClient client(port);
        client.Send("first");
        ASSERT_TRUE(WaitForBytes(*recorder, 5));
    }
    ASSERT_TRUE(server.Close());

    auto secondRecorder = std::make_shared<Recorder>();
    ASSERT_TRUE(server.Initialize(port, RecordTo(secondRecorder)));
    TestClient client(port);
    client.Send("again");
    ASSERT_TRUE(WaitForBytes(*secondRecorder, 5));
    EXPECT_EQ(secondRecorder->Data(), "again");
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, RepeatedInitializeCloseCyclesWork)
{
    for (int cycle = 0; cycle < 20; ++cycle)
    {
        const uint16_t port = FindFreePort();
        ASSERT_TRUE(server.Initialize(port, {})) << "cycle " << cycle;
        TestClient client(port);
        ASSERT_TRUE(WaitForConnection(server)) << "cycle " << cycle;
        ASSERT_TRUE(server.Close()) << "cycle " << cycle;
    }
}

TEST_F(RemoteConsoleTest, CloseWhileWaitingForClientReturnsPromptly)
{
    StartServer();

    std::future<bool> closed = std::async(std::launch::async,
                                          [this]
                                          {
                                              return server.Close();
                                          });
    ASSERT_EQ(closed.wait_for(ioTimeout), std::future_status::ready);
    EXPECT_TRUE(closed.get());
}

TEST_F(RemoteConsoleTest, CloseWithIdleConnectedClientReturnsPromptlyAndEndsClientStream)
{
    const uint16_t port = StartServer();
    TestClient client(port);
    ASSERT_TRUE(WaitForConnection(server));

    // The worker is blocked in recv() on the idle client; Close() must still return.
    std::future<bool> closed = std::async(std::launch::async,
                                          [this]
                                          {
                                              return server.Close();
                                          });
    ASSERT_EQ(closed.wait_for(ioTimeout), std::future_status::ready);
    EXPECT_TRUE(closed.get());

    // The server shut the connection down, so the client sees end-of-stream (an empty result).
    EXPECT_EQ(client.Receive(1), "");
    EXPECT_FALSE(IsClientConnected(server));
}

TEST(RemoteConsoleLifetimeTest, DestructorWithoutInitializeIsSafe)
{
    RemoteConsoleServer unused;
}

TEST(RemoteConsoleLifetimeTest, DestructorClosesServerWhileClientIsConnected)
{
    const uint16_t port = FindFreePort();
    auto scoped = std::make_unique<RemoteConsoleServer>();
    ASSERT_TRUE(scoped->Initialize(port,
                                   [](gsl::span<char>)
                                   {
                                   }));

    TestClient client(port);
    ASSERT_TRUE(WaitForConnection(*scoped));

    // Destroyed without Close(), while the client is still connected.
    scoped.reset();

    RemoteConsoleServer other;
    EXPECT_TRUE(other.Initialize(port, {}));
    EXPECT_TRUE(other.Close());
}

// ---------------------------------------------------------------------------
// Data callback (client -> server direction)
// ---------------------------------------------------------------------------

TEST_F(RemoteConsoleTest, CallbackIsNotInvokedBeforeClientConnects)
{
    auto recorder = std::make_shared<Recorder>();
    StartServer(RecordTo(recorder));

    std::this_thread::sleep_for(quietPeriod);
    EXPECT_EQ(recorder->Calls(), 0u);
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, CallbackReceivesClientDataInOrder)
{
    auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(RecordTo(recorder));

    TestClient client(port);
    constexpr std::string_view text = "hello, console";
    client.Send(text);
    ASSERT_TRUE(WaitForBytes(*recorder, text.size()));
    EXPECT_EQ(recorder->Data(), text);
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, CallbackReceivesDataInSeparateWritesInOrder)
{
    auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(RecordTo(recorder));

    TestClient client(port);
    std::string expected;
    for (size_t i = 0; i < 5; ++i)
    {
        const std::string piece = "piece" + std::to_string(i) + "\n";
        expected += piece;
        client.Send(piece);
        ASSERT_TRUE(WaitForBytes(*recorder, expected.size()));
    }
    EXPECT_EQ(recorder->Data(), expected);
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, CallbackChunksNeverExceedInternalBuffer)
{
    auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(RecordTo(recorder));

    const std::string payload = MakePayload(3 * readBufferSize + 123);
    TestClient client(port);
    client.Send(payload);
    ASSERT_TRUE(WaitForBytes(*recorder, payload.size()));

    EXPECT_EQ(recorder->Data(), payload);
    EXPECT_GT(recorder->Calls(), 1u);
    EXPECT_LE(recorder->MaxChunk(), readBufferSize);
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, CallbackReceivesLargePayloadIntact)
{
    auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(RecordTo(recorder));

    // Large enough to exceed the socket buffers, so the client send spans many recv() calls.
    const std::string payload = MakePayload(1024 * 1024);
    std::future<void> sending = std::async(std::launch::async,
                                           [&payload, port]
                                           {
                                               TestClient client(port);
                                               client.Send(payload);
                                           });

    ASSERT_TRUE(WaitForBytes(*recorder, payload.size()));
    ASSERT_EQ(sending.wait_for(ioTimeout), std::future_status::ready);
    sending.get();
    EXPECT_TRUE(recorder->Data() == payload);
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, CallbackRunsOnWorkerThreadNotOnCallerThread)
{
    auto threadId = std::make_shared<std::promise<std::thread::id>>();
    std::future<std::thread::id> idFuture = threadId->get_future();
    const uint16_t port = StartServer(
        [threadId](gsl::span<char>)
        {
            // Only one byte is sent, so the callback is invoked once and set_value() is called once.
            threadId->set_value(std::this_thread::get_id());
        });

    TestClient client(port);
    client.Send("x");
    ASSERT_EQ(idFuture.wait_for(ioTimeout), std::future_status::ready);
    EXPECT_NE(idFuture.get(), std::this_thread::get_id());
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, EmptyCallbackDiscardsDataAndServerStaysUsable)
{
    const uint16_t port = FindFreePort();
    ASSERT_TRUE(server.Initialize(port, {}));

    TestClient client(port);
    ASSERT_TRUE(WaitForConnection(server));
    client.Send("discarded");
    std::this_thread::sleep_for(quietPeriod);

    // The worker keeps reading and sending still works, so the data was consumed, not stuck.
    EXPECT_TRUE(server.SendData(AsSpan("ok")));
    EXPECT_EQ(client.Receive(2), "ok");
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, ThrowingStdCallbackDoesNotStopDelivery)
{
    auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(
        [recorder](gsl::span<char> text)
        {
            recorder->Append(text);
            throw std::runtime_error("callback failure");
        });

    TestClient client(port);
    client.Send("one");
    ASSERT_TRUE(WaitForBytes(*recorder, 3));

    // The worker survived the exception and keeps delivering data.
    client.Send("two");
    ASSERT_TRUE(WaitForBytes(*recorder, 6));
    EXPECT_EQ(recorder->Data(), "onetwo");
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, ThrowingNonStdCallbackDoesNotStopDelivery)
{
    auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(
        [recorder](gsl::span<char> text)
        {
            recorder->Append(text);
            throw 42;
        });

    TestClient client(port);
    client.Send("a");
    ASSERT_TRUE(WaitForBytes(*recorder, 1));
    client.Send("b");
    ASSERT_TRUE(WaitForBytes(*recorder, 2));
    EXPECT_EQ(recorder->Data(), "ab");
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, CallbackMaySendDataBackReentrantly)
{
    // Echo server: the callback writes the received bytes back to the same client.
    const uint16_t port = StartServer(
        [this](gsl::span<char> text)
        {
            static_cast<void>(server.SendData(text));
        });

    TestClient client(port);
    client.Send("echo");
    EXPECT_EQ(client.Receive(4), "echo");
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, CloseWaitsForBlockedCallbackToReturn)
{
    auto entered = std::make_shared<std::atomic<bool>>(false);
    auto release = std::make_shared<std::promise<void>>();
    const std::shared_future<void> releaseFuture = release->get_future().share();

    const uint16_t port = StartServer(
        [entered, releaseFuture](gsl::span<char>)
        {
            entered->store(true);
            releaseFuture.wait();
        });

    TestClient client(port);
    client.Send("x");
    if (!WaitUntil(
            [&entered]
            {
                return entered->load();
            }))
    {
        // Release the worker so that the fixture's Close() cannot hang on the join.
        release->set_value();
        FAIL() << "the callback was not invoked";
    }

    // Close() joins the worker, so it cannot finish while the callback is still blocked.
    std::future<bool> closed = std::async(std::launch::async,
                                          [this]
                                          {
                                              return server.Close();
                                          });
    EXPECT_EQ(closed.wait_for(quietPeriod), std::future_status::timeout);

    release->set_value();
    ASSERT_EQ(closed.wait_for(ioTimeout), std::future_status::ready);
    EXPECT_TRUE(closed.get());
}

// ---------------------------------------------------------------------------
// SendData (server -> client direction)
// ---------------------------------------------------------------------------

TEST_F(RemoteConsoleTest, SendDataBeforeInitializeReturnsFalse)
{
    EXPECT_FALSE(server.SendData(AsSpan("data")));
}

TEST_F(RemoteConsoleTest, SendDataWithoutClientReturnsFalseAndKeepsServerUsable)
{
    const uint16_t port = StartServer();

    // No client has connected yet, so the data is dropped and the call reports failure.
    EXPECT_FALSE(server.SendData(AsSpan("dropped")));

    TestClient client(port);
    ASSERT_TRUE(WaitForConnection(server));
    EXPECT_TRUE(server.SendData(AsSpan("kept")));
    EXPECT_EQ(client.Receive(4), "kept");
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, SendDataEmptySpanReturnsTrueOnlyWhenClientConnected)
{
    const uint16_t port = StartServer();

    // An empty span with no client is reported as a failure, like any other send.
    EXPECT_FALSE(server.SendData(AsSpan("")));

    TestClient client(port);
    ASSERT_TRUE(WaitForConnection(server));
    EXPECT_TRUE(server.SendData(AsSpan("")));
    EXPECT_FALSE(client.HasPendingData());
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, SendDataDefaultConstructedEmptySpanIsHandled)
{
    const uint16_t port = StartServer();
    TestClient client(port);
    ASSERT_TRUE(WaitForConnection(server));

    EXPECT_TRUE(server.SendData(gsl::span<const char>{}));
    EXPECT_FALSE(client.HasPendingData());
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, SendDataDeliversBytesInOrder)
{
    const uint16_t port = StartServer();
    TestClient client(port);
    ASSERT_TRUE(WaitForConnection(server));

    EXPECT_TRUE(server.SendData(AsSpan("a")));
    EXPECT_TRUE(server.SendData(AsSpan("bc")));
    EXPECT_TRUE(server.SendData(AsSpan("def")));
    EXPECT_EQ(client.Receive(6), "abcdef");
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, SendDataDeliversBinaryBytesWithNulAndHighBit)
{
    const uint16_t port = StartServer();
    TestClient client(port);
    ASSERT_TRUE(WaitForConnection(server));

    // Embedded NUL and bytes >= 0x80 must be transferred unchanged.
    const std::string binary("a\0b\xff\x80z", 6);
    EXPECT_TRUE(server.SendData(AsSpan(binary)));
    EXPECT_EQ(client.Receive(binary.size()), binary);
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, SendDataLargePayloadIsDeliveredCompletely)
{
    const uint16_t port = StartServer();
    TestClient client(port);
    ASSERT_TRUE(WaitForConnection(server));

    // Several megabytes, so send() has to loop over partial writes.
    const std::string payload = MakePayload(4 * 1024 * 1024 + 7);
    std::future<std::string> received = std::async(std::launch::async,
                                                   [&client, &payload]
                                                   {
                                                       return client.Receive(payload.size());
                                                   });

    EXPECT_TRUE(server.SendData(AsSpan(payload)));
    ASSERT_EQ(received.wait_for(ioTimeout), std::future_status::ready);
    EXPECT_TRUE(received.get() == payload);
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, SendDataAfterCloseReturnsFalse)
{
    const uint16_t port = StartServer();
    TestClient client(port);
    ASSERT_TRUE(WaitForConnection(server));
    ASSERT_TRUE(server.Close());

    EXPECT_FALSE(server.SendData(AsSpan("late")));
    EXPECT_FALSE(server.SendData(AsSpan("")));
}

TEST_F(RemoteConsoleTest, SendDataAfterClientDisconnectEventuallyReturnsFalse)
{
    const uint16_t port = StartServer();
    TestClient client(port);
    ASSERT_TRUE(WaitForConnection(server));

    client.Disconnect();
    ASSERT_TRUE(WaitForDisconnect(server));

    // No client is connected any more, so the call is a no-op returning false.
    EXPECT_FALSE(server.SendData(AsSpan("gone")));
    EXPECT_TRUE(server.Close());
}

// ---------------------------------------------------------------------------
// Single client and concurrency
// ---------------------------------------------------------------------------

TEST_F(RemoteConsoleTest, OnlyFirstClientIsServed)
{
    auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(RecordTo(recorder));

    {
        TestClient first(port);
        first.Send("abc");
        ASSERT_TRUE(WaitForBytes(*recorder, 3));
    }
    ASSERT_TRUE(WaitForDisconnect(server));

    // The server accepts exactly one client, so the second connection is never read from.
    TestClient second(port);
    second.Send("zzz");
    std::this_thread::sleep_for(quietPeriod);

    EXPECT_EQ(recorder->Data(), "abc");
    EXPECT_FALSE(server.SendData(AsSpan("to-second")));
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, SendDataFromMultipleThreadsDoesNotInterleaveWithinCall)
{
    const uint16_t port = StartServer();
    TestClient client(port);
    ASSERT_TRUE(WaitForConnection(server));

    static constexpr size_t countWriters = 4;
    static constexpr size_t recordsPerWriter = 50;
    static constexpr size_t total = countWriters * recordsPerWriter * recordSize;

    std::future<std::string> received = std::async(std::launch::async,
                                                   [&client]
                                                   {
                                                       return client.Receive(total);
                                                   });

    std::vector<std::future<void>> writers;
    for (size_t w = 0; w < countWriters; ++w)
    {
        writers.push_back(std::async(std::launch::async,
                                     [this, w]
                                     {
                                         for (size_t seq = 0; seq < recordsPerWriter; ++seq)
                                         {
                                             EXPECT_TRUE(server.SendData(AsSpan(MakeRecord(w, seq))));
                                         }
                                     }));
    }
    for (std::future<void> &writer : writers)
    {
        ASSERT_EQ(writer.wait_for(ioTimeout), std::future_status::ready);
        writer.get();
    }

    ASSERT_EQ(received.wait_for(ioTimeout), std::future_status::ready);
    const std::string data = received.get();
    ASSERT_EQ(data.size(), total);

    // Every record must arrive whole (no interleaving inside one SendData call), and each
    // writer's records must keep their own order.
    std::vector<size_t> nextSeq(countWriters, 0);
    for (size_t offset = 0; offset < data.size(); offset += recordSize)
    {
        const std::string record = data.substr(offset, recordSize);
        ASSERT_EQ(record[0], 'w');
        const size_t colon = record.find(':');
        const size_t semi = record.find(';');
        ASSERT_NE(colon, std::string::npos);
        ASSERT_NE(semi, std::string::npos);
        const size_t writer = std::stoul(record.substr(1, colon - 1));
        const size_t seq = std::stoul(record.substr(colon + 1, semi - colon - 1));
        ASSERT_LT(writer, countWriters);
        EXPECT_EQ(seq, nextSeq[writer]) << "writer " << writer;
        EXPECT_EQ(record, MakeRecord(writer, seq));
        ++nextSeq[writer];
    }
    EXPECT_TRUE(server.Close());
}

TEST_F(RemoteConsoleTest, CloseConcurrentWithSendDataDoesNotHang)
{
    const uint16_t port = StartServer();
    TestClient client(port);
    ASSERT_TRUE(WaitForConnection(server));

    std::future<void> writer = std::async(std::launch::async,
                                          [this]
                                          {
                                              for (int i = 0; i < 1000; ++i)
                                              {
                                                  static_cast<void>(server.SendData(AsSpan(MakePayload(256))));
                                              }
                                          });

    std::future<bool> closed = std::async(std::launch::async,
                                          [this]
                                          {
                                              return server.Close();
                                          });
    ASSERT_EQ(closed.wait_for(ioTimeout), std::future_status::ready);
    EXPECT_TRUE(closed.get());

    // Sends started after Close() fail; sends still in flight must have finished before Close() returned.
    ASSERT_EQ(writer.wait_for(ioTimeout), std::future_status::ready);
    writer.get();
    EXPECT_FALSE(server.SendData(AsSpan("after")));
}

} // unnamed namespace

#endif // _WIN32
