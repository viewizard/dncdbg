// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the breakpoints facade tests (src/debugger/breakpoints/breakpoints.cpp).
//
// The breakpoints facade hides the breakpoint layers from the rest of the debugger code: it passes the breakpoint
// requests of the protocol to the source, the function and the exception breakpoint layers, hands the breakpoint ID
// sequence to the layers, forwards the managed callbacks of the break breakpoint, the entry breakpoint, the source
// breakpoints, the function breakpoints and the exception breakpoints layers, and clears the internal state of the
// layers with the debug session lifecycle. The doubles below replace those layers: they record the calls of the facade
// in BreakpointsStub (see breakpoints_test_util.h) and return the results stored there, so a test configures the
// results it needs and checks which layers the facade called, with which arguments and in which order.
//
// The layers that are doubled below are doubled by the other test suites as well, so the breakpoints facade and the
// doubles below are compiled with the names renamed for the breakpoints facade tests (see unit-tests/CMakeLists.txt),
// which lets the real breakpoints facade and the doubles below be linked into the test executable together with the
// doubles of the other test suites.

#include "debugger/breakpoints/breakpoint_break.h"
#include "debugger/breakpoints/breakpoint_entry.h"
#include "debugger/breakpoints/breakpoints_exception.h"
#include "debugger/breakpoints/breakpoints_function.h"
#include "debugger/breakpoints/breakpoints_source.h"
#include "debugger/breakpoints/internal_helpers.h"
#include "unit-tests/debugger/breakpoints/breakpoints_test_util.h"
#include <cstddef>
#include <cstdint>
#include <vector>

namespace BreakpointsTestUtil
{

BreakpointsStub &GetStub()
{
    static BreakpointsStub breakpointsStub;
    return breakpointsStub;
}

} // namespace BreakpointsTestUtil

namespace DNCDbg
{

namespace
{

// Requests a breakpoint ID for every breakpoint of the request through the ID callback of the facade, the way the
// breakpoint layers request an ID for each new breakpoint, and records the IDs.
void RequestBreakpointIds(const FunctionRef<uint32_t()> &getId, size_t count)
{
    BreakpointsTestUtil::BreakpointsStub &stub = BreakpointsTestUtil::GetStub();
    for (size_t i = 0; i < count; ++i)
    {
        stub.requestedIds.push_back(getId());
    }
}

// Appends the breakpoints that the test configured to the breakpoints of the caller, the way the breakpoint layers
// report the breakpoints of a request.
void ReportBreakpoints(std::vector<Breakpoint> &breakpoints)
{
    const std::vector<Breakpoint> &reported = BreakpointsTestUtil::GetStub().breakpoints;
    breakpoints.insert(breakpoints.end(), reported.cbegin(), reported.cend());
}

} // unnamed namespace

} // namespace DNCDbg

// -----------------------------------------------------------------------------
// Test doubles of the break breakpoint layer
// -----------------------------------------------------------------------------

namespace DNCDbg::BreakBreakpoint
{

using BreakpointsTestUtil::BreakpointsStub;
using BreakpointsTestUtil::GetStub;
using BreakpointsTestUtil::LogCall;

void SetLastStoppedIlOffset(ICorDebugThread *pThread)
{
    LogCall("break_breakpoint.set_last_stopped_il_offset");
    GetStub().lastStoppedIlOffsetRequests.push_back(pThread);
}

// Reports the result that the test configured for the break callback, the way the real layer reports whether the break
// event is a duplicate stop event of the code point of the last stop.
HRESULT ManagedCallbackBreak(ICorDebugThread *pThread, ThreadId lastStoppedThreadId)
{
    LogCall("break_breakpoint.managed_callback_break");

    BreakpointsStub &stub = GetStub();
    stub.breakRequests.push_back(BreakpointsStub::BreakRequest{pThread, lastStoppedThreadId});
    return stub.breakResult;
}

void Cleanup()
{
    LogCall("break_breakpoint.cleanup");
}

} // namespace DNCDbg::BreakBreakpoint

// -----------------------------------------------------------------------------
// Test doubles of the entry breakpoint layer
// -----------------------------------------------------------------------------

