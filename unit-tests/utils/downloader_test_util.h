// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_UTILS_DOWNLOADER_TEST_UTIL_H
#define UNIT_TESTS_UTILS_DOWNLOADER_TEST_UTIL_H

#include "config/config.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#endif

// Helpers shared by the downloader unit tests: a minimal HTTP server on the loopback interface.
// Each request is answered with a raw response registered for its request target, so the tests
// control the status line, headers and body exactly. Winsock is used on Windows and POSIX sockets
// on macOS and Linux.
namespace DownloaderTestUtil
{

#if defined(_WIN32)
using SocketHandle = SOCKET;
inline constexpr SocketHandle invalidSocket = INVALID_SOCKET;
#else
using SocketHandle = int;
inline constexpr SocketHandle invalidSocket = -1;
#endif

// Upper bound for reading one request, so a misbehaving client cannot keep the server reading forever.
inline constexpr size_t maxRequestSize = 64U * 1024U;
// Size of the buffer used to read requests.
inline constexpr size_t receiveBufferSize = 1024U;
// Listen backlog of the server, enough to hold the connections of the concurrent download tests.
inline constexpr int32_t listenBacklog = 16;
// Upper bound for every read and write on an accepted connection, so a client that stops sending or
// stops reading cannot keep the server thread blocked.
inline constexpr int32_t socketTimeoutSeconds = 5;
// Poll interval of the accept loop, which bounds how long the destructor waits for the thread to notice m_stop.
inline constexpr int32_t acceptPollIntervalMicroseconds = 20000;
// Granularity used when the server waits for a registered delay.
inline constexpr std::chrono::milliseconds delayPollInterval{10};

inline void CloseSocket(SocketHandle socket) noexcept
{
    if (socket == invalidSocket)
    {
        return;
    }
#if defined(_WIN32)
    ::closesocket(socket);
#else
    ::close(socket);
#endif
}

// Sends the whole buffer. Returns false if the peer closed the connection or an error occurred.
inline bool SendAll(SocketHandle socket, std::string_view data)
{
    size_t offset = 0;
    while (offset < data.size())
    {
        const char *const pChunk = data.data() + offset;
        const size_t size = data.size() - offset;
#if defined(_WIN32)
        const int sent = ::send(
            socket, pChunk, static_cast<int>(std::min(size, static_cast<size_t>(std::numeric_limits<int>::max()))), 0);
#elif defined(__linux__)
        // MSG_NOSIGNAL prevents SIGPIPE when the client has already gone away.
        const ssize_t sent = ::send(socket, pChunk, size, MSG_NOSIGNAL);
#else
        const ssize_t sent = ::send(socket, pChunk, size, 0);
#endif
        if (sent <= 0)
        {
            return false;
        }
        offset += static_cast<size_t>(sent);
    }
    return true;
}

inline void SetSocketTimeouts(SocketHandle socket) noexcept
{
#if defined(_WIN32)
    constexpr DWORD millisecondsPerSecond = 1000U;
    const DWORD timeoutMs = static_cast<DWORD>(socketTimeoutSeconds) * millisecondsPerSecond;
    ::setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeoutMs), sizeof(timeoutMs));
    ::setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&timeoutMs), sizeof(timeoutMs));
#else
    timeval timeout{};
    timeout.tv_sec = socketTimeoutSeconds;
    ::setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    ::setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
#endif
}

// Builds an HTTP/1.1 response with a Content-Length header matching `body`. `extraHeaders` must
// consist of complete "Name: value\r\n" lines.
inline std::string MakeResponse(std::string_view status, std::string_view body, std::string_view extraHeaders = {})
{
    std::string response = "HTTP/1.1 ";
    response += status;
    response += "\r\n";
    response += extraHeaders;
    response += "Content-Length: ";
    response += std::to_string(body.size());
    response += "\r\nConnection: close\r\n\r\n";
    response += body;
    return response;
}

// Serves registered raw responses on 127.0.0.1 from a background thread. Requests are handled one
// at a time, and a connection is closed after its response unless the route holds it open.
class HttpTestServer
{
  public:

    HttpTestServer()
    {
        OpenListeningSocket();
        try
        {
            m_thread = std::thread([this] { Run(); });
        }
        catch (...)
        {
            // The destructor does not run when the constructor throws, so the resources acquired by
            // OpenListeningSocket() are released here.
            Release();
            throw;
        }
    }

    ~HttpTestServer()
    {
        m_stop = true;
        if (m_thread.joinable())
        {
            m_thread.join();
        }
        Release();
    }

