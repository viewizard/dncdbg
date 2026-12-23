// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DAP requests handling (src/protocol/dap_commands.cpp). The tests send requests to the command dispatcher
// (HandleCommand()) and check the response together with the calls that the request handler made to the debugger.
//
// The debugger itself (src/debugger/manageddebugger.cpp) is not part of the test binary, since it requires the
// managed debugging API of the debuggee process. It is replaced by the test double below, which records every call
// and returns the results prepared by the test. The protocol helpers that the request handlers rely on
// (protocol/internal_helpers.cpp and protocol/to_json.cpp) are compiled into the test binary as is.

#include "../utils/filesystem_test_util.h"
#include "config/config.h"
#include "debugger/manageddebugger.h"
#include "protocol/dap_commands.h"
#include "protocol/internal_helpers.h"
#include "utils/filesystem.h"
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <gsl/span>
#include <gtest/gtest.h>
#include <json/json.hpp>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace
{

using nlohmann::json;

namespace Config = DNCDbg::Config;
namespace DAP = DNCDbg::DAP;
namespace Debugger = DNCDbg::ManagedDebugger;

using DNCDbg::Breakpoint;
using DNCDbg::BreakpointLocation;
using DNCDbg::ExceptionBreakpoint;
using DNCDbg::ExceptionBreakpointFilter;
using DNCDbg::ExceptionCategory;
using DNCDbg::ExceptionDetails;
using DNCDbg::ExceptionInfo;
using DNCDbg::FrameId;
using DNCDbg::FrameLevel;
using DNCDbg::FunctionBreakpoint;
using DNCDbg::GotoTarget;
using DNCDbg::HitCondition;
using DNCDbg::HitConditionOp;
using DNCDbg::Module;
using DNCDbg::Scope;
using DNCDbg::Source;
using DNCDbg::SourceBreakpoint;
using DNCDbg::StackFrame;
using DNCDbg::StepType;
using DNCDbg::SymbolStatus;
using DNCDbg::Thread;
using DNCDbg::ThreadId;
using DNCDbg::Variable;

// The state of the ManagedDebugger test double (see the doubles in namespace DNCDbg::ManagedDebugger below). The
// DAP request handlers call the ManagedDebugger API; the doubles record the arguments of every call in this
// structure and return the values stored in it, so a test can check what the protocol layer passed to the debugger
// and how the debugger results are turned into the response.
struct DebuggerStub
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
};

// Returns the state of the ManagedDebugger test double. The doubles and the tests share it, because the protocol
// layer calls the debugger through the free functions of the ManagedDebugger namespace.
DebuggerStub &Stub()
{
    static DebuggerStub stub;
    return stub;
}

} // unnamed namespace

namespace DNCDbg::ManagedDebugger
{

// The doubles below replace debugger/manageddebugger.cpp. Every double records the arguments it receives in the
// shared DebuggerStub and returns the values stored there.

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

namespace
{

namespace fs = std::filesystem;

// The result of a DAP request: the status code returned by the command dispatcher and the response body
// filled by the request handler.
struct Response
{
    HRESULT hr{S_OK};
    json body;
};

// Sends a request to the command dispatcher. Unlike HandleCommandJSON() (protocol/dap.cpp), the JSON exceptions
// thrown by a handler for malformed arguments are not converted into a failed response here, so that a test can
// check them directly.
Response Send(const std::string &command, const json &arguments = json::object())
{
    Response response;
    response.body = json::object();
    response.hr = DAP::HandleCommand(command, arguments, response.body);
    return response;
}

// Writes the `content` text into the file `path`, creating the parent directories.
void WriteTestFile(const fs::path &path, std::string_view content)
{
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    ASSERT_FALSE(ec) << path.u8string() << ": " << ec.message();

    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(content.data(), static_cast<std::streamsize>(content.size()));
    ASSERT_FALSE(file.fail()) << path.u8string();
}

// A launchSettings.json content with two profiles: `Tool`, which the debugger selects by name only, and `Demo`,
// which is the first profile with `"commandName": "Project"` and sets every property that the debugger applies.
constexpr std::string_view launchSettingsContent = R"({
    "profiles": {
        "Tool": {
            "commandName": "Executable",
            "executablePath": "bin/tool"
        },
        "Demo": {
            "commandName": "Project",
            "executablePath": "/app/profile-app",
            "workingDirectory": "/app/profile-dir",
            "commandLineArgs": "--flag \"two words\"",
            "environmentVariables": {
                "PROFILE_VARIABLE": "profile-value",
                "SHARED_VARIABLE": "profile-value"
            },
            "applicationUrl": "http://localhost:5000"
        }
    }
})";

// The error message of a hit condition that can't be parsed (see ParseHitCondition() in protocol/dap_commands.cpp).
constexpr std::string_view invalidHitConditionMessage =
    "Invalid hit condition. Supported hit conditions: <N, <=N, ==N, >N, N or >=N, and %N, where N is an integer "
    "within the range 0 - 4294967295";

// A `launch` with the `remoteConsole` console mode keeps the port of the server it started for the whole process
// (see GetPreviousRemoteConsoleServerPort() in protocol/dap_commands.cpp), so every test that starts the server
// uses a port of its own: the server is then started anew, whatever order the tests run in.
constexpr uint32_t startServerPort = 41101;      // LaunchStartsRemoteConsoleServer
constexpr uint32_t keepServerPort = 41102;       // RestartKeepsRemoteConsoleServerForSamePort
constexpr uint32_t changedServerOldPort = 41103; // RestartReinitializesRemoteConsoleServerWhenPortChanges
constexpr uint32_t changedServerNewPort = 41104;
constexpr uint32_t retriedServerPort = 41105;      // LaunchRetriesRemoteConsoleServerAfterFailure
constexpr uint32_t environmentConsolePort = 41106; // LaunchUsesConsoleFromSessionEnvironment
constexpr uint32_t failedServerPort = 41107;       // LaunchReportsRemoteConsoleServerFailure

// A DAP request handling test. The session state gates and the configuration are global state, so every test
// starts from the state of a freshly started debugger.
class DapCommandsTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        // The gates of the initialization sequence (see protocol/internal_helpers.h).
        DAP::GetInitialized() = false;
        DAP::GetConfigurationDone() = false;
        DAP::GetProcessSetupComplete() = false;

        // The session options, which the `initialize`, `launch` and `attach` requests change.
        Config::Initialize({});
        Config::SetRunningViaVsDbgUI(false);
        Config::SetJustMyCode(true);
        Config::SetStepFiltering(true);
        Config::SetStopAtEntry(false);
        Config::SetSuppressJITOptimizations(false);
        Config::SetEvalFlags(Config::evalDefaults);
        Config::SetLinesStartAt1(true);
        Config::SetColumnsStartAt1(true);
        Config::SetSupportsMemoryReferences(false);

        Stub() = DebuggerStub{};
    }

    // Runs the `initialize` request that starts the initialization sequence of a debug session.
    static void InitializeSession(const json &arguments = json::object())
    {
        const Response response = Send("initialize", arguments);
        ASSERT_EQ(response.hr, S_OK);
    }

    // Runs the requests of the initialization sequence that precede `launch` or `attach`.
    static void PrepareLaunch(const json &initializeArguments = json::object())
    {
        InitializeSession(initializeArguments);
        const Response response = Send("configurationDone");
        ASSERT_EQ(response.hr, S_OK);
    }

    // Runs the complete initialization sequence of a debug session: `initialize`, `configurationDone` and `launch`
    // with the "/app/app" program unless the `launchArguments` provide their own `program` option.
    static void LaunchSession(const json &launchArguments = json::object())
    {
        PrepareLaunch();

        json arguments = launchArguments;
        if (!arguments.contains("program"))
        {
            arguments.emplace("program", "/app/app");
        }
        const Response response = Send("launch", arguments);
        ASSERT_EQ(response.hr, S_OK);
    }
};

// -----------------------------------------------------------------------------
// Command dispatch
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, UnsupportedCommandIsReported)
{
    const Response response = Send("notACommand");
    EXPECT_EQ(response.hr, E_NOTIMPL);
    EXPECT_EQ(response.body.at("message"), "Request 'notACommand' is not supported.");
}

TEST_F(DapCommandsTest, EmptyCommandIsNotSupported)
{
    const Response response = Send(std::string());
    EXPECT_EQ(response.hr, E_NOTIMPL);
    EXPECT_EQ(response.body.at("message"), "Request '' is not supported.");
}

TEST_F(DapCommandsTest, MalformedRequestArgumentsThrowJSONExceptions)
{
    PrepareLaunch();

    // The request options are read with json::at() and json::value(), which require an object of arguments.
    // HandleCommandJSON() (protocol/dap.cpp) converts the exception into a failed response.
    EXPECT_THROW(Send("attach", 42), json::exception);
    EXPECT_THROW(Send("setBreakpoints", json::array()), json::exception);
    EXPECT_THROW(Send("initialize", "not an object"), json::exception);
}

// -----------------------------------------------------------------------------
// initialize
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, InitializeStartsInitializationSequenceAndReportsCapabilities)
{
    const Response response = Send("initialize");
    ASSERT_EQ(response.hr, S_OK);

    EXPECT_EQ(Stub().initializeSessionCount, 1);
    EXPECT_TRUE(DAP::GetInitialized());
    EXPECT_FALSE(DAP::GetConfigurationDone());
    EXPECT_FALSE(DAP::GetProcessSetupComplete());

    EXPECT_EQ(response.body.at("supportsConfigurationDoneRequest"), true);
    EXPECT_EQ(response.body.at("supportsFunctionBreakpoints"), true);
    EXPECT_EQ(response.body.at("supportsConditionalBreakpoints"), true);
    EXPECT_EQ(response.body.at("supportsHitConditionalBreakpoints"), true);
    EXPECT_EQ(response.body.at("supportsLogPoints"), true);
    EXPECT_EQ(response.body.at("supportsSetVariable"), true);
    EXPECT_EQ(response.body.at("supportsSetExpression"), true);
    EXPECT_EQ(response.body.at("supportTerminateDebuggee"), true);
    EXPECT_EQ(response.body.at("supportsTerminateRequest"), true);
    EXPECT_EQ(response.body.at("supportsCancelRequest"), true);
    EXPECT_EQ(response.body.at("supportsExceptionInfoRequest"), true);
    EXPECT_EQ(response.body.at("supportsExceptionFilterOptions"), true);
    EXPECT_EQ(response.body.at("supportsExceptionOptions"), false);
    EXPECT_EQ(response.body.at("supportsModulesRequest"), true);
    EXPECT_EQ(response.body.at("supportsGotoTargetsRequest"), true);
    EXPECT_EQ(response.body.at("supportsSingleThreadExecutionRequests"), true);
    EXPECT_EQ(response.body.at("supportsLoadedSourcesRequest"), true);
    EXPECT_EQ(response.body.at("supportsBreakpointLocationsRequest"), true);
    EXPECT_EQ(response.body.at("supportsReadMemoryRequest"), true);
    EXPECT_EQ(response.body.at("supportsWriteMemoryRequest"), true);
    // The VS Code IDE can't restart a debug session, so the capability is advertised only outside of it.
    EXPECT_EQ(response.body.at("supportsRestartRequest"), true);
}

TEST_F(DapCommandsTest, InitializeReportsExceptionBreakpointFilters)
{
    const Response response = Send("initialize");
    ASSERT_EQ(response.hr, S_OK);

    const json &filters = response.body.at("exceptionBreakpointFilters");
    ASSERT_EQ(filters.size(), 3U);
    EXPECT_EQ(filters.at(0).at("filter"), "all");
    EXPECT_EQ(filters.at(0).at("label"), "all");
    EXPECT_EQ(filters.at(1).at("filter"), "unhandled");
    EXPECT_EQ(filters.at(1).at("label"), "unhandled");
    EXPECT_EQ(filters.at(2).at("filter"), "user-unhandled");
    EXPECT_EQ(filters.at(2).at("label"), "user-unhandled");
}

TEST_F(DapCommandsTest, InitializeOmitsRestartRequestUnderVsDbgUi)
{
    Config::SetRunningViaVsDbgUI(true);

    const Response response = Send("initialize");
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_FALSE(response.body.contains("supportsRestartRequest"));
}

TEST_F(DapCommandsTest, InitializeAppliesDefaultClientNumbering)
{
    const Response response = Send("initialize");
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_TRUE(Config::GetLinesStartAt1());
    EXPECT_TRUE(Config::GetColumnsStartAt1());
    EXPECT_FALSE(Config::GetSupportsMemoryReferences());
}

