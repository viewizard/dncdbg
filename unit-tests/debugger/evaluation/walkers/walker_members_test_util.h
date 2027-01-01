// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_WALKERS_WALKER_MEMBERS_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_WALKERS_WALKER_MEMBERS_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the member walker tests
// (src/debugger/evaluation/walkers/walker_members.cpp).
//
// The member walkers walk the members of a value and the static members of a type: they read the members from the
// metadata of the declaring types, read the values of the members through the managed debugging API, and call the
// helpers that dereference the values, create the values of the members and detect the initialization state of the
// classes. The doubles below serve that debuggee to the walkers, so a test builds the value graph it needs:
// - FakeWalkerValue is a value: it reports its element type and its exact type, the values of its fields, the raw
//   bytes of a generic value and the elements of an array value; each interface that the walkers do not follow for
//   every value (ICorDebugValue2, ICorDebugGenericValue, ICorDebugObjectValue and ICorDebugArrayValue) is reported
//   through QueryInterface() when the test enables it;
// - FakeWalkerType is a type: it reports its element type, its class, its base type, its COR_TYPEID and the values
//   of its static fields, and its ICorDebugType2 interface is reported through QueryInterface() when the test
//   enables it.
//
// The types, the classes, the functions, the frame, the thread and the metadata of the modules are served by the
// doubles of unit-tests/metadata/helpers_test_util.h and unit-tests/metadata/metadata_test_util.h, which the other
// test suites share. The memory image of the debuggee, which the walkers read to detect a plain IL image and the
// initialization state of a class, is served by DebugInfoTestUtil::FakeProcess of
// unit-tests/debuginfo/debuginfo_test_util.h.
//
// The helpers that the walkers call are replaced by the doubles of walker_members_test_stub.cpp: they record the
// calls of the walkers in WalkerMembersStub (see below) and return the results stored there, so a test configures
// the results it needs and checks which helpers the walkers called, with which arguments and in which order.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the
// member variables of a double are public, so a test sets up the debuggee directly and checks what the walkers
// requested. The doubles keep the reference count of the object, but they are never destroyed by a release of the
// last reference, so a test can keep using them. The interface methods that the walkers do not use return E_NOTIMPL;
// a method that reports a value that the test did not configure fails, the same way as the managed debugging API
// fails a request that the debuggee cannot satisfy.
//
// The member walker and the doubles of its tests are compiled with the names of the doubled layers renamed (see
// unit-tests/CMakeLists.txt), so this header is included by the renamed translation units of the member walker tests
// only.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "types/types.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace WalkerMembersTestUtil
{

// The state of the test doubles of the member walker tests. The doubles of the helpers that the walkers call record
// the calls here and return the results stored here, so a test configures the results it needs and checks which
// helpers the walkers called, with which arguments and in which order.
struct WalkerMembersStub
{
    // The result of EvalValueHelpers::DereferenceAndUnboxValue() for a value: the result code, whether the walk
    // stopped at a null reference and the value to report, or nullptr to report the input value, which makes the
    // call a pass-through.
    struct DereferenceResult
    {
        HRESULT result{S_OK};
        bool isNull{false};
        ICorDebugValue *pValue{nullptr};
    };

    // The request of GetFrameAt(): the thread and the frame level of the request.
    struct GetFrameAtRequest
    {
        ICorDebugThread *pThread{nullptr};
        DNCDbg::FrameLevel level{};
    };

    // The request of EvalExec::CallStaticConstructor(): the thread, the type and the format specifier of the walk.
    struct CallStaticConstructorRequest
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugType *pType{nullptr};
        DNCDbg::FormatSpecifier specifier{DNCDbg::FormatSpecifier::None};
    };

    // The request of EvalExec::CallFunction(): the function of the call, the type of the declaring class, the
    // arguments of the call and the format specifier of the walk.
    struct CallFunctionRequest
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugFunction *pFunction{nullptr};
        ICorDebugType *pArgType{nullptr};
        std::vector<ICorDebugValue *> argValues;
        DNCDbg::FormatSpecifier specifier{DNCDbg::FormatSpecifier::None};
    };

    // The request of EvalExec::CreateLiteralFieldValue(): the element type and the metadata type name of the
    // constant, and the raw value of the field from the metadata Constant table.
    struct LiteralFieldRequest
    {
        ICorDebugThread *pThread{nullptr};
        CorElementType elemType{ELEMENT_TYPE_MAX};
        std::string metadataTypeName;
        UVCP_CONSTANT pRawValue{nullptr};
        ULONG rawValueLength{0};
    };

    // The request of EvalExec::CreateStaticFieldDefaultValue(): the element type and the metadata type name of
    // the field.
    struct StaticFieldDefaultRequest
    {
        ICorDebugThread *pThread{nullptr};
        CorElementType elemType{ELEMENT_TYPE_MAX};
        std::string metadataTypeName;
    };

    // The request of TypeProxy::GetDebuggerTypeProxyValue(): the thread, the module, the value, the type and the
    // type definition token of the type.
    struct TypeProxyRequest
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugModule *pModule{nullptr};
        ICorDebugValue *pFrontValue{nullptr};
        ICorDebugType *pType{nullptr};
        mdTypeDef currentTypeDef{mdTypeDefNil};
    };

    // The request of PrimitiveTypes::CreateICorValue(): the thread, the element type of the primitive value and
    // the raw bytes of the value, read as a 64-bit integer since the walkers recreate single primitive values
    // only.
    struct PrimitiveValueRequest
    {
        ICorDebugThread *pThread{nullptr};
        CorElementType elemType{ELEMENT_TYPE_MAX};
        uint64_t data{0};
    };

    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The result of EvalValueHelpers::IsEnumeration() for a value and for a type.
    bool isEnumerationValue{false};
    bool isEnumerationType{false};

    // The result of EvalValueHelpers::DereferenceAndUnboxValue() and the results of the individual values: a
    // value without an entry is reported as its own dereferenced and unboxed value.
    HRESULT dereferenceResult{S_OK};
    std::map<ICorDebugValue *, DereferenceResult> dereferenceResults;

    // The results of EvalValueHelpers::GetNullableValue().
    HRESULT getNullableValueResult{S_OK};
    ICorDebugValue *pNullableValue{nullptr};
    bool nullableHasValue{false};

    // The result of GetFrameAt() and the frame that the double reports.
    HRESULT getFrameAtResult{S_OK};
    ICorDebugFrame *pFrame{nullptr};

    // The result of EvalExec::CallStaticConstructor().
    HRESULT callStaticConstructorResult{S_OK};

    // The result of EvalExec::CallFunction() and the value that the double reports.
    HRESULT callFunctionResult{S_OK};
    ICorDebugValue *pCallFunctionValue{nullptr};

    // The result of EvalExec::CreateLiteralFieldValue(), the value that the double reports and the display type
    // name of the value.
    HRESULT literalFieldResult{S_OK};
    ICorDebugValue *pLiteralFieldValue{nullptr};
    std::string literalDisplayTypeName;

    // The result of EvalExec::CreateStaticFieldDefaultValue(), the value that the double reports and the display
    // type name of the value.
    HRESULT staticFieldDefaultResult{S_OK};
    ICorDebugValue *pStaticFieldDefaultValue{nullptr};
    std::string staticFieldDefaultDisplayTypeName;

    // The result of SystemTypes::GetClass() and the class that the double reports.
    HRESULT getSystemClassResult{S_OK};
    ICorDebugClass *pSystemClass{nullptr};

    // The result of TypeProxy::GetDebuggerTypeProxyValue() and the proxy value that the double reports.
    HRESULT getTypeProxyResult{E_FAIL};
    ICorDebugValue *pTypeProxyValue{nullptr};

    // The result of PrimitiveTypes::CreateICorValue() and the value that the double reports.
    HRESULT createPrimitiveValueResult{S_OK};
    ICorDebugValue *pPrimitiveValue{nullptr};

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    std::vector<ICorDebugValue *> isEnumerationValueRequests;
    std::vector<ICorDebugType *> isEnumerationTypeRequests;
    std::vector<ICorDebugValue *> dereferenceRequests;
    std::vector<ICorDebugValue *> getNullableValueRequests;
    std::vector<GetFrameAtRequest> getFrameAtRequests;
    std::vector<CallStaticConstructorRequest> callStaticConstructorRequests;
    std::vector<CallFunctionRequest> callFunctionRequests;
    std::vector<LiteralFieldRequest> literalFieldRequests;
    std::vector<StaticFieldDefaultRequest> staticFieldDefaultRequests;
    std::vector<DNCDbg::SystemTypes::SystemType> getSystemClassRequests;
    std::vector<TypeProxyRequest> typeProxyRequests;
    std::vector<PrimitiveValueRequest> primitiveValueRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the walkers call the helpers
