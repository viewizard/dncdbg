// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_SYSTEMTYPES_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_SYSTEMTYPES_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) of the system types tests
// (src/debugger/evaluation/evalhelpers/systemtypes.cpp).
//
// The system types layer resolves the classes of the system types (System.Int32, System.String, ...) from the
// metadata of the System.Private.CoreLib module: it looks up the type definitions by their full names, turns them
// into the class objects of the module and keeps the classes in a cache that the stack machine reads while it
// evaluates the code of the debuggee. The doubles below serve the debuggee and the managed debugging API that the
// layer calls:
// - FakeClass is the class of a type definition: it reports the type definition token and keeps the reference count
//   of the class, so a test can check that the cache holds and releases the classes it caches;
// - FakeModule is the module of System.Private.CoreLib: it reports the metadata import of the module, receives the
//   class requests of the layer and creates the class of every requested type definition token.
//
// The metadata of the module is served by MetadataTestUtil::FakeMetaDataImport, so a test declares the type
// definitions that the metadata of the debuggee holds.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the
// member variables of a double are public, so a test sets up the module directly and checks what the layer
// requested. The doubles keep the reference count of the object, but they are never destroyed by a release of the
// last reference, so a test can keep using them. The interface methods that the layer and the tests do not use
// return E_NOTIMPL.

#include "unit-tests/metadata/metadata_test_util.h"
#include <cstddef>
#include <map>
#include <vector>

namespace SystemTypesTestUtil
{

using MetadataTestUtil::unknownIid;

// Class of a fake type definition. The system types layer reports the cached classes to the stack machine and
// releases them on cleanup, so the double keeps the reference count of the class, which lets a test check how many
// references the cache holds to the class.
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

    HRESULT STDMETHODCALLTYPE GetModule(ICorDebugModule ** /*ppModule*/) override
    {
        return E_NOTIMPL;
    }

    // Reports the type definition token of the class.
    HRESULT STDMETHODCALLTYPE GetToken(mdTypeDef *pTypeDef) override
    {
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

    // The type definition token of the class.
    mdTypeDef token{mdTypeDefNil};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Module of a fake debuggee. The system types layer reads the metadata import of the module and creates the class of
// every system type that the metadata declares, so the double reports the metadata import that the test configured
// and creates the class of every type definition that the layer requests.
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

    HRESULT STDMETHODCALLTYPE GetName(ULONG32 /*cchName*/, ULONG32 * /*pcchName*/, WCHAR * /*szName*/) override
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

    // Counts the request and reports the class of the type definition. The class of a type definition is created
    // on the first request for the token and is kept by the module, so the same token always reports the same class
    // object, the same way as the module of the managed debugging API does. A test fails the request of a token
    // through `classFromTokenResults`, the same way as a module fails the class creation of a type.
    HRESULT STDMETHODCALLTYPE GetClassFromToken(mdTypeDef typeDef, ICorDebugClass **ppClass) override
    {
        classFromTokenRequests.push_back(typeDef);

        if (ppClass == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppClass = nullptr;

        const auto findIt = classFromTokenResults.find(typeDef);
        if (findIt != classFromTokenResults.cend())
        {
            return findIt->second;
        }

        FakeClass &fakeClass = m_classes.try_emplace(typeDef).first->second;
        fakeClass.token = typeDef;
        fakeClass.AddRef();
        *ppClass = &fakeClass;
        return S_OK;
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

    // Counts the request and reports the metadata import of the module.
    HRESULT STDMETHODCALLTYPE GetMetaDataInterface(REFIID riid, IUnknown **ppObj) override
    {
        ++getMetaDataInterfaceCalls;

        if (ppObj == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppObj = nullptr;
        if (FAILED(getMetaDataInterfaceResult))
        {
            return getMetaDataInterfaceResult;
        }

        if (pMetaDataImport == nullptr || riid != IID_IMetaDataImport)
        {
            return E_NOINTERFACE;
        }

        pMetaDataImport->AddRef();
        *ppObj = static_cast<IUnknown *>(pMetaDataImport);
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

    // Returns the class that GetClassFromToken() created for the type definition token, or nullptr when the module
    // was not asked for the class of the token.
    [[nodiscard]] FakeClass *FindClass(mdTypeDef typeDef)
    {
        const auto findIt = m_classes.find(typeDef);
        return (findIt != m_classes.cend()) ? &findIt->second : nullptr;
    }

    // The metadata import of the module, reported by GetMetaDataInterface(), or nullptr when the module has no
    // metadata.
    IMetaDataImport *pMetaDataImport{nullptr};

    // The classes that GetClassFromToken() created, keyed by the type definition token. The module keeps the classes
    // for its whole lifetime, so the same token always reports the same class object.
    std::map<mdTypeDef, FakeClass> m_classes;

    // The results of GetClassFromToken(), keyed by the type definition token: a token that the map holds reports the
    // mapped result, and the other tokens report the class of the type definition.
    std::map<mdTypeDef, HRESULT> classFromTokenResults;

    // Result of GetMetaDataInterface() that a test can force to fail.
    HRESULT getMetaDataInterfaceResult{S_OK};

    // The type tokens passed to GetClassFromToken(), in call order.
    std::vector<mdTypeDef> classFromTokenRequests;

    // The number of GetMetaDataInterface() calls.
    size_t getMetaDataInterfaceCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace SystemTypesTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_SYSTEMTYPES_TEST_UTIL_H
