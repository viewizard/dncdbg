// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Managed debugger (src/debugger/manageddebugger.cpp): the debugger public API of the DAP protocol layer, the
// lifetime of a debug session and the state of the attached debuggee process.
//
// The debuggee process object is created by the runtime startup callback of dbgshim, which needs the dbgshim library
// and a debuggee process with a managed runtime, so the tests exercise the debugger without a debuggee process: the
// tests attach to a process identifier of their own and prepare a launch, but they never start the debug session. The
// requests that need the debuggee process therefore fail, and the tests check that a failed request leaves the state of
// the session and the output of the caller unchanged and reports nothing to the client. The launch preparation is
// covered by launch_helpers_test.cpp.
//
// The debugger layers are replaced by the doubles of manageddebugger_test_stub.cpp, and the calls that the doubles of
// the callbacks queue tests and of the managed callback tests already define are served by those doubles (see
// callbacksqueue_test_util.h). The debugger keeps its state in process-wide variables between the debug sessions, so
// the fixture attaches to a test process identifier before every test: Attach() resets the options of a previous
// launch, which is the session state that the tests change.

#include "config/config.h"
#include "debugger/manageddebugger.h"
#include "debuginfo/debuginfo.h"
#include "metadata/modules.h"
#include "unit-tests/debugger/callbacksqueue_test_util.h"
#include "unit-tests/debugger/manageddebugger_test_util.h"
#include "unit-tests/protocol/protocol_test_util.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <initializer_list>
#include <json/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace
{

using nlohmann::json;

namespace Config = DNCDbg::Config;
namespace DebugInfo = DNCDbg::DebugInfo;
namespace ManagedDebugger = DNCDbg::ManagedDebugger;
namespace Modules = DNCDbg::Modules;

using ManagedDebugger::DisconnectAction;

using ManagedDebuggerTestUtil::GetStub;
using ManagedDebuggerTestUtil::ManagedDebuggerStub;

using ProtocolTestUtil::ParseMessages;
using ProtocolTestUtil::ProtocolMessage;
using ProtocolTestUtil::StdoutCapture;

using DNCDbg::Breakpoint;
using DNCDbg::BreakpointLocation;
using DNCDbg::ExceptionBreakpoint;
using DNCDbg::ExceptionBreakpointFilter;
using DNCDbg::ExceptionCategory;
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

// The process identifier that the fixture attaches to, and the process identifier of the attach requests.
constexpr DWORD fixturePid = 4321;
constexpr DWORD testPid = 1234;

// The executable path of the launch requests of the tests. The debugger stores the path and passes it to dbgshim
// only when the debug session starts, so the tests never load an executable.
constexpr const char *pExecPath = "/usr/share/dotnet/dotnet";

// The source file of the tests.
constexpr const char *pSourceFilePath = "/src/Program.cs";

// The thread ID, the frame ID, the variables reference, the goto target ID and the breakpoint ID of the tests.
constexpr DWORD testThreadId = 100;
constexpr int32_t testFrameId = 7;
constexpr uint32_t testVariablesReference = 10;
constexpr uint32_t testTargetId = 42;
constexpr uint32_t testBreakpointId = 3;

// The thread ID of a thread that the threads layer does not report, so the threads test checks that the layer appends
// the threads of the debuggee to the threads of the caller.
constexpr DWORD existingThreadId = 200;

// The layers that the debug session releases, in the order the debugger releases them. The debug info, the frames,
// the modules, the goto targets and the callbacks queue are the real layers of the debugger, so the doubles record
// only the other layers of the cleanup.
constexpr std::array<std::string_view, 5> sessionCleanupCalls{
    "breakpoints.cleanup", "steppers.cleanup", "variables.cleanup", "evaluation.cleanup", "threads.cleanup"};

// Checks that the doubles of the debugger layers recorded exactly the given calls, in the given order.
void ExpectCallLog(std::initializer_list<std::string_view> expected)
{
    EXPECT_EQ(GetStub().callLog, std::vector<std::string_view>(expected));
}

// Checks that the doubles of the debugger layers recorded exactly the given calls, in the given order.
template <size_t Size>
void ExpectCallLog(const std::array<std::string_view, Size> &expected)
{
    EXPECT_EQ(GetStub().callLog, std::vector<std::string_view>(expected.cbegin(), expected.cend()));
}

// Checks that the doubles of the debugger layers recorded no call.
void ExpectNoCalls()
{
    EXPECT_TRUE(GetStub().callLog.empty()) << GetStub().callLog.size() << " call(s) recorded";
}

// Clears the calls that the doubles of the debugger layers recorded so far, so a test checks the calls of the next
// request only.
void ClearCallLog()
{
    GetStub().callLog.clear();
}

// -----------------------------------------------------------------------------
// Test fixture
// -----------------------------------------------------------------------------

// Fixture of the managed debugger tests. The debugger keeps its state in process-wide variables between the debug
// sessions, so the fixture attaches to a test process identifier before every test, releases the state of the layers
// that the debugger shares with the other debugger tests, and captures the protocol stream that the debugger events
// are written to.
class ManagedDebuggerApiTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = ManagedDebuggerStub{};
        CallbacksQueueTestUtil::GetStub() = CallbacksQueueTestUtil::CallbacksQueueStub{};

        // The debugger events are written to the protocol stream in the normal (non-server) mode. The capture is
        // started after Config::Initialize(), because the rejected environment variable values are reported with
        // output events, which must not mix with the messages of the tests.
        Config::Initialize({});
        Config::SetServerMode(false);
        m_capture.Start();

        // The loaded symbols and the modules of the debugger are global state that the other debugger tests change, so
        // the tests of the debugger start without them.
        DebugInfo::Initialize();
        Modules::Cleanup();

        ASSERT_EQ(ManagedDebugger::Attach(fixturePid), S_OK);

        // The state of the debugger layers that the baseline attach changed is cleared, so a test checks only the
        // calls of its own requests.
        GetStub() = ManagedDebuggerStub{};
    }

    void TearDown() override
    {
        static_cast<void>(m_capture.Stop());

        DebugInfo::Cleanup();
        Modules::Cleanup();
        Config::Initialize({});
        GetStub() = ManagedDebuggerStub{};
        CallbacksQueueTestUtil::GetStub() = CallbacksQueueTestUtil::CallbacksQueueStub{};
    }

    // Returns the text that the debugger wrote to the protocol stream since the previous call. The capture is
    // restarted for the next messages.
    [[nodiscard]] std::string TakeStreamText()
    {
        const std::string text = m_capture.Stop();
        m_capture.Start();
        return text;
    }

    // Returns the messages that the debugger wrote to the protocol stream since the previous call.
    [[nodiscard]] std::vector<ProtocolMessage> TakeMessages()
    {
        return ParseMessages(TakeStreamText());
    }

    // Checks that the debugger wrote exactly one message with the event `eventName` to the protocol stream since the
    // previous call and returns the body of the event.
    [[nodiscard]] json TakeEventBody(std::string_view eventName)
    {
        const std::vector<ProtocolMessage> messages = TakeMessages();
        EXPECT_EQ(messages.size(), 1U) << "a single event is expected";
        if (messages.empty())
        {
            return json::object();
        }

        const json &message = messages.front().message;
        EXPECT_EQ(message.value("type", std::string()), "event");
        EXPECT_EQ(message.value("event", std::string()), eventName);
        return message.value("body", json::object());
    }

    // Checks that the debugger wrote no message to the protocol stream since the previous call.
    void ExpectNoMessages()
    {
        const std::vector<ProtocolMessage> messages = TakeMessages();
        EXPECT_TRUE(messages.empty()) << messages.size() << " message(s) written";
    }

  private:

    // The capture of the protocol stream, so the tests check the messages that the debugger wrote.
    StdoutCapture m_capture;
};

