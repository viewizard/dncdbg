// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINTS_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINTS_TEST_UTIL_H

// Test doubles and helpers of the breakpoints facade tests (src/debugger/breakpoints/breakpoints.cpp).
//
// The breakpoints facade hides the breakpoint layers from the rest of the debugger code: it passes the breakpoint
// requests of the protocol to the source, the function and the exception breakpoint layers, hands the breakpoint ID
// sequence to the layers, forwards the managed callbacks to the layers and disables the breakpoints of the
// application domains of a process. The helpers of this file serve that data to the facade under test:
// - BreakpointsStub holds the calls of the facade to the breakpoint layers and the results that the doubles of the
//   layers report (see breakpoints_test_stub.cpp);
// - FakeProcess, FakeAppDomainEnum, FakeAppDomain, FakeBreakpointEnum and FakeBreakpoint are the process and the
//   breakpoints of a fake debuggee, which the facade disables before the debugger detaches from or terminates the
//   debuggee;
// - FakeThread, FakeFrame and FakeFunction are the thread of a stopped debuggee and its active frame, whose Just My
//   Code status the facade reads to ignore a breakpoint in non-user code;
// - FakeModule is the loaded module whose breakpoints the facade hands to the breakpoint layers.
//
// The breakpoint layers are replaced by the doubles of breakpoints_test_stub.cpp, since the tests check the requests of
// the facade instead of the behavior of the layers, which the other test suites cover. The doubles are created and
// owned by the tests, because the tests wire the objects together explicitly: the member variables of a double are
// public, so a test sets up the debuggee directly and checks what the facade requested. The doubles keep the reference
// count of the object, but a release of the last reference never destroys the object, so a test keeps using the objects
// it created. The interface methods that the facade does not use return E_NOTIMPL.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/protocol.h"
#include "types/types.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace BreakpointsTestUtil
{

using DNCDbg::Breakpoint;
using DNCDbg::ExceptionBreakpoint;
using DNCDbg::ExceptionCallbackType;
using DNCDbg::FunctionBreakpoint;
using DNCDbg::Source;
using DNCDbg::SourceBreakpoint;
using DNCDbg::ThreadId;

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL), so the QueryInterface() doubles
// compare the requested interface ID with this value themselves.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// Breakpoint of a fake debuggee. The facade disables every breakpoint of every application domain of a process before
// the debugger detaches from or terminates the debuggee, so a test prepares the breakpoints of the domains and checks
// the activation states that they receive.
class FakeBreakpoint final : public ICorDebugBreakpoint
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

    HRESULT STDMETHODCALLTYPE Activate(BOOL bActive) override
    {
        activationStates.push_back(bActive);
        return activateResult;
    }

    HRESULT STDMETHODCALLTYPE IsActive(BOOL * /*pbActive*/) override
    {
        return E_NOTIMPL;
    }

    // The activation states passed to Activate(), in call order.
    std::vector<BOOL> activationStates;

    // Result of the method that a test can force to fail. The facade does not check the result, so a failed
    // deactivation does not stop the deactivation of the other breakpoints.
    HRESULT activateResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Enumerator of the breakpoints of a fake application domain. The facade fetches the breakpoints one at a time, the
// same way the managed debugging API serves the enumeration.
class FakeBreakpointEnum final : public ICorDebugBreakpointEnum
{
  public:

