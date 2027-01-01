// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "config/config.h"
#include "protocol/dap_events.h"
#include "utils/logger.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>

namespace DNCDbg::Config
{

namespace
{

constexpr std::string_view stackTraceLimitName = "DNCDBG_STACKTRACE_LIMIT";
constexpr uint32_t defaultStackTraceLimit = 250;
constexpr uint32_t maxAllowedStackTraceLimit = static_cast<uint32_t>(std::numeric_limits<int>::max());
constexpr std::string_view dapRequestTimeoutName = "DNCDBG_DAP_REQUEST_TIMEOUT";
constexpr uint32_t defaultDapRequestTimeoutMs = 15000;
constexpr std::string_view dapRequestBodyLimitName = "DNCDBG_DAP_REQUEST_BODY_LIMIT";
constexpr uint32_t defaultDapRequestBodyLimit = 50U * 1024U * 1024U;
constexpr std::string_view normalEvalTimeoutName = "DNCDBG_NORMAL_EVAL_TIMEOUT";
constexpr uint32_t defaultNormalEvalTimeoutMs = 5000;
constexpr std::string_view abortEvalTimeoutName = "DNCDBG_ABORT_EVAL_TIMEOUT";
constexpr uint32_t defaultAbortEvalTimeoutMs = 5000;
constexpr std::string_view httpRequestTimeoutName = "DNCDBG_HTTP_REQUEST_TIMEOUT";
constexpr uint32_t defaultHttpRequestTimeoutMs = 60000;
constexpr std::string_view membersPerPageLimitName = "DNCDBG_MEMBERS_PER_PAGE_LIMIT";
constexpr uint32_t defaultMembersPerPageLimit = 25;
constexpr std::string_view startupTimeoutName = "DNCDBG_STARTUP_TIMEOUT";
constexpr uint32_t defaultStartupTimeoutMs = 5000;
constexpr std::string_view terminationTimeoutName = "DNCDBG_TERMINATION_TIMEOUT";
constexpr uint32_t defaultTerminationTimeoutMs = 3000;
constexpr std::string_view rootHiddenWalkLimitName = "DNCDBG_ROOTHIDDEN_WALK_LIMIT";
constexpr uint32_t defaultRootHiddenWalkLimit = 32;
constexpr std::string_view innerExceptionWalkLimitName = "DNCDBG_INNER_EXCEPTION_WALK_LIMIT";
constexpr uint32_t defaultInnerExceptionWalkLimit = 32;
constexpr std::string_view pdbLoadPolicyName = "DNCDBG_PDB_LOAD_POLICY";
constexpr uint32_t defaultPdbLoadPolicy = pdbMmapFlushAfterInit;
constexpr uint32_t maxAllowedPdbLoadPolicy = pdbMmapLoadIntoMemory;
constexpr std::string_view remoteConsolePortName = "DNCDBG_REMOTECONSOLE_PORT";
constexpr uint32_t defaultRemoteConsolePort = 22534;
constexpr uint32_t minAllowedRemoteConsolePort = 1;
constexpr uint32_t maxAllowedRemoteConsolePort = 65535;

// Parses a numeric environment variable value; returns std::nullopt if the value is not a valid
// number. Only decimal digits are accepted: the entire value must be consumed, so a sign,
// whitespace and trailing garbage are rejected.
std::optional<uint32_t> ParseEnvNumber(std::string_view envVal) noexcept
{
    // std::from_chars() analyzes the value the same way as the std::strtoul() subject sequence, which permits a
    // leading minus sign even for an unsigned value, and the standard library implementations differ in whether they
    // accept it. The value must start with a digit, so a negative value is reported as a parse failure everywhere.
    if (envVal.empty() || envVal.front() < '0' || envVal.front() > '9')
    {
        return std::nullopt;
    }

    uint32_t value = 0;
    const auto result = std::from_chars(envVal.data(), envVal.data() + envVal.size(), value);
    if (result.ec != std::errc{} || result.ptr != envVal.data() + envVal.size())
    {
        return std::nullopt;
    }
    return value;
}

// Reports a rejected environment variable value to the log file and to the DAP client (stderr output event).
// The message is built from the prefix, envName, and suffix with a single allocation, then moved into the output
// event. The newline is appended only to the client-facing text: the debug console does not start a new line on
// its own, whereas the logger adds one automatically.
void ReportEnvError(std::string_view prefix, std::string_view envName, std::string_view suffix)
{
    std::string message;
    message.reserve(prefix.size() + envName.size() + suffix.size() + 1);
    message.append(prefix).append(envName).append(suffix);
    LOGE(log << message);
    message.push_back('\n');
    DAP::EmitOutputEvent({OutputCategory::StdErr, std::move(message)});
}

// Holds a configurable value along with the baseline taken from the process environment,
// so that each session can reset the value before applying request-specific overrides.
struct SessionValue
{
    uint32_t current;
    uint32_t initial;

