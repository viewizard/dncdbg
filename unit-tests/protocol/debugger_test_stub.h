// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_PROTOCOL_DEBUGGER_TEST_STUB_H
#define UNIT_TESTS_PROTOCOL_DEBUGGER_TEST_STUB_H

#include "debugger/manageddebugger.h"
#include "types/protocol.h"
#include "types/types.h"
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// The state and synchronization of the ManagedDebugger test double shared by the DAP protocol tests. The DAP
// command loop and the request handlers call the debugger through the free functions of the ManagedDebugger
// namespace; the doubles defined in protocol/debugger_test_stub.cpp record the calls in DebuggerStub and return
// the values stored there.
namespace ProtocolTestUtil
{

namespace Debugger = DNCDbg::ManagedDebugger;

using DNCDbg::Breakpoint;
using DNCDbg::BreakpointLocation;
using DNCDbg::ExceptionBreakpoint;
using DNCDbg::ExceptionInfo;
using DNCDbg::FrameId;
using DNCDbg::FrameLevel;
using DNCDbg::FunctionBreakpoint;
using DNCDbg::GotoTarget;
using DNCDbg::Module;
using DNCDbg::Scope;
using DNCDbg::Source;
using DNCDbg::SourceBreakpoint;
using DNCDbg::StackFrame;
using DNCDbg::StepType;
using DNCDbg::Thread;
using DNCDbg::ThreadId;
using DNCDbg::Variable;

// Stops a selected debugger call of the test double while a test keeps a command in flight, so that the
// command loop can queue more requests behind the running command. The blocker is shared through a
// std::shared_ptr, because DebuggerStub is reset by simple assignment between tests.
struct DebuggerCallBlocker
{
    std::mutex mutex;
    std::condition_variable condition;

    // SetSourceBreakpoints() waits until the test clears this flag.
    bool blockSetSourceBreakpoints{false};

    // Set by CancelEvalRunning(), so a test can wait until the command loop processes the cancel queue.
    bool cancelEvalRunningCalled{false};
};

// The state of the ManagedDebugger test double (see the doubles in namespace DNCDbg::ManagedDebugger in
// protocol/debugger_test_stub.cpp). The DAP request handlers call the ManagedDebugger API; the doubles record
// the arguments of every call in this structure and return the values stored in it, so a test can check what
// the protocol layer passed to the debugger and how the debugger results are turned into the response.
// The stub is a single object of the tests and the doubles serve one request at a time, so the padding between the
// fields costs no performance that matters, and the fields stay grouped by the debugger call they belong to.
struct DebuggerStub // NOLINT(clang-analyzer-optin.performance.Padding)
{
    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // A test changes only the result it needs: by default every debugger call succeeds.
    HRESULT attachResult{S_OK};
    HRESULT launchResult{S_OK};
    HRESULT startSessionResult{S_OK};
    HRESULT disconnectResult{S_OK};
    HRESULT continueResult{S_OK};
    HRESULT pauseResult{S_OK};
    HRESULT getThreadsResult{S_OK};
    HRESULT setSourceBreakpointsResult{S_OK};
    HRESULT setFunctionBreakpointsResult{S_OK};
    HRESULT setExceptionBreakpointsResult{S_OK};
    HRESULT getStackTraceResult{S_OK};
    HRESULT stepResult{S_OK};
    HRESULT getScopesResult{S_OK};
    HRESULT getVariablesResult{S_OK};
    HRESULT evaluateResult{S_OK};
    HRESULT setVariableResult{S_OK};
    HRESULT setExpressionResult{S_OK};
    HRESULT getExceptionInfoResult{S_OK};
    HRESULT getGotoTargetResult{S_OK};
    HRESULT gotoResult{S_OK};
    HRESULT getSourceContentResult{S_OK};
    HRESULT getBreakpointLocationsResult{S_OK};
    HRESULT readMemoryResult{S_OK};
    HRESULT writeMemoryResult{S_OK};

    // The debuggee state reported to the request handlers.
    bool haveProcess{false};
    bool isProcessRunning{false};
    ThreadId lastStoppedThreadId{ThreadId::Invalid};
    bool remoteConsoleServerStarted{true}; // the result of InitializeRemoteConsoleServer()

