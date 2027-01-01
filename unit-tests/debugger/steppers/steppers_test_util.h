// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_STEPPERS_STEPPERS_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_STEPPERS_STEPPERS_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the steppers facade tests.
//
// The steppers facade hides the simple and the async steppers from the rest of the debugger code: it sets up the
// step of a thread through the simple and the async steppers, checks a breakpoint hit of the thread against the
// pending step of both steppers, completes or continues the step of the thread, deactivates the steppers of a
// process, either directly or through one of its application domains, and clears the state of the steppers on the
// debug session cleanup. For the step filtering and the debugger attributes, the facade reads the method name,
// the properties of the declaring type and the custom attributes of the type and the method through the metadata
// import API of the module, and takes the step start sequence point and the next user code IL offset from the debug
// info layer.
//
// The doubles below serve the debuggee to the facade under test, so a test builds the debuggee it needs:
// - FakeThread is the stepping thread: it reports the process and the active frame of the thread;
// - FakeFrame is the IL frame of the stopped thread: it reports the function and the instruction pointer of the
//   frame, the mapping result of the instruction pointer and whether the frame supports the IL frame interface;
// - FakeFunction is the function of the frame: it reports the method token and the module of the function;
// - FakeModule is the module of the function: it reports the base address and the metadata import of the module;
// - FakeAppDomain reports the process of the application domain;
// - FakeProcess is the process of the thread and of the application domain, which the facade passes to the
//   steppers layers.
//
// The layers below the facade - the simple stepper, the async stepper and the debug info layer - are replaced by
// the doubles of steppers_test_stub.cpp, which record the requests in SteppersStub and return the results stored
// there, so a test configures the results it needs and checks which layers the facade called, with which arguments
// and in which order. The metadata of the module is served by MetadataTestUtil::FakeMetaDataImport, so a test
// describes the method of the frame, its declaring type, the properties of the declaring type and the custom
// attributes of the type and the method directly.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the
// member variables of a double are public, so a test sets up the debuggee directly and checks what the facade
// requested. The doubles keep the reference count of the object, but they are never destroyed by a release of the
// last reference, so a test can keep using them. The interface methods that the facade does not use return
// E_NOTIMPL.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "debuginfo/pdb.h"
#include "types/types.h"
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace SteppersTestUtil
{

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL), so the QueryInterface() doubles
// compare the requested interface ID with this value themselves.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// The state of the test doubles of the steppers facade tests. The doubles of the simple stepper, the async stepper
// and the debug info layer record the calls of the facade here and return the results stored here, so a test
// configures the results it needs and checks which layers the facade called, with which arguments and in which
// order.
struct SteppersStub
{
    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The results of the simple stepper.
    HRESULT simpleSetupStepResult{S_OK};
    HRESULT simpleBreakpointResult{S_OK};
    HRESULT simpleDisableAllResult{S_OK};

    // The results of the async stepper.
    HRESULT asyncSetupStepResult{S_OK};
    HRESULT asyncBreakpointResult{S_OK};
    HRESULT asyncDisableAllResult{S_OK};

    // The results of the debug info layer and the values it reports. The frame sequence point is the step start
    // sequence point of the frame, the next user code IL offset is the IL offset of the next user code at or after
    // the instruction pointer, and the sequence point is the sequence point of the statement at the instruction
    // pointer when the step completes.
    HRESULT getSequencePointByFrameResult{S_OK};
    DNCDbg::PDB::SequencePoint frameSequencePoint;
    HRESULT getNextUserCodeILOffsetResult{S_OK};
    uint32_t nextUserCodeILOffset{0};
    HRESULT getSequencePointByILOffsetResult{S_OK};
    DNCDbg::PDB::SequencePoint sequencePoint;

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The names of the calls, in call order.
    std::vector<std::string_view> callLog;

    // A request of the SetupStep() double of the simple and the async steppers.
    struct SetupStepRequest
    {
        ICorDebugThread *pThread{nullptr};
        DNCDbg::StepType stepType{DNCDbg::StepType::StepOver};
    };

