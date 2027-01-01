// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the variables tests (src/debugger/variables.cpp).
//
// The variables layer walks the stack variables and the members of a value, parses the format specifiers of an
// expression, evaluates and assigns the values of the debuggee, builds the display text of a DebuggerDisplayAttribute
// and prints the values. The doubles below replace those layers: they record the requests of the variables layer in
// VariablesStub (see variables_test_util.h) and return the results stored there, so a test sets up the debuggee and
// checks which layers the variables layer called.
//
// The walkers, the evaluation helpers, the expression evaluation and the display text builder are doubled by the
// frames, threads and value printer tests, so the variables layer and the doubles below are compiled under the names
// renamed for the variables tests (see unit-tests/CMakeLists.txt), which lets the real variables layer and the doubles
// below be linked into the test executable together with the doubles of the other test suites. The value printer is
// real in the other test suites, so those suites compile the real value printer with PrintValue() renamed, and the
// value printer double below provides PrintValue() for the variables layer.

#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/formatspecifier.h"
#include "debugger/evaluation/evalhelpers/textwitheval.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/stackmachine/stackmachine.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/valueprint.h"
#include "unit-tests/debugger/variables_test_util.h"
#include "utils/hresult.h"
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace VariablesTestUtil
{

VariablesStub &GetStub()
{
    static VariablesStub stub;
    return stub;
}

} // namespace VariablesTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the walkers
// -----------------------------------------------------------------------------