// that the doubles replace through their free functions.
WalkerMembersStub &GetStub();

class FakeWalkerValue;

// The ICorDebugValue2 interface of a fake walker value. The interface serves the exact type of the value.
class FakeWalkerValue2 final : public ICorDebugValue2
{
  public:

    explicit FakeWalkerValue2(FakeWalkerValue *pOwner)
        : m_pOwner(pOwner)
    {
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == MetadataTestUtil::unknownIid || riid == IID_ICorDebugValue2)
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

    // ICorDebugValue2

    HRESULT STDMETHODCALLTYPE GetExactType(ICorDebugType **ppType) override;

    // The owner of the interface, which serves the exact type of the value.
    FakeWalkerValue *m_pOwner;

    // The number of references to the interface.
    ULONG m_refCount{1};
};

// The ICorDebugGenericValue interface of a fake walker value. The interface serves the raw bytes of the value,
// which the walkers read to recreate a value as a primitive one.
class FakeWalkerGenericValue final : public ICorDebugGenericValue
{
  public:

    explicit FakeWalkerGenericValue(FakeWalkerValue *pOwner)
        : m_pOwner(pOwner)
    {
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == MetadataTestUtil::unknownIid || riid == IID_ICorDebugGenericValue)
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

    // ICorDebugGenericValue

