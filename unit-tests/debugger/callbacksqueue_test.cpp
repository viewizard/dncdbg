// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Callbacks queue (src/debugger/callbacksqueue.cpp).
//
// The callbacks queue receives the managed debugging callbacks (breakpoint hits, step completions, breaks,
// exceptions and the process creation), keeps them in a queue and dispatches them one at a time on its worker
// thread. The queue also controls the debuggee: it resumes the process when the client continues the debuggee,
// stops it on a pause request, and reports the stop events to the DAP client.
//
// The managed debugging API is served by the fake debuggee objects of the tests (see callbacksqueue_test_util.h),
// and the debugger layers that the queue calls (breakpoints, steppers, threads, frames and the evaluation waiter)
// are replaced by the doubles of callbacksqueue_test_stub.cpp. The DAP events are emitted by the real event layer,
// which writes the messages to the protocol stream, so the tests capture the stream and check the stopped events
// that the client receives.
//
// The queue dispatches the callbacks on its worker thread, so the tests wait for the worker with WaitForStub() and
// then check the state with CallbacksQueue::IsRunning(), which takes the callbacks mutex and therefore returns
// only after the worker thread has finished the dispatch it was doing.

#include "config/config.h"
#include "debugger/callbacksqueue.h"
#include "unit-tests/debugger/callbacksqueue_test_util.h"
#include "unit-tests/protocol/protocol_test_util.h"
#include "utils/hresult.h"
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <initializer_list>
#include <json/json.hpp>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace
{

using nlohmann::json;

namespace CallbacksQueue = DNCDbg::CallbacksQueue;
namespace Config = DNCDbg::Config;

using CallbacksQueueTestUtil::CallbacksQueueStub;
using CallbacksQueueTestUtil::FakeAppDomain;
using CallbacksQueueTestUtil::FakeBreakpoint;
using CallbacksQueueTestUtil::FakeProcess;
using CallbacksQueueTestUtil::FakeThread;
using CallbacksQueueTestUtil::GetStub;
using CallbacksQueueTestUtil::GetStubMutex;
using CallbacksQueueTestUtil::NotifyStub;
using CallbacksQueueTestUtil::WaitForStub;

using DNCDbg::ExceptionCallbackType;
using DNCDbg::S_IGNORE;
using DNCDbg::Thread;
using DNCDbg::ThreadId;

using ProtocolTestUtil::ParseMessages;
using ProtocolTestUtil::ProtocolMessage;
using ProtocolTestUtil::StdoutCapture;

// The thread IDs of the fake debuggee. The values are distinct from the invalid (0) and the all-threads (-1) values
// of ThreadId.
constexpr DWORD firstThreadId = 100;
constexpr DWORD secondThreadId = 200;
constexpr DWORD unknownThreadId = 400;

// The IDs of the breakpoints that the breakpoints layer reports as hit.
constexpr uint32_t firstBreakpointId = 7;
constexpr uint32_t secondBreakpointId = 9;

// One callback that a test queues for the worker thread. The fields that a call does not use keep the values that
// the managed callbacks pass for them, so a test changes only the fields that matter for its case.
struct QueueEntry
{
    CallbacksQueue::CallbackQueueCall call{CallbacksQueue::CallbackQueueCall::Breakpoint};
    ICorDebugThread *pThread{nullptr};
    ICorDebugBreakpoint *pBreakpoint{nullptr};
    CorDebugStepReason reason{STEP_NORMAL};
    ExceptionCallbackType eventType{ExceptionCallbackType::FirstChance};
};

// Resets the stub state, so a test starts from the defaults and leaves no state for the other tests.
void ResetStub()
{
    const std::scoped_lock lock(GetStubMutex());
    GetStub() = CallbacksQueueStub{};
}

// Returns the calls that the doubles recorded, in call order.
[[nodiscard]] std::vector<std::string_view> CallLog()
{
    const std::scoped_lock lock(GetStubMutex());
    return GetStub().callLog;
}

// Checks that the doubles recorded exactly the given calls, in the given order.
void ExpectCallLog(std::initializer_list<std::string_view> expected)
{
    EXPECT_EQ(CallLog(), std::vector<std::string_view>(expected));
}

// Clears the calls that the doubles recorded so far, so a test checks the calls of the next step only.
void ClearCallLog()
{
    const std::scoped_lock lock(GetStubMutex());
    GetStub().callLog.clear();
}

// A callbacks queue test with a fake debuggee. The process has two threads, and the queue reports the stop events
// through the doubles of the debugger layers (see callbacksqueue_test_stub.cpp). Every test starts with a freshly
// initialized queue and an empty stub state, and the queue is shut down before the fake debuggee is destroyed.
class CallbacksQueueTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        ResetStub();

        // The protocol stream capture requires the normal (non-server) mode, and the debugger UI mode and the
        // numbering options change the event bodies, so every test starts from the documented defaults.
        Config::Initialize({});
        Config::SetServerMode(false);
        Config::SetRunningViaVsDbgUI(false);
        Config::SetLinesStartAt1(true);
        Config::SetColumnsStartAt1(true);

        // The capture is started after Config::Initialize(), because the rejected environment variable values are
        // reported with output events, which must not mix with the messages emitted by the test.
        m_capture.Start();

        // The fake debuggee is a process with two threads, reported through the app domain.
        m_appDomain.pProcess = &m_process;
        m_process.threads = {&m_firstThread, &m_secondThread};

        // The debugger initializes the callbacks queue for its whole lifetime, so every test does the same.
        CallbacksQueue::Initialize([]
        {
            const std::scoped_lock lock(GetStubMutex());
            ++GetStub().notifyProcessCreatedCount;
            NotifyStub();
        });
    }

    void TearDown() override
    {
        // The worker thread is stopped before the protocol stream is restored: the worker may still dispatch a
        // queued callback and write a stopped event to the stream.
        CallbacksQueue::Shutdown();

        // Restores the debugger options, so a test that changed them does not affect the other tests.
        Config::SetRunningViaVsDbgUI(false);
        Config::SetLinesStartAt1(true);
        Config::SetColumnsStartAt1(true);
        static_cast<void>(m_capture.Stop());

        ResetStub();
    }

    // Adds an entry to the queue the same way the managed callbacks do: AddCallbackToQueue() calls the callback
    // with the callbacks mutex held, and the callback takes the references to the debuggee objects and emplaces
    // the entry.
    //
    // When `notifyWorker` is set, the fake process reports no queued callbacks, so AddCallbackToQueue() notifies
    // the worker thread and the worker dispatches the entry. Otherwise the process reports queued callbacks, and
    // AddCallbackToQueue() continues the process instead of notifying the worker, so the entry stays in the queue.
    void AddEntry(const QueueEntry &entry, bool notifyWorker)
    {
        ICorDebugAppDomain *const pAppDomain = &m_appDomain;
        ICorDebugThread *const pThread = entry.pThread;
        ICorDebugBreakpoint *const pBreakpoint = entry.pBreakpoint;

        const bool reportQueuedCallbacks = m_process.reportQueuedCallbacks;
        m_process.reportQueuedCallbacks = !notifyWorker;
        const HRESULT hr = CallbacksQueue::AddCallbackToQueue(pAppDomain, [=]
        {
            pAppDomain->AddRef();
            if (pThread != nullptr)
            {
                pThread->AddRef();
            }
            if (pBreakpoint != nullptr)
            {
                pBreakpoint->AddRef();
            }
            CallbacksQueue::EmplaceBack(entry.call, pAppDomain, pThread, pBreakpoint, entry.reason, entry.eventType);
        });
        m_process.reportQueuedCallbacks = reportQueuedCallbacks;
        ASSERT_EQ(hr, S_OK);
    }

    // Adds an entry to the queue and notifies the worker thread, so the worker dispatches the entry.
    void AddEntry(const QueueEntry &entry)
    {
        AddEntry(entry, true);
    }

    // Adds an entry to the queue without notifying the worker thread, so the entry stays in the queue until another
    // request notifies the worker thread (see Continue(), ContinueProcess() and ContinueAppDomain()). The debuggee
    // must be stopped (see StopAtBreakpoint()): while the debuggee is reported as running, any notification of the
    // worker thread makes it dispatch the queued entry, even if the notification is not for this entry.
    void AddPendingEntry(const QueueEntry &entry)
    {
        AddEntry(entry, false);
    }

    // The entries of the callback types that the managed callbacks add to the queue. Every entry uses the first
    // thread, and the breakpoint entry uses the fake breakpoint.
    [[nodiscard]] QueueEntry MakeBreakpointEntry()
    {
        QueueEntry entry;
        entry.call = CallbacksQueue::CallbackQueueCall::Breakpoint;
        entry.pThread = &m_firstThread;
        entry.pBreakpoint = &m_breakpoint;
        return entry;
    }

    [[nodiscard]] QueueEntry MakeStepCompleteEntry(CorDebugStepReason reason = STEP_NORMAL)
    {
        QueueEntry entry;
        entry.call = CallbacksQueue::CallbackQueueCall::StepComplete;
        entry.pThread = &m_firstThread;
        entry.reason = reason;
        return entry;
    }

    [[nodiscard]] QueueEntry MakeBreakEntry()
    {
        QueueEntry entry;
        entry.call = CallbacksQueue::CallbackQueueCall::Break;
        entry.pThread = &m_firstThread;
        return entry;
    }

    [[nodiscard]] QueueEntry MakeExceptionEntry(ExceptionCallbackType eventType)
    {
        QueueEntry entry;
        entry.call = CallbacksQueue::CallbackQueueCall::Exception;
        entry.pThread = &m_firstThread;
        entry.eventType = eventType;
        return entry;
    }

    [[nodiscard]] QueueEntry MakeCreateProcessEntry()
    {
        QueueEntry entry;
        entry.call = CallbacksQueue::CallbackQueueCall::CreateProcess;
        return entry;
    }

    // Adds a breakpoint callback and waits until the worker thread has dispatched it. The stopped event of the
    // breakpoint stays in the protocol stream capture.
    void AddBreakpointCallback()
    {
        const size_t expectedCalls = ++m_breakpointCallbackCount;
        AddEntry(MakeBreakpointEntry());
        ASSERT_TRUE(WaitForStub([&] { return GetStub().breakpointCalls.size() == expectedCalls; }));
    }

    // Stops the debuggee at the fake breakpoint and clears the capture of the protocol stream, since the stopped
    // event of the breakpoint is not under test in the tests that use this helper.
    void StopAtBreakpoint()
    {
        AddBreakpointCallback();
        ASSERT_FALSE(CallbacksQueue::IsRunning());
        static_cast<void>(TakeStreamText());
    }

    // Returns the text that the debugger wrote to the protocol stream since the previous call. The capture is
    // restarted for the next messages.
    [[nodiscard]] std::string TakeStreamText()
    {
        const std::string text = m_capture.Stop();
        m_capture.Start();
        return text;
    }

    // Returns the messages that the debugger wrote to the protocol stream since the previous call.
    [[nodiscard]] std::vector<ProtocolMessage> TakeMessages()
    {
        return ParseMessages(TakeStreamText());
    }

    // Checks that the debugger wrote exactly one stopped event to the protocol stream since the previous call and
    // returns the body of the event. The reason, the thread and the stop scope of the event are checked here, since
    // every stop reports them; the test checks the other fields of the body.
    [[nodiscard]] json TakeStoppedEventBody(std::string_view reason, DWORD threadId)
    {
        const std::vector<ProtocolMessage> messages = TakeMessages();
        EXPECT_EQ(messages.size(), 1U);
        if (messages.size() != 1U)
        {
            return json::object();
        }

        const json &message = messages.front().message;
        EXPECT_EQ(message.value("type", std::string()), "event");
        EXPECT_EQ(message.value("event", std::string()), "stopped");
        const json body = message.value("body", json::object());
        EXPECT_EQ(body.value("reason", std::string()), reason);
        EXPECT_EQ(body.value("threadId", int32_t{0}), static_cast<int32_t>(threadId));
        EXPECT_EQ(body.value("allThreadsStopped", false), true);
        return body;
    }

    // Checks that the debugger wrote no message to the protocol stream since the previous call.
    void ExpectNoMessages()
    {
        const std::vector<ProtocolMessage> messages = TakeMessages();
        EXPECT_TRUE(messages.empty()) << messages.size() << " message(s) written";
    }

  public:

    // The fake debuggee: a process with two threads, the app domain of the process and a breakpoint.
    FakeProcess m_process;
    FakeAppDomain m_appDomain;
    FakeThread m_firstThread{firstThreadId};
    FakeThread m_secondThread{secondThreadId};
    FakeBreakpoint m_breakpoint;

    // Number of breakpoint callbacks that the test made the worker thread dispatch (see AddBreakpointCallback()).
    size_t m_breakpointCallbackCount{0};

    // The capture of the protocol stream, so the tests check the messages that the debugger wrote.
    StdoutCapture m_capture;
};

