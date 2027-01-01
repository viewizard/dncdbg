// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Async stepper (src/debugger/steppers/stepper_async.cpp): the setup of the stepping request of an async method,
// the breakpoint callback that switches the async step to the resume offset breakpoint and finishes the step, the
// wait completion notification of the async method builder, the step complete callback and the cleanup of the
// async stepper state.
//
// The async stepper works with the managed debugging API (the active frame of the thread, the metadata of the
// module, the async method builder object and its IL code) and reads the layers below it: the await blocks of the
// async method come from the async info layer, the metadata of the builder comes from the real metadata layer
// with MetadataTestUtil::FakeMetaDataImport, the builder calls are evaluated through the evaluation layer, and the
// values of the state machine object are dereferenced through the evaluation helpers. The async info layer, the
// simple stepper, the evaluation layer, the evaluation helpers, the evaluation metadata helpers and the threads
// layer are doubled by stepper_async_test_stub.cpp, which records the requests in StepperAsyncStub (see
// stepper_async_test_util.h), and the debuggee is served by the fakes of the utility header.
//
// The async stepper keeps its state in process-wide variables, so the fixture releases the state before and after
// every test, and the doubles of the tests start in their default state.

#include "debugger/steppers/stepper_async.h"
#include "unit-tests/debugger/steppers/stepper_async_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include "utils/hresult.h"
#include "utils/utf.h"
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <vector>

namespace
{

namespace AsyncStepper = DNCDbg::AsyncStepper;

using DNCDbg::FormatSpecifier;
using DNCDbg::S_IGNORE;
using DNCDbg::S_USE_SIMPLE_STEPPER;
using DNCDbg::StepType;
using DNCDbg::PDB::AsyncAwaitInfoBlock;

using MetadataTestUtil::FakeMetaDataImport;

using StepperAsyncTestUtil::FakeClass;
using StepperAsyncTestUtil::FakeCode;
using StepperAsyncTestUtil::FakeFrame;
using StepperAsyncTestUtil::FakeFunction;
using StepperAsyncTestUtil::FakeHandleValue;
using StepperAsyncTestUtil::FakeModule;
using StepperAsyncTestUtil::FakeProcess;
using StepperAsyncTestUtil::FakeThread;
using StepperAsyncTestUtil::FakeType;
using StepperAsyncTestUtil::FakeValue;
using StepperAsyncTestUtil::GetStub;
using StepperAsyncTestUtil::StepperAsyncStub;

// The module addresses of the debuggee module of the tests and of the System.Private.CoreLib module that declares
// the wait completion notification method of System.Threading.Tasks.Task.
constexpr CORDB_ADDRESS testModAddress = 0x10000000U;
constexpr CORDB_ADDRESS coreLibModAddress = 0x70000000U;
constexpr CORDB_ADDRESS otherModAddress = 0x20000000U;

// The ID of the thread under test and of the thread that runs a parallel execution of the async method.
constexpr DWORD testThreadId = 100;
constexpr DWORD secondThreadId = 200;

// The IL offsets of the await block of the method under test: execution yields at the first offset and resumes at
// the second one. The last user code IL offset is the offset of the last line of the method.
constexpr uint32_t firstYieldOffset = 10;
constexpr uint32_t firstResumeOffset = 20;
constexpr uint32_t lastUserIlOffset = 30;

// The IL offset of the instruction pointer of the frame under test: inside the user code of the async method,
// before the await block.
constexpr uint32_t testIpOffset = 12;

// The addresses of the async IDs of the awaited states: the async ID of the awaited state that the async step
// follows and the async ID of another awaited state of the same async method.
constexpr CORDB_ADDRESS testAsyncIdAddress = 0x5000U;
constexpr CORDB_ADDRESS otherAsyncIdAddress = 0x6000U;

// The method token of System.Threading.Tasks.Task.NotifyDebuggerOfWaitCompletion() and a method token of a method
// that is not involved in the async stepping.
constexpr mdMethodDef notifyDebuggerMethodToken = 0x06000010U;
constexpr mdMethodDef otherMethodToken = 0x06000099U;

// The module file name of System.Private.CoreLib, which declares the wait completion notification method of
// System.Threading.Tasks.Task that the async stepper resolves through the metadata helpers.
constexpr const char *pCoreLibFileName = "System.Private.CoreLib.dll";

// The fixture of the async stepper tests. The fixture builds the debuggee of the async method under test: the state
// machine type with the `<>t__builder` field, the async method builder type with the wait completion notification
// method and the async ID property getter, the module functions of those methods, the state machine object and the
// builder whose calls the async stepper evaluates. Every test starts with an async method whose next await block is
// reachable from the instruction pointer of the frame under test.
class StepperAsyncTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = StepperAsyncStub{};
        AsyncStepper::Cleanup();

        m_stateMachineTypeDef = m_metaDataImport.AddTypeDef(W("Namespace.AsyncClass+<AsyncMethod>d__1"));
        m_builderFieldDef = m_metaDataImport.AddFieldDef(m_stateMachineTypeDef, W("<>t__builder"));
        m_moveNextMethod = m_metaDataImport.AddMethodDef(m_stateMachineTypeDef, W("MoveNext"));

        m_builderTypeDef = m_metaDataImport.AddTypeDef(W("System.Runtime.CompilerServices.AsyncTaskMethodBuilder"));
        m_setNotificationMethod =
            m_metaDataImport.AddMethodDef(m_builderTypeDef, W("SetNotificationForWaitCompletion"));
        m_objectIdGetterMethod = m_metaDataImport.AddMethodDef(m_builderTypeDef, W("get_ObjectIdForDebugger"));

        m_module.baseAddress = testModAddress;
        m_module.pMetaDataImport = &m_metaDataImport;
        m_coreLibModule.baseAddress = coreLibModAddress;

        m_moveNextFunction.pModule = &m_module;
        m_moveNextFunction.pILCode = &m_code;
        m_moveNextFunction.token = m_moveNextMethod;

        m_setNotificationFunction.pModule = &m_module;
        m_setNotificationFunction.token = m_setNotificationMethod;

        m_objectIdGetterFunction.pModule = &m_module;
        m_objectIdGetterFunction.token = m_objectIdGetterMethod;

        m_module.functions[m_setNotificationMethod] = &m_setNotificationFunction;
        m_module.functions[m_objectIdGetterMethod] = &m_objectIdGetterFunction;

        m_notifyFunction.pModule = &m_coreLibModule;
        m_notifyFunction.pILCode = &m_notifyCode;
        m_notifyFunction.token = notifyDebuggerMethodToken;

        m_stateMachineClass.pModule = &m_module;
        m_stateMachineClass.token = m_stateMachineTypeDef;
        m_stateMachineExactType.pClass = &m_stateMachineClass;

        m_builderClass.pModule = &m_module;
        m_builderClass.token = m_builderTypeDef;
        m_builderExactType.pClass = &m_builderClass;
        m_builderExactType.elemType = ELEMENT_TYPE_VALUETYPE;

        m_stateMachineValue.pExactType = &m_stateMachineExactType;
        m_stateMachineValue.pClass = &m_stateMachineClass;
        m_stateMachineValue.pFieldValue = m_builderFieldValue.AsValue();

        m_builderValue.pExactType = &m_builderExactType;

        m_currentAsyncIdValue.address = testAsyncIdAddress;
        m_previousAsyncIdValue.address = testAsyncIdAddress;
        m_asyncIdHandle.pDereferencedValue = m_previousAsyncIdValue.AsValue();

        m_frame.pFunction = &m_moveNextFunction;
        m_frame.functionToken = m_moveNextMethod;
        m_frame.pArgument = m_thisReference.AsValue();
        m_frame.ipOffset = testIpOffset;

        m_thread.threadId = testThreadId;
        m_thread.pActiveFrame = m_frame.AsFrame();
        m_thread.pProcess = &m_process;

