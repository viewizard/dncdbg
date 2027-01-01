// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the breakpoint helpers tests
// (src/debugger/breakpoints/internal_helpers.cpp).
//
// The breakpoint helpers evaluate the condition of a breakpoint through the expression evaluation, read the
// display type name of the result and print the result through the metadata helpers and the value printer, and
// resolve the native address of a code point through the metadata helpers. The doubles below replace those layers:
// they record the requests of the breakpoint helpers in InternalHelpersStub (see internal_helpers_test_util.h) and
// return the results stored there, so a test describes the condition evaluation and checks which requests the
// breakpoint helpers made.
//
// The layers that are doubled below are doubled by the other test suites as well, so the breakpoint helpers layer
// and the doubles below are compiled with the names renamed for the breakpoint helpers tests (see
// unit-tests/CMakeLists.txt), which lets the real breakpoint helpers layer and the doubles below be linked into the
// test executable together with the doubles of the other test suites.

#include "debugger/evaluation/stackmachine/stackmachine.h"
#include "debugger/valueprint.h" // NOLINT(misc-include-cleaner)
#include "metadata/helpers.h"
#include "unit-tests/debugger/breakpoints/internal_helpers_test_util.h"
#include <memory>
#include <string>

namespace InternalHelpersTestUtil
{

InternalHelpersStub &GetStub()
{
    static InternalHelpersStub internalHelpersStub;
    return internalHelpersStub;
}

} // namespace InternalHelpersTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the expression evaluation
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalStackMachine
{

using InternalHelpersTestUtil::GetStub;
using InternalHelpersTestUtil::InternalHelpersStub;

// Reports the result value that the test configured, the way the real evaluation reports the value of the
// expression. Like the real evaluation, the result of the caller is reset on entry, a failed evaluation reports its
// error text in the output of the caller, and the caller owns a reference of the reported value.
HRESULT EvaluateExpression(ICorDebugThread *pThread, FrameLevel frameLevel, const std::string &expression,
                           FormatSpecifier specifier, ICorDebugValue *pForcedThisValue, ICorDebugValue **ppResultValue,
                           std::string * /*pRealDisplayTypeName*/, std::string &output, bool * /*pEditable*/,
                           std::unique_ptr<Walkers::SetterData> * /*pResultSetterData*/)
{
    InternalHelpersStub &stub = GetStub();
    stub.evaluateRequests.push_back(
        InternalHelpersStub::EvaluateRequest{pThread, frameLevel, expression, specifier, pForcedThisValue});

    if (ppResultValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppResultValue = nullptr;

    if (FAILED(stub.evaluateResult))
    {
        output += stub.evaluateError;
        return stub.evaluateResult;
    }

    if (stub.pEvaluateResultValue != nullptr)
    {
        stub.pEvaluateResultValue->AddRef();
        *ppResultValue = stub.pEvaluateResultValue;
    }

    return S_OK;
}

} // namespace DNCDbg::EvalStackMachine

// -----------------------------------------------------------------------------
// Test doubles of the metadata helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::MetadataHelpers
{

using InternalHelpersTestUtil::GetStub;
using InternalHelpersTestUtil::InternalHelpersStub;

// Reports the display type name that the test configured. Like the real helper, the call fails for a value whose
// type has no metadata, which leaves the output of the caller unchanged.
HRESULT GetFQDisplayTypeName(ICorDebugValue *pValue, std::string &displayTypeName)
{
    InternalHelpersStub &stub = GetStub();
    stub.displayTypeNameRequests.push_back(pValue);

    if (FAILED(stub.getFQDisplayTypeNameResult))
    {
        return stub.getFQDisplayTypeNameResult;
    }

    displayTypeName = stub.displayTypeName;
    return S_OK;
}

// Reports the native address that the test configured for the code point. Like the real helper, the call fails for
// a code point without a native address, which leaves the address of the caller unchanged.
HRESULT GetNativeAddress(ICorDebugFunction *pFunction, uint32_t ilOffset, CORDB_ADDRESS &nativeAddress)
{
    InternalHelpersStub &stub = GetStub();
    stub.nativeAddressRequests.push_back(InternalHelpersStub::NativeAddressRequest{pFunction, ilOffset});

    if (FAILED(stub.getNativeAddressResult))
    {
        return stub.getNativeAddressResult;
    }

    nativeAddress = stub.nativeAddress;
    return S_OK;
}

} // namespace DNCDbg::MetadataHelpers

// -----------------------------------------------------------------------------
// Test doubles of the value printer
// -----------------------------------------------------------------------------

namespace DNCDbg
{

using InternalHelpersTestUtil::GetStub;
using InternalHelpersTestUtil::InternalHelpersStub;

// Reports the text that the test configured. Like the real value printer, a successful print replaces the text of
// the caller.
HRESULT PrintValue(ICorDebugThread *pThread, ICorDebugValue *pInputValue, FormatSpecifier specifier,
                   std::string &output)
{
    InternalHelpersStub &stub = GetStub();
    stub.printValueRequests.push_back(InternalHelpersStub::PrintValueRequest{pThread, pInputValue, specifier});

    if (FAILED(stub.printValueResult))
    {
        return stub.printValueResult;
    }

    output = stub.printedValue;
    return S_OK;
}

} // namespace DNCDbg
