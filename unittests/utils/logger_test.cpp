// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Behavior of Logger that must be the same on every platform. The platform-specific parts of the output
// (process and thread identifiers, line endings) are tested in logger_unix_test.cpp (macOS, Linux) and
// logger_win32_test.cpp (Windows).

#include "unittests/utils/logger_test_util.h"
#include <charconv>
#include <cstddef>
#include <iomanip>
#include <thread>
#include <utility>

namespace
{

using DNCDbg::Logger;
using DNCDbg::LogLevel;
using LoggerTestUtil::LoggerFileTest;
using LoggerTestUtil::LogRecord;
using LoggerTestUtil::ParseLogLine;
namespace fs = std::filesystem;
namespace util = LoggerTestUtil;

// ---------------------------------------------------------------------------
// PathLen
// ---------------------------------------------------------------------------

// PathLen() is constexpr, so it is also checked at compile time. The result is the length of the directory
// part of the path, including the trailing separator.
static_assert(DNCDbg::PathLen("") == 0);
static_assert(DNCDbg::PathLen("logger_test.cpp") == 0);
static_assert(DNCDbg::PathLen("/logger_test.cpp") == std::string_view("/").size());
static_assert(DNCDbg::PathLen("/a/b/c.cpp") == std::string_view("/a/b/").size());
static_assert(DNCDbg::PathLen("C:\\src\\c.cpp") == std::string_view("C:\\src\\").size());
static_assert(DNCDbg::PathLen("a\\b/c.cpp") == std::string_view("a\\b/").size());
static_assert(DNCDbg::PathLen("dir/") == std::string_view("dir/").size());
static_assert(DNCDbg::PathLen("/") == std::string_view("/").size());

TEST(PathLenTest, ReturnsPositionAfterLastSeparator)
{
    const std::string path = "/home/user/project/src/utils/logger.cpp";
    const size_t len = DNCDbg::PathLen(path);
    EXPECT_EQ(std::string_view(path).substr(len), "logger.cpp");
}

TEST(PathLenTest, MixedSeparatorsUseTheLastOne)
{
    const std::string path = "C:/src\\utils/logger.cpp";
    EXPECT_EQ(std::string_view(path).substr(DNCDbg::PathLen(path)), "logger.cpp");
}

TEST(PathLenTest, EmptyAndSeparatorFreePathsReturnZero)
{
    EXPECT_EQ(DNCDbg::PathLen(""), 0U);
    EXPECT_EQ(DNCDbg::PathLen("logger.cpp"), 0U);
}

// ---------------------------------------------------------------------------
// Enabling and minimal level
// ---------------------------------------------------------------------------

TEST_F(LoggerFileTest, NothingIsEnabledWithoutOpenStream)
{
    EXPECT_FALSE(Logger::IsEnabled(LogLevel::DBG));
    EXPECT_FALSE(Logger::IsEnabled(LogLevel::INF));
    EXPECT_FALSE(Logger::IsEnabled(LogLevel::WRN));
    EXPECT_FALSE(Logger::IsEnabled(LogLevel::ERR));
}

TEST_F(LoggerFileTest, DefaultLevelIsInfoOnceStreamIsOpen)
{
    OpenLog();
    util::ExpectMinimumLevel(LogLevel::INF);
}

TEST_F(LoggerFileTest, LevelsBelowMinimumAreDisabled)
{
    OpenLog();
    Logger::SetLogLevel("DEBUG");
    util::ExpectMinimumLevel(LogLevel::DBG);

    Logger::SetLogLevel("WARNING");
    util::ExpectMinimumLevel(LogLevel::WRN);

    Logger::SetLogLevel("ERROR");
    util::ExpectMinimumLevel(LogLevel::ERR);
}

class SetLogLevelNumberTest : public LoggerFileTest,
                              public ::testing::WithParamInterface<std::pair<const char *, LogLevel>>
{
};

TEST_P(SetLogLevelNumberTest, NumericValueSetsMatchingLevel)
{
    OpenLog();
    const auto [value, expected] = GetParam();
    Logger::SetLogLevel(value);
    util::ExpectMinimumLevel(expected);
}

INSTANTIATE_TEST_SUITE_P(NumericLevels, SetLogLevelNumberTest,
                         ::testing::Values(std::pair{"0", LogLevel::DBG}, std::pair{"1", LogLevel::INF},
                                           std::pair{"2", LogLevel::WRN}, std::pair{"3", LogLevel::ERR}),
                         [](const ::testing::TestParamInfo<std::pair<const char *, LogLevel>> &info)
{
    return std::string("Level") + info.param.first;
});

class SetLogLevelNameTest : public LoggerFileTest,
                            public ::testing::WithParamInterface<std::pair<const char *, LogLevel>>
{
};

TEST_P(SetLogLevelNameTest, NameSetsMatchingLevelIgnoringCase)
{
    OpenLog();
    const auto [value, expected] = GetParam();
    Logger::SetLogLevel(value);
    util::ExpectMinimumLevel(expected);
}

INSTANTIATE_TEST_SUITE_P(LevelNames, SetLogLevelNameTest,
                         ::testing::Values(std::pair{"DEBUG", LogLevel::DBG}, std::pair{"debug", LogLevel::DBG},
                                           std::pair{"Debug", LogLevel::DBG}, std::pair{"INFO", LogLevel::INF},
                                           std::pair{"info", LogLevel::INF}, std::pair{"iNfO", LogLevel::INF},
                                           std::pair{"WARNING", LogLevel::WRN}, std::pair{"warning", LogLevel::WRN},
                                           std::pair{"Warning", LogLevel::WRN}, std::pair{"ERROR", LogLevel::ERR},
                                           std::pair{"error", LogLevel::ERR}, std::pair{"eRrOr", LogLevel::ERR}),
                         [](const ::testing::TestParamInfo<std::pair<const char *, LogLevel>> &info)
{
    return std::string("Name") + info.param.first;
});

TEST_F(LoggerFileTest, NullLevelIsIgnored)
{
    OpenLog();
    Logger::SetLogLevel("WARNING");
    Logger::SetLogLevel(nullptr);
    util::ExpectMinimumLevel(LogLevel::WRN);
}

class UnknownLevelTest : public LoggerFileTest, public ::testing::WithParamInterface<const char *>
{
};

TEST_P(UnknownLevelTest, FallsBackToInfoAndWritesWarning)
{
    OpenLog();
    Logger::SetLogLevel("ERROR");
    Logger::SetLogLevel(GetParam());

    util::ExpectMinimumLevel(LogLevel::INF);

    // The warning is written after the level is switched to INFO, so it is visible in the log.
    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 1U);
    const auto record = ParseLogLine(lines.front());
    ASSERT_TRUE(record.has_value()) << lines.front();
    EXPECT_EQ(record->level, 'W');
    EXPECT_EQ(record->message, std::string("Unknown log level '") + GetParam() + "', using default INFO level");
}

