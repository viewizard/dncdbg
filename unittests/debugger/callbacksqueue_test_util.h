// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNITTESTS_DEBUGGER_CALLBACKSQUEUE_TEST_UTIL_H
#define UNITTESTS_DEBUGGER_CALLBACKSQUEUE_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the callbacks queue tests.
//
// The callbacks queue drives the debuggee through the managed debugging API (the debuggee process and its
// threads) and reports the stop events through the debugger layers (breakpoints, steppers, threads, frames and
// the DAP event emission). The doubles below serve the debuggee requests of the queue: the fake process and the
// fake threads report the state that a test configured and record the requests of the queue. The doubles of the
// debugger layers (see callbacksqueue_test_stub.cpp) record the calls of the queue in CallbacksQueueStub and
// return the results stored there, so a test controls the results of every layer and checks the interaction of
// the queue with the layers.
//
// The worker thread of the queue calls the doubles while the test thread waits for the result, so the state that
// both threads access is guarded by the mutex of GetStubMutex(): the doubles lock the mutex around every access
// and call NotifyStub(), and the test waits for the state with WaitForStub(). The doubles are called with the
// callbacks mutex held, so the test must not call the callbacks queue while it holds the stub mutex.
//
// Like the other debuggee doubles of the tests, the doubles keep the reference count of the object, but they are
// never destroyed by a release of the last reference, so a test can keep using them. The interface methods that
// the code under test does not use return E_NOTIMPL.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/protocol.h"
#include "types/types.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace CallbacksQueueTestUtil
{

using DNCDbg::ExceptionCallbackType;
using DNCDbg::Thread;
using DNCDbg::ThreadId;

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL, and that source is not
// compiled into the tests), so the QueryInterface() doubles compare the requested interface ID with this value
// themselves.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// The state of the test doubles of the callbacks queue tests. The doubles of the debugger layers record the calls
// of the callbacks queue here and return the results stored here, so a test sets up the results it needs and
// checks which layers the queue called and in which order.
struct CallbacksQueueStub
{
    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // A test changes only the result it needs: by default every debugger layer call reports success.
    bool evalRunning{false};                 // EvalWaiter::IsEvalRunning()
    HRESULT stepperBreakpointResult{S_OK};   // Steppers::ManagedCallbackBreakpoint()
    HRESULT stepperStepCompleteResult{S_OK}; // Steppers::ManagedCallbackStepComplete()
    HRESULT breakpointResult{S_OK};          // Breakpoints::ManagedCallbackBreakpoint()
    HRESULT breakResult{S_OK};               // Breakpoints::ManagedCallbackBreak()
    HRESULT exceptionResult{S_OK};           // Breakpoints::ManagedCallbackException()

    // The outputs of Breakpoints::ManagedCallbackBreakpoint(): the hit breakpoints and the entry breakpoint flag.
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry{false};

    // The threads reported by Threads::GetThreads().
    std::vector<Thread> threads;

    // The last stopped thread ID reported by Threads::GetLastStoppedThreadId().
    ThreadId lastStoppedThreadId{ThreadId::AllThreads};

    // The threads for which GetFirstStackFrameWithSource() finds a user code frame. The call fails for a thread
    // that is not in the list, the same way it fails for a thread without user code.
    std::vector<ThreadId> threadsWithSource;

    // The source location that GetFirstStackFrameWithSource() reports for the threads with source. An empty
    // source path reports a frame without source data, the same way as a frame that has no source file.
    std::string stackFrameSourcePath;
    int32_t stackFrameLine{0};
    int32_t stackFrameColumn{0};

    // Number of calls of the notify-process-created callback that Initialize() registered.
    int notifyProcessCreatedCount{0};

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The names of the calls, in call order. A test checks the whole sequence of the calls with CallLog(), or the
    // arguments of the calls that matter for the logic under test.
    std::vector<std::string_view> callLog;

    // The arguments of Steppers::ManagedCallbackBreakpoint().
    struct StepperBreakpointCall
    {
        ICorDebugAppDomain *pAppDomain{nullptr};
        ICorDebugThread *pThread{nullptr};
    };
    std::vector<StepperBreakpointCall> stepperBreakpointCalls;

    // The arguments of Steppers::ManagedCallbackStepComplete().
    struct StepCompleteCall
    {
        ICorDebugThread *pThread{nullptr};
        CorDebugStepReason reason{CorDebugStepReason::STEP_NORMAL};
    };
    std::vector<StepCompleteCall> stepCompleteCalls;

    // The processes and the app domains passed to Steppers::DisableAll().
    std::vector<ICorDebugProcess *> disabledProcesses;
    std::vector<ICorDebugAppDomain *> disabledAppDomains;

    // The arguments of Breakpoints::ManagedCallbackBreakpoint().
    struct BreakpointCallbackCall
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugBreakpoint *pBreakpoint{nullptr};
    };
    std::vector<BreakpointCallbackCall> breakpointCalls;

    // The arguments of Breakpoints::ManagedCallbackBreak().
    struct BreakCall
    {
        ICorDebugThread *pThread{nullptr};
        ThreadId lastStoppedThreadId;
    };
    std::vector<BreakCall> breakCalls;

    // The arguments of Breakpoints::ManagedCallbackException().
    struct ExceptionCall
    {
        ICorDebugThread *pThread{nullptr};
        ExceptionCallbackType eventType{ExceptionCallbackType::Unknown};
    };
    std::vector<ExceptionCall> exceptionCalls;

    // The threads passed to Threads::SetLastStoppedThread(ICorDebugThread *).
    std::vector<ICorDebugThread *> lastStoppedThreads;

    // The arguments of Threads::SetLastStoppedThread(ICorDebugProcess *, ThreadId).
    struct ProcessThreadCall
    {
        ICorDebugProcess *pProcess{nullptr};
        ThreadId threadId;
    };
    std::vector<ProcessThreadCall> lastStoppedProcessThreads;

    // The arguments of GetFirstStackFrameWithSource().
    struct StackFrameCall
    {
        ICorDebugThread *pThread{nullptr};
        ThreadId threadId;
    };
    std::vector<StackFrameCall> stackFrameCalls;
};

