// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the stack machine helper tests
// (src/debugger/evaluation/stackmachine/internal_helpers.cpp).
//
// The stack machine helpers resolve the front stack entry through the eval resolver, expand the imports of the
// current frame through the evaluation debug info helpers, dereference and unbox a value through the evaluation value
// helpers, walk the methods of a value and call the conversion operator through the walkers and the evaluation exec
// helpers. The doubles below replace those layers: they record the calls of the helpers in StackMachineHelpersStub (see
// internal_helpers_test_util.h) and return the results stored there, so a test configures the results of the
// resolutions, the imports of the current frame, the dereferenced values, the methods that the walks offer and the
// results of the calls, and checks which layers the helpers called, with which arguments and in which order.
//
// The layers that are doubled below are doubled by the other test suites as well, so the stack machine helpers and
// the doubles below are compiled with the names renamed for the stack machine helper tests (see
// unit-tests/CMakeLists.txt), which lets the real helpers and these doubles be linked into the test executable
// together with the doubles of the other test suites. The metadata helpers (MetadataHelpers) are not renamed: the
// metadata names of the types are the real ones.

#include "debugger/evaluation/evalhelpers/debuginfo.h"
#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/evalresolver.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "unit-tests/debugger/evaluation/stackmachine/internal_helpers_test_util.h"
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace StackMachineHelpersTestUtil
{

StackMachineHelpersStub &GetStub()
{
    static StackMachineHelpersStub stub;
    return stub;
}

} // namespace StackMachineHelpersTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the eval resolver
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalResolver
{

using StackMachineHelpersTestUtil::GetStub;
using StackMachineHelpersTestUtil::StackMachineHelpersStub;

// Records the request, resets the outputs and reports the next configured result of the resolution, the same way as
// the real resolver fills the outputs of a successful lookup. A call without a configured result fails, the same way
// as the resolver fails a name that the debuggee does not declare. Unlike the real resolver, the double does not
// modify the list of the identifiers.
HRESULT ResolveIdentifiers(ICorDebugThread *pThread, FrameLevel frameLevel, ICorDebugValue *pForcedThisValue,
                           // NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
                           Walkers::SetterData *pInputSetterData, std::vector<std::string> &identifiers,
                           FormatSpecifier specifier, ICorDebugValue **ppResultValue, std::string *pRealDisplayTypeName,
                           std::unique_ptr<Walkers::SetterData> *pResultSetterData, ICorDebugType **ppResultType)
{
    StackMachineHelpersStub &stub = GetStub();

    StackMachineHelpersStub::ResolveRequest request;
    request.pThread = pThread;
    request.frameLevel = frameLevel;
    request.specifier = specifier;
    request.pForcedThisValue = pForcedThisValue;
    request.pInputSetterData = pInputSetterData;
    request.identifiers = identifiers;
    request.receivesValue = (ppResultValue != nullptr);
    request.receivesRealDisplayTypeName = (pRealDisplayTypeName != nullptr);
    request.receivesSetterData = (pResultSetterData != nullptr);
    request.receivesType = (ppResultType != nullptr);
    const size_t resolutionIndex = stub.resolveRequests.size();
    stub.resolveRequests.push_back(std::move(request));

    if (ppResultValue != nullptr)
    {
        *ppResultValue = nullptr;
    }

    if (ppResultType != nullptr)
    {
        *ppResultType = nullptr;
    }

    if (resolutionIndex >= stub.resolutions.size())
    {
        return E_FAIL;
    }

    const StackMachineHelpersStub::Resolution &resolution = stub.resolutions.at(resolutionIndex);
    if (FAILED(resolution.hr))
    {
        return resolution.hr;
    }

    if (ppResultValue != nullptr && resolution.pValue != nullptr)
    {
        resolution.pValue->AddRef();
        *ppResultValue = resolution.pValue;
    }

    if (pRealDisplayTypeName != nullptr)
    {
        *pRealDisplayTypeName = resolution.realDisplayTypeName;
    }

    if (pResultSetterData != nullptr && resolution.pSetterFunction != nullptr)
    {
        *pResultSetterData =
            std::make_unique<Walkers::SetterData>(resolution.pValue, nullptr, resolution.pSetterFunction);
    }

    if (ppResultType != nullptr && resolution.pType != nullptr)
    {
        resolution.pType->AddRef();
        *ppResultType = resolution.pType;
    }

    return S_OK;
}

} // namespace DNCDbg::EvalResolver

// -----------------------------------------------------------------------------
// Test doubles of the evaluation debug info helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalDebugInfoHelpers
{

using StackMachineHelpersTestUtil::GetStub;
using StackMachineHelpersTestUtil::StackMachineHelpersStub;

// Records the request and fills the collection of the caller with the configured imports and aliases, the same way as
// the real helper clears and fills the collection that it is given.
void GetImportsAndAliases(ICorDebugThread *pThread, FrameLevel frameLevel, PDB::ImportsAndAliases &pdbImports)
{
    StackMachineHelpersStub &stub = GetStub();
    stub.importsRequests.push_back(StackMachineHelpersStub::ImportsRequest{pThread, frameLevel});

    pdbImports = stub.imports;
}

} // namespace DNCDbg::EvalDebugInfoHelpers

