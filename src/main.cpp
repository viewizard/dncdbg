// Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "buildinfo.h"
#include "config/config.h"
#include "debugger/manageddebugger.h"
#include "protocol/dap.h"
#include "utils/logger.h"
#include "utils/remote_server.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <clocale>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#if defined(FEATURE_PAL) && !defined(__APPLE__)
#include <langinfo.h>
#endif

#ifdef DEBUG_INTERNAL_TESTS
extern void RunInternalTests();
#endif // DEBUG_INTERNAL_TESTS

namespace
{

constexpr uint32_t minAllowedServerPort = 1;
constexpr uint32_t maxAllowedServerPort = 65535;

constexpr std::string_view logProtocolPrefix = "--logProtocol=";
constexpr std::string_view logPrefix = "--log=";
constexpr std::string_view logLevelPrefix = "--loglevel=";
constexpr std::string_view serverPrefix = "--server=";

struct ParseContext
{
    std::string_view protocolLogFilePath;
    bool serverMode = false;
    uint32_t serverPort = dncdbg::Config::GetServerPort();
};

using EntireArgumentHandler = void (*)(ParseContext &context);
using PartialArgumentHandler = void (*)(ParseContext &context, std::string_view arg);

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

void PrintHelp()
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

    std::cout << "Usage: " << programName << " [options]\n" << optionsText;
}

void PrintBuildinfo()
{
    std::cout << "DNCDbg version " << BuildInfo::version << "\n\n"
              << "Build info:\n"
              << "      Build type:  " << BuildInfo::buildType << "\n"
              << "      Build date:  " << BuildInfo::date << " " << BuildInfo::time <<"\n"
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
              << "Copyright (c) 2026 Mikhail Kurinnoi\n"
              << "Distributed under the MIT License.\n";
}

void PrintVersion()
{
    std::cout << "DNCDbg version " << BuildInfo::version << "\n";
}

[[noreturn]] void HandleHelp(ParseContext &)
{
    PrintHelp();
    std::exit(EXIT_SUCCESS);
}

[[noreturn]] void HandleBuildinfo(ParseContext &)
{
    PrintBuildinfo();
    std::exit(EXIT_SUCCESS);
}

[[noreturn]] void HandleVersion(ParseContext &)
{
    PrintVersion();
    std::exit(EXIT_SUCCESS);
}

void HandleServer(ParseContext &context)
{
    context.serverMode = true;
}

void HandleInterpreterVsCode(ParseContext &)
{
    // The VS Code IDE adds this option silently, so it is not listed in the help text.
    dncdbg::Config::SetRunningViaVsDbgUI(true);
}

void HandleLogProtocol(ParseContext &context, std::string_view arg)
{
    // The view points into argv, which remains valid for the program lifetime.
    context.protocolLogFilePath = arg.substr(logProtocolPrefix.size());
}

void HandleLog(ParseContext &, std::string_view arg)
{
    // argv strings are null-terminated, so the suffix can be passed directly
    // without allocating a temporary std::string.
    dncdbg::Logger::OpenLogStream(arg.data() + logPrefix.size());
}

void HandleLogLevel(ParseContext &, std::string_view arg)
{
    // argv strings are null-terminated, so the suffix can be passed directly
    // without allocating a temporary std::string.
    dncdbg::Logger::SetLogLevel(arg.data() + logLevelPrefix.size());
}

void HandleServerPort(ParseContext &context, std::string_view arg)
{
    const std::string_view portText = arg.substr(serverPrefix.size());
    uint32_t port = 0;
    const auto result = std::from_chars(portText.data(), portText.data() + portText.size(), port);
    if (result.ec != std::errc{} || result.ptr != portText.data() + portText.size())
    {
        std::cerr << "Error: failed to parse '" << portText << "' as a server port number.\n";
        std::exit(EXIT_FAILURE);
    }
    if (port < minAllowedServerPort || port > maxAllowedServerPort)
    {
        std::cerr << "Error: server port " << port << " is out of range ("
                  << minAllowedServerPort << "-" << maxAllowedServerPort << ").\n";
        std::exit(EXIT_FAILURE);
    }
    context.serverPort = port;
    context.serverMode = true;
}

