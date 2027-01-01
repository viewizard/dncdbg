// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Steppers facade (src/debugger/steppers/steppers.cpp): the setup of the stepping request of a thread, the breakpoint
// callback that checks whether a breakpoint hit belongs to the pending step, the step complete callback that
// continues a step over compiler-generated code, over filtered properties and operators and over code covered by
// the debugger attributes, the deactivation of the steppers and the cleanup of the step state.
//
// The facade hides the simple and the async steppers from the rest of the debugger code, so the tests replace the
// simple stepper, the async stepper and the debug info layer with the doubles of steppers_test_stub.cpp and check
// which layers the facade called, with which arguments and in which order. The debuggee is served by the fake
// debugger API objects of steppers_test_util.h, and the metadata of the module is served by
// MetadataTestUtil::FakeMetaDataImport, so a test describes the method of the frame, its declaring type, the
// properties of the declaring type and the debugger attributes of the type and the method directly.
//
// The facade keeps the step state in process-wide variables, so the fixture releases the state and restores the
// debugger options before and after every test, and the doubles of the tests start in their default state.

#include "config/config.h"
#include "debugger/steppers/steppers.h"
#include "unit-tests/debugger/steppers/steppers_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include "utils/hresult.h"
#include "utils/utf.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace
{

namespace Config = DNCDbg::Config;
namespace Steppers = DNCDbg::Steppers;

using DNCDbg::S_IGNORE;
using DNCDbg::S_USE_SIMPLE_STEPPER;
using DNCDbg::StepType;
using DNCDbg::WSTRING;

using MetadataTestUtil::FakeMetaDataImport;

using SteppersTestUtil::FakeAppDomain;
using SteppersTestUtil::FakeFrame;
using SteppersTestUtil::FakeFunction;
using SteppersTestUtil::FakeModule;
using SteppersTestUtil::FakeProcess;
using SteppersTestUtil::FakeThread;
using SteppersTestUtil::GetStub;
using SteppersTestUtil::SteppersStub;

// The base address of the module of the tests.
constexpr CORDB_ADDRESS testModuleBaseAddress = 0x10000000U;

// The IL offset of the instruction pointer of the frame under test.
constexpr uint32_t testIpOffset = 12;

// The sequence point of the statement where the step starts and the sequence point of another statement that the
// step completes on. The statements are on different lines of the same source file.
constexpr DNCDbg::PDB::SequencePoint stepStartSequencePoint{10, 5, 12, 9, 0, 3};
constexpr DNCDbg::PDB::SequencePoint nextSequencePoint{14, 5, 14, 20, 0, 3};

// The names of the debugger attributes that the facade checks for a step with Just My Code disabled, and of another
// debugger attribute that the facade does not filter the step for.
constexpr const WCHAR *pStepThroughAttributeName = W("System.Diagnostics.DebuggerStepThroughAttribute");
constexpr const WCHAR *pHiddenAttributeName = W("System.Diagnostics.DebuggerHiddenAttribute");
constexpr const WCHAR *pNonUserCodeAttributeName = W("System.Diagnostics.DebuggerNonUserCodeAttribute");

// The method token of a method that the metadata of the tests does not declare.
constexpr mdMethodDef unknownMethodToken = 0x06000099U;

// Checks that the doubles of the layers below the facade recorded exactly the given calls, in the given order.
void ExpectCallLog(std::initializer_list<std::string_view> expected)
{
    EXPECT_EQ(GetStub().callLog, std::vector<std::string_view>(expected));
}

// Clears the calls that the doubles recorded so far, so a test checks the calls of the next operation only.
void ClearCallLog()
{
    GetStub().callLog.clear();
}

// The fixture of the steppers facade tests. The fixture builds the debuggee of the stopped thread: the thread with
// its process and the active frame, the frame with its function and the instruction pointer, the function of the
// module and the module with its metadata import. The metadata import declares the type and the method of the frame,
// so the facade reads the method name, the properties of the type and the debugger attributes of the type and the
// method from the metadata of the tests.
//
// Every test starts with Just My Code and step filtering enabled, as the debugger is configured by default, with a
// method that is not filtered, and with the step that starts on the statement of the step start sequence point and
// completes on another statement of the user code, so a step completes unless a test configures another behavior.
class SteppersFacadeTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        Steppers::Cleanup();
        GetStub() = SteppersStub{};

        Config::SetJustMyCode(true);
        Config::SetStepFiltering(true);

        m_typeDef = m_metaDataImport.AddTypeDef(W("Namespace.TestClass"));
        m_methodDef = m_metaDataImport.AddMethodDef(m_typeDef, W("TestMethod"));

        m_module.baseAddress = testModuleBaseAddress;
        m_module.pMetaDataImport = &m_metaDataImport;
        m_function.pModule = &m_module;
        m_function.token = m_methodDef;
        m_frame.pFunction = &m_function;
        m_frame.ipOffset = testIpOffset;
        m_thread.pProcess = &m_process;
        m_thread.pActiveFrame = m_frame.AsFrame();
        m_appDomain.pProcess = &m_process;

        SteppersStub &stub = GetStub();
        // The async stepper requests the simple stepper for a method without await blocks, so the facade sets up the
        // simple stepper of the thread by default.
        stub.asyncSetupStepResult = S_USE_SIMPLE_STEPPER;
        stub.frameSequencePoint = stepStartSequencePoint;
        stub.nextUserCodeILOffset = testIpOffset;
        stub.sequencePoint = nextSequencePoint;
    }

    void TearDown() override
    {
        Steppers::Cleanup();
        GetStub() = SteppersStub{};
        Config::SetJustMyCode(true);
        Config::SetStepFiltering(true);
    }

  public:

    // Adds a method with the given name to the type of the tests and makes it the method of the frame.
    void SetMethodName(const WSTRING &name)
    {
        m_methodDef = m_metaDataImport.AddMethodDef(m_typeDef, name);
        m_function.token = m_methodDef;
    }

    // Adds a custom attribute with the given attribute type name to the metadata of the token `token`.
    void AddAttribute(mdToken token, const WCHAR *pAttributeTypeName)
    {
        const mdTypeDef attributeTypeDef = m_metaDataImport.AddTypeDef(pAttributeTypeName);
        const mdMemberRef attributeCtor = m_metaDataImport.AddMemberRef(attributeTypeDef, W(".ctor"));
        m_metaDataImport.AddCustomAttribute(token, attributeCtor, {});
    }

    // Requests the step setup of the thread under test.
    [[nodiscard]] HRESULT SetupStep(StepType stepType = StepType::StepOver)
    {
        return Steppers::SetupStep(&m_thread, stepType);
    }

    // Reports the step completion of the thread under test.
    [[nodiscard]] HRESULT StepComplete(CorDebugStepReason reason = STEP_NORMAL)
    {
        return Steppers::ManagedCallbackStepComplete(&m_thread, reason);
    }

    // Reports a breakpoint hit of the thread under test.
    [[nodiscard]] HRESULT HitBreakpoint()
    {
        return Steppers::ManagedCallbackBreakpoint(&m_appDomain, &m_thread);
    }

    // Reports the step completion of the thread under test and checks that the facade continues the step: the simple
    // stepper is set up with the given step for the thread, and the steppers of the completed step are not reset.
    void ExpectStepContinues(StepType stepType, CorDebugStepReason reason = STEP_NORMAL)
    {
        const size_t setupRequests = GetStub().simpleSetupStepRequests.size();
        const size_t simpleResets = GetStub().simpleStepCompleteCalls;
        const size_t asyncResets = GetStub().asyncStepCompleteCalls;

        EXPECT_EQ(StepComplete(reason), S_IGNORE);
        ASSERT_EQ(GetStub().simpleSetupStepRequests.size(), setupRequests + 1);
        const SteppersStub::SetupStepRequest &request = GetStub().simpleSetupStepRequests.at(setupRequests);
        EXPECT_EQ(request.pThread, &m_thread);
        EXPECT_EQ(request.stepType, stepType);
        EXPECT_EQ(GetStub().simpleStepCompleteCalls, simpleResets);
        EXPECT_EQ(GetStub().asyncStepCompleteCalls, asyncResets);
    }

    // Reports the step completion of the thread under test and checks that the facade completes the step: the facade
    // sets up no other step and resets the state of the steppers of the completed step.
    void ExpectStepCompletes(CorDebugStepReason reason = STEP_NORMAL)
    {
        const size_t setupRequests = GetStub().simpleSetupStepRequests.size();
        const size_t simpleResets = GetStub().simpleStepCompleteCalls;
        const size_t asyncResets = GetStub().asyncStepCompleteCalls;

        EXPECT_EQ(StepComplete(reason), S_OK);
        EXPECT_EQ(GetStub().simpleSetupStepRequests.size(), setupRequests);
        EXPECT_EQ(GetStub().simpleStepCompleteCalls, simpleResets + 1);
        EXPECT_EQ(GetStub().asyncStepCompleteCalls, asyncResets + 1);
    }

    // The metadata import of the module of the tests, the type of the tests and the method of the frame.
    FakeMetaDataImport m_metaDataImport;
    mdTypeDef m_typeDef{mdTypeDefNil};
    mdMethodDef m_methodDef{mdMethodDefNil};

    // The debuggee of the tests: the process, the application domain of the process, the thread of the process with
    // its active frame, the frame with its function and the function with its module.
    FakeProcess m_process;
    FakeAppDomain m_appDomain;
    FakeThread m_thread;
    FakeFrame m_frame;
    FakeFunction m_function;
    FakeModule m_module;
};

} // unnamed namespace

