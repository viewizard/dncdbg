// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Waiting for the evaluations of the expression evaluation (src/debugger/evaluation/evalhelpers/evalwaiter.cpp): the
// eval setup, the debug state of the managed threads that are not used for the eval, the eval completion callbacks
// of the managed debugging API, the eval timeouts and their aborts, the cancellation, the cross thread dependency
// notifications and the class of the notification.
//
// The eval waiter sits between the eval helpers and the managed debugging API: it creates the eval object of the
// stopped thread, suspends the managed threads that are not used for the eval, runs the eval setup callback of the
// caller on the eval object, resumes the process, waits for the eval completion callback of the debuggee, and
// reports the result value of the eval to the caller. The managed debugging API is served by the fake debuggee of
// evalwaiter_test_util.h, so a test configures the debuggee, checks which requests the waiter made to it and which
// result the waiter reported to the caller.
//
// The runtime reports the eval completion callback while the waiting thread is blocked by the wait, so the tests
// run the callback through the continue hook of the fake process and the abort hooks of the fake eval, which
// simulate the callbacks that the running process triggers, and one test completes the eval from a separate thread.
// The eval waiter keeps the state of the eval in process-wide variables and takes the evaluation timeouts from the
// configuration, so the fixture cleans the waiter up and restores the configuration before and after every test.
//
// The eval waiter is compiled under the EvalWaiterTest namespace (see unit-tests/CMakeLists.txt), so the tests share
// the test executable with the tests of the other debugger layers, whose stubs double the eval waiter.

#include "config/config.h"
#include "debugger/evaluation/evalhelpers/evalwaiter.h"
#include "unit-tests/debugger/evaluation/evalhelpers/evalwaiter_test_util.h"
#include "utils/torelease.h"
#include <future>
#include <gtest/gtest.h>
#include <thread>
#include <vector>

namespace
{

namespace Config = DNCDbg::Config;
namespace EvalWaiter = DNCDbg::EvalWaiter;

using DNCDbg::ToRelease;
using DNCDbg::WSTRING;

using EvalWaiterTestUtil::FakeClass;
using EvalWaiterTestUtil::FakeEval;
using EvalWaiterTestUtil::FakeMetaDataImport;
using EvalWaiterTestUtil::FakeModule;
using EvalWaiterTestUtil::FakeProcess;
using EvalWaiterTestUtil::FakeThread;
using EvalWaiterTestUtil::FakeValue;

// The thread IDs of the fake debuggee. The Win32 thread ID 0 is not a valid thread ID, so the threads of the tests
// have positive IDs.
constexpr DWORD evalThreadId = 1;
constexpr DWORD firstOtherThreadId = 2;
constexpr DWORD secondOtherThreadId = 3;

// The full name of the type that declares the cross thread dependency notification and the name of the notification
// type, the same names that the eval waiter looks up in the metadata of the core library module.
constexpr auto *pNotificationParentTypeName = W("System.Diagnostics.Debugger");
constexpr auto *pNotificationTypeName = W("CrossThreadDependencyNotification");

// Sets the evaluation timeouts to short values, so a test that expects a timeout does not wait for the default
// timeouts of the debugger.
void UseShortEvalTimeouts()
{
    Config::Initialize({{"DNCDBG_NORMAL_EVAL_TIMEOUT", "50"}, {"DNCDBG_ABORT_EVAL_TIMEOUT", "20"}});
}

// The fixture of the eval waiter tests. The fixture builds the debuggee of the waiting thread: the thread with its
// process, its thread ID and its eval object, and the process with the threads that are not used for the eval. The
// eval object reports the result value of the fixture, and the process serves the thread enumeration and the
// continue and stop requests.
//
// The eval waiter keeps its state in process-wide variables and the evaluation timeouts in the configuration, so
// the fixture cleans the waiter up and restores the configuration before and after every test.
class EvalWaiterLayerTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        EvalWaiter::Cleanup();
        Config::Initialize();

        m_thread.pProcess = &m_process;
        m_thread.threadId = evalThreadId;
        m_thread.pEval = &m_eval;
        m_eval.pResultValue = m_resultValue.AsValue();
        m_firstOtherThread.threadId = firstOtherThreadId;
        m_secondOtherThread.threadId = secondOtherThreadId;
        m_process.threads = {&m_thread, &m_firstOtherThread, &m_secondOtherThread};
        m_module.pMetaDataImport = &m_metaDataImport;
        m_module.pClass = &m_class;
    }

    void TearDown() override
    {
        EvalWaiter::Cleanup();
        Config::Initialize();
    }

    // Runs WaitEvalResult() with the eval setup callback that records the eval object of the thread and reports the
    // configured result of the setup.
    HRESULT WaitEval(ICorDebugValue **ppEvalResult)
    {
        return EvalWaiter::WaitEvalResult(&m_thread, ppEvalResult, [this](ICorDebugEval *pEval) -> HRESULT
        {
            ++m_setupCalls;
            m_pSetupEval = pEval;
            return m_setupResult;
        });
    }

    // Makes the continue request of the process report the eval completion callback of the thread, the same way as
    // the runtime reports the callback when the process runs.
    void CompleteEvalOnContinue()
    {
        m_process.continueHook = [this]
        {
            EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
        };
    }

    // Makes the continue request of the process cancel the eval and report the eval completion callback of the
    // thread, the same way as the runtime reports the completion of an eval that the debugger canceled.
    void CancelEvalOnContinue()
    {
        m_process.continueHook = [this]
        {
            EvalWaiter::CancelEvalRunning();
            EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
        };
    }

    // Checks the debug state requests of the threads of the process: the threads that are not used for the eval were
    // suspended `suspendCount` times and resumed `runCount` times, and the eval thread was neither suspended nor
    // resumed.
    void ExpectThreadStates(size_t suspendCount, size_t runCount) const
    {
        std::vector<CorDebugThreadState> expectedStates(suspendCount, THREAD_SUSPEND);
        expectedStates.insert(expectedStates.end(), runCount, THREAD_RUN);

        EXPECT_TRUE(m_thread.debugStates.empty());
        EXPECT_EQ(m_firstOtherThread.debugStates, expectedStates);
        EXPECT_EQ(m_secondOtherThread.debugStates, expectedStates);
    }

  public:

    // The result of the eval setup callback and the eval object that the callback received, recorded by WaitEval().
    HRESULT m_setupResult{S_OK};
    ICorDebugEval *m_pSetupEval{nullptr};
    size_t m_setupCalls{0};

    // The threads of the fake process: the thread that evaluates, and the threads that are not used for the eval.
    FakeThread m_thread;
    FakeThread m_firstOtherThread;
    FakeThread m_secondOtherThread;

    // The process of the threads and the eval object of the waiting thread.
    FakeProcess m_process;
    FakeEval m_eval;

    // The eval object of the next eval of the waiting thread, for the test that drops the eval of the fixture.
    FakeEval m_nextEval;

    // The result value of the eval.
    FakeValue m_resultValue;

    // The core library module of the cross thread dependency notification, the metadata import of the module and
    // the notification classes.
    FakeModule m_module;
    FakeMetaDataImport m_metaDataImport;
    FakeClass m_class;
    FakeClass m_otherClass;
};

