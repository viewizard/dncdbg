// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Behavior of RemoteServer that must be the same on every platform. The platform-specific parts
// are covered in remote_server_unix_test.cpp (macOS, Linux) and remote_server_win32_test.cpp
// (Windows).

#include "unittests/utils/remote_server_test_util.h"
#include <array>
#include <limits>
#include <memory>
#include <thread>

namespace
{

using DNCDbg::RemoteServer;
using RemoteServerTestUtil::bufferSize;
using RemoteServerTestUtil::EstablishConnection;
using RemoteServerTestUtil::FindFreePort;
using RemoteServerTestUtil::ioTimeout;
using RemoteServerTestUtil::MakeBinaryPayload;
using RemoteServerTestUtil::MakePayload;
using RemoteServerTestUtil::PortOccupier;
using RemoteServerTestUtil::quietPeriod;
using RemoteServerTestUtil::ReadExactly;
using RemoteServerTestUtil::RemoteServerTest;
using RemoteServerTestUtil::TestClient;

// ---------------------------------------------------------------------------
// Initialize / Close lifecycle
// ---------------------------------------------------------------------------

TEST_F(RemoteServerTest, InitializeRejectsPortZero)
{
    EXPECT_FALSE(Server().Initialize(0));
}

TEST_F(RemoteServerTest, InitializeRejectsPortAboveValidRange)
{
    EXPECT_FALSE(Server().Initialize(65536));
    EXPECT_FALSE(Server().Initialize(std::numeric_limits<uint32_t>::max()));
}

TEST_F(RemoteServerTest, InitializeAcceptsHighestValidPort)
{
    // 65535 is the upper edge of the valid range. Binding to low ports needs root privileges on
    // POSIX systems and administrator rights on Windows, so the lower edge (1) is not tested here.
    EXPECT_TRUE(Server().Initialize(65535));
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, InitializeSucceedsOnFreePort)
{
    StartServer();
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, InitializeFailsWhenPortIsInUse)
{
    const uint16_t port = FindFreePort();
    const PortOccupier occupier(port);

    EXPECT_FALSE(Server().Initialize(port));

    // The failed attempt must not leave the object in a state that breaks the next one.
    EXPECT_TRUE(Server().Close());
    EXPECT_TRUE(Server().Initialize(FindFreePort()));
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, SecondServerCannotInitializeOnPortOfActiveServer)
{
    const uint16_t port = StartServer();

    RemoteServer other;
    EXPECT_FALSE(other.Initialize(port));
    EXPECT_TRUE(other.Close());

    // The first server is unaffected by the rejected attempt.
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, InitializeFailsWhenCalledTwice)
{
    const uint16_t port = StartServer();

    EXPECT_FALSE(Server().Initialize(port));
    EXPECT_FALSE(Server().Initialize(FindFreePort()));

    // The first session must still work after the rejected calls.
    const TestClient client(port);
    ASSERT_TRUE(EstablishConnection(Server(), client));
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, CloseWithoutInitializeSucceeds)
{
    EXPECT_TRUE(Server().Close());
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, CloseIsIdempotent)
{
    StartServer();

    EXPECT_TRUE(Server().Close());
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, CloseReleasesListeningPort)
{
    const uint16_t port = StartServer();
    ASSERT_TRUE(Server().Close());

    // Once closed, the port must be bindable again by another server.
    RemoteServer other;
    EXPECT_TRUE(other.Initialize(port));
    EXPECT_TRUE(other.Close());
}

TEST_F(RemoteServerTest, ServerIsReusableAfterClose)
{
    const uint16_t port = StartServer();
    constexpr std::string_view firstText = "first";
    {
        const TestClient client(port);
        client.Send(firstText);
        EXPECT_EQ(ReadExactly(Server().GetInputStream(), firstText.size()), firstText);
    }
    ASSERT_TRUE(Server().Close());

    ASSERT_TRUE(Server().Initialize(port));
    constexpr std::string_view secondText = "again";
    const TestClient client(port);
    client.Send(secondText);
    EXPECT_EQ(ReadExactly(Server().GetInputStream(), secondText.size()), secondText);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, ServerIsReusableAfterCloseFollowingEof)
{
    const uint16_t port = StartServer();
    constexpr std::string_view firstText = "bye";
    TestClient client(port);
    client.Send(firstText);
    client.Disconnect();
    std::istream &in = Server().GetInputStream();
    EXPECT_EQ(ReadExactly(in, firstText.size()), firstText);
    EXPECT_EQ(in.get(), std::istream::traits_type::eof());
    EXPECT_TRUE(in.eof());
    ASSERT_TRUE(Server().Close());

    // The stream state must be reset, otherwise the first read of the new session would report
    // EOF immediately without reading the new client data.
    ASSERT_TRUE(Server().Initialize(port));
    constexpr std::string_view secondText = "again";
    const TestClient secondClient(port);
    secondClient.Send(secondText);
    EXPECT_EQ(ReadExactly(Server().GetInputStream(), secondText.size()), secondText);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, ServerIsReusableAfterCloseWithUnreadInput)
{
    const uint16_t port = StartServer();
    {
        const TestClient client(port);
        constexpr std::string_view text = "abcdef";
        constexpr size_t firstReadSize = 3;
        client.Send(text);
        EXPECT_EQ(ReadExactly(Server().GetInputStream(), firstReadSize), "abc");
    }
    ASSERT_TRUE(Server().Close());

    // The unread remainder of the previous session must not be returned to the new one.
    ASSERT_TRUE(Server().Initialize(port));
    constexpr std::string_view secondText = "XYZ";
    const TestClient client(port);
    client.Send(secondText);
    EXPECT_EQ(ReadExactly(Server().GetInputStream(), secondText.size()), secondText);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, ServerIsReusableAfterCloseWithUnflushedOutput)
{
    const uint16_t port = StartServer();
    {
        const TestClient client(port);
        ASSERT_TRUE(EstablishConnection(Server(), client));
        std::ostream &out = Server().GetOutputStream();
        out << "old";
    }
    ASSERT_TRUE(Server().Close());

    // The unflushed data of the previous session must not be delivered to the new one.
    ASSERT_TRUE(Server().Initialize(port));
    const TestClient client(port);
    ASSERT_TRUE(EstablishConnection(Server(), client));
    constexpr std::string_view text = "new";
    std::ostream &out = Server().GetOutputStream();
    out << text << std::flush;
    EXPECT_TRUE(out.good());
    EXPECT_EQ(client.Receive(text.size()), text);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, RepeatedInitializeCloseCyclesWork)
{
    constexpr size_t cycleCount = 20;
    constexpr std::string_view text = "x";
    for (size_t cycle = 0; cycle < cycleCount; ++cycle)
    {
        const uint16_t port = FindFreePort();
        ASSERT_TRUE(Server().Initialize(port)) << "cycle " << cycle;
        const TestClient client(port);
        client.Send(text);
        ASSERT_EQ(ReadExactly(Server().GetInputStream(), text.size()), text) << "cycle " << cycle;
        ASSERT_TRUE(Server().Close()) << "cycle " << cycle;
    }
}

TEST_F(RemoteServerTest, CloseWhileWaitingForClientReturnsPromptly)
{
    StartServer();

    std::future<bool> closed = std::async(std::launch::async, [this]
    {
        return Server().Close();
    });
    ASSERT_EQ(closed.wait_for(ioTimeout), std::future_status::ready);
    EXPECT_TRUE(closed.get());
}

TEST_F(RemoteServerTest, CloseWithIdleConnectedClientReturnsPromptlyAndEndsClientStream)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(EstablishConnection(Server(), client));