    void SetFromEnv(std::string_view envVal, std::string_view envName, uint32_t defaultValue, uint32_t minAllowed,
                    uint32_t maxAllowed)
    {
        constexpr std::string_view envVarNameMessagePrefix = "Environment variable ";
        constexpr std::string_view exceedsMaxValueMessageSuffix =
            " exceeds the maximum allowed value, using the default value.";
        constexpr std::string_view belowMinValueMessageSuffix =
            " is below the minimum allowed value, using the default value.";
        constexpr std::string_view parseFailureMessagePrefix = "Failed to parse environment variable ";
        constexpr std::string_view parseFailureMessageSuffix = " as a number, using the default value.";

        const auto parsed = ParseEnvNumber(envVal);
        if (parsed.has_value() && *parsed >= minAllowed && *parsed <= maxAllowed)
        {
            current = *parsed;
            return;
        }

        // Rejected value: select the matching message, then fall back to the default value.
        std::string_view prefix = envVarNameMessagePrefix;
        std::string_view suffix = exceedsMaxValueMessageSuffix;
        if (!parsed.has_value())
        {
            prefix = parseFailureMessagePrefix;
            suffix = parseFailureMessageSuffix;
        }
        else if (*parsed < minAllowed)
        {
            suffix = belowMinValueMessageSuffix;
        }
        ReportEnvError(prefix, envName, suffix);
        current = defaultValue;
    }
};

// Associates an environment variable name with its state, the default value (used when parsing
// fails or the parsed value is outside the allowed range), and the minimum and maximum allowed values.
struct EnvSetting
{
    std::string_view name;
    SessionValue *pState;
    uint32_t defaultValue;
    uint32_t minAllowedValue;
    uint32_t maxAllowedValue;
};

SessionValue &GetStackTraceLimitState() noexcept
{
    static SessionValue stackTraceLimitState{defaultStackTraceLimit, defaultStackTraceLimit};
    return stackTraceLimitState;
}

SessionValue &GetDapRequestTimeoutState() noexcept
{
    static SessionValue dapRequestTimeoutState{defaultDapRequestTimeoutMs, defaultDapRequestTimeoutMs};
    return dapRequestTimeoutState;
}

SessionValue &GetDapRequestBodyLimitState() noexcept
{
    static SessionValue dapRequestBodyLimitState{defaultDapRequestBodyLimit, defaultDapRequestBodyLimit};
    return dapRequestBodyLimitState;
}

SessionValue &GetNormalEvalTimeoutState() noexcept
{
    static SessionValue normalEvalTimeoutState{defaultNormalEvalTimeoutMs, defaultNormalEvalTimeoutMs};
    return normalEvalTimeoutState;
}

SessionValue &GetAbortEvalTimeoutState() noexcept
{
    static SessionValue abortEvalTimeoutState{defaultAbortEvalTimeoutMs, defaultAbortEvalTimeoutMs};
    return abortEvalTimeoutState;
}

SessionValue &GetHttpRequestTimeoutState() noexcept
{
    static SessionValue httpRequestTimeoutState{defaultHttpRequestTimeoutMs, defaultHttpRequestTimeoutMs};
    return httpRequestTimeoutState;
}

SessionValue &GetMembersPerPageLimitState() noexcept
{
    static SessionValue membersPerPageLimitState{defaultMembersPerPageLimit, defaultMembersPerPageLimit};
    return membersPerPageLimitState;
}

SessionValue &GetStartupTimeoutState() noexcept
{
    static SessionValue startupTimeoutState{defaultStartupTimeoutMs, defaultStartupTimeoutMs};
    return startupTimeoutState;
}

SessionValue &GetTerminationTimeoutState() noexcept
{
    static SessionValue terminationTimeoutState{defaultTerminationTimeoutMs, defaultTerminationTimeoutMs};
    return terminationTimeoutState;
}

SessionValue &GetRootHiddenWalkLimitState() noexcept
{
    static SessionValue rootHiddenWalkLimitState{defaultRootHiddenWalkLimit, defaultRootHiddenWalkLimit};
    return rootHiddenWalkLimitState;
}

SessionValue &GetInnerExceptionWalkLimitState() noexcept
{
    static SessionValue innerExceptionWalkLimitState{defaultInnerExceptionWalkLimit, defaultInnerExceptionWalkLimit};
    return innerExceptionWalkLimitState;
}

SessionValue &GetPdbLoadPolicyState() noexcept
{
    static SessionValue pdbLoadPolicyState{defaultPdbLoadPolicy, defaultPdbLoadPolicy};
    return pdbLoadPolicyState;
}

SessionValue &GetRemoteConsolePortState() noexcept
{
    static SessionValue remoteConsolePortState{defaultRemoteConsolePort, defaultRemoteConsolePort};
    return remoteConsolePortState;
}

// Maps environment variable names to their settings (see EnvSetting). A flat array is used instead of
// a hash map: the table is small, so it needs no hashing or heap storage, and scanning it touches only
// a few cache lines.
const auto &GetEnvSettings() noexcept
{
    static const std::array envSettings{
        EnvSetting{stackTraceLimitName, &GetStackTraceLimitState(), defaultStackTraceLimit, 0,
                   maxAllowedStackTraceLimit},
        EnvSetting{dapRequestTimeoutName, &GetDapRequestTimeoutState(), defaultDapRequestTimeoutMs, 0,
                   std::numeric_limits<uint32_t>::max()},
        EnvSetting{dapRequestBodyLimitName, &GetDapRequestBodyLimitState(), defaultDapRequestBodyLimit, 0,
                   std::numeric_limits<uint32_t>::max()},
        EnvSetting{normalEvalTimeoutName, &GetNormalEvalTimeoutState(), defaultNormalEvalTimeoutMs, 0,
                   std::numeric_limits<uint32_t>::max()},
        EnvSetting{abortEvalTimeoutName, &GetAbortEvalTimeoutState(), defaultAbortEvalTimeoutMs, 0,
                   std::numeric_limits<uint32_t>::max()},
        EnvSetting{httpRequestTimeoutName, &GetHttpRequestTimeoutState(), defaultHttpRequestTimeoutMs, 0,
                   std::numeric_limits<uint32_t>::max()},
        EnvSetting{membersPerPageLimitName, &GetMembersPerPageLimitState(), defaultMembersPerPageLimit, 0,
                   std::numeric_limits<uint32_t>::max()},
        EnvSetting{startupTimeoutName, &GetStartupTimeoutState(), defaultStartupTimeoutMs, 0,
                   std::numeric_limits<uint32_t>::max()},
        EnvSetting{terminationTimeoutName, &GetTerminationTimeoutState(), defaultTerminationTimeoutMs, 0,
                   std::numeric_limits<uint32_t>::max()},
        EnvSetting{rootHiddenWalkLimitName, &GetRootHiddenWalkLimitState(), defaultRootHiddenWalkLimit, 0,
                   std::numeric_limits<uint32_t>::max()},
        EnvSetting{innerExceptionWalkLimitName, &GetInnerExceptionWalkLimitState(), defaultInnerExceptionWalkLimit, 0,
                   std::numeric_limits<uint32_t>::max()},
        EnvSetting{pdbLoadPolicyName, &GetPdbLoadPolicyState(), defaultPdbLoadPolicy, 0, maxAllowedPdbLoadPolicy},
        EnvSetting{remoteConsolePortName, &GetRemoteConsolePortState(), defaultRemoteConsolePort,
                   minAllowedRemoteConsolePort, maxAllowedRemoteConsolePort},
    };
    return envSettings;
}

bool &GetRunningViaVsDbgUIState() noexcept
{
    static bool runningViaVsDbgUIState{false};
    return runningViaVsDbgUIState;
}

bool &GetJustMyCodeState() noexcept
{
    static bool justMyCodeState{true};
    return justMyCodeState;
}

// https://docs.microsoft.com/en-us/visualstudio/debugger/navigating-through-code-with-the-debugger?view=vs-2019#BKMK_Step_into_properties_and_operators_in_managed_code
// The debugger steps over properties and operators in managed code by default. In most cases, this provides a better
// debugging experience.
bool &GetStepFilteringState() noexcept
{
    static bool stepFilteringState{true};
    return stepFilteringState;
}

bool &GetStopAtEntryState() noexcept
{
    static bool stopAtEntryState{false};
    return stopAtEntryState;
}

bool &GetSuppressJITOptimizationsState() noexcept
{
    static bool suppressJITOptimizationsState{false};
    return suppressJITOptimizationsState;
}

uint32_t &GetEvalFlagsState() noexcept
{
    static uint32_t evalFlags{evalDefaults};
    return evalFlags;
}

bool &GetLinesStartAt1State() noexcept
{
    static bool linesStartAt1{true};
    return linesStartAt1;
}

bool &GetColumnsStartAt1State() noexcept
{
    static bool columnsStartAt1{true};
    return columnsStartAt1;
}

bool &GetSupportsMemoryReferencesState() noexcept
{
    static bool supportsMemoryReferences{false};
    return supportsMemoryReferences;
}

bool &GetServerModeState() noexcept
{
    static bool serverMode{false};
    return serverMode;
}

uint32_t &GetServerPortState() noexcept
{
    static uint32_t serverPort{defaultServerPort};
    return serverPort;
}

} // unnamed namespace

// Establishes the baseline values by reading the settings from the process environment.
void Initialize()
{
    for (const EnvSetting &envSetting : GetEnvSettings())
    {
        // The names are string literals, so data() is null-terminated and can be passed to std::getenv.
        const char *pEnvVal = std::getenv(envSetting.name.data());
        if (pEnvVal == nullptr)
        {
            envSetting.pState->current = envSetting.defaultValue;
        }
        else
        {
            envSetting.pState->SetFromEnv(pEnvVal, envSetting.name, envSetting.defaultValue, envSetting.minAllowedValue,
                                          envSetting.maxAllowedValue);
        }
        envSetting.pState->initial = envSetting.pState->current;
    }
}

void Initialize(const std::map<std::string, std::string> &env)
{
    const auto &envSettings = GetEnvSettings();

    // Reset to the process environment value, then apply overrides from the request options.
    // Without the reset, a value from a previous session would persist when this session does not set the variable.
    for (const EnvSetting &envSetting : envSettings)
    {
        envSetting.pState->current = envSetting.pState->initial;
    }

    for (const auto &[envName, envVal] : env)
    {
        // Structured bindings cannot be captured by a lambda in C++17, so copy the name into a plain variable first.
        const std::string_view envNameView{envName};
        const auto findSetting =
            std::find_if(envSettings.cbegin(), envSettings.cend(),
                         [envNameView](const EnvSetting &envSetting) { return envSetting.name == envNameView; });
        if (findSetting == envSettings.cend())
        {
            continue;
        }

        findSetting->pState->SetFromEnv(envVal, findSetting->name, findSetting->defaultValue,
                                        findSetting->minAllowedValue, findSetting->maxAllowedValue);
    }
}

uint32_t GetStackTraceLimit() noexcept
{
    return GetStackTraceLimitState().current;
}

uint32_t GetDapRequestTimeoutMs() noexcept
{
    return GetDapRequestTimeoutState().current;
}

uint32_t GetDapRequestBodyLimit() noexcept
{
    return GetDapRequestBodyLimitState().current;
}

uint32_t GetNormalEvalTimeoutMs() noexcept
{
    return GetNormalEvalTimeoutState().current;
}

uint32_t GetAbortEvalTimeoutMs() noexcept
{
    return GetAbortEvalTimeoutState().current;
}

uint32_t GetHttpRequestTimeoutMs() noexcept
{
    return GetHttpRequestTimeoutState().current;
}

uint32_t GetMembersPerPageLimit() noexcept
{
    return GetMembersPerPageLimitState().current;
}

uint32_t GetStartupTimeoutMs() noexcept
{
    return GetStartupTimeoutState().current;
}

uint32_t GetTerminationTimeoutMs() noexcept
{
    return GetTerminationTimeoutState().current;
}

uint32_t GetRootHiddenWalkLimit() noexcept
{
    return GetRootHiddenWalkLimitState().current;
}

uint32_t GetInnerExceptionWalkLimit() noexcept
{
    return GetInnerExceptionWalkLimitState().current;
}

uint32_t GetPdbLoadPolicy() noexcept
{
    return GetPdbLoadPolicyState().current;
}

uint32_t GetRemoteConsolePort() noexcept
{
    return GetRemoteConsolePortState().current;
}

bool IsRunningViaVsDbgUI() noexcept
{
    return GetRunningViaVsDbgUIState();
}

void SetRunningViaVsDbgUI(bool state) noexcept
{
    GetRunningViaVsDbgUIState() = state;
}

bool GetJustMyCode() noexcept
{
    return GetJustMyCodeState();
}

void SetJustMyCode(bool state) noexcept
{
    GetJustMyCodeState() = state;
}

bool GetStepFiltering() noexcept
{
    return GetStepFilteringState();
}

void SetStepFiltering(bool state) noexcept
{
    GetStepFilteringState() = state;
}

bool GetStopAtEntry() noexcept
{
    return GetStopAtEntryState();
}

void SetStopAtEntry(bool state) noexcept
{
    GetStopAtEntryState() = state;
}

bool GetSuppressJITOptimizations() noexcept
{
    return GetSuppressJITOptimizationsState();
}

void SetSuppressJITOptimizations(bool state) noexcept
{
    GetSuppressJITOptimizationsState() = state;
}

uint32_t GetEvalFlags() noexcept
{
    return GetEvalFlagsState();
}

void SetEvalFlags(uint32_t evalFlags) noexcept
{
    GetEvalFlagsState() = evalFlags;
}

bool GetLinesStartAt1() noexcept
{
    return GetLinesStartAt1State();
}

void SetLinesStartAt1(bool state) noexcept
{
    GetLinesStartAt1State() = state;
}

bool GetColumnsStartAt1() noexcept
{
    return GetColumnsStartAt1State();
}

void SetColumnsStartAt1(bool state) noexcept
{
    GetColumnsStartAt1State() = state;
}

bool GetSupportsMemoryReferences() noexcept
{
    return GetSupportsMemoryReferencesState();
}

void SetSupportsMemoryReferences(bool state) noexcept
{
    GetSupportsMemoryReferencesState() = state;
}

bool IsServerMode() noexcept
{
    return GetServerModeState();
}

void SetServerMode(bool state) noexcept
{
    GetServerModeState() = state;
}

uint32_t GetServerPort() noexcept
{
    return GetServerPortState();
}

void SetServerPort(uint32_t port) noexcept
{
    GetServerPortState() = port;
}

} // namespace DNCDbg::Config