// -----------------------------------------------------------------------------
// SetupStep()
// -----------------------------------------------------------------------------

TEST_F(SteppersFacadeTest, SetupStepDisablesSteppersBeforeStepping)
{
    EXPECT_EQ(SetupStep(), S_OK);

    ExpectCallLog({"simple_stepper.disable_all", "async_stepper.disable_all", "debug_info.get_sequence_point_by_frame",
                   "async_stepper.setup_step", "simple_stepper.setup_step"});

    EXPECT_EQ(m_thread.getProcessCalls, 1U);
    ASSERT_EQ(GetStub().simpleDisableAllRequests.size(), 1U);
    EXPECT_EQ(GetStub().simpleDisableAllRequests.at(0), &m_process);
    ASSERT_EQ(GetStub().getSequencePointByFrameRequests.size(), 1U);
    EXPECT_EQ(GetStub().getSequencePointByFrameRequests.at(0), m_frame.AsFrame());
    ASSERT_EQ(GetStub().asyncSetupStepRequests.size(), 1U);
    EXPECT_EQ(GetStub().asyncSetupStepRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().asyncSetupStepRequests.at(0).stepType, StepType::StepOver);
    ASSERT_EQ(GetStub().simpleSetupStepRequests.size(), 1U);
    EXPECT_EQ(GetStub().simpleSetupStepRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().simpleSetupStepRequests.at(0).stepType, StepType::StepOver);
}

TEST_F(SteppersFacadeTest, SetupStepStepsWithRequestedStepType)
{
    for (const StepType stepType : {StepType::StepIn, StepType::StepOver, StepType::StepOut})
    {
        SCOPED_TRACE(std::to_string(static_cast<int>(stepType)));
        GetStub().asyncSetupStepRequests.clear();
        GetStub().simpleSetupStepRequests.clear();

        EXPECT_EQ(SetupStep(stepType), S_OK);
        ASSERT_EQ(GetStub().asyncSetupStepRequests.size(), 1U);
        EXPECT_EQ(GetStub().asyncSetupStepRequests.at(0).stepType, stepType);
        ASSERT_EQ(GetStub().simpleSetupStepRequests.size(), 1U);
        EXPECT_EQ(GetStub().simpleSetupStepRequests.at(0).stepType, stepType);
    }
}

TEST_F(SteppersFacadeTest, SetupStepKeepsAsyncStepWhenAsyncStepperSucceeds)
{
    GetStub().asyncSetupStepResult = S_OK;

    EXPECT_EQ(SetupStep(), S_OK);
    EXPECT_TRUE(GetStub().simpleSetupStepRequests.empty());
}

TEST_F(SteppersFacadeTest, SetupStepReturnsAsyncStepperResult)
{
    GetStub().asyncSetupStepResult = S_FALSE;

    EXPECT_EQ(SetupStep(), S_FALSE);
    EXPECT_TRUE(GetStub().simpleSetupStepRequests.empty());
}

TEST_F(SteppersFacadeTest, SetupStepReportsAsyncStepperFailure)
{
    GetStub().asyncSetupStepResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    EXPECT_TRUE(GetStub().simpleSetupStepRequests.empty());
}

TEST_F(SteppersFacadeTest, SetupStepReportsSimpleStepperFailure)
{
    GetStub().simpleSetupStepResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    ASSERT_EQ(GetStub().simpleSetupStepRequests.size(), 1U);
    EXPECT_EQ(GetStub().simpleSetupStepRequests.at(0).pThread, &m_thread);
}

TEST_F(SteppersFacadeTest, SetupStepReportsFailureWhenProcessRequestFails)
{
    m_thread.getProcessResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    ExpectCallLog({});
    EXPECT_EQ(m_thread.getActiveFrameCalls, 0U);
}