    // The worker thread is blocked waiting for the session to end; Close() must still return.
    std::future<bool> closed = std::async(std::launch::async, [this]
    {
        return Server().Close();
    });
    ASSERT_EQ(closed.wait_for(ioTimeout), std::future_status::ready);
    EXPECT_TRUE(closed.get());

    // The server shut the connection down, so the client sees end-of-stream (an empty result).
    EXPECT_EQ(client.Receive(1), "");
}

TEST_F(RemoteServerTest, TwoServersOnDifferentPortsServeIndependently)
{
    StartServer();
    // The first server holds its port, so FindFreePort() cannot return it again.
    const uint16_t secondPort = FindFreePort();
    RemoteServer second;
    ASSERT_TRUE(second.Initialize(secondPort));

    ASSERT_TRUE(Server().Close());

    // Closing the first server must not affect the second one.
    const TestClient client(secondPort);
    ASSERT_TRUE(EstablishConnection(second, client));
    constexpr std::string_view reply = "ok";
    std::ostream &out = second.GetOutputStream();
    out << reply << std::flush;
    EXPECT_TRUE(out.good());
    EXPECT_EQ(client.Receive(reply.size()), reply);
    EXPECT_TRUE(second.Close());
}

TEST(RemoteServerLifetimeTest, DestructorWithoutInitializeIsSafe)
{
    RemoteServer unused;
}