    // Sets the breakpoints to enumerate and rewinds the enumeration.
    void Prepare(const std::vector<ICorDebugBreakpoint *> &breakpoints)
    {
        domainBreakpoints = breakpoints;
        next = 0;
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugBreakpointEnum)
        {
            *ppvObject = static_cast<ICorDebugBreakpointEnum *>(this);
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

    // ICorDebugBreakpointEnum

    HRESULT STDMETHODCALLTYPE Next(ULONG celt, ICorDebugBreakpoint **values, ULONG *pceltFetched) override
    {
        ++nextCalls;

        if (pceltFetched == nullptr || (celt != 0 && values == nullptr))
        {
            return E_INVALIDARG;
        }

        *pceltFetched = 0;
        if (FAILED(nextResult))
        {
            return nextResult;
        }

        while (*pceltFetched < celt && next < domainBreakpoints.size())
        {
            values[*pceltFetched] = domainBreakpoints.at(next);
            values[*pceltFetched]->AddRef();
            ++*pceltFetched;
            ++next;
        }

        // Like the managed debugging API, the enumeration reports S_FALSE when it has no more breakpoints to report.
        return (*pceltFetched == celt) ? S_OK : exhaustedResult;
    }

    // The breakpoints of the domain, in the order that the domain reports them, and the position of the next
    // breakpoint to report.
    std::vector<ICorDebugBreakpoint *> domainBreakpoints;
    size_t next{0};

    // The number of Next() calls.
    size_t nextCalls{0};

    // Result of the method that a test can force to fail, and the result that Next() reports once there are no more
    // breakpoints to report. Like other enumerators, the enumeration reports its end with S_FALSE, and a test can make
    // it report a success code without a breakpoint.
    HRESULT nextResult{S_OK};
    HRESULT exhaustedResult{S_FALSE};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Application domain of a fake debuggee. The domain reports the breakpoints that the test prepared, so the facade
// disables them when the debuggee detaches or terminates.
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

    // ICorDebugAppDomain

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess ** /*ppProcess*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateAssemblies(ICorDebugAssemblyEnum ** /*ppAssemblies*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetModuleFromMetaDataInterface(IUnknown * /*pIMetaData*/,
                                                             ICorDebugModule ** /*ppModule*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateBreakpoints(ICorDebugBreakpointEnum **ppBreakpoints) override
    {
        if (ppBreakpoints == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppBreakpoints = nullptr;
        if (FAILED(enumerateBreakpointsResult))
        {
            return enumerateBreakpointsResult;
        }

        breakpointEnum.Prepare(breakpoints);
        *ppBreakpoints = &breakpointEnum;
        breakpointEnum.AddRef();
        return S_OK;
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

    // The breakpoints of the domain, in the order that the domain reports them.
    std::vector<ICorDebugBreakpoint *> breakpoints;

    // The enum that serves the breakpoint enumeration. The facade enumerates the breakpoints of one domain at a time,
    // so the domain owns a single enum object.
    FakeBreakpointEnum breakpointEnum;

    // Result of the method that a test can force to fail.
    HRESULT enumerateBreakpointsResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Enumerator of the application domains of a fake debuggee. The facade fetches the domains one at a time, the same way
// the managed debugging API serves the enumeration.
class FakeAppDomainEnum final : public ICorDebugAppDomainEnum
{
  public:

    // Sets the domains to enumerate and rewinds the enumeration.
    void Prepare(const std::vector<ICorDebugAppDomain *> &domains)
    {
        appDomains = domains;
        next = 0;
    }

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
        ++nextCalls;

        if (pceltFetched == nullptr || (celt != 0 && values == nullptr))
        {
            return E_INVALIDARG;
        }

        *pceltFetched = 0;
        if (FAILED(nextResult))
        {
            return nextResult;
        }

        while (*pceltFetched < celt && next < appDomains.size())
        {
            values[*pceltFetched] = appDomains.at(next);
            values[*pceltFetched]->AddRef();
            ++*pceltFetched;
            ++next;
        }

        // Like the managed debugging API, the enumeration reports S_FALSE when it has no more domains to report.
        return (*pceltFetched == celt) ? S_OK : exhaustedResult;
    }

    // The domains to enumerate, in the order that the process reports them, and the position of the next domain to
    // report.
    std::vector<ICorDebugAppDomain *> appDomains;
    size_t next{0};

    // The number of Next() calls.
    size_t nextCalls{0};

    // Result of the method that a test can force to fail, and the result that Next() reports once there are no more
    // domains to report. Like other enumerators, the enumeration reports its end with S_FALSE, and a test can make it
    // report a success code without a domain.
    HRESULT nextResult{S_OK};
    HRESULT exhaustedResult{S_FALSE};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Process of a fake debuggee. The process reports the application domains that the test prepared, so the facade
// disables the breakpoints of every domain when the debugger detaches from or terminates the debuggee.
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

    // ICorDebugProcess

    HRESULT STDMETHODCALLTYPE GetID(DWORD * /*pdwProcessId*/) override
    {
        return E_NOTIMPL;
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
        if (ppAppDomains == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppAppDomains = nullptr;
        if (FAILED(enumerateAppDomainsResult))
        {
            return enumerateAppDomainsResult;
        }

        appDomainEnum.Prepare(domains);
        *ppAppDomains = &appDomainEnum;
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

    // The application domains of the process, in the order that the domain enumeration reports them.
    std::vector<ICorDebugAppDomain *> domains;

    // The enum that serves the domain enumeration. The facade enumerates the domains of one process at a time, so the
    // process owns a single enum object.
    FakeAppDomainEnum appDomainEnum;

    // Result of the method that a test can force to fail.
    HRESULT enumerateAppDomainsResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Module of a fake debuggee. The facade passes the loaded and the unloaded module to the breakpoint layers, so a test
// checks that every layer received the module.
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

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function (method) of a fake debuggee. The function reports the Just My Code status of the method
// (ICorDebugFunction2), which the facade reads to ignore a breakpoint in non-user code. A function without the
// interface cannot be checked, the way a native or a dynamic method has no Just My Code interface, so the facade
// treats a breakpoint of such a method as a breakpoint of user code.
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

    HRESULT STDMETHODCALLTYPE GetModule(ICorDebugModule ** /*ppModule*/) override
    {
        return E_NOTIMPL;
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

    // Whether QueryInterface() reports the Just My Code interface of the function, and the status that GetJMCStatus()
    // reports.
    bool supportsFunction2{true};
    BOOL jmcStatus{TRUE};

    // Result of the method that a test can force to fail.
    HRESULT getJMCStatusResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Frame of a fake debuggee. The frame serves the function that it executes, which the facade reads to resolve the Just
// My Code status of the method of the frame.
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

    // The function that the frame executes, reported by GetFunction().
    FakeFunction *pFunction{nullptr};

    // Result of the method that a test can force to fail.
    HRESULT getFunctionResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of a fake debuggee. The thread reports the active frame that the test prepared, whose Just My Code status the
// facade reads to ignore a breakpoint in non-user code.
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

    // The active frame of the thread, reported by GetActiveFrame(), or nullptr when the thread has no active frame.
    ICorDebugFrame *pActiveFrame{nullptr};

    // Result of the method that a test can force to fail.
    HRESULT getActiveFrameResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// The state of the test doubles of the breakpoints facade tests. The doubles of the breakpoint layers record the calls
// of the facade here and return the results stored here, so a test configures the results it needs and checks which
// layers the facade called, with which arguments and in which order.
struct BreakpointsStub
{
    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The names of the calls, in call order.
    std::vector<std::string_view> callLog;

    // The threads passed to BreakBreakpoint::SetLastStoppedIlOffset(), in call order.
    std::vector<ICorDebugThread *> lastStoppedIlOffsetRequests;

    // The arguments of BreakBreakpoint::ManagedCallbackBreak(), in call order.
    struct BreakRequest
    {
        ICorDebugThread *pThread{nullptr};
        ThreadId lastStoppedThreadId;
    };
    std::vector<BreakRequest> breakRequests;

    // The arguments of SetFunctionBreakpoints(), in call order.
    struct SetFunctionBreakpointsRequest
    {
        bool haveProcess{false};
        std::vector<FunctionBreakpoint> functionBreakpoints;
    };
    std::vector<SetFunctionBreakpointsRequest> setFunctionBreakpointsRequests;

    // The arguments of SetSourceBreakpoints(), in call order.
    struct SetSourceBreakpointsRequest
    {
        bool haveProcess{false};
        Source source;
        std::vector<SourceBreakpoint> sourceBreakpoints;
    };
    std::vector<SetSourceBreakpointsRequest> setSourceBreakpointsRequests;

    // The arguments of SetExceptionBreakpoints(), in call order.
    struct SetExceptionBreakpointsRequest
    {
        std::vector<ExceptionBreakpoint> exceptionBreakpoints;
    };
    std::vector<SetExceptionBreakpointsRequest> setExceptionBreakpointsRequests;

    // The breakpoint IDs that the Set*Breakpoints() doubles requested through the ID callback of the facade, in
    // request order.
    std::vector<uint32_t> requestedIds;

    // The arguments of CheckBreakpointHit(), in call order. The entry breakpoint check receives the breakpoint only,
    // while the source and the function breakpoint checks receive the thread and the breakpoint of the hit.
    struct CheckBreakpointHitRequest
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugBreakpoint *pBreakpoint{nullptr};
    };
    std::vector<ICorDebugBreakpoint *> entryCheckRequests;
    std::vector<CheckBreakpointHitRequest> sourceCheckRequests;
    std::vector<CheckBreakpointHitRequest> functionCheckRequests;

    // The modules passed to ManagedCallbackLoadModule(), in call order.
    std::vector<ICorDebugModule *> entryLoadModuleRequests;
    std::vector<ICorDebugModule *> functionLoadModuleRequests;
    std::vector<ICorDebugModule *> sourceLoadModuleRequests;

    // The modules passed to ManagedCallbackUnloadModule(), in call order.
    std::vector<ICorDebugModule *> functionUnloadModuleRequests;
    std::vector<ICorDebugModule *> sourceUnloadModuleRequests;

    // The threads passed to GetExceptionInfo() and to ManagedCallbackExitThread(), in call order.
    std::vector<ICorDebugThread *> getExceptionInfoRequests;
    std::vector<ICorDebugThread *> exitThreadRequests;

    // The arguments of ManagedCallbackException(), in call order.
    struct ExceptionCallbackRequest
    {
        ICorDebugThread *pThread{nullptr};
        ExceptionCallbackType eventType{ExceptionCallbackType::Unknown};
    };
    std::vector<ExceptionCallbackRequest> exceptionCallbackRequests;

    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The results of the breakpoint layers, which a test can force to fail.
    HRESULT breakResult{S_OK};
    HRESULT setFunctionBreakpointsResult{S_OK};
    HRESULT setSourceBreakpointsResult{S_OK};
    HRESULT setExceptionBreakpointsResult{S_OK};
    HRESULT entryCheckResult{S_FALSE};
    HRESULT sourceCheckResult{S_FALSE};
    HRESULT functionCheckResult{S_FALSE};
    HRESULT entryLoadModuleResult{S_OK};
    HRESULT functionLoadModuleResult{S_OK};
    HRESULT sourceLoadModuleResult{S_OK};
    HRESULT functionUnloadModuleResult{S_OK};
    HRESULT sourceUnloadModuleResult{S_OK};
    HRESULT getExceptionInfoResult{S_OK};
    HRESULT exceptionCallbackResult{S_OK};
    HRESULT exitThreadResult{S_OK};

    // The breakpoints that the Set*Breakpoints() doubles report for a request.
    std::vector<Breakpoint> breakpoints;

    // The breakpoint IDs that the source and the function breakpoint layers report for a hit, which the layers append
    // to the hit breakpoint IDs of the caller.
    std::vector<uint32_t> sourceHitBreakpointIds;
    std::vector<uint32_t> functionHitBreakpointIds;

    // The exception info that the GetExceptionInfo() double reports for a request: the exception type name, the
    // description and the break mode of the exception.
    std::string exceptionId;
    std::string exceptionDescription;
    std::string exceptionBreakMode;
};

// Returns the state of the doubles of the breakpoints facade tests. The doubles and the tests share it, because the
// facade calls the breakpoint layers through their free functions.
BreakpointsStub &GetStub();

// Adds the name of a call to the call log of the stub.
inline void LogCall(std::string_view name)
{
    GetStub().callLog.push_back(name);
}

} // namespace BreakpointsTestUtil

#endif // UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINTS_TEST_UTIL_H
