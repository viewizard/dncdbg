// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Command-line handling of the debugger entry point (src/main.cpp, see src/main.h).
// The test executable compiles src/main.cpp with DNCDBG_NO_MAIN, so the tests run the real
// parser and informational output functions without linking the debugger implementation.

#include "buildinfo.h"
#include "main.h"
#include <array>
#include <gtest/gtest.h>
#include <initializer_list>
#include <sstream>
#include <utility>

namespace
{

using DNCDbg::Config::defaultServerPort;
using DNCDbg::Main::Action;
using DNCDbg::Main::maxAllowedServerPort;
using DNCDbg::Main::minAllowedServerPort;
using DNCDbg::Main::ParseCommandLine;
using DNCDbg::Main::ParseResult;
using DNCDbg::Main::PrintBuildinfo;
using DNCDbg::Main::PrintHelp;
using DNCDbg::Main::PrintVersion;

ParseResult Parse(std::initializer_list<std::string_view> args)
{
    return ParseCommandLine(std::vector<std::string_view>(args));
}

// ---------------------------------------------------------------------------
// Defaults
// ---------------------------------------------------------------------------

TEST(MainCommandLineTest, EmptyArgumentsUseDefaults)
{
    const ParseResult result = Parse({});

    ASSERT_TRUE(result.Success());
    EXPECT_EQ(result.context.action, Action::Run);
    EXPECT_FALSE(result.context.protocolLogFilePath.has_value());
    EXPECT_FALSE(result.context.logFilePath.has_value());
    EXPECT_FALSE(result.context.logLevel.has_value());
    EXPECT_FALSE(result.context.runningViaVsDbgUI);
    EXPECT_FALSE(result.context.serverMode);
    EXPECT_EQ(result.context.serverPort, defaultServerPort);
}

TEST(MainCommandLineTest, DefaultServerPortMatchesDocumentation)
{
    EXPECT_EQ(minAllowedServerPort, 1U);
    EXPECT_EQ(maxAllowedServerPort, 65535U);
    EXPECT_EQ(defaultServerPort, 4711U);
}

// ---------------------------------------------------------------------------
// Informational options
// ---------------------------------------------------------------------------

TEST(MainCommandLineTest, HelpOptionRequestsHelp)
{
    const ParseResult result = Parse({"--help"});

    ASSERT_TRUE(result.Success());
    EXPECT_EQ(result.context.action, Action::Help);
}

TEST(MainCommandLineTest, BuildinfoOptionRequestsBuildInfo)
{
    const ParseResult result = Parse({"--buildinfo"});

    ASSERT_TRUE(result.Success());
    EXPECT_EQ(result.context.action, Action::BuildInfo);
}

TEST(MainCommandLineTest, VersionOptionRequestsVersion)
{
    const ParseResult result = Parse({"--version"});

    ASSERT_TRUE(result.Success());
    EXPECT_EQ(result.context.action, Action::Version);
}

TEST(MainCommandLineTest, FirstInformationalOptionWins)
{
    const ParseResult helpFirst = Parse({"--help", "--version", "--buildinfo"});
    ASSERT_TRUE(helpFirst.Success());
    EXPECT_EQ(helpFirst.context.action, Action::Help);

    const ParseResult buildinfoFirst = Parse({"--buildinfo", "--help"});
    ASSERT_TRUE(buildinfoFirst.Success());
    EXPECT_EQ(buildinfoFirst.context.action, Action::BuildInfo);

    const ParseResult versionFirst = Parse({"--version", "--help"});
    ASSERT_TRUE(versionFirst.Success());
    EXPECT_EQ(versionFirst.context.action, Action::Version);
}

TEST(MainCommandLineTest, InformationalOptionsStillProcessFollowingOptions)
{
    const ParseResult result = Parse({"--version", "--server=5000", "--interpreter=vscode"});

    ASSERT_TRUE(result.Success());
    EXPECT_EQ(result.context.action, Action::Version);
    EXPECT_TRUE(result.context.serverMode);
    EXPECT_EQ(result.context.serverPort, 5000U);
    EXPECT_TRUE(result.context.runningViaVsDbgUI);
}

TEST(MainCommandLineTest, InvalidOptionIsReportedAfterInformationalOption)
{
    const ParseResult result = Parse({"--help", "--unknown"});

    ASSERT_FALSE(result.Success());
    EXPECT_EQ(result.errorMessage, "Unknown option --unknown");
}

TEST(MainCommandLineTest, InvalidOptionIsReportedBeforeInformationalOption)
{
    const ParseResult result = Parse({"--unknown", "--help"});

    ASSERT_FALSE(result.Success());
    EXPECT_EQ(result.errorMessage, "Unknown option --unknown");
}

TEST(MainCommandLineTest, InvalidServerPortIsReportedAfterInformationalOption)
{
    const ParseResult result = Parse({"--version", "--server=0"});

    ASSERT_FALSE(result.Success());
    EXPECT_EQ(result.errorMessage, "server port 0 is out of range (1-65535).");
}

TEST(MainCommandLineTest, InvalidServerPortIsReportedBeforeInformationalOption)
{
    const ParseResult result = Parse({"--server=0", "--version"});

    ASSERT_FALSE(result.Success());
    EXPECT_EQ(result.errorMessage, "server port 0 is out of range (1-65535).");
}

// ---------------------------------------------------------------------------
// Server mode
// ---------------------------------------------------------------------------

TEST(MainCommandLineServerTest, ServerOptionEnablesServerModeWithDefaultPort)
{
    const ParseResult result = Parse({"--server"});

    ASSERT_TRUE(result.Success());
    EXPECT_TRUE(result.context.serverMode);
    EXPECT_EQ(result.context.serverPort, defaultServerPort);
}

TEST(MainCommandLineServerTest, ServerPortOptionEnablesServerMode)
{
    const ParseResult result = Parse({"--server=5000"});

    ASSERT_TRUE(result.Success());
    EXPECT_TRUE(result.context.serverMode);
    EXPECT_EQ(result.context.serverPort, 5000U);
}

TEST(MainCommandLineServerTest, AcceptsAllValidPorts)
{
    constexpr std::array<std::pair<std::string_view, uint32_t>, 6> cases{{
        {"--server=1", 1U},
        {"--server=80", 80U},
        {"--server=4711", 4711U},
        {"--server=5000", 5000U},
        {"--server=65535", 65535U},
        {"--server=0005000", 5000U},
    }};

    for (const auto &[arg, expectedPort] : cases)
    {
        SCOPED_TRACE(std::string(arg));
        const ParseResult result = Parse({arg});
        ASSERT_TRUE(result.Success());
        EXPECT_TRUE(result.context.serverMode);
        EXPECT_EQ(result.context.serverPort, expectedPort);
    }
}

TEST(MainCommandLineServerTest, RejectsMalformedPortNumbers)
{
    constexpr std::array<std::string_view, 13> portTexts{
        "", "abc", "12x", "1 2", " 1", "1 ", "-1", "+1", "0x10", "1.5", "4294967296", "99999999999999999999", "="};

    for (const std::string_view portText : portTexts)
    {
        const std::string arg = "--server=" + std::string(portText);
        SCOPED_TRACE(arg);
        const ParseResult result = Parse({arg});
        ASSERT_FALSE(result.Success());
        const std::string expectedError = "failed to parse '" + std::string(portText) + "' as a server port number.";
        EXPECT_EQ(result.errorMessage, expectedError);
        EXPECT_FALSE(result.context.serverMode);
        EXPECT_EQ(result.context.serverPort, defaultServerPort);
    }
}

TEST(MainCommandLineServerTest, RejectsOutOfRangePortNumbers)
{
    constexpr std::array<std::pair<std::string_view, uint32_t>, 4> cases{{
        {"--server=0", 0U},
        {"--server=65536", 65536U},
        {"--server=4294967295", 4294967295U},
        {"--server=000070000", 70000U},
    }};

    for (const auto &[arg, port] : cases)
    {
        SCOPED_TRACE(std::string(arg));
        const ParseResult result = Parse({arg});
        ASSERT_FALSE(result.Success());
        const std::string expectedError = "server port " + std::to_string(port) + " is out of range (1-65535).";
        EXPECT_EQ(result.errorMessage, expectedError);
        EXPECT_FALSE(result.context.serverMode);
        EXPECT_EQ(result.context.serverPort, defaultServerPort);
    }
}

TEST(MainCommandLineServerTest, ServerOptionAfterPortResetsToDefaultPort)
{
    const ParseResult result = Parse({"--server=5000", "--server"});

    ASSERT_TRUE(result.Success());
    EXPECT_TRUE(result.context.serverMode);
    EXPECT_EQ(result.context.serverPort, defaultServerPort);
}

TEST(MainCommandLineServerTest, ServerPortOptionAfterServerOverridesDefaultPort)
{
    const ParseResult result = Parse({"--server", "--server=5000"});

    ASSERT_TRUE(result.Success());
    EXPECT_TRUE(result.context.serverMode);
    EXPECT_EQ(result.context.serverPort, 5000U);
}

TEST(MainCommandLineServerTest, LastServerPortOptionWins)
{
    const ParseResult result = Parse({"--server=5000", "--server=6000"});

    ASSERT_TRUE(result.Success());
    EXPECT_TRUE(result.context.serverMode);
    EXPECT_EQ(result.context.serverPort, 6000U);
}

TEST(MainCommandLineServerTest, InvalidPortAfterServerOptionReportsError)
{
    const ParseResult result = Parse({"--server", "--server=0"});

    ASSERT_FALSE(result.Success());
    EXPECT_EQ(result.errorMessage, "server port 0 is out of range (1-65535).");
}

TEST(MainCommandLineServerTest, SeparatePortArgumentIsReportedAsUnknownOption)
{
    const ParseResult result = Parse({"--server", "5000"});

    ASSERT_FALSE(result.Success());
    EXPECT_EQ(result.errorMessage, "Unknown option 5000");
}

// ---------------------------------------------------------------------------
// Logging options
// ---------------------------------------------------------------------------

TEST(MainCommandLineLogTest, LogOptionStoresFilePath)
{
    const ParseResult result = Parse({"--log=/tmp/dncdbg.log"});

    ASSERT_TRUE(result.Success());
    ASSERT_TRUE(result.context.logFilePath.has_value());
    EXPECT_EQ(*result.context.logFilePath, "/tmp/dncdbg.log");
    EXPECT_FALSE(result.context.protocolLogFilePath.has_value());
    EXPECT_FALSE(result.context.logLevel.has_value());
}

TEST(MainCommandLineLogTest, LogOptionWithoutValueStoresEmptyPath)
{
    const ParseResult result = Parse({"--log="});

    ASSERT_TRUE(result.Success());
    ASSERT_TRUE(result.context.logFilePath.has_value());
    EXPECT_TRUE(result.context.logFilePath->empty());
}

TEST(MainCommandLineLogTest, LogFilePathCanContainEqualsAndSpaces)
{
    const ParseResult result = Parse({"--log=/tmp/a=b c.log"});

    ASSERT_TRUE(result.Success());
    ASSERT_TRUE(result.context.logFilePath.has_value());
    EXPECT_EQ(*result.context.logFilePath, "/tmp/a=b c.log");
}

TEST(MainCommandLineLogTest, ProtocolLogOptionStoresFilePath)
{
    const ParseResult result = Parse({"--logProtocol=/tmp/dncdbg_protocol.log"});

    ASSERT_TRUE(result.Success());
    ASSERT_TRUE(result.context.protocolLogFilePath.has_value());
    EXPECT_EQ(*result.context.protocolLogFilePath, "/tmp/dncdbg_protocol.log");
    EXPECT_FALSE(result.context.logFilePath.has_value());
}

TEST(MainCommandLineLogTest, ProtocolLogOptionIsNotParsedAsLogOption)
{
    const ParseResult result = Parse({"--logProtocol=proto.log"});

    ASSERT_TRUE(result.Success());
    ASSERT_TRUE(result.context.protocolLogFilePath.has_value());
    EXPECT_EQ(*result.context.protocolLogFilePath, "proto.log");
    EXPECT_FALSE(result.context.logFilePath.has_value());
}

TEST(MainCommandLineLogTest, ProtocolLogOptionWithoutValueStoresEmptyPath)
{
    const ParseResult result = Parse({"--logProtocol="});

    ASSERT_TRUE(result.Success());
    ASSERT_TRUE(result.context.protocolLogFilePath.has_value());
    EXPECT_TRUE(result.context.protocolLogFilePath->empty());
}

TEST(MainCommandLineLogTest, LogLevelOptionStoresLevelName)
{
    const ParseResult result = Parse({"--loglevel=WARNING"});

    ASSERT_TRUE(result.Success());
    ASSERT_TRUE(result.context.logLevel.has_value());
    EXPECT_EQ(*result.context.logLevel, "WARNING");
}

TEST(MainCommandLineLogTest, LogLevelOptionStoresNumericLevel)
{
    const ParseResult result = Parse({"--loglevel=2"});

    ASSERT_TRUE(result.Success());
    ASSERT_TRUE(result.context.logLevel.has_value());
    EXPECT_EQ(*result.context.logLevel, "2");
}

TEST(MainCommandLineLogTest, LogLevelOptionWithoutValueStoresEmptyLevel)
{
    const ParseResult result = Parse({"--loglevel="});

    ASSERT_TRUE(result.Success());
    ASSERT_TRUE(result.context.logLevel.has_value());
    EXPECT_TRUE(result.context.logLevel->empty());
}

TEST(MainCommandLineLogTest, LastRepeatedLogOptionWins)
{
    const ParseResult result = Parse({"--log=first.log", "--log=second.log"});

    ASSERT_TRUE(result.Success());
    ASSERT_TRUE(result.context.logFilePath.has_value());
    EXPECT_EQ(*result.context.logFilePath, "second.log");
}

TEST(MainCommandLineLogTest, LastRepeatedProtocolLogOptionWins)
{
    const ParseResult result = Parse({"--logProtocol=first.log", "--logProtocol=second.log"});

    ASSERT_TRUE(result.Success());
    ASSERT_TRUE(result.context.protocolLogFilePath.has_value());
    EXPECT_EQ(*result.context.protocolLogFilePath, "second.log");
}

TEST(MainCommandLineLogTest, LastRepeatedLogLevelOptionWins)
{
    const ParseResult result = Parse({"--loglevel=ERROR", "--loglevel=DEBUG"});

    ASSERT_TRUE(result.Success());
    ASSERT_TRUE(result.context.logLevel.has_value());
    EXPECT_EQ(*result.context.logLevel, "DEBUG");
}

// ---------------------------------------------------------------------------
// VS Code interpreter option
// ---------------------------------------------------------------------------

TEST(MainCommandLineTest, InterpreterVsCodeEnablesVsDbgUi)
{
    const ParseResult result = Parse({"--interpreter=vscode"});

    ASSERT_TRUE(result.Success());
    EXPECT_EQ(result.context.action, Action::Run);
    EXPECT_TRUE(result.context.runningViaVsDbgUI);
    EXPECT_FALSE(result.context.serverMode);
}

// ---------------------------------------------------------------------------
// Combined and repeated options
// ---------------------------------------------------------------------------

TEST(MainCommandLineTest, CombinedOptionsAreAllApplied)
{
    const ParseResult result = Parse({"--log=/tmp/dncdbg.log", "--logProtocol=/tmp/dncdbg_protocol.log",
                                      "--loglevel=WARNING", "--server=5000", "--interpreter=vscode"});

    ASSERT_TRUE(result.Success());
    EXPECT_EQ(result.context.action, Action::Run);
    ASSERT_TRUE(result.context.logFilePath.has_value());
    EXPECT_EQ(*result.context.logFilePath, "/tmp/dncdbg.log");
    ASSERT_TRUE(result.context.protocolLogFilePath.has_value());
    EXPECT_EQ(*result.context.protocolLogFilePath, "/tmp/dncdbg_protocol.log");
    ASSERT_TRUE(result.context.logLevel.has_value());
    EXPECT_EQ(*result.context.logLevel, "WARNING");
    EXPECT_TRUE(result.context.serverMode);
    EXPECT_EQ(result.context.serverPort, 5000U);
    EXPECT_TRUE(result.context.runningViaVsDbgUI);
}

TEST(MainCommandLineTest, OptionOrderDoesNotChangeParsedResult)
{
    const ParseResult forward = Parse({"--log=/tmp/dncdbg.log", "--logProtocol=/tmp/dncdbg_protocol.log",
                                       "--loglevel=WARNING", "--server=5000", "--interpreter=vscode"});
    const ParseResult reverse = Parse({"--interpreter=vscode", "--server=5000", "--loglevel=WARNING",
                                       "--logProtocol=/tmp/dncdbg_protocol.log", "--log=/tmp/dncdbg.log"});

    ASSERT_TRUE(forward.Success());
    ASSERT_TRUE(reverse.Success());
    EXPECT_EQ(forward.context.action, reverse.context.action);

    ASSERT_TRUE(forward.context.logFilePath.has_value());
    ASSERT_TRUE(reverse.context.logFilePath.has_value());
    EXPECT_EQ(*forward.context.logFilePath, *reverse.context.logFilePath);

    ASSERT_TRUE(forward.context.protocolLogFilePath.has_value());
    ASSERT_TRUE(reverse.context.protocolLogFilePath.has_value());
    EXPECT_EQ(*forward.context.protocolLogFilePath, *reverse.context.protocolLogFilePath);

    ASSERT_TRUE(forward.context.logLevel.has_value());
    ASSERT_TRUE(reverse.context.logLevel.has_value());
    EXPECT_EQ(*forward.context.logLevel, *reverse.context.logLevel);

    EXPECT_EQ(forward.context.serverMode, reverse.context.serverMode);
    EXPECT_EQ(forward.context.serverPort, reverse.context.serverPort);
    EXPECT_EQ(forward.context.runningViaVsDbgUI, reverse.context.runningViaVsDbgUI);
}

TEST(MainCommandLineTest, InformationalOptionResultDoesNotDependOnOptionOrder)
{
    const ParseResult infoFirst = Parse({"--help", "--server=5000"});
    const ParseResult optionFirst = Parse({"--server=5000", "--help"});

    ASSERT_TRUE(infoFirst.Success());
    ASSERT_TRUE(optionFirst.Success());
    EXPECT_EQ(infoFirst.context.action, Action::Help);
    EXPECT_EQ(optionFirst.context.action, Action::Help);
    EXPECT_TRUE(infoFirst.context.serverMode);
    EXPECT_TRUE(optionFirst.context.serverMode);
    EXPECT_EQ(infoFirst.context.serverPort, 5000U);
    EXPECT_EQ(optionFirst.context.serverPort, 5000U);
}

// ---------------------------------------------------------------------------
// Unknown options
// ---------------------------------------------------------------------------

TEST(MainCommandLineTest, RejectsUnknownOptions)
{
    constexpr std::array<std::string_view, 12> unknownArgs{
        "--unknown",      "-h",       "--log",      "--logProtocol", "--loglevel",           "--server5000",
        "--serverx=5000", "--help=1", "--versionx", "--buildinfos",  "--interpreter=VSCODE", ""};

    for (const std::string_view arg : unknownArgs)
    {
        const std::string argText(arg);
        SCOPED_TRACE(argText);
        const ParseResult result = Parse({arg});
        ASSERT_FALSE(result.Success());
        EXPECT_EQ(result.errorMessage, "Unknown option " + argText);
        EXPECT_EQ(result.context.action, Action::Run);
        EXPECT_FALSE(result.context.serverMode);
        EXPECT_FALSE(result.context.runningViaVsDbgUI);
    }
}

// ---------------------------------------------------------------------------
// Informational output
// ---------------------------------------------------------------------------

TEST(MainOutputTest, PrintVersionWritesVersionLine)
{
    std::ostringstream out;
    PrintVersion(out);

    EXPECT_TRUE(out.good());
    EXPECT_EQ(out.str(), "DNCDbg version " + std::string(BuildInfo::version) + "\n");
}

TEST(MainOutputTest, PrintHelpWritesUsageAndAllDocumentedOptions)
{
#ifdef _WIN32
    constexpr std::string_view programName = "dncdbg.exe";
#else
    constexpr std::string_view programName = "dncdbg";
#endif

    std::string expected = "Usage: " + std::string(programName) + " [options]\n";
    expected += R"(
Options:
--buildinfo                              Print build info.
--logProtocol=<path to log file>         Enable protocol interaction logging to file.
--log=<path to log file>                 Enable debugger logging to file.
--loglevel=number/level                  Minimal logging level:
                                         0 or DEBUG (available for debug build only)
                                         1 or INFO
                                         2 or WARNING
                                         3 or ERROR
                                         by default, set to INFO.
--server[=port]                          Starts the debugger listening for requests on the
                                         specified TCP/IP port instead of stdin/stdout. If the
                                         port is not specified, the default TCP port 4711 is used.
--version                                Displays the current version.
)";

