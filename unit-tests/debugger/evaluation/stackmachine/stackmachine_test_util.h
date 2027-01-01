// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_STACKMACHINE_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_STACKMACHINE_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the stack machine tests
// (src/debugger/evaluation/stackmachine/stackmachine.cpp).
//
// The stack machine evaluates an expression for the debugger and sets a value of the debuggee from an expression. The
// evaluation runs the expression on the stack machine of the run, resolves the value of the front stack entry with the
// stack machine helper, and reports the value of the result, its real display type name and, for an editable result,
// the setter data of the property. Setting a value runs the expression the same way and converts the value of the
// expression to the type of the destination value: a value of the type of the destination value is copied through the
// generic value interface or, for a class or a string, through the reference value interface; a value of another type
// is converted with the conversion operator of the source type or of the destination type, and the converted value is
// copied to the destination value; two primitive values of different types are converted by the primitive types
// layer, which also converts an integer literal with the constant expression conversion rules.
//
// The run, the stack machine helper, the conversion operator call and the primitive types layer that the stack
// machine calls are replaced by the doubles of stackmachine_test_stub.cpp: they record the calls of the stack machine
// in StackMachineStub and return the results stored there, so a test configures the stack entries that the run leaves,
// the value that the helper reports, the real values of the cast, the results of the conversion operator call and the
// results of the primitive types conversions, and checks which layers the stack machine called, with which arguments
// and in which order. The metadata helpers (MetadataHelpers) are the real ones: the stack machine compares the
// metadata names of two values of a class or of a value type through them, so the names are the real ones.
//
// The stack machine and the doubles of its tests are compiled with the stack machine and the primitive types layer
// names renamed (see unit-tests/CMakeLists.txt), which lets the real stack machine and the doubles of its tests be
// linked into the test executable together with the doubles of the other test suites.
//
// The doubles are created and owned by the tests: the member variables of a double are public, so a test sets up the
// debuggee directly and checks what the stack machine requested. The doubles keep the reference count of the object,
// but they are never destroyed by a release of the last reference, so a test can keep using them. The interface
// methods that the stack machine and the tests do not use return E_NOTIMPL; a method that reports a value that the
// test did not configure fails, the same way as the managed debugging API fails a request that the debuggee cannot
// satisfy.