// -----------------------------------------------------------------------------
// Queue lifecycle
// -----------------------------------------------------------------------------

TEST_F(CallbacksQueueTest, NewQueueReportsTheProcessAsRunning)
{
    EXPECT_TRUE(CallbacksQueue::IsRunning());
    ExpectNoMessages();
}

TEST_F(CallbacksQueueTest, ShutdownDropsQueuedCallbacks)
{
    // The debuggee is stopped, so the callback that the test queues stays in the queue until the queue is shut down.
    StopAtBreakpoint();
    AddPendingEntry(MakeStepCompleteEntry());

    // The worker thread is stopped, and the queued callback is dropped without being dispatched.
    CallbacksQueue::Shutdown();
    EXPECT_TRUE(GetStub().stepCompleteCalls.empty());

    // The queue can be initialized again for a new debug session, and the new worker thread dispatches the
    // callbacks that the new session queues. The debuggee is reported as running again, since the new session has
    // no stop event in process.
    CallbacksQueue::Initialize([] {});
    EXPECT_TRUE(CallbacksQueue::IsRunning());
    AddBreakpointCallback();
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_TRUE(GetStub().stepCompleteCalls.empty());
    ASSERT_FALSE(TakeStoppedEventBody("breakpoint", firstThreadId).empty());
}

TEST_F(CallbacksQueueTest, ShutdownReleasesReferencesOfDroppedEntries)
{
    // The debuggee is stopped, so the queued entry stays in the queue and keeps the references that the callback
    // took.
    StopAtBreakpoint();
    AddPendingEntry(MakeBreakpointEntry());
    EXPECT_EQ(m_appDomain.m_refCount, 2U);
    EXPECT_EQ(m_firstThread.m_refCount, 2U);
    EXPECT_EQ(m_breakpoint.m_refCount, 2U);

    // Shutdown() drops the queued entry, so the queue releases its references.
    CallbacksQueue::Shutdown();
    EXPECT_EQ(m_appDomain.m_refCount, 1U);
    EXPECT_EQ(m_firstThread.m_refCount, 1U);
    EXPECT_EQ(m_breakpoint.m_refCount, 1U);
}

TEST_F(CallbacksQueueTest, CleanupDropsQueuedCallbacks)
{
    // The debuggee is stopped, so the callback that the test queues stays in the queue until Cleanup() drops it.
    StopAtBreakpoint();
    AddPendingEntry(MakeStepCompleteEntry());

    // Cleanup() drops the queued callback, so the worker thread dispatches only the callback that the test queues
    // after it.
    CallbacksQueue::Cleanup();
    AddBreakpointCallback();
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_TRUE(GetStub().stepCompleteCalls.empty());
    ASSERT_FALSE(TakeStoppedEventBody("breakpoint", firstThreadId).empty());
}

TEST_F(CallbacksQueueTest, CleanupResetsTheStoppedState)
{
    StopAtBreakpoint();
    EXPECT_FALSE(CallbacksQueue::IsRunning());

    CallbacksQueue::Cleanup();
    EXPECT_TRUE(CallbacksQueue::IsRunning());
}

TEST_F(CallbacksQueueTest, CleanupReleasesReferencesOfDroppedEntries)
{
    // The debuggee is stopped, so the queued entry stays in the queue and keeps the references that the callback
    // took.
    StopAtBreakpoint();
    AddPendingEntry(MakeBreakpointEntry());
    EXPECT_EQ(m_appDomain.m_refCount, 2U);
    EXPECT_EQ(m_firstThread.m_refCount, 2U);
    EXPECT_EQ(m_breakpoint.m_refCount, 2U);

    // Cleanup() drops the queued entry, so the queue releases its references.
    CallbacksQueue::Cleanup();
    EXPECT_EQ(m_appDomain.m_refCount, 1U);
    EXPECT_EQ(m_firstThread.m_refCount, 1U);
    EXPECT_EQ(m_breakpoint.m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// AddCallbackToQueue()
// -----------------------------------------------------------------------------

TEST_F(CallbacksQueueTest, AddCallbackToQueueRejectsNullAppDomain)
{
    int callbackCalls = 0;
    EXPECT_EQ(CallbacksQueue::AddCallbackToQueue(nullptr, [&] { ++callbackCalls; }), E_INVALIDARG);
    EXPECT_EQ(callbackCalls, 0);
}

TEST_F(CallbacksQueueTest, AddCallbackToQueueContinuesTheProcessWithQueuedCallbacks)
{
    // The debuggee is stopped, so the worker thread dispatches no queued callback while the debuggee stays stopped.
    StopAtBreakpoint();
    ClearCallLog();

    AddPendingEntry(MakeBreakpointEntry());

    // The process reported queued callbacks, so the queue continued the process instead of notifying the worker
    // thread.
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process", "process.has_queued_callbacks",
                   "app_domain.continue"});
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_TRUE(m_process.continueCalls.empty());
}

TEST_F(CallbacksQueueTest, AddCallbackToQueueNotifiesTheWorkerWithoutQueuedCallbacks)
{
    AddEntry(MakeBreakpointEntry());
    ASSERT_TRUE(WaitForStub([&] { return GetStub().breakpointCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());

    // The process reported no queued callbacks, so AddCallbackToQueue() notified the worker thread, and the worker
    // dispatched the callback and stopped the debuggee at the breakpoint.
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process", "process.has_queued_callbacks",
                   "steppers.managed_callback_breakpoint", "breakpoints.managed_callback_breakpoint",
                   "steppers.disable_all(app_domain)", "threads.set_last_stopped_thread(thread)", "thread.get_id"});
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
    EXPECT_TRUE(m_process.continueCalls.empty());
}

