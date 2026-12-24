// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// RemoteServer behavior that depends on the Winsock implementation (utils/remote_server_win32.cpp).
// The file is built and run on Windows only.
#ifdef _WIN32

#include "unittests/utils/remote_server_test_util.h"
#include <thread>

namespace
{

using RemoteServerTestUtil::EstablishConnection;
using RemoteServerTestUtil::FindFreePort;
using RemoteServerTestUtil::ReadExactly;
using RemoteServerTestUtil::RemoteServer;
using RemoteServerTestUtil::RemoteServerTest;
using RemoteServerTestUtil::TestClient;

class RemoteServerWin32Test : public RemoteServerTest
{
};

// WSAStartup() / WSACleanup() are reference-counted by the server, so closing one server must not
// shut Winsock down while another server of the process is still using it.
TEST_F(RemoteServerWin32Test, ClosingOneServerKeepsWinsockRunningForAnother)
{
    ASSERT_TRUE(Server().Initialize(FindFreePort()));

    // The first server holds its port, so FindFreePort() cannot return it again.
    const uint16_t secondPort = FindFreePort();
    RemoteServer second;
    ASSERT_TRUE(second.Initialize(secondPort));
    ASSERT_TRUE(Server().Close());

    // The second server still works after the first one released its Winsock reference.
    constexpr std::string_view text = "ok";
    const TestClient client(secondPort);
    client.Send(text);
    EXPECT_EQ(ReadExactly(second.GetInputStream(), text.size()), text);
    EXPECT_TRUE(second.Close());
}

// A blocked recv() times out after each poll interval, and RecvBlocking() must keep waiting for
// data instead of reporting that timeout as a failure.
TEST_F(RemoteServerWin32Test, BlockedReadKeepsWaitingAfterReceiveTimeout)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(EstablishConnection(Server(), client));

    // Must exceed the internal recv() poll interval used by the Windows implementation (100 ms),
    // so that the blocked recv() times out at least once.
    constexpr std::chrono::milliseconds blockedPeriod{350};
    constexpr std::string_view text = "late";
    std::future<std::string> pending = std::async(std::launch::async, [this, text]
    {
        return ReadExactly(Server().GetInputStream(), text.size());
    });
    std::this_thread::sleep_for(blockedPeriod);
    EXPECT_EQ(pending.wait_for(std::chrono::milliseconds{0}), std::future_status::timeout);

    client.Send(text);
    ASSERT_TRUE(WaitReady(pending));
    EXPECT_EQ(pending.get(), text);
    EXPECT_TRUE(Server().Close());
}

} // unnamed namespace

#endif // _WIN32