        StepperAsyncStub &stub = GetStub();
        stub.isMethodHaveAwaitResult = true;
        stub.findLastIlOffsetAwaitInfoResult = true;
        stub.lastIlOffset = lastUserIlOffset;
        stub.findNextAwaitInfoResult = true;
        stub.nextAwaitInfo = AsyncAwaitInfoBlock{firstYieldOffset, firstResumeOffset};
        stub.dereferencedValues[m_thisReference.AsValue()] = {m_stateMachineValue.AsValue(), false};
        stub.dereferencedValues[m_builderFieldValue.AsValue()] = {m_builderValue.AsValue(), false};
        stub.dereferencedValues[m_asyncIdHandle.AsValue()] = {m_currentAsyncIdValue.AsValue(), false};
        stub.pBooleanValue = m_booleanValue.AsValue();
        stub.pCallFunctionResultValue = m_asyncIdHandle.AsValue();
        stub.pModuleFunction = &m_notifyFunction;
    }

    void TearDown() override
    {
        AsyncStepper::Cleanup();
        GetStub() = StepperAsyncStub{};
    }

  public:

    // Requests the async step setup of the thread under test.
    [[nodiscard]] HRESULT SetupStep(StepType stepType = StepType::StepOver)
    {
        return AsyncStepper::SetupStep(&m_thread, stepType);
    }

    // Reports a breakpoint hit of the thread under test.
    [[nodiscard]] HRESULT HitBreakpoint()
    {
        return AsyncStepper::ManagedCallbackBreakpoint(&m_thread);
    }

    // Reports a breakpoint hit of the given thread.
    [[nodiscard]] HRESULT HitBreakpoint(FakeThread &thread)
    {
        return AsyncStepper::ManagedCallbackBreakpoint(&thread);
    }

    // Requests the async step setup and checks that it falls back to the simple stepper with the yield offset
    // breakpoint of the await block armed.
    void ExpectYieldOffsetStep(StepType stepType = StepType::StepOver)
    {
        ASSERT_EQ(SetupStep(stepType), S_USE_SIMPLE_STEPPER);
        ASSERT_EQ(m_code.breakpoints.size(), 1U);
        EXPECT_EQ(m_code.breakpoints.at(0).ilOffset, firstYieldOffset);
        EXPECT_TRUE(m_code.breakpoints.at(0).isActive);
    }

    // Moves the frame under test to the yield offset and reports the yield offset breakpoint hit, which switches the
    // async step to the resume offset breakpoint.
    void HitYieldOffsetBreakpoint()
    {
        m_frame.ipOffset = firstYieldOffset;
        ASSERT_EQ(HitBreakpoint(), S_IGNORE);
        ASSERT_EQ(m_code.breakpoints.size(), 2U);
        ASSERT_EQ(m_code.breakpoints.at(1).ilOffset, firstResumeOffset);
        EXPECT_TRUE(m_code.breakpoints.at(1).isActive);
    }

    // Requests the async step setup with the given step type and checks that the wait completion notification
    // breakpoint of System.Threading.Tasks.Task.NotifyDebuggerOfWaitCompletion() is armed.
    void ExpectWaitCompletionNotification(StepType stepType = StepType::StepOut)
    {
        ASSERT_EQ(SetupStep(stepType), S_OK);
        ASSERT_FALSE(m_notifyCode.breakpoints.empty());
        EXPECT_EQ(m_notifyCode.breakpoints.back().ilOffset, 0U);
        EXPECT_TRUE(m_notifyCode.breakpoints.back().isActive);
    }

    // Prepares the thread that runs a parallel execution of the async method: the thread serves the same frame and
    // process of the fake debuggee, so the breakpoint hits of the thread are the hits of the same code location.
    void PrepareSecondThread()
    {
        m_secondThread.threadId = secondThreadId;
        m_secondThread.pActiveFrame = m_frame.AsFrame();
        m_secondThread.pProcess = &m_process;
    }

    // Moves the frame under test to the wait completion notification of the task and reports the breakpoint hit.
    void HitWaitCompletionNotification()
    {
        m_frame.functionToken = notifyDebuggerMethodToken;
        m_moveNextFunction.pModule = &m_coreLibModule;
        ASSERT_EQ(HitBreakpoint(), S_IGNORE);
    }

    // Reports a breakpoint hit of the fake debuggee and expects the async stepper to be disarmed: a disarmed async
    // stepper handles a breakpoint hit without any request to the thread.
    void ExpectDisarmedBreakpointHit()
    {
        const size_t getActiveFrameCalls = m_thread.getActiveFrameCalls;
        EXPECT_EQ(HitBreakpoint(), S_OK);
        EXPECT_EQ(m_thread.getActiveFrameCalls, getActiveFrameCalls);
    }

    // The thread under test and the thread that runs a parallel execution of the async method.
    FakeThread m_thread;
    FakeThread m_secondThread;
    FakeProcess m_process;

    // The frame of the async method under test: the method under test is the MoveNext() method of the state machine.
    FakeFrame m_frame;
    FakeCode m_code;
    FakeFunction m_moveNextFunction;

    // The debuggee module of the async method and the System.Private.CoreLib module with the wait completion
    // notification method.
    FakeModule m_module;
    FakeModule m_coreLibModule;
    FakeCode m_notifyCode;
    FakeFunction m_notifyFunction;

    // The metadata of the modules and the tokens of the state machine type, of the async method builder type and
    // of their methods.
    FakeMetaDataImport m_metaDataImport;
    mdTypeDef m_stateMachineTypeDef{mdTypeDefNil};
    mdFieldDef m_builderFieldDef{mdFieldDefNil};
    mdMethodDef m_moveNextMethod{mdMethodDefNil};
    mdTypeDef m_builderTypeDef{mdTypeDefNil};
    mdMethodDef m_setNotificationMethod{mdMethodDefNil};
    mdMethodDef m_objectIdGetterMethod{mdMethodDefNil};

    // The functions of the builder methods, which the async stepper resolves by the method token.
    FakeFunction m_setNotificationFunction;
    FakeFunction m_objectIdGetterFunction;

    // The types and the classes of the async method builder and of the state machine object.
    FakeClass m_stateMachineClass;
    FakeType m_stateMachineExactType;
    FakeClass m_builderClass;
    FakeType m_builderExactType;

    // The state machine object and its `<>t__builder` field: the `this` argument of the MoveNext() method is a
    // reference to the state machine object, and the field of the object is a reference to the builder.
    FakeValue m_thisReference;
    FakeValue m_stateMachineValue;
    FakeValue m_builderFieldValue;
    FakeValue m_builderValue;

    // The async ID values of the awaited state and the handle of the async ID that the async ID property getter of
    // the builder reports.
    FakeHandleValue m_asyncIdHandle;
    FakeValue m_currentAsyncIdValue;
    FakeValue m_previousAsyncIdValue;

    // The boolean value of the wait completion notification call.
    FakeValue m_booleanValue;
};

} // unnamed namespace

// -----------------------------------------------------------------------------
// SetupStep() - the frame of the method under test
// -----------------------------------------------------------------------------

TEST_F(StepperAsyncTest, ReportsFailureWhenActiveFrameRequestFails)
{
    m_thread.getActiveFrameResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    EXPECT_TRUE(GetStub().isMethodHaveAwaitRequests.empty());
}

TEST_F(StepperAsyncTest, ReportsFailureWhenThreadHasNoActiveFrame)
{
    m_thread.pActiveFrame = nullptr;

    EXPECT_EQ(SetupStep(), E_FAIL);
    EXPECT_TRUE(GetStub().isMethodHaveAwaitRequests.empty());
}

TEST_F(StepperAsyncTest, ReportsFailureWhenFunctionTokenRequestFails)
{
    m_frame.getFunctionTokenResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    EXPECT_TRUE(GetStub().isMethodHaveAwaitRequests.empty());
}

TEST_F(StepperAsyncTest, ReportsFailureWhenFunctionRequestFails)
{
    m_frame.getFunctionResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    EXPECT_TRUE(GetStub().isMethodHaveAwaitRequests.empty());
}

TEST_F(StepperAsyncTest, ReportsFailureWhenModuleRequestFails)
{
    m_moveNextFunction.getModuleResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    EXPECT_TRUE(GetStub().isMethodHaveAwaitRequests.empty());
}

TEST_F(StepperAsyncTest, ReportsFailureWhenModuleBaseAddressRequestFails)
{
    m_module.getBaseAddressResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    EXPECT_TRUE(GetStub().isMethodHaveAwaitRequests.empty());
}

// -----------------------------------------------------------------------------
// SetupStep() - the async method detection
// -----------------------------------------------------------------------------