INSTANTIATE_TEST_SUITE_P(UnknownLevels, UnknownLevelTest,
                         ::testing::Values("4", "-1", "00", "1 ", " 1", "", "verbose", "DEBUGG", "WARN", "INFORMATION"),
                         [](const ::testing::TestParamInfo<const char *> &info)
{
    // Parameter names must be identifiers, so the value is replaced by its index.
    return "Value" + std::to_string(info.index);
});

TEST_F(LoggerFileTest, UnknownLevelWithoutStreamIsNotWritten)
{
    // No stream is open, so the warning has nowhere to go and nothing is written.
    Logger::SetLogLevel("bogus");
    EXPECT_FALSE(Logger::IsEnabled(LogLevel::ERR));
    EXPECT_TRUE(fs::is_empty(LogPath().parent_path()));

    // The fallback level is still stored, so it applies once a stream is opened.
    OpenLog();
    util::ExpectMinimumLevel(LogLevel::INF);
    EXPECT_TRUE(ReadLog().empty());
}

TEST_F(LoggerFileTest, LevelIsKeptWhenStreamIsReopened)
{
    OpenLog();
    Logger::SetLogLevel("ERROR");
    CloseLogStream();
    OpenLog();
    util::ExpectMinimumLevel(LogLevel::ERR);
}

// ---------------------------------------------------------------------------
// OpenLogStream
// ---------------------------------------------------------------------------

