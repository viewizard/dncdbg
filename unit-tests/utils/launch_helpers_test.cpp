// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Launch preparation of the debuggee process (src/utils/launch_helpers.cpp): the command line that dbgshim's
// CreateProcessForLaunch() receives, the DOTNET_DiagnosticPorts value normalization and the environment block of the
// debuggee process.
//
// The environment block is built from the environment of the test process, so the tests of the environment block add
// their own variables to the environment of the test process and restore the diagnostic port variables, which the
// debugger adjusts. The tests collect the messages that the debugger reports for the adjusted environment through the
// reporter callback of PrepareSystemEnvironmentArg().

#include "utils/launch_helpers.h"
#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <gtest/gtest.h>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

namespace LaunchHelpers = DNCDbg::LaunchHelpers;

// The executable path of the command line tests. The command line is built and checked as a string, so the path is
// never passed to the OS loader and does not need to be an executable.
constexpr const char *pExecPath = "/usr/share/dotnet/dotnet";

// The quoted executable path that the command line tests expect in the built command line.
constexpr const char *pQuotedExecPath = "\"/usr/share/dotnet/dotnet\"";

// The names of the environment variables that the debugger adjusts before the debuggee process is created.
constexpr const char *pDiagnosticPortSuspendEnv = "DOTNET_DefaultDiagnosticPortSuspend";
constexpr const char *pDiagnosticPortsEnv = "DOTNET_DiagnosticPorts";

// The variables that the environment block tests add to the environment of the test process. The names are specific
// to the tests, so they do not collide with the environment of the test runner.
constexpr const char *pOverrideEnv = "DNCDBG_UNITTEST_LAUNCH_OVERRIDE_ENV";
constexpr const char *pClientOnlyEnv = "DNCDBG_UNITTEST_LAUNCH_CLIENT_ENV";

// The size of the terminating empty entry of an environment block: the block is a list of null-terminated entries that
// ends with an extra null character.
constexpr size_t envBlockTerminatorSize = 1;

// The DOTNET_DiagnosticPorts values of the tests: a value with the suspend policy that the debugger replaces, and the
// value with the `nosuspend` policy that the debugger reports instead.
constexpr const char *pSuspendPortsValue = "/diag/port.sock,suspend";
constexpr const char *pNoSuspendPortsValue = "/diag/port.sock,nosuspend";

// The output texts that the debugger reports for the adjusted environment variables.
constexpr const char *pDiagnosticPortSuspendSkippedMessage =
    "Environment variable DOTNET_DefaultDiagnosticPortSuspend skipped.\n";
constexpr const char *pDiagnosticPortsAdjustedMessage =
    "Environment variable DOTNET_DiagnosticPorts value adjusted to '/diag/port.sock,nosuspend'.\n";

// Sets the environment variable `pName` in the test process.
void SetEnvVar(const char *pName, const std::string &value)
{
#ifdef _WIN32
    ASSERT_EQ(_putenv_s(pName, value.c_str()), 0);
#else
    ASSERT_EQ(setenv(pName, value.c_str(), 1), 0);
#endif
}

// Removes the environment variable `pName` from the test process.
void UnsetEnvVar(const char *pName)
{
#ifdef _WIN32
    ASSERT_EQ(_putenv_s(pName, ""), 0);
#else
    ASSERT_EQ(unsetenv(pName), 0);
#endif
}

// Returns the value of the environment variable `pName` of the test process, if the variable is set.
[[nodiscard]] std::optional<std::string> GetEnvVar(const char *pName)
{
    const char *const pValue = std::getenv(pName);
    if (pValue == nullptr)
    {
        return std::nullopt;
    }

    return std::string{pValue};
}

// Restores the environment variable `pName` to its saved value, or removes the variable when it was not set.
void RestoreEnvVar(const char *pName, const std::optional<std::string> &savedValue)
{
    if (savedValue.has_value())
    {
        SetEnvVar(pName, *savedValue);
        return;
    }

    UnsetEnvVar(pName);
}

