// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DownloadSource() uses libcurl on Linux (utils/downloader_unix.cpp). The cases here cover behavior
// that only the Linux implementation has. Shared behavior is in downloader_test.cpp.
#if defined(FEATURE_PAL) && !defined(__APPLE__)

#include "utils/downloader.h"
#include "downloader_test_util.h"
#include <gtest/gtest.h>
#include <string>

namespace
{

using downloader_test::DownloaderTest;
using downloader_test::MakeResponse;

// The libcurl implementation is restricted to HTTP and HTTPS for the request and every redirect.
// A redirect to another protocol (here file://) must fail instead of being followed.
TEST_F(DownloaderTest, RedirectToDisallowedProtocolFails)
{
    server->AddRoute("/to-file", MakeResponse("302 Found", "", "Location: file:///etc/hosts\r\n"));

    std::string output;
    EXPECT_FALSE(dncdbg::DownloadSource(server->Url("/to-file"), output));
    EXPECT_EQ(output.rfind("HTTP request failed: ", 0), 0U) << output;
}

// A transport failure is reported with libcurl's error text.
TEST_F(DownloaderTest, ConnectionFailureIsReportedWithCurlError)
{
    std::string output;
    EXPECT_FALSE(dncdbg::DownloadSource("http://127.0.0.1:1/file.cs", output));
    EXPECT_EQ(output.rfind("HTTP request failed: ", 0), 0U) << output;
}

// A body shorter than its Content-Length must be reported as a failure, not returned as a truncated
// download. libcurl detects the incomplete transfer when the connection closes early.
TEST_F(DownloaderTest, TruncatedBodyIsReportedAsFailure)
{
    server->AddRoute("/short", "HTTP/1.1 200 OK\r\nContent-Length: 1000000\r\nConnection: close\r\n\r\nshort");

    std::string output;
    EXPECT_FALSE(dncdbg::DownloadSource(server->Url("/short"), output));
    EXPECT_EQ(output.rfind("HTTP request failed: ", 0), 0U) << output;
}

} // unnamed namespace

#endif // defined(FEATURE_PAL) && !defined(__APPLE__)