TEST_F(CallbacksQueueTest, AddCallbackToQueueNotifiesTheWorkerWhenTheProcessRequestFails)
{
    m_appDomain.getProcessResult = E_FAIL;

    AddEntry(MakeBreakpointEntry());
    ASSERT_TRUE(WaitForStub([&] { return GetStub().breakpointCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());

    // The process of the domain is unknown, so the queue can't check for queued callbacks and notifies the worker
    // thread.
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process", "steppers.managed_callback_breakpoint",
                   "breakpoints.managed_callback_breakpoint", "steppers.disable_all(app_domain)",
                   "threads.set_last_stopped_thread(thread)", "thread.get_id"});
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
}

TEST_F(CallbacksQueueTest, AddCallbackToQueueTreatsFailedQueuedCallbacksCheckAsNoCallbacks)
{
    m_process.hasQueuedCallbacksResult = E_FAIL;

    AddEntry(MakeBreakpointEntry());
    ASSERT_TRUE(WaitForStub([&] { return GetStub().breakpointCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());

    // The queue ignores the result of the queued callbacks request and treats the process as one without queued
    // callbacks, so it notifies the worker thread, which dispatches the callback and stops the debuggee at the
    // breakpoint.
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process", "process.has_queued_callbacks",
                   "steppers.managed_callback_breakpoint", "breakpoints.managed_callback_breakpoint",
                   "steppers.disable_all(app_domain)", "threads.set_last_stopped_thread(thread)", "thread.get_id"});
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
}

TEST_F(CallbacksQueueTest, AddCallbackToQueueContinuesTheProcessDuringEval)
{
    GetStub().evalRunning = true;

    int callbackCalls = 0;
    EXPECT_EQ(CallbacksQueue::AddCallbackToQueue(&m_appDomain, [&] { ++callbackCalls; }), S_OK);

    // During an evaluation the queue can't take a callback, so it continues the process and doesn't call the
    // callback that adds the entry to the queue.
    EXPECT_EQ(callbackCalls, 0);
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.continue"});
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
}

// -----------------------------------------------------------------------------
// ContinueAppDomain()
// -----------------------------------------------------------------------------

TEST_F(CallbacksQueueTest, ContinueAppDomainContinuesTheDomainWhenTheQueueIsEmpty)
{
    EXPECT_EQ(CallbacksQueue::ContinueAppDomain(&m_appDomain), S_OK);

    // The queue is empty, so the domain is continued without a queued callbacks check.
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.continue"});
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.front(), FALSE);
}

TEST_F(CallbacksQueueTest, ContinueAppDomainContinuesTheDomainWithQueuedCallbacks)
{
    StopAtBreakpoint();
    // The debuggee reports queued callbacks, the same way the runtime reports the pending callbacks.
    m_process.reportQueuedCallbacks = true;
    AddPendingEntry(MakeBreakpointEntry());
    ClearCallLog();

    // The domain is continued, and the queued callback waits for the next continue.
    EXPECT_EQ(CallbacksQueue::ContinueAppDomain(&m_appDomain), S_OK);
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process", "process.has_queued_callbacks",
                   "app_domain.continue"});
}

TEST_F(CallbacksQueueTest, ContinueAppDomainNotifiesTheWorkerWithoutQueuedCallbacks)
{
    // The debuggee is stopped, so the queued callback waits for the next continue, and the test checks the branch
    // that the queue takes for the continue request.
    StopAtBreakpoint();
    AddPendingEntry(MakeBreakpointEntry());
    ClearCallLog();

    // The process reported no queued callbacks, so the queue continues nothing and only notifies the worker thread:
    // the only domain continue so far is the one of AddCallbackToQueue() for the queued entry.
    const size_t continueCalls = m_appDomain.continueCalls.size();
    EXPECT_EQ(CallbacksQueue::ContinueAppDomain(&m_appDomain), S_OK);
    EXPECT_EQ(m_appDomain.continueCalls.size(), continueCalls);
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process", "process.has_queued_callbacks"});
}

TEST_F(CallbacksQueueTest, ContinueAppDomainNotifiesTheWorkerWhenTheProcessRequestFails)
{
    // The debuggee is stopped, so the queued callback waits for the worker thread to be notified.
    StopAtBreakpoint();
    AddPendingEntry(MakeStepCompleteEntry());
    ClearCallLog();
    m_appDomain.getProcessResult = E_FAIL;

    // The process of the domain is unknown, so the queue can't check for queued callbacks and notifies the worker
    // thread instead of continuing the domain. The worker thread stays in its wait while the debuggee is stopped,
    // so the queued callback waits for the continue request.
    const size_t continueCalls = m_appDomain.continueCalls.size();
    EXPECT_EQ(CallbacksQueue::ContinueAppDomain(&m_appDomain), S_OK);
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_TRUE(GetStub().stepCompleteCalls.empty());
    EXPECT_EQ(m_appDomain.continueCalls.size(), continueCalls);
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process"});
}

TEST_F(CallbacksQueueTest, ContinueAppDomainContinuesTheDomainDuringEval)
{
    StopAtBreakpoint();
    AddPendingEntry(MakeBreakpointEntry());
    ClearCallLog();
    GetStub().evalRunning = true;

    // During an evaluation the domain is continued, and the queued callback waits for the next continue.
    EXPECT_EQ(CallbacksQueue::ContinueAppDomain(&m_appDomain), S_OK);
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.continue"});
}

TEST_F(CallbacksQueueTest, ContinueAppDomainReturnsNotImplForNullDomain)
{
    // A null domain can't be continued.
    EXPECT_EQ(CallbacksQueue::ContinueAppDomain(nullptr), E_NOTIMPL);
    ExpectCallLog({"eval_waiter.is_eval_running"});

    // During an evaluation a null domain fails the same way.
    GetStub().evalRunning = true;
    ClearCallLog();
    EXPECT_EQ(CallbacksQueue::ContinueAppDomain(nullptr), E_NOTIMPL);
    ExpectCallLog({"eval_waiter.is_eval_running"});
}

