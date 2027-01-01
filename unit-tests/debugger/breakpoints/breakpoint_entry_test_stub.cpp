// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the entry breakpoint tests (src/debugger/breakpoints/breakpoint_entry.cpp).
//
// The entry breakpoint layer activates the entry breakpoint through the breakpoint helpers, compares the breakpoint
// of a hit with the entry breakpoint through those helpers and deactivates the entry breakpoint when it is hit. The
// doubles below replace the helpers: they record the requests of the layer under test in BreakpointHelpersStub (see
// breakpoint_entry_test_util.h) and return the results stored there, so a test checks which code point the layer
// activated and which breakpoints it compared.
//
// The breakpoints that the activation double reports are created and owned by the stub. Like the registry of the
// real implementation, the stub keeps a reference to every breakpoint that it returns, so the entry breakpoint layer
// owns a reference of its own, which it releases when the entry breakpoint is cleaned up or hit.

#include "debugger/breakpoints/internal_helpers.h"
#include "unit-tests/debugger/breakpoints/breakpoint_entry_test_util.h"

namespace BreakpointEntryTestUtil
{

BreakpointHelpersStub &GetStub()
{
    static BreakpointHelpersStub breakpointHelpersStub;
    return breakpointHelpersStub;
}

} // namespace BreakpointEntryTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the breakpoint helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::BreakpointHelpers
{

using BreakpointEntryTestUtil::BreakpointHelpersStub;
using BreakpointEntryTestUtil::FakeFunctionBreakpoint;
using BreakpointEntryTestUtil::GetStub;

// Reports the breakpoints as the same breakpoint only when they are the same object, unless the test forces the call
// to fail.
HRESULT IsSameFunctionBreakpoint(ICorDebugFunctionBreakpoint *pBreakpoint1, ICorDebugFunctionBreakpoint *pBreakpoint2)
{
    BreakpointHelpersStub &stub = GetStub();
    stub.compareRequests.push_back(BreakpointHelpersStub::ComparisonRequest{pBreakpoint1, pBreakpoint2});

    if (FAILED(stub.compareResult))
    {
        return stub.compareResult;
    }

    return (pBreakpoint1 == pBreakpoint2) ? S_OK : S_FALSE;
}

// Activates a breakpoint of a fake debuggee: the double records the request and reports a breakpoint of the stub
// unless the test forces the call to fail.
HRESULT ActivateManagedBreakpoint(CORDB_ADDRESS modAddress, uint32_t methodToken, uint32_t ilOffset,
                                  ICorDebugModule *pModule, ICorDebugFunctionBreakpoint **ppFuncBreakpoint)
{
    BreakpointHelpersStub &stub = GetStub();
    stub.activateRequests.push_back(
        BreakpointHelpersStub::ActivationRequest{modAddress, methodToken, ilOffset, pModule});

    if (FAILED(stub.activateResult))
    {
        return stub.activateResult;
    }

    if (ppFuncBreakpoint == nullptr)
    {
        return E_INVALIDARG;
    }

    stub.activatedBreakpoints.emplace_back();
    FakeFunctionBreakpoint &breakpoint = stub.activatedBreakpoints.back();
    breakpoint.AddRef();
    *ppFuncBreakpoint = &breakpoint;
    return S_OK;
}

// Records the request and releases the reference of the caller when the call succeeds, the way the real function
// drops the breakpoint from the registry once the caller releases its reference.
HRESULT DeactivateManagedBreakpoint(ToRelease<ICorDebugFunctionBreakpoint> &trFuncBreakpoint)
{
    BreakpointHelpersStub &stub = GetStub();
    stub.deactivateRequests.push_back(trFuncBreakpoint.GetPtr());

    if (FAILED(stub.deactivateResult))
    {
        return stub.deactivateResult;
    }

    // Like the real function, the call releases the reference that the caller holds. The breakpoint object itself
    // belongs to the stub, which keeps its own reference until the test ends.
    trFuncBreakpoint.Free();
    return S_OK;
}

} // namespace DNCDbg::BreakpointHelpers