// Checks that the environment variable `pName` of the test process is set to the given value.
void ExpectEnvVar(const char *pName, const std::string &expectedValue)
{
    const std::optional<std::string> value = GetEnvVar(pName);
    ASSERT_TRUE(value.has_value()) << pName << " is not set";
    EXPECT_EQ(*value, expectedValue) << pName;
}

// Checks that the environment variable `pName` is not set in the test process.
void ExpectNoEnvVar(const char *pName)
{
    EXPECT_FALSE(GetEnvVar(pName).has_value()) << pName << " is set";
}

// One entry of an environment block: the variable name and its value.
using EnvEntry = std::pair<std::string, std::string>;

// Splits the environment block into its entries. The tests fail when the block is not terminated by the extra null
// character or has data after the terminating null character.
[[nodiscard]] std::vector<EnvEntry> ParseEnvBlock(const std::vector<char> &envBlock)
{
    if (envBlock.empty())
    {
        ADD_FAILURE() << "The environment block is empty";
        return {};
    }

    const std::string_view block{envBlock.data(), envBlock.size()};
    std::vector<EnvEntry> entries;
    size_t entryBegin = 0;
    while (entryBegin < block.size())
    {
        const size_t entryEnd = block.find('\0', entryBegin);
        if (entryEnd == std::string_view::npos)
        {
            ADD_FAILURE() << "The environment block is not terminated";
            break;
        }

        // The block ends with an empty entry, which is the extra null character that terminates the block.
        if (entryEnd == entryBegin)
        {
            EXPECT_EQ(entryEnd + 1, block.size())
                << "The environment block has data after the terminating null character";
            break;
        }

        const std::string_view entry = block.substr(entryBegin, entryEnd - entryBegin);
        const size_t separatorPos = entry.find('=');
        if (separatorPos == std::string_view::npos)
        {
            ADD_FAILURE() << "The environment entry has no '=' separator: " << entry;
        }
        else
        {
            entries.emplace_back(std::string{entry.substr(0, separatorPos)},
                                 std::string{entry.substr(separatorPos + 1)});
        }

        entryBegin = entryEnd + 1;
    }

    return entries;
}

// Returns the values of every entry of the block with the given variable name, in the order the block lists them. The
// tests compare the result with a single value, which also checks that the block lists the variable once.
[[nodiscard]] std::vector<std::string> GetEnvValues(const std::vector<EnvEntry> &entries, std::string_view name)
{
    std::vector<std::string> values;
    for (const EnvEntry &entry : entries)
    {
        if (entry.first == name)
        {
            values.push_back(entry.second);
        }
    }

    return values;
}

// Builds the environment block for the given environment of the client, collects the messages of the adjusted
// environment in `messages` and returns the entries of the block.
[[nodiscard]] std::vector<EnvEntry> MakeEnvBlock(const std::map<std::string, std::string> &env,
                                                 std::vector<std::string> &messages)
{
    std::vector<char> envBlock;
    LaunchHelpers::PrepareSystemEnvironmentArg(env, envBlock, [&messages](const std::string &message)
    { messages.push_back(message); });
    return ParseEnvBlock(envBlock);
}

// -----------------------------------------------------------------------------
// Command line
// -----------------------------------------------------------------------------

// A process without arguments receives only the quoted executable path.
TEST(LaunchCommandLineTest, QuotesExecutablePath)
{
    EXPECT_EQ(LaunchHelpers::BuildCommandLine(pExecPath, {}), pQuotedExecPath);
}

// An argument is wrapped in quotes, so a path with spaces stays one argument.
TEST(LaunchCommandLineTest, QuotesArguments)
{
    EXPECT_EQ(LaunchHelpers::BuildCommandLine(pExecPath, {"--roll-forward", "Program Files"}),
              std::string{pQuotedExecPath} + " \"--roll-forward\" \"Program Files\"");
}

