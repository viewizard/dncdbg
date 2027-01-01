// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the steppers facade tests (src/debugger/steppers/steppers.cpp).
//
// The steppers facade hides the simple and the async steppers from the rest of the debugger code: it sets up the
// step of a thread through both steppers, forwards the breakpoint and the step complete callbacks to them, disables
// the steppers of a process, clears their state on the debug session cleanup, and takes the step start sequence
// point, the next user code IL offset and the sequence point of the statement at the instruction pointer from the
// debug info layer. The doubles below replace those layers: they record the calls of the facade in SteppersStub
// (see steppers_test_util.h) and return the results stored there, so a test configures the results it needs and
// checks which layers the facade called, with which arguments and in which order.
//
// The layers that are doubled below are doubled by the other test suites as well, so the steppers facade, its tests
// and the doubles below are compiled with the names renamed for the steppers facade tests (see
// unit-tests/CMakeLists.txt), which lets the real steppers facade and the doubles below be linked into the test
// executable together with the doubles of the other test suites.

#include "debugger/steppers/stepper_async.h"
#include "debugger/steppers/stepper_simple.h"
#include "debuginfo/debuginfo.h"
#include "unit-tests/debugger/steppers/steppers_test_util.h"

namespace SteppersTestUtil
{

SteppersStub &GetStub()
{
    static SteppersStub stub;
    return stub;
}

} // namespace SteppersTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the debug info layer
// -----------------------------------------------------------------------------

namespace DNCDbg::DebugInfo
{

using SteppersTestUtil::GetStub;
using SteppersTestUtil::LogCall;
using SteppersTestUtil::SteppersStub;

// Records the frame that the facade requested the step start sequence point for and reports the configured step
// start sequence point. Like the real function, a failed request leaves the output sequence point unchanged, and a
// success code is reported as is.
HRESULT GetSequencePointByFrame(ICorDebugFrame *pFrame, PDB::SequencePoint &sequencePoint,
                                PDB::GlobalFileIndex * /*pGlobalFileIndex*/)
{
    LogCall("debug_info.get_sequence_point_by_frame");

    SteppersStub &stub = GetStub();
    stub.getSequencePointByFrameRequests.push_back(pFrame);
    if (FAILED(stub.getSequencePointByFrameResult))
    {
        return stub.getSequencePointByFrameResult;
    }

    sequencePoint = stub.frameSequencePoint;
    return stub.getSequencePointByFrameResult;
}

// Records the module, the method token and the IL offset that the facade requested the next user code IL offset
// for and reports the configured offset. A failed request leaves the output offset unchanged, and the result code
// is reported as is, so a test checks the handling of CORDBG_E_CODE_NOT_AVAILABLE.
HRESULT GetNextUserCodeILOffset(ICorDebugModule *pModule, mdMethodDef methodToken, uint32_t ilOffset,
                                uint32_t &ilNextOffset)
{
    LogCall("debug_info.get_next_user_code_il_offset");

    SteppersStub &stub = GetStub();
    stub.getNextUserCodeILOffsetRequests.push_back(
        SteppersStub::NextUserCodeILOffsetRequest{pModule, methodToken, ilOffset});
    if (FAILED(stub.getNextUserCodeILOffsetResult))
    {
        return stub.getNextUserCodeILOffsetResult;
    }

    ilNextOffset = stub.nextUserCodeILOffset;
    return stub.getNextUserCodeILOffsetResult;
}

// Records the module address, the method token and the IL offset that the facade requested the sequence point for
// and reports the configured sequence point. Like the real function, a failed request leaves the output sequence
// point unchanged, and a success code is reported as is.
HRESULT GetSequencePointByILOffset(CORDB_ADDRESS modAddress, mdMethodDef methodToken, uint32_t ilOffset,
                                   PDB::SequencePoint &sequencePoint)
{
    LogCall("debug_info.get_sequence_point_by_il_offset");

    SteppersStub &stub = GetStub();
    stub.getSequencePointByILOffsetRequests.push_back(
        SteppersStub::SequencePointRequest{modAddress, methodToken, ilOffset});
    if (FAILED(stub.getSequencePointByILOffsetResult))
    {
        return stub.getSequencePointByILOffsetResult;
    }

    sequencePoint = stub.sequencePoint;
    return stub.getSequencePointByILOffsetResult;
}

} // namespace DNCDbg::DebugInfo

// -----------------------------------------------------------------------------
// Test doubles of the simple stepper
// -----------------------------------------------------------------------------

namespace DNCDbg::SimpleStepper
{

using SteppersTestUtil::GetStub;
using SteppersTestUtil::LogCall;
using SteppersTestUtil::SteppersStub;

HRESULT SetupStep(ICorDebugThread *pThread, StepType stepType)
{
    LogCall("simple_stepper.setup_step");

    SteppersStub &stub = GetStub();
    stub.simpleSetupStepRequests.push_back(SteppersStub::SetupStepRequest{pThread, stepType});
    return stub.simpleSetupStepResult;
}

HRESULT ManagedCallbackBreakpoint(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread)
{
    LogCall("simple_stepper.managed_callback_breakpoint");

    SteppersStub &stub = GetStub();
    stub.simpleBreakpointRequests.push_back(SteppersStub::SimpleBreakpointRequest{pAppDomain, pThread});
    return stub.simpleBreakpointResult;
}

// The simple stepper drops its pending step without a request to the managed debugging API and never fails, so the
// double reports S_OK.
HRESULT ManagedCallbackStepComplete()
{
    LogCall("simple_stepper.managed_callback_step_complete");
    ++GetStub().simpleStepCompleteCalls;
    return S_OK;
}

HRESULT DisableAll(ICorDebugProcess *pProcess)
{
    LogCall("simple_stepper.disable_all");

    SteppersStub &stub = GetStub();
    stub.simpleDisableAllRequests.push_back(pProcess);
    return stub.simpleDisableAllResult;
}

void Cleanup()
{
    LogCall("simple_stepper.cleanup");
    ++GetStub().simpleCleanupCalls;
}

} // namespace DNCDbg::SimpleStepper

// -----------------------------------------------------------------------------
// Test doubles of the async stepper
// -----------------------------------------------------------------------------

namespace DNCDbg::AsyncStepper
{

using SteppersTestUtil::GetStub;
using SteppersTestUtil::LogCall;
using SteppersTestUtil::SteppersStub;

HRESULT SetupStep(ICorDebugThread *pThread, StepType stepType)
{
    LogCall("async_stepper.setup_step");

    SteppersStub &stub = GetStub();
    stub.asyncSetupStepRequests.push_back(SteppersStub::SetupStepRequest{pThread, stepType});
    return stub.asyncSetupStepResult;
}

HRESULT ManagedCallbackBreakpoint(ICorDebugThread *pThread)
{
    LogCall("async_stepper.managed_callback_breakpoint");
    GetStub().asyncBreakpointRequests.push_back(pThread);
    return GetStub().asyncBreakpointResult;
}

// The async stepper drops its pending step and deactivates the step notification breakpoint, and never fails, so the
// double reports S_OK.
HRESULT ManagedCallbackStepComplete()
{
    LogCall("async_stepper.managed_callback_step_complete");
    ++GetStub().asyncStepCompleteCalls;
    return S_OK;
}

HRESULT DisableAll()
{
    LogCall("async_stepper.disable_all");
    ++GetStub().asyncDisableAllCalls;
    return GetStub().asyncDisableAllResult;
}

void Cleanup()
{
    LogCall("async_stepper.cleanup");
    ++GetStub().asyncCleanupCalls;
}

} // namespace DNCDbg::AsyncStepper