// -----------------------------------------------------------------------------
// Debug session state
// -----------------------------------------------------------------------------

// A new debug session attaches to a process: the debugger reports the attachment to the threads layer, so the threads
// of the process are the threads of an attached debuggee.
TEST_F(ManagedDebuggerApiTest, AttachReportsAttachmentToThreadsLayer)
{
    ASSERT_EQ(ManagedDebugger::Attach(testPid), S_OK);

    ExpectCallLog({"threads.set_process_attached"});
    ASSERT_EQ(GetStub().processAttachedStates.size(), 1U);
    EXPECT_TRUE(GetStub().processAttachedStates.front());
}

// A new debug session launches a process: the debugger reports the new process to the threads layer, so the threads
// layer knows that the process has to be started.
TEST_F(ManagedDebuggerApiTest, LaunchReportsNewProcessToThreadsLayer)
{
    ASSERT_EQ(ManagedDebugger::Launch(pExecPath, false, {"app.dll"}, {{"KEY", "value"}}, "/tmp"), S_OK);

    ExpectCallLog({"threads.set_process_attached"});
    ASSERT_EQ(GetStub().processAttachedStates.size(), 1U);
    EXPECT_FALSE(GetStub().processAttachedStates.front());
}

// The debug session of an attached process is detached by default: the debugger releases the state of the session and
// notifies the client that the debug session is over.
TEST_F(ManagedDebuggerApiTest, DisconnectDetachesAttachedSession)
{
    ASSERT_EQ(ManagedDebugger::Disconnect(), S_OK);

    EXPECT_TRUE(TakeEventBody("terminated").empty());
    ExpectCallLog(sessionCleanupCalls);
}

