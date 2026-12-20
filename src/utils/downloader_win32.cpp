// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef _WIN32

#include "config/config.h"
#include "utils/downloader.h"
#include "utils/int_to_string.h"
#include "utils/utf.h"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>
#include <windows.h>
#include <winhttp.h>

namespace dncdbg
{

namespace
{

constexpr DWORD httpStatusOk = 200;
constexpr DWORD httpStatusMultipleChoices = 300;

// The Content-Length header is controlled by the remote server, so it is only
// used as an allocation hint and is never allowed to exceed this limit. This
// keeps a broken or malicious server from forcing a huge allocation before any
// data arrives, while still covering the size of typical source files.
constexpr DWORD maxPreallocatedResponseSize = 16U * 1024U * 1024U;

// Size of each chunk read by WinHttpReadData(). The buffer is a heap-allocated
// vector (see DownloadSource()), so it does not increase the stack frame size.
constexpr DWORD readBufferSize = 16U * 1024U;

// Closes WinHTTP handles when they go out of scope.
struct WinHttpHandleDeleter
{
    void operator()(HINTERNET handle) const noexcept
    {
        if (handle != nullptr)
        {
            WinHttpCloseHandle(handle);
        }
    }
};

using WinHttpHandle = std::unique_ptr<void, WinHttpHandleDeleter>;

// Closes Win32 kernel handles, such as events, when they go out of scope.
struct KernelHandleDeleter
{
    void operator()(HANDLE handle) const noexcept
    {
        if (handle != nullptr)
        {
            CloseHandle(handle);
        }
    }
};

using KernelHandle = std::unique_ptr<void, KernelHandleDeleter>;

// Formats `operation` together with the system message for `error`. When
// FormatMessageW() has no message, the numeric error code is used instead.
std::string Win32ErrorMessage(const char *operation, DWORD error)
{
    LPWSTR messageBuffer = nullptr;
    const DWORD messageLength =
        FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                       nullptr, error, 0, reinterpret_cast<LPWSTR>(&messageBuffer), 0, nullptr);

    std::string message(operation);
    message += " failed";
    if (messageLength != 0 && messageBuffer != nullptr)
    {
        message += ": ";
        message += ToUtf8(messageBuffer);
        // FormatMessageW() appends a trailing CRLF.
        while (!message.empty() && (message.back() == '\r' || message.back() == '\n'))
        {
            message.pop_back();
        }
    }
    else
    {
        message += " (error " + IntegerToString(error) + ")";
    }

    if (messageBuffer != nullptr)
    {
        LocalFree(messageBuffer);
    }
    return message;
}

// State shared between DownloadSource() and the WinHTTP status callback, which WinHTTP calls on its
// own worker threads.
struct DownloadState
{
    // Set by DownloadSource() when the request timeout expires, so the callback stops starting
    // new operations for the request.
    std::atomic<bool> canceled{false};
    // Signaled once the request has completed or failed. The event belongs to the state, because
    // the callback can signal it after DownloadSource() has returned.
    KernelHandle finished;
    // Receives the body chunks read by WinHttpReadData().
    std::vector<char> buffer;
    std::string data;
    std::string error;
    bool succeeded = false;
};

// Reports the result of the request to DownloadSource().
void SignalFinished(DownloadState &state) noexcept
{
    static_cast<void>(SetEvent(state.finished.get()));
}

// Stores the error message of the request and reports the result to DownloadSource().
void SetError(DownloadState &state, std::string message)
{
    state.error = std::move(message);
    SignalFinished(state);
}

// Returns the WinHTTP function an asynchronous error was reported for.
const char *AsyncOperationName(DWORD_PTR apiId) noexcept
{
    switch (apiId)
    {
        case API_SEND_REQUEST:
            return "WinHttpSendRequest";
        case API_RECEIVE_RESPONSE:
            return "WinHttpReceiveResponse";
        case API_QUERY_DATA_AVAILABLE:
            return "WinHttpQueryDataAvailable";
        case API_READ_DATA:
            return "WinHttpReadData";
        case API_WRITE_DATA:
            return "WinHttpWriteData";
        default:
            return "WinHTTP request";
    }
}

// Completes the request started by DownloadSource(). WinHTTP calls the callback on its worker
// threads, and at most one callback is active for the request handle at a time. The last one,
// WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING, is guaranteed to be the last notification of the handle
// and never occurs while another notification for it is handled.
void CALLBACK DownloadStatusCallback(HINTERNET request, DWORD_PTR context, DWORD status, void *info, DWORD infoLength)
{
    if (context == 0)
    {
        return;
    }
    auto *const statePtr = reinterpret_cast<DownloadState *>(context);
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING)
    {
        // The last notification of the handle, so the state owned by the handle is released here.
        std::unique_ptr<DownloadState> owner(statePtr);
        return;
    }