TEST_F(StepperAsyncTest, UsesSimpleStepperForNormalMethod)
{
    GetStub().isMethodHaveAwaitResult = false;

    EXPECT_EQ(SetupStep(), S_USE_SIMPLE_STEPPER);
    ASSERT_EQ(GetStub().isMethodHaveAwaitRequests.size(), 1U);
    EXPECT_EQ(GetStub().isMethodHaveAwaitRequests.at(0).modAddress, testModAddress);
    EXPECT_EQ(GetStub().isMethodHaveAwaitRequests.at(0).methodToken, m_moveNextMethod);
    // The IL offset of the frame is not requested for a method without await blocks.
    EXPECT_EQ(m_frame.getIPCalls, 0U);
    EXPECT_TRUE(m_code.createBreakpointOffsets.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenILFrameIsUnavailable)
{
    m_frame.supportsILFrame = false;

    // The request fails with the error of the QueryInterface() call of the frame.
    EXPECT_EQ(SetupStep(), E_NOINTERFACE);
    EXPECT_EQ(m_frame.getIPCalls, 0U);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenInstructionPointerRequestFails)
{
    m_frame.getIPResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenInstructionPointerIsUnmapped)
{
    for (const CorDebugMappingResult mappingResult : {MAPPING_UNMAPPED_ADDRESS, MAPPING_NO_INFO})
    {
        m_frame.mappingResult = mappingResult;

        EXPECT_EQ(SetupStep(), E_FAIL) << "mapping result: " << mappingResult;
        EXPECT_TRUE(GetStub().findNextAwaitInfoRequests.empty());
        ExpectDisarmedBreakpointHit();
    }
}

TEST_F(StepperAsyncTest, UsesSimpleStepperWhenNextAwaitInfoIsMissing)
{
    GetStub().findNextAwaitInfoResult = false;

    EXPECT_EQ(SetupStep(), S_USE_SIMPLE_STEPPER);
    ASSERT_EQ(GetStub().findNextAwaitInfoRequests.size(), 1U);
    EXPECT_EQ(GetStub().findNextAwaitInfoRequests.at(0).modAddress, testModAddress);
    EXPECT_EQ(GetStub().findNextAwaitInfoRequests.at(0).methodToken, m_moveNextMethod);
    EXPECT_EQ(GetStub().findNextAwaitInfoRequests.at(0).ipOffset, testIpOffset);
    EXPECT_TRUE(m_code.createBreakpointOffsets.empty());
    ExpectDisarmedBreakpointHit();
}

// -----------------------------------------------------------------------------
// SetupStep() - the wait completion notification of the async method builder
// -----------------------------------------------------------------------------

TEST_F(StepperAsyncTest, SetsUpWaitCompletionNotificationForStepOut)
{
    ExpectWaitCompletionNotification();

    // The wait completion notification is enabled through the builder, and the notification breakpoint is set in the
    // System.Threading.Tasks.Task.NotifyDebuggerOfWaitCompletion() method of System.Private.CoreLib.
    ASSERT_EQ(GetStub().createBooleanValueCalls.size(), 1U);
    EXPECT_EQ(GetStub().createBooleanValueCalls.at(0).pThread, &m_thread);
    EXPECT_TRUE(GetStub().createBooleanValueCalls.at(0).setToTrue);

    ASSERT_EQ(GetStub().callFunctionCalls.size(), 1U);
    EXPECT_EQ(GetStub().callFunctionCalls.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().callFunctionCalls.at(0).pFunction, &m_setNotificationFunction);
    EXPECT_EQ(GetStub().callFunctionCalls.at(0).pArgType, &m_builderExactType);
    EXPECT_EQ(GetStub().callFunctionCalls.at(0).specifier, FormatSpecifier::ForceEvaluation);
    ASSERT_EQ(GetStub().callFunctionCalls.at(0).args.size(), 2U);
    EXPECT_EQ(GetStub().callFunctionCalls.at(0).args.at(0), m_builderValue.AsValue());
    EXPECT_EQ(GetStub().callFunctionCalls.at(0).args.at(1), m_booleanValue.AsValue());

    ASSERT_EQ(GetStub().findFunctionInModuleRequests.size(), 1U);
    EXPECT_EQ(GetStub().findFunctionInModuleRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().findFunctionInModuleRequests.at(0).moduleFileName, pCoreLibFileName);
    EXPECT_EQ(GetStub().findFunctionInModuleRequests.at(0).typeName, W("System.Threading.Tasks.Task"));
    EXPECT_EQ(GetStub().findFunctionInModuleRequests.at(0).methodName, W("NotifyDebuggerOfWaitCompletion"));

    // The async stepper creates the notification breakpoint itself, so the simple stepper is not requested.
    EXPECT_TRUE(GetStub().simpleStepSetupCalls.empty());
    EXPECT_TRUE(m_code.createBreakpointOffsets.empty());

    // The step-out does not need the last user code offset, so the async info layer is asked for it only for the
    // step types that the async stepper converts into a step-out.
    EXPECT_TRUE(GetStub().findLastIlOffsetAwaitInfoRequests.empty());
}

TEST_F(StepperAsyncTest, ConvertsStepInToStepOutAtEndOfAsyncMethod)
{
    m_frame.ipOffset = lastUserIlOffset;

    // The step-in is at the last user code line of the async method, so the async stepper emulates the step-out
    // with the wait completion notification instead of the yield offset breakpoint.
    ExpectWaitCompletionNotification(StepType::StepIn);
    EXPECT_EQ(GetStub().findLastIlOffsetAwaitInfoRequests.size(), 1U);
    EXPECT_TRUE(GetStub().findNextAwaitInfoRequests.empty());
    EXPECT_TRUE(m_code.createBreakpointOffsets.empty());
}

TEST_F(StepperAsyncTest, ConvertsStepOverToStepOutPastLastUserCodeOffset)
{
    m_frame.ipOffset = lastUserIlOffset + 1;

    // The step-over is past the last user code line of the async method, so the async stepper emulates the step-out
    // with the wait completion notification instead of the yield offset breakpoint.
    ExpectWaitCompletionNotification(StepType::StepOver);
    EXPECT_EQ(GetStub().findLastIlOffsetAwaitInfoRequests.size(), 1U);
    EXPECT_TRUE(GetStub().findNextAwaitInfoRequests.empty());
    EXPECT_TRUE(m_code.createBreakpointOffsets.empty());
}

TEST_F(StepperAsyncTest, UsesSimpleStepOutForAsyncVoidMethod)
{
    const mdTypeDef asyncVoidBuilderTypeDef =
        m_metaDataImport.AddTypeDef(W("System.Runtime.CompilerServices.AsyncVoidMethodBuilder"));
    m_builderClass.token = asyncVoidBuilderTypeDef;

    EXPECT_EQ(SetupStep(StepType::StepOut), S_OK);

    // The builder of an `async void` method has no wait completion notification, so the async stepper falls back to
    // the simple step-out.
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).stepType, StepType::StepOut);
    EXPECT_TRUE(GetStub().callFunctionCalls.empty());
    EXPECT_TRUE(m_notifyCode.createBreakpointOffsets.empty());
    EXPECT_TRUE(GetStub().findFunctionInModuleRequests.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReusesNotificationBreakpointAfterDisableAll)
{
    ExpectWaitCompletionNotification();
    ASSERT_EQ(AsyncStepper::DisableAll(), S_OK);

    // The notification breakpoint object is kept by the async stepper, so the next step-out activates it again.
    ExpectWaitCompletionNotification();
    ASSERT_EQ(GetStub().findFunctionInModuleRequests.size(), 1U);
    ASSERT_EQ(m_notifyCode.breakpoints.size(), 1U);
    EXPECT_EQ(m_notifyCode.breakpoints.at(0).activateRequests, (std::vector<BOOL>{TRUE, FALSE, TRUE}));
}

TEST_F(StepperAsyncTest, RecreatesNotificationBreakpointAfterCleanup)
{
    ExpectWaitCompletionNotification();

    AsyncStepper::Cleanup();
    EXPECT_FALSE(m_notifyCode.breakpoints.at(0).isActive);
    ExpectDisarmedBreakpointHit();

    // Cleanup() releases the notification breakpoint, so the next step-out creates a new one.
    ExpectWaitCompletionNotification();
    EXPECT_EQ(GetStub().findFunctionInModuleRequests.size(), 2U);
    ASSERT_EQ(m_notifyCode.breakpoints.size(), 2U);
    EXPECT_FALSE(m_notifyCode.breakpoints.at(0).isActive);
    EXPECT_TRUE(m_notifyCode.breakpoints.at(1).isActive);
}

// -----------------------------------------------------------------------------
// SetupStep() - the yield offset breakpoint of the await block
// -----------------------------------------------------------------------------

TEST_F(StepperAsyncTest, SetsUpYieldOffsetBreakpointForStepOver)
{
    ExpectYieldOffsetStep();

    ASSERT_EQ(GetStub().findLastIlOffsetAwaitInfoRequests.size(), 1U);
    EXPECT_EQ(GetStub().findLastIlOffsetAwaitInfoRequests.at(0).modAddress, testModAddress);
    EXPECT_EQ(GetStub().findLastIlOffsetAwaitInfoRequests.at(0).methodToken, m_moveNextMethod);

    ASSERT_EQ(GetStub().findNextAwaitInfoRequests.size(), 1U);
    EXPECT_EQ(GetStub().findNextAwaitInfoRequests.at(0).ipOffset, testIpOffset);

    // The step itself is set up by the simple stepper, the async stepper only arms the yield offset breakpoint.
    EXPECT_EQ(m_code.createBreakpointOffsets, (std::vector<uint32_t>{firstYieldOffset}));
    EXPECT_EQ(m_code.breakpoints.at(0).activateRequests, (std::vector<BOOL>{TRUE}));
    EXPECT_TRUE(GetStub().simpleStepSetupCalls.empty());
    EXPECT_TRUE(m_notifyCode.createBreakpointOffsets.empty());
}

TEST_F(StepperAsyncTest, SetsUpYieldOffsetBreakpointForStepIn)
{
    m_frame.ipOffset = firstYieldOffset - 1;

    ExpectYieldOffsetStep(StepType::StepIn);
    ASSERT_EQ(GetStub().findNextAwaitInfoRequests.size(), 1U);
    EXPECT_EQ(GetStub().findNextAwaitInfoRequests.at(0).ipOffset, firstYieldOffset - 1);
}

TEST_F(StepperAsyncTest, FindsNextAwaitInfoWhenLastUserCodeOffsetIsUnavailable)
{
    GetStub().findLastIlOffsetAwaitInfoResult = false;

    ExpectYieldOffsetStep();
    EXPECT_EQ(GetStub().findLastIlOffsetAwaitInfoRequests.size(), 1U);
}

