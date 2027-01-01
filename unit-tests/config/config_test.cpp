// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Debugger configuration (src/config/config.cpp): the environment-based settings and the debugger options that
// the command line and the initialize/launch/attach requests provide. None of the settings are platform-dependent,
// so these tests are built and run on every platform (Windows, macOS, Linux). The environment variables, their
// defaults and the allowed ranges are documented in docs/config_env.md.
//
// A rejected value is reported to the DAP client with an output event, so the tests capture the protocol
// messages that the debugger writes to the standard output stream (see protocol/dap_events.cpp). The tests that
// check the debugger log open a temporary log file (see ConfigLogTest).

#include "config/config.h"
#include "types/protocol.h"
#include "unit-tests/protocol/protocol_test_util.h"
#include "unit-tests/utils/logger_test_util.h"
#include "utils/logger.h"
#include <array>
#include <cstdlib>
#include <filesystem>
#include <gtest/gtest.h>
#include <json/json.hpp>
#include <limits>
#include <map>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace
{

using nlohmann::json;

using DNCDbg::Logger;
using DNCDbg::LogLevel;
using DNCDbg::OutputCategory;
using DNCDbg::OutputEvent;

namespace Config = DNCDbg::Config;

using LoggerTestUtil::CreateTestDirectory;
using LoggerTestUtil::LogRecord;
using LoggerTestUtil::ParseLogLine;
using LoggerTestUtil::ReadLines;
using ProtocolTestUtil::ParseMessages;
using ProtocolTestUtil::ProtocolMessage;
using ProtocolTestUtil::StdoutCapture;

// Returns the output category of a DAP output event, or std::nullopt for an unknown category.
[[nodiscard]] std::optional<OutputCategory> ParseOutputCategory(std::string_view name) noexcept
{
    if (name == "console")
    {
        return OutputCategory::Console;
    }
    if (name == "stdout")
    {
        return OutputCategory::StdOut;
    }
    if (name == "stderr")
    {
        return OutputCategory::StdErr;
    }
    return std::nullopt;
}

// The largest uint32_t value, used as the upper bound of the settings that have no limit of their own.
constexpr uint32_t maxUint32Value = std::numeric_limits<uint32_t>::max();

// One numeric setting: the environment variable that overrides it, the function that returns the current
// value, the default value and the allowed range.
struct NumericSetting
{
    std::string_view name;
    uint32_t (*pGetValue)() noexcept;
    uint32_t defaultValue;
    uint32_t minValue;
    uint32_t maxValue;
};

// The settings in the order of docs/config_env.md. The table drives the checks of every setting, so it must
// list every documented variable.
constexpr std::array numericSettings{
    NumericSetting{"DNCDBG_STARTUP_TIMEOUT", &Config::GetStartupTimeoutMs, 5000U, 0U, maxUint32Value},
    NumericSetting{"DNCDBG_TERMINATION_TIMEOUT", &Config::GetTerminationTimeoutMs, 3000U, 0U, maxUint32Value},
    NumericSetting{"DNCDBG_DAP_REQUEST_TIMEOUT", &Config::GetDapRequestTimeoutMs, 15000U, 0U, maxUint32Value},
    NumericSetting{"DNCDBG_NORMAL_EVAL_TIMEOUT", &Config::GetNormalEvalTimeoutMs, 5000U, 0U, maxUint32Value},
    NumericSetting{"DNCDBG_ABORT_EVAL_TIMEOUT", &Config::GetAbortEvalTimeoutMs, 5000U, 0U, maxUint32Value},
    NumericSetting{"DNCDBG_HTTP_REQUEST_TIMEOUT", &Config::GetHttpRequestTimeoutMs, 60000U, 0U, maxUint32Value},
    NumericSetting{"DNCDBG_STACKTRACE_LIMIT", &Config::GetStackTraceLimit, 250U, 0U, 2147483647U},
    NumericSetting{"DNCDBG_MEMBERS_PER_PAGE_LIMIT", &Config::GetMembersPerPageLimit, 25U, 0U, maxUint32Value},
    NumericSetting{"DNCDBG_ROOTHIDDEN_WALK_LIMIT", &Config::GetRootHiddenWalkLimit, 32U, 0U, maxUint32Value},
    NumericSetting{"DNCDBG_INNER_EXCEPTION_WALK_LIMIT", &Config::GetInnerExceptionWalkLimit, 32U, 0U, maxUint32Value},
    NumericSetting{"DNCDBG_DAP_REQUEST_BODY_LIMIT", &Config::GetDapRequestBodyLimit, 50U * 1024U * 1024U, 0U,
                   maxUint32Value},
    NumericSetting{"DNCDBG_PDB_LOAD_POLICY", &Config::GetPdbLoadPolicy, 1U, 0U, 2U},
    NumericSetting{"DNCDBG_REMOTECONSOLE_PORT", &Config::GetRemoteConsolePort, 22534U, 1U, 65535U},
};

// Negative values of an unsigned setting: minus zero, minus one, minus the default stack trace limit (250), minus
// the largest uint32_t value (4294967295) and minus the first value beyond the uint32_t range (4294967296). A
// negative number is rejected as a parse failure on every platform and is not reported as a value below the
// minimum: the sign is rejected by config/config.cpp itself, because some standard library implementations of
// std::from_chars() accept a leading minus sign.
constexpr std::array<std::string_view, 5> negativeValues{"-0", "-1", "-250", "-4294967295", "-4294967296"};

// One debugger option: the functions that read and write the option, and its default value.
struct BoolOption
{
    std::string_view name;
    bool (*pGetValue)() noexcept;
    void (*pSetValue)(bool) noexcept;
    bool defaultValue;
};

// The debugger options that are not read from the environment, with their default values.
constexpr std::array boolOptions{
    BoolOption{"RunningViaVsDbgUI", &Config::IsRunningViaVsDbgUI, &Config::SetRunningViaVsDbgUI, false},
    BoolOption{"JustMyCode", &Config::GetJustMyCode, &Config::SetJustMyCode, true},
    BoolOption{"StepFiltering", &Config::GetStepFiltering, &Config::SetStepFiltering, true},
    BoolOption{"StopAtEntry", &Config::GetStopAtEntry, &Config::SetStopAtEntry, false},
    BoolOption{"SuppressJITOptimizations", &Config::GetSuppressJITOptimizations, &Config::SetSuppressJITOptimizations,
               false},
    BoolOption{"LinesStartAt1", &Config::GetLinesStartAt1, &Config::SetLinesStartAt1, true},
    BoolOption{"ColumnsStartAt1", &Config::GetColumnsStartAt1, &Config::SetColumnsStartAt1, true},
    BoolOption{"SupportsMemoryReferences", &Config::GetSupportsMemoryReferences, &Config::SetSupportsMemoryReferences,
               false},
    BoolOption{"ServerMode", &Config::IsServerMode, &Config::SetServerMode, false},
};

// One environment variable that a test sets in the process environment: the name and the value.
struct EnvVariable
{
    std::string_view name;
    std::string_view value;
};

// Returns the table entry for the environment variable `name`. The test fails if there is no such variable.
[[nodiscard]] const NumericSetting &GetSetting(std::string_view name)
{
    for (const NumericSetting &setting : numericSettings)
    {
        if (setting.name == name)
        {
            return setting;
        }
    }

    ADD_FAILURE() << "The settings table has no entry for " << name;
    return numericSettings.front();
}

// Returns a value inside the allowed range that differs from the default value, so that the effect of the
// environment variable on the setting is observable. The value right after the default value is used when it
// is still inside the range; otherwise the minimum value is used.
[[nodiscard]] uint32_t NonDefaultValue(const NumericSetting &setting) noexcept
{
    return setting.defaultValue < setting.maxValue ? setting.defaultValue + 1U : setting.minValue;
}

// Returns the value of the process environment variable `pName`, or std::nullopt if it is not set.
[[nodiscard]] std::optional<std::string> GetProcessEnvValue(const char *pName)
{
    const char *pValue = std::getenv(pName);
    if (pValue == nullptr)
    {
        return std::nullopt;
    }
    return pValue;
}

// Sets the process environment variable `pName` to `pValue`, or removes the variable when `pValue` is
// nullptr. Returns false if the platform rejected the change.
bool SetProcessEnvValue(const char *pName, const char *pValue)
{
#ifdef _WIN32
    // _putenv_s() removes the variable when the value is an empty string.
    return _putenv_s(pName, pValue == nullptr ? "" : pValue) == 0;
#else
    if (pValue == nullptr)
    {
        return ::unsetenv(pName) == 0;
    }
    return ::setenv(pName, pValue, 1) == 0;
#endif
}

// Process environment variables removed by ClearProcessEnvironment(): the name and the value the
// variable had before.
using SavedEnvironment = std::vector<std::pair<std::string, std::string>>;

// Removes every variable read by config/config.cpp from the process environment and returns the removed
// values. The baseline is read from the process environment, so the variables are removed to keep the tests
// independent of the environment of the test run.
[[nodiscard]] SavedEnvironment ClearProcessEnvironment()
{
    SavedEnvironment savedValues;
    for (const NumericSetting &setting : numericSettings)
    {
        const std::string name(setting.name);
        const std::optional<std::string> value = GetProcessEnvValue(name.c_str());
        if (!value.has_value())
        {
            continue;
        }
        EXPECT_TRUE(SetProcessEnvValue(name.c_str(), nullptr)) << name;
        savedValues.emplace_back(name, *value);
    }
    return savedValues;
}

// Puts back the variables removed by ClearProcessEnvironment().
void RestoreProcessEnvironment(const SavedEnvironment &savedValues)
{
    for (const auto &[name, value] : savedValues)
    {
        EXPECT_TRUE(SetProcessEnvValue(name.c_str(), value.c_str())) << name;
    }
}

// Returns the message that config/config.cpp reports to the DAP client for a value that cannot be parsed.
// The client text ends with a line feed, because the debug console does not start a new line on its own.
[[nodiscard]] std::string ParseFailureMessage(std::string_view name)
{
    return "Failed to parse environment variable " + std::string(name) + " as a number, using the default value.\n";
}

// Returns the message reported for a value below the minimum allowed value.
[[nodiscard]] std::string BelowMinimumMessage(std::string_view name)
{
    return "Environment variable " +
           std::string(name) +
           " is below the minimum allowed value, using the default value.\n";
}

// Returns the message reported for a value above the maximum allowed value.
[[nodiscard]] std::string AboveMaximumMessage(std::string_view name)
{
    return "Environment variable " +
           std::string(name) +
           " exceeds the maximum allowed value, using the default value.\n";
}

// Restores the debugger options, which are not part of the environment configuration, so that a test that
// changed them does not affect the other tests.
void ResetDebuggerOptions()
{
    for (const BoolOption &option : boolOptions)
    {
        (*option.pSetValue)(option.defaultValue);
    }
    Config::SetEvalFlags(Config::evalDefaults);
    Config::SetServerPort(Config::defaultServerPort);
}

// The configuration is global state and its baseline comes from the process environment (see
// Config::Initialize()), so every test starts with the variables read by config/config.cpp removed, the settings
// reset to their default values and the captured output events discarded. The process environment of the test
// run is restored afterwards.
class ConfigTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        m_savedEnvironment = ClearProcessEnvironment();
        // The capture is started before Config::Initialize(), so that the output events that the call emits for
        // a rejected value are captured and discarded as well.
        m_capture.Start();
        // The debugger options are reset before the baseline is built, so that the call below reports a rejected
        // value to the captured stream, even if the previous test enabled server mode.
        ResetDebuggerOptions();
        Config::Initialize();
        DiscardOutputEvents();
    }

    void TearDown() override
    {
        // Removes the variables that the tests set, including the ones that were not set before the test.
        static_cast<void>(ClearProcessEnvironment());
        RestoreProcessEnvironment(m_savedEnvironment);
        // The debugger options are reset before the baseline is rebuilt, so that the rebuild reports a rejected
        // value of the restored process environment to the captured stream, even if the test enabled server mode.
        ResetDebuggerOptions();
        Config::Initialize();
        DiscardOutputEvents();
        static_cast<void>(m_capture.Stop());
    }

    // Returns the output events that the debugger sent to the DAP client, parsed from the protocol messages
    // written to the standard output stream since the previous call. The call consumes the captured messages.
    std::vector<OutputEvent> TakeOutputEvents()
    {
        // In server mode the protocol messages are written to the server stream instead of the standard
        // output stream, so the capture would silently miss them.
        EXPECT_FALSE(Config::IsServerMode());

        std::vector<OutputEvent> outputEvents;
        const std::string streamText = m_capture.Stop();
        m_capture.Start();
        for (const ProtocolMessage &protocolMessage : ParseMessages(streamText))
        {
            const json &message = protocolMessage.message;
            if (message.value("event", std::string()) != "output")
            {
                continue;
            }

            const json &body = message.at("body");
            const std::string categoryName = body.value("category", std::string());
            const std::optional<OutputCategory> category = ParseOutputCategory(categoryName);
            if (!category.has_value())
            {
                ADD_FAILURE() << "Unknown output event category: " << categoryName;
                continue;
            }
            outputEvents.emplace_back(*category, body.at("output").get<std::string>());
        }
        return outputEvents;
    }

    // Discards the output events that the debugger sent so far.
    void DiscardOutputEvents()
    {
        TakeOutputEvents();
    }

    // Checks that a rejected value produces exactly one stderr output event with the expected text, and consumes
    // the captured events.
    void ExpectReportedError(std::string_view expected)
    {
        const std::vector<OutputEvent> events = TakeOutputEvents();
        // A rejected value is reported with a single output event. Every received event is listed in the failure
        // message, so that a wrong message is visible in the failure output and not only the event count.
        std::string receivedEvents;
        for (const OutputEvent &event : events)
        {
            receivedEvents += "\n  '";
            receivedEvents += event.output;
            receivedEvents += '\'';
        }
        ASSERT_EQ(events.size(), 1U) << "Received output events:" << receivedEvents;
        EXPECT_EQ(events.front().category, OutputCategory::StdErr);
        EXPECT_EQ(events.front().output, expected);
    }

    // Checks that the value was accepted, i.e. no output event was emitted, and consumes the captured events.
    void ExpectNoReportedError()
    {
        const std::vector<OutputEvent> events = TakeOutputEvents();
        for (const OutputEvent &event : events)
        {
            ADD_FAILURE() << "Unexpected output event: " << event.output;
        }
    }

  private:

    SavedEnvironment m_savedEnvironment;
    StdoutCapture m_capture;
};