// -----------------------------------------------------------------------------
// Test doubles of the evaluation value helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalValueHelpers
{

using StackMachineHelpersTestUtil::GetStub;
using StackMachineHelpersTestUtil::StackMachineHelpersStub;

// Records the request, resets the outputs and reports the configured real value of the dereferenced value. A request
// for a value without a configured dereference fails, the same way as the walk of a value that the debuggee cannot
// read fails.
HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull)
{
    StackMachineHelpersStub &stub = GetStub();
    stub.dereferenceRequests.push_back(StackMachineHelpersStub::DereferenceRequest{pValue, pIsNull != nullptr});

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

    const StackMachineHelpersStub::Dereference &dereference = findIt->second;
    if (FAILED(dereference.hr))
    {
        return dereference.hr;
    }

    if (ppOutputValue != nullptr && dereference.pValue != nullptr)
    {
        dereference.pValue->AddRef();
        *ppOutputValue = dereference.pValue;
    }

    return S_OK;
}

} // namespace DNCDbg::EvalValueHelpers

// -----------------------------------------------------------------------------
// Test doubles of the evaluation exec helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalExec
{

using StackMachineHelpersTestUtil::GetStub;
using StackMachineHelpersTestUtil::StackMachineHelpersStub;

// Records the call, resets the output and reports the configured result of the method call. A call without a
// configured result reports no value, the same way as a call of a method without a result value.
HRESULT CallFunction(ICorDebugThread *pThread, ICorDebugFunction *pFunc, ICorDebugType *pArgType,
                     // NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
                     std::vector<ToRelease<ICorDebugType>> *pTrMethodGenericTypes, ICorDebugValue **ppArgsValue,
                     uint32_t argsValueCount, FormatSpecifier specifier, ICorDebugValue **ppEvalResult)
{
    StackMachineHelpersStub &stub = GetStub();

    StackMachineHelpersStub::CallFunctionRequest request;
    request.pThread = pThread;
    request.pFunction = pFunc;
    request.pArgType = pArgType;
    request.hasMethodGenericTypes = (pTrMethodGenericTypes != nullptr);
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

// -----------------------------------------------------------------------------
// Test doubles of the walkers
// -----------------------------------------------------------------------------

namespace DNCDbg::Walkers
{

using StackMachineHelpersTestUtil::GetStub;
using StackMachineHelpersTestUtil::StackMachineHelpersStub;

// Offers the configured methods to the callback one by one. The double stops the walk when the callback returns
// S_CAN_EXIT and reports success in that case, the same way as the real walker stops on the fast exit of its loop.
// Only a failed callback fails the walk, and a failed result of the stub fails the walk before the first method is
// offered.
HRESULT WalkMethods(ICorDebugValue *pInputValue, bool walkBaseType, const WalkMethodsCallback &cb)
{
    StackMachineHelpersStub &stub = GetStub();

    StackMachineHelpersStub::WalkMethodsRequest request;
    request.pInputValue = pInputValue;
    request.walkBaseType = walkBaseType;

    if (FAILED(stub.walkMethodsResult))
    {
        stub.walkMethodsRequests.push_back(request);
        return stub.walkMethodsResult;
    }

    for (const StackMachineHelpersStub::Method &method : stub.methods)
    {
        ++request.callbackCalls;

        const auto getFunction = [&method, &request](ICorDebugFunction **ppFunction) -> HRESULT
        {
            ++request.getFunctionCalls;

            if (ppFunction == nullptr)
            {
                return E_INVALIDARG;
            }

            *ppFunction = nullptr;
            if (method.pFunction == nullptr)
            {
                return E_FAIL;
            }

            method.pFunction->AddRef();
            *ppFunction = method.pFunction;
            return S_OK;
        };

        // The callback takes the arguments and the return type of the signature by non-const reference, so the double
        // passes copies of the configured signature, which keeps the configured methods intact for the later calls.
        std::vector<SigElementType> methodArgs = method.methodArgs;
        ReturnElementType returnElementType = method.returnElementType;
        const HRESULT hrCallback = cb(method.isStatic, method.methodName, returnElementType, methodArgs,
                                      method.genericParamCount, getFunction);
        if (FAILED(hrCallback))
        {
            stub.walkMethodsRequests.push_back(request);
            return hrCallback;
        }

        if (hrCallback == S_CAN_EXIT)
        {
            break;
        }
    }

    stub.walkMethodsRequests.push_back(request);
    return S_OK;
}

} // namespace DNCDbg::Walkers
