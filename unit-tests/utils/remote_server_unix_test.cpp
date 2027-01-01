// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// RemoteServer behavior that depends on the POSIX implementation (utils/remote_server_unix.cpp).
// The file is built and run on macOS and Linux only.
#if defined(__APPLE__) || defined(__linux__)

#include "unit-tests/utils/remote_server_test_util.h"
#include <array>
#include <cctype>
#include <fcntl.h>
#include <filesystem>
#include <netinet/tcp.h>

namespace
{

using RemoteServerTestUtil::EstablishConnection;
using RemoteServerTestUtil::RemoteServerTest;
using RemoteServerTestUtil::TestClient;

// Returns true if the socket is bound to the loopback address on the given port.
bool IsBoundToPort(int descriptor, uint16_t port)
{
    sockaddr_in addr{};
    socklen_t length = sizeof(addr);
    if (::getsockname(descriptor, reinterpret_cast<sockaddr *>(&addr), &length) != 0)
    {
        return false;
    }
    return addr.sin_family == AF_INET && ntohs(addr.sin_port) == port;
}

// Returns true if the socket has a peer, i.e. it is a connected socket and not a listener.
bool HasPeer(int descriptor)
{
    sockaddr_in peer{};
    socklen_t peerLength = sizeof(peer);
    return ::getpeername(descriptor, reinterpret_cast<sockaddr *>(&peer), &peerLength) == 0;
}

// Returns the descriptor of the server socket that is bound to the given port, or -1 if there is no
// such descriptor. The listener has no peer, while the accepted client socket is connected to the
// test client.
int FindServerDescriptor(uint16_t port, bool connected)
{
    std::error_code ec;
    for (std::filesystem::directory_iterator it("/dev/fd", ec), end; !ec && it != end; it.increment(ec))
    {
        const std::string name = it->path().filename().string();
        if (name.empty() || std::isdigit(static_cast<unsigned char>(name.at(0))) == 0)
        {
            continue;
        }
        const int descriptor = std::stoi(name);
        if (IsBoundToPort(descriptor, port) && HasPeer(descriptor) == connected)
        {
            return descriptor;
        }
    }
    return -1;
}

class RemoteServerUnixTest : public RemoteServerTest
{
};

// PlatformStartup() ignores SIGPIPE for the whole process, so a write to a pipe without a reader
// fails with EPIPE instead of terminating the debugger process.
TEST_F(RemoteServerUnixTest, InitializeIgnoresSigpipe)
{
    StartServer();

    std::array<int, 2> descriptors{};
    ASSERT_EQ(::pipe(descriptors.data()), 0);

    // Both ends are closed before the results are checked, so that a failed check does not leave a
    // descriptor open after the test. errno is saved before the last close(), because that call may
    // change it.
    const int readEndCloseResult = ::close(descriptors.at(0));
    const ssize_t writeResult = ::write(descriptors.at(1), "x", 1);
    const int writeError = errno;
    const int writeEndCloseResult = ::close(descriptors.at(1));

    ASSERT_EQ(readEndCloseResult, 0);
    EXPECT_EQ(writeResult, -1);
    EXPECT_EQ(writeError, EPIPE);
    EXPECT_EQ(writeEndCloseResult, 0);
}

// The listener must not leak into a child process that the debugger spawns.
TEST_F(RemoteServerUnixTest, ListenerDescriptorIsCloseOnExec)
{
    const uint16_t port = StartServer();
    const int descriptor = FindServerDescriptor(port, false);
    ASSERT_GE(descriptor, 0);
    const int flags = ::fcntl(descriptor, F_GETFD, 0);
    ASSERT_GE(flags, 0);
    EXPECT_NE(flags & FD_CLOEXEC, 0);
}

// The accepted client socket must not leak into a child process that the debugger spawns.
TEST_F(RemoteServerUnixTest, ClientDescriptorIsCloseOnExec)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(EstablishConnection(Server(), client));

    const int descriptor = FindServerDescriptor(port, true);
    ASSERT_GE(descriptor, 0);
    const int flags = ::fcntl(descriptor, F_GETFD, 0);
    ASSERT_GE(flags, 0);
    EXPECT_NE(flags & FD_CLOEXEC, 0);
}

// The server is a local debugger endpoint, so the listener must not be reachable from other hosts.
TEST_F(RemoteServerUnixTest, ListenerBindsToLoopbackAddressOnly)
{
    const uint16_t port = StartServer();
    const int descriptor = FindServerDescriptor(port, false);
    ASSERT_GE(descriptor, 0);

    sockaddr_in addr{};
    socklen_t length = sizeof(addr);
    ASSERT_EQ(::getsockname(descriptor, reinterpret_cast<sockaddr *>(&addr), &length), 0);
    EXPECT_EQ(addr.sin_family, AF_INET);
    EXPECT_EQ(ntohs(addr.sin_port), port);
    EXPECT_EQ(addr.sin_addr.s_addr, htonl(INADDR_LOOPBACK));
}

// The accepted client socket disables Nagle's algorithm, so small protocol messages are not
// delayed by waiting for more data.
TEST_F(RemoteServerUnixTest, ClientSocketHasNoDelayEnabled)
{
    const uint16_t port = StartServer();
    const TestClient client(port);
    ASSERT_TRUE(EstablishConnection(Server(), client));

    const int descriptor = FindServerDescriptor(port, true);
    ASSERT_GE(descriptor, 0);

    int noDelay = 0;
    socklen_t length = sizeof(noDelay);
    ASSERT_EQ(::getsockopt(descriptor, IPPROTO_TCP, TCP_NODELAY, &noDelay, &length), 0);
    EXPECT_NE(noDelay, 0);
}

} // unnamed namespace

#endif // defined(__APPLE__) || defined(__linux__)