TEST_F(SteppersFacadeTest, SetupStepReportsFailureWhenActiveFrameRequestFails)
{
    m_thread.getActiveFrameResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    ExpectCallLog({"simple_stepper.disable_all", "async_stepper.disable_all"});
    EXPECT_TRUE(GetStub().getSequencePointByFrameRequests.empty());
    EXPECT_TRUE(GetStub().asyncSetupStepRequests.empty());
}

TEST_F(SteppersFacadeTest, SetupStepReportsFailureWhenThreadHasNoActiveFrame)
{
    m_thread.pActiveFrame = nullptr;

    EXPECT_EQ(SetupStep(), E_FAIL);
    ExpectCallLog({"simple_stepper.disable_all", "async_stepper.disable_all"});
    EXPECT_TRUE(GetStub().getSequencePointByFrameRequests.empty());
    EXPECT_TRUE(GetStub().asyncSetupStepRequests.empty());
}

TEST_F(SteppersFacadeTest, SetupStepReportsFailureWhenSequencePointRequestFails)
{
    GetStub().getSequencePointByFrameResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    EXPECT_TRUE(GetStub().asyncSetupStepRequests.empty());
    EXPECT_TRUE(GetStub().simpleSetupStepRequests.empty());
}

TEST_F(SteppersFacadeTest, SetupStepStepsWhenSteppersCannotBeDisabled)
{
    GetStub().simpleDisableAllResult = E_FAIL;
    GetStub().asyncDisableAllResult = E_FAIL;

    // The deactivation is made on a best-effort basis, so a failed deactivation of the previous step does not stop
    // the setup of the new step.
    EXPECT_EQ(SetupStep(), S_OK);
    EXPECT_EQ(GetStub().simpleDisableAllRequests.size(), 1U);
    EXPECT_EQ(GetStub().asyncDisableAllCalls, 1U);
}

TEST_F(SteppersFacadeTest, SetupStepResetsFilteredPrevStep)
{
    Config::SetJustMyCode(false);
    AddAttribute(m_methodDef, pStepThroughAttributeName);

    // The step into the method marked with the step through attribute continues the step in.
    ASSERT_EQ(StepComplete(), S_IGNORE);
    ASSERT_EQ(SetupStep(), S_OK);

    // The new step drops the filtered previous step, so the return from the method completes the step.
    Config::SetJustMyCode(true);
    ExpectStepCompletes(STEP_RETURN);
}

// -----------------------------------------------------------------------------
// DisableAll()
// -----------------------------------------------------------------------------

TEST_F(SteppersFacadeTest, DisableAllDisablesBothSteppers)
{
    EXPECT_EQ(Steppers::DisableAll(&m_process), S_OK);

    ExpectCallLog({"simple_stepper.disable_all", "async_stepper.disable_all"});
    ASSERT_EQ(GetStub().simpleDisableAllRequests.size(), 1U);
    EXPECT_EQ(GetStub().simpleDisableAllRequests.at(0), &m_process);
}

TEST_F(SteppersFacadeTest, DisableAllReportsSimpleStepperFailure)
{
    GetStub().simpleDisableAllResult = E_FAIL;

    // The async stepper is disabled even though the simple stepper failed.
    EXPECT_EQ(Steppers::DisableAll(&m_process), E_FAIL);
    ExpectCallLog({"simple_stepper.disable_all", "async_stepper.disable_all"});
}

TEST_F(SteppersFacadeTest, DisableAllReportsSimpleStepperFailureWhenBothSteppersFail)
{
    GetStub().simpleDisableAllResult = E_FAIL;
    GetStub().asyncDisableAllResult = E_INVALIDARG;

    // The simple stepper failure takes precedence over the async stepper failure.
    EXPECT_EQ(Steppers::DisableAll(&m_process), E_FAIL);
    ExpectCallLog({"simple_stepper.disable_all", "async_stepper.disable_all"});
}

TEST_F(SteppersFacadeTest, DisableAllReportsAsyncStepperFailure)
{
    GetStub().asyncDisableAllResult = E_FAIL;

    EXPECT_EQ(Steppers::DisableAll(&m_process), E_FAIL);
    ExpectCallLog({"simple_stepper.disable_all", "async_stepper.disable_all"});
}

TEST_F(SteppersFacadeTest, DisableAllDomainDisablesSteppersOfProcess)
{
    EXPECT_EQ(Steppers::DisableAll(&m_appDomain), S_OK);

    EXPECT_EQ(m_appDomain.getProcessCalls, 1U);
    ExpectCallLog({"simple_stepper.disable_all", "async_stepper.disable_all"});
    ASSERT_EQ(GetStub().simpleDisableAllRequests.size(), 1U);
    EXPECT_EQ(GetStub().simpleDisableAllRequests.at(0), &m_process);
}

TEST_F(SteppersFacadeTest, DisableAllDomainReportsFailureWhenProcessRequestFails)
{
    m_appDomain.getProcessResult = E_INVALIDARG;

    EXPECT_EQ(Steppers::DisableAll(&m_appDomain), E_INVALIDARG);
    ExpectCallLog({});
}

TEST_F(SteppersFacadeTest, DisableAllDomainReportsStepperFailure)
{
    GetStub().asyncDisableAllResult = E_FAIL;

    EXPECT_EQ(Steppers::DisableAll(&m_appDomain), E_FAIL);
    ExpectCallLog({"simple_stepper.disable_all", "async_stepper.disable_all"});
}

TEST_F(SteppersFacadeTest, DisableAllSimpleSteppersDisablesSimpleStepper)
{
    EXPECT_EQ(Steppers::DisableAllSimpleSteppers(&m_process), S_OK);

    ExpectCallLog({"simple_stepper.disable_all"});
    ASSERT_EQ(GetStub().simpleDisableAllRequests.size(), 1U);
    EXPECT_EQ(GetStub().simpleDisableAllRequests.at(0), &m_process);
}

TEST_F(SteppersFacadeTest, DisableAllSimpleSteppersReportsSimpleStepperFailure)
{
    GetStub().simpleDisableAllResult = E_FAIL;

    EXPECT_EQ(Steppers::DisableAllSimpleSteppers(&m_process), E_FAIL);
    ExpectCallLog({"simple_stepper.disable_all"});
}

// -----------------------------------------------------------------------------
// ManagedCallbackBreakpoint()
// -----------------------------------------------------------------------------

TEST_F(SteppersFacadeTest, BreakpointIsCheckedByBothSteppers)
{
    EXPECT_EQ(HitBreakpoint(), S_OK);

    ExpectCallLog({"async_stepper.managed_callback_breakpoint", "simple_stepper.managed_callback_breakpoint"});
    ASSERT_EQ(GetStub().asyncBreakpointRequests.size(), 1U);
    EXPECT_EQ(GetStub().asyncBreakpointRequests.at(0), &m_thread);
    ASSERT_EQ(GetStub().simpleBreakpointRequests.size(), 1U);
    EXPECT_EQ(GetStub().simpleBreakpointRequests.at(0).pAppDomain, &m_appDomain);
    EXPECT_EQ(GetStub().simpleBreakpointRequests.at(0).pThread, &m_thread);
}

