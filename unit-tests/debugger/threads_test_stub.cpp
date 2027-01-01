// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the threads tests (src/debugger/threads.cpp).
//
// The threads layer resolves the user thread name through the walkers, the evaluation helpers and the value
// printer, and reports the last stopped thread to the breakpoints layer, which keeps the IL offset of the stop. The
// doubles below replace those layers: they record the requests of the threads layer in ThreadsStub (see
// threads_test_util.h) and return the results stored there, so a test sets up the name of a thread and checks which
// layers the threads layer called.
//
// The real threads layer is compiled under the ThreadsTest namespace, because the tests of the other debugger layers
// double the threads layer. The evaluation helpers are doubled by the frames tests, so the threads layer and the
// double of the evaluation helpers below are compiled under the EvalValueHelpersTest namespace (see
// unit-tests/CMakeLists.txt). The renames let the real threads layer and the doubles below be linked into the test
// executable together with the doubles of the other test suites.

#include "debugger/breakpoints/breakpoints.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/valueprint.h"
#include "unit-tests/debugger/threads_test_util.h"
#include "utils/hresult.h"
#include <string>

namespace ThreadsTestUtil
{

ThreadsStub &GetStub()
{
    static ThreadsStub stub;
    return stub;
}

} // namespace ThreadsTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the walkers
// -----------------------------------------------------------------------------

namespace DNCDbg::Walkers
{

using ThreadsTestUtil::GetStub;
using ThreadsTestUtil::ThreadsStub;

// Like the real walker, the double offers the members of the object one by one and stops the walk when the callback
// returns S_CAN_EXIT, so the recorded names are the members that the walk visited.
HRESULT WalkMembers(ICorDebugValue *pInputValue, ICorDebugThread *pThread, FrameLevel frameLevel,
                    bool provideSetterData, FormatSpecifier specifier, const WalkMembersCallback &cb)
{
    ThreadsStub &stub = GetStub();
    stub.walkMembersCalls.push_back(
        ThreadsStub::WalkMembersCall{pInputValue, pThread, frameLevel, provideSetterData, specifier});

    if (FAILED(stub.walkMembersResult))
    {
        return stub.walkMembersResult;
    }

    const auto getValue = [&stub](ICorDebugValue **ppResultValue, std::string *) -> HRESULT
    {
        ++stub.getValueCalls;

        if (FAILED(stub.getValueResult))
        {
            return stub.getValueResult;
        }

        if (ppResultValue == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppResultValue = stub.pMemberValue;
        if (stub.pMemberValue != nullptr)
        {
            stub.pMemberValue->AddRef();
        }

        return S_OK;
    };

    for (const std::string &memberName : stub.memberNames)
    {
        stub.offeredMemberNames.push_back(memberName);

        const HRESULT hr = cb(nullptr, false, memberName, getValue, nullptr, nullptr);
        if (hr == S_CAN_EXIT)
        {
            return S_CAN_EXIT; // Fast exit from the loop.
        }

        if (FAILED(hr))
        {
            return hr;
        }
    }

    return S_OK;
}

} // namespace DNCDbg::Walkers

// -----------------------------------------------------------------------------
// Test doubles of the evaluation helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalValueHelpers
{

using ThreadsTestUtil::GetStub;
using ThreadsTestUtil::ThreadsStub;

HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull)
{
    ThreadsStub &stub = GetStub();
    stub.dereferenceAndUnboxValueRequests.push_back(pValue);

    if (ppOutputValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppOutputValue = nullptr;
    if (pIsNull != nullptr)
    {
        *pIsNull = FALSE;
    }

    if (FAILED(stub.dereferenceAndUnboxValueResult))
    {
        return stub.dereferenceAndUnboxValueResult;
    }

    // The value of the `_name` field is a reference value, so by default the value is reported as its own
    // dereferenced and unboxed value. Like the real helper, a null reference reports the null flag together with the
    // reference value itself.
    ICorDebugValue *pOutputValue = (stub.pDereferencedValue != nullptr) ? stub.pDereferencedValue : pValue;
    if (pOutputValue == nullptr)
    {
        return E_FAIL;
    }

    if (pIsNull != nullptr && stub.dereferencedValueIsNull == TRUE)
    {
        *pIsNull = TRUE;
    }

    pOutputValue->AddRef();
    *ppOutputValue = pOutputValue;
    return S_OK;
}

} // namespace DNCDbg::EvalValueHelpers

// -----------------------------------------------------------------------------
// Test doubles of the value printer
// -----------------------------------------------------------------------------

namespace DNCDbg
{

using ThreadsTestUtil::GetStub;
using ThreadsTestUtil::ThreadsStub;

// The value of the `_name` field is a string, whose text the double reports as the user thread name of the thread.
HRESULT PrintStringValue(ICorDebugValue *pValue, std::string &output)
{
    ThreadsStub &stub = GetStub();
    stub.printStringValueRequests.push_back(pValue);

    if (FAILED(stub.printStringValueResult))
    {
        return stub.printStringValueResult;
    }

    output = stub.stringValue;
    return S_OK;
}

} // namespace DNCDbg

// -----------------------------------------------------------------------------
// Test doubles of the breakpoints layer
// -----------------------------------------------------------------------------

namespace DNCDbg::Breakpoints
{

using ThreadsTestUtil::GetStub;

void SetLastStoppedIlOffset(ICorDebugThread *pThread)
{
    GetStub().lastStoppedIlOffsetThreads.push_back(pThread);
}

} // namespace DNCDbg::Breakpoints
