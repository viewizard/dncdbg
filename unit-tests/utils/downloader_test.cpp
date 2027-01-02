// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Tests that apply to every platform. DownloadSource() has a separate implementation per OS
// (WinHTTP on Windows, NSURLSession on macOS, libcurl on Linux), and all of them must behave the
// same way for the cases below. OS-specific behavior is tested in downloader_win32_test.cpp,
// downloader_macos_test.cpp and downloader_linux_test.cpp.

#include "unit-tests/utils/downloader_test_util.h"
#include "utils/downloader.h"
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <thread>
#include <vector>

namespace
{

using DownloaderTestUtil::DownloaderTest;
using DownloaderTestUtil::MakeResponse;

using Clock = std::chrono::steady_clock;

// Larger than the 16 MiB body preallocation limit of the implementations, so the tail of the body is
// appended after the body buffer has been reserved.
constexpr size_t largeBodySize = 17U * 1024U * 1024U;
// Number of threads that download at the same time in the concurrent download test.
constexpr size_t threadCount = 4;
// Number of requests sent by every thread in the concurrent download test.
constexpr size_t requestsPerThread = 5;
// The slow route responds long after the short request timeout expires, so only the timeout can end
// the request.
constexpr std::chrono::milliseconds slowResponseDelay{3000};
constexpr uint32_t shortRequestTimeoutMs = 200U;
// The fast route responds well within the long request timeout, even on a loaded machine.
constexpr std::chrono::milliseconds shortResponseDelay{100};
constexpr uint32_t longRequestTimeoutMs = 10000U;
// The late route responds after the short request timeout has expired on every platform (the libcurl
// implementation rounds the request timeout up to whole seconds, so the delay must exceed one
// second), but early enough to keep the wait for the following request short.
constexpr std::chrono::milliseconds lateResponseDelay{2000};
// The connection of the held-open route stays open for longer than the request timeout, so a client
// that waits for the connection to close times out instead of completing the download.
constexpr std::chrono::milliseconds heldConnectionDelay{5000};
constexpr uint32_t heldConnectionRequestTimeoutMs = 1000U;

// Size of BinaryBody(). The body contains an embedded NUL byte, so its size cannot be taken from strlen().
constexpr size_t binaryBodySize = 13U;

// Length of the "http://" scheme prefix of the URL returned by Server().Url(), which is the position
// where credentials are inserted into that URL.
constexpr size_t httpSchemePrefixSize = 7U;

// Binary-safe body: it contains CR/LF, a NUL byte and a non-ASCII byte. It is returned by a function
// instead of being a global constant, so the initialization is deferred until the first use.
const std::string &BinaryBody()
{
    static const std::string body("alpha\r\n\0beta\xff", binaryBodySize);
    return body;
}

TEST_F(DownloaderTest, EmptyUrlIsRejected)
{
    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::DownloadSource("", output));
    EXPECT_EQ(output, "URL must not be empty");
}

// URLs that are not absolute HTTP or HTTPS URLs are rejected before any request is made.
class DownloaderRejectedUrlTest : public DownloaderTest, public ::testing::WithParamInterface<std::string>
{
};

TEST_P(DownloaderRejectedUrlTest, UrlIsRejectedWithoutRequest)
{
    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::DownloadSource(GetParam(), output));
    EXPECT_EQ(output, "URL must be an absolute HTTP or HTTPS URL");
}

// A URL that names the loopback server of the test but uses a scheme other than HTTP or HTTPS is
// rejected before any connection is made.
TEST_F(DownloaderTest, RejectedUrlIsNotRequested)
{
    std::string url = Server().Url("/file.cs");
    url.replace(0, 4, "ftp");

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::DownloadSource(url, output));
    EXPECT_EQ(output, "URL must be an absolute HTTP or HTTPS URL");
    EXPECT_TRUE(Server().LastRequestLine().empty());
}