    std::ostringstream out;
    PrintHelp(out);

    EXPECT_TRUE(out.good());
    EXPECT_EQ(out.str(), expected);
}

TEST(MainOutputTest, PrintHelpDoesNotListInternalVsCodeOption)
{
    std::ostringstream out;
    PrintHelp(out);

    EXPECT_EQ(out.str().find("--interpreter"), std::string::npos);
}

TEST(MainOutputTest, PrintBuildinfoWritesVersionBuildDetailsAndCopyright)
{
    std::string expected = "DNCDbg version " + std::string(BuildInfo::version) + "\n\n";
    expected += "Build info:\n";
    expected += "      Build type:  " + std::string(BuildInfo::buildType) + "\n";
    expected += "      Build date:  " + std::string(BuildInfo::date) + " " + std::string(BuildInfo::time) + "\n";
    expected += "      Target OS:   " + std::string(BuildInfo::osName) + "\n";
    expected += "      Target arch: " + std::string(BuildInfo::cpuArch) + "\n\n";

#if defined(CASE_INSENSITIVE_FILENAME_COLLISION) || defined(CASE_SENSITIVE_FILENAME_COLLISION)
    expected += "Compiled options:\n";
#ifdef CASE_INSENSITIVE_FILENAME_COLLISION
    expected += "      CASE_INSENSITIVE_FILENAME_COLLISION\n";
#endif
#ifdef CASE_SENSITIVE_FILENAME_COLLISION
    expected += "      CASE_SENSITIVE_FILENAME_COLLISION\n";
#endif
    expected += '\n';
#endif

    expected += "DNCDbg VCS info:   " + std::string(BuildInfo::dncdbgVcsInfo) + "\n\n";
    expected += "Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.\n";
    expected += "Copyright (c) 2026-2027 Mikhail Kurinnoi\n";
    expected += "Distributed under the MIT License.\n";

    std::ostringstream out;
    PrintBuildinfo(out);

    EXPECT_TRUE(out.good());
    EXPECT_EQ(out.str(), expected);
}

} // unnamed namespace
