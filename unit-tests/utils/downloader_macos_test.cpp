// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DownloadSource() uses NSURLSession on macOS (utils/downloader_macos.mm). The cases here cover
// behavior that only the macOS implementation has. Shared behavior is in downloader_test.cpp.
#if (defined(__APPLE__) && defined(__MACH__))

#include "unit-tests/utils/downloader_test_util.h"
#include "utils/downloader.h"

namespace
{

using DownloaderTestUtil::DownloaderTest;

// The macOS implementation converts the URL with stringWithUTF8String:, which returns nil for malformed UTF-8.
TEST_F(DownloaderTest, MalformedUtf8UrlIsReportedAsInvalidUtf8)
{
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/") + "\xff", output));
    EXPECT_EQ(output, "URL is not valid UTF-8");
}

// NSURL returns nil for a URL it cannot parse, so a URL with an unterminated IPv6 host literal is
// rejected and reported with the "absolute HTTP or HTTPS URL" message.
TEST_F(DownloaderTest, UnparsableUrlIsRejectedByNSURL)
{
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource("http://[127.0.0.1/file.cs", output));
    EXPECT_EQ(output, "URL must be an absolute HTTP or HTTPS URL");
}

// A transport error is reported with the localized NSError description, prefixed with
// "Request error: ".
TEST_F(DownloaderTest, TransportErrorIsReportedWithRequestErrorPrefix)
{
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource("http://127.0.0.1:1/file.cs", output));
    EXPECT_EQ(output.rfind("Request error: ", 0), 0U) << output;
}

// A body shorter than its Content-Length must be reported as a failure, not returned as a truncated
// download. NSURLSession reports the closed connection as a transport error.
TEST_F(DownloaderTest, TruncatedBodyIsReportedAsFailure)
{
    Server().AddRoute("/short", "HTTP/1.1 200 OK\r\nContent-Length: 1000000\r\nConnection: close\r\n\r\nshort");

    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/short"), output));
    EXPECT_EQ(output.rfind("Request error: ", 0), 0U) << output;
}

} // unnamed namespace

#endif // (defined(__APPLE__) && defined(__MACH__))
