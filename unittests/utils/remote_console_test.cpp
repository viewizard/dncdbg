// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Behavior of RemoteConsoleServer that must be the same on every platform. The platform-specific
// parts are covered in remote_console_unix_test.cpp (macOS, Linux) and remote_console_win32_test.cpp
// (Windows).

#include "unittests/utils/remote_console_test_util.h"
#include <atomic>
#include <future>
#include <stdexcept>
#include <vector>

namespace
{

using DNCDbg::RemoteConsoleServer;
using RemoteConsoleTestUtil::AsSpan;
using RemoteConsoleTestUtil::FindFreePort;
using RemoteConsoleTestUtil::ioTimeout;
using RemoteConsoleTestUtil::IsClientConnected;
using RemoteConsoleTestUtil::MakePayload;
using RemoteConsoleTestUtil::MakeRecord;
using RemoteConsoleTestUtil::PortOccupier;
using RemoteConsoleTestUtil::quietPeriod;
using RemoteConsoleTestUtil::readBufferSize;
using RemoteConsoleTestUtil::Recorder;
using RemoteConsoleTestUtil::recordSize;
using RemoteConsoleTestUtil::RecordTo;
using RemoteConsoleTestUtil::RemoteConsoleTest;
using RemoteConsoleTestUtil::TestClient;
using RemoteConsoleTestUtil::WaitForBytes;
using RemoteConsoleTestUtil::WaitForConnection;
using RemoteConsoleTestUtil::WaitForDisconnect;
using RemoteConsoleTestUtil::WaitUntil;

// ---------------------------------------------------------------------------
// Initialize / Close lifecycle
// ---------------------------------------------------------------------------

TEST_F(RemoteConsoleTest, InitializeRejectsPortZero)
{
    EXPECT_FALSE(Server().Initialize(0, {}));
}

TEST_F(RemoteConsoleTest, InitializeRejectsPortAboveValidRange)
{
    EXPECT_FALSE(Server().Initialize(65536, {}));
    EXPECT_FALSE(Server().Initialize(std::numeric_limits<uint32_t>::max(), {}));
}

TEST_F(RemoteConsoleTest, InitializeAcceptsHighestValidPort)
{
    // 65535 is the upper edge of the valid range. The lower edge (1) is not tested, because binding
    // to it needs root privileges on POSIX systems.
    EXPECT_TRUE(Server().Initialize(65535, {}));
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, InitializeSucceedsOnFreePort)
{
    StartServer();
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, InitializeWithEmptyCallbackSucceeds)
{
    EXPECT_TRUE(Server().Initialize(FindFreePort(), {}));
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, InitializeFailsWhenPortIsInUse)
{
    const uint16_t port = FindFreePort();
    const PortOccupier occupier(port);

    EXPECT_FALSE(Server().Initialize(port, {}));

    // The failed attempt must not leave the object in a state that breaks the next one.
    EXPECT_TRUE(Server().Close());
    EXPECT_TRUE(Server().Initialize(FindFreePort(), {}));
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, SecondServerCannotInitializeOnPortOfActiveServer)
{
    const uint16_t port = StartServer();

    RemoteConsoleServer other;
    EXPECT_FALSE(other.Initialize(port, {}));
    EXPECT_TRUE(other.Close());

    // The first server is unaffected by the rejected attempt.
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, InitializeFailsWhenCalledTwiceAndKeepsFirstCallback)
{
    const auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(RecordTo(recorder));

    // The rejected calls must not replace the callback that was installed first.
    EXPECT_FALSE(Server().Initialize(port, {}));
    EXPECT_FALSE(Server().Initialize(FindFreePort(), RecordTo(std::make_shared<Recorder>())));

    constexpr std::string_view text = "ping";
    const TestClient client(port);
    client.Send(text);
    ASSERT_TRUE(WaitForBytes(*recorder, text.size()));
    EXPECT_EQ(recorder->Data(), text);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, CloseWithoutInitializeSucceeds)
{
    EXPECT_TRUE(Server().Close());
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, CloseIsIdempotent)
{
    StartServer();

    EXPECT_TRUE(Server().Close());
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, CloseReleasesListeningPort)
{
    const uint16_t port = StartServer();
    ASSERT_TRUE(Server().Close());

    // Once closed, the port must be bindable again by another server.
    RemoteConsoleServer other;
    EXPECT_TRUE(other.Initialize(port, {}));
    EXPECT_TRUE(other.Close());
}

TEST_F(RemoteConsoleTest, CloseReleasesCallbackState)
{
    auto token = std::make_shared<int>(0);
    const std::weak_ptr<int> observer = token;

    ASSERT_TRUE(Server().Initialize(FindFreePort(), [token](gsl::span<char>)
    {
    }));
    token.reset();

    // The server keeps the callback (and what it captured) alive while it is initialized.
    EXPECT_FALSE(observer.expired());
    EXPECT_TRUE(Server().Close());
    EXPECT_TRUE(observer.expired());
}

TEST_F(RemoteConsoleTest, ServerIsReusableAfterClose)
{
    const auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(RecordTo(recorder));
    constexpr std::string_view firstText = "first";
    {
        const TestClient client(port);
        client.Send(firstText);
        ASSERT_TRUE(WaitForBytes(*recorder, firstText.size()));
    }
    ASSERT_TRUE(Server().Close());

    const auto secondRecorder = std::make_shared<Recorder>();
    ASSERT_TRUE(Server().Initialize(port, RecordTo(secondRecorder)));
    constexpr std::string_view secondText = "again";
    const TestClient client(port);
    client.Send(secondText);
    ASSERT_TRUE(WaitForBytes(*secondRecorder, secondText.size()));
    EXPECT_EQ(secondRecorder->Data(), secondText);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, RepeatedInitializeCloseCyclesWork)
{
    constexpr size_t cycleCount = 20;
    for (size_t cycle = 0; cycle < cycleCount; ++cycle)
    {
        const uint16_t port = FindFreePort();
        ASSERT_TRUE(Server().Initialize(port, {})) << "cycle " << cycle;
        const TestClient client(port);
        ASSERT_TRUE(WaitForConnection(Server())) << "cycle " << cycle;
        ASSERT_TRUE(Server().Close()) << "cycle " << cycle;
    }
}

TEST_F(RemoteConsoleTest, CloseWhileWaitingForClientReturnsPromptly)
{
    StartServer();

    std::future<bool> closed = std::async(std::launch::async, [this]
    {
        return Server().Close();
    });
    ASSERT_EQ(closed.wait_for(ioTimeout), std::future_status::ready);
    EXPECT_TRUE(closed.get());
}

TEST_F(RemoteConsoleTest, CloseWithIdleConnectedClientReturnsPromptlyAndEndsClientStream)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(WaitForConnection(Server()));

