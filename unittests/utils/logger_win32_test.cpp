// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Logger output that depends on Windows: process and thread identifiers come from GetCurrentProcessId()
// and GetCurrentThreadId(), and the log file is opened in text mode, so each line break is written as CRLF.
#ifdef _WIN32

#include "utils/logger.h"
#include "logger_test_util.h"
#include <gtest/gtest.h>
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace
{

using logger_test::LogRecord;
using logger_test::LoggerFileTest;
using logger_test::ParseLogLine;

// Returns the thread identifier of the calling thread, in the same form as the logger writes it.
std::uint64_t CurrentThreadId()
{
    return static_cast<std::uint64_t>(GetCurrentThreadId());
}

// Returns the raw bytes of the file, without any text-mode conversion.
std::string ReadRawBytes(const std::filesystem::path &path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

class LoggerWin32Test : public LoggerFileTest
{
};

TEST_F(LoggerWin32Test, ProcessIdIsCurrentPid)
{
    OpenLog();
    LOGI(log << "pid check");

    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 1U);
    const std::optional<LogRecord> record = ParseLogLine(lines.front());
    ASSERT_TRUE(record.has_value()) << lines.front();
    EXPECT_EQ(record->pid, static_cast<std::uint64_t>(GetCurrentProcessId()));
}

TEST_F(LoggerWin32Test, ThreadIdIsCurrentThreadId)
{
    OpenLog();
    LOGI(log << "tid check");

    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 1U);
    const std::optional<LogRecord> record = ParseLogLine(lines.front());
    ASSERT_TRUE(record.has_value()) << lines.front();
    EXPECT_EQ(record->tid, CurrentThreadId());
}

TEST_F(LoggerWin32Test, OtherThreadWritesItsOwnThreadId)
{
    OpenLog();
    const std::uint64_t mainTid = CurrentThreadId();

    // The worker records its own identifier while it is alive, so the value can be compared with the log line.
    std::uint64_t workerTid = 0;
    std::thread([&workerTid]()
                {
                    workerTid = CurrentThreadId();
                    LOGI(log << "from worker");
                })
        .join();

    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 1U);
    const std::optional<LogRecord> record = ParseLogLine(lines.front());
    ASSERT_TRUE(record.has_value()) << lines.front();
    EXPECT_EQ(record->tid, workerTid);
    EXPECT_NE(record->tid, mainTid);
}

// The stream is opened in text mode (no std::ios::binary), so the line break is written as CR LF.
TEST_F(LoggerWin32Test, LinesEndWithCarriageReturnLineFeed)
{
    OpenLog();
    LOGI(log << "first");
    LOGE(log << "second");

    const std::string bytes = ReadRawBytes(LogPath());
    ASSERT_FALSE(bytes.empty());
    EXPECT_EQ(bytes.substr(bytes.size() - 2), "\r\n");

    // Every line feed is preceded by a carriage return, so there is no bare LF.
    std::size_t lfCount = 0;
    std::size_t crlfCount = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i)
    {
        if (bytes[i] == '\n')
        {
            ++lfCount;
            if (i > 0 && bytes[i - 1] == '\r')
            {
                ++crlfCount;
            }
        }
    }
    EXPECT_EQ(lfCount, 2U);
    EXPECT_EQ(crlfCount, 2U);
}

} // unnamed namespace

#endif // _WIN32
