// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_HANDLER_LITERALS_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_HANDLER_LITERALS_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the literal handler tests
// (src/debugger/evaluation/stackmachine/handler_literals.cpp).
//
// The literal handlers evaluate the numeric, string and character literals, the boolean and the null literals and
// the predefined type names of an expression. A handler parses the text of the literal or of the type name, asks the
// evaluation exec helpers or the primitive types layer for the value, and pushes the entry onto the evaluation stack:
// the entry of a literal is marked as a literal, while the entry of a predefined type is a type. The decimal literal
// and the predefined types that are value types (`decimal`, `nint`, `nuint`) are created through the class of the
// type, which the system types layer reports, and a string literal restores the internal names that the stack
// machine replaces before the syntax analysis.
//
// The evaluation exec helpers, the primitive types layer and the system types layer that the handlers call are
// replaced by the doubles of handler_literals_test_stub.cpp: they record the calls of the handlers in LiteralsStub
// and return the results stored there, so a test configures the created values, the classes of the types and the
// results of the calls, and checks which layers the handlers called, with which arguments and in which order. The
// other layers that the handlers call (the expression parser helpers and the internal name restoration of the stack
// machine) are the real ones.
//
// The types, the functions and the threads of the debuggee are served by the doubles of
// unit-tests/metadata/helpers_test_util.h, which the other test suites share.
//
// The handlers and the doubles of their tests are compiled with the evaluation exec helpers, the eval resolver, the
// primitive types layer, the system types layer and the stack machine renamed (see unit-tests/CMakeLists.txt), which
// lets the real handlers and the doubles of their tests be linked into the test executable together with the doubles
// of the other test suites.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the member
// variables of a double are public, so a test sets up the debuggee directly and checks what the handlers requested.
// The doubles keep the reference count of the object, but they are never destroyed by a release of the last
// reference, so a test can keep using them. The interface methods that the handlers and the tests do not use return
// E_NOTIMPL; a method that reports a value that the test did not configure fails, the same way as the managed
// debugging API fails a request that the debuggee cannot satisfy.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace LiteralsTestUtil
{

using DNCDbg::SystemTypes::SystemType;

// The state of the test doubles of the literal handler tests. The doubles of the layers that the handlers call record
// the calls of the handlers here and return the results stored here, so a test configures the results it needs and
// checks which layers the handlers called, with which arguments and in which order.
struct LiteralsStub
{
    // A request of PrimitiveTypes::CreateICorValue(): the thread, the element type of the created value, the value
    // data that the caller passed or nullptr when the caller asked for the default value of the type, and the bytes
    // of the value data. The bytes are copied only when the test configures their size (see valueDataSize).
    struct PrimitiveValueCreationRequest
    {
        ICorDebugThread *pThread{nullptr};
        CorElementType elemType{ELEMENT_TYPE_MAX};
        void *pValueData{nullptr};
        std::vector<uint8_t> valueData;
    };

    // A request of EvalExec::CreateValueType(): the thread, the class of the created value, the value data that the
    // caller passed or nullptr when the caller asked for the default value of the type, and the bytes of the value
    // data, which are copied only when the test configures their size (see valueDataSize).
    struct ValueTypeCreationRequest
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugClass *pClass{nullptr};
        void *pValueData{nullptr};
        std::vector<uint8_t> valueData;
    };

    // A request of EvalExec::CreateString(): the thread and the string that the caller asked for.
    struct StringCreationRequest
    {
        ICorDebugThread *pThread{nullptr};
        std::string value;
    };

    // A request of EvalExec::CreateBooleanValue(): the thread and whether the caller asked for true.
    struct BooleanCreationRequest
    {
        ICorDebugThread *pThread{nullptr};
        bool setToTrue{false};
    };

    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The value that PrimitiveTypes::CreateICorValue() reports and the result that the call can fail with.
    ICorDebugValue *pPrimitiveValue{nullptr};
    HRESULT createICorValueResult{S_OK};

    // The value that EvalExec::CreateValueType() reports and the result that the call can fail with.
    ICorDebugValue *pValueTypeValue{nullptr};
    HRESULT createValueTypeResult{S_OK};

    // The value that EvalExec::CreateString() reports and the result that the call can fail with.
    ICorDebugValue *pStringValue{nullptr};
    HRESULT createStringResult{S_OK};

    // The value that EvalExec::CreateBooleanValue() reports and the result that the call can fail with.
    ICorDebugValue *pBooleanValue{nullptr};
    HRESULT createBooleanValueResult{S_OK};

    // The value that EvalExec::CreateNullValue() reports and the result that the call can fail with.
    ICorDebugValue *pNullValue{nullptr};
    HRESULT createNullValueResult{S_OK};

    // The number of bytes of the value data that the creation doubles copy into their requests, or 0 to record only
    // the pointer of the value data.
    size_t valueDataSize{0};

    // The classes that GetClass() reports, keyed by the system type and by the built-in element type of the class.
    std::map<SystemType, ICorDebugClass *> systemClasses;
    std::map<CorElementType, ICorDebugClass *> elementClasses;

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The requests of PrimitiveTypes::CreateICorValue(), in call order.
    std::vector<PrimitiveValueCreationRequest> createICorValueRequests;

    // The requests of EvalExec::CreateValueType(), in call order.
    std::vector<ValueTypeCreationRequest> createValueTypeRequests;

    // The requests of EvalExec::CreateString(), in call order.
    std::vector<StringCreationRequest> createStringRequests;

    // The requests of EvalExec::CreateBooleanValue(), in call order.
    std::vector<BooleanCreationRequest> createBooleanValueRequests;

    // The threads that EvalExec::CreateNullValue() was called for, in call order.
    std::vector<ICorDebugThread *> createNullValueRequests;

    // The system types and the built-in element types whose class was requested through GetClass(), in call order.
    std::vector<SystemType> systemClassRequests;
    std::vector<CorElementType> elementClassRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the handlers call the layers
// that the doubles replace through their free functions.
LiteralsStub &GetStub();

// Value of a fake debuggee. The literal handlers only store the values that the layers of the evaluation create,
// they never call the methods of a value, so the double only keeps the reference count and reports E_NOTIMPL for the
// methods of the value interface.
class FakeValue final : public ICorDebugValue
{
  public:

    // Returns the ICorDebugValue interface of the object. The double implements the value interface directly, so the
    // pointer is taken from the object itself.
    [[nodiscard]] ICorDebugValue *AsValue() noexcept
    {
        return static_cast<ICorDebugValue *>(this);
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == MetadataTestUtil::unknownIid || riid == IID_ICorDebugValue)
        {
            *ppvObject = AsValue();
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

    // ICorDebugValue

    HRESULT STDMETHODCALLTYPE GetType(CorElementType * /*pType*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 * /*pSize*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetAddress(CORDB_ADDRESS * /*pAddress*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ICorDebugValueBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace LiteralsTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_HANDLER_LITERALS_TEST_UTIL_H
