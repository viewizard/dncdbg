// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the callbacks queue tests.
//
// The callbacks queue reports the stop events and controls the stepping and the breakpoints through the debugger
// layers, and the tests of the queue replace those layers with the doubles below: the doubles record the calls
// of the queue in CallbacksQueueStub (see callbacksqueue_test_util.h) and return the results stored there, so a
// test configures the results it needs and checks the calls of the queue.
//
// The last stopped thread ID that Threads::GetLastStoppedThreadId() reports is an input of a test, not a result
// of the Threads::SetLastStoppedThread() calls: the doubles only record the set requests, so a test controls the
// value that the queue sees.

#include "debugger/breakpoints/breakpoints.h"
#include "debugger/evaluation/evalhelpers/evalwaiter.h"
#include "debugger/frames.h"
#include "debugger/steppers/steppers.h"
#include "debugger/threads.h"
#include "unit-tests/debugger/callbacksqueue_test_util.h"
#include <algorithm>
#include <mutex>

namespace CallbacksQueueTestUtil
{

CallbacksQueueStub &GetStub()
{
    static CallbacksQueueStub stub;
    return stub;
}

std::mutex &GetStubMutex()
{
    static std::mutex stubMutex;
    return stubMutex;
}

std::condition_variable &GetStubCondition()
{
    static std::condition_variable stubCondition;
    return stubCondition;
}

} // namespace CallbacksQueueTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the steppers layer
// -----------------------------------------------------------------------------

namespace DNCDbg::Steppers
{

using CallbacksQueueTestUtil::CallbacksQueueStub;
using CallbacksQueueTestUtil::GetStub;
using CallbacksQueueTestUtil::GetStubMutex;
using CallbacksQueueTestUtil::LogCall;
using CallbacksQueueTestUtil::NotifyStub;

HRESULT ManagedCallbackBreakpoint(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread)
{
    const std::scoped_lock lock(GetStubMutex());
    CallbacksQueueStub &stub = GetStub();
    LogCall("steppers.managed_callback_breakpoint");
    stub.stepperBreakpointCalls.push_back(CallbacksQueueStub::StepperBreakpointCall{pAppDomain, pThread});
    NotifyStub();
    return stub.stepperBreakpointResult;
}

HRESULT ManagedCallbackStepComplete(ICorDebugThread *pThread, CorDebugStepReason reason)
{
    const std::scoped_lock lock(GetStubMutex());
    CallbacksQueueStub &stub = GetStub();
    LogCall("steppers.managed_callback_step_complete");
    stub.stepCompleteCalls.push_back(CallbacksQueueStub::StepCompleteCall{pThread, reason});
    NotifyStub();
    return stub.stepperStepCompleteResult;
}

HRESULT DisableAll(ICorDebugProcess *pProcess)
{
    const std::scoped_lock lock(GetStubMutex());
    LogCall("steppers.disable_all(process)");
    GetStub().disabledProcesses.push_back(pProcess);
    NotifyStub();
    return S_OK;
}

HRESULT DisableAll(ICorDebugAppDomain *pAppDomain)
{
    const std::scoped_lock lock(GetStubMutex());
    LogCall("steppers.disable_all(app_domain)");
    GetStub().disabledAppDomains.push_back(pAppDomain);
    NotifyStub();
    return S_OK;
}

} // namespace DNCDbg::Steppers

// -----------------------------------------------------------------------------
// Test doubles of the breakpoints layer
// -----------------------------------------------------------------------------

namespace DNCDbg::Breakpoints
{

using CallbacksQueueTestUtil::CallbacksQueueStub;
using CallbacksQueueTestUtil::GetStub;
using CallbacksQueueTestUtil::GetStubMutex;
using CallbacksQueueTestUtil::LogCall;
using CallbacksQueueTestUtil::NotifyStub;

HRESULT ManagedCallbackBreakpoint(ICorDebugThread *pThread, ICorDebugBreakpoint *pBreakpoint,
                                  std::vector<uint32_t> &hitBreakpointIds, bool &atEntry)
{
    const std::scoped_lock lock(GetStubMutex());
    CallbacksQueueStub &stub = GetStub();
    LogCall("breakpoints.managed_callback_breakpoint");
    stub.breakpointCalls.push_back(CallbacksQueueStub::BreakpointCallbackCall{pThread, pBreakpoint});
    hitBreakpointIds = stub.hitBreakpointIds;
    atEntry = stub.atEntry;
    NotifyStub();
    return stub.breakpointResult;
}

HRESULT ManagedCallbackBreak(ICorDebugThread *pThread, ThreadId lastStoppedThreadId)
{
    const std::scoped_lock lock(GetStubMutex());
    CallbacksQueueStub &stub = GetStub();
    LogCall("breakpoints.managed_callback_break");
    stub.breakCalls.push_back(CallbacksQueueStub::BreakCall{pThread, lastStoppedThreadId});
    NotifyStub();
    return stub.breakResult;
}

HRESULT ManagedCallbackException(ICorDebugThread *pThread, ExceptionCallbackType eventType)
{
    const std::scoped_lock lock(GetStubMutex());
    CallbacksQueueStub &stub = GetStub();
    LogCall("breakpoints.managed_callback_exception");
    stub.exceptionCalls.push_back(CallbacksQueueStub::ExceptionCall{pThread, eventType});
    NotifyStub();
    return stub.exceptionResult;
}

} // namespace DNCDbg::Breakpoints