#include "debugger/evaluation/stackmachine/internal_helpers.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace StackMachineTestUtil
{

using DNCDbg::EvalStackMachine::EvalData;

// The state of the test doubles of the stack machine tests. The doubles of the layers that the stack machine calls
// record the calls of the stack machine here and return the results stored here, so a test configures the results it
// needs and checks which layers the stack machine called, with which arguments and in which order.
struct StackMachineStub
{
    // A stack entry that Run() leaves on the evaluation stack: the value of the entry, its real display type name,
    // and whether the entry is a literal and whether it is editable.
    struct StackEntry
    {
        ICorDebugValue *pValue{nullptr};
        std::string realDisplayTypeName;
        bool literal{false};
        bool editable{false};
    };

    // A request of Run(): the evaluation data of the run, the expression, the number of the stack entries at the time
    // of the request and the output of the evaluation before the request.
    struct RunRequest
    {
        EvalData ed;
        std::string expression;
        size_t stackSize{0};
        std::string outputBefore;
    };

    // The setter data that GetFrontStackEntryValue() reports for the front stack entry: whether the request produces
    // the setter data of a property at all, the value the setter is called on, the type of the property and the setter
    // function of the property (nullptr for a property without a setter).
    struct FrontSetterData
    {
        bool create{false};
        ICorDebugValue *pThisValue{nullptr};
        ICorDebugType *pPropertyType{nullptr};
        ICorDebugFunction *pSetterFunction{nullptr};
    };

    // A request of GetFrontStackEntryValue(): the evaluation data, the number of the stack entries at the time of the
    // request, whether the caller asked for the setter data of the front stack entry and the output of the evaluation
    // before the request.
    struct FrontValueRequest
    {
        EvalData ed;
        size_t stackSize{0};
        bool receivesSetterData{false};
        std::string outputBefore;
    };

    // The real value that GetRealValueWithType() reports for a value: the real value, the element type of the real
    // value and the result that the request can fail with.
    struct RealValue
    {
        ICorDebugValue *pValue{nullptr};
        CorElementType elemType{ELEMENT_TYPE_MAX};
        HRESULT hr{S_OK};
    };

    // A request of GetRealValueWithType(): the value whose real value was requested and whether the caller asked for
    // the element type of the real value.
    struct RealValueRequest
    {
        ICorDebugValue *pValue{nullptr};
        bool receivesElemType{false};
    };

    // A request of CallCastOperator(): the name of the conversion operator, the value whose type declares the
    // operator, the value that reports the type the operator converts to, the value that the operator converts and
    // the evaluation data of the conversion.
    struct CastOperatorRequest
    {
        std::string opName;
        ICorDebugValue *pValue{nullptr};
        ICorDebugValue *pTypeRetValue{nullptr};
        ICorDebugValue *pTypeValue{nullptr};
        EvalData ed;
    };

    // The result of a CallCastOperator() call: the value that the operator reports and the result that the call can
    // fail with.
    struct CastOperatorResult
    {
        ICorDebugValue *pValue{nullptr};
        HRESULT hr{S_OK};
    };

    // A request of the primitive types layer: the source value and the destination value of the conversion.
    struct PrimitiveConversionRequest
    {
        ICorDebugValue *pSrcValue{nullptr};
        ICorDebugValue *pDstValue{nullptr};
    };

    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The result of Run() and the message that it writes into the output of the evaluation when the result fails.
    HRESULT runResult{S_OK};
    std::string runMessage;

    // The stack entries that Run() pushes onto the evaluation stack, in push order: the last entry becomes the front
    // entry of the stack.
    std::vector<StackEntry> runEntries;

    // The result of GetFrontStackEntryValue(), the value that the request reports for the front stack entry, the
    // setter data that the request produces for a property and the message that a failed request writes into the
    // output of the evaluation.
    HRESULT frontValueResult{S_OK};
    std::string frontValueMessage;
    ICorDebugValue *pFrontValue{nullptr};
    FrontSetterData frontSetterData;

    // The real values that GetRealValueWithType() reports, keyed by the requested value. A request for a value without
    // a configured real value fails, the same way as the read of a value that the debuggee cannot read fails.
    std::map<ICorDebugValue *, RealValue> realValues;

    // The results of the CallCastOperator() calls, in call order. A call without a configured result fails, the same
    // way as the search of a conversion operator that the type does not declare fails.
    std::vector<CastOperatorResult> castOperatorResults;

    // The results of the ImplicitCast() and of the ImplicitCastLiteral() calls of the primitive types layer, in call
    // order of each of the two functions. A call without a configured result succeeds, since the double does not
    // convert the value.
    std::vector<HRESULT> implicitCastResults;
    std::vector<HRESULT> implicitCastLiteralResults;

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The requests of Run(), in call order.
    std::vector<RunRequest> runRequests;

    // The requests of GetFrontStackEntryValue(), in call order.
    std::vector<FrontValueRequest> frontValueRequests;

    // The requests of GetRealValueWithType(), in call order.
    std::vector<RealValueRequest> realValueRequests;

    // The requests of CallCastOperator(), in call order.
    std::vector<CastOperatorRequest> castOperatorRequests;

    // The requests of ImplicitCast() and of ImplicitCastLiteral(), in call order of each of the two functions.
    std::vector<PrimitiveConversionRequest> implicitCastRequests;
    std::vector<PrimitiveConversionRequest> implicitCastLiteralRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the stack machine calls the
// layers that the doubles replace through their free functions.
StackMachineStub &GetStub();

// Value of a fake debuggee. The stack machine copies the data of a value through the generic value interface, the
// address of a class or of a string through the reference value interface, and the metadata name of a class or of a
// value type through the value type interface, so the double serves all of those interfaces. The `support*` flags
// select the interfaces that QueryInterface() reports as supported, so a test models a value whose data, address or
// exact type the stack machine cannot read.
class FakeValue final : public ICorDebugValue2, public ICorDebugReferenceValue, public ICorDebugGenericValue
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

        if (riid == IID_ICorDebugGenericValue && supportGenericValue)
        {
            *ppvObject = static_cast<ICorDebugGenericValue *>(this);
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

    // Counts the request and reports the size of the configured bytes of the value.
    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 *pSize) override
    {
        ++getSizeCalls;

        if (pSize == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getSizeResult))
        {
            return getSizeResult;
        }

        *pSize = static_cast<ULONG32>(bytes.size());
        return S_OK;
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

    // Counts the request and reports the configured address of the reference.
    HRESULT STDMETHODCALLTYPE GetValue(CORDB_ADDRESS *pValue) override
    {
        ++getReferenceValueCalls;

        if (pValue == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getReferenceValueResult))
        {
            return getReferenceValueResult;
        }

        *pValue = address;
        return S_OK;
    }

    // Counts the request and replaces the address of the reference with the address of the caller.
    HRESULT STDMETHODCALLTYPE SetValue(CORDB_ADDRESS value) override
    {
        ++setReferenceValueCalls;

        if (FAILED(setReferenceValueResult))
        {
            return setReferenceValueResult;
        }

        address = value;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Dereference(ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE DereferenceStrong(ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsNull(BOOL * /*pbNull*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugGenericValue

    // Counts the request and copies the configured bytes of the value into the buffer of the caller, since the
    // managed debugging API copies the whole value.
    HRESULT STDMETHODCALLTYPE GetValue(void *pTo) override
    {
        ++getValueCalls;

        if (pTo == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getValueResult))
        {
            return getValueResult;
        }

        std::copy(bytes.cbegin(), bytes.cend(), static_cast<uint8_t *>(pTo));
        return S_OK;
    }

    // Counts the request and replaces the configured bytes of the value with the bytes that the caller writes, since
    // the managed debugging API copies the whole value.
    HRESULT STDMETHODCALLTYPE SetValue(void *pFrom) override
    {
        ++setValueCalls;

        if (pFrom == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(setValueResult))
        {
            return setValueResult;
        }

        const auto *pBytes = static_cast<const uint8_t *>(pFrom);
        bytes.assign(pBytes, pBytes + bytes.size());
        return S_OK;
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

    // The bytes of the value, whose size GetSize() reports and which the generic GetValue() and SetValue() copy.
    std::vector<uint8_t> bytes;

    // The address of the reference, as reported by the reference GetValue() and replaced by the reference SetValue().
    CORDB_ADDRESS address{0};

    // The exact type of the value, as reported by GetExactType(), or nullptr for a value without an exact type.
    ICorDebugType *pExactType{nullptr};

    // Whether QueryInterface() reports the reference value interface, the generic value interface and the value type
    // interface. A test clears a flag to model a value whose address, data or exact type the stack machine cannot
    // read.
    bool supportReferenceValue{true};
    bool supportGenericValue{true};
    bool supportValue2{true};

    // Results of the methods that a test can force to fail.
    HRESULT getSizeResult{S_OK};
    HRESULT getValueResult{S_OK};
    HRESULT setValueResult{S_OK};
    HRESULT getReferenceValueResult{S_OK};
    HRESULT setReferenceValueResult{S_OK};
    HRESULT getExactTypeResult{S_OK};

    // The number of GetSize(), generic GetValue() and SetValue(), reference GetValue() and SetValue() and
    // GetExactType() calls.
    size_t getSizeCalls{0};
    size_t getValueCalls{0};
    size_t setValueCalls{0};
    size_t getReferenceValueCalls{0};
    size_t setReferenceValueCalls{0};
    size_t getExactTypeCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace StackMachineTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_STACKMACHINE_TEST_UTIL_H