INSTANTIATE_TEST_SUITE_P(NonHttpOrMalformed, DownloaderRejectedUrlTest,
                         ::testing::Values(
                             // Schemes other than http and https.
                             std::string("ftp://127.0.0.1/file.cs"), std::string("file:///etc/hosts"),
                             std::string("mailto:user@example.com"),
                             // No scheme.
                             std::string("example.com/path"), std::string("//127.0.0.1/path"),
                             std::string("127.0.0.1:8080"),
                             // Scheme without a host.
                             std::string("http://"), std::string("https://"), std::string("HTTP://"),
                             std::string("http:///path"), std::string("https://?query"),
                             std::string("http://#fragment"),
                             // Whitespace only, which is not a URL.
                             std::string(" "),
                             // An unknown scheme, and the HTTP and HTTPS schemes without the separator
                             // that introduces the authority.
                             std::string("httpx://127.0.0.1/file.cs"), std::string("http:/127.0.0.1/file.cs"),
                             std::string("https:/127.0.0.1/file.cs")));

// A URL that is not valid UTF-8 is rejected. The implementations either report the URL as invalid
// or fail the request, so only the failure itself is checked here.
class DownloaderInvalidUtf8UrlTest : public DownloaderTest, public ::testing::WithParamInterface<std::string>
{
};

TEST_P(DownloaderInvalidUtf8UrlTest, InvalidUtf8UrlIsRejected)
{
    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/") + GetParam(), output));
    EXPECT_FALSE(output.empty());
    EXPECT_NE(output, "previous");
}

INSTANTIATE_TEST_SUITE_P(MalformedUtf8, DownloaderInvalidUtf8UrlTest,
                         ::testing::Values(
                             // A byte that never occurs in UTF-8.
                             std::string("\xff"),
                             // A two-byte sequence whose second byte is not a continuation byte.
                             std::string("\xc3\x28"),
                             // A three-byte sequence that ends after the first continuation byte.
                             std::string("\xe2\x82")));

TEST_F(DownloaderTest, UppercaseSchemeIsAccepted)
{
    Server().AddRoute("/upper", MakeResponse("200 OK", "upper"));
    std::string url = Server().Url("/upper");
    url.replace(0, 4, "HTTP");

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(url, output)) << output;
    EXPECT_EQ(output, "upper");
}

// Credentials embedded in the URL are accepted: the request reaches the server, which ignores them.
TEST_F(DownloaderTest, UrlWithUserInfoIsAccepted)
{
    Server().AddRoute("/auth", MakeResponse("200 OK", "userinfo ok"));

    std::string url = Server().Url("/auth");
    // The credentials are inserted after the "http://" scheme.
    url.insert(httpSchemePrefixSize, "user:pass@");

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(url, output)) << output;
    EXPECT_EQ(output, "userinfo ok");
}

TEST_F(DownloaderTest, GetReturnsBodyUnchanged)
{
    Server().AddRoute("/data.bin", MakeResponse("200 OK", BinaryBody()));

    std::string output = "previous";
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/data.bin"), output)) << output;
    EXPECT_EQ(output, BinaryBody());
}