    // The requests of SimpleStepper::SetupStep() and AsyncStepper::SetupStep(), in call order.
    std::vector<SetupStepRequest> simpleSetupStepRequests;
    std::vector<SetupStepRequest> asyncSetupStepRequests;

    // A request of SimpleStepper::ManagedCallbackBreakpoint().
    struct SimpleBreakpointRequest
    {
        ICorDebugAppDomain *pAppDomain{nullptr};
        ICorDebugThread *pThread{nullptr};
    };

    // The requests of SimpleStepper::ManagedCallbackBreakpoint() and AsyncStepper::ManagedCallbackBreakpoint(), in
    // call order. The async stepper callback checks a breakpoint hit without the application domain.
    std::vector<SimpleBreakpointRequest> simpleBreakpointRequests;
    std::vector<ICorDebugThread *> asyncBreakpointRequests;

    // The processes passed to SimpleStepper::DisableAll(), in call order.
    std::vector<ICorDebugProcess *> simpleDisableAllRequests;

    // A request of DebugInfo::GetNextUserCodeILOffset().
    struct NextUserCodeILOffsetRequest
    {
        ICorDebugModule *pModule{nullptr};
        mdMethodDef methodToken{mdMethodDefNil};
        uint32_t ilOffset{0};
    };

    // A request of DebugInfo::GetSequencePointByILOffset().
    struct SequencePointRequest
    {
        CORDB_ADDRESS modAddress{0};
        mdMethodDef methodToken{mdMethodDefNil};
        uint32_t ilOffset{0};
    };

    // The requests of the debug info layer, in call order.
    std::vector<ICorDebugFrame *> getSequencePointByFrameRequests;
    std::vector<NextUserCodeILOffsetRequest> getNextUserCodeILOffsetRequests;
    std::vector<SequencePointRequest> getSequencePointByILOffsetRequests;

    // The numbers of the step complete, the deactivation and the cleanup calls of the steppers layers. The
    // deactivation of the simple stepper is recorded with the processes it was requested for, so only the
    // deactivation of the async stepper, which takes no argument, needs a counter.
    size_t simpleStepCompleteCalls{0};
    size_t asyncStepCompleteCalls{0};
    size_t asyncDisableAllCalls{0};
    size_t simpleCleanupCalls{0};
    size_t asyncCleanupCalls{0};
};

// Returns the state of the test doubles. The doubles and the tests share it, because the facade calls the layers
// below it through their free functions.
SteppersStub &GetStub();

// Adds the name of a call to the call log of the stub.
inline void LogCall(std::string_view name)
{
    GetStub().callLog.push_back(name);
}