    // The worker is blocked in recv() on the idle client; Close() must still return.
    std::future<bool> closed = std::async(std::launch::async, [this]
    {
        return Server().Close();
    });
    ASSERT_EQ(closed.wait_for(ioTimeout), std::future_status::ready);
    EXPECT_TRUE(closed.get());

    // The server shut the connection down, so the client sees end-of-stream (an empty result).
    EXPECT_EQ(client.Receive(1), "");
    EXPECT_FALSE(IsClientConnected(Server()));
}

TEST_F(RemoteConsoleTest, TwoServersOnDifferentPortsServeIndependently)
{
    StartServer();
    const auto secondRecorder = std::make_shared<Recorder>();
    // The first server holds its port, so FindFreePort() cannot return it again.
    const uint16_t secondPort = FindFreePort();
    RemoteConsoleServer second;
    ASSERT_TRUE(second.Initialize(secondPort, RecordTo(secondRecorder)));

    ASSERT_TRUE(Server().Close());

    // Closing the first server must not affect the second one.
    constexpr std::string_view text = "second";
    const TestClient client(secondPort);
    ASSERT_TRUE(WaitForConnection(second));
    client.Send(text);
    ASSERT_TRUE(WaitForBytes(*secondRecorder, text.size()));
    EXPECT_EQ(secondRecorder->Data(), text);
    EXPECT_TRUE(second.SendData(AsSpan(text)));
    EXPECT_EQ(client.Receive(text.size()), text);
    EXPECT_TRUE(second.Close());
}

TEST(RemoteConsoleLifetimeTest, DestructorWithoutInitializeIsSafe)
{
    RemoteConsoleServer unused;
}

