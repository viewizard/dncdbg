// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_EVALWAITER_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_EVALWAITER_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) of the eval waiter tests
// (src/debugger/evaluation/evalhelpers/evalwaiter.cpp).
//
// The eval waiter runs the evaluations of the expression evaluation: it suspends the managed threads that are not
// used for the eval, creates the eval object of the thread, runs the eval setup callback of the caller on that eval
// object, resumes the process, waits for the eval completion callback of the debuggee, aborts an eval that times out
// or is canceled, and reports the result value of the eval to the caller. The waiter also aborts the eval of a
// thread that has a cross thread dependency, and resolves the class of the cross thread dependency notification
// from the metadata of the core library module. The doubles below serve the debuggee and the managed debugging API
// that the waiter calls:
// - FakeThread is a managed thread: it reports the process, the thread ID and the eval object of the thread, and
//   receives the debug state requests that suspend and resume the threads of the process;
// - FakeThreadEnum serves the thread enumeration of the process, which the waiter walks to change the state of the
//   threads that are not used for the eval;
// - FakeProcess is the process of the debuggee: it reports the threads of the process, receives the stop and the
//   continue requests, and receives the custom notification requests of the cross thread dependency class;
// - FakeEval is the eval object of the thread: it reports the result of the eval, receives the abort requests and
//   lets a test complete the eval from an abort request, the same way as an aborted eval completes when the
//   process runs;
// - FakeValue is the result value of the eval: it keeps the reference count of the value, so a test checks that
//   the waiter transfers the result to the caller or releases it;
// - FakeModule, FakeClass and FakeMetaDataImport serve the module, the cross thread dependency notification class
//   and the metadata of the module that the waiter resolves the class from.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the
// member variables of a double are public, so a test sets up the debuggee directly and checks what the waiter
// requested. The doubles keep the reference count of the object, but they are never destroyed by a release of the
// last reference, so a test can keep using them. The interface methods that the waiter does not use return
// E_NOTIMPL.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "unit-tests/metadata/metadata_test_util.h"
#include "utils/utf.h"
#include <algorithm>
#include <cstddef>
#include <functional>
#include <vector>

namespace EvalWaiterTestUtil
{

using DNCDbg::WSTRING;

using MetadataTestUtil::unknownIid;

// Value of a fake debuggee. The eval waiter reports the result value of the eval to the caller and releases it when
// the caller does not ask for the value or the eval failed, so the double keeps the reference count of the value,
// which lets a test check the ownership of the value that the waiter reported.
class FakeValue final : public ICorDebugValue
{
  public:

    // Returns the ICorDebugValue interface of the object.
    [[nodiscard]] ICorDebugValue *AsValue() noexcept
    {
        return static_cast<ICorDebugValue *>(this);
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugValue)
        {
            *ppvObject = AsValue();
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

// Eval object of a fake debuggee. The eval waiter runs the eval setup callback of the caller on the eval object of
// the thread and waits for the eval completion callback of the debuggee, which reports the result of the eval
// through GetResult(). The waiter aborts the eval when the wait times out or the eval is canceled, and the runtime
// reports the completion of an aborted eval after the abort, so the abort hooks of the double let a test complete
// the eval at that point.
class FakeEval final : public ICorDebugEval, public ICorDebugEval2
{
  public:

    // IUnknown

    // Reports the eval interfaces of the object. The `supportEval2` flag turns the interface that aborts the eval
    // rudely off, so a test checks how the waiter handles an eval without that interface.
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

        if (riid == IID_ICorDebugEval2 && supportEval2)
        {
            *ppvObject = static_cast<ICorDebugEval2 *>(this);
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

    // Counts the request, invokes the hook and reports the configured result of the abort request.
    HRESULT STDMETHODCALLTYPE Abort() override
    {
        ++abortCalls;

        if (abortHook)
        {
            abortHook();
        }

        return abortResult;
    }

    // Counts the request and reports the configured result of the eval. The result value is reported only when the
    // result succeeded and a value is configured, the same way as an eval without a result reports no value.
    HRESULT STDMETHODCALLTYPE GetResult(ICorDebugValue **ppResult) override
    {
        ++getResultCalls;

        if (ppResult == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppResult = nullptr;
        if (FAILED(getResultResult))
        {
            return getResultResult;
        }

        if (pResultValue != nullptr)
        {
            pResultValue->AddRef();
            *ppResult = pResultValue;
        }

        return getResultResult;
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

    // ICorDebugEval2

    HRESULT STDMETHODCALLTYPE CallParameterizedFunction(ICorDebugFunction * /*pFunction*/, ULONG32 /*nTypeArgs*/,
                                                        ICorDebugType ** /*ppTypeArgs*/, ULONG32 /*nArgs*/,
                                                        ICorDebugValue ** /*ppArgs*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateValueForType(ICorDebugType * /*pType*/, ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE NewParameterizedObject(ICorDebugFunction * /*pConstructor*/, ULONG32 /*nTypeArgs*/,
                                                     ICorDebugType ** /*ppTypeArgs*/, ULONG32 /*nArgs*/,
                                                     ICorDebugValue ** /*ppArgs*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE NewParameterizedObjectNoConstructor(ICorDebugClass * /*pClass*/, ULONG32 /*nTypeArgs*/,
                                                                  ICorDebugType ** /*ppTypeArgs*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE NewParameterizedArray(ICorDebugType * /*pElementType*/, ULONG32 /*rank*/,
                                                    ULONG32 * /*dims*/, ULONG32 * /*lowBounds*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE NewStringWithLength(LPCWSTR /*string*/, UINT /*uiLength*/) override
    {
        return E_NOTIMPL;
    }

    // Counts the request, invokes the hook and reports the configured result of the rude abort request.
    HRESULT STDMETHODCALLTYPE RudeAbort() override
    {
        ++rudeAbortCalls;

        if (rudeAbortHook)
        {
            rudeAbortHook();
        }

        return rudeAbortResult;
    }

    // The result of GetResult() and the value that the eval reports as its result, or nullptr for an eval without a
    // result value.
    HRESULT getResultResult{S_OK};
    ICorDebugValue *pResultValue{nullptr};

    // The results of Abort() and RudeAbort().
    HRESULT abortResult{S_OK};
    HRESULT rudeAbortResult{S_OK};

    // Whether QueryInterface() reports the interface that aborts the eval rudely.
    bool supportEval2{true};

    // The number of GetResult(), Abort() and RudeAbort() calls.
    size_t getResultCalls{0};
    size_t abortCalls{0};
    size_t rudeAbortCalls{0};

    // Invoked by Abort() and RudeAbort(), so a test can report the completion of the aborted eval the way the
    // runtime reports it when the process runs.
    std::function<void()> abortHook;
    std::function<void()> rudeAbortHook;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of a fake debuggee. The eval waiter reads the process and the ID of the thread, creates the eval object
// that runs the eval, and suspends and resumes the threads of the process that are not used for the eval, so the
// double reports the process, the ID and the eval object that the test configured, and records the debug state
// requests.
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

    // Counts the request and reports the configured process of the thread, or a null process for a thread without a
    // process.
    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess **ppProcess) override
    {
        ++getProcessCalls;

        if (ppProcess == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppProcess = nullptr;
        if (FAILED(getProcessResult))
        {
            return getProcessResult;
        }

        if (pProcess != nullptr)
        {
            pProcess->AddRef();
            *ppProcess = pProcess;
        }

        return S_OK;
    }

    // Reports the configured ID of the thread. The ID is read by both the waiting thread and the thread that reports
    // the eval completion callback, so the request is not counted.
    HRESULT STDMETHODCALLTYPE GetID(DWORD *pdwThreadId) override
    {
        if (pdwThreadId == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getIDResult))
        {
            return getIDResult;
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

    // Records the request and reports the configured result of the request.
    HRESULT STDMETHODCALLTYPE SetDebugState(CorDebugThreadState state) override
    {
        debugStates.push_back(state);
        return setDebugStateResult;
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

    // Counts the request and reports the configured eval object of the thread.
    HRESULT STDMETHODCALLTYPE CreateEval(ICorDebugEval **ppEval) override
    {
        ++createEvalCalls;

        if (ppEval == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppEval = nullptr;
        if (FAILED(createEvalResult))
        {
            return createEvalResult;
        }

        if (pEval == nullptr)
        {
            return E_FAIL;
        }

        pEval->AddRef();
        *ppEval = pEval;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    // The process of the thread, reported by GetProcess(), or nullptr for a thread without a process.
    ICorDebugProcess *pProcess{nullptr};

    // The eval object of the thread, reported by CreateEval(), or nullptr for a thread that cannot create an eval.
    ICorDebugEval *pEval{nullptr};

    // The ID of the thread, reported by GetID().
    DWORD threadId{0};

    // Results of the methods that a test can force to fail.
    HRESULT getProcessResult{S_OK};
    HRESULT getIDResult{S_OK};
    HRESULT createEvalResult{S_OK};
    HRESULT setDebugStateResult{S_OK};

    // The number of GetProcess() and CreateEval() calls.
    size_t getProcessCalls{0};
    size_t createEvalCalls{0};

    // The debug states passed to SetDebugState(), in call order.
    std::vector<CorDebugThreadState> debugStates;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Enumeration of the threads of a fake process. The eval waiter walks the enumeration one thread at a time, so the
// double serves the configured threads in order and reports the end of the enumeration when no thread is left.
class FakeThreadEnum final : public ICorDebugThreadEnum
{
  public:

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

    // Reports the number of the configured threads.
    HRESULT STDMETHODCALLTYPE GetCount(ULONG *pcelt) override
    {
        if (pcelt == nullptr)
        {
            return E_INVALIDARG;
        }

        *pcelt = static_cast<ULONG>(sourceThreads.size());
        return S_OK;
    }

    // ICorDebugThreadEnum

    // Counts the request and reports the next configured thread, the same way as the managed debugging API serves
    // the threads of the process one by one. The enumeration reports S_FALSE when no thread is left, so the walk of
    // the waiter ends after it fetched the last thread.
    HRESULT STDMETHODCALLTYPE Next(ULONG celt, ICorDebugThread **threads, ULONG *pceltFetched) override
    {
        ++nextCalls;

        if (threads == nullptr || pceltFetched == nullptr || celt != 1)
        {
            return E_INVALIDARG;
        }

        *pceltFetched = 0;
        if (nextIndex >= sourceThreads.size())
        {
            return S_FALSE;
        }

        ICorDebugThread *pThread = sourceThreads.at(nextIndex);
        ++nextIndex;
        pThread->AddRef();
        threads[0] = pThread;
        *pceltFetched = 1;
        return S_OK;
    }

    // The threads that the enumeration serves, in the order of the walk.
    std::vector<ICorDebugThread *> sourceThreads;

    // The position of the next thread to serve.
    size_t nextIndex{0};

    // The number of Next() calls.
    size_t nextCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Process of a fake debuggee. The eval waiter suspends and resumes the threads that are not used for the eval
// through the thread enumeration of the process, stops and resumes the process around an aborted eval, and enables
// the cross thread dependency notification of the process, so the double reports the configured threads and records
// the requests of the waiter. The `supportProcess3` flag turns the interface that enables the custom notification
// off, so a test checks how the waiter handles a process without that interface.
class FakeProcess final : public ICorDebugProcess, public ICorDebugProcess3
{
  public:

    // A request of ICorDebugProcess3::SetEnableCustomNotification(). `pClass` is the class of the cross thread
    // dependency notification and `enable` reports whether the notification was enabled or disabled.
    struct CustomNotificationRequest
    {
        ICorDebugClass *pClass{nullptr};
        bool enable{false};
    };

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

        if (riid == IID_ICorDebugProcess3)
        {
            ++process3QueryInterfaceCalls;
            if (supportProcess3)
            {
                *ppvObject = static_cast<ICorDebugProcess3 *>(this);
                AddRef();
                return S_OK;
            }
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

    // Counts the request and reports the configured result of the stop request.
    HRESULT STDMETHODCALLTYPE Stop(DWORD /*dwTimeoutIgnored*/) override
    {
        ++stopCalls;
        return stopResult;
    }

    // Counts the request, invokes the hook and reports the configured result of the continue request. The hook
    // runs the managed debug callback that the test simulates, the same way as the runtime reports the events of
    // the running process.
    HRESULT STDMETHODCALLTYPE Continue(BOOL /*fIsOutOfBand*/) override
    {
        ++continueCalls;

        if (continueHook)
        {
            continueHook();
        }

        return continueResult;
    }

    HRESULT STDMETHODCALLTYPE IsRunning(BOOL * /*pbRunning*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE HasQueuedCallbacks(ICorDebugThread * /*pThread*/, BOOL * /*pbQueued*/) override
    {
        return E_NOTIMPL;
    }

    // Counts the request and reports an enumeration of the configured threads, the same way as the managed
    // debugging API enumerates the threads of the process.
    HRESULT STDMETHODCALLTYPE EnumerateThreads(ICorDebugThreadEnum **ppThreads) override
    {
        ++enumerateThreadsCalls;

        if (ppThreads == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppThreads = nullptr;
        if (FAILED(enumerateThreadsResult))
        {
            return enumerateThreadsResult;
        }

        threadEnum.sourceThreads = threads;
        threadEnum.nextIndex = 0;
        threadEnum.AddRef();
        *ppThreads = &threadEnum;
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

    // ICorDebugProcess3

    // Records the request and reports the configured result of the custom notification request.
    HRESULT STDMETHODCALLTYPE SetEnableCustomNotification(ICorDebugClass *pClass, BOOL fEnable) override
    {
        customNotificationRequests.push_back(CustomNotificationRequest{pClass, fEnable != FALSE});
        return setEnableCustomNotificationResult;
    }

    // The threads of the process, which EnumerateThreads() serves in the order of the list.
    std::vector<ICorDebugThread *> threads;

    // The enumeration that EnumerateThreads() reports.
    FakeThreadEnum threadEnum;

    // Results of the methods that a test can force to fail.
    HRESULT enumerateThreadsResult{S_OK};
    HRESULT continueResult{S_OK};
    HRESULT stopResult{S_OK};
    HRESULT setEnableCustomNotificationResult{S_OK};

    // Whether QueryInterface() reports the interface that enables the custom notification.
    bool supportProcess3{true};

    // The number of EnumerateThreads(), Continue(), Stop() and QueryInterface() calls of the custom notification
    // interface.
    size_t enumerateThreadsCalls{0};
    size_t continueCalls{0};
    size_t stopCalls{0};
    size_t process3QueryInterfaceCalls{0};

    // Invoked by Continue(), so a test can report the managed debug callbacks that the running process triggers.
    std::function<void()> continueHook;

    // The requests of SetEnableCustomNotification(), in call order.
    std::vector<CustomNotificationRequest> customNotificationRequests;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Class of a fake debuggee. The eval waiter keeps the class of the cross thread dependency notification until the
// class is replaced or the debug session is cleaned up, so the double keeps the reference count of the class, which
// lets a test check that the waiter holds, replaces and releases the class.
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

    HRESULT STDMETHODCALLTYPE GetToken(mdTypeDef * /*pTypeDef*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetStaticFieldValue(mdFieldDef /*fieldDef*/, ICorDebugFrame * /*pFrame*/,
                                                  ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Module of a fake debuggee. The eval waiter resolves the class of the cross thread dependency notification from the
// metadata and the type definitions of the module, so the double reports the metadata import and the class of the
// type token that the test configured.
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

    // Counts the request and reports the configured class of the module.
    HRESULT STDMETHODCALLTYPE GetClassFromToken(mdTypeDef typeDef, ICorDebugClass **ppClass) override
    {
        classFromTokenRequests.push_back(typeDef);

        if (ppClass == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppClass = nullptr;
        if (FAILED(getClassFromTokenResult))
        {
            return getClassFromTokenResult;
        }

        if (pClass == nullptr)
        {
            return E_FAIL;
        }

        pClass->AddRef();
        *ppClass = pClass;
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

    // Counts the request and reports the configured metadata import of the module.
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

    // The class of a type token, reported by GetClassFromToken(), or nullptr for a module without classes.
    ICorDebugClass *pClass{nullptr};

    // The metadata import of the module, reported by GetMetaDataInterface(), or nullptr for a module without
    // metadata.
    IMetaDataImport *pMetaDataImport{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getClassFromTokenResult{S_OK};
    HRESULT getMetaDataInterfaceResult{S_OK};

    // The type tokens passed to GetClassFromToken(), in call order.
    std::vector<mdTypeDef> classFromTokenRequests;

    // The number of GetMetaDataInterface() calls.
    size_t getMetaDataInterfaceCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Metadata import of a fake module. The eval waiter looks up the type definitions of the cross thread dependency
// notification by name, so the double extends MetadataTestUtil::FakeMetaDataImport with the lookup of a type
// definition by its name and its enclosing type, the same way as the metadata API resolves the nested types.
class FakeMetaDataImport final : public MetadataTestUtil::FakeMetaDataImport
{
  public:

    // A type definition that FindTypeDefByName() serves: the name of the type definition, the token of the type
    // definition that encloses it, or mdTypeDefNil for a type definition at the top level of the module, and the
    // token of the type definition.
    struct TypeDef
    {
        WSTRING name;
        mdTypeDef enclosingType{mdTypeDefNil};
        mdTypeDef token{mdTypeDefNil};
    };

    // A request of FindTypeDefByName().
    struct FindTypeDefByNameRequest
    {
        WSTRING name;
        mdTypeDef enclosingType{mdTypeDefNil};
    };

    // Adds a type definition with the given name, nested inside the type definition with token `enclosingType` or
    // at the top level of the module for mdTypeDefNil, and returns its token.
    mdTypeDef AddNamedTypeDef(const WSTRING &name, mdTypeDef enclosingType)
    {
        const mdTypeDef token =
            (enclosingType == mdTypeDefNil) ? AddTypeDef(name) : AddNestedTypeDef(name, enclosingType);
        typeDefs.push_back(TypeDef{name, enclosingType, token});
        return token;
    }

    // Records the request and reports the token of the matching type definition. A type definition that the test
    // did not add is not found, the same way as the metadata API fails for a type of another module.
    HRESULT STDMETHODCALLTYPE FindTypeDefByName(LPCWSTR szTypeDef, mdToken tkEnclosingClass, mdTypeDef *ptd) override
    {
        findTypeDefByNameRequests.push_back(
            FindTypeDefByNameRequest{szTypeDef != nullptr ? WSTRING(szTypeDef) : WSTRING{}, tkEnclosingClass});

        if (szTypeDef == nullptr || ptd == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(findTypeDefByNameResult))
        {
            return findTypeDefByNameResult;
        }

        const auto findIt = std::find_if(typeDefs.cbegin(), typeDefs.cend(), [&](const TypeDef &typeDef)
        { return typeDef.name == szTypeDef && typeDef.enclosingType == tkEnclosingClass; });
        if (findIt == typeDefs.cend())
        {
            return E_FAIL;
        }

        *ptd = findIt->token;
        return S_OK;
    }

    // Result of FindTypeDefByName() that a test can force to fail.
    HRESULT findTypeDefByNameResult{S_OK};

    // The type definitions that FindTypeDefByName() serves.
    std::vector<TypeDef> typeDefs;

    // The requests of FindTypeDefByName(), in call order.
    std::vector<FindTypeDefByNameRequest> findTypeDefByNameRequests;
};

} // namespace EvalWaiterTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_EVALWAITER_TEST_UTIL_H