// -----------------------------------------------------------------------------
// Eval setup and result reporting
// -----------------------------------------------------------------------------

// The threads that the eval suspends belong to the process of the evaluating thread, so the wait fails when the
// process of the thread cannot be read.
TEST_F(EvalWaiterLayerTest, WaitFailsWhenProcessLookupFails)
{
    m_thread.getProcessResult = E_FAIL;

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), E_FAIL);
    EXPECT_EQ(trResult.GetPtr(), nullptr);
    EXPECT_EQ(m_setupCalls, 0U);
    EXPECT_EQ(m_thread.getProcessCalls, 1U);
    EXPECT_EQ(m_thread.createEvalCalls, 0U);
    EXPECT_EQ(m_process.enumerateThreadsCalls, 0U);
    EXPECT_FALSE(EvalWaiter::IsEvalRunning());
}

// The process of the thread holds the threads that the eval suspends, so the wait fails when the thread reports no
// process.
TEST_F(EvalWaiterLayerTest, WaitFailsWithoutProcess)
{
    m_thread.pProcess = nullptr;

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), E_FAIL);
    EXPECT_EQ(trResult.GetPtr(), nullptr);
    EXPECT_EQ(m_setupCalls, 0U);
    EXPECT_EQ(m_thread.createEvalCalls, 0U);
    EXPECT_EQ(m_process.enumerateThreadsCalls, 0U);
    EXPECT_FALSE(EvalWaiter::IsEvalRunning());
}

// The thread ID of the evaluating thread tells which thread is not suspended during the eval, so the wait fails
// when the thread reports no ID.
TEST_F(EvalWaiterLayerTest, WaitFailsWithoutThreadId)
{
    m_thread.getIDResult = E_FAIL;

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), E_FAIL);
    EXPECT_EQ(trResult.GetPtr(), nullptr);
    EXPECT_EQ(m_setupCalls, 0U);
    EXPECT_EQ(m_thread.createEvalCalls, 0U);
    EXPECT_EQ(m_process.enumerateThreadsCalls, 0U);
    EXPECT_FALSE(EvalWaiter::IsEvalRunning());
}

// An eval that cannot be created fails the wait after the threads that are not used for the eval were suspended, and
// the threads are resumed again.
TEST_F(EvalWaiterLayerTest, WaitFailsWhenEvalCreationFails)
{
    m_thread.createEvalResult = E_FAIL;

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), E_FAIL);
    EXPECT_EQ(trResult.GetPtr(), nullptr);
    EXPECT_EQ(m_setupCalls, 0U);
    EXPECT_EQ(m_thread.createEvalCalls, 1U);
    EXPECT_EQ(m_process.enumerateThreadsCalls, 2U);
    EXPECT_EQ(m_process.continueCalls, 0U);
    ExpectThreadStates(1, 1);
    EXPECT_FALSE(EvalWaiter::IsEvalRunning());
}

// A failed eval setup is reported to the caller without waiting for the eval, and the process is not resumed.
TEST_F(EvalWaiterLayerTest, WaitReportsSetupFailure)
{
    m_setupResult = E_FAIL;

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), E_FAIL);
    EXPECT_EQ(trResult.GetPtr(), nullptr);
    EXPECT_EQ(m_setupCalls, 1U);
    EXPECT_EQ(m_pSetupEval, &m_eval);
    EXPECT_EQ(m_process.continueCalls, 0U);
    EXPECT_EQ(m_eval.getResultCalls, 0U);
    ExpectThreadStates(1, 1);
    EXPECT_FALSE(EvalWaiter::IsEvalRunning());
}

// The next eval runs after a failed eval setup, so a failure does not leave the waiter in the running state.
TEST_F(EvalWaiterLayerTest, EvaluatesAfterSetupFailure)
{
    m_setupResult = E_FAIL;
    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), E_FAIL);

    m_setupResult = S_OK;
    CompleteEvalOnContinue();
    ASSERT_EQ(WaitEval(&trResult), S_OK);
    EXPECT_EQ(trResult.GetPtr(), m_resultValue.AsValue());
}

// A process that cannot be resumed fails the wait, and the eval is dropped without waiting for its completion.
TEST_F(EvalWaiterLayerTest, WaitReportsContinueFailure)
{
    m_process.continueResult = E_FAIL;

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), E_FAIL);
    EXPECT_EQ(trResult.GetPtr(), nullptr);
    EXPECT_EQ(m_process.continueCalls, 1U);
    EXPECT_EQ(m_eval.getResultCalls, 0U);
    ExpectThreadStates(1, 1);
    EXPECT_FALSE(EvalWaiter::IsEvalRunning());
}

