// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_PRIMITIVETYPES_CAST_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_PRIMITIVETYPES_CAST_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) of the primitive types cast tests
// (src/debugger/evaluation/primitivetypes/cast.cpp).
//
// The primitive types cast layer converts the primitive values of the debuggee for the expression evaluation: it
// dereferences and unboxes a value to convert it to the array index of an element access, and it converts a source
// value to a destination value, either as an implicit constant expression conversion or as an implicit numeric
// conversion. The layer reads and writes the raw bytes of the values through ICorDebugGenericValue and reads the
// element type of the values through ICorDebugValue, so the double below serves the managed debugging API that the
// layer calls:
// - FakeValue is a primitive value of the debuggee: it reports the configured element type and the configured bytes
//   of the value, so the layer reads the source value of a cast, and it keeps the bytes that the layer writes, so a
//   test checks the element type and the bytes of the destination value. The value also supports the
//   ICorDebugObjectValue interface that the unboxing reports, since the layer unboxes a boxed value before it reads
//   the primitive value.
//
// The reference values and the boxed values that the cast layer dereferences and unboxes are the doubles of the
// evaluation value helper tests (unit-tests/debugger/evaluation/evalhelpers/value_test_util.h), which the cast tests
// reuse: a test points a reference double or a box double at a FakeValue and checks that the layer reads the
// primitive value behind it.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the
// member variables of a double are public, so a test sets up the debuggee directly and checks what the layer
// requested. The doubles keep the reference count of the object, but they are never destroyed by a release of the
// last reference, so a test can keep using them. The interface methods that the layer and the tests do not use
// return E_NOTIMPL.

#include "unit-tests/metadata/metadata_test_util.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace CastTestUtil
{

// Primitive value of a fake debuggee. The layer reads the source value of a cast and writes the destination value
// of a cast through the generic value interface, so the double serves the configured bytes of the value to the
// reader and keeps the bytes that the writer stores. Like the managed debugging API, the generic value methods work
// with the size of the element type of the value in bytes, and the value also serves the unboxed object value of a
// boxed primitive.
class FakeValue final : public ICorDebugGenericValue, public ICorDebugObjectValue
{
  public:

    // Returns the ICorDebugValue interface of the object. Every value interface derives from ICorDebugValue, so the
    // pointer is taken through the generic value interface.
    [[nodiscard]] ICorDebugValue *AsValue() noexcept
    {
        return static_cast<ICorDebugValue *>(static_cast<ICorDebugGenericValue *>(this));
    }

    // Returns the ICorDebugObjectValue interface of the object, which the unboxing of a boxed primitive reports.
    [[nodiscard]] ICorDebugObjectValue *AsObjectValue() noexcept
    {
        return static_cast<ICorDebugObjectValue *>(this);
    }

    // Returns the size of the value of the element type in bytes, or zero for an element type that is not a
    // primitive type of the debuggee.
    [[nodiscard]] static size_t GetElementTypeSize(CorElementType elemType) noexcept
    {
        switch (elemType)
        {
            case ELEMENT_TYPE_BOOLEAN:
            case ELEMENT_TYPE_I1:
            case ELEMENT_TYPE_U1:
                return sizeof(uint8_t);
            case ELEMENT_TYPE_CHAR:
                return sizeof(WCHAR);
            case ELEMENT_TYPE_I2:
            case ELEMENT_TYPE_U2:
                return sizeof(int16_t);
            case ELEMENT_TYPE_I4:
            case ELEMENT_TYPE_U4:
                return sizeof(int32_t);
            case ELEMENT_TYPE_R4:
                return sizeof(float);
            case ELEMENT_TYPE_I8:
            case ELEMENT_TYPE_U8:
                return sizeof(int64_t);
            case ELEMENT_TYPE_R8:
                return sizeof(double);
            default:
                return 0;
        }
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

        if (riid == IID_ICorDebugGenericValue && supportGenericValue)
        {
            *ppvObject = static_cast<ICorDebugGenericValue *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugObjectValue)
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

    // Counts the request and reports the size of the value in bytes.
    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 *pSize) override
    {
        ++getSizeCalls;

        if (pSize == nullptr)
        {
            return E_INVALIDARG;
        }

        *pSize = static_cast<ULONG32>(GetElementTypeSize(elemType));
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

    // Counts the request and copies the configured bytes of the value into the buffer of the caller, the size of the
    // element type in bytes. The bytes that the value does not hold are reported as zero.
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

        const size_t valueSize = GetElementTypeSize(elemType);
        std::fill_n(static_cast<uint8_t *>(pTo), valueSize, uint8_t{0});
        std::copy_n(bytes.cbegin(), std::min(bytes.size(), valueSize), static_cast<uint8_t *>(pTo));
        return S_OK;
    }

    // Counts the request and copies the bytes that the caller writes into the value, the size of the element type in
    // bytes, since the managed debugging API copies the whole value.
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
        bytes.assign(pBytes, pBytes + GetElementTypeSize(elemType));
        return S_OK;
    }

    // ICorDebugObjectValue

    HRESULT STDMETHODCALLTYPE GetClass(ICorDebugClass ** /*ppClass*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFieldValue(ICorDebugClass * /*pClass*/, mdFieldDef /*fieldDef*/,
                                            ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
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

    // The element type of the value, reported by GetType(). The element type also determines the size of the value
    // in bytes that GetValue() and SetValue() copy.
    CorElementType elemType{ELEMENT_TYPE_MAX};

    // The bytes of the value, `GetElementTypeSize(elemType)` bytes long, which GetValue() copies to the caller and
    // SetValue() replaces with the bytes of the caller.
    std::vector<uint8_t> bytes;

    // Whether QueryInterface() reports the ICorDebugGenericValue interface. A test clears the flag to model a value
    // that the layer cannot read through the generic value interface.
    bool supportGenericValue{true};

    // Results of the methods that a test can force to fail.
    HRESULT getTypeResult{S_OK};
    HRESULT getValueResult{S_OK};
    HRESULT setValueResult{S_OK};

    // The number of GetType(), GetSize(), GetValue() and SetValue() calls.
    size_t getTypeCalls{0};
    size_t getSizeCalls{0};
    size_t getValueCalls{0};
    size_t setValueCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace CastTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_PRIMITIVETYPES_CAST_TEST_UTIL_H