TEST(RemoteServerLifetimeTest, DestructorClosesServerWhileClientIsConnected)
{
    const uint16_t port = FindFreePort();
    auto scoped = std::make_unique<RemoteServer>();
    ASSERT_TRUE(scoped->Initialize(port));

    constexpr std::string_view text = "x";
    const TestClient client(port);
    client.Send(text);
    EXPECT_EQ(ReadExactly(scoped->GetInputStream(), text.size()), text);

    // Destroyed without Close(), while the client is still connected.
    scoped.reset();

    RemoteServer other;
    EXPECT_TRUE(other.Initialize(port));
    EXPECT_TRUE(other.Close());
}

// ---------------------------------------------------------------------------
// Input stream
// ---------------------------------------------------------------------------

TEST_F(RemoteServerTest, ReadBeforeInitializeReportsEof)
{
    EXPECT_EQ(Server().GetInputStream().get(), std::istream::traits_type::eof());
}

TEST_F(RemoteServerTest, ReadAfterCloseReportsEof)
{
    StartServer();
    ASSERT_TRUE(Server().Close());

    std::istream &in = Server().GetInputStream();
    EXPECT_EQ(in.get(), std::istream::traits_type::eof());
    EXPECT_TRUE(in.eof());
}

TEST_F(RemoteServerTest, ZeroLengthReadReturnsWithoutWaitingForClient)
{
    StartServer();

    // No client is connected: a zero-length read must not wait for one.
    std::istream &in = Server().GetInputStream();
    char byte = 0;
    in.read(&byte, 0);
    EXPECT_TRUE(in.good());
    EXPECT_EQ(in.gcount(), 0);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, InputBlocksUntilClientConnects)
{
    const uint16_t port = StartServer();

    constexpr std::string_view text = "hello";
    std::future<std::string> pending = std::async(std::launch::async, [this, text]
    {
        return ReadExactly(Server().GetInputStream(), text.size());
    });

    std::this_thread::sleep_for(quietPeriod);
    EXPECT_EQ(pending.wait_for(std::chrono::milliseconds{0}), std::future_status::timeout);

    const TestClient client(port);
    client.Send(text);
    ASSERT_TRUE(WaitReady(pending));
    EXPECT_EQ(pending.get(), text);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, InputReadBlocksUntilFullRequestedSizeArrives)
{
    const uint16_t port = StartServer();

    constexpr std::string_view text = "hello";
    constexpr std::string_view firstPart = "he";
    constexpr std::string_view secondPart = "llo";
    std::future<std::string> pending = std::async(std::launch::async, [this, text]
    {
        return ReadExactly(Server().GetInputStream(), text.size());
    });

    const TestClient client(port);
    client.Send(firstPart);
    std::this_thread::sleep_for(quietPeriod);
    EXPECT_EQ(pending.wait_for(std::chrono::milliseconds{0}), std::future_status::timeout);

    client.Send(secondPart);
    ASSERT_TRUE(WaitReady(pending));
    EXPECT_EQ(pending.get(), text);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, InputReadsLineSentByClient)
{
    const uint16_t port = StartServer();

    constexpr std::string_view text = "hello\n";
    const TestClient client(port);
    client.Send(text);

    std::string line;
    EXPECT_TRUE(std::getline(Server().GetInputStream(), line));
    EXPECT_EQ(line, "hello");
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, InputReadsPayloadLargerThanInternalBuffer)
{
    const uint16_t port = StartServer();

    // The read asks for far more than the internal buffer holds, so it takes the direct recv()
    // path.
    constexpr size_t payloadSize = 20000;
    const std::string payload = MakePayload(payloadSize);
    const TestClient client(port);
    client.Send(payload);

    const std::string received = ReadExactly(Server().GetInputStream(), payload.size());
    EXPECT_EQ(received.size(), payload.size());
    EXPECT_TRUE(received == payload);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, InputReadsMixedChunkSizesInOrder)
{
    const uint16_t port = StartServer();

    // Spans several buffer refills.
    constexpr size_t payloadSize = 4 * bufferSize + 123;
    const std::string payload = MakePayload(payloadSize);
    const TestClient client(port);
    client.Send(payload);

    // Covers: a single byte, a read smaller than the buffer, a read just below and just at the
    // buffer size, and a read that bypasses the buffer. The remainder is read last.
    constexpr std::array<size_t, 5> chunks{1, 100, 4095, 4096, 5000};
    std::istream &in = Server().GetInputStream();
    std::string received;
    for (const size_t chunk : chunks)
    {
        received += ReadExactly(in, chunk);
    }
    received += ReadExactly(in, payload.size() - received.size());

    EXPECT_EQ(received.size(), payload.size());
    EXPECT_TRUE(received == payload);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, InputReceivesBinaryDataWithNulAndHighBit)
{
    const uint16_t port = StartServer();

    const std::string payload = MakeBinaryPayload();
    const TestClient client(port);
    client.Send(payload);

    EXPECT_EQ(ReadExactly(Server().GetInputStream(), payload.size()), payload);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, InputReceivesLargePayloadCompletely)
{
    const uint16_t port = StartServer();

    // Several megabytes, so the payload is read straight from the socket in many recv() calls.
    constexpr size_t payloadSize = 4 * 1024 * 1024 + 7;
    const std::string payload = MakePayload(payloadSize);
    TestClient client(port);
    std::future<void> sending = std::async(std::launch::async, [&client, &payload]
    {
        client.Send(payload);
        client.Disconnect();
    });

    const std::string received = ReadExactly(Server().GetInputStream(), payload.size());
    ASSERT_TRUE(WaitReady(sending));
    sending.get();

    EXPECT_EQ(received.size(), payload.size());
    EXPECT_TRUE(received == payload);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, InputReceivesPayloadSentBeforeClientDisconnect)
{
    const uint16_t port = StartServer();

    constexpr size_t payloadSize = 20000;
    const std::string payload = MakePayload(payloadSize);
    {
        const TestClient client(port);
        client.Send(payload);
    }

    std::istream &in = Server().GetInputStream();
    const std::string received = ReadExactly(in, payload.size());
    EXPECT_EQ(received.size(), payload.size());
    EXPECT_TRUE(received == payload);
    EXPECT_EQ(in.get(), std::istream::traits_type::eof());
    EXPECT_TRUE(in.eof());
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, InputReportsEofAfterClientDisconnects)
{
    const uint16_t port = StartServer();

    constexpr std::string_view text = "abc";
    TestClient client(port);
    client.Send(text);
    client.Disconnect();

    std::istream &in = Server().GetInputStream();
    EXPECT_EQ(ReadExactly(in, text.size()), text);
    EXPECT_EQ(in.get(), std::istream::traits_type::eof());
    EXPECT_TRUE(in.eof());
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, InputEofIsStickyAndLaterClientsAreNotServed)
{
    const uint16_t port = StartServer();

    constexpr std::string_view firstText = "bye";
    {
        const TestClient first(port);
        first.Send(firstText);
    }

    std::istream &in = Server().GetInputStream();
    EXPECT_EQ(ReadExactly(in, firstText.size()), firstText);
    EXPECT_EQ(in.get(), std::istream::traits_type::eof());
    EXPECT_TRUE(in.eof());

    // The server serves exactly one client, so a second connection is never read from.
    const TestClient second(port);
    second.Send("hi");

    in.clear();
    EXPECT_EQ(in.get(), std::istream::traits_type::eof());
    EXPECT_TRUE(in.eof());
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, PendingReadReturnsEofWhenServerClosesBeforeClientConnects)
{
    StartServer();

    std::future<int> pending = std::async(std::launch::async, [this]
    {
        return Server().GetInputStream().get();
    });

    std::this_thread::sleep_for(quietPeriod);
    EXPECT_TRUE(Server().Close());

    ASSERT_TRUE(WaitReady(pending));
    EXPECT_EQ(pending.get(), std::istream::traits_type::eof());
}

