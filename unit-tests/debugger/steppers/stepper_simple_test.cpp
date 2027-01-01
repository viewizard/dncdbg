// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Simple stepper (src/debugger/steppers/stepper_simple.cpp): the setup of the stepping request of a thread, the
// breakpoint callback that checks whether the pending step has finished, the step complete callback, the
// deactivation of the steppers of the process and the cleanup of the simple stepper state.
//
// The simple stepper works with the managed debugging API (the stepper of the thread, the stepper enumeration of the
// application domain and the domain enumeration of the process) and reads the layers below it: the thread ID of the
// step owner comes from the threads layer and the IL range of the statement at the instruction pointer comes from the
// debug info layer. The threads layer and the debug info layer are doubled by stepper_simple_test_stub.cpp, which
// records the requests in StepperSimpleStub (see stepper_simple_test_util.h), and the debuggee is served by the fakes
// of the utility header.
//
// The simple stepper keeps its state in a process-wide variable, so the fixture releases the state before and after
// every test, and the doubles of the tests start in their default state.

#include "debugger/steppers/stepper_simple.h"
#include "unit-tests/debugger/steppers/stepper_simple_test_util.h"
#include "utils/hresult.h"
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <vector>

namespace
{

namespace SimpleStepper = DNCDbg::SimpleStepper;

using DNCDbg::S_IGNORE;
using DNCDbg::StepType;

using StepperSimpleTestUtil::FakeAppDomain;
using StepperSimpleTestUtil::FakeProcess;
using StepperSimpleTestUtil::FakeStepper;
using StepperSimpleTestUtil::FakeStepper2;
using StepperSimpleTestUtil::FakeThread;
using StepperSimpleTestUtil::GetStub;
using StepperSimpleTestUtil::StepperSimpleStub;

// The ID of the thread under test and of the thread that runs a parallel execution of the code under test.
constexpr DWORD testThreadId = 100;
constexpr DWORD secondThreadId = 200;

// The IL range of the statement at the instruction pointer of the thread under test.
constexpr uint32_t testStepRangeStartOffset = 12;
constexpr uint32_t testStepRangeEndOffset = 20;

// The intercept mask that the simple stepper configures: every intercept except the security and the class
// initialization intercepts.
constexpr uint32_t excludedInterceptMask =
    static_cast<uint32_t>(INTERCEPT_SECURITY) | static_cast<uint32_t>(INTERCEPT_CLASS_INIT);
constexpr uint32_t expectedInterceptMask = static_cast<uint32_t>(INTERCEPT_ALL) & ~excludedInterceptMask;

// The fixture of the simple stepper tests. The fixture builds the debuggee of the stepping thread: the thread with
// its stepper and the stepper with its Just My Code interface, and the application domain that serves the stepper
// enumeration of the thread. The step range of the thread is the IL range of the statement under test, so every
// test starts with a thread that steps over the configured IL range.
class StepperSimpleTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = StepperSimpleStub{};
        SimpleStepper::Cleanup();

        m_thread.threadId = testThreadId;
        m_thread.pStepper = &m_stepper;
        m_stepper.pStepper2 = &m_stepper2;

        m_secondThread.threadId = secondThreadId;
        m_secondThread.pStepper = &m_secondStepper;
        m_secondStepper.pStepper2 = &m_secondStepper2;

        m_appDomain.steppers = {&m_stepper};
        m_process.appDomains = {&m_appDomain};