// The debug session of a launched process is terminated by default. The tests have no debuggee process, so the process
// is not attached and nothing is terminated: the client is not notified, since the end of the process is reported by
// the process exit callback, and the debugger only releases the state of the session.
TEST_F(ManagedDebuggerApiTest, DisconnectTerminatesLaunchedSession)
{
    ASSERT_EQ(ManagedDebugger::Launch(pExecPath, false, {"app.dll"}, {}, {}), S_OK);
    ClearCallLog();

    ASSERT_EQ(ManagedDebugger::Disconnect(), S_OK);

    ExpectNoMessages();
    ExpectCallLog(sessionCleanupCalls);
}

// The disconnect action of the client overrides the default action of the attach request: the process is terminated
// instead of detached.
TEST_F(ManagedDebuggerApiTest, DisconnectTerminateActionTerminatesAttachedSession)
{
    ASSERT_EQ(ManagedDebugger::Disconnect(DisconnectAction::Terminate), S_OK);

    ExpectNoMessages();
    ExpectCallLog(sessionCleanupCalls);
}

// The disconnect action of the client overrides the default action of the launch request: the process is detached
// instead of terminated.
TEST_F(ManagedDebuggerApiTest, DisconnectDetachActionDetachesLaunchedSession)
{
    ASSERT_EQ(ManagedDebugger::Launch(pExecPath, false, {"app.dll"}, {}, {}), S_OK);
    ClearCallLog();

    ASSERT_EQ(ManagedDebugger::Disconnect(DisconnectAction::Detach), S_OK);

    EXPECT_TRUE(TakeEventBody("terminated").empty());
    ExpectCallLog(sessionCleanupCalls);
}

// The process of a NoDebug launch has no ICorDebug process object. A disconnect from such a process that is already
// gone releases only the state of the session for every disconnect action: there is no process to terminate or to
// detach from, and nothing is reported to the client.
TEST_F(ManagedDebuggerApiTest, DisconnectNoDebugProcessThatExitedReleasesSession)
{
    for (const DisconnectAction action :
         {DisconnectAction::Default, DisconnectAction::Terminate, DisconnectAction::Detach})
    {
        ASSERT_EQ(ManagedDebugger::Launch(pExecPath, true, {"app.dll"}, {}, {}), S_OK);
        ClearCallLog();

        ASSERT_EQ(ManagedDebugger::Disconnect(action), S_OK);

        ExpectNoMessages();
        ExpectCallLog(sessionCleanupCalls);
    }
}

// A new debug session initializes the session layers of the debugger and releases the state of the previous session,
// the same way as the cleanup of an ended debug session does.
TEST_F(ManagedDebuggerApiTest, InitializeDebugSessionInitializesLayersAndReleasesSessionState)
{
    ManagedDebugger::InitializeDebugSession();

    ExpectCallLog(
        {"breakpoints.initialize", "steppers.cleanup", "variables.cleanup", "evaluation.cleanup", "threads.cleanup"});
}

// The cleanup of a debug session releases the state of the session layers, so the next debug session starts without
// the state of the ended one. A repeated cleanup releases the state again without reporting anything to the client.
TEST_F(ManagedDebuggerApiTest, CleanupDebugSessionReleasesSessionState)
{
    ManagedDebugger::CleanupDebugSession();

    ExpectCallLog(sessionCleanupCalls);

    ClearCallLog();
    ManagedDebugger::CleanupDebugSession();

    ExpectNoMessages();
    ExpectCallLog(sessionCleanupCalls);
}

