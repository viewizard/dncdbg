// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef FEATURE_PAL

#include "utils/diagnostic_ipc.h"
#include "utils/logger.h"
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <palrt.h> // S_OK, E_FAIL, FAILED, HRESULT_FROM_WIN32 (via pal.h chain)
#include <poll.h>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace DNCDbg::DiagnosticIpc
{

namespace
{

// The runtime creates its default diagnostic endpoint as a Unix domain socket
// named "dotnet-diagnostic-{PID}-{disambiguation_key}-socket" in the temp
// directory. These are the constant parts of that name.
constexpr std::string_view socketPrefix = "dotnet-diagnostic-";
constexpr std::string_view socketSuffix = "-socket";
constexpr const char *pDefaultTempDir = "/tmp";

// sockaddr_un::sun_path limit on Linux/macOS.
constexpr size_t sunPathMax = sizeof(sockaddr_un::sun_path);

// Decimal base for socket name parsing.
constexpr uint64_t decimalBase = 10ULL;

// Maximum number of decimal digits in a PID. A longer digit run cannot be a valid
// PID, and capping it keeps the accumulation in ParseSocketName() from overflowing.
constexpr size_t pidMaxDigits = static_cast<size_t>(std::numeric_limits<uint32_t>::digits10) + 1;

// poll() error event mask; POLL* constants are plain int macros by POSIX API
// definition, hence the unsigned casts.
constexpr unsigned int pollErrorMask =
    static_cast<unsigned int>(POLLERR) | static_cast<unsigned int>(POLLHUP) | static_cast<unsigned int>(POLLNVAL);

// send() flags. Linux suppresses SIGPIPE per call with MSG_NOSIGNAL; macOS has no such flag,
// so IpcStreamOpen() sets SO_NOSIGPIPE on the socket instead.
#ifdef MSG_NOSIGNAL
constexpr int sendFlags = MSG_NOSIGNAL;
#else
constexpr int sendFlags = 0;
#endif

// Parses "dotnet-diagnostic-{pid}-{key}-socket" and reports whether the entry
// matches `targetPid`. Pointer-based manual parsing is used instead of sscanf
// to avoid locale / signedness pitfalls; `key` is the runtime's
// disambiguation key (based on the process start time), which this client
// does not need to interpret.
bool ParseSocketName(const char *pName, uint32_t targetPid)
{
    const size_t nameLen = std::strlen(pName);
    if (nameLen <= socketPrefix.size() + socketSuffix.size())
    {
        return false;
    }

    if (std::string_view(pName, socketPrefix.size()) != socketPrefix ||
        std::string_view(pName + nameLen - socketSuffix.size(), socketSuffix.size()) != socketSuffix)
    {
        return false;
    }

    // Parse PID: decimal digits, at most pidMaxDigits (a longer run is not a
    // valid PID), followed by '-'.
    const char *pCursor = pName + socketPrefix.size();
    const char *const pPidStart = pCursor;
    uint64_t pid = 0;
    size_t digits = 0;
    while (digits < pidMaxDigits && *pCursor >= '0' && *pCursor <= '9')
    {
        pid = (pid * decimalBase) + static_cast<uint64_t>(*pCursor - '0');
        ++pCursor;
        ++digits;
    }
    // The runtime writes the PID in plain decimal, so a leading zero never belongs to a valid name.
    const bool hasLeadingZero = digits > 1 && *pPidStart == '0';
    if (digits == 0 || *pCursor != '-' || hasLeadingZero || pid != static_cast<uint64_t>(targetPid))
    {
        return false;
    }
    ++pCursor; // skip '-'

    // Parse disambiguation key: decimal digits, at least one, up to the suffix.
    digits = 0;
    while (*pCursor >= '0' && *pCursor <= '9')
    {
        ++pCursor;
        ++digits;
    }

    // The remainder must be exactly the suffix. Its length follows from the
    // already known name length, so no second strlen() scan over the name is
    // needed and the length check is implied by the comparison itself.
    const size_t keyLen = nameLen - static_cast<size_t>(pCursor - pName);
    return digits > 0 && std::string_view(pCursor, keyLen) == socketSuffix;
}

// Returns the temp directory to scan: $TMPDIR if defined and non-empty,
// otherwise /tmp (no wordexp / tilde expansion). The value is copied, because
// the pointer returned by getenv() may be invalidated by a concurrent setenv().
std::string ResolveTempDir()
{
    const char *pTmp = getenv("TMPDIR");
    if (pTmp != nullptr && pTmp[0] != '\0')
    {
        return pTmp;
    }

    return pDefaultTempDir;
}

// Returns the monotonic clock value in milliseconds (steady_clock never goes backwards).
uint64_t NowMs()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// Waits until the descriptor is ready for `events` or the timeout elapses.
// Returns 1 if ready, 0 on timeout, -1 on error. Retries on EINTR within the budget.
int PollReady(int fd, short events, unsigned timeoutMs)
{
    const uint64_t deadline = NowMs() + timeoutMs;

    pollfd pfd{};
    pfd.fd = fd;
    pfd.events = events;

    while (true)
    {
        const uint64_t now = NowMs();
        if (now >= deadline)
        {
            return 0;
        }

        const int result = ::poll(&pfd, 1, static_cast<int>(deadline - now));
        if (result > 0)
        {
            // bugprone-signed-bitwise: poll event masks are a short bit field
            // by POSIX API definition, operate on them via unsigned.
            const auto revents = static_cast<unsigned int>(pfd.revents);
            if ((revents & static_cast<unsigned int>(events)) != 0)
            {
                return 1;
            }
            if ((revents & pollErrorMask) != 0)
            {
                return -1;
            }
            continue; // spurious wakeup
        }
        if (result == 0)
        {
            return 0;
        }
        if (errno == EINTR)
        {
            continue;
        }

        return -1;
    }
}

} // unnamed namespace

// Endpoint discovery: scan the temp directory for
// "dotnet-diagnostic-{pid}-{key}-socket" entries matching `pid` and return the
// absolute path of the match. readdir order is not specified, so the first
// match in lexical order is used; multiple matches (should not happen for
// one live PID) produce a warning. The path length is checked
// against the sockaddr_un::sun_path limit and the entry must be a socket.
HRESULT IpcEndpointResolve(uint32_t pid, std::string &outEndpoint)
{
    outEndpoint.clear();

    const std::string tempDir = ResolveTempDir();

    DIR *pDir = opendir(tempDir.c_str());
    if (pDir == nullptr)
    {
        LOGE(log << "DiagnosticIpc: failed to open temp directory '" << tempDir << "', errno=" << errno);
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }

    // Only the best candidate name is kept while scanning. The absolute path is
    // built once at the end instead of for every match, since readdir() order
    // is unspecified.
    std::string matchName;
    bool multiple = false;
    while (const dirent *pEntry = readdir(pDir))
    {
        // cppcoreguidelines-pro-bounds-array-to-pointer-decay: d_name is a
        // fixed-size char array by POSIX API definition.
        const char *pName = pEntry->d_name; // NOLINT(cppcoreguidelines-pro-bounds-array-to-pointer-decay)
        if (!ParseSocketName(pName, pid))
        {
            continue;
        }

        if (matchName.empty())
        {
            matchName.assign(pName);
            continue;
        }

        // Another matching socket exists: keep the lexically smallest name, so
        // the choice does not depend on the unspecified readdir() order.
        multiple = true;
        if (matchName.compare(pName) > 0)
        {
            matchName.assign(pName);
        }
    }
    closedir(pDir);

    if (matchName.empty())
    {
        LOGD(log << "DiagnosticIpc: no diagnostic socket found for PID " << pid << " in '" << tempDir << "'");
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }

    outEndpoint.reserve(tempDir.size() + 1 + matchName.size());
    outEndpoint.append(tempDir);
    if (!outEndpoint.empty() && outEndpoint.back() != '/')
    {
        outEndpoint += '/';
    }
    outEndpoint += matchName;

    if (multiple)
    {
        LOGW(log << "DiagnosticIpc: multiple diagnostic sockets found for PID " << pid
                 << ", using the first in lexical order: " << outEndpoint);
    }

    if (outEndpoint.size() >= sunPathMax)
    {
        LOGE(log << "DiagnosticIpc: socket path is too long (" << outEndpoint.size() << "): " << outEndpoint);
        outEndpoint.clear();
        return E_FAIL;
    }

    struct stat sb{};
    if (stat(outEndpoint.c_str(), &sb) != 0 || !S_ISSOCK(sb.st_mode))
    {
        LOGD(log << "DiagnosticIpc: diagnostic endpoint is not a socket file: " << outEndpoint);
        outEndpoint.clear();
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }

    return S_OK;
}

// Connects an AF_UNIX SOCK_STREAM socket to `endpoint`. A non-blocking connect
// with a connectTimeoutMs budget is used: fcntl(O_NONBLOCK) -> connect ->
// poll(POLLOUT) -> getsockopt(SO_ERROR). The descriptor stays non-blocking on
// purpose: the read / write loops rely on EAGAIN + poll() to enforce
// ioTimeoutMs. EINTR is handled on connect.
HRESULT IpcStreamOpen(const std::string &endpoint, IpcHandle &outHandle)
{
    outHandle = invalidIpcHandle;

    // An empty path is rejected before a descriptor is created: on Linux a zero-filled sun_path is an abstract
    // namespace address, so connect() alone cannot be relied on to reject it.
    if (endpoint.empty())
    {
        LOGE(log << "DiagnosticIpc: socket path is empty");
        return E_FAIL;
    }

    if (endpoint.size() >= sunPathMax)
    {
        LOGE(log << "DiagnosticIpc: socket path is too long (" << endpoint.size() << "): " << endpoint);
        return E_FAIL;
    }

    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
    {
        LOGE(log << "DiagnosticIpc: socket() failed, errno=" << errno);
        return E_FAIL;
    }

    // sockaddr_un is zero-initialized, and the length was checked against
    // sun_path above, so the copy fits and the path stays NUL-terminated.
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-array-to-pointer-decay)
    std::memcpy(addr.sun_path, endpoint.data(), endpoint.size());

#ifdef SO_NOSIGPIPE
    // macOS: a write to a closed peer must fail with EPIPE, not raise SIGPIPE.
    const int noSigPipe = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, sizeof(noSigPipe));