// The eval setup callback runs on the eval object of the thread, and the result value of the completed eval is
// reported to the caller with a reference that the caller owns.
TEST_F(EvalWaiterLayerTest, WaitReportsEvalResult)
{
    CompleteEvalOnContinue();

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);

    EXPECT_EQ(m_setupCalls, 1U);
    EXPECT_EQ(m_pSetupEval, &m_eval);
    EXPECT_EQ(m_thread.getProcessCalls, 1U);
    EXPECT_EQ(m_process.continueCalls, 1U);
    EXPECT_EQ(m_process.stopCalls, 0U);
    EXPECT_EQ(m_eval.getResultCalls, 1U);
    EXPECT_EQ(m_eval.abortCalls, 0U);
    EXPECT_EQ(m_resultValue.m_refCount, 2U);
    EXPECT_EQ(trResult.GetPtr(), m_resultValue.AsValue());

    // The caller owns the reference that the waiter detached from the result of the eval.
    trResult.Free();
    EXPECT_EQ(m_resultValue.m_refCount, 1U);

    EXPECT_EQ(m_process.enumerateThreadsCalls, 2U);
    ExpectThreadStates(1, 1);
    EXPECT_FALSE(EvalWaiter::IsEvalRunning());
}

// A caller that does not ask for the result value gets the success code of the eval, and the waiter releases the
// result value of the eval.
TEST_F(EvalWaiterLayerTest, WaitReleasesResultWithoutOutput)
{
    CompleteEvalOnContinue();

    EXPECT_EQ(WaitEval(nullptr), S_OK);
    EXPECT_EQ(m_eval.getResultCalls, 1U);
    EXPECT_EQ(m_resultValue.m_refCount, 1U);
}

// An eval without a result value reports the result code of the eval to the caller and no value.
TEST_F(EvalWaiterLayerTest, WaitReportsEvalWithoutResultValue)
{
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_HAS_NO_RESULT;
    m_eval.pResultValue = nullptr;
    CompleteEvalOnContinue();

    ICorDebugValue *pResult = m_resultValue.AsValue();
    EXPECT_EQ(WaitEval(&pResult), CORDBG_S_FUNC_EVAL_HAS_NO_RESULT);
    EXPECT_EQ(pResult, nullptr);
    EXPECT_EQ(m_resultValue.m_refCount, 1U);
}

// A failed result of the eval fails the wait, and the waiter leaves the output of the caller unchanged.
TEST_F(EvalWaiterLayerTest, WaitReportsFailedEvalResult)
{
    m_eval.getResultResult = E_FAIL;
    CompleteEvalOnContinue();

    ICorDebugValue *pResult = m_resultValue.AsValue();
    EXPECT_EQ(WaitEval(&pResult), E_FAIL);
    EXPECT_EQ(pResult, m_resultValue.AsValue());
    EXPECT_EQ(m_resultValue.m_refCount, 1U);
    EXPECT_EQ(m_eval.getResultCalls, 1U);
    ExpectThreadStates(1, 1);
}

// An eval that the runtime reports as aborted, without a cancellation or a timeout, is reported to the caller as a
// timeout.
TEST_F(EvalWaiterLayerTest, WaitReportsTimeoutForAbortedEval)
{
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;
    CompleteEvalOnContinue();

    ICorDebugValue *pResult = m_resultValue.AsValue();
    EXPECT_EQ(WaitEval(&pResult), COR_E_TIMEOUT);
    EXPECT_EQ(pResult, nullptr);
    EXPECT_EQ(m_eval.abortCalls, 0U);
    EXPECT_EQ(m_eval.getResultCalls, 1U);
}

// The eval completion callback of the runtime arrives on another thread while the waiting thread is blocked by the
// wait, and the waiter reports the result of the completed eval.
TEST_F(EvalWaiterLayerTest, WaitCompletesEvalFromAnotherThread)
{
    bool evalRunningInSetup = false;
    std::thread notifier;
    const auto setupEval = [&](ICorDebugEval * /*pEval*/) -> HRESULT
    {
        evalRunningInSetup = EvalWaiter::IsEvalRunning();
        notifier = std::thread([this] { EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval); });
        return S_OK;
    };

    ToRelease<ICorDebugValue> trResult;
    const HRESULT waitResult = EvalWaiter::WaitEvalResult(&m_thread, &trResult, setupEval);

    // The notifier thread is created by the eval setup callback, so a wait that failed before the setup left no
    // thread to join.
    if (notifier.joinable())
    {
        notifier.join();
    }

    ASSERT_EQ(waitResult, S_OK);
    EXPECT_TRUE(evalRunningInSetup);
    EXPECT_EQ(trResult.GetPtr(), m_resultValue.AsValue());
    EXPECT_EQ(m_resultValue.m_refCount, 2U);
    EXPECT_FALSE(EvalWaiter::IsEvalRunning());
    ExpectThreadStates(1, 1);

    trResult.Free();
    EXPECT_EQ(m_resultValue.m_refCount, 1U);
}

// The eval completion callback of a thread that is not the evaluating thread is ignored, and the eval stays running
// until the callback of the evaluating thread arrives.
TEST_F(EvalWaiterLayerTest, WaitIgnoresNotificationOfOtherThread)
{
    bool evalRunningAfterOtherThreadNotification = false;
    m_process.continueHook = [this, &evalRunningAfterOtherThreadNotification]
    {
        EvalWaiter::NotifyEvalComplete(&m_firstOtherThread, &m_eval);
        evalRunningAfterOtherThreadNotification = EvalWaiter::IsEvalRunning();
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
    };

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);
    EXPECT_TRUE(evalRunningAfterOtherThreadNotification);
    EXPECT_EQ(m_eval.getResultCalls, 1U);
}

// An eval completion callback that runs before the eval starts is ignored, and the result of the next eval is
// reported as usual.
TEST_F(EvalWaiterLayerTest, WaitIgnoresNotificationWithoutRunningEval)
{
    EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
    EvalWaiter::NotifyEvalComplete(nullptr, nullptr);
    CompleteEvalOnContinue();

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);
    EXPECT_EQ(m_eval.getResultCalls, 1U);
}

// An eval completion callback of a thread that reports no ID is ignored.
TEST_F(EvalWaiterLayerTest, WaitIgnoresNotificationWithoutThreadId)
{
    m_firstOtherThread.getIDResult = E_FAIL;
    m_process.continueHook = [this]
    {
        EvalWaiter::NotifyEvalComplete(&m_firstOtherThread, &m_eval);
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
    };

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);
    EXPECT_EQ(m_eval.getResultCalls, 1U);
}

// A repeated eval completion callback of the evaluating thread is ignored, so the result of the eval is read once.
TEST_F(EvalWaiterLayerTest, WaitIgnoresRepeatedNotification)
{
    m_process.continueHook = [this]
    {
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
    };

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);
    EXPECT_EQ(m_eval.getResultCalls, 1U);
}