// Extends the environment isolation of ConfigTest with a temporary log file, so that a test can check the
// message that config/config.cpp writes to the debugger log.
class ConfigLogTest : public ConfigTest
{
  protected:

    void SetUp() override
    {
        // The log file is opened after the base SetUp(), since the base SetUp() runs Config::Initialize(), which
        // would log a rejected process environment value of the test run.
        ConfigTest::SetUp();

        // The log level is process-wide state that another test could have changed, so it is set explicitly, the
        // same way as in LoggerFileTest.
        Logger::SetLogLevel("INFO");
        m_dir = CreateTestDirectory();
        m_logPath = m_dir / "dncdbg.log";
        const std::string logPath = m_logPath.string();
        Logger::OpenLogStream(logPath.c_str());
        // The log file must be writable, otherwise a check below would report a missing record instead of the
        // reason why the record is missing.
        ASSERT_TRUE(Logger::IsEnabled(LogLevel::ERR)) << "Failed to open the log file: '" << logPath << "'";
    }

    void TearDown() override
    {
        // The log stream is closed before the directory is removed, because Windows does not remove an open file.
        // Opening an empty name closes the current file and fails, so nothing is logged until the next successful
        // OpenLogStream() call.
        Logger::OpenLogStream("");
        // The log level is restored to the default value, so the other tests do not depend on this fixture.
        Logger::SetLogLevel("INFO");
        // The directory is removed only when SetUp() created it.
        if (!m_dir.empty())
        {
            std::error_code ec;
            std::filesystem::remove_all(m_dir, ec);
            const bool stillExists = !ec && std::filesystem::exists(m_dir, ec);
            if (ec || stillExists)
            {
                ADD_FAILURE() << "The test directory is still in the file system: '" << m_dir.string() << "', error='"
                              << ec.message() << "'";
            }
        }
        ConfigTest::TearDown();
    }