    HRESULT STDMETHODCALLTYPE GetValue(void *pTo) override;

    HRESULT STDMETHODCALLTYPE SetValue(void * /*pFrom*/) override
    {
        return E_NOTIMPL;
    }

    // The owner of the interface, which serves the raw bytes of the value.
    FakeWalkerValue *m_pOwner;

    // The number of references to the interface.
    ULONG m_refCount{1};
};

// The ICorDebugObjectValue interface of a fake walker value. The interface serves the values of the fields of the
// object, which the walkers read for the instance members of the object.
class FakeWalkerObjectValue final : public ICorDebugObjectValue
{
  public:

    // A request of GetFieldValue(): the type definition token of the class of the object and the token of the
    // field of the request.
    struct FieldValueRequest
    {
        mdTypeDef classToken{mdTypeDefNil};
        mdFieldDef fieldDef{mdFieldDefNil};
    };

    explicit FakeWalkerObjectValue(FakeWalkerValue *pOwner)
        : m_pOwner(pOwner)
    {
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == MetadataTestUtil::unknownIid || riid == IID_ICorDebugObjectValue)
        {
            *ppvObject = static_cast<ICorDebugObjectValue *>(this);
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

    // Counts the request and reports the configured value of the field of the object. The class token is read
    // from the class double that the caller passes, so a test checks the class of the requested field as well.
    HRESULT STDMETHODCALLTYPE GetFieldValue(ICorDebugClass *pClass, mdFieldDef fieldDef,
                                            ICorDebugValue **ppValue) override;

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

    // The requests of GetFieldValue(), in call order.
    std::vector<FieldValueRequest> getFieldValueRequests;

    // The owner of the interface, which serves the values of the fields of the value.
    FakeWalkerValue *m_pOwner;

    // The number of references to the interface.
    ULONG m_refCount{1};
};

// The ICorDebugArrayValue interface of a fake walker value. The interface serves the rank, the dimensions, the
// base indices and the elements of the array, which the walkers read to offer the elements of an array value.
class FakeWalkerArrayValue final : public ICorDebugArrayValue
{
  public:

    explicit FakeWalkerArrayValue(FakeWalkerValue *pOwner)
        : m_pOwner(pOwner)
    {
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == MetadataTestUtil::unknownIid || riid == IID_ICorDebugArrayValue)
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

    // Reports the configured rank of the array.
    HRESULT STDMETHODCALLTYPE GetRank(ULONG32 *pnRank) override;

    // Reports the configured count of the elements of the array.
    HRESULT STDMETHODCALLTYPE GetCount(ULONG32 *pnCount) override;

