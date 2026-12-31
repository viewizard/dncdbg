// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/steppers/stepper_async.h"
#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/steppers/stepper_simple.h"
#include "debugger/threads.h"
#include "debuginfo/asyncinfo.h"
#include "metadata/enumerations.h"
#include "metadata/helpers.h"
#include "utils/hresult.h"
#include "utils/logger.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace DNCDbg::AsyncStepper
{

namespace
{

enum class AsyncStepStatus : uint8_t
{
    YieldOffsetBreakpoint,
    ResumeOffsetBreakpoint
};

struct AsyncBreakpoint
{
    ToRelease<ICorDebugFunctionBreakpoint> trFuncBreakpoint;
    CORDB_ADDRESS modAddress{0};
    mdMethodDef methodToken{mdMethodDefNil};
    uint32_t ilOffset{0};

    AsyncBreakpoint() = default;
    AsyncBreakpoint(AsyncBreakpoint &&) = delete;
    AsyncBreakpoint(const AsyncBreakpoint &) = delete;
    AsyncBreakpoint &operator=(AsyncBreakpoint &&) = delete;
    AsyncBreakpoint &operator=(const AsyncBreakpoint &) = delete;

    ~AsyncBreakpoint()
    {
        if (trFuncBreakpoint != nullptr)
        {
            trFuncBreakpoint->Activate(FALSE);
        }
    }
};

struct AsyncStep
{
    ThreadId m_threadId{ThreadId::Invalid};
    StepType m_initialStepType{StepType::StepOver};
    uint32_t m_resumeOffset{0};
    AsyncStepStatus m_stepStatus{AsyncStepStatus::YieldOffsetBreakpoint};
    AsyncBreakpoint m_breakpoint;
    ToRelease<ICorDebugHandleValue> m_trHandleValueAsyncId;
};

std::mutex &GetAsyncStepMutex()
{
    static std::mutex asyncStepMutex;
    return asyncStepMutex;
}

// Pointer to object that provides all active async step-related data. The object will be created only in case of active
// async method stepping. Guarded by GetAsyncStepMutex().
std::unique_ptr<AsyncStep> &GetAsyncStep()
{
    static std::unique_ptr<AsyncStep> asyncStep;
    return asyncStep;
}

// Lock-free flag that tells whether any async step-related breakpoint (async step or wait completion notification)
// is armed. The flag is part of the mutex-protected state and is updated under the lock only, so callbacks can
// skip all async step-related work without locking the mutex (this is the common case for a breakpoint hit).
std::atomic<bool> &GetAsyncSteppingArmed()
{
    static std::atomic<bool> asyncSteppingArmed{false};
    return asyncSteppingArmed;
}

// System.Threading.Tasks.Task.NotifyDebuggerOfWaitCompletion() method function breakpoint data.
// Guarded by GetAsyncStepMutex().
ToRelease<ICorDebugFunctionBreakpoint> &GetStepNotifyFuncBreakpoint()
{
    static ToRelease<ICorDebugFunctionBreakpoint> trStepNotifyFuncBreakpoint;
    return trStepNotifyFuncBreakpoint;
}

// Guarded by GetAsyncStepMutex().
bool &GetStepNotifyBreakpointActive()
{
    static bool stepNotifyBreakpointActive{false};
    return stepNotifyBreakpointActive;
}

// Guarded by GetAsyncStepMutex().
CORDB_ADDRESS &GetPrivateCoreLibModAddress()
{
    static CORDB_ADDRESS privateCoreLibModAddress{0};
    return privateCoreLibModAddress;
}

// Guarded by GetAsyncStepMutex().
mdMethodDef &GetAsyncStepNotifyDebuggerMethodDef()
{
    static mdMethodDef asyncStepNotifyDebuggerMethodDef{mdMethodDefNil};
    return asyncStepNotifyDebuggerMethodDef;
}

// Get the '<>t__builder' field value for the builder from the frame.
// [in] pFrame - frame used to get all info needed (function, module, etc);
// [out] ppBuilderValue - result value.
HRESULT GetAsyncTBuilder(ICorDebugFrame *pFrame, ICorDebugValue **ppBuilderValue)
{
    HRESULT hr = S_OK;

    // Find 'this'.
    ToRelease<ICorDebugFunction> trFunction;
    IfFailRet(pFrame->GetFunction(&trFunction));
    ToRelease<IMetaDataImport> trMDImport;
    {
        ToRelease<ICorDebugModule> trModule;
        IfFailRet(trFunction->GetModule(&trModule));
        IfFailRet(trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));
    }
    mdMethodDef methodDef = mdMethodDefNil;
    IfFailRet(trFunction->GetToken(&methodDef));
    trFunction.Free();

    DWORD methodAttr = 0;
    IfFailRet(trMDImport->GetMethodProps(methodDef, nullptr, nullptr, 0, nullptr, &methodAttr, nullptr, nullptr,
                                         nullptr, nullptr));
    if ((methodAttr & mdStatic) != 0)
    {
        return E_FAIL;
    }

    // For an instance method the first argument is always 'this'; read it directly
    // instead of enumerating all arguments.
    ToRelease<ICorDebugValue> trThisRefValue;
    {
        ToRelease<ICorDebugILFrame> trILFrame;
        IfFailRet(pFrame->QueryInterface(IID_ICorDebugILFrame, reinterpret_cast<void **>(&trILFrame)));
        IfFailRet(trILFrame->GetArgument(0, &trThisRefValue));
    }
    if (trThisRefValue == nullptr)
    {
        return E_FAIL;
    }

    // Find '<>t__builder' field.
    ToRelease<ICorDebugValue> trThisValue;
    IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(trThisRefValue, &trThisValue, nullptr));
    ToRelease<ICorDebugValue2> trThisValue2;
    IfFailRet(trThisValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trThisValue2)));
    ToRelease<ICorDebugType> trThisType;
    IfFailRet(trThisValue2->GetExactType(&trThisType));
    ToRelease<ICorDebugClass> trThisClass;
    IfFailRet(trThisType->GetClass(&trThisClass));
    mdTypeDef thisTypeDef = mdTypeDefNil;
    IfFailRet(trThisClass->GetToken(&thisTypeDef));

    ToRelease<ICorDebugObjectValue> trThisObjectValue;
    if (FAILED(trThisValue->QueryInterface(IID_ICorDebugObjectValue, reinterpret_cast<void **>(&trThisObjectValue))))
    {
        return E_FAIL;
    }

    // Find the '<>t__builder' field by name in the metadata, skipping enumeration of all fields.
    mdFieldDef builderFieldDef = mdFieldDefNil;
    {
        HCORENUM hEnum = nullptr;
        ULONG fieldsFetched = 0;
        const HRESULT enumStatus =
            trMDImport->EnumFieldsWithName(&hEnum, thisTypeDef, W("<>t__builder"), &builderFieldDef, 1, &fieldsFetched);
        trMDImport->CloseEnum(hEnum);
        if (FAILED(enumStatus) || fieldsFetched != 1)
        {
            return E_FAIL;
        }
    }

    ToRelease<ICorDebugValue> trBuilderRefValue;
    IfFailRet(trThisObjectValue->GetFieldValue(trThisClass, builderFieldDef, &trBuilderRefValue));
    if (trBuilderRefValue == nullptr)
    {
        return E_FAIL;
    }
    IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(trBuilderRefValue, ppBuilderValue, nullptr));

    return S_OK;
}