// Process of a fake debuggee. The steppers facade passes the process of the thread to the steppers layers and reads
// the process of the application domain on a domain deactivation, so the process of the tests serves no method of
// the managed debugging API.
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

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Application domain of a fake debuggee. The steppers facade reads the process of the domain to deactivate the
// steppers of that process, so the domain reports the process that the test configured.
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

    // Counts the request and reports the configured process of the domain.
    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess **ppProcess) override
    {
        ++getProcessCalls;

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

    // The process of the domain, reported by GetProcess().
    ICorDebugProcess *pProcess{nullptr};

    // Result of GetProcess() that a test can force to fail.
    HRESULT getProcessResult{S_OK};

    // The number of GetProcess() calls.
    size_t getProcessCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of a fake debuggee. The steppers facade reads the process of the thread to deactivate the steppers of the
// process and the active frame of the thread to check the statement that the step completes on, so the thread
// reports them and records the requests.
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

    // Counts the request and reports the configured process of the thread.
    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess **ppProcess) override
    {
        ++getProcessCalls;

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

    // Counts the request and reports the configured active frame of the thread. Like the managed debugging API, a
    // thread without an active frame reports a null frame.
    HRESULT STDMETHODCALLTYPE GetActiveFrame(ICorDebugFrame **ppFrame) override
    {
        ++getActiveFrameCalls;

        if (ppFrame == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppFrame = nullptr;
        if (FAILED(getActiveFrameResult))
        {
            return getActiveFrameResult;
        }

        if (pActiveFrame == nullptr)
        {
            return S_OK;
        }

        *ppFrame = pActiveFrame;
        pActiveFrame->AddRef();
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

    // The process of the thread, reported by GetProcess().
    ICorDebugProcess *pProcess{nullptr};

    // The active frame of the thread, reported by GetActiveFrame(), or nullptr for a thread without an active frame.
    ICorDebugFrame *pActiveFrame{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getProcessResult{S_OK};
    HRESULT getActiveFrameResult{S_OK};

    // The numbers of the GetProcess() and GetActiveFrame() calls.
    size_t getProcessCalls{0};
    size_t getActiveFrameCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// IL frame of a fake debuggee. The steppers facade reads the function of the active frame, the instruction pointer
// of the frame and the mapping result of the instruction pointer, so the frame reports the function and the
// instruction pointer that the test configured. The `supportsILFrame` flag selects whether QueryInterface() reports
// the IL frame interface, so a test builds a frame that is not an IL frame.
class FakeFrame final : public ICorDebugILFrame
{
  public:

    // Returns the ICorDebugFrame interface of the object. Every frame interface derives from ICorDebugFrame, so the
    // pointer is taken through the IL frame interface.
    [[nodiscard]] ICorDebugFrame *AsFrame() noexcept
    {
        return static_cast<ICorDebugFrame *>(static_cast<ICorDebugILFrame *>(this));
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugFrame)
        {
            *ppvObject = AsFrame();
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

    // Reports the configured function of the frame.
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

    // ICorDebugILFrame

    // Counts the request and reports the configured instruction pointer and its mapping result.
    HRESULT STDMETHODCALLTYPE GetIP(ULONG32 *pnOffset, CorDebugMappingResult *pMappingResult) override
    {
        ++getIPCalls;

        if (FAILED(getIPResult))
        {
            return getIPResult;
        }

        if (pnOffset == nullptr || pMappingResult == nullptr)
        {
            return E_INVALIDARG;
        }

        *pnOffset = ipOffset;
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

    // The function of the frame, reported by GetFunction().
    ICorDebugFunction *pFunction{nullptr};

    // The IL offset of the instruction pointer of the frame and the mapping result of the instruction pointer, which
    // GetIP() reports.
    uint32_t ipOffset{0};
    CorDebugMappingResult mappingResult{MAPPING_EXACT};

    // Whether QueryInterface() reports the IL frame interface of the frame.
    bool supportsILFrame{true};

    // Results of the methods that a test can force to fail.
    HRESULT getFunctionResult{S_OK};
    HRESULT getIPResult{S_OK};

    // The number of GetIP() calls.
    size_t getIPCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function of a fake debuggee. The steppers facade reads the method token and the module of the function, so the
// function reports them and records the requests.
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

    // Counts the request and reports the configured module of the function.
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

    // The module of the function, reported by GetModule().
    ICorDebugModule *pModule{nullptr};

    // The method token of the function, reported by GetToken().
    mdMethodDef token{mdMethodDefNil};

    // Results of the methods that a test can force to fail.
    HRESULT getModuleResult{S_OK};
    HRESULT getTokenResult{S_OK};

    // The number of GetModule() calls.
    size_t getModuleCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Module of a fake debuggee. The steppers facade reads the metadata import interface of the module to filter the
// step and the base address of the module to find the sequence point of the statement at the instruction pointer, so
// the module reports the metadata import and the base address that the test configured. The metadata import is
// served by MetadataTestUtil::FakeMetaDataImport.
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

    // Counts the request and reports the configured base address of the module.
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

    // Counts the request and reports the configured metadata import of the module.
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

    // The metadata import of the module, reported by GetMetaDataInterface(), or nullptr when the module has no
    // metadata.
    IMetaDataImport *pMetaDataImport{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getBaseAddressResult{S_OK};
    HRESULT getMetaDataInterfaceResult{S_OK};

    // The numbers of the GetBaseAddress() and GetMetaDataInterface() calls.
    size_t getBaseAddressCalls{0};
    size_t getMetaDataInterfaceCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace SteppersTestUtil

#endif // UNIT_TESTS_DEBUGGER_STEPPERS_STEPPERS_TEST_UTIL_H