        StepperSimpleStub &stub = GetStub();
        stub.stepRangeStartOffset = testStepRangeStartOffset;
        stub.stepRangeEndOffset = testStepRangeEndOffset;
    }

    void TearDown() override
    {
        SimpleStepper::Cleanup();
        GetStub() = StepperSimpleStub{};
    }

  public:

    // Requests the step setup of the thread under test.
    [[nodiscard]] HRESULT SetupStep(StepType stepType = StepType::StepOver)
    {
        return SimpleStepper::SetupStep(&m_thread, stepType);
    }

    // Requests the step setup of the given thread.
    [[nodiscard]] HRESULT SetupStep(FakeThread &thread, StepType stepType = StepType::StepOver)
    {
        return SimpleStepper::SetupStep(&thread, stepType);
    }

    // Reports a breakpoint hit of the thread under test.
    [[nodiscard]] HRESULT HitBreakpoint()
    {
        return SimpleStepper::ManagedCallbackBreakpoint(&m_appDomain, &m_thread);
    }

    // Reports a breakpoint hit of the given thread.
    [[nodiscard]] HRESULT HitBreakpoint(FakeThread &thread)
    {
        return SimpleStepper::ManagedCallbackBreakpoint(&m_appDomain, &thread);
    }

    // Reports a breakpoint hit of the thread under test and checks that the breakpoint belongs to the pending step:
    // the simple stepper enumerates the steppers of the application domain for the hit.
    void ExpectPendingStepBreakpointHit()
    {
        const size_t enumerateSteppersCalls = m_appDomain.enumerateSteppersCalls;
        EXPECT_EQ(HitBreakpoint(), S_OK);
        EXPECT_EQ(m_appDomain.enumerateSteppersCalls, enumerateSteppersCalls + 1);
    }

    // Reports a breakpoint hit of the thread under test and checks that the simple stepper is disarmed: a disarmed
    // simple stepper handles the breakpoint hit without any request to the thread or to the application domain.
    void ExpectDisarmedBreakpointHit()
    {
        const size_t getIdCalls = m_thread.getIdCalls;
        const size_t enumerateSteppersCalls = m_appDomain.enumerateSteppersCalls;
        EXPECT_EQ(HitBreakpoint(), S_OK);
        EXPECT_EQ(m_thread.getIdCalls, getIdCalls);
        EXPECT_EQ(m_appDomain.enumerateSteppersCalls, enumerateSteppersCalls);
    }

    // The thread under test and the thread that runs a parallel execution of the code under test.
    FakeThread m_thread;
    FakeThread m_secondThread;

    // The steppers of the threads, with their Just My Code interfaces, and the stepper of the second application
    // domain that DisableAll() deactivates.
    FakeStepper m_stepper;
    FakeStepper2 m_stepper2;
    FakeStepper m_secondStepper;
    FakeStepper2 m_secondStepper2;
    FakeStepper m_thirdStepper;

    // The application domain of the threads under test, the second application domain of DisableAll(), and the
    // process with the application domains that DisableAll() enumerates.
    FakeAppDomain m_appDomain;
    FakeAppDomain m_secondAppDomain;
    FakeProcess m_process;
};

} // unnamed namespace

// -----------------------------------------------------------------------------
// SetupStep() - the stepper configuration
// -----------------------------------------------------------------------------

TEST_F(StepperSimpleTest, ConfiguresStepperForStepRange)
{
    ASSERT_EQ(SetupStep(StepType::StepOver), S_OK);

    EXPECT_EQ(m_thread.createStepperCalls, 1U);
    ASSERT_EQ(m_stepper.interceptMasks.size(), 1U);
    EXPECT_EQ(static_cast<uint32_t>(m_stepper.interceptMasks.at(0)), expectedInterceptMask);
    ASSERT_EQ(m_stepper.unmappedStopMasks.size(), 1U);
    EXPECT_EQ(m_stepper.unmappedStopMasks.at(0), STOP_NONE);

    // The Just My Code interface is released right after the stepper is configured, so only the reference of the
    // test keeps the interface alive.
    EXPECT_EQ(m_stepper2.jmcRequests, (std::vector<BOOL>{TRUE}));
    EXPECT_EQ(m_stepper2.m_refCount, 1U);

    // The stepper of the step is released as soon as the step is armed.
    EXPECT_EQ(m_stepper.m_refCount, 1U);
}