// Find Async ID, in our case - reference to the object created by the builder,
// which could be used as a unique ID for the builder (state machine) on yield and resume offset breakpoints.
// [in] pThread - managed thread for evaluation (related to pFrame);
// [in] pFrame - frame used to get all info needed (function, module, etc);
// [out] ppValueAsyncIdRef - result value (reference to object created by builder).
// Note, the result value is never null on success and is left unchanged on failure.
HRESULT GetAsyncIdReference(ICorDebugThread *pThread, ICorDebugFrame *pFrame, ICorDebugValue **ppValueAsyncIdRef)
{
    HRESULT hr = S_OK;
    ToRelease<ICorDebugValue> trValue;
    IfFailRet(GetAsyncTBuilder(pFrame, &trValue));

    // Find 'ObjectIdForDebugger' property getter.
    ToRelease<ICorDebugValue2> trValue2;
    IfFailRet(trValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trValue2)));
    ToRelease<ICorDebugType> trType;
    IfFailRet(trValue2->GetExactType(&trType));
    ToRelease<ICorDebugClass> trClass;
    IfFailRet(trType->GetClass(&trClass));
    mdTypeDef typeDef = mdTypeDefNil;
    IfFailRet(trClass->GetToken(&typeDef));

    ToRelease<ICorDebugModule> trModule;
    IfFailRet(trClass->GetModule(&trModule));
    ToRelease<IMetaDataImport> trMDImport;
    IfFailRet(trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

    // The C# compiler emits the property getter as the 'get_ObjectIdForDebugger' method, so a direct method lookup
    // by name is enough and avoids walking all properties of the builder type.
    mdMethodDef objectIdForDebuggerMethodDef = mdMethodDefNil;
    IfFailRet(MetadataEnumerations::ForEachMethodWithName(trMDImport, W("get_ObjectIdForDebugger"), typeDef,
                                                          [&](mdMethodDef methodDef) -> HRESULT
    {
        objectIdForDebuggerMethodDef = methodDef;
        return S_CAN_EXIT; // Fast exit from the loop.
    }));

    if (objectIdForDebuggerMethodDef == mdMethodDefNil)
    {
        return E_FAIL;
    }

    // Call 'ObjectIdForDebugger' property getter ('get_ObjectIdForDebugger' method).
    ToRelease<ICorDebugFunction> trFunc;
    IfFailRet(trModule->GetFunctionFromToken(objectIdForDebuggerMethodDef, &trFunc));
    // Note, the result is kept as a local value until it is checked, so a failure leaves the output of the caller
    // unchanged.
    ToRelease<ICorDebugValue> trValueAsyncIdRef;
    // Note, builder (`this` value) could be a generic type - Task<TResult>, the type must be provided too.
    IfFailRet(EvalExec::CallFunction(pThread, trFunc, trType.GetPtr(), nullptr, trValue.GetRef(), 1,
                                     FormatSpecifier::ForceEvaluation, &trValueAsyncIdRef));

    // Note, a function without a result (for example, void) completes with CORDBG_S_FUNC_EVAL_HAS_NO_RESULT
    // and no value, so the result must be checked before use.
    if (trValueAsyncIdRef == nullptr)
    {
        return E_FAIL;
    }

    *ppValueAsyncIdRef = trValueAsyncIdRef.Detach();
    return S_OK;
}

