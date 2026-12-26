// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNITTESTS_DEBUGGER_MANAGEDCALLBACK_TEST_UTIL_H
#define UNITTESTS_DEBUGGER_MANAGEDCALLBACK_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the managed callback tests.
//
// The managed callback object receives the callbacks of the CLR and translates them into the debugger layer
// calls, the callbacks queue entries and the DAP events. The doubles below serve the callbacks: the fake
// controller, the fake process, the fake application domain, the fake domain enumerator, the fake thread, the fake
// module, the fake frame, the fake function and the fake evaluation report the state that a test configured and keep
// the reference count of the objects, so a test can check the state of the debuggee (the continue requests, the
// references that the callbacks hold, the number of the frame lookups) after a callback. The doubles of the debugger
// layers that the callbacks call (see managedcallback_test_stub.cpp) record the calls in ManagedCallbackStub and
// return the results stored there, so a test controls the results of every layer and checks the interaction of the
// callbacks with the layers.
//
// The managed callback tests use the real callbacks queue, debug info, module and DAP event layers, so the
// doubles of the layers that the callbacks queue and the debug info layer call are the doubles of the callbacks
// queue tests and the debug info tests (see callbacksqueue_test_util.h and debuginfo_test_stub.h).
//
// Like the other debuggee doubles of the tests, the doubles below keep the reference count of the object, but
// they are never destroyed by a release of the last reference, so a test can keep using them. The interface
// methods that the code under test does not use return E_NOTIMPL.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/protocol.h"
#include "types/types.h"
#include "unittests/metadata/metadata_test_util.h"
#include "utils/utf.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

namespace ManagedCallbackTestUtil
{

using DNCDbg::ThreadId;

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL, and that source is not
// compiled into the tests, see managedcallback_test_stub.cpp), so the QueryInterface() doubles compare the
// requested interface ID with this value themselves.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// The state of the test doubles of the managed callback tests. The doubles of the debugger layers record the
// calls of the managed callbacks here and return the results stored here, so a test sets up the results it needs
// and checks which layers the callbacks called and in which order.
//
// The doubles are called from the test thread only: the callbacks queue dispatches the queued callbacks on its
// worker thread, and the layers that the worker thread calls are doubled by the callbacks queue tests (see
// callbacksqueue_test_stub.cpp). The doubles that record in this state are called directly by the managed
// callbacks, so the state needs no mutex of its own.
struct ManagedCallbackStub
{
    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The names of the calls, in call order. A test checks the whole sequence of the calls with CallLog(), or the
    // arguments of the calls that matter for the logic under test.
    std::vector<std::string_view> callLog;

    // The arguments of EvalWaiter::NotifyEvalComplete().
    struct EvalCompleteCall
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugEval *pEval{nullptr};
    };
    std::vector<EvalCompleteCall> evalCompleteCalls;

    // The threads passed to EvalWaiter::ManagedCallbackCustomNotification().
    std::vector<ICorDebugThread *> customNotificationThreads;

    // The modules passed to EvalWaiter::SetupCrossThreadDependencyNotificationClass().
    std::vector<ICorDebugModule *> crossThreadDependencyModules;

    // The arguments of Threads::Add().
    struct AddThreadCall
    {
        ICorDebugThread *pThread{nullptr};
        ThreadId threadId;
    };
    std::vector<AddThreadCall> addedThreads;

    // The threads passed to Threads::ChangeName().
    std::vector<ICorDebugThread *> renamedThreads;

    // The thread IDs passed to Threads::Remove().
    std::vector<ThreadId> removedThreads;

    // The threads passed to Breakpoints::ManagedCallbackExitThread().
    std::vector<ICorDebugThread *> exitThreadCallbacks;

    // The modules passed to Breakpoints::ManagedCallbackLoadModule() and Breakpoints::ManagedCallbackUnloadModule().
    std::vector<ICorDebugModule *> breakpointsLoadedModules;
    std::vector<ICorDebugModule *> breakpointsUnloadedModules;

    // The modules passed to SystemTypes::ManagedCallbackLoadModule().
    std::vector<ICorDebugModule *> systemTypesLoadedModules;