TEST_F(StepperAsyncTest, ReplacesYieldOffsetBreakpointOnRepeatedSetupStep)
{
    ExpectYieldOffsetStep();

    // The repeated setup replaces the async step, so the replaced yield offset breakpoint is disarmed and no stale
    // breakpoint is left behind.
    ASSERT_EQ(SetupStep(), S_USE_SIMPLE_STEPPER);
    EXPECT_EQ(m_code.createBreakpointOffsets, (std::vector<uint32_t>{firstYieldOffset, firstYieldOffset}));
    ASSERT_EQ(m_code.breakpoints.size(), 2U);
    EXPECT_EQ(m_code.breakpoints.at(0).activateRequests, (std::vector<BOOL>{TRUE, FALSE}));
    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    EXPECT_EQ(m_code.breakpoints.at(1).activateRequests, (std::vector<BOOL>{TRUE}));
    EXPECT_TRUE(m_code.breakpoints.at(1).isActive);
}

TEST_F(StepperAsyncTest, ReportsFailureWhenYieldOffsetCodeRequestFails)
{
    m_moveNextFunction.getILCodeResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    EXPECT_TRUE(m_code.createBreakpointOffsets.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenYieldOffsetBreakpointCreationFails)
{
    m_code.createBreakpointResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenYieldOffsetBreakpointActivationFails)
{
    m_code.activateBreakpointResult = E_FAIL;

    EXPECT_EQ(SetupStep(), E_FAIL);
    ASSERT_EQ(m_code.breakpoints.size(), 1U);
    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    ExpectDisarmedBreakpointHit();
}

// -----------------------------------------------------------------------------
// SetupStep() - the state machine object and its async method builder
// -----------------------------------------------------------------------------

TEST_F(StepperAsyncTest, ReportsFailureWhenBuilderMetadataInterfaceRequestFails)
{
    m_module.getMetaDataInterfaceResult = E_FAIL;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBuilderFunctionTokenRequestFails)
{
    m_moveNextFunction.getTokenResult = E_FAIL;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenMethodPropertiesRequestFails)
{
    // The method token is not found in the metadata of the module, so the attributes of the state machine method
    // cannot be read.
    m_moveNextFunction.token = otherMethodToken;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_INVALIDARG);
    EXPECT_TRUE(GetStub().createBooleanValueCalls.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenMethodIsStatic)
{
    const mdMethodDef staticMethodDef =
        m_metaDataImport.AddMethodDef(m_stateMachineTypeDef, W("StaticMoveNext"), mdStatic);
    m_frame.functionToken = staticMethodDef;
    m_moveNextFunction.token = staticMethodDef;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenThisArgumentCannotBeRead)
{
    m_frame.getArgumentResult = E_FAIL;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenThisArgumentIsNull)
{
    m_frame.pArgument = nullptr;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenThisArgumentCannotBeDereferenced)
{
    GetStub().dereferenceAndUnboxValueResult = E_FAIL;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_TRUE(GetStub().createBooleanValueCalls.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenThisArgumentIsNotAnObject)
{
    m_stateMachineValue.supportsObjectValue = false;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenStateMachineValueTypeIsUnavailable)
{
    m_stateMachineValue.supportsValue2 = false;

    // The state machine type is read through the exact type of the state machine object, so the missing
    // ICorDebugValue2 interface stops the step-out with the QueryInterface() failure.
    EXPECT_EQ(SetupStep(StepType::StepOut), E_NOINTERFACE);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenStateMachineExactTypeRequestFails)
{
    m_stateMachineValue.getExactTypeResult = E_FAIL;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenStateMachineClassRequestFails)
{
    m_stateMachineExactType.getClassResult = E_FAIL;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenStateMachineClassTokenRequestFails)
{
    m_stateMachineClass.getTokenResult = E_FAIL;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenStateMachineHasNoBuilderField)
{
    const mdTypeDef otherStateMachineTypeDef = m_metaDataImport.AddTypeDef(W("Namespace.OtherStateMachine"));
    m_stateMachineClass.token = otherStateMachineTypeDef;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    ASSERT_EQ(m_stateMachineValue.getFieldValueRequests.size(), 0U);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBuilderFieldLookupFails)
{
    m_metaDataImport.enumFieldsWithNameResult = E_FAIL;

    // The field enumeration failure is reported before the field value is requested from the state machine object.
    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    ASSERT_EQ(m_stateMachineValue.getFieldValueRequests.size(), 0U);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBuilderFieldValueIsMissing)
{
    m_stateMachineValue.pFieldValue = nullptr;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBuilderFieldRequestFails)
{
    m_stateMachineValue.getFieldValueResult = E_FAIL;

    // The failed field value request stops the step-out before the wait completion notification is enabled on the
    // builder.
    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_TRUE(GetStub().createBooleanValueCalls.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBuilderFieldDereferenceFails)
{
    GetStub().dereferencedValues[m_builderFieldValue.AsValue()] = {m_builderValue.AsValue(), false, E_FAIL};

    // The builder field value is dereferenced to the builder, so the failed dereference stops the step-out before the
    // wait completion notification is enabled on the builder.
    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_TRUE(GetStub().createBooleanValueCalls.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReadsBuilderFieldOfStateMachineObject)
{
    ExpectWaitCompletionNotification();

    // The builder is the value of the `<>t__builder` field of the state machine object.
    ASSERT_EQ(m_stateMachineValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(m_stateMachineValue.getFieldValueRequests.at(0).pClass, &m_stateMachineClass);
    EXPECT_EQ(m_stateMachineValue.getFieldValueRequests.at(0).fieldDef, m_builderFieldDef);

    // The `this` reference of the instance method is read from argument 0 instead of enumerating the arguments.
    ASSERT_EQ(m_frame.getArgumentIndexes.size(), 1U);
    EXPECT_EQ(m_frame.getArgumentIndexes.at(0), 0U);
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBuilderTypeCannotBeResolved)
{
    m_builderValue.pExactType = nullptr;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_TRUE(GetStub().createBooleanValueCalls.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBuilderTypeNameCannotBeResolved)
{
    m_builderExactType.getTypeResult = E_FAIL;

    // The builder type name is read through the metadata layer to detect the builder of an `async void` method, so
    // the failed request stops the step-out before any builder method is called.
    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_TRUE(GetStub().createBooleanValueCalls.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenNotificationMethodIsMissing)
{
    const mdTypeDef emptyBuilderTypeDef = m_metaDataImport.AddTypeDef(W("Namespace.EmptyBuilder"));
    m_builderClass.token = emptyBuilderTypeDef;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_TRUE(GetStub().createBooleanValueCalls.empty());
    EXPECT_TRUE(GetStub().findFunctionInModuleRequests.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenNotificationMethodLookupFails)
{
    m_metaDataImport.enumMethodsWithNameResult = E_FAIL;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_TRUE(GetStub().createBooleanValueCalls.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenNotificationMethodFunctionIsMissing)
{
    m_module.functions.erase(m_setNotificationMethod);

    // The boolean argument of the call is created before the function of the notification method is resolved.
    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_EQ(GetStub().createBooleanValueCalls.size(), 1U);
    EXPECT_TRUE(GetStub().callFunctionCalls.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenNotificationFunctionRequestFails)
{
    m_module.getFunctionFromTokenResult = E_FAIL;

    // The notification method is found in the metadata, but the module cannot serve its function, so the step-out
    // fails after the boolean argument is created and before the notification method is called.
    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_EQ(GetStub().createBooleanValueCalls.size(), 1U);
    EXPECT_TRUE(GetStub().callFunctionCalls.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBooleanValueCannotBeCreated)
{
    GetStub().createBooleanValueResult = E_FAIL;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_TRUE(GetStub().callFunctionCalls.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenNotificationMethodCallFails)
{
    GetStub().callFunctionResult = E_FAIL;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_TRUE(m_notifyCode.createBreakpointOffsets.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenNotificationFunctionLookupFails)
{
    GetStub().findFunctionInModuleResult = E_FAIL;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_TRUE(m_notifyCode.createBreakpointOffsets.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenNotificationModuleRequestFails)
{
    m_notifyFunction.getModuleResult = E_FAIL;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_TRUE(m_notifyCode.createBreakpointOffsets.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenNotificationCoreLibBaseAddressRequestFails)
{
    m_coreLibModule.getBaseAddressResult = E_FAIL;

    // The base address of System.Private.CoreLib identifies the module of the notification breakpoint, so the failed
    // request stops the step-out before the breakpoint is created.
    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_TRUE(m_notifyCode.createBreakpointOffsets.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenNotificationMethodTokenRequestFails)
{
    m_notifyFunction.getTokenResult = E_FAIL;

    // The method token of the notification method is part of the notification breakpoint data, so the failed request
    // stops the step-out before the breakpoint is created.
    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_TRUE(m_notifyCode.createBreakpointOffsets.empty());
    ExpectDisarmedBreakpointHit();

    // The partially filled notification breakpoint data is released, so the next step-out creates the breakpoint.
    m_notifyFunction.getTokenResult = S_OK;
    ExpectWaitCompletionNotification();
    EXPECT_EQ(GetStub().findFunctionInModuleRequests.size(), 2U);
}

TEST_F(StepperAsyncTest, ReportsFailureWhenNotificationCodeRequestFails)
{
    m_notifyFunction.getILCodeResult = E_FAIL;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    EXPECT_TRUE(m_notifyCode.createBreakpointOffsets.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenNotificationBreakpointCreationFails)
{
    m_notifyCode.createBreakpointResult = E_FAIL;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);
    ExpectDisarmedBreakpointHit();

    // A failed creation leaves no notification breakpoint data behind, so the next step-out creates the breakpoint.
    m_notifyCode.createBreakpointResult = S_OK;
    ExpectWaitCompletionNotification();
    EXPECT_EQ(GetStub().findFunctionInModuleRequests.size(), 2U);
}

TEST_F(StepperAsyncTest, ReportsFailureWhenNotificationBreakpointReactivationFails)
{
    ExpectWaitCompletionNotification();
    ASSERT_EQ(AsyncStepper::DisableAll(), S_OK);
    m_notifyCode.breakpoints.at(0).activateResult = E_FAIL;

    EXPECT_EQ(SetupStep(StepType::StepOut), E_FAIL);

    // The existing notification breakpoint is activated again, so the lookup and the creation are not repeated.
    EXPECT_EQ(GetStub().findFunctionInModuleRequests.size(), 1U);
    EXPECT_EQ(m_notifyCode.breakpoints.size(), 1U);
    EXPECT_FALSE(m_notifyCode.breakpoints.at(0).isActive);
    ExpectDisarmedBreakpointHit();
}

// -----------------------------------------------------------------------------
// ManagedCallbackBreakpoint() - the breakpoint of the async stepping
// -----------------------------------------------------------------------------

TEST_F(StepperAsyncTest, IgnoresBreakpointWithoutAsyncStepping)
{
    EXPECT_EQ(HitBreakpoint(), S_OK);
    // The async stepper is not armed, so it handles the breakpoint hit without any request to the thread.
    EXPECT_EQ(m_thread.getActiveFrameCalls, 0U);
    EXPECT_EQ(m_thread.getIdCalls, 0U);
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBreakpointFrameRequestFails)
{
    ExpectWaitCompletionNotification();
    m_thread.getActiveFrameResult = E_FAIL;

    EXPECT_EQ(HitBreakpoint(), E_FAIL);
    // The failed request keeps the armed notification breakpoint, so the next hit still finishes the step.
    EXPECT_TRUE(m_notifyCode.breakpoints.at(0).isActive);
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBreakpointThreadHasNoActiveFrame)
{
    ExpectWaitCompletionNotification();
    m_thread.pActiveFrame = nullptr;

    EXPECT_EQ(HitBreakpoint(), E_FAIL);
    EXPECT_TRUE(m_notifyCode.breakpoints.at(0).isActive);
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBreakpointFunctionTokenRequestFails)
{
    ExpectWaitCompletionNotification();
    m_frame.getFunctionTokenResult = E_FAIL;

    EXPECT_EQ(HitBreakpoint(), E_FAIL);
    EXPECT_TRUE(m_notifyCode.breakpoints.at(0).isActive);
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBreakpointFunctionRequestFails)
{
    ExpectYieldOffsetStep();
    m_frame.ipOffset = firstYieldOffset;
    m_frame.getFunctionResult = E_FAIL;

    EXPECT_EQ(HitBreakpoint(), E_FAIL);
    EXPECT_TRUE(m_code.breakpoints.at(0).isActive);
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBreakpointModuleRequestFails)
{
    ExpectYieldOffsetStep();
    m_frame.ipOffset = firstYieldOffset;
    m_moveNextFunction.getModuleResult = E_FAIL;

    EXPECT_EQ(HitBreakpoint(), E_FAIL);
    EXPECT_TRUE(m_code.breakpoints.at(0).isActive);
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBreakpointModuleBaseAddressRequestFails)
{
    ExpectYieldOffsetStep();
    m_frame.ipOffset = firstYieldOffset;
    m_module.getBaseAddressResult = E_FAIL;

    EXPECT_EQ(HitBreakpoint(), E_FAIL);
    EXPECT_TRUE(m_code.breakpoints.at(0).isActive);
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBreakpointILFrameIsUnavailable)
{
    ExpectYieldOffsetStep();
    m_frame.ipOffset = firstYieldOffset;
    m_frame.supportsILFrame = false;

    EXPECT_EQ(HitBreakpoint(), E_FAIL);
    EXPECT_TRUE(m_code.breakpoints.at(0).isActive);
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBreakpointIpRequestFails)
{
    ExpectYieldOffsetStep();
    m_frame.ipOffset = firstYieldOffset;
    m_frame.getIPResult = E_FAIL;

    EXPECT_EQ(HitBreakpoint(), E_FAIL);
    EXPECT_TRUE(m_code.breakpoints.at(0).isActive);
}

TEST_F(StepperAsyncTest, ReportsFailureWhenBreakpointIpIsUnmapped)
{
    ExpectYieldOffsetStep();
    m_frame.ipOffset = firstYieldOffset;
    for (const CorDebugMappingResult mappingResult : {MAPPING_UNMAPPED_ADDRESS, MAPPING_NO_INFO})
    {
        m_frame.mappingResult = mappingResult;

        EXPECT_EQ(HitBreakpoint(), E_FAIL) << "mapping result: " << mappingResult;
        EXPECT_TRUE(m_code.breakpoints.at(0).isActive);
    }
}

TEST_F(StepperAsyncTest, ClearsAsyncStepWhenAnotherMethodBreakpointHits)
{
    ExpectYieldOffsetStep();
    m_frame.functionToken = otherMethodToken;

    // A breakpoint of another method interrupts the async step, so the yield offset breakpoint is disarmed.
    EXPECT_EQ(HitBreakpoint(), S_OK);
    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ClearsAsyncStepWhenBreakpointIsInAnotherModule)
{
    ExpectYieldOffsetStep();
    m_frame.ipOffset = firstYieldOffset;
    m_module.baseAddress = otherModAddress;

    EXPECT_EQ(HitBreakpoint(), S_OK);
    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ClearsAsyncStepWhenBreakpointOffsetDoesNotMatch)
{
    ExpectYieldOffsetStep();
    m_frame.ipOffset = firstYieldOffset + 1;

    EXPECT_EQ(HitBreakpoint(), S_OK);
    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, IgnoresUnrelatedBreakpointWhenOnlyNotificationIsArmed)
{
    ExpectWaitCompletionNotification();
    m_frame.functionToken = otherMethodToken;

    EXPECT_EQ(HitBreakpoint(), S_OK);
    EXPECT_TRUE(m_notifyCode.breakpoints.at(0).isActive);

    // The notification breakpoint is still armed, so its hit finishes the step.
    HitWaitCompletionNotification();
    EXPECT_FALSE(m_notifyCode.breakpoints.at(0).isActive);
}

// -----------------------------------------------------------------------------
// ManagedCallbackBreakpoint() - the yield offset breakpoint hit
// -----------------------------------------------------------------------------

TEST_F(StepperAsyncTest, IgnoresYieldOffsetBreakpointHitOnAnotherThread)
{
    ExpectYieldOffsetStep();
    PrepareSecondThread();
    m_frame.ipOffset = firstYieldOffset;

    EXPECT_EQ(HitBreakpoint(m_secondThread), S_IGNORE);

    // The async step follows the thread that started the step, so the yield offset breakpoint stays armed and the
    // step is not continued by the async stepper.
    EXPECT_TRUE(m_code.breakpoints.at(0).isActive);
    EXPECT_EQ(m_code.breakpoints.size(), 1U);
    EXPECT_TRUE(GetStub().simpleStepDisableAllCalls.empty());
    EXPECT_TRUE(GetStub().callFunctionCalls.empty());
}

TEST_F(StepperAsyncTest, IgnoresYieldOffsetBreakpointHitWhenThreadIdIsUnknown)
{
    ExpectYieldOffsetStep();
    m_frame.ipOffset = firstYieldOffset;
    m_thread.getIdResult = E_FAIL;

    // The thread ID cannot be read, so the thread cannot be matched with the thread of the async step and the hit
    // is skipped like a parallel thread execution.
    EXPECT_EQ(HitBreakpoint(), S_IGNORE);
    EXPECT_TRUE(m_code.breakpoints.at(0).isActive);
    EXPECT_EQ(m_code.breakpoints.size(), 1U);
    EXPECT_TRUE(GetStub().simpleStepDisableAllCalls.empty());
    EXPECT_TRUE(GetStub().callFunctionCalls.empty());
}

TEST_F(StepperAsyncTest, SwitchesToResumeOffsetBreakpointWhenYieldOffsetBreakpointIsHit)
{
    ExpectYieldOffsetStep();
    HitYieldOffsetBreakpoint();

    // The yield offset breakpoint is disarmed, and the resume offset breakpoint takes its place.
    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    EXPECT_EQ(m_code.breakpoints.at(0).activateRequests, (std::vector<BOOL>{TRUE, FALSE}));
    EXPECT_EQ(m_code.breakpoints.at(1).activateRequests, (std::vector<BOOL>{TRUE}));
    EXPECT_EQ(m_code.createBreakpointOffsets, (std::vector<uint32_t>{firstYieldOffset, firstResumeOffset}));

    // The simple steppers of the process are disabled, since the async stepper continues the step.
    ASSERT_EQ(GetStub().simpleStepDisableAllCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepDisableAllCalls.at(0), &m_process);
    EXPECT_TRUE(GetStub().simpleStepSetupCalls.empty());

    // The async ID property getter of the builder is evaluated with the builder as `this`.
    ASSERT_EQ(GetStub().callFunctionCalls.size(), 1U);
    EXPECT_EQ(GetStub().callFunctionCalls.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().callFunctionCalls.at(0).pFunction, &m_objectIdGetterFunction);
    EXPECT_EQ(GetStub().callFunctionCalls.at(0).pArgType, &m_builderExactType);
    EXPECT_EQ(GetStub().callFunctionCalls.at(0).specifier, FormatSpecifier::ForceEvaluation);
    ASSERT_EQ(GetStub().callFunctionCalls.at(0).args.size(), 1U);
    EXPECT_EQ(GetStub().callFunctionCalls.at(0).args.at(0), m_builderValue.AsValue());

    // The `this` reference of the state machine object and its `<>t__builder` field are dereferenced to get the
    // builder value.
    EXPECT_EQ(GetStub().dereferenceAndUnboxValueRequests,
              (std::vector<ICorDebugValue *>{m_thisReference.AsValue(), m_builderFieldValue.AsValue()}));
}

TEST_F(StepperAsyncTest, ContinuesAsyncStepWhenSimpleSteppersCannotBeDisabled)
{
    ExpectYieldOffsetStep();
    GetStub().simpleStepDisableAllResult = E_FAIL;

    HitYieldOffsetBreakpoint();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenProcessRequestFailsAtYieldOffsetBreakpoint)
{
    ExpectYieldOffsetStep();
    m_frame.ipOffset = firstYieldOffset;
    m_thread.getProcessResult = E_FAIL;

    // The process of the thread is requested to disable the simple steppers, so the failed request keeps the yield
    // offset breakpoint armed.
    EXPECT_EQ(HitBreakpoint(), E_FAIL);
    EXPECT_EQ(m_thread.getProcessCalls, 1U);
    EXPECT_EQ(m_code.breakpoints.size(), 1U);
    EXPECT_TRUE(m_code.breakpoints.at(0).isActive);
}

TEST_F(StepperAsyncTest, ContinuesAsyncStepWhenAsyncIdEvaluationFails)
{
    ExpectYieldOffsetStep();
    GetStub().callFunctionResult = E_FAIL;

    // The async ID of the awaited state is unknown, but the resume offset breakpoint is still armed, so the async
    // step continues.
    HitYieldOffsetBreakpoint();
}

TEST_F(StepperAsyncTest, ContinuesAsyncStepWhenAsyncIdIsNotHandleValue)
{
    ExpectYieldOffsetStep();
    GetStub().pCallFunctionResultValue = m_booleanValue.AsValue();

    HitYieldOffsetBreakpoint();
}

TEST_F(StepperAsyncTest, ContinuesAsyncStepWhenAsyncIdHandleTypeRequestFails)
{
    ExpectYieldOffsetStep();
    m_asyncIdHandle.getHandleTypeResult = E_FAIL;

    HitYieldOffsetBreakpoint();
}

TEST_F(StepperAsyncTest, ContinuesAsyncStepWhenAsyncIdEvaluationHasNoResult)
{
    ExpectYieldOffsetStep();

    // Like the evaluation of a function without a result, the evaluation of the async ID property getter reports
    // CORDBG_S_FUNC_EVAL_HAS_NO_RESULT without a result value.
    GetStub().callFunctionResult = CORDBG_S_FUNC_EVAL_HAS_NO_RESULT;
    GetStub().pCallFunctionResultValue = nullptr;

    HitYieldOffsetBreakpoint();
}

TEST_F(StepperAsyncTest, ContinuesAsyncStepWhenAsyncIdGetterIsMissing)
{
    const mdTypeDef getterlessBuilderTypeDef = m_metaDataImport.AddTypeDef(W("Namespace.GetterlessBuilder"));
    m_builderClass.token = getterlessBuilderTypeDef;
    ExpectYieldOffsetStep();

    // The builder type has no async ID property getter, so the async ID of the awaited state is unknown and the
    // resume offset breakpoint is armed without the async ID handle.
    HitYieldOffsetBreakpoint();
}

TEST_F(StepperAsyncTest, ContinuesAsyncStepWhenAsyncIdGetterFunctionIsMissing)
{
    ExpectYieldOffsetStep();
    m_module.functions.erase(m_objectIdGetterMethod);

    // The builder type declares the async ID property getter, but the module serves no function for the method, so
    // the async ID of the awaited state is unknown and the resume offset breakpoint is armed without the handle.
    HitYieldOffsetBreakpoint();
}

TEST_F(StepperAsyncTest, ContinuesAsyncStepWhenAsyncIdGetterFunctionRequestFails)
{
    ExpectYieldOffsetStep();
    m_module.getFunctionFromTokenResult = E_FAIL;

    // The module cannot serve the function of the async ID property getter, so the async ID of the awaited state is
    // unknown and the resume offset breakpoint is armed without the async ID handle.
    HitYieldOffsetBreakpoint();
}

TEST_F(StepperAsyncTest, ContinuesAsyncStepWhenAsyncIdGetterLookupFails)
{
    ExpectYieldOffsetStep();
    m_metaDataImport.enumMethodsWithNameResult = E_FAIL;

    // The metadata enumeration failure leaves the async ID of the awaited state unknown, which the async stepper
    // treats like a missing property getter.
    HitYieldOffsetBreakpoint();
}

TEST_F(StepperAsyncTest, ContinuesAsyncStepWhenAsyncIdBuilderTypeIsUnavailable)
{
    ExpectYieldOffsetStep();
    m_builderValue.supportsValue2 = false;

    // The builder value has no exact type, so the async ID property getter cannot be resolved, and the async ID of
    // the awaited state is unknown.
    HitYieldOffsetBreakpoint();
}

TEST_F(StepperAsyncTest, FallsBackToSimpleStepWhenResumeBreakpointCreationFails)
{
    ExpectYieldOffsetStep();
    m_code.createBreakpointResult = E_FAIL;

    m_frame.ipOffset = firstYieldOffset;
    EXPECT_EQ(HitBreakpoint(), S_IGNORE);

    // The async step is removed and the initial step is set up again, since the async stepper cannot continue.
    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).stepType, StepType::StepOver);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, FallsBackToSimpleStepWhenResumeBreakpointActivationFails)
{
    ExpectYieldOffsetStep();
    m_code.activateBreakpointResult = E_FAIL;

    m_frame.ipOffset = firstYieldOffset;
    EXPECT_EQ(HitBreakpoint(), S_IGNORE);

    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    ASSERT_EQ(m_code.breakpoints.size(), 2U);
    EXPECT_FALSE(m_code.breakpoints.at(1).isActive);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, FallsBackToInitialStepTypeWhenResumeBreakpointCannotBeSetUp)
{
    ExpectYieldOffsetStep(StepType::StepIn);
    m_code.createBreakpointResult = E_FAIL;

    m_frame.ipOffset = firstYieldOffset;
    EXPECT_EQ(HitBreakpoint(), S_IGNORE);

    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).stepType, StepType::StepIn);
}

TEST_F(StepperAsyncTest, FallsBackToSimpleStepWhenResumeOffsetCodeRequestFails)
{
    ExpectYieldOffsetStep(StepType::StepIn);
    m_moveNextFunction.getILCodeResult = E_FAIL;

    // The IL code of the method is not available for the resume offset breakpoint, so the async step is removed and
    // the initial step is set up again through the simple stepper.
    m_frame.ipOffset = firstYieldOffset;
    EXPECT_EQ(HitBreakpoint(), S_IGNORE);

    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).stepType, StepType::StepIn);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenFallbackStepSetupFails)
{
    ExpectYieldOffsetStep(StepType::StepIn);
    m_code.createBreakpointResult = E_FAIL;
    GetStub().simpleStepSetupResult = E_FAIL;

    m_frame.ipOffset = firstYieldOffset;
    EXPECT_EQ(HitBreakpoint(), E_FAIL);

    // The async step is removed even when the simple step cannot be set up again for the yield offset breakpoint.
    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).stepType, StepType::StepIn);
    ExpectDisarmedBreakpointHit();
}

// -----------------------------------------------------------------------------
// ManagedCallbackBreakpoint() - the resume offset breakpoint hit
// -----------------------------------------------------------------------------

TEST_F(StepperAsyncTest, RestoresInitialStepTypeWhenAsyncStepFinishesOnSameThread)
{
    ExpectYieldOffsetStep(StepType::StepIn);
    HitYieldOffsetBreakpoint();

    m_frame.ipOffset = firstResumeOffset;
    EXPECT_EQ(HitBreakpoint(), S_IGNORE);

    // The awaited state resumes on the thread that started the step: the async step is removed and the initial step
    // is set up through the simple stepper, without the async ID check.
    EXPECT_FALSE(m_code.breakpoints.at(1).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).stepType, StepType::StepIn);
    EXPECT_EQ(GetStub().callFunctionCalls.size(), 1U);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenResumeStepSetupFails)
{
    ExpectYieldOffsetStep(StepType::StepIn);
    HitYieldOffsetBreakpoint();

    m_frame.ipOffset = firstResumeOffset;
    GetStub().simpleStepSetupResult = E_FAIL;
    EXPECT_EQ(HitBreakpoint(), E_FAIL);

    // The async step is removed even when the simple step cannot be set up again for the thread that started the
    // step.
    EXPECT_FALSE(m_code.breakpoints.at(1).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).stepType, StepType::StepIn);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, KeepsAsyncStepWhenParallelExecutionResumesAtResumeOffset)
{
    ExpectYieldOffsetStep();
    PrepareSecondThread();
    HitYieldOffsetBreakpoint();

    m_previousAsyncIdValue.address = otherAsyncIdAddress;
    m_frame.ipOffset = firstResumeOffset;
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_IGNORE);

    // A parallel execution of the async method resumes, so the async step keeps following the awaited state.
    EXPECT_TRUE(m_code.breakpoints.at(1).isActive);
    EXPECT_TRUE(GetStub().simpleStepSetupCalls.empty());
    EXPECT_EQ(m_code.breakpoints.size(), 2U);
}

TEST_F(StepperAsyncTest, KeepsAsyncStepForStrongAsyncIdHandle)
{
    ExpectYieldOffsetStep();
    PrepareSecondThread();
    m_asyncIdHandle.handleType = CorDebugHandleType::HANDLE_STRONG;
    HitYieldOffsetBreakpoint();

    m_currentAsyncIdValue.address = testAsyncIdAddress;
    m_previousAsyncIdValue.address = otherAsyncIdAddress;
    m_frame.ipOffset = firstResumeOffset;
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_IGNORE);

    EXPECT_TRUE(m_code.breakpoints.at(1).isActive);
    EXPECT_TRUE(GetStub().simpleStepSetupCalls.empty());
}

TEST_F(StepperAsyncTest, FallsBackToSimpleStepWhenAsyncMethodResumesOnAnotherThread)
{
    ExpectYieldOffsetStep(StepType::StepIn);
    PrepareSecondThread();
    HitYieldOffsetBreakpoint();

    // The awaited state resumes on another thread, so the async stepper hands the step over to the simple stepper
    // of that thread.
    m_previousAsyncIdValue.address = testAsyncIdAddress;
    m_frame.ipOffset = firstResumeOffset;
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_IGNORE);

    EXPECT_FALSE(m_code.breakpoints.at(1).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).pThread, &m_secondThread);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).stepType, StepType::StepIn);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ReportsFailureWhenParallelResumeStepSetupFails)
{
    ExpectYieldOffsetStep(StepType::StepIn);
    PrepareSecondThread();
    HitYieldOffsetBreakpoint();

    m_frame.ipOffset = firstResumeOffset;
    GetStub().simpleStepSetupResult = E_FAIL;
    EXPECT_EQ(HitBreakpoint(m_secondThread), E_FAIL);

    // The async step is removed even when the simple step cannot be set up again for the thread that resumes the
    // awaited state.
    EXPECT_FALSE(m_code.breakpoints.at(1).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).pThread, &m_secondThread);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, FallsBackToSimpleStepWhenCurrentAsyncIdEvaluationHasNoResult)
{
    ExpectYieldOffsetStep();
    PrepareSecondThread();
    HitYieldOffsetBreakpoint();

    // The evaluation of the async ID property getter reports CORDBG_S_FUNC_EVAL_HAS_NO_RESULT without a result
    // value, so the current async ID is unknown.
    GetStub().callFunctionResult = CORDBG_S_FUNC_EVAL_HAS_NO_RESULT;
    GetStub().pCallFunctionResultValue = nullptr;
    m_previousAsyncIdValue.address = otherAsyncIdAddress;
    m_frame.ipOffset = firstResumeOffset;
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_IGNORE);

    EXPECT_FALSE(m_code.breakpoints.at(1).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).pThread, &m_secondThread);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, FallsBackToSimpleStepWhenCurrentAsyncIdCannotBeRead)
{
    ExpectYieldOffsetStep();
    PrepareSecondThread();
    HitYieldOffsetBreakpoint();

    m_currentAsyncIdValue.getAddressResult = E_FAIL;
    m_previousAsyncIdValue.address = otherAsyncIdAddress;
    m_frame.ipOffset = firstResumeOffset;
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_IGNORE);

    EXPECT_FALSE(m_code.breakpoints.at(1).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).pThread, &m_secondThread);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, FallsBackToSimpleStepWhenCurrentAsyncIdCannotBeDereferenced)
{
    ExpectYieldOffsetStep();
    PrepareSecondThread();
    HitYieldOffsetBreakpoint();

    // The async ID value of the resume offset breakpoint cannot be dereferenced, so the current async ID is unknown.
    GetStub().dereferencedValues[m_asyncIdHandle.AsValue()] = {m_currentAsyncIdValue.AsValue(), false, E_FAIL};
    m_previousAsyncIdValue.address = otherAsyncIdAddress;
    m_frame.ipOffset = firstResumeOffset;
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_IGNORE);

    EXPECT_FALSE(m_code.breakpoints.at(1).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).pThread, &m_secondThread);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, FallsBackToSimpleStepWhenCurrentAsyncIdIsNull)
{
    ExpectYieldOffsetStep();
    PrepareSecondThread();
    HitYieldOffsetBreakpoint();

    GetStub().dereferencedValues[m_asyncIdHandle.AsValue()] = {m_currentAsyncIdValue.AsValue(), true};
    m_previousAsyncIdValue.address = otherAsyncIdAddress;
    m_frame.ipOffset = firstResumeOffset;
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_IGNORE);

    EXPECT_FALSE(m_code.breakpoints.at(1).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, FallsBackToSimpleStepWhenPreviousAsyncIdCannotBeRead)
{
    ExpectYieldOffsetStep();
    PrepareSecondThread();
    HitYieldOffsetBreakpoint();

    m_currentAsyncIdValue.address = otherAsyncIdAddress;
    m_previousAsyncIdValue.getAddressResult = E_FAIL;
    m_frame.ipOffset = firstResumeOffset;
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_IGNORE);

    EXPECT_FALSE(m_code.breakpoints.at(1).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, FallsBackToSimpleStepWhenPreviousAsyncIdCannotBeDereferenced)
{
    ExpectYieldOffsetStep();
    PrepareSecondThread();
    HitYieldOffsetBreakpoint();

    // The async ID value of the yield offset breakpoint cannot be dereferenced, so the previous async ID is unknown.
    GetStub().dereferencedValues[m_previousAsyncIdValue.AsValue()] = {nullptr, false, E_FAIL};
    m_currentAsyncIdValue.address = otherAsyncIdAddress;
    m_frame.ipOffset = firstResumeOffset;
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_IGNORE);

    EXPECT_FALSE(m_code.breakpoints.at(1).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).pThread, &m_secondThread);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, FallsBackToSimpleStepWhenPreviousAsyncIdIsNull)
{
    ExpectYieldOffsetStep();
    PrepareSecondThread();
    HitYieldOffsetBreakpoint();

    GetStub().dereferencedValues[m_previousAsyncIdValue.AsValue()] = {m_previousAsyncIdValue.AsValue(), true};
    m_currentAsyncIdValue.address = otherAsyncIdAddress;
    m_frame.ipOffset = firstResumeOffset;
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_IGNORE);

    EXPECT_FALSE(m_code.breakpoints.at(1).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).pThread, &m_secondThread);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, FallsBackToSimpleStepWhenAsyncIdHandleDereferenceFails)
{
    ExpectYieldOffsetStep();
    PrepareSecondThread();
    HitYieldOffsetBreakpoint();

    m_currentAsyncIdValue.address = otherAsyncIdAddress;
    m_asyncIdHandle.dereferenceResult = E_FAIL;
    m_frame.ipOffset = firstResumeOffset;
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_IGNORE);

    EXPECT_FALSE(m_code.breakpoints.at(1).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, FallsBackToSimpleStepWhenAsyncIdHandleIsWeak)
{
    ExpectYieldOffsetStep();
    PrepareSecondThread();
    m_asyncIdHandle.handleType = CorDebugHandleType::HANDLE_WEAK_TRACK_RESURRECTION;
    HitYieldOffsetBreakpoint();

    // The weak handle is not kept as the async ID of the await block, so the async ID of the awaited state is
    // unknown when another thread hits the resume offset breakpoint.
    m_currentAsyncIdValue.address = testAsyncIdAddress;
    m_previousAsyncIdValue.address = otherAsyncIdAddress;
    m_frame.ipOffset = firstResumeOffset;
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_IGNORE);

    EXPECT_FALSE(m_code.breakpoints.at(1).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    ExpectDisarmedBreakpointHit();
}

