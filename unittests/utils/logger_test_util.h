// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNITTESTS_UTILS_LOGGER_TEST_UTIL_H
#define UNITTESTS_UTILS_LOGGER_TEST_UTIL_H

#include "utils/logger.h"
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <initializer_list>
#include <optional>
#include <random>
#include <regex>
#include <string>
#include <system_error>
#include <vector>

// Helpers shared by the Logger unit tests of all platforms.
namespace logger_test
{

namespace fs = std::filesystem;

// The logger keeps only the low 23 bits of the seconds in the timestamp, so the timestamp repeats after this period.
constexpr std::uint64_t timestampPeriodMs = 0x800000ULL * 1000ULL;

// One line of the log file. See the layout described in Logger::LogPrint().
struct LogRecord
{
    std::uint64_t timestampMs = 0; // Seconds * 1000 + milliseconds.
    char level = '\0';
    std::uint64_t pid = 0;
    std::uint64_t tid = 0;
    std::string file;
    std::uint64_t line = 0;
    std::string func;
    std::string message;
};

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
    record.timestampMs = std::stoull(match[1].str()) * 1000ULL + std::stoull(match[2].str());
    record.level = match[3].str().front();
    record.pid = std::stoull(match[4].str());
    record.tid = std::stoull(match[5].str());
    record.file = match[6].str();
    record.line = std::stoull(match[7].str());
    record.func = match[8].str();
    record.message = match[9].str();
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
        // On Windows the text-mode stream writes CR LF, so the CR is removed as well.
        if (!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }
        lines.push_back(line);
    }
    return lines;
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
inline std::uint64_t SteadyClockMs()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

// Checks that the timestamp of a record was taken between two readings of the steady clock.
// The comparison is done modulo timestampPeriodMs, so it is also correct when the stored seconds wrap around.
inline void ExpectTimestampBetween(std::uint64_t timestampMs, std::uint64_t beforeMs, std::uint64_t afterMs)
{
    const std::uint64_t start = beforeMs % timestampPeriodMs;
    const std::uint64_t windowLength = (afterMs + timestampPeriodMs - start) % timestampPeriodMs;
    const std::uint64_t offset = (timestampMs + timestampPeriodMs - start) % timestampPeriodMs;
    EXPECT_LE(offset, windowLength) << "timestamp " << timestampMs << " ms is not between " << beforeMs << " ms and "
                                    << afterMs << " ms";
}

// Checks which levels are enabled when the minimal level is `minimal`. A log stream must be open.
inline void ExpectMinimumLevel(dncdbg::LogLevel minimal)
{
    for (const auto level :
         {dncdbg::LogLevel::DBG, dncdbg::LogLevel::INF, dncdbg::LogLevel::WRN, dncdbg::LogLevel::ERR})
    {
        EXPECT_EQ(dncdbg::Logger::IsEnabled(level), level >= minimal)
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
        dncdbg::Logger::SetLogLevel("INFO");
    }

    void TearDown() override
    {
        CloseLogStream();
        dncdbg::Logger::SetLogLevel("INFO");
        std::error_code ec;
        fs::remove_all(m_dir, ec);
    }

    // Closes the current log file. The logger has no close function. Opening an empty name fails after the
    // current file is closed, so nothing is written until the next successful OpenLog().
    static void CloseLogStream()
    {
        dncdbg::Logger::OpenLogStream("");
    }

    // Starts logging to the test log file, in append mode.
    void OpenLog() const
    {
        const std::string path = m_logPath.string();
        dncdbg::Logger::OpenLogStream(path.c_str());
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

} // namespace logger_test

#endif // UNITTESTS_UTILS_LOGGER_TEST_UTIL_H
