// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/steppers/steppers.h"
#include "config/config.h"
#include "debugger/steppers/stepper_async.h"
#include "debugger/steppers/stepper_simple.h"
#include "debuginfo/debuginfo.h"
#include "debuginfo/pdb.h"
#include "metadata/attributes.h"
#include "metadata/enumerations.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <array>

namespace dncdbg::Steppers
{

namespace
{

StepType &GetInitialStepType()
{
    static StepType initialStepType{StepType::StepOver};
    return initialStepType;
}

PDB::SequencePoint &GetStepStartSP()
{
    static PDB::SequencePoint stepStartSP;
    return stepStartSP;
}

// Previous step-in was made in a method that must not be stepped. We need to store this information in order to step in
// again as soon as we leave this method. Usually this is code related to step filtering, but in some cases we could
// also filter compiler-generated code and code covered by the StepThrough attribute.
bool &GetFilteredPrevStep()
{
    static bool filteredPrevStep{false};
    return filteredPrevStep;
}

} // unnamed namespace

HRESULT DisableAll(ICorDebugProcess *pProcess)
{
    // Both steppers must be disabled even if one of them fails, because an armed async stepping breakpoint would affect
    // the debugger after the step. The simple stepper failure takes precedence, if any.
    const HRESULT simpleStatus = SimpleStepper::DisableAll(pProcess);
    const HRESULT asyncStatus = AsyncStepper::DisableAll();
    return FAILED(simpleStatus) ? simpleStatus : asyncStatus;
}

HRESULT DisableAll(ICorDebugAppDomain *pAppDomain)
{
    HRESULT hr = S_OK;
    ToRelease<ICorDebugProcess> trProcess;
    IfFailRet(pAppDomain->GetProcess(&trProcess));
    return DisableAll(trProcess);
}

HRESULT DisableAllSimpleSteppers(ICorDebugProcess *pProcess)
{
    return SimpleStepper::DisableAll(pProcess);
}

HRESULT SetupStep(ICorDebugThread *pThread, StepType stepType)
{
    HRESULT hr = S_OK;
    GetFilteredPrevStep() = false;
    GetInitialStepType() = stepType;

    ToRelease<ICorDebugProcess> trProcess;
    IfFailRet(pThread->GetProcess(&trProcess));
    DisableAll(trProcess);
    trProcess.Free();

    ToRelease<ICorDebugFrame> trFrame;
    IfFailRet(pThread->GetActiveFrame(&trFrame));
    if (trFrame == nullptr)
    {
        return E_FAIL;
    }

    IfFailRet(DebugInfo::GetSequencePointByFrame(trFrame, GetStepStartSP()));

    hr = AsyncStepper::SetupStep(pThread, stepType);
    if (hr == S_USE_SIMPLE_STEPPER)
    {
        return SimpleStepper::SetupStep(pThread, stepType);
    }

    return hr;
}

HRESULT ManagedCallbackBreakpoint(ICorDebugAppDomain *pAppDomain, ICorDebugThread *pThread)
{
    HRESULT hr = S_OK;
    // Check async stepping-related breakpoints first: the user can't set up breakpoints at await block yield or resume
    // offsets manually, so async stepping-related breakpoints are not part of any user breakpoint-related data (which
    // will be checked in a separate thread, see code below).
    IfFailRet(AsyncStepper::ManagedCallbackBreakpoint(pThread));
    if (hr == S_IGNORE)
    {
        return S_IGNORE;
    }

    return SimpleStepper::ManagedCallbackBreakpoint(pAppDomain, pThread);
}

HRESULT ManagedCallbackStepComplete(ICorDebugThread *pThread, CorDebugStepReason reason)
{
    // From ECMA-335. Stored as non-owning views, so lookups do not allocate on the stepping hot path.
    static constexpr std::array operatorMethodNames{
        // clang-format off
        // Cast operators
        WSTRING_VIEW{W("op_Implicit")},
        WSTRING_VIEW{W("op_Explicit")},
        // Unary operators
        WSTRING_VIEW{W("op_Decrement")},                    // --
        WSTRING_VIEW{W("op_Increment")},                    // ++
        WSTRING_VIEW{W("op_UnaryNegation")},                // - (unary)
        WSTRING_VIEW{W("op_UnaryPlus")},                    // + (unary)
        WSTRING_VIEW{W("op_LogicalNot")},                   // !
        WSTRING_VIEW{W("op_True")},                         // Not defined
        WSTRING_VIEW{W("op_False")},                        // Not defined
        WSTRING_VIEW{W("op_AddressOf")},                    // & (unary)
        WSTRING_VIEW{W("op_OnesComplement")},               // ~
        WSTRING_VIEW{W("op_PointerDereference")},           // * (unary)
        // Binary operators
        WSTRING_VIEW{W("op_Addition")},                     // + (binary)
        WSTRING_VIEW{W("op_Subtraction")},                  // - (binary)
        WSTRING_VIEW{W("op_Multiply")},                     // * (binary)
        WSTRING_VIEW{W("op_Division")},                     // /
        WSTRING_VIEW{W("op_Modulus")},                      // %
        WSTRING_VIEW{W("op_ExclusiveOr")},                  // ^
        WSTRING_VIEW{W("op_BitwiseAnd")},                   // & (binary)
        WSTRING_VIEW{W("op_BitwiseOr")},                    // |
        WSTRING_VIEW{W("op_LogicalAnd")},                   // &&
        WSTRING_VIEW{W("op_LogicalOr")},                    // ||
        WSTRING_VIEW{W("op_Assign")},                       // Not defined (= is not the same)
        WSTRING_VIEW{W("op_LeftShift")},                    // <<
        WSTRING_VIEW{W("op_RightShift")},                   // >>
        WSTRING_VIEW{W("op_SignedRightShift")},             // Not defined
        WSTRING_VIEW{W("op_UnsignedRightShift")},           // Not defined
        WSTRING_VIEW{W("op_Equality")},                     // ==
        WSTRING_VIEW{W("op_GreaterThan")},                  // >
        WSTRING_VIEW{W("op_LessThan")},                     // <
        WSTRING_VIEW{W("op_Inequality")},                   // !=
        WSTRING_VIEW{W("op_GreaterThanOrEqual")},           // >=
        WSTRING_VIEW{W("op_LessThanOrEqual")},              // <=
        WSTRING_VIEW{W("op_UnsignedRightShiftAssignment")}, // Not defined
        WSTRING_VIEW{W("op_MemberSelection")},              // ->
        WSTRING_VIEW{W("op_RightShiftAssignment")},         // >>=
        WSTRING_VIEW{W("op_MultiplicationAssignment")},     // *=
        WSTRING_VIEW{W("op_PointerToMemberSelection")},     // ->*
        WSTRING_VIEW{W("op_SubtractionAssignment")},        // -=
        WSTRING_VIEW{W("op_ExclusiveOrAssignment")},        // ^=
        WSTRING_VIEW{W("op_LeftShiftAssignment")},          // <<=
        WSTRING_VIEW{W("op_ModulusAssignment")},            // %=
        WSTRING_VIEW{W("op_AdditionAssignment")},           // +=
        WSTRING_VIEW{W("op_BitwiseAndAssignment")},         // &=
        WSTRING_VIEW{W("op_BitwiseOrAssignment")},          // |=
        WSTRING_VIEW{W("op_Comma")},                        // ,
        WSTRING_VIEW{W("op_DivisionAssignment")}            // /=
        // clang-format on
    };

    // All operator method names start with this prefix, so a single comparison rejects any other method name
    // before the operator name lookup.
    static constexpr WSTRING_VIEW operatorMethodPrefix(W("op_"));

    HRESULT hr = S_OK;

    const StepType initialStepType = GetInitialStepType();
    bool &filteredPrevStep = GetFilteredPrevStep();

    ToRelease<ICorDebugFrame> trFrame;
    IfFailRet(pThread->GetActiveFrame(&trFrame));
    if (trFrame == nullptr)
    {
        return E_FAIL;
    }

    ToRelease<ICorDebugFunction> trFunction;
    IfFailRet(trFrame->GetFunction(&trFunction));

    mdMethodDef methodDef = mdMethodDefNil;
    IfFailRet(trFunction->GetToken(&methodDef));

    // The module is required by the "next user code" scan below in any case, so resolve it once here and pass it
    // to the DebugInfo helpers instead of letting them query it from the frame again.
    ToRelease<ICorDebugModule> trModule;
    IfFailRet(trFunction->GetModule(&trModule));
    trFunction.Free();

    const bool checkStepFiltering = Config::GetStepFiltering() && reason == CorDebugStepReason::STEP_CALL;
    const bool justMyCode = Config::GetJustMyCode();

    // Metadata is needed only for the step filtering and attribute checks, so the metadata interface and the method
    // name are not queried for any other step completion.
    // Includes the null terminator, fits the longest operator name (op_UnsignedRightShiftAssignment).
    static constexpr ULONG nameBufferSize = 32;
    std::array<WCHAR, nameBufferSize> szMethodName{};
    ULONG methodNameLength = 0; // Excludes the null terminator, 0 if the name doesn't fit the buffer.
    mdTypeDef typeDef = mdTypeDefNil;
    ToRelease<IMetaDataImport> trMDImport;
    if (checkStepFiltering || !justMyCode)
    {
        IfFailRet(trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

        ULONG methodNameSize = 0; // Includes the null terminator.
        IfFailRet(trMDImport->GetMethodProps(methodDef, &typeDef, szMethodName.data(), nameBufferSize, &methodNameSize,
                                             nullptr, nullptr, nullptr, nullptr, nullptr));
        if (methodNameSize > 0 && methodNameSize <= nameBufferSize)
        {
            methodNameLength = methodNameSize - 1;
        }
    }

    const auto methodShouldBeFiltered = [&]() -> bool
    {
        // Note, this lambda is called only for STEP_CALL completions (see checkStepFiltering above).

        if (methodNameLength > operatorMethodPrefix.size())
        {
            const WSTRING_VIEW methodNameView(szMethodName.data(), methodNameLength);
            if (methodNameView.substr(0, operatorMethodPrefix.size()) == operatorMethodPrefix)
            {
                for (const WSTRING_VIEW &operatorName : operatorMethodNames)
                {
                    if (operatorName == methodNameView)
                    {
                        return true;
                    }
                }
            }
        }

        bool propertyMatched = false;
        MetadataEnumerations::ForEachProperty(trMDImport, typeDef, [&](mdProperty propertyDef) -> HRESULT
        {
            mdMethodDef mdSetter = mdMethodDefNil;
            mdMethodDef mdGetter = mdMethodDefNil;
            if (FAILED(trMDImport->GetPropertyProps(propertyDef, nullptr, nullptr, 0, nullptr, nullptr, nullptr,
                                                    nullptr, nullptr, nullptr, nullptr, &mdSetter, &mdGetter, nullptr,
                                                    0, nullptr)) ||
                (mdSetter != methodDef && mdGetter != methodDef))
            {
                return S_OK; // Return success to continue walking.
            }

            propertyMatched = true;
            return S_CAN_EXIT; // Fast exit from the loop.
        });

        return propertyMatched;
    };

    // https://docs.microsoft.com/en-us/visualstudio/debugger/navigating-through-code-with-the-debugger?view=vs-2019#BKMK_Step_into_properties_and_operators_in_managed_code
    // The debugger steps over properties and operators in managed code by default. In most cases, this provides a
    // better debugging experience.
    if (checkStepFiltering && methodShouldBeFiltered())
    {
        IfFailRet(SimpleStepper::SetupStep(pThread, StepType::StepOut));
        filteredPrevStep = true;
        return S_IGNORE;
    }

    const bool prevFilteredPrevStep = filteredPrevStep;
    filteredPrevStep = false;

    ToRelease<ICorDebugILFrame> trILFrame;
    IfFailRet(trFrame->QueryInterface(IID_ICorDebugILFrame, reinterpret_cast<void **>(&trILFrame)));
    CorDebugMappingResult mappingResult = MAPPING_NO_INFO;
    uint32_t ipOffset = 0;
    IfFailRet(trILFrame->GetIP(&ipOffset, &mappingResult));
    trILFrame.Free();
    if (mappingResult == MAPPING_UNMAPPED_ADDRESS || mappingResult == MAPPING_NO_INFO)
    {
        return E_FAIL;
    }

    // Same behavior as MS vsdbg and MSVS C# debugger have - step only for code with PDB loaded (no matter JMC enabled
    // or not by user).
    uint32_t ilNextUserCodeOffset = 0;
    hr = DebugInfo::GetNextUserCodeILOffset(trModule, methodDef, ipOffset, ilNextUserCodeOffset);
    if (SUCCEEDED(hr))
    {
        if (reason == CorDebugStepReason::STEP_NORMAL)
        {
            if (ipOffset != ilNextUserCodeOffset)
            {
                // Step completed on some compiler-generated (non-user) code inside user code (for example, `finally`
                // block related code)
                IfFailRet(SimpleStepper::SetupStep(pThread, initialStepType));
                return S_IGNORE;
            }
            else
            {
                // Step completed on the same location in source as it was started; this happens when some user code
                // block has several SequencePoints for the same line (for example, `using` related code could mix
                // user/compiler-generated code for the same line).
                CORDB_ADDRESS modAddress = 0;
                IfFailRet(trModule->GetBaseAddress(&modAddress));
                PDB::SequencePoint sp;
                IfFailRet(DebugInfo::GetSequencePointByILOffset(modAddress, methodDef, ipOffset, sp));
                const PDB::SequencePoint &stepStartSP = GetStepStartSP();
                if (sp.startLine == stepStartSP.startLine &&
                    sp.startColumn == stepStartSP.startColumn &&
                    sp.endLine == stepStartSP.endLine &&
                    sp.endColumn == stepStartSP.endColumn &&
                    sp.sourceFileIndex == stepStartSP.sourceFileIndex)
                {
                    IfFailRet(SimpleStepper::SetupStep(pThread, initialStepType));
                    return S_IGNORE;
                }
            }
        }
        // Current IL offset is less than the IL offset of the next user code line (for example, step-in into an async
        // method)
        else if (reason == CorDebugStepReason::STEP_CALL && ipOffset < ilNextUserCodeOffset)
        {
            IfFailRet(SimpleStepper::SetupStep(pThread, StepType::StepOver));
            return S_IGNORE;
        }
        // returned from filtered method
        else if (reason == CorDebugStepReason::STEP_RETURN && prevFilteredPrevStep)
        {
            IfFailRet(SimpleStepper::SetupStep(pThread, StepType::StepIn));
            return S_IGNORE;
        }
    }
    else if (hr == CORDBG_E_CODE_NOT_AVAILABLE) // no user code available after ipOffset
    {
        IfFailRet(SimpleStepper::SetupStep(pThread, initialStepType));
        // In case step-in will return from the method and no user code was called in the user module, step-in again.
        filteredPrevStep = true;
        return S_IGNORE;
    }
    else // Note, in case of a JMC-enabled step, ManagedCallbackStepComplete() is called only for user module code.
    {
        return hr;
    }

    // Care about attributes for "JMC disabled" case.
    if (!justMyCode)
    {
        const WSTRING &stepThrough = DebuggerAttribute::GetStepThrough();
        if (HasAttribute(trMDImport, typeDef, stepThrough) ||
            HasAttribute(trMDImport, methodDef, DebuggerAttribute::GetHidden()) ||
            HasAttribute(trMDImport, methodDef, stepThrough))
        {
            IfFailRet(SimpleStepper::SetupStep(pThread, StepType::StepIn));
            // In case step-in will return from the filtered method and no user code was called, step-in again.
            filteredPrevStep = true;

            return S_IGNORE;
        }
    }

    // Note, reset steppers right before return only.
    SimpleStepper::ManagedCallbackStepComplete();
    AsyncStepper::ManagedCallbackStepComplete();

    return S_OK;
}

void Cleanup()
{
    GetInitialStepType() = StepType::StepOver;
    GetStepStartSP() = PDB::SequencePoint{};
    GetFilteredPrevStep() = false;

    SimpleStepper::Cleanup();
    AsyncStepper::Cleanup();
}

} // namespace dncdbg::Steppers