TEST_F(RemoteServerTest, PendingReadReturnsEofWhenServerClosesWhileClientIsConnected)
{
    const uint16_t port = StartServer();

    constexpr std::string_view text = "ping";
    const TestClient client(port);
    client.Send(text);
    EXPECT_EQ(ReadExactly(Server().GetInputStream(), text.size()), text);

    std::future<int> pending = std::async(std::launch::async, [this]
    {
        return Server().GetInputStream().get();
    });

    std::this_thread::sleep_for(quietPeriod);
    EXPECT_TRUE(Server().Close());

    ASSERT_TRUE(WaitReady(pending));
    EXPECT_EQ(pending.get(), std::istream::traits_type::eof());
}

// ---------------------------------------------------------------------------
// Output stream
// ---------------------------------------------------------------------------

TEST_F(RemoteServerTest, OutputBeforeInitializeIsDroppedAndStreamStaysGood)
{
    std::ostream &out = Server().GetOutputStream();
    out << "dropped" << std::flush;
    EXPECT_TRUE(out.good());
}

TEST_F(RemoteServerTest, OutputAfterCloseIsDroppedAndStreamStaysGood)
{
    StartServer();
    ASSERT_TRUE(Server().Close());

    std::ostream &out = Server().GetOutputStream();
    out << "late" << std::flush;
    EXPECT_TRUE(out.good());
}

