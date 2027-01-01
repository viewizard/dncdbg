// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_PRIMITIVETYPES_TYPES_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_PRIMITIVETYPES_TYPES_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) of the primitive types tests
// (src/debugger/evaluation/primitivetypes/types.cpp).
//
// The primitive types layer is the bridge between the primitive values of the debuggee and the primitive values of
// the expression evaluation: it reads the element type and the raw bytes of a value of the debuggee through
// ICorDebugValue and ICorDebugGenericValue, and it creates a value of the debuggee of a requested element type through
// the eval object of the thread, whose raw bytes the layer writes through ICorDebugGenericValue::SetValue(). The
// doubles below serve the debuggee and the managed debugging API that the layer calls:
// - FakeValue is a primitive value of the debuggee: it reports the configured element type and the configured bytes
//   of the value, so the layer reads a value of the debuggee, and it keeps the bytes that the layer writes, so a test
//   checks the element type and the bytes of the value that the layer created;
// - FakeEval is the eval object of the thread: it creates the value of the requested element type and records the
//   value creation requests;
// - FakeThread is the managed thread of the debuggee: it reports the eval object of the thread.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the member
// variables of a double are public, so a test sets up the debuggee directly and checks what the layer requested. The
// doubles keep the reference count of the object, but they are never destroyed by a release of the last reference, so
// a test can keep using them. The interface methods that the layer and the tests do not use return E_NOTIMPL.

#include "unit-tests/metadata/metadata_test_util.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace TypesTestUtil
{

using MetadataTestUtil::unknownIid;

// Primitive value of a fake debuggee. The layer reads a value of the debuggee and writes the value that it creates
// through the generic value interface, so the double serves the configured bytes of the value to the reader and keeps
// the bytes that the writer stores. Like the managed debugging API, the generic value methods work with the size of
// the element type of the value in bytes.
class FakeValue final : public ICorDebugGenericValue
{
  public:

    // Returns the ICorDebugValue interface of the object. Every value interface derives from ICorDebugValue, so the
    // pointer is taken through the generic value interface.
    [[nodiscard]] ICorDebugValue *AsValue() noexcept
    {
        return static_cast<ICorDebugValue *>(static_cast<ICorDebugGenericValue *>(this));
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

        if (riid == unknownIid || riid == IID_ICorDebugValue)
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

    // The element type of the value, reported by GetType(). The element type also determines the size of the value
    // in bytes that GetValue() and SetValue() copy.
    CorElementType elemType{ELEMENT_TYPE_MAX};

    // The bytes of the value, `GetElementTypeSize(elemType)` bytes long, which GetValue() copies to the caller and
    // SetValue() replaces with the bytes of the caller.
    std::vector<uint8_t> bytes;

    // Whether QueryInterface() reports the ICorDebugGenericValue interface. A test clears the flag to model a value
    // that the layer cannot read or write through the generic value interface.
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

// Eval object of a fake debuggee. The layer creates the value that it reports through the eval object of the thread,
// so the double records the value creation requests and reports the configured value, whose element type becomes the
// element type of the request, the same way as the managed debugging API reports the type of the value that it
// creates.
class FakeEval final : public ICorDebugEval
{
  public:

    // A request of ICorDebugEval::CreateValue().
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

        if (riid == unknownIid || riid == IID_ICorDebugEval)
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

    // Records the request and reports the configured value with the element type of the request. The value starts
    // without content, since the layer stores the value that it creates through SetValue().
    HRESULT STDMETHODCALLTYPE CreateValue(CorElementType elementType, ICorDebugClass *pElementClass,
                                          ICorDebugValue **ppValue) override
    {
        createValueRequests.push_back(CreateValueRequest{elementType, pElementClass});

        if (ppValue == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppValue = nullptr;
        if (FAILED(createValueResult))
        {
            return createValueResult;
        }

        if (pCreatedValue == nullptr)
        {
            return E_FAIL;
        }

        pCreatedValue->elemType = elementType;
        pCreatedValue->bytes.clear();

        pCreatedValue->AddRef();
        *ppValue = pCreatedValue->AsValue();
        return S_OK;
    }

    // The value that CreateValue() reports, or nullptr for an eval that cannot create a value.
    FakeValue *pCreatedValue{nullptr};

    // Result of CreateValue() that a test can force to fail.
    HRESULT createValueResult{S_OK};

    // The requests of CreateValue(), in call order.
    std::vector<CreateValueRequest> createValueRequests;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of a fake debuggee. The layer creates the eval object of the thread to create a value of the debuggee, so the
// double reports the eval object that the test configured.
class FakeThread final : public ICorDebugThread
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugThread)
        {
            *ppvObject = static_cast<ICorDebugThread *>(this);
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

    // ICorDebugThread

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess ** /*ppProcess*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetID(DWORD * /*pdwThreadId*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetHandle(HTHREAD * /*phThreadHandle*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetAppDomain(ICorDebugAppDomain ** /*ppAppDomain*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetDebugState(CorDebugThreadState /*state*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetDebugState(CorDebugThreadState * /*pState*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetUserState(CorDebugUserState * /*pState*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCurrentException(ICorDebugValue ** /*ppExceptionObject*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ClearCurrentException() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateStepper(ICorDebugStepper ** /*ppStepper*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateChains(ICorDebugChainEnum ** /*ppChains*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetActiveChain(ICorDebugChain ** /*ppChain*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetActiveFrame(ICorDebugFrame ** /*ppFrame*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetRegisterSet(ICorDebugRegisterSet ** /*ppRegisters*/) override
    {
        return E_NOTIMPL;
    }

    // Counts the request and reports the configured eval object of the thread.
    HRESULT STDMETHODCALLTYPE CreateEval(ICorDebugEval **ppEval) override
    {
        ++createEvalCalls;

        if (ppEval == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppEval = nullptr;
        if (FAILED(createEvalResult))
        {
            return createEvalResult;
        }

        if (pEval == nullptr)
        {
            return E_FAIL;
        }

        pEval->AddRef();
        *ppEval = pEval;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    // The eval object of the thread, reported by CreateEval(), or nullptr for a thread that cannot create an eval.
    ICorDebugEval *pEval{nullptr};

    // Result of CreateEval() that a test can force to fail.
    HRESULT createEvalResult{S_OK};

    // The number of CreateEval() calls.
    size_t createEvalCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace TypesTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_PRIMITIVETYPES_TYPES_TEST_UTIL_H