// The debugger reports the last stopped thread ID and the threads of the debuggee from the layer that tracks them.
TEST_F(ManagedDebuggerApiTest, ReportsDebuggeeThreads)
{
    CallbacksQueueTestUtil::CallbacksQueueStub &queueStub = CallbacksQueueTestUtil::GetStub();
    queueStub.lastStoppedThreadId = ThreadId{testThreadId};
    queueStub.threads.emplace_back(ThreadId{testThreadId}, "Main");

    EXPECT_EQ(ManagedDebugger::GetLastStoppedThreadId(), ThreadId{testThreadId});

    std::vector<Thread> threads{Thread{ThreadId{existingThreadId}, "Existing"}};
    ASSERT_EQ(ManagedDebugger::GetThreads(threads), S_OK);

    // The threads layer appends the threads of the debuggee to the threads of the caller.
    ASSERT_EQ(threads.size(), 2U);
    EXPECT_EQ(threads.front().id, ThreadId{existingThreadId});
    EXPECT_EQ(threads.back().id, ThreadId{testThreadId});
    EXPECT_EQ(threads.back().name, "Main");
}

// The debugger reports the modules and the loaded sources of the debuggee from the layers that track them. The tests
// load no modules, so both requests report nothing, and the module count of the caller is replaced with the count that
// the modules layer reports.
TEST_F(ManagedDebuggerApiTest, ReportsDebuggeeModulesAndLoadedSources)
{
    std::vector<Module> modules;
    size_t totalModules = 1;
    ManagedDebugger::GetModules(0, 0, modules, totalModules);
    EXPECT_TRUE(modules.empty());
    EXPECT_EQ(totalModules, 0U);

    std::vector<Source> sources;
    ManagedDebugger::GetLoadedSources(sources);
    EXPECT_TRUE(sources.empty());
}

// The debugger reports that it has no debuggee process while the debuggee process object of the debug session is not
// created, and that the process is not running.
TEST_F(ManagedDebuggerApiTest, ReportsNoDebuggeeProcess)
{
    EXPECT_FALSE(ManagedDebugger::HaveProcess());
    EXPECT_FALSE(ManagedDebugger::IsProcessRunning());

    ASSERT_EQ(ManagedDebugger::Launch(pExecPath, true, {"app.dll"}, {}, {}), S_OK);

    EXPECT_FALSE(ManagedDebugger::HaveProcess());
    EXPECT_FALSE(ManagedDebugger::IsProcessRunning());
}

// -----------------------------------------------------------------------------
// Requests that control the debuggee process
// -----------------------------------------------------------------------------

// The requests that resume or stop the debuggee process fail when the debugger has no debuggee process, and the
// failed requests do not report the continuation of the process to the client.
TEST_F(ManagedDebuggerApiTest, ResumeAndPauseRequestsFailWithoutDebuggeeProcess)
{
    bool allThreadsContinued = true;

    EXPECT_EQ(ManagedDebugger::Continue(ThreadId{testThreadId}, false, allThreadsContinued), E_FAIL);
    EXPECT_EQ(ManagedDebugger::StepCommand(ThreadId{testThreadId}, StepType::StepIn, false), E_FAIL);
    EXPECT_EQ(ManagedDebugger::Pause(ThreadId{testThreadId}), E_FAIL);

    ExpectNoMessages();
    ExpectNoCalls();
}

// A process of a NoDebug session is not debugged, so the requests that would control the debuggee process report
// that the debugging of the process is disabled instead of reporting a missing debuggee process.
TEST_F(ManagedDebuggerApiTest, ResumeAndPauseRequestsReportDisabledDebuggingInNoDebugMode)
{
    ASSERT_EQ(ManagedDebugger::Launch(pExecPath, true, {"app.dll"}, {}, {}), S_OK);
    ClearCallLog();

    bool allThreadsContinued = false;
    std::string address;
    std::vector<uint8_t> data;

    EXPECT_EQ(ManagedDebugger::Continue(ThreadId{testThreadId}, false, allThreadsContinued),
              CORDBG_E_DEBUGGING_DISABLED);
    EXPECT_EQ(ManagedDebugger::StepCommand(ThreadId{testThreadId}, StepType::StepOver, false),
              CORDBG_E_DEBUGGING_DISABLED);
    EXPECT_EQ(ManagedDebugger::Pause(ThreadId{testThreadId}), CORDBG_E_DEBUGGING_DISABLED);
    EXPECT_EQ(ManagedDebugger::ReadMemory("0x1000", 0, 4U, address, data), CORDBG_E_DEBUGGING_DISABLED);

    ExpectNoMessages();
    ExpectNoCalls();
}