TEST_F(SteppersFacadeTest, BreakpointIsIgnoredWhenAsyncStepperReportsIgnore)
{
    GetStub().asyncBreakpointResult = S_IGNORE;

    EXPECT_EQ(HitBreakpoint(), S_IGNORE);
    ExpectCallLog({"async_stepper.managed_callback_breakpoint"});
}

TEST_F(SteppersFacadeTest, BreakpointReportsAsyncStepperFailure)
{
    GetStub().asyncBreakpointResult = E_FAIL;

    EXPECT_EQ(HitBreakpoint(), E_FAIL);
    ExpectCallLog({"async_stepper.managed_callback_breakpoint"});
}

TEST_F(SteppersFacadeTest, BreakpointIsCheckedBySimpleStepperForOtherAsyncStepperSuccessCode)
{
    GetStub().asyncBreakpointResult = S_FALSE;
    GetStub().simpleBreakpointResult = S_IGNORE;

    EXPECT_EQ(HitBreakpoint(), S_IGNORE);
    ExpectCallLog({"async_stepper.managed_callback_breakpoint", "simple_stepper.managed_callback_breakpoint"});
}

TEST_F(SteppersFacadeTest, BreakpointReportsSimpleStepperFailure)
{
    GetStub().simpleBreakpointResult = E_FAIL;

    EXPECT_EQ(HitBreakpoint(), E_FAIL);
    ExpectCallLog({"async_stepper.managed_callback_breakpoint", "simple_stepper.managed_callback_breakpoint"});
}

// -----------------------------------------------------------------------------
// ManagedCallbackStepComplete() - the active frame and the module
// -----------------------------------------------------------------------------

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenActiveFrameRequestFails)
{
    m_thread.getActiveFrameResult = E_FAIL;

    EXPECT_EQ(StepComplete(), E_FAIL);
    ExpectCallLog({});
}

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenThreadHasNoActiveFrame)
{
    m_thread.pActiveFrame = nullptr;

    EXPECT_EQ(StepComplete(), E_FAIL);
    ExpectCallLog({});
}

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenFunctionRequestFails)
{
    m_frame.getFunctionResult = E_FAIL;

    EXPECT_EQ(StepComplete(), E_FAIL);
    ExpectCallLog({});
}

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenFunctionTokenRequestFails)
{
    m_function.getTokenResult = E_FAIL;

    EXPECT_EQ(StepComplete(), E_FAIL);
    ExpectCallLog({});
}

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenModuleRequestFails)
{
    m_function.getModuleResult = E_FAIL;

    EXPECT_EQ(StepComplete(), E_FAIL);
    ExpectCallLog({});
}

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenILFrameIsUnavailable)
{
    m_frame.supportsILFrame = false;
    ASSERT_EQ(SetupStep(), S_OK);

    // The request fails with the error of the QueryInterface() call of the frame.
    EXPECT_EQ(StepComplete(), E_NOINTERFACE);
    EXPECT_EQ(m_frame.getIPCalls, 0U);
}

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenInstructionPointerRequestFails)
{
    m_frame.getIPResult = E_FAIL;
    ASSERT_EQ(SetupStep(), S_OK);

    EXPECT_EQ(StepComplete(), E_FAIL);
    EXPECT_TRUE(GetStub().getNextUserCodeILOffsetRequests.empty());
}

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenInstructionPointerIsUnmapped)
{
    ASSERT_EQ(SetupStep(), S_OK);

    for (const CorDebugMappingResult mappingResult : {MAPPING_UNMAPPED_ADDRESS, MAPPING_NO_INFO})
    {
        SCOPED_TRACE(std::to_string(static_cast<int>(mappingResult)));
        m_frame.mappingResult = mappingResult;

        EXPECT_EQ(StepComplete(), E_FAIL);
        EXPECT_TRUE(GetStub().getNextUserCodeILOffsetRequests.empty());
    }
}

// -----------------------------------------------------------------------------
// ManagedCallbackStepComplete() - the metadata of the method
// -----------------------------------------------------------------------------

TEST_F(SteppersFacadeTest, StepCompleteSkipsMetadataForUserCodeStepWithJmcEnabled)
{
    ASSERT_EQ(SetupStep(), S_OK);

    ExpectStepCompletes();

    // Just My Code is enabled and the step does not call a method, so the metadata of the method is not needed.
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 0U);
    EXPECT_TRUE(m_metaDataImport.requestedAttributeNames.empty());
}

TEST_F(SteppersFacadeTest, StepCompleteQueriesMetadataForStepCallWithStepFiltering)
{
    ASSERT_EQ(SetupStep(), S_OK);

    ExpectStepCompletes(STEP_CALL);

    // The step filtering reads the method name and the properties of the type, but the debugger attributes are not
    // checked, since Just My Code is enabled.
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
    EXPECT_TRUE(m_metaDataImport.requestedAttributeNames.empty());
}

TEST_F(SteppersFacadeTest, StepCompleteQueriesMetadataForStepWithoutJmc)
{
    Config::SetJustMyCode(false);
    ASSERT_EQ(SetupStep(), S_OK);

    ExpectStepCompletes();

    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
}

TEST_F(SteppersFacadeTest, StepCompleteSkipsMetadataWhenStepFilteringIsDisabled)
{
    Config::SetStepFiltering(false);
    ASSERT_EQ(SetupStep(), S_OK);

    ExpectStepCompletes(STEP_CALL);

    // The step filtering is disabled and Just My Code is enabled, so the metadata of the method is not needed.
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 0U);
}

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenMetadataInterfaceRequestFails)
{
    m_module.getMetaDataInterfaceResult = E_FAIL;

    EXPECT_EQ(StepComplete(STEP_CALL), E_FAIL);
    EXPECT_EQ(m_frame.getIPCalls, 0U);
}

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenMethodPropsRequestFails)
{
    m_function.token = unknownMethodToken;

    // The metadata of the tests does not declare the method of the frame, so the request fails with the error of the
    // metadata import.
    EXPECT_EQ(StepComplete(STEP_CALL), E_INVALIDARG);
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
    EXPECT_EQ(m_frame.getIPCalls, 0U);
}

// -----------------------------------------------------------------------------
// ManagedCallbackStepComplete() - the step filtering
// -----------------------------------------------------------------------------

