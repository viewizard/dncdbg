// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef _WIN32

#include "config/config.h"
#include "utils/downloader.h"
#include "utils/int_to_string.h"
#include "utils/utf.h"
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

    // WinHTTP is used instead of WinINet: WinHttpSetTimeouts() bounds every phase of the request,
    // including the wait for response headers, which the WinINet per-handle timeouts did not enforce.
    WinHttpHandle session(
        WinHttpOpen(L"dncdbg", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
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

    // WinHTTP follows redirects by default, so the status code corresponds to the final response.
    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0))
    {
        output = Win32ErrorMessage("WinHttpSendRequest", GetLastError());
        return false;
    }
    if (!WinHttpReceiveResponse(request.get(), nullptr))
    {
        output = Win32ErrorMessage("WinHttpReceiveResponse", GetLastError());
        return false;
    }
    DWORD statusCode = 0;
    DWORD statusCodeLength = sizeof(statusCode);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusCodeLength, WINHTTP_NO_HEADER_INDEX))
    {
        output = Win32ErrorMessage("WinHttpQueryHeaders", GetLastError());
        return false;
    }
    if (statusCode < httpStatusOk || statusCode >= httpStatusMultipleChoices)
    {
        output = "HTTP request failed with status code " + IntegerToString(statusCode);
        return false;
    }

    std::string responseData;

    // Preallocate the body buffer based on the advertised size, so a multi-chunk
    // response does not have to grow (and copy) the string repeatedly.
    DWORD contentLength = 0;
    DWORD contentLengthBufferSize = sizeof(contentLength);
    if (WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &contentLength, &contentLengthBufferSize,
                            WINHTTP_NO_HEADER_INDEX) &&
        contentLength != 0)
    {
        responseData.reserve(contentLength < maxPreallocatedResponseSize ? contentLength : maxPreallocatedResponseSize);
    }

    std::vector<char> buffer(readBufferSize);
    for (;;)
    {
        DWORD bytesRead = 0;
        if (!WinHttpReadData(request.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &bytesRead))
        {
            output = Win32ErrorMessage("WinHttpReadData", GetLastError());
            return false;
        }
        if (bytesRead == 0)
        {
            break;
        }
        responseData.append(buffer.data(), bytesRead);
    }

    output = std::move(responseData);
    return true;
}

} // namespace dncdbg

#endif // _WIN32
