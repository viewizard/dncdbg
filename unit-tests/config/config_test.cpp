// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Environment-based configuration (src/config/config.h). None of the settings depend on the platform, so
// these tests are built and run on every platform (Windows, macOS, Linux). The environment variables,
// their defaults and the allowed ranges are documented in docs/config_env.md.
//
// A rejected value is reported to the DAP client with an output event, so the tests capture the protocol
// stream that the debugger writes to the standard output stream (see protocol/dap_events.cpp).

#include "config/config.h"
#include "types/protocol.h"
#include "unit-tests/protocol/protocol_test_util.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <gtest/gtest.h>
#include <json/json.hpp>
#include <limits>
#include <map>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

using nlohmann::json;

using DNCDbg::OutputCategory;
using DNCDbg::OutputEvent;

namespace Config = DNCDbg::Config;

using ProtocolTestUtil::ParseMessages;
using ProtocolTestUtil::ProtocolMessage;
using ProtocolTestUtil::StdoutCapture;

// Returns the output category of a DAP output event, or std::nullopt for an unknown category.
std::optional<OutputCategory> ParseOutputCategory(std::string_view name)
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

// The largest value of uint32_t, the upper bound of the settings that the debugger does not limit.
constexpr uint32_t maxUint32Value = std::numeric_limits<uint32_t>::max();

// One numeric setting: the environment variable that overrides it, the function that returns the current
// value, the default value and the allowed range. The order follows docs/config_env.md.
struct NumericSetting
{
    std::string_view name;
    uint32_t (*pGetValue)() noexcept;
    uint32_t defaultValue;
    uint32_t minValue;
    uint32_t maxValue;
};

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
    NumericSetting{"DNCDBG_DAP_REQUEST_BODY_LIMIT", &Config::GetDapRequestBodyLimit, 52428800U, 0U, maxUint32Value},
    NumericSetting{"DNCDBG_PDB_LOAD_POLICY", &Config::GetPdbLoadPolicy, 1U, 0U, 2U},
    NumericSetting{"DNCDBG_REMOTECONSOLE_PORT", &Config::GetRemoteConsolePort, 22534U, 1U, 65535U},
};

// One debugger option: the functions that read and write it and its default value.
struct BoolOption
{
    std::string_view name;
    bool (*pGetValue)() noexcept;
    void (*pSetValue)(bool) noexcept;
    bool defaultValue;
};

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

// Returns the setting of the environment variable `name`. The test fails if there is no such variable.
const NumericSetting &GetSetting(std::string_view name)
{
    const auto findSetting = std::find_if(numericSettings.cbegin(), numericSettings.cend(),
                                          [name](const NumericSetting &setting) { return setting.name == name; });
    EXPECT_NE(findSetting, numericSettings.cend()) << name;
    return findSetting != numericSettings.cend() ? *findSetting : numericSettings.front();
}

// Returns a value inside the allowed range that differs from the default value, so that applying the
// environment variable to the setting is observable. The next value is used when it is still inside the range,
// otherwise the minimum value is used.
uint32_t NonDefaultValue(const NumericSetting &setting)
{
    return setting.defaultValue < setting.maxValue ? setting.defaultValue + 1U : setting.minValue;
}

// Returns the value of the process environment variable `pName`, or std::nullopt if it is not set.
std::optional<std::string> GetProcessEnvValue(const char *pName)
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
// values. The baseline is read from the process environment, so the tests must not depend on the
// environment of the test run.
SavedEnvironment ClearProcessEnvironment()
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

// Text of the message that config/config.cpp reports to the DAP client for a rejected value. The client
// text ends with a line feed, because the debug console does not start a new line on its own.
std::string ParseFailureMessage(std::string_view name)
{
    return "Failed to parse environment variable " + std::string(name) + " as a number, using the default value.\n";
}

std::string BelowMinimumMessage(std::string_view name)
{
    return "Environment variable " +
           std::string(name) +
           " is below the minimum allowed value, using the default value.\n";
}

std::string AboveMaximumMessage(std::string_view name)
{
    return "Environment variable " +
           std::string(name) +
           " exceeds the maximum allowed value, using the default value.\n";
}

