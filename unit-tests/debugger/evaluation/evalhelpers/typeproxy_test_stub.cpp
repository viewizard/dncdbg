// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the type proxy tests (src/debugger/evaluation/evalhelpers/typeproxy.cpp).
//
// The type proxy helpers call the constructor of the proxy class through the expression evaluation and walk the
// modules of the application domain through the modules layer to find the module that holds the proxy class when the
// proxy type name is qualified by an assembly name. The doubles below replace those layers: they record the calls of
// the helpers in TypeProxyStub (see typeproxy_test_util.h) and return the results stored there, so a test configures
// the result of the constructor call and the modules of the debuggee and checks which constructor, type arguments and
// arguments the helpers passed to the layers below.
//
// The evaluation and the modules layer are doubled by the other test suites, so the helpers and the doubles below are
// compiled with those names renamed for the type proxy tests (see unit-tests/CMakeLists.txt), which lets the real
// helpers and the doubles below be linked into the test executable together with the doubles of the other test
// suites.

#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "metadata/modules.h"
#include "unit-tests/debugger/evaluation/evalhelpers/typeproxy_test_util.h"
#include "utils/hresult.h"
#include <gsl/span>
#include <utility>

namespace TypeProxyTestUtil
{

TypeProxyStub &GetStub()
{
    static TypeProxyStub stub;
    return stub;
}

} // namespace TypeProxyTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the expression evaluation
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalExec
{

using TypeProxyTestUtil::GetStub;
using TypeProxyTestUtil::TypeProxyStub;

// Records the constructor, the type arguments and the arguments of the call and reports the configured proxy value.
// A failed call reports no result value, and a call without a configured value reports no value.
HRESULT CallConstructor(ICorDebugThread *pThread, ICorDebugFunction *pConstrFunc,
                        std::vector<ToRelease<ICorDebugType>> &trTypeParams, ICorDebugValue **ppArgsValue,
                        uint32_t argsValueCount, ICorDebugValue **ppEvalResult)
{
    TypeProxyStub &stub = GetStub();

    TypeProxyStub::CallConstructorCall call;
    call.pThread = pThread;
    call.pConstructor = pConstrFunc;

    // The type arguments of the proxy class are passed in the vector of the caller, so the call records every type
    // argument of the vector.
    const gsl::span<const ToRelease<ICorDebugType>> typeParams(trTypeParams.data(), trTypeParams.size());
    call.typeParams.reserve(typeParams.size());
    for (const ToRelease<ICorDebugType> &trTypeParam : typeParams)
    {
        call.typeParams.push_back(trTypeParam.GetPtr());
    }

    // The constructor arguments are passed as an array with a count, the same way as the managed debugging API passes
    // them, so the arguments are read through a span of the array.
    const gsl::span<ICorDebugValue *> args(ppArgsValue, argsValueCount);
    call.args.assign(args.begin(), args.end());
    call.ppEvalResult = ppEvalResult;
    stub.callConstructorCalls.push_back(std::move(call));

    if (ppEvalResult == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppEvalResult = nullptr;
    if (FAILED(stub.callConstructorResult))
    {
        return stub.callConstructorResult;
    }

    if (stub.pConstructedValue != nullptr)
    {
        stub.pConstructedValue->AddRef();
        *ppEvalResult = stub.pConstructedValue;
    }

    return S_OK;
}

} // namespace DNCDbg::EvalExec

// -----------------------------------------------------------------------------
// Test doubles of the modules layer
// -----------------------------------------------------------------------------

namespace DNCDbg::Modules
{

using TypeProxyTestUtil::GetStub;
using TypeProxyTestUtil::TypeProxyStub;

// Offers the configured modules to the callback one by one, the same way as the real layer walks the modules of the
// application domain: the walk stops when the callback fails or reports S_CAN_EXIT, and only a failed callback fails
// the walk. A failed result of the stub fails the walk before the first module is offered.
HRESULT ForEachModule(ICorDebugThread *pThread, ModuleCallback cb)
{
    TypeProxyStub &stub = GetStub();

    TypeProxyStub::ForEachModuleCall call;
    call.pThread = pThread;

    if (FAILED(stub.forEachModuleResult))
    {
        stub.forEachModuleCalls.push_back(call);
        return stub.forEachModuleResult;
    }

    for (ICorDebugModule *pModule : stub.modules)
    {
        ++call.callbackCalls;
        const HRESULT hrCallback = cb(pModule);
        if (FAILED(hrCallback))
        {
            stub.forEachModuleCalls.push_back(call);
            return hrCallback;
        }
        if (hrCallback == S_CAN_EXIT)
        {
            break;
        }
    }

    stub.forEachModuleCalls.push_back(call);
    return S_OK;
}

} // namespace DNCDbg::Modules
