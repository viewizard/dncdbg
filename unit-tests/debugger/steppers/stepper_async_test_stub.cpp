// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the async stepper tests (src/debugger/steppers/stepper_async.cpp).
//
// The async stepper reads the await blocks and the last user code IL offset of the method through the async info
// layer, falls back to the simple stepper, resolves the async method builder type through the metadata helpers,
// resolves the wait completion notification function through the evaluation metadata helpers, evaluates the builder
// calls through the evaluation layer, dereferences the values of the awaited state through the evaluation helpers
// and resolves the thread ID through the threads layer. The doubles below replace those layers: they record the
// requests of the async stepper in StepperAsyncStub (see stepper_async_test_util.h) and return the results stored
// there, so a test sets up the data of the async method and checks which layers the async stepper called.
//
// The test executable links the real async info layer and the doubles of the other test suites, so the async
// stepper and the doubles below are compiled under the names renamed for the async stepper tests (see
// unit-tests/CMakeLists.txt), which lets the real async stepper and the doubles below be linked into the test
// executable together with them.

#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/steppers/stepper_simple.h"
#include "debugger/threads.h"
#include "debuginfo/asyncinfo.h"
#include "unit-tests/debugger/steppers/stepper_async_test_util.h"
#include "utils/torelease.h"
#include <algorithm>
#include <iterator>
#include <utility>

namespace StepperAsyncTestUtil
{

StepperAsyncStub &GetStub()
{
    static StepperAsyncStub stub;
    return stub;
}

} // namespace StepperAsyncTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the async info layer
// -----------------------------------------------------------------------------

namespace DNCDbg::AsyncInfo
{

using StepperAsyncTestUtil::GetStub;
using StepperAsyncTestUtil::StepperAsyncStub;

// Reports the configured result and records the module and the method that the async stepper requested the await
// blocks for.
bool IsMethodHaveAwait(CORDB_ADDRESS modAddress, mdMethodDef methodToken)
{
    StepperAsyncStub &stub = GetStub();
    stub.isMethodHaveAwaitRequests.push_back(StepperAsyncStub::MethodRequest{modAddress, methodToken});
    return stub.isMethodHaveAwaitResult;
}

// Reports the configured await block and records the module, the method and the IL offset that the async stepper
// searched the await block from. Like the real function, a failed search leaves the output await block unchanged.
bool FindNextAwaitInfo(CORDB_ADDRESS modAddress, mdMethodDef methodToken, uint32_t ipOffset,
                       PDB::AsyncAwaitInfoBlock &awaitInfo)
{
    StepperAsyncStub &stub = GetStub();
    stub.findNextAwaitInfoRequests.push_back(
        StepperAsyncStub::FindNextAwaitInfoRequest{modAddress, methodToken, ipOffset});

    if (!stub.findNextAwaitInfoResult)
    {
        return false;
    }

    awaitInfo = stub.nextAwaitInfo;
    return true;
}

// Reports the configured last user code IL offset and records the module and the method that the async stepper
// requested it for. Like the real function, a failed search leaves the output IL offset unchanged.
bool FindLastIlOffsetAwaitInfo(CORDB_ADDRESS modAddress, mdMethodDef methodToken, uint32_t &lastIlOffset)
{
    StepperAsyncStub &stub = GetStub();
    stub.findLastIlOffsetAwaitInfoRequests.push_back(StepperAsyncStub::MethodRequest{modAddress, methodToken});

    if (!stub.findLastIlOffsetAwaitInfoResult)
    {
        return false;
    }

    lastIlOffset = stub.lastIlOffset;
    return true;
}

} // namespace DNCDbg::AsyncInfo

// -----------------------------------------------------------------------------
// Test doubles of the simple stepper
// -----------------------------------------------------------------------------

namespace DNCDbg::SimpleStepper
{

using StepperAsyncTestUtil::GetStub;
using StepperAsyncTestUtil::StepperAsyncStub;

// Records the step request that the async stepper falls back to and reports the configured result.
HRESULT SetupStep(ICorDebugThread *pThread, StepType stepType)
{
    StepperAsyncStub &stub = GetStub();
    stub.simpleStepSetupCalls.push_back(StepperAsyncStub::SimpleStepSetupCall{pThread, stepType});
    return stub.simpleStepSetupResult;
}

// Records the process whose simple steppers the async stepper disables and reports the configured result.
HRESULT DisableAll(ICorDebugProcess *pProcess)
{
    StepperAsyncStub &stub = GetStub();
    stub.simpleStepDisableAllCalls.push_back(pProcess);
    return stub.simpleStepDisableAllResult;
}

} // namespace DNCDbg::SimpleStepper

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