// Returns the state of the doubles of the callbacks queue tests. The doubles and the tests share it, because the
// callbacks queue calls the debugger layers through their free functions.
CallbacksQueueStub &GetStub();

// Returns the mutex that guards the stub state and the state of the fake debuggee objects. The doubles lock it
// around every access that the other thread can see.
std::mutex &GetStubMutex();

// Returns the condition variable that the doubles notify after they change a state that a test checks.
std::condition_variable &GetStubCondition();

// Wakes the thread that waits in WaitForStub(). The doubles call it after every change of the state that a test
// can check, so the wait returns as soon as possible.
inline void NotifyStub()
{
    GetStubCondition().notify_all();
}

// Adds the name of a call to the call log. The caller must hold the stub mutex.
inline void LogCall(std::string_view name)
{
    GetStub().callLog.push_back(name);
}

// The time that WaitForStub() waits for a state before it reports that the state did not happen. The queue
// dispatches the callbacks on its worker thread, so the wait only guards the tests against a hung worker thread.
inline constexpr std::chrono::milliseconds stubWaitTimeout{5000};

// Waits until `predicate` returns true and returns the result of the predicate. The predicate is checked with the
// stub mutex held, so it can read the stub state and the state of the fake debuggee objects directly. Returns
// false when `timeout` expires before the predicate becomes true.
template <typename Predicate>
[[nodiscard]] bool WaitForStub(Predicate predicate, std::chrono::milliseconds timeout = stubWaitTimeout)
{
    std::unique_lock lock(GetStubMutex());
    return GetStubCondition().wait_for(lock, timeout, predicate);
}

// -----------------------------------------------------------------------------
// Fake debuggee objects
// -----------------------------------------------------------------------------