// An empty argument is passed as an empty quoted argument, so the debuggee receives every argument of the client.
TEST(LaunchCommandLineTest, PassesEmptyArgumentAsEmptyQuotedArgument)
{
    EXPECT_EQ(LaunchHelpers::BuildCommandLine(pExecPath, {"", "app.dll", ""}),
              std::string{pQuotedExecPath} + " \"\" \"app.dll\" \"\"");
}

// An argument that ends with a backslash is not wrapped in quotes, since dbgshim would treat the trailing backslash
// as an escape character of the closing quote. The argument has no spaces in this case, so it is passed unquoted.
TEST(LaunchCommandLineTest, DoesNotQuoteArgumentWithTrailingBackslash)
{
    EXPECT_EQ(LaunchHelpers::BuildCommandLine(pExecPath, {R"(C:\dir\)"}), std::string{pQuotedExecPath} + R"( C:\dir\)");
}

// An argument that ends with a backslash and contains a space cannot be passed to dbgshim without quoting, since the
// space would split the argument: on Windows the trailing backslash is escaped, and on the other platforms dbgshim
// cannot pass the argument at all, so it is dropped and reported.
TEST(LaunchCommandLineTest, HandlesArgumentWithSpaceAndTrailingBackslash)
{
    const std::string argWithSpace = R"(C:\dir with space\)";

#ifdef _WIN32
    // The trailing backslash of the argument is escaped, so it does not escape the closing quote.
    EXPECT_EQ(LaunchHelpers::BuildCommandLine(pExecPath, {argWithSpace}),
              std::string{pQuotedExecPath} + " \"C:\\dir with space\\\\\"");
#else
    // The argument is dropped, while the rest of the arguments are kept.
    EXPECT_EQ(LaunchHelpers::BuildCommandLine(pExecPath, {argWithSpace, "app.dll"}),
              std::string{pQuotedExecPath} + " \"app.dll\"");
#endif
}

// Every argument of the client is appended in the order the client passed it, whichever way it is quoted.
TEST(LaunchCommandLineTest, AppendsEveryArgumentInOrder)
{
    EXPECT_EQ(LaunchHelpers::BuildCommandLine(pExecPath, {"exec", R"(C:\dir\)", "app.dll", "--opt value", ""}),
              std::string{pQuotedExecPath} + " \"exec\" C:\\dir\\ \"app.dll\" \"--opt value\" \"\"");
}

// -----------------------------------------------------------------------------
// DOTNET_DiagnosticPorts value
// -----------------------------------------------------------------------------

// The name of a test case, the DOTNET_DiagnosticPorts value of the case and the value that the debugger reports for it.
struct AdjustPortsCase
{
    const char *pName;
    std::string_view value;
    std::string_view expected;
};

class AdjustDiagnosticPortsValueTest : public ::testing::TestWithParam<AdjustPortsCase>
{
};

// The debugger replaces the suspend policy of every port spec with `nosuspend` and adds the policy to the port specs
// that do not define it, so the diagnostic part of the runtime cannot suspend the debuggee process at launch.
TEST_P(AdjustDiagnosticPortsValueTest, NormalizesSuspendPolicy)
{
    const AdjustPortsCase &testCase = GetParam();
    EXPECT_EQ(LaunchHelpers::AdjustDiagnosticPortsValue(testCase.value), testCase.expected);
}