    // Returns the records of all messages written to the log file so far. The test fails if a line does not have
    // the documented log format.
    [[nodiscard]] std::vector<LogRecord> ReadLogRecords() const
    {
        std::vector<LogRecord> records;
        for (const std::string &line : ReadLines(m_logPath))
        {
            const std::optional<LogRecord> record = ParseLogLine(line);
            EXPECT_TRUE(record.has_value()) << "Unexpected log line format: " << line;
            if (record.has_value())
            {
                records.push_back(*record);
            }
        }
        return records;
    }

  private:

    std::filesystem::path m_dir;
    std::filesystem::path m_logPath;
};

// ---------------------------------------------------------------------------
// Default values
// ---------------------------------------------------------------------------

TEST_F(ConfigTest, NumericSettingsUseDocumentedDefaults)
{
    for (const NumericSetting &setting : numericSettings)
    {
        SCOPED_TRACE(std::string(setting.name));
        EXPECT_EQ((*setting.pGetValue)(), setting.defaultValue);
    }
}

TEST_F(ConfigTest, NumericSettingsTableCoversEveryDocumentedVariable)
{
    // The names are listed in the order of docs/config_env.md.
    constexpr std::array<std::string_view, 13> documentedNames{
        "DNCDBG_STARTUP_TIMEOUT",        "DNCDBG_TERMINATION_TIMEOUT",
        "DNCDBG_DAP_REQUEST_TIMEOUT",    "DNCDBG_NORMAL_EVAL_TIMEOUT",
        "DNCDBG_ABORT_EVAL_TIMEOUT",     "DNCDBG_HTTP_REQUEST_TIMEOUT",
        "DNCDBG_STACKTRACE_LIMIT",       "DNCDBG_MEMBERS_PER_PAGE_LIMIT",
        "DNCDBG_ROOTHIDDEN_WALK_LIMIT",  "DNCDBG_INNER_EXCEPTION_WALK_LIMIT",
        "DNCDBG_DAP_REQUEST_BODY_LIMIT", "DNCDBG_PDB_LOAD_POLICY",
        "DNCDBG_REMOTECONSOLE_PORT"};

    ASSERT_EQ(numericSettings.size(), documentedNames.size());
    for (size_t i = 0; i < documentedNames.size(); ++i)
    {
        SCOPED_TRACE(std::string(documentedNames.at(i)));
        EXPECT_EQ(numericSettings.at(i).name, documentedNames.at(i));
    }
}

TEST_F(ConfigTest, NumericSettingsTableIsConsistent)
{
    // The table drives the checks of every setting, so an invalid entry would make them pass without observing
    // the setting, and a repeated getter would leave the setting of another variable unchecked.
    for (size_t i = 0; i < numericSettings.size(); ++i)
    {
        const NumericSetting &setting = numericSettings.at(i);
        SCOPED_TRACE(std::string(setting.name));

        EXPECT_LE(setting.minValue, setting.defaultValue);
        EXPECT_LE(setting.defaultValue, setting.maxValue);

        // The value that differs from the default value must exist and must be inside the allowed range,
        // otherwise the table entry cannot be checked at all.
        const uint32_t value = NonDefaultValue(setting);
        EXPECT_NE(value, setting.defaultValue);
        EXPECT_GE(value, setting.minValue);
        EXPECT_LE(value, setting.maxValue);

        for (size_t j = i + 1; j < numericSettings.size(); ++j)
        {
            const NumericSetting &other = numericSettings.at(j);
            EXPECT_NE(setting.name, other.name);
            EXPECT_NE(setting.pGetValue, other.pGetValue) << other.name << " shares the getter";
        }
    }
}

TEST_F(ConfigTest, BoolOptionsUseDocumentedDefaults)
{
    for (const BoolOption &option : boolOptions)
    {
        SCOPED_TRACE(std::string(option.name));
        EXPECT_EQ((*option.pGetValue)(), option.defaultValue);
    }
}

TEST_F(ConfigTest, BoolOptionsTableIsConsistent)
{
    // The table drives the checks of every option, so a repeated name would make the isolation check below treat
    // two entries as one option, and a repeated getter or setter would leave the option of another entry
    // unchecked.
    for (size_t i = 0; i < boolOptions.size(); ++i)
    {
        const BoolOption &option = boolOptions.at(i);
        SCOPED_TRACE(std::string(option.name));

        for (size_t j = i + 1; j < boolOptions.size(); ++j)
        {
            const BoolOption &other = boolOptions.at(j);
            EXPECT_NE(option.name, other.name);
            EXPECT_NE(option.pGetValue, other.pGetValue) << other.name << " shares the getter";
            EXPECT_NE(option.pSetValue, other.pSetValue) << other.name << " shares the setter";
        }
    }
}

TEST_F(ConfigTest, PdbLoadPolicyConstantsMatchDocumentedValues)
{
    EXPECT_EQ(Config::pdbMmapNeverFlush, 0U);
    EXPECT_EQ(Config::pdbMmapFlushAfterInit, 1U);
    EXPECT_EQ(Config::pdbMmapLoadIntoMemory, 2U);
    EXPECT_EQ(Config::GetPdbLoadPolicy(), Config::pdbMmapFlushAfterInit);
}

TEST_F(ConfigTest, EvalFlagsAreDistinctBits)
{
    EXPECT_EQ(Config::evalDefaults, 0U);
    EXPECT_EQ(Config::GetEvalFlags(), Config::evalDefaults);

    // The flags are combined with a bitwise OR, so every flag must set a bit of its own, and the default value
    // must not enable any behavior.
    EXPECT_NE(Config::evalNoFuncEval, 0U);
    EXPECT_NE(Config::evalNoToString, 0U);
    EXPECT_NE(Config::evalShowRawValues, 0U);
    EXPECT_EQ(Config::evalNoFuncEval & Config::evalNoToString, 0U);
    EXPECT_EQ(Config::evalNoFuncEval & Config::evalShowRawValues, 0U);
    EXPECT_EQ(Config::evalNoToString & Config::evalShowRawValues, 0U);
}

TEST_F(ConfigTest, ServerPortDefaultsToDocumentedPort)
{
    EXPECT_EQ(Config::defaultServerPort, 4711U);
    EXPECT_EQ(Config::GetServerPort(), Config::defaultServerPort);
}

// ---------------------------------------------------------------------------
// Accepted environment values
// ---------------------------------------------------------------------------