#endif

    const int flags = ::fcntl(fd, F_GETFL, 0); // NOLINT(cppcoreguidelines-pro-type-vararg)
    if (flags < 0)
    {
        LOGE(log << "DiagnosticIpc: fcntl(F_GETFL) failed, errno=" << errno);
        ::close(fd);
        return E_FAIL;
    }

    // cppcoreguidelines-pro-type-vararg: fcntl is a POSIX variadic function;
    // F_SETFL takes an int argument. The file status flags are an int bit mask
    // by POSIX API definition, so the OR is done in unsigned arithmetic.
    const int nonBlockingFlags =
        static_cast<int>(static_cast<unsigned int>(flags) | static_cast<unsigned int>(O_NONBLOCK));
    if (::fcntl(fd, F_SETFL, nonBlockingFlags) < 0) // NOLINT(cppcoreguidelines-pro-type-vararg)
    {
        LOGE(log << "DiagnosticIpc: fcntl(O_NONBLOCK) failed, errno=" << errno);
        ::close(fd);
        return E_FAIL;
    }

    const int connectResult = ::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr));
    if (connectResult < 0 && errno != EINPROGRESS && errno != EINTR)
    {
        // Note, EINTR on a non-blocking socket means the connection attempt
        // continues in the background; handle it like EINPROGRESS below.
        LOGD(log << "DiagnosticIpc: connect() failed to '" << endpoint << "', errno=" << errno);
        ::close(fd);
        return E_FAIL;
    }

    if (connectResult < 0)
    {
        // EINPROGRESS or EINTR: wait for writability within the connect budget.
        const int pollResult = PollReady(fd, POLLOUT, connectTimeoutMs);
        if (pollResult <= 0)
        {
            LOGD(log << "DiagnosticIpc: connect() " << (pollResult == 0 ? "timed out" : "failed") << " to '" << endpoint
                     << "'");
            ::close(fd);
            return E_FAIL;
        }

        int soError = 0;
        socklen_t soErrorLen = sizeof(soError);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soError, &soErrorLen) < 0)
        {
            LOGE(log << "DiagnosticIpc: getsockopt(SO_ERROR) failed for '" << endpoint << "', errno=" << errno);
            ::close(fd);
            return E_FAIL;
        }

        if (soError != 0)
        {
            LOGD(log << "DiagnosticIpc: connect() failed to '" << endpoint << "', SO_ERROR=" << soError);
            ::close(fd);
            return E_FAIL;
        }
    }

    outHandle = fd;
    return S_OK;
}

