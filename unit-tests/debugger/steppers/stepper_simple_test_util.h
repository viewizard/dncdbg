// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_STEPPERS_STEPPER_SIMPLE_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_STEPPERS_STEPPER_SIMPLE_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the simple stepper tests.
//
// The simple stepper sets up the stepping of a thread through the managed debugging API: it creates the stepper of
// the thread, configures the intercept and the unmapped stop masks of the stepper, makes the stepper a Just My Code
// stepper, requests StepOut() or steps over the IL range of the statement at the instruction pointer, and resolves
// the thread ID of the step owner through the threads layer. A breakpoint hit of the stepping thread is checked
// through the stepper enumeration of the application domain, and DisableAll() enumerates the application domains of
// the process and deactivates the steppers of every domain. The doubles below serve the debuggee to the simple
// stepper under test, so a test builds the debuggee it needs:
// - FakeThread is the stepping thread: it creates the stepper and reports the thread ID;
// - FakeStepper and FakeStepper2 are the stepper and its Just My Code interface: they record the masks, the step
//   requests, the state of the stepper and the deactivation requests;
// - FakeStepperEnum and FakeAppDomain serve the stepper enumeration of the application domain;
// - FakeAppDomainEnum and FakeProcess serve the domain enumeration of DisableAll().
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the
// member variables of a double are public, so a test sets up the debuggee directly and checks what the simple
// stepper requested. The doubles keep the reference count of the object, but they are never destroyed by a release
// of the last reference, so a test can keep using them. The interface methods that the simple stepper does not use
// return E_NOTIMPL.
//
// The threads layer and the debug info layer are replaced by the doubles of stepper_simple_test_stub.cpp, which
// record the requests in StepperSimpleStub and return the results stored there.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <utility>
#include <vector>

