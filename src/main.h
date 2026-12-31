// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef MAIN_H
#define MAIN_H

#include "config/config.h"
#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace DNCDbg::Main
{

// Action requested by an informational command-line option.
enum class Action : uint8_t
{
    Run,
    Help,
    BuildInfo,
    Version
};

// Allowed range of the TCP port for the --server option (see docs/launch_options.md).
inline constexpr uint32_t minAllowedServerPort = 1;
inline constexpr uint32_t maxAllowedServerPort = 65535;

// Command-line options parsed from the program arguments (see docs/launch_options.md).
struct ParseContext
{
    Action action = Action::Run;
    std::optional<std::string> protocolLogFilePath;
    std::optional<std::string> logFilePath;
    std::optional<std::string> logLevel;
    bool runningViaVsDbgUI = false;
    bool serverMode = false;
    uint32_t serverPort = Config::defaultServerPort;
};

// Result of the command-line parsing: the parsed context and, on failure, an error description.
struct ParseResult
{
    ParseContext context;
    // Empty on success; otherwise a single-line error description without the "Error: " prefix.
    std::string errorMessage;

    [[nodiscard]] bool Success() const noexcept
    {
        return errorMessage.empty();
    }
};

// Parses command-line arguments (without the program name) and validates all of them, so the result
// does not depend on the option order. Does not print anything or modify global state: the caller
// applies the returned context and handles the requested action or the error message.
[[nodiscard]] ParseResult ParseCommandLine(const std::vector<std::string_view> &args);

void PrintHelp(std::ostream &out);
void PrintBuildinfo(std::ostream &out);
void PrintVersion(std::ostream &out);

} // namespace DNCDbg::Main

#endif // MAIN_H