TEST_F(ConfigTest, DocumentedRangeEndsAreAccepted)
{
    // The minimum value is zero for most settings, and a few of them document zero as disabling the corresponding
    // limit. Both ends of the documented range are accepted and reported as no error, and each end is checked
    // separately, so that a failure names the value that was rejected.
    for (const NumericSetting &setting : numericSettings)
    {
        SCOPED_TRACE(std::string(setting.name));

        Config::Initialize({{std::string(setting.name), std::to_string(setting.minValue)}});
        EXPECT_EQ((*setting.pGetValue)(), setting.minValue);
        ExpectNoReportedError();

        Config::Initialize({{std::string(setting.name), std::to_string(setting.maxValue)}});
        EXPECT_EQ((*setting.pGetValue)(), setting.maxValue);
        ExpectNoReportedError();
    }
}

TEST_F(ConfigTest, ValuesInsideRangeAreAccepted)
{
    for (const NumericSetting &setting : numericSettings)
    {
        SCOPED_TRACE(std::string(setting.name));
        const uint32_t value = NonDefaultValue(setting);

        Config::Initialize({{std::string(setting.name), std::to_string(value)}});

        EXPECT_EQ((*setting.pGetValue)(), value);
        ExpectNoReportedError();
    }
}

TEST_F(ConfigTest, DefaultValueAsTextIsAccepted)
{
    for (const NumericSetting &setting : numericSettings)
    {
        SCOPED_TRACE(std::string(setting.name));

        Config::Initialize({{std::string(setting.name), std::to_string(setting.defaultValue)}});

        EXPECT_EQ((*setting.pGetValue)(), setting.defaultValue);
        ExpectNoReportedError();
    }
}

TEST_F(ConfigTest, SessionValueChangesOnlyItsOwnSetting)
{
    // A getter that reads the value of another variable, or a session value that is applied to several settings,
    // would make the checks of the individual settings pass without observing the setting itself, so every setting
    // is compared after a session applies a value to one variable only.
    for (const NumericSetting &setting : numericSettings)
    {
        SCOPED_TRACE(std::string(setting.name));
        const uint32_t value = NonDefaultValue(setting);

        Config::Initialize({{std::string(setting.name), std::to_string(value)}});

        for (const NumericSetting &other : numericSettings)
        {
            const uint32_t expected = other.name == setting.name ? value : other.defaultValue;
            EXPECT_EQ((*other.pGetValue)(), expected) << setting.name << " changed, checked " << other.name;
        }
        ExpectNoReportedError();
    }
}

TEST_F(ConfigTest, AllVariablesAreAppliedFromOneSession)
{
    std::map<std::string, std::string> env;
    for (const NumericSetting &setting : numericSettings)
    {
        env.emplace(std::string(setting.name), std::to_string(NonDefaultValue(setting)));
    }

    Config::Initialize(env);

    for (const NumericSetting &setting : numericSettings)
    {
        SCOPED_TRACE(std::string(setting.name));
        EXPECT_EQ((*setting.pGetValue)(), NonDefaultValue(setting));
    }
    ExpectNoReportedError();
}

TEST_F(ConfigTest, LeadingZerosAreAccepted)
{
    // Leading zeros do not change the value, and their count does not matter: while the accumulated value is
    // zero, another zero digit cannot overflow it, so std::from_chars() accepts any number of leading zeros.
    // The expected values differ from the default values, so the checks observe the parsed values.
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "0000000000000000100"}, {"DNCDBG_PDB_LOAD_POLICY", "0002"}});

    EXPECT_EQ(Config::GetStackTraceLimit(), 100U);
    EXPECT_EQ(Config::GetPdbLoadPolicy(), Config::pdbMmapLoadIntoMemory);
    ExpectNoReportedError();

    // A value that consists of zeros only is zero, and the largest uint32_t value is accepted with leading zeros.
    Config::Initialize({{"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "0000000000000000000000"},
                        {"DNCDBG_HTTP_REQUEST_TIMEOUT", "0000004294967295"}});

    EXPECT_EQ(Config::GetMembersPerPageLimit(), 0U);
    EXPECT_EQ(Config::GetHttpRequestTimeoutMs(), maxUint32Value);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, EveryPdbLoadPolicyValueIsAccepted)
{
    for (uint32_t policy = Config::pdbMmapNeverFlush; policy <= Config::pdbMmapLoadIntoMemory; ++policy)
    {
        SCOPED_TRACE(std::to_string(policy));

        Config::Initialize({{"DNCDBG_PDB_LOAD_POLICY", std::to_string(policy)}});

        EXPECT_EQ(Config::GetPdbLoadPolicy(), policy);
        ExpectNoReportedError();
    }
}

// ---------------------------------------------------------------------------
// Rejected environment values
// ---------------------------------------------------------------------------

TEST_F(ConfigTest, ValuesBelowMinimumAreRejected)
{
    for (const NumericSetting &setting : numericSettings)
    {
        // Settings whose range starts at zero have no value below the minimum: a negative number is
        // rejected as a parse failure instead.
        if (setting.minValue == 0U)
        {
            continue;
        }
        SCOPED_TRACE(std::string(setting.name));

        Config::Initialize({{std::string(setting.name), std::to_string(setting.minValue - 1U)}});

        EXPECT_EQ((*setting.pGetValue)(), setting.defaultValue);
        ExpectReportedError(BelowMinimumMessage(setting.name));
    }
}

TEST_F(ConfigTest, ValuesAboveMaximumAreRejected)
{
    for (const NumericSetting &setting : numericSettings)
    {
        // An unrestricted setting accepts every uint32_t value, so there is nothing above its maximum.
        if (setting.maxValue == maxUint32Value)
        {
            continue;
        }
        SCOPED_TRACE(std::string(setting.name));

        Config::Initialize({{std::string(setting.name), std::to_string(setting.maxValue + 1U)}});

        EXPECT_EQ((*setting.pGetValue)(), setting.defaultValue);
        ExpectReportedError(AboveMaximumMessage(setting.name));
    }
}

TEST_F(ConfigTest, NegativeValuesAreRejectedAsParseFailures)
{
    for (const NumericSetting &setting : numericSettings)
    {
        for (const std::string_view value : negativeValues)
        {
            SCOPED_TRACE(std::string(setting.name) + "='" + std::string(value) + "'");

            Config::Initialize({{std::string(setting.name), std::string(value)}});

            EXPECT_EQ((*setting.pGetValue)(), setting.defaultValue);
            ExpectReportedError(ParseFailureMessage(setting.name));
        }
    }
}

TEST_F(ConfigTest, NegativeProcessEnvironmentValuesAreRejectedAsParseFailures)
{
    // The process environment baseline is read by std::getenv() and parsed by the same function as a session
    // value, so a negative value must be rejected there as well and must not become a large unsigned value.
    for (const NumericSetting &setting : numericSettings)
    {
        SCOPED_TRACE(std::string(setting.name));
        const std::string name(setting.name);
        ASSERT_TRUE(SetProcessEnvValue(name.c_str(), "-1")) << name;

        Config::Initialize();

        EXPECT_EQ((*setting.pGetValue)(), setting.defaultValue);
        ExpectReportedError(ParseFailureMessage(setting.name));

        ASSERT_TRUE(SetProcessEnvValue(name.c_str(), nullptr)) << name;
    }
}

TEST_F(ConfigTest, EmptyProcessEnvironmentValueIsRejectedAsParseFailure)
{
    // The Windows process environment cannot hold an empty value: _putenv_s() removes the variable when the
    // value is an empty string. On POSIX an empty value is a value that is set, so the baseline must parse it
    // and reject it instead of taking it for an unset variable that is skipped without a report.
#ifdef _WIN32
    GTEST_SKIP() << "The Windows process environment has no empty values";
#else
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_STACKTRACE_LIMIT", ""));

    Config::Initialize();

    EXPECT_EQ(Config::GetStackTraceLimit(), GetSetting("DNCDBG_STACKTRACE_LIMIT").defaultValue);
    ExpectReportedError(ParseFailureMessage("DNCDBG_STACKTRACE_LIMIT"));
#endif
}

