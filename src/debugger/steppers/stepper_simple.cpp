// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/steppers/stepper_simple.h"
#include "debugger/threads.h"
#include "debuginfo/debuginfo.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include <atomic>

namespace DNCDbg::SimpleStepper
{

namespace
{

// Thread id of the pending step, or 0 when no step is pending. The value is a single scalar,
// so an atomic avoids a mutex on the callback hot path.
std::atomic<int> &GetEnabledStepThreadId()
{
    static std::atomic<int> enabledStepThreadId{0};
    return enabledStepThreadId;
}

} // unnamed namespace

HRESULT SetupStep(ICorDebugThread *pThread, StepType stepType)
{
    HRESULT hr = S_OK;

    // Resolve the step owner before arming the stepper, so only the state update remains between
    // arming the step and publishing its owner (the step may complete right after it is armed).
    const ThreadId threadId(Threads::GetId(pThread));
    // 0 means "no step pending"; the id is never 0 for a valid thread.
    const int enabledStepThreadId = threadId ? static_cast<int>(threadId) : 0;

    ToRelease<ICorDebugStepper> trStepper;
    IfFailRet(pThread->CreateStepper(&trStepper));

    // NOLINTNEXTLINE(bugprone-signed-bitwise, clang-analyzer-optin.core.EnumCastOutOfRange)
    constexpr auto mask = static_cast<CorDebugIntercept>(INTERCEPT_ALL & ~(INTERCEPT_SECURITY | INTERCEPT_CLASS_INIT));
    IfFailRet(trStepper->SetInterceptMask(mask));
    IfFailRet(trStepper->SetUnmappedStopMask(STOP_NONE));

    ToRelease<ICorDebugStepper2> trStepper2;
    IfFailRet(trStepper->QueryInterface(IID_ICorDebugStepper2, reinterpret_cast<void **>(&trStepper2)));

    // Note, we use JMC in runtime all the time (same behavior as MS vsdbg and MSVS debugger have),
    // since this is the only way to provide good speed for stepping in case "JMC disabled".
    // But in case "JMC disabled", debugger must handle different logic for exceptions/stepping/breakpoints.
    IfFailRet(trStepper2->SetJMC(TRUE));
    trStepper2.Free();

    if (stepType == StepType::StepOut)
    {
        IfFailRet(trStepper->StepOut());

        GetEnabledStepThreadId().store(enabledStepThreadId, std::memory_order_release);

        return S_OK;
    }

    const BOOL bStepIn = (stepType == StepType::StepIn) ? TRUE : FALSE;

    COR_DEBUG_STEP_RANGE range{};
    if (SUCCEEDED(DebugInfo::GetStepRangeFromCurrentIP(pThread, range)))
    {
        IfFailRet(trStepper->StepRange(bStepIn, &range, 1));
    }
    else
    {
        IfFailRet(trStepper->Step(bStepIn));
    }

    GetEnabledStepThreadId().store(enabledStepThreadId, std::memory_order_release);

    return S_OK;
}

HRESULT ManagedCallbackBreakpoint(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread)
{
    // Most breakpoint hits happen without a pending step, so skip the thread id lookup in that case.
    const int enabledStepThreadId = GetEnabledStepThreadId().load(std::memory_order_acquire);
    if (enabledStepThreadId == 0)
    {
        return S_OK;
    }

    const ThreadId threadId(Threads::GetId(pThread));
    if (!threadId || enabledStepThreadId != static_cast<int>(threadId))
    {
        return S_OK;
    }

    ToRelease<ICorDebugStepperEnum> trStepperEnum;
    if (FAILED(pAppDomain->EnumerateSteppers(&trStepperEnum)))
    {
        return S_OK;
    }

    ICorDebugStepper *pCurStepper = nullptr;
    ULONG steppersFetched = 0;
    while (SUCCEEDED(trStepperEnum->Next(1, &pCurStepper, &steppersFetched)) && steppersFetched == 1)
    {
        BOOL bActive = TRUE;
        ToRelease<ICorDebugStepper> trStepper(pCurStepper);
        if (SUCCEEDED(trStepper->IsActive(&bActive)) && bActive == TRUE)
        {
            return S_OK;
        }
    }

    // The step has finished without an active stepper, so the breakpoint must be ignored.
    // Also clear the pending step state; otherwise every later breakpoint hit on this thread would
    // repeat the steppers enumeration above. Compare-exchange keeps a step that another thread
    // has armed in the meantime.
    int expectedStepThreadId = enabledStepThreadId;
    GetEnabledStepThreadId().compare_exchange_strong(expectedStepThreadId, 0, std::memory_order_acq_rel,
                                                     std::memory_order_relaxed);

    return S_IGNORE;
}

HRESULT ManagedCallbackStepComplete()
{
    // Reset simple step without real stepper release.
    GetEnabledStepThreadId().store(0, std::memory_order_release);

    return S_OK;
}

HRESULT DisableAll(ICorDebugProcess *pProcess)
{
    HRESULT hr = S_OK;

    // Drop the pending step state first: steppers are about to be deactivated anyway, so a breakpoint
    // hit racing with this call must be processed as a regular user breakpoint, not as a step-related one.
    GetEnabledStepThreadId().store(0, std::memory_order_release);

    ToRelease<ICorDebugAppDomainEnum> trAppDomainEnum;
    IfFailRet(pProcess->EnumerateAppDomains(&trAppDomainEnum));

    ICorDebugAppDomain *pCurDomain = nullptr;
    ULONG domainsFetched = 0;
    while (SUCCEEDED(trAppDomainEnum->Next(1, &pCurDomain, &domainsFetched)) && domainsFetched == 1)
    {
        ToRelease<ICorDebugAppDomain> trDomain(pCurDomain);
        ToRelease<ICorDebugStepperEnum> trStepperEnum;
        IfFailRet(trDomain->EnumerateSteppers(&trStepperEnum));

        ICorDebugStepper *pCurStepper = nullptr;
        ULONG steppersFetched = 0;
        while (SUCCEEDED(trStepperEnum->Next(1, &pCurStepper, &steppersFetched)) && steppersFetched == 1)
        {
            ToRelease<ICorDebugStepper> trStepper(pCurStepper);
            trStepper->Deactivate();
        }
    }

    return S_OK;
}

void Cleanup()
{
    GetEnabledStepThreadId().store(0, std::memory_order_release);
}

} // namespace DNCDbg::SimpleStepper
