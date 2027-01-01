// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the stack machine tests (src/debugger/evaluation/stackmachine/stackmachine.cpp).
//
// The stack machine evaluates an expression with the stack machine run, resolves the value of the front stack entry
// with the stack machine helper, and converts the value of an expression to the type of a destination value: it reads
// the real value and the element type of both values, compares the metadata names of two values of a class or of a
// value type, calls the conversion operator of the source type or of the destination type, copies the value through
// the generic value interface or the reference through the reference value interface, and lets the primitive types
// layer convert two primitive values of different types. The doubles below replace the layers that the stack machine
// calls: they record the calls of the stack machine in StackMachineStub (see stackmachine_test_util.h) and return the
// results stored there, so a test configures the stack entries that the run leaves on the evaluation stack, the value
// that the helper reports, the real values of the cast, the results of the conversion operator call and the results of
// the primitive types conversions, and checks which layers the stack machine called, with which arguments and in which
// order.
//
// The stack machine is linked into the test executable together with the real layers of the other test suites, so the
// stack machine and the doubles below are compiled with the stack machine and the primitive types layer names renamed
// for the stack machine tests (see unit-tests/CMakeLists.txt), which lets the real stack machine and these doubles be
// linked into the test executable together with the doubles of the other test suites. The metadata helpers
// (MetadataHelpers) are not renamed: the metadata names that the stack machine compares are the real ones, and the
// tests wire the exact types of the values to the metadata of a fake module.

#include "debugger/evaluation/primitivetypes/types.h"
#include "debugger/evaluation/stackmachine/internal_helpers.h"
#include "debugger/evaluation/stackmachine/run.h"
#include "unit-tests/debugger/evaluation/stackmachine/stackmachine_test_util.h"
#include <list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace StackMachineTestUtil
{

StackMachineStub &GetStub()
{
    static StackMachineStub stub;
    return stub;
}

} // namespace StackMachineTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the stack machine run and helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalStackMachine
{

using StackMachineTestUtil::GetStub;
using StackMachineTestUtil::StackMachineStub;

// Records the request, writes the configured message into the output and reports the configured result. A successful
// run pushes the configured stack entries onto the evaluation stack, the same way as the handlers of the run push the
// operands and the results of an expression, and a failed run writes the message of the failure into the output, the
// same way as the run reports the reason why it cannot evaluate an expression.
HRESULT Run(const EvalData &ed, const std::string &expression, std::list<EvalStackEntry> &evalStack,
            std::string &output)
{
    StackMachineStub &stub = GetStub();

    StackMachineStub::RunRequest request;
    request.ed = ed;
    request.expression = expression;
    request.stackSize = evalStack.size();
    request.outputBefore = output;
    stub.runRequests.push_back(std::move(request));

    if (FAILED(stub.runResult))
    {
        output = stub.runMessage;
        return stub.runResult;
    }

    for (const StackMachineStub::StackEntry &entry : stub.runEntries)
    {
        EvalStackEntry &stackEntry = evalStack.emplace_front();
        stackEntry.realDisplayTypeName = entry.realDisplayTypeName;
        stackEntry.literal = entry.literal;
        stackEntry.editable = entry.editable;

        if (entry.pValue != nullptr)
        {
            entry.pValue->AddRef();
            stackEntry.trValue = entry.pValue;
        }
    }

    return S_OK;
}

// Records the request, reports the configured value of the front stack entry and, when the caller asks for it, the
// configured setter data of an editable entry. The helper reports no setter data for an entry that is not editable,
// the same way as the helper reports no setter data for a value that is not a property. A failed request writes the
// configured message into the output, the same way as the helper reports the reason why it cannot resolve the
// identifiers of the entry.
HRESULT GetFrontStackEntryValue(std::list<EvalStackEntry> &evalStack, const EvalData &ed,
                                ICorDebugValue **ppResultValue, std::unique_ptr<Walkers::SetterData> *pResultSetterData,
                                std::string &output)
{
    StackMachineStub &stub = GetStub();

    StackMachineStub::FrontValueRequest request;
    request.ed = ed;
    request.stackSize = evalStack.size();
    request.receivesSetterData = (pResultSetterData != nullptr);
    request.outputBefore = output;
    stub.frontValueRequests.push_back(std::move(request));

    if (ppResultValue != nullptr)
    {
        *ppResultValue = nullptr;
    }

    if (FAILED(stub.frontValueResult))
    {
        output = stub.frontValueMessage;
        return stub.frontValueResult;
    }

    if (pResultSetterData != nullptr && stub.frontSetterData.create && evalStack.front().editable)
    {
        *pResultSetterData = std::make_unique<Walkers::SetterData>(
            stub.frontSetterData.pThisValue, stub.frontSetterData.pPropertyType, stub.frontSetterData.pSetterFunction);
    }

    if (ppResultValue != nullptr && stub.pFrontValue != nullptr)
    {
        stub.pFrontValue->AddRef();
        *ppResultValue = stub.pFrontValue;
    }

    return S_OK;
}

// Records the request and reports the configured real value and element type of the requested value. A request for a
// value without a configured real value fails, the same way as the read of a value that the debuggee cannot read
// fails.
HRESULT GetRealValueWithType(ICorDebugValue *pValue, ICorDebugValue **ppResultValue, CorElementType *pElemType)
{
    StackMachineStub &stub = GetStub();

    StackMachineStub::RealValueRequest request;
    request.pValue = pValue;
    request.receivesElemType = (pElemType != nullptr);
    stub.realValueRequests.push_back(request);

    if (ppResultValue != nullptr)
    {
        *ppResultValue = nullptr;
    }

    const auto findIt = stub.realValues.find(pValue);
    if (findIt == stub.realValues.cend())
    {
        return E_FAIL;
    }

    const StackMachineStub::RealValue &realValue = findIt->second;
    if (FAILED(realValue.hr))
    {
        return realValue.hr;
    }

    if (ppResultValue != nullptr && realValue.pValue != nullptr)
    {
        realValue.pValue->AddRef();
        *ppResultValue = realValue.pValue;
    }

    if (pElemType != nullptr)
    {
        *pElemType = realValue.elemType;
    }

    return S_OK;
}

// Records the request, reports the configured result of the call and, unless the call fails, the configured result
// value of the conversion operator. A call without a configured result fails, the same way as the search of a
// conversion operator that the type does not declare fails.
HRESULT CallCastOperator(std::string_view opName, ICorDebugValue *pValue, ICorDebugValue *pTypeRetValue,
                         ICorDebugValue *pTypeValue, ICorDebugValue **ppResultValue, const EvalData &ed)
{
    StackMachineStub &stub = GetStub();

    StackMachineStub::CastOperatorRequest request;
    request.opName = std::string(opName);
    request.pValue = pValue;
    request.pTypeRetValue = pTypeRetValue;
    request.pTypeValue = pTypeValue;
    request.ed = ed;

    const size_t requestIndex = stub.castOperatorRequests.size();
    stub.castOperatorRequests.push_back(std::move(request));

    if (ppResultValue != nullptr)
    {
        *ppResultValue = nullptr;
    }

    if (requestIndex >= stub.castOperatorResults.size())
    {
        return E_FAIL;
    }

    const StackMachineStub::CastOperatorResult &result = stub.castOperatorResults.at(requestIndex);
    if (FAILED(result.hr))
    {
        return result.hr;
    }

    if (ppResultValue != nullptr && result.pValue != nullptr)
    {
        result.pValue->AddRef();
        *ppResultValue = result.pValue;
    }

    return S_OK;
}

} // namespace DNCDbg::EvalStackMachine

