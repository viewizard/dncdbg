// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef _MSC_VER
#include <wtypes.h>
#endif

#include "config/config.h"
#include "debugger/breakpoints/breakpoints.h"
#include "debugger/callbacksqueue.h"
#include "debugger/evaluation/evalhelpers/evalwaiter.h"
#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "debugger/evaluation/evalhelpers/typeproxy.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/frames.h"
#include "debugger/managedcallback.h"
#include "debugger/threads.h"
#include "debuginfo/debuginfo.h"
#include "metadata/modules.h"
#include "protocol/dap_events.h"
#include "utils/filesystem.h"
#include "utils/logger.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <cassert>
#include <string>

#ifdef _WIN32
#include <limits>
#endif

#if (defined(__APPLE__) && defined(__MACH__))
#include "utils/kqueue.h"
#elif defined(__linux__)
#include "utils/waitpid.h"
#endif

namespace DNCDbg
{

namespace
{

ExceptionCallbackType CorrectedByJMCCatchHandlerEventType(ICorDebugFrame *pFrame)
{
    if (Config::GetJustMyCode())
    {
        BOOL jmcStatus = FALSE;
        ToRelease<ICorDebugFunction> trFunction;
        ToRelease<ICorDebugFunction2> trFunction2;
        if (pFrame != nullptr &&
            SUCCEEDED(pFrame->GetFunction(&trFunction)) &&
            SUCCEEDED(trFunction->QueryInterface(IID_ICorDebugFunction2, reinterpret_cast<void **>(&trFunction2))) &&
            SUCCEEDED(trFunction2->GetJMCStatus(&jmcStatus)) &&
            jmcStatus == TRUE)
        {
            return ExceptionCallbackType::UserCatchHandlerFound;
        }
    }

    return ExceptionCallbackType::CatchHandlerFound;
}

// Maps the ICorDebugManagedCallback2::Exception() event type to the corresponding ExceptionCallbackType value.
// See
// https://learn.microsoft.com/en-us/dotnet/framework/unmanaged-api/debugging/icordebugmanagedcallback2-exception-method
ExceptionCallbackType CorrectedExceptionCallbackType(CorDebugExceptionCallbackType dwEventType, ICorDebugFrame *pFrame)
{
    switch (dwEventType)
    {
        case DEBUG_EXCEPTION_FIRST_CHANCE:
            return ExceptionCallbackType::FirstChance;
        case DEBUG_EXCEPTION_USER_FIRST_CHANCE:
            return ExceptionCallbackType::UserFirstChance;
        case DEBUG_EXCEPTION_CATCH_HANDLER_FOUND:
            return CorrectedByJMCCatchHandlerEventType(pFrame);
        case DEBUG_EXCEPTION_UNHANDLED:
            return ExceptionCallbackType::Unhandled;
        default:
            assert(false);
            return ExceptionCallbackType::Unknown;
    }
}

// Get the debuggee process exit code.
//
// macOS: the wait status exit code is int (signed int)
// Linux: the exit() and _exit() arguments are int (signed int)
// Windows: the ExitProcess() and TerminateProcess() arguments are UINT (unsigned int)
// Windows: the GetExitCodeProcess() output is DWORD (unsigned long)
// The internal CoreCLR variable LatchedExitCode is INT32 (signed int)
// A C# Main() return value is int (signed int), or void (treated as 0)
int GetProcessExitCode([[maybe_unused]] ICorDebugProcess *pProcess) // NOLINT(misc-const-correctness)
{
#if (defined(__APPLE__) && defined(__MACH__))
    return MacKqueue::GetExitCode();
#elif defined(__linux__)
    return WaitpidHook::GetExitCode();
#elif defined(_WIN32)
    HPROCESS hProcess = nullptr;
    if (FAILED(pProcess->GetHandle(&hProcess)))
    {
        return 0;
    }

    DWORD dwExitCode = 0;
    if (GetExitCodeProcess(hProcess, &dwExitCode) == FALSE)
    {
        return 0;
    }

    assert(dwExitCode <= static_cast<DWORD>(std::numeric_limits<int>::max()));
    return static_cast<int>(dwExitCode);
#else
#error "Unsupported platform"
#endif
}

} // unnamed namespace

ULONG ManagedCallback::GetRefCount() const noexcept
{
    // Note, acquire ordering pairs with the release part of Release().
    return m_refCount.load(std::memory_order_acquire);
}

// IUnknown

HRESULT STDMETHODCALLTYPE ManagedCallback::QueryInterface(REFIID riid, void **ppInterface)
{
    if (ppInterface == nullptr)
    {
        return E_POINTER;
    }

    if (riid == IID_ICorDebugManagedCallback) // NOLINT(readability-implicit-bool-conversion)
    {
        *ppInterface = static_cast<ICorDebugManagedCallback *>(this);
    }
    else if (riid == IID_ICorDebugManagedCallback2) // NOLINT(readability-implicit-bool-conversion)
    {
        *ppInterface = static_cast<ICorDebugManagedCallback2 *>(this);
    }
    else if (riid == IID_ICorDebugManagedCallback3) // NOLINT(readability-implicit-bool-conversion)
    {
        *ppInterface = static_cast<ICorDebugManagedCallback3 *>(this);
    }
    else if (riid == IID_IUnknown) // NOLINT(readability-implicit-bool-conversion)
    {
        *ppInterface = static_cast<IUnknown *>(static_cast<ICorDebugManagedCallback *>(this));
    }
    else
    {
        *ppInterface = nullptr;
        return E_NOINTERFACE;
    }

    this->AddRef();
    return S_OK;
}

ULONG STDMETHODCALLTYPE ManagedCallback::AddRef()
{
    // Note, a relaxed increment is enough here, as in other reference counting implementations:
    // the caller already holds a valid reference, so the increment does not need to order other memory accesses.
    return m_refCount.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG STDMETHODCALLTYPE ManagedCallback::Release()
{
    // Note, the release part publishes the writes made through this reference, and the acquire part makes
    // them visible to the thread that drops the last reference.
    const ULONG refCount = m_refCount.fetch_sub(1, std::memory_order_acq_rel);
    assert(refCount > 0);

    // Note, the object itself is never deleted here: the external holder keeps the object alive during the
    // debugger lifetime, so our fake "COM" only counts the references.

    return refCount - 1;
}

// ICorDebugManagedCallback

HRESULT STDMETHODCALLTYPE ManagedCallback::Breakpoint(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread,
                                                      ICorDebugBreakpoint *pBreakpoint)
{
    return CallbacksQueue::AddCallbackToQueue(pAppDomain, [pAppDomain, pThread, pBreakpoint]
    {
        pAppDomain->AddRef();
        pThread->AddRef();
        pBreakpoint->AddRef();
        CallbacksQueue::EmplaceBack(CallbacksQueue::CallbackQueueCall::Breakpoint, pAppDomain, pThread, pBreakpoint,
                                    STEP_NORMAL, ExceptionCallbackType::FirstChance);
    });
}

HRESULT STDMETHODCALLTYPE ManagedCallback::StepComplete(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread,
                                                        ICorDebugStepper * /*pStepper*/, CorDebugStepReason reason)
{
    return CallbacksQueue::AddCallbackToQueue(pAppDomain, [pAppDomain, pThread, reason]
    {
        pAppDomain->AddRef();
        pThread->AddRef();
        CallbacksQueue::EmplaceBack(CallbacksQueue::CallbackQueueCall::StepComplete, pAppDomain, pThread, nullptr,
                                    reason, ExceptionCallbackType::FirstChance);
    });
}

HRESULT STDMETHODCALLTYPE ManagedCallback::Break(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread)
{
    return CallbacksQueue::AddCallbackToQueue(pAppDomain, [pAppDomain, pThread]
    {
        pAppDomain->AddRef();
        pThread->AddRef();
        CallbacksQueue::EmplaceBack(CallbacksQueue::CallbackQueueCall::Break, pAppDomain, pThread, nullptr, STEP_NORMAL,
                                    ExceptionCallbackType::FirstChance);
    });
}

HRESULT STDMETHODCALLTYPE ManagedCallback::Exception(ICorDebugAppDomain *pAppDomain, ICorDebugThread * /*pThread*/,
                                                     BOOL /*unhandled*/)
{
    // Obsolete callback
    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::EvalComplete(ICorDebugAppDomain * /*pAppDomain*/, ICorDebugThread *pThread,
                                                        ICorDebugEval *pEval)
{
    EvalWaiter::NotifyEvalComplete(pThread, pEval);
    return S_OK; // Eval-related routine - no callbacks queue related code here.
}

HRESULT STDMETHODCALLTYPE ManagedCallback::EvalException(ICorDebugAppDomain * /*pAppDomain*/, ICorDebugThread *pThread,
                                                         ICorDebugEval *pEval)
{
    EvalWaiter::NotifyEvalComplete(pThread, pEval);
    return S_OK; // Eval-related routine - no callbacks queue related code here.
}

// https://docs.microsoft.com/en-us/dotnet/framework/unmanaged-api/debugging/icordebugmanagedcallback-createprocess-method
// Notifies the debugger when a process has been attached or started for the first time.
// Remarks
// This method is not called until the common language runtime is initialized. Most of the ICorDebug methods will return
// CORDBG_E_NOTREADY before the CreateProcess callback.
HRESULT STDMETHODCALLTYPE ManagedCallback::CreateProcess(ICorDebugProcess *pProcess)
{
    // Important! Take care of the callback queue before the NotifyProcessCreated() call.
    // In case of `attach`, the NotifyProcessCreated() call notifies the debugger that the debuggee process is
    // attached, and the debugger should stop the debuggee process by a direct `Pause()` call. On the other hand,
    // the callback queue has a bunch of asynchronously added entries and, for example, `CreateThread()` could be
    // called after this callback and break our debugger logic.
    ToRelease<ICorDebugAppDomainEnum> trAppDomainEnum;
    if (SUCCEEDED(pProcess->EnumerateAppDomains(&trAppDomainEnum)))
    {
        ToRelease<ICorDebugAppDomain> trAppDomain;
        ULONG domainsFetched = 0;
        // At this point we have only one domain for sure.
        if (SUCCEEDED(trAppDomainEnum->Next(1, &trAppDomain, &domainsFetched)) && domainsFetched == 1)
        {
            return CallbacksQueue::AddCallbackToQueue(trAppDomain, [&trAppDomain]
            {
                CallbacksQueue::EmplaceBack(CallbacksQueue::CallbackQueueCall::CreateProcess, trAppDomain.Detach(),
                                            nullptr, nullptr, STEP_NORMAL, ExceptionCallbackType::FirstChance);
            });
        }
    }

    return CallbacksQueue::ContinueProcess(pProcess);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::ExitProcess(ICorDebugProcess *pProcess)
{
    if (EvalWaiter::IsEvalRunning())
    {
        LOGW(log << "The target process exited while evaluating the function.");
    }

    EvalWaiter::NotifyEvalComplete(nullptr, nullptr);

    DAP::EmitExitedEvent(ExitedEvent(GetProcessExitCode(pProcess)));
    if (m_notifyProcessExitedCallback)
    {
        m_notifyProcessExitedCallback();
    }
    DAP::EmitTerminatedEvent();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE ManagedCallback::CreateThread(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread)
{
    if (EvalWaiter::IsEvalRunning())
    {
        LOGW(log << "Thread was created by user code during evaluation with implicit user code execution.");
    }

    const ThreadId threadId(Threads::GetId(pThread));
    Threads::Add(pThread, threadId);

    DAP::EmitThreadEvent(ThreadEvent(ThreadEventReason::Started, threadId));
    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::ExitThread(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread)
{
    const ThreadId threadId(Threads::GetId(pThread));
    Threads::Remove(threadId);

    EvalWaiter::NotifyEvalComplete(pThread, nullptr);
    if (Threads::GetLastStoppedThreadId() == threadId)
    {
        Threads::InvalidateLastStoppedThread();
    }

    Breakpoints::ManagedCallbackExitThread(pThread);

    DAP::EmitThreadEvent(ThreadEvent(ThreadEventReason::Exited, threadId));
    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::LoadModule(ICorDebugAppDomain *pAppDomain, ICorDebugModule *pModule)
{
    Module &module = Modules::GetNewModuleRef();
    module.path = Modules::GetModuleFilePath(pModule);
    module.name = GetFileName(module.path);

    DebugInfo::TryLoadModuleSymbols(pModule, module);
    // Note, LoadModuleMetadata() must be called after debug info (symbols) load.
    Modules::LoadModuleMetadata(pModule, module);
    DAP::EmitModuleEvent(ModuleEvent(ModuleEventReason::New, module));

    if (module.symbolStatus == SymbolStatus::Loaded)
    {
#ifdef DEBUG_INTERNAL_TESTS
        const size_t bpCountBeforeLoad = Breakpoints::GetBreakpointsCount();
#endif // DEBUG_INTERNAL_TESTS
        Breakpoints::ManagedCallbackLoadModule(pModule);
#ifdef DEBUG_INTERNAL_TESTS
        const size_t bpCountAfterLoad = Breakpoints::GetBreakpointsCount();
        Breakpoints::ManagedCallbackUnloadModule(pModule);
        assert(bpCountBeforeLoad == Breakpoints::GetBreakpointsCount());
        Breakpoints::ManagedCallbackLoadModule(pModule);
        assert(bpCountAfterLoad == Breakpoints::GetBreakpointsCount());
#endif // DEBUG_INTERNAL_TESTS
    }

    const bool privateCoreLib = (module.name == "System.Private.CoreLib.dll");
    if (privateCoreLib)
    {
        EvalWaiter::SetupCrossThreadDependencyNotificationClass(pModule);
        SystemTypes::ManagedCallbackLoadModule(pModule);
    }

    Walkers::ManagedCallbackLoadModule(pModule);

    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::UnloadModule(ICorDebugAppDomain *pAppDomain, ICorDebugModule *pModule)
{
    Breakpoints::ManagedCallbackUnloadModule(pModule);
    Walkers::ManagedCallbackUnloadModule(pModule);
    TypeProxy::ManagedCallbackUnloadModule(pModule);

    Module removedModule;
    if (SUCCEEDED(Modules::RemoveModule(pModule, removedModule)))
    {
        DAP::EmitModuleEvent(ModuleEvent(ModuleEventReason::Removed, removedModule));
    }

    DebugInfo::UnloadModuleSymbols(pModule);

    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::LoadClass(ICorDebugAppDomain *pAppDomain, ICorDebugClass * /*pClass*/)
{
    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::UnloadClass(ICorDebugAppDomain *pAppDomain, ICorDebugClass * /*pClass*/)
{
    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::DebuggerError(ICorDebugProcess *pProcess, HRESULT /*errorHR*/,
                                                         DWORD /*errorCode*/)
{
    return CallbacksQueue::ContinueProcess(pProcess);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::LogMessage(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread,
                                                      LONG /*lLevel*/, WCHAR * /*pLogSwitchName*/, WCHAR *pMessage)
{
    if (EvalWaiter::IsEvalRunning())
    {
        pAppDomain->Continue(0); // Eval-related routine - ignore callbacks queue, continue process execution.
        return S_OK;
    }

    OutputEvent event(OutputCategory::StdOut, ToUtf8(pMessage) + '\n');

    const ThreadId threadId(Threads::GetId(pThread));
    if (threadId)
    {
        // Find the first frame with source file data (code with PDB/user code). The frame walk stops
        // as soon as such a frame is found, so only the frames up to it are resolved.
        StackFrame stackFrame;
        if (SUCCEEDED(GetFirstStackFrameWithSource(pThread, threadId, stackFrame)))
        {
            event.source = std::move(stackFrame.source);
            event.line = stackFrame.line;
            event.column = stackFrame.column;
        }
    }

    DAP::EmitOutputEvent(event);
    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::LogSwitch(ICorDebugAppDomain *pAppDomain, ICorDebugThread * /*pThread*/,
                                                     LONG /*lLevel*/, ULONG /*ulReason*/, WCHAR * /*pLogSwitchName*/,
                                                     WCHAR * /*pParentName*/)
{
    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::CreateAppDomain(ICorDebugProcess *pProcess,
                                                           ICorDebugAppDomain * /*pAppDomain*/)
{
    return CallbacksQueue::ContinueProcess(pProcess);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::ExitAppDomain(ICorDebugProcess *pProcess,
                                                         ICorDebugAppDomain * /*pAppDomain*/)
{
    return CallbacksQueue::ContinueProcess(pProcess);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::LoadAssembly(ICorDebugAppDomain *pAppDomain,
                                                        ICorDebugAssembly * /*pAssembly*/)
{
    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::UnloadAssembly(ICorDebugAppDomain *pAppDomain,
                                                          ICorDebugAssembly * /*pAssembly*/)
{
    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::ControlCTrap(ICorDebugProcess *pProcess)
{
    return CallbacksQueue::ContinueProcess(pProcess);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::NameChange(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread)
{
    Threads::ChangeName(pThread);
    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::UpdateModuleSymbols(ICorDebugAppDomain *pAppDomain,
                                                               ICorDebugModule * /*pModule*/,
                                                               IStream * /*pSymbolStream*/)
{
    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::EditAndContinueRemap(ICorDebugAppDomain *pAppDomain,
                                                                ICorDebugThread * /*pThread*/,
                                                                ICorDebugFunction * /*pFunction*/, BOOL /*fAccurate*/)
{
    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::BreakpointSetError(ICorDebugAppDomain *pAppDomain,
                                                              ICorDebugThread * /*pThread*/,
                                                              ICorDebugBreakpoint * /*pBreakpoint*/, DWORD /*dwError*/)
{
    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

// ICorDebugManagedCallback2

HRESULT STDMETHODCALLTYPE ManagedCallback::FunctionRemapOpportunity(ICorDebugAppDomain *pAppDomain,
                                                                    ICorDebugThread * /*pThread*/,
                                                                    ICorDebugFunction * /*pOldFunction*/,
                                                                    ICorDebugFunction * /*pNewFunction*/,
                                                                    uint32_t /*oldILOffset*/)
{
    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::CreateConnection(ICorDebugProcess *pProcess, CONNID /*dwConnectionId*/,
                                                            WCHAR * /*pConnName*/)
{
    return CallbacksQueue::ContinueProcess(pProcess);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::ChangeConnection(ICorDebugProcess *pProcess, CONNID /*dwConnectionId*/)
{
    return CallbacksQueue::ContinueProcess(pProcess);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::DestroyConnection(ICorDebugProcess *pProcess, CONNID /*dwConnectionId*/)
{
    return CallbacksQueue::ContinueProcess(pProcess);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::Exception(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread,
                                                     ICorDebugFrame *pFrame, uint32_t /*nOffset*/,
                                                     CorDebugExceptionCallbackType dwEventType, DWORD /*dwFlags*/)
{
    return CallbacksQueue::AddCallbackToQueue(pAppDomain, [pAppDomain, pThread, pFrame, dwEventType]
    {
        // pFrame could be neutered in case of evaluation during break, so all work with pFrame must be done in the
        // callback itself.
        pAppDomain->AddRef();
        pThread->AddRef();
        CallbacksQueue::EmplaceBack(CallbacksQueue::CallbackQueueCall::Exception, pAppDomain, pThread, nullptr,
                                    STEP_NORMAL, CorrectedExceptionCallbackType(dwEventType, pFrame));
    });
}

HRESULT STDMETHODCALLTYPE ManagedCallback::ExceptionUnwind(ICorDebugAppDomain *pAppDomain,
                                                           ICorDebugThread * /*pThread*/,
                                                           CorDebugExceptionUnwindCallbackType /*dwEventType*/,
                                                           DWORD /*dwFlags*/)
{
    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::FunctionRemapComplete(ICorDebugAppDomain *pAppDomain,
                                                                 ICorDebugThread * /*pThread*/,
                                                                 ICorDebugFunction * /*pFunction*/)
{
    return CallbacksQueue::ContinueAppDomain(pAppDomain);
}

HRESULT STDMETHODCALLTYPE ManagedCallback::MDANotification(ICorDebugController *pController, ICorDebugThread *pThread,
                                                           ICorDebugMDA * /*pMDA*/)
{
    // Note, the thread is null if the MDA was fired on a native thread or on a managed thread that has not
    // entered managed code yet, so the controller is used instead. The controller is either a process
    // or an application domain object.
    ToRelease<ICorDebugProcess> trProcess;
    if (pThread != nullptr)
    {
        pThread->GetProcess(&trProcess);
    }
    else if (pController != nullptr &&
             FAILED(pController->QueryInterface(IID_ICorDebugProcess, reinterpret_cast<void **>(&trProcess))))
    {
        ToRelease<ICorDebugAppDomain> trAppDomain;
        if (SUCCEEDED(pController->QueryInterface(IID_ICorDebugAppDomain, reinterpret_cast<void **>(&trAppDomain))))
        {
            return CallbacksQueue::ContinueAppDomain(trAppDomain);
        }
    }

    return CallbacksQueue::ContinueProcess(trProcess);
}

// ICorDebugManagedCallback3

HRESULT STDMETHODCALLTYPE ManagedCallback::CustomNotification(ICorDebugThread *pThread, ICorDebugAppDomain *pAppDomain)
{
    EvalWaiter::ManagedCallbackCustomNotification(pThread);
    pAppDomain->Continue(0); // Eval-related routine - ignore callbacks queue, continue process execution.
    return S_OK;
}

} // namespace DNCDbg