// Set notification for wait completion - call SetNotificationForWaitCompletion() method for particular builder.
// [in] pThread - managed thread for evaluation;
// [in] pBuilderValue - builder value ('<>t__builder' field), used as 'this' for the method call;
HRESULT SetNotificationForWaitCompletion(ICorDebugThread *pThread, ICorDebugValue *pBuilderValue)
{
    HRESULT hr = S_OK;

    // Find SetNotificationForWaitCompletion() method.
    ToRelease<ICorDebugValue2> trValue2;
    IfFailRet(pBuilderValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trValue2)));
    ToRelease<ICorDebugType> trType;
    IfFailRet(trValue2->GetExactType(&trType));
    ToRelease<ICorDebugClass> trClass;
    IfFailRet(trType->GetClass(&trClass));
    mdTypeDef typeDef = mdTypeDefNil;
    IfFailRet(trClass->GetToken(&typeDef));

    ToRelease<ICorDebugModule> trModule;
    IfFailRet(trClass->GetModule(&trModule));
    ToRelease<IMetaDataImport> trMDImport;
    IfFailRet(trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

    mdMethodDef setNotificationMethodDef = mdMethodDefNil;
    IfFailRet(MetadataEnumerations::ForEachMethodWithName(trMDImport, W("SetNotificationForWaitCompletion"), typeDef,
                                                          [&](mdMethodDef methodDef) -> HRESULT
    {
        setNotificationMethodDef = methodDef;
        return S_CAN_EXIT; // Fast exit from the loop.
    }));

    if (setNotificationMethodDef == mdMethodDefNil)
    {
        return E_FAIL;
    }

    // Create boolean argument and set it to TRUE.
    ToRelease<ICorDebugValue> trNewBoolean;
    IfFailRet(EvalExec::CreateBooleanValue(pThread, &trNewBoolean, true));

    // Call this.<>t__builder.SetNotificationForWaitCompletion(TRUE).
    ToRelease<ICorDebugFunction> trFunc;
    IfFailRet(trModule->GetFunctionFromToken(setNotificationMethodDef, &trFunc));

    std::array<ICorDebugValue *, 2> argsValue{pBuilderValue, trNewBoolean.GetPtr()};
    // Note, builder (`this` value) could be a generic type - Task<TResult>, the type must be provided too.
    IfFailRet(EvalExec::CallFunction(pThread, trFunc, trType.GetPtr(), nullptr, argsValue.data(), 2,
                                     FormatSpecifier::ForceEvaluation, nullptr));

    return S_OK;
}

