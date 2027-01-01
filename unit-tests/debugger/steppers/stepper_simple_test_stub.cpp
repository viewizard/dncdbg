// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the simple stepper tests (src/debugger/steppers/stepper_simple.cpp).
//
// The simple stepper resolves the thread ID of the step owner through the threads layer and the IL range of the
// statement at the instruction pointer through the debug info layer. The doubles below replace those layers: they
// record the requests of the simple stepper in StepperSimpleStub (see stepper_simple_test_util.h) and return the
// results stored there, so a test sets up the step range of the thread and checks which threads the simple stepper
// requested the step range for.
//
// The test executable links the real threads and debug info layers and the doubles of the other test suites, so the
// simple stepper and the doubles below are compiled under the names renamed for the simple stepper tests (see
// unit-tests/CMakeLists.txt), which lets the real simple stepper and the doubles below be linked into the test
// executable together with them.

#include "debugger/threads.h"
#include "debuginfo/debuginfo.h"
#include "unit-tests/debugger/steppers/stepper_simple_test_util.h"

namespace StepperSimpleTestUtil
{

StepperSimpleStub &GetStub()
{
    static StepperSimpleStub stub;
    return stub;
}

} // namespace StepperSimpleTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the debug info layer
// -----------------------------------------------------------------------------

namespace DNCDbg::DebugInfo
{

using StepperSimpleTestUtil::GetStub;
using StepperSimpleTestUtil::StepperSimpleStub;

// Records the thread that the simple stepper requested the step range for and reports the configured step range.
// Like the real function, a failed request leaves the output range unchanged; a success code is reported as is, so a
// test checks the handling of a success code that is not S_OK.
HRESULT GetStepRangeFromCurrentIP(ICorDebugThread *pThread, COR_DEBUG_STEP_RANGE &range)
{
    StepperSimpleStub &stub = GetStub();
    stub.getStepRangeRequests.push_back(pThread);

    if (FAILED(stub.getStepRangeResult))
    {
        return stub.getStepRangeResult;
    }

    range.startOffset = stub.stepRangeStartOffset;
    range.endOffset = stub.stepRangeEndOffset;
    return stub.getStepRangeResult;
}

} // namespace DNCDbg::DebugInfo

// -----------------------------------------------------------------------------
// Test doubles of the threads layer
// -----------------------------------------------------------------------------

namespace DNCDbg::Threads
{

using DNCDbg::ThreadId;

// Returns the thread ID of the given thread, the same way the real function does. The thread double records the
// request itself, so the double does not keep a request list of its own.
ThreadId GetId(ICorDebugThread *pThread)
{
    if (pThread == nullptr)
    {
        return ThreadId::Invalid;
    }

    DWORD threadId = 0;
    const HRESULT hr = pThread->GetID(&threadId);
    return SUCCEEDED(hr) && threadId != 0 ? ThreadId{threadId} : ThreadId::Invalid;
}

} // namespace DNCDbg::Threads
