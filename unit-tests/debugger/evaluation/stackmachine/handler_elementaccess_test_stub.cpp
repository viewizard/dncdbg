// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the element access handler tests
// (src/debugger/evaluation/stackmachine/handler_elementaccess.cpp).
//
// The element access handler takes the index values and the object value from the evaluation stack through the stack
// machine helpers, dereferences and unboxes the object value through the evaluation value helpers, converts the
// index values to the array indexes through the primitive types layer, or walks the indexers of the exact type of
// the object through the walkers and calls the getter of the matching indexer through the evaluation exec helpers.
// The doubles below replace those layers: they record the calls of the handler in ElementAccessStub (see
// handler_elementaccess_test_util.h) and return the results stored there, so a test configures the value of the
// stack entries, the array element, the indexers and the result of the indexer call, and checks which layers the
// handler called, with which arguments and in which order. The values and the exact types of the debuggee are served
// by the doubles of handler_elementaccess_test_util.h and unit-tests/metadata/helpers_test_util.h.
//
// The evaluation value helpers, the primitive types layer and the evaluation exec helpers are doubled by the other
// test suites as well, so the element access handler and the doubles below are compiled with the names of those
// layers renamed for the element access handler tests (see unit-tests/CMakeLists.txt), which lets the real handler and
// these doubles be linked into the test executable together with the doubles of the other test suites.

#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/primitivetypes/types.h"
#include "debugger/evaluation/stackmachine/internal_helpers.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "unit-tests/debugger/evaluation/stackmachine/handler_elementaccess_test_util.h"
#include "utils/hresult.h"
#include <list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace ElementAccessTestUtil
{

ElementAccessStub &GetStub()
{
    static ElementAccessStub stub;
    return stub;
}

} // namespace ElementAccessTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the stack machine helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalStackMachine
{

using ElementAccessTestUtil::ElementAccessStub;
using ElementAccessTestUtil::GetStub;

// Records the request and reports the value of the front stack entry. The value is looked up by the identifier of
// the entry, and a stack entry that holds no identifier (a literal or the result of an expression) reports the value
// of the entry itself. A request that has neither a configured value nor a value of its own fails, the same way as
// the resolver fails a name that the debuggee does not declare, and a failed request writes the configured message
// into the output.
HRESULT GetFrontStackEntryValue(std::list<EvalStackEntry> &evalStack, const EvalData & /*ed*/,
                                ICorDebugValue **ppResultValue, std::unique_ptr<Walkers::SetterData> *pResultSetterData,
                                std::string &output)
{
    ElementAccessStub &stub = GetStub();
    const EvalStackEntry &entry = evalStack.front();
    const std::string identifier = entry.identifiers.empty() ? std::string() : entry.identifiers.front();

    ElementAccessStub::FrontValueRequest request;
    request.identifier = identifier;
    request.stackSize = evalStack.size();
    request.receivesSetterData = pResultSetterData != nullptr;
    stub.frontValueRequests.push_back(std::move(request));

    if (ppResultValue != nullptr)
    {
        *ppResultValue = nullptr;
    }

    const auto findIt = stub.frontValues.find(identifier);
    if (findIt == stub.frontValues.cend())
    {
        // The entry of a literal or of the result of an expression holds its value, so the value is reported without
        // any identifier lookup.
        if (entry.trValue != nullptr)
        {
            if (ppResultValue != nullptr)
            {
                entry.trValue->AddRef();
                *ppResultValue = entry.trValue.GetPtr();
            }

            return S_OK;
        }

        if (!stub.frontValueMessage.empty())
        {
            output = stub.frontValueMessage;
        }

        return E_FAIL;
    }

    const ElementAccessStub::FrontValue &frontValue = findIt->second;
    if (FAILED(frontValue.hr))
    {
        if (!stub.frontValueMessage.empty())
        {
            output = stub.frontValueMessage;
        }

        return frontValue.hr;
    }

    if (pResultSetterData != nullptr && frontValue.pSetterFunction != nullptr)
    {
        *pResultSetterData =
            std::make_unique<Walkers::SetterData>(frontValue.pValue, nullptr, frontValue.pSetterFunction);
    }

    if (ppResultValue != nullptr && frontValue.pValue != nullptr)
    {
        frontValue.pValue->AddRef();
        *ppResultValue = frontValue.pValue;
    }

    return S_OK;
}

// Records the request and reports the configured argument data of the value. A call for a value without configured
// argument data fails, the same way as the metadata lookup of a type without a name fails.
HRESULT GetArgData(ICorDebugValue *pTypeValue, std::string &metadataTypeName, CorElementType &elemType)
{
    ElementAccessStub &stub = GetStub();
    stub.argDataRequests.push_back(pTypeValue);

    const auto findIt = stub.argData.find(pTypeValue);
    if (findIt == stub.argData.cend())
    {
        return E_FAIL;
    }

    const ElementAccessStub::ArgData &argData = findIt->second;
    if (FAILED(argData.hr))
    {
        return argData.hr;
    }

    metadataTypeName = argData.metadataTypeName;
    elemType = argData.elemType;
    return S_OK;
}

} // namespace DNCDbg::EvalStackMachine

