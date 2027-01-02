// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#if defined(FEATURE_PAL) && !defined(__APPLE__)

#include "config/config.h"
#include "utils/downloader.h"
#include "utils/int_to_string.h"
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <curl/curl.h>
#include <dlfcn.h>
#include <limits>
#include <string_view>
#include <system_error>
#include <utility>

namespace DNCDbg
{

namespace
{

constexpr long httpStatusOk = 200;
constexpr long httpStatusMultipleChoices = 300;

// The Content-Length header is controlled by the remote server, so it is only
// used as an allocation hint and is never allowed to exceed this limit. This
// keeps a broken or malicious server from forcing a huge allocation before any
// data arrives, while still covering the size of typical source files.
constexpr size_t maxPreallocatedResponseSize = 16U * 1024U * 1024U;

// Name of the response header that carries the body size, including the colon.
constexpr std::string_view contentLengthHeader = "content-length:";

// Prefix of the status line that starts every response, including each
// intermediate response of a redirect chain.
constexpr std::string_view statusLinePrefix = "http/";

// libcurl expresses its timeouts in whole seconds.
constexpr uint32_t millisecondsPerSecond = 1000;

// Number of redirects that are followed before the request fails. libcurl releases
// before 8.3.0 follow an unlimited number of redirects by default, so a redirect
// loop keeps the request running until the request timeout expires. Setting the
// limit explicitly stops such a loop the same way the WinHTTP and NSURLSession
// implementations do.
constexpr long maxRedirectCount = 30;

// Connect timeout used when the request timeout is disabled. CURLOPT_CONNECTTIMEOUT treats zero
// as its 300 second default instead of no limit, so a practically unlimited value (365 days) is used.
constexpr long unlimitedConnectTimeoutSeconds = 365L * 24L * 60L * 60L;

// Restrict both direct requests and redirect targets to HTTP and HTTPS.
// libcurl 7.85.0 deprecated the numeric protocol options in favor of the
// string-based variants, so the variant matching the build-time headers is
// selected here.
#if LIBCURL_VERSION_NUM >= 0x075500 // libcurl 7.85.0
constexpr const char *pAllowedProtocolsStr = "http,https";
#else
constexpr long allowedProtocols = CURLPROTO_HTTP | CURLPROTO_HTTPS;
#endif

using CurlGlobalInit = CURLcode (*)(long);
using CurlEasyInit = CURL *(*)();
using CurlEasySetopt = CURLcode (*)(CURL *, CURLoption, ...);
using CurlEasyPerform = CURLcode (*)(CURL *);
using CurlEasyGetinfo = CURLcode (*)(CURL *, CURLINFO, ...);
using CurlEasyStrerror = const char *(*)(CURLcode);
using CurlEasyCleanup = void (*)(CURL *);

struct CurlApi
{
    CurlGlobalInit globalInit = nullptr;
    CurlEasyInit easyInit = nullptr;
    CurlEasySetopt easySetopt = nullptr;
    CurlEasyPerform easyPerform = nullptr;
    CurlEasyGetinfo easyGetinfo = nullptr;
    CurlEasyStrerror easyStrerror = nullptr;
    CurlEasyCleanup easyCleanup = nullptr;
};

// The resolved libcurl functions and the error that prevented their use, if any.
// An empty `error` means libcurl is ready to use.
struct CurlRuntime
{
    CurlApi api;
    std::string error;
};

// Holds the downloaded body and the size hint for it. The same object is passed
// to both libcurl callbacks: the header callback records the Content-Length of
// the most recent response, and the write callback reserves storage for the body
// when its first chunk arrives.
struct ResponseBuffer
{
    std::string data;
    size_t sizeHint = 0;
};

// Case-insensitive comparison only covers ASCII letters, which is enough for
// URL schemes and HTTP header names. All other bytes are compared as-is.
constexpr char ToLowerAscii(char value)
{
    return value >= 'A' && value <= 'Z' ? static_cast<char>(value - 'A' + 'a') : value;
}

constexpr bool EqualsAsciiCaseInsensitive(std::string_view lhs, std::string_view rhs)
{
    if (lhs.size() != rhs.size())
    {
        return false;
    }

    for (size_t i = 0; i < lhs.size(); ++i)
    {
        if (ToLowerAscii(lhs.at(i)) != ToLowerAscii(rhs.at(i)))
        {
            return false;
        }
    }
    return true;
}

// Header callback. Records the Content-Length of the most recent response, so
// the body buffer can be allocated once instead of growing geometrically while
// data arrives. A status line starts a new response, such as a redirect, so any
// hint recorded for the previous response is discarded. Returning a value other
// than `size * itemCount` aborts the transfer. The signature must match
// curl_write_callback.
// NOLINTNEXTLINE(misc-const-correctness,readability-non-const-parameter)
size_t HeaderCallback(char *pBuffer, size_t size, size_t itemCount, void *pUserData)
{
    if (itemCount != 0 && size > std::numeric_limits<size_t>::max() / itemCount)
    {
        return 0;
    }

    const size_t byteCount = size * itemCount;
    auto &response = *static_cast<ResponseBuffer *>(pUserData);
    const std::string_view line(pBuffer, byteCount);

    if (EqualsAsciiCaseInsensitive(line.substr(0, statusLinePrefix.size()), statusLinePrefix))
    {
        response.sizeHint = 0;
        return byteCount;
    }

    if (!EqualsAsciiCaseInsensitive(line.substr(0, contentLengthHeader.size()), contentLengthHeader))
    {
        return byteCount;
    }

    const char *const pEnd = pBuffer + byteCount;
    const char *pCursor = pBuffer + contentLengthHeader.size();
    while (pCursor != pEnd && (*pCursor == ' ' || *pCursor == '\t'))
    {
        ++pCursor;
    }

    uint64_t declaredSize = 0;
    const auto result = std::from_chars(pCursor, pEnd, declaredSize);
    if (result.ec == std::errc{} && result.ptr != pCursor)
    {
        // The value comes from the remote server, so it is capped.
        response.sizeHint = declaredSize < maxPreallocatedResponseSize ? static_cast<size_t>(declaredSize)
                                                                       : maxPreallocatedResponseSize;
    }
    return byteCount;
}

// Appends the received chunk to the response buffer. The body storage is
// reserved on the first chunk, using the size hint of the response that
// supplied it, which is the final response of a redirect chain unless an
// earlier response carried a body of its own. Returning a value other than the
// chunk size aborts the transfer. The signature must match curl_write_callback.
// NOLINTNEXTLINE(misc-const-correctness,readability-non-const-parameter)
size_t WriteCallback(char *pContents, size_t size, size_t itemCount, void *pUserData)
{
    if (itemCount != 0 && size > std::numeric_limits<size_t>::max() / itemCount)
    {
        return 0;
    }

    const size_t byteCount = size * itemCount;
    if (byteCount != 0)
    {
        auto &response = *static_cast<ResponseBuffer *>(pUserData);
        if (response.data.empty() && response.sizeHint > response.data.capacity())
        {
            response.data.reserve(response.sizeHint);
        }
        response.data.append(pContents, byteCount);
    }
    return byteCount;
}

// dlsym() returns nullptr both on error and for a symbol with a null value,
// so dlerror() is used to distinguish these cases.
void *LoadSymbol(void *pHandle, const char *pName)
{
    dlerror();
    void *const pSymbol = dlsym(pHandle, pName);
    return dlerror() == nullptr ? pSymbol : nullptr;
}

bool LoadCurlApi(void *pHandle, CurlApi &api)
{
    api.globalInit = reinterpret_cast<CurlGlobalInit>(LoadSymbol(pHandle, "curl_global_init"));
    api.easyInit = reinterpret_cast<CurlEasyInit>(LoadSymbol(pHandle, "curl_easy_init"));
    api.easySetopt = reinterpret_cast<CurlEasySetopt>(LoadSymbol(pHandle, "curl_easy_setopt"));
    api.easyPerform = reinterpret_cast<CurlEasyPerform>(LoadSymbol(pHandle, "curl_easy_perform"));
    api.easyGetinfo = reinterpret_cast<CurlEasyGetinfo>(LoadSymbol(pHandle, "curl_easy_getinfo"));
    api.easyStrerror = reinterpret_cast<CurlEasyStrerror>(LoadSymbol(pHandle, "curl_easy_strerror"));
    api.easyCleanup = reinterpret_cast<CurlEasyCleanup>(LoadSymbol(pHandle, "curl_easy_cleanup"));

    return api.globalInit != nullptr &&
           api.easyInit != nullptr &&
           api.easySetopt != nullptr &&
           api.easyPerform != nullptr &&
           api.easyGetinfo != nullptr &&
           api.easyStrerror != nullptr &&
           api.easyCleanup != nullptr;
}

// Returns true for an absolute http:// or https:// URL that has a host. The host is the
// authority, which ends at the first '/', '?' or '#'. Without it ("http:///path") there is
// nothing to connect to, so the URL is rejected here, as the WinHTTP and NSURL implementations do.
bool IsAbsoluteHttpUrl(std::string_view url)
{
    const size_t schemeEnd = url.find("://");
    if (schemeEnd == std::string_view::npos)
    {
        return false;
    }

    const std::string_view scheme = url.substr(0, schemeEnd);
    if (!EqualsAsciiCaseInsensitive(scheme, "http") && !EqualsAsciiCaseInsensitive(scheme, "https"))
    {
        return false;
    }

    const std::string_view afterScheme = url.substr(schemeEnd + 3);
    const size_t authorityEnd = afterScheme.find_first_of("/?#");
    const size_t authorityLength = authorityEnd == std::string_view::npos ? afterScheme.size() : authorityEnd;
    return authorityLength != 0;
}

// Loads libcurl and initializes it. The library is intentionally never unloaded:
// curl_global_init() is meant to run once per program, and reloading libcurl for
// every download would only add overhead.
CurlRuntime LoadCurlRuntime()
{
    CurlRuntime runtime;

    // The debugger does not link against libcurl directly; instead, the common
    // library names are probed and the runtime dependency stays optional. The
    // first failure is remembered because it corresponds to the primary name.
    constexpr std::array libraryNames{"libcurl.so.4", "libcurl.so", "libcurl.so.3"};
    std::string loadError;
    void *pHandle = nullptr;
    for (const char *pName : libraryNames)
    {
        dlerror(); // Clear any existing error
        pHandle = dlopen(pName, RTLD_LAZY | RTLD_LOCAL);
        if (pHandle != nullptr)
        {
            break;
        }
        if (loadError.empty())
        {
            const char *const pError = dlerror();
            if (pError != nullptr)
            {
                loadError = pError;
            }
        }
    }
    if (pHandle == nullptr)
    {
        runtime.error = "Unable to load libcurl";
        if (!loadError.empty())
        {
            runtime.error += ": ";
            runtime.error += loadError;
        }
        return runtime;
    }

    if (!LoadCurlApi(pHandle, runtime.api))
    {
        dlclose(pHandle);
        runtime.error = "Unable to load the required libcurl functions";
        return runtime;
    }

    const CURLcode globalInitResult = runtime.api.globalInit(CURL_GLOBAL_DEFAULT);
    if (globalInitResult != CURLE_OK)
    {
        runtime.error = "libcurl initialization failed: ";
        runtime.error += runtime.api.easyStrerror(globalInitResult);
    }
    return runtime;
}

// Returns the libcurl state. The static variable is initialized exactly once on
// first use, which C++11 guarantees is thread-safe.
const CurlRuntime &GetCurlRuntime()
{
    static const CurlRuntime runtime = LoadCurlRuntime();
    return runtime;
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

    // libcurl also accepts schemes such as ftp://, but the status code query
    // below is HTTP-specific, so require HTTP or HTTPS explicitly.
    if (!IsAbsoluteHttpUrl(urlStr))
    {
        output = "URL must be an absolute HTTP or HTTPS URL";
        return false;
    }

    const CurlRuntime &runtime = GetCurlRuntime();
    if (!runtime.error.empty())
    {
        output = runtime.error;
        return false;
    }
    const CurlApi &api = runtime.api;

    CURL *const pCurl = api.easyInit();
    if (pCurl == nullptr)
    {
        output = "Unable to create a libcurl request";
        return false;
    }

    // Declared before the cleanup guard, so the buffer outlives the libcurl handle that holds a
    // pointer to it.
    ResponseBuffer response;

    const struct EasyCleanup
    {
        EasyCleanup(CURL *pHandle, CurlEasyCleanup cleanupFunction)
            : m_pHandle(pHandle),
              m_cleanup(cleanupFunction)
        {
        }

        EasyCleanup(EasyCleanup &&) = delete;
        EasyCleanup(const EasyCleanup &) = delete;
        EasyCleanup &operator=(EasyCleanup &&) = delete;
        EasyCleanup &operator=(const EasyCleanup &) = delete;

        ~EasyCleanup()
        {
            m_cleanup(m_pHandle);
        }

        CURL *m_pHandle;
        CurlEasyCleanup m_cleanup;
    } easyCleanup(pCurl, api.easyCleanup);

    const auto setopt = [&api, pCurl](CURLoption option, auto value)
    {
        return api.easySetopt(pCurl, option, value) == CURLE_OK;
    };

    const uint32_t requestTimeoutMs = Config::GetHttpRequestTimeoutMs();
    // libcurl uses whole seconds. Round up, so a non-zero sub-second value is
    // not truncated to zero, which would disable the timeout. Zero is kept as
    // zero, because CURLOPT_TIMEOUT treats it as no limit.
    const long requestTimeoutSeconds =
        requestTimeoutMs == 0
            ? 0L
            : static_cast<long>((static_cast<uint64_t>(requestTimeoutMs) + millisecondsPerSecond - 1) /
                                millisecondsPerSecond);
    const long connectTimeoutSeconds = requestTimeoutMs == 0 ? unlimitedConnectTimeoutSeconds : requestTimeoutSeconds;

    // CURLOPT_NOSIGNAL disables the signal-based name resolution timeouts,
    // which are unsafe in multithreaded applications.
    // CURLOPT_ACCEPT_ENCODING with an empty string makes libcurl advertise
    // every compression scheme it supports and decompress the response
    // transparently, which reduces the amount of data transferred.
    // CURLOPT_HEADERFUNCTION is only used to preallocate the body buffer
    // based on the Content-Length header.
    if (!setopt(CURLOPT_URL, urlStr.c_str()) ||
#if LIBCURL_VERSION_NUM >= 0x075500 // libcurl 7.85.0
        !setopt(CURLOPT_PROTOCOLS_STR, pAllowedProtocolsStr) ||
        !setopt(CURLOPT_REDIR_PROTOCOLS_STR, pAllowedProtocolsStr) ||
#else
        !setopt(CURLOPT_PROTOCOLS, allowedProtocols) ||
        !setopt(CURLOPT_REDIR_PROTOCOLS, allowedProtocols) ||
#endif
        !setopt(CURLOPT_HEADERFUNCTION, HeaderCallback) ||
        !setopt(CURLOPT_HEADERDATA, &response) ||
        !setopt(CURLOPT_WRITEFUNCTION, WriteCallback) ||
        !setopt(CURLOPT_WRITEDATA, &response) ||
        !setopt(CURLOPT_USERAGENT, "dncdbg") ||
        !setopt(CURLOPT_ACCEPT_ENCODING, "") ||
        !setopt(CURLOPT_FOLLOWLOCATION, 1L) ||
        !setopt(CURLOPT_MAXREDIRS, maxRedirectCount) ||
        !setopt(CURLOPT_NOSIGNAL, 1L) ||
        !setopt(CURLOPT_CONNECTTIMEOUT, connectTimeoutSeconds) ||
        !setopt(CURLOPT_TIMEOUT, requestTimeoutSeconds))
    {
        output = "Unable to configure the libcurl request";
        return false;
    }

    const CURLcode performResult = api.easyPerform(pCurl);
    if (performResult != CURLE_OK)
    {
        output = "HTTP request failed: ";
        output += api.easyStrerror(performResult);
        return false;
    }

    // With CURLOPT_FOLLOWLOCATION set, the response status corresponds to the
    // final response.
    long responseCode = 0;
    if (api.easyGetinfo(pCurl, CURLINFO_RESPONSE_CODE, &responseCode) != CURLE_OK)
    {
        output = "Unable to read the HTTP response status";
        return false;
    }
    if (responseCode < httpStatusOk || responseCode >= httpStatusMultipleChoices)
    {
        output = "HTTP request failed with status code " + IntegerToString(responseCode);
        return false;
    }

    output = std::move(response.data);
    return true;
}

} // namespace DNCDbg

#endif // defined(FEATURE_PAL) && !defined(__APPLE__)