    DownloadState &state = *statePtr;
    if (state.canceled.load())
    {
        // DownloadSource() has already returned to its caller, so nothing is reported.
        return;
    }

    switch (status)
    {
        case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
            if (!WinHttpReceiveResponse(request, nullptr))
            {
                SetError(state, Win32ErrorMessage("WinHttpReceiveResponse", GetLastError()));
            }
            return;

        case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
        {
            DWORD statusCode = 0;
            DWORD statusCodeSize = sizeof(statusCode);
            if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                     WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusCodeSize,
                                     WINHTTP_NO_HEADER_INDEX))
            {
                SetError(state, Win32ErrorMessage("WinHttpQueryHeaders", GetLastError()));
                return;
            }
            if (statusCode < httpStatusOk || statusCode >= httpStatusMultipleChoices)
            {
                SetError(state, "HTTP request failed with status code " + IntegerToString(statusCode));
                return;
            }

            // Preallocate the body buffer based on the advertised size, so a multi-chunk
            // response does not have to grow (and copy) the string repeatedly.
            DWORD contentLength = 0;
            DWORD contentLengthSize = sizeof(contentLength);
            if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &contentLength, &contentLengthSize,
                                    WINHTTP_NO_HEADER_INDEX) &&
                contentLength != 0)
            {
                state.data.reserve(contentLength < maxPreallocatedResponseSize ? contentLength
                                                                               : maxPreallocatedResponseSize);
            }

            if (!WinHttpQueryDataAvailable(request, nullptr))
            {
                SetError(state, Win32ErrorMessage("WinHttpQueryDataAvailable", GetLastError()));
            }
            return;
        }

        case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
        {
            const DWORD available = info == nullptr ? 0 : *static_cast<const DWORD *>(info);
            if (available == 0)
            {
                // The response body has been read completely.
                state.succeeded = true;
                SignalFinished(state);
                return;
            }
            // WinHttpQueryDataAvailable() reports the number of bytes that can be read right away, so
            // no more than the size of the buffer is requested.
            const DWORD toRead = available < static_cast<DWORD>(state.buffer.size())
                                     ? available
                                     : static_cast<DWORD>(state.buffer.size());
            if (!WinHttpReadData(request, state.buffer.data(), toRead, nullptr))
            {
                SetError(state, Win32ErrorMessage("WinHttpReadData", GetLastError()));
            }
            return;
        }

        case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
            if (infoLength == 0)
            {
                // The server closed the connection, so the response body is complete.
                state.succeeded = true;
                SignalFinished(state);
                return;
            }
            state.data.append(static_cast<const char *>(info), infoLength);
            if (!WinHttpQueryDataAvailable(request, nullptr))
            {
                SetError(state, Win32ErrorMessage("WinHttpQueryDataAvailable", GetLastError()));
            }
            return;

        case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
        {
            const auto *const result = static_cast<const WINHTTP_ASYNC_RESULT *>(info);
            SetError(state, Win32ErrorMessage(AsyncOperationName(result->dwResult), result->dwError));
            return;
        }

        default:
            return;
    }
}

} // unnamed namespace