    // The modules passed to Walkers::ManagedCallbackLoadModule() and Walkers::ManagedCallbackUnloadModule().
    std::vector<ICorDebugModule *> walkersLoadedModules;
    std::vector<ICorDebugModule *> walkersUnloadedModules;

    // The modules passed to TypeProxy::ManagedCallbackUnloadModule().
    std::vector<ICorDebugModule *> typeProxyUnloadedModules;

    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // Results of the doubles that a test can force to fail. The managed callbacks ignore the results of the
    // debugger layer calls, so a test uses these results to check that a failed layer call does not stop the
    // callback from completing its work.
    HRESULT customNotificationResult{S_OK};
    HRESULT setupCrossThreadDependencyResult{S_OK};

    // Number of calls of Threads::InvalidateLastStoppedThread().
    int invalidateLastStoppedThreadCount{0};
};

// Returns the state of the doubles of the managed callback tests. The doubles and the tests share it, because
// the managed callbacks call the debugger layers through their free functions.
ManagedCallbackStub &GetStub();

// Adds the name of a call to the call log of the stub.
inline void LogCall(std::string_view name)
{
    GetStub().callLog.push_back(name);
}

// -----------------------------------------------------------------------------
// Fake debuggee objects
// -----------------------------------------------------------------------------

// Controller of the fake debuggee that is neither a process nor an application domain. The managed debugging API
// passes a process or an application domain as the controller of the callbacks, so the double rejects every interface
// lookup and serves the callbacks that check the controller through QueryInterface().
class FakeController final : public ICorDebugController
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID /*riid*/, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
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

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Enumerator of the application domains of the fake debuggee process. A test prepares the list of the domains
// to enumerate, and the code under test fetches the domains one at a time, the same way the managed debugging
// API serves the enumeration.
class FakeAppDomainEnum final : public ICorDebugAppDomainEnum
{
  public:

    // Sets the domains to enumerate and rewinds the position.
    void Prepare(const std::vector<ICorDebugAppDomain *> &domains)
    {
        appDomains.clear();
        appDomains.reserve(domains.size());
        appDomains.insert(appDomains.end(), domains.cbegin(), domains.cend());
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
        return (*pceltFetched == celt) ? S_OK : S_FALSE;
    }

    // The domains to enumerate, in the order that the fake process reported them, and the position of the next
    // domain to report.
    std::vector<ICorDebugAppDomain *> appDomains;
    size_t next{0};

    // Result of the method that a test can force to fail. A failed call reports no domain.
    HRESULT nextResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Process of the fake debuggee. The process reports the application domains and the memory image of the
// modules that the test configured and records the requests of the managed callbacks: the Continue() calls and
// the checks for queued callbacks. The image of the module is readable from the memory of the process starting
// at `imageBase`, so the debug info layer reads the PE headers of the module from it.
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