// -----------------------------------------------------------------------------
// Test doubles of the evaluation value helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalValueHelpers
{

using ElementAccessTestUtil::ElementAccessStub;
using ElementAccessTestUtil::GetStub;

// Records the request, resets the outputs and reports the configured value and the configured null reference flag of
// the value. A call for a value without a configured dereference fails, the same way as the walk of a value that the
// debuggee cannot read fails.
HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull)
{
    ElementAccessStub &stub = GetStub();

    ElementAccessStub::DereferenceRequest request;
    request.pValue = pValue;
    request.receivesIsNull = pIsNull != nullptr;
    stub.dereferenceRequests.push_back(request);

    if (ppOutputValue != nullptr)
    {
        *ppOutputValue = nullptr;
    }

    if (pIsNull != nullptr)
    {
        *pIsNull = FALSE;
    }

    const auto findIt = stub.dereferences.find(pValue);
    if (findIt == stub.dereferences.cend())
    {
        return E_FAIL;
    }

    const ElementAccessStub::Dereference &dereference = findIt->second;
    if (FAILED(dereference.hr))
    {
        return dereference.hr;
    }

    if (pIsNull != nullptr)
    {
        *pIsNull = dereference.isNull;
    }

    if (ppOutputValue != nullptr && dereference.pValue != nullptr)
    {
        dereference.pValue->AddRef();
        *ppOutputValue = dereference.pValue;
    }

    return S_OK;
}

// Records the request, resets the output and reports the configured element of the array. An array without a
// configured element fails the request, the same way as the real helper fails a read of an element that the debuggee
// cannot provide.
// NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
HRESULT GetArrayElement(ICorDebugValue *pInputValue, std::vector<uint32_t> &indexes, ICorDebugValue **ppResultValue)
{
    ElementAccessStub &stub = GetStub();

    ElementAccessStub::ArrayElementRequest request;
    request.pArrayValue = pInputValue;
    request.indexes = indexes;
    stub.arrayElementRequests.push_back(std::move(request));

    if (ppResultValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppResultValue = nullptr;
    if (FAILED(stub.getArrayElementResult))
    {
        return stub.getArrayElementResult;
    }

    if (stub.pArrayElement == nullptr)
    {
        return E_FAIL;
    }

    stub.pArrayElement->AddRef();
    *ppResultValue = stub.pArrayElement;
    return S_OK;
}

} // namespace DNCDbg::EvalValueHelpers

// -----------------------------------------------------------------------------
// Test doubles of the primitive types layer
// -----------------------------------------------------------------------------

namespace DNCDbg::PrimitiveTypes
{

using ElementAccessTestUtil::ElementAccessStub;
using ElementAccessTestUtil::GetStub;

// Records the request and reports the configured array index of the index value. An index value without a configured
// number fails the conversion, the same way as a value that is not an array index fails the conversion.
HRESULT ForceCastToUint(ICorDebugValue *pInputValue, uint32_t &number)
{
    ElementAccessStub &stub = GetStub();
    stub.forceCastRequests.push_back(pInputValue);

    const auto findIt = stub.forceCasts.find(pInputValue);
    if (findIt == stub.forceCasts.cend())
    {
        return E_FAIL;
    }

    const ElementAccessStub::ForceCast &forceCast = findIt->second;
    if (FAILED(forceCast.hr))
    {
        return forceCast.hr;
    }

    number = forceCast.number;
    return S_OK;
}

} // namespace DNCDbg::PrimitiveTypes