TEST_F(CallbacksQueueTest, ContinueAppDomainNotifiesTheWorkerForNullDomainWithQueuedCallbacks)
{
    // The debuggee is stopped, so the queued callback waits for the worker thread to be notified.
    StopAtBreakpoint();
    AddPendingEntry(MakeStepCompleteEntry());
    ClearCallLog();

    // The queue is not empty, so the request notifies the worker thread instead of failing. The worker thread stays
    // in its wait while the debuggee is stopped, so the queued callback waits for the continue request.
    EXPECT_EQ(CallbacksQueue::ContinueAppDomain(nullptr), S_OK);
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_TRUE(GetStub().stepCompleteCalls.empty());
    ExpectCallLog({"eval_waiter.is_eval_running"});

    // The queued callback is not lost: the continue request dispatches it.
    bool allThreadsContinued = false;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), S_OK);
    ASSERT_TRUE(WaitForStub([&] { return GetStub().stepCompleteCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());
    ASSERT_FALSE(TakeStoppedEventBody("step", firstThreadId).empty());
}

// -----------------------------------------------------------------------------
// ContinueProcess()
// -----------------------------------------------------------------------------

TEST_F(CallbacksQueueTest, ContinueProcessContinuesTheProcessWhenTheQueueIsEmpty)
{
    EXPECT_EQ(CallbacksQueue::ContinueProcess(&m_process), S_OK);

    // The queue is empty, so the process is continued without a queued callbacks check.
    ExpectCallLog({"eval_waiter.is_eval_running", "process.continue"});
    ASSERT_EQ(m_process.continueCalls.size(), 1U);
    EXPECT_EQ(m_process.continueCalls.front(), FALSE);
}

TEST_F(CallbacksQueueTest, ContinueProcessContinuesTheProcessWithQueuedCallbacks)
{
    StopAtBreakpoint();
    // The debuggee reports queued callbacks, the same way the runtime reports the pending callbacks.
    m_process.reportQueuedCallbacks = true;
    AddPendingEntry(MakeBreakpointEntry());
    ClearCallLog();

    // The process is continued, and the queued callback waits for the next continue.
    EXPECT_EQ(CallbacksQueue::ContinueProcess(&m_process), S_OK);
    ExpectCallLog({"eval_waiter.is_eval_running", "process.has_queued_callbacks", "process.continue"});
}

TEST_F(CallbacksQueueTest, ContinueProcessNotifiesTheWorkerWithoutQueuedCallbacks)
{
    // The debuggee is stopped, so the queued callback waits for the next continue, and the test checks the branch
    // that the queue takes for the continue request.
    StopAtBreakpoint();
    AddPendingEntry(MakeBreakpointEntry());
    ClearCallLog();

    // The process reported no queued callbacks, so the queue continues nothing and only notifies the worker thread.
    EXPECT_EQ(CallbacksQueue::ContinueProcess(&m_process), S_OK);
    EXPECT_TRUE(m_process.continueCalls.empty());
    ExpectCallLog({"eval_waiter.is_eval_running", "process.has_queued_callbacks"});
}

TEST_F(CallbacksQueueTest, ContinueProcessTreatsFailedQueuedCallbacksCheckAsNoCallbacks)
{
    StopAtBreakpoint();
    AddPendingEntry(MakeBreakpointEntry());
    ClearCallLog();
    m_process.hasQueuedCallbacksResult = E_FAIL;

    // The queue ignores the result of the queued callbacks request and treats the process as one without queued
    // callbacks, so it continues nothing and only notifies the worker thread.
    EXPECT_EQ(CallbacksQueue::ContinueProcess(&m_process), S_OK);
    EXPECT_TRUE(m_process.continueCalls.empty());
    ExpectCallLog({"eval_waiter.is_eval_running", "process.has_queued_callbacks"});
}

TEST_F(CallbacksQueueTest, ContinueProcessContinuesTheProcessDuringEval)
{
    StopAtBreakpoint();
    AddPendingEntry(MakeBreakpointEntry());
    ClearCallLog();
    GetStub().evalRunning = true;

    // During an evaluation the process is continued, and the queued callback waits for the next continue.
    EXPECT_EQ(CallbacksQueue::ContinueProcess(&m_process), S_OK);
    ExpectCallLog({"eval_waiter.is_eval_running", "process.continue"});
}

TEST_F(CallbacksQueueTest, ContinueProcessReturnsNotImplForNullProcess)
{
    // A null process can't be continued.
    EXPECT_EQ(CallbacksQueue::ContinueProcess(nullptr), E_NOTIMPL);
    ExpectCallLog({"eval_waiter.is_eval_running"});

    // During an evaluation a null process fails the same way.
    GetStub().evalRunning = true;
    ClearCallLog();
    EXPECT_EQ(CallbacksQueue::ContinueProcess(nullptr), E_NOTIMPL);
    ExpectCallLog({"eval_waiter.is_eval_running"});
}

TEST_F(CallbacksQueueTest, ContinueProcessNotifiesTheWorkerForNullProcessWithQueuedCallbacks)
{
    // The debuggee is stopped, so the queued callback waits for the worker thread to be notified.
    StopAtBreakpoint();
    AddPendingEntry(MakeStepCompleteEntry());
    ClearCallLog();

    // The queue is not empty, so the request notifies the worker thread instead of failing. The worker thread stays
    // in its wait while the debuggee is stopped, so the queued callback waits for the continue request.
    EXPECT_EQ(CallbacksQueue::ContinueProcess(nullptr), S_OK);
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_TRUE(GetStub().stepCompleteCalls.empty());
    EXPECT_TRUE(m_process.continueCalls.empty());
    ExpectCallLog({"eval_waiter.is_eval_running"});

    // The queued callback is not lost: the continue request dispatches it.
    bool allThreadsContinued = false;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), S_OK);
    ASSERT_TRUE(WaitForStub([&] { return GetStub().stepCompleteCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());
    ASSERT_FALSE(TakeStoppedEventBody("step", firstThreadId).empty());
}

// -----------------------------------------------------------------------------
// Worker thread: breakpoint callbacks
// -----------------------------------------------------------------------------

TEST_F(CallbacksQueueTest, BreakpointCallbackReportsStoppedEvent)
{
    GetStub().hitBreakpointIds = {firstBreakpointId, secondBreakpointId};

    AddEntry(MakeBreakpointEntry());
    ASSERT_TRUE(WaitForStub([&] { return GetStub().breakpointCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());

    // The breakpoints layer handles the breakpoint hit, then the queue disables the steppers (the breakpoint may be
    // hit during a step), reports the stopped thread and emits the stopped event.
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process", "process.has_queued_callbacks",
                   "steppers.managed_callback_breakpoint", "breakpoints.managed_callback_breakpoint",
                   "steppers.disable_all(app_domain)", "threads.set_last_stopped_thread(thread)", "thread.get_id"});
    ASSERT_EQ(GetStub().stepperBreakpointCalls.size(), 1U);
    EXPECT_EQ(GetStub().stepperBreakpointCalls.front().pAppDomain, &m_appDomain);
    EXPECT_EQ(GetStub().stepperBreakpointCalls.front().pThread, &m_firstThread);
    ASSERT_EQ(GetStub().breakpointCalls.size(), 1U);
    EXPECT_EQ(GetStub().breakpointCalls.front().pThread, &m_firstThread);
    EXPECT_EQ(GetStub().breakpointCalls.front().pBreakpoint, &m_breakpoint);
    ASSERT_EQ(GetStub().disabledAppDomains.size(), 1U);
    EXPECT_EQ(GetStub().disabledAppDomains.front(), &m_appDomain);
    ASSERT_EQ(GetStub().lastStoppedThreads.size(), 1U);
    EXPECT_EQ(GetStub().lastStoppedThreads.front(), &m_firstThread);

    const json body = TakeStoppedEventBody("breakpoint", firstThreadId);
    ASSERT_FALSE(body.empty());
    const json &hitBreakpointIds = body.at("hitBreakpointIds");
    ASSERT_EQ(hitBreakpointIds.size(), 2U);
    EXPECT_EQ(hitBreakpointIds.at(0), firstBreakpointId);
    EXPECT_EQ(hitBreakpointIds.at(1), secondBreakpointId);
}

TEST_F(CallbacksQueueTest, BreakpointCallbackReportsEntryBreakpoint)
{
    GetStub().atEntry = true;

    AddEntry(MakeBreakpointEntry());
    ASSERT_TRUE(WaitForStub([&] { return GetStub().breakpointCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());

    // A breakpoint that the breakpoints layer reports as the entry breakpoint stops the debuggee with the entry
    // reason.
    const json body = TakeStoppedEventBody("entry", firstThreadId);
    ASSERT_FALSE(body.empty());
    EXPECT_FALSE(body.contains("hitBreakpointIds"));
}

TEST_F(CallbacksQueueTest, BreakpointCallbackIgnoresStepperBreakpoint)
{
    GetStub().stepperBreakpointResult = S_IGNORE;

    AddEntry(MakeBreakpointEntry());
    ASSERT_TRUE(WaitForStub([&] { return GetStub().stepperBreakpointCalls.size() == 1U; }));
    ASSERT_TRUE(CallbacksQueue::IsRunning());

    // The steppers layer handled the breakpoint itself (for example, an internal breakpoint of asynchronous
    // stepping), so the queue continues the process and emits no stop event.
    ExpectNoMessages();
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process", "process.has_queued_callbacks",
                   "steppers.managed_callback_breakpoint", "app_domain.continue"});
    EXPECT_TRUE(GetStub().breakpointCalls.empty());
    EXPECT_TRUE(GetStub().disabledAppDomains.empty());
    EXPECT_TRUE(GetStub().lastStoppedThreads.empty());
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
}

TEST_F(CallbacksQueueTest, BreakpointCallbackIgnoresUnreportedBreakpoint)
{
    GetStub().breakpointResult = S_IGNORE;

    AddEntry(MakeBreakpointEntry());
    ASSERT_TRUE(WaitForStub([&] { return GetStub().breakpointCalls.size() == 1U; }));
    ASSERT_TRUE(CallbacksQueue::IsRunning());

    // The breakpoints layer did not report the breakpoint (for example, its condition failed), so the queue
    // continues the process and emits no stop event.
    ExpectNoMessages();
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process", "process.has_queued_callbacks",
                   "steppers.managed_callback_breakpoint", "breakpoints.managed_callback_breakpoint",
                   "app_domain.continue"});
    EXPECT_TRUE(GetStub().disabledAppDomains.empty());
    EXPECT_TRUE(GetStub().lastStoppedThreads.empty());
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
}

// -----------------------------------------------------------------------------
// Worker thread: step complete callbacks
// -----------------------------------------------------------------------------

TEST_F(CallbacksQueueTest, StepCompleteCallbackReportsStoppedEvent)
{
    AddEntry(MakeStepCompleteEntry(STEP_RETURN));
    ASSERT_TRUE(WaitForStub([&] { return GetStub().stepCompleteCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());

    // The steppers layer handles the step completion, then the queue reports the stopped thread and emits the
    // stopped event.
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process", "process.has_queued_callbacks",
                   "steppers.managed_callback_step_complete", "thread.get_id",
                   "threads.set_last_stopped_thread(thread)"});
    ASSERT_EQ(GetStub().stepCompleteCalls.size(), 1U);
    EXPECT_EQ(GetStub().stepCompleteCalls.front().pThread, &m_firstThread);
    EXPECT_EQ(GetStub().stepCompleteCalls.front().reason, STEP_RETURN);
    ASSERT_EQ(GetStub().lastStoppedThreads.size(), 1U);
    EXPECT_EQ(GetStub().lastStoppedThreads.front(), &m_firstThread);
    EXPECT_TRUE(m_appDomain.continueCalls.empty());

    ASSERT_FALSE(TakeStoppedEventBody("step", firstThreadId).empty());
}