TEST_F(RemoteServerTest, OutputBeforeClientConnectsIsDroppedAndStreamStaysGood)
{
    const uint16_t port = StartServer();

    std::ostream &out = Server().GetOutputStream();
    out << "dropped" << std::flush;
    EXPECT_TRUE(out.good());

    const TestClient client(port);
    ASSERT_TRUE(EstablishConnection(Server(), client));

    constexpr std::string_view kept = "kept";
    out << kept << std::flush;
    EXPECT_TRUE(out.good());
    // The dropped data must not arrive, so the first bytes the client sees are "kept".
    EXPECT_EQ(client.Receive(kept.size()), kept);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, FlushedOutputIsDeliveredInOrder)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(EstablishConnection(Server(), client));

    constexpr std::string_view expected = "abcd";
    std::ostream &out = Server().GetOutputStream();
    out << "a" << "bc" << 'd' << std::flush;
    EXPECT_TRUE(out.good());
    EXPECT_EQ(client.Receive(expected.size()), expected);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, OutputDeliversBinaryDataWithNulAndHighBit)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(EstablishConnection(Server(), client));

    const std::string payload = MakeBinaryPayload();
    std::ostream &out = Server().GetOutputStream();
    out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    out << std::flush;
    EXPECT_TRUE(out.good());
    EXPECT_EQ(client.Receive(payload.size()), payload);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, UnflushedOutputIsNotSentUntilFlush)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(EstablishConnection(Server(), client));

    constexpr std::string_view text = "pending";
    std::ostream &out = Server().GetOutputStream();
    out << text;
    std::this_thread::sleep_for(quietPeriod);
    EXPECT_FALSE(client.HasPendingData());

    out << std::flush;
    EXPECT_EQ(client.Receive(text.size()), text);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, OutputExactBufferSizeIsNotSentUntilFlush)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(EstablishConnection(Server(), client));

    // A write that exactly fills the internal buffer stays buffered until an explicit flush.
    const std::string payload = MakePayload(bufferSize);
    std::ostream &out = Server().GetOutputStream();
    out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    std::this_thread::sleep_for(quietPeriod);
    EXPECT_FALSE(client.HasPendingData());

    out << std::flush;
    EXPECT_TRUE(out.good());
    const std::string received = client.Receive(payload.size());
    EXPECT_EQ(received.size(), payload.size());
    EXPECT_TRUE(received == payload);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, OutputCharacterWritesOverflowBufferInOrder)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(EstablishConnection(Server(), client));

    // More than the internal buffer, written one character at a time (overflow() path).
    constexpr size_t count = 10000;
    const std::string expected = MakePayload(count);
    std::ostream &out = Server().GetOutputStream();
    for (const char c : expected)
    {
        out.put(c);
    }
    out << std::flush;
    EXPECT_TRUE(out.good());
    const std::string received = client.Receive(count);
    EXPECT_EQ(received.size(), expected.size());
    EXPECT_TRUE(received == expected);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, LargeOutputWriteIsSentAfterBufferedDataInOrder)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(EstablishConnection(Server(), client));

    // "head" is buffered, the large body bypasses the buffer, and "tail" is buffered again.
    const std::string head = "head-";
    constexpr size_t bodySize = 5000;
    const std::string body = MakePayload(bodySize);
    const std::string tail = "-tail";

    std::ostream &out = Server().GetOutputStream();
    out << head;
    out.write(body.data(), static_cast<std::streamsize>(body.size()));
    out << tail << std::flush;
    EXPECT_TRUE(out.good());

    const std::string expected = head + body + tail;
    const std::string received = client.Receive(expected.size());
    EXPECT_EQ(received.size(), expected.size());
    EXPECT_TRUE(received == expected);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, OutputLargePayloadIsDeliveredCompletely)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(EstablishConnection(Server(), client));

    // Several megabytes, so send() has to loop over partial writes.
    static constexpr size_t payloadSize = 4 * 1024 * 1024 + 7; // `static constexpr`, workaround for MSVC error C3493
    const std::string payload = MakePayload(payloadSize);
    std::future<std::string> receiving = std::async(std::launch::async, [&client]
    {
        return client.Receive(payloadSize);
    });

    std::ostream &out = Server().GetOutputStream();
    out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    out << std::flush;
    EXPECT_TRUE(out.good());

    ASSERT_TRUE(WaitReady(receiving));
    const std::string data = receiving.get();
    EXPECT_EQ(data.size(), payload.size());
    EXPECT_TRUE(data == payload);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, ZeroLengthWriteSendsNothing)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(EstablishConnection(Server(), client));

    std::ostream &out = Server().GetOutputStream();
    out.write("", 0);
    out << std::flush;
    EXPECT_TRUE(out.good());
    EXPECT_FALSE(client.HasPendingData());

    constexpr std::string_view text = "x";
    out << text << std::flush;
    EXPECT_EQ(client.Receive(text.size()), text);
    EXPECT_TRUE(Server().Close());
}

