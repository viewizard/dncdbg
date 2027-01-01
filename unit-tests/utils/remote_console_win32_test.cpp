// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// RemoteConsoleServer behavior that depends on the Winsock implementation (utils/remote_console_win32.cpp).
// The file is built and run on Windows only.
#ifdef _WIN32

#include "unit-tests/utils/remote_console_test_util.h"

namespace
{

using DNCDbg::RemoteConsoleServer;
using RemoteConsoleTestUtil::AsSpan;
using RemoteConsoleTestUtil::FindFreePort;
using RemoteConsoleTestUtil::TestClient;
using RemoteConsoleTestUtil::WaitForConnection;

// WSAStartup() / WSACleanup() are reference-counted by the server, so closing one server must not
// shut Winsock down while another server of the process is still using it.
TEST(RemoteConsoleWin32Test, ClosingOneServerKeepsWinsockRunningForAnother)
{
    const auto first = std::make_unique<RemoteConsoleServer>();
    ASSERT_TRUE(first->Initialize(FindFreePort(), {}));

    // The first server holds its port, so FindFreePort() cannot return it again.
    const uint16_t secondPort = FindFreePort();
    const auto second = std::make_unique<RemoteConsoleServer>();
    ASSERT_TRUE(second->Initialize(secondPort, {}));
    ASSERT_TRUE(first->Close());

    // The second server still works after the first one released its Winsock reference.
    constexpr std::string_view text = "ok";
    const TestClient client(secondPort);
    ASSERT_TRUE(WaitForConnection(*second));
    EXPECT_TRUE(second->SendData(AsSpan(text)));
    EXPECT_EQ(client.Receive(text.size()), text);
    EXPECT_TRUE(second->Close());
}

} // unnamed namespace

#endif // _WIN32
