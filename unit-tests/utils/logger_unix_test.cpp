// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Logger output that depends on the POSIX implementation: process and thread identifiers come from
// getpid() and the thread identifier API of macOS (pthread_threadid_np) or Linux (gettid).
// The file is built and run on macOS and Linux only.
#if defined(__APPLE__) || defined(__linux__)

#include "unit-tests/utils/logger_test_util.h"
#include <thread>
#include <unistd.h>

#if defined(__APPLE__)
#include <pthread.h>
#endif

namespace
{

using LoggerTestUtil::LoggerFileTest;
using LoggerTestUtil::LogRecord;
using LoggerTestUtil::ParseLogLine;
using LoggerTestUtil::ReadRawBytes;

// Returns the thread identifier of the calling thread, in the same form as the logger writes it:
// the logger truncates the macOS 64-bit thread identifier to 32 bits.
uint64_t CurrentThreadId()
{
#if defined(__APPLE__)
    uint64_t tid = 0;
    pthread_threadid_np(nullptr, &tid);
    return static_cast<uint64_t>(static_cast<unsigned>(tid));
#else
    return static_cast<uint64_t>(::gettid());
#endif
}

class LoggerUnixTest : public LoggerFileTest
{
};

TEST_F(LoggerUnixTest, ProcessIdIsCurrentPid)
{
    OpenLog();
    LOGI(log << "pid check");

    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 1U);
    const std::optional<LogRecord> record = ParseLogLine(lines.front());
    ASSERT_TRUE(record.has_value()) << lines.front();
    EXPECT_EQ(record->pid, static_cast<uint64_t>(::getpid()));
}

TEST_F(LoggerUnixTest, ThreadIdIsCurrentThreadId)
{
    OpenLog();
    LOGI(log << "tid check");

    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 1U);
    const std::optional<LogRecord> record = ParseLogLine(lines.front());
    ASSERT_TRUE(record.has_value()) << lines.front();
    EXPECT_EQ(record->tid, CurrentThreadId());
}

TEST_F(LoggerUnixTest, OtherThreadWritesItsOwnThreadId)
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
    EXPECT_EQ(record->pid, static_cast<uint64_t>(::getpid()));
}

TEST_F(LoggerUnixTest, LinesUseLineFeedOnly)
{
    OpenLog();
    LOGI(log << "first");
    LOGE(log << "second");

    const std::string bytes = ReadRawBytes(LogPath());
    EXPECT_EQ(bytes.find('\r'), std::string::npos);
    ASSERT_FALSE(bytes.empty());
    EXPECT_EQ(bytes.back(), '\n');
}

} // unnamed namespace

#endif // defined(__APPLE__) || defined(__linux__)