TEST(RemoteConsoleLifetimeTest, DestructorClosesServerWhileClientIsConnected)
{
    const uint16_t port = FindFreePort();
    auto scoped = std::make_unique<RemoteConsoleServer>();
    ASSERT_TRUE(scoped->Initialize(port, [](gsl::span<char>)
    {
    }));

    const TestClient client(port);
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

// Exception type that is not derived from std::exception, so it is caught by the catch (...) handler.
struct NonStdException
{
};

TEST_F(RemoteConsoleTest, CallbackIsNotInvokedBeforeClientConnects)
{
    const auto recorder = std::make_shared<Recorder>();
    StartServer(RecordTo(recorder));

    std::this_thread::sleep_for(quietPeriod);
    EXPECT_EQ(recorder->Calls(), 0U);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, CallbackReceivesClientDataInOrder)
{
    const auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(RecordTo(recorder));

    constexpr std::string_view text = "hello, console";
    const TestClient client(port);
    client.Send(text);
    ASSERT_TRUE(WaitForBytes(*recorder, text.size()));
    EXPECT_EQ(recorder->Data(), text);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, CallbackReceivesDataInSeparateWritesInOrder)
{
    const auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(RecordTo(recorder));

    constexpr size_t pieceCount = 5;
    const TestClient client(port);
    std::string expected;
    for (size_t i = 0; i < pieceCount; ++i)
    {
        const std::string piece = "piece" + std::to_string(i) + "\n";
        expected += piece;
        client.Send(piece);
        ASSERT_TRUE(WaitForBytes(*recorder, expected.size()));
    }
    EXPECT_EQ(recorder->Data(), expected);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, CallbackReceivesBinaryDataWithNulAndHighBit)
{
    const auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(RecordTo(recorder));

    // Embedded NUL and bytes >= 0x80 must be delivered unchanged (the chunk size is passed separately).
    const std::string binary("a\0b\xff\x80z", 6);
    const TestClient client(port);
    client.Send(binary);
    ASSERT_TRUE(WaitForBytes(*recorder, binary.size()));
    EXPECT_EQ(recorder->Data(), binary);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, CallbackReceivesDataSentBeforeClientDisconnect)
{
    const auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(RecordTo(recorder));

    // The client sends its data and closes the connection at once. Everything sent before the
    // end-of-stream must still reach the callback.
    const std::string payload = MakePayload(64 * 1024);
    {
        const TestClient client(port);
        client.Send(payload);
    }
    ASSERT_TRUE(WaitForBytes(*recorder, payload.size()));
    EXPECT_EQ(recorder->Data(), payload);
    ASSERT_TRUE(WaitForDisconnect(Server()));
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, CallbackChunksNeverExceedInternalBuffer)
{
    const auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(RecordTo(recorder));

    const std::string payload = MakePayload(3 * readBufferSize + 123);
    const TestClient client(port);
    client.Send(payload);
    ASSERT_TRUE(WaitForBytes(*recorder, payload.size()));

    EXPECT_EQ(recorder->Data(), payload);
    EXPECT_GT(recorder->Calls(), 1U);
    EXPECT_LE(recorder->MaxChunk(), readBufferSize);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, CallbackReceivesLargePayloadIntact)
{
    const auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(RecordTo(recorder));

    // Large enough to exceed the socket buffers, so the client send spans many recv() calls.
    const std::string payload = MakePayload(1024 * 1024);
    std::future<void> sending = std::async(std::launch::async, [&payload, port]
    {
        const TestClient client(port);
        client.Send(payload);
    });

    ASSERT_TRUE(WaitForBytes(*recorder, payload.size()));
    ASSERT_EQ(sending.wait_for(ioTimeout), std::future_status::ready);
    sending.get();
    EXPECT_EQ(recorder->Data(), payload);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, CallbackRunsOnWorkerThreadNotOnCallerThread)
{
    const auto threadId = std::make_shared<std::promise<std::thread::id>>();
    std::future<std::thread::id> idFuture = threadId->get_future();
    const uint16_t port = StartServer([threadId](gsl::span<char>)
    {
        // Only one byte is sent, so the callback is invoked once and set_value() is called once.
        threadId->set_value(std::this_thread::get_id());
    });

    const TestClient client(port);
    client.Send("x");
    ASSERT_EQ(idFuture.wait_for(ioTimeout), std::future_status::ready);
    EXPECT_NE(idFuture.get(), std::this_thread::get_id());
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, EmptyCallbackDiscardsDataAndServerStaysUsable)
{
    const uint16_t port = FindFreePort();
    ASSERT_TRUE(Server().Initialize(port, {}));

    const TestClient client(port);
    ASSERT_TRUE(WaitForConnection(Server()));
    client.Send("discarded");
    std::this_thread::sleep_for(quietPeriod);

    // The worker keeps reading and the connection stays usable, so the data was discarded.
    EXPECT_TRUE(Server().SendData(AsSpan("ok")));
    EXPECT_EQ(client.Receive(2), "ok");
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, ThrowingStdCallbackDoesNotStopDelivery)
{
    const auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer([recorder](gsl::span<char> text)
    {
        recorder->Append(text);
        throw std::runtime_error("callback failure");
    });

    constexpr std::string_view firstText = "one";
    constexpr std::string_view secondText = "two";
    const TestClient client(port);
    client.Send(firstText);
    ASSERT_TRUE(WaitForBytes(*recorder, firstText.size()));

    // The worker survived the exception and keeps delivering data.
    client.Send(secondText);
    ASSERT_TRUE(WaitForBytes(*recorder, firstText.size() + secondText.size()));
    EXPECT_EQ(recorder->Data(), "onetwo");
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, ThrowingNonStdCallbackDoesNotStopDelivery)
{
    const auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer([recorder](gsl::span<char> text)
    {
        recorder->Append(text);
        throw NonStdException{};
    });

    constexpr std::string_view firstText = "a";
    constexpr std::string_view secondText = "b";
    const TestClient client(port);
    client.Send(firstText);
    ASSERT_TRUE(WaitForBytes(*recorder, firstText.size()));
    client.Send(secondText);
    ASSERT_TRUE(WaitForBytes(*recorder, firstText.size() + secondText.size()));
    EXPECT_EQ(recorder->Data(), "ab");
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, CallbackMaySendDataBackReentrantly)
{
    // Echo server: the callback writes the received bytes back to the same client.
    const uint16_t port = StartServer([this](gsl::span<char> text)
    {
        Server().SendData(text);
    });

    constexpr std::string_view text = "echo";
    const TestClient client(port);
    client.Send(text);
    EXPECT_EQ(client.Receive(text.size()), text);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, CloseWaitsForBlockedCallbackToReturn)
{
    const auto entered = std::make_shared<std::atomic<bool>>(false);
    const auto release = std::make_shared<std::promise<void>>();
    const std::shared_future<void> releaseFuture = release->get_future().share();

    const uint16_t port = StartServer([entered, releaseFuture](gsl::span<char>)
    {
        entered->store(true);
        releaseFuture.wait();
    });

    const TestClient client(port);
    client.Send("x");
    if (!WaitUntil([&entered]
    {
        return entered->load();
    }))
    {
        // Release the worker so that the fixture's Close() cannot hang on the join.
        release->set_value();
        FAIL() << "the callback was not invoked";
    }

    // Close() joins the worker, so it cannot finish while the callback is still blocked.
    std::future<bool> closed = std::async(std::launch::async, [this]
    {
        return Server().Close();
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
    EXPECT_FALSE(Server().SendData(AsSpan("data")));
}

TEST_F(RemoteConsoleTest, SendDataWithoutClientReturnsFalseAndKeepsServerUsable)
{
    const uint16_t port = StartServer();

    // No client has connected yet, so the data is dropped and the call reports failure.
    EXPECT_FALSE(Server().SendData(AsSpan("dropped")));

    constexpr std::string_view text = "kept";
    const TestClient client(port);
    ASSERT_TRUE(WaitForConnection(Server()));
    EXPECT_TRUE(Server().SendData(AsSpan(text)));
    EXPECT_EQ(client.Receive(text.size()), text);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, SendDataEmptySpanReturnsTrueOnlyWhenClientConnected)
{
    const uint16_t port = StartServer();

    // An empty span with no client is reported as a failure, like any other send.
    EXPECT_FALSE(Server().SendData(AsSpan("")));

    const TestClient client(port);
    ASSERT_TRUE(WaitForConnection(Server()));
    EXPECT_TRUE(Server().SendData(AsSpan("")));
    EXPECT_FALSE(client.HasPendingData());
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, SendDataDefaultConstructedEmptySpanIsHandled)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(WaitForConnection(Server()));

    EXPECT_TRUE(Server().SendData(gsl::span<const char>{}));
    EXPECT_FALSE(client.HasPendingData());
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, SendDataDeliversBytesInOrder)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(WaitForConnection(Server()));

    EXPECT_TRUE(Server().SendData(AsSpan("a")));
    EXPECT_TRUE(Server().SendData(AsSpan("bc")));
    EXPECT_TRUE(Server().SendData(AsSpan("def")));
    EXPECT_EQ(client.Receive(6), "abcdef");
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, SendDataDeliversBinaryBytesWithNulAndHighBit)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(WaitForConnection(Server()));

    // Embedded NUL and bytes >= 0x80 must be transferred unchanged (char is passed through as-is).
    const std::string binary("a\0b\xff\x80z", 6);
    EXPECT_TRUE(Server().SendData(AsSpan(binary)));
    EXPECT_EQ(client.Receive(binary.size()), binary);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, SendDataLargePayloadIsDeliveredCompletely)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(WaitForConnection(Server()));

    // Several megabytes, so send() has to loop over partial writes.
    const std::string payload = MakePayload(4 * 1024 * 1024 + 7);
    std::future<std::string> received = std::async(std::launch::async, [&client, &payload]
    {
        return client.Receive(payload.size());
    });

    EXPECT_TRUE(Server().SendData(AsSpan(payload)));
    ASSERT_EQ(received.wait_for(ioTimeout), std::future_status::ready);
    EXPECT_EQ(received.get(), payload);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, SendDataAfterCloseReturnsFalse)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(WaitForConnection(Server()));
    ASSERT_TRUE(Server().Close());

    EXPECT_FALSE(Server().SendData(AsSpan("late")));
    EXPECT_FALSE(Server().SendData(AsSpan("")));
}

