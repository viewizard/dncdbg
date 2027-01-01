// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_BREAKPOINTS_INTERNAL_HELPERS_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_BREAKPOINTS_INTERNAL_HELPERS_TEST_UTIL_H

// Test doubles and helpers of the breakpoint helpers tests
// (src/debugger/breakpoints/internal_helpers.cpp).
//
// The breakpoint helpers serve the breakpoint layers of the debugger: they compare the function breakpoints of a
// stop with the breakpoints of the debugger, evaluate the conditions and the hit conditions of the breakpoints,
// resolve the native address of a breakpoint, skip the methods that are not user code, and activate and deactivate
// the managed breakpoints of a registry that all breakpoint layers share. The doubles of this file serve the
// managed debugging API objects of a fake debuggee and the layers that the breakpoint helpers call:
// - FakeModule reports the base address of the module, the function of a method token and the metadata import
//   interface of the module;
// - FakeFunction reports the module, the method token, the Just My Code status and the IL code of a method, and
//   tells a method without the Just My Code interface by QueryInterface();
// - FakeCode creates the breakpoints of its IL code, which are FakeFunctionBreakpoint objects owned by the code
//   object, and records the offsets of the created breakpoints;
// - FakeFunctionBreakpoint reports the function and the IL offset of the breakpoint and records the activation
//   requests;
// - FakeThread and FakeValue are the thread and the result value of a breakpoint condition, which the helpers
//   only pass to the doubles of the layers that evaluate the condition and print the result;
// - InternalHelpersStub holds the requests of the breakpoint helpers to the layers that they call and the results
//   that the doubles of those layers report (see internal_helpers_test_stub.cpp).
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the
// member variables of a double are public, so a test sets up the debuggee directly and checks what the breakpoint
// helpers requested. The doubles keep the reference count of the object, but a release of the last reference never
// destroys the object, so a test keeps using the objects it created. The interface methods that the breakpoint
// helpers do not use return E_NOTIMPL.
//
// The metadata of the fake modules is MetadataTestUtil::FakeMetaDataImport (see metadata_test_util.h), so a test
// describes the custom attributes of a method directly.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/types.h"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <vector>

