// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the text with eval tests (src/debugger/evaluation/evalhelpers/textwitheval.cpp).
//
// The text with eval helpers evaluate the expression parts of the text through the stack machine and print their
// values through the value printer. The doubles below replace those layers: they record the requests of the helpers in
// TextWithEvalStub (see textwitheval_test_util.h) and return the results stored there, so a test configures the
// result of the evaluation and the text of the printed values and checks which expressions and format specifiers the
// helpers passed to the layers below and which values they printed.
//
// The stack machine and the value printer are doubled by the other test suites, so the helpers and the doubles below
// are compiled with those names renamed for the text with eval tests (see unit-tests/CMakeLists.txt), which lets the
// real helpers and the doubles below be linked into the test executable together with the doubles of the other test
// suites.

#include "debugger/evaluation/stackmachine/stackmachine.h"
#include "debugger/valueprint.h" // NOLINT(misc-include-cleaner)
#include "unit-tests/debugger/evaluation/evalhelpers/textwitheval_test_util.h"
#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>

namespace TextWithEvalTestUtil
{

TextWithEvalStub &GetStub()
{
    static TextWithEvalStub stub;
    return stub;
}

} // namespace TextWithEvalTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the expression evaluation
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalStackMachine
{

using TextWithEvalTestUtil::GetStub;
using TextWithEvalTestUtil::TextWithEvalStub;

HRESULT EvaluateExpression(ICorDebugThread *pThread, FrameLevel frameLevel, const std::string &expression,
                           FormatSpecifier specifier, ICorDebugValue *pForcedThisValue, ICorDebugValue **ppResultValue,
                           std::string *pRealDisplayTypeName, std::string &output, bool *pEditable,
                           std::unique_ptr<Walkers::SetterData> *pResultSetterData)
{
    TextWithEvalStub &stub = GetStub();
    const size_t callIndex = stub.evaluateExpressionCalls.size();
    stub.evaluateExpressionCalls.push_back(TextWithEvalStub::EvaluateExpressionCall{
        pThread, frameLevel, expression, specifier, pForcedThisValue, pRealDisplayTypeName != nullptr,
        pEditable != nullptr, pResultSetterData != nullptr});

    if (ppResultValue == nullptr)
    {
        return E_INVALIDARG;
    }

    // The result value is reset, so a failed evaluation reports no result value, the same way as the real
    // evaluation, which sets the result value only when it succeeds.
    *ppResultValue = nullptr;

    if (stub.evaluateExpressionResults.empty())
    {
        return S_OK;
    }

    // A call after the last configured result repeats the last result, so a test configures only the results that
    // differ between the calls.
    const TextWithEvalStub::EvaluateExpressionResult &callResult =
        stub.evaluateExpressionResults.at(std::min(callIndex, stub.evaluateExpressionResults.size() - 1));

    if (FAILED(callResult.result))
    {
        // Like the real evaluation, the error text of a failed evaluation is written to the output of the caller.
        output += callResult.errorText;
        return callResult.result;
    }

    if (callResult.pResultValue != nullptr)
    {
        callResult.pResultValue->AddRef();
        *ppResultValue = callResult.pResultValue;
    }

    // Like the real evaluation, a successful evaluation reports the optional outputs that the caller asks for. The
    // builder does not request them, so the double reports an empty real display type name, a result that is not
    // editable and no setter data.
    if (pRealDisplayTypeName != nullptr)
    {
        pRealDisplayTypeName->clear();
    }

    if (pEditable != nullptr)
    {
        *pEditable = false;
    }

    if (pResultSetterData != nullptr)
    {
        pResultSetterData->reset();
    }

    return S_OK;
}

} // namespace DNCDbg::EvalStackMachine

// -----------------------------------------------------------------------------
// Test doubles of the value printer
// -----------------------------------------------------------------------------

namespace DNCDbg
{

using TextWithEvalTestUtil::GetStub;
using TextWithEvalTestUtil::TextWithEvalStub;

// Reports the text of the printed value that the test configured, or fails for a value without a configured text.
HRESULT PrintValue(ICorDebugThread *pThread, ICorDebugValue *pInputValue, FormatSpecifier specifier,
                   std::string &output)
{
    TextWithEvalStub &stub = GetStub();
    stub.printValueCalls.push_back(TextWithEvalStub::PrintValueCall{pThread, pInputValue, specifier});

    if (FAILED(stub.printValueResult))
    {
        return stub.printValueResult;
    }

    const auto findIt = stub.printedValues.find(pInputValue);
    if (findIt == stub.printedValues.cend())
    {
        return E_FAIL;
    }

    // Like the real value printer, a successful print replaces the text of the caller.
    output = findIt->second;
    return S_OK;
}

} // namespace DNCDbg