// Set up a breakpoint in the System.Threading.Tasks.Task.NotifyDebuggerOfWaitCompletion() method, which will be
// called at wait completion if notification was enabled by SetNotificationForWaitCompletion().
// Note, NotifyDebuggerOfWaitCompletion() will be called only once, since the notification flag
// will be automatically disabled inside the NotifyDebuggerOfWaitCompletion() method itself.
HRESULT CreateBreakpointIntoNotifyDebuggerOfWaitCompletion(ICorDebugThread *pThread)
{
    HRESULT hr = S_OK;
    static const std::string moduleFileName("System.Private.CoreLib.dll");
    static const WSTRING typeName(W("System.Threading.Tasks.Task"));
    static const WSTRING methodName(W("NotifyDebuggerOfWaitCompletion"));
    ToRelease<ICorDebugFunction> trFunc;
    IfFailRet(EvalMetadataHelpers::FindFunctionInModule(pThread, moduleFileName, typeName, methodName, &trFunc));

    ToRelease<ICorDebugModule> trModule;
    IfFailRet(trFunc->GetModule(&trModule));
    IfFailRet(trModule->GetBaseAddress(&GetPrivateCoreLibModAddress()));
    IfFailRet(trFunc->GetToken(&GetAsyncStepNotifyDebuggerMethodDef()));

    ToRelease<ICorDebugCode> trCode;
    IfFailRet(trFunc->GetILCode(&trCode));
    IfFailRet(trCode->CreateBreakpoint(0, &GetStepNotifyFuncBreakpoint()));

    return S_OK;
}

} // unnamed namespace

