// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_HANDLER_ELEMENTACCESS_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_HANDLER_ELEMENTACCESS_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the element access handler tests
// (src/debugger/evaluation/stackmachine/handler_elementaccess.cpp).
//
// The element access handler evaluates the element access (`a[i]`) and the element binding (`a?[i]`) of an
// expression. It takes the index values and the object value from the evaluation stack, reads the element of an array
// at the converted indexes, calls the indexer (`this[...]`) of a string or of an object, and stores the result in the
// stack entry of the object. The handler works on the values of the debuggee: it reads the element type of the
// dereferenced object and, for the indexer call, the exact type of the value through the value type interface. The
// values of the debuggee are served by the FakeValue double below, so a test sets up the element type and the exact
// type of a value and checks whether the handler read them.
//
// The stack machine helpers, the evaluation value helpers, the primitive types layer, the walkers and the evaluation
// exec helpers that the handler calls are replaced by the doubles of handler_elementaccess_test_stub.cpp: they record
// the calls of the handler in ElementAccessStub and return the results stored there, so a test configures the value
// and the setter function of every stack entry, the array element, the indexers of the object and the result of the
// indexer call, and checks which layers the handler called, with which arguments and in which order. The value of a
// stack entry is looked up by the identifier of the entry; a stack entry that holds no identifier (a literal or the
// result of an expression) reports the value stored in the entry itself.
//
// The types, the functions and the threads of the debuggee are served by the doubles of
// unit-tests/metadata/helpers_test_util.h, which the other test suites share.
//
// The handler and the doubles of its tests are compiled with the evaluation value helpers, the primitive types
// layer and the evaluation exec helpers renamed (see unit-tests/CMakeLists.txt), which lets the real handler and the
// doubles of its tests be linked into the test executable together with the doubles of the other test suites.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the member
// variables of a double are public, so a test sets up the debuggee directly and checks what the handler requested. The
// doubles keep the reference count of the object, but they are never destroyed by a release of the last reference, so
// a test can keep using them. The interface methods that the handler and the tests do not use return E_NOTIMPL; a
// method that reports a value that the test did not configure fails, the same way as the managed debugging API fails
// a request that the debuggee cannot satisfy.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "metadata/sigparse.h"
#include "types/types.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace ElementAccessTestUtil
{

using DNCDbg::SigElementType;

// The state of the test doubles of the element access handler tests. The doubles of the layers that the handler calls
// record the calls of the handler here and return the results stored here, so a test configures the results it needs
// and checks which layers the handler called, with which arguments and in which order.
struct ElementAccessStub
{
    // The value that GetFrontStackEntryValue() reports for a stack entry, the setter function that the setter data of
    // the entry holds, and the result that the request can fail with.
    struct FrontValue
    {
        ICorDebugValue *pValue{nullptr};
        ICorDebugFunction *pSetterFunction{nullptr};
        HRESULT hr{S_OK};
    };

    // The value that DereferenceAndUnboxValue() reports for a value, the null reference flag of the dereference and
    // the result that the request can fail with.
    struct Dereference
    {
        ICorDebugValue *pValue{nullptr};
        BOOL isNull{FALSE};
        HRESULT hr{S_OK};
    };

    // The managed type name and the element type that GetArgData() reports for a value, and the result that the
    // request can fail with. The indexer matching compares the managed type name and the element type with the
    // arguments of the getter signature.
    struct ArgData
    {
        std::string metadataTypeName;
        CorElementType elemType{ELEMENT_TYPE_MAX};
        HRESULT hr{S_OK};
    };

    // The array index that ForceCastToUint() converts an index value to, and the result that the conversion can fail
    // with.
    struct ForceCast
    {
        uint32_t number{0};
        HRESULT hr{S_OK};
    };

    // An indexer that WalkIndexers() offers to the handler: the arguments of the getter signature, the function that
    // the getFunction callback reports and the result that the callback can fail with.
    struct Indexer
    {
        std::vector<SigElementType> methodArgs;
        ICorDebugFunction *pFunction{nullptr};
        HRESULT getFunctionResult{S_OK};
    };

    // A request of GetFrontStackEntryValue(): the identifier of the front stack entry, the size of the stack at the
    // time of the request and whether the caller asked for the setter data of the entry.
    struct FrontValueRequest
    {
        std::string identifier;
        size_t stackSize{0};
        bool receivesSetterData{false};
    };

    // A request of DereferenceAndUnboxValue(): the value to dereference and whether the caller asked for the null
    // reference flag. The indexer signature matching does not request the flag, since it matches the argument data of
    // the dereferenced index value.
    struct DereferenceRequest
    {
        ICorDebugValue *pValue{nullptr};
        bool receivesIsNull{false};
    };

    // A request of GetArrayElement(): the array value and the indexes of the element, in the rank order.
    struct ArrayElementRequest
    {
        ICorDebugValue *pArrayValue{nullptr};
        std::vector<uint32_t> indexes;
    };

    // A request of WalkIndexers(): the type whose indexers are walked, the number of indexers that the callback was
    // offered and the number of getFunction calls that the callback made.
    struct WalkIndexersRequest
    {
        ICorDebugType *pInputType{nullptr};
        size_t callbackCalls{0};
        size_t getFunctionCalls{0};
    };

    // A request of CallFunction(): the thread, the function and the exact type of the object of the call, whether the
    // caller passed the method generic types, the argument values (the object value followed by the index values in
    // the argument order) and the format specifier of the call.
    struct CallFunctionRequest
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugFunction *pFunction{nullptr};
        ICorDebugType *pArgType{nullptr};
        bool hasMethodGenericTypes{false};
        std::vector<ICorDebugValue *> argValues;
        uint32_t argsValueCount{0};
        DNCDbg::FormatSpecifier specifier{DNCDbg::FormatSpecifier::None};
    };

    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The values of the stack entries that GetFrontStackEntryValue() reports, keyed by the identifier of the entry.
    std::map<std::string, FrontValue> frontValues;

    // The message that a failed GetFrontStackEntryValue() writes into the output of the evaluation, or an empty
    // string for a failure without a message.
    std::string frontValueMessage;

    // The values that DereferenceAndUnboxValue() reports, keyed by the value to dereference.
    std::map<ICorDebugValue *, Dereference> dereferences;

    // The argument data that GetArgData() reports, keyed by the value.
    std::map<ICorDebugValue *, ArgData> argData;

    // The array indexes that ForceCastToUint() converts the index values to, keyed by the index value.
    std::map<ICorDebugValue *, ForceCast> forceCasts;

    // The element that GetArrayElement() reports, or nullptr for an element that the request cannot read, and the
    // result that the request can fail with.
    ICorDebugValue *pArrayElement{nullptr};
    HRESULT getArrayElementResult{S_OK};

    // The indexers that WalkIndexers() offers to the handler, in the order the walk visits them, and the result that
    // the walk can fail with.
    std::vector<Indexer> indexers;
    HRESULT walkIndexersResult{S_OK};

    // The value that CallFunction() reports as the result of the indexer call, or nullptr for a call without a
    // result, and the result that the call can fail with.
    ICorDebugValue *pCallResult{nullptr};
    HRESULT callFunctionResult{S_OK};

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The requests of GetFrontStackEntryValue(), in call order.
    std::vector<FrontValueRequest> frontValueRequests;

    // The requests of DereferenceAndUnboxValue(), in call order.
    std::vector<DereferenceRequest> dereferenceRequests;

    // The values whose argument data GetArgData() requested, in call order.
    std::vector<ICorDebugValue *> argDataRequests;

    // The index values that ForceCastToUint() was called with, in call order.
    std::vector<ICorDebugValue *> forceCastRequests;

    // The requests of GetArrayElement(), in call order.
    std::vector<ArrayElementRequest> arrayElementRequests;

    // The walks of WalkIndexers(), in call order.
    std::vector<WalkIndexersRequest> walkIndexersRequests;

    // The calls of CallFunction(), in call order.
    std::vector<CallFunctionRequest> callFunctionRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the handler calls the layers
// that the doubles replace through their free functions.
ElementAccessStub &GetStub();

// Value of a fake debuggee. The element access handler reads the element type of a value and, for the indexer call,
// the exact type of the value through the value type interface, so the double reports the configured element type and
// the configured exact type and records the requests.
class FakeValue final : public ICorDebugValue, public ICorDebugValue2
{
  public:

    // Returns the ICorDebugValue interface of the object. The double implements the value interface and the value type
    // interface directly, so the pointer is taken from the object itself.
    [[nodiscard]] ICorDebugValue *AsValue() noexcept
    {
        return static_cast<ICorDebugValue *>(this);
    }

    // Returns the ICorDebugValue2 interface of the object, which reports the exact type of the value.
    [[nodiscard]] ICorDebugValue2 *AsValue2() noexcept
    {
        return static_cast<ICorDebugValue2 *>(this);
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

        if (riid == IID_ICorDebugValue2 && supportValue2)
        {
            *ppvObject = AsValue2();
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

    // Counts the request and reports the configured element type of the value.
    HRESULT STDMETHODCALLTYPE GetType(CorElementType *pType) override
    {
        ++getTypeCalls;

        if (pType == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getTypeResult))
        {
            return getTypeResult;
        }

        *pType = elemType;
        return S_OK;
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

    // ICorDebugValue2

    // Counts the request and reports the configured exact type of the value. A value without a configured exact type
    // fails the request, the same way as the managed debugging API fails the type request for a value without a type.
    HRESULT STDMETHODCALLTYPE GetExactType(ICorDebugType **ppType) override
    {
        ++getExactTypeCalls;

        if (ppType == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getExactTypeResult))
        {
            return getExactTypeResult;
        }

        if (pExactType == nullptr)
        {
            return E_FAIL;
        }

        *ppType = pExactType;
        pExactType->AddRef();
        return S_OK;
    }

    // The element type of the value, as reported by GetType(), and the exact type of the value, as reported by
    // GetExactType().
    CorElementType elemType{ELEMENT_TYPE_MAX};
    ICorDebugType *pExactType{nullptr};

    // Whether QueryInterface() reports the ICorDebugValue2 interface. A test clears the flag to model a value whose
    // exact type the handler cannot read.
    bool supportValue2{true};

    // Results of the methods that a test can force to fail.
    HRESULT getTypeResult{S_OK};
    HRESULT getExactTypeResult{S_OK};

    // The number of GetType() and GetExactType() calls.
    size_t getTypeCalls{0};
    size_t getExactTypeCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace ElementAccessTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_HANDLER_ELEMENTACCESS_TEST_UTIL_H