// -----------------------------------------------------------------------------
// Test doubles of the primitive types layer
// -----------------------------------------------------------------------------

namespace DNCDbg::PrimitiveTypes
{

using StackMachineTestUtil::GetStub;
using StackMachineTestUtil::StackMachineStub;

// Reports whether the element type is one of the built-in C# primitive types. The predicate is a pure function of
// the element type, so the double mirrors the table of the real layer instead of returning a configured result.
bool IsPrimitiveType(CorElementType elemType) noexcept
{
    switch (elemType)
    {
        case ELEMENT_TYPE_BOOLEAN:
        case ELEMENT_TYPE_CHAR:
        case ELEMENT_TYPE_I1:
        case ELEMENT_TYPE_U1:
        case ELEMENT_TYPE_I2:
        case ELEMENT_TYPE_U2:
        case ELEMENT_TYPE_I4:
        case ELEMENT_TYPE_U4:
        case ELEMENT_TYPE_I8:
        case ELEMENT_TYPE_U8:
        case ELEMENT_TYPE_R4:
        case ELEMENT_TYPE_R8:
            return true;
        default:
            return false;
    }
}

// Records the request and reports the configured result of the conversion. A call without a configured result
// succeeds, since the double does not convert the value.
HRESULT ImplicitCast(ICorDebugValue *pSrcValue, ICorDebugValue *pDstValue)
{
    StackMachineStub &stub = GetStub();

    StackMachineStub::PrimitiveConversionRequest request;
    request.pSrcValue = pSrcValue;
    request.pDstValue = pDstValue;

    const size_t requestIndex = stub.implicitCastRequests.size();
    stub.implicitCastRequests.push_back(request);

    return requestIndex < stub.implicitCastResults.size() ? stub.implicitCastResults.at(requestIndex) : S_OK;
}

// Records the request and reports the configured result of the constant expression conversion. A call without a
// configured result succeeds, since the double does not convert the value.
HRESULT ImplicitCastLiteral(ICorDebugValue *pSrcValue, ICorDebugValue *pDstValue)
{
    StackMachineStub &stub = GetStub();

    StackMachineStub::PrimitiveConversionRequest request;
    request.pSrcValue = pSrcValue;
    request.pDstValue = pDstValue;

    const size_t requestIndex = stub.implicitCastLiteralRequests.size();
    stub.implicitCastLiteralRequests.push_back(request);

    return requestIndex < stub.implicitCastLiteralResults.size() ? stub.implicitCastLiteralResults.at(requestIndex)
                                                                 : S_OK;
}

} // namespace DNCDbg::PrimitiveTypes