namespace StepperSimpleTestUtil
{

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL), so the QueryInterface() doubles
// compare the requested interface ID with this value themselves.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// The state of the test doubles of the simple stepper tests. The double of the debug info layer records the requests
// of the simple stepper here and returns the results stored here, so a test sets up the step range of the thread and
// checks which threads the simple stepper requested the step range for.
struct StepperSimpleStub
{
    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The result of DebugInfo::GetStepRangeFromCurrentIP() and the IL range of the statement that the function
    // reports. The range is the range of the statement at the instruction pointer of the thread.
    HRESULT getStepRangeResult{S_OK};
    uint32_t stepRangeStartOffset{0};
    uint32_t stepRangeEndOffset{0};

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The threads passed to DebugInfo::GetStepRangeFromCurrentIP(), in call order.
    std::vector<ICorDebugThread *> getStepRangeRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the simple stepper calls the
// layers below it through their free functions.
StepperSimpleStub &GetStub();

// Just My Code interface of the stepper of a fake debuggee. The simple stepper makes the stepper a Just My Code
// stepper and releases the interface right after the request, so the double records the requests and keeps the
// reference count of the interface.
class FakeStepper2 final : public ICorDebugStepper2
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugStepper2)
        {
            *ppvObject = static_cast<ICorDebugStepper2 *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugStepper2

    // Records the Just My Code flag of the request and reports the configured result.
    HRESULT STDMETHODCALLTYPE SetJMC(BOOL fIsJMCStepper) override
    {
        jmcRequests.push_back(fIsJMCStepper);

        if (FAILED(setJmcResult))
        {
            return setJmcResult;
        }

        return S_OK;
    }

    // Result of SetJMC() that a test can force to fail.
    HRESULT setJmcResult{S_OK};

    // The Just My Code flags of the SetJMC() calls, in call order.
    std::vector<BOOL> jmcRequests;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Stepper of a fake debuggee. The simple stepper creates the stepper of the thread, configures the intercept and the
// unmapped stop masks of the stepper, arms the step and checks whether the stepper is still active on a breakpoint
// hit, so the double records the configuration, the step requests, the state of the stepper and the deactivation
// requests. A successful step request activates the stepper and a successful deactivation request deactivates it,
// the same way as the managed debugging API does.
class FakeStepper final : public ICorDebugStepper
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugStepper)
        {
            *ppvObject = static_cast<ICorDebugStepper *>(this);
            AddRef();
            return S_OK;
        }

        // A stepper without the Just My Code interface rejects the interface lookup, the same way as a stepper of
        // an older runtime does.
        if (riid == IID_ICorDebugStepper2 && pStepper2 != nullptr)
        {
            *ppvObject = pStepper2;
            pStepper2->AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugStepper

    // Counts the request, invokes the hook and reports the configured state and result of the stepper.
    HRESULT STDMETHODCALLTYPE IsActive(BOOL *pbActive) override
    {
        ++isActiveCalls;

        if (isActiveHook)
        {
            isActiveHook();
        }

        if (FAILED(isActiveResult))
        {
            return isActiveResult;
        }

        if (pbActive == nullptr)
        {
            return E_INVALIDARG;
        }

        *pbActive = isActive ? TRUE : FALSE;
        return S_OK;
    }

    // Counts the request, deactivates the stepper and reports the configured result.
    HRESULT STDMETHODCALLTYPE Deactivate() override
    {
        ++deactivateCalls;

        if (FAILED(deactivateResult))
        {
            return deactivateResult;
        }

        isActive = false;
        return S_OK;
    }

    // Records the intercept mask of the request and reports the configured result.
    HRESULT STDMETHODCALLTYPE SetInterceptMask(CorDebugIntercept mask) override
    {
        interceptMasks.push_back(mask);

        if (FAILED(setInterceptMaskResult))
        {
            return setInterceptMaskResult;
        }

        return S_OK;
    }

    // Records the unmapped stop mask of the request and reports the configured result.
    HRESULT STDMETHODCALLTYPE SetUnmappedStopMask(CorDebugUnmappedStop mask) override
    {
        unmappedStopMasks.push_back(mask);

        if (FAILED(setUnmappedStopMaskResult))
        {
            return setUnmappedStopMaskResult;
        }

        return S_OK;
    }

    // Records the step-in flag of the request, activates the stepper and reports the configured result.
    HRESULT STDMETHODCALLTYPE Step(BOOL bStepIn) override
    {
        stepRequests.push_back(bStepIn);

        if (FAILED(stepResult))
        {
            return stepResult;
        }

        isActive = true;
        return S_OK;
    }

    // Records the step-in flag and the ranges of the request, activates the stepper and reports the configured
    // result.
    HRESULT STDMETHODCALLTYPE StepRange(BOOL bStepIn, COR_DEBUG_STEP_RANGE *ranges, ULONG32 cRangeCount) override
    {
        StepRangeRequest request;
        request.bStepIn = bStepIn;
        request.rangeCount = cRangeCount;
        if (ranges != nullptr && cRangeCount > 0)
        {
            std::copy_n(ranges, cRangeCount, std::back_inserter(request.ranges));
        }

        stepRangeRequests.push_back(std::move(request));

        if (FAILED(stepRangeResult))
        {
            return stepRangeResult;
        }

        isActive = true;
        return S_OK;
    }

    // Counts the request, activates the stepper and reports the configured result.
    HRESULT STDMETHODCALLTYPE StepOut() override
    {
        ++stepOutCalls;

        if (FAILED(stepOutResult))
        {
            return stepOutResult;
        }

        isActive = true;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetRangeIL(BOOL /*bIL*/) override
    {
        return E_NOTIMPL;
    }

    // A request of StepRange(): the step-in flag, the IL ranges of the request and their number.
    struct StepRangeRequest
    {
        BOOL bStepIn{FALSE};
        ULONG32 rangeCount{0};
        std::vector<COR_DEBUG_STEP_RANGE> ranges;
    };

    // The Just My Code interface of the stepper, reported by QueryInterface(), or nullptr for a stepper without the
    // interface.
    ICorDebugStepper2 *pStepper2{nullptr};

    // Whether the stepper is active, reported by IsActive() and changed by the step and the deactivation requests.
    bool isActive{false};

    // Invoked by IsActive(), so a test can re-enter the code under test while the breakpoint hit of the finished step
    // is processed (for example, to arm a step of another thread).
    std::function<void()> isActiveHook;

    // Results of the methods that a test can force to fail.
    HRESULT isActiveResult{S_OK};
    HRESULT deactivateResult{S_OK};
    HRESULT setInterceptMaskResult{S_OK};
    HRESULT setUnmappedStopMaskResult{S_OK};
    HRESULT stepResult{S_OK};
    HRESULT stepRangeResult{S_OK};
    HRESULT stepOutResult{S_OK};

    // The intercept masks of the SetInterceptMask() calls, in call order.
    std::vector<CorDebugIntercept> interceptMasks;

    // The unmapped stop masks of the SetUnmappedStopMask() calls, in call order.
    std::vector<CorDebugUnmappedStop> unmappedStopMasks;

    // The step-in flags of the Step() calls, in call order.
    std::vector<BOOL> stepRequests;

    // The requests of StepRange(), in call order.
    std::vector<StepRangeRequest> stepRangeRequests;

    // The numbers of the StepOut(), IsActive() and Deactivate() calls.
    size_t stepOutCalls{0};
    size_t isActiveCalls{0};
    size_t deactivateCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Enumerator of the steppers of a fake application domain. A test prepares the steppers to enumerate, and the code
// under test fetches the steppers one at a time, the same way the managed debugging API serves the enumeration.
class FakeStepperEnum final : public ICorDebugStepperEnum
{
  public:

    // Sets the steppers to enumerate and rewinds the position.
    void Prepare(const std::vector<ICorDebugStepper *> &enumeratedSteppers)
    {
        steppers.clear();
        steppers.reserve(enumeratedSteppers.size());
        steppers.insert(steppers.end(), enumeratedSteppers.cbegin(), enumeratedSteppers.cend());
        next = 0;
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugStepperEnum)
        {
            *ppvObject = static_cast<ICorDebugStepperEnum *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugEnum

    HRESULT STDMETHODCALLTYPE Skip(ULONG /*celt*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Reset() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Clone(ICorDebugEnum ** /*ppEnum*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCount(ULONG * /*pcelt*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugStepperEnum

    // Counts the request and reports the configured steppers, the same way as the managed debugging API serves the
    // enumeration: a failed request reports no stepper.
    HRESULT STDMETHODCALLTYPE Next(ULONG celt, ICorDebugStepper **values, ULONG *pceltFetched) override
    {
        ++nextCalls;

        if (pceltFetched == nullptr || (celt != 0 && values == nullptr))
        {
            return E_INVALIDARG;
        }

        *pceltFetched = 0;
        if (FAILED(nextResult))
        {
            return nextResult;
        }

        while (*pceltFetched < celt && next < steppers.size())
        {
            ICorDebugStepper *pStepper = steppers.at(next);
            pStepper->AddRef();
            values[*pceltFetched] = pStepper;
            ++*pceltFetched;
            ++next;
        }

        // Like the managed debugging API, the enumeration reports S_FALSE when it has no more steppers to report.
        return (*pceltFetched == celt) ? S_OK : S_FALSE;
    }

    // The steppers to enumerate, in the order that the fake application domain reported them, and the position of
    // the next stepper to report.
    std::vector<ICorDebugStepper *> steppers;
    size_t next{0};

    // Result of Next() that a test can force to fail. A failed call reports no stepper.
    HRESULT nextResult{S_OK};

    // The number of Next() calls.
    size_t nextCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Enumerator of the application domains of a fake debuggee process. A test prepares the domains to enumerate, and the
// code under test fetches the domains one at a time, the same way the managed debugging API serves the enumeration.
class FakeAppDomainEnum final : public ICorDebugAppDomainEnum
{
  public:

    // Sets the domains to enumerate and rewinds the position.
    void Prepare(const std::vector<ICorDebugAppDomain *> &enumeratedAppDomains)
    {
        appDomains.clear();
        appDomains.reserve(enumeratedAppDomains.size());
        appDomains.insert(appDomains.end(), enumeratedAppDomains.cbegin(), enumeratedAppDomains.cend());
        next = 0;
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugAppDomainEnum)
        {
            *ppvObject = static_cast<ICorDebugAppDomainEnum *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugEnum

    HRESULT STDMETHODCALLTYPE Skip(ULONG /*celt*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Reset() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Clone(ICorDebugEnum ** /*ppEnum*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCount(ULONG * /*pcelt*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugAppDomainEnum

    // Counts the request and reports the configured domains, the same way as the managed debugging API serves the
    // enumeration: a failed request reports no domain.
    HRESULT STDMETHODCALLTYPE Next(ULONG celt, ICorDebugAppDomain **values, ULONG *pceltFetched) override
    {
        ++nextCalls;

        if (pceltFetched == nullptr || (celt != 0 && values == nullptr))
        {
            return E_INVALIDARG;
        }

        *pceltFetched = 0;
        if (FAILED(nextResult))
        {
            return nextResult;
        }

        while (*pceltFetched < celt && next < appDomains.size())
        {
            ICorDebugAppDomain *pAppDomain = appDomains.at(next);
            pAppDomain->AddRef();
            values[*pceltFetched] = pAppDomain;
            ++*pceltFetched;
            ++next;
        }

        // Like the managed debugging API, the enumeration reports S_FALSE when it has no more domains to report.
        return (*pceltFetched == celt) ? S_OK : S_FALSE;
    }

    // The domains to enumerate, in the order that the fake process reported them, and the position of the next domain
    // to report.
    std::vector<ICorDebugAppDomain *> appDomains;
    size_t next{0};

    // Result of Next() that a test can force to fail. A failed call reports no domain.
    HRESULT nextResult{S_OK};

    // The number of Next() calls.
    size_t nextCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Application domain of a fake debuggee. The simple stepper enumerates the steppers of the domain on a breakpoint hit
// of the stepping thread, and DisableAll() enumerates the steppers of the domain to deactivate them, so the domain
// serves the stepper enumeration of the steppers that the test configured.
class FakeAppDomain final : public ICorDebugAppDomain
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugAppDomain)
        {
            *ppvObject = static_cast<ICorDebugAppDomain *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugController

    HRESULT STDMETHODCALLTYPE Stop(DWORD /*dwTimeoutIgnored*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Continue(BOOL /*fIsOutOfBand*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsRunning(BOOL * /*pbRunning*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE HasQueuedCallbacks(ICorDebugThread * /*pThread*/, BOOL * /*pbQueued*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateThreads(ICorDebugThreadEnum ** /*ppThreads*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetAllThreadsDebugState(CorDebugThreadState /*state*/,
                                                      ICorDebugThread * /*pExceptThisThread*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Detach() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Terminate(UINT /*exitCode*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CanCommitChanges(ULONG /*cSnapshots*/, ICorDebugEditAndContinueSnapshot ** /*pSnapshots*/,
                                               ICorDebugErrorInfoEnum ** /*pError*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CommitChanges(ULONG /*cSnapshots*/, ICorDebugEditAndContinueSnapshot ** /*pSnapshots*/,
                                            ICorDebugErrorInfoEnum ** /*pError*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugAppDomain

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess ** /*ppProcess*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateAssemblies(ICorDebugAssemblyEnum ** /*ppAssemblies*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetModuleFromMetaDataInterface(IUnknown * /*pIMetaData*/,
                                                             ICorDebugModule ** /*ppModule*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateBreakpoints(ICorDebugBreakpointEnum ** /*ppBreakpoints*/) override
    {
        return E_NOTIMPL;
    }

    // Counts the request and reports the steppers that the test configured for the domain.
    HRESULT STDMETHODCALLTYPE EnumerateSteppers(ICorDebugStepperEnum **ppSteppers) override
    {
        ++enumerateSteppersCalls;

        if (ppSteppers == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppSteppers = nullptr;
        if (FAILED(enumerateSteppersResult))
        {
            return enumerateSteppersResult;
        }

        stepperEnum.Prepare(steppers);
        *ppSteppers = &stepperEnum;
        stepperEnum.AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE IsAttached(BOOL * /*pbAttached*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetName(ULONG32 /*cchName*/, ULONG32 * /*pcchName*/, WCHAR * /*szName*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Attach() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetID(ULONG32 * /*pId*/) override
    {
        return E_NOTIMPL;
    }

    // The steppers of the domain, in the order that the domain enumeration reports them, and the enumerator that
    // serves the enumeration. The domain owns a single enumerator object, since the code under test enumerates the
    // steppers of the domain one call at a time.
    std::vector<ICorDebugStepper *> steppers;
    FakeStepperEnum stepperEnum;

    // Result of EnumerateSteppers() that a test can force to fail.
    HRESULT enumerateSteppersResult{S_OK};

    // The number of EnumerateSteppers() calls.
    size_t enumerateSteppersCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Process of a fake debuggee. DisableAll() enumerates the application domains of the process to deactivate the
// steppers of every domain, so the process serves the domain enumeration of the domains that the test configured.
class FakeProcess final : public ICorDebugProcess
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugProcess)
        {
            *ppvObject = static_cast<ICorDebugProcess *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugController

    HRESULT STDMETHODCALLTYPE Stop(DWORD /*dwTimeoutIgnored*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Continue(BOOL /*fIsOutOfBand*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsRunning(BOOL * /*pbRunning*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE HasQueuedCallbacks(ICorDebugThread * /*pThread*/, BOOL * /*pbQueued*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateThreads(ICorDebugThreadEnum ** /*ppThreads*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetAllThreadsDebugState(CorDebugThreadState /*state*/,
                                                      ICorDebugThread * /*pExceptThisThread*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Detach() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Terminate(UINT /*exitCode*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CanCommitChanges(ULONG /*cSnapshots*/, ICorDebugEditAndContinueSnapshot ** /*pSnapshots*/,
                                               ICorDebugErrorInfoEnum ** /*pError*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CommitChanges(ULONG /*cSnapshots*/, ICorDebugEditAndContinueSnapshot ** /*pSnapshots*/,
                                            ICorDebugErrorInfoEnum ** /*pError*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugProcess

    HRESULT STDMETHODCALLTYPE GetID(DWORD * /*pdwProcessId*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetHandle(HPROCESS * /*phProcessHandle*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetThread(DWORD /*dwThreadId*/, ICorDebugThread ** /*ppThread*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateObjects(ICorDebugObjectEnum ** /*ppObjects*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsTransitionStub(CORDB_ADDRESS /*address*/, BOOL * /*pbTransitionStub*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsOSSuspended(DWORD /*threadID*/, BOOL * /*pbSuspended*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetThreadContext(DWORD /*threadID*/, ULONG32 /*contextSize*/, BYTE * /*context*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetThreadContext(DWORD /*threadID*/, ULONG32 /*contextSize*/, BYTE * /*context*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ReadMemory(CORDB_ADDRESS /*address*/, DWORD /*size*/, BYTE * /*buffer*/,
                                         SIZE_T * /*read*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE WriteMemory(CORDB_ADDRESS /*address*/, DWORD /*size*/, BYTE * /*buffer*/,
                                          SIZE_T * /*written*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ClearCurrentException(DWORD /*threadID*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnableLogMessages(BOOL /*fOnOff*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ModifyLogSwitch(WCHAR * /*pLogSwitchName*/, LONG /*lLevel*/) override
    {
        return E_NOTIMPL;
    }

    // Counts the request and reports the application domains that the test configured for the process.
    HRESULT STDMETHODCALLTYPE EnumerateAppDomains(ICorDebugAppDomainEnum **ppAppDomains) override
    {
        ++enumerateAppDomainsCalls;

        if (ppAppDomains == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppAppDomains = nullptr;
        if (FAILED(enumerateAppDomainsResult))
        {
            return enumerateAppDomainsResult;
        }

        appDomainEnum.Prepare(appDomains);
        *ppAppDomains = &appDomainEnum;
        appDomainEnum.AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ThreadForFiberCookie(DWORD /*fiberCookie*/, ICorDebugThread ** /*ppThread*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetHelperThreadID(DWORD * /*pThreadID*/) override
    {
        return E_NOTIMPL;
    }

    // The application domains of the process, in the order that the domain enumeration reports them, and the
    // enumerator that serves the enumeration. The process owns a single enumerator object, since the code under test
    // enumerates the domains one call at a time.
    std::vector<ICorDebugAppDomain *> appDomains;
    FakeAppDomainEnum appDomainEnum;

    // Result of EnumerateAppDomains() that a test can force to fail.
    HRESULT enumerateAppDomainsResult{S_OK};

    // The number of EnumerateAppDomains() calls.
    size_t enumerateAppDomainsCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of a fake debuggee. The simple stepper creates the stepper of the thread, resolves the thread ID of the step
// owner through the thread, and checks the ID of the thread on a breakpoint hit, so the double creates the stepper
// that the test configured and reports the configured thread ID.
class FakeThread final : public ICorDebugThread
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugThread)
        {
            *ppvObject = static_cast<ICorDebugThread *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugThread

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess ** /*ppProcess*/) override
    {
        return E_NOTIMPL;
    }

    // Counts the request and reports the configured thread ID. Like the managed debugging API, a failed request
    // leaves the output of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetID(DWORD *pdwThreadId) override
    {
        ++getIdCalls;

        if (FAILED(getIdResult))
        {
            return getIdResult;
        }

        if (pdwThreadId == nullptr)
        {
            return E_INVALIDARG;
        }

        *pdwThreadId = threadId;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetHandle(HTHREAD * /*phThreadHandle*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetAppDomain(ICorDebugAppDomain ** /*ppAppDomain*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetDebugState(CorDebugThreadState /*state*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetDebugState(CorDebugThreadState * /*pState*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetUserState(CorDebugUserState * /*pState*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCurrentException(ICorDebugValue ** /*ppExceptionObject*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ClearCurrentException() override
    {
        return E_NOTIMPL;
    }

    // Counts the request and creates the stepper that the test configured for the thread.
    HRESULT STDMETHODCALLTYPE CreateStepper(ICorDebugStepper **ppStepper) override
    {
        ++createStepperCalls;

        if (ppStepper == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppStepper = nullptr;
        if (FAILED(createStepperResult))
        {
            return createStepperResult;
        }

        if (pStepper == nullptr)
        {
            return E_FAIL;
        }

        *ppStepper = pStepper;
        pStepper->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumerateChains(ICorDebugChainEnum ** /*ppChains*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetActiveChain(ICorDebugChain ** /*ppChain*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetActiveFrame(ICorDebugFrame ** /*ppFrame*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetRegisterSet(ICorDebugRegisterSet ** /*ppRegisters*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateEval(ICorDebugEval ** /*ppEval*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    // The thread ID, reported by GetID().
    DWORD threadId{0};

    // The stepper of the thread, reported by CreateStepper(), or nullptr for a thread that cannot create a stepper.
    ICorDebugStepper *pStepper{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getIdResult{S_OK};
    HRESULT createStepperResult{S_OK};

    // The numbers of the GetID() and CreateStepper() calls.
    size_t getIdCalls{0};
    size_t createStepperCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace StepperSimpleTestUtil

#endif // UNIT_TESTS_DEBUGGER_STEPPERS_STEPPER_SIMPLE_TEST_UTIL_H