TEST_F(LoggerFileTest, NullFileNameKeepsCurrentStream)
{
    OpenLog();
    Logger::OpenLogStream(nullptr);
    EXPECT_TRUE(Logger::IsEnabled(LogLevel::INF));

    LOGI(log << "still open");
    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_NE(lines.front().find("still open"), std::string::npos);
}

TEST_F(LoggerFileTest, NullFileNameWithoutStreamLeavesLoggingDisabled)
{
    Logger::OpenLogStream(nullptr);
    EXPECT_FALSE(Logger::IsEnabled(LogLevel::ERR));
}

TEST_F(LoggerFileTest, OpenCreatesFileAndEnablesLogging)
{
    EXPECT_FALSE(fs::exists(LogPath()));
    OpenLog();
    EXPECT_TRUE(fs::exists(LogPath()));
    EXPECT_TRUE(Logger::IsEnabled(LogLevel::INF));
}

TEST_F(LoggerFileTest, OpenInMissingDirectoryDisablesLogging)
{
    const std::string path = (LogPath().parent_path() / "missing" / "dncdbg.log").string();
    Logger::OpenLogStream(path.c_str());
    EXPECT_FALSE(Logger::IsEnabled(LogLevel::ERR));
    EXPECT_FALSE(fs::exists(path));
}

TEST_F(LoggerFileTest, EmptyFileNameDisablesLogging)
{
    OpenLog();
    CloseLogStream();
    EXPECT_FALSE(Logger::IsEnabled(LogLevel::ERR));
}

TEST_F(LoggerFileTest, ExistingFileIsAppended)
{
    util::WriteTestFile(LogPath(), "previous line\n");
    OpenLog();
    LOGI(log << "new message");

    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 2U);
    EXPECT_EQ(lines.front(), "previous line");
    EXPECT_NE(lines.back().find("new message"), std::string::npos);
}

TEST_F(LoggerFileTest, ReopeningSameFileAppendsWithoutLosingContent)
{
    OpenLog();
    LOGI(log << "first");
    CloseLogStream();
    OpenLog();
    LOGI(log << "second");

    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 2U);
    EXPECT_NE(lines.at(0).find("first"), std::string::npos);
    EXPECT_NE(lines.at(1).find("second"), std::string::npos);
}

TEST_F(LoggerFileTest, OpenWhileAlreadyOpenSwitchesToNewFile)
{
    OpenLog();
    LOGI(log << "to first");

    const fs::path secondPath = LogPath().parent_path() / "second.log";
    const std::string secondName = secondPath.string();
    Logger::OpenLogStream(secondName.c_str());
    LOGI(log << "to second");

    const std::vector<std::string> firstLines = ReadLog();
    const std::vector<std::string> secondLines = util::ReadLines(secondPath);
    ASSERT_EQ(firstLines.size(), 1U);
    ASSERT_EQ(secondLines.size(), 1U);
    EXPECT_NE(firstLines.front().find("to first"), std::string::npos);
    EXPECT_NE(secondLines.front().find("to second"), std::string::npos);
}

TEST_F(LoggerFileTest, FailedOpenAfterSuccessfulOpenStopsLogging)
{
    OpenLog();
    const std::string missing = (LogPath().parent_path() / "missing" / "x.log").string();
    Logger::OpenLogStream(missing.c_str());

    EXPECT_FALSE(Logger::IsEnabled(LogLevel::ERR));
    LOGE(log << "must not be written");
    EXPECT_TRUE(ReadLog().empty());
}

// ---------------------------------------------------------------------------
// Line format
// ---------------------------------------------------------------------------

// Logs one message from a function with a known name, and stores the line of the macro call in `line`.
void LogNamedFunction(const std::string &text, int &line)
{
    line = __LINE__ + 1;
    LOGI(log << text);
}

class LoggerFormatTest : public LoggerFileTest
{
  protected:

    void SetUp() override
    {
        LoggerFileTest::SetUp();
        OpenLog();
    }

    // Returns the only line of the log file, parsed. The test fails if there is not exactly one line.
    LogRecord ParseSingleLine()
    {
        const std::vector<std::string> lines = ReadLog();
        EXPECT_EQ(lines.size(), 1U);
        if (lines.size() != 1U)
        {
            return {};
        }
        const std::optional<LogRecord> record = ParseLogLine(lines.front());
        EXPECT_TRUE(record.has_value()) << "line does not match the log format: " << lines.front();
        return record.value_or(LogRecord{});
    }
};

