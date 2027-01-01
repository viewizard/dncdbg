// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_TYPEPROXY_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_TYPEPROXY_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the type proxy tests
// (src/debugger/evaluation/evalhelpers/typeproxy.cpp).
//
// The type proxy helpers create the value of the proxy class that the DebuggerTypeProxyAttribute of a type specifies:
// they look up the attribute of the type of the value, resolve the proxy type and its constructor in the metadata of
// the modules, build the type arguments of the proxy class and call the constructor through the expression
// evaluation. The attribute lookup result and the proxy constructor are cached per module and type, so a type is
// checked for the attribute only once.
//
// The helpers call the evaluation and the modules layers below them, and read the metadata and the managed debugging
// API of the debuggee. The doubles below serve the debuggee, and the doubles of typeproxy_test_stub.cpp replace the
// layers below the helpers: they record the calls of the helpers in TypeProxyStub and return the results stored there,
// so a test configures the results it needs and checks which layers the helpers called, with which arguments and in
// which order. The metadata layer (the metadata import API, the managed debugging API of the modules, the types, the
// values, the classes, the functions and the type enumerations) is served by the doubles of
// unit-tests/metadata/metadata_test_util.h and unit-tests/metadata/helpers_test_util.h, which the other test suites
// share.
//
// FakeEval is the eval object of the fake debuggee: the helpers create a null System.Object value through the eval
// object of the thread and read its exact type, which they pass as the type argument of the type parameters of the
// enclosing classes of the proxy class.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the member
// variables of a double are public, so a test sets up the debuggee directly and checks what the helpers requested.
// The doubles keep the reference count of the object, but they are never destroyed by a release of the last
// reference, so a test can keep using them. The interface methods that the helpers do not use return E_NOTIMPL.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "unit-tests/metadata/metadata_test_util.h"
#include <cstddef>
#include <vector>

namespace TypeProxyTestUtil
{

// The state of the test doubles of the type proxy tests. The doubles of the layers below the helpers record the calls
// of the helpers here and return the results stored here, so a test configures the results it needs and checks which
// layers the helpers called, with which arguments and in which order.
struct TypeProxyStub
{
    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The value that EvalExec::CallConstructor() reports as the constructed proxy value. A call without a configured
    // value succeeds without a result value, the same way as an evaluation that reports no value.
    ICorDebugValue *pConstructedValue{nullptr};

    // Result of EvalExec::CallConstructor() that a test can force to fail.
    HRESULT callConstructorResult{S_OK};

    // The modules that the modules layer offers to the callback of ForEachModule(), in the order of the list. A
    // failed result fails the walk before the first module is offered.
    HRESULT forEachModuleResult{S_OK};
    std::vector<ICorDebugModule *> modules;

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The arguments of EvalExec::CallConstructor(): the thread, the constructor, the type arguments of the proxy
    // class, the constructor arguments, and the result value output that the helpers passed. The type arguments and
    // the constructor arguments are copied from the containers of the call, so they stay valid after the call.
    struct CallConstructorCall
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugFunction *pConstructor{nullptr};
        std::vector<ICorDebugType *> typeParams;
        std::vector<ICorDebugValue *> args;
        ICorDebugValue **ppEvalResult{nullptr};
    };

    // The calls of EvalExec::CallConstructor(), in call order.
    std::vector<CallConstructorCall> callConstructorCalls;

    // A walk of the modules of the thread: the thread and the number of modules that the callback was offered.
    struct ForEachModuleCall
    {
        ICorDebugThread *pThread{nullptr};
        size_t callbackCalls{0};
    };

    // The walks of the modules layer, in call order.
    std::vector<ForEachModuleCall> forEachModuleCalls;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the helpers call the layers
// that the doubles replace through their free functions.
TypeProxyStub &GetStub();

// Eval object of a fake debuggee. The type proxy helpers create a null System.Object value through the eval object
// of the stopped thread and read its exact type, so the double reports the configured value from CreateValue() and
// records the requests, which lets a test check the type of the value that the helpers create.
class FakeEval final : public ICorDebugEval
{
  public:

    // A request of CreateValue(): the element type of the created value and the class of the element type.
    struct CreateValueRequest
    {
        CorElementType elemType{ELEMENT_TYPE_MAX};
        ICorDebugClass *pElementClass{nullptr};
    };

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == MetadataTestUtil::unknownIid || riid == IID_ICorDebugEval)
        {
            *ppvObject = static_cast<ICorDebugEval *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugEval

    HRESULT STDMETHODCALLTYPE CallFunction(ICorDebugFunction * /*pFunction*/, ULONG32 /*nArgs*/,
                                           ICorDebugValue ** /*ppArgs*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE NewObject(ICorDebugFunction * /*pConstructor*/, ULONG32 /*nArgs*/,
                                        ICorDebugValue ** /*ppArgs*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE NewObjectNoConstructor(ICorDebugClass * /*pClass*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE NewString(LPCWSTR /*string*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE NewArray(CorElementType /*elementType*/, ICorDebugClass * /*pElementClass*/,
                                       ULONG32 /*rank*/, ULONG32 * /*dims*/, ULONG32 * /*lowBounds*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsActive(BOOL * /*pbActive*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Abort() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetResult(ICorDebugValue ** /*ppResult*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetThread(ICorDebugThread ** /*ppThread*/) override
    {
        return E_NOTIMPL;
    }

    // Records the request and reports the configured value. A test that configures no value, or configures a failed
    // result, makes the call fail, the same way as the managed debugging API fails the creation of a value.
    HRESULT STDMETHODCALLTYPE CreateValue(CorElementType elementType, ICorDebugClass *pElementClass,
                                          ICorDebugValue **ppValue) override
    {
        createValueRequests.push_back(CreateValueRequest{elementType, pElementClass});

        if (FAILED(createValueResult))
        {
            return createValueResult;
        }

        if (ppValue == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppValue = nullptr;
        if (pCreatedValue == nullptr)
        {
            return E_FAIL;
        }

        pCreatedValue->AddRef();
        *ppValue = pCreatedValue;
        return S_OK;
    }

    // The value that CreateValue() reports, the requests of CreateValue(), in call order, and the result of
    // CreateValue() that a test can force to fail.
    ICorDebugValue *pCreatedValue{nullptr};
    std::vector<CreateValueRequest> createValueRequests;
    HRESULT createValueResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace TypeProxyTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_TYPEPROXY_TEST_UTIL_H
