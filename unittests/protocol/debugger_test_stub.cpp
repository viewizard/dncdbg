// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The ManagedDebugger test double shared by the DAP protocol tests. The debugger itself
// (src/debugger/manageddebugger.cpp) is not part of the test binary, since it requires the managed debugging
// API of the debuggee process. The doubles below replace it: every double records the arguments it receives
// in the shared DebuggerStub and returns the values stored there.

#include "unittests/protocol/debugger_test_stub.h"
#include <gsl/span>
#include <utility>

namespace ProtocolTestUtil
{

DebuggerStub &Stub()
{
    static DebuggerStub stub;
    return stub;
}

} // namespace ProtocolTestUtil

namespace DNCDbg::ManagedDebugger
{
using ProtocolTestUtil::DebuggerStub;
using ProtocolTestUtil::Stub;

HRESULT Attach(DWORD pid)
{
    DebuggerStub &stub = Stub();
    stub.attachCount++;
    stub.attachedPid = pid;
    return stub.attachResult;
}

HRESULT Launch(const std::string &fileExec, bool noDebug, const std::vector<std::string> &execArgs,
               const std::map<std::string, std::string> &env, const std::string &cwd)
{
    DebuggerStub &stub = Stub();
    stub.launchCount++;
    stub.launchFileExec = fileExec;
    stub.launchNoDebug = noDebug;
    stub.launchArgs = execArgs;
    stub.launchEnv = env;
    stub.launchCwd = cwd;
    return stub.launchResult;
}

void InitializeDebugSession()
{
    Stub().initializeSessionCount++;
}

void CleanupDebugSession()
{
    Stub().cleanupSessionCount++;
}

HRESULT StartDebugSession()
{
    Stub().startSessionCount++;
    return Stub().startSessionResult;
}

HRESULT Disconnect(DisconnectAction action)
{
    DebuggerStub &stub = Stub();
    stub.disconnectActions.emplace_back(action);
    return stub.disconnectResult;
}

ThreadId GetLastStoppedThreadId()
{
    return Stub().lastStoppedThreadId;
}

HRESULT Continue(ThreadId threadId, bool singleThread, bool &allThreadsContinued)
{
    DebuggerStub &stub = Stub();
    stub.continueThreadId = threadId;
    stub.continueSingleThread = singleThread;
    allThreadsContinued = stub.allThreadsContinued;
    return stub.continueResult;
}

bool HaveProcess()
{
    return Stub().haveProcess;
}

bool IsProcessRunning()
{
    return Stub().isProcessRunning;
}

HRESULT Pause(ThreadId lastStoppedThread)
{
    DebuggerStub &stub = Stub();
    stub.pauseThreadId = lastStoppedThread;
    return stub.pauseResult;
}

HRESULT GetThreads(std::vector<Thread> &threads)
{
    threads = Stub().threads;
    return Stub().getThreadsResult;
}

HRESULT SetSourceBreakpoints(const Source &source, const std::vector<SourceBreakpoint> &sourceBreakpoints,
                             std::vector<Breakpoint> &breakpoints)
{
    DebuggerStub &stub = Stub();
    if (const auto &pBlocker = stub.blocker; pBlocker != nullptr)
    {
        std::unique_lock lock(pBlocker->mutex);
        pBlocker->condition.wait(lock, [&pBlocker]
        {
            return !pBlocker->blockSetSourceBreakpoints;
        });
    }

    stub.source = source;
    stub.sourceBreakpoints = sourceBreakpoints;
    breakpoints = stub.breakpoints;
    return stub.setSourceBreakpointsResult;
}

HRESULT SetFunctionBreakpoints(const std::vector<FunctionBreakpoint> &functionBreakpoints,
                               std::vector<Breakpoint> &breakpoints)
{
    DebuggerStub &stub = Stub();
    stub.functionBreakpoints = functionBreakpoints;
    breakpoints = stub.breakpoints;
    return stub.setFunctionBreakpointsResult;
}

HRESULT SetExceptionBreakpoints(const std::vector<ExceptionBreakpoint> &exceptionBreakpoints,
                                std::vector<Breakpoint> &breakpoints)
{
    DebuggerStub &stub = Stub();
    stub.exceptionBreakpoints = exceptionBreakpoints;
    breakpoints = stub.breakpoints;
    return stub.setExceptionBreakpointsResult;
}

HRESULT GetStackTrace(ThreadId threadId, FrameLevel startFrame, unsigned maxFrames,
                      std::vector<StackFrame> &stackFrames)
{
    DebuggerStub &stub = Stub();
    stub.stackTraceThreadId = threadId;
    stub.stackTraceStartFrame = startFrame;
    stub.stackTraceMaxFrames = maxFrames;
    stackFrames = stub.stackFrames;
    return stub.getStackTraceResult;
}

HRESULT StepCommand(ThreadId threadId, StepType stepType, bool singleThread)
{
    DebuggerStub &stub = Stub();
    stub.stepThreadId = threadId;
    stub.stepType = stepType;
    stub.stepSingleThread = singleThread;
    return stub.stepResult;
}

HRESULT GetScopes(FrameId frameId, std::vector<Scope> &scopes)
{
    DebuggerStub &stub = Stub();
    stub.frameId = frameId;
    scopes = stub.scopes;
    return stub.getScopesResult;
}

HRESULT GetVariables(uint32_t variablesReference, std::vector<Variable> &variables)
{
    DebuggerStub &stub = Stub();
    stub.variablesReference = variablesReference;
    variables = stub.variables;
    return stub.getVariablesResult;
}

HRESULT Evaluate(FrameId frameId, const std::string &expression, Variable &variable, std::string &output)
{
    DebuggerStub &stub = Stub();
    stub.frameId = frameId;
    stub.expression = expression;
    variable = stub.evaluatedVariable;
    output = stub.output;
    return stub.evaluateResult;
}

void CancelEvalRunning()
{
    DebuggerStub &stub = Stub();
    stub.cancelEvalRunningCount++;
    if (const auto &pBlocker = stub.blocker; pBlocker != nullptr)
    {
        {
            const std::scoped_lock lock(pBlocker->mutex);
            pBlocker->cancelEvalRunningCalled = true;
        }
        pBlocker->condition.notify_all();
    }
}

HRESULT SetVariable(const std::string &name, const std::string &value, uint32_t ref, std::string &output)
{
    DebuggerStub &stub = Stub();
    stub.variableName = name;
    stub.value = value;
    stub.variablesReference = ref;
    output = stub.output;
    return stub.setVariableResult;
}

HRESULT SetExpression(FrameId frameId, const std::string &expression, const std::string &value, std::string &output)
{
    DebuggerStub &stub = Stub();
    stub.frameId = frameId;
    stub.expression = expression;
    stub.value = value;
    output = stub.output;
    return stub.setExpressionResult;
}

HRESULT GetExceptionInfo(ThreadId threadId, ExceptionInfo &exceptionInfo)
{
    DebuggerStub &stub = Stub();
    stub.exceptionInfoThreadId = threadId;
    exceptionInfo = std::move(stub.exceptionInfo);
    return stub.getExceptionInfoResult;
}

void GetModules(int startModule, int moduleCount, std::vector<Module> &modules, size_t &totalModules)
{
    DebuggerStub &stub = Stub();
    stub.startModule = startModule;
    stub.moduleCount = moduleCount;
    modules = stub.modules;
    totalModules = stub.totalModules;
}

HRESULT GetGotoTarget(const Source &source, int32_t line, int32_t column, std::vector<GotoTarget> &targets,
                      std::string &output)
{
    DebuggerStub &stub = Stub();
    stub.source = source;
    stub.gotoLine = line;
    stub.gotoColumn = column;
    targets = stub.gotoTargets;
    output = stub.output;
    return stub.getGotoTargetResult;
}

HRESULT Goto(ThreadId threadId, uint32_t targetId, std::string &output)
{
    DebuggerStub &stub = Stub();
    stub.gotoThreadId = threadId;
    stub.gotoId = targetId;
    output = stub.output;
    return stub.gotoResult;
}

HRESULT GetSourceContent(const Source &source, std::string &sourceContent)
{
    DebuggerStub &stub = Stub();
    stub.source = source;
    sourceContent = stub.sourceContent;
    return stub.getSourceContentResult;
}

void GetLoadedSources(std::vector<Source> &sources)
{
    sources = Stub().loadedSources;
}

HRESULT GetBreakpointLocations(const Source &source, const BreakpointLocation &rangeToSearch,
                               std::vector<BreakpointLocation> &locations)
{
    DebuggerStub &stub = Stub();
    stub.source = source;
    stub.locationRange = rangeToSearch;
    locations = stub.breakpointLocations;
    return stub.getBreakpointLocationsResult;
}

void SetSourceFileMap(std::map<std::string, std::string> &&map)
{
    DebuggerStub &stub = Stub();
    stub.setSourceFileMapCount++;
    stub.sourceFileMap = std::move(map);
}

HRESULT ReadMemory(const std::string &memoryReference, int32_t offset, uint32_t count, std::string &address,
                   std::vector<uint8_t> &data)
{
    DebuggerStub &stub = Stub();
    stub.memoryReference = memoryReference;
    stub.memoryOffset = offset;
    stub.memoryCount = count;
    address = stub.memoryAddress;
    data = stub.memoryData;
    return stub.readMemoryResult;
}

HRESULT WriteMemory(const std::string &memoryReference, int32_t offset, const std::vector<uint8_t> &data)
{
    DebuggerStub &stub = Stub();
    stub.memoryReference = memoryReference;
    stub.memoryOffset = offset;
    stub.writtenData = data;
    return stub.writeMemoryResult;
}

void WriteStdin(gsl::span<const char> text)
{
    Stub().stdinText.assign(text.data(), text.size());
}

bool InitializeRemoteConsoleServer(uint32_t port)
{
    DebuggerStub &stub = Stub();
    stub.remoteConsoleServerPorts.emplace_back(port);
    return stub.remoteConsoleServerStarted;
}

bool CloseRemoteConsoleServer()
{
    Stub().closeRemoteConsoleServerCount++;
    return true;
}

} // namespace DNCDbg::ManagedDebugger