INSTANTIATE_TEST_SUITE_P(
    AdjustPortsCases, AdjustDiagnosticPortsValueTest,
    ::testing::Values(
        AdjustPortsCase{"EmptyValue", "", ""},
        AdjustPortsCase{"PortWithoutPolicy", "/diag/port.sock", "/diag/port.sock,nosuspend"},
        AdjustPortsCase{"SuspendPolicy", "/diag/port.sock,suspend", "/diag/port.sock,nosuspend"},
        AdjustPortsCase{"NoSuspendPolicy", "/diag/port.sock,nosuspend", "/diag/port.sock,nosuspend"},
        AdjustPortsCase{"SuspendPolicyInUpperCase", "/diag/port.sock,SUSPEND", "/diag/port.sock,nosuspend"},
        AdjustPortsCase{"NoSuspendPolicyInMixedCase", "/diag/port.sock,NoSuspend", "/diag/port.sock,NoSuspend"},
        AdjustPortsCase{"SharedMemoryAfterSuspendPolicy", "/diag/port.sock,suspend,shared",
                        "/diag/port.sock,nosuspend,shared"},
        AdjustPortsCase{"SharedMemoryAfterNoSuspendPolicy", "/diag/port.sock,nosuspend,shared",
                        "/diag/port.sock,nosuspend,shared"},
        AdjustPortsCase{"SharedMemoryWithoutPolicy", "/diag/port.sock,shared", "/diag/port.sock,shared,nosuspend"},
        AdjustPortsCase{"SuspendPolicyInLastField", "/diag/port.sock,shared,suspend",
                        "/diag/port.sock,shared,nosuspend"},
        AdjustPortsCase{"WindowsPipeAddress", R"(\\.\pipe\diag,suspend)", R"(\\.\pipe\diag,nosuspend)"},
        AdjustPortsCase{"SeveralPorts", "/first,suspend;/second", "/first,nosuspend;/second,nosuspend"},
        AdjustPortsCase{"TrailingSeparator", "/diag/port.sock;", "/diag/port.sock,nosuspend"},
        AdjustPortsCase{"LeadingSeparator", ";/diag/port.sock", "/diag/port.sock,nosuspend"},
        AdjustPortsCase{"RepeatedSeparator", "/first;;/second", "/first,nosuspend;/second,nosuspend"},
        AdjustPortsCase{"OnlySeparators", ";;", ""}),
    [](const ::testing::TestParamInfo<AdjustPortsCase> &info) { return info.param.pName; });

// -----------------------------------------------------------------------------
// Environment block
// -----------------------------------------------------------------------------

// Fixture of the environment block tests. The environment block is built from the environment of the test process,
// so the fixture saves the values of the diagnostic port variables and restores them, and collects the messages that
// the debugger reports for the adjusted environment.
class LaunchEnvironmentTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        m_diagnosticPortSuspend = GetEnvVar(pDiagnosticPortSuspendEnv);
        m_diagnosticPorts = GetEnvVar(pDiagnosticPortsEnv);
        UnsetEnvVar(pDiagnosticPortSuspendEnv);
        UnsetEnvVar(pDiagnosticPortsEnv);
        UnsetEnvVar(pOverrideEnv);
        UnsetEnvVar(pClientOnlyEnv);
    }

    void TearDown() override
    {
        RestoreEnvVar(pDiagnosticPortSuspendEnv, m_diagnosticPortSuspend);
        RestoreEnvVar(pDiagnosticPortsEnv, m_diagnosticPorts);
        UnsetEnvVar(pOverrideEnv);
        UnsetEnvVar(pClientOnlyEnv);
    }

    // Builds the environment block for the given environment of the client and returns its entries. The messages that
    // the debugger reports for the adjusted environment are collected for TakeMessages().
    [[nodiscard]] std::vector<EnvEntry> BuildEnvBlock(const std::map<std::string, std::string> &env)
    {
        return MakeEnvBlock(env, m_messages);
    }

    // Returns the messages that the debugger reported for the adjusted environment since the previous call.
    [[nodiscard]] std::vector<std::string> TakeMessages()
    {
        std::vector<std::string> messages;
        messages.swap(m_messages);
        return messages;
    }

    // Checks that the debugger reported no message for the adjusted environment since the previous call.
    void ExpectNoMessages()
    {
        const std::vector<std::string> messages = TakeMessages();
        EXPECT_TRUE(messages.empty()) << messages.size() << " message(s) reported";
    }

  private:

    // The messages that the debugger reported for the adjusted environment, in the order the debugger reported them.
    std::vector<std::string> m_messages;

    // The values of the diagnostic port variables of the test process, which the fixture restores.
    std::optional<std::string> m_diagnosticPortSuspend;
    std::optional<std::string> m_diagnosticPorts;
};

