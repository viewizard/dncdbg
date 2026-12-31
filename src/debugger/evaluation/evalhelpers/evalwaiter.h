// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef DEBUGGER_EVALUATION_EVALHELPERS_EVALWAITER_H
#define DEBUGGER_EVALUATION_EVALHELPERS_EVALWAITER_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "utils/function_ref.h"

namespace DNCDbg::EvalWaiter
{

using WaitEvalResultCallback = FunctionRef<HRESULT(ICorDebugEval *)>;

HRESULT WaitEvalResult(ICorDebugThread *pThread, ICorDebugValue **ppEvalResult,
                       const WaitEvalResultCallback &cbSetupEval);

// Should be called by ICorDebugManagedCallback.
void NotifyEvalComplete(ICorDebugThread *pThread, ICorDebugEval *pEval);
HRESULT ManagedCallbackCustomNotification(ICorDebugThread *pThread);
HRESULT SetupCrossThreadDependencyNotificationClass(ICorDebugModule *pModule);

[[nodiscard]] bool IsEvalRunning();
void CancelEvalRunning();

// Cleans up the EvalWaiter internal state. See Cleanup() in evaluation.cpp.
void Cleanup();

} // namespace DNCDbg::EvalWaiter

#endif // DEBUGGER_EVALUATION_EVALHELPERS_EVALWAITER_H
