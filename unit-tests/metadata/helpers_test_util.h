// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_METADATA_HELPERS_TEST_UTIL_H
#define UNIT_TESTS_METADATA_HELPERS_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*), used by the metadata tests.
//
// The metadata layer resolves the names of types and generic arguments through the managed debugging API: it walks
// the type wrappers (arrays, pointers and by-ref types), reads the generic arguments of types and stack frames,
// reads the metadata import of a module and turns off the JMC status of the objects that are not user code. The
// module layer walks the process, application domain, assembly and module hierarchy of the debuggee and reads and
// sets the JIT compiler flags and the JMC status of a module. The doubles below serve that data from the members
// that a test sets, so a test builds the type graph, the module hierarchy or the module it needs and checks how the
// metadata layer interprets it. The metadata import that a module double serves is
// MetadataTestUtil::FakeMetaDataImport or MetadataTestUtil::FakeMetaDataImport2 (see metadata_test_util.h).
//
// The doubles are created and owned by the tests. The IUnknown methods keep the reference count of the object, but
// a double is never destroyed by a release of the last reference, so a test can keep using it. The interface
// methods that the metadata layer does not use return E_NOTIMPL.

#include "unit-tests/metadata/metadata_test_util.h"

namespace MetadataTestUtil
{

class FakeClass;
class FakeFunction;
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

    HRESULT STDMETHODCALLTYPE GetCount(ULONG *pcelt) override
    {
        if (FAILED(getCountResult))
        {
            return getCountResult;
        }

        if (pcelt == nullptr)
        {
            return E_INVALIDARG;
        }

        *pcelt = (countOverride != 0) ? countOverride : static_cast<ULONG>(pTypes != nullptr ? pTypes->size() : 0);
        return S_OK;
    }

    // ICorDebugTypeEnum

    HRESULT STDMETHODCALLTYPE Next(ULONG celt, ICorDebugType **values, ULONG *pceltFetched) override;

    // The types that the enumeration serves, owned by the test, and the position of the next type to return. The
    // position is reset by EnumerateTypeParameters() of the owner.
    std::vector<FakeType *> *pTypes{nullptr};
    size_t next{0};

    // The count that GetCount() reports, or 0 to report the number of the types that the enumeration serves. A test
    // sets it to a larger count to simulate an enumeration that reports more types than it returns.
    ULONG countOverride{0};