TEST_F(SteppersFacadeTest, StepCompleteStepsOverOperatorMethod)
{
    for (const WCHAR *pOperatorName :
         {// Cast operators
          W("op_Implicit"), W("op_Explicit"),
          // Unary operators
          W("op_Decrement"), W("op_Increment"), W("op_UnaryNegation"), W("op_UnaryPlus"), W("op_LogicalNot"),
          W("op_True"), W("op_False"), W("op_AddressOf"), W("op_OnesComplement"), W("op_PointerDereference"),
          // Binary operators
          W("op_Addition"), W("op_Subtraction"), W("op_Multiply"), W("op_Division"), W("op_Modulus"),
          W("op_ExclusiveOr"), W("op_BitwiseAnd"), W("op_BitwiseOr"), W("op_LogicalAnd"), W("op_LogicalOr"),
          W("op_Assign"), W("op_LeftShift"), W("op_RightShift"), W("op_SignedRightShift"), W("op_UnsignedRightShift"),
          W("op_Equality"), W("op_GreaterThan"), W("op_LessThan"), W("op_Inequality"), W("op_GreaterThanOrEqual"),
          W("op_LessThanOrEqual"), W("op_UnsignedRightShiftAssignment"), W("op_MemberSelection"),
          W("op_RightShiftAssignment"), W("op_MultiplicationAssignment"), W("op_PointerToMemberSelection"),
          W("op_SubtractionAssignment"), W("op_ExclusiveOrAssignment"), W("op_LeftShiftAssignment"),
          W("op_ModulusAssignment"), W("op_AdditionAssignment"), W("op_BitwiseAndAssignment"),
          W("op_BitwiseOrAssignment"), W("op_Comma"), W("op_DivisionAssignment")})
    {
        SCOPED_TRACE(DNCDbg::ToUtf8(pOperatorName));
        SetMethodName(pOperatorName);
        GetStub().simpleSetupStepRequests.clear();

        ExpectStepContinues(StepType::StepOut, STEP_CALL);
    }
}

TEST_F(SteppersFacadeTest, StepCompleteCompletesStepForMethodWithOperatorPrefix)
{
    for (const WCHAR *pMethodName : {W("op_"), W("op_Unknown"), W("op_addition"), W("addition"), W("Methodop_Addition"),
                                     W("op_UnsignedRightShiftAssignmentX")})
    {
        SCOPED_TRACE(DNCDbg::ToUtf8(pMethodName));
        SetMethodName(pMethodName);

        // The whole method name is compared with the operator names, and a method name that does not fit the name
        // buffer of the facade is not filtered even if it starts with an operator name.
        ExpectStepCompletes(STEP_CALL);
    }
}

TEST_F(SteppersFacadeTest, StepCompleteStepsOverPropertyGetter)
{
    m_metaDataImport.AddPropertyDef(m_typeDef, W("TestProperty"), mdMethodDefNil, m_methodDef);

    ExpectStepContinues(StepType::StepOut, STEP_CALL);
}

TEST_F(SteppersFacadeTest, StepCompleteStepsOverPropertySetter)
{
    m_metaDataImport.AddPropertyDef(m_typeDef, W("TestProperty"), m_methodDef, mdMethodDefNil);

    ExpectStepContinues(StepType::StepOut, STEP_CALL);
}

TEST_F(SteppersFacadeTest, StepCompleteCompletesStepForPropertyOfAnotherMethod)
{
    const mdMethodDef otherMethodDef = m_metaDataImport.AddMethodDef(m_typeDef, W("OtherMethod"));
    m_metaDataImport.AddPropertyDef(m_typeDef, W("TestProperty"), otherMethodDef, otherMethodDef);

    ExpectStepCompletes(STEP_CALL);
}

TEST_F(SteppersFacadeTest, StepCompleteCompletesStepForPropertyWithoutAccessors)
{
    m_metaDataImport.AddPropertyDef(m_typeDef, W("TestProperty"));

    ExpectStepCompletes(STEP_CALL);
}

TEST_F(SteppersFacadeTest, StepCompleteCompletesStepForPropertyOfAnotherType)
{
    const mdTypeDef otherTypeDef = m_metaDataImport.AddTypeDef(W("Namespace.OtherClass"));
    m_metaDataImport.AddPropertyDef(otherTypeDef, W("TestProperty"), m_methodDef, m_methodDef);

    // The property is declared by a type other than the type of the method, so it does not filter the step.
    ExpectStepCompletes(STEP_CALL);
}

TEST_F(SteppersFacadeTest, StepCompleteCompletesStepWhenPropertyPropsRequestFails)
{
    m_metaDataImport.AddPropertyDef(m_typeDef, W("TestProperty"), mdMethodDefNil, m_methodDef);
    m_metaDataImport.getPropertyPropsResult = E_FAIL;

    // The accessors of the property cannot be read, so the property does not filter the step.
    ExpectStepCompletes(STEP_CALL);
}

TEST_F(SteppersFacadeTest, StepCompleteCompletesStepWhenPropertyEnumerationFails)
{
    m_metaDataImport.AddPropertyDef(m_typeDef, W("TestProperty"), mdMethodDefNil, m_methodDef);
    m_metaDataImport.enumPropertiesResult = E_FAIL;

    // The properties of the type cannot be enumerated, so the step is not filtered.
    ExpectStepCompletes(STEP_CALL);
}

TEST_F(SteppersFacadeTest, StepCompleteSkipsStepFilteringForOtherStepReasons)
{
    SetMethodName(W("op_Addition"));

    for (const CorDebugStepReason reason :
         {STEP_NORMAL, STEP_RETURN, STEP_EXCEPTION_FILTER, STEP_EXCEPTION_HANDLER, STEP_INTERCEPT, STEP_EXIT})
    {
        SCOPED_TRACE(std::to_string(static_cast<int>(reason)));

        ExpectStepCompletes(reason);
    }

    // The step filtering reads the metadata only for a step completion of a call.
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 0U);
}

TEST_F(SteppersFacadeTest, StepCompleteCompletesStepCallForOperatorWithStepFilteringDisabled)
{
    Config::SetJustMyCode(false);
    Config::SetStepFiltering(false);
    SetMethodName(W("op_Addition"));

    // The step filtering is disabled, so the operator does not filter the step call and the properties of the type
    // are not enumerated, but the metadata of the method is read for the debugger attributes check.
    ExpectStepCompletes(STEP_CALL);
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
    EXPECT_TRUE(m_metaDataImport.requestedEnumBatchSizes.empty());
}

TEST_F(SteppersFacadeTest, StepCompleteStepsOverOperatorMethodWithJmcDisabled)
{
    Config::SetJustMyCode(false);
    SetMethodName(W("op_Addition"));

    // The step filtering is checked before the debugger attributes, so the operator is stepped over even though
    // Just My Code is disabled.
    ExpectStepContinues(StepType::StepOut, STEP_CALL);
    EXPECT_TRUE(m_metaDataImport.requestedAttributeNames.empty());
}