// The exit of the evaluating thread releases the wait with a failure without reading the result of the eval.
TEST_F(EvalWaiterLayerTest, WaitReportsThreadExit)
{
    m_process.continueHook = [this]
    {
        EvalWaiter::NotifyEvalComplete(&m_thread, nullptr);
    };

    ICorDebugValue *pResult = m_resultValue.AsValue();
    EXPECT_EQ(WaitEval(&pResult), E_FAIL);
    EXPECT_EQ(pResult, m_resultValue.AsValue());
    EXPECT_EQ(m_eval.getResultCalls, 0U);
    EXPECT_EQ(m_resultValue.m_refCount, 1U);
    ExpectThreadStates(1, 1);
    EXPECT_FALSE(EvalWaiter::IsEvalRunning());
}

// The exit of the process during the eval releases the wait with a failure without reading the result of the eval.
TEST_F(EvalWaiterLayerTest, WaitReportsProcessExit)
{
    m_process.continueHook = []
    {
        EvalWaiter::NotifyEvalComplete(nullptr, nullptr);
    };

    ICorDebugValue *pResult = m_resultValue.AsValue();
    EXPECT_EQ(WaitEval(&pResult), E_FAIL);
    EXPECT_EQ(pResult, m_resultValue.AsValue());
    EXPECT_EQ(m_eval.getResultCalls, 0U);
    ExpectThreadStates(1, 1);
    EXPECT_FALSE(EvalWaiter::IsEvalRunning());
}

// The exit of the process after the eval completed does not drop the result that the completed eval reported, so
// the wait reports the result as usual.
TEST_F(EvalWaiterLayerTest, WaitKeepsResultWhenProcessExitsAfterCompletion)
{
    m_process.continueHook = [this]
    {
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
        EvalWaiter::NotifyEvalComplete(nullptr, nullptr);
    };

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);
    EXPECT_EQ(trResult.GetPtr(), m_resultValue.AsValue());
    EXPECT_EQ(m_eval.getResultCalls, 1U);
    EXPECT_EQ(m_resultValue.m_refCount, 2U);
}

// -----------------------------------------------------------------------------
// Thread debug state
// -----------------------------------------------------------------------------

// Only one eval runs at a time, so the waiter suspends the threads that are not used for the eval before the eval
// and resumes them after the eval, and leaves the evaluating thread untouched.
TEST_F(EvalWaiterLayerTest, WaitSuspendsAndResumesOtherThreads)
{
    CompleteEvalOnContinue();

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);

    EXPECT_EQ(m_process.enumerateThreadsCalls, 2U);
    ExpectThreadStates(1, 1);
}

// The waiter walks the thread enumeration until the enumeration reports that no thread is left, for both changes of
// the thread state.
TEST_F(EvalWaiterLayerTest, WaitWalksAllThreadsOfProcess)
{
    CompleteEvalOnContinue();

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);

    // The three threads of the process and the end of the enumeration, for the suspension and for the resumption.
    EXPECT_EQ(m_process.threadEnum.nextCalls, 8U);
}

// A failed thread enumeration does not fail the eval, since the eval can still run on the evaluating thread.
TEST_F(EvalWaiterLayerTest, WaitReportsThreadEnumerationFailure)
{
    m_process.enumerateThreadsResult = E_FAIL;
    CompleteEvalOnContinue();

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);

    EXPECT_EQ(m_process.enumerateThreadsCalls, 2U);
    ExpectThreadStates(0, 0);
}

// A failed debug state request does not stop the waiter from changing the state of the other threads and does not
// fail the eval.
TEST_F(EvalWaiterLayerTest, WaitReportsThreadStateFailure)
{
    m_firstOtherThread.setDebugStateResult = E_FAIL;
    CompleteEvalOnContinue();

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);

    ExpectThreadStates(1, 1);
}

// A thread that reports no ID cannot be matched with the evaluating thread, so the waiter skips the thread.
TEST_F(EvalWaiterLayerTest, WaitSkipsThreadWithoutId)
{
    m_firstOtherThread.getIDResult = E_FAIL;
    CompleteEvalOnContinue();

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);

    EXPECT_TRUE(m_thread.debugStates.empty());
    EXPECT_TRUE(m_firstOtherThread.debugStates.empty());
    EXPECT_EQ(m_secondOtherThread.debugStates, std::vector<CorDebugThreadState>({THREAD_SUSPEND, THREAD_RUN}));
}

// A process without threads has no thread to suspend or resume, and the eval still runs.
TEST_F(EvalWaiterLayerTest, WaitWithoutOtherThreads)
{
    m_process.threads.clear();
    CompleteEvalOnContinue();

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);

    EXPECT_EQ(m_process.enumerateThreadsCalls, 2U);
    EXPECT_TRUE(m_thread.debugStates.empty());
    EXPECT_TRUE(m_process.threadEnum.sourceThreads.empty());
}

// -----------------------------------------------------------------------------
// Eval timeouts
// -----------------------------------------------------------------------------

// An eval that does not complete in time is aborted, and the aborted eval is reported to the caller as a timeout
// without a result value.
TEST_F(EvalWaiterLayerTest, WaitAbortsEvalOnTimeout)
{
    UseShortEvalTimeouts();
    m_eval.abortHook = [this]
    {
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
    };
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;

    ICorDebugValue *pResult = m_resultValue.AsValue();
    EXPECT_EQ(WaitEval(&pResult), COR_E_TIMEOUT);
    EXPECT_EQ(pResult, nullptr);
    EXPECT_EQ(m_process.stopCalls, 1U);
    EXPECT_EQ(m_process.continueCalls, 2U);
    EXPECT_EQ(m_eval.abortCalls, 1U);
    EXPECT_EQ(m_eval.rudeAbortCalls, 0U);
    EXPECT_EQ(m_eval.getResultCalls, 1U);
    ExpectThreadStates(1, 2);
    EXPECT_FALSE(EvalWaiter::IsEvalRunning());
}