    // Results of the methods that a test can force to fail.
    HRESULT getCountResult{S_OK};
    HRESULT nextResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// The ICorDebugModule2 interface of a fake module. The interface serves the JIT compiler flags and the JMC status of
// the module, which the module metadata load sets and reads.
class FakeModule2 final : public ICorDebugModule2
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugModule2)
        {
            *ppvObject = static_cast<ICorDebugModule2 *>(this);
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

    // ICorDebugModule2

    HRESULT STDMETHODCALLTYPE SetJMCStatus(BOOL bIsJustMyCode, ULONG32 /*cTokens*/, mdToken * /*pTokens*/) override
    {
        setJMCStatusCalls.push_back(bIsJustMyCode);

        if (FAILED(setJMCStatusResult))
        {
            return setJMCStatusResult;
        }

        jmcStatus = bIsJustMyCode;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE ApplyChanges(ULONG /*cbMetadata*/, BYTE * /*pbMetadata*/, ULONG /*cbIL*/,
                                           BYTE * /*pbIL*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetJITCompilerFlags(DWORD dwFlags) override
    {
        setJITCompilerFlagsCalls.push_back(dwFlags);

        if (FAILED(setJITCompilerFlagsResult))
        {
            return setJITCompilerFlagsResult;
        }

        jitCompilerFlags = dwFlags;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetJITCompilerFlags(DWORD *pdwFlags) override
    {
        if (FAILED(getJITCompilerFlagsResult))
        {
            return getJITCompilerFlagsResult;
        }

        if (pdwFlags == nullptr)
        {
            return E_INVALIDARG;
        }

        *pdwFlags = jitCompilerFlags;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE ResolveAssembly(mdToken /*tkAssemblyRef*/, ICorDebugAssembly ** /*ppAssembly*/) override
    {
        return E_NOTIMPL;
    }

    // The JIT compiler flags of the module, which start with the optimization enabled, and the JMC status of the
    // module. The values passed to SetJITCompilerFlags() and SetJMCStatus() are recorded in call order.
    DWORD jitCompilerFlags{static_cast<DWORD>(CORDEBUG_JIT_DEFAULT)};
    BOOL jmcStatus{FALSE};
    std::vector<DWORD> setJITCompilerFlagsCalls;
    std::vector<BOOL> setJMCStatusCalls;

    // Results of the methods that a test can force to fail.
    HRESULT setJMCStatusResult{S_OK};
    HRESULT setJITCompilerFlagsResult{S_OK};
    HRESULT getJITCompilerFlagsResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Module of a fake debuggee. The module serves its file path, its native image range, the process that loads it and
// the metadata import that GetMetaDataInterface() returns.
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

        if (riid == IID_ICorDebugModule2 && supportModule2)
        {
            *ppvObject = static_cast<ICorDebugModule2 *>(&module2);
            module2.AddRef();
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

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess **ppProcess) override
    {
        if (FAILED(getProcessResult))
        {
            return getProcessResult;
        }

        if (ppProcess == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pProcess == nullptr)
        {
            return E_FAIL;
        }

        *ppProcess = pProcess;
        pProcess->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetBaseAddress(CORDB_ADDRESS *pAddress) override
    {
        if (FAILED(getBaseAddressResult))
        {
            return getBaseAddressResult;
        }

        if (pAddress == nullptr)
        {
            return E_INVALIDARG;
        }

        *pAddress = baseAddress;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetAssembly(ICorDebugAssembly ** /*ppAssembly*/) override
    {
        return E_NOTIMPL;
    }

    // Mirrors ICorDebugModule::GetName(): a call without a buffer reports the required length, including the null
    // terminator, through `pcchName`, and a call with a buffer copies the name, truncated to fit the buffer and
    // null-terminated.
    HRESULT STDMETHODCALLTYPE GetName(ULONG32 cchName, ULONG32 *pcchName, WCHAR *szName) override
    {
        if (FAILED(getNameResult))
        {
            return getNameResult;
        }

        const ULONG32 requiredSize = static_cast<ULONG32>(name.size()) + 1;
        if (cchName == 0)
        {
            if (szName != nullptr || pcchName == nullptr)
            {
                return E_INVALIDARG;
            }

            *pcchName = requiredSize;
            return S_OK;
        }

        if (szName == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getNameFetchResult))
        {
            return getNameFetchResult;
        }

        const size_t copySize = std::min<size_t>(name.size(), static_cast<size_t>(cchName) - 1);
        std::copy_n(name.data(), copySize, szName);
        szName[copySize] = 0;

        if (pcchName != nullptr)
        {
            *pcchName = requiredSize;
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE EnableJITDebugging(BOOL /*bTrackJITInfo*/, BOOL /*bAllowJitOpts*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnableClassLoadCallbacks(BOOL /*bClassLoadCallbacks*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFunctionFromToken(mdMethodDef methodDef, ICorDebugFunction **ppFunction) override;

    HRESULT STDMETHODCALLTYPE GetFunctionFromRVA(CORDB_ADDRESS /*rva*/, ICorDebugFunction ** /*ppFunction*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetClassFromToken(mdTypeDef typeDef, ICorDebugClass **ppClass) override;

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

        // A module without a metadata import has no metadata to return, and only the interfaces that the test
        // provided are served.
        if (riid == IID_IMetaDataImport && pMetaDataImport != nullptr)
        {
            *ppObj = static_cast<IUnknown *>(pMetaDataImport);
            pMetaDataImport->AddRef();
            return S_OK;
        }

        if (riid == IID_IMetaDataAssemblyImport && pMetaDataAssemblyImport != nullptr)
        {
            *ppObj = static_cast<IUnknown *>(pMetaDataAssemblyImport);
            pMetaDataAssemblyImport->AddRef();
            return S_OK;
        }

        *ppObj = nullptr;
        return E_NOINTERFACE;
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

    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 *pcBytes) override
    {
        if (FAILED(getSizeResult))
        {
            return getSizeResult;
        }

        if (pcBytes == nullptr)
        {
            return E_INVALIDARG;
        }

        *pcBytes = static_cast<ULONG32>(size);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE IsInMemory(BOOL * /*pInMemory*/) override
    {
        return E_NOTIMPL;
    }

    // The file path of the module, served by GetName().
    WSTRING name;

    // The base address and the size of the native image of the module, served by GetBaseAddress() and GetSize().
    CORDB_ADDRESS baseAddress{0};
    uint32_t size{0};

    // The process that loads the module, served by GetProcess().
    ICorDebugProcess *pProcess{nullptr};

    // The metadata import that GetMetaDataInterface() returns, or nullptr when the module has no metadata.
    IMetaDataImport *pMetaDataImport{nullptr};

    // The assembly metadata import that GetMetaDataInterface() returns for IID_IMetaDataAssemblyImport, or nullptr
    // when the module has no assembly metadata. The tests that read the assembly metadata of a module set it.
    IMetaDataAssemblyImport *pMetaDataAssemblyImport{nullptr};

    // The ICorDebugModule2 interface of the module and whether QueryInterface() returns that interface to the code
    // under test.
    FakeModule2 module2;
    bool supportModule2{true};

    // The functions that GetFunctionFromToken() resolves and the classes that GetClassFromToken() resolves, keyed
    // by the token of the method definition or the type definition. The objects are owned by the test; the module
    // does not release them.
    std::map<mdMethodDef, FakeFunction *> functions;
    std::map<mdTypeDef, FakeClass *> classes;

    // The tokens passed to GetFunctionFromToken() and GetClassFromToken(), in call order.
    std::vector<mdMethodDef> requestedFunctionTokens;
    std::vector<mdTypeDef> requestedClassTokens;

    // Results of the methods that a test can force to fail. getNameFetchResult applies to the GetName() call that
    // passes the name buffer (the call that reads the name).
    HRESULT metaDataInterfaceResult{S_OK};
    HRESULT getNameResult{S_OK};
    HRESULT getNameFetchResult{S_OK};
    HRESULT getProcessResult{S_OK};
    HRESULT getBaseAddressResult{S_OK};
    HRESULT getSizeResult{S_OK};
    HRESULT getFunctionFromTokenResult{S_OK};
    HRESULT getClassFromTokenResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// The ICorDebugClass2 interface of a fake class. The interface keeps the JMC status of the class, which the JMC
// setup turns off for the classes that are not user code, and serves the parameterized type of the class, which the
// metadata layer creates the type of a type definition through. GetParameterizedType() is defined after FakeType,
// since it adds a reference to the type it reports.
class FakeClass2 final : public ICorDebugClass2
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugClass2)
        {
            *ppvObject = static_cast<ICorDebugClass2 *>(this);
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

    // ICorDebugClass2

    HRESULT STDMETHODCALLTYPE GetParameterizedType(CorElementType elementType, ULONG32 nTypeArgs,
                                                   ICorDebugType **ppTypeArgs, ICorDebugType **ppType) override;

    HRESULT STDMETHODCALLTYPE SetJMCStatus(BOOL bIsJustMyCode) override
    {
        setJMCStatusCalls.push_back(bIsJustMyCode);

        if (FAILED(setJMCStatusResult))
        {
            return setJMCStatusResult;
        }

        jmcStatus = bIsJustMyCode;
        return S_OK;
    }

    // A request of GetParameterizedType(): the element type of the type and the generic type arguments that the
    // caller passed.
    struct ParameterizedTypeRequest
    {
        CorElementType elementType{ELEMENT_TYPE_END};
        std::vector<ICorDebugType *> typeArgs;
    };

    // The JMC status of the class and the status values passed to SetJMCStatus(), in call order.
    BOOL jmcStatus{FALSE};
    std::vector<BOOL> setJMCStatusCalls;

    // The type that GetParameterizedType() reports, or nullptr when the class has no parameterized type. The type is
    // reported for a request without generic type arguments as well, since the metadata layer creates the type of
    // every type definition through this call.
    FakeType *pParameterizedType{nullptr};

    // The requests of GetParameterizedType(), in call order.
    std::vector<ParameterizedTypeRequest> getParameterizedTypeRequests;

    // Results of the methods that a test can force to fail.
    HRESULT setJMCStatusResult{S_OK};
    HRESULT getParameterizedTypeResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Class of a fake debuggee type. The class serves the type definition token and the module that declares it.
class FakeClass final : public ICorDebugClass
{
  public:

    // The double is not copyable or movable.
    virtual ~FakeClass() = default;
    FakeClass() = default;
    FakeClass(FakeClass &&) = delete;
    FakeClass(const FakeClass &) = delete;
    FakeClass &operator=(FakeClass &&) = delete;
    FakeClass &operator=(const FakeClass &) = delete;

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

        if (riid == IID_ICorDebugClass2 && supportClass2)
        {
            *ppvObject = static_cast<ICorDebugClass2 *>(&class2);
            class2.AddRef();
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

    // The ICorDebugClass2 interface of the class and whether QueryInterface() returns that interface to the code
    // under test.
    FakeClass2 class2;
    bool supportClass2{true};

    // Results of the methods that a test can force to fail.
    HRESULT getModuleResult{S_OK};
    HRESULT getTokenResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Type of a fake debuggee. The type is a node of a type graph: its element type, its class (for class and value
// types), its base type, the wrapped type of an array, pointer or by-ref type, the rank of an array type and the
// generic type parameters that EnumerateTypeParameters() serves.
class FakeType final : public ICorDebugType
{
  public:

    FakeType()
    {
        typeEnum.pTypes = &typeParameters;
    }

    // The type enumeration points to the generic type parameters of the double, so the double is not copyable
    // or movable.
    virtual ~FakeType() = default;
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

    // Mirrors ICorDebugType::GetBase(): the double reports the configured base type, and a type without a base type
    // reports a null base type, the same way as the managed debugging API reports a class without a base class.
    HRESULT STDMETHODCALLTYPE GetBase(ICorDebugType **ppBase) override
    {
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

    // The element type, the class (for class and value types), the base type and the wrapped type of a wrapper type.
    CorElementType elemType{ELEMENT_TYPE_MAX};
    FakeClass *pClass{nullptr};
    FakeType *pBase{nullptr};
    FakeType *pFirstTypeParameter{nullptr};

    // The rank of an array type, as reported by GetRank().
    ULONG32 rank{0};

    // The generic type parameters of the type, enumerated by the type enumeration.
    std::vector<FakeType *> typeParameters;
    FakeTypeEnum typeEnum;

    // Results of the methods that a test can force to fail.
    HRESULT getTypeResult{S_OK};
    HRESULT getClassResult{S_OK};
    HRESULT getBaseResult{S_OK};
    HRESULT enumerateTypeParametersResult{S_OK};
    HRESULT getFirstTypeParameterResult{S_OK};
    HRESULT getRankResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

inline HRESULT STDMETHODCALLTYPE FakeClass2::GetParameterizedType(CorElementType elementType, ULONG32 nTypeArgs,
                                                                  ICorDebugType **ppTypeArgs, ICorDebugType **ppType)
{
    ParameterizedTypeRequest request;
    request.elementType = elementType;
    for (ULONG32 i = 0; i < nTypeArgs; ++i)
    {
        request.typeArgs.push_back((ppTypeArgs != nullptr) ? ppTypeArgs[i] : nullptr);
    }
    getParameterizedTypeRequests.push_back(std::move(request));

    if (FAILED(getParameterizedTypeResult))
    {
        return getParameterizedTypeResult;
    }

    if (ppType == nullptr)
    {
        return E_INVALIDARG;
    }

    if (pParameterizedType == nullptr)
    {
        return E_FAIL;
    }

    *ppType = pParameterizedType;
    pParameterizedType->AddRef();
    return S_OK;
}

inline HRESULT STDMETHODCALLTYPE FakeTypeEnum::Next(ULONG celt, ICorDebugType **values, ULONG *pceltFetched)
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
                                      BYTE * /*buffer*/, ULONG32 * /*pcBufferSize*/) override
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
                                                   COR_DEBUG_IL_TO_NATIVE_MAP *map) override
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
                                                        ULONG32 * /*offsets*/) override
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

// The ICorDebugFunction2 interface of a fake function. The interface serves the JMC status of the function, which
// the JMC setup turns off for the functions that are not user code.
class FakeFunction2 final : public ICorDebugFunction2
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugFunction2)
        {
            *ppvObject = static_cast<ICorDebugFunction2 *>(this);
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

    // ICorDebugFunction2

    HRESULT STDMETHODCALLTYPE SetJMCStatus(BOOL bIsJustMyCode) override
    {
        setJMCStatusCalls.push_back(bIsJustMyCode);

        if (FAILED(setJMCStatusResult))
        {
            return setJMCStatusResult;
        }

        jmcStatus = bIsJustMyCode;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetJMCStatus(BOOL *pbIsJustMyCode) override
    {
        if (FAILED(getJMCStatusResult))
        {
            return getJMCStatusResult;
        }

        if (pbIsJustMyCode == nullptr)
        {
            return E_INVALIDARG;
        }

        *pbIsJustMyCode = jmcStatus;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumerateNativeCode(ICorDebugCodeEnum ** /*ppCodeEnum*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetVersionNumber(ULONG32 * /*pnVersion*/) override
    {
        return E_NOTIMPL;
    }

    // The JMC status of the function and the status values passed to SetJMCStatus(), in call order.
    BOOL jmcStatus{FALSE};
    std::vector<BOOL> setJMCStatusCalls;

    // Results of the methods that a test can force to fail.
    HRESULT setJMCStatusResult{S_OK};
    HRESULT getJMCStatusResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function of a fake module. The function links the module that declares it and its native code.
class FakeFunction final : public ICorDebugFunction
{
  public:

    // The double is not copyable or movable.
    virtual ~FakeFunction() = default;
    FakeFunction() = default;
    FakeFunction(FakeFunction &&) = delete;
    FakeFunction(const FakeFunction &) = delete;
    FakeFunction &operator=(FakeFunction &&) = delete;
    FakeFunction &operator=(const FakeFunction &) = delete;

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

        if (riid == IID_ICorDebugFunction2 && supportFunction2)
        {
            *ppvObject = static_cast<ICorDebugFunction2 *>(&function2);
            function2.AddRef();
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

    // Reports the configured method token of the function.
    HRESULT STDMETHODCALLTYPE GetToken(mdMethodDef *pMethodDef) override
    {
        if (FAILED(getTokenResult))
        {
            return getTokenResult;
        }

        if (pMethodDef == nullptr)
        {
            return E_INVALIDARG;
        }

        *pMethodDef = token;
        return S_OK;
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

    // The module that contains the function, the class that declares the function, the method definition token of
    // the function and the native code of the function.
    FakeModule *pModule{nullptr};
    FakeClass *pClass{nullptr};
    mdMethodDef token{mdMethodDefNil};
    FakeCode *pNativeCode{nullptr};

    // The ICorDebugFunction2 interface of the function and whether QueryInterface() returns that interface to the
    // code under test.
    FakeFunction2 function2;
    bool supportFunction2{true};

    // Results of the methods that a test can force to fail.
    HRESULT getModuleResult{S_OK};
    HRESULT getClassResult{S_OK};
    HRESULT getTokenResult{S_OK};
    HRESULT getNativeCodeResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Mirrors ICorDebugModule::GetFunctionFromToken(): records the request, resolves the token to the fake function of
// the module and returns a reference to it. The module fails the call when the test forces the result or when the
// function of the token is not set.
inline HRESULT STDMETHODCALLTYPE FakeModule::GetFunctionFromToken(mdMethodDef methodDef, ICorDebugFunction **ppFunction)
{
    requestedFunctionTokens.push_back(methodDef);

    if (FAILED(getFunctionFromTokenResult))
    {
        return getFunctionFromTokenResult;
    }

    if (ppFunction == nullptr)
    {
        return E_INVALIDARG;
    }

    const auto findIt = functions.find(methodDef);
    if (findIt == functions.cend() || findIt->second == nullptr)
    {
        return E_FAIL;
    }

    *ppFunction = findIt->second;
    findIt->second->AddRef();
    return S_OK;
}

// Mirrors ICorDebugModule::GetClassFromToken(): records the request, resolves the token to the fake class of the
// module and returns a reference to it. The module fails the call when the test forces the result or when the class
// of the token is not set.
inline HRESULT STDMETHODCALLTYPE FakeModule::GetClassFromToken(mdTypeDef typeDef, ICorDebugClass **ppClass)
{
    requestedClassTokens.push_back(typeDef);

    if (FAILED(getClassFromTokenResult))
    {
        return getClassFromTokenResult;
    }

    if (ppClass == nullptr)
    {
        return E_INVALIDARG;
    }

    const auto findIt = classes.find(typeDef);
    if (findIt == classes.cend() || findIt->second == nullptr)
    {
        return E_FAIL;
    }

    *ppClass = findIt->second;
    findIt->second->AddRef();
    return S_OK;
}

// The ICorDebugILFrame2 interface of a fake stack frame. The interface serves the generic type and method
// arguments of the frame, which the metadata layer reads to resolve the generic argument names of the frame.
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

    // The number of EnumerateTypeParameters() calls, which tells the test whether the metadata layer fetches the
    // generic arguments of the frame at all.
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

// The ICorDebugObjectValue interface of a fake value. The interface serves the values of the fields of the object,
// which the metadata layer reads to follow the generated fields of the compiler generated classes: the value of a
// field is looked up by the type definition token of the class of the object and the token of the field.
class FakeObjectValue final : public ICorDebugObjectValue
{
  public:

    // A request of GetFieldValue(): the type definition token of the class of the object and the token of the field.
    struct FieldValueRequest
    {
        mdTypeDef classToken{mdTypeDefNil};
        mdFieldDef fieldDef{mdFieldDefNil};
    };

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugObjectValue)
        {
            *ppvObject = static_cast<ICorDebugObjectValue *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugValue)
        {
            *ppvObject = static_cast<ICorDebugValue *>(this);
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

    // The values of the fields of the object, keyed by the type definition token of the class of the object and the
    // token of the field. The values are owned by the test.
    std::map<std::pair<mdTypeDef, mdFieldDef>, ICorDebugValue *> fieldValues;

    // The requests of GetFieldValue(), in call order.
    std::vector<FieldValueRequest> getFieldValueRequests;

    // Result of the method that a test can force to fail.
    HRESULT getFieldValueResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Value of a fake debuggee. The value serves its exact type through the ICorDebugValue2 interface and its fields
// through the ICorDebugObjectValue interface, which QueryInterface() returns when the test enables them.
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

        if (riid == IID_ICorDebugObjectValue && supportObjectValue)
        {
            *ppvObject = static_cast<ICorDebugObjectValue *>(&objectValue);
            objectValue.AddRef();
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

    // The ICorDebugObjectValue interface of the value and whether QueryInterface() returns that interface to the
    // code under test.
    FakeObjectValue objectValue;
    bool supportObjectValue{true};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Enumeration of the modules of a fake assembly. The enumeration serves the modules that a test puts in
// `modules`, in enumeration order, and follows the enumeration protocol of the debugging API: Next() returns a
// reference to each module it serves and reports S_FALSE when it has no more modules.
class FakeModuleEnum final : public ICorDebugModuleEnum
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugModuleEnum)
        {
            *ppvObject = static_cast<ICorDebugModuleEnum *>(this);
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

    // ICorDebugModuleEnum

    HRESULT STDMETHODCALLTYPE Next(ULONG celt, ICorDebugModule **values, ULONG *pceltFetched) override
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
        while (*pceltFetched < celt && next < modules.size())
        {
            ICorDebugModule *pModule = modules.at(next);
            if (pModule == nullptr)
            {
                return E_FAIL;
            }

            pModule->AddRef();
            values[*pceltFetched] = pModule;
            ++*pceltFetched;
            ++next;
        }

        return (*pceltFetched == celt) ? S_OK : S_FALSE;
    }

    // The modules that the enumeration serves, in enumeration order, and the position of the next module.
    std::vector<ICorDebugModule *> modules;
    size_t next{0};

    // Result of the method that a test can force to fail.
    HRESULT nextResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Assembly of a fake debuggee. The assembly serves the module enumeration that a test fills through
// moduleEnum.modules.
class FakeAssembly final : public ICorDebugAssembly
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugAssembly)
        {
            *ppvObject = static_cast<ICorDebugAssembly *>(this);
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

    // ICorDebugAssembly

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess ** /*ppProcess*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetAppDomain(ICorDebugAppDomain ** /*ppAppDomain*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateModules(ICorDebugModuleEnum **ppModules) override
    {
        if (FAILED(enumerateModulesResult))
        {
            return enumerateModulesResult;
        }

        if (ppModules == nullptr)
        {
            return E_INVALIDARG;
        }

        // Each call returns a new enumeration, which starts from the first module.
        moduleEnum.next = 0;

        *ppModules = static_cast<ICorDebugModuleEnum *>(&moduleEnum);
        moduleEnum.AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCodeBase(ULONG32 /*cchName*/, ULONG32 * /*pcchName*/, WCHAR * /*szName*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetName(ULONG32 /*cchName*/, ULONG32 * /*pcchName*/, WCHAR * /*szName*/) override
    {
        return E_NOTIMPL;
    }

    // The module enumeration of the assembly, which EnumerateModules() restarts.
    FakeModuleEnum moduleEnum;

    // Result of the method that a test can force to fail.
    HRESULT enumerateModulesResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Enumeration of the assemblies of a fake application domain. The enumeration serves the assemblies that a test
// puts in `assemblies`, in enumeration order, and follows the enumeration protocol of the debugging API: Next()
// returns a reference to each assembly it serves and reports S_FALSE when it has no more assemblies.
class FakeAssemblyEnum final : public ICorDebugAssemblyEnum
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugAssemblyEnum)
        {
            *ppvObject = static_cast<ICorDebugAssemblyEnum *>(this);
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

    // ICorDebugAssemblyEnum

    HRESULT STDMETHODCALLTYPE Next(ULONG celt, ICorDebugAssembly **values, ULONG *pceltFetched) override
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
        while (*pceltFetched < celt && next < assemblies.size())
        {
            ICorDebugAssembly *pAssembly = assemblies.at(next);
            if (pAssembly == nullptr)
            {
                return E_FAIL;
            }

            pAssembly->AddRef();
            values[*pceltFetched] = pAssembly;
            ++*pceltFetched;
            ++next;
        }

        return (*pceltFetched == celt) ? S_OK : S_FALSE;
    }

    // The assemblies that the enumeration serves, in enumeration order, and the position of the next assembly.
    std::vector<ICorDebugAssembly *> assemblies;
    size_t next{0};

    // Result of the method that a test can force to fail.
    HRESULT nextResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// The ICorDebugAppDomain2 interface of a fake application domain. The interface serves the array types of the
// application domain, which the metadata layer creates for the array ranks of the type names.
class FakeAppDomain2 final : public ICorDebugAppDomain2
{
  public:

    // An array type served by GetArrayOrPointerType(): the element type and the rank of the request, the type of the
    // element that the request passes and the type that the call reports.
    struct ArrayType
    {
        CorElementType elementType{ELEMENT_TYPE_END};
        ULONG32 rank{0};
        ICorDebugType *pElementType{nullptr};
        FakeType *pResultType{nullptr};
    };

    // A request of GetArrayOrPointerType(): the element type and the rank of the type and the type of the element.
    struct ArrayTypeRequest
    {
        CorElementType elementType{ELEMENT_TYPE_END};
        ULONG32 rank{0};
        ICorDebugType *pElementType{nullptr};
    };

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugAppDomain2)
        {
            *ppvObject = static_cast<ICorDebugAppDomain2 *>(this);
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

    // ICorDebugAppDomain2

    // Counts the request and reports the configured array type of the request. The array types are looked up by the
    // element type, the rank and the type of the element, so a test configures the type of every request that the
    // code under test makes.
    HRESULT STDMETHODCALLTYPE GetArrayOrPointerType(CorElementType elementType, ULONG32 nRank, ICorDebugType *pTypeArg,
                                                    ICorDebugType **ppType) override
    {
        arrayTypeRequests.push_back(ArrayTypeRequest{elementType, nRank, pTypeArg});

        if (FAILED(getArrayOrPointerTypeResult))
        {
            return getArrayOrPointerTypeResult;
        }

        if (ppType == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppType = nullptr;
        const auto findIt = std::find_if(arrayTypes.cbegin(), arrayTypes.cend(), [&](const ArrayType &arrayType) {
            return arrayType.elementType == elementType &&
                   arrayType.rank == nRank &&
                   arrayType.pElementType == pTypeArg;
        });
        if (findIt == arrayTypes.cend() || findIt->pResultType == nullptr)
        {
            return E_FAIL;
        }

        *ppType = findIt->pResultType;
        findIt->pResultType->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetFunctionPointerType(ULONG32 /*nTypeArgs*/, ICorDebugType ** /*ppTypeArgs*/,
                                                     ICorDebugType ** /*ppType*/) override
    {
        return E_NOTIMPL;
    }

    // The array types that GetArrayOrPointerType() serves.
    std::vector<ArrayType> arrayTypes;

    // The requests of GetArrayOrPointerType(), in call order.
    std::vector<ArrayTypeRequest> arrayTypeRequests;

    // Result of the method that a test can force to fail.
    HRESULT getArrayOrPointerTypeResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Application domain of a fake debuggee. The domain serves the assembly enumeration that a test fills through
// assemblyEnum.assemblies.
class FakeAppDomain final : public ICorDebugAppDomain
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugAppDomain)
        {
            *ppvObject = static_cast<ICorDebugAppDomain *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugAppDomain2 && supportAppDomain2)
        {
            *ppvObject = static_cast<ICorDebugAppDomain2 *>(&appDomain2);
            appDomain2.AddRef();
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

    // ICorDebugAppDomain

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess ** /*ppProcess*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateAssemblies(ICorDebugAssemblyEnum **ppAssemblies) override
    {
        if (FAILED(enumerateAssembliesResult))
        {
            return enumerateAssembliesResult;
        }

        if (ppAssemblies == nullptr)
        {
            return E_INVALIDARG;
        }

        // Each call returns a new enumeration, which starts from the first assembly.
        assemblyEnum.next = 0;

        *ppAssemblies = static_cast<ICorDebugAssemblyEnum *>(&assemblyEnum);
        assemblyEnum.AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetModuleFromMetaDataInterface(IUnknown * /*pIMetaData*/,
                                                             ICorDebugModule ** /*ppModule*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateBreakpoints(ICorDebugBreakpointEnum ** /*ppBreakpoints*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateSteppers(ICorDebugStepperEnum ** /*ppSteppers*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsAttached(BOOL * /*pbAttached*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetName(ULONG32 /*cchName*/, ULONG32 * /*pcchName*/, WCHAR * /*szName*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Attach() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetID(ULONG32 * /*pId*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugController

    HRESULT STDMETHODCALLTYPE Stop(DWORD /*dwTimeoutIgnored*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Continue(BOOL /*fIsOutOfBand*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsRunning(BOOL * /*pbRunning*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE HasQueuedCallbacks(ICorDebugThread * /*pThread*/, BOOL * /*pbQueued*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateThreads(ICorDebugThreadEnum ** /*ppThreads*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetAllThreadsDebugState(CorDebugThreadState /*state*/,
                                                      ICorDebugThread * /*pExceptThisThread*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Detach() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Terminate(UINT /*exitCode*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CanCommitChanges(ULONG /*cSnapshots*/, ICorDebugEditAndContinueSnapshot ** /*pSnapshots*/,
                                               ICorDebugErrorInfoEnum ** /*pError*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CommitChanges(ULONG /*cSnapshots*/, ICorDebugEditAndContinueSnapshot ** /*pSnapshots*/,
                                            ICorDebugErrorInfoEnum ** /*pError*/) override
    {
        return E_NOTIMPL;
    }

    // The assembly enumeration of the application domain, which EnumerateAssemblies() restarts.
    FakeAssemblyEnum assemblyEnum;

    // The ICorDebugAppDomain2 interface of the application domain and whether QueryInterface() returns that
    // interface to the code under test.
    FakeAppDomain2 appDomain2;
    bool supportAppDomain2{true};

    // Result of the method that a test can force to fail.
    HRESULT enumerateAssembliesResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Enumeration of the application domains of a fake process. The enumeration serves the domains that a test puts
// in `appDomains`, in enumeration order, and follows the enumeration protocol of the debugging API: Next()
// returns a reference to each domain it serves and reports S_FALSE when it has no more domains.
class FakeAppDomainEnum final : public ICorDebugAppDomainEnum
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugAppDomainEnum)
        {
            *ppvObject = static_cast<ICorDebugAppDomainEnum *>(this);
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

    // ICorDebugAppDomainEnum

    HRESULT STDMETHODCALLTYPE Next(ULONG celt, ICorDebugAppDomain **values, ULONG *pceltFetched) override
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
        while (*pceltFetched < celt && next < appDomains.size())
        {
            ICorDebugAppDomain *pAppDomain = appDomains.at(next);
            if (pAppDomain == nullptr)
            {
                return E_FAIL;
            }

            pAppDomain->AddRef();
            values[*pceltFetched] = pAppDomain;
            ++*pceltFetched;
            ++next;
        }

        return (*pceltFetched == celt) ? S_OK : S_FALSE;
    }

    // The application domains that the enumeration serves, in enumeration order, and the position of the next
    // domain.
    std::vector<ICorDebugAppDomain *> appDomains;
    size_t next{0};

    // Result of the method that a test can force to fail.
    HRESULT nextResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Process of a fake debuggee. The process serves the process identifier and the application domain enumeration that
// a test fills through appDomainEnum.appDomains.
class FakeProcess final : public ICorDebugProcess
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugProcess)
        {
            *ppvObject = static_cast<ICorDebugProcess *>(this);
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

    // ICorDebugProcess

    HRESULT STDMETHODCALLTYPE GetID(DWORD *pdwProcessId) override
    {
        if (FAILED(getIDResult))
        {
            return getIDResult;
        }

        if (pdwProcessId == nullptr)
        {
            return E_INVALIDARG;
        }

        *pdwProcessId = processId;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetHandle(HPROCESS * /*phProcessHandle*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetThread(DWORD /*dwThreadId*/, ICorDebugThread ** /*ppThread*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateObjects(ICorDebugObjectEnum ** /*ppObjects*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsTransitionStub(CORDB_ADDRESS /*address*/, BOOL * /*pbTransitionStub*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsOSSuspended(DWORD /*threadID*/, BOOL * /*pbSuspended*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetThreadContext(DWORD /*threadID*/, ULONG32 /*contextSize*/, BYTE * /*context*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetThreadContext(DWORD /*threadID*/, ULONG32 /*contextSize*/, BYTE * /*context*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ReadMemory(CORDB_ADDRESS /*address*/, DWORD /*size*/, BYTE * /*buffer*/,
                                         SIZE_T * /*read*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE WriteMemory(CORDB_ADDRESS /*address*/, DWORD /*size*/, BYTE * /*buffer*/,
                                          SIZE_T * /*written*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ClearCurrentException(DWORD /*threadID*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnableLogMessages(BOOL /*fOnOff*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ModifyLogSwitch(WCHAR * /*pLogSwitchName*/, LONG /*lLevel*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateAppDomains(ICorDebugAppDomainEnum **ppAppDomains) override
    {
        if (FAILED(enumerateAppDomainsResult))
        {
            return enumerateAppDomainsResult;
        }

        if (ppAppDomains == nullptr)
        {
            return E_INVALIDARG;
        }

        // Each call returns a new enumeration, which starts from the first application domain.
        appDomainEnum.next = 0;

        *ppAppDomains = static_cast<ICorDebugAppDomainEnum *>(&appDomainEnum);
        appDomainEnum.AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ThreadForFiberCookie(DWORD /*fiberCookie*/, ICorDebugThread ** /*ppThread*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetHelperThreadID(DWORD * /*pThreadID*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugController

    HRESULT STDMETHODCALLTYPE Stop(DWORD /*dwTimeoutIgnored*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Continue(BOOL /*fIsOutOfBand*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsRunning(BOOL * /*pbRunning*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE HasQueuedCallbacks(ICorDebugThread * /*pThread*/, BOOL * /*pbQueued*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateThreads(ICorDebugThreadEnum ** /*ppThreads*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetAllThreadsDebugState(CorDebugThreadState /*state*/,
                                                      ICorDebugThread * /*pExceptThisThread*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Detach() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Terminate(UINT /*exitCode*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CanCommitChanges(ULONG /*cSnapshots*/, ICorDebugEditAndContinueSnapshot ** /*pSnapshots*/,
                                               ICorDebugErrorInfoEnum ** /*pError*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CommitChanges(ULONG /*cSnapshots*/, ICorDebugEditAndContinueSnapshot ** /*pSnapshots*/,
                                            ICorDebugErrorInfoEnum ** /*pError*/) override
    {
        return E_NOTIMPL;
    }

    // The process identifier, served by GetID().
    DWORD processId{0};

    // The application domain enumeration of the process, which EnumerateAppDomains() restarts.
    FakeAppDomainEnum appDomainEnum;

    // Results of the methods that a test can force to fail.
    HRESULT getIDResult{S_OK};
    HRESULT enumerateAppDomainsResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of a fake debuggee. The thread serves the process whose application domains the module walk traverses and
// creates the eval object that the tests configure.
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

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess **ppProcess) override
    {
        if (FAILED(getProcessResult))
        {
            return getProcessResult;
        }

        if (ppProcess == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pProcess == nullptr)
        {
            return E_FAIL;
        }

        *ppProcess = pProcess;
        pProcess->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetID(DWORD * /*pdwThreadId*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetHandle(HTHREAD * /*phThreadHandle*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetAppDomain(ICorDebugAppDomain **ppAppDomain) override
    {
        if (FAILED(getAppDomainResult))
        {
            return getAppDomainResult;
        }

        if (ppAppDomain == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pAppDomain == nullptr)
        {
            return E_FAIL;
        }

        *ppAppDomain = pAppDomain;
        pAppDomain->AddRef();
        return S_OK;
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

    // Reports the configured eval object of the thread. A thread without an eval object fails the call, the same way
    // as a thread that cannot create an eval object does.
    HRESULT STDMETHODCALLTYPE CreateEval(ICorDebugEval **ppEval) override
    {
        if (FAILED(createEvalResult))
        {
            return createEvalResult;
        }

        if (ppEval == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pEval == nullptr)
        {
            return E_FAIL;
        }

        *ppEval = pEval;
        pEval->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    // The process that contains the thread, served by GetProcess(), the application domain that contains the thread,
    // served by GetAppDomain(), and the eval object of the thread, served by CreateEval().
    ICorDebugProcess *pProcess{nullptr};
    ICorDebugAppDomain *pAppDomain{nullptr};
    ICorDebugEval *pEval{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getProcessResult{S_OK};
    HRESULT getAppDomainResult{S_OK};
    HRESULT createEvalResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace MetadataTestUtil

#endif // UNIT_TESTS_METADATA_HELPERS_TEST_UTIL_H
