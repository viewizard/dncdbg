// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the exception breakpoints tests
// (src/debugger/breakpoints/breakpoints_exception.cpp).
//
// The exception breakpoints layer resolves the display type name of an exception object through the metadata helpers,
// walks the members of the exception object through the walkers, dereferences the string members through the
// evaluation helpers, prints them through the value printer, and resolves ExceptionDispatchInfo.Throw() of the
// runtime through the evaluation metadata helpers. The doubles below replace those layers: they record the requests of
// the layer under test in ExceptionStub (see breakpoints_exception_test_util.h) and return the results stored there,
// so a test describes the exception object and checks which members the layer read.
//
// The layers that are doubled below are doubled by the other test suites as well, so the exception breakpoints layer
// and the doubles below are compiled with the names renamed for the exception breakpoints tests (see
// unit-tests/CMakeLists.txt), which lets the real exception breakpoints layer and the doubles below be linked into the
// test executable together with the doubles of the other test suites.

#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/valueprint.h" // NOLINT(misc-include-cleaner)
#include "metadata/helpers.h"
#include "unit-tests/debugger/breakpoints/breakpoints_exception_test_util.h"
#include "utils/hresult.h"
#include <string>

namespace BreakpointsExceptionTestUtil
{

ExceptionStub &GetStub()
{
    static ExceptionStub exceptionStub;
    return exceptionStub;
}

} // namespace BreakpointsExceptionTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the metadata helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::MetadataHelpers
{

using BreakpointsExceptionTestUtil::ExceptionStub;
using BreakpointsExceptionTestUtil::GetStub;

// Reports the display type name of the value that the test configured. Like the real helper, the call fails for a
// value whose display type name the debug info layer cannot resolve, which leaves the output empty.
HRESULT GetFQDisplayTypeName(ICorDebugValue *pValue, std::string &displayTypeName)
{
    ExceptionStub &stub = GetStub();
    stub.displayTypeNameRequests.push_back(pValue);

    if (FAILED(stub.getFQDisplayTypeNameResult))
    {
        return stub.getFQDisplayTypeNameResult;
    }

    const auto findIt = stub.displayTypeNames.find(pValue);
    if (findIt == stub.displayTypeNames.cend())
    {
        displayTypeName.clear();
        return E_FAIL;
    }

    displayTypeName = findIt->second;
    return S_OK;
}

} // namespace DNCDbg::MetadataHelpers

// -----------------------------------------------------------------------------
// Test doubles of the walkers
// -----------------------------------------------------------------------------

namespace DNCDbg::Walkers
{

using BreakpointsExceptionTestUtil::ExceptionStub;
using BreakpointsExceptionTestUtil::GetStub;

// Like the real walker, the double offers the members of the exception object one by one and stops the walk when the
// callback reports S_CAN_EXIT, so the recorded names are the members that the walk visited. An exception object
// without a member list has no members.
HRESULT WalkMembers(ICorDebugValue *pInputValue, ICorDebugThread *pThread, FrameLevel frameLevel,
                    bool provideSetterData, FormatSpecifier specifier, const WalkMembersCallback &cb)
{
    ExceptionStub &stub = GetStub();
    stub.walkMembersCalls.push_back(
        ExceptionStub::WalkMembersCall{pInputValue, pThread, frameLevel, provideSetterData, specifier});
    const size_t callIndex = stub.walkMembersCalls.size() - 1;

    if (FAILED(stub.walkMembersResult))
    {
        return stub.walkMembersResult;
    }

    const auto findIt = stub.members.find(pInputValue);
    if (findIt == stub.members.cend())
    {
        return S_OK;
    }

    for (ExceptionStub::Member &member : findIt->second)
    {
        stub.walkMembersCalls.at(callIndex).offeredNames.push_back(member.name);

        const auto getValue = [&member](ICorDebugValue **ppResultValue, std::string *) -> HRESULT
        {
            if (ppResultValue != nullptr)
            {
                *ppResultValue = nullptr;
            }

            if (FAILED(member.getValueResult))
            {
                return member.getValueResult;
            }

            if (ppResultValue != nullptr && member.pValue != nullptr)
            {
                member.pValue->AddRef();
                *ppResultValue = member.pValue;
            }

            return S_OK;
        };

        const HRESULT hr = cb(nullptr, false, member.name, getValue, nullptr, nullptr);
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

using BreakpointsExceptionTestUtil::ExceptionStub;
using BreakpointsExceptionTestUtil::GetStub;

HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull)
{
    ExceptionStub &stub = GetStub();
    stub.dereferenceRequests.push_back(pValue);

    if (ppOutputValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppOutputValue = nullptr;
    if (pIsNull != nullptr)
    {
        *pIsNull = FALSE;
    }

    if (FAILED(stub.dereferenceResult))
    {
        return stub.dereferenceResult;
    }

    // The members of an exception object are fields and properties of reference types, so by default a value is
    // reported as its own dereferenced and unboxed value.
    ICorDebugValue *pOutputValue = (stub.pDereferencedValue != nullptr) ? stub.pDereferencedValue : pValue;
    if (pOutputValue == nullptr)
    {
        return E_FAIL;
    }

    pOutputValue->AddRef();
    *ppOutputValue = pOutputValue;
    return S_OK;
}

} // namespace DNCDbg::EvalValueHelpers

namespace DNCDbg::EvalMetadataHelpers
{

using BreakpointsExceptionTestUtil::ExceptionStub;
using BreakpointsExceptionTestUtil::GetStub;

// Reports the ExceptionDispatchInfo.Throw() method that the test configured. Like the real function, the call fails
// when the runtime method cannot be resolved, which leaves the output of the caller unchanged.
HRESULT FindFunctionInModule(ICorDebugThread *pThread, const std::string &moduleFileName, const WSTRING &typeName,
                             const WSTRING &methodName, ICorDebugFunction **ppFunction)
{
    ExceptionStub &stub = GetStub();
    stub.findFunctionRequests.push_back(
        ExceptionStub::FindFunctionRequest{pThread, moduleFileName, typeName, methodName});

    if (FAILED(stub.findFunctionResult))
    {
        return stub.findFunctionResult;
    }

    if (ppFunction == nullptr)
    {
        return E_INVALIDARG;
    }

    if (stub.pExceptionDispatchInfoThrowFunction == nullptr)
    {
        return E_FAIL;
    }

    *ppFunction = stub.pExceptionDispatchInfoThrowFunction;
    (*ppFunction)->AddRef();
    return S_OK;
}

} // namespace DNCDbg::EvalMetadataHelpers

// -----------------------------------------------------------------------------
// Test doubles of the value printer
// -----------------------------------------------------------------------------

namespace DNCDbg
{

using BreakpointsExceptionTestUtil::ExceptionStub;
using BreakpointsExceptionTestUtil::GetStub;

// Reports the text of the printed value that the test configured. Like the real value printer, the call fails for a
// value whose text cannot be formatted, which leaves the output of the caller unchanged.
HRESULT PrintValue(ICorDebugThread *pThread, ICorDebugValue *pInputValue, FormatSpecifier specifier,
                   std::string &output)
{
    ExceptionStub &stub = GetStub();
    stub.printValueCalls.push_back(ExceptionStub::PrintValueCall{pThread, pInputValue, specifier});

    if (FAILED(stub.printValueResult))
    {
        return stub.printValueResult;
    }

    const auto findIt = stub.printedValues.find(pInputValue);
    if (findIt == stub.printedValues.cend())
    {
        return E_FAIL;
    }

    output = findIt->second;
    return S_OK;
}

} // namespace DNCDbg