// An eval whose abort request fails is aborted rudely.
TEST_F(EvalWaiterLayerTest, WaitRudeAbortsEvalOnTimeout)
{
    UseShortEvalTimeouts();
    m_eval.abortResult = E_FAIL;
    m_eval.rudeAbortHook = [this]
    {
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
    };
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), COR_E_TIMEOUT);
    EXPECT_EQ(m_eval.abortCalls, 1U);
    EXPECT_EQ(m_eval.rudeAbortCalls, 1U);
    ExpectThreadStates(1, 2);
}

// An eval that cannot be aborted completes when the process runs again, and the waiter reports a timeout even
// though the completed eval reported a result value.
TEST_F(EvalWaiterLayerTest, WaitReportsTimeoutWhenAbortIsUnavailable)
{
    UseShortEvalTimeouts();
    m_eval.abortResult = E_FAIL;
    m_eval.supportEval2 = false;

    // The first continue request runs the eval, the second one runs the process again after the failed abort.
    size_t continueCalls = 0;
    m_process.continueHook = [this, &continueCalls]
    {
        ++continueCalls;
        if (continueCalls == 2)
        {
            EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
        }
    };

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), COR_E_TIMEOUT);
    EXPECT_EQ(trResult.GetPtr(), m_resultValue.AsValue());
    EXPECT_EQ(m_eval.abortCalls, 1U);
    EXPECT_EQ(m_eval.rudeAbortCalls, 0U);
    EXPECT_EQ(m_process.stopCalls, 1U);
    EXPECT_EQ(m_process.continueCalls, 2U);
    ExpectThreadStates(1, 2);
}

// An eval that cannot be aborted in time leaves the debuggee in an inconsistent state, which the waiter reports as
// an unexpected error.
TEST_F(EvalWaiterLayerTest, WaitReportsFatalErrorWhenAbortTimesOut)
{
    UseShortEvalTimeouts();

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), E_UNEXPECTED);
    EXPECT_EQ(trResult.GetPtr(), nullptr);
    EXPECT_EQ(m_process.stopCalls, 2U);
    EXPECT_EQ(m_process.continueCalls, 2U);
    EXPECT_EQ(m_eval.abortCalls, 1U);
    ExpectThreadStates(1, 2);
    EXPECT_FALSE(EvalWaiter::IsEvalRunning());

    // The state of the dropped eval is cleaned up, so the next eval runs as usual.
    CompleteEvalOnContinue();
    ASSERT_EQ(WaitEval(&trResult), S_OK);
    EXPECT_EQ(trResult.GetPtr(), m_resultValue.AsValue());
}

// An eval whose abort and rude abort requests both fail is dropped after the abort timeout, and the waiter reports
// the dropped eval as an unexpected error.
TEST_F(EvalWaiterLayerTest, WaitReportsFatalErrorWhenRudeAbortFails)
{
    UseShortEvalTimeouts();
    m_eval.abortResult = E_FAIL;
    m_eval.rudeAbortResult = E_FAIL;

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), E_UNEXPECTED);
    EXPECT_EQ(trResult.GetPtr(), nullptr);
    EXPECT_EQ(m_eval.abortCalls, 1U);
    EXPECT_EQ(m_eval.rudeAbortCalls, 1U);
    EXPECT_EQ(m_eval.getResultCalls, 0U);
    EXPECT_EQ(m_process.stopCalls, 2U);
    EXPECT_EQ(m_process.continueCalls, 2U);
    ExpectThreadStates(1, 2);
    EXPECT_FALSE(EvalWaiter::IsEvalRunning());
}

// The completion of an eval that the waiter dropped arrives after the waiter started the next eval of the thread,
// and the late completion of the dropped eval must not complete the running eval with the result of the dropped
// eval.
TEST_F(EvalWaiterLayerTest, WaitIgnoresNotificationOfDroppedEval)
{
    UseShortEvalTimeouts();

    // The abort of the eval never completes, so the waiter drops the eval with a fatal error.
    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), E_UNEXPECTED);
    EXPECT_EQ(m_eval.getResultCalls, 0U);

    // The next eval of the thread runs on another eval object, and the runtime reports the completion of the
    // dropped eval before the completion of the eval that runs now.
    m_thread.pEval = &m_nextEval;
    m_nextEval.pResultValue = m_resultValue.AsValue();
    m_eval.getResultResult = E_FAIL;
    m_process.continueHook = [this]
    {
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_nextEval);
    };

    ASSERT_EQ(WaitEval(&trResult), S_OK);
    EXPECT_EQ(trResult.GetPtr(), m_resultValue.AsValue());
    EXPECT_EQ(m_eval.getResultCalls, 0U);
    EXPECT_EQ(m_nextEval.getResultCalls, 1U);
    EXPECT_FALSE(EvalWaiter::IsEvalRunning());
}

// -----------------------------------------------------------------------------
// Cancellation
// -----------------------------------------------------------------------------

// The cancellation aborts the running eval, and the aborted eval is reported to the caller as a canceled operation.
TEST_F(EvalWaiterLayerTest, CancelAbortsRunningEval)
{
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;
    CancelEvalOnContinue();

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), COR_E_OPERATIONCANCELED);
    EXPECT_EQ(trResult.GetPtr(), nullptr);
    EXPECT_EQ(m_eval.abortCalls, 1U);
    EXPECT_EQ(m_eval.rudeAbortCalls, 0U);
    EXPECT_EQ(m_process.stopCalls, 0U);
    EXPECT_EQ(m_process.continueCalls, 1U);
    EXPECT_EQ(m_eval.getResultCalls, 1U);
    EXPECT_FALSE(EvalWaiter::IsEvalRunning());
}

// A cancellation without a running eval is ignored, so the next eval is not reported as canceled.
TEST_F(EvalWaiterLayerTest, CancelWithoutRunningEvalIsIgnored)
{
    EvalWaiter::CancelEvalRunning();
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;
    CompleteEvalOnContinue();

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), COR_E_TIMEOUT);
    EXPECT_EQ(m_eval.abortCalls, 0U);
}

// The cancellation aborts the eval rudely when the abort request fails.
TEST_F(EvalWaiterLayerTest, CancelRudeAbortsEval)
{
    m_eval.abortResult = E_FAIL;
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;
    CancelEvalOnContinue();

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), COR_E_OPERATIONCANCELED);
    EXPECT_EQ(m_eval.abortCalls, 1U);
    EXPECT_EQ(m_eval.rudeAbortCalls, 1U);
}

