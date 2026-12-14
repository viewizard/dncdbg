// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DownloadSource() uses WinHTTP on Windows (utils/downloader_win32.cpp). The cases here cover
// behavior that only the Windows implementation has. Shared behavior is in downloader_test.cpp.
#ifdef _WIN32

#include "downloader_test_util.h"
#include "utils/downloader.h"
#include <gtest/gtest.h>
#include <string>

namespace
{

using downloader_test::DownloaderTest;
using downloader_test::MakeResponse;

// The Windows implementation validates the URL with MultiByteToWideChar(MB_ERR_INVALID_CHARS), so a
// malformed UTF-8 URL is reported as such instead of being sent with replacement characters.
TEST_F(DownloaderTest, MalformedUtf8UrlIsReportedAsInvalidUtf8)
{
    // 0xC3 starts a two-byte sequence, but 0x28 is not a continuation byte.
    const std::string url = server->Url("/") + "\xc3\x28";
    std::string output;
    EXPECT_FALSE(dncdbg::DownloadSource(url, output));
    EXPECT_EQ(output, "URL is not valid UTF-8");
}

TEST_F(DownloaderTest, ValidUtf8UrlIsNotRejectedAsInvalid)
{
    // A valid non-ASCII byte sequence in the query must not be mistaken for malformed UTF-8.
    // The server does not know this target, so the response is 404, which proves the request was made.
    const std::string url = server->Url("/?q=") + "\xd1\x84";
    std::string output;
    EXPECT_FALSE(dncdbg::DownloadSource(url, output));
    EXPECT_EQ(output, "HTTP request failed with status code 404");
}

// WinHTTP reports a refused connection from the connect or send step, before any HTTP status is known.
TEST_F(DownloaderTest, ConnectionFailureIsReportedByWinHttp)
{
    std::string output;
    EXPECT_FALSE(dncdbg::DownloadSource("http://127.0.0.1:1/file.cs", output));
    const bool reportedByWinHttp = output.rfind("WinHttpConnect failed", 0) == 0 ||
                                   output.rfind("WinHttpSendRequest failed", 0) == 0 ||
                                   output.rfind("WinHttpReceiveResponse failed", 0) == 0;
    EXPECT_TRUE(reportedByWinHttp) << output;
}

} // unnamed namespace

#endif // _WIN32
