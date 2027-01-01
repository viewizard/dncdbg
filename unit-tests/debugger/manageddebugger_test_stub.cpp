// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the managed debugger tests (src/debugger/manageddebugger.cpp).
//
// The managed debugger controls the breakpoints, the steppers, the threads, the variables and the evaluation layers.
// The doubles below replace those layers: they record the calls of the managed debugger in ManagedDebuggerStub (see
// manageddebugger_test_util.h) and return the results stored there, so a test configures the results it needs and
// checks which layers the managed debugger called and in which order.
//
// The doubles define only the calls that the doubles of the callbacks queue tests and of the managed callback tests
// (see callbacksqueue_test_stub.cpp and managedcallback_test_stub.cpp) do not define, since the test executable links
// the doubles of every test suite into a single binary.

#include "debugger/breakpoints/breakpoints.h"
#include "debugger/evaluation/evalhelpers/evalwaiter.h"
#include "debugger/evaluation/evaluation.h"
#include "debugger/steppers/steppers.h"
#include "debugger/threads.h"
#include "debugger/variables.h"
#include "unit-tests/debugger/manageddebugger_test_util.h"

namespace ManagedDebuggerTestUtil
{

ManagedDebuggerStub &GetStub()
{
    static ManagedDebuggerStub stub;
    return stub;
}

} // namespace ManagedDebuggerTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the breakpoints layer
// -----------------------------------------------------------------------------

namespace DNCDbg::Breakpoints
{

using ManagedDebuggerTestUtil::GetStub;
using ManagedDebuggerTestUtil::LogCall;
using ManagedDebuggerTestUtil::ManagedDebuggerStub;

void Initialize()
{
    LogCall("breakpoints.initialize");
}

void Cleanup()
{
    LogCall("breakpoints.cleanup");
}

// The managed debugger disables the breakpoints only for a debuggee process, so the double is never called by the
// tests.
HRESULT DisableAll(ICorDebugProcess * /*pProcess*/)
{
    LogCall("breakpoints.disable_all");
    return S_OK;
}

// The managed debugger checks the state of the debuggee process before it requests the exception info, so the double
// is never called by the tests. It reports a failed request, the same way as a thread without a current exception does.
HRESULT GetExceptionInfo(ICorDebugThread * /*pThread*/, ExceptionInfo & /*exceptionInfo*/)
{
    LogCall("breakpoints.get_exception_info");
    return E_FAIL;
}

HRESULT SetFunctionBreakpoints(bool haveProcess, const std::vector<FunctionBreakpoint> &functionBreakpoints,
                               std::vector<Breakpoint> &breakpoints)
{
    LogCall("breakpoints.set_function_breakpoints");

    ManagedDebuggerStub &stub = GetStub();
    stub.setFunctionBreakpointsCalls.push_back(
        ManagedDebuggerStub::SetFunctionBreakpointsCall{haveProcess, functionBreakpoints});
    breakpoints = stub.breakpoints;
    return stub.setFunctionBreakpointsResult;
}

HRESULT SetSourceBreakpoints(bool haveProcess, const Source &source,
                             const std::vector<SourceBreakpoint> &sourceBreakpoints,
                             std::vector<Breakpoint> &breakpoints)
{
    LogCall("breakpoints.set_source_breakpoints");

    ManagedDebuggerStub &stub = GetStub();
    stub.setSourceBreakpointsCalls.push_back(
        ManagedDebuggerStub::SetSourceBreakpointsCall{haveProcess, source, sourceBreakpoints});
    breakpoints = stub.breakpoints;
    return stub.setSourceBreakpointsResult;
}

HRESULT SetExceptionBreakpoints(const std::vector<ExceptionBreakpoint> &exceptionBreakpoints,
                                std::vector<Breakpoint> &breakpoints)
{
    LogCall("breakpoints.set_exception_breakpoints");

    ManagedDebuggerStub &stub = GetStub();
    stub.setExceptionBreakpointsCalls.push_back(ManagedDebuggerStub::SetExceptionBreakpointsCall{exceptionBreakpoints});
    breakpoints = stub.breakpoints;
    return stub.setExceptionBreakpointsResult;
}

} // namespace DNCDbg::Breakpoints

