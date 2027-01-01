// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Logger output that depends on Windows: process and thread identifiers come from GetCurrentProcessId()
// and GetCurrentThreadId(), and the log file is opened in text mode, so each line break is written as CRLF.
#ifdef _WIN32

#include "unit-tests/utils/logger_test_util.h"
#include <cstddef>
#include <thread>
#include <windows.h>

namespace
{

using LoggerTestUtil::LoggerFileTest;
using LoggerTestUtil::LogRecord;
using LoggerTestUtil::ParseLogLine;
using LoggerTestUtil::ReadRawBytes;

// Returns the thread identifier of the calling thread, in the same form as the logger writes it.
uint64_t CurrentThreadId()
{
    return static_cast<uint64_t>(GetCurrentThreadId());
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
    EXPECT_EQ(record->pid, static_cast<uint64_t>(GetCurrentProcessId()));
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
    const uint64_t mainTid = CurrentThreadId();

    // The worker records its own identifier while it is alive, so the value can be compared with the log line.
    uint64_t workerTid = 0;
    std::thread([&workerTid]()
    {
        workerTid = CurrentThreadId();
        LOGI(log << "from worker");
    }).join();

    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 1U);
    const std::optional<LogRecord> record = ParseLogLine(lines.front());
    ASSERT_TRUE(record.has_value()) << lines.front();
    EXPECT_EQ(record->tid, workerTid);
    EXPECT_NE(record->tid, mainTid);
    EXPECT_EQ(record->pid, static_cast<uint64_t>(GetCurrentProcessId()));
}

// The stream is opened in text mode (no std::ios::binary), so the line break is written as CRLF.
TEST_F(LoggerWin32Test, LinesEndWithCarriageReturnLineFeed)
{
    OpenLog();
    LOGI(log << "first");
    LOGE(log << "second");

    const std::string bytes = ReadRawBytes(LogPath());
    ASSERT_FALSE(bytes.empty());
    EXPECT_EQ(bytes.substr(bytes.size() - 2), "\r\n");

    // Every line feed is preceded by a carriage return, so there is no bare LF.
    size_t lfCount = 0;
    size_t crlfCount = 0;
    for (size_t i = 0; i < bytes.size(); ++i)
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