TEST_F(CallbacksQueueTest, StepCompleteCallbackIgnoresStepperStep)
{
    GetStub().stepperStepCompleteResult = S_IGNORE;

    AddEntry(MakeStepCompleteEntry());
    ASSERT_TRUE(WaitForStub([&] { return GetStub().stepCompleteCalls.size() == 1U; }));
    ASSERT_TRUE(CallbacksQueue::IsRunning());

    // The steppers layer reported that the debuggee keeps stepping (for example, the step is filtered), so the
    // queue continues the process and emits no stop event.
    ExpectNoMessages();
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process", "process.has_queued_callbacks",
                   "steppers.managed_callback_step_complete", "app_domain.continue"});
    EXPECT_TRUE(GetStub().lastStoppedThreads.empty());
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
}

// -----------------------------------------------------------------------------
// Worker thread: break callbacks
// -----------------------------------------------------------------------------

TEST_F(CallbacksQueueTest, BreakCallbackReportsPauseStop)
{
    GetStub().lastStoppedThreadId = ThreadId{secondThreadId};

    AddEntry(MakeBreakEntry());
    ASSERT_TRUE(WaitForStub([&] { return GetStub().breakCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());

    // The breakpoints layer receives the last stopped thread of the debuggee, then the queue disables the steppers
    // (the break may be hit during a step), reports the stopped thread and emits the stopped event with the pause
    // reason.
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process", "process.has_queued_callbacks",
                   "threads.get_last_stopped_thread_id", "breakpoints.managed_callback_break",
                   "steppers.disable_all(app_domain)", "threads.set_last_stopped_thread(thread)", "thread.get_id"});
    ASSERT_EQ(GetStub().breakCalls.size(), 1U);
    EXPECT_EQ(GetStub().breakCalls.front().pThread, &m_firstThread);
    EXPECT_EQ(GetStub().breakCalls.front().lastStoppedThreadId, ThreadId{secondThreadId});
    ASSERT_EQ(GetStub().disabledAppDomains.size(), 1U);
    EXPECT_EQ(GetStub().disabledAppDomains.front(), &m_appDomain);
    ASSERT_EQ(GetStub().lastStoppedThreads.size(), 1U);
    EXPECT_EQ(GetStub().lastStoppedThreads.front(), &m_firstThread);

    ASSERT_FALSE(TakeStoppedEventBody("pause", firstThreadId).empty());
}

TEST_F(CallbacksQueueTest, BreakCallbackIgnoresUnreportedBreak)
{
    GetStub().breakResult = S_IGNORE;

    AddEntry(MakeBreakEntry());
    ASSERT_TRUE(WaitForStub([&] { return GetStub().breakCalls.size() == 1U; }));
    ASSERT_TRUE(CallbacksQueue::IsRunning());

    // The breakpoints layer did not report the break (for example, stop in non-user code with JMC enabled), so the
    // queue continues the process and emits no stop event.
    ExpectNoMessages();
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process", "process.has_queued_callbacks",
                   "threads.get_last_stopped_thread_id", "breakpoints.managed_callback_break", "app_domain.continue"});
    EXPECT_TRUE(GetStub().disabledAppDomains.empty());
    EXPECT_TRUE(GetStub().lastStoppedThreads.empty());
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
}

// -----------------------------------------------------------------------------
// Worker thread: exception callbacks
// -----------------------------------------------------------------------------

TEST_F(CallbacksQueueTest, ExceptionCallbackReportsStoppedEvent)
{
    AddEntry(MakeExceptionEntry(ExceptionCallbackType::UserCatchHandlerFound));
    ASSERT_TRUE(WaitForStub([&] { return GetStub().exceptionCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());

    // The breakpoints layer handles the exception, then the queue disables the steppers (the exception may be
    // thrown during a step), reports the stopped thread and emits the stopped event.
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process", "process.has_queued_callbacks",
                   "breakpoints.managed_callback_exception", "steppers.disable_all(app_domain)", "thread.get_id",
                   "threads.set_last_stopped_thread(thread)"});
    ASSERT_EQ(GetStub().exceptionCalls.size(), 1U);
    EXPECT_EQ(GetStub().exceptionCalls.front().pThread, &m_firstThread);
    EXPECT_EQ(GetStub().exceptionCalls.front().eventType, ExceptionCallbackType::UserCatchHandlerFound);
    ASSERT_EQ(GetStub().disabledAppDomains.size(), 1U);
    EXPECT_EQ(GetStub().disabledAppDomains.front(), &m_appDomain);
    ASSERT_EQ(GetStub().lastStoppedThreads.size(), 1U);
    EXPECT_EQ(GetStub().lastStoppedThreads.front(), &m_firstThread);

    ASSERT_FALSE(TakeStoppedEventBody("exception", firstThreadId).empty());
}

TEST_F(CallbacksQueueTest, ExceptionCallbackIgnoresUnreportedException)
{
    GetStub().exceptionResult = S_IGNORE;

    AddEntry(MakeExceptionEntry(ExceptionCallbackType::CatchHandlerFound));
    ASSERT_TRUE(WaitForStub([&] { return GetStub().exceptionCalls.size() == 1U; }));
    ASSERT_TRUE(CallbacksQueue::IsRunning());

    // The breakpoints layer did not report the exception (for example, a filtered exception), so the queue
    // continues the process and emits no stop event.
    ExpectNoMessages();
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process", "process.has_queued_callbacks",
                   "breakpoints.managed_callback_exception", "app_domain.continue"});
    EXPECT_TRUE(GetStub().disabledAppDomains.empty());
    EXPECT_TRUE(GetStub().lastStoppedThreads.empty());
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
}

// -----------------------------------------------------------------------------
// Worker thread: process creation callbacks
// -----------------------------------------------------------------------------

TEST_F(CallbacksQueueTest, CreateProcessCallbackCallsNotifyCallback)
{
    AddEntry(MakeCreateProcessEntry());
    ASSERT_TRUE(WaitForStub([&] { return GetStub().notifyProcessCreatedCount == 1; }));
    ASSERT_TRUE(CallbacksQueue::IsRunning());

    // The queue reports the created process to the debugger, and since no stop event is reported, the worker
    // continues the process.
    ExpectNoMessages();
    ExpectCallLog({"eval_waiter.is_eval_running", "app_domain.get_process", "process.has_queued_callbacks",
                   "app_domain.continue"});
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.front(), FALSE);
    EXPECT_TRUE(m_process.continueCalls.empty());
}

TEST_F(CallbacksQueueTest, CreateProcessCallbackSkipsEmptyNotifyCallback)
{
    CallbacksQueue::Shutdown();
    CallbacksQueue::Initialize({});

    AddEntry(MakeCreateProcessEntry());
    ASSERT_TRUE(WaitForStub([&] { return m_appDomain.continueCalls.size() == 1U; }));
    ASSERT_TRUE(CallbacksQueue::IsRunning());

    // The debugger registered no notify callback, so the queue only continues the process.
    EXPECT_EQ(GetStub().notifyProcessCreatedCount, 0);
    ExpectNoMessages();
}

TEST_F(CallbacksQueueTest, CreateProcessCallbackSkipsContinueWithoutAppDomain)
{
    // The CreateProcess callback detaches the app domain from the entry, so the entry has no domain to continue.
    ICorDebugAppDomain *const pAppDomain = &m_appDomain;
    const auto addCallback = [&]
    {
        CallbacksQueue::EmplaceBack(CallbacksQueue::CallbackQueueCall::CreateProcess, nullptr, nullptr, nullptr,
                                    STEP_NORMAL, ExceptionCallbackType::FirstChance);
    };
    ASSERT_EQ(CallbacksQueue::AddCallbackToQueue(pAppDomain, addCallback), S_OK);

    ASSERT_TRUE(WaitForStub([&] { return GetStub().notifyProcessCreatedCount == 1; }));
    ASSERT_TRUE(CallbacksQueue::IsRunning());

    // The queue reports the created process, but has no domain to continue.
    ExpectNoMessages();
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
    EXPECT_TRUE(m_process.continueCalls.empty());
}

// -----------------------------------------------------------------------------
// Worker thread: queue draining
// -----------------------------------------------------------------------------

TEST_F(CallbacksQueueTest, WorkerContinuesTheProcessAfterAllQueuedCallbacks)
{
    // The debuggee is stopped, so both callbacks stay queued until the continue wakes the worker thread.
    StopAtBreakpoint();
    GetStub().stepperBreakpointResult = S_IGNORE;
    GetStub().stepperStepCompleteResult = S_IGNORE;
    AddPendingEntry(MakeBreakpointEntry());
    AddPendingEntry(MakeStepCompleteEntry());

    // AddCallbackToQueue() continued the process for both queued callbacks.
    ASSERT_EQ(m_appDomain.continueCalls.size(), 2U);
    ClearCallLog();

    // The continue wakes the worker thread, which dispatches both entries and continues the process once, after the
    // last entry.
    bool allThreadsContinued = false;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), S_OK);
    EXPECT_TRUE(allThreadsContinued);
    ASSERT_TRUE(WaitForStub([&] { return GetStub().stepCompleteCalls.size() == 1U; }));
    ASSERT_TRUE(CallbacksQueue::IsRunning());
    ExpectNoMessages();
    ExpectCallLog({"process.enumerate_threads", "thread_enum.next", "thread.get_debug_state", "thread_enum.next",
                   "thread.get_debug_state", "thread_enum.next", "steppers.managed_callback_breakpoint",
                   "steppers.managed_callback_step_complete", "app_domain.continue"});
    ASSERT_EQ(m_appDomain.continueCalls.size(), 3U);
    EXPECT_TRUE(m_process.continueCalls.empty());
}