TEST_F(RemoteConsoleTest, SendDataAfterClientDisconnectEventuallyReturnsFalse)
{
    const uint16_t port = StartServer();
    TestClient client(port);
    ASSERT_TRUE(WaitForConnection(Server()));

    client.Disconnect();
    ASSERT_TRUE(WaitForDisconnect(Server()));

    // No client is connected any more, so the call is a no-op returning false.
    EXPECT_FALSE(Server().SendData(AsSpan("gone")));
    EXPECT_TRUE(Server().Close());
}

// ---------------------------------------------------------------------------
// Single client and concurrency
// ---------------------------------------------------------------------------

TEST_F(RemoteConsoleTest, OnlyFirstClientIsServed)
{
    const auto recorder = std::make_shared<Recorder>();
    const uint16_t port = StartServer(RecordTo(recorder));

    constexpr std::string_view firstText = "abc";
    {
        const TestClient first(port);
        first.Send(firstText);
        ASSERT_TRUE(WaitForBytes(*recorder, firstText.size()));
    }
    ASSERT_TRUE(WaitForDisconnect(Server()));

    // The server accepts exactly one client, so the second connection is never read from.
    const TestClient second(port);
    second.Send("zzz");
    std::this_thread::sleep_for(quietPeriod);

    EXPECT_EQ(recorder->Data(), firstText);
    EXPECT_FALSE(Server().SendData(AsSpan("to-second")));
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, SendDataFromMultipleThreadsDoesNotInterleaveWithinCall)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(WaitForConnection(Server()));

    // `static constexpr`, workaround for MSVC error C3493
    static constexpr size_t countWriters = 4;
    static constexpr size_t recordsPerWriter = 50;
    static constexpr size_t total = countWriters * recordsPerWriter * recordSize;

    std::future<std::string> received = std::async(std::launch::async, [&client]
    {
        return client.Receive(total);
    });

    std::vector<std::future<void>> writers;
    writers.reserve(countWriters);
    for (size_t writer = 0; writer < countWriters; ++writer)
    {
        writers.push_back(std::async(std::launch::async, [this, writer]
        {
            for (size_t seq = 0; seq < recordsPerWriter; ++seq)
            {
                EXPECT_TRUE(Server().SendData(AsSpan(MakeRecord(writer, seq))));
            }
        }));
    }
    for (std::future<void> &future : writers)
    {
        ASSERT_EQ(future.wait_for(ioTimeout), std::future_status::ready);
        future.get();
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
        ASSERT_EQ(record.at(0), 'w');
        const size_t colon = record.find(':');
        const size_t semicolon = record.find(';');
        ASSERT_NE(colon, std::string::npos);
        ASSERT_NE(semicolon, std::string::npos);
        const size_t writer = std::stoul(record.substr(1, colon - 1));
        const size_t seq = std::stoul(record.substr(colon + 1, semicolon - colon - 1));
        ASSERT_LT(writer, countWriters);
        EXPECT_EQ(seq, nextSeq.at(writer)) << "writer " << writer;
        EXPECT_EQ(record, MakeRecord(writer, seq));
        ++nextSeq.at(writer);
    }
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteConsoleTest, CloseConcurrentWithSendDataDoesNotHang)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(WaitForConnection(Server()));

    // `static constexpr`, workaround for MSVC error C3493
    static constexpr size_t senderIterations = 1000;
    static constexpr size_t chunkSize = 256;
    std::future<void> writer = std::async(std::launch::async, [this]
    {
        for (size_t i = 0; i < senderIterations; ++i)
        {
            Server().SendData(AsSpan(MakePayload(chunkSize)));
        }
    });

    std::future<bool> closed = std::async(std::launch::async, [this]
    {
        return Server().Close();
    });
    ASSERT_EQ(closed.wait_for(ioTimeout), std::future_status::ready);
    EXPECT_TRUE(closed.get());

    // Sends started after Close() fail; sends still in flight must have finished before Close() returned.
    ASSERT_EQ(writer.wait_for(ioTimeout), std::future_status::ready);
    writer.get();
    EXPECT_FALSE(Server().SendData(AsSpan("after")));
}

} // unnamed namespace
