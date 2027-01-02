// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DownloadSource() uses WinHTTP on Windows (utils/downloader_win32.cpp). The cases here cover
// behavior that only the Windows implementation has. Shared behavior is in downloader_test.cpp.
#ifdef _WIN32

#include "unit-tests/utils/downloader_test_util.h"
#include "utils/downloader.h"
#include <string>

namespace
{

using DownloaderTestUtil::DownloaderTest;
using DownloaderTestUtil::MakeResponse;

// The Windows implementation validates the URL with MultiByteToWideChar(MB_ERR_INVALID_CHARS), so a
// malformed UTF-8 URL is reported as such instead of being sent with replacement characters.
TEST_F(DownloaderTest, MalformedUtf8UrlIsReportedAsInvalidUtf8)
{
    // 0xC3 starts a two-byte sequence, but 0x28 is not a continuation byte.
    const std::string url = Server().Url("/") + "\xc3\x28";
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(url, output));
    EXPECT_EQ(output, "URL is not valid UTF-8");
}

TEST_F(DownloaderTest, ValidUtf8UrlIsNotRejectedAsInvalid)
{
    // A valid non-ASCII byte sequence in the query must not be mistaken for malformed UTF-8.
    // The server does not know this target, so the response is 404, which proves the request was made.
    const std::string url = Server().Url("/?q=") + "\xd1\x84";
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource(url, output));
    EXPECT_EQ(output, "HTTP request failed with status code 404");
}

// WinHTTP reports a refused connection from the connect, send or receive step, before any HTTP status
// is known.
TEST_F(DownloaderTest, ConnectionFailureIsReportedByWinHttp)
{
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource("http://127.0.0.1:1/file.cs", output));
    const bool reportedByWinHttp = output.rfind("WinHttpConnect failed", 0) == 0 ||
                                   output.rfind("WinHttpSendRequest failed", 0) == 0 ||
                                   output.rfind("WinHttpReceiveResponse failed", 0) == 0;
    EXPECT_TRUE(reportedByWinHttp) << output;
}

// A URL whose IPv6 host literal is never closed passes the scheme and authority check, so it fails
// in the WinHTTP URL parser instead of being reported as an invalid URL.
TEST_F(DownloaderTest, UnparsableUrlFailsInWinHttp)
{
    std::string output;
    EXPECT_FALSE(DNCDbg::DownloadSource("http://[127.0.0.1/file.cs", output));
    // The failing step is not compared, because WinHTTP could reject the URL at the connect step
    // instead of the parse step.
    EXPECT_EQ(output.rfind("WinHttp", 0), 0U) << output;
}

// WinHTTP ends the body at the connection close when the server closes the connection before the
// declared Content-Length has arrived, so the data the server actually sent is returned instead of a
// failure. NSURLSession and libcurl report the same incomplete body as a failure (see
// TruncatedBodyIsReportedAsFailure in the macOS and Linux test files).
TEST_F(DownloaderTest, OversizedContentLengthTruncatedBodyIsReturnedAsReceived)
{
    Server().AddRoute("/oversized", "HTTP/1.1 200 OK\r\nContent-Length: 4294967295\r\nConnection: close\r\n\r\nshort");

    std::string output = "previous";
    ASSERT_TRUE(DNCDbg::DownloadSource(Server().Url("/oversized"), output)) << output;
    EXPECT_EQ(output, "short");
}

// WinHTTP follows redirects on its own, so a redirect status without a Location header leaves it
// nothing to follow: the receive step fails with ERROR_WINHTTP_REDIRECT_FAILED and the status code of
// the response is never reported. The other implementations report the 302 as the final status.
TEST_F(DownloaderTest, RedirectWithoutLocationHeaderFailsInWinHttp)
{
    Server().AddRoute("/nowhere", MakeResponse("302 Found", "no location"));

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/nowhere"), output));
    EXPECT_EQ(output.rfind("WinHttpReceiveResponse failed", 0), 0U) << output;
}

// A redirect to a non-HTTP scheme must not be followed: the download fails instead of returning the
// contents of the local file. WinHTTP reports either an error for the redirect it cannot follow or
// the status of the response it did not follow, so only the failure itself is checked here.
TEST_F(DownloaderTest, RedirectToNonHttpSchemeFails)
{
    Server().AddRoute("/to-file", MakeResponse("302 Found", "", "Location: file:///etc/hosts\r\n"));

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::DownloadSource(Server().Url("/to-file"), output));
    EXPECT_FALSE(output.empty());
    EXPECT_NE(output, "previous");
}

} // unnamed namespace

#endif // _WIN32