// -----------------------------------------------------------------------------
// ManagedCallbackBreakpoint() - the wait completion notification breakpoint hit
// -----------------------------------------------------------------------------

TEST_F(StepperAsyncTest, HandlesWaitCompletionNotification)
{
    ExpectWaitCompletionNotification();

    HitWaitCompletionNotification();

    // The notification breakpoint is disarmed, and the step-out of the method is continued by the simple stepper.
    EXPECT_FALSE(m_notifyCode.breakpoints.at(0).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).stepType, StepType::StepOut);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, HandlesWaitCompletionNotificationOnAnotherThread)
{
    ExpectWaitCompletionNotification();
    PrepareSecondThread();

    // The wait completion notification belongs to the step-out of the async method, so it is handled on the thread
    // that resumes the method, not only on the thread that started the step.
    m_frame.functionToken = notifyDebuggerMethodToken;
    m_moveNextFunction.pModule = &m_coreLibModule;
    EXPECT_EQ(HitBreakpoint(m_secondThread), S_IGNORE);

    EXPECT_FALSE(m_notifyCode.breakpoints.at(0).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).pThread, &m_secondThread);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).stepType, StepType::StepOut);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ClearsAsyncStepWhenWaitCompletionNotificationIsHit)
{
    ExpectYieldOffsetStep();
    ExpectWaitCompletionNotification();

    // The wait completion notification belongs to another step, so its hit interrupts the async step like any other
    // method breakpoint: the yield offset breakpoint is disarmed and the notification stays armed.
    m_frame.functionToken = notifyDebuggerMethodToken;
    m_moveNextFunction.pModule = &m_coreLibModule;
    EXPECT_EQ(HitBreakpoint(), S_OK);
    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    EXPECT_TRUE(m_notifyCode.breakpoints.at(0).isActive);

    // The next notification hit finishes the step-out.
    EXPECT_EQ(HitBreakpoint(), S_IGNORE);
    EXPECT_FALSE(m_notifyCode.breakpoints.at(0).isActive);
    ASSERT_EQ(GetStub().simpleStepSetupCalls.size(), 1U);
    EXPECT_EQ(GetStub().simpleStepSetupCalls.at(0).stepType, StepType::StepOut);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, IgnoresWaitCompletionNotificationOfAnotherModule)
{
    ExpectWaitCompletionNotification();

    // The method token of the frame matches the notification method, but the frame belongs to the debuggee module,
    // not to System.Private.CoreLib.
    m_frame.functionToken = notifyDebuggerMethodToken;
    EXPECT_EQ(HitBreakpoint(), S_OK);

    EXPECT_TRUE(m_notifyCode.breakpoints.at(0).isActive);
    EXPECT_TRUE(GetStub().simpleStepSetupCalls.empty());
}