namespace DNCDbg::EntryBreakpoint
{

using BreakpointsTestUtil::GetStub;
using BreakpointsTestUtil::LogCall;

// Reports the result that the test configured for the entry breakpoint check: S_OK for a hit of the entry breakpoint
// and S_FALSE for a break of another code point.
HRESULT CheckBreakpointHit(ICorDebugBreakpoint *pBreakpoint)
{
    LogCall("entry_breakpoint.check_breakpoint_hit");
    GetStub().entryCheckRequests.push_back(pBreakpoint);
    return GetStub().entryCheckResult;
}

HRESULT ManagedCallbackLoadModule(ICorDebugModule *pModule)
{
    LogCall("entry_breakpoint.managed_callback_load_module");
    GetStub().entryLoadModuleRequests.push_back(pModule);
    return GetStub().entryLoadModuleResult;
}

void Cleanup()
{
    LogCall("entry_breakpoint.cleanup");
}

} // namespace DNCDbg::EntryBreakpoint

// -----------------------------------------------------------------------------
// Test doubles of the exception breakpoints layer
// -----------------------------------------------------------------------------

namespace DNCDbg::ExceptionBreakpoints
{

using BreakpointsTestUtil::BreakpointsStub;
using BreakpointsTestUtil::GetStub;
using BreakpointsTestUtil::LogCall;

HRESULT SetExceptionBreakpoints(const std::vector<ExceptionBreakpoint> &exceptionBreakpoints,
                                std::vector<Breakpoint> &breakpoints, const FunctionRef<uint32_t()> &getId)
{
    LogCall("exception_breakpoints.set_exception_breakpoints");

    BreakpointsStub &stub = GetStub();
    stub.setExceptionBreakpointsRequests.push_back(
        BreakpointsStub::SetExceptionBreakpointsRequest{exceptionBreakpoints});

    RequestBreakpointIds(getId, exceptionBreakpoints.size());
    ReportBreakpoints(breakpoints);
    return stub.setExceptionBreakpointsResult;
}

// Reports the exception info that the test configured, the way the real layer reports the exception that the stopped
// thread threw. A failed request leaves the exception info of the caller unchanged.
HRESULT GetExceptionInfo(ICorDebugThread *pThread, ExceptionInfo &exceptionInfo)
{
    LogCall("exception_breakpoints.get_exception_info");

    BreakpointsStub &stub = GetStub();
    stub.getExceptionInfoRequests.push_back(pThread);
    if (FAILED(stub.getExceptionInfoResult))
    {
        return stub.getExceptionInfoResult;
    }

    exceptionInfo.exceptionId = stub.exceptionId;
    exceptionInfo.description = stub.exceptionDescription;
    exceptionInfo.breakMode = stub.exceptionBreakMode;
    return S_OK;
}

// Reports the result that the test configured for the exception callback, the way the real layer reports whether the
// exception stops the debuggee or continues the execution.
HRESULT ManagedCallbackException(ICorDebugThread *pThread, ExceptionCallbackType eventType)
{
    LogCall("exception_breakpoints.managed_callback_exception");

    BreakpointsStub &stub = GetStub();
    stub.exceptionCallbackRequests.push_back(BreakpointsStub::ExceptionCallbackRequest{pThread, eventType});
    return stub.exceptionCallbackResult;
}

// Reports the result that the test configured for the thread exit callback, the way the real layer drops the
// exception state of the exited thread.
HRESULT ManagedCallbackExitThread(ICorDebugThread *pThread)
{
    LogCall("exception_breakpoints.managed_callback_exit_thread");
    GetStub().exitThreadRequests.push_back(pThread);
    return GetStub().exitThreadResult;
}

void Initialize()
{
    LogCall("exception_breakpoints.initialize");
}

void Cleanup()
{
    LogCall("exception_breakpoints.cleanup");
}

} // namespace DNCDbg::ExceptionBreakpoints

// -----------------------------------------------------------------------------
// Test doubles of the function breakpoints layer
// -----------------------------------------------------------------------------

