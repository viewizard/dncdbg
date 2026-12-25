// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNITTESTS_METADATA_HELPERS_TEST_UTIL_H
#define UNITTESTS_METADATA_HELPERS_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*), used by the metadata helpers tests.
//
// The metadata helpers resolve the names of types and generic arguments through the managed debugging API: they
// walk the type wrappers (arrays, pointers and by-ref types), read the generic arguments of types and stack frames
// and read the metadata import of a module. The doubles below serve that data from the members that a test sets, so
// a test builds the type graph it needs and checks how the helpers interpret it. The metadata import that a module
// double serves is MetadataTestUtil::FakeMetaDataImport or MetadataTestUtil::FakeMetaDataImport2 (see
// metadata_test_util.h).
//
// The doubles are created and owned by the tests. The IUnknown methods keep the reference count of the object, but
// a double is never destroyed by a release of the last reference, so a test can keep using it. The interface
// methods that the helpers do not use return E_NOTIMPL.

#include "unittests/metadata/metadata_test_util.h"

namespace MetadataTestUtil
{

class FakeType;

// Enumeration of the generic type parameters of a fake type or the generic arguments of a fake stack frame. The
// Next() method is defined after FakeType, because it adds references to the enumerated types. The owner restarts
// the enumeration on every call of its EnumerateTypeParameters(), so each call returns a fresh enumeration, the
// same way as the debugging API does.
class FakeTypeEnum final : public ICorDebugTypeEnum
{
  public:

