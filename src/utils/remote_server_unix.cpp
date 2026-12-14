// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef FEATURE_PAL

#include "utils/logger.h"
#include "utils/remote_server.h"

#include <cerrno>
#include <csignal>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#if !defined(__linux__)
#include <fcntl.h>
#endif

namespace dncdbg
{

bool RemoteServer::PlatformStartup()
{
    // Ignore SIGPIPE so a send() to a closed socket returns EPIPE instead of
    // killing the process. Done once for the whole process.
    static std::once_flag sigpipeOnce;
    std::call_once(sigpipeOnce,
                   []
                   {
                       static_cast<void>(::signal(SIGPIPE, SIG_IGN));
                   });
    return true;
}

void RemoteServer::PlatformCleanup()
{
    // Nothing to do on POSIX.
}

bool RemoteServer::CreateListener(uint32_t port)
{
#if defined(__linux__)
    // Close-on-exec is applied atomically, so the listener cannot leak into a debuggee
    // child process spawned concurrently by another thread.
    const int s = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
#else
    const int s = ::socket(AF_INET, SOCK_STREAM, 0);
#endif
    if (s < 0)
    {
        LOGE(log << "RemoteServer: socket() failed, errno=" << errno);
        return false;
    }

    const int reuse = 1;
    if (::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0)
    {
        LOGW(log << "RemoteServer: setsockopt(SO_REUSEADDR) failed, errno=" << errno);
    }

#if !defined(__linux__)
    // Set FD_CLOEXEC so the listener does not leak into the debuggee child process.
    const int flags = ::fcntl(s, F_GETFD, 0);
    if (flags >= 0)
    {
        static_cast<void>(::fcntl(s, F_SETFD, flags | FD_CLOEXEC)); // NOLINT(cppcoreguidelines-pro-type-vararg)
    }
#endif

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    // Bind to the loopback interface only, as this is a local server.
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (::bind(s, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0)
    {
        LOGE(log << "RemoteServer: bind() failed on port " << port << ", errno=" << errno);
        ::close(s);
        return false;
    }

    if (::listen(s, 1) < 0)
    {
        LOGE(log << "RemoteServer: listen() failed, errno=" << errno);
        ::close(s);
        return false;
    }

    m_listener.store(s);
    return true;
}

bool RemoteServer::AcceptOne()
{
    const int listener = m_listener.load();
    if (listener < 0)
    {
        return false;
    }

    int c = -1;
    do
    {
#if defined(__linux__)
        // Close-on-exec is applied atomically to the accepted socket as well. The peer
        // address is not needed, so nullptr is passed instead of an address buffer.
        c = ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
#else
        c = ::accept(listener, nullptr, nullptr);
#endif
    } while (c < 0 && errno == EINTR && !m_stopRequested.load());

    if (c < 0)
    {
        if (!m_stopRequested.load())
        {
            LOGE(log << "RemoteServer: accept() failed, errno=" << errno);
        }
        return false;
    }

    if (m_stopRequested.load())
    {
        ::close(c);
        return false;
    }

#if !defined(__linux__)
    const int flags = ::fcntl(c, F_GETFD, 0);
    if (flags >= 0)
    {
        static_cast<void>(::fcntl(c, F_SETFD, flags | FD_CLOEXEC)); // NOLINT(cppcoreguidelines-pro-type-vararg)
    }
#endif

    const int noDelay = 1;
    if (::setsockopt(c, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&noDelay), sizeof(noDelay)) < 0)
    {
        LOGW(log << "RemoteServer: setsockopt(TCP_NODELAY) failed, errno=" << errno);
    }

    m_client.store(c);
    return true;
}

void RemoteServer::CloseListener()
{
    // Claim the descriptor so that exactly one thread releases it.
    const int listener = m_listener.exchange(-1);
    if (listener >= 0)
    {
        ::close(listener);
    }
}

void RemoteServer::CloseClient()
{
    SetClientConnected(false);

    // Claim the descriptor so that exactly one thread releases it.
    const int client = m_client.exchange(-1);
    if (client < 0)
    {
        return;
    }

    // Wake a recv() / send() that may be blocked on this socket.
    ::shutdown(client, SHUT_RDWR);

    // Wait for every in-flight RecvBlocking() to return (shutdown() above has woken them),
    // then wait for an in-flight SendToClient() to finish, so a recycled descriptor number can
    // never be used by recv() or send(). The lock order is always m_recvMutex, then m_sendMutex.
    std::unique_lock recvLock(m_recvMutex);
    m_recvCv.wait(recvLock,
                  [this]
                  {
                      return m_recvInFlight == 0;
                  });
    const std::scoped_lock sendGuard(m_sendMutex);
    ::close(client);
}

void RemoteServer::WakeupForShutdown()
{
    // Closing the listener is what unblocks a pending accept() on the platforms used here.
    // The claim (exchange) guarantees the descriptor is released exactly once, even if
    // Close() runs concurrently.
    const int listener = m_listener.exchange(-1);
    if (listener >= 0)
    {
        ::shutdown(listener, SHUT_RDWR);
        ::close(listener);
    }

    // Only shut the client socket down, so a blocked recv() / send() returns. The descriptor
    // itself is released by the worker thread (or by Close() after the join), therefore an
    // I/O call in flight can never observe a closed (and possibly recycled) descriptor.
    const int client = m_client.load();
    if (client >= 0)
    {
        ::shutdown(client, SHUT_RDWR);
    }
}

int RemoteServer::RecvBlocking(gsl::span<char> buffer)
{
    if (buffer.empty())
    {
        return -1;
    }

    // The descriptor is read and the call registered under m_recvMutex. The lock is released
    // before the blocking recv(), so CloseClient() can always take it. CloseClient() shuts the
    // socket down (waking a blocked recv()) and waits for m_recvInFlight to drop to zero before
    // releasing the descriptor.
    int client = -1;
    {
        const std::scoped_lock guard(m_recvMutex);
        client = m_client.load();
        if (client < 0)
        {
            return -1;
        }
        ++m_recvInFlight;
    }

    ssize_t n = 0;
    do
    {
        n = ::recv(client, buffer.data(), buffer.size(), 0);
    } while (n < 0 && errno == EINTR && !m_stopRequested.load());
    const int err = (n < 0) ? errno : 0;

    {
        const std::scoped_lock guard(m_recvMutex);
        --m_recvInFlight;
        if (m_recvInFlight == 0)
        {
            m_recvCv.notify_all();
        }
    }

    if (n < 0)
    {
        if (!m_stopRequested.load())
        {
            LOGE(log << "RemoteServer: recv() failed, errno=" << err);
        }
        return -1;
    }
    return static_cast<int>(n);
}

bool RemoteServer::SendAll(gsl::span<const char> data) const
{
    // The descriptor is read once and stays valid for the whole call: the caller holds
    // m_sendMutex, and CloseClient() releases the descriptor under the same mutex.
    const int client = m_client.load();
    if (client < 0)
    {
        return false;
    }

    size_t sent = 0;
    while (sent < data.size())
    {
        const ssize_t chunk = ::send(client, data.data() + sent, data.size() - sent,
#ifdef MSG_NOSIGNAL
                                     MSG_NOSIGNAL
#else
                                     0
#endif
        );
        if (chunk < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            LOGE(log << "RemoteServer: send() failed, errno=" << errno);
            return false;
        }
        if (chunk == 0)
        {
            return false;
        }
        sent += static_cast<size_t>(chunk);
    }
    return true;
}

} // namespace dncdbg

#endif // FEATURE_PAL