TEST_F(SteppersFacadeTest, StepCompleteStepsInAgainAfterFilteredOperatorReturns)
{
    SetMethodName(W("op_Addition"));

    ExpectStepContinues(StepType::StepOut, STEP_CALL);

    // The step out of the operator completes on the return from the operator, so the step in of the caller is made.
    ExpectStepContinues(StepType::StepIn, STEP_RETURN);
}

TEST_F(SteppersFacadeTest, StepCompleteClearsFilteredPrevStepOfCompletedStep)
{
    SetMethodName(W("op_Addition"));

    ExpectStepContinues(StepType::StepOut, STEP_CALL);

    // The step completes on the statement of the caller, which drops the filtered previous step.
    ExpectStepCompletes();

    // The filtered previous step was dropped, so the return from the method completes the step instead of step in.
    ExpectStepCompletes(STEP_RETURN);
}

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenFilteredStepSetupFails)
{
    SetMethodName(W("op_Addition"));
    GetStub().simpleSetupStepResult = E_FAIL;

    // The setup of the step-out of the operator fails, so the step completion fails and the steppers of the
    // completed step are not reset.
    EXPECT_EQ(StepComplete(STEP_CALL), E_FAIL);
    ASSERT_EQ(GetStub().simpleSetupStepRequests.size(), 1U);
    EXPECT_EQ(GetStub().simpleSetupStepRequests.at(0).stepType, StepType::StepOut);
    EXPECT_EQ(GetStub().simpleStepCompleteCalls, 0U);
    EXPECT_EQ(GetStub().asyncStepCompleteCalls, 0U);

    // The failed step does not arm the filtered previous step, so the return from the method completes the step.
    SetMethodName(W("TestMethod"));
    ExpectStepCompletes(STEP_RETURN);
}

// -----------------------------------------------------------------------------
// ManagedCallbackStepComplete() - the user code of the method
// -----------------------------------------------------------------------------

TEST_F(SteppersFacadeTest, StepCompleteContinuesStepOnCompilerGeneratedCode)
{
    ASSERT_EQ(SetupStep(StepType::StepIn), S_OK);
    GetStub().nextUserCodeILOffset = testIpOffset + 4;

    // The instruction pointer is not at the next user code of the method, so the step continues with the step type
    // that was requested on the step setup.
    ExpectStepContinues(StepType::StepIn);
    EXPECT_TRUE(GetStub().getSequencePointByILOffsetRequests.empty());
}

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenContinuedStepSetupFails)
{
    ASSERT_EQ(SetupStep(StepType::StepIn), S_OK);
    GetStub().nextUserCodeILOffset = testIpOffset + 4;
    GetStub().simpleSetupStepResult = E_FAIL;

    // The setup of the continued step fails, so the step completion fails and the steppers of the completed step
    // are not reset.
    const size_t setupRequests = GetStub().simpleSetupStepRequests.size();
    const size_t simpleResets = GetStub().simpleStepCompleteCalls;
    const size_t asyncResets = GetStub().asyncStepCompleteCalls;

    EXPECT_EQ(StepComplete(), E_FAIL);
    ASSERT_EQ(GetStub().simpleSetupStepRequests.size(), setupRequests + 1);
    EXPECT_EQ(GetStub().simpleSetupStepRequests.at(setupRequests).stepType, StepType::StepIn);
    EXPECT_EQ(GetStub().simpleStepCompleteCalls, simpleResets);
    EXPECT_EQ(GetStub().asyncStepCompleteCalls, asyncResets);
}

TEST_F(SteppersFacadeTest, StepCompleteContinuesStepOnSameSequencePoint)
{
    ASSERT_EQ(SetupStep(StepType::StepIn), S_OK);
    GetStub().sequencePoint = stepStartSequencePoint;

    // The statement at the instruction pointer has the source range of the step start statement, so the step
    // continues.
    ExpectStepContinues(StepType::StepIn);

    ASSERT_EQ(GetStub().getNextUserCodeILOffsetRequests.size(), 1U);
    EXPECT_EQ(GetStub().getNextUserCodeILOffsetRequests.at(0).pModule, &m_module);
    EXPECT_EQ(GetStub().getNextUserCodeILOffsetRequests.at(0).methodToken, m_methodDef);
    EXPECT_EQ(GetStub().getNextUserCodeILOffsetRequests.at(0).ilOffset, testIpOffset);
    ASSERT_EQ(GetStub().getSequencePointByILOffsetRequests.size(), 1U);
    EXPECT_EQ(GetStub().getSequencePointByILOffsetRequests.at(0).modAddress, testModuleBaseAddress);
    EXPECT_EQ(GetStub().getSequencePointByILOffsetRequests.at(0).methodToken, m_methodDef);
    EXPECT_EQ(GetStub().getSequencePointByILOffsetRequests.at(0).ilOffset, testIpOffset);
}

TEST_F(SteppersFacadeTest, StepCompleteIgnoresILOffsetOfSameSequencePoint)
{
    ASSERT_EQ(SetupStep(), S_OK);
    GetStub().sequencePoint = stepStartSequencePoint;
    GetStub().sequencePoint.ilOffset = testIpOffset + 4;

    // The facade compares only the source range of the statements, so the different IL offset of the sequence point
    // does not complete the step.
    ExpectStepContinues(StepType::StepOver);
}

TEST_F(SteppersFacadeTest, StepCompleteCompletesStepOnMovedSequencePoint)
{
    ASSERT_EQ(SetupStep(), S_OK);

    ExpectStepCompletes();
    EXPECT_EQ(m_module.getBaseAddressCalls, 1U);
}

TEST_F(SteppersFacadeTest, StepCompleteCompletesStepWhenSequencePointFieldChanges)
{
    ASSERT_EQ(SetupStep(), S_OK);

    const std::array<DNCDbg::PDB::SequencePoint, 5> changedSequencePoints{
        DNCDbg::PDB::SequencePoint{11, 5, 12, 9, 0, 3},  // start line
        DNCDbg::PDB::SequencePoint{10, 6, 12, 9, 0, 3},  // start column
        DNCDbg::PDB::SequencePoint{10, 5, 13, 9, 0, 3},  // end line
        DNCDbg::PDB::SequencePoint{10, 5, 12, 10, 0, 3}, // end column
        DNCDbg::PDB::SequencePoint{10, 5, 12, 9, 0, 4},  // source file index
    };

    for (size_t i = 0; i < changedSequencePoints.size(); ++i)
    {
        SCOPED_TRACE(std::to_string(i));
        GetStub().sequencePoint = changedSequencePoints.at(i);

        ExpectStepCompletes();
    }
}

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenSequencePointRequestFails)
{
    ASSERT_EQ(SetupStep(), S_OK);
    GetStub().getSequencePointByILOffsetResult = E_FAIL;

    EXPECT_EQ(StepComplete(), E_FAIL);
    ASSERT_EQ(GetStub().getSequencePointByILOffsetRequests.size(), 1U);

    // The failed step completion does not reset the steppers.
    EXPECT_EQ(GetStub().simpleStepCompleteCalls, 0U);
    EXPECT_EQ(GetStub().asyncStepCompleteCalls, 0U);
}

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenModuleBaseAddressRequestFails)
{
    ASSERT_EQ(SetupStep(), S_OK);
    m_module.getBaseAddressResult = E_FAIL;

    EXPECT_EQ(StepComplete(), E_FAIL);
    EXPECT_TRUE(GetStub().getSequencePointByILOffsetRequests.empty());
}