TEST_F(StepperSimpleTest, StepsOverStepRange)
{
    ASSERT_EQ(SetupStep(StepType::StepOver), S_OK);

    ASSERT_EQ(GetStub().getStepRangeRequests.size(), 1U);
    EXPECT_EQ(GetStub().getStepRangeRequests.at(0), &m_thread);
    ASSERT_EQ(m_stepper.stepRangeRequests.size(), 1U);
    EXPECT_EQ(m_stepper.stepRangeRequests.at(0).bStepIn, FALSE);
    EXPECT_EQ(m_stepper.stepRangeRequests.at(0).rangeCount, 1U);
    ASSERT_EQ(m_stepper.stepRangeRequests.at(0).ranges.size(), 1U);
    EXPECT_EQ(m_stepper.stepRangeRequests.at(0).ranges.at(0).startOffset, testStepRangeStartOffset);
    EXPECT_EQ(m_stepper.stepRangeRequests.at(0).ranges.at(0).endOffset, testStepRangeEndOffset);
    EXPECT_TRUE(m_stepper.stepRequests.empty());
    EXPECT_EQ(m_stepper.stepOutCalls, 0U);
    ExpectPendingStepBreakpointHit();
}

TEST_F(StepperSimpleTest, StepsIntoStepRange)
{
    ASSERT_EQ(SetupStep(StepType::StepIn), S_OK);

    ASSERT_EQ(m_stepper.stepRangeRequests.size(), 1U);
    EXPECT_EQ(m_stepper.stepRangeRequests.at(0).bStepIn, TRUE);
    EXPECT_TRUE(m_stepper.stepRequests.empty());
    ExpectPendingStepBreakpointHit();
}

TEST_F(StepperSimpleTest, StepsOverWithoutStepRange)
{
    GetStub().getStepRangeResult = E_FAIL;

    ASSERT_EQ(SetupStep(StepType::StepOver), S_OK);

    EXPECT_EQ(GetStub().getStepRangeRequests.size(), 1U);
    EXPECT_TRUE(m_stepper.stepRangeRequests.empty());
    EXPECT_EQ(m_stepper.stepRequests, (std::vector<BOOL>{FALSE}));
    ExpectPendingStepBreakpointHit();
}

TEST_F(StepperSimpleTest, StepsIntoWithoutStepRange)
{
    GetStub().getStepRangeResult = E_FAIL;

    ASSERT_EQ(SetupStep(StepType::StepIn), S_OK);

    EXPECT_TRUE(m_stepper.stepRangeRequests.empty());
    EXPECT_EQ(m_stepper.stepRequests, (std::vector<BOOL>{TRUE}));
    ExpectPendingStepBreakpointHit();
}

TEST_F(StepperSimpleTest, StepsOverStepRangeForSucceededStepRangeRequest)
{
    // The step range lookup reports a success code that is not S_OK, so the simple stepper still steps over the
    // requested range.
    GetStub().getStepRangeResult = S_FALSE;

    ASSERT_EQ(SetupStep(StepType::StepOver), S_OK);

    ASSERT_EQ(m_stepper.stepRangeRequests.size(), 1U);
    EXPECT_TRUE(m_stepper.stepRequests.empty());
}

TEST_F(StepperSimpleTest, StepsOutOfMethod)
{
    ASSERT_EQ(SetupStep(StepType::StepOut), S_OK);

    EXPECT_EQ(m_stepper.stepOutCalls, 1U);
    EXPECT_TRUE(m_stepper.stepRequests.empty());
    EXPECT_TRUE(m_stepper.stepRangeRequests.empty());

    // The step-out does not depend on the statement at the instruction pointer, so the step range is not requested.
    EXPECT_TRUE(GetStub().getStepRangeRequests.empty());
    ExpectPendingStepBreakpointHit();
}

// -----------------------------------------------------------------------------
// SetupStep() - the step owner
// -----------------------------------------------------------------------------

TEST_F(StepperSimpleTest, PublishesStepOwnerAfterStepRangeRequest)
{
    ASSERT_EQ(SetupStep(), S_OK);

    ExpectPendingStepBreakpointHit();
}

TEST_F(StepperSimpleTest, PublishesStepOwnerAfterStepOutRequest)
{
    ASSERT_EQ(SetupStep(StepType::StepOut), S_OK);

    ExpectPendingStepBreakpointHit();
}