// Restores the debugger options, which are not part of the environment configuration, so that a test that
// changed them does not affect the other tests.
void ResetSessionOptions()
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
// reset to their default values and no captured output events. The process environment of the test run is
// restored afterwards.
class ConfigTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        m_savedEnvironment = ClearProcessEnvironment();
        // The capture is started before Config::Initialize(), because the baseline values read from the
        // process environment may be rejected as well.
        m_capture.Start();
        Config::Initialize();
        ResetSessionOptions();
        DiscardOutputEvents();
    }

    void TearDown() override
    {
        // Removes the variables that the tests set, including the ones that were not set before the test.
        ClearProcessEnvironment();
        RestoreProcessEnvironment(m_savedEnvironment);
        Config::Initialize();
        ResetSessionOptions();
        DiscardOutputEvents();
        static_cast<void>(m_capture.Stop());
    }

    // Output events that the debugger sent to the DAP client, parsed from the protocol messages written to the
    // standard output stream since the previous call. The call consumes the captured messages.
    std::vector<OutputEvent> TakeOutputEvents()
    {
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

    // Checks that the rejected value produced exactly one standard error output event with the expected text
    // and consumes the captured events.
    void ExpectReportedError(std::string_view expected)
    {
        const std::vector<OutputEvent> events = TakeOutputEvents();
        ASSERT_EQ(events.size(), 1U);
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

TEST_F(ConfigTest, BoolOptionsUseDocumentedDefaults)
{
    for (const BoolOption &option : boolOptions)
    {
        SCOPED_TRACE(std::string(option.name));
        EXPECT_EQ((*option.pGetValue)(), option.defaultValue);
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
    EXPECT_EQ(Config::evalNoFuncEval, 0x0002U);
    EXPECT_EQ(Config::evalNoToString, 0x0004U);
    EXPECT_EQ(Config::evalShowRawValues, 0x0008U);
    EXPECT_EQ(Config::GetEvalFlags(), Config::evalDefaults);

    // The flags are combined with a bitwise or, so they must not overlap.
    EXPECT_EQ(Config::evalNoFuncEval | Config::evalNoToString | Config::evalShowRawValues, 0x000EU);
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
    for (const NumericSetting &setting : numericSettings)
    {
        SCOPED_TRACE(std::string(setting.name));

        Config::Initialize({{std::string(setting.name), std::to_string(setting.minValue)}});
        EXPECT_EQ((*setting.pGetValue)(), setting.minValue);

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
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "0000250"}, {"DNCDBG_PDB_LOAD_POLICY", "0002"}});

    EXPECT_EQ(Config::GetStackTraceLimit(), 250U);
    EXPECT_EQ(Config::GetPdbLoadPolicy(), Config::pdbMmapLoadIntoMemory);
    ExpectNoReportedError();
}

TEST_F(ConfigTest, ZeroIsAcceptedForSettingsWithZeroMinimum)
{
    for (const NumericSetting &setting : numericSettings)
    {
        if (setting.minValue != 0U)
        {
            continue;
        }
        SCOPED_TRACE(std::string(setting.name));

        Config::Initialize({{std::string(setting.name), "0"}});

        EXPECT_EQ((*setting.pGetValue)(), 0U);
        ExpectNoReportedError();
    }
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

TEST_F(ConfigTest, NonNumericValuesAreRejected)
{
    // The whole value must be consumed: whitespace, a sign, a fraction, trailing garbage and a value that
    // does not fit into uint32_t are all rejected.
    constexpr std::array<std::string_view, 16> invalidValues{
        // Empty and non-numeric text.
        "", "abc", "12x",
        // Whitespace is not skipped, so it is rejected at either end and between the digits.
        " 1", "1 ", "1 2", "250 ",
        // Signs and other number formats are not accepted.
        "-1", "-0", "+1", "1.5", "1,5", "1e3", "0x10",
        // The value does not fit into uint32_t.
        "4294967296", "99999999999999999999"};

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

TEST_F(ConfigTest, EveryRejectedVariableIsReported)
{
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "abc"},
                        {"DNCDBG_PDB_LOAD_POLICY", "3"},
                        {"DNCDBG_REMOTECONSOLE_PORT", "0"},
                        {"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "10"}});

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

    // The accepted value is applied, the rejected ones fall back to the default values.
    EXPECT_EQ(Config::GetMembersPerPageLimit(), 10U);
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

TEST_F(ConfigTest, UnknownVariablesAreIgnored)
{
    Config::Initialize({{"DNCDBG_UNKNOWN", "1"},
                        {"DNCDBG_STACKTRACE", "1"},
                        {"DNCDBG_STACKTRACE_LIMIT_", "1"},
                        {"dncdbg_stacktrace_limit", "1"},
                        {"PATH", "/nowhere"}});

    for (const NumericSetting &setting : numericSettings)
    {
        SCOPED_TRACE(std::string(setting.name));
        EXPECT_EQ((*setting.pGetValue)(), setting.defaultValue);
    }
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

TEST_F(ConfigTest, RejectedProcessEnvironmentValueFallsBackToDefaultValue)
{
    ASSERT_TRUE(SetProcessEnvValue("DNCDBG_REMOTECONSOLE_PORT", "70000"));

    Config::Initialize();

    EXPECT_EQ(Config::GetRemoteConsolePort(), GetSetting("DNCDBG_REMOTECONSOLE_PORT").defaultValue);
    ExpectReportedError(AboveMaximumMessage("DNCDBG_REMOTECONSOLE_PORT"));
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
    constexpr std::array<uint32_t, 4> evalFlagsCases{
        Config::evalNoFuncEval, Config::evalNoToString, Config::evalShowRawValues,
        Config::evalNoFuncEval | Config::evalNoToString | Config::evalShowRawValues};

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
    constexpr std::array<uint32_t, 6> ports{0U, 1U, 4711U, 5000U, 65535U, 4294967295U};

    for (const uint32_t port : ports)
    {
        SCOPED_TRACE(port);
        Config::SetServerPort(port);
        EXPECT_EQ(Config::GetServerPort(), port);
    }
}

TEST_F(ConfigTest, InitializeKeepsDebuggerOptions)
{
    for (const BoolOption &option : boolOptions)
    {
        (*option.pSetValue)(!option.defaultValue);
    }
    Config::SetEvalFlags(Config::evalShowRawValues);

    // The environment settings belong to a debug session, while the options above belong to the debugger
    // process and are set by the command line and by the launch/attach request options.
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "100"}});

    for (const BoolOption &option : boolOptions)
    {
        EXPECT_EQ((*option.pGetValue)(), !option.defaultValue) << option.name;
    }
    EXPECT_EQ(Config::GetEvalFlags(), Config::evalShowRawValues);
    EXPECT_EQ(Config::GetServerPort(), Config::defaultServerPort);
    EXPECT_EQ(Config::GetStackTraceLimit(), 100U);
    ExpectNoReportedError();
}

} // unnamed namespace