// The requests for the state of the debuggee fail when the debugger has no debuggee process, and the variables layer
// is not called for them.
TEST_F(ManagedDebuggerApiTest, DebuggeeStateRequestsFailWithoutDebuggeeProcess)
{
    std::vector<StackFrame> stackFrames;
    std::vector<Scope> scopes;
    std::vector<Variable> variables;
    Variable variable;
    ExceptionInfo exceptionInfo;
    std::string output;

    EXPECT_EQ(ManagedDebugger::GetStackTrace(ThreadId{testThreadId}, FrameLevel{0}, 10U, stackFrames), E_FAIL);
    EXPECT_EQ(ManagedDebugger::GetScopes(FrameId{testFrameId}, scopes), E_FAIL);
    EXPECT_EQ(ManagedDebugger::GetVariables(testVariablesReference, variables), E_FAIL);
    EXPECT_EQ(ManagedDebugger::Evaluate(FrameId{testFrameId}, "a + b", variable, output), E_FAIL);
    EXPECT_EQ(ManagedDebugger::SetVariable("a", "1", testVariablesReference, output), E_FAIL);
    EXPECT_EQ(ManagedDebugger::SetExpression(FrameId{testFrameId}, "a", "1", output), E_FAIL);
    EXPECT_EQ(ManagedDebugger::GetExceptionInfo(ThreadId{testThreadId}, exceptionInfo), E_FAIL);

    ExpectNoCalls();
}

// -----------------------------------------------------------------------------
// Memory requests
// -----------------------------------------------------------------------------

// The memory requests validate the memory reference before they check the state of the debuggee process, and a failed
// read request leaves no data behind.
TEST_F(ManagedDebuggerApiTest, MemoryRequestsRejectInvalidMemoryReference)
{
    std::string address{"unchanged"};
    std::vector<uint8_t> data{1U, 2U};

    EXPECT_EQ(ManagedDebugger::ReadMemory("not an address", 0, 4U, address, data), E_INVALIDARG);
    EXPECT_EQ(address, "unchanged");
    EXPECT_TRUE(data.empty());

    EXPECT_EQ(ManagedDebugger::WriteMemory("not an address", 0, {1U, 2U}), E_INVALIDARG);
}

// The memory requests fail when the debugger has no debuggee process, and the data of a failed read request is not
// reported back to the caller.
TEST_F(ManagedDebuggerApiTest, MemoryRequestsFailWithoutDebuggeeProcess)
{
    std::string address{"unchanged"};
    std::vector<uint8_t> data;

    EXPECT_EQ(ManagedDebugger::ReadMemory("0x1000", 0, 4U, address, data), E_FAIL);
    EXPECT_EQ(address, "unchanged");
    EXPECT_TRUE(data.empty());

    EXPECT_EQ(ManagedDebugger::WriteMemory("0x1000", 0, {}), E_FAIL);
    EXPECT_EQ(ManagedDebugger::WriteMemory("0x1000", 0, {1U, 2U}), E_FAIL);
}

// -----------------------------------------------------------------------------
// Goto requests
// -----------------------------------------------------------------------------

// A goto request with a target ID that the debugger does not know is rejected before the state of the debuggee
// process is checked.
TEST_F(ManagedDebuggerApiTest, GotoRejectsUnknownTarget)
{
    std::string output{"unchanged"};

    EXPECT_EQ(ManagedDebugger::Goto(ThreadId{testThreadId}, testTargetId, output), E_INVALIDARG);
    EXPECT_EQ(output, "unchanged");
    ExpectNoCalls();
}

