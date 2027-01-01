// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_UTILS_LOGGER_TEST_UTIL_H
#define UNIT_TESTS_UTILS_LOGGER_TEST_UTIL_H

#include "utils/logger.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <random>
#include <regex>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

// Helpers shared by the Logger unit tests of all platforms.
namespace LoggerTestUtil
{

namespace fs = std::filesystem;

// Number of milliseconds in one second.
inline constexpr uint64_t millisecondsPerSecond = 1000;

// The logger keeps only the low 23 bits of the seconds in the timestamp, so the timestamp repeats after this period.
inline constexpr uint64_t timestampPeriodMs = 0x800000ULL * millisecondsPerSecond;

// One line of the log file. See the layout described in Logger::LogPrint().
struct LogRecord
{
    uint64_t timestampMs = 0; // Seconds * 1000 + milliseconds.
    char level = '\0';
    uint64_t pid = 0;
    uint64_t tid = 0;
    std::string file;
    uint64_t line = 0;
    std::string func;
    std::string message;
};

// Indexes of the capture groups of LogLinePattern(), in the order the fields appear in a log line.
inline constexpr size_t secondsGroup = 1;
inline constexpr size_t millisecondsGroup = 2;
inline constexpr size_t levelGroup = 3;
inline constexpr size_t pidGroup = 4;
inline constexpr size_t tidGroup = 5;
inline constexpr size_t fileGroup = 6;
inline constexpr size_t lineGroup = 7;
inline constexpr size_t funcGroup = 8;
inline constexpr size_t messageGroup = 9;

// <sec>.<msec> <L>(P<pid>, T<tid>): <file>:<line> <func>() > <message>
// Milliseconds always have three digits; process and thread identifiers have at least four digits.
inline const std::regex &LogLinePattern()
{
    static const std::regex pattern(
        R"RE(^(\d+)\.(\d{3}) ([DIWE])\(P(\d{4,}), T(\d{4,})\): ([^:]+):(\d+) (.+?)\(\) > (.*)$)RE");
    return pattern;
}

// Returns the parsed line, or std::nullopt if the line does not have the log format.
inline std::optional<LogRecord> ParseLogLine(const std::string &text)
{
    std::smatch match;
    if (!std::regex_match(text, match, LogLinePattern()))
    {
        return std::nullopt;
    }

    LogRecord record;
    record.timestampMs =
        (std::stoull(match.str(secondsGroup)) * millisecondsPerSecond) + std::stoull(match.str(millisecondsGroup));
    record.level = match.str(levelGroup).front();
    record.pid = std::stoull(match.str(pidGroup));
    record.tid = std::stoull(match.str(tidGroup));
    record.file = match.str(fileGroup);
    record.line = std::stoull(match.str(lineGroup));
    record.func = match.str(funcGroup);
    record.message = match.str(messageGroup);
    return record;
}

// Returns all lines of a text file. The line breaks are removed.
inline std::vector<std::string> ReadLines(const fs::path &path)
{
    std::vector<std::string> lines;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line))
    {
        // On Windows the text-mode stream writes CRLF, so the CR is removed as well.
        if (!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }
        lines.push_back(line);
    }
    return lines;
}

// Returns the raw bytes of the file, without any text-mode conversion.
inline std::string ReadRawBytes(const fs::path &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Creates a uniquely named directory inside the system temporary directory.
inline fs::path CreateTestDirectory()
{
    std::random_device randomDevice;
    const fs::path dir = fs::temp_directory_path() / ("dncdbg_logger_test_" + std::to_string(randomDevice()));
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
    {
        ADD_FAILURE() << "Failed to create directory " << dir.u8string() << ": " << ec.message();
    }
    return dir;
}

// Writes the text to a file, replacing the file content.
inline void WriteTestFile(const fs::path &path, std::string_view content)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
    out.close();
    if (out.fail())
    {
        ADD_FAILURE() << "Failed to write file " << path.u8string();
    }
}

// Current value of the steady clock, the clock used for the log timestamps, in milliseconds.
inline uint64_t SteadyClockMs()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

// Checks that the timestamp of a record was taken between two readings of the steady clock.
// The comparison is done modulo timestampPeriodMs, so it is also correct when the stored seconds wrap around.
inline void ExpectTimestampBetween(uint64_t timestampMs, uint64_t beforeMs, uint64_t afterMs)
{
    const uint64_t start = beforeMs % timestampPeriodMs;
    const uint64_t windowLength = (afterMs + timestampPeriodMs - start) % timestampPeriodMs;
    const uint64_t offset = (timestampMs + timestampPeriodMs - start) % timestampPeriodMs;
    EXPECT_LE(offset, windowLength) << "timestamp " << timestampMs << " ms is not between " << beforeMs << " ms and "
                                    << afterMs << " ms";
}

// Checks which levels are enabled when the minimal level is `minimal`. A log stream must be open.
inline void ExpectMinimumLevel(DNCDbg::LogLevel minimal)
{
    for (const auto level :
         {DNCDbg::LogLevel::DBG, DNCDbg::LogLevel::INF, DNCDbg::LogLevel::WRN, DNCDbg::LogLevel::ERR})
    {
        EXPECT_EQ(DNCDbg::Logger::IsEnabled(level), level >= minimal)
            << "minimal level " << static_cast<int>(minimal) << ", checked level " << static_cast<int>(level);
    }
}

// Base fixture: every test gets its own directory with a log file. The log stream is closed before
// the directory is removed, because Windows does not remove an open file.
class LoggerFileTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        m_dir = CreateTestDirectory();
        m_logPath = m_dir / "dncdbg.log";
        DNCDbg::Logger::SetLogLevel("INFO");
    }

    void TearDown() override
    {
        CloseLogStream();
        DNCDbg::Logger::SetLogLevel("INFO");
        std::error_code ec;
        fs::remove_all(m_dir, ec);
    }

    // Closes the current log file. The logger has no close function. Opening an empty name fails after the
    // current file is closed, so nothing is written until the next successful OpenLog().
    static void CloseLogStream()
    {
        DNCDbg::Logger::OpenLogStream("");
    }

    // Starts logging to the test log file, in append mode.
    void OpenLog() const
    {
        const std::string path = m_logPath.string();
        DNCDbg::Logger::OpenLogStream(path.c_str());
    }

    [[nodiscard]] std::vector<std::string> ReadLog() const
    {
        return ReadLines(m_logPath);
    }

    [[nodiscard]] const fs::path &LogPath() const
    {
        return m_logPath;
    }

  private:

    fs::path m_dir;
    fs::path m_logPath;
};

} // namespace LoggerTestUtil

#endif // UNIT_TESTS_UTILS_LOGGER_TEST_UTIL_H