TEST_F(SteppersFacadeTest, StepCompleteStepsOverCompilerGeneratedCodeOfStepCall)
{
    ASSERT_EQ(SetupStep(StepType::StepIn), S_OK);
    GetStub().nextUserCodeILOffset = testIpOffset + 4;

    // The instruction pointer is before the next user code of the method (for example, a step into an async
    // method), so the step continues with a step over, no matter which step was requested.
    ExpectStepContinues(StepType::StepOver, STEP_CALL);
}

TEST_F(SteppersFacadeTest, StepCompleteCompletesStepCallAtUserCode)
{
    Config::SetStepFiltering(false);
    ASSERT_EQ(SetupStep(), S_OK);

    for (const uint32_t nextUserCodeILOffset : {testIpOffset, testIpOffset - 4})
    {
        SCOPED_TRACE(std::to_string(nextUserCodeILOffset));
        GetStub().nextUserCodeILOffset = nextUserCodeILOffset;

        // The instruction pointer is at or after the next user code of the method, so the call step completes.
        ExpectStepCompletes(STEP_CALL);
    }
}

TEST_F(SteppersFacadeTest, StepCompleteCompletesStepReturnWithoutFilteredStep)
{
    ASSERT_EQ(SetupStep(), S_OK);

    ExpectStepCompletes(STEP_RETURN);
}

TEST_F(SteppersFacadeTest, StepCompleteContinuesStepWhenNoUserCodeIsAvailable)
{
    ASSERT_EQ(SetupStep(StepType::StepIn), S_OK);
    GetStub().getNextUserCodeILOffsetResult = CORDBG_E_CODE_NOT_AVAILABLE;

    // No user code is available after the instruction pointer, so the step continues with the step type that was
    // requested on the step setup.
    ExpectStepContinues(StepType::StepIn);

    // The step in must be made again in case it returns from the method without a call of the user code.
    GetStub().getNextUserCodeILOffsetResult = S_OK;
    ExpectStepContinues(StepType::StepIn, STEP_RETURN);
}

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenUnavailableCodeStepSetupFails)
{
    ASSERT_EQ(SetupStep(StepType::StepIn), S_OK);
    GetStub().getNextUserCodeILOffsetResult = CORDBG_E_CODE_NOT_AVAILABLE;
    GetStub().simpleSetupStepResult = E_FAIL;

    // The setup of the step in of the method without user code fails, so the step completion fails and the steppers
    // of the completed step are not reset.
    const size_t setupRequests = GetStub().simpleSetupStepRequests.size();
    const size_t simpleResets = GetStub().simpleStepCompleteCalls;
    const size_t asyncResets = GetStub().asyncStepCompleteCalls;

    EXPECT_EQ(StepComplete(), E_FAIL);
    ASSERT_EQ(GetStub().simpleSetupStepRequests.size(), setupRequests + 1);
    EXPECT_EQ(GetStub().simpleSetupStepRequests.at(setupRequests).stepType, StepType::StepIn);
    EXPECT_EQ(GetStub().simpleStepCompleteCalls, simpleResets);
    EXPECT_EQ(GetStub().asyncStepCompleteCalls, asyncResets);

    // The failed step does not arm the filtered previous step, so the return from the method completes the step.
    GetStub().getNextUserCodeILOffsetResult = S_OK;
    GetStub().simpleSetupStepResult = S_OK;
    ExpectStepCompletes(STEP_RETURN);
}

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenNextUserCodeRequestFails)
{
    ASSERT_EQ(SetupStep(), S_OK);
    GetStub().getNextUserCodeILOffsetResult = E_FAIL;

    EXPECT_EQ(StepComplete(), E_FAIL);

    // The failed step completion does not reset the steppers.
    EXPECT_EQ(GetStub().simpleStepCompleteCalls, 0U);
    EXPECT_EQ(GetStub().asyncStepCompleteCalls, 0U);
    EXPECT_TRUE(GetStub().getSequencePointByILOffsetRequests.empty());
}

TEST_F(SteppersFacadeTest, StepCompleteCompletesStepForOtherSuccessCodeOfNextUserCodeRequest)
{
    ASSERT_EQ(SetupStep(), S_OK);
    GetStub().getNextUserCodeILOffsetResult = S_FALSE;

    // The next user code request succeeded, so the step completes on the user code of the method.
    ExpectStepCompletes();
}

// -----------------------------------------------------------------------------
// ManagedCallbackStepComplete() - the debugger attributes
// -----------------------------------------------------------------------------

TEST_F(SteppersFacadeTest, StepCompleteStepsIntoMethodWithHiddenAttribute)
{
    Config::SetJustMyCode(false);
    AddAttribute(m_methodDef, pHiddenAttributeName);
    ASSERT_EQ(SetupStep(), S_OK);

    ExpectStepContinues(StepType::StepIn);
}

TEST_F(SteppersFacadeTest, StepCompleteStepsIntoMethodWithHiddenAttributeForStepCall)
{
    Config::SetJustMyCode(false);
    AddAttribute(m_methodDef, pHiddenAttributeName);
    ASSERT_EQ(SetupStep(), S_OK);

    // With Just My Code disabled, the debugger attributes filter a step call as well.
    ExpectStepContinues(StepType::StepIn, STEP_CALL);

    // The step in returns from the filtered method, so the step in of the caller is made.
    ExpectStepContinues(StepType::StepIn, STEP_RETURN);
}

TEST_F(SteppersFacadeTest, StepCompleteStepsIntoMethodWithStepThroughAttribute)
{
    Config::SetJustMyCode(false);
    AddAttribute(m_methodDef, pStepThroughAttributeName);
    ASSERT_EQ(SetupStep(), S_OK);

    ExpectStepContinues(StepType::StepIn);
}

TEST_F(SteppersFacadeTest, StepCompleteStepsIntoTypeWithStepThroughAttribute)
{
    Config::SetJustMyCode(false);
    AddAttribute(m_typeDef, pStepThroughAttributeName);
    ASSERT_EQ(SetupStep(), S_OK);

    ExpectStepContinues(StepType::StepIn);

    // The type is checked first, so the method attributes are not requested after the type attribute matched.
    ASSERT_EQ(m_metaDataImport.requestedAttributeObjects.size(), 1U);
    EXPECT_EQ(m_metaDataImport.requestedAttributeObjects.at(0), m_typeDef);
}