TEST_F(RemoteServerTest, OutputAfterClientDisconnectIsDroppedAndStreamStaysGood)
{
    const uint16_t port = StartServer();

    TestClient client(port);
    constexpr std::string_view text = "ping";
    client.Send(text);
    EXPECT_EQ(ReadExactly(Server().GetInputStream(), text.size()), text);

    client.Disconnect();
    // EOF on the input side means the server has already registered the disconnect.
    std::istream &in = Server().GetInputStream();
    EXPECT_EQ(in.get(), std::istream::traits_type::eof());

    std::ostream &out = Server().GetOutputStream();
    // Both a direct write (larger than the buffer) and a buffered write are dropped silently.
    constexpr size_t largeSize = 10000;
    out << MakePayload(largeSize) << std::flush;
    EXPECT_TRUE(out.good());

    out << "x" << std::flush;
    EXPECT_TRUE(out.good());
    EXPECT_TRUE(Server().Close());
}

// ---------------------------------------------------------------------------
// Protocol-like exchange
// ---------------------------------------------------------------------------

TEST_F(RemoteServerTest, RequestResponseRoundTripUsesHeaderAndBodyFraming)
{
    const uint16_t port = StartServer();

    // Same framing as the DAP protocol: header lines, a blank line, then the body.
    const std::string body = R"({"seq":1})";
    const TestClient client(port);
    client.Send("Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);

    std::istream &in = Server().GetInputStream();
    std::string header;
    EXPECT_TRUE(std::getline(in, header));
    EXPECT_EQ(header, "Content-Length: " + std::to_string(body.size()) + "\r");

    std::string blank;
    EXPECT_TRUE(std::getline(in, blank));
    EXPECT_EQ(blank, "\r");

    EXPECT_EQ(ReadExactly(in, body.size()), body);

    const std::string response = R"({"seq":2,"success":true})";
    std::ostream &out = Server().GetOutputStream();
    out << "Content-Length: " << response.size() << "\r\n\r\n" << response << std::flush;
    EXPECT_TRUE(out.good());

    const std::string expected = "Content-Length: " + std::to_string(response.size()) + "\r\n\r\n" + response;
    EXPECT_EQ(client.Receive(expected.size()), expected);
    EXPECT_TRUE(Server().Close());
}

} // unnamed namespace