// -----------------------------------------------------------------------------
// Test doubles of the threads layer
// -----------------------------------------------------------------------------

namespace DNCDbg::Threads
{

using CallbacksQueueTestUtil::CallbacksQueueStub;
using CallbacksQueueTestUtil::GetStub;
using CallbacksQueueTestUtil::GetStubMutex;
using CallbacksQueueTestUtil::LogCall;
using CallbacksQueueTestUtil::NotifyStub;

// Returns the thread ID of the given thread, the same way the real function does. The function resolves the ID
// through the thread double and takes no stub mutex of its own, since the thread double locks the mutex itself.
ThreadId GetId(ICorDebugThread *pThread)
{
    if (pThread == nullptr)
    {
        return ThreadId::Invalid;
    }

    DWORD threadId = 0;
    const HRESULT hr = pThread->GetID(&threadId);
    return SUCCEEDED(hr) && threadId != 0 ? ThreadId{threadId} : ThreadId::Invalid;
}

void SetLastStoppedThread(ICorDebugThread *pThread)
{
    const std::scoped_lock lock(GetStubMutex());
    LogCall("threads.set_last_stopped_thread(thread)");
    GetStub().lastStoppedThreads.push_back(pThread);
    NotifyStub();
}

void SetLastStoppedThread(ICorDebugProcess *pProcess, ThreadId threadId)
{
    const std::scoped_lock lock(GetStubMutex());
    LogCall("threads.set_last_stopped_thread(process)");
    GetStub().lastStoppedProcessThreads.push_back(CallbacksQueueStub::ProcessThreadCall{pProcess, threadId});
    NotifyStub();
}

ThreadId GetLastStoppedThreadId()
{
    const std::scoped_lock lock(GetStubMutex());
    LogCall("threads.get_last_stopped_thread_id");
    const ThreadId lastStoppedThreadId = GetStub().lastStoppedThreadId;
    NotifyStub();
    return lastStoppedThreadId;
}

// Appends the configured threads to the output, the same way the real function appends the tracked user threads.
HRESULT GetThreads(std::vector<Thread> &threads)
{
    const std::scoped_lock lock(GetStubMutex());
    LogCall("threads.get_threads");
    const CallbacksQueueStub &stub = GetStub();
    threads.insert(threads.end(), stub.threads.cbegin(), stub.threads.cend());
    NotifyStub();
    return S_OK;
}

} // namespace DNCDbg::Threads

// -----------------------------------------------------------------------------
// Test doubles of the frames layer
// -----------------------------------------------------------------------------

namespace DNCDbg
{

using CallbacksQueueTestUtil::CallbacksQueueStub;
using CallbacksQueueTestUtil::GetStub;
using CallbacksQueueTestUtil::GetStubMutex;
using CallbacksQueueTestUtil::LogCall;
using CallbacksQueueTestUtil::NotifyStub;

// Reports a user code frame for the threads that the stub lists in CallbacksQueueStub::threadsWithSource, and
// fails for the other threads, the same way the real function fails for a thread that has no user code frames.
HRESULT GetFirstStackFrameWithSource(ICorDebugThread *pThread, ThreadId threadId, StackFrame &stackFrame)
{
    const std::scoped_lock lock(GetStubMutex());
    LogCall("frames.get_first_stack_frame_with_source");
    CallbacksQueueStub &stub = GetStub();
    stub.stackFrameCalls.push_back(CallbacksQueueStub::StackFrameCall{pThread, threadId});

    const auto findIt = std::find(stub.threadsWithSource.cbegin(), stub.threadsWithSource.cend(), threadId);
    if (findIt == stub.threadsWithSource.cend())
    {
        NotifyStub();
        return E_FAIL;
    }

    stackFrame = StackFrame(threadId, FrameLevel{0}, "Main");
    if (!stub.stackFrameSourcePath.empty())
    {
        stackFrame.source = Source(stub.stackFrameSourcePath, 0);
    }
    stackFrame.line = stub.stackFrameLine;
    stackFrame.column = stub.stackFrameColumn;
    NotifyStub();
    return S_OK;
}

} // namespace DNCDbg

// -----------------------------------------------------------------------------
// Test doubles of the evaluation waiter
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalWaiter
{

using CallbacksQueueTestUtil::GetStub;
using CallbacksQueueTestUtil::GetStubMutex;
using CallbacksQueueTestUtil::LogCall;
using CallbacksQueueTestUtil::NotifyStub;

bool IsEvalRunning()
{
    const std::scoped_lock lock(GetStubMutex());
    LogCall("eval_waiter.is_eval_running");
    const bool evalRunning = GetStub().evalRunning;
    NotifyStub();
    return evalRunning;
}

} // namespace DNCDbg::EvalWaiter