    HttpTestServer(const HttpTestServer &) = delete;
    HttpTestServer &operator=(const HttpTestServer &) = delete;
    HttpTestServer(HttpTestServer &&) = delete;
    HttpTestServer &operator=(HttpTestServer &&) = delete;

    // Registers the raw response for a request target (path and optional query). A request for an
    // unregistered target receives "404 Not Found". `delay` is applied before the response is sent.
    // `holdOpenDelay` keeps the connection open after the response has been sent, so a test can
    // verify that the client ends the body at the declared size instead of waiting for the
    // connection to close.
    void AddRoute(std::string target, std::string rawResponse,
                  std::chrono::milliseconds delay = std::chrono::milliseconds{0},
                  std::chrono::milliseconds holdOpenDelay = std::chrono::milliseconds{0})
    {
        const std::scoped_lock guard(m_mutex);
        m_routes[std::move(target)] = Route{std::move(rawResponse), delay, holdOpenDelay};
    }

    // Returns the absolute URL of a request target on this server. Without a target the URL has no path.
    [[nodiscard]] std::string Url(std::string_view target = {}) const
    {
        std::string url = "http://127.0.0.1:";
        url += std::to_string(m_port);
        url += target;
        return url;
    }

    // Returns the request line ("<method> <request-target> <version>") of the last request that the
    // server handled, or an empty string if it has not handled a request yet. DownloadSource() is
    // synchronous, so the line is filled in by the time the download call returns.
    [[nodiscard]] std::string LastRequestLine() const
    {
        const std::scoped_lock guard(m_mutex);
        return m_lastRequestLine;
    }

  private:

    struct Route
    {
        std::string response;
        std::chrono::milliseconds delay{0};
        std::chrono::milliseconds holdOpenDelay{0};
    };

    [[noreturn]] void Fail(const char *pWhat)
    {
        Release();
        throw std::runtime_error(std::string(pWhat) + " failed");
    }

    // Releases the listening socket and, on Windows, the Winsock reference held by the instance.
    // A repeated call releases nothing.
    void Release() noexcept
    {
        CloseSocket(m_listen);
        m_listen = invalidSocket;
#if defined(_WIN32)
        // Balances the WSAStartup() call of OpenListeningSocket(). Winsock counts its references, so
        // the flag keeps a repeated call of Release() from releasing the reference of another user.
        if (m_winsockStarted)
        {
            m_winsockStarted = false;
            ::WSACleanup();
        }
#endif
    }

    void OpenListeningSocket()
    {
#if defined(_WIN32)
        WSADATA wsaData{};
        if (::WSAStartup(MAKEWORD(2, 2), &wsaData) != 0)
        {
            throw std::runtime_error("WSAStartup failed");
        }
        m_winsockStarted = true;
#endif
        m_listen = ::socket(AF_INET, SOCK_STREAM, 0);
        if (m_listen == invalidSocket)
        {
            Fail("socket()");
        }

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = 0;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(m_listen, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0)
        {
            Fail("bind()");
        }
        if (::listen(m_listen, static_cast<int>(listenBacklog)) != 0)
        {
            Fail("listen()");
        }

#if defined(_WIN32)
        int length = static_cast<int>(sizeof(addr));
#else
        socklen_t length = sizeof(addr);
#endif
        if (::getsockname(m_listen, reinterpret_cast<sockaddr *>(&addr), &length) != 0)
        {
            Fail("getsockname()");
        }
        m_port = ntohs(addr.sin_port);
    }

    void Run()
    {
        while (!m_stop)
        {
            fd_set readSet{};
            FD_SET(m_listen, &readSet);
            timeval timeout{};
            timeout.tv_sec = 0;
            timeout.tv_usec = acceptPollIntervalMicroseconds;
#if defined(_WIN32)
            const int ready = ::select(0, &readSet, nullptr, nullptr, &timeout);
#else
            const int ready = ::select(m_listen + 1, &readSet, nullptr, nullptr, &timeout);
#endif
            if (ready <= 0)
            {
                continue;
            }

            const SocketHandle client = ::accept(m_listen, nullptr, nullptr);
            if (client == invalidSocket)
            {
                continue;
            }
            HandleClient(client);
            CloseSocket(client);
        }
    }

    void HandleClient(SocketHandle client)
    {
#if defined(__APPLE__)
        // macOS has no MSG_NOSIGNAL; SO_NOSIGPIPE prevents SIGPIPE on a write to a closed peer.
        const int enable = 1;
        ::setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &enable, sizeof(enable));
#endif
        SetSocketTimeouts(client);