TEST_F(LoggerFormatTest, LineHasHeaderFileLineFunctionAndMessage)
{
    int line = 0;
    LogNamedFunction("hello", line);

    const LogRecord record = ParseSingleLine();
    EXPECT_EQ(record.level, 'I');
    EXPECT_EQ(record.file, "logger_test.cpp");
    EXPECT_EQ(record.line, static_cast<uint64_t>(line));
    EXPECT_EQ(record.func, "LogNamedFunction");
    EXPECT_EQ(record.message, "hello");
}

TEST_F(LoggerFormatTest, EachLevelMacroWritesItsSymbol)
{
    Logger::SetLogLevel("DEBUG");
    LOGI(log << "info");
    LOGW(log << "warning");
    LOGE(log << "error");
#ifdef DEBUG
    LOGD(log << "debug");
#endif

    // Debug messages are compiled in only for DEBUG builds, so the expected sequence depends on the build.
#ifdef DEBUG
    const std::string expected = "IWED";
#else
    const std::string expected = "IWE";
#endif
    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), expected.size());
    std::string symbols;
    for (const std::string &line : lines)
    {
        const std::optional<LogRecord> record = ParseLogLine(line);
        ASSERT_TRUE(record.has_value()) << line;
        symbols.push_back(record->level);
    }
    EXPECT_EQ(symbols, expected);
}

TEST_F(LoggerFormatTest, StreamOutputIsFormattedInMessage)
{
    constexpr double doubleValue = 2.5;
    LOGI(log << "int " << 42 << " double " << doubleValue << " string " << std::string("s") << " char " << 'c');
    EXPECT_EQ(ParseSingleLine().message, "int 42 double 2.5 string s char c");
}

TEST_F(LoggerFormatTest, EmptyMessageKeepsTrailingSeparator)
{
    LOGI(log << "");
    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 1U);
    // The separator after the function name is written even when the message is empty.
    const std::string &line = lines.front();
    EXPECT_EQ(line.substr(line.size() - 5), "() > ") << line;
    EXPECT_EQ(ParseSingleLine().message, "");
}

TEST_F(LoggerFormatTest, MessageContainingFormatSeparatorsIsKeptUnchanged)
{
    LOGI(log << "a:b c() > d:1 e");
    const LogRecord record = ParseSingleLine();
    EXPECT_EQ(record.file, "logger_test.cpp");
    EXPECT_EQ(record.message, "a:b c() > d:1 e");
}

TEST_F(LoggerFormatTest, LongMessageIsWrittenCompletely)
{
    // The line is checked as raw text: std::regex recurses per character and is not suitable for a line this long.
    const std::string text(100000, 'x');
    LOGI(log << text);

    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 1U);
    const std::string &line = lines.front();
    ASSERT_GE(line.size(), text.size());
    EXPECT_EQ(line.substr(line.size() - text.size()), text);
}

TEST_F(LoggerFormatTest, TimestampIsWithinCallWindow)
{
    const uint64_t before = util::SteadyClockMs();
    LOGI(log << "timed");
    const uint64_t after = util::SteadyClockMs();

    util::ExpectTimestampBetween(ParseSingleLine().timestampMs, before, after);
}

TEST_F(LoggerFormatTest, ProcessAndThreadIdsAreStableWithinThread)
{
    LOGI(log << "first");
    LOGI(log << "second");

    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 2U);
    const auto first = ParseLogLine(lines.at(0));
    const auto second = ParseLogLine(lines.at(1));
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->pid, 0U);
    EXPECT_NE(first->tid, 0U);
    EXPECT_EQ(first->pid, second->pid);
    EXPECT_EQ(first->tid, second->tid);
}

TEST_F(LoggerFormatTest, CallbackStreamFlagsDoNotChangeFollowingLines)
{
    // The header is written with its own formatting, so only the message is affected by stream flags.
    // The shared log stream must not keep flags set by one message for the next one.
    LOGI(log << std::hex << 255);
    LOGI(log << 255);

    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 2U);
    EXPECT_EQ(ParseLogLine(lines.at(0)).value_or(LogRecord{}).message, "ff");
    EXPECT_EQ(ParseLogLine(lines.at(1)).value_or(LogRecord{}).message, "255");
}