// The eval is canceled only when the eval could be aborted, so a failed rude abort leaves the eval uncanceled and
// the caller gets a timeout.
TEST_F(EvalWaiterLayerTest, CancelIsIgnoredWhenAbortFails)
{
    m_eval.abortResult = E_FAIL;
    m_eval.rudeAbortResult = E_FAIL;
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;
    CancelEvalOnContinue();

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), COR_E_TIMEOUT);
    EXPECT_EQ(m_eval.abortCalls, 1U);
    EXPECT_EQ(m_eval.rudeAbortCalls, 1U);
}

// An eval without the interface that aborts the eval rudely cannot be canceled when the abort request fails.
TEST_F(EvalWaiterLayerTest, CancelIsIgnoredWithoutEval2Interface)
{
    m_eval.abortResult = E_FAIL;
    m_eval.supportEval2 = false;
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;
    CancelEvalOnContinue();

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), COR_E_TIMEOUT);
    EXPECT_EQ(m_eval.abortCalls, 1U);
    EXPECT_EQ(m_eval.rudeAbortCalls, 0U);
}

// The cancellation of an eval does not mark the next eval as canceled, so the next eval that the runtime aborts is
// reported as a timeout.
TEST_F(EvalWaiterLayerTest, CancelIsResetForNextEval)
{
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;
    CancelEvalOnContinue();

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), COR_E_OPERATIONCANCELED);

    CompleteEvalOnContinue();
    ASSERT_EQ(WaitEval(&trResult), COR_E_TIMEOUT);
    EXPECT_EQ(m_eval.getResultCalls, 2U);
}

// -----------------------------------------------------------------------------
// Cross thread dependency notifications
// -----------------------------------------------------------------------------

// A custom notification without a running eval is ignored.
TEST_F(EvalWaiterLayerTest, CustomNotificationWithoutEvalIsIgnored)
{
    EXPECT_EQ(EvalWaiter::ManagedCallbackCustomNotification(&m_thread), S_OK);
    EXPECT_EQ(m_eval.abortCalls, 0U);
}

// A custom notification of a thread that is not the evaluating thread is ignored, so the eval is not aborted and
// the caller gets a timeout instead of the cross thread dependency error.
TEST_F(EvalWaiterLayerTest, CustomNotificationOfOtherThreadIsIgnored)
{
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;
    HRESULT notificationResult = E_FAIL;
    m_process.continueHook = [this, &notificationResult]
    {
        notificationResult = EvalWaiter::ManagedCallbackCustomNotification(&m_firstOtherThread);
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
    };

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), COR_E_TIMEOUT);
    EXPECT_EQ(notificationResult, S_OK);
    EXPECT_EQ(m_eval.abortCalls, 0U);
}

// A custom notification of a thread that reports no ID is ignored.
TEST_F(EvalWaiterLayerTest, CustomNotificationWithoutThreadIdIsIgnored)
{
    m_firstOtherThread.getIDResult = E_FAIL;
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;
    HRESULT notificationResult = E_FAIL;
    m_process.continueHook = [this, &notificationResult]
    {
        notificationResult = EvalWaiter::ManagedCallbackCustomNotification(&m_firstOtherThread);
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
    };

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), COR_E_TIMEOUT);
    EXPECT_EQ(notificationResult, S_OK);
    EXPECT_EQ(m_eval.abortCalls, 0U);
}

// The custom notification of the evaluating thread aborts the eval, and the caller gets the error of a cross
// thread dependency instead of a timeout.
TEST_F(EvalWaiterLayerTest, CustomNotificationAbortsEval)
{
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;
    HRESULT notificationResult = E_FAIL;
    m_process.continueHook = [this, &notificationResult]
    {
        notificationResult = EvalWaiter::ManagedCallbackCustomNotification(&m_thread);
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
    };

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), CORDBG_E_CANT_CALL_ON_THIS_THREAD);
    EXPECT_EQ(notificationResult, S_OK);
    EXPECT_EQ(m_eval.abortCalls, 1U);
    EXPECT_EQ(m_eval.rudeAbortCalls, 0U);
    EXPECT_EQ(m_process.stopCalls, 0U);
}

// A custom notification and a cancellation of the same eval report the cross thread dependency, which is the more
// specific reason for the aborted eval.
TEST_F(EvalWaiterLayerTest, CustomNotificationPrecedesCancellation)
{
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;
    m_process.continueHook = [this]
    {
        EvalWaiter::ManagedCallbackCustomNotification(&m_thread);
        EvalWaiter::CancelEvalRunning();
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
    };

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), CORDBG_E_CANT_CALL_ON_THIS_THREAD);
    EXPECT_EQ(m_eval.abortCalls, 2U);
    EXPECT_EQ(m_eval.rudeAbortCalls, 0U);
}

// The custom notification aborts the eval rudely when the abort request fails.
TEST_F(EvalWaiterLayerTest, CustomNotificationRudeAbortsEval)
{
    m_eval.abortResult = E_FAIL;
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;
    HRESULT notificationResult = E_FAIL;
    m_process.continueHook = [this, &notificationResult]
    {
        notificationResult = EvalWaiter::ManagedCallbackCustomNotification(&m_thread);
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
    };

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), CORDBG_E_CANT_CALL_ON_THIS_THREAD);
    EXPECT_EQ(notificationResult, S_OK);
    EXPECT_EQ(m_eval.abortCalls, 1U);
    EXPECT_EQ(m_eval.rudeAbortCalls, 1U);
}

// A custom notification that cannot abort the eval reports the failure, and the eval keeps running until it
// completes as usual.
TEST_F(EvalWaiterLayerTest, CustomNotificationReportsAbortFailure)
{
    m_eval.abortResult = E_FAIL;
    m_eval.supportEval2 = false;
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;
    HRESULT notificationResult = S_OK;
    m_process.continueHook = [this, &notificationResult]
    {
        notificationResult = EvalWaiter::ManagedCallbackCustomNotification(&m_thread);
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
    };

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), COR_E_TIMEOUT);
    EXPECT_EQ(notificationResult, E_NOINTERFACE);
    EXPECT_EQ(m_eval.abortCalls, 1U);
    EXPECT_EQ(m_eval.rudeAbortCalls, 0U);
}

