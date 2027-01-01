// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_MANAGEDDEBUGGER_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_MANAGEDDEBUGGER_TEST_UTIL_H

// Stub state of the managed debugger tests (src/debugger/manageddebugger.cpp).
//
// The managed debugger reports the debuggee events to the debugger layers and passes the protocol requests to them.
// The doubles below (see manageddebugger_test_stub.cpp) replace the layers that the managed debugger calls and that
// are not compiled into the test executable: they record the calls of the managed debugger in ManagedDebuggerStub and
// return the results stored there, so a test configures the results it needs and checks which layers the managed
// debugger called and in which order.
//
// The calls of the layers that the other test suites already double are defined by those tests (see
// callbacksqueue_test_stub.cpp and managedcallback_test_stub.cpp), since the test executable links the doubles of every
// test suite into a single binary. The doubles below define only the calls that are missing there.

#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/protocol.h"
#include <string_view>
#include <vector>

namespace ManagedDebuggerTestUtil
{

using DNCDbg::Breakpoint;
using DNCDbg::ExceptionBreakpoint;
using DNCDbg::FunctionBreakpoint;
using DNCDbg::Source;
using DNCDbg::SourceBreakpoint;

// The state of the test doubles of the managed debugger tests. The doubles of the debugger layers record the calls of
// the managed debugger here and return the results stored here, so a test sets up the results it needs and checks
// which layers the managed debugger called and in which order.
struct ManagedDebuggerStub
{
    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The names of the calls, in call order. A test checks the whole sequence of the calls with ExpectCallLog(), or
    // the arguments of the calls that matter for the logic under test.
    std::vector<std::string_view> callLog;

    // The arguments of Breakpoints::SetSourceBreakpoints().
    struct SetSourceBreakpointsCall
    {
        bool haveProcess{false};
        Source source;
        std::vector<SourceBreakpoint> sourceBreakpoints;
    };
    std::vector<SetSourceBreakpointsCall> setSourceBreakpointsCalls;

    // The arguments of Breakpoints::SetFunctionBreakpoints().
    struct SetFunctionBreakpointsCall
    {
        bool haveProcess{false};
        std::vector<FunctionBreakpoint> functionBreakpoints;
    };
    std::vector<SetFunctionBreakpointsCall> setFunctionBreakpointsCalls;

    // The arguments of Breakpoints::SetExceptionBreakpoints().
    struct SetExceptionBreakpointsCall
    {
        std::vector<ExceptionBreakpoint> exceptionBreakpoints;
    };
    std::vector<SetExceptionBreakpointsCall> setExceptionBreakpointsCalls;

    // The values passed to Threads::SetProcessAttached(), in call order.
    std::vector<bool> processAttachedStates;

    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The results of the breakpoint requests of the breakpoints layer, which a test can force to fail.
    HRESULT setSourceBreakpointsResult{S_OK};
    HRESULT setFunctionBreakpointsResult{S_OK};
    HRESULT setExceptionBreakpointsResult{S_OK};

    // The breakpoints that the breakpoints layer reports for a request.
    std::vector<Breakpoint> breakpoints;

    // Number of calls of EvalWaiter::CancelEvalRunning().
    int cancelEvalRunningCount{0};
};

// Returns the state of the doubles of the managed debugger tests. The doubles and the tests share it, because the
// managed debugger calls the debugger layers through their free functions.
ManagedDebuggerStub &GetStub();

// Adds the name of a call to the call log of the stub.
inline void LogCall(std::string_view name)
{
    GetStub().callLog.push_back(name);
}

} // namespace ManagedDebuggerTestUtil

#endif // UNIT_TESTS_DEBUGGER_MANAGEDDEBUGGER_TEST_UTIL_H
