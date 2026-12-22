// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Tests that apply to every platform. DownloadSource() has a separate implementation per OS
// (WinHTTP on Windows, NSURLSession on macOS, libcurl on Linux), and all of them must behave the
// same way for the cases below. OS-specific behavior is tested in downloader_win32_test.cpp,
// downloader_macos_test.cpp and downloader_linux_test.cpp.

#include "config/config.h"
#include "downloader_test_util.h"
#include "utils/downloader.h"
#include <vector>

namespace
{

std::atomic<uint32_t> &HttpRequestTimeoutStorage() noexcept
{
    static std::atomic<uint32_t> timeoutMs{DownloaderTestUtil::defaultHttpRequestTimeoutMs};
    return timeoutMs;
}

} // unnamed namespace

namespace DNCDbg::Config
{

// Replaces config/config.cpp, which depends on the DAP protocol layer that is not part of the test binary.
// The value is changed by the tests through DownloaderTestUtil::SetHttpRequestTimeoutMs().
uint32_t GetHttpRequestTimeoutMs() noexcept
{
    return HttpRequestTimeoutStorage().load();
}

} // namespace DNCDbg::Config

namespace DownloaderTestUtil
{

void SetHttpRequestTimeoutMs(uint32_t timeoutMs) noexcept
{
    HttpRequestTimeoutStorage().store(timeoutMs);
}

} // namespace DownloaderTestUtil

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
// The slow route answers far beyond the short request timeout, so only the timeout can end the request.
constexpr std::chrono::milliseconds slowResponseDelay{3000};
constexpr uint32_t shortRequestTimeoutMs = 200U;
// The fast route answers well within the long request timeout, even on a loaded machine.
constexpr std::chrono::milliseconds shortResponseDelay{100};
constexpr uint32_t longRequestTimeoutMs = 10000U;

// Size of BinaryBody(). The body contains an embedded NUL byte, so its size cannot be taken from strlen().
constexpr size_t binaryBodySize = 13U;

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
                             std::string("http://#fragment")));

TEST_F(DownloaderTest, UrlWithInvalidUtf8IsRejected)
{
    // The byte 0xFF is not valid UTF-8. The implementations reject it either as an invalid URL or
    // by failing the request, so only the failure itself is checked here.
    const std::string url = Server().Url("/") + "\xff";
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(url, output));
    EXPECT_FALSE(output.empty());
}

TEST_F(DownloaderTest, UppercaseSchemeIsAccepted)
{
    Server().AddRoute("/upper", MakeResponse("200 OK", "upper"));
    std::string url = Server().Url("/upper");
    url.replace(0, 4, "HTTP");

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(url, output)) << output;
    EXPECT_EQ(output, "upper");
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

// A URL without a path requests "/", as required by HTTP.
TEST_F(DownloaderTest, UrlWithoutPathRequestsRoot)
{
    Server().AddRoute("/", MakeResponse("200 OK", "root"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url(), output)) << output;
    EXPECT_EQ(output, "root");
}

// A fragment is a client-side part of a URL and is never sent to the server.
TEST_F(DownloaderTest, FragmentIsNotSent)
{
    Server().AddRoute("/frag", MakeResponse("200 OK", "fragment ignored"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/frag") + "#section", output)) << output;
    EXPECT_EQ(output, "fragment ignored");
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

TEST_F(DownloaderTest, LargeBodyIsReceivedCompletely)
{
    // A prime pattern length cycles through almost every byte value, so a misplaced or truncated chunk is detected.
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

TEST_F(DownloaderTest, RedirectChainIsFollowed)
{
    Server().AddRoute("/a", MakeResponse("302 Found", "", "Location: /b\r\n"));
    Server().AddRoute("/b", MakeResponse("307 Temporary Redirect", "", "Location: /c\r\n"));
    Server().AddRoute("/c", MakeResponse("200 OK", "chain end"));

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/a"), output)) << output;
    EXPECT_EQ(output, "chain end");
}

TEST_F(DownloaderTest, ErrorAfterRedirectFailsWithFinalStatus)
{
    Server().AddRoute("/moved", MakeResponse("302 Found", "", "Location: /missing\r\n"));

    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/moved"), output));
    EXPECT_EQ(output, "HTTP request failed with status code 404");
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

// The header documents that `urlStr` and `output` may refer to the same object, because the
// implementations do not clear `output` before the URL has been used. On failure the error message
// replaces the URL as well.
TEST_F(DownloaderTest, OutputMayAliasUrl)
{
    Server().AddRoute("/alias", MakeResponse("200 OK", "alias body"));

    std::string urlAndOutput = Server().Url("/alias");
    ASSERT_TRUE(DNCDbg::DownloadSource(urlAndOutput, urlAndOutput)) << urlAndOutput;
    EXPECT_EQ(urlAndOutput, "alias body");

    urlAndOutput = "ftp://127.0.0.1/file.cs";
    EXPECT_FALSE(DNCDbg::DownloadSource(urlAndOutput, urlAndOutput));
    EXPECT_EQ(urlAndOutput, "URL must be an absolute HTTP or HTTPS URL");
}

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

} // unnamed namespace