TEST_F(StepperAsyncTest, ReportsFailureWhenNotificationModuleBaseAddressRequestFails)
{
    ExpectWaitCompletionNotification();
    m_frame.functionToken = notifyDebuggerMethodToken;
    m_moveNextFunction.pModule = &m_coreLibModule;
    m_coreLibModule.getBaseAddressResult = E_FAIL;

    EXPECT_EQ(HitBreakpoint(), E_FAIL);
    EXPECT_TRUE(m_notifyCode.breakpoints.at(0).isActive);
    EXPECT_TRUE(GetStub().simpleStepSetupCalls.empty());
}

TEST_F(StepperAsyncTest, ReportsFailureWhenSimpleStepOutOfNotificationFails)
{
    ExpectWaitCompletionNotification();
    GetStub().simpleStepSetupResult = E_FAIL;

    // The notification breakpoint is disarmed before the simple step-out is requested, so the failed step-out does
    // not leave the notification breakpoint armed.
    m_frame.functionToken = notifyDebuggerMethodToken;
    m_moveNextFunction.pModule = &m_coreLibModule;
    EXPECT_EQ(HitBreakpoint(), E_FAIL);

    EXPECT_FALSE(m_notifyCode.breakpoints.at(0).isActive);
    ExpectDisarmedBreakpointHit();
}