namespace DNCDbg::FunctionBreakpoints
{

using BreakpointsTestUtil::BreakpointsStub;
using BreakpointsTestUtil::GetStub;
using BreakpointsTestUtil::LogCall;

HRESULT SetFunctionBreakpoints(bool haveProcess, const std::vector<FunctionBreakpoint> &functionBreakpoints,
                               std::vector<Breakpoint> &breakpoints, const FunctionRef<uint32_t()> &getId)
{
    LogCall("function_breakpoints.set_function_breakpoints");

    BreakpointsStub &stub = GetStub();
    stub.setFunctionBreakpointsRequests.push_back(
        BreakpointsStub::SetFunctionBreakpointsRequest{haveProcess, functionBreakpoints});

    RequestBreakpointIds(getId, functionBreakpoints.size());
    ReportBreakpoints(breakpoints);
    return stub.setFunctionBreakpointsResult;
}

// Reports the result that the test configured for the function breakpoint check and appends the IDs of the hit
// function breakpoints to the IDs of the caller, the way the real layer reports the breakpoints of a hit.
HRESULT CheckBreakpointHit(ICorDebugThread *pThread, ICorDebugBreakpoint *pBreakpoint,
                           std::vector<uint32_t> &hitBreakpointIds)
{
    LogCall("function_breakpoints.check_breakpoint_hit");

    BreakpointsStub &stub = GetStub();
    stub.functionCheckRequests.push_back(BreakpointsStub::CheckBreakpointHitRequest{pThread, pBreakpoint});
    if (stub.functionCheckResult == S_OK)
    {
        hitBreakpointIds.insert(hitBreakpointIds.end(), stub.functionHitBreakpointIds.cbegin(),
                                stub.functionHitBreakpointIds.cend());
    }

    return stub.functionCheckResult;
}

HRESULT ManagedCallbackLoadModule(ICorDebugModule *pModule)
{
    LogCall("function_breakpoints.managed_callback_load_module");
    GetStub().functionLoadModuleRequests.push_back(pModule);
    return GetStub().functionLoadModuleResult;
}

HRESULT ManagedCallbackUnloadModule(ICorDebugModule *pModule)
{
    LogCall("function_breakpoints.managed_callback_unload_module");
    GetStub().functionUnloadModuleRequests.push_back(pModule);
    return GetStub().functionUnloadModuleResult;
}

void Initialize()
{
    LogCall("function_breakpoints.initialize");
}

void Cleanup()
{
    LogCall("function_breakpoints.cleanup");
}

} // namespace DNCDbg::FunctionBreakpoints

// -----------------------------------------------------------------------------
// Test doubles of the source breakpoints layer
// -----------------------------------------------------------------------------

namespace DNCDbg::SourceBreakpoints
{

using BreakpointsTestUtil::BreakpointsStub;
using BreakpointsTestUtil::GetStub;
using BreakpointsTestUtil::LogCall;

HRESULT SetSourceBreakpoints(bool haveProcess, const Source &source,
                             const std::vector<SourceBreakpoint> &sourceBreakpoints,
                             std::vector<Breakpoint> &breakpoints, const FunctionRef<uint32_t()> &getId)
{
    LogCall("source_breakpoints.set_source_breakpoints");

    BreakpointsStub &stub = GetStub();
    stub.setSourceBreakpointsRequests.push_back(
        BreakpointsStub::SetSourceBreakpointsRequest{haveProcess, source, sourceBreakpoints});

    RequestBreakpointIds(getId, sourceBreakpoints.size());
    ReportBreakpoints(breakpoints);
    return stub.setSourceBreakpointsResult;
}

// Reports the result that the test configured for the source breakpoint check and appends the IDs of the hit source
// breakpoints to the IDs of the caller, the way the real layer reports the breakpoints of a hit.
HRESULT CheckBreakpointHit(ICorDebugThread *pThread, ICorDebugBreakpoint *pBreakpoint,
                           std::vector<uint32_t> &hitBreakpointIds)
{
    LogCall("source_breakpoints.check_breakpoint_hit");

    BreakpointsStub &stub = GetStub();
    stub.sourceCheckRequests.push_back(BreakpointsStub::CheckBreakpointHitRequest{pThread, pBreakpoint});
    if (stub.sourceCheckResult == S_OK)
    {
        hitBreakpointIds.insert(hitBreakpointIds.end(), stub.sourceHitBreakpointIds.cbegin(),
                                stub.sourceHitBreakpointIds.cend());
    }

    return stub.sourceCheckResult;
}

HRESULT ManagedCallbackLoadModule(ICorDebugModule *pModule)
{
    LogCall("source_breakpoints.managed_callback_load_module");
    GetStub().sourceLoadModuleRequests.push_back(pModule);
    return GetStub().sourceLoadModuleResult;
}

HRESULT ManagedCallbackUnloadModule(ICorDebugModule *pModule)
{
    LogCall("source_breakpoints.managed_callback_unload_module");
    GetStub().sourceUnloadModuleRequests.push_back(pModule);
    return GetStub().sourceUnloadModuleResult;
}

void Initialize()
{
    LogCall("source_breakpoints.initialize");
}

void Cleanup()
{
    LogCall("source_breakpoints.cleanup");
}

} // namespace DNCDbg::SourceBreakpoints

// -----------------------------------------------------------------------------
// Test doubles of the breakpoint helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::BreakpointHelpers
{

using BreakpointsTestUtil::LogCall;

void Cleanup()
{
    LogCall("breakpoint_helpers.cleanup");
}

} // namespace DNCDbg::BreakpointHelpers