TEST_F(LoggerFormatTest, CallbackFillDoesNotChangeFollowingLines)
{
    // The width is reset after every formatted value, but the fill character stays set on the stream.
    LOGI(log << std::setw(6) << std::setfill('*') << 1);
    LOGI(log << std::setw(4) << 2);

    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 2U);
    EXPECT_EQ(ParseLogLine(lines.at(0)).value_or(LogRecord{}).message, "*****1");
    EXPECT_EQ(ParseLogLine(lines.at(1)).value_or(LogRecord{}).message, "   2");
}

TEST_F(LoggerFormatTest, CallbackPrecisionDoesNotChangeFollowingLines)
{
    constexpr double piValue = 3.14159;
    constexpr double doubleValue = 2.5;
    LOGI(log << std::setprecision(2) << std::fixed << piValue);
    LOGI(log << doubleValue);

    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 2U);
    EXPECT_EQ(ParseLogLine(lines.at(0)).value_or(LogRecord{}).message, "3.14");
    EXPECT_EQ(ParseLogLine(lines.at(1)).value_or(LogRecord{}).message, "2.5");
}

TEST_F(LoggerFormatTest, UnknownLevelWritesInfoSymbol)
{
    // LogPrint() writes the INFO symbol for a value that matches no LogLevel enumerator. The enum has a fixed
    // underlying type, so every uint8_t value is a valid value of the enum.
    constexpr uint8_t unknownLevel = 42;
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    Logger::LogPrint(static_cast<LogLevel>(unknownLevel), "f.cpp", 1, "func", [](std::ostream &log)
    {
        log << "unknown level";
    });

    const LogRecord record = ParseSingleLine();
    EXPECT_EQ(record.level, 'I');
    EXPECT_EQ(record.message, "unknown level");
}

// ---------------------------------------------------------------------------
// Macros and callbacks
// ---------------------------------------------------------------------------

// MSVC reports the name of a lambda as "operator ()", so the function name may contain spaces and parentheses.
// The name is followed by the "()" of the logger separator, which gives "operator ()()" in the log line.
TEST(ParseLogLineTest, FunctionNameMayContainSpacesAndParentheses)
{
    const std::optional<LogRecord> record =
        ParseLogLine("11332.732 I(P8628, T7868): logger_test.cpp:592 operator ()() > message");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(record->file, "logger_test.cpp");
    EXPECT_EQ(record->line, 592U);
    EXPECT_EQ(record->func, "operator ()");
    EXPECT_EQ(record->message, "message");
}

TEST(ParseLogLineTest, MessageMayContainFunctionSeparator)
{
    const std::optional<LogRecord> record = ParseLogLine("1.001 W(P0001, T0002): a.cpp:1 f() > x() > y");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(record->func, "f");
    EXPECT_EQ(record->message, "x() > y");
}

TEST(ParseLogLineTest, RejectsLinesWithoutFormat)
{
    EXPECT_FALSE(ParseLogLine("").has_value());
    EXPECT_FALSE(ParseLogLine("not a log line").has_value());
    EXPECT_FALSE(ParseLogLine("1.001 X(P0001, T0002): a.cpp:1 f() > x").has_value());
    EXPECT_FALSE(ParseLogLine("1.001 I(P0001, T0002): a.cpp:1 f() x").has_value());
    // Milliseconds always have three digits, and process and thread identifiers at least four.
    EXPECT_FALSE(ParseLogLine("1.01 I(P0001, T0002): a.cpp:1 f() > x").has_value());
    EXPECT_FALSE(ParseLogLine("1.001 I(P001, T0002): a.cpp:1 f() > x").has_value());
    EXPECT_FALSE(ParseLogLine("1.001 I(P0001, T002): a.cpp:1 f() > x").has_value());
}

TEST_F(LoggerFileTest, DisabledMacroDoesNotEvaluateMessage)
{
    // No stream is open, so nothing is enabled and the callback must not run at all.
    int calls = 0;
    LOGE(++calls; log << "never");
    EXPECT_EQ(calls, 0);
}

