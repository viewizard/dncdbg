// Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "utils/launch_helpers.h"
#include "utils/logger.h"
#include "utils/platform.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace DNCDbg::LaunchHelpers
{

namespace
{

bool EqualCaseInsensitive(std::string_view lhs, std::string_view rhs)
{
    return lhs.size() == rhs.size() && std::equal(lhs.cbegin(), lhs.cend(), rhs.cbegin(), [](char lhsChar, char rhsChar)
    { return std::tolower(static_cast<unsigned char>(lhsChar)) == std::tolower(static_cast<unsigned char>(rhsChar)); });
}

// Returns true if the system environment block contains the `key` variable. The block is a list of
// null-terminated "name=value" strings.
bool HasSystemEnvVariable(char *const *const ppEnv, std::string_view key)
{
    for (size_t envIndex = 0; ppEnv[envIndex] != nullptr; ++envIndex)
    {
        const std::string_view entry{ppEnv[envIndex]};
        if (entry.size() > key.size() && entry.at(key.size()) == '=' && entry.compare(0, key.size(), key) == 0)
        {
            return true;
        }
    }

    return false;
}

} // unnamed namespace

std::string BuildCommandLine(const std::string &fileExec, const std::vector<std::string> &execArgs)
{
    // The command line is built in a single allocation, so its worst case size is counted up front. The executable
    // path is wrapped in quotes, and every argument adds at most maxArgExtraSize characters: a separating space,
    // an opening quote and a closing quote. On Windows, an argument with a trailing backslash also adds a backslash
    // before the closing quote.
    constexpr size_t quotePairSize{2};
    constexpr size_t maxArgExtraSize{4};
    size_t cmdLineSize = fileExec.size() + quotePairSize;
    for (const std::string &arg : execArgs)
    {
        cmdLineSize += arg.size() + maxArgExtraSize;
    }

    std::string cmdLine;
    cmdLine.reserve(cmdLineSize);
    cmdLine.push_back('"');
    cmdLine += fileExec;
    cmdLine.push_back('"');

    for (const std::string &arg : execArgs)
    {
        // An empty argument is passed as an empty quoted argument, so the debuggee receives the argument that the
        // client requested. An empty argument has no last character, so back() must not be called for it.
        if (arg.empty())
        {
            cmdLine.append(" \"\"");
            continue;
        }

        // https://github.com/dotnet/diagnostics/blob/3a9d1f8a7ba2a6cae33f6953af77086bfbe02906/src/shared/pal/src/thread/process.cpp#L3898-L3902
        // Note, dbgshim uses different logic for building arguments compared to Windows.
        // dbgshim uses simpler logic and cannot properly handle arguments ending with `\"`, for example "D:\\path\\to
        // to\\dir\\". When wrapped in quotes, dbgshim interprets the trailing `\"` as an escaped quote, resulting in
        // `D:\path\to to\dir\"` which corrupts the next argument parsing.
        if (arg.back() == '\\' && arg.find(' ') == std::string::npos)
        {
            cmdLine.push_back(' ');
            cmdLine += arg;
        }
        else if (arg.back() == '\\')
        {
#ifdef _WIN32
            cmdLine.append(" \"");
            cmdLine += arg;
            cmdLine.append(R"(\")");
#else
            LOGE(log << "Arguments with spaces and a trailing backslash are not supported by dbgshim: " << arg);
#endif
        }
        else
        {
            cmdLine.append(" \"");
            cmdLine += arg;
            cmdLine.push_back('"');
        }
    }

    return cmdLine;
}

std::string AdjustDiagnosticPortsValue(std::string_view value)
{
    constexpr char portsSeparator{';'};
    constexpr char fieldsSeparator{','};
    constexpr std::string_view suspend{"suspend"};
    constexpr std::string_view nosuspend{"nosuspend"};

    // Reserve the worst case size up front, so the result is built without reallocations: every port spec
    // may get the suspend policy appended, and every "suspend" field may grow to "nosuspend".
    const auto portSpecCount = static_cast<size_t>(std::count(value.cbegin(), value.cend(), portsSeparator)) + 1;
    const auto fieldCount = static_cast<size_t>(std::count(value.cbegin(), value.cend(), fieldsSeparator)) + 1;
    std::string result;
    result.reserve(
        value.size() + portSpecCount * (nosuspend.size() + 1) + fieldCount * (nosuspend.size() - suspend.size()));

    // A trailing separator does not start a new port spec, the same way as std::getline() splits its input.
    size_t portBegin = 0;
    while (portBegin < value.size())
    {
        const size_t portEnd = value.find(portsSeparator, portBegin);
        const std::string_view port = value.substr(portBegin, portEnd - portBegin);

        // An empty port spec has no fields, so there is nothing to adjust and the spec is dropped together with its
        // separator. A separator is emitted only between the kept port specs, never before the first one.
        if (!port.empty())
        {
            if (!result.empty())
            {
                result.push_back(portsSeparator);
            }

            bool suspendPolicyFound{false};
            size_t fieldBegin = 0;
            while (fieldBegin < port.size())
            {
                const size_t fieldEnd = port.find(fieldsSeparator, fieldBegin);
                std::string_view field = port.substr(fieldBegin, fieldEnd - fieldBegin);

                if (fieldBegin != 0)
                {
                    result.push_back(fieldsSeparator);
                }

                if (EqualCaseInsensitive(field, suspend))
                {
                    field = nosuspend;
                    suspendPolicyFound = true;
                }
                else if (EqualCaseInsensitive(field, nosuspend))
                {
                    suspendPolicyFound = true;
                }
                result += field;

                fieldBegin = (fieldEnd == std::string_view::npos) ? port.size() : fieldEnd + 1;
            }

            // The port spec does not define the suspend policy explicitly, so add it.
            if (!suspendPolicyFound)
            {
                result.push_back(fieldsSeparator);
                result += nosuspend;
            }
        }

        portBegin = (portEnd == std::string_view::npos) ? value.size() : portEnd + 1;
    }

    return result;
}

void PrepareSystemEnvironmentArg(const std::map<std::string, std::string> &env, std::vector<char> &outEnv,
                                 const ReportMessageCallback &reportMessage)
{
    // Prevent diagnostic port suspend usage during debuggee process creation, since the diagnostic part suspends
    // the debuggee process at an early launch stage and causes a `configurationDone` command timeout.
    // The names are string literals, so data() is null-terminated and can be passed to the C environment
    // functions directly, without a temporary std::string.
    constexpr std::string_view diagnosticPortSuspendEnv{"DOTNET_DefaultDiagnosticPortSuspend"};
    constexpr std::string_view diagnosticPortsEnv{"DOTNET_DiagnosticPorts"};
    // The '=' separator and the terminating null character of each environment entry.
    constexpr size_t entryOverheadSize{2};

    // We need to append the environment values while keeping the current process environment block.
    char *const *const ppEnv = GetSystemEnvironment();
    const bool systemEnvAvailable = (ppEnv != nullptr);

    const auto appendEnvVariable = [&outEnv](std::string_view key, std::string_view value)
    {
        outEnv.insert(outEnv.end(), key.cbegin(), key.cend());
        outEnv.push_back('=');
        outEnv.insert(outEnv.end(), value.cbegin(), value.cend());
        outEnv.push_back('\0');
    };

    // The environment block size is estimated up front, so the buffer is allocated once. The adjusted
    // DOTNET_DiagnosticPorts value may exceed its estimate, in which case the buffer grows as needed.
    // The order of the variables in the block is not significant.
    size_t envBlockSize = 1; // The block is terminated by an extra null character.
    if (systemEnvAvailable)
    {
        for (size_t envIndex = 0; ppEnv[envIndex] != nullptr; ++envIndex)
        {
            envBlockSize += std::strlen(ppEnv[envIndex]) + 1;
        }
    }
    for (const auto &pair : env)
    {
        envBlockSize += pair.first.size() + pair.second.size() + entryOverheadSize;
    }
    outEnv.reserve(envBlockSize);

    // The process environment is changed only after both blocks are read (see below), because setenv() and
    // unsetenv() may reallocate or shift the entries of the system block that is being iterated.
    bool diagnosticPortSuspendSkipped{false};
    bool diagnosticPortsSet{false};
    std::string adjustedDiagnosticPortsValue;

    const auto appendAdjustedEnvEntry = [&](std::string_view key, std::string_view value)
    {
        if (key == diagnosticPortSuspendEnv)
        {
            diagnosticPortSuspendSkipped = true;

            reportMessage("Environment variable " + std::string{key} + " skipped.\n");
            return;
        }

        if (key == diagnosticPortsEnv)
        {
            adjustedDiagnosticPortsValue = AdjustDiagnosticPortsValue(value);
            if (std::string_view{adjustedDiagnosticPortsValue} != value)
            {
                reportMessage("Environment variable DOTNET_DiagnosticPorts value adjusted to '" +
                              adjustedDiagnosticPortsValue +
                              "'.\n");
            }

            diagnosticPortsSet = true;
            appendEnvVariable(key, adjustedDiagnosticPortsValue);
            return;
        }

        appendEnvVariable(key, value);
    };

    if (systemEnvAvailable)
    {
        for (size_t envIndex = 0; ppEnv[envIndex] != nullptr; ++envIndex)
        {
            const std::string_view entry{ppEnv[envIndex]};
            const size_t separatorPos = entry.find('=');
            if (separatorPos == std::string_view::npos || separatorPos == 0)
            {
                continue;
            }

            const std::string_view key = entry.substr(0, separatorPos);

            // Override the system value, since appending to PATH-like variables would need a complex implementation.
            // The client environment is usually small, so a linear scan is cheaper than building a std::string key for
            // each lookup.
            const auto overrideIt =
                std::find_if(env.cbegin(), env.cend(), [key](const std::pair<const std::string, std::string> &pair)
            { return pair.first == key; });
            if (overrideIt != env.cend())
            {
                appendAdjustedEnvEntry(key, overrideIt->second);
            }
            else
            {
                appendAdjustedEnvEntry(key, entry.substr(separatorPos + 1));
            }
        }
    }

    // Append the variables provided by the client that are not part of the system environment block.
    // The ones present in the system block are already appended above, with the client values.
    for (const auto &pair : env)
    {
        if (systemEnvAvailable && HasSystemEnvVariable(ppEnv, pair.first))
        {
            continue;
        }

        appendAdjustedEnvEntry(pair.first, pair.second);
    }

    // Now that both blocks are read, apply the diagnostic port changes to the process environment.
    if (systemEnvAvailable)
    {
        if (diagnosticPortSuspendSkipped)
        {
#ifdef _WIN32
            _putenv_s(diagnosticPortSuspendEnv.data(), "");
#else
            unsetenv(diagnosticPortSuspendEnv.data());
#endif
        }

        if (diagnosticPortsSet)
        {
#ifdef _WIN32
            _putenv_s(diagnosticPortsEnv.data(), adjustedDiagnosticPortsValue.c_str());
#else
            setenv(diagnosticPortsEnv.data(), adjustedDiagnosticPortsValue.c_str(), 1);
#endif
        }
    }

    outEnv.push_back('\0');
}

} // namespace DNCDbg::LaunchHelpers