TEST_F(CallbacksQueueTest, WorkerWaitsForContinueWhileAStopEventIsInProcess)
{
    // The breakpoint callback stops the debuggee.
    StopAtBreakpoint();

    // A second callback is queued while the debuggee is stopped: the worker thread waits for the continue and does
    // not dispatch the queued callback.
    AddPendingEntry(MakeStepCompleteEntry());
    ClearCallLog();
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_TRUE(GetStub().stepCompleteCalls.empty());

    // The continue wakes the worker thread, and the worker dispatches the queued callback. The stopped event that
    // the test checks is the one of the queued callback.
    bool allThreadsContinued = false;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), S_OK);
    EXPECT_TRUE(allThreadsContinued);
    ASSERT_TRUE(WaitForStub([&] { return GetStub().stepCompleteCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());
    ASSERT_FALSE(TakeStoppedEventBody("step", firstThreadId).empty());
    EXPECT_TRUE(m_process.continueCalls.empty());
}

TEST_F(CallbacksQueueTest, WorkerKeepsQueuedCallbacksWhenAnEntryStopsTheDebuggee)
{
    // The debuggee is stopped, so both callbacks stay queued until the continue wakes the worker thread.
    StopAtBreakpoint();
    AddPendingEntry(MakeBreakpointEntry());
    AddPendingEntry(MakeStepCompleteEntry());

    // The continue wakes the worker thread, which dispatches the queued breakpoint entry. The entry stops the
    // debuggee, so the worker dispatches no further entries and resumes nothing: the queued step callback waits for
    // the next continue.
    bool allThreadsContinued = false;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), S_OK);
    EXPECT_TRUE(allThreadsContinued);
    // The first breakpoint call is the one of StopAtBreakpoint(), the second one is the dispatched entry.
    ASSERT_TRUE(WaitForStub([&] { return GetStub().breakpointCalls.size() == 2U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_TRUE(GetStub().stepCompleteCalls.empty());
    ASSERT_FALSE(TakeStoppedEventBody("breakpoint", firstThreadId).empty());
    // The two continues recorded so far are the ones of AddCallbackToQueue() for the queued callbacks.
    ASSERT_EQ(m_appDomain.continueCalls.size(), 2U);
    EXPECT_TRUE(m_process.continueCalls.empty());

    // The next continue dispatches the queued step callback, which stops the debuggee again, so the worker still
    // resumes nothing.
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), S_OK);
    ASSERT_TRUE(WaitForStub([&] { return GetStub().stepCompleteCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());
    ASSERT_FALSE(TakeStoppedEventBody("step", firstThreadId).empty());
    ASSERT_EQ(m_appDomain.continueCalls.size(), 2U);
    EXPECT_TRUE(m_process.continueCalls.empty());
}

TEST_F(CallbacksQueueTest, WorkerReleasesReferencesOfDispatchedEntry)
{
    AddBreakpointCallback();
    ASSERT_FALSE(CallbacksQueue::IsRunning());

    // The dispatched entry is destroyed after the callback is processed, so the queue released the references that
    // the callback took for the entry.
    EXPECT_EQ(m_appDomain.m_refCount, 1U);
    EXPECT_EQ(m_firstThread.m_refCount, 1U);
    EXPECT_EQ(m_breakpoint.m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// Continue()
// -----------------------------------------------------------------------------

TEST_F(CallbacksQueueTest, ContinueRejectsNullProcess)
{
    bool allThreadsContinued = false;
    EXPECT_EQ(CallbacksQueue::Continue(nullptr, ThreadId{firstThreadId}, false, allThreadsContinued), E_INVALIDARG);
    EXPECT_FALSE(allThreadsContinued);
}

TEST_F(CallbacksQueueTest, ContinueResumesAllThreads)
{
    StopAtBreakpoint();
    ClearCallLog();

    bool allThreadsContinued = false;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), S_OK);

    // Every thread of the process is resumed, and the process is continued after the thread states are set.
    EXPECT_TRUE(allThreadsContinued);
    EXPECT_TRUE(CallbacksQueue::IsRunning());
    ASSERT_EQ(m_firstThread.setDebugStateRequests.size(), 1U);
    EXPECT_EQ(m_firstThread.setDebugStateRequests.front(), THREAD_RUN);
    ASSERT_EQ(m_secondThread.setDebugStateRequests.size(), 1U);
    EXPECT_EQ(m_secondThread.setDebugStateRequests.front(), THREAD_RUN);
    ASSERT_EQ(m_process.continueCalls.size(), 1U);
    EXPECT_EQ(m_process.continueCalls.front(), FALSE);
    ExpectCallLog({"process.enumerate_threads", "thread_enum.next", "thread.get_id", "thread.set_debug_state",
                   "thread_enum.next", "thread.get_id", "thread.set_debug_state", "thread_enum.next",
                   "process.continue"});
    ExpectNoMessages();
}

TEST_F(CallbacksQueueTest, ContinueSingleThreadSuspendsOtherThreads)
{
    StopAtBreakpoint();
    ClearCallLog();

    bool allThreadsContinued = true;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{secondThreadId}, true, allThreadsContinued), S_OK);

    // The target thread runs and the other threads are suspended for the single-thread continue.
    EXPECT_FALSE(allThreadsContinued);
    EXPECT_TRUE(CallbacksQueue::IsRunning());
    ASSERT_EQ(m_firstThread.setDebugStateRequests.size(), 1U);
    EXPECT_EQ(m_firstThread.setDebugStateRequests.front(), THREAD_SUSPEND);
    ASSERT_EQ(m_secondThread.setDebugStateRequests.size(), 1U);
    EXPECT_EQ(m_secondThread.setDebugStateRequests.front(), THREAD_RUN);
    ASSERT_EQ(m_process.continueCalls.size(), 1U);
    // The queue checks that the target thread exists before it changes the state of the threads.
    ExpectCallLog({"process.get_thread", "process.enumerate_threads", "thread_enum.next", "thread.get_id",
                   "thread.set_debug_state", "thread_enum.next", "thread.get_id", "thread.set_debug_state",
                   "thread_enum.next", "process.continue"});
}

TEST_F(CallbacksQueueTest, ContinueFailsForUnknownSingleThread)
{
    StopAtBreakpoint();
    ClearCallLog();

    // The target thread is gone: the queue must not suspend the other threads, since the debuggee would hang with
    // no chance to report a stop event.
    bool allThreadsContinued = false;
    EXPECT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{unknownThreadId}, true, allThreadsContinued), E_FAIL);
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_TRUE(m_firstThread.setDebugStateRequests.empty());
    EXPECT_TRUE(m_secondThread.setDebugStateRequests.empty());
    EXPECT_TRUE(m_process.continueCalls.empty());
    ExpectCallLog({"process.get_thread"});
}

TEST_F(CallbacksQueueTest, ContinueFailsWhenThreadEnumerationFails)
{
    StopAtBreakpoint();
    ClearCallLog();
    m_process.enumerateThreadsResult = E_FAIL;

    bool allThreadsContinued = false;
    EXPECT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), E_FAIL);
    // The debuggee is still stopped, since the queue did not continue the process.
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_TRUE(m_process.continueCalls.empty());
    ExpectCallLog({"process.enumerate_threads"});
}

TEST_F(CallbacksQueueTest, ContinueFailsWhenThreadIdRequestFails)
{
    StopAtBreakpoint();
    ClearCallLog();
    m_secondThread.getIdResult = E_FAIL;

    bool allThreadsContinued = false;
    EXPECT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), E_FAIL);
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_TRUE(m_secondThread.setDebugStateRequests.empty());
    EXPECT_TRUE(m_process.continueCalls.empty());
    ExpectCallLog({"process.enumerate_threads", "thread_enum.next", "thread.get_id", "thread.set_debug_state",
                   "thread_enum.next", "thread.get_id"});
}

TEST_F(CallbacksQueueTest, ContinueFailsWhenThreadStateRequestFails)
{
    StopAtBreakpoint();
    ClearCallLog();
    m_secondThread.setDebugStateResult = E_FAIL;

    bool allThreadsContinued = false;
    EXPECT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), E_FAIL);
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_TRUE(m_process.continueCalls.empty());
    ExpectCallLog({"process.enumerate_threads", "thread_enum.next", "thread.get_id", "thread.set_debug_state",
                   "thread_enum.next", "thread.get_id", "thread.set_debug_state"});
}

TEST_F(CallbacksQueueTest, ContinueFailsWhenTheProcessCannotBeContinued)
{
    StopAtBreakpoint();
    ClearCallLog();
    m_process.continueResult = E_UNEXPECTED;

    bool allThreadsContinued = false;
    EXPECT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), E_UNEXPECTED);

    // The process was not resumed, so the queue reports the debuggee as still stopped and the client can retry
    // the continue request.
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    ExpectCallLog({"process.enumerate_threads", "thread_enum.next", "thread.get_id", "thread.set_debug_state",
                   "thread_enum.next", "thread.get_id", "thread.set_debug_state", "thread_enum.next",
                   "process.continue"});
    ExpectNoMessages();
}