TEST_F(StepperSimpleTest, ArmsStepOfThreadWithoutKnownId)
{
    m_thread.getIdResult = E_FAIL;

    // The thread ID is the step owner, so the step of a thread without a known ID is armed, but a breakpoint hit
    // cannot be matched with the step.
    ASSERT_EQ(SetupStep(), S_OK);
    ASSERT_EQ(m_stepper.stepRangeRequests.size(), 1U);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, PublishesStepOwnerOfAnotherThread)
{
    ASSERT_EQ(SetupStep(), S_OK);
    ASSERT_EQ(SimpleStepper::ManagedCallbackStepComplete(), S_OK);
    ASSERT_EQ(SetupStep(m_secondThread, StepType::StepOut), S_OK);
    m_appDomain.steppers = {&m_secondStepper};

    // The step complete callback drops the step of the previous thread, so only the step of the second thread
    // matches a breakpoint hit.
    EXPECT_EQ(HitBreakpoint(), S_OK);
    EXPECT_EQ(m_appDomain.enumerateSteppersCalls, 0U);
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_OK);
    EXPECT_EQ(m_stepper.isActiveCalls, 0U);
    EXPECT_EQ(m_secondStepper.isActiveCalls, 1U);
}

TEST_F(StepperSimpleTest, ReplacesPendingStepOwnerOnRepeatedSetup)
{
    ASSERT_EQ(SetupStep(), S_OK);
    ASSERT_EQ(SetupStep(m_secondThread, StepType::StepOut), S_OK);
    m_appDomain.steppers = {&m_secondStepper};

    // The repeated step setup replaces the owner of the pending step without a step complete, so the step of the
    // thread under test no longer matches a breakpoint hit and only the step of the second thread does.
    const size_t getIdCalls = m_thread.getIdCalls;
    EXPECT_EQ(HitBreakpoint(), S_OK);
    EXPECT_EQ(m_thread.getIdCalls, getIdCalls + 1);
    EXPECT_EQ(m_appDomain.enumerateSteppersCalls, 0U);
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_OK);
    EXPECT_EQ(m_stepper.isActiveCalls, 0U);
    EXPECT_EQ(m_secondStepper.isActiveCalls, 1U);
}

TEST_F(StepperSimpleTest, KeepsPendingStepOwnerWhenStepSetupFails)
{
    ASSERT_EQ(SetupStep(), S_OK);
    m_secondThread.createStepperResult = E_FAIL;

    EXPECT_EQ(SetupStep(m_secondThread, StepType::StepOut), E_FAIL);

    // The failed step setup does not replace the owner of the pending step, so a breakpoint hit of the second thread
    // is not checked against the steppers of the application domain, and the step of the thread under test stays
    // pending.
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_OK);
    EXPECT_EQ(m_appDomain.enumerateSteppersCalls, 0U);
    ExpectPendingStepBreakpointHit();
}

// -----------------------------------------------------------------------------
// SetupStep() - the failed requests
// -----------------------------------------------------------------------------