namespace InternalHelpersTestUtil
{

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL), so the QueryInterface()
// doubles compare the requested interface ID with this value themselves.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// Thread of a fake debuggee. The breakpoint helpers pass the thread of a stopped debuggee to the layers that
// evaluate the breakpoint condition and print the result value, which the tests double, so the thread has no
// behavior of its own.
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

    HRESULT STDMETHODCALLTYPE CreateEval(ICorDebugEval ** /*ppEval*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Value of a fake debuggee. The breakpoint helpers pass the result value of a breakpoint condition to the layers
// that report the display type name and print the value, which the tests double, so the value has no behavior of
// its own.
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

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Module of a fake debuggee. The breakpoint helpers read the base address of the module, which identifies the
// module of a breakpoint location, the function of a method token, which the breakpoint helpers activate and
// inspect, and the metadata import interface of the module, which the breakpoint helpers read the custom
// attributes of a method through.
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

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetBaseAddress(CORDB_ADDRESS *pAddress) override
    {
        ++getBaseAddressCalls;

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

    // Reports the function that the test configured for the method token, the way the managed debugging API
    // reports the function of a method of the module. A module without a function for the token reports a
    // failure, which leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetFunctionFromToken(mdMethodDef methodDef, ICorDebugFunction **ppFunction) override
    {
        getFunctionRequests.push_back(methodDef);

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
            *ppFunction = nullptr;
            return E_FAIL;
        }

        *ppFunction = findIt->second;
        findIt->second->AddRef();
        return S_OK;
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

    HRESULT STDMETHODCALLTYPE GetEditAndContinueSnapshot(ICorDebugEditAndContinueSnapshot ** /*ppSnapshot*/) override
    {
        return E_NOTIMPL;
    }

    // Only the metadata import interface is served, so a module without metadata reports no metadata at all.
    HRESULT STDMETHODCALLTYPE GetMetaDataInterface(REFIID riid, IUnknown **ppObj) override
    {
        ++getMetaDataInterfaceCalls;

        if (FAILED(getMetaDataInterfaceResult))
        {
            return getMetaDataInterfaceResult;
        }

        if (ppObj == nullptr)
        {
            return E_INVALIDARG;
        }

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

    // The base address of the module, reported by GetBaseAddress().
    CORDB_ADDRESS baseAddress{0};

    // The functions of the methods of the module, reported by GetFunctionFromToken() and keyed by the token of the
    // method. A method without an entry has no function, the way a token that is not a method of the module cannot
    // be resolved.
    std::map<mdMethodDef, ICorDebugFunction *> functions;

    // The metadata import that GetMetaDataInterface() reports, or nullptr when the module has no metadata.
    IMetaDataImport *pMetaDataImport{nullptr};

    // The function tokens passed to GetFunctionFromToken(), in call order.
    std::vector<mdMethodDef> getFunctionRequests;

    // Results of the methods that a test can force to fail.
    HRESULT getBaseAddressResult{S_OK};
    HRESULT getFunctionFromTokenResult{S_OK};
    HRESULT getMetaDataInterfaceResult{S_OK};

    // The numbers of the GetBaseAddress() and GetMetaDataInterface() calls.
    size_t getBaseAddressCalls{0};
    size_t getMetaDataInterfaceCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function breakpoint of a fake debuggee. The breakpoint helpers compare the function and the IL offset of the
// breakpoint with the code points of the debugger, resolve the native address of the breakpoint and activate and
// deactivate the breakpoint, which the registry of the breakpoint helpers does for the managed breakpoints.
class FakeFunctionBreakpoint final : public ICorDebugFunctionBreakpoint
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugBreakpoint)
        {
            *ppvObject = static_cast<ICorDebugBreakpoint *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugFunctionBreakpoint)
        {
            *ppvObject = static_cast<ICorDebugFunctionBreakpoint *>(this);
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

    // ICorDebugBreakpoint

    // Records the activation request and reports the state that the test configured, the way the managed debugging
    // API activates and deactivates the breakpoint of the runtime.
    HRESULT STDMETHODCALLTYPE Activate(BOOL bActive) override
    {
        activateRequests.push_back(bActive);

        if (FAILED(activateResult))
        {
            return activateResult;
        }

        isActive = (bActive != FALSE);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE IsActive(BOOL *pbActive) override
    {
        if (pbActive == nullptr)
        {
            return E_INVALIDARG;
        }

        *pbActive = isActive ? TRUE : FALSE;
        return S_OK;
    }

    // ICorDebugFunctionBreakpoint

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetFunction(ICorDebugFunction **ppFunction) override
    {
        ++getFunctionCalls;

        if (FAILED(getFunctionResult))
        {
            return getFunctionResult;
        }

        if (ppFunction == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppFunction = pFunction;
        if (pFunction != nullptr)
        {
            pFunction->AddRef();
        }

        return S_OK;
    }

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetOffset(ULONG32 *pnOffset) override
    {
        ++getOffsetCalls;

        if (FAILED(getOffsetResult))
        {
            return getOffsetResult;
        }

        if (pnOffset == nullptr)
        {
            return E_INVALIDARG;
        }

        *pnOffset = ilOffset;
        return S_OK;
    }

    // Whether the breakpoint is active, reported by IsActive().
    bool isActive{false};

    // The function of the code point of the breakpoint, reported by GetFunction(), and the IL offset of the code
    // point, reported by GetOffset().
    ICorDebugFunction *pFunction{nullptr};
    uint32_t ilOffset{0};

    // The activation requests of Activate(), in call order.
    std::vector<BOOL> activateRequests;

    // Results of the methods that a test can force to fail.
    HRESULT activateResult{S_OK};
    HRESULT getFunctionResult{S_OK};
    HRESULT getOffsetResult{S_OK};

    // The numbers of the GetFunction() and GetOffset() calls.
    size_t getFunctionCalls{0};
    size_t getOffsetCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// IL code of a fake method. The breakpoint helpers create the breakpoints of a method through the IL code, which
// the code object owns: like the registry of the real breakpoint helpers, the code object keeps its own reference
// to every breakpoint that it creates, so the caller owns a reference of its own.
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

    HRESULT STDMETHODCALLTYPE GetAddress(CORDB_ADDRESS * /*pStart*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 * /*pcBytes*/) override
    {
        return E_NOTIMPL;
    }

    // Creates a breakpoint of the IL code at `offset`: the breakpoint belongs to the code object, which keeps its
    // own reference, and reports a reference of its own to the caller, the way the managed debugging API creates a
    // breakpoint of the runtime.
    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ULONG32 offset, ICorDebugFunctionBreakpoint **ppBreakpoint) override
    {
        createBreakpointRequests.push_back(offset);

        if (FAILED(createBreakpointResult))
        {
            return createBreakpointResult;
        }

        if (ppBreakpoint == nullptr)
        {
            return E_INVALIDARG;
        }

        createdBreakpoints.emplace_back();
        FakeFunctionBreakpoint &breakpoint = createdBreakpoints.back();
        breakpoint.pFunction = pFunction;
        breakpoint.ilOffset = offset;
        breakpoint.activateResult = breakpointActivateResult;
        breakpoint.AddRef();
        *ppBreakpoint = &breakpoint;
        return S_OK;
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

    HRESULT STDMETHODCALLTYPE GetILToNativeMapping(ULONG32 /*cMap*/, ULONG32 * /*pcMap*/,
                                                   COR_DEBUG_IL_TO_NATIVE_MAP * /*map*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetEnCRemapSequencePoints(ULONG32 /*cMap*/, ULONG32 * /*pcMap*/,
                                                        ULONG32 * /*offsets*/) override
    {
        return E_NOTIMPL;
    }

    // The function whose IL code the code object serves, which the breakpoints that the code object creates report.
    ICorDebugFunction *pFunction{nullptr};

    // The breakpoints that CreateBreakpoint() created, in call order.
    std::deque<FakeFunctionBreakpoint> createdBreakpoints;

    // The IL offsets passed to CreateBreakpoint(), in call order.
    std::vector<uint32_t> createBreakpointRequests;

    // Result of CreateBreakpoint() that a test can force to fail.
    HRESULT createBreakpointResult{S_OK};

    // Result of the Activate() requests of the breakpoints that CreateBreakpoint() creates, which a test sets to
    // fail the activation of a new breakpoint.
    HRESULT breakpointActivateResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function (method) of a fake module. The breakpoint helpers compare the module and the method token of the
// function with the code point of a breakpoint, which the IL offset of the breakpoint completes, read the IL code
// of the function to create breakpoints, and read the Just My Code status of the function (ICorDebugFunction2) to
// skip the methods that are not user code.
class FakeFunction final : public ICorDebugFunction, public ICorDebugFunction2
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

        if (riid == IID_ICorDebugFunction2 && supportsFunction2)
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

    // ICorDebugFunction

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetModule(ICorDebugModule **ppModule) override
    {
        ++getModuleCalls;

        if (FAILED(getModuleResult))
        {
            return getModuleResult;
        }

        if (ppModule == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppModule = pModule;
        if (pModule != nullptr)
        {
            pModule->AddRef();
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetClass(ICorDebugClass ** /*ppClass*/) override
    {
        return E_NOTIMPL;
    }

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetToken(mdMethodDef *pMethodDef) override
    {
        ++getTokenCalls;

        if (FAILED(getTokenResult))
        {
            return getTokenResult;
        }

        if (pMethodDef == nullptr)
        {
            return E_INVALIDARG;
        }

        *pMethodDef = methodDef;
        return S_OK;
    }

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetILCode(ICorDebugCode **ppCode) override
    {
        ++getILCodeCalls;

        if (FAILED(getILCodeResult))
        {
            return getILCodeResult;
        }

        if (ppCode == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppCode = pCode;
        if (pCode != nullptr)
        {
            pCode->AddRef();
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNativeCode(ICorDebugCode ** /*ppCode*/) override
    {
        return E_NOTIMPL;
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

    // ICorDebugFunction2

    HRESULT STDMETHODCALLTYPE SetJMCStatus(BOOL /*bIsJustMyCode*/) override
    {
        return E_NOTIMPL;
    }

    // Reports the Just My Code status that the test configured, the way the managed debugging API reports whether
    // the method is user code. A failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetJMCStatus(BOOL *pbIsJustMyCode) override
    {
        ++getJMCStatusCalls;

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

    // The module of the method, reported by GetModule(), or nullptr when the method has no module.
    FakeModule *pModule{nullptr};

    // The token of the method, reported by GetToken().
    mdMethodDef methodDef{mdMethodDefNil};

    // The IL code of the method, reported by GetILCode(), or nullptr when the method has no IL code.
    ICorDebugCode *pCode{nullptr};

    // Whether QueryInterface() reports the Just My Code interface of the function, and the status that
    // GetJMCStatus() reports.
    bool supportsFunction2{true};
    BOOL jmcStatus{TRUE};

    // Results of the methods that a test can force to fail.
    HRESULT getModuleResult{S_OK};
    HRESULT getTokenResult{S_OK};
    HRESULT getILCodeResult{S_OK};
    HRESULT getJMCStatusResult{S_OK};

    // The numbers of the GetModule(), GetToken(), GetILCode() and GetJMCStatus() calls.
    size_t getModuleCalls{0};
    size_t getTokenCalls{0};
    size_t getILCodeCalls{0};
    size_t getJMCStatusCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// -----------------------------------------------------------------------------
// Layer doubles
// -----------------------------------------------------------------------------

// The state of the doubles of the layers that the breakpoint helpers call: the expression evaluation that evaluates
// the breakpoint condition, the metadata helpers that report the display type name of the result and the native
// address of a code point, and the value printer that prints the result. The doubles record the requests of the
// breakpoint helpers and return the results stored here, so a test sets up the debuggee and checks which requests
// the breakpoint helpers made. The stub is reset before and after every test.
struct InternalHelpersStub
{
    // A request of EvaluateExpression().
    struct EvaluateRequest
    {
        ICorDebugThread *pThread{nullptr};
        FrameLevel frameLevel{0};
        std::string expression;
        FormatSpecifier specifier{FormatSpecifier::None};
        ICorDebugValue *pForcedThisValue{nullptr};
    };

    // The requests of EvaluateExpression(), in call order.
    std::vector<EvaluateRequest> evaluateRequests;
    // The result of EvaluateExpression() that a test can force to fail.
    HRESULT evaluateResult{S_OK};
    // The error text that a failed evaluation reports in the output of the caller.
    std::string evaluateError;
    // The value that a successful evaluation reports, or nullptr when the expression yields no value.
    ICorDebugValue *pEvaluateResultValue{nullptr};

    // The requests of GetFQDisplayTypeName(), in call order.
    std::vector<ICorDebugValue *> displayTypeNameRequests;
    // The result of GetFQDisplayTypeName() that a test can force to fail.
    HRESULT getFQDisplayTypeNameResult{S_OK};
    // The display type name of the value, reported by a successful GetFQDisplayTypeName().
    std::string displayTypeName;

    // A request of PrintValue().
    struct PrintValueRequest
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugValue *pValue{nullptr};
        FormatSpecifier specifier{FormatSpecifier::None};
    };

    // The requests of PrintValue(), in call order.
    std::vector<PrintValueRequest> printValueRequests;
    // The result of PrintValue() that a test can force to fail.
    HRESULT printValueResult{S_OK};
    // The text of the printed value, reported by a successful PrintValue().
    std::string printedValue;

    // A request of GetNativeAddress().
    struct NativeAddressRequest
    {
        ICorDebugFunction *pFunction{nullptr};
        uint32_t ilOffset{0};
    };

    // The requests of GetNativeAddress(), in call order.
    std::vector<NativeAddressRequest> nativeAddressRequests;
    // The result of GetNativeAddress() that a test can force to fail.
    HRESULT getNativeAddressResult{S_OK};
    // The native address of the code point, reported by a successful GetNativeAddress().
    CORDB_ADDRESS nativeAddress{0};
};

// Returns the state of the doubles of the layers that the breakpoint helpers call.
InternalHelpersStub &GetStub();

} // namespace InternalHelpersTestUtil

#endif // UNIT_TESTS_DEBUGGER_BREAKPOINTS_INTERNAL_HELPERS_TEST_UTIL_H