TEST_F(CallbacksQueueTest, ContinueSkipsExitedThread)
{
    StopAtBreakpoint();
    ClearCallLog();
    m_secondThread.setDebugStateResult = CORDBG_E_BAD_THREAD_STATE;

    // The thread has exited, so the queue skips it and resumes the remaining threads.
    bool allThreadsContinued = false;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), S_OK);

    EXPECT_TRUE(allThreadsContinued);
    EXPECT_TRUE(CallbacksQueue::IsRunning());
    ASSERT_EQ(m_firstThread.setDebugStateRequests.size(), 1U);
    EXPECT_EQ(m_firstThread.setDebugStateRequests.front(), THREAD_RUN);
    ASSERT_EQ(m_secondThread.setDebugStateRequests.size(), 1U);
    EXPECT_EQ(m_secondThread.setDebugStateRequests.front(), THREAD_RUN);
    ASSERT_EQ(m_process.continueCalls.size(), 1U);
}

TEST_F(CallbacksQueueTest, ContinueSkipsExitedTargetThread)
{
    StopAtBreakpoint();
    ClearCallLog();
    m_firstThread.setDebugStateResult = CORDBG_E_BAD_THREAD_STATE;

    // The target thread has exited, but an all-threads continue resumes every other thread, so the queue skips the
    // exited target thread and continues the process.
    bool allThreadsContinued = false;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), S_OK);

    EXPECT_TRUE(allThreadsContinued);
    EXPECT_TRUE(CallbacksQueue::IsRunning());
    ASSERT_EQ(m_firstThread.setDebugStateRequests.size(), 1U);
    EXPECT_EQ(m_firstThread.setDebugStateRequests.front(), THREAD_RUN);
    ASSERT_EQ(m_secondThread.setDebugStateRequests.size(), 1U);
    EXPECT_EQ(m_secondThread.setDebugStateRequests.front(), THREAD_RUN);
    ASSERT_EQ(m_process.continueCalls.size(), 1U);
}

TEST_F(CallbacksQueueTest, ContinueSkipsExitedThreadForSingleThread)
{
    StopAtBreakpoint();
    ClearCallLog();
    m_secondThread.setDebugStateResult = CORDBG_E_BAD_THREAD_STATE;

    // The other thread has exited, so there is no thread left to suspend: the queue runs the target thread and
    // continues the process.
    bool allThreadsContinued = false;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, true, allThreadsContinued), S_OK);

    // The queue can't suspend the exited thread, so no thread is left suspended and the queue reports that all
    // threads continue.
    EXPECT_TRUE(allThreadsContinued);
    EXPECT_TRUE(CallbacksQueue::IsRunning());
    ASSERT_EQ(m_firstThread.setDebugStateRequests.size(), 1U);
    EXPECT_EQ(m_firstThread.setDebugStateRequests.front(), THREAD_RUN);
    ASSERT_EQ(m_secondThread.setDebugStateRequests.size(), 1U);
    EXPECT_EQ(m_secondThread.setDebugStateRequests.front(), THREAD_SUSPEND);
    ASSERT_EQ(m_process.continueCalls.size(), 1U);
}

TEST_F(CallbacksQueueTest, ContinueFailsForExitedTargetThread)
{
    StopAtBreakpoint();
    ClearCallLog();
    m_firstThread.setDebugStateResult = CORDBG_E_BAD_THREAD_STATE;

    // The other threads of a single-thread continue stay suspended, so the queue can't skip the exited target
    // thread: the process would hang.
    bool allThreadsContinued = false;
    EXPECT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, true, allThreadsContinued),
              CORDBG_E_BAD_THREAD_STATE);
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_TRUE(m_process.continueCalls.empty());
}

