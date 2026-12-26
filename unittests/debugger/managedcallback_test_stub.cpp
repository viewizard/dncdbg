// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the managed callback tests (src/debugger/managedcallback.cpp).
//
// The managed callback object reports the debuggee events to the debugger layers: the breakpoints, the threads,
// the evaluation waiter, the system types, the walkers and the type proxy. The doubles below replace the layers
// that are not compiled into the test executable: they record the requests of the managed callbacks in
// ManagedCallbackStub (see managedcallback_test_util.h) and return the results stored there, so a test configures
// the results it needs and checks which layers the callbacks called and in which order.
//
// The managed callbacks use the real callbacks queue, and the layers that the callbacks queue calls (the
// steppers, the breakpoints that report the stop events, the threads and the frames) are doubled by the
// callbacks queue tests (see callbacksqueue_test_stub.cpp), so the doubles below define only the calls that the
// callbacks queue doubles do not define.

#include "debugger/breakpoints/breakpoints.h"
#include "debugger/evaluation/evalhelpers/evalwaiter.h"
#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "debugger/evaluation/evalhelpers/typeproxy.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/threads.h"
#include "unittests/debugger/managedcallback_test_util.h"

namespace ManagedCallbackTestUtil
{

ManagedCallbackStub &GetStub()
{
    static ManagedCallbackStub stub;
    return stub;
}

} // namespace ManagedCallbackTestUtil

#ifdef FEATURE_PAL

// The corguids library that the project links does not provide the IID_IUnknown symbol: the project defines it in
// src/debugger/manageddebugger.cpp for FEATURE_PAL, and that source is not compiled into the tests. The managed
// callback object compares the interface ID requested by QueryInterface() with IID_IUnknown, so the symbol is
// defined here for the tests.
extern "C" const IID IID_IUnknown = {0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

#endif // FEATURE_PAL

// -----------------------------------------------------------------------------
// Test doubles of the threads layer
// -----------------------------------------------------------------------------

namespace DNCDbg::Threads
{

using ManagedCallbackTestUtil::GetStub;
using ManagedCallbackTestUtil::LogCall;
using ManagedCallbackTestUtil::ManagedCallbackStub;

void Add(ICorDebugThread *pThread, ThreadId threadId)
{
    LogCall("threads.add");
    GetStub().addedThreads.push_back(ManagedCallbackStub::AddThreadCall{pThread, threadId});
}

void ChangeName(ICorDebugThread *pThread)
{
    LogCall("threads.change_name");
    GetStub().renamedThreads.push_back(pThread);
}

void Remove(ThreadId threadId)
{
    LogCall("threads.remove");
    GetStub().removedThreads.push_back(threadId);
}

void InvalidateLastStoppedThread()
{
    LogCall("threads.invalidate_last_stopped_thread");
    ++GetStub().invalidateLastStoppedThreadCount;
}

} // namespace DNCDbg::Threads

// -----------------------------------------------------------------------------
// Test doubles of the breakpoints layer
// -----------------------------------------------------------------------------

namespace DNCDbg::Breakpoints
{

using ManagedCallbackTestUtil::GetStub;
using ManagedCallbackTestUtil::LogCall;

HRESULT ManagedCallbackExitThread(ICorDebugThread *pThread)
{
    LogCall("breakpoints.managed_callback_exit_thread");
    GetStub().exitThreadCallbacks.push_back(pThread);
    return S_OK;
}

HRESULT ManagedCallbackLoadModule(ICorDebugModule *pModule)
{
    LogCall("breakpoints.managed_callback_load_module");
    GetStub().breakpointsLoadedModules.push_back(pModule);
    return S_OK;
}

HRESULT ManagedCallbackUnloadModule(ICorDebugModule *pModule)
{
    LogCall("breakpoints.managed_callback_unload_module");
    GetStub().breakpointsUnloadedModules.push_back(pModule);
    return S_OK;
}

} // namespace DNCDbg::Breakpoints

// -----------------------------------------------------------------------------
// Test doubles of the evaluation waiter
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalWaiter
{

using ManagedCallbackTestUtil::GetStub;
using ManagedCallbackTestUtil::LogCall;
using ManagedCallbackTestUtil::ManagedCallbackStub;

void NotifyEvalComplete(ICorDebugThread *pThread, ICorDebugEval *pEval)
{
    LogCall("eval_waiter.notify_eval_complete");
    GetStub().evalCompleteCalls.push_back(ManagedCallbackStub::EvalCompleteCall{pThread, pEval});
}

HRESULT ManagedCallbackCustomNotification(ICorDebugThread *pThread)
{
    LogCall("eval_waiter.managed_callback_custom_notification");
    GetStub().customNotificationThreads.push_back(pThread);
    return GetStub().customNotificationResult;
}

HRESULT SetupCrossThreadDependencyNotificationClass(ICorDebugModule *pModule)
{
    LogCall("eval_waiter.setup_cross_thread_dependency_notification_class");
    GetStub().crossThreadDependencyModules.push_back(pModule);
    return GetStub().setupCrossThreadDependencyResult;
}

} // namespace DNCDbg::EvalWaiter

// -----------------------------------------------------------------------------
// Test doubles of the evaluation helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::SystemTypes
{

using ManagedCallbackTestUtil::GetStub;
using ManagedCallbackTestUtil::LogCall;

HRESULT ManagedCallbackLoadModule(ICorDebugModule *pModule)
{
    LogCall("system_types.managed_callback_load_module");
    GetStub().systemTypesLoadedModules.push_back(pModule);
    return S_OK;
}

} // namespace DNCDbg::SystemTypes

namespace DNCDbg::Walkers
{

using ManagedCallbackTestUtil::GetStub;
using ManagedCallbackTestUtil::LogCall;

HRESULT ManagedCallbackLoadModule(ICorDebugModule *pModule)
{
    LogCall("walkers.managed_callback_load_module");
    GetStub().walkersLoadedModules.push_back(pModule);
    return S_OK;
}

HRESULT ManagedCallbackUnloadModule(ICorDebugModule *pModule)
{
    LogCall("walkers.managed_callback_unload_module");
    GetStub().walkersUnloadedModules.push_back(pModule);
    return S_OK;
}

} // namespace DNCDbg::Walkers

namespace DNCDbg::TypeProxy
{

using ManagedCallbackTestUtil::GetStub;
using ManagedCallbackTestUtil::LogCall;

HRESULT ManagedCallbackUnloadModule(ICorDebugModule *pModule)
{
    LogCall("type_proxy.managed_callback_unload_module");
    GetStub().typeProxyUnloadedModules.push_back(pModule);
    return S_OK;
}

} // namespace DNCDbg::TypeProxy
