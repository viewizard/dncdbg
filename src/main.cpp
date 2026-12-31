// Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "main.h"
#include "buildinfo.h"
#include "debugger/manageddebugger.h" // NOLINT(misc-include-cleaner) - unit tests related nolint
#include "protocol/dap.h"             // NOLINT(misc-include-cleaner) - unit tests related nolint
#include "utils/logger.h"             // NOLINT(misc-include-cleaner) - unit tests related nolint
#include "utils/remote_server.h"      // NOLINT(misc-include-cleaner) - unit tests related nolint
#include <algorithm>                  // NOLINT(misc-include-cleaner) - unit tests related nolint
#include <array>
#include <charconv>
#include <clocale>   // NOLINT(misc-include-cleaner) - unit tests related nolint
#include <cstdlib>   // NOLINT(misc-include-cleaner) - unit tests related nolint
#include <cstring>   // NOLINT(misc-include-cleaner) - unit tests related nolint
#include <exception> // NOLINT(misc-include-cleaner) - unit tests related nolint
#include <iostream>
#include <system_error>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#if defined(FEATURE_PAL) && !defined(__APPLE__)
#include <langinfo.h> // NOLINT(misc-include-cleaner)
#endif

namespace DNCDbg::Main
{

namespace
{

constexpr std::string_view logProtocolPrefix = "--logProtocol=";
constexpr std::string_view logPrefix = "--log=";
constexpr std::string_view logLevelPrefix = "--loglevel=";
constexpr std::string_view serverPrefix = "--server=";

using EntireArgumentHandler = void (*)(ParseContext &context);
using PartialArgumentHandler = void (*)(ParseContext &context, std::string_view arg, std::string &errorMessage);

struct EntireArgument
{
    std::string_view name;
    EntireArgumentHandler handler;
};

struct PartialArgument
{
    std::string_view prefix;
    PartialArgumentHandler handler;
};

void HandleHelp(ParseContext &context)
{
    if (context.action == Action::Run)
    {
        context.action = Action::Help;
    }
}

void HandleBuildinfo(ParseContext &context)
{
    if (context.action == Action::Run)
    {
        context.action = Action::BuildInfo;
    }
}

void HandleVersion(ParseContext &context)
{
    if (context.action == Action::Run)
    {
        context.action = Action::Version;
    }
}

void HandleServer(ParseContext &context)
{
    context.serverMode = true;
    // The option explicitly selects the default port, so it also overrides a port given earlier.
    context.serverPort = Config::defaultServerPort;
}

void HandleInterpreterVsCode(ParseContext &context)
{
    // The VS Code IDE adds this option silently, so it is not listed in the help text.
    context.runningViaVsDbgUI = true;
}

void HandleLogProtocol(ParseContext &context, std::string_view arg, std::string & /*errorMessage*/)
{
    context.protocolLogFilePath = std::string(arg.substr(logProtocolPrefix.size()));
}

void HandleLog(ParseContext &context, std::string_view arg, std::string & /*errorMessage*/)
{
    context.logFilePath = std::string(arg.substr(logPrefix.size()));
}

void HandleLogLevel(ParseContext &context, std::string_view arg, std::string & /*errorMessage*/)
{
    context.logLevel = std::string(arg.substr(logLevelPrefix.size()));
}

void HandleServerPort(ParseContext &context, std::string_view arg, std::string &errorMessage)
{
    const std::string_view portText = arg.substr(serverPrefix.size());
    uint32_t port = 0;
    const auto result = std::from_chars(portText.data(), portText.data() + portText.size(), port);
    if (result.ec != std::errc{} || result.ptr != portText.data() + portText.size())
    {
        errorMessage = "failed to parse '" + std::string(portText) + "' as a server port number.";
        return;
    }
    if (port < minAllowedServerPort || port > maxAllowedServerPort)
    {
        errorMessage = "server port " +
                       std::to_string(port) +
                       " is out of range (" +
                       std::to_string(minAllowedServerPort) +
                       "-" +
                       std::to_string(maxAllowedServerPort) +
                       ").";
        return;
    }
    context.serverPort = port;
    context.serverMode = true;
}

// clang-format off
constexpr std::array entireArguments{
    EntireArgument{"--help", HandleHelp},
    EntireArgument{"--buildinfo", HandleBuildinfo},
    EntireArgument{"--version", HandleVersion},
    EntireArgument{"--server", HandleServer},
    EntireArgument{"--interpreter=vscode", HandleInterpreterVsCode}};

constexpr std::array partialArguments{
    PartialArgument{logProtocolPrefix, HandleLogProtocol},
    PartialArgument{logPrefix, HandleLog},
    PartialArgument{logLevelPrefix, HandleLogLevel},
    PartialArgument{serverPrefix, HandleServerPort}};
// clang-format on

} // unnamed namespace

ParseResult ParseCommandLine(const std::vector<std::string_view> &args)
{
    ParseResult result;
    for (const std::string_view arg : args)
    {
        const auto findEntire = std::find_if(entireArguments.cbegin(), entireArguments.cend(),
                                             [arg](const EntireArgument &entry) { return arg == entry.name; });
        if (findEntire != entireArguments.cend())
        {
            findEntire->handler(result.context);
        }
        else
        {
            const auto findPartial =
                std::find_if(partialArguments.cbegin(), partialArguments.cend(), [arg](const PartialArgument &entry)
            {
                // starts_with() requires C++20, so compare the leading characters
                // instead. substr() does not allocate and clamps the length to the
                // argument size, so short arguments are handled safely.
                return arg.substr(0, entry.prefix.size()) == entry.prefix;
            });
            if (findPartial != partialArguments.cend())
            {
                findPartial->handler(result.context, arg, result.errorMessage);
                if (!result.Success())
                {
                    return result;
                }
            }
            else
            {
                result.errorMessage = "Unknown option " + std::string(arg);
                return result;
            }
        }
    }
    return result;
}

void PrintHelp(std::ostream &out)
{
    constexpr std::string_view optionsText = R"(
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

#ifdef _WIN32
    constexpr std::string_view programName = "dncdbg.exe";
#else
    constexpr std::string_view programName = "dncdbg";
#endif

    out << "Usage: " << programName << " [options]\n" << optionsText;
}

void PrintBuildinfo(std::ostream &out)
{
    out << "DNCDbg version " << BuildInfo::version << "\n\n"
        << "Build info:\n"
        << "      Build type:  " << BuildInfo::buildType << "\n"
        << "      Build date:  " << BuildInfo::date << " " << BuildInfo::time << "\n"
        << "      Target OS:   " << BuildInfo::osName << "\n"
        << "      Target arch: " << BuildInfo::cpuArch << "\n\n"

#if defined(CASE_INSENSITIVE_FILENAME_COLLISION) || defined(CASE_SENSITIVE_FILENAME_COLLISION)
        << "Compiled options:\n"
#ifdef CASE_INSENSITIVE_FILENAME_COLLISION
        << "      CASE_INSENSITIVE_FILENAME_COLLISION\n"
#endif
#ifdef CASE_SENSITIVE_FILENAME_COLLISION
        << "      CASE_SENSITIVE_FILENAME_COLLISION\n"
#endif
        << "\n"
#endif

        << "DNCDbg VCS info:   " << BuildInfo::dncdbgVcsInfo << "\n\n"
        << "Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.\n"
        << "Copyright (c) 2026-2027 Mikhail Kurinnoi\n"
        << "Distributed under the MIT License.\n";
}

void PrintVersion(std::ostream &out)
{
    out << "DNCDbg version " << BuildInfo::version << "\n";
}

} // namespace DNCDbg::Main