        // Read until the end of the header block. Request bodies are not used by the downloader.
        std::string request;
        std::array<char, receiveBufferSize> buffer{};
        while (request.find("\r\n\r\n") == std::string::npos && request.size() < maxRequestSize)
        {
#if defined(_WIN32)
            const int received = ::recv(client, buffer.data(), static_cast<int>(buffer.size()), 0);
#else
            const ssize_t received = ::recv(client, buffer.data(), buffer.size(), 0);
#endif
            if (received <= 0)
            {
                break;
            }
            request.append(buffer.data(), static_cast<size_t>(received));
        }

        // Request line: "<method> <request-target> <version>".
        std::string target;
        const std::string requestLine = request.substr(0, request.find("\r\n"));
        const size_t targetStart = requestLine.find(' ');
        if (targetStart != std::string::npos)
        {
            const size_t targetEnd = requestLine.find(' ', targetStart + 1);
            target = requestLine.substr(targetStart + 1, targetEnd == std::string::npos ? std::string::npos
                                                                                        : targetEnd - targetStart - 1);
        }

        std::string response = MakeResponse("404 Not Found", "not found");
        std::chrono::milliseconds delay{0};
        std::chrono::milliseconds holdOpenDelay{0};
        {
            const std::scoped_lock guard(m_mutex);
            m_lastRequestLine = requestLine;
            const auto route = m_routes.find(target);
            if (route != m_routes.cend())
            {
                response = route->second.response;
                delay = route->second.delay;
                holdOpenDelay = route->second.holdOpenDelay;
            }
        }

        WaitWhileRunning(delay);
        // Holding the connection open only makes sense while the client is still receiving, so a route
        // that could not send its response is closed right away.
        if (!m_stop && SendAll(client, response))
        {
            WaitWhileRunning(holdOpenDelay);
        }
    }

    // Sleeps for `delay` in small steps, so the destructor does not have to wait for the whole
    // delay of a route that the test no longer needs.
    void WaitWhileRunning(std::chrono::milliseconds delay)
    {
        const auto deadline = std::chrono::steady_clock::now() + delay;
        while (!m_stop && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::sleep_for(delayPollInterval);
        }
    }

    SocketHandle m_listen = invalidSocket;
    uint16_t m_port = 0;
    std::atomic<bool> m_stop{false};
    mutable std::mutex m_mutex;
    // Request line of the last request that was handled, see LastRequestLine().
    std::string m_lastRequestLine;
    std::map<std::string, Route> m_routes;
    std::thread m_thread;
#if defined(_WIN32)
    // Set once the Winsock reference held by the instance has been acquired.
    bool m_winsockStarted = false;
#endif
};

// Default value of DNCDBG_HTTP_REQUEST_TIMEOUT (see Config::GetHttpRequestTimeoutMs()).
inline constexpr uint32_t defaultHttpRequestTimeoutMs = 60000;

// Sets DNCDBG_HTTP_REQUEST_TIMEOUT for the tests, so that Config::GetHttpRequestTimeoutMs() returns
// `timeoutMs`. The other settings are reset to their process environment values, the same way
// Config::Initialize() does it for a new session.
inline void SetHttpRequestTimeoutMs(uint32_t timeoutMs)
{
    DNCDbg::Config::Initialize({{"DNCDBG_HTTP_REQUEST_TIMEOUT", std::to_string(timeoutMs)}});
}

// Starts a fresh loopback server for every test. The request timeout is set to the default value
// for the duration of the test and restored afterwards, so that the configuration is not changed
// for the tests that follow.
class DownloaderTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        m_savedTimeoutMs = DNCDbg::Config::GetHttpRequestTimeoutMs();
        SetHttpRequestTimeoutMs(defaultHttpRequestTimeoutMs);
        m_server = std::make_unique<HttpTestServer>();
    }

    void TearDown() override
    {
        m_server.reset();
        SetHttpRequestTimeoutMs(m_savedTimeoutMs);
    }

    // Returns the loopback server of the test.
    [[nodiscard]] HttpTestServer &Server() const
    {
        return *m_server;
    }

  private:

    std::unique_ptr<HttpTestServer> m_server;
    // Request timeout that was in effect before the test, restored by TearDown().
    uint32_t m_savedTimeoutMs = defaultHttpRequestTimeoutMs;
};

} // namespace DownloaderTestUtil

#endif // UNIT_TESTS_UTILS_DOWNLOADER_TEST_UTIL_H
