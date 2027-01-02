// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DownloadSource() uses NSURLSession on macOS (utils/downloader_macos.mm). The cases here cover
// behavior that only the macOS implementation has. Shared behavior is in downloader_test.cpp.
#if (defined(__APPLE__) && defined(__MACH__))

#include "unit-tests/utils/downloader_test_util.h"
#include "utils/downloader.h"
#include <string>

namespace
{

using DownloaderTestUtil::DownloaderTest;
using DownloaderTestUtil::MakeResponse;

// The macOS implementation converts the URL with stringWithUTF8String:, which returns nil for malformed UTF-8.
TEST_F(DownloaderTest, MalformedUtf8UrlIsReportedAsInvalidUtf8)
{
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/") + "\xff", output));
    EXPECT_EQ(output, "URL is not valid UTF-8");
}

// A valid non-ASCII UTF-8 sequence must not be taken for malformed UTF-8. The server does not know
// this target, so the response is 404, which proves that the request was made.
TEST_F(DownloaderTest, ValidUtf8UrlIsNotRejectedAsInvalid)
{
    // The two bytes form a valid UTF-8 sequence of a non-ASCII character.
    const std::string url = Server().Url("/?q=") + "\xd1\x84";
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(url, output));
    EXPECT_EQ(output, "HTTP request failed with status code 404");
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

// NSURLSession does not follow a redirect that has no Location header, so the 302 response is the
// final response and its status code is reported as an error.
TEST_F(DownloaderTest, RedirectWithoutLocationHeaderReportsStatus)
{
    Server().AddRoute("/nowhere", MakeResponse("302 Found", "no location"));

    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/nowhere"), output));
    EXPECT_EQ(output, "HTTP request failed with status code 302");
}

// A redirect to a non-HTTP scheme must not be followed: the download fails with a transport error
// instead of returning the contents of the local file.
TEST_F(DownloaderTest, RedirectToNonHttpSchemeFails)
{
    Server().AddRoute("/to-file", MakeResponse("302 Found", "", "Location: file:///etc/hosts\r\n"));

    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/to-file"), output));
    EXPECT_EQ(output.rfind("Request error: ", 0), 0U) << output;
}

// A response that combines chunked framing with a Content-Length is a protocol violation, so
// CFNetwork reports it as a transport error. The download must fail instead of returning a body
// truncated to the declared size.
TEST_F(DownloaderTest, ConflictingBodyFramingIsReportedAsFailure)
{
    Server().AddRoute("/chunked-length",
                      "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Length: 5\r\nConnection: close\r\n\r\n"
                      "5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n");

    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/chunked-length"), output));
    EXPECT_EQ(output.rfind("Request error: ", 0), 0U) << output;
}

} // unnamed namespace

#endif // (defined(__APPLE__) && defined(__MACH__))