// Closes the socket descriptor; -1 is normalized to a no-op.
void IpcStreamClose(IpcHandle handle)
{
    if (handle != invalidIpcHandle)
    {
        ::close(handle);
    }
}

// read() loop until exactly `length` bytes are received: handles partial
// reads, retries on EINTR, polls with an ioTimeoutMs budget on EAGAIN /
// EWOULDBLOCK, treats EOF as an error.
HRESULT IpcStreamReadAll(IpcHandle handle, uint8_t *pBuffer, size_t length)
{
    size_t total = 0;
    while (total < length)
    {
        const ssize_t bytesRead = ::read(handle, pBuffer + total, length - total);
        if (bytesRead > 0)
        {
            total += static_cast<size_t>(bytesRead);
            continue;
        }

        if (bytesRead == 0)
        {
            LOGE(log << "DiagnosticIpc: unexpected EOF while reading, got " << total << " of " << length);
            return E_FAIL;
        }

        if (errno == EINTR)
        {
            continue;
        }

        if (errno == EAGAIN || errno == EWOULDBLOCK)
        {
            if (PollReady(handle, POLLIN, ioTimeoutMs) <= 0)
            {
                LOGE(log << "DiagnosticIpc: read() timed out, errno=" << errno);
                return E_FAIL;
            }
            continue;
        }

        LOGE(log << "DiagnosticIpc: read() failed, errno=" << errno);
        return E_FAIL;
    }

    return S_OK;
}

// send() loop until exactly `length` bytes are sent: handles partial writes,
// retries on EINTR, polls with an ioTimeoutMs budget on EAGAIN / EWOULDBLOCK.
// send() is used instead of write() so SIGPIPE is never raised (see sendFlags).
HRESULT IpcStreamWriteAll(IpcHandle handle, const uint8_t *pBuffer, size_t length)
{
    size_t total = 0;
    while (total < length)
    {
        const ssize_t bytesWritten = ::send(handle, pBuffer + total, length - total, sendFlags);
        if (bytesWritten > 0)
        {
            total += static_cast<size_t>(bytesWritten);
            continue;
        }

        if (bytesWritten < 0 && errno == EINTR)
        {
            continue;
        }

        if (bytesWritten < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            if (PollReady(handle, POLLOUT, ioTimeoutMs) <= 0)
            {
                LOGE(log << "DiagnosticIpc: send() timed out, errno=" << errno);
                return E_FAIL;
            }
            continue;
        }

        LOGE(log << "DiagnosticIpc: send() failed, errno=" << errno);
        return E_FAIL;
    }

    return S_OK;
}

} // namespace DNCDbg::DiagnosticIpc

#endif // FEATURE_PAL
