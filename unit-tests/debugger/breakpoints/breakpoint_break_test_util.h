// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINT_BREAK_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINT_BREAK_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) for the break breakpoint tests.
//
// The break breakpoint layer tracks the code point of the last stop of the debug session and reports whether a break
// event of the debuggee (Debugger.Break()) is a duplicate stop event of that code point: it reads the active frame of
// the thread that reported the break, resolves the Just My Code status of the method of the frame, and compares the
// code point of the frame with the code point of the last stop. The doubles below serve that debuggee to the break
// breakpoint layer under test, so a test builds the thread it needs:
// - FakeThread reports the thread ID and the active frame of the thread;
// - FakeFrame is the active frame of a thread: the frame interfaces that it supports, its function, its method
//   token and the IL offset of its instruction pointer;
// - FakeFunction serves the module of the method and the Just My Code status of the method (ICorDebugFunction2);
// - FakeModule serves the base address of the module, which identifies the module of a code point.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the
// member variables of a double are public, so a test sets up the debuggee directly and checks what the break
// breakpoint layer requested. The doubles keep the reference count of the object, but they are never destroyed by a
// release of the last reference, so a test can keep using them. The interface methods that the break breakpoint
// layer does not use return E_NOTIMPL.
//
// The thread ID is resolved through the threads layer, which the callbacks queue test stub doubles (see
// callbacksqueue_test_stub.cpp): the double reads the thread ID of the thread double, the same way as the real
// threads layer. The sequence points of the code points come from the real debug info layer, which the debuginfo
// test stub drives: a test registers the module symbols and the PDB reader sequence points it needs through
// DebugInfoTestUtil.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include <cstddef>
#include <cstdint>

namespace BreakpointBreakTestUtil
{

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL), so the QueryInterface() doubles
// compare the requested interface ID with this value themselves.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// Module of a fake debuggee. The break breakpoint layer resolves the module of a code point by the base address of the
// module, so a test sets the base address to the address of the module whose symbols the debug info layer has
// loaded.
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

    HRESULT STDMETHODCALLTYPE GetMetaDataInterface(REFIID /*riid*/, IUnknown ** /*ppObj*/) override
    {
        return E_NOTIMPL;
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

    // Result of the method that a test can force to fail.
    HRESULT getBaseAddressResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function (method) of a fake module. The function serves the module of the method, which identifies the module of
// the code point of the frame, and the Just My Code status of the method (ICorDebugFunction2), which the break
// breakpoint layer reads to ignore a break outside of user code.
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
            *ppModule = nullptr;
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

    // The module of the function, reported by GetModule().
    FakeModule *pModule{nullptr};

    // Whether QueryInterface() reports the Just My Code interface of the function, and the status that
    // GetJMCStatus() reports.
    bool supportsFunction2{true};
    BOOL jmcStatus{TRUE};

    // Results of the methods that a test can force to fail.
    HRESULT getModuleResult{S_OK};
    HRESULT getJMCStatusResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Frame of a fake debuggee. The frame serves the function that it executes, its method token and the IL offset of the
// instruction pointer of the IL frame, which make up the code point of the frame, and tells an IL frame from a native
// frame by the interface that QueryInterface() reports.
class FakeFrame final : public ICorDebugILFrame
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

        if (riid == IID_ICorDebugILFrame && supportsILFrame)
        {
            *ppvObject = static_cast<ICorDebugILFrame *>(this);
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

        // A native or an internal frame executes no managed method, so it has no function.
        if (pFunction == nullptr)
        {
            *ppFunction = nullptr;
            return E_FAIL;
        }

        *ppFunction = pFunction;
        pFunction->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetFunctionToken(mdMethodDef *pToken) override
    {
        if (FAILED(getFunctionTokenResult))
        {
            return getFunctionTokenResult;
        }

        if (pToken == nullptr)
        {
            return E_INVALIDARG;
        }

        *pToken = functionToken;
        return S_OK;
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

    // ICorDebugILFrame

    HRESULT STDMETHODCALLTYPE GetIP(ULONG32 *pnOffset, CorDebugMappingResult *pMappingResult) override
    {
        if (FAILED(getIpResult))
        {
            return getIpResult;
        }

        if (pnOffset == nullptr || pMappingResult == nullptr)
        {
            return E_INVALIDARG;
        }

        *pnOffset = ilOffset;
        *pMappingResult = mappingResult;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetIP(ULONG32 /*nOffset*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateLocalVariables(ICorDebugValueEnum ** /*ppValueEnum*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetLocalVariable(DWORD /*dwIndex*/, ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateArguments(ICorDebugValueEnum ** /*ppValueEnum*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetArgument(DWORD /*dwIndex*/, ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetStackDepth(ULONG32 * /*pDepth*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetStackValue(DWORD /*dwIndex*/, ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CanSetIP(ULONG32 /*nOffset*/) override
    {
        return E_NOTIMPL;
    }

    // Whether QueryInterface() reports the IL frame interface of the frame: a frame without the interface is a
    // native frame, which has no IL offset.
    bool supportsILFrame{true};

    // The function that the frame executes, reported by GetFunction(), and the method token reported by
    // GetFunctionToken().
    FakeFunction *pFunction{nullptr};
    mdMethodDef functionToken{mdMethodDefNil};

    // The IL offset and the mapping result of the instruction pointer of the IL frame, reported by GetIP().
    uint32_t ilOffset{0};
    CorDebugMappingResult mappingResult{MAPPING_EXACT};

    // Results of the methods that a test can force to fail.
    HRESULT getFunctionResult{S_OK};
    HRESULT getFunctionTokenResult{S_OK};
    HRESULT getIpResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of a fake debuggee. The thread reports the thread ID that a test configured and the active frame that the
// break breakpoint layer reads the code point of the break from, and records the requests, so a test checks when the
// break breakpoint layer asks the thread for its ID and for its active frame.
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

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetID(DWORD *pdwThreadId) override
    {
        ++getIdCalls;

        if (pdwThreadId == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getIdResult))
        {
            return getIdResult;
        }

        *pdwThreadId = threadId;
        return S_OK;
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

    // Like the managed debugging API for a thread that runs native code, a thread without an active frame reports a
    // null frame.
    HRESULT STDMETHODCALLTYPE GetActiveFrame(ICorDebugFrame **ppFrame) override
    {
        if (FAILED(getActiveFrameResult))
        {
            return getActiveFrameResult;
        }

        if (ppFrame == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppFrame = pActiveFrame;
        if (pActiveFrame != nullptr)
        {
            pActiveFrame->AddRef();
        }

        return S_OK;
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

    // The thread ID reported by GetID().
    DWORD threadId{0};

    // The active frame of the thread, reported by GetActiveFrame(), or nullptr when the thread has no active frame.
    ICorDebugFrame *pActiveFrame{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getIdResult{S_OK};
    HRESULT getActiveFrameResult{S_OK};

    // The number of GetID() calls.
    size_t getIdCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace BreakpointBreakTestUtil

#endif // UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINT_BREAK_TEST_UTIL_H
