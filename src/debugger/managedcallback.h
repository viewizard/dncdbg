// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef DEBUGGER_MANAGEDCALLBACK_H
#define DEBUGGER_MANAGEDCALLBACK_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include <atomic>
#include <functional>
#include <utility>

namespace DNCDbg
{

class ManagedCallback final : public ICorDebugManagedCallback,
                              public ICorDebugManagedCallback2,
                              public ICorDebugManagedCallback3
{
  public:

    explicit ManagedCallback(std::function<void()> notifyProcessExitedCallback)
        : m_notifyProcessExitedCallback(std::move(notifyProcessExitedCallback))
    {
    }

    ManagedCallback(ManagedCallback &&) = delete;
    ManagedCallback(const ManagedCallback &) = delete;
    ManagedCallback &operator=(ManagedCallback &&) = delete;
    ManagedCallback &operator=(const ManagedCallback &) = delete;
    virtual ~ManagedCallback() = default;

    [[nodiscard]] ULONG GetRefCount() const noexcept;

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppInterface) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // ICorDebugManagedCallback

    HRESULT STDMETHODCALLTYPE Breakpoint(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread,
                                         ICorDebugBreakpoint *pBreakpoint) override;
    HRESULT STDMETHODCALLTYPE StepComplete(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread,
                                           ICorDebugStepper *pStepper, CorDebugStepReason reason) override;
    HRESULT STDMETHODCALLTYPE Break(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread) override;
    HRESULT STDMETHODCALLTYPE Exception(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread,
                                        BOOL unhandled) override;
    HRESULT STDMETHODCALLTYPE EvalComplete(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread,
                                           ICorDebugEval *pEval) override;
    HRESULT STDMETHODCALLTYPE EvalException(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread,
                                            ICorDebugEval *pEval) override;
    HRESULT STDMETHODCALLTYPE CreateProcess(ICorDebugProcess *pProcess) override;
    HRESULT STDMETHODCALLTYPE ExitProcess(ICorDebugProcess *pProcess) override;
    HRESULT STDMETHODCALLTYPE CreateThread(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread) override;
    HRESULT STDMETHODCALLTYPE ExitThread(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread) override;
    HRESULT STDMETHODCALLTYPE LoadModule(ICorDebugAppDomain *pAppDomain, ICorDebugModule *pModule) override;
    HRESULT STDMETHODCALLTYPE UnloadModule(ICorDebugAppDomain *pAppDomain, ICorDebugModule *pModule) override;
    HRESULT STDMETHODCALLTYPE LoadClass(ICorDebugAppDomain *pAppDomain, ICorDebugClass *pClass) override;
    HRESULT STDMETHODCALLTYPE UnloadClass(ICorDebugAppDomain *pAppDomain, ICorDebugClass *pClass) override;
    HRESULT STDMETHODCALLTYPE DebuggerError(ICorDebugProcess *pProcess, HRESULT errorHR, DWORD errorCode) override;
    HRESULT STDMETHODCALLTYPE LogMessage(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread, LONG lLevel,
                                         WCHAR *pLogSwitchName, WCHAR *pMessage) override;
    HRESULT STDMETHODCALLTYPE LogSwitch(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread, LONG lLevel,
                                        ULONG ulReason, WCHAR *pLogSwitchName, WCHAR *pParentName) override;
    HRESULT STDMETHODCALLTYPE CreateAppDomain(ICorDebugProcess *pProcess, ICorDebugAppDomain *pAppDomain) override;
    HRESULT STDMETHODCALLTYPE ExitAppDomain(ICorDebugProcess *pProcess, ICorDebugAppDomain *pAppDomain) override;
    HRESULT STDMETHODCALLTYPE LoadAssembly(ICorDebugAppDomain *pAppDomain, ICorDebugAssembly *pAssembly) override;
    HRESULT STDMETHODCALLTYPE UnloadAssembly(ICorDebugAppDomain *pAppDomain, ICorDebugAssembly *pAssembly) override;
    HRESULT STDMETHODCALLTYPE ControlCTrap(ICorDebugProcess *pProcess) override;
    HRESULT STDMETHODCALLTYPE NameChange(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread) override;
    HRESULT STDMETHODCALLTYPE UpdateModuleSymbols(ICorDebugAppDomain *pAppDomain, ICorDebugModule *pModule,
                                                  IStream *pSymbolStream) override;
    HRESULT STDMETHODCALLTYPE EditAndContinueRemap(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread,
                                                   ICorDebugFunction *pFunction, BOOL fAccurate) override;
    HRESULT STDMETHODCALLTYPE BreakpointSetError(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread,
                                                 ICorDebugBreakpoint *pBreakpoint, DWORD dwError) override;

    // ICorDebugManagedCallback2

    HRESULT STDMETHODCALLTYPE FunctionRemapOpportunity(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread,
                                                       ICorDebugFunction *pOldFunction, ICorDebugFunction *pNewFunction,
                                                       uint32_t oldILOffset) override;
    HRESULT STDMETHODCALLTYPE CreateConnection(ICorDebugProcess *pProcess, CONNID dwConnectionId,
                                               WCHAR *pConnName) override;
    HRESULT STDMETHODCALLTYPE ChangeConnection(ICorDebugProcess *pProcess, CONNID dwConnectionId) override;
    HRESULT STDMETHODCALLTYPE DestroyConnection(ICorDebugProcess *pProcess, CONNID dwConnectionId) override;
    HRESULT STDMETHODCALLTYPE Exception(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread,
                                        ICorDebugFrame *pFrame, uint32_t nOffset,
                                        CorDebugExceptionCallbackType dwEventType, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE ExceptionUnwind(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread,
                                              CorDebugExceptionUnwindCallbackType dwEventType, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE FunctionRemapComplete(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread,
                                                    ICorDebugFunction *pFunction) override;
    HRESULT STDMETHODCALLTYPE MDANotification(ICorDebugController *pController, ICorDebugThread *pThread,
                                              ICorDebugMDA *pMDA) override;

    // ICorDebugManagedCallback3

    HRESULT STDMETHODCALLTYPE CustomNotification(ICorDebugThread *pThread, ICorDebugAppDomain *pAppDomain) override;

  private:

    // Note, std::atomic is enough for the fake "COM" reference counting. AddRef() uses a relaxed
    // increment and Release() uses an acquire-release decrement (see managedcallback.cpp). This gives
    // the ordering that reference counting needs, which is weaker than the full barrier of
    // InterlockedIncrement()/InterlockedDecrement().
    std::atomic<ULONG> m_refCount{0};
    std::function<void()> m_notifyProcessExitedCallback;
};

} // namespace DNCDbg

#endif // DEBUGGER_MANAGEDCALLBACK_H