TEST_F(DapCommandsTest, InitializeAppliesClientNumberingOptions)
{
    const Response response =
        Send("initialize", {{"linesStartAt1", false}, {"columnsStartAt1", false}, {"supportsMemoryReferences", true}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_FALSE(Config::GetLinesStartAt1());
    EXPECT_FALSE(Config::GetColumnsStartAt1());
    EXPECT_TRUE(Config::GetSupportsMemoryReferences());
}

TEST_F(DapCommandsTest, InitializeRejectsRepeatedInitializeDuringInitializationSequence)
{
    InitializeSession();

    const Response response = Send("initialize");
    EXPECT_EQ(response.hr, E_UNEXPECTED);
    EXPECT_EQ(response.body.at("message"), "The initialization sequence is already in progress.");
    EXPECT_EQ(Stub().initializeSessionCount, 1);
}

TEST_F(DapCommandsTest, InitializeRejectsNewSessionWhileDebugSessionIsActive)
{
    PrepareLaunch();
    // The debuggee is still being debugged, e.g. the debug session was started by another debugger client.
    Stub().haveProcess = true;

    const Response response = Send("initialize");
    EXPECT_EQ(response.hr, E_UNEXPECTED);
    EXPECT_EQ(response.body.at("message"), "Can't start a new debug session while another debug session is active.");
    EXPECT_EQ(Stub().initializeSessionCount, 1);
}

TEST_F(DapCommandsTest, InitializeStartsNewInitializationSequenceAfterDebugSessionEnded)
{
    LaunchSession();
    ASSERT_TRUE(DAP::GetProcessSetupComplete());
    ASSERT_TRUE(DAP::GetConfigurationDone());

    const Response response = Send("initialize");
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_TRUE(DAP::GetInitialized());
    EXPECT_FALSE(DAP::GetConfigurationDone());
    EXPECT_FALSE(DAP::GetProcessSetupComplete());
    EXPECT_EQ(Stub().initializeSessionCount, 2);
}

// -----------------------------------------------------------------------------
// configurationDone
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, ConfigurationDoneMarksConfigurationComplete)
{
    InitializeSession();

    const Response response = Send("configurationDone");
    EXPECT_EQ(response.hr, S_OK);
    EXPECT_TRUE(DAP::GetConfigurationDone());
    EXPECT_TRUE(response.body.empty());
}

// -----------------------------------------------------------------------------
// launch
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, LaunchRejectsRequestBeforeInitialize)
{
    const Response response = Send("launch", {{"program", "/app/app"}});
    EXPECT_EQ(response.hr, E_UNEXPECTED);
    EXPECT_EQ(response.body.at("message"), "The 'initialize' request must be sent first.");
    EXPECT_EQ(Stub().launchCount, 0);
    EXPECT_EQ(Stub().startSessionCount, 0);
}

TEST_F(DapCommandsTest, LaunchRejectsRequestDuringRestartSequence)
{
    LaunchSession();

    const Response response = Send("launch", {{"program", "/app/app"}});
    EXPECT_EQ(response.hr, E_UNEXPECTED);
    EXPECT_EQ(response.body.at("message"),
              "Can't be used as part of the restart sequence. Use the 'restart' request instead.");
    EXPECT_EQ(Stub().launchCount, 1);
}

TEST_F(DapCommandsTest, LaunchRequiresProgramOption)
{
    PrepareLaunch();

    const Response response = Send("launch");
    EXPECT_EQ(response.hr, E_INVALIDARG);
    EXPECT_EQ(response.body.at("message"), "The 'program' option is required.");
    EXPECT_EQ(Stub().launchCount, 0);
}

TEST_F(DapCommandsTest, LaunchRejectsNonStringProgramOption)
{
    PrepareLaunch();

    const Response response = Send("launch", {{"program", 5}});
    EXPECT_EQ(response.hr, E_INVALIDARG);
    EXPECT_EQ(response.body.at("message"), "The 'program' option must be a string.");
    EXPECT_EQ(Stub().launchCount, 0);
}

