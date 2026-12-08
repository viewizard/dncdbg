// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DownloadSource() uses NSURLSession on macOS (utils/downloader_macos.mm). The cases here cover
// behavior that only the macOS implementation has. Shared behavior is in downloader_test.cpp.
#if (defined(__APPLE__) && defined(__MACH__))

#include "utils/downloader.h"
#include "downloader_test_util.h"
#include <gtest/gtest.h>
#include <string>

namespace
{

using downloader_test::DownloaderTest;
using downloader_test::MakeResponse;

// The macOS implementation converts the URL with stringWithUTF8String:, which returns nil for malformed UTF-8.
TEST_F(DownloaderTest, MalformedUtf8UrlIsReportedAsInvalidUtf8)
{
    std::string output;
    EXPECT_FALSE(dncdbg::DownloadSource(server->Url("/") + "\xff", output));
    EXPECT_EQ(output, "URL is not valid UTF-8");
}

// NSURL accepts only URLs that can be parsed, so a URL with an invalid percent escape is rejected
// by the NSURL check and reported with the "absolute HTTP or HTTPS URL" message.
TEST_F(DownloaderTest, UnparsableUrlIsRejectedByNSURL)
{
    std::string output;
    EXPECT_FALSE(dncdbg::DownloadSource("http://[127.0.0.1/file.cs", output));
    EXPECT_EQ(output, "URL must be an absolute HTTP or HTTPS URL");
}

// A failed transport error is reported with the localized NSError description, prefixed by
// "Request error: ".
TEST_F(DownloaderTest, TransportErrorIsReportedWithRequestErrorPrefix)
{
    std::string output;
    EXPECT_FALSE(dncdbg::DownloadSource("http://127.0.0.1:1/file.cs", output));
    EXPECT_EQ(output.rfind("Request error: ", 0), 0U) << output;
}

TEST_F(DownloaderTest, HttpErrorStatusIsReportedWithStatusCode)
{
    server->AddRoute("/forbidden", MakeResponse("403 Forbidden", "no"));

    std::string output;
    EXPECT_FALSE(dncdbg::DownloadSource(server->Url("/forbidden"), output));
    EXPECT_EQ(output, "HTTP request failed with status code 403");
}

} // unnamed namespace

#endif // (defined(__APPLE__) && defined(__MACH__))
