// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/evalhelpers/evalwaiter.h"
#include "config/config.h"
#include "utils/hresult.h"
#include "utils/logger.h"
#include "utils/print.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <utility>

namespace DNCDbg::EvalWaiter
{

namespace
{

struct EvalResultData
{
    ToRelease<ICorDebugValue> trEval;
    HRESULT hr = E_FAIL;
};

// Only one evaluation can run at a time, so the entire eval state fits into a single statically
// allocated slot: no heap allocation happens on the eval path.
// The slot is protected by GetEvalStateMutex(), and the result availability is signaled through
// GetEvalStateCV().
struct EvalState
{
    EvalState() = default;
    EvalState(const EvalState &) = delete;
    EvalState &operator=(const EvalState &) = delete;
    EvalState(EvalState &&) = delete;
    EvalState &operator=(EvalState &&) = delete;
    ~EvalState() = default;

    // ID of the thread that the eval was started for.
    DWORD threadId = 0;
    // Eval in progress. The interface is owned by the debugger API; it is cleared together with isRunning,
    // so a late notification can't use a stale pointer.
    ICorDebugEval *pEval = nullptr;
    // Result of the completed eval, taken by the waiting thread.
    EvalResultData result;
    // Set while the eval is in progress, so that managed callbacks don't pause/interrupt managed code execution.
    bool isRunning = false;
    // Set when the eval result (or the eval failure) is ready for the waiting thread.
    bool isCompleted = false;
};

std::atomic<bool> &GetEvalCanceled()
{
    static std::atomic<bool> evalCanceled{false};
    return evalCanceled;
}

std::atomic<bool> &GetEvalCrossThreadDependency()
{
    static std::atomic<bool> evalCrossThreadDependency{false};
    return evalCrossThreadDependency;
}

ToRelease<ICorDebugClass> &GetCrossThreadDependencyNotification()
{
    static ToRelease<ICorDebugClass> trCrossThreadDependencyNotification;
    return trCrossThreadDependencyNotification;
}

EvalState &GetEvalState()
{
    static EvalState evalState;
    return evalState;
}

std::mutex &GetWaitEvalResultMutex()
{
    static std::mutex waitEvalResultMutex;
    return waitEvalResultMutex;
}

std::mutex &GetEvalStateMutex()
{
    static std::mutex evalStateMutex;
    return evalStateMutex;
}

std::condition_variable &GetEvalStateCV()
{
    static std::condition_variable evalStateCV;
    return evalStateCV;
}

// Drops the eval state without reporting a result. The caller must hold GetEvalStateMutex().
void ResetEvalState(EvalState &evalState)
{
    evalState.pEval = nullptr;
    evalState.isRunning = false;
    evalState.result.trEval.Free();
    evalState.result.hr = E_FAIL;
}

// Waits for the eval to complete. Returns false if the timeout expired. The mutex is released on return.
bool WaitForEvalCompletion(uint32_t timeoutMs)
{
    std::unique_lock lock(GetEvalStateMutex());
    return GetEvalStateCV().wait_for(lock, std::chrono::milliseconds(timeoutMs),
                                     [] { return GetEvalState().isCompleted; });
}

// Finds the eval that is currently running for the thread. Returns nullptr if there is none.
ICorDebugEval *FindEvalForThread(ICorDebugThread *pThread)
{
    DWORD threadId = 0;
    if (FAILED(pThread->GetID(&threadId)))
    {
        return nullptr;
    }

    const std::scoped_lock lock(GetEvalStateMutex());
    const EvalState &evalState = GetEvalState();
    if (!evalState.isRunning || evalState.threadId != threadId)
    {
        return nullptr;
    }

    return evalState.pEval;
}

// Marks the eval as running and starts it. There is no easy way to abort the eval setup in case of
// an error in the debugger API, so the eval is set up only when all is OK, right before the process is resumed.
HRESULT StartEval(ICorDebugProcess *pProcess, ICorDebugThread *pThread, ICorDebugEval *pEval,
                  const WaitEvalResultCallback &cbSetupEval)
{
    HRESULT hr = S_OK;
    DWORD threadId = 0;
    IfFailRet(pThread->GetID(&threadId));

    {
        const std::scoped_lock lock(GetEvalStateMutex());
        EvalState &evalState = GetEvalState();
        assert(!evalState.isRunning); // We can have only 1 eval, and the previous one must be completed.
        evalState.threadId = threadId;
        evalState.pEval = pEval;
        evalState.isRunning = true;
        evalState.isCompleted = false;
    }

    if (FAILED(hr = cbSetupEval(pEval)))
    {
        LOGE(log << "Setup eval failed, " << FormatHexErrorCode(hr));
    }
    else if (FAILED(hr = pProcess->Continue(0)))
    {
        LOGE(log << "Continue() failed, " << FormatHexErrorCode(hr));
    }

    if (FAILED(hr))
    {
        // Discard the eval. This is the thread that waits for the result, so the failure is returned
        // to the caller directly and no notification is needed.
        const std::scoped_lock lock(GetEvalStateMutex());
        EvalState &evalState = GetEvalState();
        ResetEvalState(evalState);
    }

    return hr;
}

HRESULT SetEnableCustomNotification(ICorDebugProcess *pProcess, BOOL fEnable)
{
    if (GetCrossThreadDependencyNotification() == nullptr)
    {
        return S_OK;
    }

    HRESULT hr = S_OK;
    ToRelease<ICorDebugProcess3> trProcess3;
    IfFailRet(pProcess->QueryInterface(IID_ICorDebugProcess3, reinterpret_cast<void **>(&trProcess3)));
    return trProcess3->SetEnableCustomNotification(GetCrossThreadDependencyNotification(), fEnable);
}

} // unnamed namespace

HRESULT WaitEvalResult(ICorDebugThread *pThread, ICorDebugValue **ppEvalResult,
                       const WaitEvalResultCallback &cbSetupEval)
{
    // Important! Evaluation should be performed for 1 thread only.
    const std::scoped_lock lock(GetWaitEvalResultMutex());

    // During evaluation, user code could be executed implicitly, which could trigger callbacks such as breakpoints,
    // exceptions, etc. Make sure all managed callbacks ignore the standard logic during evaluation and don't
    // pause/interrupt managed code execution.

    HRESULT hr = S_OK;
    ToRelease<ICorDebugProcess> trProcess;
    IfFailRet(pThread->GetProcess(&trProcess));
    if (trProcess == nullptr)
    {
        return E_FAIL;
    }
    DWORD evalThreadId = 0;
    IfFailRet(pThread->GetID(&evalThreadId));

    // Note, we need to suspend all managed threads that are not used for eval during the eval (delegates, reverse
    // pinvokes, managed threads).
    auto ChangeThreadsState = [&](CorDebugThreadState state)
    {
        ToRelease<ICorDebugThreadEnum> trThreadEnum;
        if (FAILED(trProcess->EnumerateThreads(&trThreadEnum)))
        {
            LOGE(log << "EnumerateThreads() failed, the thread states were not changed.");
            return;
        }

        ULONG fetched = 0;
        ToRelease<ICorDebugThread> trThread;
        while (SUCCEEDED(trThreadEnum->Next(1, &trThread, &fetched)) && fetched == 1)
        {
            DWORD tid = 0;
            if (SUCCEEDED(trThread->GetID(&tid)) && evalThreadId != tid && FAILED(trThread->SetDebugState(state)))
            {
                if (state == THREAD_SUSPEND)
                {
                    LOGW(log << "SetDebugState(THREAD_SUSPEND) during eval setup failed. "
                             << "This may change the state of the process and any breakpoints and exceptions "
                                "encountered will be skipped.");
                }
                else
                {
                    LOGW(log << "SetDebugState(THREAD_RUN) failed. The process state was not restored.");
                }
            }
            trThread.Free();
        }
    };

    bool evalTimedOut = false;
    const auto WaitResult = [&]() -> HRESULT
    {
        ChangeThreadsState(THREAD_SUSPEND);

        ToRelease<ICorDebugEval> trEval;
        IfFailRet(pThread->CreateEval(&trEval));

        IfFailRet(StartEval(trProcess, pThread, trEval, cbSetupEval));

        if (!WaitForEvalCompletion(Config::GetNormalEvalTimeoutMs()))
        {
            LOGW(log << "Evaluation timed out.");
            LOGW(log << "To prevent an unsafe abort when evaluating, all threads were allowed to run. "
                     << "This may have changed the state of the process and any breakpoints and exceptions encountered "
                        "have been skipped.");

            // Note, all CoreCLR releases up to at least version 3.1.3 don't have a proper x86 implementation of
            // ICorDebugEval::Abort(). The issue is that CoreCLR terminates managed process execution instead of
            // aborting the evaluation.

            // In this case we have the same behavior as MS vsdbg and the MSVS C# debugger - run all managed threads and
            // try to abort the eval at any cost. Ignore errors here, this is our last chance to prevent debugger hangs.
            trProcess->Stop(0);
            ChangeThreadsState(THREAD_RUN);

            if (FAILED(trEval->Abort()))
            {
                ToRelease<ICorDebugEval2> trEval2;
                if (SUCCEEDED(trEval->QueryInterface(IID_ICorDebugEval2, reinterpret_cast<void **>(&trEval2))))
                {
                    trEval2->RudeAbort();
                }
            }

            evalTimedOut = true;
            trProcess->Continue(0);

            // Wait for the abort timeout, giving `Abort()` a chance.
            if (!WaitForEvalCompletion(Config::GetAbortEvalTimeoutMs()))
            {
                // Looks like it can't be aborted; this is a fatal error for the debugger (the debuggee has an
                // inconsistent state now).
                trProcess->Stop(0);
                {
                    const std::scoped_lock lock(GetEvalStateMutex());
                    EvalState &evalState = GetEvalState();
                    ResetEvalState(evalState);
                    evalState.isCompleted = false;
                }
                LOGE(log << "Fatal error, eval abort failed.");
                return E_UNEXPECTED;
            }
        }

        // Take the eval result out of the shared slot, so that the next eval starts from a clean state.
        EvalResultData evalResult;
        {
            const std::scoped_lock lock(GetEvalStateMutex());
            EvalState &evalState = GetEvalState();
            evalResult = std::move(evalState.result);
            ResetEvalState(evalState);
            evalState.isCompleted = false;
        }

        IfFailRet(evalResult.hr);

        if (ppEvalResult == nullptr)
        {
            return S_OK;
        }

        *ppEvalResult = evalResult.trEval.Detach();
        return evalResult.hr;
    };

    SetEnableCustomNotification(trProcess, TRUE);

    GetEvalCanceled() = false;
    GetEvalCrossThreadDependency() = false;
    hr = WaitResult();

    SetEnableCustomNotification(trProcess, FALSE);

    if (hr == CORDBG_S_FUNC_EVAL_ABORTED)
    {
        if (GetEvalCrossThreadDependency())
        {
            hr = CORDBG_E_CANT_CALL_ON_THIS_THREAD;
        }
        else
        {
            hr = GetEvalCanceled() ? COR_E_OPERATIONCANCELED : COR_E_TIMEOUT;
        }
    }
    // In this case we have the same behavior as MS vsdbg and the MSVS C# debugger - in case it was aborted by timeout,
    // show a proper error.
    else if (evalTimedOut)
    {
        hr = (hr == E_UNEXPECTED) ? E_UNEXPECTED : COR_E_TIMEOUT;
    }

    ChangeThreadsState(THREAD_RUN);
    return hr;
}

void NotifyEvalComplete(ICorDebugThread *pThread, ICorDebugEval *pEval)
{
    DWORD threadId = 0;
    if (pThread != nullptr && FAILED(pThread->GetID(&threadId)))
    {
        return;
    }

    std::unique_lock lock(GetEvalStateMutex());
    EvalState &evalState = GetEvalState();

    if (pThread == nullptr)
    {
        // The eval will never be reported, so the waiting thread is released with a failure.
        // If the result is already available, the call is ignored: the result must not be dropped.
        if (evalState.isCompleted)
        {
            return;
        }

        ResetEvalState(evalState);
    }
    else
    {
        if (!evalState.isRunning || evalState.threadId != threadId)
        {
            return;
        }

        // The exit of the thread is reported without an eval, which breaks the eval that runs now. A completion of
        // another eval is a late completion of an eval that the waiter dropped before (an eval that timed out, for
        // example), so it must not complete the eval that runs now.
        if (pEval != nullptr && pEval != evalState.pEval)
        {
            return;
        }

        ResetEvalState(evalState);
        if (pEval != nullptr)
        {
            // CORDBG_S_FUNC_EVAL_HAS_NO_RESULT: Some Func evals will lack a return value, such as those whose return
            // type is void.
            evalState.result.hr = pEval->GetResult(&evalState.result.trEval);
        }
    }

    evalState.isCompleted = true;

    // The state is changed under the lock, so the waiter can't miss the notification. Notify after
    // unlocking, so the woken thread doesn't block on the mutex right away.
    lock.unlock();
    GetEvalStateCV().notify_one();
}

HRESULT ManagedCallbackCustomNotification(ICorDebugThread *pThread)
{
    // Note, all CoreCLR releases up to at least version 3.1.3 don't have a proper x86 implementation of
    // ICorDebugEval::Abort(). The issue is that CoreCLR terminates managed process execution instead of aborting the
    // evaluation.

    // Note, there could be only one eval running, but we need to ignore custom notifications from threads created
    // during eval. In this case we have the same behavior as the MSVS C# debugger (ATM vsdbg doesn't support
    // Debugger.NotifyOfCrossThreadDependency).
    ICorDebugEval *pEval = FindEvalForThread(pThread);
    if (pEval == nullptr)
    {
        return S_OK;
    }

    HRESULT hr = S_OK;
    ToRelease<ICorDebugEval2> trEval2;
    if (FAILED(hr = pEval->Abort()) &&
        (FAILED(hr = pEval->QueryInterface(IID_ICorDebugEval2, reinterpret_cast<void **>(&trEval2))) ||
         FAILED(hr = trEval2->RudeAbort())))
    {
        LOGE(log << "Can't abort evaluation in custom notification callback, " << FormatHexErrorCode(hr));
        return hr;
    }

    GetEvalCrossThreadDependency() = true;
    return S_OK;
}

HRESULT SetupCrossThreadDependencyNotificationClass(ICorDebugModule *pModule)
{
    HRESULT hr = S_OK;
    ToRelease<IMetaDataImport> trMDImport;
    IfFailRet(pModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

    // In order to make the code simple and clear, we don't check enclosing classes with recursion here;
    // since we know the behavior for sure, just find "System.Diagnostics.Debugger" first.
    mdTypeDef typeDefParent = mdTypeDefNil;
    constexpr auto *pParentTypeDefName = W("System.Diagnostics.Debugger");
    IfFailRet(trMDImport->FindTypeDefByName(pParentTypeDefName, mdTypeDefNil, &typeDefParent));

    mdTypeDef typeDef = mdTypeDefNil;
    constexpr auto *pTypeDefName = W("CrossThreadDependencyNotification");
    IfFailRet(trMDImport->FindTypeDefByName(pTypeDefName, typeDefParent, &typeDef));

    GetCrossThreadDependencyNotification().Free(); // allow re-setup if needed
    return pModule->GetClassFromToken(typeDef, &GetCrossThreadDependencyNotification());
}

bool IsEvalRunning()
{
    const std::scoped_lock lock(GetEvalStateMutex());
    return GetEvalState().isRunning;
}

void CancelEvalRunning()
{
    const std::scoped_lock lock(GetEvalStateMutex());
    const EvalState &evalState = GetEvalState();

    if (!evalState.isRunning)
    {
        return;
    }

    ToRelease<ICorDebugEval2> trEval2;
    if (SUCCEEDED(evalState.pEval->Abort()) ||
        (SUCCEEDED(evalState.pEval->QueryInterface(IID_ICorDebugEval2, reinterpret_cast<void **>(&trEval2))) &&
         SUCCEEDED(trEval2->RudeAbort())))
    {
        GetEvalCanceled() = true;
    }
}

void Cleanup()
{
    GetCrossThreadDependencyNotification().Free(); // allow re-setup if needed

    GetEvalCanceled() = false;
    GetEvalCrossThreadDependency() = false;

    {
        const std::scoped_lock lock(GetEvalStateMutex());
        EvalState &evalState = GetEvalState();
        evalState.threadId = 0;
        ResetEvalState(evalState);
        // The dropped eval will never be reported; release a possible waiting thread with a failure
        // instead of leaving it blocked until the timeout.
        evalState.isCompleted = true;
    }

    // The state is changed under the lock, notify after unlocking, see NotifyEvalComplete().
    GetEvalStateCV().notify_one();
}

} // namespace DNCDbg::EvalWaiter