    // Copies the configured dimensions of the array into the buffer of the caller.
    HRESULT STDMETHODCALLTYPE GetDimensions(ULONG32 cdim, ULONG32 *dims) override;

    // Reports whether the array has non-zero base indices.
    HRESULT STDMETHODCALLTYPE HasBaseIndicies(BOOL *pbHasBaseIndicies) override;

    // Copies the configured base indices of the array into the buffer of the caller.
    HRESULT STDMETHODCALLTYPE GetBaseIndicies(ULONG32 cdim, ULONG32 *indices) override;

    HRESULT STDMETHODCALLTYPE GetElement(ULONG32 /*cdim*/, ULONG32 * /*indices*/,
                                         ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    // Counts the request and reports the configured element at the given position of the array.
    HRESULT STDMETHODCALLTYPE GetElementAtPosition(ULONG32 nPosition, ICorDebugValue **ppValue) override;

    // The requests of GetElementAtPosition(), in call order.
    std::vector<uint32_t> getElementAtPositionRequests;

    // The owner of the interface, which serves the elements of the value.
    FakeWalkerValue *m_pOwner;

    // The number of references to the interface.
    ULONG m_refCount{1};
};

// Value of a fake debuggee. The value serves its element type, its exact type, the raw bytes of a generic value,
// the values of the fields of an object value and the elements of an array value. The interfaces other than
// ICorDebugValue are reported through QueryInterface() when the test enables them.
class FakeWalkerValue final : public ICorDebugValue
{
  public:

    FakeWalkerValue()
        : value2(this),
          genericValue(this),
          objectValue(this),
          arrayValue(this)
    {
    }