    HRESULT STDMETHODCALLTYPE Continue(BOOL fIsOutOfBand) override
    {
        continueCalls.push_back(fIsOutOfBand);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE IsRunning(BOOL * /*pbRunning*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE HasQueuedCallbacks(ICorDebugThread * /*pThread*/, BOOL *pbQueued) override
    {
        if (pbQueued == nullptr)
        {
            return E_INVALIDARG;
        }

        // A failed request reports that the process has no queued callbacks, the same way as a process without
        // queued callbacks.
        *pbQueued = SUCCEEDED(hasQueuedCallbacksResult) && reportQueuedCallbacks ? TRUE : FALSE;
        return hasQueuedCallbacksResult;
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

    // The process handle request fails, so the Windows exit code lookup reports the default exit code, the same
    // way as a process without a handle.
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

    HRESULT STDMETHODCALLTYPE ReadMemory(CORDB_ADDRESS address, DWORD size, BYTE *buffer, SIZE_T *read) override
    {
        if (read != nullptr)
        {
            *read = 0;
        }

        if (address < imageBase || address - imageBase > image.size() || size > image.size() - (address - imageBase))
        {
            return E_FAIL;
        }

        const auto offset = static_cast<size_t>(address - imageBase);
        if (size > 0)
        {
            std::memcpy(buffer, image.data() + offset, size);
        }

        if (read != nullptr)
        {
            *read = size;
        }

        return S_OK;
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

        appDomainEnum.Prepare(appDomains);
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

    // The memory image of the process: the bytes of `image` are readable starting at `imageBase`.
    std::vector<uint8_t> image;
    CORDB_ADDRESS imageBase{0};

    // The application domains of the process, in the order that the domain enumeration reports them, and the
    // enumerator that serves the enumeration. The process creation callback enumerates the domains one call at a
    // time, so the process owns a single enumerator object.
    std::vector<ICorDebugAppDomain *> appDomains;
    FakeAppDomainEnum appDomainEnum;

    // Set to make HasQueuedCallbacks() report that the process has queued callbacks. The callbacks queue continues
    // such a process instead of notifying the worker thread that it has to dispatch the queued callbacks.
    bool reportQueuedCallbacks{false};

    // Results of the methods that a test can force to fail.
    HRESULT enumerateAppDomainsResult{S_OK};
    HRESULT hasQueuedCallbacksResult{S_OK};

    // The flags of the Continue() calls, in call order.
    std::vector<BOOL> continueCalls;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Application domain of the fake debuggee. The domain reports the fake process of the debuggee and records the
// Continue() calls, so a test checks when the managed callbacks resume the process.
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

    HRESULT STDMETHODCALLTYPE Continue(BOOL fIsOutOfBand) override
    {
        continueCalls.push_back(fIsOutOfBand);
        return S_OK;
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

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess **ppProcess) override
    {
        if (ppProcess == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppProcess = nullptr;
        if (FAILED(getProcessResult) || pProcess == nullptr)
        {
            return FAILED(getProcessResult) ? getProcessResult : E_FAIL;
        }

        *ppProcess = pProcess;
        pProcess->AddRef();
        return S_OK;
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

    // The process of the domain.
    FakeProcess *pProcess{nullptr};

    // Result of the method that a test can force to fail.
    HRESULT getProcessResult{S_OK};

    // The flags of the Continue() calls, in call order.
    std::vector<BOOL> continueCalls;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of the fake debuggee process. The thread reports the ID and the process that the test configured, so
// the managed callbacks resolve the thread ID and the process of a thread. The managed callbacks report the
// thread events through the threads layer of the debugger, which is doubled by the callbacks queue tests (see
// callbacksqueue_test_util.h), so the thread does not record the requests of the code under test itself.
class FakeThread final : public ICorDebugThread
{
  public:

    explicit FakeThread(DWORD threadId_) noexcept
        : threadId(threadId_)
    {
    }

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
        if (ppProcess == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppProcess = nullptr;
        if (FAILED(getProcessResult) || pProcess == nullptr)
        {
            return FAILED(getProcessResult) ? getProcessResult : E_FAIL;
        }

        *ppProcess = pProcess;
        pProcess->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetID(DWORD *pdwThreadId) override
    {
        if (pdwThreadId == nullptr)
        {
            return E_INVALIDARG;
        }

        *pdwThreadId = threadId;
        return getIdResult;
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

    // The thread ID reported by GetID() and the process reported by GetProcess().
    DWORD threadId{0};
    FakeProcess *pProcess{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getIdResult{S_OK};
    HRESULT getProcessResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Module of the fake debuggee. The module reports the name and the address range that the test configured and
// serves the metadata import of the test, so the managed callbacks and the debug info layer read the module data
// through it. The module is an image of the fake process (see FakeProcess::image), so the debug info layer reads
// the debug directory of the module from the memory of the process.
//
// The module does not report the Just My Code interface (ICorDebugModule2), so the module layer does not change
// the JIT and Just My Code compilation flags of the module; the module layer itself is covered by the module
// tests.
class FakeModule final : public ICorDebugModule
{
  public:

    explicit FakeModule(FakeProcess &process_) noexcept
        : m_pProcess(&process_)
    {
    }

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

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess **ppProcess) override
    {
        if (ppProcess == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppProcess = m_pProcess;
        m_pProcess->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetBaseAddress(CORDB_ADDRESS *pAddress) override
    {
        if (pAddress == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getBaseAddressResult))
        {
            return getBaseAddressResult;
        }

        *pAddress = baseAddress;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetAssembly(ICorDebugAssembly ** /*ppAssembly*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetName(ULONG32 cchName, ULONG32 *pcchName, WCHAR *szName) override
    {
        if (FAILED(getNameResult))
        {
            return getNameResult;
        }

        // Like the managed debugging API, a call with a null buffer reports the size of the name buffer, including
        // the null terminator, and the call that follows copies the name into the buffer of that size.
        const size_t requiredSize = name.size() + 1;
        if (pcchName != nullptr)
        {
            *pcchName = static_cast<ULONG32>(requiredSize);
        }

        if (szName == nullptr)
        {
            return S_OK;
        }

        if (cchName < requiredSize)
        {
            return E_INVALIDARG;
        }

        std::copy(name.cbegin(), name.cend(), szName);
        szName[name.size()] = 0;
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

    HRESULT STDMETHODCALLTYPE GetMetaDataInterface(REFIID riid, IUnknown **ppObj) override
    {
        if (ppObj == nullptr)
        {
            return E_INVALIDARG;
        }

        // Only the metadata import interface of the module is served, and a module without a metadata import has
        // no metadata to return.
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

    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 *pcBytes) override
    {
        if (pcBytes == nullptr)
        {
            return E_INVALIDARG;
        }

        *pcBytes = static_cast<ULONG32>(size);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE IsInMemory(BOOL *pInMemory) override
    {
        if (pInMemory == nullptr)
        {
            return E_INVALIDARG;
        }

        *pInMemory = inMemory ? TRUE : FALSE;
        return S_OK;
    }

    // The name of the module reported by GetName(), and the address and the size reported by GetBaseAddress()
    // and GetSize().
    DNCDbg::WSTRING name;
    CORDB_ADDRESS baseAddress{0};
    uint32_t size{0};

    // Whether the module is a loaded PE image (loaded layout) or a PE image as a file (file layout).
    bool inMemory{false};

    // The metadata import that GetMetaDataInterface() returns, or nullptr when the module has no metadata.
    MetadataTestUtil::FakeMetaDataImport *pMetaDataImport{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getNameResult{S_OK};
    HRESULT getBaseAddressResult{S_OK};

    // The process that owns the module.
    FakeProcess *m_pProcess{nullptr};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function (method) of the fake debuggee. The function serves the Just My Code status that the managed callbacks
// read for the catch handler of an exception, so a test checks how the callbacks correct the type of the catch
// handler event.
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

    // Whether QueryInterface() reports the Just My Code interface of the function, and the status that
    // GetJMCStatus() reports.
    bool supportsFunction2{true};
    BOOL jmcStatus{TRUE};

    // Result of the method that a test can force to fail.
    HRESULT getJMCStatusResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Frame of the fake debuggee. The frame reports the function that the test configured, so the managed callbacks
// resolve the Just My Code status of the frame of a catch handler event.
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
        ++getFunctionCalls;
        if (FAILED(getFunctionResult))
        {
            return getFunctionResult;
        }

        if (ppFunction == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppFunction = nullptr;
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

    // The function that the frame executes, reported by GetFunction().
    FakeFunction *pFunction{nullptr};

    // Number of GetFunction() calls.
    int getFunctionCalls{0};

    // Result of the method that a test can force to fail.
    HRESULT getFunctionResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Result of an evaluation of the fake debuggee. The managed callbacks report the evaluation object to the
// evaluation waiter without reading it, so the double serves only the reference counting and the identity of the
// evaluation object.
class FakeEval final : public ICorDebugEval
{
  public:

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

    HRESULT STDMETHODCALLTYPE CreateValue(CorElementType /*elementType*/, ICorDebugClass * /*pElementClass*/,
                                          ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace ManagedCallbackTestUtil

#endif // UNITTESTS_DEBUGGER_MANAGEDCALLBACK_TEST_UTIL_H