// A custom notification whose rude abort fails reports the failure of the rude abort.
TEST_F(EvalWaiterLayerTest, CustomNotificationReportsRudeAbortFailure)
{
    m_eval.abortResult = E_FAIL;
    m_eval.rudeAbortResult = E_FAIL;
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;
    HRESULT notificationResult = S_OK;
    m_process.continueHook = [this, &notificationResult]
    {
        notificationResult = EvalWaiter::ManagedCallbackCustomNotification(&m_thread);
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
    };

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(WaitEval(&trResult), COR_E_TIMEOUT);
    EXPECT_EQ(notificationResult, E_FAIL);
    EXPECT_EQ(m_eval.abortCalls, 1U);
    EXPECT_EQ(m_eval.rudeAbortCalls, 1U);
}

// The cross thread dependency of an eval does not mark the next eval, so the next eval that the runtime aborts is
// reported as a timeout.
TEST_F(EvalWaiterLayerTest, CustomNotificationIsResetForNextEval)
{
    m_eval.getResultResult = CORDBG_S_FUNC_EVAL_ABORTED;
    m_eval.pResultValue = nullptr;
    HRESULT notificationResult = E_FAIL;
    m_process.continueHook = [this, &notificationResult]
    {
        notificationResult = EvalWaiter::ManagedCallbackCustomNotification(&m_thread);
        EvalWaiter::NotifyEvalComplete(&m_thread, &m_eval);
    };

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), CORDBG_E_CANT_CALL_ON_THIS_THREAD);
    EXPECT_EQ(notificationResult, S_OK);

    CompleteEvalOnContinue();
    ASSERT_EQ(WaitEval(&trResult), COR_E_TIMEOUT);
    EXPECT_EQ(m_eval.getResultCalls, 2U);
}

// -----------------------------------------------------------------------------
// Cross thread dependency notification class
// -----------------------------------------------------------------------------

// A module without metadata has no notification class to resolve, so the lookup fails without a type lookup.
TEST_F(EvalWaiterLayerTest, SetupNotificationClassFailsWithoutMetadata)
{
    m_module.getMetaDataInterfaceResult = E_FAIL;

    EXPECT_EQ(EvalWaiter::SetupCrossThreadDependencyNotificationClass(&m_module), E_FAIL);
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
    EXPECT_TRUE(m_metaDataImport.findTypeDefByNameRequests.empty());
    EXPECT_TRUE(m_module.classFromTokenRequests.empty());
}

// The notification type is nested inside the declaring type, so the lookup starts at the top level of the module
// with the name of the declaring type, and the lookup fails when the metadata declares no such type.
TEST_F(EvalWaiterLayerTest, SetupNotificationClassFailsWithoutDeclaringType)
{
    EXPECT_EQ(EvalWaiter::SetupCrossThreadDependencyNotificationClass(&m_module), E_FAIL);

    ASSERT_EQ(m_metaDataImport.findTypeDefByNameRequests.size(), 1U);
    const FakeMetaDataImport::FindTypeDefByNameRequest &request = m_metaDataImport.findTypeDefByNameRequests.at(0);
    EXPECT_EQ(request.name, WSTRING(pNotificationParentTypeName));
    EXPECT_EQ(request.enclosingType, mdTypeDefNil);
    EXPECT_TRUE(m_module.classFromTokenRequests.empty());
}

// The notification type is looked up inside the declaring type, so a notification type that the metadata does not
// declare fails the lookup without a class request.
TEST_F(EvalWaiterLayerTest, SetupNotificationClassSearchesDeclaringType)
{
    const mdTypeDef declaringTypeToken = m_metaDataImport.AddNamedTypeDef(pNotificationParentTypeName, mdTypeDefNil);

    EXPECT_EQ(EvalWaiter::SetupCrossThreadDependencyNotificationClass(&m_module), E_FAIL);

    ASSERT_EQ(m_metaDataImport.findTypeDefByNameRequests.size(), 2U);
    const FakeMetaDataImport::FindTypeDefByNameRequest &request = m_metaDataImport.findTypeDefByNameRequests.at(1);
    EXPECT_EQ(request.name, WSTRING(pNotificationTypeName));
    EXPECT_EQ(request.enclosingType, declaringTypeToken);
    EXPECT_TRUE(m_module.classFromTokenRequests.empty());
}

// A failed type lookup resolves no class, so the custom notification is not enabled for the eval.
TEST_F(EvalWaiterLayerTest, SetupNotificationClassReportsTypeLookupFailure)
{
    m_metaDataImport.findTypeDefByNameResult = E_FAIL;

    EXPECT_EQ(EvalWaiter::SetupCrossThreadDependencyNotificationClass(&m_module), E_FAIL);
    EXPECT_EQ(m_metaDataImport.findTypeDefByNameRequests.size(), 1U);

    CompleteEvalOnContinue();
    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);

    EXPECT_EQ(m_process.process3QueryInterfaceCalls, 0U);
}

// The class of the notification type cannot be read, so the lookup reports the failure of the class request.
TEST_F(EvalWaiterLayerTest, SetupNotificationClassReportsClassFailure)
{
    const mdTypeDef declaringTypeToken = m_metaDataImport.AddNamedTypeDef(pNotificationParentTypeName, mdTypeDefNil);
    const mdTypeDef notificationTypeToken = m_metaDataImport.AddNamedTypeDef(pNotificationTypeName, declaringTypeToken);
    m_module.getClassFromTokenResult = E_FAIL;

    EXPECT_EQ(EvalWaiter::SetupCrossThreadDependencyNotificationClass(&m_module), E_FAIL);
    ASSERT_EQ(m_module.classFromTokenRequests.size(), 1U);
    EXPECT_EQ(m_module.classFromTokenRequests.at(0), notificationTypeToken);
}