// -----------------------------------------------------------------------------
// ManagedCallbackStepComplete()
// -----------------------------------------------------------------------------

TEST_F(StepperAsyncTest, IgnoresStepCompleteWithoutAsyncStepping)
{
    EXPECT_EQ(AsyncStepper::ManagedCallbackStepComplete(), S_OK);
    EXPECT_TRUE(m_code.breakpoints.empty());
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ResetsYieldOffsetBreakpointOnStepComplete)
{
    ExpectYieldOffsetStep();

    // The step was completed before the await block was reached, so the yield offset breakpoint is disarmed.
    EXPECT_EQ(AsyncStepper::ManagedCallbackStepComplete(), S_OK);
    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, ResetsResumeOffsetBreakpointOnStepComplete)
{
    ExpectYieldOffsetStep();
    HitYieldOffsetBreakpoint();

    // The step completion discards the async step even when it waits for the resume offset, so the resume offset
    // breakpoint is disarmed.
    EXPECT_EQ(AsyncStepper::ManagedCallbackStepComplete(), S_OK);
    EXPECT_FALSE(m_code.breakpoints.at(1).isActive);
    EXPECT_EQ(m_code.breakpoints.at(1).activateRequests, (std::vector<BOOL>{TRUE, FALSE}));
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, KeepsWaitCompletionNotificationOnStepComplete)
{
    ExpectWaitCompletionNotification();

    // The wait completion notification does not belong to the completed step, so it stays armed.
    EXPECT_EQ(AsyncStepper::ManagedCallbackStepComplete(), S_OK);
    EXPECT_TRUE(m_notifyCode.breakpoints.at(0).isActive);

    HitWaitCompletionNotification();
    EXPECT_FALSE(m_notifyCode.breakpoints.at(0).isActive);
}