HRESULT SetupStep(ICorDebugThread *pThread, StepType stepType)
{
    HRESULT hr = S_OK;

    ToRelease<ICorDebugFrame> trFrame;
    IfFailRet(pThread->GetActiveFrame(&trFrame));
    if (trFrame == nullptr)
    {
        return E_FAIL;
    }

    mdMethodDef methodToken = mdMethodDefNil;
    IfFailRet(trFrame->GetFunctionToken(&methodToken));
    ToRelease<ICorDebugFunction> trFunc;
    IfFailRet(trFrame->GetFunction(&trFunc));
    CORDB_ADDRESS modAddress = 0;
    {
        ToRelease<ICorDebugModule> trModule;
        IfFailRet(trFunc->GetModule(&trModule));
        IfFailRet(trModule->GetBaseAddress(&modAddress));
    }

    if (!AsyncInfo::IsMethodHaveAwait(modAddress, methodToken))
    {
        return S_USE_SIMPLE_STEPPER; // use simple stepper instead
    }

    uint32_t ipOffset = 0;
    {
        ToRelease<ICorDebugILFrame> trILFrame;
        IfFailRet(trFrame->QueryInterface(IID_ICorDebugILFrame, reinterpret_cast<void **>(&trILFrame)));

        CorDebugMappingResult mappingResult = MAPPING_NO_INFO;
        IfFailRet(trILFrame->GetIP(&ipOffset, &mappingResult));
        if (mappingResult == MAPPING_UNMAPPED_ADDRESS || mappingResult == MAPPING_NO_INFO)
        {
            return E_FAIL;
        }
    }

    // If we are at the end of an async method with await blocks and doing step-in or step-over,
    // switch to step-out, so the whole NotifyDebuggerOfWaitCompletion magic happens.
    uint32_t lastIlOffset = 0;
    if (stepType != StepType::StepOut &&
        AsyncInfo::FindLastIlOffsetAwaitInfo(modAddress, methodToken, lastIlOffset) &&
        ipOffset >= lastIlOffset)
    {
        stepType = StepType::StepOut;
    }
    if (stepType == StepType::StepOut)
    {
        ToRelease<ICorDebugValue> trBuilderValue;
        IfFailRet(GetAsyncTBuilder(trFrame, &trBuilderValue));

        // If the method is "async void", the builder is "System.Runtime.CompilerServices.AsyncVoidMethodBuilder".
        // "If we are inside `async void` method, do normal step-out" from:
        // https://github.com/dotnet/runtime/blob/32d0360b73bd77256cc9a9314a3c4280a61ea9bc/src/mono/mono/component/debugger-engine.c#L1350
        std::string metadataTypeName;
        IfFailRet(MetadataHelpers::GetFQMDTypeNameByICorValue(trBuilderValue, metadataTypeName));
        if (metadataTypeName == "System.Runtime.CompilerServices.AsyncVoidMethodBuilder")
        {
            return SimpleStepper::SetupStep(pThread, StepType::StepOut);
        }

        IfFailRet(SetNotificationForWaitCompletion(pThread, trBuilderValue));

        // The notification breakpoint data is a part of the async stepper shared state, since the breakpoint
        // is used by the breakpoint callback on the callbacks worker thread.
        const std::scoped_lock lock(GetAsyncStepMutex());

        ToRelease<ICorDebugFunctionBreakpoint> &trStepNotifyFuncBreakpoint = GetStepNotifyFuncBreakpoint();
        CORDB_ADDRESS &privateCoreLibModAddress = GetPrivateCoreLibModAddress();
        mdMethodDef &asyncStepNotifyDebuggerMethodDef = GetAsyncStepNotifyDebuggerMethodDef();

        if (trStepNotifyFuncBreakpoint == nullptr ||
            privateCoreLibModAddress == 0 ||
            asyncStepNotifyDebuggerMethodDef == mdMethodDefNil)
        {
            // Release the stale notification breakpoint data (if any) before the new breakpoint is created,
            // so no active breakpoint is left behind and the breakpoint object could be re-created.
            if (trStepNotifyFuncBreakpoint != nullptr)
            {
                trStepNotifyFuncBreakpoint->Activate(FALSE);
            }
            trStepNotifyFuncBreakpoint.Free();
            GetStepNotifyBreakpointActive() = false;
            GetAsyncSteppingArmed().store(GetAsyncStep() != nullptr, std::memory_order_release);
            privateCoreLibModAddress = 0;
            asyncStepNotifyDebuggerMethodDef = mdMethodDefNil;

            if (FAILED(hr = CreateBreakpointIntoNotifyDebuggerOfWaitCompletion(pThread)))
            {
                return hr;
            }
        }
        IfFailRet(trStepNotifyFuncBreakpoint->Activate(TRUE));
        GetStepNotifyBreakpointActive() = true;
        GetAsyncSteppingArmed().store(true, std::memory_order_release);

        // Note, we don't create a stepper here, since all we need in case of a breakpoint is to call Continue() from
        // StepCommand().
        return S_OK;
    }

    PDB::AsyncAwaitInfoBlock awaitInfo;
    if (!AsyncInfo::FindNextAwaitInfo(modAddress, methodToken, ipOffset, awaitInfo))
    {
        return S_USE_SIMPLE_STEPPER; // use simple stepper instead
    }

    // We have stepped inside an async function with await, set up a breakpoint at the closest await's yieldOffset.
    // Two possible cases here:
    // 1. Step finished successfully - await code not reached.
    // 2. Breakpoint was reached - step reached await block, so we must switch to async step logic instead.

    // Build the whole state locally, so a failure below leaves no stale async step behind.
    // The lock is held across creation, so Cleanup()/DisableAll() cannot interleave with the commit.
    const std::scoped_lock lock(GetAsyncStepMutex());
    auto newAsyncStep = std::make_unique<AsyncStep>();
    newAsyncStep->m_threadId = Threads::GetId(pThread);
    newAsyncStep->m_initialStepType = stepType;
    newAsyncStep->m_resumeOffset = awaitInfo.resumeOffset;
    newAsyncStep->m_stepStatus = AsyncStepStatus::YieldOffsetBreakpoint;
    newAsyncStep->m_breakpoint.modAddress = modAddress;
    newAsyncStep->m_breakpoint.methodToken = methodToken;
    newAsyncStep->m_breakpoint.ilOffset = awaitInfo.yieldOffset;

    ToRelease<ICorDebugCode> trCode;
    ToRelease<ICorDebugFunctionBreakpoint> trFuncBreakpoint;
    IfFailRet(trFunc->GetILCode(&trCode));
    IfFailRet(trCode->CreateBreakpoint(newAsyncStep->m_breakpoint.ilOffset, &trFuncBreakpoint));
    IfFailRet(trFuncBreakpoint->Activate(TRUE));
    newAsyncStep->m_breakpoint.trFuncBreakpoint = std::move(trFuncBreakpoint);

    GetAsyncStep() = std::move(newAsyncStep);
    GetAsyncSteppingArmed().store(true, std::memory_order_release);

    return S_USE_SIMPLE_STEPPER; // use simple stepper instead
}

HRESULT ManagedCallbackStepComplete()
{
    // Fast path: no async step-related breakpoint is armed, so there is nothing to clean up for the async stepper.
    if (!GetAsyncSteppingArmed().load(std::memory_order_acquire))
    {
        return S_OK;
    }

    // In case an async method's first await breakpoint (yield offset) was enabled but not reached.
    const std::scoped_lock lock(GetAsyncStepMutex());
    if (GetAsyncStep())
    {
        GetAsyncStep().reset();
        // The wait completion notification doesn't depend on the async step, keep it armed if active.
        GetAsyncSteppingArmed().store(GetStepNotifyBreakpointActive(), std::memory_order_release);
    }

    return S_OK;
}