// The goto targets of a source position cannot be resolved without the loaded symbols of a module, and the failed
// request leaves the targets of the caller untouched.
TEST_F(ManagedDebuggerApiTest, GotoTargetsRequestFailsWithoutLoadedSymbols)
{
    std::vector<GotoTarget> targets(1);
    targets.front().id = testTargetId;
    std::string output;

    EXPECT_EQ(ManagedDebugger::GetGotoTarget(Source{pSourceFilePath, 0}, 1, 1, targets, output), E_FAIL);
    ASSERT_EQ(targets.size(), 1U);
    EXPECT_EQ(targets.front().id, testTargetId);
    EXPECT_TRUE(output.empty());
}

// -----------------------------------------------------------------------------
// Breakpoint requests
// -----------------------------------------------------------------------------

// A source breakpoint request is passed to the breakpoints layer together with the state of the debuggee process,
// and the breakpoints that the layer reports are passed back to the caller. The tests have no debuggee process, so the
// layer receives the request of an unattached debugger, which keeps the breakpoints until the process is attached.
TEST_F(ManagedDebuggerApiTest, SourceBreakpointRequestIsPassedToBreakpointsLayer)
{
    const Source source{pSourceFilePath, 0};
    const std::vector<SourceBreakpoint> sourceBreakpoints{SourceBreakpoint{10, 5, "a > 0"}};

    ManagedDebuggerStub &stub = GetStub();
    stub.breakpoints.emplace_back();
    stub.breakpoints.front().id = testBreakpointId;

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(ManagedDebugger::SetSourceBreakpoints(source, sourceBreakpoints, breakpoints), S_OK);

    ExpectCallLog({"breakpoints.set_source_breakpoints"});
    ASSERT_EQ(stub.setSourceBreakpointsCalls.size(), 1U);
    const ManagedDebuggerStub::SetSourceBreakpointsCall &call = stub.setSourceBreakpointsCalls.front();
    EXPECT_FALSE(call.haveProcess);
    EXPECT_EQ(call.source.path, pSourceFilePath);
    ASSERT_EQ(call.sourceBreakpoints.size(), 1U);
    EXPECT_EQ(call.sourceBreakpoints.front().line, 10);
    EXPECT_EQ(call.sourceBreakpoints.front().column, 5);
    EXPECT_EQ(call.sourceBreakpoints.front().condition, "a > 0");
    ASSERT_EQ(breakpoints.size(), 1U);
    EXPECT_EQ(breakpoints.front().id, testBreakpointId);
}

// A function breakpoint request is passed to the breakpoints layer in the same way as a source breakpoint request, and
// the breakpoints that the layer reports are passed back to the caller.
TEST_F(ManagedDebuggerApiTest, FunctionBreakpointRequestIsPassedToBreakpointsLayer)
{
    const std::vector<FunctionBreakpoint> functionBreakpoints{
        FunctionBreakpoint{"Namespace.Type.Method", "System.Int32"}};

    ManagedDebuggerStub &stub = GetStub();
    stub.breakpoints.emplace_back();
    stub.breakpoints.front().id = testBreakpointId;

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(ManagedDebugger::SetFunctionBreakpoints(functionBreakpoints, breakpoints), S_OK);

    ExpectCallLog({"breakpoints.set_function_breakpoints"});
    ASSERT_EQ(stub.setFunctionBreakpointsCalls.size(), 1U);
    const ManagedDebuggerStub::SetFunctionBreakpointsCall &call = stub.setFunctionBreakpointsCalls.front();
    EXPECT_FALSE(call.haveProcess);
    ASSERT_EQ(call.functionBreakpoints.size(), 1U);
    EXPECT_EQ(call.functionBreakpoints.front().func, "Namespace.Type.Method");
    EXPECT_EQ(call.functionBreakpoints.front().params, "System.Int32");
    ASSERT_EQ(breakpoints.size(), 1U);
    EXPECT_EQ(breakpoints.front().id, testBreakpointId);
}

