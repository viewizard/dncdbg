// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DownloadSource() uses libcurl on Linux (utils/downloader_unix.cpp). The cases here cover behavior
// that only the Linux implementation has. Shared behavior is in downloader_test.cpp.
#if defined(FEATURE_PAL) && !defined(__APPLE__)

#include "unit-tests/utils/downloader_test_util.h"
#include "utils/downloader.h"
#include <chrono>
#include <string>

namespace
{

using DownloaderTestUtil::DownloaderTest;
using DownloaderTestUtil::MakeResponse;

using Clock = std::chrono::steady_clock;

// The libcurl implementation is restricted to HTTP and HTTPS for the request and every redirect.
// A redirect to another protocol (here file://) must fail instead of being followed. libcurl reports
// it as a transfer error ("HTTP request failed: ..."), not as a status code error.
TEST_F(DownloaderTest, RedirectToDisallowedProtocolFails)
{
    Server().AddRoute("/to-file", MakeResponse("302 Found", "", "Location: file:///etc/hosts\r\n"));

    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/to-file"), output));
    EXPECT_EQ(output.rfind("HTTP request failed: ", 0), 0U) << output;
}

// libcurl has nothing to follow when a redirect carries no Location header, so the 302 response is
// the final response and its status code is reported as an error.
TEST_F(DownloaderTest, RedirectWithoutLocationHeaderReportsStatus)
{
    Server().AddRoute("/nowhere", MakeResponse("302 Found", "no location"));

    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/nowhere"), output));
    EXPECT_EQ(output, "HTTP request failed with status code 302");
}

// A redirect loop ends at the redirect limit of the libcurl implementation, which reports the
// exceeded limit as a transfer error, instead of being followed until the request timeout expires.
TEST_F(DownloaderTest, RedirectLoopIsStoppedByRedirectLimit)
{
    Server().AddRoute("/loop", MakeResponse("302 Found", "", "Location: /loop\r\n"));

    const auto start = Clock::now();
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/loop"), output));
    const auto elapsed = Clock::now() - start;

    EXPECT_EQ(output.rfind("HTTP request failed: ", 0), 0U) << output;
    // The request timeout is the default one, which is a whole minute, so a request that stops at
    // the redirect limit returns long before it would expire.
    EXPECT_LT(elapsed, std::chrono::seconds{5});
}

// A transport failure is reported with libcurl's error text.
TEST_F(DownloaderTest, ConnectionFailureIsReportedWithCurlError)
{
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource("http://127.0.0.1:1/file.cs", output));
    EXPECT_EQ(output.rfind("HTTP request failed: ", 0), 0U) << output;
}

// A URL whose IPv6 host literal is never closed passes the scheme and authority check, so it fails
// in libcurl's URL parser instead of being reported as an invalid URL.
TEST_F(DownloaderTest, UnparsableUrlFailsInCurl)
{
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource("http://[127.0.0.1/file.cs", output));
    EXPECT_EQ(output.rfind("HTTP request failed: ", 0), 0U) << output;
}

// A body shorter than its Content-Length must be reported as a failure, not returned as a truncated
// download. libcurl detects the incomplete transfer when the connection closes early.
TEST_F(DownloaderTest, TruncatedBodyIsReportedAsFailure)
{
    Server().AddRoute("/short", "HTTP/1.1 200 OK\r\nContent-Length: 1000000\r\nConnection: close\r\n\r\nshort");

    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/short"), output));
    EXPECT_EQ(output.rfind("HTTP request failed: ", 0), 0U) << output;
}

// When a response combines chunked framing with a Content-Length, libcurl decodes the chunked framing
// and ignores the declared size, as required by HTTP, so the smaller declared size does not truncate
// the decoded body.
TEST_F(DownloaderTest, ChunkedTransferEncodingOverridesContentLength)
{
    Server().AddRoute("/chunked-length",
                      "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Length: 5\r\nConnection: close\r\n\r\n"
                      "5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n");

    std::string output;
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/chunked-length"), output)) << output;
    EXPECT_EQ(output, "hello world");
}

} // unnamed namespace

#endif // defined(FEATURE_PAL) && !defined(__APPLE__)