TEST_F(SteppersFacadeTest, StepCompleteChecksDebuggerAttributesOfTypeAndMethod)
{
    Config::SetJustMyCode(false);
    ASSERT_EQ(SetupStep(), S_OK);

    ExpectStepCompletes();

    // The type is checked for the step through attribute, then the method is checked for the hidden and the step
    // through attributes.
    const std::vector<WSTRING> expectedNames{WSTRING(pStepThroughAttributeName), WSTRING(pHiddenAttributeName),
                                             WSTRING(pStepThroughAttributeName)};
    EXPECT_EQ(m_metaDataImport.requestedAttributeNames, expectedNames);
    const std::vector<mdToken> expectedObjects{m_typeDef, m_methodDef, m_methodDef};
    EXPECT_EQ(m_metaDataImport.requestedAttributeObjects, expectedObjects);
}

TEST_F(SteppersFacadeTest, StepCompleteCompletesStepForOtherDebuggerAttribute)
{
    Config::SetJustMyCode(false);
    AddAttribute(m_methodDef, pNonUserCodeAttributeName);
    ASSERT_EQ(SetupStep(), S_OK);

    ExpectStepCompletes();
}

TEST_F(SteppersFacadeTest, StepCompleteCompletesStepForTypeWithHiddenAttribute)
{
    Config::SetJustMyCode(false);
    AddAttribute(m_typeDef, pHiddenAttributeName);
    ASSERT_EQ(SetupStep(), S_OK);

    // The type attribute check covers the step through attribute only, so a type marked with the hidden attribute
    // does not filter the step.
    ExpectStepCompletes();
}

TEST_F(SteppersFacadeTest, StepCompleteIgnoresDebuggerAttributesWithJmcEnabled)
{
    AddAttribute(m_methodDef, pHiddenAttributeName);
    AddAttribute(m_typeDef, pStepThroughAttributeName);
    ASSERT_EQ(SetupStep(), S_OK);

    // Just My Code is enabled, so the debugger attributes do not filter the step.
    ExpectStepCompletes();
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 0U);
}

TEST_F(SteppersFacadeTest, StepCompleteStepsInAgainAfterFilteredMethodReturns)
{
    Config::SetJustMyCode(false);
    AddAttribute(m_methodDef, pStepThroughAttributeName);
    ASSERT_EQ(SetupStep(), S_OK);

    // The step into the method marked with the step through attribute continues with a step in.
    ExpectStepContinues(StepType::StepIn);

    // The step in returns from the filtered method, so the step in of the caller is made.
    ExpectStepContinues(StepType::StepIn, STEP_RETURN);
}

TEST_F(SteppersFacadeTest, StepCompleteReportsFailureWhenAttributeStepSetupFails)
{
    Config::SetJustMyCode(false);
    AddAttribute(m_methodDef, pStepThroughAttributeName);
    ASSERT_EQ(SetupStep(), S_OK);
    GetStub().simpleSetupStepResult = E_FAIL;

    // The setup of the step in of the method marked with the step through attribute fails, so the step completion
    // fails and the steppers of the completed step are not reset.
    const size_t setupRequests = GetStub().simpleSetupStepRequests.size();
    const size_t simpleResets = GetStub().simpleStepCompleteCalls;
    const size_t asyncResets = GetStub().asyncStepCompleteCalls;

    EXPECT_EQ(StepComplete(), E_FAIL);
    ASSERT_EQ(GetStub().simpleSetupStepRequests.size(), setupRequests + 1);
    EXPECT_EQ(GetStub().simpleSetupStepRequests.at(setupRequests).stepType, StepType::StepIn);
    EXPECT_EQ(GetStub().simpleStepCompleteCalls, simpleResets);
    EXPECT_EQ(GetStub().asyncStepCompleteCalls, asyncResets);

    // The failed step does not arm the filtered previous step, so the return from the method completes the step.
    GetStub().simpleSetupStepResult = S_OK;
    Config::SetJustMyCode(true);
    ExpectStepCompletes(STEP_RETURN);
}

// -----------------------------------------------------------------------------
// ManagedCallbackStepComplete() - the state of the steppers
// -----------------------------------------------------------------------------

TEST_F(SteppersFacadeTest, StepCompleteResetsSteppersAfterUserCodeStep)
{
    ASSERT_EQ(SetupStep(), S_OK);
    ClearCallLog();

    ExpectStepCompletes();

    // The simple stepper is reset before the async stepper, and only after the statement of the completed step was
    // resolved.
    ExpectCallLog({"debug_info.get_next_user_code_il_offset", "debug_info.get_sequence_point_by_il_offset",
                   "simple_stepper.managed_callback_step_complete", "async_stepper.managed_callback_step_complete"});
}

// -----------------------------------------------------------------------------
// Cleanup()
// -----------------------------------------------------------------------------

TEST_F(SteppersFacadeTest, CleanupResetsSteppers)
{
    ASSERT_EQ(SetupStep(), S_OK);
    ClearCallLog();

    Steppers::Cleanup();

    ExpectCallLog({"simple_stepper.cleanup", "async_stepper.cleanup"});
    EXPECT_EQ(GetStub().simpleCleanupCalls, 1U);
    EXPECT_EQ(GetStub().asyncCleanupCalls, 1U);
}

TEST_F(SteppersFacadeTest, CleanupResetsInitialStepType)
{
    ASSERT_EQ(SetupStep(StepType::StepIn), S_OK);

    Steppers::Cleanup();

    // The cleanup restores the initial step type of the debug session, so the continued step is a step over.
    GetStub().nextUserCodeILOffset = testIpOffset + 4;
    ExpectStepContinues(StepType::StepOver);
}

TEST_F(SteppersFacadeTest, CleanupResetsStepStartSequencePoint)
{
    ASSERT_EQ(SetupStep(), S_OK);

    Steppers::Cleanup();

    // The cleanup drops the step start sequence point of the previous step, so the statement where the previous
    // step started completes the step.
    GetStub().sequencePoint = stepStartSequencePoint;
    ExpectStepCompletes();
}

TEST_F(SteppersFacadeTest, CleanupResetsFilteredPrevStep)
{
    Config::SetJustMyCode(false);
    AddAttribute(m_methodDef, pStepThroughAttributeName);
    ASSERT_EQ(SetupStep(), S_OK);
    ASSERT_EQ(StepComplete(), S_IGNORE);

    Steppers::Cleanup();

    // The cleanup drops the filtered previous step, so the return from the method completes the step.
    Config::SetJustMyCode(true);
    ExpectStepCompletes(STEP_RETURN);
}