TEST_F(StepperSimpleTest, ReportsFailureWhenStepperCreationFails)
{
    m_thread.createStepperResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    EXPECT_TRUE(m_stepper.interceptMasks.empty());
    EXPECT_TRUE(GetStub().getStepRangeRequests.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, ReportsFailureWhenInterceptMaskRequestFails)
{
    m_stepper.setInterceptMaskResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    EXPECT_EQ(m_stepper.interceptMasks.size(), 1U);
    EXPECT_TRUE(m_stepper.unmappedStopMasks.empty());
    EXPECT_TRUE(m_stepper2.jmcRequests.empty());
    EXPECT_TRUE(GetStub().getStepRangeRequests.empty());
    EXPECT_EQ(m_stepper.m_refCount, 1U);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, ReportsFailureWhenUnmappedStopMaskRequestFails)
{
    m_stepper.setUnmappedStopMaskResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    EXPECT_EQ(m_stepper.unmappedStopMasks.size(), 1U);
    EXPECT_TRUE(m_stepper2.jmcRequests.empty());
    EXPECT_TRUE(GetStub().getStepRangeRequests.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, ReportsFailureWhenStepper2InterfaceIsUnavailable)
{
    m_stepper.pStepper2 = nullptr;

    EXPECT_EQ(SetupStep(), E_NOINTERFACE);
    EXPECT_TRUE(m_stepper2.jmcRequests.empty());
    EXPECT_TRUE(GetStub().getStepRangeRequests.empty());
    EXPECT_EQ(m_stepper.m_refCount, 1U);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, ReportsFailureWhenJmcRequestFails)
{
    m_stepper2.setJmcResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    EXPECT_EQ(m_stepper2.jmcRequests.size(), 1U);

    // The Just My Code interface is released, no matter whether the request succeeded.
    EXPECT_EQ(m_stepper2.m_refCount, 1U);
    EXPECT_TRUE(GetStub().getStepRangeRequests.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, ReportsFailureWhenStepOutRequestFails)
{
    m_stepper.stepOutResult = E_FAIL;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_EQ(m_stepper.stepOutCalls, 1U);
    EXPECT_EQ(m_stepper.m_refCount, 1U);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, ReportsFailureWhenStepRangeRequestFails)
{
    m_stepper.stepRangeResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    EXPECT_EQ(m_stepper.stepRangeRequests.size(), 1U);
    EXPECT_EQ(m_stepper.m_refCount, 1U);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, ReportsFailureWhenStepRequestFails)
{
    GetStub().getStepRangeResult = E_FAIL;
    m_stepper.stepResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    EXPECT_EQ(m_stepper.stepRequests.size(), 1U);
    ExpectDisarmedBreakpointHit();
}

// -----------------------------------------------------------------------------
// ManagedCallbackBreakpoint()
// -----------------------------------------------------------------------------

TEST_F(StepperSimpleTest, IgnoresBreakpointWithoutPendingStep)
{
    EXPECT_EQ(HitBreakpoint(), S_OK);

    // A breakpoint hit without a pending step is a regular breakpoint, so the simple stepper makes no request.
    EXPECT_EQ(m_thread.getIdCalls, 0U);
    EXPECT_EQ(m_appDomain.enumerateSteppersCalls, 0U);
}

TEST_F(StepperSimpleTest, IgnoresBreakpointOfAnotherThread)
{
    ASSERT_EQ(SetupStep(), S_OK);

    EXPECT_EQ(HitBreakpoint(m_secondThread), S_OK);
    EXPECT_EQ(m_secondThread.getIdCalls, 1U);
    EXPECT_EQ(m_appDomain.enumerateSteppersCalls, 0U);

    // The step of the thread under test is still pending, so a breakpoint hit of that thread is checked.
    ExpectPendingStepBreakpointHit();
}

TEST_F(StepperSimpleTest, IgnoresBreakpointOfThreadWithoutKnownId)
{
    ASSERT_EQ(SetupStep(), S_OK);
    m_secondThread.getIdResult = E_FAIL;

    EXPECT_EQ(HitBreakpoint(m_secondThread), S_OK);
    EXPECT_EQ(m_appDomain.enumerateSteppersCalls, 0U);

    // The step of the thread under test is still pending, so a breakpoint hit of that thread is checked.
    ExpectPendingStepBreakpointHit();
}

TEST_F(StepperSimpleTest, KeepsStepWhileStepperIsActive)
{
    ASSERT_EQ(SetupStep(), S_OK);
    ASSERT_TRUE(m_stepper.isActive);

    EXPECT_EQ(HitBreakpoint(), S_OK);
    EXPECT_EQ(m_stepper.isActiveCalls, 1U);

    // The step is still pending, so the next breakpoint hit of the thread checks the stepper again.
    ExpectPendingStepBreakpointHit();
    EXPECT_EQ(m_stepper.isActiveCalls, 2U);
}

TEST_F(StepperSimpleTest, IgnoresBreakpointWhenStepperIsInactive)
{
    ASSERT_EQ(SetupStep(), S_OK);
    m_stepper.isActive = false;

    EXPECT_EQ(HitBreakpoint(), S_IGNORE);
    EXPECT_EQ(m_stepper.isActiveCalls, 1U);

    // The finished step is dropped, so the next breakpoint hit of the thread is a regular breakpoint.
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, IgnoresBreakpointWhenDomainHasNoSteppers)
{
    ASSERT_EQ(SetupStep(), S_OK);
    m_appDomain.steppers.clear();

    EXPECT_EQ(HitBreakpoint(), S_IGNORE);

    // The step is considered finished, so it is dropped.
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, IgnoresBreakpointWhenStepperStateRequestFails)
{
    ASSERT_EQ(SetupStep(), S_OK);
    m_stepper.isActiveResult = E_FAIL;

    // The state of the stepper is unknown, so the step is considered finished.
    EXPECT_EQ(HitBreakpoint(), S_IGNORE);
    EXPECT_EQ(m_stepper.isActiveCalls, 1U);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, KeepsStepWhenStepperEnumerationRequestFails)
{
    ASSERT_EQ(SetupStep(), S_OK);
    m_appDomain.enumerateSteppersResult = E_FAIL;

    // The steppers of the domain cannot be enumerated, so the breakpoint is processed as a regular breakpoint, and
    // the step stays pending.
    EXPECT_EQ(HitBreakpoint(), S_OK);
    EXPECT_EQ(m_stepper.isActiveCalls, 0U);

    m_appDomain.enumerateSteppersResult = S_OK;
    EXPECT_EQ(HitBreakpoint(), S_OK);
    EXPECT_EQ(m_appDomain.enumerateSteppersCalls, 2U);
    EXPECT_EQ(m_stepper.isActiveCalls, 1U);
}

TEST_F(StepperSimpleTest, IgnoresBreakpointWhenStepperEnumerationFails)
{
    ASSERT_EQ(SetupStep(), S_OK);
    m_appDomain.stepperEnum.nextResult = E_FAIL;

    // The enumeration of the steppers fails before the first stepper, so no stepper of the pending step is reached
    // and the step is considered finished.
    EXPECT_EQ(HitBreakpoint(), S_IGNORE);
    EXPECT_EQ(m_stepper.isActiveCalls, 0U);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, ChecksEveryStepperUntilActiveStepper)
{
    ASSERT_EQ(SetupStep(), S_OK);
    m_stepper.isActive = false;
    m_appDomain.steppers = {&m_stepper, &m_secondStepper};
    m_secondStepper.isActive = true;

    EXPECT_EQ(HitBreakpoint(), S_OK);
    EXPECT_EQ(m_stepper.isActiveCalls, 1U);
    EXPECT_EQ(m_secondStepper.isActiveCalls, 1U);

    // The active stepper keeps the step pending, so the next breakpoint hit of the thread is checked again.
    ExpectPendingStepBreakpointHit();
}

TEST_F(StepperSimpleTest, StopsStepperEnumerationAtActiveStepper)
{
    ASSERT_EQ(SetupStep(), S_OK);
    m_stepper.isActive = false;
    m_appDomain.steppers = {&m_secondStepper, &m_stepper};
    m_secondStepper.isActive = true;

    EXPECT_EQ(HitBreakpoint(), S_OK);
    EXPECT_EQ(m_secondStepper.isActiveCalls, 1U);
    EXPECT_EQ(m_stepper.isActiveCalls, 0U);
    EXPECT_EQ(m_appDomain.stepperEnum.nextCalls, 1U);
}

TEST_F(StepperSimpleTest, ReleasesEnumeratedStepperReferences)
{
    ASSERT_EQ(SetupStep(), S_OK);
    m_stepper.isActive = false;
    m_appDomain.steppers = {&m_stepper, &m_secondStepper};

    // The enumeration of the inactive steppers drops the step, and the references of the enumerated steppers are
    // released.
    EXPECT_EQ(HitBreakpoint(), S_IGNORE);
    EXPECT_EQ(m_stepper.isActiveCalls, 1U);
    EXPECT_EQ(m_secondStepper.isActiveCalls, 1U);

    // The enumeration checks every stepper and stops when it reports no more steppers.
    EXPECT_EQ(m_appDomain.stepperEnum.nextCalls, 3U);
    EXPECT_EQ(m_stepper.m_refCount, 1U);
    EXPECT_EQ(m_secondStepper.m_refCount, 1U);
}

TEST_F(StepperSimpleTest, KeepsStepArmedWhileFinishedStepIsProcessed)
{
    ASSERT_EQ(SetupStep(), S_OK);
    m_stepper.isActive = false;

    // Another thread arms its step while the breakpoint hit of the finished step is processed.
    m_stepper.isActiveHook = [this]
    {
        ASSERT_EQ(SetupStep(m_secondThread, StepType::StepOut), S_OK);
    };

    EXPECT_EQ(HitBreakpoint(), S_IGNORE);

    // The finished step is dropped without dropping the step that was armed in the meantime, so a breakpoint hit of
    // the second thread is checked against the steppers of the application domain.
    m_appDomain.steppers = {&m_secondStepper};
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_OK);
    EXPECT_EQ(m_secondStepper.isActiveCalls, 1U);
}

// -----------------------------------------------------------------------------
// ManagedCallbackStepComplete()
// -----------------------------------------------------------------------------

TEST_F(StepperSimpleTest, ResetsPendingStepOnStepComplete)
{
    ASSERT_EQ(SetupStep(), S_OK);

    EXPECT_EQ(SimpleStepper::ManagedCallbackStepComplete(), S_OK);
    EXPECT_EQ(m_stepper.deactivateCalls, 0U);

    // The step complete callback drops the pending step without deactivating its stepper, so the next breakpoint hit
    // of the thread is a regular breakpoint.
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, ResetsPendingStepOfStepOutOnStepComplete)
{
    ASSERT_EQ(SetupStep(StepType::StepOut), S_OK);

    EXPECT_EQ(SimpleStepper::ManagedCallbackStepComplete(), S_OK);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, StepCompleteWithoutPendingStep)
{
    EXPECT_EQ(SimpleStepper::ManagedCallbackStepComplete(), S_OK);
    ExpectDisarmedBreakpointHit();
}

// -----------------------------------------------------------------------------
// DisableAll()
// -----------------------------------------------------------------------------

TEST_F(StepperSimpleTest, DeactivatesSteppersOfEveryDomain)
{
    ASSERT_EQ(SetupStep(), S_OK);
    m_appDomain.steppers = {&m_stepper, &m_secondStepper};
    m_secondAppDomain.steppers = {&m_thirdStepper};
    m_process.appDomains = {&m_appDomain, &m_secondAppDomain};

    EXPECT_EQ(SimpleStepper::DisableAll(&m_process), S_OK);
    EXPECT_EQ(m_stepper.deactivateCalls, 1U);
    EXPECT_EQ(m_secondStepper.deactivateCalls, 1U);
    EXPECT_EQ(m_thirdStepper.deactivateCalls, 1U);

    // The references of the enumerated steppers and domains are released, and the pending step is dropped.
    EXPECT_EQ(m_stepper.m_refCount, 1U);
    EXPECT_EQ(m_secondStepper.m_refCount, 1U);
    EXPECT_EQ(m_thirdStepper.m_refCount, 1U);
    EXPECT_EQ(m_appDomain.m_refCount, 1U);
    EXPECT_EQ(m_secondAppDomain.m_refCount, 1U);
    EXPECT_EQ(m_process.appDomainEnum.m_refCount, 1U);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, DisablesSteppersWithoutPendingStep)
{
    EXPECT_EQ(SimpleStepper::DisableAll(&m_process), S_OK);
    EXPECT_EQ(m_stepper.deactivateCalls, 1U);
    EXPECT_EQ(m_appDomain.enumerateSteppersCalls, 1U);
}

TEST_F(StepperSimpleTest, DisablesNothingWithoutAppDomains)
{
    m_process.appDomains.clear();

    EXPECT_EQ(SimpleStepper::DisableAll(&m_process), S_OK);
    EXPECT_EQ(m_process.appDomainEnum.nextCalls, 1U);
    EXPECT_EQ(m_stepper.deactivateCalls, 0U);
}

TEST_F(StepperSimpleTest, DropsPendingStepBeforeDomainEnumeration)
{
    ASSERT_EQ(SetupStep(), S_OK);
    m_process.enumerateAppDomainsResult = E_FAIL;

    // The pending step is dropped before the application domains are enumerated, so a failed domain enumeration does
    // not keep the step pending.
    EXPECT_EQ(SimpleStepper::DisableAll(&m_process), E_FAIL);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, ReportsFailureWhenStepperEnumerationRequestFails)
{
    m_appDomain.enumerateSteppersResult = E_FAIL;

    EXPECT_EQ(SimpleStepper::DisableAll(&m_process), E_FAIL);
    EXPECT_EQ(m_appDomain.enumerateSteppersCalls, 1U);
    EXPECT_EQ(m_stepper.deactivateCalls, 0U);
}

TEST_F(StepperSimpleTest, DeactivatesSteppersOfPreviousDomainWhenDomainStepperEnumerationFails)
{
    m_secondAppDomain.steppers = {&m_secondStepper};
    m_secondAppDomain.enumerateSteppersResult = E_FAIL;
    m_process.appDomains = {&m_appDomain, &m_secondAppDomain};

    EXPECT_EQ(SimpleStepper::DisableAll(&m_process), E_FAIL);
    EXPECT_EQ(m_stepper.deactivateCalls, 1U);
    EXPECT_EQ(m_secondStepper.deactivateCalls, 0U);
}

TEST_F(StepperSimpleTest, DeactivatesSteppersOfNextDomainWhenStepperEnumerationFails)
{
    m_appDomain.stepperEnum.nextResult = E_FAIL;
    m_secondAppDomain.steppers = {&m_secondStepper};
    m_process.appDomains = {&m_appDomain, &m_secondAppDomain};

    // A failed fetch of the steppers of a domain ends only the stepper enumeration of that domain, so the steppers
    // of the next domain are still deactivated.
    EXPECT_EQ(SimpleStepper::DisableAll(&m_process), S_OK);
    EXPECT_EQ(m_stepper.deactivateCalls, 0U);
    EXPECT_EQ(m_secondStepper.deactivateCalls, 1U);
}

TEST_F(StepperSimpleTest, DeactivatesSteppersWithoutCheckingDeactivationResult)
{
    m_appDomain.steppers = {&m_stepper, &m_secondStepper};
    m_stepper.deactivateResult = E_FAIL;
    m_secondStepper.isActive = true;

    // The result of the deactivation of a stepper does not stop the deactivation of the other steppers.
    EXPECT_EQ(SimpleStepper::DisableAll(&m_process), S_OK);
    EXPECT_EQ(m_stepper.deactivateCalls, 1U);
    EXPECT_EQ(m_secondStepper.deactivateCalls, 1U);
    EXPECT_FALSE(m_secondStepper.isActive);
}

// -----------------------------------------------------------------------------
// Cleanup()
// -----------------------------------------------------------------------------

TEST_F(StepperSimpleTest, CleanupResetsPendingStep)
{
    ASSERT_EQ(SetupStep(), S_OK);

    SimpleStepper::Cleanup();

    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperSimpleTest, CleanupIsIdempotent)
{
    ASSERT_EQ(SetupStep(), S_OK);

    SimpleStepper::Cleanup();
    SimpleStepper::Cleanup();

    ExpectDisarmedBreakpointHit();

    // The cleanup of a disarmed simple stepper leaves the stepper functional, so the next step is set up.
    ASSERT_EQ(SetupStep(StepType::StepIn), S_OK);
    ExpectPendingStepBreakpointHit();
}

TEST_F(StepperSimpleTest, CleanupWithoutPendingStep)
{
    SimpleStepper::Cleanup();

    ASSERT_EQ(SetupStep(), S_OK);
    ExpectPendingStepBreakpointHit();
}
