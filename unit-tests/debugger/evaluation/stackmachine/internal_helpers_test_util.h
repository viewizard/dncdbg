// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_INTERNAL_HELPERS_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_INTERNAL_HELPERS_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the stack machine helper tests
// (src/debugger/evaluation/stackmachine/internal_helpers.cpp).
//
// The stack machine evaluates an expression by keeping the operands on the evaluation stack and letting the handler of
// every syntax kind consume them. The stack machine helpers that the handlers share resolve the front stack entry
// into a value or into a type, read the element type and the metadata name of an argument value, dereference and
// unbox a value to its real value, call a conversion operator of a value, and replace and restore the internal names
// of an expression.
//
// The eval resolver, the evaluation debug info helpers, the evaluation exec helpers, the evaluation value helpers and
// the walkers that the helpers call are replaced by the doubles of internal_helpers_test_stub.cpp: they record the
// calls of the helpers in StackMachineHelpersStub and return the results stored there, so a test configures the results
// of the resolution of an identifier list, the imports and aliases of the current frame, the dereferenced values, the
// methods that the walks offer and the results of the calls, and checks which layers the helpers called, with which
// arguments and in which order.
//
// The types, the functions and the threads of the debuggee are served by the doubles of
// unit-tests/metadata/helpers_test_util.h, which the other test suites share. The metadata helpers (MetadataHelpers)
// are the real ones: the metadata names of the types are resolved through them, so the tests check the real names.
// The internal name replacement needs no doubles, since the tests call the real helper.
//
// The helpers and the doubles of their tests are compiled with the eval resolver, the evaluation debug info helpers,
// the evaluation exec helpers, the evaluation value helpers, the walkers and the stack machine renamed (see
// unit-tests/CMakeLists.txt), which lets the real helpers and the doubles of their tests be linked into the test
// executable together with the doubles of the other test suites.
//
// The doubles are created and owned by the tests: the member variables of a double are public, so a test sets up the
// debuggee directly and checks what the helpers requested. The doubles keep the reference count of the object, but
// they are never destroyed by a release of the last reference, so a test can keep using them. The interface methods
// that the helpers and the tests do not use return E_NOTIMPL; a method that reports a value that the test did not
// configure fails, the same way as the managed debugging API fails a request that the debuggee cannot satisfy.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "debugger/evaluation/walkers/types.h"
#include "debuginfo/pdb.h"
#include "metadata/sigparse.h"
#include "types/types.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace StackMachineHelpersTestUtil
{

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::SigElementType;
using DNCDbg::Walkers::SetterData;

// The state of the test doubles of the stack machine helper tests. The doubles of the layers that the helpers call
// record the calls of the helpers here and return the results stored here, so a test configures the results it
// needs and checks which layers the helpers called, with which arguments and in which order.
struct StackMachineHelpersStub
{
    // The result of one ResolveIdentifiers() call: the value that the call reports, the real display type name and the
    // type of the resolved name, the setter function of the setter data that the call reports for a property, and the
    // result that the call can fail with.
    struct Resolution
    {
        ICorDebugValue *pValue{nullptr};
        std::string realDisplayTypeName;
        ICorDebugType *pType{nullptr};
        ICorDebugFunction *pSetterFunction{nullptr};
        HRESULT hr{S_OK};
    };

    // The value that DereferenceAndUnboxValue() reports for a value and the result that the request can fail with.
    struct Dereference
    {
        ICorDebugValue *pValue{nullptr};
        HRESULT hr{S_OK};
    };

    // A method that WalkMethods() offers to the callback: whether the method is static, its metadata name, the
    // arguments and the return type of its signature, the number of its generic parameters and the function that the
    // getFunction callback reports.
    struct Method
    {
        bool isStatic{true};
        std::string methodName;
        std::vector<SigElementType> methodArgs;
        SigElementType returnElementType;
        uint32_t genericParamCount{0};
        ICorDebugFunction *pFunction{nullptr};
    };

    // A request of ResolveIdentifiers(): the thread, the frame level and the format specifier of the evaluation, the
    // value that the identifiers are resolved against, the setter data of the stack entry, the identifiers, and
    // whether the caller asked for the value, for the real display type name, for the setter data and for the type.
    struct ResolveRequest
    {
        ICorDebugThread *pThread{nullptr};
        FrameLevel frameLevel;
        FormatSpecifier specifier{FormatSpecifier::None};
        ICorDebugValue *pForcedThisValue{nullptr};
        const SetterData *pInputSetterData{nullptr};
        std::vector<std::string> identifiers;
        bool receivesValue{false};
        bool receivesRealDisplayTypeName{false};
        bool receivesSetterData{false};
        bool receivesType{false};
    };

    // A request of GetImportsAndAliases(): the thread and the frame level whose imports and aliases were requested.
    struct ImportsRequest
    {
        ICorDebugThread *pThread{nullptr};
        FrameLevel frameLevel;
    };

    // A request of DereferenceAndUnboxValue(): the value whose real value was requested and whether the caller asked
    // for the null reference flag.
    struct DereferenceRequest
    {
        ICorDebugValue *pValue{nullptr};
        bool receivesIsNull{false};
    };

    // A request of CallFunction(): the thread, the function, the argument type, whether the caller passed the generic
    // type arguments of the method, the argument values and the format specifier of the evaluation.
    struct CallFunctionRequest
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugFunction *pFunction{nullptr};
        ICorDebugType *pArgType{nullptr};
        bool hasMethodGenericTypes{false};
        std::vector<ICorDebugValue *> argValues;
        uint32_t argsValueCount{0};
        FormatSpecifier specifier{FormatSpecifier::None};
    };

    // A request of WalkMethods(): the walked value, whether the walk follows the base types, and the number of
    // methods that the callback was offered and the number of getFunction calls that it made.
    struct WalkMethodsRequest
    {
        ICorDebugValue *pInputValue{nullptr};
        bool walkBaseType{false};
        size_t callbackCalls{0};
        size_t getFunctionCalls{0};
    };

    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The results of the ResolveIdentifiers() calls, in call order: the call with the index N reports the result with
    // the index N, and a call without a configured result fails, the same way as the resolver fails a name that the
    // debuggee does not declare.
    std::vector<Resolution> resolutions;

    // The imports and the aliases that GetImportsAndAliases() reports for the current frame.
    DNCDbg::PDB::ImportsAndAliases imports;

    // The values that DereferenceAndUnboxValue() reports for a value, keyed by the requested value. A request for a
    // value without a configured dereference fails, the same way as the walk of a value that the debuggee cannot read
    // fails.
    std::map<ICorDebugValue *, Dereference> dereferences;

    // The methods that WalkMethods() offers to the callback, in walk order, and the result that the walk can fail
    // with.
    std::vector<Method> methods;
    HRESULT walkMethodsResult{S_OK};

    // The value that CallFunction() reports and the result that the call can fail with.
    ICorDebugValue *pCallResult{nullptr};
    HRESULT callFunctionResult{S_OK};

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The requests of ResolveIdentifiers(), in call order.
    std::vector<ResolveRequest> resolveRequests;

    // The requests of GetImportsAndAliases(), in call order.
    std::vector<ImportsRequest> importsRequests;

    // The requests of DereferenceAndUnboxValue(), in call order.
    std::vector<DereferenceRequest> dereferenceRequests;

    // The requests of CallFunction(), in call order.
    std::vector<CallFunctionRequest> callFunctionRequests;

    // The requests of WalkMethods(), in call order.
    std::vector<WalkMethodsRequest> walkMethodsRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the helpers call the layers
// that the doubles replace through their free functions.
StackMachineHelpersStub &GetStub();

// Value of a fake debuggee. The stack machine helpers read the element type of a value and, for a value that has a
// metadata name, the exact type of the value through the value type interface, so the double reports the configured
// element type and the configured exact type and records the requests.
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

    // Whether QueryInterface() reports the value type interface. A test clears the flag to model a value whose exact
    // type the helper cannot read.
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

} // namespace StackMachineHelpersTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_INTERNAL_HELPERS_TEST_UTIL_H