TEST_F(DapCommandsTest, LaunchPassesOptionsToDebugger)
{
    PrepareLaunch();

    const Response response =
        Send("launch", {{"program", "/app/app"}, {"args", {"first", "second"}}, {"cwd", "/app"}, {"noDebug", true}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().launchCount, 1);
    EXPECT_EQ(Stub().launchFileExec, "/app/app");
    EXPECT_TRUE(Stub().launchNoDebug);
    EXPECT_EQ(Stub().launchArgs, (std::vector<std::string>{"first", "second"}));
    EXPECT_TRUE(Stub().launchEnv.empty());
    EXPECT_EQ(Stub().launchCwd, "/app");
    EXPECT_EQ(Stub().startSessionCount, 1);
    EXPECT_TRUE(DAP::GetProcessSetupComplete());
    EXPECT_FALSE(DAP::GetInitialized());
}

TEST_F(DapCommandsTest, LaunchUsesDebuggerDefaultsForOmittedOptions)
{
    PrepareLaunch();

    const Response response = Send("launch", {{"program", "/app/app"}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_FALSE(Stub().launchNoDebug);
    EXPECT_TRUE(Stub().launchArgs.empty());
    EXPECT_TRUE(Stub().launchCwd.empty());
}

TEST_F(DapCommandsTest, LaunchSplitsStringArgsOption)
{
    PrepareLaunch();

    const Response response = Send("launch", {{"program", "/app/app"}, {"args", "first \"second value\" third"}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().launchArgs, (std::vector<std::string>{"first", "second value", "third"}));
}

TEST_F(DapCommandsTest, LaunchRejectsMalformedArgsOption)
{
    PrepareLaunch();

    const Response numberArgs = Send("launch", {{"program", "/app/app"}, {"args", 5}});
    EXPECT_EQ(numberArgs.hr, E_INVALIDARG);
    EXPECT_EQ(numberArgs.body.at("message"), "The 'args' option must be a string or an array of strings.");

    const Response mixedArgs = Send("launch", {{"program", "/app/app"}, {"args", {"first", 5}}});
    EXPECT_EQ(mixedArgs.hr, E_INVALIDARG);
    EXPECT_EQ(mixedArgs.body.at("message"), "The 'args' option must be a string or an array of strings.");
    EXPECT_EQ(Stub().launchCount, 0);
}

TEST_F(DapCommandsTest, LaunchRejectsNonStringCwdOption)
{
    PrepareLaunch();

    const Response response = Send("launch", {{"program", "/app/app"}, {"cwd", 5}});
    EXPECT_EQ(response.hr, E_INVALIDARG);
    EXPECT_EQ(response.body.at("message"), "The 'cwd' option must be a string.");
    EXPECT_EQ(Stub().launchCount, 0);
}

TEST_F(DapCommandsTest, LaunchRunsDllThroughDotnet)
{
    PrepareLaunch();

    const Response response = Send("launch", {{"program", "/app/app.dll"}, {"args", {"--flag"}}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().launchFileExec, "dotnet");
    EXPECT_EQ(Stub().launchArgs, (std::vector<std::string>{"/app/app.dll", "--flag"}));
}

TEST_F(DapCommandsTest, LaunchReportsDebuggerFailure)
{
    PrepareLaunch();
    Stub().launchResult = E_FAIL;

    const Response response = Send("launch", {{"program", "/app/app"}});
    EXPECT_EQ(response.hr, E_FAIL);
    EXPECT_EQ(Stub().launchCount, 1);
    EXPECT_EQ(Stub().startSessionCount, 0);
    EXPECT_FALSE(DAP::GetProcessSetupComplete());
    EXPECT_TRUE(DAP::GetInitialized());
}

TEST_F(DapCommandsTest, LaunchReportsStartDebugSessionFailure)
{
    PrepareLaunch();
    Stub().startSessionResult = E_UNEXPECTED;

    const Response response = Send("launch", {{"program", "/app/app"}});
    EXPECT_EQ(response.hr, E_UNEXPECTED);
    EXPECT_EQ(Stub().launchCount, 1);
    EXPECT_EQ(Stub().startSessionCount, 1);
    EXPECT_FALSE(DAP::GetProcessSetupComplete());
}

TEST_F(DapCommandsTest, LaunchAppliesSessionOptions)
{
    PrepareLaunch();

    const Response response = Send("launch", {{"program", "/app/app"},
                                              {"justMyCode", false},
                                              {"enableStepFiltering", false},
                                              {"stopAtEntry", true},
                                              {"suppressJITOptimizations", true}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_FALSE(Config::GetJustMyCode());
    EXPECT_FALSE(Config::GetStepFiltering());
    EXPECT_TRUE(Config::GetStopAtEntry());
    EXPECT_TRUE(Config::GetSuppressJITOptimizations());
}

TEST_F(DapCommandsTest, LaunchAppliesDefaultSessionOptions)
{
    PrepareLaunch();
    // The values of a previous debug session, which the `launch` request must reset to the defaults.
    Config::SetJustMyCode(false);
    Config::SetStepFiltering(false);
    Config::SetStopAtEntry(true);
    Config::SetSuppressJITOptimizations(true);
    Config::SetEvalFlags(Config::evalNoFuncEval | Config::evalNoToString | Config::evalShowRawValues);

    const Response response = Send("launch", {{"program", "/app/app"}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_TRUE(Config::GetJustMyCode());
    EXPECT_TRUE(Config::GetStepFiltering());
    EXPECT_FALSE(Config::GetStopAtEntry());
    EXPECT_FALSE(Config::GetSuppressJITOptimizations());
    EXPECT_EQ(Config::GetEvalFlags(), Config::evalDefaults);
}

TEST_F(DapCommandsTest, LaunchDisablesImplicitFunctionEvaluation)
{
    PrepareLaunch();

    const Response response =
        Send("launch", {{"program", "/app/app"},
                        {"expressionEvaluationOptions", {{"allowImplicitFuncEval", false}, {"allowToString", false}}}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Config::GetEvalFlags(), Config::evalNoFuncEval | Config::evalNoToString);
}

TEST_F(DapCommandsTest, LaunchDisablesToStringIndependently)
{
    PrepareLaunch();

    const Response response =
        Send("launch", {{"program", "/app/app"}, {"expressionEvaluationOptions", {{"allowToString", false}}}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Config::GetEvalFlags(), Config::evalNoToString);
}

TEST_F(DapCommandsTest, LaunchEnablesRawValues)
{
    PrepareLaunch();

    const Response response =
        Send("launch", {{"program", "/app/app"}, {"expressionEvaluationOptions", {{"showRawValues", true}}}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Config::GetEvalFlags(), Config::evalShowRawValues);
}

TEST_F(DapCommandsTest, LaunchAppliesSessionEnvironment)
{
    PrepareLaunch();

    const Response response = Send(
        "launch", {{"program", "/app/app"}, {"env", {{"DNCDBG_STACKTRACE_LIMIT", "7"}, {"APP_VARIABLE", "value"}}}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Config::GetStackTraceLimit(), 7U);
    EXPECT_EQ(Stub().launchEnv.at("DNCDBG_STACKTRACE_LIMIT"), "7");
    EXPECT_EQ(Stub().launchEnv.at("APP_VARIABLE"), "value");
}

TEST_F(DapCommandsTest, LaunchIgnoresNonObjectSessionEnvironment)
{
    PrepareLaunch();

    const Response response = Send("launch", {{"program", "/app/app"}, {"env", 5}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_TRUE(Stub().launchEnv.empty());
}

TEST_F(DapCommandsTest, LaunchIgnoresNonStringSessionEnvironmentValue)
{
    PrepareLaunch();

    const Response response = Send("launch", {{"program", "/app/app"}, {"env", {{"APP_VARIABLE", 5}}}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_TRUE(Stub().launchEnv.empty());
}

TEST_F(DapCommandsTest, LaunchAppliesSourceFileMap)
{
    PrepareLaunch();

    const Response response = Send("launch", {{"program", "/app/app"}, {"sourceFileMap", {{"/build", "/src"}}}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().setSourceFileMapCount, 1);
    EXPECT_EQ(Stub().sourceFileMap, (std::map<std::string, std::string>{{"/build", "/src"}}));
}

TEST_F(DapCommandsTest, LaunchIgnoresMalformedSourceFileMap)
{
    PrepareLaunch();

    const Response response = Send("launch", {{"program", "/app/app"}, {"sourceFileMap", {"not an object"}}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().setSourceFileMapCount, 1);
    EXPECT_TRUE(Stub().sourceFileMap.empty());
}

// -----------------------------------------------------------------------------
// launch: the `console` option
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, LaunchClosesRemoteConsoleServerForDefaultConsole)
{
    PrepareLaunch();

    const Response response = Send("launch", {{"program", "/app/app"}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().closeRemoteConsoleServerCount, 1);
    EXPECT_TRUE(Stub().remoteConsoleServerPorts.empty());
}

TEST_F(DapCommandsTest, LaunchStartsRemoteConsoleServer)
{
    PrepareLaunch();

    const json arguments = {{"program", "/app/app"},
                            {"console", "remoteConsole"},
                            {"env", {{"DNCDBG_REMOTECONSOLE_PORT", std::to_string(startServerPort)}}}};
    const Response response = Send("launch", arguments);
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().remoteConsoleServerPorts, (std::vector<uint32_t>{startServerPort}));
    // The server of a previous debug session is closed before the new one is started.
    EXPECT_EQ(Stub().closeRemoteConsoleServerCount, 1);
}

TEST_F(DapCommandsTest, LaunchUsesConsoleFromSessionEnvironment)
{
    PrepareLaunch();

    // The DNCDBG_CONSOLE environment variable takes precedence over the `console` option.
    const Response response =
        Send("launch", {{"program", "/app/app"},
                        {"console", "internalConsole"},
                        {"env",
                         {{"DNCDBG_CONSOLE", "remoteConsole"},
                          {"DNCDBG_REMOTECONSOLE_PORT", std::to_string(environmentConsolePort)}}}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().remoteConsoleServerPorts, (std::vector<uint32_t>{environmentConsolePort}));
    EXPECT_EQ(Stub().closeRemoteConsoleServerCount, 1);
}

TEST_F(DapCommandsTest, LaunchReportsRemoteConsoleServerFailure)
{
    PrepareLaunch();
    Stub().remoteConsoleServerStarted = false;

    const Response response =
        Send("launch", {{"program", "/app/app"},
                        {"console", "remoteConsole"},
                        {"env", {{"DNCDBG_REMOTECONSOLE_PORT", std::to_string(failedServerPort)}}}});
    EXPECT_EQ(response.hr, INET_E_CANNOT_CONNECT);
    EXPECT_EQ(Stub().launchCount, 0);
    EXPECT_FALSE(DAP::GetProcessSetupComplete());
}

TEST_F(DapCommandsTest, LaunchRetriesRemoteConsoleServerAfterFailure)
{
    PrepareLaunch();
    Stub().remoteConsoleServerStarted = false;
    const Response failed =
        Send("launch", {{"program", "/app/app"},
                        {"console", "remoteConsole"},
                        {"env", {{"DNCDBG_REMOTECONSOLE_PORT", std::to_string(retriedServerPort)}}}});
    ASSERT_EQ(failed.hr, INET_E_CANNOT_CONNECT);

    // The failed port is not remembered, so the next request starts the server again.
    Stub().remoteConsoleServerStarted = true;
    const Response response =
        Send("launch", {{"program", "/app/app"},
                        {"console", "remoteConsole"},
                        {"env", {{"DNCDBG_REMOTECONSOLE_PORT", std::to_string(retriedServerPort)}}}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().remoteConsoleServerPorts, (std::vector<uint32_t>{retriedServerPort, retriedServerPort}));
}

TEST_F(DapCommandsTest, LaunchAcceptsUnsupportedPlatformConsoleMode)
{
    PrepareLaunch();

    // The `externalTerminal` console mode is supported on Windows only, but the request succeeds everywhere.
    const Response response = Send("launch", {{"program", "/app/app"}, {"console", "externalTerminal"}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().launchCount, 1);
    EXPECT_TRUE(Stub().remoteConsoleServerPorts.empty());
}

// -----------------------------------------------------------------------------
// launch: the launchSettings.json profile
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, LaunchAppliesDefaultLaunchSettingsProfile)
{
    FileSystemTestUtil::TestDirectory dir;
    WriteTestFile(dir.Path() / "Properties" / "launchSettings.json", launchSettingsContent);

    PrepareLaunch();
    // The `Tool` profile is not a Project profile, so the `Demo` profile is selected. The `cwd` option of the
    // request takes precedence over the `workingDirectory` property of the profile.
    const Response response = Send("launch", {{"cwd", dir.Path().u8string()}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().launchFileExec, "/app/profile-app");
    EXPECT_EQ(Stub().launchCwd, dir.Path().u8string());
    EXPECT_EQ(Stub().launchArgs, (std::vector<std::string>{"--flag", "two words"}));
    EXPECT_EQ(Stub().launchEnv.at("PROFILE_VARIABLE"), "profile-value");
    EXPECT_EQ(Stub().launchEnv.at("SHARED_VARIABLE"), "profile-value");
    EXPECT_EQ(Stub().launchEnv.at("ASPNETCORE_URLS"), "http://localhost:5000");
}

TEST_F(DapCommandsTest, LaunchAppliesProfileWorkingDirectoryWithoutRequestCwd)
{
    FileSystemTestUtil::TestDirectory dir;
    const fs::path settingsPath = dir.Path() / "launchSettings.json";
    WriteTestFile(settingsPath, launchSettingsContent);

    PrepareLaunch();
    const Response response = Send("launch", {{"launchSettingsFilePath", settingsPath.u8string()}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().launchFileExec, "/app/profile-app");
    EXPECT_EQ(Stub().launchCwd, "/app/profile-dir");
}

TEST_F(DapCommandsTest, LaunchAppliesNamedLaunchSettingsProfile)
{
    FileSystemTestUtil::TestDirectory dir;
    WriteTestFile(dir.Path() / "Properties" / "launchSettings.json", launchSettingsContent);

    PrepareLaunch();
    const Response response = Send("launch", {{"cwd", dir.Path().u8string()}, {"launchSettingsProfile", "Tool"}});
    ASSERT_EQ(response.hr, S_OK);

    // The relative `executablePath` of the profile is resolved against the directory of launchSettings.json.
    std::string expectedProgram = dir.Path().u8string();
    expectedProgram.push_back(DNCDbg::FileSystem::pathSeparator);
    expectedProgram.append("Properties");
    expectedProgram.push_back(DNCDbg::FileSystem::pathSeparator);
    expectedProgram.append("bin/tool");
    EXPECT_EQ(Stub().launchFileExec, expectedProgram);
    EXPECT_EQ(Stub().launchCwd, dir.Path().u8string());
    EXPECT_TRUE(Stub().launchArgs.empty());
    EXPECT_TRUE(Stub().launchEnv.empty());
}

TEST_F(DapCommandsTest, LaunchSkipsLaunchSettingsForNullProfile)
{
    FileSystemTestUtil::TestDirectory dir;
    WriteTestFile(dir.Path() / "Properties" / "launchSettings.json", launchSettingsContent);

    PrepareLaunch();
    const Response response =
        Send("launch",
             {{"program", "/app/request-app"}, {"cwd", dir.Path().u8string()}, {"launchSettingsProfile", nullptr}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().launchFileExec, "/app/request-app");
    EXPECT_TRUE(Stub().launchArgs.empty());
    EXPECT_TRUE(Stub().launchEnv.empty());
}

TEST_F(DapCommandsTest, LaunchSkipsLaunchSettingsForEmptyProfile)
{
    FileSystemTestUtil::TestDirectory dir;
    WriteTestFile(dir.Path() / "Properties" / "launchSettings.json", launchSettingsContent);

    PrepareLaunch();
    const Response response = Send(
        "launch", {{"program", "/app/request-app"}, {"cwd", dir.Path().u8string()}, {"launchSettingsProfile", ""}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().launchFileExec, "/app/request-app");
    EXPECT_TRUE(Stub().launchArgs.empty());
    EXPECT_TRUE(Stub().launchEnv.empty());
}

TEST_F(DapCommandsTest, LaunchPrefersRequestOptionsOverLaunchSettingsProfile)
{
    FileSystemTestUtil::TestDirectory dir;
    WriteTestFile(dir.Path() / "Properties" / "launchSettings.json", launchSettingsContent);

    PrepareLaunch();
    const Response response =
        Send("launch", {{"program", "/app/request-app"},
                        {"cwd", dir.Path().u8string()},
                        {"args", {"--request-flag"}},
                        {"env", {{"SHARED_VARIABLE", "request-value"}, {"ASPNETCORE_URLS", "http://localhost:6000"}}}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().launchFileExec, "/app/request-app");
    EXPECT_EQ(Stub().launchCwd, dir.Path().u8string());
    EXPECT_EQ(Stub().launchArgs, (std::vector<std::string>{"--request-flag"}));
    EXPECT_EQ(Stub().launchEnv.at("SHARED_VARIABLE"), "request-value");
    // The variables of the profile are applied only when the request does not set them.
    EXPECT_EQ(Stub().launchEnv.at("PROFILE_VARIABLE"), "profile-value");
    EXPECT_EQ(Stub().launchEnv.at("ASPNETCORE_URLS"), "http://localhost:6000");
}

TEST_F(DapCommandsTest, LaunchRejectsNonStringLaunchSettingsOptions)
{
    PrepareLaunch();

    const Response profileResponse = Send("launch", {{"program", "/app/app"}, {"launchSettingsProfile", 5}});
    EXPECT_EQ(profileResponse.hr, E_INVALIDARG);
    EXPECT_EQ(profileResponse.body.at("message"), "The 'launchSettingsProfile' option must be a string or null.");

    const Response pathResponse = Send("launch", {{"program", "/app/app"}, {"launchSettingsFilePath", 5}});
    EXPECT_EQ(pathResponse.hr, E_INVALIDARG);
    EXPECT_EQ(pathResponse.body.at("message"), "The 'launchSettingsFilePath' option must be a string or null.");
    EXPECT_EQ(Stub().launchCount, 0);
}

TEST_F(DapCommandsTest, LaunchReportsMissingExplicitLaunchSettingsFile)
{
    FileSystemTestUtil::TestDirectory dir;
    const std::string missingPath = (dir.Path() / "missing.json").u8string();

    PrepareLaunch();
    const Response response = Send("launch", {{"program", "/app/app"}, {"launchSettingsFilePath", missingPath}});
    EXPECT_EQ(response.hr, E_INVALIDARG);
    EXPECT_EQ(response.body.at("message"), "Can't open the launchSettings.json file '" + missingPath + "'.");
    EXPECT_EQ(Stub().launchCount, 0);
}

TEST_F(DapCommandsTest, LaunchReportsUnparsableLaunchSettingsFile)
{
    FileSystemTestUtil::TestDirectory dir;
    const fs::path settingsPath = dir.Path() / "launchSettings.json";
    WriteTestFile(settingsPath, "{ not a JSON file");

    PrepareLaunch();
    const Response response =
        Send("launch", {{"program", "/app/app"}, {"launchSettingsFilePath", settingsPath.u8string()}});
    EXPECT_EQ(response.hr, E_INVALIDARG);
    EXPECT_EQ(response.body.at("message"),
              "Can't parse the launchSettings.json file '" + settingsPath.u8string() + "'.");
}

TEST_F(DapCommandsTest, LaunchReportsLaunchSettingsWithoutProfiles)
{
    FileSystemTestUtil::TestDirectory dir;
    const fs::path settingsPath = dir.Path() / "launchSettings.json";
    WriteTestFile(settingsPath, R"({"profiles": {}})");

    PrepareLaunch();
    const Response response =
        Send("launch", {{"program", "/app/app"}, {"launchSettingsFilePath", settingsPath.u8string()}});
    EXPECT_EQ(response.hr, E_INVALIDARG);
    EXPECT_EQ(response.body.at("message"),
              "Can't find profiles in the launchSettings.json file '" + settingsPath.u8string() + "'.");
    EXPECT_EQ(Stub().launchCount, 0);
}

TEST_F(DapCommandsTest, LaunchReportsMissingNamedLaunchSettingsProfile)
{
    FileSystemTestUtil::TestDirectory dir;
    const fs::path settingsPath = dir.Path() / "launchSettings.json";
    WriteTestFile(settingsPath, launchSettingsContent);

    PrepareLaunch();
    const Response response =
        Send("launch", {{"launchSettingsFilePath", settingsPath.u8string()}, {"launchSettingsProfile", "Missing"}});
    EXPECT_EQ(response.hr, E_INVALIDARG);
    EXPECT_EQ(response.body.at("message"),
              "Can't find the 'Missing' profile in the launchSettings.json file '" + settingsPath.u8string() + "'.");
}

TEST_F(DapCommandsTest, LaunchRejectsUnsupportedLaunchSettingsProfileCommandName)
{
    FileSystemTestUtil::TestDirectory dir;
    const fs::path settingsPath = dir.Path() / "launchSettings.json";
    WriteTestFile(settingsPath, R"({"profiles": {"Web": {"commandName": "IISExpress"}}})");

    PrepareLaunch();
    const Response response =
        Send("launch", {{"launchSettingsFilePath", settingsPath.u8string()}, {"launchSettingsProfile", "Web"}});
    EXPECT_EQ(response.hr, E_INVALIDARG);
    EXPECT_EQ(response.body.at("message"),
              "The 'Web' profile in the launchSettings.json file '" +
                  settingsPath.u8string() +
                  "' has an unsupported 'commandName' value: only 'Project' and 'Executable' are supported.");
}

TEST_F(DapCommandsTest, LaunchReportsMissingProjectLaunchSettingsProfile)
{
    FileSystemTestUtil::TestDirectory dir;
    const fs::path settingsPath = dir.Path() / "launchSettings.json";
    WriteTestFile(settingsPath, R"({"profiles": {"Tool": {"commandName": "Executable"}}})");

    PrepareLaunch();
    const Response response =
        Send("launch", {{"program", "/app/app"}, {"launchSettingsFilePath", settingsPath.u8string()}});
    EXPECT_EQ(response.hr, E_INVALIDARG);
    EXPECT_EQ(response.body.at("message"),
              "Can't find a profile with \"commandName\": \"Project\" in the launchSettings.json file '" +
                  settingsPath.u8string() +
                  "'.");
}

TEST_F(DapCommandsTest, LaunchIgnoresDefaultLaunchSettingsWithoutProjectProfile)
{
    FileSystemTestUtil::TestDirectory dir;
    WriteTestFile(dir.Path() / "Properties" / "launchSettings.json",
                  R"({"profiles": {"Tool": {"commandName": "Executable", "executablePath": "/app/tool"}}})");

    PrepareLaunch();
    // The client did not request launch settings explicitly, so a missing Project profile is not reported
    // as a launch failure.
    const Response response = Send("launch", {{"program", "/app/app"}, {"cwd", dir.Path().u8string()}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().launchFileExec, "/app/app");
    EXPECT_EQ(Stub().launchCwd, dir.Path().u8string());
}

TEST_F(DapCommandsTest, LaunchIgnoresMissingDefaultLaunchSettings)
{
    FileSystemTestUtil::TestDirectory dir;

    PrepareLaunch();
    const Response response = Send("launch", {{"program", "/app/app"}, {"cwd", dir.Path().u8string()}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().launchFileExec, "/app/app");
}

TEST_F(DapCommandsTest, LaunchResolvesRelativeLaunchSettingsFilePathAgainstCwd)
{
    FileSystemTestUtil::TestDirectory dir;
    WriteTestFile(dir.Path() / "settings" / "profiles.json", launchSettingsContent);

    PrepareLaunch();
    const Response response =
        Send("launch", {{"cwd", dir.Path().u8string()}, {"launchSettingsFilePath", "settings/profiles.json"}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().launchFileExec, "/app/profile-app");
}

TEST_F(DapCommandsTest, LaunchReadsLaunchSettingsWithComments)
{
    FileSystemTestUtil::TestDirectory dir;
    const fs::path settingsPath = dir.Path() / "launchSettings.json";
    WriteTestFile(settingsPath, R"({
        // Comments are allowed in launchSettings.json.
        "profiles": {
            /* Both line and block comments. */
            "Demo": {
                "commandName": "Project",
                "executablePath": "/app/profile-app"
            }
        }
    })");

    PrepareLaunch();
    const Response response = Send("launch", {{"launchSettingsFilePath", settingsPath.u8string()}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().launchFileExec, "/app/profile-app");
}

TEST_F(DapCommandsTest, LaunchIgnoresNonStringProfileEnvironmentVariable)
{
    FileSystemTestUtil::TestDirectory dir;
    const fs::path settingsPath = dir.Path() / "launchSettings.json";
    WriteTestFile(settingsPath, R"({
        "profiles": {
            "Demo": {
                "commandName": "Project",
                "executablePath": "/app/profile-app",
                "environmentVariables": {"TEXT_VARIABLE": "value", "NUMBER_VARIABLE": 5}
            }
        }
    })");

    PrepareLaunch();
    const Response response = Send("launch", {{"launchSettingsFilePath", settingsPath.u8string()}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().launchEnv.at("TEXT_VARIABLE"), "value");
    EXPECT_EQ(Stub().launchEnv.count("NUMBER_VARIABLE"), 0U);
}

// -----------------------------------------------------------------------------
// attach
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, AttachRejectsRequestBeforeInitialize)
{
    const Response response = Send("attach", {{"processId", 42}});
    EXPECT_EQ(response.hr, E_UNEXPECTED);
    EXPECT_EQ(response.body.at("message"), "The 'initialize' request must be sent first.");
    EXPECT_EQ(Stub().attachCount, 0);
}

TEST_F(DapCommandsTest, AttachRejectsRequestDuringRestartSequence)
{
    LaunchSession();

    const Response response = Send("attach", {{"processId", 42}});
    EXPECT_EQ(response.hr, E_UNEXPECTED);
    EXPECT_EQ(response.body.at("message"),
              "Can't be used as part of the restart sequence. Use the 'restart' request instead.");
    EXPECT_EQ(Stub().attachCount, 0);
}

TEST_F(DapCommandsTest, AttachRequiresPositiveProcessId)
{
    PrepareLaunch();

    const Response missingProcessId = Send("attach");
    EXPECT_EQ(missingProcessId.hr, E_INVALIDARG);

    const Response zeroProcessId = Send("attach", {{"processId", 0}});
    EXPECT_EQ(zeroProcessId.hr, E_INVALIDARG);

    // A negative value must not turn into a huge unsigned process identifier.
    const Response negativeProcessId = Send("attach", {{"processId", -1}});
    EXPECT_EQ(negativeProcessId.hr, E_INVALIDARG);
    EXPECT_EQ(Stub().attachCount, 0);
}

TEST_F(DapCommandsTest, AttachPassesProcessIdToDebugger)
{
    PrepareLaunch();

    const Response response = Send("attach", {{"processId", 42}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().attachCount, 1);
    EXPECT_EQ(Stub().attachedPid, 42U);
    EXPECT_EQ(Stub().launchCount, 0);
    EXPECT_EQ(Stub().startSessionCount, 1);
    EXPECT_TRUE(DAP::GetProcessSetupComplete());
    EXPECT_FALSE(DAP::GetInitialized());
}

TEST_F(DapCommandsTest, AttachAppliesSessionOptionsAndEnvironment)
{
    PrepareLaunch();

    const Response response =
        Send("attach", {{"processId", 42}, {"justMyCode", false}, {"env", {{"DNCDBG_STACKTRACE_LIMIT", "9"}}}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_FALSE(Config::GetJustMyCode());
    EXPECT_EQ(Config::GetStackTraceLimit(), 9U);
}

TEST_F(DapCommandsTest, AttachReportsDebuggerFailure)
{
    PrepareLaunch();
    Stub().attachResult = E_FAIL;

    const Response response = Send("attach", {{"processId", 42}});
    EXPECT_EQ(response.hr, E_FAIL);
    EXPECT_EQ(Stub().attachCount, 1);
    EXPECT_EQ(Stub().startSessionCount, 0);
    EXPECT_FALSE(DAP::GetProcessSetupComplete());
}

TEST_F(DapCommandsTest, AttachReportsStartDebugSessionFailure)
{
    PrepareLaunch();
    Stub().startSessionResult = E_UNEXPECTED;

    const Response response = Send("attach", {{"processId", 42}});
    EXPECT_EQ(response.hr, E_UNEXPECTED);
    EXPECT_EQ(Stub().startSessionCount, 1);
    EXPECT_FALSE(DAP::GetProcessSetupComplete());
}

// -----------------------------------------------------------------------------
// restart
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, RestartRejectsRequestBeforeInitializationSequenceCompletes)
{
    const Response response = Send("restart");
    EXPECT_EQ(response.hr, E_UNEXPECTED);
    EXPECT_EQ(response.body.at("message"),
              "Can't be used as part of the initialization sequence. Use the 'attach' or 'launch' request instead.");
    EXPECT_EQ(Stub().disconnectActions.size(), 0U);
    EXPECT_EQ(Stub().startSessionCount, 0);
}

TEST_F(DapCommandsTest, RestartRejectsRequestInTheMiddleOfInitializationSequence)
{
    InitializeSession();

    const Response response = Send("restart");
    EXPECT_EQ(response.hr, E_UNEXPECTED);
    EXPECT_EQ(Stub().startSessionCount, 0);
}

TEST_F(DapCommandsTest, RestartLaunchesWithNewArguments)
{
    LaunchSession();
    Stub().haveProcess = true;

    const Response response = Send(
        "restart", {{"arguments", {{"program", "/app/new-app"}, {"args", {"--new-flag"}}, {"cwd", "/app/new-dir"}}}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().disconnectActions, (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Default}));
    EXPECT_EQ(Stub().launchCount, 2);
    EXPECT_EQ(Stub().launchFileExec, "/app/new-app");
    EXPECT_EQ(Stub().launchArgs, (std::vector<std::string>{"--new-flag"}));
    EXPECT_EQ(Stub().launchCwd, "/app/new-dir");
    EXPECT_EQ(Stub().startSessionCount, 2);
}

TEST_F(DapCommandsTest, RestartCleansUpSessionWithoutProcess)
{
    LaunchSession();

    // The debuggee has already exited, so there is nothing to disconnect from.
    const Response response = Send("restart");
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().disconnectActions.size(), 0U);
    EXPECT_EQ(Stub().cleanupSessionCount, 1);
    EXPECT_EQ(Stub().launchCount, 1);
    EXPECT_EQ(Stub().attachCount, 0);
    EXPECT_EQ(Stub().startSessionCount, 2);
}

TEST_F(DapCommandsTest, RestartAttachesToProcessFromArguments)
{
    LaunchSession();
    Stub().haveProcess = true;

    const Response response = Send("restart", {{"arguments", {{"processId", 42}, {"justMyCode", false}}}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().attachCount, 1);
    EXPECT_EQ(Stub().attachedPid, 42U);
    EXPECT_EQ(Stub().launchCount, 1);
    EXPECT_FALSE(Config::GetJustMyCode());
    EXPECT_EQ(Stub().startSessionCount, 2);
}

TEST_F(DapCommandsTest, RestartRejectsNegativeProcessId)
{
    LaunchSession();
    Stub().haveProcess = true;

    const Response response = Send("restart", {{"arguments", {{"processId", -1}}}});
    EXPECT_EQ(response.hr, E_INVALIDARG);
    EXPECT_EQ(Stub().attachCount, 0);
    EXPECT_EQ(Stub().startSessionCount, 1);
}

TEST_F(DapCommandsTest, RestartReportsLaunchOptionsFailure)
{
    FileSystemTestUtil::TestDirectory dir;
    LaunchSession();
    Stub().haveProcess = true;

    // The `arguments` provide neither `processId` nor `program`.
    const Response response = Send("restart", {{"arguments", {{"cwd", dir.Path().u8string()}}}});
    EXPECT_EQ(response.hr, E_INVALIDARG);
    EXPECT_EQ(response.body.at("message"), "The 'program' option is required.");
    EXPECT_EQ(Stub().startSessionCount, 1);
}

TEST_F(DapCommandsTest, RestartKeepsRemoteConsoleServerForSamePort)
{
    PrepareLaunch();
    const json launchArguments = {{"program", "/app/app"},
                                  {"console", "remoteConsole"},
                                  {"env", {{"DNCDBG_REMOTECONSOLE_PORT", std::to_string(keepServerPort)}}}};
    ASSERT_EQ(Send("launch", launchArguments).hr, S_OK);
    Stub().haveProcess = true;

    const json restartArguments = {{"arguments", launchArguments}};
    const Response response = Send("restart", restartArguments);
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().remoteConsoleServerPorts, (std::vector<uint32_t>{keepServerPort}));
    EXPECT_EQ(Stub().closeRemoteConsoleServerCount, 1);
}

TEST_F(DapCommandsTest, RestartReinitializesRemoteConsoleServerWhenPortChanges)
{
    PrepareLaunch();
    const json launchArguments = {{"program", "/app/app"},
                                  {"console", "remoteConsole"},
                                  {"env", {{"DNCDBG_REMOTECONSOLE_PORT", std::to_string(changedServerOldPort)}}}};
    ASSERT_EQ(Send("launch", launchArguments).hr, S_OK);
    Stub().haveProcess = true;

    const json restartArguments = {{"arguments",
                                    {{"program", "/app/app"},
                                     {"console", "remoteConsole"},
                                     {"env", {{"DNCDBG_REMOTECONSOLE_PORT", std::to_string(changedServerNewPort)}}}}}};
    const Response response = Send("restart", restartArguments);
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().remoteConsoleServerPorts, (std::vector<uint32_t>{changedServerOldPort, changedServerNewPort}));
    EXPECT_EQ(Stub().closeRemoteConsoleServerCount, 2);
}

TEST_F(DapCommandsTest, RestartReportsDebuggerFailure)
{
    LaunchSession();
    Stub().haveProcess = true;
    Stub().disconnectResult = E_FAIL;

    const Response response = Send("restart", {{"arguments", {{"program", "/app/app"}}}});
    EXPECT_EQ(response.hr, E_FAIL);
    EXPECT_EQ(Stub().launchCount, 1);
    EXPECT_EQ(Stub().startSessionCount, 1);
}

// -----------------------------------------------------------------------------
// breakpointLocations
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, BreakpointLocationsReturnsSortedLocations)
{
    Stub().breakpointLocations = {BreakpointLocation{2, 1, 0, 0}, BreakpointLocation{1, 3, 0, 0},
                                  BreakpointLocation{1, 1, 0, 0}};

    const Response response =
        Send("breakpointLocations", {{"source", {{"path", "/src/app.cs"}}}, {"line", 1}, {"endLine", 5}});
    ASSERT_EQ(response.hr, S_OK);

    EXPECT_EQ(Stub().source.name, "app.cs");
    EXPECT_EQ(Stub().source.path, "/src/app.cs");
    EXPECT_EQ(Stub().locationRange.line, 1);
    EXPECT_EQ(Stub().locationRange.column, 0);
    EXPECT_EQ(Stub().locationRange.endLine, 5);
    EXPECT_EQ(Stub().locationRange.endColumn, 0);

    // DAP requires the locations to be sorted by line and column.
    const json &locations = response.body.at("breakpoints");
    ASSERT_EQ(locations.size(), 3U);
    EXPECT_EQ(locations.at(0).at("line"), 1);
    EXPECT_EQ(locations.at(0).at("column"), 1);
    EXPECT_EQ(locations.at(1).at("line"), 1);
    EXPECT_EQ(locations.at(1).at("column"), 3);
    EXPECT_EQ(locations.at(2).at("line"), 2);
    EXPECT_EQ(locations.at(2).at("column"), 1);
}

TEST_F(DapCommandsTest, BreakpointLocationsMapsZeroBasedClientRange)
{
    InitializeSession({{"linesStartAt1", false}, {"columnsStartAt1", false}});

    const Response response =
        Send("breakpointLocations",
             {{"source", {{"path", "/src/app.cs"}}}, {"line", 9}, {"column", 4}, {"endLine", 19}, {"endColumn", 0}});
    ASSERT_EQ(response.hr, S_OK);
    // The client numbering is 0-based, the internal one is always 1-based.
    EXPECT_EQ(Stub().locationRange.line, 10);
    EXPECT_EQ(Stub().locationRange.column, 5);
    EXPECT_EQ(Stub().locationRange.endLine, 20);
    EXPECT_EQ(Stub().locationRange.endColumn, 1);
}

TEST_F(DapCommandsTest, BreakpointLocationsKeepsOneBasedClientRange)
{
    const Response response =
        Send("breakpointLocations", {{"source", {{"path", "/src/app.cs"}}}, {"line", 10}, {"column", 5}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().locationRange.line, 10);
    EXPECT_EQ(Stub().locationRange.column, 5);
    EXPECT_EQ(Stub().locationRange.endLine, 0);
    EXPECT_EQ(Stub().locationRange.endColumn, 0);
}

TEST_F(DapCommandsTest, BreakpointLocationsRejectsInvalidRange)
{
    const Response zeroLine = Send("breakpointLocations", {{"source", {{"path", "/src/app.cs"}}}, {"line", 0}});
    EXPECT_EQ(zeroLine.hr, E_INVALIDARG);

    const Response negativeColumn =
        Send("breakpointLocations", {{"source", {{"path", "/src/app.cs"}}}, {"line", 1}, {"column", -1}});
    EXPECT_EQ(negativeColumn.hr, E_INVALIDARG);

    const Response negativeEndLine =
        Send("breakpointLocations", {{"source", {{"path", "/src/app.cs"}}}, {"line", 1}, {"endLine", -1}});
    EXPECT_EQ(negativeEndLine.hr, E_INVALIDARG);
    EXPECT_TRUE(Stub().source.IsNull());
}

TEST_F(DapCommandsTest, BreakpointLocationsRejectsSourceWithoutLocation)
{
    const Response response = Send("breakpointLocations", {{"source", json::object()}, {"line", 1}});
    EXPECT_EQ(response.hr, E_INVALIDARG);
    EXPECT_TRUE(Stub().source.IsNull());
}

TEST_F(DapCommandsTest, BreakpointLocationsRequiresSourceAndLine)
{
    EXPECT_THROW(Send("breakpointLocations", {{"line", 1}}), json::exception);
    EXPECT_THROW(Send("breakpointLocations", {{"source", {{"path", "/src/app.cs"}}}}), json::exception);
}

TEST_F(DapCommandsTest, BreakpointLocationsReportsDebuggerFailure)
{
    Stub().getBreakpointLocationsResult = E_FAIL;

    const Response response = Send("breakpointLocations", {{"source", {{"path", "/src/app.cs"}}}, {"line", 1}});
    EXPECT_EQ(response.hr, E_FAIL);
}

// -----------------------------------------------------------------------------
// setBreakpoints
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, SetBreakpointsPassesBreakpointsToDebugger)
{
    Breakpoint breakpoint;
    breakpoint.id = 3;
    breakpoint.verified = true;
    breakpoint.line = 10;
    Stub().breakpoints = {breakpoint};

    const Response response =
        Send("setBreakpoints",
             {{"source", {{"path", "/src/app.cs"}, {"checksums", {{{"algorithm", "sha256"}, {"checksum", "a1b2"}}}}}},
              {"breakpoints",
               {{{"line", 10},
                 {"column", 5},
                 {"condition", "count > 0"},
                 {"hitCondition", ">=2"},
                 {"logMessage", "count is {count}"}}}}});
    ASSERT_EQ(response.hr, S_OK);

    EXPECT_EQ(Stub().source.name, "app.cs");
    EXPECT_EQ(Stub().source.path, "/src/app.cs");
    ASSERT_EQ(Stub().source.checksums.size(), 1U);
    EXPECT_EQ(Stub().source.checksums.front().algorithm, "sha256");
    EXPECT_EQ(Stub().source.checksums.front().checksum, "a1b2");

    ASSERT_EQ(Stub().sourceBreakpoints.size(), 1U);
    const SourceBreakpoint &sourceBreakpoint = Stub().sourceBreakpoints.front();
    EXPECT_EQ(sourceBreakpoint.line, 10);
    EXPECT_EQ(sourceBreakpoint.column, 5);
    EXPECT_EQ(sourceBreakpoint.condition, "count > 0");
    EXPECT_EQ(sourceBreakpoint.hitCondition, (HitCondition{HitConditionOp::GreaterOrEqual, 2}));
    EXPECT_EQ(sourceBreakpoint.logMessage, "count is {count}");

    const json &breakpoints = response.body.at("breakpoints");
    ASSERT_EQ(breakpoints.size(), 1U);
    EXPECT_EQ(breakpoints.at(0).at("id"), 3);
    EXPECT_EQ(breakpoints.at(0).at("verified"), true);
    EXPECT_EQ(breakpoints.at(0).at("line"), 10);
}

TEST_F(DapCommandsTest, SetBreakpointsMapsZeroBasedClientLines)
{
    InitializeSession({{"linesStartAt1", false}, {"columnsStartAt1", false}});

    const Response response = Send("setBreakpoints", {{"source", {{"path", "/src/app.cs"}}},
                                                      {"breakpoints", {{{"line", 9}, {"column", 4}}, {{"line", 11}}}}});
    ASSERT_EQ(response.hr, S_OK);
    ASSERT_EQ(Stub().sourceBreakpoints.size(), 2U);
    EXPECT_EQ(Stub().sourceBreakpoints.at(0).line, 10);
    EXPECT_EQ(Stub().sourceBreakpoints.at(0).column, 5);
    EXPECT_EQ(Stub().sourceBreakpoints.at(1).line, 12);
    // The omitted column is "not provided" in both client numbering modes.
    EXPECT_EQ(Stub().sourceBreakpoints.at(1).column, 0);
}

TEST_F(DapCommandsTest, SetBreakpointsUsesSourceFromRequest)
{
    // A source without a path is named by its `name` field, which becomes the path of the source.
    const Response response = Send(
        "setBreakpoints", {{"source", {{"name", "app.cs"}, {"sourceReference", 7}}}, {"breakpoints", {{{"line", 1}}}}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().source.name, "app.cs");
    EXPECT_EQ(Stub().source.path, "app.cs");
    EXPECT_EQ(Stub().source.sourceReference, 7);
}

TEST_F(DapCommandsTest, SetBreakpointsReportsDebuggerFailure)
{
    Stub().setSourceBreakpointsResult = E_FAIL;

    const Response response =
        Send("setBreakpoints", {{"source", {{"path", "/src/app.cs"}}}, {"breakpoints", {{{"line", 1}}}}});
    EXPECT_EQ(response.hr, E_FAIL);
}

TEST_F(DapCommandsTest, SetBreakpointsRequiresBreakpointsAndSource)
{
    EXPECT_THROW(Send("setBreakpoints", {{"breakpoints", {{{"line", 1}}}}}), json::exception);
    EXPECT_THROW(Send("setBreakpoints", {{"source", {{"path", "/src/app.cs"}}}}), json::exception);
    EXPECT_THROW(Send("setBreakpoints", {{"source", {{"path", "/src/app.cs"}}}, {"breakpoints", {{"column", 1}}}}),
                 json::exception);
    // Neither `path`, nor `name`, nor `sourceReference` is provided.
    const Response response = Send("setBreakpoints", {{"source", json::object()}, {"breakpoints", json::array()}});
    EXPECT_EQ(response.hr, E_INVALIDARG);
}

TEST_F(DapCommandsTest, SetBreakpointsParsesHitConditions)
{
    struct HitConditionCase
    {
        std::string requestValue;
        HitCondition expected;
    };

    const std::array cases{
        HitConditionCase{"5", HitCondition{HitConditionOp::GreaterOrEqual, 5}},
        HitConditionCase{">=5", HitCondition{HitConditionOp::GreaterOrEqual, 5}},
        HitConditionCase{"> 5", HitCondition{HitConditionOp::Greater, 5}},
        HitConditionCase{"<= 10", HitCondition{HitConditionOp::LessOrEqual, 10}},
        HitConditionCase{"<10", HitCondition{HitConditionOp::Less, 10}},
        HitConditionCase{"==3", HitCondition{HitConditionOp::Equal, 3}},
        HitConditionCase{"%4", HitCondition{HitConditionOp::EveryN, 4}},
        HitConditionCase{"   ", HitCondition{HitConditionOp::None, 0}},
        HitConditionCase{"0", HitCondition{HitConditionOp::GreaterOrEqual, 0}},
        HitConditionCase{"4294967295", HitCondition{HitConditionOp::GreaterOrEqual, 4294967295U}},
    };

    for (const HitConditionCase &testCase : cases)
    {
        SCOPED_TRACE(testCase.requestValue);

        const json breakpoint = {{"line", 10}, {"hitCondition", testCase.requestValue}};
        const Response response =
            Send("setBreakpoints", {{"source", {{"path", "/src/app.cs"}}}, {"breakpoints", {breakpoint}}});
        ASSERT_EQ(response.hr, S_OK);
        ASSERT_EQ(Stub().sourceBreakpoints.size(), 1U);
        EXPECT_EQ(Stub().sourceBreakpoints.front().hitCondition, testCase.expected);
    }
}

TEST_F(DapCommandsTest, SetBreakpointsLeavesHitConditionUnsetWhenOmitted)
{
    const Response response =
        Send("setBreakpoints", {{"source", {{"path", "/src/app.cs"}}}, {"breakpoints", {{{"line", 10}}}}});
    ASSERT_EQ(response.hr, S_OK);
    ASSERT_EQ(Stub().sourceBreakpoints.size(), 1U);
    EXPECT_EQ(Stub().sourceBreakpoints.front().hitCondition, (HitCondition{HitConditionOp::None, 0}));
}

TEST_F(DapCommandsTest, SetBreakpointsRejectsInvalidHitCondition)
{
    for (const std::string &hitCondition : {"abc", "<", "<=", "<=-1", "4294967296", ">=1.5", "!=5", "*2", ">= 5 hits"})
    {
        SCOPED_TRACE(hitCondition);

        const json breakpoint = {{"line", 10}, {"hitCondition", hitCondition}};
        const Response response =
            Send("setBreakpoints", {{"source", {{"path", "/src/app.cs"}}}, {"breakpoints", {breakpoint}}});
        EXPECT_EQ(response.hr, E_INVALIDARG);
        EXPECT_EQ(response.body.at("message").get<std::string>(), invalidHitConditionMessage);
    }
    // The debugger is not called when the request is malformed.
    EXPECT_TRUE(Stub().source.IsNull());
}

TEST_F(DapCommandsTest, SetBreakpointsRejectsZeroRepeatCountHitCondition)
{
    const json breakpoint = {{"line", 10}, {"hitCondition", "%0"}};
    const Response response =
        Send("setBreakpoints", {{"source", {{"path", "/src/app.cs"}}}, {"breakpoints", {breakpoint}}});
    EXPECT_EQ(response.hr, E_INVALIDARG);
    EXPECT_EQ(response.body.at("message"), "Invalid hit condition: N must be greater than 0 for %N");
    EXPECT_TRUE(Stub().source.IsNull());
}

TEST_F(DapCommandsTest, SetBreakpointsRejectsNonStringHitCondition)
{
    const json breakpoint = {{"line", 10}, {"hitCondition", 5}};
    EXPECT_THROW(Send("setBreakpoints", {{"source", {{"path", "/src/app.cs"}}}, {"breakpoints", {breakpoint}}}),
                 json::exception);
}

// -----------------------------------------------------------------------------
// setFunctionBreakpoints
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, SetFunctionBreakpointsPassesBreakpointsToDebugger)
{
    Breakpoint breakpoint;
    breakpoint.id = 4;
    breakpoint.verified = true;
    Stub().breakpoints = {breakpoint};

    const Response response =
        Send("setFunctionBreakpoints",
             {{"breakpoints",
               {{{"name", "Demo.App.Main(System.String[])"}, {"condition", "count > 0"}, {"hitCondition", "==2"}},
                {{"name", "Demo.App.Run"}}}}});
    ASSERT_EQ(response.hr, S_OK);
    ASSERT_EQ(Stub().functionBreakpoints.size(), 2U);

    const FunctionBreakpoint &withParams = Stub().functionBreakpoints.at(0);
    EXPECT_EQ(withParams.func, "Demo.App.Main");
    EXPECT_EQ(withParams.params, "(System.String[])");
    EXPECT_EQ(withParams.condition, "count > 0");
    EXPECT_EQ(withParams.hitCondition, (HitCondition{HitConditionOp::Equal, 2}));

    const FunctionBreakpoint &withoutParams = Stub().functionBreakpoints.at(1);
    EXPECT_EQ(withoutParams.func, "Demo.App.Run");
    EXPECT_TRUE(withoutParams.params.empty());
    EXPECT_TRUE(withoutParams.condition.empty());
    EXPECT_EQ(withoutParams.hitCondition, (HitCondition{HitConditionOp::None, 0}));

    const json &breakpoints = response.body.at("breakpoints");
    ASSERT_EQ(breakpoints.size(), 1U);
    EXPECT_EQ(breakpoints.at(0).at("id"), 4);
    EXPECT_EQ(breakpoints.at(0).at("verified"), true);
}

TEST_F(DapCommandsTest, SetFunctionBreakpointsAcceptsEmptyParameterList)
{
    const Response response = Send("setFunctionBreakpoints", {{"breakpoints", {{{"name", "Demo.App.Run()"}}}}});
    ASSERT_EQ(response.hr, S_OK);
    ASSERT_EQ(Stub().functionBreakpoints.size(), 1U);
    EXPECT_EQ(Stub().functionBreakpoints.front().func, "Demo.App.Run");
    EXPECT_EQ(Stub().functionBreakpoints.front().params, "()");
}

TEST_F(DapCommandsTest, SetFunctionBreakpointsRejectsMalformedName)
{
    const std::array<std::string, 5> malformedNames{"Demo.App.Main(", "Demo.App.Main(System.String[]",
                                                    "(System.String[])", "Demo.App.Main() Run", "Demo.App.Main() "};

    for (const std::string &name : malformedNames)
    {
        SCOPED_TRACE(name);

        const Response response = Send("setFunctionBreakpoints", {{"breakpoints", {{{"name", name}}}}});
        EXPECT_EQ(response.hr, E_INVALIDARG);
        EXPECT_EQ(response.body.at("message").get<std::string>(),
                  "Cannot parse the function breakpoint name '" +
                      name +
                      "'. The parameter list must be enclosed in parentheses at the end of the name, e.g. "
                      "'Foo(Bar)'.");
    }
    EXPECT_TRUE(Stub().functionBreakpoints.empty());
}

TEST_F(DapCommandsTest, SetFunctionBreakpointsReportsInvalidHitCondition)
{
    const Response response =
        Send("setFunctionBreakpoints", {{"breakpoints", {{{"name", "Demo.App.Run"}, {"hitCondition", "?"}}}}});
    EXPECT_EQ(response.hr, E_INVALIDARG);
    EXPECT_EQ(response.body.at("message").get<std::string>(), invalidHitConditionMessage);
}

TEST_F(DapCommandsTest, SetFunctionBreakpointsRequiresNames)
{
    EXPECT_THROW(Send("setFunctionBreakpoints", json::object()), json::exception);
    EXPECT_THROW(Send("setFunctionBreakpoints", {{"breakpoints", {{{"condition", "count > 0"}}}}}), json::exception);
    EXPECT_THROW(Send("setFunctionBreakpoints", {{"breakpoints", {{{"name", 5}}}}}), json::exception);
}

TEST_F(DapCommandsTest, SetFunctionBreakpointsReportsDebuggerFailure)
{
    Stub().setFunctionBreakpointsResult = E_FAIL;

    const Response response = Send("setFunctionBreakpoints", {{"breakpoints", {{{"name", "Demo.App.Run"}}}}});
    EXPECT_EQ(response.hr, E_FAIL);
}

// -----------------------------------------------------------------------------
// setExceptionBreakpoints
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, SetExceptionBreakpointsPassesFiltersToDebugger)
{
    const Response response = Send("setExceptionBreakpoints", {{"filters", {"all", "unhandled", "user-unhandled"}}});
    ASSERT_EQ(response.hr, S_OK);
    ASSERT_EQ(Stub().exceptionBreakpoints.size(), 3U);

    // The protocol provides no exception category, so every breakpoint is set for any category.
    const ExceptionBreakpoint &all = Stub().exceptionBreakpoints.at(0);
    EXPECT_EQ(all.categoryHint, ExceptionCategory::Any);
    EXPECT_EQ(all.filterId, ExceptionBreakpointFilter::Throw);
    EXPECT_TRUE(all.conditions.empty());
    EXPECT_TRUE(all.wildcardConditions.empty());

    EXPECT_EQ(Stub().exceptionBreakpoints.at(1).categoryHint, ExceptionCategory::Any);
    EXPECT_EQ(Stub().exceptionBreakpoints.at(1).filterId, ExceptionBreakpointFilter::Unhandled);
    EXPECT_EQ(Stub().exceptionBreakpoints.at(2).filterId, ExceptionBreakpointFilter::UserUnhandled);
    EXPECT_TRUE(response.body.empty());
}

TEST_F(DapCommandsTest, SetExceptionBreakpointsCombinesFiltersAndFilterOptions)
{
    const Response response = Send("setExceptionBreakpoints",
                                   {{"filters", {"unhandled"}}, {"filterOptions", {{{"filterId", "user-unhandled"}}}}});
    ASSERT_EQ(response.hr, S_OK);
    ASSERT_EQ(Stub().exceptionBreakpoints.size(), 2U);
    EXPECT_EQ(Stub().exceptionBreakpoints.at(0).filterId, ExceptionBreakpointFilter::Unhandled);
    EXPECT_EQ(Stub().exceptionBreakpoints.at(1).filterId, ExceptionBreakpointFilter::UserUnhandled);
}

TEST_F(DapCommandsTest, SetExceptionBreakpointsParsesFilterOptionCondition)
{
    const Response response =
        Send("setExceptionBreakpoints",
             {{"filterOptions",
               {{{"filterId", "all"}, {"condition", "System.Exception,! System.IO.IOException System.* *"}}}}});
    ASSERT_EQ(response.hr, S_OK);
    ASSERT_EQ(Stub().exceptionBreakpoints.size(), 1U);

    const ExceptionBreakpoint &breakpoint = Stub().exceptionBreakpoints.front();
    EXPECT_EQ(breakpoint.filterId, ExceptionBreakpointFilter::Throw);
    // The lone '!' token is ignored, the types are separated by a comma and by whitespace.
    EXPECT_EQ(breakpoint.conditions.size(), 2U);
    EXPECT_EQ(breakpoint.conditions.count("System.Exception"), 1U);
    EXPECT_EQ(breakpoint.conditions.count("System.IO.IOException"), 1U);
    // The trailing '*' marks a wildcard and is removed; a lone '*' matches any exception type.
    EXPECT_EQ(breakpoint.wildcardConditions, (std::vector<std::string>{"System.", ""}));
}

TEST_F(DapCommandsTest, SetExceptionBreakpointsAcceptsFilterOptionWithoutCondition)
{
    const Response response = Send("setExceptionBreakpoints", {{"filterOptions", {{{"filterId", "user-unhandled"}}}}});
    ASSERT_EQ(response.hr, S_OK);
    ASSERT_EQ(Stub().exceptionBreakpoints.size(), 1U);
    const ExceptionBreakpoint &breakpoint = Stub().exceptionBreakpoints.front();
    EXPECT_EQ(breakpoint.filterId, ExceptionBreakpointFilter::UserUnhandled);
    EXPECT_TRUE(breakpoint.conditions.empty());
    EXPECT_TRUE(breakpoint.wildcardConditions.empty());
}

TEST_F(DapCommandsTest, SetExceptionBreakpointsRejectsUnknownFilter)
{
    const Response filterResponse = Send("setExceptionBreakpoints", {{"filters", {"bogus"}}});
    EXPECT_EQ(filterResponse.hr, E_INVALIDARG);

    const Response optionResponse = Send("setExceptionBreakpoints", {{"filterOptions", {{{"filterId", "bogus"}}}}});
    EXPECT_EQ(optionResponse.hr, E_INVALIDARG);
    EXPECT_TRUE(Stub().exceptionBreakpoints.empty());
}

TEST_F(DapCommandsTest, SetExceptionBreakpointsRejectsMalformedFilterOptions)
{
    for (const json &filterOption : {json::object(), json{{"filterId", 5}}, json{{"filterId", ""}}, json("all")})
    {
        SCOPED_TRACE(filterOption.dump());

        const Response response = Send("setExceptionBreakpoints", {{"filterOptions", {filterOption}}});
        EXPECT_EQ(response.hr, E_INVALIDARG);
    }
    EXPECT_TRUE(Stub().exceptionBreakpoints.empty());
}

TEST_F(DapCommandsTest, SetExceptionBreakpointsRequiresArrays)
{
    EXPECT_THROW(Send("setExceptionBreakpoints", {{"filters", "all"}}), json::exception);
    EXPECT_THROW(Send("setExceptionBreakpoints", {{"filterOptions", json::object()}}), json::exception);
    EXPECT_THROW(Send("setExceptionBreakpoints", {{"filters", {5}}}), json::exception);
}

TEST_F(DapCommandsTest, SetExceptionBreakpointsWithNoFilters)
{
    const Response response = Send("setExceptionBreakpoints");
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_TRUE(Stub().exceptionBreakpoints.empty());
}

TEST_F(DapCommandsTest, SetExceptionBreakpointsReportsDebuggerFailure)
{
    Stub().setExceptionBreakpointsResult = E_FAIL;

    const Response response = Send("setExceptionBreakpoints", {{"filters", {"all"}}});
    EXPECT_EQ(response.hr, E_FAIL);
}

// -----------------------------------------------------------------------------
// evaluate
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, EvaluateReturnsVariable)
{
    Stub().evaluatedVariable.value = "42";
    Stub().evaluatedVariable.type = "int";
    Stub().evaluatedVariable.variablesReference = 3;
    Stub().evaluatedVariable.memoryReference = "0x1000";

    const Response response = Send("evaluate", {{"expression", "count + 1"}, {"frameId", 2}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().frameId, 2);
    EXPECT_EQ(Stub().expression, "count + 1");
    EXPECT_EQ(response.body.at("result"), "42");
    EXPECT_EQ(response.body.at("type"), "int");
    EXPECT_EQ(response.body.at("variablesReference"), 3);
    EXPECT_EQ(response.body.at("memoryReference"), "0x1000");
}

TEST_F(DapCommandsTest, EvaluateOmitsEmptyMemoryReference)
{
    Stub().evaluatedVariable.value = "null";

    const Response response = Send("evaluate", {{"expression", "null"}, {"frameId", 2}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(response.body.at("result"), "null");
    EXPECT_FALSE(response.body.contains("memoryReference"));
}

TEST_F(DapCommandsTest, EvaluateUsesLastStoppedThreadWhenFrameIdIsOmitted)
{
    Stub().lastStoppedThreadId = ThreadId{7};

    const Response response = Send("evaluate", {{"expression", "count"}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().frameId.GetThread(), ThreadId{7});
    EXPECT_EQ(Stub().frameId.GetLevel(), FrameLevel{0});
}

TEST_F(DapCommandsTest, EvaluateReportsDebuggerOutput)
{
    Stub().evaluateResult = E_FAIL;
    Stub().output = "The name 'x' doesn't exist in the current context";

    const Response response = Send("evaluate", {{"expression", "x"}, {"frameId", 2}});
    EXPECT_EQ(response.hr, E_FAIL);
    EXPECT_EQ(response.body.at("message"), "The name 'x' doesn't exist in the current context");
}

TEST_F(DapCommandsTest, EvaluateFormatsErrorCodeWithoutDebuggerOutput)
{
    Stub().evaluateResult = E_FAIL;

    const Response response = Send("evaluate", {{"expression", "x"}, {"frameId", 2}});
    EXPECT_EQ(response.hr, E_FAIL);
    EXPECT_EQ(response.body.at("message"), "error: 0x80004005");
}

TEST_F(DapCommandsTest, EvaluateRedirectsInputToDebuggeeStdinInInternalConsole)
{
    LaunchSession({{"console", "internalConsole"}});
    Stub().isProcessRunning = true;

    const Response response = Send("evaluate", {{"expression", "dir"}, {"frameId", 2}});
    ASSERT_EQ(response.hr, S_OK);
    // The user pressed "Enter" in the internal console, so the input goes to the debuggee stdin.
    EXPECT_EQ(Stub().stdinText, "dir\n");
    EXPECT_TRUE(Stub().expression.empty());
    EXPECT_EQ(response.body.at("message"), "Text redirected to debuggee stdin.");
}

TEST_F(DapCommandsTest, EvaluateIsNotRedirectedWhenDebuggeeIsNotRunning)
{
    LaunchSession({{"console", "internalConsole"}});

    const Response response = Send("evaluate", {{"expression", "count"}, {"frameId", 2}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_TRUE(Stub().stdinText.empty());
    EXPECT_EQ(Stub().expression, "count");
}

TEST_F(DapCommandsTest, EvaluateRequiresExpression)
{
    EXPECT_THROW(Send("evaluate", {{"frameId", 2}}), json::exception);
    EXPECT_THROW(Send("evaluate", {{"expression", 5}}), json::exception);
}

// -----------------------------------------------------------------------------
// setExpression
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, SetExpressionPassesArgumentsToDebugger)
{
    Stub().output = "42";

    const Response response = Send("setExpression", {{"expression", "count"}, {"value", "42"}, {"frameId", 2}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().frameId, 2);
    EXPECT_EQ(Stub().expression, "count");
    EXPECT_EQ(Stub().value, "42");
    EXPECT_EQ(response.body.at("value"), "42");
}

TEST_F(DapCommandsTest, SetExpressionReportsDebuggerOutput)
{
    Stub().setExpressionResult = E_FAIL;
    Stub().output = "The expression must have a value.";

    const Response response = Send("setExpression", {{"expression", "count"}, {"value", "x"}, {"frameId", 2}});
    EXPECT_EQ(response.hr, E_FAIL);
    EXPECT_EQ(response.body.at("message"), "The expression must have a value.");
}

TEST_F(DapCommandsTest, SetExpressionFormatsErrorCodeWithoutDebuggerOutput)
{
    Stub().setExpressionResult = E_FAIL;

    const Response response = Send("setExpression", {{"expression", "count"}, {"value", "x"}, {"frameId", 2}});
    EXPECT_EQ(response.hr, E_FAIL);
    EXPECT_EQ(response.body.at("message"), "error: 0x80004005");
}

TEST_F(DapCommandsTest, SetExpressionRequiresExpressionAndValue)
{
    EXPECT_THROW(Send("setExpression", {{"value", "42"}}), json::exception);
    EXPECT_THROW(Send("setExpression", {{"expression", "count"}}), json::exception);
}

// -----------------------------------------------------------------------------
// setVariable
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, SetVariablePassesArgumentsToDebugger)
{
    Stub().output = "42";

    const Response response = Send("setVariable", {{"name", "count"}, {"value", "42"}, {"variablesReference", 5}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().variableName, "count");
    EXPECT_EQ(Stub().value, "42");
    EXPECT_EQ(Stub().variablesReference, 5U);
    EXPECT_EQ(response.body.at("value"), "42");
}

TEST_F(DapCommandsTest, SetVariableReportsDebuggerOutput)
{
    Stub().setVariableResult = E_FAIL;
    Stub().output = "The variable is read-only.";

    const Response response = Send("setVariable", {{"name", "count"}, {"value", "42"}, {"variablesReference", 5}});
    EXPECT_EQ(response.hr, E_FAIL);
    EXPECT_EQ(response.body.at("message"), "The variable is read-only.");
}

TEST_F(DapCommandsTest, SetVariableOmitsEmptyFailureMessage)
{
    Stub().setVariableResult = E_FAIL;

    const Response response = Send("setVariable", {{"name", "count"}, {"value", "42"}, {"variablesReference", 5}});
    EXPECT_EQ(response.hr, E_FAIL);
    EXPECT_FALSE(response.body.contains("message"));
}

TEST_F(DapCommandsTest, SetVariableRequiresArguments)
{
    EXPECT_THROW(Send("setVariable", {{"value", "42"}, {"variablesReference", 5}}), json::exception);
    EXPECT_THROW(Send("setVariable", {{"name", "count"}, {"variablesReference", 5}}), json::exception);
    EXPECT_THROW(Send("setVariable", {{"name", "count"}, {"value", "42"}}), json::exception);
}

// -----------------------------------------------------------------------------
// source
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, SourceReturnsContent)
{
    Stub().sourceContent = "class Program {}";

    const Response response = Send("source", {{"source", {{"path", "/src/app.cs"}}}, {"sourceReference", 3}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().source.name, "app.cs");
    EXPECT_EQ(Stub().source.path, "/src/app.cs");
    EXPECT_EQ(Stub().source.sourceReference, 3);
    EXPECT_EQ(response.body.at("content"), "class Program {}");
}

TEST_F(DapCommandsTest, SourceUsesTopLevelSourceReference)
{
    // The `source` object provides no `sourceReference` of its own, so the top level one is used.
    const Response response = Send("source", {{"source", {{"path", "/src/app.cs"}}}, {"sourceReference", 5}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().source.path, "/src/app.cs");
    EXPECT_EQ(Stub().source.sourceReference, 5);
}

TEST_F(DapCommandsTest, SourceAcceptsSourceReferenceWithoutSource)
{
    const Response response = Send("source", {{"sourceReference", 5}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().source.sourceReference, 5);
    EXPECT_TRUE(Stub().source.name.empty());
    EXPECT_TRUE(Stub().source.path.empty());
}

TEST_F(DapCommandsTest, SourceRejectsSourceWithoutLocation)
{
    const Response response = Send("source", {{"source", json::object()}, {"sourceReference", 0}});
    EXPECT_EQ(response.hr, E_INVALIDARG);
    EXPECT_TRUE(Stub().source.IsNull());
}

TEST_F(DapCommandsTest, SourceReportsDebuggerOutput)
{
    Stub().getSourceContentResult = E_FAIL;
    Stub().sourceContent = "The source is not available.";

    const Response response = Send("source", {{"sourceReference", 5}});
    EXPECT_EQ(response.hr, E_FAIL);
    EXPECT_EQ(response.body.at("message"), "The source is not available.");
}

TEST_F(DapCommandsTest, SourceOmitsEmptyFailureMessage)
{
    Stub().getSourceContentResult = E_FAIL;

    const Response response = Send("source", {{"sourceReference", 5}});
    EXPECT_EQ(response.hr, E_FAIL);
    EXPECT_FALSE(response.body.contains("message"));
}

TEST_F(DapCommandsTest, SourceRequiresSourceReference)
{
    EXPECT_THROW(Send("source", {{"source", {{"path", "/src/app.cs"}}}}), json::exception);
}

// -----------------------------------------------------------------------------
// stackTrace
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, StackTraceReturnsFrames)
{
    StackFrame frame(ThreadId{5}, FrameLevel{1}, "Demo.App.Main()");
    frame.line = 12;
    frame.column = 3;
    frame.source = Source("/src/app.cs", 0);
    Stub().stackFrames = {frame};

    const Response response = Send("stackTrace", {{"threadId", 5}, {"startFrame", 1}, {"levels", 20}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().stackTraceThreadId, 5);
    EXPECT_EQ(Stub().stackTraceStartFrame, 1);
    EXPECT_EQ(Stub().stackTraceMaxFrames, 20U);

    EXPECT_EQ(response.body.at("totalFrames"), 1U);
    const json &frames = response.body.at("stackFrames");
    ASSERT_EQ(frames.size(), 1U);
    EXPECT_EQ(frames.at(0).at("name"), "Demo.App.Main()");
    EXPECT_EQ(frames.at(0).at("line"), 12);
    EXPECT_EQ(frames.at(0).at("column"), 3);
    EXPECT_EQ(frames.at(0).at("source").at("path"), "/src/app.cs");
}

TEST_F(DapCommandsTest, StackTraceClampsNegativeRange)
{
    // The request values are signed, but the frame count is unsigned and the frame level is never negative.
    const Response response = Send("stackTrace", {{"threadId", 5}, {"startFrame", -5}, {"levels", -1}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().stackTraceStartFrame, 0);
    EXPECT_EQ(Stub().stackTraceMaxFrames, 0U);
}

TEST_F(DapCommandsTest, StackTraceCapsStartFrame)
{
    const Response response = Send("stackTrace", {{"threadId", 5}, {"startFrame", 100000}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().stackTraceStartFrame, FrameLevel::maxFrameLevel);
}

TEST_F(DapCommandsTest, StackTraceRequiresThreadId)
{
    EXPECT_THROW(Send("stackTrace"), json::exception);
}

TEST_F(DapCommandsTest, StackTraceReportsDebuggerFailure)
{
    Stub().getStackTraceResult = E_FAIL;

    const Response response = Send("stackTrace", {{"threadId", 5}});
    EXPECT_EQ(response.hr, E_FAIL);
}

// -----------------------------------------------------------------------------
// scopes
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, ScopesReturnsScopes)
{
    Stub().scopes = {Scope{2, "Locals"}, Scope{3, "Arguments"}};

    const Response response = Send("scopes", {{"frameId", 2}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().frameId, 2);

    const json &scopes = response.body.at("scopes");
    ASSERT_EQ(scopes.size(), 2U);
    EXPECT_EQ(scopes.at(0).at("name"), "Locals");
    EXPECT_EQ(scopes.at(0).at("variablesReference"), 2);
    EXPECT_EQ(scopes.at(0).at("expensive"), false);
    EXPECT_EQ(scopes.at(1).at("name"), "Arguments");
    EXPECT_EQ(scopes.at(1).at("variablesReference"), 3);
}

TEST_F(DapCommandsTest, ScopesRequiresFrameId)
{
    EXPECT_THROW(Send("scopes"), json::exception);
}

TEST_F(DapCommandsTest, ScopesReportsDebuggerFailure)
{
    Stub().getScopesResult = E_FAIL;

    const Response response = Send("scopes", {{"frameId", 2}});
    EXPECT_EQ(response.hr, E_FAIL);
}

// -----------------------------------------------------------------------------
// variables
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, VariablesReturnsVariables)
{
    Variable variable;
    variable.name = "count";
    variable.value = "42";
    variable.type = "int";
    variable.evaluateName = "count";
    variable.memoryReference = "0x1000";
    Stub().variables = {variable};

    const Response response = Send("variables", {{"variablesReference", 7}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().variablesReference, 7U);

    const json &variables = response.body.at("variables");
    ASSERT_EQ(variables.size(), 1U);
    EXPECT_EQ(variables.at(0).at("name"), "count");
    EXPECT_EQ(variables.at(0).at("value"), "42");
    EXPECT_EQ(variables.at(0).at("type"), "int");
    EXPECT_EQ(variables.at(0).at("evaluateName"), "count");
    EXPECT_EQ(variables.at(0).at("variablesReference"), 0);
    EXPECT_EQ(variables.at(0).at("memoryReference"), "0x1000");
}

TEST_F(DapCommandsTest, VariablesRequiresVariablesReference)
{
    EXPECT_THROW(Send("variables"), json::exception);
}

TEST_F(DapCommandsTest, VariablesReportsDebuggerFailure)
{
    Stub().getVariablesResult = E_FAIL;

    const Response response = Send("variables", {{"variablesReference", 7}});
    EXPECT_EQ(response.hr, E_FAIL);
}

// -----------------------------------------------------------------------------
// threads
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, ThreadsReturnsThreads)
{
    Stub().threads = {Thread{ThreadId{5}, "Main"}, Thread{ThreadId{6}, "Worker"}};

    const Response response = Send("threads");
    ASSERT_EQ(response.hr, S_OK);

    const json &threads = response.body.at("threads");
    ASSERT_EQ(threads.size(), 2U);
    EXPECT_EQ(threads.at(0).at("id"), 5);
    EXPECT_EQ(threads.at(0).at("name"), "Main");
    EXPECT_EQ(threads.at(1).at("id"), 6);
    EXPECT_EQ(threads.at(1).at("name"), "Worker");
}

TEST_F(DapCommandsTest, ThreadsReportsDebuggerFailure)
{
    Stub().getThreadsResult = E_FAIL;

    const Response response = Send("threads");
    EXPECT_EQ(response.hr, E_FAIL);
}

// -----------------------------------------------------------------------------
// modules
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, ModulesReturnsModules)
{
    Module module;
    module.id = "1";
    module.name = "app.dll";
    module.path = "/app/app.dll";
    module.isUserCode = true;
    module.symbolStatus = SymbolStatus::Loaded;
    Stub().modules = {module};
    Stub().totalModules = 12;

    const Response response = Send("modules", {{"startModule", 1}, {"moduleCount", 2}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().startModule, 1);
    EXPECT_EQ(Stub().moduleCount, 2);
    EXPECT_EQ(response.body.at("totalModules"), 12U);

    const json &modules = response.body.at("modules");
    ASSERT_EQ(modules.size(), 1U);
    EXPECT_EQ(modules.at(0).at("id"), "1");
    EXPECT_EQ(modules.at(0).at("name"), "app.dll");
    EXPECT_EQ(modules.at(0).at("path"), "/app/app.dll");
    EXPECT_EQ(modules.at(0).at("isUserCode"), true);
    EXPECT_EQ(modules.at(0).at("symbolStatus"), "Symbols loaded.");
}

TEST_F(DapCommandsTest, ModulesDefaultsToAllModules)
{
    const Response response = Send("modules");
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().startModule, 0);
    EXPECT_EQ(Stub().moduleCount, 0);
    EXPECT_EQ(response.body.at("totalModules"), 0U);
}

// -----------------------------------------------------------------------------
// loadedSources
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, LoadedSourcesReturnsSources)
{
    Stub().loadedSources = {Source("/src/app.cs", 1), Source("/src/lib.cs", 2)};

    const Response response = Send("loadedSources");
    ASSERT_EQ(response.hr, S_OK);

    const json &sources = response.body.at("sources");
    ASSERT_EQ(sources.size(), 2U);
    EXPECT_EQ(sources.at(0).at("name"), "app.cs");
    EXPECT_EQ(sources.at(0).at("path"), "/src/app.cs");
    EXPECT_EQ(sources.at(0).at("sourceReference"), 1);
    EXPECT_EQ(sources.at(1).at("name"), "lib.cs");
    EXPECT_EQ(sources.at(1).at("sourceReference"), 2);
}

// -----------------------------------------------------------------------------
// exceptionInfo
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, ExceptionInfoReturnsExceptionDetails)
{
    DebuggerStub &stub = Stub();
    stub.exceptionInfo.exceptionId = "System.InvalidOperationException";
    stub.exceptionInfo.description = "Operation is not valid";
    stub.exceptionInfo.breakMode = "always";
    stub.exceptionInfo.details.message = "outer message";
    stub.exceptionInfo.details.typeName = "System.InvalidOperationException";
    stub.exceptionInfo.details.fullTypeName = "System.InvalidOperationException";
    stub.exceptionInfo.details.evaluateName = "$exception";
    stub.exceptionInfo.details.stackTrace = "at Demo.App.Main()";
    stub.exceptionInfo.details.formattedDescription = "formatted";
    stub.exceptionInfo.details.source = "app.cs";
    stub.exceptionInfo.details.innerException = std::make_unique<ExceptionDetails>();
    stub.exceptionInfo.details.innerException->typeName = "System.ArgumentException";
    stub.exceptionInfo.details.innerException->innerException = std::make_unique<ExceptionDetails>();
    stub.exceptionInfo.details.innerException->innerException->typeName = "System.SystemException";

    const Response response = Send("exceptionInfo", {{"threadId", 5}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().exceptionInfoThreadId, 5);
    EXPECT_EQ(response.body.at("exceptionId"), "System.InvalidOperationException");
    EXPECT_EQ(response.body.at("description"), "Operation is not valid");
    EXPECT_EQ(response.body.at("breakMode"), "always");

    const json &details = response.body.at("details");
    EXPECT_EQ(details.at("message"), "outer message");
    EXPECT_EQ(details.at("typeName"), "System.InvalidOperationException");
    EXPECT_EQ(details.at("evaluateName"), "$exception");
    EXPECT_EQ(details.at("stackTrace"), "at Demo.App.Main()");
    EXPECT_EQ(details.at("formattedDescription"), "formatted");
    EXPECT_EQ(details.at("source"), "app.cs");

    // The DAP `innerException` field is an array that holds exactly one element, and the chain is followed
    // to the innermost exception.
    const json &innerExceptions = details.at("innerException");
    ASSERT_EQ(innerExceptions.size(), 1U);
    EXPECT_EQ(innerExceptions.at(0).at("typeName"), "System.ArgumentException");
    // An empty message is not reported.
    EXPECT_FALSE(innerExceptions.at(0).contains("message"));

    const json &nestedExceptions = innerExceptions.at(0).at("innerException");
    ASSERT_EQ(nestedExceptions.size(), 1U);
    EXPECT_EQ(nestedExceptions.at(0).at("typeName"), "System.SystemException");
    // The innermost exception has no inner exceptions.
    EXPECT_FALSE(nestedExceptions.at(0).contains("innerException"));
}

TEST_F(DapCommandsTest, ExceptionInfoOmitsEmptyMessage)
{
    const Response response = Send("exceptionInfo", {{"threadId", 5}});
    ASSERT_EQ(response.hr, S_OK);

    const json &details = response.body.at("details");
    EXPECT_FALSE(details.contains("message"));
    EXPECT_FALSE(details.contains("innerException"));
}

TEST_F(DapCommandsTest, ExceptionInfoRequiresThreadId)
{
    EXPECT_THROW(Send("exceptionInfo"), json::exception);
}

TEST_F(DapCommandsTest, ExceptionInfoReportsDebuggerFailure)
{
    Stub().getExceptionInfoResult = E_FAIL;

    const Response response = Send("exceptionInfo", {{"threadId", 5}});
    EXPECT_EQ(response.hr, E_FAIL);
}

// -----------------------------------------------------------------------------
// goto
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, GotoPassesTargetIdToDebugger)
{
    const Response response = Send("goto", {{"threadId", 5}, {"targetId", 3}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().gotoThreadId, 5);
    EXPECT_EQ(Stub().gotoId, 3U);
    EXPECT_TRUE(response.body.empty());
}

TEST_F(DapCommandsTest, GotoReportsDebuggerOutput)
{
    Stub().gotoResult = E_FAIL;
    Stub().output = "The target is not reachable.";

    const Response response = Send("goto", {{"threadId", 5}, {"targetId", 3}});
    EXPECT_EQ(response.hr, E_FAIL);
    EXPECT_EQ(response.body.at("message"), "The target is not reachable.");
}

TEST_F(DapCommandsTest, GotoOmitsEmptyFailureMessage)
{
    Stub().gotoResult = E_FAIL;

    const Response response = Send("goto", {{"threadId", 5}, {"targetId", 3}});
    EXPECT_EQ(response.hr, E_FAIL);
    EXPECT_FALSE(response.body.contains("message"));
}

TEST_F(DapCommandsTest, GotoRequiresThreadAndTarget)
{
    EXPECT_THROW(Send("goto", {{"targetId", 3}}), json::exception);
    EXPECT_THROW(Send("goto", {{"threadId", 5}}), json::exception);
}

// -----------------------------------------------------------------------------
// gotoTargets
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, GotoTargetsReturnsTargets)
{
    GotoTarget target;
    target.id = 7;
    target.label = "line 12";
    target.line = 12;
    target.column = 3;
    Stub().gotoTargets = {target};

    const Response response = Send("gotoTargets", {{"source", {{"path", "/src/app.cs"}}}, {"line", 2}, {"column", 4}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().source.path, "/src/app.cs");
    EXPECT_EQ(Stub().gotoLine, 2);
    EXPECT_EQ(Stub().gotoColumn, 4);

    const json &targets = response.body.at("targets");
    ASSERT_EQ(targets.size(), 1U);
    EXPECT_EQ(targets.at(0).at("id"), 7);
    EXPECT_EQ(targets.at(0).at("label"), "line 12");
    EXPECT_EQ(targets.at(0).at("line"), 12);
    EXPECT_EQ(targets.at(0).at("column"), 3);
}

TEST_F(DapCommandsTest, GotoTargetsMapsZeroBasedClientLine)
{
    InitializeSession({{"linesStartAt1", false}, {"columnsStartAt1", false}});

    const Response response = Send("gotoTargets", {{"source", {{"path", "/src/app.cs"}}}, {"line", 9}, {"column", 4}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().gotoLine, 10);
    EXPECT_EQ(Stub().gotoColumn, 5);
}

TEST_F(DapCommandsTest, GotoTargetsReportsDebuggerOutput)
{
    Stub().getGotoTargetResult = E_FAIL;
    Stub().output = "No goto targets on the line.";

    const Response response = Send("gotoTargets", {{"source", {{"path", "/src/app.cs"}}}, {"line", 2}});
    EXPECT_EQ(response.hr, E_FAIL);
    EXPECT_EQ(response.body.at("message"), "No goto targets on the line.");
}

TEST_F(DapCommandsTest, GotoTargetsOmitsEmptyFailureMessage)
{
    Stub().getGotoTargetResult = E_FAIL;

    const Response response = Send("gotoTargets", {{"source", {{"path", "/src/app.cs"}}}, {"line", 2}});
    EXPECT_EQ(response.hr, E_FAIL);
    EXPECT_FALSE(response.body.contains("message"));
}

TEST_F(DapCommandsTest, GotoTargetsRequiresSourceAndLine)
{
    EXPECT_THROW(Send("gotoTargets", {{"line", 2}}), json::exception);
    EXPECT_THROW(Send("gotoTargets", {{"source", {{"path", "/src/app.cs"}}}}), json::exception);
}

// -----------------------------------------------------------------------------
// continue
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, ContinuePassesOptionsToDebugger)
{
    Stub().allThreadsContinued = false;

    const Response response = Send("continue", {{"threadId", 5}, {"singleThread", true}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().continueThreadId, 5);
    EXPECT_TRUE(Stub().continueSingleThread);
    EXPECT_EQ(response.body.at("allThreadsContinued"), false);
    EXPECT_EQ(response.body.at("threadId"), 5);
}

TEST_F(DapCommandsTest, ContinueDefaultsToAllThreads)
{
    const Response response = Send("continue", {{"threadId", 5}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_FALSE(Stub().continueSingleThread);
    EXPECT_EQ(response.body.at("allThreadsContinued"), true);
}

TEST_F(DapCommandsTest, ContinueRequiresThreadId)
{
    EXPECT_THROW(Send("continue"), json::exception);
}

TEST_F(DapCommandsTest, ContinueReportsDebuggerFailure)
{
    Stub().continueResult = E_FAIL;

    const Response response = Send("continue", {{"threadId", 5}});
    EXPECT_EQ(response.hr, E_FAIL);
    EXPECT_TRUE(response.body.empty());
}

// -----------------------------------------------------------------------------
// next, stepIn and stepOut
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, StepCommandsPassStepTypeToDebugger)
{
    struct StepCase
    {
        std::string_view command;
        StepType expected;
    };

    const std::array cases{
        StepCase{"next", StepType::StepOver},
        StepCase{"stepIn", StepType::StepIn},
        StepCase{"stepOut", StepType::StepOut},
    };

    for (const StepCase &testCase : cases)
    {
        SCOPED_TRACE(testCase.command);

        const Response response = Send(std::string(testCase.command), {{"threadId", 5}, {"singleThread", true}});
        ASSERT_EQ(response.hr, S_OK);
        EXPECT_EQ(Stub().stepType, testCase.expected);
        EXPECT_EQ(Stub().stepThreadId, 5);
        EXPECT_TRUE(Stub().stepSingleThread);
        EXPECT_TRUE(response.body.empty());
    }
}

TEST_F(DapCommandsTest, StepCommandsDefaultToAllThreads)
{
    const Response response = Send("next", {{"threadId", 5}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_FALSE(Stub().stepSingleThread);
}

TEST_F(DapCommandsTest, StepCommandsRequireThreadId)
{
    EXPECT_THROW(Send("next"), json::exception);
    EXPECT_THROW(Send("stepIn"), json::exception);
    EXPECT_THROW(Send("stepOut"), json::exception);
}

TEST_F(DapCommandsTest, StepCommandReportsDebuggerFailure)
{
    Stub().stepResult = E_FAIL;

    const Response response = Send("next", {{"threadId", 5}});
    EXPECT_EQ(response.hr, E_FAIL);
}

// -----------------------------------------------------------------------------
// pause
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, PausePassesThreadIdToDebugger)
{
    const Response response = Send("pause", {{"threadId", 5}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().pauseThreadId, 5);
    EXPECT_TRUE(response.body.empty());
}

TEST_F(DapCommandsTest, PauseRequiresThreadId)
{
    EXPECT_THROW(Send("pause"), json::exception);
}

TEST_F(DapCommandsTest, PauseReportsDebuggerFailure)
{
    Stub().pauseResult = E_FAIL;

    const Response response = Send("pause", {{"threadId", 5}});
    EXPECT_EQ(response.hr, E_FAIL);
}

// -----------------------------------------------------------------------------
// readMemory
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, ReadMemoryReturnsEncodedData)
{
    Stub().memoryAddress = "0x1004";
    Stub().memoryData = {0x01, 0x02, 0x03};

    const Response response = Send("readMemory", {{"memoryReference", "0x1000"}, {"offset", 4}, {"count", 3}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().memoryReference, "0x1000");
    EXPECT_EQ(Stub().memoryOffset, 4);
    EXPECT_EQ(Stub().memoryCount, 3U);
    // The memory content is transferred as base64 encoded data.
    EXPECT_EQ(response.body.at("data"), "AQID");
    EXPECT_EQ(response.body.at("address"), "0x1004");
    EXPECT_EQ(response.body.at("unreadableBytes"), 0);
}

TEST_F(DapCommandsTest, ReadMemoryDefaultsOffsetToZero)
{
    const Response response = Send("readMemory", {{"memoryReference", "0x1000"}, {"count", 0}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().memoryOffset, 0);
    EXPECT_EQ(Stub().memoryCount, 0U);
    EXPECT_EQ(response.body.at("data"), "");
}

TEST_F(DapCommandsTest, ReadMemoryRejectsNegativeCount)
{
    // A negative `count` must not turn into a huge unsigned read size.
    const Response response = Send("readMemory", {{"memoryReference", "0x1000"}, {"count", -1}});
    EXPECT_EQ(response.hr, E_INVALIDARG);
    EXPECT_TRUE(Stub().memoryReference.empty());
}

TEST_F(DapCommandsTest, ReadMemoryRequiresMemoryReferenceAndCount)
{
    EXPECT_THROW(Send("readMemory", {{"count", 4}}), json::exception);
    EXPECT_THROW(Send("readMemory", {{"memoryReference", "0x1000"}}), json::exception);
}

TEST_F(DapCommandsTest, ReadMemoryReportsDebuggerFailure)
{
    Stub().readMemoryResult = E_FAIL;

    const Response response = Send("readMemory", {{"memoryReference", "0x1000"}, {"count", 4}});
    EXPECT_EQ(response.hr, E_FAIL);
}

// -----------------------------------------------------------------------------
// writeMemory
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, WriteMemoryDecodesEncodedData)
{
    const Response response = Send("writeMemory", {{"memoryReference", "0x1000"}, {"offset", 8}, {"data", "AQID"}});
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().memoryReference, "0x1000");
    EXPECT_EQ(Stub().memoryOffset, 8);
    EXPECT_EQ(Stub().writtenData, (std::vector<uint8_t>{0x01, 0x02, 0x03}));
    EXPECT_TRUE(response.body.empty());
}

TEST_F(DapCommandsTest, WriteMemoryReportsInvalidEncodedData)
{
    for (const std::string &data : {"!!!!", "AAA"})
    {
        SCOPED_TRACE(data);

        const Response response = Send("writeMemory", {{"memoryReference", "0x1000"}, {"data", data}});
        EXPECT_EQ(response.hr, E_FAIL);
        EXPECT_FALSE(response.body.value("message", std::string()).empty());
    }
    EXPECT_TRUE(Stub().writtenData.empty());
}

TEST_F(DapCommandsTest, WriteMemoryRequiresMemoryReferenceAndData)
{
    EXPECT_THROW(Send("writeMemory", {{"data", "AQID"}}), json::exception);
    EXPECT_THROW(Send("writeMemory", {{"memoryReference", "0x1000"}}), json::exception);
    EXPECT_THROW(Send("writeMemory", {{"memoryReference", "0x1000"}, {"data", 5}}), json::exception);
}

TEST_F(DapCommandsTest, WriteMemoryReportsDebuggerFailure)
{
    Stub().writeMemoryResult = E_FAIL;

    const Response response = Send("writeMemory", {{"memoryReference", "0x1000"}, {"data", "AQID"}});
    EXPECT_EQ(response.hr, E_FAIL);
}

// -----------------------------------------------------------------------------
// detach, disconnect and terminate
// -----------------------------------------------------------------------------

TEST_F(DapCommandsTest, DetachDisconnectsWithDetachAction)
{
    const Response response = Send("detach");
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().disconnectActions, (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Detach}));
}

TEST_F(DapCommandsTest, DisconnectUsesTerminateDebuggeeOption)
{
    struct DisconnectCase
    {
        json arguments;
        Debugger::DisconnectAction expected;
    };

    const std::array cases{
        DisconnectCase{json::object(), Debugger::DisconnectAction::Default},
        DisconnectCase{json{{"terminateDebuggee", true}}, Debugger::DisconnectAction::Terminate},
        DisconnectCase{json{{"terminateDebuggee", false}}, Debugger::DisconnectAction::Detach},
    };

    for (const DisconnectCase &testCase : cases)
    {
        SCOPED_TRACE(testCase.arguments.dump());

        Stub().disconnectActions.clear();
        const Response response = Send("disconnect", testCase.arguments);
        ASSERT_EQ(response.hr, S_OK);
        ASSERT_EQ(Stub().disconnectActions.size(), 1U);
        EXPECT_EQ(Stub().disconnectActions.front(), testCase.expected);
    }
}

TEST_F(DapCommandsTest, DisconnectRejectsNonBooleanTerminateDebuggee)
{
    EXPECT_THROW(Send("disconnect", {{"terminateDebuggee", "yes"}}), json::exception);
}

TEST_F(DapCommandsTest, TerminateDisconnectsWithTerminateAction)
{
    const Response response = Send("terminate");
    ASSERT_EQ(response.hr, S_OK);
    EXPECT_EQ(Stub().disconnectActions,
              (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Terminate}));
}

TEST_F(DapCommandsTest, DisconnectCommandsReportDebuggerFailure)
{
    Stub().disconnectResult = E_FAIL;

    EXPECT_EQ(Send("detach").hr, E_FAIL);
    EXPECT_EQ(Send("terminate").hr, E_FAIL);
    EXPECT_EQ(Send("disconnect").hr, E_FAIL);
    EXPECT_EQ(Stub().disconnectActions.size(), 3U);
}

} // unnamed namespace