TEST_F(DownloaderTest, QueryStringIsSent)
{
    Server().AddRoute("/query?name=value&count=2", MakeResponse("200 OK", "query ok"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/query?name=value&count=2"), output)) << output;
    EXPECT_EQ(output, "query ok");
}

// A download is a GET request for the request target of the URL. The HTTP version of the request
// line is not compared, because it is selected by the platform HTTP stack.
TEST_F(DownloaderTest, RequestUsesGetMethod)
{
    Server().AddRoute("/method", MakeResponse("200 OK", "method ok"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/method"), output)) << output;
    EXPECT_EQ(output, "method ok");

    const std::string requestLine = Server().LastRequestLine();
    EXPECT_EQ(requestLine.rfind("GET /method ", 0), 0U) << requestLine;
}

// The request target is percent-encoded by the caller and must reach the server unchanged: the
// downloader neither decodes nor re-encodes it.
TEST_F(DownloaderTest, PercentEncodedPathIsSentVerbatim)
{
    Server().AddRoute("/name%20with%20spaces", MakeResponse("200 OK", "encoded ok"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/name%20with%20spaces"), output)) << output;
    EXPECT_EQ(output, "encoded ok");
}

// An encoded '#' is part of the request target and not the start of a fragment, so it reaches the
// server instead of the download being cut at that character.
TEST_F(DownloaderTest, PercentEncodedHashIsSent)
{
    Server().AddRoute("/name%23hash", MakeResponse("200 OK", "encoded hash"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/name%23hash"), output)) << output;
    EXPECT_EQ(output, "encoded hash");
}

// A URL without a path requests "/", as required by HTTP.
TEST_F(DownloaderTest, UrlWithoutPathRequestsRoot)
{
    Server().AddRoute("/", MakeResponse("200 OK", "root"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url(), output)) << output;
    EXPECT_EQ(output, "root");
}

// A URL without a path requests "/" even when it has a query, so the query reaches the server
// together with the root path.
TEST_F(DownloaderTest, UrlWithoutPathWithQueryRequestsRootAndQuery)
{
    Server().AddRoute("/?name=value", MakeResponse("200 OK", "root query"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("?name=value"), output)) << output;
    EXPECT_EQ(output, "root query");
}

// A fragment is a client-side part of a URL and is never sent to the server.
TEST_F(DownloaderTest, FragmentIsNotSent)
{
    Server().AddRoute("/frag", MakeResponse("200 OK", "fragment ignored"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/frag") + "#section", output)) << output;
    EXPECT_EQ(output, "fragment ignored");
}

// A fragment that follows a query is dropped as well, while the path and the query still reach the
// server.
TEST_F(DownloaderTest, FragmentAfterQueryIsNotSent)
{
    Server().AddRoute("/frag?keep=1", MakeResponse("200 OK", "path and query kept"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/frag?keep=1") + "#section", output)) << output;
    EXPECT_EQ(output, "path and query kept");
}

// A URL that consists of the server address and a fragment requests "/", because the fragment is
// never part of the request.
TEST_F(DownloaderTest, FragmentOnlyUrlRequestsRoot)
{
    Server().AddRoute("/", MakeResponse("200 OK", "root with fragment"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url() + "#section", output)) << output;
    EXPECT_EQ(output, "root with fragment");
}

TEST_F(DownloaderTest, EmptyBodyReplacesPreviousOutput)
{
    Server().AddRoute("/empty", MakeResponse("200 OK", ""));

    std::string output = "previous";
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/empty"), output)) << output;
    EXPECT_TRUE(output.empty());
}

TEST_F(DownloaderTest, NoContentIsSuccess)
{
    Server().AddRoute("/nocontent", MakeResponse("204 No Content", ""));

    std::string output = "previous";
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/nocontent"), output)) << output;
    EXPECT_TRUE(output.empty());
}

TEST_F(DownloaderTest, ChunkedTransferEncodingIsDecoded)
{
    Server().AddRoute("/chunked", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
                                  "5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n");

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/chunked"), output)) << output;
    EXPECT_EQ(output, "hello world");
}

// A trailer is sent after the last chunk of a chunked body. It carries headers instead of body data,
// so the download returns the decoded chunks only.
TEST_F(DownloaderTest, ChunkedTrailerIsNotPartOfBody)
{
    Server().AddRoute("/trailer", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
                                  "5\r\nhello\r\n0\r\nX-Trailer: value\r\n\r\n");

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/trailer"), output)) << output;
    EXPECT_EQ(output, "hello");
}

// A header name is compared case-insensitively, and the value that follows the colon may be
// separated from the name by any amount of optional whitespace, so the declared body size is
// recognized no matter how the server spells the header.
class DownloaderContentLengthHeaderTest : public DownloaderTest, public ::testing::WithParamInterface<std::string>
{
};

TEST_P(DownloaderContentLengthHeaderTest, BodySizeHeaderSpellingIsAccepted)
{
    const std::string response = "HTTP/1.1 200 OK\r\n" + GetParam() + "\r\nConnection: close\r\n\r\nhello world";
    Server().AddRoute("/spelled-headers", response);

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/spelled-headers"), output)) << output;
    EXPECT_EQ(output, "hello world");
}

INSTANTIATE_TEST_SUITE_P(ContentLengthHeader, DownloaderContentLengthHeaderTest,
                         ::testing::Values(
                             // The header name is compared case-insensitively.
                             std::string("Content-Length: 11"), std::string("content-length: 11"),
                             std::string("CONTENT-LENGTH: 11"),
                             // The value may follow the colon without whitespace, after several spaces or
                             // after a tab.
                             std::string("Content-Length:11"), std::string("Content-Length:    11"),
                             std::string("Content-Length:\t11")));

// A response that uses the older HTTP/1.0 version is accepted like an HTTP/1.1 response.
TEST_F(DownloaderTest, Http10ResponseIsAccepted)
{
    Server().AddRoute("/http10", "HTTP/1.0 200 OK\r\nContent-Length: 7\r\n\r\nhttp 10");

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/http10"), output)) << output;
    EXPECT_EQ(output, "http 10");
}

// An interim (1xx) response is not the final one, so the download continues until the final response
// and returns its body.
TEST_F(DownloaderTest, InterimResponseIsSkipped)
{
    Server().AddRoute("/interim", "HTTP/1.1 100 Continue\r\n\r\n" + MakeResponse("200 OK", "after interim"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/interim"), output)) << output;
    EXPECT_EQ(output, "after interim");
}

// The status of an interim (1xx) response is not the status of the download either, so a failure
// that follows an interim response is reported with the status code of the final response.
TEST_F(DownloaderTest, InterimResponseFollowedByErrorReportsFinalStatus)
{
    Server().AddRoute("/interim-error", "HTTP/1.1 100 Continue\r\n\r\n" + MakeResponse("404 Not Found", "not found"));

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/interim-error"), output));
    EXPECT_EQ(output, "HTTP request failed with status code 404");
}

TEST_F(DownloaderTest, LargeBodyIsReceivedCompletely)
{
    // A prime pattern length makes the byte values cycle through almost the whole byte range, so a
    // misplaced or truncated chunk is detected.
    constexpr size_t patternLength = 251U;
    std::string body(largeBodySize, '\0');
    for (size_t i = 0; i < body.size(); ++i)
    {
        body.at(i) = static_cast<char>(i % patternLength);
    }
    Server().AddRoute("/large", MakeResponse("200 OK", body));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/large"), output)) << output;
    ASSERT_EQ(output.size(), body.size());
    // EXPECT_TRUE instead of EXPECT_EQ, so a failure does not print both 17 MiB bodies.
    EXPECT_TRUE(output == body);
}

// 299 is the last success status, so the upper limit of the accepted range is checked here.
TEST_F(DownloaderTest, LastSuccessStatusIsAccepted)
{
    Server().AddRoute("/299", MakeResponse("299 Unknown Success", "success"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/299"), output)) << output;
    EXPECT_EQ(output, "success");
}

// Any non-2xx final status is a failure, and the message names the status code.
class DownloaderStatusCodeTest : public DownloaderTest, public ::testing::WithParamInterface<std::string>
{
};

TEST_P(DownloaderStatusCodeTest, ErrorStatusFailsWithStatusCode)
{
    const std::string &status = GetParam();
    const std::string code = status.substr(0, 3);
    Server().AddRoute("/status", MakeResponse(status, "error body"));

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/status"), output));
    EXPECT_EQ(output, "HTTP request failed with status code " + code);
}

INSTANTIATE_TEST_SUITE_P(ErrorStatus, DownloaderStatusCodeTest,
                         ::testing::Values(std::string("300 Multiple Choices"), std::string("400 Bad Request"),
                                           std::string("401 Unauthorized"), std::string("403 Forbidden"),
                                           std::string("404 Not Found"), std::string("500 Internal Server Error"),
                                           std::string("503 Service Unavailable")));

TEST_F(DownloaderTest, RedirectIsFollowed)
{
    Server().AddRoute("/old", MakeResponse("301 Moved Permanently", "", "Location: /new\r\n"));
    Server().AddRoute("/new", MakeResponse("200 OK", "redirected"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/old"), output)) << output;
    EXPECT_EQ(output, "redirected");
}

// The Location header of a redirect may hold an absolute URL and not only a path relative to the
// request URL.
TEST_F(DownloaderTest, RedirectToAbsoluteUrlIsFollowed)
{
    Server().AddRoute("/absolute", MakeResponse("302 Found", "", "Location: " + Server().Url("/target") + "\r\n"));
    Server().AddRoute("/target", MakeResponse("200 OK", "absolute location"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/absolute"), output)) << output;
    EXPECT_EQ(output, "absolute location");
}

// A redirect to an HTTPS URL is attempted instead of being rejected as an invalid URL. Nothing
// listens on port 1, so the request fails with a transport error of the platform HTTP stack.
TEST_F(DownloaderTest, RedirectToHttpsUrlIsAttempted)
{
    Server().AddRoute("/to-https", MakeResponse("302 Found", "", "Location: https://127.0.0.1:1/file.cs\r\n"));

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/to-https"), output));
    EXPECT_FALSE(output.empty());
    EXPECT_NE(output, "previous");
    EXPECT_NE(output, "URL must be an absolute HTTP or HTTPS URL");
}

TEST_F(DownloaderTest, RedirectChainIsFollowed)
{
    Server().AddRoute("/a", MakeResponse("302 Found", "", "Location: /b\r\n"));
    Server().AddRoute("/b", MakeResponse("307 Temporary Redirect", "", "Location: /c\r\n"));
    Server().AddRoute("/c", MakeResponse("200 OK", "chain end"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/a"), output)) << output;
    EXPECT_EQ(output, "chain end");
}

// The query of the redirect target must reach the redirected-to server.
TEST_F(DownloaderTest, RedirectPreservesQuery)
{
    Server().AddRoute("/moved", MakeResponse("301 Moved Permanently", "", "Location: /new?keep=1\r\n"));
    Server().AddRoute("/new?keep=1", MakeResponse("200 OK", "query kept"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/moved"), output)) << output;
    EXPECT_EQ(output, "query kept");
}

// The redirect target replaces the request target of the original URL, so the query of the original
// URL is not sent to the redirected-to server.
TEST_F(DownloaderTest, RedirectDropsOriginalQuery)
{
    Server().AddRoute("/moved?stale=1", MakeResponse("302 Found", "", "Location: /new\r\n"));
    Server().AddRoute("/new", MakeResponse("200 OK", "query dropped"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/moved?stale=1"), output)) << output;
    EXPECT_EQ(output, "query dropped");
}

TEST_F(DownloaderTest, ErrorAfterRedirectFailsWithFinalStatus)
{
    Server().AddRoute("/moved", MakeResponse("302 Found", "", "Location: /missing\r\n"));

    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/moved"), output));
    EXPECT_EQ(output, "HTTP request failed with status code 404");
}

// A redirect status without a Location header gives nothing to follow, so the download fails
// instead of returning the body of the redirect response. NSURLSession and libcurl leave the 302 as
// the final response and report its status code, while WinHTTP follows redirects internally and
// fails the receive step because the redirect has no target, so only the failure itself is checked
// here.
TEST_F(DownloaderTest, RedirectWithoutLocationHeaderFails)
{
    Server().AddRoute("/nowhere", MakeResponse("302 Found", "no location"));

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/nowhere"), output));
    EXPECT_FALSE(output.empty());
    EXPECT_NE(output, "previous");
    EXPECT_NE(output, "no location");
}

// A redirect cycle must end with a failure instead of being followed forever. Every implementation
// stops at its own limit and reports the failure in its own words, so only the failure itself is
// checked here.
TEST_F(DownloaderTest, RedirectLoopFails)
{
    Server().AddRoute("/loop", MakeResponse("302 Found", "", "Location: /loop\r\n"));

    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/loop"), output));
    EXPECT_FALSE(output.empty());
}

TEST_F(DownloaderTest, BodyOfRedirectResponseIsNotReturned)
{
    Server().AddRoute("/redir", MakeResponse("302 Found", "must not appear", "Location: /final\r\n"));
    Server().AddRoute("/final", MakeResponse("200 OK", "final body"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/redir"), output)) << output;
    EXPECT_EQ(output, "final body");
}

TEST_F(DownloaderTest, ConnectionToClosedPortFails)
{
    // Nothing listens on port 1 on the loopback interface, so the connection is refused.
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource("http://127.0.0.1:1/file.cs", output));
    EXPECT_FALSE(output.empty());
    EXPECT_NE(output, "URL must be an absolute HTTP or HTTPS URL");
}

// An HTTPS URL is attempted, not rejected as an invalid URL: nothing listens on port 1, so the
// connection is refused instead of the URL being reported as invalid.
TEST_F(DownloaderTest, HttpsUrlToClosedPortFails)
{
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource("https://127.0.0.1:1/file.cs", output));
    EXPECT_FALSE(output.empty());
    EXPECT_NE(output, "URL must be an absolute HTTP or HTTPS URL");
}

// The uppercase spelling of the https scheme is accepted as well, so the connection to the closed
// port is refused instead of the URL being reported as invalid. The test server serves plain HTTP
// only, so, unlike in UppercaseSchemeIsAccepted, the request itself cannot complete.
TEST_F(DownloaderTest, UppercaseHttpsSchemeIsAccepted)
{
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource("HTTPS://127.0.0.1:1/file.cs", output));
    EXPECT_FALSE(output.empty());
    EXPECT_NE(output, "URL must be an absolute HTTP or HTTPS URL");
}

// An IPv6 literal host is a valid URL form, so the URL is attempted instead of being rejected: the
// connection is refused, because nothing listens on port 1 of the IPv6 loopback interface.
TEST_F(DownloaderTest, Ipv6LiteralUrlIsAttempted)
{
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource("http://[::1]:1/file.cs", output));
    EXPECT_FALSE(output.empty());
    EXPECT_NE(output, "URL must be an absolute HTTP or HTTPS URL");
}

// The server closes the connection without sending a response, so no status code is available. The
// download must be reported as a failure instead of returning an empty body.
TEST_F(DownloaderTest, ConnectionClosedWithoutResponseFails)
{
    // A route with an empty response makes the server close the connection right after the request.
    Server().AddRoute("/no-response", "");

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/no-response"), output));
    EXPECT_FALSE(output.empty());
    EXPECT_NE(output, "previous");
}

TEST_F(DownloaderTest, RequestTimeoutFailsSlowResponse)
{
    Server().AddRoute("/slow", MakeResponse("200 OK", "too late"), slowResponseDelay);
    DownloaderTestUtil::SetHttpRequestTimeoutMs(shortRequestTimeoutMs);

    const auto start = Clock::now();
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/slow"), output));
    const auto elapsed = Clock::now() - start;

    EXPECT_FALSE(output.empty());
    EXPECT_NE(output, "too late");
    // The request must end when the timeout expires, not when the server finally answers.
    EXPECT_LT(elapsed, slowResponseDelay);
}

TEST_F(DownloaderTest, ResponseWithinTimeoutSucceeds)
{
    Server().AddRoute("/fast", MakeResponse("200 OK", "in time"), shortResponseDelay);
    DownloaderTestUtil::SetHttpRequestTimeoutMs(longRequestTimeoutMs);

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/fast"), output)) << output;
    EXPECT_EQ(output, "in time");
}

// The largest accepted value of DNCDBG_HTTP_REQUEST_TIMEOUT must not overflow the conversion that the
// implementations perform to express the timeout in their own units.
TEST_F(DownloaderTest, MaximumRequestTimeoutIsAccepted)
{
    Server().AddRoute("/max-timeout", MakeResponse("200 OK", "in time"));
    DownloaderTestUtil::SetHttpRequestTimeoutMs(std::numeric_limits<uint32_t>::max());

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/max-timeout"), output)) << output;
    EXPECT_EQ(output, "in time");
}

// Zero disables the request timeout, so the delayed response is still received instead of the
// request being aborted.
TEST_F(DownloaderTest, ZeroRequestTimeoutIsAccepted)
{
    Server().AddRoute("/zero-timeout", MakeResponse("200 OK", "in time"), shortResponseDelay);
    DownloaderTestUtil::SetHttpRequestTimeoutMs(0U);

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/zero-timeout"), output)) << output;
    EXPECT_EQ(output, "in time");
}

// A request that has timed out must not affect the requests that follow it.
TEST_F(DownloaderTest, RequestAfterTimeoutSucceeds)
{
    // The response arrives after the request timeout has expired, so the request is abandoned before
    // the server sends its response.
    Server().AddRoute("/late", MakeResponse("200 OK", "too late"), lateResponseDelay);
    DownloaderTestUtil::SetHttpRequestTimeoutMs(shortRequestTimeoutMs);

    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/late"), output));

    // The next request uses a long timeout, because the single-threaded test server answers it only
    // after the wait for the abandoned request has ended.
    DownloaderTestUtil::SetHttpRequestTimeoutMs(longRequestTimeoutMs);
    Server().AddRoute("/after", MakeResponse("200 OK", "recovered"));
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/after"), output)) << output;
    EXPECT_EQ(output, "recovered");
}

TEST_F(DownloaderTest, OutputIsReplacedOnSuccess)
{
    Server().AddRoute("/replace", MakeResponse("200 OK", "new"));

    std::string output = "old contents that are longer than the new body";
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/replace"), output)) << output;
    EXPECT_EQ(output, "new");
}

TEST_F(DownloaderTest, RepeatedDownloadsAreIndependent)
{
    Server().AddRoute("/one", MakeResponse("200 OK", "first"));
    Server().AddRoute("/two", MakeResponse("200 OK", "second"));

    std::string first;
    std::string second;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/one"), first)) << first;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/two"), second)) << second;
    EXPECT_EQ(first, "first");
    EXPECT_EQ(second, "second");
}

// The header documents that `urlStr` and `output` may refer to the same object. The implementations
// do not clear `output` up front, so the URL stays intact until the request is made. On failure the
// error message replaces the URL as well.
TEST_F(DownloaderTest, OutputMayAliasUrl)
{
    Server().AddRoute("/alias", MakeResponse("200 OK", "alias body"));

    std::string urlAndOutput = Server().Url("/alias");
    ASSERT_TRUE(DNCDbg::DownloadSource(urlAndOutput, urlAndOutput)) << urlAndOutput;
    EXPECT_EQ(urlAndOutput, "alias body");

    urlAndOutput = "ftp://127.0.0.1/file.cs";
    EXPECT_FALSE(DNCDbg::DownloadSource(urlAndOutput, urlAndOutput));
    EXPECT_EQ(urlAndOutput, "URL must be an absolute HTTP or HTTPS URL");

    // The same object is both an empty URL and the output, so the error message replaces the empty URL.
    urlAndOutput.clear();
    EXPECT_FALSE(DNCDbg::DownloadSource(urlAndOutput, urlAndOutput));
    EXPECT_EQ(urlAndOutput, "URL must not be empty");
}

// The downloaders run in parallel and must not share any state, so every thread receives the body
// of its own URL.
TEST_F(DownloaderTest, ConcurrentDownloadsReturnTheirOwnBodies)
{
    std::vector<std::string> urls;
    std::vector<std::string> bodies;
    urls.reserve(threadCount);
    bodies.reserve(threadCount);
    for (size_t i = 0; i < threadCount; ++i)
    {
        const std::string target = "/thread" + std::to_string(i);
        Server().AddRoute(target, MakeResponse("200 OK", "body-" + std::to_string(i)));
        urls.push_back(Server().Url(target));
        bodies.push_back("body-" + std::to_string(i));
    }

    std::atomic<size_t> failures{0};
    std::vector<std::thread> workers;
    workers.reserve(threadCount);
    for (size_t i = 0; i < threadCount; ++i)
    {
        workers.emplace_back([i, &urls, &bodies, &failures]
        {
            const std::string &url = urls.at(i);
            const std::string &expectedBody = bodies.at(i);
            for (size_t j = 0; j < requestsPerThread; ++j)
            {
                std::string output;
                if (!DNCDbg::DownloadSource(url, output) || output != expectedBody)
                {
                    ++failures;
                }
            }
        });
    }
    for (std::thread &worker : workers)
    {
        worker.join();
    }
    EXPECT_EQ(failures.load(), 0U);
}

// Without Content-Length the body ends when the server closes the connection.
TEST_F(DownloaderTest, BodyWithoutContentLengthIsReadToEndOfConnection)
{
    Server().AddRoute("/until-close", "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\nread until close");

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/until-close"), output)) << output;
    EXPECT_EQ(output, "read until close");
}

// Without Content-Length an empty body is complete when the server closes the connection, so the
// download succeeds with an empty result instead of being reported as a failure.
TEST_F(DownloaderTest, EmptyBodyWithoutContentLengthIsSuccess)
{
    Server().AddRoute("/empty-until-close", "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n");

    std::string output = "previous";
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/empty-until-close"), output)) << output;
    EXPECT_TRUE(output.empty());
}

// With Content-Length the body ends at the declared size, so data the server sends afterwards is not
// part of the response.
TEST_F(DownloaderTest, BodyEndsAtContentLength)
{
    Server().AddRoute("/excess", "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: close\r\n\r\nhellotrailing");

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/excess"), output)) << output;
    EXPECT_EQ(output, "hello");
}

// A Content-Length of 0 ends the body immediately, so the data the server sends after it is not part
// of the response either.
TEST_F(DownloaderTest, BodyEndsAtZeroContentLength)
{
    Server().AddRoute("/zero-length", "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\ntrailing");

    std::string output = "previous";
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/zero-length"), output)) << output;
    EXPECT_TRUE(output.empty());
}

// The body ends at the declared size, so the download completes while the server is still holding
// the connection open. The request would fail if the client waited for the connection to close,
// because the connection stays open longer than the request timeout.
TEST_F(DownloaderTest, BodyEndsAtContentLengthBeforeConnectionCloses)
{
    Server().AddRoute("/open-connection", "HTTP/1.1 200 OK\r\nContent-Length: 9\r\n\r\nheld open",
                      std::chrono::milliseconds{0}, heldConnectionDelay);
    DownloaderTestUtil::SetHttpRequestTimeoutMs(heldConnectionRequestTimeoutMs);

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/open-connection"), output)) << output;
    EXPECT_EQ(output, "held open");
}

// A body that stops before its declared size leaves the download incomplete, and the route keeps the
// connection open, so the connection close cannot end the request either. The request timeout must
// abort such a stalled download instead of the client waiting for the rest of the body forever.
TEST_F(DownloaderTest, RequestTimeoutAbortsStalledBody)
{
    Server().AddRoute("/stalled", "HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\npartial", std::chrono::milliseconds{0},
                      heldConnectionDelay);
    DownloaderTestUtil::SetHttpRequestTimeoutMs(heldConnectionRequestTimeoutMs);

    const auto start = Clock::now();
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/stalled"), output));
    const auto elapsed = Clock::now() - start;

    EXPECT_FALSE(output.empty());
    EXPECT_NE(output, "partial");
    // The request must end when the timeout expires, not when the server releases the connection.
    EXPECT_LT(elapsed, heldConnectionDelay);
}

// The Content-Length header is controlled by the remote server and is only used as an allocation
// hint, so an oversized value must not be preallocated and must not affect the body either. The
// body of the route is shorter than the declared size, which NSURLSession and libcurl report as a
// failure, while WinHTTP ends the body at the connection close and returns the data the server
// actually sent (see TruncatedBodyIsReportedAsFailure and
// OversizedContentLengthTruncatedBodyIsReturnedAsReceived in the platform test files), so both
// outcomes are accepted here.
TEST_F(DownloaderTest, OversizedContentLengthIsCapped)
{
    Server().AddRoute("/oversized", "HTTP/1.1 200 OK\r\nContent-Length: 4294967295\r\nConnection: close\r\n\r\nshort");

    std::string output = "previous";
    const bool succeeded = DNCDbg::DownloadSource(Server().Url("/oversized"), output);
    EXPECT_FALSE(output.empty());
    EXPECT_NE(output, "previous");
    // A failure reports the incomplete body, and a success returns exactly the received data.
    EXPECT_TRUE(!succeeded || output == "short") << output;
}

} // unnamed namespace