TEST_F(ConfigTest, NonNumericValuesAreRejected)
{
    // The whole value must be consumed: whitespace, a fraction, trailing garbage and a value that does not fit into
    // uint32_t are all rejected. Negative values are covered by NegativeValuesAreRejectedAsParseFailures().

    // A null character makes the value non-numeric, wherever it is placed. The values that have it in front of or
    // between the digits are built with std::string, because a decimal digit would terminate the octal escape
    // sequence of a string literal (MSVC C4125).
    std::string valueStartingWithNullCharacter{"250"};
    valueStartingWithNullCharacter.insert(0, 1, '\0');

    std::string valueWithNullCharacterBetweenDigits{"12"};
    valueWithNullCharacterBetweenDigits.insert(1, 1, '\0');

    const std::array<std::string_view, 25> invalidValues{
        // Empty, all-whitespace and other non-numeric text.
        "", " ", "abc", "12x",
        // Whitespace is not skipped, so it is rejected at either end and between the digits.
        " 1", "1 ", "1 2", "250 ", "\t1", "250\n", "250\r",
        // A sign, other number formats and digit separators are not accepted, and a value that consists of a
        // sign only is not a number either.
        "-", "+", "+1", "1.5", "1,5", "1e3", "0x10", "1_000",
        // A null character at the front, at the end and between the digits.
        std::string_view{valueStartingWithNullCharacter}, std::string_view{"250\0", 4},
        std::string_view{valueWithNullCharacterBetweenDigits},
        // The value does not fit into uint32_t; leading zeros do not rescue the overflow.
        "4294967296", "00000000000000004294967296", "99999999999999999999"};

    for (const NumericSetting &setting : numericSettings)
    {
        for (const std::string_view value : invalidValues)
        {
            SCOPED_TRACE(std::string(setting.name) + "='" + std::string(value) + "'");

            Config::Initialize({{std::string(setting.name), std::string(value)}});

            EXPECT_EQ((*setting.pGetValue)(), setting.defaultValue);
            ExpectReportedError(ParseFailureMessage(setting.name));
        }
    }
}

TEST_F(ConfigTest, ReportedMessageTextIsStable)
{
    // The message text is read by the debugger user, and the loops above build the expected text with the
    // message helpers, so the text itself is checked literally here.
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "abc"}});
    ExpectReportedError(
        "Failed to parse environment variable DNCDBG_STACKTRACE_LIMIT as a number, using the default value.\n");

    Config::Initialize({{"DNCDBG_PDB_LOAD_POLICY", "3"}});
    ExpectReportedError("Environment variable DNCDBG_PDB_LOAD_POLICY exceeds the maximum allowed value, using the "
                        "default value.\n");

    Config::Initialize({{"DNCDBG_REMOTECONSOLE_PORT", "0"}});
    ExpectReportedError("Environment variable DNCDBG_REMOTECONSOLE_PORT is below the minimum allowed value, using "
                        "the default value.\n");
}

TEST_F(ConfigLogTest, RejectedValueIsLoggedWithoutTheClientLineFeed)
{
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "abc"}});
    ExpectReportedError(ParseFailureMessage("DNCDBG_STACKTRACE_LIMIT"));

    // The debug console does not start a new line on its own, so the client text ends with a line feed, while the
    // logger adds the line break itself and the logged message must not end with one.
    const std::vector<LogRecord> records = ReadLogRecords();
    ASSERT_EQ(records.size(), 1U);
    EXPECT_EQ(records.front().level, 'E');
    EXPECT_EQ(records.front().file, "config.cpp");
    EXPECT_EQ(records.front().func, "ReportEnvError");
    EXPECT_EQ(records.front().message,
              "Failed to parse environment variable DNCDBG_STACKTRACE_LIMIT as a number, using the default value.");

    // A value outside the allowed range is reported by the same function, so it is logged the same way.
    Config::Initialize({{"DNCDBG_PDB_LOAD_POLICY", "3"}});
    ExpectReportedError(AboveMaximumMessage("DNCDBG_PDB_LOAD_POLICY"));

    const std::vector<LogRecord> rangeRecords = ReadLogRecords();
    ASSERT_EQ(rangeRecords.size(), 2U);
    EXPECT_EQ(rangeRecords.back().level, 'E');
    EXPECT_EQ(rangeRecords.back().file, "config.cpp");
    EXPECT_EQ(rangeRecords.back().func, "ReportEnvError");
    EXPECT_EQ(rangeRecords.back().message,
              "Environment variable DNCDBG_PDB_LOAD_POLICY exceeds the maximum allowed value, using the default "
              "value.");

    // An accepted value is neither reported to the client nor logged.
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "100"}});
    ExpectNoReportedError();
    EXPECT_EQ(ReadLogRecords().size(), 2U);
}

TEST_F(ConfigLogTest, RejectedProcessEnvironmentValueIsLogged)
{
    // The baseline is built by the no-argument Config::Initialize(), which reports a rejected process environment
    // value through the same function, so the message reaches the log file as well. A value below the minimum
    // allowed value is checked here, while the log test above covers the other two messages.
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_REMOTECONSOLE_PORT", "0"));

    Config::Initialize();

    ExpectReportedError(BelowMinimumMessage("DNCDBG_REMOTECONSOLE_PORT"));
    const std::vector<LogRecord> records = ReadLogRecords();
    ASSERT_EQ(records.size(), 1U);
    EXPECT_EQ(records.front().level, 'E');
    EXPECT_EQ(records.front().file, "config.cpp");
    EXPECT_EQ(records.front().func, "ReportEnvError");
    EXPECT_EQ(records.front().message, "Environment variable DNCDBG_REMOTECONSOLE_PORT is below the minimum allowed "
                                       "value, using the default value.");
}