// -----------------------------------------------------------------------------
// Test doubles of the steppers layer
// -----------------------------------------------------------------------------

namespace DNCDbg::Steppers
{

using ManagedDebuggerTestUtil::LogCall;

// The managed debugger checks the state of the debuggee process before it sets up a step, so the double is never
// called by the tests. It reports a failed request, the same way as a thread without an active frame does.
HRESULT SetupStep(ICorDebugThread * /*pThread*/, StepType /*stepType*/)
{
    LogCall("steppers.setup_step");
    return E_FAIL;
}

void Cleanup()
{
    LogCall("steppers.cleanup");
}

} // namespace DNCDbg::Steppers

// -----------------------------------------------------------------------------
// Test doubles of the threads layer
// -----------------------------------------------------------------------------

namespace DNCDbg::Threads
{

using ManagedDebuggerTestUtil::GetStub;
using ManagedDebuggerTestUtil::LogCall;

void SetProcessAttached(bool attached)
{
    LogCall("threads.set_process_attached");
    GetStub().processAttachedStates.push_back(attached);
}

void Cleanup()
{
    LogCall("threads.cleanup");
}

} // namespace DNCDbg::Threads

// -----------------------------------------------------------------------------
// Test doubles of the variables layer
// -----------------------------------------------------------------------------

namespace DNCDbg::Variables
{

using ManagedDebuggerTestUtil::LogCall;

// The managed debugger checks the state of the debuggee process before it passes a request to the variables layer, so
// the request doubles below are never called by the tests. They report a failed request, the same way as a request for
// a variable that does not exist.
HRESULT GetVariables(ICorDebugProcess * /*pProcess*/, uint32_t /*variablesReference*/,
                     std::vector<Variable> & /*variables*/)
{
    LogCall("variables.get_variables");
    return E_FAIL;
}

HRESULT SetVariable(ICorDebugProcess * /*pProcess*/, const std::string & /*name*/, const std::string & /*value*/,
                    uint32_t /*ref*/, std::string & /*output*/)
{
    LogCall("variables.set_variable");
    return E_FAIL;
}

HRESULT SetExpression(ICorDebugProcess * /*pProcess*/, FrameId /*frameId*/,
                      const std::string & /*expressionWithFormat*/, const std::string & /*value*/,
                      std::string & /*output*/)
{
    LogCall("variables.set_expression");
    return E_FAIL;
}

HRESULT GetScopes(ICorDebugProcess * /*pProcess*/, FrameId /*frameId*/, std::vector<Scope> & /*scopes*/)
{
    LogCall("variables.get_scopes");
    return E_FAIL;
}

HRESULT Evaluate(ICorDebugProcess * /*pProcess*/, FrameId /*frameId*/, const std::string & /*expressionWithFormat*/,
                 Variable & /*variable*/, std::string & /*output*/)
{
    LogCall("variables.evaluate");
    return E_FAIL;
}

void Cleanup()
{
    LogCall("variables.cleanup");
}

} // namespace DNCDbg::Variables

// -----------------------------------------------------------------------------
// Test doubles of the evaluation layer
// -----------------------------------------------------------------------------

namespace DNCDbg::Evaluation
{

using ManagedDebuggerTestUtil::LogCall;

void Cleanup()
{
    LogCall("evaluation.cleanup");
}

} // namespace DNCDbg::Evaluation

// -----------------------------------------------------------------------------
// Test doubles of the evaluation waiter
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalWaiter
{

using ManagedDebuggerTestUtil::GetStub;
using ManagedDebuggerTestUtil::LogCall;

void CancelEvalRunning()
{
    LogCall("eval_waiter.cancel_eval_running");
    ++GetStub().cancelEvalRunningCount;
}

} // namespace DNCDbg::EvalWaiter