// The block contains the environment of the debugger process, so the debuggee starts with the same variables.
TEST_F(LaunchEnvironmentTest, KeepsSystemEnvironment)
{
    SetEnvVar(pOverrideEnv, "system");

    const std::vector<EnvEntry> entries = BuildEnvBlock({});

    EXPECT_EQ(GetEnvValues(entries, pOverrideEnv), std::vector<std::string>{"system"});
    ExpectNoMessages();
}

// A value of the client overrides the variable of the same name in the environment of the debugger process, and the
// block lists the variable once.
TEST_F(LaunchEnvironmentTest, ClientValueOverridesSystemValue)
{
    SetEnvVar(pOverrideEnv, "system");

    const std::vector<EnvEntry> entries = BuildEnvBlock({{pOverrideEnv, "client"}});

    EXPECT_EQ(GetEnvValues(entries, pOverrideEnv), std::vector<std::string>{"client"});
    // The environment of the debugger process keeps its own value.
    ExpectEnvVar(pOverrideEnv, "system");
    ExpectNoMessages();
}

// A variable that is not part of the environment of the debugger process is appended to the block, while the
// environment of the debugger process stays unchanged.
TEST_F(LaunchEnvironmentTest, ClientValueIsAppended)
{
    const std::vector<EnvEntry> entries = BuildEnvBlock({{pClientOnlyEnv, "client"}});

    EXPECT_EQ(GetEnvValues(entries, pClientOnlyEnv), std::vector<std::string>{"client"});
    ExpectNoEnvVar(pClientOnlyEnv);
    ExpectNoMessages();
}

// The DOTNET_DefaultDiagnosticPortSuspend variable suspends the debuggee process at an early launch stage, so the
// debugger drops the variable from the block and from the environment of the debugger process, and reports it.
TEST_F(LaunchEnvironmentTest, SkipsDiagnosticPortSuspendVariable)
{
    SetEnvVar(pDiagnosticPortSuspendEnv, "1");

    const std::vector<EnvEntry> entries = BuildEnvBlock({});

    EXPECT_TRUE(GetEnvValues(entries, pDiagnosticPortSuspendEnv).empty());
    ExpectNoEnvVar(pDiagnosticPortSuspendEnv);
    EXPECT_EQ(TakeMessages(), std::vector<std::string>{pDiagnosticPortSuspendSkippedMessage});
}

// A DOTNET_DefaultDiagnosticPortSuspend variable of the client is dropped in the same way as the variable of the
// debugger process.
TEST_F(LaunchEnvironmentTest, SkipsClientDiagnosticPortSuspendVariable)
{
    const std::vector<EnvEntry> entries = BuildEnvBlock({{pDiagnosticPortSuspendEnv, "1"}});

    EXPECT_TRUE(GetEnvValues(entries, pDiagnosticPortSuspendEnv).empty());
    ExpectNoEnvVar(pDiagnosticPortSuspendEnv);
    EXPECT_EQ(TakeMessages(), std::vector<std::string>{pDiagnosticPortSuspendSkippedMessage});
}

// A DOTNET_DiagnosticPorts value with the suspend policy is replaced with the same value with the `nosuspend`
// policy in the block and in the environment of the debugger process, and the replacement is reported.
TEST_F(LaunchEnvironmentTest, AdjustsDiagnosticPortsValue)
{
    SetEnvVar(pDiagnosticPortsEnv, pSuspendPortsValue);

    const std::vector<EnvEntry> entries = BuildEnvBlock({});

    EXPECT_EQ(GetEnvValues(entries, pDiagnosticPortsEnv), std::vector<std::string>{pNoSuspendPortsValue});
    ExpectEnvVar(pDiagnosticPortsEnv, pNoSuspendPortsValue);
    EXPECT_EQ(TakeMessages(), std::vector<std::string>{pDiagnosticPortsAdjustedMessage});
}