// The waiter keeps the class of the notification type, enables the custom notification of the process with that
// class for the eval and disables the notification afterwards.
TEST_F(EvalWaiterLayerTest, SetupNotificationClassEnablesCustomNotification)
{
    const mdTypeDef declaringTypeToken = m_metaDataImport.AddNamedTypeDef(pNotificationParentTypeName, mdTypeDefNil);
    const mdTypeDef notificationTypeToken = m_metaDataImport.AddNamedTypeDef(pNotificationTypeName, declaringTypeToken);

    ASSERT_EQ(EvalWaiter::SetupCrossThreadDependencyNotificationClass(&m_module), S_OK);
    ASSERT_EQ(m_module.classFromTokenRequests.size(), 1U);
    EXPECT_EQ(m_module.classFromTokenRequests.at(0), notificationTypeToken);
    EXPECT_EQ(m_class.m_refCount, 2U);

    CompleteEvalOnContinue();
    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);

    EXPECT_EQ(m_process.process3QueryInterfaceCalls, 2U);
    ASSERT_EQ(m_process.customNotificationRequests.size(), 2U);
    EXPECT_EQ(m_process.customNotificationRequests.at(0).pClass, &m_class);
    EXPECT_TRUE(m_process.customNotificationRequests.at(0).enable);
    EXPECT_EQ(m_process.customNotificationRequests.at(1).pClass, &m_class);
    EXPECT_FALSE(m_process.customNotificationRequests.at(1).enable);
}

// The setup replaces the notification class of a previous module and releases the class that is replaced.
TEST_F(EvalWaiterLayerTest, SetupNotificationClassReplacesPreviousClass)
{
    const mdTypeDef declaringTypeToken = m_metaDataImport.AddNamedTypeDef(pNotificationParentTypeName, mdTypeDefNil);
    m_metaDataImport.AddNamedTypeDef(pNotificationTypeName, declaringTypeToken);

    ASSERT_EQ(EvalWaiter::SetupCrossThreadDependencyNotificationClass(&m_module), S_OK);
    ASSERT_EQ(m_class.m_refCount, 2U);

    m_module.pClass = &m_otherClass;
    ASSERT_EQ(EvalWaiter::SetupCrossThreadDependencyNotificationClass(&m_module), S_OK);

    EXPECT_EQ(m_class.m_refCount, 1U);
    EXPECT_EQ(m_otherClass.m_refCount, 2U);

    EvalWaiter::Cleanup();
    EXPECT_EQ(m_otherClass.m_refCount, 1U);
}

// The cleanup of the debug session releases the notification class, so the custom notification is not enabled for
// the later evals.
TEST_F(EvalWaiterLayerTest, CleanupReleasesNotificationClass)
{
    const mdTypeDef declaringTypeToken = m_metaDataImport.AddNamedTypeDef(pNotificationParentTypeName, mdTypeDefNil);
    m_metaDataImport.AddNamedTypeDef(pNotificationTypeName, declaringTypeToken);

    ASSERT_EQ(EvalWaiter::SetupCrossThreadDependencyNotificationClass(&m_module), S_OK);
    ASSERT_EQ(m_class.m_refCount, 2U);

    EvalWaiter::Cleanup();
    EXPECT_EQ(m_class.m_refCount, 1U);

    CompleteEvalOnContinue();
    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);

    EXPECT_EQ(m_process.process3QueryInterfaceCalls, 0U);
}

// A process without the interface that enables the custom notification still runs the eval, and the waiter ignores
// the failed interface request.
TEST_F(EvalWaiterLayerTest, WaitIgnoresMissingCustomNotificationInterface)
{
    const mdTypeDef declaringTypeToken = m_metaDataImport.AddNamedTypeDef(pNotificationParentTypeName, mdTypeDefNil);
    m_metaDataImport.AddNamedTypeDef(pNotificationTypeName, declaringTypeToken);
    ASSERT_EQ(EvalWaiter::SetupCrossThreadDependencyNotificationClass(&m_module), S_OK);

    m_process.supportProcess3 = false;
    CompleteEvalOnContinue();

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);

    EXPECT_EQ(m_process.process3QueryInterfaceCalls, 2U);
    EXPECT_TRUE(m_process.customNotificationRequests.empty());
}

// A failed custom notification request still runs the eval, and the waiter requests the notification for both the
// start and the end of the eval.
TEST_F(EvalWaiterLayerTest, WaitIgnoresCustomNotificationFailure)
{
    const mdTypeDef declaringTypeToken = m_metaDataImport.AddNamedTypeDef(pNotificationParentTypeName, mdTypeDefNil);
    m_metaDataImport.AddNamedTypeDef(pNotificationTypeName, declaringTypeToken);
    ASSERT_EQ(EvalWaiter::SetupCrossThreadDependencyNotificationClass(&m_module), S_OK);

    m_process.setEnableCustomNotificationResult = E_FAIL;
    CompleteEvalOnContinue();

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);

    EXPECT_EQ(m_process.customNotificationRequests.size(), 2U);
}

// -----------------------------------------------------------------------------
// Cleanup of the eval waiter
// -----------------------------------------------------------------------------

// The cleanup drops the eval of the debug session, so a thread that waits for the eval is released with a failure
// instead of waiting for the timeout.
TEST_F(EvalWaiterLayerTest, CleanupReleasesWaitingEval)
{
    std::promise<void> evalStarted;
    const std::future<void> evalStartedFuture = evalStarted.get_future();
    HRESULT waitResult = S_OK;
    std::thread waiter([&]
    {
        waitResult = EvalWaiter::WaitEvalResult(&m_thread, nullptr, [&](ICorDebugEval * /*pEval*/) -> HRESULT
        {
            evalStarted.set_value();
            return S_OK;
        });
    });

    evalStartedFuture.wait();
    EvalWaiter::Cleanup();
    waiter.join();

    EXPECT_EQ(waitResult, E_FAIL);
    EXPECT_FALSE(EvalWaiter::IsEvalRunning());
}

// The cleanup leaves the waiter ready for the next debug session, so the eval of the next session runs as usual.
TEST_F(EvalWaiterLayerTest, CleanupAllowsNextEval)
{
    CompleteEvalOnContinue();
    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(WaitEval(&trResult), S_OK);
    trResult.Free();

    EvalWaiter::Cleanup();

    ASSERT_EQ(WaitEval(&trResult), S_OK);
    EXPECT_EQ(trResult.GetPtr(), m_resultValue.AsValue());
}

} // unnamed namespace