// The unit tests compile this file with DNCDBG_NO_MAIN to test the command-line handling above
// without linking the debugger implementation.
#ifndef DNCDBG_NO_MAIN

int
#if defined(_WIN32) && defined(_TARGET_X86_)
    __cdecl
#endif
    main(int argc, char *argv[])
{
    // Use C++ stream buffers directly instead of synchronizing every operation
    // with C stdio. The protocol code flushes its output stream explicitly, so
    // no protocol data is lost.
    std::ios_base::sync_with_stdio(false);

#if defined(FEATURE_PAL) && !defined(__APPLE__)
    // std::mbrtowc(), std::towupper() and std::wcrtomb() (see ToUppercase()
    // in utils/utftoupper_unix.cpp) need a UTF-8-capable LC_CTYPE locale. Try
    // the locale from the environment first, but do not trust the result:
    // setlocale(LC_ALL, "") can fail on systems with no locales generated at
    // all (e.g. a minimal Ubuntu chroot), and on glibc it can also succeed
    // while selecting the ASCII-only "C" locale (e.g. a Docker container with
    // `LANG` unset). Therefore, verify the codeset of the applied locale and,
    // when it is not UTF-8, fall back to the "C.UTF-8" locale (built into
    // glibc and musl, so it works without the `locales` package) and, as a
    // last resort, to the plain "C" locale, which is guaranteed to succeed by
    // the ISO C standard. Only a failure to select the latter (not expected in
    // practice) is treated as fatal.
    // Note, with the plain "C" locale,
    // ToUppercase() uppercases ASCII letters only and returns non-ASCII input
    // unchanged, so the program keeps working in either case.
    const bool utf8Locale = std::setlocale(LC_ALL, "") != nullptr && std::strcmp(nl_langinfo(CODESET), "UTF-8") == 0;
    if (!utf8Locale && std::setlocale(LC_ALL, "C.UTF-8") == nullptr)
    {
        if (std::setlocale(LC_ALL, "C") == nullptr)
        {
            std::cerr << "Failed to set locale.\n";
            return EXIT_FAILURE;
        }
    }
#endif // defined(FEATURE_PAL) && !defined(__APPLE__)

    // Force the "C" numeric locale regardless of the locale selected above, so
    // std::stof()/std::stod() (real literals) and std::stoll()/std::stoull()
    // (integer literals, see expressionparser/helpers.cpp), as well as other
    // numeric conversions, always recognize '.' as the decimal separator.
    if (std::setlocale(LC_NUMERIC, "C") == nullptr)
    {
        std::cerr << "Failed to set numeric locale to C.\n";
        return EXIT_FAILURE;
    }

    // Prevent std::cout from being flushed by read operations on std::cin
    std::cin.tie(nullptr);

    DNCDbg::Main::ParseResult parseResult;
    try
    {
        std::vector<std::string_view> args;
        if (argc > 1)
        {
            args.reserve(static_cast<size_t>(argc - 1));
        }
        for (int i = 1; i < argc; ++i)
        {
            args.emplace_back(argv[i]);
        }

        parseResult = DNCDbg::Main::ParseCommandLine(args);
        if (!parseResult.Success())
        {
            std::cerr << "Error: " << parseResult.errorMessage << "\n";
            return EXIT_FAILURE;
        }

        const DNCDbg::Main::ParseContext &context = parseResult.context;
        if (context.action == DNCDbg::Main::Action::Help)
        {
            DNCDbg::Main::PrintHelp(std::cout);
            return EXIT_SUCCESS;
        }
        if (context.action == DNCDbg::Main::Action::BuildInfo)
        {
            DNCDbg::Main::PrintBuildinfo(std::cout);
            return EXIT_SUCCESS;
        }
        if (context.action == DNCDbg::Main::Action::Version)
        {
            DNCDbg::Main::PrintVersion(std::cout);
            return EXIT_SUCCESS;
        }

        // Open the log file before setting the level, so a warning about an unknown level is
        // written to the log file regardless of the order of the --log and --loglevel options.
        if (context.logFilePath.has_value())
        {
            DNCDbg::Logger::OpenLogStream(context.logFilePath->c_str());
        }
        if (context.logLevel.has_value())
        {
            DNCDbg::Logger::SetLogLevel(context.logLevel->c_str());
        }
        DNCDbg::Config::SetRunningViaVsDbgUI(context.runningViaVsDbgUI);

        // Store the protocol server options in the configuration.
        DNCDbg::Config::SetServerMode(context.serverMode);
        if (context.serverMode)
        {
            DNCDbg::Config::SetServerPort(context.serverPort);
        }
    }
    catch (const std::exception &e)
    {
        std::cerr << "Fatal error: " << e.what() << "\n";
        return EXIT_FAILURE;
    }
    catch (...)
    {
        std::cerr << "Fatal error: unknown exception\n";
        return EXIT_FAILURE;
    }

    LOGI(log << "DNCDbg started");
    // Note, there is no way to know which exception caused the call to std::terminate
    std::set_terminate([] { LOGE(log << "DNCDbg is terminated due to call to std::terminate: see stderr..."); });

#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif

    if (parseResult.context.protocolLogFilePath.has_value())
    {
        DNCDbg::DAP::OpenProtocolLog(*parseResult.context.protocolLogFilePath);
    }

    try
    {
        DNCDbg::Config::Initialize();

        DNCDbg::ManagedDebugger::Initialize();

        // In server mode, the DAP protocol is served over a loopback TCP
        // connection instead of stdin/stdout (see ReadData() / EmitMessage()).
        if (DNCDbg::Config::IsServerMode())
        {
            if (!DNCDbg::RemoteServer::Instance().Initialize(DNCDbg::Config::GetServerPort()))
            {
                std::cerr << "Fatal error: failed to start the protocol server on port "
                          << DNCDbg::Config::GetServerPort() << "\n";
                LOGE(log << "Failed to start the protocol server on port " << DNCDbg::Config::GetServerPort());
                return EXIT_FAILURE;
            }
        }

        DNCDbg::DAP::CommandLoop();

        if (DNCDbg::Config::IsServerMode())
        {
            DNCDbg::RemoteServer::Instance().Close();
        }

        DNCDbg::ManagedDebugger::Shutdown();
    }
    catch (const std::exception &e)
    {
        std::cerr << "Fatal error: " << e.what() << "\n";
        LOGE(log << "Fatal error: " << e.what());
        return EXIT_FAILURE;
    }
    catch (...)
    {
        std::cerr << "Fatal error: unknown exception\n";
        LOGE(log << "Fatal error: unknown exception");
        return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}

#endif // DNCDBG_NO_MAIN