HRESULT DisableAll()
{
    // Fast path: no async step-related breakpoint is armed, so nothing could be disabled.
    if (!GetAsyncSteppingArmed().load(std::memory_order_acquire))
    {
        return S_OK;
    }

    const std::scoped_lock lock(GetAsyncStepMutex());

    GetAsyncStep().reset();
    if (GetStepNotifyBreakpointActive())
    {
        if (GetStepNotifyFuncBreakpoint() != nullptr)
        {
            GetStepNotifyFuncBreakpoint()->Activate(FALSE);
        }
        GetStepNotifyBreakpointActive() = false;
    }
    GetAsyncSteppingArmed().store(false, std::memory_order_release);

    return S_OK;
}

// Check if breakpoint is part of the async stepping routine and perform the next async stepping action if needed.
// [in] pThread - object that represents the thread that contains the breakpoint.
HRESULT ManagedCallbackBreakpoint(ICorDebugThread *pThread)
{
    // Fast path: no async step-related breakpoint is armed, so this breakpoint cannot be ours and
    // neither the mutex nor the frame inspection is needed (the common case for a breakpoint hit).
    if (!GetAsyncSteppingArmed().load(std::memory_order_acquire))
    {
        return S_OK;
    }

    const std::scoped_lock lock(GetAsyncStepMutex());

    HRESULT hr = S_OK;
    std::unique_ptr<AsyncStep> &asyncStep = GetAsyncStep();

    // The state could be changed by another thread between the fast path check and the lock acquisition.
    if (!asyncStep && !GetStepNotifyBreakpointActive())
    {
        return S_OK;
    }

    ToRelease<ICorDebugFrame> trFrame;
    mdMethodDef methodToken = mdMethodDefNil;
    if (FAILED(pThread->GetActiveFrame(&trFrame)) ||
        trFrame == nullptr ||
        FAILED(trFrame->GetFunctionToken(&methodToken)))
    {
        LOGE(log << "Failed to receive function token for async step");
        return E_FAIL;
    }
    // Check the method token before the module lookup, so unrelated breakpoints (the common case) don't pay
    // for extra debugger API calls. The module is still checked below, since a method token alone is not unique.
    if (asyncStep)
    {
        if (methodToken != asyncStep->m_breakpoint.methodToken)
        {
            // Async step was broken by another breakpoint, remove the async step-related breakpoint.
            // Same behavior as MS vsdbg has for stepping interrupted by a breakpoint.
            asyncStep.reset();
            // Note, the wait completion notification (if any) is disabled by the steppers DisableAll() call,
            // which is made for any user breakpoint stop, so only the lock-free flag must be updated here.
            GetAsyncSteppingArmed().store(GetStepNotifyBreakpointActive(), std::memory_order_release);
            return S_OK;
        }
    }
    else if (methodToken != GetAsyncStepNotifyDebuggerMethodDef())
    {
        // Without an async step, only the NotifyDebuggerOfWaitCompletion() breakpoint could be ours.
        return S_OK;
    }

    CORDB_ADDRESS modAddress = 0;
    ToRelease<ICorDebugFunction> trFunc;
    {
        ToRelease<ICorDebugModule> trModule;
        if (FAILED(trFrame->GetFunction(&trFunc)) ||
            FAILED(trFunc->GetModule(&trModule)) ||
            FAILED(trModule->GetBaseAddress(&modAddress)))
        {
            LOGE(log << "Failed to receive module address for async step");
            return E_FAIL;
        }
    }

    if (!asyncStep)
    {
        // Note the special case here, when we step out from an async method with await blocks
        // and NotifyDebuggerOfWaitCompletion magic happens with a breakpoint in this method.
        // Note, if we hit NotifyDebuggerOfWaitCompletion breakpoint, it's ours no matter which thread.

        if (modAddress != GetPrivateCoreLibModAddress())
        {
            return S_OK;
        }

        if (GetStepNotifyFuncBreakpoint() != nullptr)
        {
            GetStepNotifyFuncBreakpoint()->Activate(FALSE);
        }
        GetStepNotifyBreakpointActive() = false;
        GetAsyncSteppingArmed().store(false, std::memory_order_release);
        // Note, the notification flag will be reset automatically in the NotifyDebuggerOfWaitCompletion() method,
        // no need to call SetNotificationForWaitCompletion() with FALSE arg (at least, mono acts in the same way).

        // Update stepping request to the new thread/frame_count that we are continuing on
        // so continuing with normal step-out works as expected.
        IfFailRet(SimpleStepper::SetupStep(pThread, StepType::StepOut));
        return S_IGNORE;
    }

    if (modAddress != asyncStep->m_breakpoint.modAddress)
    {
        // Async step was broken by another breakpoint, remove the async step-related breakpoint.
        // Same behavior as MS vsdbg has for stepping interrupted by a breakpoint.
        asyncStep.reset();
        // Note, the wait completion notification (if any) is disabled by the steppers DisableAll() call,
        // which is made for any user breakpoint stop, so only the lock-free flag must be updated here.
        GetAsyncSteppingArmed().store(GetStepNotifyBreakpointActive(), std::memory_order_release);
        return S_OK;
    }

    uint32_t ipOffset = 0;
    {
        ToRelease<ICorDebugILFrame> trILFrame;
        CorDebugMappingResult mappingResult = MAPPING_NO_INFO;
        if (FAILED(trFrame->QueryInterface(IID_ICorDebugILFrame, reinterpret_cast<void **>(&trILFrame))) ||
            FAILED(trILFrame->GetIP(&ipOffset, &mappingResult)) ||
            mappingResult == MAPPING_UNMAPPED_ADDRESS ||
            mappingResult == MAPPING_NO_INFO)
        {
            LOGE(log << "Failed to receive current IP offset for async step");
            return E_FAIL;
        }
    }

    if (ipOffset != asyncStep->m_breakpoint.ilOffset)
    {
        // Async step was broken by another breakpoint, remove the async step-related breakpoint.
        // Same behavior as MS vsdbg has for stepping interrupted by a breakpoint.
        asyncStep.reset();
        GetAsyncSteppingArmed().store(GetStepNotifyBreakpointActive(), std::memory_order_release);
        return S_OK;
    }

    if (asyncStep->m_stepStatus == AsyncStepStatus::YieldOffsetBreakpoint)
    {
        // Note, in case of the first breakpoint for an async step, we must have the same thread.
        if (asyncStep->m_threadId != Threads::GetId(pThread))
        {
            // Parallel thread execution, skip it and continue async step routine.
            return S_IGNORE;
        }

        ToRelease<ICorDebugProcess> trProcess;
        IfFailRet(pThread->GetProcess(&trProcess));
        if (FAILED(hr = SimpleStepper::DisableAll(trProcess)))
        {
            // Not a fatal error for the async stepping routine itself: the yield breakpoint hit
            // already tells us that the step reached the await block.
            LOGE(log << "Could not disable simple steppers for async step");
        }

        // Create and activate the second breakpoint (resume offset) before changing the state,
        // so the state is switched to the resume offset only when the new breakpoint is ready.
        ToRelease<ICorDebugCode> trCode;
        ToRelease<ICorDebugFunctionBreakpoint> trResumeBreakpoint;
        if (FAILED(trFunc->GetILCode(&trCode)) ||
            FAILED(trCode->CreateBreakpoint(asyncStep->m_resumeOffset, &trResumeBreakpoint)) ||
            FAILED(trResumeBreakpoint->Activate(TRUE)))
        {
            LOGE(log << "Could not setup second breakpoint (resumeOffset) for await block");
            // The async step can't be continued, so remove it and fall back to the normal step,
            // in order to keep the user's stepping request functional.
            const StepType initialStepType = asyncStep->m_initialStepType;
            asyncStep.reset();
            GetAsyncSteppingArmed().store(GetStepNotifyBreakpointActive(), std::memory_order_release);
            IfFailRet(SimpleStepper::SetupStep(pThread, initialStepType));
            return S_IGNORE;
        }

        if (asyncStep->m_breakpoint.trFuncBreakpoint != nullptr)
        {
            asyncStep->m_breakpoint.trFuncBreakpoint->Activate(FALSE);
        }
        asyncStep->m_breakpoint.trFuncBreakpoint = std::move(trResumeBreakpoint);
        asyncStep->m_breakpoint.ilOffset = asyncStep->m_resumeOffset;
        asyncStep->m_stepStatus = AsyncStepStatus::ResumeOffsetBreakpoint;

        // Note, the async ID handle is kept as a local value until the handle type is checked,
        // so a failure does not leave an unusable handle in the async step state.
        // Note, we need only a strong or pinned handle here, which will not be invalidated on continue-break.
        CorDebugHandleType handleType = CorDebugHandleType::HANDLE_PINNED;
        ToRelease<ICorDebugValue> trValue;
        ToRelease<ICorDebugHandleValue> trHandleValueAsyncId;
        if (FAILED(GetAsyncIdReference(pThread, trFrame, &trValue)) ||
            FAILED(
                trValue->QueryInterface(IID_ICorDebugHandleValue, reinterpret_cast<void **>(&trHandleValueAsyncId))) ||
            FAILED(trHandleValueAsyncId->GetHandleType(&handleType)) ||
            (handleType != CorDebugHandleType::HANDLE_STRONG && handleType != CorDebugHandleType::HANDLE_PINNED))
        {
            LOGE(log << "Could not setup handle with async ID for await block");
        }
        else
        {
            asyncStep->m_trHandleValueAsyncId = std::move(trHandleValueAsyncId);
        }
    }
    else
    {
        // For the second breakpoint we could have 3 cases:
        // 1. We still have the initial thread, so there is no need to spend time and check asyncId.
        // 2. We have another thread with the same asyncId - the same execution of an async method.
        // 3. We have another thread with a different asyncId - parallel execution of an async method.
        const StepType initialStepType = asyncStep->m_initialStepType;
        if (asyncStep->m_threadId == Threads::GetId(pThread))
        {
            asyncStep.reset();
            GetAsyncSteppingArmed().store(GetStepNotifyBreakpointActive(), std::memory_order_release);
            IfFailRet(SimpleStepper::SetupStep(pThread, initialStepType));
            return S_IGNORE;
        }

        ToRelease<ICorDebugValue> trValueRef;
        ToRelease<ICorDebugValue> trValue;
        CORDB_ADDRESS currentAsyncId = 0;
        BOOL isNull = FALSE;
        if (FAILED(GetAsyncIdReference(pThread, trFrame, &trValueRef)) ||
            FAILED(EvalValueHelpers::DereferenceAndUnboxValue(trValueRef, &trValue, &isNull)) ||
            isNull != FALSE ||
            FAILED(trValue->GetAddress(&currentAsyncId)))
        {
            // Note, the unknown async ID (0) means that we continue stepping for this thread below.
            currentAsyncId = 0;
            LOGE(log << "Could not calculate current async ID for await block");
        }

        CORDB_ADDRESS prevAsyncId = 0;
        ToRelease<ICorDebugValue> trDereferencedValue;
        ToRelease<ICorDebugValue> trValueAsyncId;
        // Note, we could fail with m_trHandleValueAsyncId on a previous breakpoint for some reason.
        if ((asyncStep->m_trHandleValueAsyncId == nullptr) ||
            FAILED(asyncStep->m_trHandleValueAsyncId->Dereference(&trDereferencedValue)) ||
            FAILED(EvalValueHelpers::DereferenceAndUnboxValue(trDereferencedValue, &trValueAsyncId, &isNull)) ||
            isNull != FALSE ||
            FAILED(trValueAsyncId->GetAddress(&prevAsyncId)))
        {
            // Note, the unknown async ID (0) means that we continue stepping for this thread below.
            prevAsyncId = 0;
            LOGE(log << "Could not calculate previous async ID for await block");
        }

        // Note, 'currentAsyncId' and 'prevAsyncId' are 64-bit addresses, in our case they can't be 0.
        // If we can't detect the proper thread - continue stepping for this thread.
        if (currentAsyncId == prevAsyncId || currentAsyncId == 0 || prevAsyncId == 0)
        {
            asyncStep.reset();
            GetAsyncSteppingArmed().store(GetStepNotifyBreakpointActive(), std::memory_order_release);
            IfFailRet(SimpleStepper::SetupStep(pThread, initialStepType));
        }
    }

    return S_IGNORE;
}

void Cleanup()
{
    const std::scoped_lock lock(GetAsyncStepMutex());

    GetAsyncStep().reset();
    if (GetStepNotifyFuncBreakpoint() != nullptr)
    {
        // Deactivate the breakpoint before the release, so no active breakpoint is left behind.
        GetStepNotifyFuncBreakpoint()->Activate(FALSE);
    }
    GetStepNotifyFuncBreakpoint().Free();
    GetStepNotifyBreakpointActive() = false;
    GetAsyncSteppingArmed().store(false, std::memory_order_release);
    GetPrivateCoreLibModAddress() = 0;
    GetAsyncStepNotifyDebuggerMethodDef() = mdMethodDefNil;
}

} // namespace DNCDbg::AsyncStepper