TEST_F(LoggerFileTest, MacroBelowMinimumLevelDoesNotEvaluateMessage)
{
    OpenLog();
    Logger::SetLogLevel("ERROR");

    int calls = 0;
    LOGI(++calls; log << "info");
    LOGW(++calls; log << "warning");
    EXPECT_EQ(calls, 0);
    EXPECT_TRUE(ReadLog().empty());

    LOGE(++calls; log << "error");
    EXPECT_EQ(calls, 1);
}

TEST_F(LoggerFileTest, LogPrintIsNoOpBelowMinimumLevel)
{
    OpenLog();
    Logger::SetLogLevel("ERROR");

    bool called = false;
    Logger::LogPrint(LogLevel::INF, "file.cpp", 1, "func", [&](std::ostream &)
    {
        called = true;
    });
    EXPECT_FALSE(called);
    EXPECT_TRUE(ReadLog().empty());
}

TEST_F(LoggerFileTest, LogPrintIsNoOpWithoutStream)
{
    bool called = false;
    Logger::LogPrint(LogLevel::ERR, "file.cpp", 1, "func", [&](std::ostream &)
    {
        called = true;
    });
    EXPECT_FALSE(called);
}

TEST_F(LoggerFileTest, LogPrintUsesGivenFileLineAndFunction)
{
    OpenLog();
    constexpr int customLine = 77;
    Logger::LogPrint(LogLevel::WRN, "custom.cpp", customLine, "customFunc", [](std::ostream &log)
    {
        log << "explicit";
    });

    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), 1U);
    const auto record = ParseLogLine(lines.front());
    ASSERT_TRUE(record.has_value()) << lines.front();
    EXPECT_EQ(record->level, 'W');
    EXPECT_EQ(record->file, "custom.cpp");
    EXPECT_EQ(record->line, static_cast<uint64_t>(customLine));
    EXPECT_EQ(record->func, "customFunc");
    EXPECT_EQ(record->message, "explicit");
}

TEST_F(LoggerFileTest, CallbackWithFailedStreamWritesNoNewline)
{
    OpenLog();
    Logger::LogPrint(LogLevel::ERR, "f.cpp", 1, "func", [](std::ostream &log)
    {
        log.setstate(std::ios::badbit);
    });

    // The stream is unusable after the failure, so logging is disabled and the next message is not written.
    EXPECT_FALSE(Logger::IsEnabled(LogLevel::ERR));
    LOGE(log << "after failure");

    // The header of the failed message has already been written, but the line break is skipped. The stream
    // buffer is flushed when the file is closed.
    CloseLogStream();
    const std::string content = util::ReadRawBytes(LogPath());
    ASSERT_FALSE(content.empty());
    EXPECT_NE(content.find("f.cpp:1 func() > "), std::string::npos) << content;
    EXPECT_NE(content.back(), '\n') << content;
    EXPECT_EQ(content.find("after failure"), std::string::npos) << content;
}

TEST_F(LoggerFileTest, ReopenAfterStreamFailureRestoresLogging)
{
    OpenLog();
    Logger::LogPrint(LogLevel::ERR, "f.cpp", 1, "func", [](std::ostream &log)
    {
        log.setstate(std::ios::badbit);
    });
    ASSERT_FALSE(Logger::IsEnabled(LogLevel::ERR));

    // Opening the log file again resets the stream state, so the following messages are written.
    OpenLog();
    EXPECT_TRUE(Logger::IsEnabled(LogLevel::INF));
    LOGI(log << "after reopen");

    const std::string content = util::ReadRawBytes(LogPath());
    EXPECT_NE(content.find("after reopen"), std::string::npos) << content;
}

TEST_F(LoggerFileTest, CallbackIsInvokedOnceForEnabledMessage)
{
    OpenLog();
    int calls = 0;
    Logger::LogPrint(LogLevel::INF, "f.cpp", 1, "func", [&](std::ostream &log)
    {
        ++calls;
        log << "once";
    });
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(ReadLog().size(), 1U);
}

// ---------------------------------------------------------------------------
// Concurrency
// ---------------------------------------------------------------------------