namespace DNCDbg::Walkers
{

using VariablesTestUtil::GetStub;
using VariablesTestUtil::VariablesStub;

// Like the real walker, the double offers the members of the value that the walk visits one by one and stops the walk
// when the callback reports S_CAN_EXIT, so the recorded names are the members that the walk visited. A value without a
// member list has no members.
HRESULT WalkMembers(ICorDebugValue *pInputValue, ICorDebugThread *pThread, FrameLevel frameLevel,
                    bool provideSetterData, FormatSpecifier specifier, const WalkMembersCallback &cb)
{
    VariablesStub &stub = GetStub();
    stub.walkMembersCalls.push_back(
        VariablesStub::WalkMembersCall{pInputValue, pThread, frameLevel, provideSetterData, specifier});
    const size_t callIndex = stub.walkMembersCalls.size() - 1;

    if (FAILED(stub.walkMembersResult))
    {
        return stub.walkMembersResult;
    }

    for (VariablesStub::MemberList &list : stub.memberLists)
    {
        if (list.pValue != pInputValue)
        {
            continue;
        }

        for (VariablesStub::Member &member : list.members)
        {
            stub.walkMembersCalls.at(callIndex).offeredNames.push_back(member.name);

            const auto getValue = [&stub, &member](ICorDebugValue **ppResultValue,
                                                   std::string *pFallbackTypeName) -> HRESULT
            {
                ++stub.getMemberValueCalls;

                if (ppResultValue != nullptr)
                {
                    *ppResultValue = nullptr;
                }

                // Like the real walker, the fallback display type name is reported to the callers that ask for it,
                // even when the value itself cannot be obtained.
                if (pFallbackTypeName != nullptr)
                {
                    *pFallbackTypeName = member.realDisplayTypeName;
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

            // Note, the setter data is reported only for the properties and only when the caller asks for it. A
            // property without a setter has setter data without a setter function.
            std::unique_ptr<SetterData> setterData;
            SetterData *pSetterData = nullptr;
            if (provideSetterData && member.isProperty)
            {
                setterData =
                    std::make_unique<SetterData>(member.pThisValue, member.pPropertyType, member.pSetterFunction);
                pSetterData = setterData.get();
            }

            const HRESULT hr = cb(member.pOwnerType, member.isStatic, member.name, getValue, pSetterData,
                                  &member.customDisplayTextWithEval);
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

    return S_OK;
}

// Like the real walker, the double offers the variables of the frame one by one and stops the walk when the callback
// reports S_CAN_EXIT, so the recorded names are the variables that the walk visited.
HRESULT WalkStackVars(ICorDebugThread *pThread, FrameLevel frameLevel, const WalkStackVarsCallback &cb)
{
    VariablesStub &stub = GetStub();
    stub.walkStackVarsCalls.push_back(VariablesStub::WalkStackVarsCall{pThread, frameLevel});
    const size_t callIndex = stub.walkStackVarsCalls.size() - 1;

    if (FAILED(stub.walkStackVarsResult))
    {
        return stub.walkStackVarsResult;
    }

    for (VariablesStub::StackVariable &variable : stub.stackVariables)
    {
        stub.walkStackVarsCalls.at(callIndex).offeredNames.push_back(variable.name);

        const auto getValue = [&stub, &variable](ICorDebugValue **ppResultValue,
                                                 std::string *pFallbackTypeName) -> HRESULT
        {
            ++stub.getStackValueCalls;

            if (ppResultValue != nullptr)
            {
                *ppResultValue = nullptr;
            }

            // Like the real walker, the fallback display type name is reported to the callers that ask for it, even
            // when the value itself cannot be obtained (for example, an argument that the compiler optimized away).
            if (pFallbackTypeName != nullptr)
            {
                *pFallbackTypeName = variable.fallbackTypeName;
            }

            if (FAILED(variable.getValueResult))
            {
                return variable.getValueResult;
            }

            if (ppResultValue != nullptr && variable.pValue != nullptr)
            {
                variable.pValue->AddRef();
                *ppResultValue = variable.pValue;
            }

            return S_OK;
        };

        const HRESULT hr = cb(variable.name, getValue);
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
// Test doubles of the format specifier parser
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalFormatSpecifiers
{

using VariablesTestUtil::GetStub;
using VariablesTestUtil::VariablesStub;

void ParseFormatSpecifier(std::string_view expressionWithFormat, std::string &expression, FormatSpecifier &specifier)
{
    VariablesStub &stub = GetStub();
    stub.parseFormatSpecifierRequests.emplace_back(expressionWithFormat);

    // By default the whole text is the expression and the expression has no format specifier.
    expression.assign(expressionWithFormat);
    specifier = stub.parsedSpecifier;
    if (!stub.parsedExpression.empty())
    {
        expression = stub.parsedExpression;
    }
}

} // namespace DNCDbg::EvalFormatSpecifiers

// -----------------------------------------------------------------------------
// Test doubles of the expression evaluation
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalStackMachine
{

using VariablesTestUtil::GetStub;
using VariablesTestUtil::VariablesStub;

HRESULT EvaluateExpression(ICorDebugThread *pThread, FrameLevel frameLevel, const std::string &expression,
                           FormatSpecifier specifier, ICorDebugValue * /*pForcedThisValue*/,
                           ICorDebugValue **ppResultValue, std::string *pRealDisplayTypeName, std::string &output,
                           bool *pEditable, std::unique_ptr<Walkers::SetterData> *pResultSetterData)
{
    VariablesStub &stub = GetStub();
    stub.evaluateExpressionCalls.push_back(VariablesStub::EvaluateExpressionCall{
        pThread, frameLevel, expression, specifier, pRealDisplayTypeName != nullptr, pEditable != nullptr,
        pResultSetterData != nullptr});

    if (ppResultValue == nullptr)
    {
        return E_INVALIDARG;
    }

    // Like the real evaluation, the outputs are reset on entry.
    *ppResultValue = nullptr;
    if (pResultSetterData != nullptr)
    {
        pResultSetterData->reset();
    }

    if (FAILED(stub.evaluateExpressionResult))
    {
        return stub.evaluateExpressionResult;
    }

    // Like the real evaluation, the text of the evaluation is appended to the output of the caller.
    output += stub.evaluateOutput;

    if (stub.pEvaluateResultValue != nullptr)
    {
        stub.pEvaluateResultValue->AddRef();
        *ppResultValue = stub.pEvaluateResultValue;
    }

    if (pRealDisplayTypeName != nullptr)
    {
        *pRealDisplayTypeName = stub.evaluateRealDisplayTypeName;
    }

    if (pEditable != nullptr)
    {
        *pEditable = stub.evaluateResultEditable;
    }

    if (pResultSetterData != nullptr && stub.evaluateResultIsProperty)
    {
        *pResultSetterData = std::make_unique<Walkers::SetterData>(
            stub.pEvaluateSetterValue, stub.pEvaluateSetterPropertyType, stub.pEvaluateSetterFunction);
    }

    return S_OK;
}

HRESULT SetValueByExpression(ICorDebugThread *pThread, FrameLevel frameLevel, ICorDebugValue *pValue,
                             const std::string &expression, std::string & /*output*/)
{
    VariablesStub &stub = GetStub();
    stub.setValueByExpressionCalls.push_back(
        VariablesStub::SetValueByExpressionCall{pThread, frameLevel, pValue, expression});
    return stub.setValueByExpressionResult;
}

} // namespace DNCDbg::EvalStackMachine

// -----------------------------------------------------------------------------
// Test doubles of the function calls
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalExec
{

using VariablesTestUtil::GetStub;
using VariablesTestUtil::VariablesStub;

// Records the called function and the arguments that the variables layer passes to it. The double reports no
// evaluation result, since the variables layer calls a setter for its side effect only.
HRESULT CallFunction(ICorDebugThread *pThread, ICorDebugFunction *pFunc, ICorDebugType *pArgType,
                     // NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
                     std::vector<ToRelease<ICorDebugType>> * /*pTrMethodGenericTypes*/, ICorDebugValue **ppArgsValue,
                     uint32_t argsValueCount, FormatSpecifier specifier, ICorDebugValue ** /*ppEvalResult*/)
{
    VariablesStub::CallFunctionCall call;
    call.pThread = pThread;
    call.pFunction = pFunc;
    call.pArgType = pArgType;
    call.specifier = specifier;
    for (uint32_t i = 0; ppArgsValue != nullptr && i < argsValueCount; ++i)
    {
        call.args.emplace_back(ppArgsValue[i]);
    }

    VariablesStub &stub = GetStub();
    stub.callFunctionCalls.push_back(std::move(call));
    return stub.callFunctionResult;
}

} // namespace DNCDbg::EvalExec

// -----------------------------------------------------------------------------
// Test doubles of the evaluation helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalValueHelpers
{

using VariablesTestUtil::GetStub;
using VariablesTestUtil::VariablesStub;

HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull)
{
    VariablesStub &stub = GetStub();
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

HRESULT GetNullableValue(ICorDebugValue *pValue, ICorDebugValue **ppValueValue, ICorDebugValue **ppHasValueValue)
{
    VariablesStub &stub = GetStub();
    stub.getNullableHasValueFieldRequests.push_back(pValue);

    if (ppValueValue == nullptr || ppHasValueValue == nullptr)
    {
        return E_INVALIDARG;
    }

    // Like the real helper, the output values are reset on entry.
    *ppValueValue = nullptr;
    *ppHasValueValue = nullptr;
    if (FAILED(stub.getNullableValueResult))
    {
        return stub.getNullableValueResult;
    }

    if (stub.pNullableValue != nullptr)
    {
        stub.pNullableValue->AddRef();
        *ppValueValue = stub.pNullableValue;
    }

    if (stub.pNullableHasValue != nullptr)
    {
        stub.pNullableHasValue->AddRef();
        *ppHasValueValue = stub.pNullableHasValue;
    }

    return S_OK;
}

HRESULT GetNullableValue(ICorDebugValue *pValue, ICorDebugValue **ppValueValue, bool &hasValue)
{
    VariablesStub &stub = GetStub();
    stub.getNullableValueRequests.push_back(pValue);

    if (ppValueValue == nullptr)
    {
        return E_INVALIDARG;
    }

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

} // namespace DNCDbg::EvalValueHelpers

// -----------------------------------------------------------------------------
// Test doubles of the display text builder
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalTextHelpers
{

using VariablesTestUtil::GetStub;
using VariablesTestUtil::VariablesStub;

// The double turns the whole text with `{expression}` parts into a single literal part, so a test checks that the
// variables layer passed the text of the attribute to the builder without splitting it into parts.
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
    VariablesStub &stub = GetStub();
    stub.buildTextWithEvalCalls.push_back(
        VariablesStub::BuildTextWithEvalCall{pThread, pForcedThisValue, textWithEvalParts});
    output += stub.debuggerDisplayText;
}

} // namespace DNCDbg::EvalTextHelpers

// -----------------------------------------------------------------------------
// Test doubles of the value printer
// -----------------------------------------------------------------------------

namespace DNCDbg
{

using VariablesTestUtil::GetStub;
using VariablesTestUtil::VariablesStub;

// Replaces the value printer for the variables layer, since the other test suites link the real value printer, whose
// PrintValue() is renamed for them (see unit-tests/CMakeLists.txt).
HRESULT PrintValue(ICorDebugThread *pThread, ICorDebugValue *pInputValue, FormatSpecifier specifier,
                   std::string &output)
{
    VariablesStub &stub = GetStub();
    stub.printValueCalls.push_back(VariablesStub::PrintValueCall{pThread, pInputValue, specifier});

    if (FAILED(stub.printValueResult))
    {
        return stub.printValueResult;
    }

    // Like the real value printer, a successful print replaces the text of the caller.
    output = stub.valueText;
    return S_OK;
}

} // namespace DNCDbg