    FakeTypeEnum() = default;
    ~FakeTypeEnum() = default;
    FakeTypeEnum(FakeTypeEnum &&) = delete;
    FakeTypeEnum(const FakeTypeEnum &) = delete;
    FakeTypeEnum &operator=(FakeTypeEnum &&) = delete;
    FakeTypeEnum &operator=(const FakeTypeEnum &) = delete;

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugTypeEnum)
        {
            *ppvObject = static_cast<ICorDebugTypeEnum *>(this);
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

    // ICorDebugEnum

    HRESULT STDMETHODCALLTYPE Skip(ULONG /*celt*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Reset() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Clone(ICorDebugEnum ** /*ppEnum*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCount(ULONG * /*pcelt*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugTypeEnum

    HRESULT STDMETHODCALLTYPE Next(ULONG celt, ICorDebugType *values[], ULONG *pceltFetched) override;

    // The types that the enumeration serves, owned by the test, and the position of the next type to return. The
    // position is reset by EnumerateTypeParameters() of the owner.
    std::vector<FakeType *> *pTypes{nullptr};
    size_t next{0};

    // Result of the method that a test can force to fail.
    HRESULT nextResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Module of a fake debuggee. The module serves one metadata import through GetMetaDataInterface().
class FakeModule final : public ICorDebugModule
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugModule)
        {
            *ppvObject = static_cast<ICorDebugModule *>(this);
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

    // ICorDebugModule

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess ** /*ppProcess*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetBaseAddress(CORDB_ADDRESS * /*pAddress*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetAssembly(ICorDebugAssembly ** /*ppAssembly*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetName(ULONG32 /*cchName*/, ULONG32 * /*pcchName*/, WCHAR /*szName*/[]) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnableJITDebugging(BOOL /*bTrackJITInfo*/, BOOL /*bAllowJitOpts*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnableClassLoadCallbacks(BOOL /*bClassLoadCallbacks*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFunctionFromToken(mdMethodDef /*methodDef*/,
                                                   ICorDebugFunction ** /*ppFunction*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFunctionFromRVA(CORDB_ADDRESS /*rva*/, ICorDebugFunction ** /*ppFunction*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetClassFromToken(mdTypeDef /*typeDef*/, ICorDebugClass ** /*ppClass*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ICorDebugModuleBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE
    GetEditAndContinueSnapshot(ICorDebugEditAndContinueSnapshot ** /*ppEditAndContinueSnapshot*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetMetaDataInterface(REFIID riid, IUnknown **ppObj) override
    {
        if (FAILED(metaDataInterfaceResult))
        {
            return metaDataInterfaceResult;
        }

        if (ppObj == nullptr)
        {
            return E_INVALIDARG;
        }

        // A module without a metadata import has no metadata to return, and only the interface that the helpers
        // request is served.
        if (pMetaDataImport == nullptr || riid != IID_IMetaDataImport)
        {
            *ppObj = nullptr;
            return E_NOINTERFACE;
        }

        *ppObj = static_cast<IUnknown *>(pMetaDataImport);
        pMetaDataImport->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetToken(mdModule * /*pToken*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsDynamic(BOOL * /*pDynamic*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetGlobalVariableValue(mdFieldDef /*fieldDef*/, ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 * /*pcBytes*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsInMemory(BOOL * /*pInMemory*/) override
    {
        return E_NOTIMPL;
    }

    // The metadata import that GetMetaDataInterface() returns, or nullptr when the module has no metadata.
    IMetaDataImport *pMetaDataImport{nullptr};

    // Result of the method that a test can force to fail.
    HRESULT metaDataInterfaceResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Class of a fake debuggee type. The class serves the type definition token and the module that declares it.
class FakeClass final : public ICorDebugClass
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugClass)
        {
            *ppvObject = static_cast<ICorDebugClass *>(this);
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

    // ICorDebugClass

    HRESULT STDMETHODCALLTYPE GetModule(ICorDebugModule **ppModule) override
    {
        if (FAILED(getModuleResult))
        {
            return getModuleResult;
        }

        if (ppModule == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pModule == nullptr)
        {
            return E_FAIL;
        }

        *ppModule = pModule;
        pModule->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetToken(mdTypeDef *pTypeDef) override
    {
        if (FAILED(getTokenResult))
        {
            return getTokenResult;
        }

        if (pTypeDef == nullptr)
        {
            return E_INVALIDARG;
        }

        *pTypeDef = token;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetStaticFieldValue(mdFieldDef /*fieldDef*/, ICorDebugFrame * /*pFrame*/,
                                                  ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    // The module that declares the type and the type definition token of the type.
    FakeModule *pModule{nullptr};
    mdTypeDef token{mdTypeDefNil};

    // Results of the methods that a test can force to fail.
    HRESULT getModuleResult{S_OK};
    HRESULT getTokenResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Type of a fake debuggee. The type is a node of a type graph: its element type, its class (for class and value
// types), the wrapped type of an array, pointer or by-ref type, the rank of an array type and the generic type
// parameters that EnumerateTypeParameters() serves.
class FakeType final : public ICorDebugType
{
  public:

    FakeType()
    {
        typeEnum.pTypes = &typeParameters;
    }

    // The type enumeration points to the generic type parameters of the double, so the double is not copyable
    // or movable.
    ~FakeType() = default;
    FakeType(FakeType &&) = delete;
    FakeType(const FakeType &) = delete;
    FakeType &operator=(FakeType &&) = delete;
    FakeType &operator=(const FakeType &) = delete;

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugType)
        {
            *ppvObject = static_cast<ICorDebugType *>(this);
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

    // ICorDebugType

    HRESULT STDMETHODCALLTYPE GetType(CorElementType *ty) override
    {
        if (FAILED(getTypeResult))
        {
            return getTypeResult;
        }

        if (ty == nullptr)
        {
            return E_INVALIDARG;
        }

        *ty = elemType;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetClass(ICorDebugClass **ppClass) override
    {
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

    HRESULT STDMETHODCALLTYPE EnumerateTypeParameters(ICorDebugTypeEnum **ppTyParEnum) override
    {
        if (FAILED(enumerateTypeParametersResult))
        {
            return enumerateTypeParametersResult;
        }

        if (ppTyParEnum == nullptr)
        {
            return E_INVALIDARG;
        }

        // Each call returns a new enumeration, which starts from the first type parameter.
        typeEnum.next = 0;

        *ppTyParEnum = static_cast<ICorDebugTypeEnum *>(&typeEnum);
        typeEnum.AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetFirstTypeParameter(ICorDebugType **value) override
    {
        if (FAILED(getFirstTypeParameterResult))
        {
            return getFirstTypeParameterResult;
        }

        if (value == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pFirstTypeParameter == nullptr)
        {
            return E_FAIL;
        }

        *value = pFirstTypeParameter;
        pFirstTypeParameter->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetBase(ICorDebugType ** /*pBase*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetStaticFieldValue(mdFieldDef /*fieldDef*/, ICorDebugFrame * /*pFrame*/,
                                                  ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetRank(ULONG32 *pnRank) override
    {
        if (FAILED(getRankResult))
        {
            return getRankResult;
        }

        if (pnRank == nullptr)
        {
            return E_INVALIDARG;
        }

        *pnRank = rank;
        return S_OK;
    }

    // The element type, the class (for class and value types) and the wrapped type of a wrapper type.
    CorElementType elemType{ELEMENT_TYPE_MAX};
    FakeClass *pClass{nullptr};
    FakeType *pFirstTypeParameter{nullptr};

    // The rank of an array type, as reported by GetRank().
    ULONG32 rank{0};

    // The generic type parameters of the type, enumerated by the type enumeration.
    std::vector<FakeType *> typeParameters;
    FakeTypeEnum typeEnum;

    // Results of the methods that a test can force to fail.
    HRESULT getTypeResult{S_OK};
    HRESULT getClassResult{S_OK};
    HRESULT enumerateTypeParametersResult{S_OK};
    HRESULT getFirstTypeParameterResult{S_OK};
    HRESULT getRankResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

inline HRESULT STDMETHODCALLTYPE FakeTypeEnum::Next(ULONG celt, ICorDebugType *values[], ULONG *pceltFetched)
{
    if (FAILED(nextResult))
    {
        return nextResult;
    }

    if (pceltFetched == nullptr || (celt != 0 && values == nullptr))
    {
        return E_INVALIDARG;
    }

    *pceltFetched = 0;
    while (*pceltFetched < celt && pTypes != nullptr && next < pTypes->size())
    {
        FakeType *pType = pTypes->at(next);
        if (pType == nullptr)
        {
            return E_FAIL;
        }

        pType->AddRef();
        values[*pceltFetched] = pType;
        ++*pceltFetched;
        ++next;
    }

    return (*pceltFetched == celt) ? S_OK : S_FALSE;
}

// Native code of a fake function. The code serves its native address and the IL-to-native mapping that
// GetNativeAddress() walks.
class FakeCode final : public ICorDebugCode
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugCode)
        {
            *ppvObject = static_cast<ICorDebugCode *>(this);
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

    // ICorDebugCode

    HRESULT STDMETHODCALLTYPE IsIL(BOOL * /*pbIL*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFunction(ICorDebugFunction ** /*ppFunction*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetAddress(CORDB_ADDRESS *pStart) override
    {
        if (FAILED(getAddressResult))
        {
            return getAddressResult;
        }

        if (pStart == nullptr)
        {
            return E_INVALIDARG;
        }

        *pStart = address;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 * /*pcBytes*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ULONG32 /*offset*/,
                                               ICorDebugFunctionBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCode(ULONG32 /*startOffset*/, ULONG32 /*endOffset*/, ULONG32 /*cBufferAlloc*/,
                                      BYTE /*buffer*/[], ULONG32 * /*pcBufferSize*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetVersionNumber(ULONG32 * /*nVersion*/) override
    {
        return E_NOTIMPL;
    }

    // Mirrors ICorDebugCode::GetILToNativeMapping(): a call with a null map reports the number of mapping entries
    // in `pcMap`, and a call with a map copies the entries that fit into it and reports the copied count.
    HRESULT STDMETHODCALLTYPE GetILToNativeMapping(ULONG32 cMap, ULONG32 *pcMap,
                                                   COR_DEBUG_IL_TO_NATIVE_MAP map[]) override
    {
        if (FAILED(ilToNativeMappingResult))
        {
            return ilToNativeMappingResult;
        }

        if (map != nullptr && FAILED(ilToNativeMappingFetchResult))
        {
            return ilToNativeMappingFetchResult;
        }

        if (pcMap == nullptr)
        {
            return E_INVALIDARG;
        }

        if (map == nullptr || cMap == 0)
        {
            *pcMap = static_cast<ULONG32>(ilToNativeMapping.size());
            return S_OK;
        }

        const size_t copyCount = (cMap < ilToNativeMapping.size()) ? cMap : ilToNativeMapping.size();
        for (size_t i = 0; i < copyCount; ++i)
        {
            map[i] = ilToNativeMapping.at(i);
        }
        *pcMap = static_cast<ULONG32>(copyCount);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetEnCRemapSequencePoints(ULONG32 /*cMap*/, ULONG32 * /*pcMap*/,
                                                        ULONG32 /*offsets*/[]) override
    {
        return E_NOTIMPL;
    }

    // The native start address and the IL-to-native mapping entries of the code.
    CORDB_ADDRESS address{0};
    std::vector<COR_DEBUG_IL_TO_NATIVE_MAP> ilToNativeMapping;

    // Results of the methods that a test can force to fail. The fetch result applies to the mapping call that
    // passes the map buffer (the call that reads the entries of the mapping).
    HRESULT getAddressResult{S_OK};
    HRESULT ilToNativeMappingResult{S_OK};
    HRESULT ilToNativeMappingFetchResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function of a fake module. The function links the module that declares it and its native code.
class FakeFunction final : public ICorDebugFunction
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugFunction)
        {
            *ppvObject = static_cast<ICorDebugFunction *>(this);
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

    // ICorDebugFunction

    HRESULT STDMETHODCALLTYPE GetModule(ICorDebugModule **ppModule) override
    {
        if (FAILED(getModuleResult))
        {
            return getModuleResult;
        }

        if (ppModule == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pModule == nullptr)
        {
            return E_FAIL;
        }

        *ppModule = pModule;
        pModule->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetClass(ICorDebugClass ** /*ppClass*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetToken(mdMethodDef * /*pMethodDef*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetILCode(ICorDebugCode ** /*ppCode*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetNativeCode(ICorDebugCode **ppCode) override
    {
        if (FAILED(getNativeCodeResult))
        {
            return getNativeCodeResult;
        }

        if (ppCode == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pNativeCode == nullptr)
        {
            return E_FAIL;
        }

        *ppCode = pNativeCode;
        pNativeCode->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ICorDebugFunctionBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetLocalVarSigToken(mdSignature * /*pmdSig*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCurrentVersionNumber(ULONG32 * /*pnCurrentVersion*/) override
    {
        return E_NOTIMPL;
    }

    // The module that contains the function and the native code of the function.
    FakeModule *pModule{nullptr};
    FakeCode *pNativeCode{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getModuleResult{S_OK};
    HRESULT getNativeCodeResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// The ICorDebugILFrame2 interface of a fake stack frame. The interface serves the generic type and method
// arguments of the frame, which the helpers read to resolve the generic argument names of the frame.
class FakeILFrame2 final : public ICorDebugILFrame2
{
  public:

    FakeILFrame2()
    {
        typeEnum.pTypes = &typeParameters;
    }

    // The type enumeration points to the generic type arguments of the double, so the double is not copyable
    // or movable.
    ~FakeILFrame2() = default;
    FakeILFrame2(FakeILFrame2 &&) = delete;
    FakeILFrame2(const FakeILFrame2 &) = delete;
    FakeILFrame2 &operator=(FakeILFrame2 &&) = delete;
    FakeILFrame2 &operator=(const FakeILFrame2 &) = delete;

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugILFrame2)
        {
            *ppvObject = static_cast<ICorDebugILFrame2 *>(this);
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

    // ICorDebugILFrame2

    HRESULT STDMETHODCALLTYPE RemapFunction(ULONG32 /*newILOffset*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateTypeParameters(ICorDebugTypeEnum **ppTyParEnum) override
    {
        ++enumerateTypeParametersCalls;

        if (FAILED(enumerateTypeParametersResult))
        {
            return enumerateTypeParametersResult;
        }

        if (ppTyParEnum == nullptr)
        {
            return E_INVALIDARG;
        }

        // Each call returns a new enumeration, which starts from the first type parameter.
        typeEnum.next = 0;

        *ppTyParEnum = static_cast<ICorDebugTypeEnum *>(&typeEnum);
        typeEnum.AddRef();
        return S_OK;
    }

    // The generic type and method arguments of the frame, in the ICorDebug order: the class type arguments first,
    // then the method type arguments.
    std::vector<FakeType *> typeParameters;
    FakeTypeEnum typeEnum;

    // The number of EnumerateTypeParameters() calls, which tells the test whether the helpers fetch the generic
    // arguments of the frame at all.
    size_t enumerateTypeParametersCalls{0};

    // Result of the method that a test can force to fail.
    HRESULT enumerateTypeParametersResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Stack frame of a fake debuggee. The frame links the function that executes in it and serves its
// ICorDebugILFrame2 interface through QueryInterface() when the test enables it.
class FakeFrame final : public ICorDebugFrame
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugFrame)
        {
            *ppvObject = static_cast<ICorDebugFrame *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugILFrame2 && supportILFrame2)
        {
            *ppvObject = static_cast<ICorDebugILFrame2 *>(&ilFrame2);
            ilFrame2.AddRef();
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

    // ICorDebugFrame

    HRESULT STDMETHODCALLTYPE GetChain(ICorDebugChain ** /*ppChain*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCode(ICorDebugCode ** /*ppCode*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFunction(ICorDebugFunction **ppFunction) override
    {
        if (FAILED(getFunctionResult))
        {
            return getFunctionResult;
        }

        if (ppFunction == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pFunction == nullptr)
        {
            return E_FAIL;
        }

        *ppFunction = pFunction;
        pFunction->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetFunctionToken(mdMethodDef * /*pToken*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetStackRange(CORDB_ADDRESS * /*pStart*/, CORDB_ADDRESS * /*pEnd*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCaller(ICorDebugFrame ** /*ppFrame*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCallee(ICorDebugFrame ** /*ppFrame*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateStepper(ICorDebugStepper ** /*ppStepper*/) override
    {
        return E_NOTIMPL;
    }

    // The function that the frame executes, the ICorDebugILFrame2 interface of the frame and whether
    // QueryInterface() returns that interface to the code under test.
    FakeFunction *pFunction{nullptr};
    FakeILFrame2 ilFrame2;
    bool supportILFrame2{true};

    // Result of the method that a test can force to fail.
    HRESULT getFunctionResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// The ICorDebugValue2 interface of a fake value. The interface serves the exact type of the value.
class FakeValue2 final : public ICorDebugValue2
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugValue2)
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

    HRESULT STDMETHODCALLTYPE GetExactType(ICorDebugType **ppType) override
    {
        if (FAILED(getExactTypeResult))
        {
            return getExactTypeResult;
        }

        if (ppType == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pExactType == nullptr)
        {
            return E_FAIL;
        }

        *ppType = pExactType;
        pExactType->AddRef();
        return S_OK;
    }

    // The exact type of the value, as reported by GetExactType().
    FakeType *pExactType{nullptr};

    // Result of the method that a test can force to fail.
    HRESULT getExactTypeResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Value of a fake debuggee. The value serves its exact type through the ICorDebugValue2 interface, which
// QueryInterface() returns when the test enables it.
class FakeValue final : public ICorDebugValue
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugValue)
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

    // The ICorDebugValue2 interface of the value.
    FakeValue2 value2;

    // Whether QueryInterface() returns the ICorDebugValue2 interface of the value.
    bool supportValue2{true};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace MetadataTestUtil

#endif // UNITTESTS_METADATA_HELPERS_TEST_UTIL_H