// Extracts the thread and message numbers from a message written by the concurrency test.
// The message has the form "thread <threadIndex> message <messageIndex> end". Returns false
// if the message has a different form.
bool ParseThreadMessage(std::string_view message, int &threadIndex, int &messageIndex)
{
    constexpr std::string_view prefix = "thread ";
    constexpr std::string_view separator = " message ";
    constexpr std::string_view suffix = " end";

    if (message.size() <= prefix.size() + separator.size() + suffix.size() ||
        message.substr(0, prefix.size()) != prefix ||
        message.substr(message.size() - suffix.size()) != suffix)
    {
        return false;
    }

    const std::string_view body = message.substr(prefix.size(), message.size() - prefix.size() - suffix.size());
    const size_t separatorPos = body.find(separator);
    if (separatorPos == std::string_view::npos)
    {
        return false;
    }

    const std::string_view threadText = body.substr(0, separatorPos);
    const std::string_view messageText = body.substr(separatorPos + separator.size());
    const auto threadResult = std::from_chars(threadText.data(), threadText.data() + threadText.size(), threadIndex);
    const auto messageResult =
        std::from_chars(messageText.data(), messageText.data() + messageText.size(), messageIndex);

    return threadResult.ec == std::errc{} &&
           threadResult.ptr == threadText.data() + threadText.size() &&
           messageResult.ec == std::errc{} &&
           messageResult.ptr == messageText.data() + messageText.size();
}

TEST_F(LoggerFileTest, ConcurrentMessagesAreNotInterleaved)
{
    constexpr int threadCount = 8;
    static constexpr int messagesPerThread = 300; // `static constexpr`, workaround for MSVC error C3493

    OpenLog();
    std::vector<std::thread> threads;
    threads.reserve(threadCount);
    for (int threadIndex = 0; threadIndex < threadCount; ++threadIndex)
    {
        threads.emplace_back([threadIndex]()
        {
            for (int messageIndex = 0; messageIndex < messagesPerThread; ++messageIndex)
            {
                LOGI(log << "thread " << threadIndex << " message " << messageIndex << " end");
            }
        });
    }
    for (std::thread &thread : threads)
    {
        thread.join();
    }

    const std::vector<std::string> lines = ReadLog();
    ASSERT_EQ(lines.size(), static_cast<size_t>(threadCount * messagesPerThread));

    // Every line must be a complete record, and each (thread, message) pair must appear exactly once.
    std::vector<std::vector<bool>> seen(threadCount, std::vector<bool>(messagesPerThread, false));
    std::vector<std::optional<uint64_t>> tidOfThread(threadCount);
    for (const std::string &line : lines)
    {
        const std::optional<LogRecord> record = ParseLogLine(line);
        ASSERT_TRUE(record.has_value()) << "interleaved or malformed line: " << line;

        int threadIndex = -1;
        int messageIndex = -1;
        ASSERT_TRUE(ParseThreadMessage(record->message, threadIndex, messageIndex)) << record->message;
        ASSERT_GE(threadIndex, 0);
        ASSERT_LT(threadIndex, threadCount);
        ASSERT_GE(messageIndex, 0);
        ASSERT_LT(messageIndex, messagesPerThread);

        const auto threadRow = static_cast<size_t>(threadIndex);
        const auto messageColumn = static_cast<size_t>(messageIndex);
        EXPECT_FALSE(seen.at(threadRow).at(messageColumn)) << "duplicate message: " << record->message;
        seen.at(threadRow).at(messageColumn) = true;

        // The thread identifier written for a message must belong to the thread that logged it.
        std::optional<uint64_t> &tid = tidOfThread.at(threadRow);
        if (!tid.has_value())
        {
            tid = record->tid;
        }
        EXPECT_EQ(record->tid, tid.value()) << line;
    }

    for (int threadIndex = 0; threadIndex < threadCount; ++threadIndex)
    {
        for (int messageIndex = 0; messageIndex < messagesPerThread; ++messageIndex)
        {
            EXPECT_TRUE(seen.at(static_cast<size_t>(threadIndex)).at(static_cast<size_t>(messageIndex)))
                << "missing message thread " << threadIndex << " message " << messageIndex;
        }
    }
}

} // unnamed namespace