TEST_F(ConfigTest, EveryRejectedVariableIsReported)
{
    Config::Initialize({{"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "10"},
                        {"DNCDBG_PDB_LOAD_POLICY", "3"},
                        {"DNCDBG_REMOTECONSOLE_PORT", "0"},
                        {"DNCDBG_STACKTRACE_LIMIT", "abc"},
                        {"DNCDBG_TERMINATION_TIMEOUT", "7"}});

    const std::vector<OutputEvent> events = TakeOutputEvents();
    ASSERT_EQ(events.size(), 3U);
    // The session environment is a std::map, so the variables are applied in ascending order of their names.
    EXPECT_EQ(events.at(0).output, AboveMaximumMessage("DNCDBG_PDB_LOAD_POLICY"));
    EXPECT_EQ(events.at(1).output, BelowMinimumMessage("DNCDBG_REMOTECONSOLE_PORT"));
    EXPECT_EQ(events.at(2).output, ParseFailureMessage("DNCDBG_STACKTRACE_LIMIT"));
    for (const OutputEvent &event : events)
    {
        EXPECT_EQ(event.category, OutputCategory::StdErr);
    }

    // The accepted values are applied, the rejected ones fall back to the default values. The accepted termination
    // timeout follows the rejected variables in the ascending order of the names, so a rejected value does not stop
    // the session.
    EXPECT_EQ(Config::GetMembersPerPageLimit(), 10U);
    EXPECT_EQ(Config::GetTerminationTimeoutMs(), 7U);
    EXPECT_EQ(Config::GetPdbLoadPolicy(), Config::pdbMmapFlushAfterInit);
    EXPECT_EQ(Config::GetRemoteConsolePort(), GetSetting("DNCDBG_REMOTECONSOLE_PORT").defaultValue);
    EXPECT_EQ(Config::GetStackTraceLimit(), GetSetting("DNCDBG_STACKTRACE_LIMIT").defaultValue);
}

// ---------------------------------------------------------------------------
// Session environment
// ---------------------------------------------------------------------------

TEST_F(ConfigTest, SessionValueOverridesTheBaseline)
{
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "100"}});

    EXPECT_EQ(Config::GetStackTraceLimit(), 100U);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, SessionValueIsResetWhenTheNextSessionDoesNotSetIt)
{
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "100"}});
    ASSERT_EQ(Config::GetStackTraceLimit(), 100U);

    // A session that does not set the variable gets the baseline value back.
    Config::Initialize({});

    EXPECT_EQ(Config::GetStackTraceLimit(), GetSetting("DNCDBG_STACKTRACE_LIMIT").defaultValue);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, SessionAppliesOnlyItsOwnVariables)
{
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "100"}});
    ASSERT_EQ(Config::GetStackTraceLimit(), 100U);

    // The next session sets another variable only, so the variable of the previous session is reset and the
    // variable of this session is applied.
    Config::Initialize({{"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "3"}});

    EXPECT_EQ(Config::GetMembersPerPageLimit(), 3U);
    EXPECT_EQ(Config::GetStackTraceLimit(), GetSetting("DNCDBG_STACKTRACE_LIMIT").defaultValue);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, SessionOverrideKeepsTheBaselineOfOtherVariables)
{
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_STACKTRACE_LIMIT", "42"));
    Config::Initialize();
    ASSERT_EQ(Config::GetStackTraceLimit(), 42U);

    // The session sets another variable only, so the stack trace limit is reset to its process environment
    // baseline (42), not to the default value.
    Config::Initialize({{"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "9"}});

    EXPECT_EQ(Config::GetMembersPerPageLimit(), 9U);
    EXPECT_EQ(Config::GetStackTraceLimit(), 42U);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, SessionDoesNotReReadTheProcessEnvironment)
{
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_STACKTRACE_LIMIT", "42"));
    Config::Initialize();
    ASSERT_EQ(Config::GetStackTraceLimit(), 42U);

    // The process environment changes after the baseline was built. A session resets the values to the stored
    // baseline, so the changed value is not picked up until the no-argument Initialize() rebuilds the baseline.
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_STACKTRACE_LIMIT", "43"));
    Config::Initialize({});

    EXPECT_EQ(Config::GetStackTraceLimit(), 42U);
    ExpectNoReportedError();

    // Rebuilding the baseline reads the changed value.
    Config::Initialize();

    EXPECT_EQ(Config::GetStackTraceLimit(), 43U);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, UnknownVariablesAreIgnored)
{
    // The names are compared literally: an empty name, a shorter or a longer name, another case, a trailing space,
    // the name of an unrelated variable and the name of a debugger option are all unknown variables, so none of
    // them changes the configuration. The value of an unknown variable is never parsed, so it may be non-numeric.
    //
    // The lookup compares the whole name, so a null character keeps the name unknown, whether it ends the name or is
    // followed by other characters, while a comparison that stops at the null character would apply the value to the
    // setting.
    std::string nameEndingWithNullCharacter = "DNCDBG_STACKTRACE_LIMIT";
    nameEndingWithNullCharacter.push_back('\0');

    std::string nameWithNullCharacter = "DNCDBG_STACKTRACE_LIMIT";
    nameWithNullCharacter.push_back('\0');
    nameWithNullCharacter.push_back('X');

    Config::Initialize({{"", "1"},
                        {"DNCDBG_UNKNOWN", "abc"},
                        {"DNCDBG_STACKTRACE", "1"},
                        {"DNCDBG_STACKTRACE_LIMIT_", "1"},
                        {"DNCDBG_STACKTRACE_LIMIT ", "1"},
                        {"dncdbg_stacktrace_limit", "1"},
                        {"JustMyCode", "1"},
                        {"PATH", "/nowhere"},
                        {nameEndingWithNullCharacter, "1"},
                        {nameWithNullCharacter, "1"}});

    for (const NumericSetting &setting : numericSettings)
    {
        SCOPED_TRACE(std::string(setting.name));
        EXPECT_EQ((*setting.pGetValue)(), setting.defaultValue);
    }
    // The debugger options are not environment settings, so an unknown variable must not change them either.
    for (const BoolOption &option : boolOptions)
    {
        SCOPED_TRACE(std::string(option.name));
        EXPECT_EQ((*option.pGetValue)(), option.defaultValue);
    }
    ExpectNoReportedError();
}

TEST_F(ConfigTest, KnownVariablesAreAppliedNextToUnknownOnes)
{
    // An unknown name is skipped without stopping the session, so the known variables that precede and follow
    // it in the ascending order of the names are applied as well.
    Config::Initialize({{"DNCDBG_AAA_UNKNOWN", "1"},
                        {"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "3"},
                        {"DNCDBG_STACKTRACE_LIMIT", "100"},
                        {"DNCDBG_ZZZ_UNKNOWN", "1"}});

    EXPECT_EQ(Config::GetMembersPerPageLimit(), 3U);
    EXPECT_EQ(Config::GetStackTraceLimit(), 100U);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, RejectedSessionValueFallsBackToDefaultValue)
{
    // The baseline comes from the process environment, while a rejected override falls back to the
    // documented default value, not to the baseline.
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_STACKTRACE_LIMIT", "42"));
    Config::Initialize();
    ASSERT_EQ(Config::GetStackTraceLimit(), 42U);

    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "bogus"}});

    EXPECT_EQ(Config::GetStackTraceLimit(), GetSetting("DNCDBG_STACKTRACE_LIMIT").defaultValue);
    ExpectReportedError(ParseFailureMessage("DNCDBG_STACKTRACE_LIMIT"));
}

TEST_F(ConfigTest, BaselineIsKeptWhenSessionValueIsRejected)
{
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_STACKTRACE_LIMIT", "42"));
    Config::Initialize();

    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "bogus"}});
    DiscardOutputEvents();

    // The session override was rejected, so the next session without the variable gets the process
    // environment value back.
    Config::Initialize({});

    EXPECT_EQ(Config::GetStackTraceLimit(), 42U);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, RejectedValueDoesNotAffectTheNextSession)
{
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "bogus"}});
    ASSERT_EQ(Config::GetStackTraceLimit(), GetSetting("DNCDBG_STACKTRACE_LIMIT").defaultValue);
    DiscardOutputEvents();

    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "100"}});

    EXPECT_EQ(Config::GetStackTraceLimit(), 100U);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, RejectedSessionValueReplacesTheAcceptedSessionValue)
{
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "100"}});
    ASSERT_EQ(Config::GetStackTraceLimit(), 100U);

    // The rejected value falls back to the documented default value, not to the value that the previous
    // session applied.
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "bogus"}});

    EXPECT_EQ(Config::GetStackTraceLimit(), GetSetting("DNCDBG_STACKTRACE_LIMIT").defaultValue);
    ExpectReportedError(ParseFailureMessage("DNCDBG_STACKTRACE_LIMIT"));
}

// ---------------------------------------------------------------------------
// Process environment
// ---------------------------------------------------------------------------

TEST_F(ConfigTest, ProcessEnvironmentValuesProvideTheBaseline)
{
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_DAP_REQUEST_TIMEOUT", "1234"));

    Config::Initialize();

    EXPECT_EQ(Config::GetDapRequestTimeoutMs(), 1234U);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, SessionEnvironmentIsNotWrittenToTheProcessEnvironment)
{
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "100"}});
    ASSERT_EQ(Config::GetStackTraceLimit(), 100U);

    // The debuggee inherits the process environment of the debugger, so the session values must not leak into it.
    EXPECT_FALSE(GetProcessEnvValue("DNCDBG_STACKTRACE_LIMIT").has_value());
}