// A DOTNET_DiagnosticPorts value that needs no adjustment is kept as is, so nothing is reported.
TEST_F(LaunchEnvironmentTest, KeepsDiagnosticPortsValueWithoutSuspend)
{
    SetEnvVar(pDiagnosticPortsEnv, pNoSuspendPortsValue);

    const std::vector<EnvEntry> entries = BuildEnvBlock({});

    EXPECT_EQ(GetEnvValues(entries, pDiagnosticPortsEnv), std::vector<std::string>{pNoSuspendPortsValue});
    ExpectEnvVar(pDiagnosticPortsEnv, pNoSuspendPortsValue);
    ExpectNoMessages();
}

// A DOTNET_DiagnosticPorts value of the client is normalized in the same way as the value of the debugger process,
// and the normalized value is applied to the environment of the debugger process.
TEST_F(LaunchEnvironmentTest, AdjustsClientDiagnosticPortsValue)
{
    const std::vector<EnvEntry> entries = BuildEnvBlock({{pDiagnosticPortsEnv, pSuspendPortsValue}});

    EXPECT_EQ(GetEnvValues(entries, pDiagnosticPortsEnv), std::vector<std::string>{pNoSuspendPortsValue});
    ExpectEnvVar(pDiagnosticPortsEnv, pNoSuspendPortsValue);
    EXPECT_EQ(TakeMessages(), std::vector<std::string>{pDiagnosticPortsAdjustedMessage});
}

// The DOTNET_DiagnosticPorts value of the client replaces the variable of the debugger process, and the block lists
// the variable once with the normalized value of the client.
TEST_F(LaunchEnvironmentTest, ClientDiagnosticPortsValueOverridesSystemValue)
{
    SetEnvVar(pDiagnosticPortsEnv, pNoSuspendPortsValue);

    const std::vector<EnvEntry> entries = BuildEnvBlock({{pDiagnosticPortsEnv, pSuspendPortsValue}});

    EXPECT_EQ(GetEnvValues(entries, pDiagnosticPortsEnv), std::vector<std::string>{pNoSuspendPortsValue});
    ExpectEnvVar(pDiagnosticPortsEnv, pNoSuspendPortsValue);
    EXPECT_EQ(TakeMessages(), std::vector<std::string>{pDiagnosticPortsAdjustedMessage});
}

// Both diagnostic port variables are dropped and adjusted in the same block, and the debugger reports both of them.
// The order of the variables in the environment of the process is not defined, so the messages are checked without an
// order.
TEST_F(LaunchEnvironmentTest, ReportsBothDiagnosticPortVariables)
{
    SetEnvVar(pDiagnosticPortSuspendEnv, "1");
    SetEnvVar(pDiagnosticPortsEnv, pSuspendPortsValue);

    const std::vector<EnvEntry> entries = BuildEnvBlock({});

    EXPECT_TRUE(GetEnvValues(entries, pDiagnosticPortSuspendEnv).empty());
    EXPECT_EQ(GetEnvValues(entries, pDiagnosticPortsEnv), std::vector<std::string>{pNoSuspendPortsValue});

    const std::vector<std::string> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 2U);
    EXPECT_EQ(std::count(messages.cbegin(), messages.cend(), pDiagnosticPortSuspendSkippedMessage), 1);
    EXPECT_EQ(std::count(messages.cbegin(), messages.cend(), pDiagnosticPortsAdjustedMessage), 1);
}

// The block is a list of null-terminated entries that ends with an extra null character, as the environment block of
// a process requires.
TEST_F(LaunchEnvironmentTest, BlockIsTerminatedByExtraNullCharacter)
{
    std::vector<char> envBlock;
    LaunchHelpers::PrepareSystemEnvironmentArg({}, envBlock, [](const std::string &) {});

    ASSERT_GT(envBlock.size(), envBlockTerminatorSize);
    EXPECT_EQ(envBlock.at(envBlock.size() - envBlockTerminatorSize - 1), '\0');
    EXPECT_EQ(envBlock.back(), '\0');
}

} // unnamed namespace