    // The double is not copyable or movable, since the interfaces it reports hold a pointer to it.
    virtual ~FakeWalkerValue() = default;
    FakeWalkerValue(FakeWalkerValue &&) = delete;
    FakeWalkerValue(const FakeWalkerValue &) = delete;
    FakeWalkerValue &operator=(FakeWalkerValue &&) = delete;
    FakeWalkerValue &operator=(const FakeWalkerValue &) = delete;

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == MetadataTestUtil::unknownIid || riid == IID_ICorDebugValue)
        {
            *ppvObject = static_cast<ICorDebugValue *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugValue2 && supportValue2)
        {
            *ppvObject = static_cast<ICorDebugValue2 *>(&value2);
            value2.AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugGenericValue && supportGenericValue)
        {
            *ppvObject = static_cast<ICorDebugGenericValue *>(&genericValue);
            genericValue.AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugObjectValue && supportObjectValue)
        {
            *ppvObject = static_cast<ICorDebugObjectValue *>(&objectValue);
            objectValue.AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugArrayValue && supportArrayValue)
        {
            *ppvObject = static_cast<ICorDebugArrayValue *>(&arrayValue);
            arrayValue.AddRef();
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
    HRESULT STDMETHODCALLTYPE GetType(CorElementType *pType) override;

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

    // The element type, the exact type and the raw bytes of the value, as reported through the interfaces of the
    // value.
    CorElementType elemType{ELEMENT_TYPE_MAX};
    ICorDebugType *pExactType{nullptr};
    uint64_t genericBytes{0};

    // The values of the fields of the object value, keyed by the type definition token of the class of the object
    // and the token of the field. A field without an entry fails the request. The values are owned by the test.
    std::map<std::pair<mdTypeDef, mdFieldDef>, ICorDebugValue *> fieldValues;

    // The rank, the count, the dimensions and the base indices of the array value.
    ULONG32 rank{0};
    ULONG32 count{0};
    std::vector<uint32_t> dimensions;
    bool hasBaseIndices{false};
    std::vector<uint32_t> baseIndices;

    // The elements of the array value, keyed by the position of the element. An element without an entry fails
    // the request. The values are owned by the test.
    std::map<uint32_t, ICorDebugValue *> elements;

    // The interfaces of the value and whether QueryInterface() reports them to the code under test.
    FakeWalkerValue2 value2;
    FakeWalkerGenericValue genericValue;
    FakeWalkerObjectValue objectValue;
    FakeWalkerArrayValue arrayValue;
    bool supportValue2{true};
    bool supportGenericValue{true};
    bool supportObjectValue{true};
    bool supportArrayValue{false};

    // Results of the methods that a test can force to fail.
    HRESULT getTypeResult{S_OK};
    HRESULT getExactTypeResult{S_OK};
    HRESULT getValueResult{S_OK};
    HRESULT getFieldValueResult{S_OK};
    HRESULT getRankResult{S_OK};
    HRESULT getCountResult{S_OK};
    HRESULT hasBaseIndicesResult{S_OK};
    HRESULT getElementAtPositionResult{S_OK};

    // The numbers of the GetType(), GetExactType(), GetValue(), GetFieldValue() and GetElementAtPosition() calls.
    size_t getTypeCalls{0};
    size_t getExactTypeCalls{0};
    size_t getValueCalls{0};
    size_t getFieldValueCalls{0};
    size_t getElementAtPositionCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

class FakeWalkerType;

// The ICorDebugType2 interface of a fake walker type. The interface serves the COR_TYPEID of the type, whose
// first token is the address of the method table of the type.
class FakeWalkerType2 final : public ICorDebugType2
{
  public:

    explicit FakeWalkerType2(FakeWalkerType *pOwner)
        : m_pOwner(pOwner)
    {
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == MetadataTestUtil::unknownIid || riid == IID_ICorDebugType2)
        {
            *ppvObject = static_cast<ICorDebugType2 *>(this);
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

    // ICorDebugType2

    // Counts the request and reports the configured type identifier of the type.
    HRESULT STDMETHODCALLTYPE GetTypeID(COR_TYPEID *pId) override;

    // The owner of the interface, which serves the type identifier of the type.
    FakeWalkerType *m_pOwner;

    // The number of references to the interface.
    ULONG m_refCount{1};
};

// Type of a fake debuggee. The type serves its element type, its class, its base type, its type identifier and the
// values of its static fields. The type identifier is reported through the ICorDebugType2 interface, which
// QueryInterface() returns when the test enables it.
class FakeWalkerType final : public ICorDebugType
{
  public:

    // A request of GetStaticFieldValue(): the token of the field and the frame that the caller passed.
    struct StaticFieldValueRequest
    {
        mdFieldDef fieldDef{mdFieldDefNil};
        ICorDebugFrame *pFrame{nullptr};
    };

    FakeWalkerType()
        : type2(this)
    {
    }

    // The double is not copyable or movable, since the interface it reports holds a pointer to it.
    virtual ~FakeWalkerType() = default;
    FakeWalkerType(FakeWalkerType &&) = delete;
    FakeWalkerType(const FakeWalkerType &) = delete;
    FakeWalkerType &operator=(FakeWalkerType &&) = delete;
    FakeWalkerType &operator=(const FakeWalkerType &) = delete;

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == MetadataTestUtil::unknownIid || riid == IID_ICorDebugType)
        {
            *ppvObject = static_cast<ICorDebugType *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugType2 && supportType2)
        {
            *ppvObject = static_cast<ICorDebugType2 *>(&type2);
            type2.AddRef();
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

    // ICorDebugType

    // Counts the request and reports the configured element type of the type.
    HRESULT STDMETHODCALLTYPE GetType(CorElementType *pType) override;

    // Counts the request and reports the configured class of the type.
    HRESULT STDMETHODCALLTYPE GetClass(ICorDebugClass **ppClass) override;

    HRESULT STDMETHODCALLTYPE EnumerateTypeParameters(ICorDebugTypeEnum ** /*ppTyParEnum*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFirstTypeParameter(ICorDebugType ** /*value*/) override
    {
        return E_NOTIMPL;
    }

    // Reports the configured base type of the type, or a null base type for a type without a base type.
    HRESULT STDMETHODCALLTYPE GetBase(ICorDebugType **ppBase) override;

    // Counts the request and reports the configured value of the static field of the type. A field without an
    // entry fails the request, the same way as a field that the debuggee cannot read fails it.
    HRESULT STDMETHODCALLTYPE GetStaticFieldValue(mdFieldDef fieldDef, ICorDebugFrame *pFrame,
                                                  ICorDebugValue **ppValue) override;

    HRESULT STDMETHODCALLTYPE GetRank(ULONG32 * /*pnRank*/) override
    {
        return E_NOTIMPL;
    }

    // The element type, the class and the base type of the type. The class is served by MetadataTestUtil.
    CorElementType elemType{ELEMENT_TYPE_MAX};
    MetadataTestUtil::FakeClass *pClass{nullptr};
    FakeWalkerType *pBase{nullptr};

    // The type identifier of the type, whose first token is the address of the method table of the type.
    COR_TYPEID typeId{0, 0};

    // The values of the static fields of the type, keyed by the token of the field. A value that is null reports
    // the field as available with a null value. The values are owned by the test.
    std::map<mdFieldDef, ICorDebugValue *> staticFieldValues;

    // The ICorDebugType2 interface of the type and whether QueryInterface() reports it to the code under test.
    FakeWalkerType2 type2;
    bool supportType2{true};

    // Results of the methods that a test can force to fail.
    HRESULT getTypeResult{S_OK};
    HRESULT getClassResult{S_OK};
    HRESULT getBaseResult{S_OK};
    HRESULT getStaticFieldValueResult{S_OK};
    HRESULT getTypeIdResult{S_OK};

    // The requests of GetStaticFieldValue(), in call order.
    std::vector<StaticFieldValueRequest> getStaticFieldValueRequests;

    // The numbers of the GetType(), GetClass(), GetBase() and GetTypeID() calls.
    size_t getTypeCalls{0};
    size_t getClassCalls{0};
    size_t getBaseCalls{0};
    size_t getTypeIdCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

inline HRESULT STDMETHODCALLTYPE FakeWalkerValue2::GetExactType(ICorDebugType **ppType)
{
    ++m_pOwner->getExactTypeCalls;

    if (FAILED(m_pOwner->getExactTypeResult))
    {
        return m_pOwner->getExactTypeResult;
    }

    if (ppType == nullptr)
    {
        return E_INVALIDARG;
    }

    if (m_pOwner->pExactType == nullptr)
    {
        return E_FAIL;
    }

    *ppType = m_pOwner->pExactType;
    m_pOwner->pExactType->AddRef();
    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE FakeWalkerGenericValue::GetValue(void *pTo)
{
    ++m_pOwner->getValueCalls;

    if (FAILED(m_pOwner->getValueResult))
    {
        return m_pOwner->getValueResult;
    }

    if (pTo == nullptr)
    {
        return E_INVALIDARG;
    }

    // The raw bytes of the value are copied as a 64-bit word into the buffer of the caller, so a caller that passes
    // a larger buffer keeps the bytes after the word untouched.
    std::memcpy(pTo, &m_pOwner->genericBytes, sizeof(m_pOwner->genericBytes));
    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE FakeWalkerObjectValue::GetFieldValue(ICorDebugClass *pClass, mdFieldDef fieldDef,
                                                                      ICorDebugValue **ppValue)
{
    ++m_pOwner->getFieldValueCalls;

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

    if (FAILED(m_pOwner->getFieldValueResult))
    {
        return m_pOwner->getFieldValueResult;
    }

    if (ppValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppValue = nullptr;
    const auto findIt = m_pOwner->fieldValues.find({classToken, fieldDef});
    if (findIt == m_pOwner->fieldValues.cend() || findIt->second == nullptr)
    {
        return E_FAIL;
    }

    findIt->second->AddRef();
    *ppValue = findIt->second;
    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE FakeWalkerArrayValue::GetRank(ULONG32 *pnRank)
{
    if (FAILED(m_pOwner->getRankResult))
    {
        return m_pOwner->getRankResult;
    }

    if (pnRank == nullptr)
    {
        return E_INVALIDARG;
    }

    *pnRank = m_pOwner->rank;
    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE FakeWalkerArrayValue::GetCount(ULONG32 *pnCount)
{
    if (FAILED(m_pOwner->getCountResult))
    {
        return m_pOwner->getCountResult;
    }

    if (pnCount == nullptr)
    {
        return E_INVALIDARG;
    }

    *pnCount = m_pOwner->count;
    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE FakeWalkerArrayValue::GetDimensions(ULONG32 cdim, ULONG32 *dims)
{
    if (dims == nullptr && cdim > 0)
    {
        return E_INVALIDARG;
    }

    for (ULONG32 i = 0; i < cdim; ++i)
    {
        dims[i] = (i < m_pOwner->dimensions.size()) ? m_pOwner->dimensions.at(i) : 0U;
    }

    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE FakeWalkerArrayValue::HasBaseIndicies(BOOL *pbHasBaseIndicies)
{
    if (FAILED(m_pOwner->hasBaseIndicesResult))
    {
        return m_pOwner->hasBaseIndicesResult;
    }

    if (pbHasBaseIndicies == nullptr)
    {
        return E_INVALIDARG;
    }

    *pbHasBaseIndicies = m_pOwner->hasBaseIndices ? TRUE : FALSE;
    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE FakeWalkerArrayValue::GetBaseIndicies(ULONG32 cdim, ULONG32 *indices)
{
    if (indices == nullptr && cdim > 0)
    {
        return E_INVALIDARG;
    }

    for (ULONG32 i = 0; i < cdim; ++i)
    {
        indices[i] = (i < m_pOwner->baseIndices.size()) ? m_pOwner->baseIndices.at(i) : 0U;
    }

    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE FakeWalkerArrayValue::GetElementAtPosition(ULONG32 nPosition, ICorDebugValue **ppValue)
{
    ++m_pOwner->getElementAtPositionCalls;
    getElementAtPositionRequests.push_back(nPosition);

    if (FAILED(m_pOwner->getElementAtPositionResult))
    {
        return m_pOwner->getElementAtPositionResult;
    }

    if (ppValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppValue = nullptr;
    const auto findIt = m_pOwner->elements.find(nPosition);
    if (findIt == m_pOwner->elements.cend() || findIt->second == nullptr)
    {
        return E_FAIL;
    }

    findIt->second->AddRef();
    *ppValue = findIt->second;
    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE FakeWalkerValue::GetType(CorElementType *pType)
{
    ++getTypeCalls;

    if (FAILED(getTypeResult))
    {
        return getTypeResult;
    }

    if (pType == nullptr)
    {
        return E_INVALIDARG;
    }

    *pType = elemType;
    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE FakeWalkerType2::GetTypeID(COR_TYPEID *pId)
{
    ++m_pOwner->getTypeIdCalls;

    if (FAILED(m_pOwner->getTypeIdResult))
    {
        return m_pOwner->getTypeIdResult;
    }

    if (pId == nullptr)
    {
        return E_INVALIDARG;
    }

    *pId = m_pOwner->typeId;
    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE FakeWalkerType::GetType(CorElementType *pType)
{
    ++getTypeCalls;

    if (FAILED(getTypeResult))
    {
        return getTypeResult;
    }

    if (pType == nullptr)
    {
        return E_INVALIDARG;
    }

    *pType = elemType;
    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE FakeWalkerType::GetClass(ICorDebugClass **ppClass)
{
    ++getClassCalls;

    if (FAILED(getClassResult))
    {
        return getClassResult;
    }

    if (ppClass == nullptr)
    {
        return E_INVALIDARG;
    }

    if (pClass == nullptr)
    {
        return E_FAIL;
    }

    *ppClass = pClass;
    pClass->AddRef();
    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE FakeWalkerType::GetBase(ICorDebugType **ppBase)
{
    ++getBaseCalls;

    if (FAILED(getBaseResult))
    {
        return getBaseResult;
    }

    if (ppBase == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppBase = pBase;
    if (pBase != nullptr)
    {
        pBase->AddRef();
    }

    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE FakeWalkerType::GetStaticFieldValue(mdFieldDef fieldDef, ICorDebugFrame *pFrame,
                                                                     ICorDebugValue **ppValue)
{
    getStaticFieldValueRequests.push_back(StaticFieldValueRequest{fieldDef, pFrame});

    if (FAILED(getStaticFieldValueResult))
    {
        return getStaticFieldValueResult;
    }

    if (ppValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppValue = nullptr;
    const auto findIt = staticFieldValues.find(fieldDef);
    if (findIt == staticFieldValues.cend())
    {
        return E_FAIL;
    }

    // A null value reports the field as available with a null value, the same way as a static field value that
    // the debuggee reports without a value.
    if (findIt->second != nullptr)
    {
        findIt->second->AddRef();
    }

    *ppValue = findIt->second;
    return S_OK;
}

} // namespace WalkerMembersTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_WALKERS_WALKER_MEMBERS_TEST_UTIL_H