TEST_F(ConfigTest, SessionValueReplacesTheRejectedProcessEnvironmentValue)
{
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_STACKTRACE_LIMIT", "abc"));

    Config::Initialize();

    // The rejected baseline value falls back to the default value and is reported by the call that read it.
    EXPECT_EQ(Config::GetStackTraceLimit(), GetSetting("DNCDBG_STACKTRACE_LIMIT").defaultValue);
    ExpectReportedError(ParseFailureMessage("DNCDBG_STACKTRACE_LIMIT"));

    // The session value replaces the rejected baseline value, so nothing is reported for this session.
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "100"}});

    EXPECT_EQ(Config::GetStackTraceLimit(), 100U);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, ProcessEnvironmentValueIsRestoredWhenSessionDoesNotOverrideIt)
{
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_MEMBERS_PER_PAGE_LIMIT", "7"));
    Config::Initialize();
    ASSERT_EQ(Config::GetMembersPerPageLimit(), 7U);

    Config::Initialize({{"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "9"}});
    ASSERT_EQ(Config::GetMembersPerPageLimit(), 9U);

    Config::Initialize({});

    EXPECT_EQ(Config::GetMembersPerPageLimit(), 7U);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, EmptySessionRestoresEveryBaselineValue)
{
    // The baseline of every variable comes from the process environment and differs from the default value,
    // so both the session override and the reset are observable.
    for (const NumericSetting &setting : numericSettings)
    {
        const std::string name(setting.name);
        const std::string value = std::to_string(NonDefaultValue(setting));
        ASSERT_TRUE(SetProcessEnvValue(name.c_str(), value.c_str())) << name;
    }

    Config::Initialize();
    for (const NumericSetting &setting : numericSettings)
    {
        SCOPED_TRACE(std::string(setting.name));
        EXPECT_EQ((*setting.pGetValue)(), NonDefaultValue(setting));
    }
    ExpectNoReportedError();

    // A session that sets every variable to the default value applies that value to every setting.
    std::map<std::string, std::string> sessionEnv;
    for (const NumericSetting &setting : numericSettings)
    {
        sessionEnv.emplace(std::string(setting.name), std::to_string(setting.defaultValue));
    }
    Config::Initialize(sessionEnv);
    for (const NumericSetting &setting : numericSettings)
    {
        SCOPED_TRACE(std::string(setting.name));
        EXPECT_EQ((*setting.pGetValue)(), setting.defaultValue);
    }
    ExpectNoReportedError();

    // A session that sets no variable restores every baseline value.
    Config::Initialize({});
    for (const NumericSetting &setting : numericSettings)
    {
        SCOPED_TRACE(std::string(setting.name));
        EXPECT_EQ((*setting.pGetValue)(), NonDefaultValue(setting));
    }
    ExpectNoReportedError();
}

TEST_F(ConfigTest, ProcessEnvironmentValueReplacesSessionValue)
{
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_MEMBERS_PER_PAGE_LIMIT", "7"));
    Config::Initialize({{"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "9"}});
    ASSERT_EQ(Config::GetMembersPerPageLimit(), 9U);

    // Rebuilding the baseline takes the process environment value, not the value of the last session.
    Config::Initialize();

    EXPECT_EQ(Config::GetMembersPerPageLimit(), 7U);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, SessionValueIsResetWhenTheBaselineIsRebuiltWithoutIt)
{
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "100"}});
    ASSERT_EQ(Config::GetStackTraceLimit(), 100U);

    // Rebuilding the baseline reads the process environment, so a variable that the environment does not set
    // gets the default value back, not the value of the last session.
    Config::Initialize();

    EXPECT_EQ(Config::GetStackTraceLimit(), GetSetting("DNCDBG_STACKTRACE_LIMIT").defaultValue);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, EveryRejectedProcessEnvironmentValueIsReported)
{
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_REMOTECONSOLE_PORT", "0"));
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_PDB_LOAD_POLICY", "3"));
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_STACKTRACE_LIMIT", "abc"));
    // One of the variables is valid, so the test also checks that the accepted value is applied and is not
    // reported.
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_MEMBERS_PER_PAGE_LIMIT", "10"));

    Config::Initialize();

    const std::vector<OutputEvent> events = TakeOutputEvents();
    ASSERT_EQ(events.size(), 3U);
    // The baseline is built in the order of the table in config/config.cpp, so the events follow that order,
    // unlike the alphabetical order of the names in a session environment.
    EXPECT_EQ(events.at(0).category, OutputCategory::StdErr);
    EXPECT_EQ(events.at(0).output, ParseFailureMessage("DNCDBG_STACKTRACE_LIMIT"));
    EXPECT_EQ(events.at(1).category, OutputCategory::StdErr);
    EXPECT_EQ(events.at(1).output, AboveMaximumMessage("DNCDBG_PDB_LOAD_POLICY"));
    EXPECT_EQ(events.at(2).category, OutputCategory::StdErr);
    EXPECT_EQ(events.at(2).output, BelowMinimumMessage("DNCDBG_REMOTECONSOLE_PORT"));

    // The accepted value is applied, the rejected ones fall back to the default values.
    EXPECT_EQ(Config::GetMembersPerPageLimit(), 10U);
    EXPECT_EQ(Config::GetStackTraceLimit(), GetSetting("DNCDBG_STACKTRACE_LIMIT").defaultValue);
    EXPECT_EQ(Config::GetPdbLoadPolicy(), GetSetting("DNCDBG_PDB_LOAD_POLICY").defaultValue);
    EXPECT_EQ(Config::GetRemoteConsolePort(), GetSetting("DNCDBG_REMOTECONSOLE_PORT").defaultValue);
}

TEST_F(ConfigTest, RejectedProcessEnvironmentValueFallsBackToDefaultValue)
{
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_REMOTECONSOLE_PORT", "70000"));

    Config::Initialize();

    EXPECT_EQ(Config::GetRemoteConsolePort(), GetSetting("DNCDBG_REMOTECONSOLE_PORT").defaultValue);
    ExpectReportedError(AboveMaximumMessage("DNCDBG_REMOTECONSOLE_PORT"));

    // The rejected value is not kept as the baseline of the next session either.
    Config::Initialize({});

    EXPECT_EQ(Config::GetRemoteConsolePort(), GetSetting("DNCDBG_REMOTECONSOLE_PORT").defaultValue);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, RejectedProcessEnvironmentValueIsReportedOnlyByTheBaseline)
{
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_STACKTRACE_LIMIT", "abc"));

    Config::Initialize();
    EXPECT_EQ(Config::GetStackTraceLimit(), GetSetting("DNCDBG_STACKTRACE_LIMIT").defaultValue);
    ExpectReportedError(ParseFailureMessage("DNCDBG_STACKTRACE_LIMIT"));

    // The baseline keeps the default value that the rejected process environment value fell back to, so a session
    // that does not set the variable applies that default without reading or reporting the process environment
    // value again.
    Config::Initialize({});

    EXPECT_EQ(Config::GetStackTraceLimit(), GetSetting("DNCDBG_STACKTRACE_LIMIT").defaultValue);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, RemovedProcessEnvironmentValueIsResetToDefaultValue)
{
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_STACKTRACE_LIMIT", "42"));
    Config::Initialize();
    ASSERT_EQ(Config::GetStackTraceLimit(), 42U);

    // A variable that is no longer set must not keep the value read by the previous call.
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_STACKTRACE_LIMIT", nullptr));
    Config::Initialize();

    EXPECT_EQ(Config::GetStackTraceLimit(), GetSetting("DNCDBG_STACKTRACE_LIMIT").defaultValue);
    ExpectNoReportedError();

    // The rebuilt baseline is the default value as well, so a session that does not set the variable must not
    // bring the removed value back.
    Config::Initialize({});

    EXPECT_EQ(Config::GetStackTraceLimit(), GetSetting("DNCDBG_STACKTRACE_LIMIT").defaultValue);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, UnknownProcessEnvironmentVariablesAreIgnored)
{
    // The baseline is read by name, so the same literal-name matching applies to the process environment as to a
    // session environment: a shorter or a longer name and a trailing space are all unknown variables. An unknown
    // variable is never parsed, so a non-numeric value is ignored as well. The debugger options are not environment
    // settings, so a variable named like an option is unknown as well. Another letter case is checked by the
    // session environment test only: the Windows process environment is case-insensitive, so a lower-case name would
    // address the variable that the debugger reads.
    // The variables are removed by the test itself, because the fixture removes the known variables only.
    constexpr std::array<EnvVariable, 6> unknownVariables{
        EnvVariable{"DNCDBG_UNKNOWN", "abc"},         EnvVariable{"DNCDBG_UNKNOWN_NUMBER", "abc"},
        EnvVariable{"DNCDBG_STACKTRACE", "1"},        EnvVariable{"DNCDBG_STACKTRACE_LIMIT_", "1"},
        EnvVariable{"DNCDBG_STACKTRACE_LIMIT ", "1"}, EnvVariable{"JustMyCode", "0"}};

    for (const EnvVariable &variable : unknownVariables)
    {
        const std::string name(variable.name);
        const std::string value(variable.value);
        EXPECT_TRUE(SetProcessEnvValue(name.c_str(), value.c_str())) << name;
    }

    Config::Initialize();

    for (const EnvVariable &variable : unknownVariables)
    {
        const std::string name(variable.name);
        EXPECT_TRUE(SetProcessEnvValue(name.c_str(), nullptr)) << name;
    }

    for (const NumericSetting &setting : numericSettings)
    {
        SCOPED_TRACE(std::string(setting.name));
        EXPECT_EQ((*setting.pGetValue)(), setting.defaultValue);
    }
    // The option-named variable above does not change the debugger options either.
    for (const BoolOption &option : boolOptions)
    {
        SCOPED_TRACE(std::string(option.name));
        EXPECT_EQ((*option.pGetValue)(), option.defaultValue);
    }
    ExpectNoReportedError();
}

// ---------------------------------------------------------------------------
// Debugger options
// ---------------------------------------------------------------------------

TEST_F(ConfigTest, BoolOptionSetterChangesOnlyItsOwnOption)
{
    for (const BoolOption &option : boolOptions)
    {
        const bool newValue = !option.defaultValue;
        (*option.pSetValue)(newValue);

        for (const BoolOption &other : boolOptions)
        {
            const bool expected = other.name == option.name ? newValue : other.defaultValue;
            EXPECT_EQ((*other.pGetValue)(), expected) << option.name << " changed, checked " << other.name;
        }
        (*option.pSetValue)(option.defaultValue);
    }
}

TEST_F(ConfigTest, EvalFlagsRoundTrip)
{
    // The setter stores the flags as provided, so the bits that no flag uses are kept as well.
    constexpr std::array<uint32_t, 5> evalFlagsCases{
        Config::evalNoFuncEval, Config::evalNoToString, Config::evalShowRawValues,
        Config::evalNoFuncEval | Config::evalNoToString | Config::evalShowRawValues, maxUint32Value};

    for (const uint32_t evalFlags : evalFlagsCases)
    {
        SCOPED_TRACE(evalFlags);
        Config::SetEvalFlags(evalFlags);
        EXPECT_EQ(Config::GetEvalFlags(), evalFlags);
    }

    Config::SetEvalFlags(Config::evalDefaults);
    EXPECT_EQ(Config::GetEvalFlags(), Config::evalDefaults);
}

TEST_F(ConfigTest, ServerPortSetterKeepsProvidedValue)
{
    // The port range is checked by the command-line parser, so the setter stores the value as provided.
    constexpr std::array<uint32_t, 6> ports{0U, 1U, Config::defaultServerPort, 5000U, 65535U, maxUint32Value};

    for (const uint32_t port : ports)
    {
        SCOPED_TRACE(port);
        Config::SetServerPort(port);
        EXPECT_EQ(Config::GetServerPort(), port);
    }
}

TEST_F(ConfigTest, RemoteConsolePortAndServerPortAreIndependent)
{
    // The remote console port comes from the environment, while the protocol server port is set by the command
    // line, so the two settings must not alias each other.
    constexpr uint32_t serverPort = 5000U;
    Config::SetServerPort(serverPort);

    Config::Initialize({{"DNCDBG_REMOTECONSOLE_PORT", "6000"}});

    EXPECT_EQ(Config::GetRemoteConsolePort(), 6000U);
    EXPECT_EQ(Config::GetServerPort(), serverPort);
    ExpectNoReportedError();

    // A session that does not set the variable resets the remote console port and keeps the server port.
    Config::Initialize({});

    EXPECT_EQ(Config::GetRemoteConsolePort(), GetSetting("DNCDBG_REMOTECONSOLE_PORT").defaultValue);
    EXPECT_EQ(Config::GetServerPort(), serverPort);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, EvalFlagsServerPortAndBoolOptionsAreIndependent)
{
    // The evaluation flags, the server port and the boolean options are separate settings of the debugger
    // process, so a setter must change its own setting only.
    constexpr uint32_t evalFlags = Config::evalNoFuncEval | Config::evalShowRawValues;
    constexpr uint32_t serverPort = 5000U;

    Config::SetEvalFlags(evalFlags);
    Config::SetServerPort(serverPort);

    EXPECT_EQ(Config::GetEvalFlags(), evalFlags);
    EXPECT_EQ(Config::GetServerPort(), serverPort);
    for (const BoolOption &option : boolOptions)
    {
        SCOPED_TRACE(std::string(option.name));
        EXPECT_EQ((*option.pGetValue)(), option.defaultValue);
    }

    // The same check in the other direction: none of the boolean option setters changes the flags or the port.
    for (const BoolOption &option : boolOptions)
    {
        (*option.pSetValue)(!option.defaultValue);
        EXPECT_EQ(Config::GetEvalFlags(), evalFlags) << option.name;
        EXPECT_EQ(Config::GetServerPort(), serverPort) << option.name;
    }
}

TEST_F(ConfigTest, InitializeKeepsDebuggerOptions)
{
    constexpr uint32_t serverPort = 5000U;
    for (const BoolOption &option : boolOptions)
    {
        (*option.pSetValue)(!option.defaultValue);
    }
    Config::SetEvalFlags(Config::evalShowRawValues);
    Config::SetServerPort(serverPort);

    const auto expectOptionsKept = [serverPort]()
    {
        for (const BoolOption &option : boolOptions)
        {
            EXPECT_EQ((*option.pGetValue)(), !option.defaultValue) << option.name;
        }
        EXPECT_EQ(Config::GetEvalFlags(), Config::evalShowRawValues);
        EXPECT_EQ(Config::GetServerPort(), serverPort);
    };

    // The environment settings belong to a debug session, while the options above belong to the debugger
    // process and are set by the command line and by the launch/attach request options.
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "100"}});

    expectOptionsKept();
    EXPECT_EQ(Config::GetStackTraceLimit(), 100U);

    // Rebuilding the baseline from the process environment keeps the options as well.
    Config::Initialize();

    expectOptionsKept();
    EXPECT_EQ(Config::GetStackTraceLimit(), GetSetting("DNCDBG_STACKTRACE_LIMIT").defaultValue);

    // The server mode is one of the checked options, but the captured output events are available only in the
    // normal mode, so it is turned off before the events are taken.
    Config::SetServerMode(false);
    ExpectNoReportedError();
}

} // unnamed namespace