// Thread of the fake debuggee process. The thread reports the ID and the debug state that the test configured and
// records the debug state requests of the callbacks queue, so a test checks which threads the queue suspends and
// which one it resumes.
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

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess ** /*ppProcess*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetID(DWORD *pdwThreadId) override
    {
        const std::scoped_lock lock(GetStubMutex());
        LogCall("thread.get_id");

        if (pdwThreadId == nullptr)
        {
            return E_INVALIDARG;
        }

        *pdwThreadId = threadId;
        NotifyStub();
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

    HRESULT STDMETHODCALLTYPE SetDebugState(CorDebugThreadState state) override
    {
        const std::scoped_lock lock(GetStubMutex());
        LogCall("thread.set_debug_state");
        setDebugStateRequests.push_back(state);
        if (SUCCEEDED(setDebugStateResult))
        {
            debugState = state;
        }

        NotifyStub();
        return setDebugStateResult;
    }

    HRESULT STDMETHODCALLTYPE GetDebugState(CorDebugThreadState *pState) override
    {
        const std::scoped_lock lock(GetStubMutex());
        LogCall("thread.get_debug_state");

        if (pState == nullptr)
        {
            return E_INVALIDARG;
        }

        *pState = debugState;
        NotifyStub();
        return getDebugStateResult;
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

    // The thread ID reported by GetID().
    DWORD threadId{0};

    // The debug state reported by GetDebugState(): the state that the last successful SetDebugState() call set.
    CorDebugThreadState debugState{THREAD_RUN};

    // Results of the methods that a test can force to fail.
    HRESULT getIdResult{S_OK};
    HRESULT getDebugStateResult{S_OK};
    HRESULT setDebugStateResult{S_OK};

    // The debug state requests, in call order.
    std::vector<CorDebugThreadState> setDebugStateRequests;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Enumerator of the threads of the fake debuggee process. A debuggee request prepares the list of the threads to
// enumerate, and the code under test fetches the threads one at a time, the same way the managed debugging API
// serves the enumeration.
class FakeThreadEnum final : public ICorDebugThreadEnum
{
  public:

    // Sets the threads to enumerate and rewinds the position. The caller must hold the stub mutex.
    void Prepare(const std::vector<FakeThread *> &threads)
    {
        m_threads.clear();
        m_threads.reserve(threads.size());
        m_threads.insert(m_threads.end(), threads.cbegin(), threads.cend());
        m_nextIndex = 0;
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugThreadEnum)
        {
            *ppvObject = static_cast<ICorDebugThreadEnum *>(this);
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

    // ICorDebugThreadEnum

    HRESULT STDMETHODCALLTYPE Next(ULONG celt, ICorDebugThread **threads, ULONG *pceltFetched) override
    {
        const std::scoped_lock lock(GetStubMutex());
        LogCall("thread_enum.next");

        if (threads == nullptr || pceltFetched == nullptr || celt == 0)
        {
            return E_INVALIDARG;
        }

        ULONG fetched = 0;
        while (fetched < celt && m_nextIndex < m_threads.size())
        {
            threads[fetched] = m_threads.at(m_nextIndex);
            threads[fetched]->AddRef();
            ++fetched;
            ++m_nextIndex;
        }

        *pceltFetched = fetched;
        NotifyStub();
        // Like the managed debugging API, the enumeration reports S_FALSE when it has no more threads to report.
        return fetched == celt ? S_OK : S_FALSE;
    }

  private:

    // The threads to enumerate, in the order that the fake process reported them.
    std::vector<ICorDebugThread *> m_threads;

    // The position of the next thread to report.
    size_t m_nextIndex{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Debuggee process of the fake debuggee. The process reports the threads that the test configured and records the
// requests of the callbacks queue: the Stop() and Continue() calls, the thread lookups, the thread enumerations
// and the checks for queued callbacks.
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
        const std::scoped_lock lock(GetStubMutex());
        LogCall("process.stop");
        ++stopCalls;
        NotifyStub();
        return stopResult;
    }

    HRESULT STDMETHODCALLTYPE Continue(BOOL fIsOutOfBand) override
    {
        const std::scoped_lock lock(GetStubMutex());
        LogCall("process.continue");
        continueCalls.push_back(fIsOutOfBand);
        NotifyStub();
        return continueResult;
    }

    HRESULT STDMETHODCALLTYPE IsRunning(BOOL * /*pbRunning*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE HasQueuedCallbacks(ICorDebugThread * /*pThread*/, BOOL *pbQueued) override
    {
        const std::scoped_lock lock(GetStubMutex());
        LogCall("process.has_queued_callbacks");

        if (pbQueued == nullptr)
        {
            return E_INVALIDARG;
        }

        // A failed request reports that the process has no queued callbacks, so a test can check that the callbacks
        // queue ignores the result of the request and treats the process as one without queued callbacks.
        *pbQueued = SUCCEEDED(hasQueuedCallbacksResult) && reportQueuedCallbacks ? TRUE : FALSE;
        NotifyStub();
        return hasQueuedCallbacksResult;
    }

    HRESULT STDMETHODCALLTYPE EnumerateThreads(ICorDebugThreadEnum **ppThreads) override
    {
        const std::scoped_lock lock(GetStubMutex());
        LogCall("process.enumerate_threads");

        if (ppThreads == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppThreads = nullptr;
        if (FAILED(enumerateThreadsResult))
        {
            NotifyStub();
            return enumerateThreadsResult;
        }

        threadEnum.Prepare(threads);
        *ppThreads = &threadEnum;
        threadEnum.AddRef();
        NotifyStub();
        return S_OK;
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

    HRESULT STDMETHODCALLTYPE GetThread(DWORD dwThreadId, ICorDebugThread **ppThread) override
    {
        const std::scoped_lock lock(GetStubMutex());
        LogCall("process.get_thread");
        getThreadRequests.push_back(dwThreadId);

        if (ppThread == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppThread = nullptr;
        // A thread that the process does not have fails the request, the same way a thread that has already
        // exited fails it.
        const auto findIt = std::find_if(threads.cbegin(), threads.cend(),
                                         [&](FakeThread *pThread) { return pThread->threadId == dwThreadId; });
        if (findIt == threads.cend())
        {
            NotifyStub();
            return E_FAIL;
        }

        *ppThread = *findIt;
        (*findIt)->AddRef();
        NotifyStub();
        return S_OK;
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

    HRESULT STDMETHODCALLTYPE EnumerateAppDomains(ICorDebugAppDomainEnum ** /*ppAppDomains*/) override
    {
        return E_NOTIMPL;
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

    // The threads of the process, in the order that the thread enumeration reports them.
    std::vector<FakeThread *> threads;

    // The enum that serves the thread enumeration. The callbacks queue runs one thread enumeration at a time, so
    // the process owns a single enum object.
    FakeThreadEnum threadEnum;

    // Set to make HasQueuedCallbacks() report that the process has queued callbacks. The callbacks queue continues
    // such a process instead of notifying the worker thread that it has to dispatch the queued callbacks.
    bool reportQueuedCallbacks{false};

    // Results of the methods that a test can force to fail.
    HRESULT stopResult{S_OK};
    HRESULT continueResult{S_OK};
    HRESULT hasQueuedCallbacksResult{S_OK};
    HRESULT enumerateThreadsResult{S_OK};

    // Number of Stop() calls.
    int stopCalls{0};

    // The flags of the Continue() calls and the thread IDs of the GetThread() calls, in call order.
    std::vector<BOOL> continueCalls;
    std::vector<DWORD> getThreadRequests;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// App domain of the fake debuggee. The domain reports the fake process of the debuggee and records the Continue()
// calls, so a test checks when the callbacks queue resumes the process and when it only drains the queued
// callbacks.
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
        const std::scoped_lock lock(GetStubMutex());
        LogCall("app_domain.continue");
        continueCalls.push_back(fIsOutOfBand);
        NotifyStub();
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
        const std::scoped_lock lock(GetStubMutex());
        LogCall("app_domain.get_process");

        if (ppProcess == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppProcess = nullptr;
        if (FAILED(getProcessResult) || pProcess == nullptr)
        {
            NotifyStub();
            return FAILED(getProcessResult) ? getProcessResult : E_FAIL;
        }

        *ppProcess = pProcess;
        pProcess->AddRef();
        NotifyStub();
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

    // Results of the methods that a test can force to fail.
    HRESULT getProcessResult{S_OK};

    // The flags of the Continue() calls, in call order.
    std::vector<BOOL> continueCalls;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Breakpoint of the fake debuggee. The callbacks queue keeps a reference to the breakpoint only while the queued
// breakpoint callback is dispatched, so the double only serves the reference counting.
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

    HRESULT STDMETHODCALLTYPE Activate(BOOL /*bActive*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsActive(BOOL * /*pbActive*/) override
    {
        return E_NOTIMPL;
    }

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace CallbacksQueueTestUtil

#endif // UNITTESTS_DEBUGGER_CALLBACKSQUEUE_TEST_UTIL_H
