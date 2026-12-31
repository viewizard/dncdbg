// Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UTILS_LAUNCH_HELPERS_H
#define UTILS_LAUNCH_HELPERS_H

#include "utils/function_ref.h"
#include <map>
#include <string>
#include <string_view>
#include <vector>

// Preparation of the debuggee process launch parameters: the command line and the environment block that dbgshim's
// CreateProcessForLaunch() receives. The code is moved out of manageddebugger.cpp, so the argument quoting and the
// environment block handling can be unit tested without a debuggee process.

namespace DNCDbg::LaunchHelpers
{

// Receives a message about an environment variable that the debugger drops or adjusts, for example
// "Environment variable DOTNET_DiagnosticPorts value adjusted to '/diag/port.sock,nosuspend'.\n". Each message ends
// with a newline.
using ReportMessageCallback = FunctionRef<void(const std::string &)>;

// Builds the command line of the debuggee process: the executable path wrapped in quotes, followed by the arguments.
// An argument is wrapped in quotes, except an argument that ends with a backslash: dbgshim would treat the trailing
// backslash as an escape character of the closing quote. Such an argument is passed unquoted when it has no spaces, and
// it is skipped on non-Windows platforms when it has spaces. An empty argument is passed as an empty quoted argument.
[[nodiscard]] std::string BuildCommandLine(const std::string &fileExec, const std::vector<std::string> &execArgs);

// Normalizes the DOTNET_DiagnosticPorts value to prevent the diagnostic port suspend usage during the debuggee
// process creation, since it provokes a `configurationDone` command time out. The value may hold several port specs
// separated by ';'; each port spec is a comma-separated list "<TARGET>[,<SUSPEND_POLICY>[,<SHARED_MEMORY>]]". Empty
// port specs are skipped:
// "/diag/port.sock,suspend"   -> "/diag/port.sock,nosuspend"
// "/diag/port.sock"           -> "/diag/port.sock,nosuspend"
// "/diag/port.sock,nosuspend" -> keep as is
[[nodiscard]] std::string AdjustDiagnosticPortsValue(std::string_view value);

// Appends the environment block of the debuggee process to `outEnv`, which must be empty. The block is a list of
// null-terminated "name=value" strings, terminated by an extra null character. It holds the environment of the
// debugger process with the `env` values of the client overriding it, the DOTNET_DefaultDiagnosticPortSuspend variable
// dropped and the DOTNET_DiagnosticPorts value normalized (see AdjustDiagnosticPortsValue()), so the diagnostic part
// of the runtime does not suspend the debuggee process at an early launch stage. The diagnostic port variables of the
// debugger process environment are updated to match the block as well. Every dropped or adjusted variable is reported
// through `reportMessage`, so the caller decides how to report the message to the client.
void PrepareSystemEnvironmentArg(const std::map<std::string, std::string> &env, std::vector<char> &outEnv,
                                 const ReportMessageCallback &reportMessage);

} // namespace DNCDbg::LaunchHelpers

#endif // UTILS_LAUNCH_HELPERS_H
