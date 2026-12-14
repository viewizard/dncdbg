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
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace
{

std::atomic<std::uint32_t> &HttpRequestTimeoutStorage() noexcept
{
    static std::atomic<std::uint32_t> timeoutMs{downloader_test::defaultHttpRequestTimeoutMs};
    return timeoutMs;
}

} // unnamed namespace

namespace dncdbg::Config
{

// Replaces config/config.cpp, which depends on the DAP protocol layer that is not part of the test binary.
// The value is changed by the tests through downloader_test::SetHttpRequestTimeoutMs().
uint32_t GetHttpRequestTimeoutMs() noexcept
{
    return HttpRequestTimeoutStorage().load();
}

} // namespace dncdbg::Config

namespace downloader_test
{

void SetHttpRequestTimeoutMs(std::uint32_t timeoutMs) noexcept
{
    HttpRequestTimeoutStorage().store(timeoutMs);
}

} // namespace downloader_test

namespace
{

using downloader_test::DownloaderTest;
using downloader_test::MakeResponse;

using Clock = std::chrono::steady_clock;

// Binary-safe body: it contains CR/LF, a NUL byte and a non-ASCII byte.
const std::string binaryBody("alpha\r\n\0beta\xff", 13);

TEST_F(DownloaderTest, EmptyUrlIsRejected)
{
    std::string output = "previous";
    EXPECT_FALSE(dncdbg::DownloadSource("", output));
    EXPECT_EQ(output, "URL must not be empty");
}

// URLs that are not absolute HTTP or HTTPS URLs are rejected before any request is made.
class DownloaderRejectedUrlTest : public DownloaderTest, public ::testing::WithParamInterface<std::string>
{
};

TEST_P(DownloaderRejectedUrlTest, UrlIsRejectedWithoutRequest)
{
    std::string output = "previous";
    EXPECT_FALSE(dncdbg::DownloadSource(GetParam(), output));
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
    const std::string url = server->Url("/") + "\xff";
    std::string output;
    EXPECT_FALSE(dncdbg::DownloadSource(url, output));
    EXPECT_FALSE(output.empty());
}

TEST_F(DownloaderTest, UppercaseSchemeIsAccepted)
{
    server->AddRoute("/upper", MakeResponse("200 OK", "upper"));
    std::string url = server->Url("/upper");
    url.replace(0, 4, "HTTP");

    std::string output;
    ASSERT_TRUE(dncdbg::DownloadSource(url, output)) << output;
    EXPECT_EQ(output, "upper");
}

TEST_F(DownloaderTest, GetReturnsBodyUnchanged)
{
    server->AddRoute("/data.bin", MakeResponse("200 OK", binaryBody));

    std::string output = "previous";
    ASSERT_TRUE(dncdbg::DownloadSource(server->Url("/data.bin"), output)) << output;
    EXPECT_EQ(output, binaryBody);
}

TEST_F(DownloaderTest, QueryStringIsSent)
{
    server->AddRoute("/query?name=value&count=2", MakeResponse("200 OK", "query ok"));

    std::string output;
    ASSERT_TRUE(dncdbg::DownloadSource(server->Url("/query?name=value&count=2"), output)) << output;
    EXPECT_EQ(output, "query ok");
}

TEST_F(DownloaderTest, EmptyBodyReplacesPreviousOutput)
{
    server->AddRoute("/empty", MakeResponse("200 OK", ""));

    std::string output = "previous";
    ASSERT_TRUE(dncdbg::DownloadSource(server->Url("/empty"), output)) << output;
    EXPECT_TRUE(output.empty());
}

TEST_F(DownloaderTest, NoContentIsSuccess)
{
    server->AddRoute("/nocontent", MakeResponse("204 No Content", ""));

    std::string output = "previous";
    ASSERT_TRUE(dncdbg::DownloadSource(server->Url("/nocontent"), output)) << output;
    EXPECT_TRUE(output.empty());
}

TEST_F(DownloaderTest, ChunkedTransferEncodingIsDecoded)
{
    server->AddRoute("/chunked", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
                                 "5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n");

    std::string output;
    ASSERT_TRUE(dncdbg::DownloadSource(server->Url("/chunked"), output)) << output;
    EXPECT_EQ(output, "hello world");
}

TEST_F(DownloaderTest, LargeBodyIsReceivedCompletely)
{
    // Larger than the 16 MiB limit on the preallocated size, so the tail of the body must be appended
    // after the buffer has been reserved.
    std::string body(17U * 1024U * 1024U, '\0');
    for (size_t i = 0; i < body.size(); ++i)
    {
        body[i] = static_cast<char>(i % 251U);
    }
    server->AddRoute("/large", MakeResponse("200 OK", body));

    std::string output;
    ASSERT_TRUE(dncdbg::DownloadSource(server->Url("/large"), output)) << output;
    ASSERT_EQ(output.size(), body.size());
    EXPECT_TRUE(output == body);
}

// Any non-2xx final status is a failure, and the message names the status code.
class DownloaderStatusCodeTest : public DownloaderTest, public ::testing::WithParamInterface<std::string>
{
};

TEST_P(DownloaderStatusCodeTest, ErrorStatusFailsWithStatusCode)
{
    const std::string status = GetParam();
    const std::string code = status.substr(0, 3);
    server->AddRoute("/status", MakeResponse(status, "error body"));

    std::string output = "previous";
    EXPECT_FALSE(dncdbg::DownloadSource(server->Url("/status"), output));
    EXPECT_EQ(output, "HTTP request failed with status code " + code);
}

INSTANTIATE_TEST_SUITE_P(ErrorStatus, DownloaderStatusCodeTest,
                         ::testing::Values(std::string("300 Multiple Choices"), std::string("400 Bad Request"),
                                           std::string("401 Unauthorized"), std::string("403 Forbidden"),
                                           std::string("404 Not Found"), std::string("500 Internal Server Error"),
                                           std::string("503 Service Unavailable")));

TEST_F(DownloaderTest, RedirectIsFollowed)
{
    server->AddRoute("/old", MakeResponse("301 Moved Permanently", "", "Location: /new\r\n"));
    server->AddRoute("/new", MakeResponse("200 OK", "redirected"));

    std::string output;
    ASSERT_TRUE(dncdbg::DownloadSource(server->Url("/old"), output)) << output;
    EXPECT_EQ(output, "redirected");
}

TEST_F(DownloaderTest, RedirectChainIsFollowed)
{
    server->AddRoute("/a", MakeResponse("302 Found", "", "Location: /b\r\n"));
    server->AddRoute("/b", MakeResponse("307 Temporary Redirect", "", "Location: /c\r\n"));
    server->AddRoute("/c", MakeResponse("200 OK", "chain end"));

    std::string output;
    ASSERT_TRUE(dncdbg::DownloadSource(server->Url("/a"), output)) << output;
    EXPECT_EQ(output, "chain end");
}

TEST_F(DownloaderTest, ErrorAfterRedirectFailsWithFinalStatus)
{
    server->AddRoute("/moved", MakeResponse("302 Found", "", "Location: /missing\r\n"));

    std::string output;
    EXPECT_FALSE(dncdbg::DownloadSource(server->Url("/moved"), output));
    EXPECT_EQ(output, "HTTP request failed with status code 404");
}

TEST_F(DownloaderTest, BodyOfRedirectResponseIsNotReturned)
{
    server->AddRoute("/redir", MakeResponse("302 Found", "must not appear", "Location: /final\r\n"));
    server->AddRoute("/final", MakeResponse("200 OK", "final body"));

    std::string output;
    ASSERT_TRUE(dncdbg::DownloadSource(server->Url("/redir"), output)) << output;
    EXPECT_EQ(output, "final body");
}

TEST_F(DownloaderTest, ConnectionToClosedPortFails)
{
    // Nothing listens on port 1 on the loopback interface, so the connection is refused.
    std::string output;
    EXPECT_FALSE(dncdbg::DownloadSource("http://127.0.0.1:1/file.cs", output));
    EXPECT_FALSE(output.empty());
}

TEST_F(DownloaderTest, RequestTimeoutFailsSlowResponse)
{
    server->AddRoute("/slow", MakeResponse("200 OK", "too late"), std::chrono::milliseconds{3000});
    downloader_test::SetHttpRequestTimeoutMs(200);

    const auto start = Clock::now();
    std::string output;
    EXPECT_FALSE(dncdbg::DownloadSource(server->Url("/slow"), output));
    const auto elapsed = Clock::now() - start;

    EXPECT_FALSE(output.empty());
    EXPECT_NE(output, "too late");
    // The request must end near the configured timeout, not when the server finally answers.
    EXPECT_LT(elapsed, std::chrono::milliseconds{2500});
}

TEST_F(DownloaderTest, ResponseWithinTimeoutSucceeds)
{
    server->AddRoute("/fast", MakeResponse("200 OK", "in time"), std::chrono::milliseconds{100});
    downloader_test::SetHttpRequestTimeoutMs(10000);

    std::string output;
    ASSERT_TRUE(dncdbg::DownloadSource(server->Url("/fast"), output)) << output;
    EXPECT_EQ(output, "in time");
}

TEST_F(DownloaderTest, OutputIsReplacedOnSuccess)
{
    server->AddRoute("/replace", MakeResponse("200 OK", "new"));

    std::string output = "old contents that are longer than the new body";
    ASSERT_TRUE(dncdbg::DownloadSource(server->Url("/replace"), output)) << output;
    EXPECT_EQ(output, "new");
}

TEST_F(DownloaderTest, RepeatedDownloadsAreIndependent)
{
    server->AddRoute("/one", MakeResponse("200 OK", "first"));
    server->AddRoute("/two", MakeResponse("200 OK", "second"));

    std::string first;
    std::string second;
    ASSERT_TRUE(dncdbg::DownloadSource(server->Url("/one"), first)) << first;
    ASSERT_TRUE(dncdbg::DownloadSource(server->Url("/two"), second)) << second;
    EXPECT_EQ(first, "first");
    EXPECT_EQ(second, "second");
}

TEST_F(DownloaderTest, ConcurrentDownloadsReturnTheirOwnBodies)
{
    static constexpr int threads = 4;
    static constexpr int requestsPerThread = 5;
    std::vector<std::string> bodies;
    for (int i = 0; i < threads; ++i)
    {
        bodies.push_back("body-" + std::to_string(i));
        server->AddRoute("/thread" + std::to_string(i), MakeResponse("200 OK", bodies.back()));
    }

    std::atomic<int> failures{0};
    std::vector<std::thread> workers;
    for (int i = 0; i < threads; ++i)
    {
        workers.emplace_back(
            [this, i, &bodies, &failures]
            {
                const std::string url = server->Url("/thread" + std::to_string(i));
                for (int j = 0; j < requestsPerThread; ++j)
                {
                    std::string output;
                    if (!dncdbg::DownloadSource(url, output) || output != bodies[static_cast<size_t>(i)])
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
    EXPECT_EQ(failures.load(), 0);
}

// Without Content-Length the body ends when the server closes the connection.
TEST_F(DownloaderTest, BodyWithoutContentLengthIsReadToEndOfConnection)
{
    server->AddRoute("/until-close", "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\nread until close");

    std::string output;
    ASSERT_TRUE(dncdbg::DownloadSource(server->Url("/until-close"), output)) << output;
    EXPECT_EQ(output, "read until close");
}

} // unnamed namespace
