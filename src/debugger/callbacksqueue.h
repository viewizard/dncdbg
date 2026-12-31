// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef DEBUGGER_CALLBACKSQUEUE_H
#define DEBUGGER_CALLBACKSQUEUE_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/protocol.h"
#include "types/types.h"
#include "utils/function_ref.h"
#include <functional>

namespace DNCDbg::CallbacksQueue
{

// https://docs.microsoft.com/en-us/dotnet/framework/unmanaged-api/debugging/icordebugcontroller-hasqueuedcallbacks-method
//
// Callbacks will be dispatched one at a time, each time ICorDebugController::Continue is called.
// The debugger can check this flag if it wants to report multiple debugging events that occur simultaneously.
//
// When debugging events are queued, they have already occurred, so the debugger must drain the entire queue
// to be sure of the state of the debuggee. (Call ICorDebugController::Continue to drain the queue.) For example,
// if the queue contains two debugging events on thread X, and the debugger suspends thread X after the first debugging
// event and then calls ICorDebugController::Continue, the second debugging event for thread X will be dispatched
// although the thread has been suspended.

enum class CallbackQueueCall : uint8_t
{
    Breakpoint,
    StepComplete,
    Break,
    Exception,
    CreateProcess
};

// Initializes the callback queue and starts the worker thread. Must be called once per debugger lifetime.
void Initialize(std::function<void()> notifyProcessCreatedCallback);
// Clears queued callbacks between debug sessions, keeping the worker available for the next session.
void Cleanup();
// Stops the worker thread; must be called before the debugger state is shut down.
void Shutdown();

// Called from ManagedDebugger by protocol request (Continue/Pause).
bool IsRunning();
// Continue the process; `allThreadsContinued` reports whether all threads were resumed, as required by
// the DAP `continue` response and `continued` event.
HRESULT Continue(ICorDebugProcess *pProcess, ThreadId threadId, bool singleThread, bool &allThreadsContinued);
// Stops the process and reports the thread to stop at. Prefers `lastStoppedThread` when it has user code,
// otherwise the first thread with user code. If no thread has user code, `lastStoppedThread` is reported.
HRESULT Pause(ICorDebugProcess *pProcess, ThreadId lastStoppedThread);

HRESULT ContinueProcess(ICorDebugProcess *pProcess);
HRESULT ContinueAppDomain(ICorDebugAppDomain *pAppDomain);
// Queues the callback for the worker thread. The callback is invoked synchronously (the caller holds the
// callbacks mutex) and must add exactly one entry to the queue via EmplaceBack().
HRESULT AddCallbackToQueue(ICorDebugAppDomain *pAppDomain, const FunctionRef<void()> &callback);
// Adds an entry to the queue. Note, the caller must hold the callbacks mutex (see AddCallbackToQueue()).
void EmplaceBack(CallbackQueueCall call, ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread,
                 ICorDebugBreakpoint *pBreakpoint, CorDebugStepReason reason, ExceptionCallbackType eventType);

} // namespace DNCDbg::CallbacksQueue

#endif // DEBUGGER_CALLBACKSQUEUE_H
