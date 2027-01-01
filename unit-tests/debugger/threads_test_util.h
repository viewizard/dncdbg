// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_THREADS_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_THREADS_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the threads tests.
//
// The threads layer tracks the user threads of the debuggee: it reads the thread ID and the object value of a
// thread through the managed debugging API, resolves the user thread name through the walkers, dereferences the
// name value through the evaluation helpers, prints the name through the value printer, and looks a thread up by
// its ID in the debuggee process. The doubles below serve that debuggee to the threads layer under test, so a
// test builds the threads it needs:
// - FakeThread reports the thread ID and the object value of the thread, which the user thread name is resolved
//   through;
// - FakeProcess reports the thread of a thread ID, so the last stopped thread of a process can be resolved;
// - FakeValue is the object value of a thread and the value of its `_name` field, which the threads layer only
//   passes to the layers that resolve the name.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the
// member variables of a double are public, so a test sets up the debuggee directly and checks what the threads
// layer requested. The doubles keep the reference count of the object, but they are never destroyed by a release
// of the last reference, so a test can keep using them. The interface methods that the threads layer does not use
// return E_NOTIMPL.
//
// The user thread name and the IL offset of the last stopped thread are reported by the doubles of the walkers, the
// evaluation helpers, the value printer and the breakpoints layer (see threads_test_stub.cpp), which record the
// requests in ThreadsStub and return the results stored there.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/types.h"
#include <cstddef>
#include <string>
#include <vector>

namespace ThreadsTestUtil
{

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL), so the QueryInterface() doubles
// compare the requested interface ID with this value themselves.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// The state of the test doubles of the threads tests. The doubles of the walkers, the evaluation helpers, the value
// printer and the breakpoints layer, which resolve the user thread name and the IL offset of the last stopped
// thread, record the requests of the threads layer here and return the results stored here, so a test sets up the
// name of a thread and checks which layers the threads layer called.
struct ThreadsStub
{
    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The member names that Walkers::WalkMembers() offers to the callback, in the order the walk visits them. The
    // thread object of the managed debugging API has a single `_name` field, so a member list without that name
    // reports a thread without a user thread name.
    std::vector<std::string> memberNames{"_name"};

    // The value that the getValue callback of the members reports, or nullptr to report a null value.
    ICorDebugValue *pMemberValue{nullptr};

    // The text of the string value that PrintStringValue() reports for the value of the `_name` field.
    std::string stringValue;

    // The result of Walkers::WalkMembers(), reported before the callback is called.
    HRESULT walkMembersResult{S_OK};

    // The result of the getValue callback of Walkers::WalkMembers().
    HRESULT getValueResult{S_OK};

    // The results and the outputs of EvalValueHelpers::DereferenceAndUnboxValue(). The null flag reports the `_name`
    // field of a thread without a user thread name.
    HRESULT dereferenceAndUnboxValueResult{S_OK};
    BOOL dereferencedValueIsNull{FALSE};

    // The value that EvalValueHelpers::DereferenceAndUnboxValue() reports as the dereferenced and unboxed value,
    // or nullptr to report the input value, which makes the call a pass-through.
    ICorDebugValue *pDereferencedValue{nullptr};

    // The result of PrintStringValue(). A failed call leaves the output of the caller unchanged.
    HRESULT printStringValueResult{S_OK};

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The threads passed to Breakpoints::SetLastStoppedIlOffset(), in call order.
    std::vector<ICorDebugThread *> lastStoppedIlOffsetThreads;

    // The arguments of Walkers::WalkMembers(). The threads layer walks the members of the thread object value in
    // the frame of the thread that owns the object.
    struct WalkMembersCall
    {
        ICorDebugValue *pInputValue{nullptr};
        ICorDebugThread *pThread{nullptr};
        DNCDbg::FrameLevel frameLevel{0};
        bool provideSetterData{false};
        DNCDbg::FormatSpecifier specifier{DNCDbg::FormatSpecifier::None};
    };
    std::vector<WalkMembersCall> walkMembersCalls;

    // The member names offered to the callback of Walkers::WalkMembers(), in call order. Like the real walker, the
    // double stops the walk when the callback returns S_CAN_EXIT, so the list reports the members that were walked.
    std::vector<std::string> offeredMemberNames;

    // The number of calls to the getValue callback of Walkers::WalkMembers().
    size_t getValueCalls{0};

    // The values passed to EvalValueHelpers::DereferenceAndUnboxValue(), in call order.
    std::vector<ICorDebugValue *> dereferenceAndUnboxValueRequests;

    // The values passed to PrintStringValue(), in call order.
    std::vector<ICorDebugValue *> printStringValueRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the threads layer calls the
// layers that resolve the user thread name through their free functions.
ThreadsStub &GetStub();

// Object value of a fake thread. The threads layer reads the user thread name by walking the members of the thread
// object value, so the value is passed only to the walkers, the evaluation helpers and the value printer, which are
// replaced by doubles in the tests: the reference count is the only thing that the threads layer itself uses.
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

// Thread of a fake debuggee. The thread reports the thread ID that the test configured and the object value that
// the user thread name of the thread is resolved through, and records the requests, so a test checks when the
// threads layer asks the thread for its ID and when it resolves the name of the thread.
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

    // Like the managed debugging API, a failed request leaves the output of the caller unchanged.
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

    // Like the managed debugging API, a thread without an object value reports a null value.
    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue **ppObject) override
    {
        ++getObjectCalls;

        if (ppObject == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppObject = nullptr;
        if (FAILED(getObjectResult))
        {
            return getObjectResult;
        }

        *ppObject = pObject;
        if (pObject != nullptr)
        {
            pObject->AddRef();
        }

        return S_OK;
    }

    // The thread ID reported by GetID().
    DWORD threadId{0};

    // The object value of the thread, reported by GetObject(), or nullptr for a thread without an object value.
    FakeValue *pObject{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getIdResult{S_OK};
    HRESULT getObjectResult{S_OK};

    // The number of GetID() and GetObject() calls.
    size_t getIdCalls{0};
    size_t getObjectCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Process of a fake debuggee. The process reports the thread that the test configured for the thread lookup, with
// which the threads layer resolves the last stopped thread, and records the requested thread IDs, so a test checks
// which threads of the process the threads layer looked up.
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

    // Like the managed debugging API, a thread that the process does not have fails the request and reports a null
    // thread.
    HRESULT STDMETHODCALLTYPE GetThread(DWORD dwThreadId, ICorDebugThread **ppThread) override
    {
        getThreadRequests.push_back(dwThreadId);

        if (ppThread == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppThread = nullptr;
        if (FAILED(getThreadResult))
        {
            return getThreadResult;
        }

        *ppThread = pThread;
        if (pThread != nullptr)
        {
            pThread->AddRef();
        }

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

    // The thread that the process reports for the thread lookup, or nullptr for a thread that the process does not
    // have.
    ICorDebugThread *pThread{nullptr};

    // Result of the thread lookup that a test can force to fail, the same way as a thread that has already exited.
    HRESULT getThreadResult{S_OK};

    // The thread IDs passed to GetThread(), in call order.
    std::vector<DWORD> getThreadRequests;

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace ThreadsTestUtil

#endif // UNIT_TESTS_DEBUGGER_THREADS_TEST_UTIL_H