// -----------------------------------------------------------------------------
// Test doubles of the walkers
// -----------------------------------------------------------------------------

namespace DNCDbg::Walkers
{

using ElementAccessTestUtil::ElementAccessStub;
using ElementAccessTestUtil::GetStub;

// Records the walk and offers the configured indexers to the callback one by one. The double stops the walk when the
// callback returns S_CAN_EXIT and reports S_CAN_EXIT in that case, the same way as the real walker reports the fast
// exit of its loop. Only a failed callback fails the walk, and a failed result of the stub fails the walk before the
// first indexer is offered.
HRESULT WalkIndexers(ICorDebugType *pInputType, const WalkIndexersCallback &cb)
{
    ElementAccessStub &stub = GetStub();

    ElementAccessStub::WalkIndexersRequest request;
    request.pInputType = pInputType;

    if (FAILED(stub.walkIndexersResult))
    {
        stub.walkIndexersRequests.push_back(request);
        return stub.walkIndexersResult;
    }

    for (const ElementAccessStub::Indexer &indexer : stub.indexers)
    {
        ++request.callbackCalls;

        const auto getFunction = [&indexer, &request](ICorDebugFunction **ppResultFunction) -> HRESULT
        {
            ++request.getFunctionCalls;

            if (ppResultFunction == nullptr)
            {
                return E_INVALIDARG;
            }

            *ppResultFunction = nullptr;
            if (FAILED(indexer.getFunctionResult))
            {
                return indexer.getFunctionResult;
            }

            if (indexer.pFunction != nullptr)
            {
                indexer.pFunction->AddRef();
                *ppResultFunction = indexer.pFunction;
            }

            return S_OK;
        };

        // The callback takes the arguments of the getter by non-const reference, so the double passes a copy of the
        // configured arguments, which keeps the configured indexers intact for the later calls.
        std::vector<SigElementType> methodArgs = indexer.methodArgs;
        const HRESULT hrCallback = cb(methodArgs, getFunction);
        if (FAILED(hrCallback))
        {
            stub.walkIndexersRequests.push_back(request);
            return hrCallback;
        }

        if (hrCallback == S_CAN_EXIT)
        {
            stub.walkIndexersRequests.push_back(request);
            return S_CAN_EXIT; // Fast exit from the loop.
        }
    }

    stub.walkIndexersRequests.push_back(request);
    return S_OK;
}

} // namespace DNCDbg::Walkers

// -----------------------------------------------------------------------------
// Test doubles of the evaluation exec helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalExec
{

using ElementAccessTestUtil::ElementAccessStub;
using ElementAccessTestUtil::GetStub;

// Records the call, resets the output and reports the configured result of the indexer call. A call without a
// configured result reports no value, the same way as a call of a function without a result value.
HRESULT CallFunction(ICorDebugThread *pThread, ICorDebugFunction *pFunc, ICorDebugType *pArgType,
                     // NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
                     std::vector<ToRelease<ICorDebugType>> *pTrMethodGenericTypes, ICorDebugValue **ppArgsValue,
                     uint32_t argsValueCount, FormatSpecifier specifier, ICorDebugValue **ppEvalResult)
{
    ElementAccessStub &stub = GetStub();

    ElementAccessStub::CallFunctionRequest request;
    request.pThread = pThread;
    request.pFunction = pFunc;
    request.pArgType = pArgType;
    request.hasMethodGenericTypes = pTrMethodGenericTypes != nullptr;
    request.argsValueCount = argsValueCount;
    request.argValues.reserve(argsValueCount);
    for (uint32_t i = 0; i < argsValueCount; ++i)
    {
        request.argValues.push_back(ppArgsValue != nullptr ? ppArgsValue[i] : nullptr);
    }
    request.specifier = specifier;
    stub.callFunctionRequests.push_back(std::move(request));

    if (ppEvalResult != nullptr)
    {
        *ppEvalResult = nullptr;
    }

    if (FAILED(stub.callFunctionResult))
    {
        return stub.callFunctionResult;
    }

    if (ppEvalResult != nullptr && stub.pCallResult != nullptr)
    {
        stub.pCallResult->AddRef();
        *ppEvalResult = stub.pCallResult;
    }

    return S_OK;
}

} // namespace DNCDbg::EvalExec