TEST_F(StepperAsyncTest, KeepsWaitCompletionNotificationOnStepCompleteWithAsyncStep)
{
    ExpectYieldOffsetStep();
    ExpectWaitCompletionNotification();

    // The step completion releases the async step, and the wait completion notification stays armed since it does
    // not belong to the completed step.
    EXPECT_EQ(AsyncStepper::ManagedCallbackStepComplete(), S_OK);
    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    EXPECT_TRUE(m_notifyCode.breakpoints.at(0).isActive);

    // The notification breakpoint is still armed, so its hit finishes the step-out.
    HitWaitCompletionNotification();
    EXPECT_FALSE(m_notifyCode.breakpoints.at(0).isActive);
}

// -----------------------------------------------------------------------------
// DisableAll()
// -----------------------------------------------------------------------------

TEST_F(StepperAsyncTest, DisablesNothingWithoutAsyncStepping)
{
    EXPECT_EQ(AsyncStepper::DisableAll(), S_OK);
    EXPECT_TRUE(m_code.breakpoints.empty());
    EXPECT_TRUE(m_notifyCode.breakpoints.empty());
}

TEST_F(StepperAsyncTest, DisablesYieldOffsetBreakpoint)
{
    ExpectYieldOffsetStep();

    EXPECT_EQ(AsyncStepper::DisableAll(), S_OK);
    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, DisablesResumeOffsetBreakpoint)
{
    ExpectYieldOffsetStep();
    HitYieldOffsetBreakpoint();

    EXPECT_EQ(AsyncStepper::DisableAll(), S_OK);
    EXPECT_EQ(m_code.breakpoints.size(), 2U);
    EXPECT_FALSE(m_code.breakpoints.at(1).isActive);
    EXPECT_EQ(m_code.breakpoints.at(1).activateRequests, (std::vector<BOOL>{TRUE, FALSE}));
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, DisablesWaitCompletionNotification)
{
    ExpectWaitCompletionNotification();

    EXPECT_EQ(AsyncStepper::DisableAll(), S_OK);
    EXPECT_FALSE(m_notifyCode.breakpoints.at(0).isActive);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, DisablesAsyncStepAndWaitCompletionNotification)
{
    ExpectYieldOffsetStep();
    ExpectWaitCompletionNotification();

    // Both the async step breakpoint and the wait completion notification breakpoint are disarmed.
    EXPECT_EQ(AsyncStepper::DisableAll(), S_OK);
    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    EXPECT_FALSE(m_notifyCode.breakpoints.at(0).isActive);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, DisablesYieldOffsetBreakpointWithoutTouchingInactiveNotification)
{
    ExpectWaitCompletionNotification();
    ASSERT_EQ(AsyncStepper::DisableAll(), S_OK);
    ExpectYieldOffsetStep();

    // The notification breakpoint is disarmed already, so only the yield offset breakpoint is disabled.
    EXPECT_EQ(AsyncStepper::DisableAll(), S_OK);
    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    ASSERT_EQ(m_notifyCode.breakpoints.size(), 1U);
    EXPECT_EQ(m_notifyCode.breakpoints.at(0).activateRequests, (std::vector<BOOL>{TRUE, FALSE}));
    ExpectDisarmedBreakpointHit();
}

// -----------------------------------------------------------------------------
// Cleanup()
// -----------------------------------------------------------------------------

TEST_F(StepperAsyncTest, CleanupResetsAsyncStep)
{
    ExpectYieldOffsetStep();

    AsyncStepper::Cleanup();

    EXPECT_FALSE(m_code.breakpoints.at(0).isActive);
    ExpectDisarmedBreakpointHit();
    EXPECT_EQ(AsyncStepper::ManagedCallbackStepComplete(), S_OK);
    EXPECT_EQ(AsyncStepper::DisableAll(), S_OK);
}

TEST_F(StepperAsyncTest, CleanupIsIdempotent)
{
    ExpectWaitCompletionNotification();

    AsyncStepper::Cleanup();
    AsyncStepper::Cleanup();

    EXPECT_FALSE(m_notifyCode.breakpoints.at(0).isActive);
    ExpectDisarmedBreakpointHit();
}

TEST_F(StepperAsyncTest, CleanupWithoutAsyncStepping)
{
    AsyncStepper::Cleanup();

    // The cleanup of a disarmed async stepper leaves the stepper functional, so the next step-out is set up.
    ExpectWaitCompletionNotification();
}