TEST_F(CallbacksQueueTest, ContinueWithQueuedCallbacksReportsAllThreadsRunning)
{
    StopAtBreakpoint();
    AddPendingEntry(MakeStepCompleteEntry());
    ClearCallLog();

    // The process is resumed by the worker thread after the queued callbacks are dispatched, so the queue only
    // checks the debug states of the threads to report the continue scope.
    bool allThreadsContinued = false;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), S_OK);
    EXPECT_TRUE(allThreadsContinued);
    EXPECT_TRUE(m_firstThread.setDebugStateRequests.empty());
    EXPECT_TRUE(m_secondThread.setDebugStateRequests.empty());
    EXPECT_TRUE(m_process.continueCalls.empty());

    ASSERT_TRUE(WaitForStub([&] { return GetStub().stepCompleteCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());
    ExpectCallLog({"process.enumerate_threads", "thread_enum.next", "thread.get_debug_state", "thread_enum.next",
                   "thread.get_debug_state", "thread_enum.next", "steppers.managed_callback_step_complete",
                   "thread.get_id", "threads.set_last_stopped_thread(thread)"});
}

TEST_F(CallbacksQueueTest, ContinueWithQueuedCallbacksReportsSuspendedThreadForSingleThread)
{
    StopAtBreakpoint();
    m_firstThread.debugState = THREAD_SUSPEND;
    AddPendingEntry(MakeStepCompleteEntry());
    ClearCallLog();

    // The queue does not change the debug states while the callbacks are queued: it scans the debug states and
    // stops at the suspended thread, so it reports that not every thread continues.
    bool allThreadsContinued = true;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, true, allThreadsContinued), S_OK);
    EXPECT_FALSE(allThreadsContinued);

    ASSERT_TRUE(WaitForStub([&] { return GetStub().stepCompleteCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());
    // The scan stops at the suspended thread.
    ExpectCallLog({"process.enumerate_threads", "thread_enum.next", "thread.get_debug_state",
                   "steppers.managed_callback_step_complete", "thread.get_id",
                   "threads.set_last_stopped_thread(thread)"});
}

TEST_F(CallbacksQueueTest, ContinueWithQueuedCallbacksReportsSuspendedThreadForAllThreads)
{
    StopAtBreakpoint();
    m_firstThread.debugState = THREAD_SUSPEND;
    AddPendingEntry(MakeStepCompleteEntry());
    ClearCallLog();

    // Even for an all-threads continue request, the queue does not change the debug states while the callbacks are
    // queued: it scans the debug states and stops at the suspended thread, so it reports that not every thread
    // continues.
    bool allThreadsContinued = true;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), S_OK);
    EXPECT_FALSE(allThreadsContinued);

    ASSERT_TRUE(WaitForStub([&] { return GetStub().stepCompleteCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());
    // The scan stops at the suspended thread.
    ExpectCallLog({"process.enumerate_threads", "thread_enum.next", "thread.get_debug_state",
                   "steppers.managed_callback_step_complete", "thread.get_id",
                   "threads.set_last_stopped_thread(thread)"});
}

TEST_F(CallbacksQueueTest, ContinueWithQueuedCallbacksReportsAllThreadsContinuedForUnknownState)
{
    StopAtBreakpoint();
    m_firstThread.getDebugStateResult = E_FAIL;
    AddPendingEntry(MakeStepCompleteEntry());

    // The debug state of the thread is unknown: an all-threads continue reports that every thread continues, since
    // the queue does not suspend any thread.
    bool allThreadsContinued = false;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), S_OK);
    EXPECT_TRUE(allThreadsContinued);

    ASSERT_TRUE(WaitForStub([&] { return GetStub().stepCompleteCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());
}

TEST_F(CallbacksQueueTest, ContinueWithQueuedCallbacksReportsSingleThreadContinueForUnknownState)
{
    StopAtBreakpoint();
    m_firstThread.getDebugStateResult = E_FAIL;
    AddPendingEntry(MakeStepCompleteEntry());

    // The debug state of the thread is unknown: a single-thread continue reports that the other threads stay
    // suspended, the same scope that the continue requested.
    bool allThreadsContinued = true;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, true, allThreadsContinued), S_OK);
    EXPECT_FALSE(allThreadsContinued);

    ASSERT_TRUE(WaitForStub([&] { return GetStub().stepCompleteCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());
}

TEST_F(CallbacksQueueTest, ContinueWithQueuedCallbacksReportsAllThreadsContinuedForFailedEnumeration)
{
    StopAtBreakpoint();
    m_process.enumerateThreadsResult = E_FAIL;
    AddPendingEntry(MakeStepCompleteEntry());

    // The threads of the process can't be enumerated: an all-threads continue reports that every thread continues.
    bool allThreadsContinued = false;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, false, allThreadsContinued), S_OK);
    EXPECT_TRUE(allThreadsContinued);

    ASSERT_TRUE(WaitForStub([&] { return GetStub().stepCompleteCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());
}

TEST_F(CallbacksQueueTest, ContinueWithQueuedCallbacksReportsSingleThreadContinueForFailedEnumeration)
{
    StopAtBreakpoint();
    m_process.enumerateThreadsResult = E_FAIL;
    AddPendingEntry(MakeStepCompleteEntry());

    // The threads of the process can't be enumerated: a single-thread continue reports the scope that the continue
    // requested.
    bool allThreadsContinued = true;
    ASSERT_EQ(CallbacksQueue::Continue(&m_process, ThreadId{firstThreadId}, true, allThreadsContinued), S_OK);
    EXPECT_FALSE(allThreadsContinued);

    ASSERT_TRUE(WaitForStub([&] { return GetStub().stepCompleteCalls.size() == 1U; }));
    ASSERT_FALSE(CallbacksQueue::IsRunning());
}

// -----------------------------------------------------------------------------
// Pause()
// -----------------------------------------------------------------------------

TEST_F(CallbacksQueueTest, PauseRejectsInvalidArguments)
{
    // The pause request must name the thread that the client paused at, and a null process can't be stopped.
    EXPECT_EQ(CallbacksQueue::Pause(&m_process, ThreadId{}), E_INVALIDARG);
    EXPECT_EQ(CallbacksQueue::Pause(nullptr, ThreadId{firstThreadId}), E_INVALIDARG);
    EXPECT_TRUE(CallbacksQueue::IsRunning());
    EXPECT_EQ(m_process.stopCalls, 0);
}

TEST_F(CallbacksQueueTest, PauseStopsTheProcessAtTheRequestedThread)
{
    GetStub().threads = {Thread(ThreadId{firstThreadId}, "first"), Thread(ThreadId{secondThreadId}, "second")};
    GetStub().threadsWithSource = {ThreadId{firstThreadId}, ThreadId{secondThreadId}};

    ASSERT_EQ(CallbacksQueue::Pause(&m_process, ThreadId{secondThreadId}), S_OK);

    // The process is stopped, the steppers are disabled (same logic as vsdbg uses for a pause during stepping), and
    // the requested thread is the one that the queue reports as stopped.
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_EQ(m_process.stopCalls, 1);
    ASSERT_EQ(GetStub().disabledProcesses.size(), 1U);
    EXPECT_EQ(GetStub().disabledProcesses.front(), &m_process);
    ExpectCallLog({"process.stop", "steppers.disable_all(process)", "threads.get_threads", "process.get_thread",
                   "frames.get_first_stack_frame_with_source", "threads.set_last_stopped_thread(process)"});
    ASSERT_EQ(m_process.getThreadRequests.size(), 1U);
    EXPECT_EQ(m_process.getThreadRequests.front(), secondThreadId);
    ASSERT_EQ(GetStub().stackFrameCalls.size(), 1U);
    EXPECT_EQ(GetStub().stackFrameCalls.front().pThread, &m_secondThread);
    EXPECT_EQ(GetStub().stackFrameCalls.front().threadId, ThreadId{secondThreadId});
    ASSERT_EQ(GetStub().lastStoppedProcessThreads.size(), 1U);
    EXPECT_EQ(GetStub().lastStoppedProcessThreads.front().pProcess, &m_process);
    EXPECT_EQ(GetStub().lastStoppedProcessThreads.front().threadId, ThreadId{secondThreadId});
}

TEST_F(CallbacksQueueTest, PauseSelectsTheFirstThreadWithUserCode)
{
    GetStub().threads = {Thread(ThreadId{firstThreadId}, "first"), Thread(ThreadId{secondThreadId}, "second")};
    GetStub().threadsWithSource = {ThreadId{firstThreadId}};

    ASSERT_EQ(CallbacksQueue::Pause(&m_process, ThreadId{secondThreadId}), S_OK);

    // The requested thread has no user code, so the queue checks the other threads, starting with the requested
    // thread, and reports the first thread that has user code.
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    ExpectCallLog({"process.stop", "steppers.disable_all(process)", "threads.get_threads", "process.get_thread",
                   "frames.get_first_stack_frame_with_source", "process.get_thread",
                   "frames.get_first_stack_frame_with_source", "threads.set_last_stopped_thread(process)"});
    EXPECT_EQ(m_process.getThreadRequests, (std::vector<DWORD>{secondThreadId, firstThreadId}));
    ASSERT_EQ(GetStub().lastStoppedProcessThreads.size(), 1U);
    EXPECT_EQ(GetStub().lastStoppedProcessThreads.front().threadId, ThreadId{firstThreadId});
}

TEST_F(CallbacksQueueTest, PauseReportsTheRequestedThreadWithoutUserCode)
{
    GetStub().threads = {Thread(ThreadId{firstThreadId}, "first"), Thread(ThreadId{secondThreadId}, "second")};

    ASSERT_EQ(CallbacksQueue::Pause(&m_process, ThreadId{secondThreadId}), S_OK);

    // No thread has user code, and the DAP client requires a thread in the stopped event, so the queue reports the
    // requested thread.
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_EQ(m_process.getThreadRequests, (std::vector<DWORD>{secondThreadId, firstThreadId}));
    ASSERT_EQ(GetStub().lastStoppedProcessThreads.size(), 1U);
    EXPECT_EQ(GetStub().lastStoppedProcessThreads.front().threadId, ThreadId{secondThreadId});
}

TEST_F(CallbacksQueueTest, PauseSkipsThreadThatCannotBeFetched)
{
    GetStub().threads = {Thread(ThreadId{firstThreadId}, "first"), Thread(ThreadId{secondThreadId}, "second")};
    GetStub().threadsWithSource = {ThreadId{firstThreadId}, ThreadId{secondThreadId}};
    // The first thread has exited, so the process can't return it.
    m_process.threads = {&m_secondThread};

    ASSERT_EQ(CallbacksQueue::Pause(&m_process, ThreadId{firstThreadId}), S_OK);

    // The queue skips the thread that the process can't return and reports the thread with user code.
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_EQ(m_process.getThreadRequests, (std::vector<DWORD>{firstThreadId, secondThreadId}));
    ExpectCallLog({"process.stop", "steppers.disable_all(process)", "threads.get_threads", "process.get_thread",
                   "process.get_thread", "frames.get_first_stack_frame_with_source",
                   "threads.set_last_stopped_thread(process)"});
    ASSERT_EQ(GetStub().lastStoppedProcessThreads.size(), 1U);
    EXPECT_EQ(GetStub().lastStoppedProcessThreads.front().threadId, ThreadId{secondThreadId});
}

TEST_F(CallbacksQueueTest, PauseSucceedsWhenTheDebuggeeIsAlreadyStopped)
{
    StopAtBreakpoint();
    ClearCallLog();

    ASSERT_EQ(CallbacksQueue::Pause(&m_process, ThreadId{firstThreadId}), S_OK);

    // The debuggee is stopped, so the queue reports success and stops the process no more.
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_EQ(m_process.stopCalls, 0);
    EXPECT_TRUE(CallLog().empty());
}

TEST_F(CallbacksQueueTest, PauseFailsForUnknownThread)
{
    GetStub().threads = {Thread(ThreadId{firstThreadId}, "first")};
    GetStub().threadsWithSource = {ThreadId{firstThreadId}};

    // The client paused at a thread that the debuggee does not have: the pause request fails and the queue resumes
    // the process that it stopped.
    EXPECT_EQ(CallbacksQueue::Pause(&m_process, ThreadId{secondThreadId}), E_FAIL);
    EXPECT_TRUE(CallbacksQueue::IsRunning());
    EXPECT_EQ(m_process.stopCalls, 1);
    ASSERT_EQ(m_process.continueCalls.size(), 1U);
    EXPECT_EQ(m_process.continueCalls.front(), FALSE);
    ExpectCallLog({"process.stop", "steppers.disable_all(process)", "threads.get_threads", "process.continue"});
    EXPECT_TRUE(GetStub().lastStoppedProcessThreads.empty());
}

TEST_F(CallbacksQueueTest, PauseFailsWhenTheProcessCannotBeContinued)
{
    GetStub().threads = {Thread(ThreadId{firstThreadId}, "first")};
    m_process.continueResult = E_UNEXPECTED;

    // The client paused at a thread that the debuggee does not have, and the queue can't resume the process that it
    // stopped: the pause request fails with the failed resume error and the debuggee stays reported as stopped.
    EXPECT_EQ(CallbacksQueue::Pause(&m_process, ThreadId{secondThreadId}), E_UNEXPECTED);
    EXPECT_FALSE(CallbacksQueue::IsRunning());
    EXPECT_EQ(m_process.stopCalls, 1);
    ASSERT_EQ(m_process.continueCalls.size(), 1U);
    EXPECT_EQ(m_process.continueCalls.front(), FALSE);
    ExpectCallLog({"process.stop", "steppers.disable_all(process)", "threads.get_threads", "process.continue"});
    EXPECT_TRUE(GetStub().lastStoppedProcessThreads.empty());
}

TEST_F(CallbacksQueueTest, PauseFailsWhenStopFails)
{
    m_process.stopResult = E_FAIL;

    // No stop event is reported when the process can't be stopped, so the debuggee stays reported as running.
    EXPECT_EQ(CallbacksQueue::Pause(&m_process, ThreadId{firstThreadId}), E_FAIL);
    EXPECT_TRUE(CallbacksQueue::IsRunning());
    ExpectCallLog({"process.stop"});
    EXPECT_TRUE(GetStub().disabledProcesses.empty());
    EXPECT_TRUE(GetStub().lastStoppedProcessThreads.empty());
}

} // unnamed namespace