constexpr std::array<EntireArgument, 5> entireArguments{{
    {"--help", HandleHelp},
    {"--buildinfo", HandleBuildinfo},
    {"--version", HandleVersion},
    {"--server", HandleServer},
    {"--interpreter=vscode", HandleInterpreterVsCode}
}};

constexpr std::array<PartialArgument, 4> partialArguments{{
    {logProtocolPrefix, HandleLogProtocol},
    {logPrefix, HandleLog},
    {logLevelPrefix, HandleLogLevel},
    {serverPrefix, HandleServerPort}
}};

} // unnamed namespace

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
    // practice) is treated as fatal. Note: with the plain "C" locale,
    // ToUppercase() uppercases ASCII letters only and returns non-ASCII input
    // unchanged, so the program keeps working in either case.
    const bool utf8Locale = std::setlocale(LC_ALL, "") != nullptr &&
                            std::strcmp(nl_langinfo(CODESET), "UTF-8") == 0;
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

    ParseContext context;
    try
    {
#ifdef DEBUG_INTERNAL_TESTS
        RunInternalTests();
#endif // DEBUG_INTERNAL_TESTS

        for (int i = 1; i < argc; ++i)
        {
            const std::string_view arg(argv[i]);
            const auto findEntire = std::find_if(entireArguments.cbegin(), entireArguments.cend(),
                [arg](const EntireArgument &entry)
                {
                    return arg == entry.name;
                });
            if (findEntire != entireArguments.cend())
            {
                findEntire->handler(context);
            }
            else
            {
                const auto it = std::find_if(partialArguments.cbegin(), partialArguments.cend(),
                    [arg](const PartialArgument &entry)
                    {
                        // starts_with() requires C++20, so compare the leading characters instead.
                        // substr() does not allocate and clamps the length to the argument size,
                        // so short arguments are handled safely.
                        return arg.substr(0, entry.prefix.size()) == entry.prefix;
                    });
                if (it != partialArguments.cend())
                {
                    it->handler(context, arg);
                }
                else
                {
                    std::cerr << "Error: Unknown option " << arg << "\n";
                    std::exit(EXIT_FAILURE);
                }
            }
        }

        // Store the protocol server options in the configuration.
        dncdbg::Config::SetServerMode(context.serverMode);
        if (context.serverMode)
        {
            dncdbg::Config::SetServerPort(context.serverPort);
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
    // Note: there is no way to know which exception caused the call to std::terminate
    std::set_terminate([] { LOGE(log << "DNCDbg is terminated due to call to std::terminate: see stderr..."); });

#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif

    if (!context.protocolLogFilePath.empty())
    {
        dncdbg::DAP::SetupProtocolLogging(std::string(context.protocolLogFilePath));
    }

    try
    {
        dncdbg::Config::Initialize();

        dncdbg::ManagedDebugger::Initialize();

        // In server mode, the DAP protocol is served over a loopback TCP
        // connection instead of stdin/stdout (see ReadData() / EmitMessage()).
        if (dncdbg::Config::IsServerMode())
        {
            if (!dncdbg::RemoteServer::Instance().Initialize(dncdbg::Config::GetServerPort()))
            {
                std::cerr << "Fatal error: failed to start the protocol server on port "
                          << dncdbg::Config::GetServerPort() << "\n";
                LOGE(log << "Failed to start the protocol server on port " << dncdbg::Config::GetServerPort());
                return EXIT_FAILURE;
            }
        }

        dncdbg::DAP::CommandLoop();

        if (dncdbg::Config::IsServerMode())
        {
            dncdbg::RemoteServer::Instance().Close();
        }

        dncdbg::ManagedDebugger::Shutdown();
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
