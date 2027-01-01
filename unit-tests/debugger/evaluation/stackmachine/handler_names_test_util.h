// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_HANDLER_NAMES_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_HANDLER_NAMES_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the name handler tests
// (src/debugger/evaluation/stackmachine/handler_names.cpp).
//
// The name handlers evaluate the names of an expression: an identifier, a generic name, a qualified name, a simple
// member access, a member binding and `this`. A handler restores the internal names of an identifier, builds the
// identifier of a generic name from the generic type argument names, collects the identifiers of a member access or
// of a qualified name, or binds a member to the object value. The identifier handlers push a new entry onto the
// evaluation stack, while the handlers of the simple member access, of the qualified name and of the member binding
// pop the entry of the member name and pass its identifier to the entry of the left operand. The generics of a
// member name are kept in the generic type cache of the entry, and the member binding resolves the object value and
// checks its reference for null, so that the rest of the expression is short-circuited when the object is null.
//
// The stack machine helpers that the handlers call are replaced by the doubles of handler_names_test_stub.cpp: they
// record the calls of the handlers in NamesStub and return the values and the types stored there, so a test
// configures the values and the types of the stack entries and checks which helpers the handlers called, with which
// arguments and in which order. The display type names of the metadata helpers are the real ones, while the real
// internal name replacement is covered by the literal handler tests and by the stack machine helper tests. The types
// and the threads of the debuggee are served by the doubles of unit-tests/metadata/helpers_test_util.h, which the
// other test suites share.
//
// The handlers and the doubles of their tests are compiled with the stack machine namespace renamed (see
// unit-tests/CMakeLists.txt), which lets the real handlers and the doubles of their tests be linked into the test
// executable together with the doubles of the other test suites.
//
// The doubles are created and owned by the tests: the member variables of a double are public, so a test sets up the
// debuggee directly and checks what the handlers requested. The doubles keep the reference count of the object, but
// they are never destroyed by a release of the last reference, so a test can keep using them. The interface methods
// that the handlers and the tests do not use return E_NOTIMPL; a method that reports a value that the test did not
// configure fails, the same way as the managed debugging API fails a request that the debuggee cannot satisfy.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "unit-tests/metadata/metadata_test_util.h"
#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace NamesTestUtil
{

// The state of the test doubles of the name handler tests. The doubles of the stack machine helpers record the calls
// of the handlers here and return the results stored here, so a test configures the results it needs and checks which
// helpers the handlers called, with which arguments and in which order.
struct NamesStub
{
    // The value that GetFrontStackEntryValue() reports for a stack entry, the setter function that the setter data of
    // the entry holds, and the result that the request can fail with.
    struct FrontValue
    {
        ICorDebugValue *pValue{nullptr};
        ICorDebugFunction *pSetterFunction{nullptr};
        HRESULT hr{S_OK};
    };

    // The type that GetFrontStackEntryType() reports for a stack entry and the result that the request can fail with.
    struct FrontType
    {
        ICorDebugType *pType{nullptr};
        HRESULT hr{S_OK};
    };

    // A request of GetFrontStackEntryValue(): the identifier of the front stack entry, the size of the stack at the
    // time of the request and whether the caller asked for the setter data of the entry.
    struct FrontValueRequest
    {
        std::string identifier;
        size_t stackSize{0};
        bool receivesSetterData{false};
    };

    // A request of GetFrontStackEntryType(): the identifier of the front stack entry and the size of the stack at the
    // time of the request.
    struct FrontTypeRequest
    {
        std::string identifier;
        size_t stackSize{0};
    };

    // A request of ReplaceInternalNames(): the text of the identifier and whether the handler asked for the
    // restoration of the internal names.
    struct InternalNameReplacementRequest
    {
        std::string text;
        bool restore{false};
    };

    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The values of the stack entries that GetFrontStackEntryValue() reports, keyed by the identifiers of the entry
    // joined with '.'.
    std::map<std::string, FrontValue> frontValues;

    // The message that a failed GetFrontStackEntryValue() writes into the output of the evaluation, or an empty
    // string for a failure without a message.
    std::string frontValueMessage;

    // The types of the stack entries that GetFrontStackEntryType() reports, keyed by the identifiers of the entry
    // joined with '.'.
    std::map<std::string, FrontType> frontTypes;

    // The message that a failed GetFrontStackEntryType() writes into the output of the evaluation, or an empty string
    // for a failure without a message.
    std::string frontTypeMessage;

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The requests of GetFrontStackEntryValue(), in call order.
    std::vector<FrontValueRequest> frontValueRequests;

    // The requests of GetFrontStackEntryType(), in call order.
    std::vector<FrontTypeRequest> frontTypeRequests;

    // The requests of ReplaceInternalNames(), in call order.
    std::vector<InternalNameReplacementRequest> replaceInternalNamesRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the handlers call the stack
// machine helpers that the doubles replace through their free functions.
NamesStub &GetStub();

// Joins the identifiers with '.', which is the key of the values and of the types of the stack entries and of the
// recorded stack machine helper requests.
std::string JoinIdentifiers(const std::vector<std::string> &identifiers);

// Value of a fake debuggee. The name handlers read the exact type of a value (the generic type argument of a generic
// name) through the value type interface and, for a member binding, check the value for a null reference through the
// reference value interface. The value implements both interfaces, and the `support*` flags select the interfaces that
// QueryInterface() reports as supported.
class FakeValue final : public ICorDebugReferenceValue, public ICorDebugValue2
{
  public:

    // Returns the ICorDebugValue interface of the object. The reference value interface derives from the value
    // interface, so the pointer is taken through it.
    [[nodiscard]] ICorDebugValue *AsValue() noexcept
    {
        return static_cast<ICorDebugValue *>(static_cast<ICorDebugReferenceValue *>(this));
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

        if (riid == IID_ICorDebugReferenceValue && supportReferenceValue)
        {
            *ppvObject = static_cast<ICorDebugReferenceValue *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugValue2 && supportValue2)
        {
            *ppvObject = static_cast<ICorDebugValue2 *>(this);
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

    // ICorDebugReferenceValue

    // Counts the request and reports the configured null reference flag of the value.
    HRESULT STDMETHODCALLTYPE IsNull(BOOL *pbNull) override
    {
        ++isNullCalls;

        if (pbNull == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(isNullResult))
        {
            return isNullResult;
        }

        *pbNull = isNull ? TRUE : FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetValue(CORDB_ADDRESS * /*pValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetValue(CORDB_ADDRESS /*value*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Dereference(ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE DereferenceStrong(ICorDebugValue ** /*ppValue*/) override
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

    // Whether the value is a null reference, as reported by IsNull(), and the exact type of the value, as reported by
    // GetExactType(), or nullptr for a value without an exact type.
    bool isNull{false};
    ICorDebugType *pExactType{nullptr};

    // Whether QueryInterface() reports the reference value interface and the value type interface. A test clears the
    // flag to model a value whose null reference check or whose exact type the handler cannot read.
    bool supportReferenceValue{true};
    bool supportValue2{true};

    // Results of the methods that a test can force to fail.
    HRESULT isNullResult{S_OK};
    HRESULT getExactTypeResult{S_OK};

    // The number of IsNull() and GetExactType() calls.
    size_t isNullCalls{0};
    size_t getExactTypeCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace NamesTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_HANDLER_NAMES_TEST_UTIL_H
