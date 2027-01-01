// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_VALUE_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_VALUE_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the evaluation value helper tests
// (src/debugger/evaluation/evalhelpers/value.cpp).
//
// The evaluation value helpers work on the values of the debuggee: they follow the references and unbox the boxed
// values, read the `value` and `hasValue` fields of System.Nullable<T>, read the `Value` property of a dictionary
// item, read the element of an array and check whether a value or a type is an enumeration. The doubles below serve
// the values of a fake debuggee to the helpers, so a test builds the value graph it needs:
// - FakeReferenceValue is a reference value: it reports whether the reference is null and the value it refers to;
// - FakeBoxValue is a boxed value: it reports the object value that the box holds;
// - FakeObjectValue is an object value: it reports the exact type of the value and the values of its fields;
// - FakeGenericValue is a generic value: it reports the size and the raw bytes of the value;
// - FakeArrayValue is an array value: it reports the rank of the array and the element at the given indexes.
//
// The helpers also call the system types layer, which reports the class of System.Enum, and the walkers, which offer
// the members of a value. The doubles of value_test_stub.cpp replace those layers: they record the calls of the
// helpers in ValueStub and return the results stored there, so a test configures the results it needs and checks
// which layers the helpers called, with which arguments and in which order.
//
// The types, the classes and the modules of the debuggee, together with the metadata of the modules, are served by
// the doubles of unit-tests/metadata/helpers_test_util.h and unit-tests/metadata/metadata_test_util.h, which the other
// test suites share.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the member
// variables of a double are public, so a test sets up the debuggee directly and checks what the helpers requested.
// The doubles keep the reference count of the object, but they are never destroyed by a release of the last
// reference, so a test can keep using them. The interface methods that the helpers do not use return E_NOTIMPL; a
// method that reports a value that the test did not configure fails, the same way as the managed debugging API fails
// a request that the debuggee cannot satisfy.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "types/types.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace ValueTestUtil
{

// The state of the test doubles of the evaluation value helper tests. The doubles of the system types layer and the
// walkers record the calls of the helpers here and return the results stored here, so a test configures the results
// it needs and checks which layers the helpers called, with which arguments and in which order.
struct ValueStub
{
    // A member that Walkers::WalkMembers() offers to the callback of a helper.
    struct FakeMember
    {
        // The name of the member, as the walker reports it.
        std::string name;

        // Whether the member is a static member of the type. Like the real walker, the double offers static members
        // and instance members through the same callback.
        bool isStatic{false};

        // The type that declares the member, reported to the callback, or nullptr for a member without a type.
        ICorDebugType *pDeclaringType{nullptr};

        // The value that the getValue callback of the member reports, or nullptr for a member without a value.
        ICorDebugValue *pValue{nullptr};

        // Result of the getValue callback of the member that a test can force to fail.
        HRESULT getValueResult{S_OK};
    };

    // A walk of the members of a value: the value, the thread, the frame level, the setter data request and the
    // format specifier of the walk, and the number of members that the callback was offered and of the getValue
    // calls that the callback made.
    struct WalkMembersCall
    {
        ICorDebugValue *pInputValue{nullptr};
        ICorDebugThread *pThread{nullptr};
        DNCDbg::FrameLevel frameLevel{0};
        bool provideSetterData{false};
        DNCDbg::FormatSpecifier specifier{DNCDbg::FormatSpecifier::None};
        size_t callbackCalls{0};
        size_t getValueCalls{0};
    };

    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The class that SystemTypes::GetClass() reports, or nullptr for a class lookup that fails. The enumeration
    // check compares the base type of a type with the module base address and the type definition token of this
    // class.
    ICorDebugClass *pClass{nullptr};

    // Result of SystemTypes::GetClass() that a test can force to fail.
    HRESULT getClassResult{S_OK};

    // The members that Walkers::WalkMembers() offers to the callback, in the order the walk visits them.
    std::vector<FakeMember> members;

    // Result of Walkers::WalkMembers(), reported before the first member is offered.
    HRESULT walkMembersResult{S_OK};

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The system types whose class the helpers requested, in call order.
    std::vector<DNCDbg::SystemTypes::SystemType> getClassRequests;

    // The walks of the walkers layer, in call order.
    std::vector<WalkMembersCall> walkMembersCalls;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the helpers call the layers
// that the doubles replace through their free functions.
ValueStub &GetStub();

// Reference value of a fake debuggee. The value helpers follow a reference to the value it refers to, so the double
// reports whether the reference is null and the value it refers to, and records the calls.
class FakeReferenceValue final : public ICorDebugReferenceValue
{
  public:

    // Returns the ICorDebugValue interface of the object. Every value interface derives from ICorDebugValue, so the
    // pointer is taken through the reference value interface.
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

        if (riid == IID_ICorDebugReferenceValue)
        {
            *ppvObject = static_cast<ICorDebugReferenceValue *>(this);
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

    // Counts the request and reports the configured null state of the reference.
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

        *pbNull = isNull;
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

    // Counts the request and reports the configured value. A reference without a configured value reports a null
    // value, the same way as a reference that the debuggee cannot dereference.
    HRESULT STDMETHODCALLTYPE Dereference(ICorDebugValue **ppValue) override
    {
        ++dereferenceCalls;

        if (ppValue == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppValue = nullptr;
        if (FAILED(dereferenceResult))
        {
            return dereferenceResult;
        }

        if (pDereferencedValue != nullptr)
        {
            pDereferencedValue->AddRef();
            *ppValue = pDereferencedValue;
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DereferenceStrong(ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    // Whether the reference is null, as reported by IsNull().
    BOOL isNull{FALSE};

    // The value that Dereference() reports, or nullptr for a reference that reports a null value.
    ICorDebugValue *pDereferencedValue{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT isNullResult{S_OK};
    HRESULT dereferenceResult{S_OK};

    // The number of IsNull() and Dereference() calls.
    size_t isNullCalls{0};
    size_t dereferenceCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Boxed value of a fake debuggee. The value helpers unbox a boxed value to the object value that it holds, so the
// double reports the configured object value and records the calls.
class FakeBoxValue final : public ICorDebugBoxValue
{
  public:

    // Returns the ICorDebugValue interface of the object. Every value interface derives from ICorDebugValue, so the
    // pointer is taken through the box value interface.
    [[nodiscard]] ICorDebugValue *AsValue() noexcept
    {
        return static_cast<ICorDebugValue *>(static_cast<ICorDebugBoxValue *>(this));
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

        if (riid == IID_ICorDebugBoxValue)
        {
            *ppvObject = static_cast<ICorDebugBoxValue *>(this);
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

    // ICorDebugHeapValue

    HRESULT STDMETHODCALLTYPE IsValid(BOOL * /*pbValid*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateRelocBreakpoint(ICorDebugValueBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugBoxValue

    // Counts the request and reports the configured object value. A box without a configured object value reports a
    // null object value, the same way as a boxed value that the debuggee cannot unbox.
    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugObjectValue **ppObject) override
    {
        ++getObjectCalls;

        if (ppObject == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppObject = nullptr;
        if (FAILED(getObjectResult))
        {
            return getObjectResult;
        }

        if (pObjectValue != nullptr)
        {
            pObjectValue->AddRef();
            *ppObject = pObjectValue;
        }

        return S_OK;
    }

    // The object value that GetObject() reports, or nullptr for a box that reports a null object value.
    ICorDebugObjectValue *pObjectValue{nullptr};

    // Result of GetObject() that a test can force to fail.
    HRESULT getObjectResult{S_OK};

    // The number of GetObject() calls.
    size_t getObjectCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Generic value of a fake debuggee. The value helpers read the raw bytes of the `hasValue` field of
// System.Nullable<T> through the generic value interface, so the double reports the configured size and the
// configured bytes of the value.
class FakeGenericValue final : public ICorDebugGenericValue
{
  public:

    // Returns the ICorDebugValue interface of the object. Every value interface derives from ICorDebugValue, so the
    // pointer is taken through the generic value interface.
    [[nodiscard]] ICorDebugValue *AsValue() noexcept
    {
        return static_cast<ICorDebugValue *>(static_cast<ICorDebugGenericValue *>(this));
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

        if (riid == IID_ICorDebugGenericValue)
        {
            *ppvObject = static_cast<ICorDebugGenericValue *>(this);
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

    // Counts the request and reports the configured size of the value.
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

        *pSize = size;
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

    // ICorDebugGenericValue

    // Counts the request and copies the configured bytes of the value into the buffer of the caller. The bytes that
    // the value does not hold are reported as zero.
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

        std::fill_n(static_cast<uint8_t *>(pTo), size, uint8_t{0});
        std::copy_n(bytes.cbegin(), std::min<size_t>(bytes.size(), size), static_cast<uint8_t *>(pTo));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetValue(void * /*pFrom*/) override
    {
        return E_NOTIMPL;
    }

    // The size of the value, as reported by GetSize(), and the bytes of the value, as copied by GetValue().
    uint32_t size{0};
    std::vector<uint8_t> bytes;

    // Results of the methods that a test can force to fail.
    HRESULT getSizeResult{S_OK};
    HRESULT getValueResult{S_OK};

    // The number of GetSize() and GetValue() calls.
    size_t getSizeCalls{0};
    size_t getValueCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Object value of a fake debuggee. The value helpers unbox a value to the object value, read the exact type of the
// value through the value type interface and the values of the fields of System.Nullable<T> through the object value
// interface, so the double serves the exact type and the field values that the test configured and records the
// requests.
class FakeObjectValue final : public ICorDebugObjectValue, public ICorDebugValue2
{
  public:

    // A request of GetFieldValue(): the type definition token of the class of the object and the token of the field.
    struct FieldValueRequest
    {
        mdTypeDef classToken{mdTypeDefNil};
        mdFieldDef fieldDef{mdFieldDefNil};
    };

    // Returns the ICorDebugValue interface of the object. Every value interface derives from ICorDebugValue, so the
    // pointer is taken through the object value interface.
    [[nodiscard]] ICorDebugValue *AsValue() noexcept
    {
        return static_cast<ICorDebugValue *>(static_cast<ICorDebugObjectValue *>(this));
    }

    // Returns the ICorDebugObjectValue interface of the object, which the unboxing of a boxed value reports.
    [[nodiscard]] ICorDebugObjectValue *AsObjectValue() noexcept
    {
        return static_cast<ICorDebugObjectValue *>(this);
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
            // The request for the value interface is counted, since the code under test takes the value interface of
            // an object value through QueryInterface() only.
            if (riid == IID_ICorDebugValue)
            {
                ++valueInterfaceCalls;
            }

            *ppvObject = AsValue();
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugValue2 && supportValue2)
        {
            *ppvObject = static_cast<ICorDebugValue2 *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugObjectValue && supportObjectValue)
        {
            *ppvObject = AsObjectValue();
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

    // ICorDebugObjectValue

    HRESULT STDMETHODCALLTYPE GetClass(ICorDebugClass ** /*ppClass*/) override
    {
        return E_NOTIMPL;
    }

    // Counts the request and reports the configured value of the field of the class of the object. The class token
    // is read from the class double that the caller passes, so a test checks the class of the requested field as
    // well.
    HRESULT STDMETHODCALLTYPE GetFieldValue(ICorDebugClass *pClass, mdFieldDef fieldDef,
                                            ICorDebugValue **ppValue) override
    {
        mdTypeDef classToken = mdTypeDefNil;
        if (pClass != nullptr)
        {
            const HRESULT hr = pClass->GetToken(&classToken);
            if (FAILED(hr))
            {
                return hr;
            }
        }

        getFieldValueRequests.push_back(FieldValueRequest{classToken, fieldDef});

        if (FAILED(getFieldValueResult))
        {
            return getFieldValueResult;
        }

        if (ppValue == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppValue = nullptr;
        const auto findIt = fieldValues.find({classToken, fieldDef});
        if (findIt == fieldValues.cend() || findIt->second == nullptr)
        {
            return E_FAIL;
        }

        findIt->second->AddRef();
        *ppValue = findIt->second;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetVirtualMethod(mdMemberRef /*memberRef*/, ICorDebugFunction ** /*ppFunction*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetContext(ICorDebugContext ** /*ppContext*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsValueClass(BOOL * /*pbIsValueClass*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetManagedCopy(IUnknown ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetFromManagedCopy(IUnknown * /*pObject*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugValue2

    // Counts the request and reports the configured exact type of the value.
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

    // The exact type of the value, reported by GetExactType(), or nullptr for a value without an exact type.
    ICorDebugType *pExactType{nullptr};

    // The values of the fields of the object, keyed by the type definition token of the class of the object and the
    // token of the field. The values are owned by the test.
    std::map<std::pair<mdTypeDef, mdFieldDef>, ICorDebugValue *> fieldValues;

    // The interfaces that QueryInterface() reports as supported.
    bool supportValue2{true};
    bool supportObjectValue{true};

    // Results of the methods that a test can force to fail.
    HRESULT getExactTypeResult{S_OK};
    HRESULT getFieldValueResult{S_OK};

    // The number of GetExactType() calls and the requests of GetFieldValue(), in call order.
    size_t getExactTypeCalls{0};
    std::vector<FieldValueRequest> getFieldValueRequests;

    // The number of QueryInterface() requests for the value interface of the object value.
    size_t valueInterfaceCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Array value of a fake debuggee. The element access of the value helpers reads the rank of the array and the
// element at the given indexes through the array value interface, so the double reports the configured rank and the
// configured element value and records the requests.
class FakeArrayValue final : public ICorDebugArrayValue
{
  public:

    // A request of GetElement(): the indexes of the element of the request. The number of indexes is the rank of
    // the array, which the caller passes to the call.
    struct ElementRequest
    {
        std::vector<uint32_t> indexes;
    };

    // Returns the ICorDebugValue interface of the object. Every value interface derives from ICorDebugValue, so the
    // pointer is taken through the array value interface.
    [[nodiscard]] ICorDebugValue *AsValue() noexcept
    {
        return static_cast<ICorDebugValue *>(static_cast<ICorDebugArrayValue *>(this));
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

        if (riid == IID_ICorDebugArrayValue)
        {
            *ppvObject = static_cast<ICorDebugArrayValue *>(this);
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

    // ICorDebugHeapValue

    HRESULT STDMETHODCALLTYPE IsValid(BOOL * /*pbValid*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateRelocBreakpoint(ICorDebugValueBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugArrayValue

    HRESULT STDMETHODCALLTYPE GetElementType(CorElementType * /*pType*/) override
    {
        return E_NOTIMPL;
    }

    // Counts the request and reports the configured rank of the array.
    HRESULT STDMETHODCALLTYPE GetRank(ULONG32 *pnRank) override
    {
        ++getRankCalls;

        if (pnRank == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getRankResult))
        {
            return getRankResult;
        }

        *pnRank = rank;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCount(ULONG32 * /*pnCount*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetDimensions(ULONG32 /*cdim*/, ULONG32 * /*dims*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE HasBaseIndicies(BOOL * /*pbHasBaseIndicies*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetBaseIndicies(ULONG32 /*cdim*/, ULONG32 * /*indices*/) override
    {
        return E_NOTIMPL;
    }

    // Counts the request and reports the configured element value. An array without a configured element value
    // fails the request, the same way as an index that the debuggee cannot resolve.
    HRESULT STDMETHODCALLTYPE GetElement(ULONG32 cdim, ULONG32 *indices, ICorDebugValue **ppValue) override
    {
        ElementRequest request;
        if (indices != nullptr)
        {
            request.indexes.assign(indices, indices + cdim);
        }
        getElementRequests.push_back(std::move(request));

        if (FAILED(getElementResult))
        {
            return getElementResult;
        }

        if (ppValue == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppValue = nullptr;
        if (pElementValue == nullptr)
        {
            return E_FAIL;
        }

        pElementValue->AddRef();
        *ppValue = pElementValue;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetElementAtPosition(ULONG32 /*nPosition*/, ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    // The rank of the array, as reported by GetRank().
    ULONG32 rank{0};

    // The element that GetElement() reports, or nullptr for an array without an element value.
    ICorDebugValue *pElementValue{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getRankResult{S_OK};
    HRESULT getElementResult{S_OK};

    // The number of GetRank() calls and the requests of GetElement(), in call order.
    size_t getRankCalls{0};
    std::vector<ElementRequest> getElementRequests;

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace ValueTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_VALUE_TEST_UTIL_H