    // Data and text results filled by the doubles.
    bool allThreadsContinued{true};                      // Continue()
    std::vector<Thread> threads;                         // GetThreads()
    std::vector<Breakpoint> breakpoints;                 // SetSourceBreakpoints() and the other Set*Breakpoints()
    std::vector<StackFrame> stackFrames;                 // GetStackTrace()
    std::vector<Scope> scopes;                           // GetScopes()
    std::vector<Variable> variables;                     // GetVariables()
    Variable evaluatedVariable;                          // Evaluate()
    std::string output;                                  // the text result or error reported by a call
    ExceptionInfo exceptionInfo;                         // GetExceptionInfo(), moved out by the double
    std::vector<Module> modules;                         // GetModules()
    size_t totalModules{0};                              // GetModules()
    std::vector<GotoTarget> gotoTargets;                 // GetGotoTarget()
    std::vector<Source> loadedSources;                   // GetLoadedSources()
    std::vector<BreakpointLocation> breakpointLocations; // GetBreakpointLocations()
    std::string memoryAddress;                           // ReadMemory()
    std::vector<uint8_t> memoryData;                     // ReadMemory()
    std::string sourceContent;                           // GetSourceContent()

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // Number of calls of the debugger functions that only have an effect on the debuggee state.
    int initializeSessionCount{0}; // InitializeDebugSession()
    int cleanupSessionCount{0};    // CleanupDebugSession()
    int startSessionCount{0};      // StartDebugSession()

    // `attach`
    int attachCount{0};
    DWORD attachedPid{0};

    // `launch`
    int launchCount{0};
    std::string launchFileExec;
    bool launchNoDebug{false};
    std::vector<std::string> launchArgs;
    std::map<std::string, std::string> launchEnv;
    std::string launchCwd;

    // `detach`, `disconnect`, `terminate` and `restart`
    std::vector<Debugger::DisconnectAction> disconnectActions;

    // `continue`
    ThreadId continueThreadId;
    bool continueSingleThread{false};

    // `next`, `stepIn` and `stepOut`
    ThreadId stepThreadId;
    StepType stepType{StepType::StepIn};
    bool stepSingleThread{false};

    // `pause`
    ThreadId pauseThreadId;

    // The source of the last call that takes one.
    Source source;

    // `setBreakpoints`
    std::vector<SourceBreakpoint> sourceBreakpoints;

    // `setFunctionBreakpoints`
    std::vector<FunctionBreakpoint> functionBreakpoints;

    // `setExceptionBreakpoints`
    std::vector<ExceptionBreakpoint> exceptionBreakpoints;

    // `exceptionInfo`
    ThreadId exceptionInfoThreadId;

    // `stackTrace`
    ThreadId stackTraceThreadId;
    FrameLevel stackTraceStartFrame;
    unsigned stackTraceMaxFrames{0};

    // `scopes`, `evaluate` and `setExpression`
    FrameId frameId;

    // `evaluate` and `setExpression`
    std::string expression;

    // `setExpression` and `setVariable`
    std::string value;

    // `setVariable`
    std::string variableName;

    // `variables` and `setVariable`
    uint32_t variablesReference{0};

    // `goto`
    ThreadId gotoThreadId;
    uint32_t gotoId{0};

    // `gotoTargets`
    int32_t gotoLine{0};
    int32_t gotoColumn{0};

    // `breakpointLocations`
    BreakpointLocation locationRange;

    // `readMemory` and `writeMemory`
    std::string memoryReference;
    int32_t memoryOffset{0};

    // `readMemory`
    uint32_t memoryCount{0};

    // `writeMemory`
    std::vector<uint8_t> writtenData;

    // `evaluate` in the internal console mode
    std::string stdinText;

    // `launch` with the `remoteConsole` console mode
    std::vector<uint32_t> remoteConsoleServerPorts;

    // Every `launch` except the one that keeps an already started `remoteConsole` server
    int closeRemoteConsoleServerCount{0};

    // `launch`, `attach` and `restart`
    int setSourceFileMapCount{0};
    std::map<std::string, std::string> sourceFileMap;

    // `modules`
    int startModule{0};
    int moduleCount{0};

    // CancelEvalRunning()
    int cancelEvalRunningCount{0};

    // Synchronizes selected debugger calls with the test that keeps a call in flight.
    std::shared_ptr<DebuggerCallBlocker> blocker;
};

// Returns the state of the ManagedDebugger test double. The doubles and the tests share it, because the
// protocol layer calls the debugger through the free functions of the ManagedDebugger namespace.
DebuggerStub &Stub();

} // namespace ProtocolTestUtil

#endif // UNIT_TESTS_PROTOCOL_DEBUGGER_TEST_STUB_H