// An exception breakpoint request is passed to the breakpoints layer, which reports the breakpoints of the request.
// The exception breakpoints do not depend on the debuggee process, so the layer receives only the request.
TEST_F(ManagedDebuggerApiTest, ExceptionBreakpointRequestIsPassedToBreakpointsLayer)
{
    const std::vector<ExceptionBreakpoint> exceptionBreakpoints{
        ExceptionBreakpoint{ExceptionCategory::Clr, ExceptionBreakpointFilter::Unhandled}};

    ManagedDebuggerStub &stub = GetStub();
    stub.breakpoints.emplace_back();
    stub.breakpoints.front().id = testBreakpointId;

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(ManagedDebugger::SetExceptionBreakpoints(exceptionBreakpoints, breakpoints), S_OK);

    ExpectCallLog({"breakpoints.set_exception_breakpoints"});
    ASSERT_EQ(stub.setExceptionBreakpointsCalls.size(), 1U);
    const std::vector<ExceptionBreakpoint> &requested = stub.setExceptionBreakpointsCalls.front().exceptionBreakpoints;
    ASSERT_EQ(requested.size(), 1U);
    EXPECT_EQ(requested.front().categoryHint, ExceptionCategory::Clr);
    EXPECT_EQ(requested.front().filterId, ExceptionBreakpointFilter::Unhandled);
    ASSERT_EQ(breakpoints.size(), 1U);
    EXPECT_EQ(breakpoints.front().id, testBreakpointId);
}

// A failed breakpoint request of the breakpoints layer is reported to the caller, so the protocol layer reports the
// failure instead of the breakpoints of the request.
TEST_F(ManagedDebuggerApiTest, BreakpointRequestFailureIsReportedToCaller)
{
    ManagedDebuggerStub &stub = GetStub();
    stub.setSourceBreakpointsResult = E_FAIL;
    stub.setFunctionBreakpointsResult = E_FAIL;
    stub.setExceptionBreakpointsResult = E_FAIL;

    std::vector<Breakpoint> breakpoints;

    EXPECT_EQ(ManagedDebugger::SetSourceBreakpoints(Source{pSourceFilePath, 0}, {SourceBreakpoint{10, 5}}, breakpoints),
              E_FAIL);
    EXPECT_EQ(ManagedDebugger::SetFunctionBreakpoints({FunctionBreakpoint{"Namespace.Type.Method", "System.Int32"}},
                                                      breakpoints),
              E_FAIL);
    EXPECT_EQ(ManagedDebugger::SetExceptionBreakpoints(
                  {ExceptionBreakpoint{ExceptionCategory::Clr, ExceptionBreakpointFilter::Unhandled}}, breakpoints),
              E_FAIL);

    ExpectCallLog({"breakpoints.set_source_breakpoints", "breakpoints.set_function_breakpoints",
                   "breakpoints.set_exception_breakpoints"});
}

// -----------------------------------------------------------------------------
// Other requests
// -----------------------------------------------------------------------------

// A running evaluation is cancelled through the evaluation waiter, which the protocol layer requests before a command
// that changes the state of the debuggee process.
TEST_F(ManagedDebuggerApiTest, CancelEvalRunningIsPassedToEvalWaiter)
{
    ManagedDebugger::CancelEvalRunning();

    ExpectCallLog({"eval_waiter.cancel_eval_running"});
    EXPECT_EQ(GetStub().cancelEvalRunningCount, 1);
}

// The remote console server of the debugger rejects an invalid port without starting a server, and closing a server
// that was not started succeeds.
TEST_F(ManagedDebuggerApiTest, RemoteConsoleServerRequestsArePassedToServer)
{
    EXPECT_FALSE(ManagedDebugger::InitializeRemoteConsoleServer(0));
    EXPECT_TRUE(ManagedDebugger::CloseRemoteConsoleServer());
}

// The source content of a source that the debug info layer does not know is reported as a failed request, the same
// way as the debug info layer reports it, and the content of the caller stays unchanged.
TEST_F(ManagedDebuggerApiTest, SourceContentRequestFailsForUnknownSource)
{
    std::string sourceContent{"unchanged"};

    EXPECT_EQ(ManagedDebugger::GetSourceContent(Source{pSourceFilePath, 0}, sourceContent), E_FAIL);
    EXPECT_EQ(sourceContent, "unchanged");
}

// The breakpoint locations of a source that the debug info layer does not know are reported as a failed request, the
// same way as the debug info layer reports them.
TEST_F(ManagedDebuggerApiTest, BreakpointLocationsRequestFailsForUnknownSource)
{
    std::vector<BreakpointLocation> locations;

    EXPECT_EQ(ManagedDebugger::GetBreakpointLocations(Source{pSourceFilePath, 0}, BreakpointLocation{}, locations),
              E_FAIL);
    EXPECT_TRUE(locations.empty());
}

} // unnamed namespace
