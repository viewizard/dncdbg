// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Note, DEBUGGER_CONFIG_H is used instead of CONFIG_H, which is a fairly common name.
#ifndef DEBUGGER_CONFIG_H
#define DEBUGGER_CONFIG_H

#include <cstdint>
#include <map>
#include <string>

namespace DNCDbg::Config
{

void Initialize();
void Initialize(const std::map<std::string, std::string> &env);

// Maximum number of frames in a stack trace, provided by the DNCDBG_STACKTRACE_LIMIT environment variable.
uint32_t GetStackTraceLimit() noexcept;
// DAP request execution timeout in milliseconds, provided by the DNCDBG_DAP_REQUEST_TIMEOUT environment variable.
uint32_t GetDapRequestTimeoutMs() noexcept;
// Maximum size of a DAP request body in bytes, provided by the DNCDBG_DAP_REQUEST_BODY_LIMIT
// environment variable. Zero disables the limit.
uint32_t GetDapRequestBodyLimit() noexcept;
// Normal evaluation timeout in milliseconds, provided by the DNCDBG_NORMAL_EVAL_TIMEOUT environment variable.
uint32_t GetNormalEvalTimeoutMs() noexcept;
// Abort evaluation timeout in milliseconds, provided by the DNCDBG_ABORT_EVAL_TIMEOUT environment variable.
uint32_t GetAbortEvalTimeoutMs() noexcept;
// HTTP/HTTPS request timeout in milliseconds, provided by the DNCDBG_HTTP_REQUEST_TIMEOUT environment variable.
uint32_t GetHttpRequestTimeoutMs() noexcept;
// Maximum number of members per page before a "[More]" entry is added, provided by the DNCDBG_MEMBERS_PER_PAGE_LIMIT
// environment variable.
uint32_t GetMembersPerPageLimit() noexcept;
// Startup (launch and attach) timeout in milliseconds, provided by the DNCDBG_STARTUP_TIMEOUT environment variable.
uint32_t GetStartupTimeoutMs() noexcept;
// Process termination timeout in milliseconds, provided by the DNCDBG_TERMINATION_TIMEOUT environment variable.
uint32_t GetTerminationTimeoutMs() noexcept;
// Maximum number of members marked with DebuggerBrowsableState.RootHidden that are unwrapped in
// a single walk, provided by the DNCDBG_ROOTHIDDEN_WALK_LIMIT environment variable. Zero disables unwrapping.
uint32_t GetRootHiddenWalkLimit() noexcept;
// Maximum number of inner exceptions traversed while building exception details, provided by the
// DNCDBG_INNER_EXCEPTION_WALK_LIMIT environment variable. Zero disables the walk entirely.
uint32_t GetInnerExceptionWalkLimit() noexcept;
// PDB data loading policy, provided by the DNCDBG_PDB_LOAD_POLICY environment variable.
// Zero (pdbMmapNeverFlush) memory-maps the PDB file and never releases the mapped pages;
// one (pdbMmapFlushAfterInit) memory-maps the PDB file and releases the mapped pages once module
// symbol initialization reads are done, so they are re-read from the backing file on demand;
// two (pdbMmapLoadIntoMemory) loads all PDB data into memory instead of memory-mapping the PDB file.
inline constexpr uint32_t pdbMmapNeverFlush = 0;
inline constexpr uint32_t pdbMmapFlushAfterInit = 1;
inline constexpr uint32_t pdbMmapLoadIntoMemory = 2;
uint32_t GetPdbLoadPolicy() noexcept;
// TCP port for the remote console loopback server, provided by the DNCDBG_REMOTECONSOLE_PORT environment variable.
uint32_t GetRemoteConsolePort() noexcept;

// The debugger runs under the VS Code IDE, which passes the "--interpreter=vscode" command-line option.
bool IsRunningViaVsDbgUI() noexcept;
void SetRunningViaVsDbgUI(bool state) noexcept;

// Just My Code (JMC) debugger option, provided by the DAP protocol ("launch" request).
bool GetJustMyCode() noexcept;
void SetJustMyCode(bool state) noexcept;

// Step filtering debugger option, provided by the DAP protocol ("launch" request).
bool GetStepFiltering() noexcept;
void SetStepFiltering(bool state) noexcept;

// Stop at entry point debugger option, provided by the DAP protocol ("launch" request).
bool GetStopAtEntry() noexcept;
void SetStopAtEntry(bool state) noexcept;

// Suppress JIT optimizations debugger option, provided by the DAP protocol ("launch" request).
bool GetSuppressJITOptimizations() noexcept;
void SetSuppressJITOptimizations(bool state) noexcept;

// Expression evaluation flags, provided by the DAP protocol ("launch" request).
inline constexpr uint32_t evalDefaults = 0x0000;
inline constexpr uint32_t evalNoFuncEval = 0x0002;
inline constexpr uint32_t evalNoToString = 0x0004;
inline constexpr uint32_t evalShowRawValues = 0x0008;

uint32_t GetEvalFlags() noexcept;
void SetEvalFlags(uint32_t evalFlags) noexcept;

// Line numbering preference, provided by the DAP protocol ("initialize" request).
bool GetLinesStartAt1() noexcept;
void SetLinesStartAt1(bool state) noexcept;

// Column numbering preference, provided by the DAP protocol ("initialize" request).
bool GetColumnsStartAt1() noexcept;
void SetColumnsStartAt1(bool state) noexcept;

// Support for memory references, provided by the DAP protocol ("initialize" request).
bool GetSupportsMemoryReferences() noexcept;
void SetSupportsMemoryReferences(bool state) noexcept;

// Protocol server mode, enabled by the --server command-line option. When enabled, the DAP protocol
// is served over a loopback TCP connection (RemoteServer) instead of stdin/stdout.
bool IsServerMode() noexcept;
void SetServerMode(bool state) noexcept;
// Default TCP port of the protocol server, used when the --server command-line option has no port.
inline constexpr uint32_t defaultServerPort = 4711;
// TCP port of the protocol server, set by the --server=port command-line option (defaultServerPort by default).
uint32_t GetServerPort() noexcept;
void SetServerPort(uint32_t port) noexcept;

} // namespace DNCDbg::Config

#endif // DEBUGGER_CONFIG_H