bool DownloadSource(const std::string &urlStr, std::string &output)
{
    // Every return path assigns `output`, so clearing it up front is unnecessary.
    // Skipping the clear also keeps the function correct if `urlStr` and `output`
    // refer to the same object; clearing `output` would otherwise empty the URL.
    if (urlStr.empty())
    {
        output = "URL must not be empty";
        return false;
    }

    // ToUtf16() accepts malformed UTF-8 and silently replaces invalid sequences, so the URL is
    // converted here with MB_ERR_INVALID_CHARS to make sure that a malformed URL is reported.
    if (urlStr.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
    {
        output = "URL is not valid UTF-8";
        return false;
    }
    const int utf8Size = static_cast<int>(urlStr.size());
    const int wideSize = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, urlStr.data(), utf8Size, nullptr, 0);
    if (wideSize <= 0)
    {
        output = "URL is not valid UTF-8";
        return false;
    }
    WSTRING urlWStr(static_cast<size_t>(wideSize), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, urlStr.data(), utf8Size, urlWStr.data(), wideSize) !=
        wideSize)
    {
        output = "URL is not valid UTF-8";
        return false;
    }

    // The status code query below is HTTP-specific, so require HTTP or HTTPS explicitly.
    const bool isHttp =
        urlWStr.size() >= 7 && CompareStringOrdinal(urlWStr.data(), 7, L"http://", 7, TRUE) == CSTR_EQUAL;
    const bool isHttps =
        urlWStr.size() >= 8 && CompareStringOrdinal(urlWStr.data(), 8, L"https://", 8, TRUE) == CSTR_EQUAL;
    const size_t authorityStart = isHttp ? 7 : (isHttps ? 8 : 0);
    const size_t authorityEnd = urlWStr.find_first_of(L"/?#", authorityStart);
    const size_t authorityLength = (authorityEnd == WSTRING::npos ? urlWStr.size() : authorityEnd) - authorityStart;
    if (authorityStart == 0 || authorityLength == 0)
    {
        output = "URL must be an absolute HTTP or HTTPS URL";
        return false;
    }

    // WinHTTP is used instead of WinINet: WinHttpSetTimeouts() bounds the network operations, and the
    // request as a whole is bounded by DownloadSource() itself. The receive timeout of
    // WinHttpSetTimeouts() does not bound the wait for the response headers, and the system default
    // of WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT is much longer than the configured request timeout.
    //
    // The session is opened in asynchronous mode, because a pending WinHTTP request can only be
    // terminated by closing its request handle, which is supported for asynchronous requests only.
    WinHttpHandle session(WinHttpOpen(L"dncdbg", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                      WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
    if (!session)
    {
        output = Win32ErrorMessage("WinHttpOpen", GetLastError());
        return false;
    }

    // WinHttpSetTimeouts() takes int milliseconds, so the configured value is capped at INT_MAX.
    // The same value is used for every phase.
    const uint32_t requestTimeoutMs = Config::GetHttpRequestTimeoutMs();
    const int timeoutMs = requestTimeoutMs > static_cast<uint32_t>(std::numeric_limits<int>::max())
                              ? std::numeric_limits<int>::max()
                              : static_cast<int>(requestTimeoutMs);
    if (!WinHttpSetTimeouts(session.get(), timeoutMs, timeoutMs, timeoutMs, timeoutMs))
    {
        output = Win32ErrorMessage("WinHttpSetTimeouts", GetLastError());
        return false;
    }

    // Setting a component length to -1 makes WinHttpCrackUrl() point that component into urlWStr,
    // so only the host is copied, because WinHttpConnect() requires a null-terminated string.
    URL_COMPONENTSW parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(urlWStr.c_str(), static_cast<DWORD>(urlWStr.size()), 0, &parts))
    {
        output = Win32ErrorMessage("WinHttpCrackUrl", GetLastError());
        return false;
    }
    const std::wstring hostName(parts.lpszHostName, parts.dwHostNameLength);

    // The request target is the path followed by the query. A URL without a path requests "/".
    // The extra information also holds the fragment, which is never sent to the server.
    std::wstring target;
    if (parts.dwUrlPathLength != 0)
    {
        target.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
    }
    else
    {
        target = L"/";
    }
    if (parts.dwExtraInfoLength != 0)
    {
        const std::wstring_view extraInfo(parts.lpszExtraInfo, parts.dwExtraInfoLength);
        target.append(extraInfo.substr(0, extraInfo.find(L'#')));
    }

    WinHttpHandle connection(WinHttpConnect(session.get(), hostName.c_str(), parts.nPort, 0));
    if (!connection)
    {
        output = Win32ErrorMessage("WinHttpConnect", GetLastError());
        return false;
    }

    const DWORD requestFlags = isHttps ? WINHTTP_FLAG_SECURE : 0;
    WinHttpHandle request(WinHttpOpenRequest(connection.get(), L"GET", target.c_str(), nullptr, WINHTTP_NO_REFERER,
                                             WINHTTP_DEFAULT_ACCEPT_TYPES, requestFlags));
    if (!request)
    {
        output = Win32ErrorMessage("WinHttpOpenRequest", GetLastError());
        return false;
    }

    auto ownedState = std::make_unique<DownloadState>();
    DownloadState &state = *ownedState;
    state.finished.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (state.finished.get() == nullptr)
    {
        output = Win32ErrorMessage("CreateEvent", GetLastError());
        return false;
    }
    state.buffer.resize(readBufferSize);

    // The handle context gives the callback access to the state. It must not be NULL for
    // WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING to be sent.
    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(&state);
    if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)))
    {
        output = Win32ErrorMessage("WinHttpSetOption", GetLastError());
        return false;
    }
    if (WinHttpSetStatusCallback(request.get(), DownloadStatusCallback, WINHTTP_CALLBACK_FLAG_ALL_NOTIFICATIONS, 0) ==
        WINHTTP_INVALID_STATUS_CALLBACK)
    {
        output = Win32ErrorMessage("WinHttpSetStatusCallback", GetLastError());
        return false;
    }
    // From here on the request handle owns the state, and the handle closing notification deletes it.
    // Nothing that can fail follows, so the state is never leaked on an error path.
    static_cast<void>(ownedState.release());

    // WinHTTP follows redirects by default, so the status code queried by the callback corresponds
    // to the final response.
    std::string result;
    bool succeeded = false;
    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, context))
    {
        result = Win32ErrorMessage("WinHttpSendRequest", GetLastError());
    }
    else
    {
        // The request is bounded by the configured timeout as a whole. A timeout of zero disables
        // the limit, matching WinHttpSetTimeouts().
        const DWORD waitResult =
            WaitForSingleObject(state.finished.get(), timeoutMs > 0 ? static_cast<DWORD>(timeoutMs) : INFINITE);
        if (waitResult == WAIT_TIMEOUT)
        {
            // Closing the request handle below cancels the pending operations of the request.
            state.canceled.store(true);
            result = "HTTP request timed out";
        }
        else if (waitResult != WAIT_OBJECT_0)
        {
            state.canceled.store(true);
            result = Win32ErrorMessage("WaitForSingleObject", GetLastError());
        }
        else if (!state.succeeded)
        {
            result = state.error.empty() ? "HTTP request failed" : state.error;
        }
        else
        {
            result = std::move(state.data);
            succeeded = true;
        }
    }

    // Closing the request handle terminates a request that is still in progress. The state stays
    // alive until the handle closing notification has deleted it, so `state` must not be used below.
    request.reset();

    output = std::move(result);
    return succeeded;
}

} // namespace dncdbg

#endif // _WIN32