// -----------------------------------------------------------------------------
// Test doubles of the evaluation layer
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalExec
{

using StepperAsyncTestUtil::GetStub;
using StepperAsyncTestUtil::StepperAsyncStub;

// Records the called function and the arguments of the call, and reports the configured result. The async stepper
// calls the notification method and the async ID property getter of the builder for their side effects, so the
// double reports an evaluation result only when the test configured one.
HRESULT CallFunction(ICorDebugThread *pThread, ICorDebugFunction *pFunc, ICorDebugType *pArgType,
                     std::vector<ToRelease<ICorDebugType>> * /*pTrMethodGenericTypes*/, ICorDebugValue **ppArgsValue,
                     uint32_t argsValueCount, FormatSpecifier specifier, ICorDebugValue **ppEvalResult)
{
    StepperAsyncStub::CallFunctionCall call;
    call.pThread = pThread;
    call.pFunction = pFunc;
    call.pArgType = pArgType;
    call.specifier = specifier;
    if (ppArgsValue != nullptr && argsValueCount > 0)
    {
        std::copy_n(ppArgsValue, argsValueCount, std::back_inserter(call.args));
    }

    StepperAsyncStub &stub = GetStub();
    stub.callFunctionCalls.push_back(std::move(call));

    if (ppEvalResult != nullptr)
    {
        *ppEvalResult = nullptr;
    }

    if (FAILED(stub.callFunctionResult))
    {
        return stub.callFunctionResult;
    }

    if (ppEvalResult != nullptr && stub.pCallFunctionResultValue != nullptr)
    {
        stub.pCallFunctionResultValue->AddRef();
        *ppEvalResult = stub.pCallFunctionResultValue;
    }

    // Like the evaluation layer, the double reports the configured result code even when it is a success code
    // without a result (CORDBG_S_FUNC_EVAL_HAS_NO_RESULT).
    return stub.callFunctionResult;
}

// Records the request for a boolean value and reports the value that the test configured.
HRESULT CreateBooleanValue(ICorDebugThread *pThread, ICorDebugValue **ppValue, bool setToTrue)
{
    StepperAsyncStub &stub = GetStub();
    stub.createBooleanValueCalls.push_back(StepperAsyncStub::CreateBooleanValueCall{pThread, setToTrue});

    if (ppValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppValue = nullptr;
    if (FAILED(stub.createBooleanValueResult))
    {
        return stub.createBooleanValueResult;
    }

    if (stub.pBooleanValue == nullptr)
    {
        return E_FAIL;
    }

    *ppValue = stub.pBooleanValue;
    stub.pBooleanValue->AddRef();
    return S_OK;
}

} // namespace DNCDbg::EvalExec

// -----------------------------------------------------------------------------
// Test doubles of the evaluation helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalValueHelpers
{

using StepperAsyncTestUtil::GetStub;
using StepperAsyncTestUtil::StepperAsyncStub;

// Reports the configured dereferenced value of the input value, or the input value itself when the test did not
// configure the value, and records the request. Like the real helper, the null flag is reported to the callers that
// ask for it, even when the dereferenced value is reported as well.
HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull)
{
    StepperAsyncStub &stub = GetStub();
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

    ICorDebugValue *pOutputValue = pValue;
    bool isNull = false;
    const auto findIt = stub.dereferencedValues.find(pValue);
    if (findIt != stub.dereferencedValues.cend())
    {
        if (FAILED(findIt->second.result))
        {
            return findIt->second.result;
        }

        pOutputValue = findIt->second.pValue;
        isNull = findIt->second.isNull;
    }

    if (pIsNull != nullptr && isNull)
    {
        *pIsNull = TRUE;
    }

    if (pOutputValue == nullptr)
    {
        return E_FAIL;
    }

    pOutputValue->AddRef();
    *ppOutputValue = pOutputValue;
    return S_OK;
}

} // namespace DNCDbg::EvalValueHelpers

// -----------------------------------------------------------------------------
// Test doubles of the evaluation metadata helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalMetadataHelpers
{

using StepperAsyncTestUtil::GetStub;
using StepperAsyncTestUtil::StepperAsyncStub;

// Records the requested module, type and method and reports the function that the test configured.
HRESULT FindFunctionInModule(ICorDebugThread *pThread, const std::string &moduleFileName, const WSTRING &typeName,
                             const WSTRING &methodName, ICorDebugFunction **ppFunction)
{
    StepperAsyncStub &stub = GetStub();
    stub.findFunctionInModuleRequests.push_back(
        StepperAsyncStub::FindFunctionInModuleRequest{pThread, moduleFileName, typeName, methodName});

    if (ppFunction == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppFunction = nullptr;
    if (FAILED(stub.findFunctionInModuleResult))
    {
        return stub.findFunctionInModuleResult;
    }

    if (stub.pModuleFunction == nullptr)
    {
        return E_FAIL;
    }

    *ppFunction = stub.pModuleFunction;
    stub.pModuleFunction->AddRef();
    return S_OK;
}

} // namespace DNCDbg::EvalMetadataHelpers
