// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the value printer tests (src/debugger/valueprint.cpp).
//
// The value printer verifies and displays a value through the evaluation helpers, reads the value of an overridden
// ToString() through the expression evaluation, and builds the display text of a DebuggerDisplayAttribute through the
// display text builder. The doubles below replace those layers: they record the requests of the value printer in
// ValuePrintStub (see valueprint_test_util.h) and return the results stored there, so a test sets up the value and
// the text that the layers report and checks which layers the value printer called.
//
// The evaluation helpers are doubled by the frames tests and PrintStringValue() is doubled by the threads tests, so
// the value printer and the doubles of the layers that it calls are compiled with those names renamed (see
// unit-tests/CMakeLists.txt). The renames let the value printer under test and the doubles below be linked into the
// test executable together with the doubles of the other test suites.

#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/textwitheval.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "unit-tests/debugger/valueprint_test_util.h"
#include <string>
#include <utility>
#include <vector>

namespace ValuePrintTestUtil
{

ValuePrintStub &GetStub()
{
    static ValuePrintStub stub;
    return stub;
}

} // namespace ValuePrintTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the evaluation helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalValueHelpers
{

using ValuePrintTestUtil::GetStub;
using ValuePrintTestUtil::ValuePrintStub;

HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull)
{
    ValuePrintStub &stub = GetStub();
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

    // By default the value is reported as its own dereferenced and unboxed value. Like the real helper, a null
    // reference reports the null flag together with the reference value itself.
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

HRESULT GetNullableValue(ICorDebugValue *pValue, ICorDebugValue **ppValueValue, bool &hasValue)
{
    ValuePrintStub &stub = GetStub();
    stub.getNullableValueRequests.push_back(pValue);

    if (ppValueValue == nullptr)
    {
        return E_INVALIDARG;
    }

    // Like the real helper, the output values are reset on entry.
    *ppValueValue = nullptr;
    hasValue = false;

    if (FAILED(stub.getNullableValueResult))
    {
        return stub.getNullableValueResult;
    }

    hasValue = stub.nullableHasValue;
    if (stub.pNullableValue != nullptr)
    {
        stub.pNullableValue->AddRef();
        *ppValueValue = stub.pNullableValue;
    }

    return S_OK;
}

HRESULT GetDictionaryItemValue(ICorDebugThread *pThread, ICorDebugValue *pValue, FormatSpecifier specifier,
                               ICorDebugValue **ppItemValue)
{
    ValuePrintStub &stub = GetStub();
    stub.getDictionaryItemValueCalls.push_back(ValuePrintStub::ValueCall{pThread, pValue, specifier});

    if (ppItemValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppItemValue = nullptr;
    if (FAILED(stub.getDictionaryItemValueResult))
    {
        return stub.getDictionaryItemValueResult;
    }

    // Like the real helper, the value of the item is required: without it the value printer has nothing to display.
    if (stub.pDictionaryItemValue == nullptr)
    {
        return E_FAIL;
    }

    stub.pDictionaryItemValue->AddRef();
    *ppItemValue = stub.pDictionaryItemValue;
    return S_OK;
}

bool IsEnumeration(ICorDebugValue *pInputValue)
{
    ValuePrintStub &stub = GetStub();
    stub.isEnumerationRequests.push_back(pInputValue);
    return stub.isEnumeration;
}

} // namespace DNCDbg::EvalValueHelpers

// -----------------------------------------------------------------------------
// Test doubles of the expression evaluation
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalExec
{

using ValuePrintTestUtil::GetStub;
using ValuePrintTestUtil::ValuePrintStub;

HRESULT CallOverriddenToString(ICorDebugThread *pThread, ICorDebugValue *pInputValue, FormatSpecifier specifier,
                               std::string &output)
{
    ValuePrintStub &stub = GetStub();
    stub.callOverriddenToStringCalls.push_back(ValuePrintStub::ValueCall{pThread, pInputValue, specifier});

    if (FAILED(stub.callOverriddenToStringResult))
    {
        return stub.callOverriddenToStringResult;
    }

    output = stub.toStringValue;
    return S_OK;
}

} // namespace DNCDbg::EvalExec

// -----------------------------------------------------------------------------
// Test doubles of the display text builder
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalTextHelpers
{

using ValuePrintTestUtil::GetStub;
using ValuePrintTestUtil::ValuePrintStub;

// The double turns the whole text with `{expression}` parts into a single literal part, so a test checks that the
// value printer passed the text of the attribute to the builder without splitting it into parts.
void CreateTextWithEvalParts(const std::string &textWithEval,
                             std::vector<std::pair<std::string, bool>> &textWithEvalParts)
{
    GetStub().createTextWithEvalPartsRequests.push_back(textWithEval);
    textWithEvalParts.emplace_back(textWithEval, false);
}

// Like the real builder, the display text is appended to the existing content of the output.
void BuildTextWithEval(ICorDebugThread *pThread, ICorDebugValue *pForcedThisValue,
                       const std::vector<std::pair<std::string, bool>> &textWithEvalParts, std::string &output)
{
    ValuePrintStub &stub = GetStub();
    stub.buildTextWithEvalCalls.push_back(
        ValuePrintStub::BuildTextWithEvalCall{pThread, pForcedThisValue, textWithEvalParts});
    output += stub.debuggerDisplayText;
}

} // namespace DNCDbg::EvalTextHelpers
