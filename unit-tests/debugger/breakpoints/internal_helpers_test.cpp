// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Breakpoint helpers (src/debugger/breakpoints/internal_helpers.cpp): the comparison of the function breakpoints of
// a stop, the evaluation of the breakpoint conditions and the hit conditions, the native address of a breakpoint,
// the skip of the methods that are not user code, and the registry of the managed breakpoints that all breakpoint
// layers share.
//
// The breakpoint helpers read and activate the breakpoints through the managed debugging API objects of a fake
// debuggee (see internal_helpers_test_util.h), they read the custom attributes of a method through
// MetadataTestUtil::FakeMetaDataImport, and the expression evaluation, the metadata helpers and the value printer
// that they call are the doubles of internal_helpers_test_stub.cpp. The registry of the managed breakpoints and the
// debugger configuration are process-wide states, so the fixture cleans the registry and resets the configuration
// and the doubles before and after every test.

#include "config/config.h"
#include "debugger/breakpoints/internal_helpers.h"
#include "metadata/attributes.h"
#include "unit-tests/debugger/breakpoints/internal_helpers_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include "utils/hresult.h"
#include "utils/utf.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace
{

namespace BreakpointHelpers = DNCDbg::BreakpointHelpers;
namespace Config = DNCDbg::Config;

using DNCDbg::DebuggerAttribute;
using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::HitCondition;
using DNCDbg::HitConditionOp;
using DNCDbg::S_SKIP;
using DNCDbg::ToRelease;
using DNCDbg::WSTRING;

using InternalHelpersTestUtil::FakeCode;
using InternalHelpersTestUtil::FakeFunction;
using InternalHelpersTestUtil::FakeFunctionBreakpoint;
using InternalHelpersTestUtil::FakeModule;
using InternalHelpersTestUtil::FakeThread;
using InternalHelpersTestUtil::FakeValue;
using InternalHelpersTestUtil::GetStub;
using InternalHelpersTestUtil::InternalHelpersStub;
using MetadataTestUtil::FakeMetaDataImport;

// The module addresses of the modules of the tests.
constexpr CORDB_ADDRESS testModAddress = 0x10000000;
constexpr CORDB_ADDRESS otherModAddress = 0x20000000;

// The method tokens of the methods of the tests.
constexpr mdMethodDef testMethodToken = 0x06000001;
constexpr mdMethodDef otherMethodToken = 0x06000002;

// The IL offsets of the code points of the tests.
constexpr uint32_t testIlOffset = 8;
constexpr uint32_t otherIlOffset = 16;

// The native addresses of the code points of the tests.
constexpr CORDB_ADDRESS testNativeAddress = 0x7FF000001000;
constexpr CORDB_ADDRESS otherNativeAddress = 0x7FF000002000;

// The condition that the tests evaluate.
constexpr const char *pTestCondition = "value > 0";

// The error text of a condition that the debugger cannot evaluate.
constexpr const char *pEvaluationError = "The name 'value' does not exist in the current context.";

// -----------------------------------------------------------------------------
// Helpers
// -----------------------------------------------------------------------------

// Adds DebuggerHiddenAttribute to the method `methodToken` of the metadata import of the tests. The breakpoint
// helpers only check whether the attribute is applied, so the blob of the attribute stays empty.
void AddHiddenAttribute(FakeMetaDataImport &metadataImport, mdMethodDef methodToken)
{
    const mdTypeRef attrTypeToken = metadataImport.AddTypeRef(DebuggerAttribute::GetHidden());
    const mdMemberRef attrCtorToken = metadataImport.AddMemberRef(attrTypeToken, W(".ctor"));
    metadataImport.AddCustomAttribute(methodToken, attrCtorToken, {});
}

// Returns whether the hit condition `op` with the operand `n` enables the breakpoint at the hit count `hitCount`.
[[nodiscard]] bool IsHitConditionEnabled(uint32_t hitCount, HitConditionOp op, uint32_t n)
{
    return BreakpointHelpers::IsEnableByHitCondition(hitCount, HitCondition{op, n});
}

// -----------------------------------------------------------------------------
// Test fixture
// -----------------------------------------------------------------------------

// Fixture of the breakpoint helpers tests. The registry of the managed breakpoints and the debugger configuration
// are process-wide states, so the fixture cleans the registry and resets the configuration, including the Just My
// Code option, and the doubles before and after every test. The debuggee of the tests is a module with two methods
// that have IL code, so a test uses the method and the IL offset that the breakpoint location needs.
class BreakpointHelpersTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = InternalHelpersStub{};
        Config::Initialize({});
        Config::SetJustMyCode(true);
        BreakpointHelpers::Cleanup();

        m_module.baseAddress = testModAddress;
        m_module.pMetaDataImport = &m_metaDataImport;
        m_module.functions.emplace(testMethodToken, &m_function);
        m_module.functions.emplace(otherMethodToken, &m_otherFunction);

        m_function.methodDef = testMethodToken;
        m_function.pModule = &m_module;
        m_function.pCode = &m_code;
        m_code.pFunction = &m_function;

        m_otherFunction.methodDef = otherMethodToken;
        m_otherFunction.pModule = &m_module;
        m_otherFunction.pCode = &m_otherCode;
        m_otherCode.pFunction = &m_otherFunction;

        // A condition of the tests evaluates to a boolean result that is met.
        GetStub().pEvaluateResultValue = &m_value;
        GetStub().displayTypeName = "bool";
        GetStub().printedValue = "true";
    }

    void TearDown() override
    {
        BreakpointHelpers::Cleanup();
        Config::SetJustMyCode(true);
        Config::Initialize({});
        GetStub() = InternalHelpersStub{};
    }

  public:

    // Activates the managed breakpoint of the code point of the tests and returns the result of the activation. The
    // caller owns a reference of the breakpoint, which the registry drops when the breakpoint is deactivated.
    [[nodiscard]] HRESULT ActivateTestBreakpoint(ToRelease<ICorDebugFunctionBreakpoint> &trBreakpoint)
    {
        return BreakpointHelpers::ActivateManagedBreakpoint(testModAddress, testMethodToken, testIlOffset, &m_module,
                                                            &trBreakpoint);
    }

    // Configures `breakpoint` as a breakpoint of the code point of the tests: the method of the tests at the IL
    // offset of the tests.
    void ConfigureTestBreakpoint(FakeFunctionBreakpoint &breakpoint)
    {
        breakpoint.pFunction = &m_function;
        breakpoint.ilOffset = testIlOffset;
    }

    // The metadata import of the fake modules, the module of the tests, the method of the tests and its IL code,
    // and the second method of the module of the tests and its IL code.
    FakeMetaDataImport m_metaDataImport;
    FakeModule m_module;
    FakeFunction m_function;
    FakeCode m_code;
    FakeFunction m_otherFunction;
    FakeCode m_otherCode;

    // The thread and the result value of the breakpoint condition of the tests.
    FakeThread m_thread;
    FakeValue m_value;

    // The breakpoints that the tests compare, resolve the native address of, activate and deactivate.
    FakeFunctionBreakpoint m_breakpoint1;
    FakeFunctionBreakpoint m_breakpoint2;
};

// -----------------------------------------------------------------------------
// HashCombine()
// -----------------------------------------------------------------------------

// The hash combines both the seed and the value, so the different combinations of the values of a breakpoint
// location do not collapse to the same hash.
TEST(BreakpointHelpersHashCombineTest, SpreadsCombinedValues)
{
    constexpr size_t seedCount = 4;
    constexpr size_t valueCount = 4;

    std::vector<size_t> hashes;
    hashes.reserve(seedCount * valueCount);
    for (size_t seed = 0; seed < seedCount; ++seed)
    {
        for (size_t value = 0; value < valueCount; ++value)
        {
            hashes.push_back(BreakpointHelpers::HashCombine(seed, value));
        }
    }

    std::sort(hashes.begin(), hashes.end());
    EXPECT_EQ(std::adjacent_find(hashes.cbegin(), hashes.cend()), hashes.cend());
}

// Combining two values in the opposite order yields another hash, so the order in which a breakpoint location
// combines its fields affects the hash of the location.
TEST(BreakpointHelpersHashCombineTest, DependsOnOrderOfValues)
{
    EXPECT_NE(BreakpointHelpers::HashCombine(1, 2), BreakpointHelpers::HashCombine(2, 1));
}

// A zero seed or a zero value still spreads the hash, so a breakpoint location does not hash to zero.
TEST(BreakpointHelpersHashCombineTest, MixesSeedAndValue)
{
    EXPECT_NE(BreakpointHelpers::HashCombine(0, 0), 0U);
    EXPECT_NE(BreakpointHelpers::HashCombine(0, 0), BreakpointHelpers::HashCombine(0, 1));
    EXPECT_NE(BreakpointHelpers::HashCombine(0, 0), BreakpointHelpers::HashCombine(1, 0));
}

// The hash combination is a constant expression, so the hash of a breakpoint location can be computed at compile
// time.
TEST(BreakpointHelpersHashCombineTest, CombinesHashesAtCompileTime)
{
    constexpr size_t compileTimeHash = BreakpointHelpers::HashCombine(0x1234, 0x5678);
    EXPECT_EQ(compileTimeHash, BreakpointHelpers::HashCombine(0x1234, 0x5678));
}

// -----------------------------------------------------------------------------
// IsSameFunctionBreakpoint()
// -----------------------------------------------------------------------------

// Breakpoints of the same method of the same module at the same IL offset are the same function breakpoint.
TEST_F(BreakpointHelpersTest, ReportsSameFunctionBreakpoint)
{
    ConfigureTestBreakpoint(m_breakpoint1);
    ConfigureTestBreakpoint(m_breakpoint2);

    EXPECT_EQ(BreakpointHelpers::IsSameFunctionBreakpoint(&m_breakpoint1, &m_breakpoint2), S_OK);
}

// A null breakpoint cannot be compared, so the check reports a failure.
TEST_F(BreakpointHelpersTest, ReportsFailureForNullFunctionBreakpoint)
{
    ConfigureTestBreakpoint(m_breakpoint1);

    EXPECT_EQ(BreakpointHelpers::IsSameFunctionBreakpoint(nullptr, &m_breakpoint1), E_FAIL);
    EXPECT_EQ(BreakpointHelpers::IsSameFunctionBreakpoint(&m_breakpoint1, nullptr), E_FAIL);
    EXPECT_EQ(m_breakpoint1.getOffsetCalls, 0U);
}

// Breakpoints of another IL offset of the same method are different function breakpoints, and the check stops
// before it reads the function of the breakpoints.
TEST_F(BreakpointHelpersTest, ReportsDifferentBreakpointOfAnotherOffset)
{
    ConfigureTestBreakpoint(m_breakpoint1);
    ConfigureTestBreakpoint(m_breakpoint2);
    m_breakpoint2.ilOffset = otherIlOffset;

    EXPECT_EQ(BreakpointHelpers::IsSameFunctionBreakpoint(&m_breakpoint1, &m_breakpoint2), S_FALSE);
    EXPECT_EQ(m_breakpoint1.getFunctionCalls, 0U);
    EXPECT_EQ(m_breakpoint2.getFunctionCalls, 0U);
}

// Breakpoints of another method of the same module at the same IL offset are different function breakpoints, and
// the check stops before it reads the module of the methods.
TEST_F(BreakpointHelpersTest, ReportsDifferentBreakpointOfAnotherMethod)
{
    ConfigureTestBreakpoint(m_breakpoint1);
    ConfigureTestBreakpoint(m_breakpoint2);
    m_breakpoint2.pFunction = &m_otherFunction;

    EXPECT_EQ(BreakpointHelpers::IsSameFunctionBreakpoint(&m_breakpoint1, &m_breakpoint2), S_FALSE);
    EXPECT_EQ(m_function.getModuleCalls, 0U);
    EXPECT_EQ(m_otherFunction.getModuleCalls, 0U);
}

// Breakpoints of the same method token in another module at the same IL offset are different function breakpoints,
// since the same token of another module names another method of the debuggee.
TEST_F(BreakpointHelpersTest, ReportsDifferentBreakpointOfAnotherModule)
{
    ConfigureTestBreakpoint(m_breakpoint1);
    ConfigureTestBreakpoint(m_breakpoint2);

    FakeModule otherModule;
    otherModule.baseAddress = otherModAddress;
    FakeFunction otherModuleFunction;
    otherModuleFunction.methodDef = testMethodToken;
    otherModuleFunction.pModule = &otherModule;
    m_breakpoint2.pFunction = &otherModuleFunction;

    EXPECT_EQ(BreakpointHelpers::IsSameFunctionBreakpoint(&m_breakpoint1, &m_breakpoint2), S_FALSE);
}

// A failed lookup of the IL offset of a breakpoint fails the check.
TEST_F(BreakpointHelpersTest, ReportsFailureOfBreakpointOffset)
{
    ConfigureTestBreakpoint(m_breakpoint1);
    ConfigureTestBreakpoint(m_breakpoint2);

    m_breakpoint1.getOffsetResult = E_FAIL;
    EXPECT_EQ(BreakpointHelpers::IsSameFunctionBreakpoint(&m_breakpoint1, &m_breakpoint2), E_FAIL);

    m_breakpoint1.getOffsetResult = S_OK;
    m_breakpoint2.getOffsetResult = E_FAIL;
    EXPECT_EQ(BreakpointHelpers::IsSameFunctionBreakpoint(&m_breakpoint1, &m_breakpoint2), E_FAIL);
}

// A failed lookup of the function of a breakpoint fails the check.
TEST_F(BreakpointHelpersTest, ReportsFailureOfBreakpointFunction)
{
    ConfigureTestBreakpoint(m_breakpoint1);
    ConfigureTestBreakpoint(m_breakpoint2);

    m_breakpoint1.getFunctionResult = E_FAIL;
    EXPECT_EQ(BreakpointHelpers::IsSameFunctionBreakpoint(&m_breakpoint1, &m_breakpoint2), E_FAIL);

    m_breakpoint1.getFunctionResult = S_OK;
    m_breakpoint2.getFunctionResult = E_FAIL;
    EXPECT_EQ(BreakpointHelpers::IsSameFunctionBreakpoint(&m_breakpoint1, &m_breakpoint2), E_FAIL);
}

// A failed lookup of the method token of a breakpoint fails the check.
TEST_F(BreakpointHelpersTest, ReportsFailureOfBreakpointMethodToken)
{
    ConfigureTestBreakpoint(m_breakpoint1);
    ConfigureTestBreakpoint(m_breakpoint2);

    m_function.getTokenResult = E_FAIL;
    EXPECT_EQ(BreakpointHelpers::IsSameFunctionBreakpoint(&m_breakpoint1, &m_breakpoint2), E_FAIL);

    m_function.getTokenResult = S_OK;
    m_breakpoint2.pFunction = &m_otherFunction;
    m_otherFunction.getTokenResult = E_FAIL;
    EXPECT_EQ(BreakpointHelpers::IsSameFunctionBreakpoint(&m_breakpoint1, &m_breakpoint2), E_FAIL);
}

// A failed lookup of the module of a breakpoint fails the check.
TEST_F(BreakpointHelpersTest, ReportsFailureOfBreakpointModule)
{
    ConfigureTestBreakpoint(m_breakpoint1);
    ConfigureTestBreakpoint(m_breakpoint2);

    m_function.getModuleResult = E_FAIL;
    EXPECT_EQ(BreakpointHelpers::IsSameFunctionBreakpoint(&m_breakpoint1, &m_breakpoint2), E_FAIL);

    m_function.getModuleResult = S_OK;
    // The second breakpoint is a breakpoint of the same method token, whose module lookup fails.
    m_otherFunction.methodDef = testMethodToken;
    m_otherFunction.getModuleResult = E_FAIL;
    m_breakpoint2.pFunction = &m_otherFunction;
    EXPECT_EQ(BreakpointHelpers::IsSameFunctionBreakpoint(&m_breakpoint1, &m_breakpoint2), E_FAIL);
}

// A failed lookup of the base address of the module of a breakpoint fails the check.
TEST_F(BreakpointHelpersTest, ReportsFailureOfBreakpointModuleAddress)
{
    ConfigureTestBreakpoint(m_breakpoint1);
    ConfigureTestBreakpoint(m_breakpoint2);

    m_module.getBaseAddressResult = E_FAIL;

    EXPECT_EQ(BreakpointHelpers::IsSameFunctionBreakpoint(&m_breakpoint1, &m_breakpoint2), E_FAIL);

    // The second breakpoint is a breakpoint of the same method token in another module, whose base address lookup
    // fails.
    m_module.getBaseAddressResult = S_OK;
    FakeModule otherModule;
    otherModule.baseAddress = otherModAddress;
    otherModule.getBaseAddressResult = E_FAIL;
    FakeFunction otherModuleFunction;
    otherModuleFunction.methodDef = testMethodToken;
    otherModuleFunction.pModule = &otherModule;
    m_breakpoint2.pFunction = &otherModuleFunction;

    EXPECT_EQ(BreakpointHelpers::IsSameFunctionBreakpoint(&m_breakpoint1, &m_breakpoint2), E_FAIL);
}

// -----------------------------------------------------------------------------
// IsEnableByCondition()
// -----------------------------------------------------------------------------

// The condition that evaluates to true is met, so the breakpoint stops the debuggee. The condition is evaluated on
// the active frame of the stopped thread with no format specifier, and the result value is printed with no format
// specifier as well.
TEST_F(BreakpointHelpersTest, ConditionThatEvaluatesToTrueEnablesBreakpoint)
{
    std::string output;

    EXPECT_EQ(BreakpointHelpers::IsEnableByCondition(&m_thread, pTestCondition, output), S_OK);
    EXPECT_TRUE(output.empty());

    ASSERT_EQ(GetStub().evaluateRequests.size(), 1U);
    EXPECT_EQ(GetStub().evaluateRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().evaluateRequests.at(0).frameLevel, FrameLevel{0});
    EXPECT_EQ(GetStub().evaluateRequests.at(0).expression, pTestCondition);
    EXPECT_EQ(GetStub().evaluateRequests.at(0).specifier, FormatSpecifier::None);
    EXPECT_EQ(GetStub().evaluateRequests.at(0).pForcedThisValue, nullptr);

    EXPECT_EQ(GetStub().displayTypeNameRequests, std::vector<ICorDebugValue *>{&m_value});

    ASSERT_EQ(GetStub().printValueRequests.size(), 1U);
    EXPECT_EQ(GetStub().printValueRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().printValueRequests.at(0).pValue, &m_value);
    EXPECT_EQ(GetStub().printValueRequests.at(0).specifier, FormatSpecifier::None);

    // The reference of the result value is released by the helper.
    EXPECT_EQ(m_value.m_refCount, 1U);
}

// The condition that evaluates to false is not met, so the breakpoint does not stop the debuggee.
TEST_F(BreakpointHelpersTest, ConditionThatEvaluatesToFalseDisablesBreakpoint)
{
    GetStub().printedValue = "false";

    std::string output;
    EXPECT_EQ(BreakpointHelpers::IsEnableByCondition(&m_thread, pTestCondition, output), S_FALSE);
    EXPECT_TRUE(output.empty());
}

// A condition of a type other than bool is ignored, so the breakpoint stops the debuggee, and the error explains
// the type that the condition evaluated to.
TEST_F(BreakpointHelpersTest, ConditionOfNonBooleanTypeIsIgnored)
{
    GetStub().displayTypeName = "int";
    GetStub().printedValue = "42";

    std::string output;
    EXPECT_EQ(BreakpointHelpers::IsEnableByCondition(&m_thread, pTestCondition, output), S_OK);
    EXPECT_EQ(output, "The breakpoint condition must evaluate to a boolean operation, result type is int");
}

// A condition that the debugger cannot evaluate is ignored, so the breakpoint stops the debuggee, and the error
// reports that the reason is unknown when the evaluation provides no error text.
TEST_F(BreakpointHelpersTest, FailedConditionEvaluationIsIgnored)
{
    GetStub().evaluateResult = E_FAIL;

    std::string output;
    EXPECT_EQ(BreakpointHelpers::IsEnableByCondition(&m_thread, pTestCondition, output), S_OK);
    EXPECT_EQ(output, "unknown error");
    EXPECT_TRUE(GetStub().displayTypeNameRequests.empty());
    EXPECT_TRUE(GetStub().printValueRequests.empty());
}

// A condition that fails to evaluate is ignored, and the error text of the evaluation is kept, so the breakpoint
// stops the debuggee and the error explains the failure.
TEST_F(BreakpointHelpersTest, FailedConditionEvaluationKeepsErrorText)
{
    GetStub().evaluateResult = E_FAIL;
    GetStub().evaluateError = pEvaluationError;

    std::string output;
    EXPECT_EQ(BreakpointHelpers::IsEnableByCondition(&m_thread, pTestCondition, output), S_OK);
    EXPECT_EQ(output, pEvaluationError);
}

// A condition whose result type the debugger cannot resolve is ignored, so the breakpoint stops the debuggee with
// the unknown error text.
TEST_F(BreakpointHelpersTest, FailedDisplayTypeNameLookupIsIgnored)
{
    GetStub().getFQDisplayTypeNameResult = E_FAIL;

    std::string output;
    EXPECT_EQ(BreakpointHelpers::IsEnableByCondition(&m_thread, pTestCondition, output), S_OK);
    EXPECT_EQ(output, "unknown error");
    EXPECT_EQ(GetStub().displayTypeNameRequests.size(), 1U);
    EXPECT_TRUE(GetStub().printValueRequests.empty());
}

// A condition whose result value the debugger cannot print is ignored, so the breakpoint stops the debuggee with
// the unknown error text, and the reference of the result value is released by the helper.
TEST_F(BreakpointHelpersTest, FailedConditionValuePrintIsIgnored)
{
    GetStub().printValueResult = E_FAIL;

    std::string output;
    EXPECT_EQ(BreakpointHelpers::IsEnableByCondition(&m_thread, pTestCondition, output), S_OK);
    EXPECT_EQ(output, "unknown error");
    EXPECT_EQ(m_value.m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// IsEnableByHitCondition()
// -----------------------------------------------------------------------------

// A breakpoint without a hit condition stops at every hit.
TEST(BreakpointHelpersHitConditionTest, EnablesEveryHitWithoutHitCondition)
{
    EXPECT_TRUE(IsHitConditionEnabled(0, HitConditionOp::None, 0));
    EXPECT_TRUE(IsHitConditionEnabled(1, HitConditionOp::None, 0));
    EXPECT_TRUE(IsHitConditionEnabled(7, HitConditionOp::None, 3));
}

// The `<N` hit condition stops only at the hits before the operand.
TEST(BreakpointHelpersHitConditionTest, EnablesHitsBeforeOperand)
{
    EXPECT_TRUE(IsHitConditionEnabled(0, HitConditionOp::Less, 3));
    EXPECT_TRUE(IsHitConditionEnabled(2, HitConditionOp::Less, 3));
    EXPECT_FALSE(IsHitConditionEnabled(3, HitConditionOp::Less, 3));
    EXPECT_FALSE(IsHitConditionEnabled(4, HitConditionOp::Less, 3));
}

// The `<=N` hit condition stops at the hits up to the operand, including the operand.
TEST(BreakpointHelpersHitConditionTest, EnablesHitsUpToOperand)
{
    EXPECT_TRUE(IsHitConditionEnabled(2, HitConditionOp::LessOrEqual, 3));
    EXPECT_TRUE(IsHitConditionEnabled(3, HitConditionOp::LessOrEqual, 3));
    EXPECT_FALSE(IsHitConditionEnabled(4, HitConditionOp::LessOrEqual, 3));
}

// The `==N` hit condition stops only at the hit of the operand.
TEST(BreakpointHelpersHitConditionTest, EnablesHitOfOperand)
{
    EXPECT_FALSE(IsHitConditionEnabled(2, HitConditionOp::Equal, 3));
    EXPECT_TRUE(IsHitConditionEnabled(3, HitConditionOp::Equal, 3));
    EXPECT_FALSE(IsHitConditionEnabled(4, HitConditionOp::Equal, 3));
}

// The `>N` hit condition stops only at the hits after the operand.
TEST(BreakpointHelpersHitConditionTest, EnablesHitsAfterOperand)
{
    EXPECT_FALSE(IsHitConditionEnabled(2, HitConditionOp::Greater, 3));
    EXPECT_FALSE(IsHitConditionEnabled(3, HitConditionOp::Greater, 3));
    EXPECT_TRUE(IsHitConditionEnabled(4, HitConditionOp::Greater, 3));
}

// The `N` and `>=N` hit conditions stop at the operand and at every hit after it.
TEST(BreakpointHelpersHitConditionTest, EnablesHitsFromOperand)
{
    EXPECT_FALSE(IsHitConditionEnabled(2, HitConditionOp::GreaterOrEqual, 3));
    EXPECT_TRUE(IsHitConditionEnabled(3, HitConditionOp::GreaterOrEqual, 3));
    EXPECT_TRUE(IsHitConditionEnabled(4, HitConditionOp::GreaterOrEqual, 3));
}

// The `%N` hit condition stops at every N-th hit.
TEST(BreakpointHelpersHitConditionTest, EnablesEveryNthHit)
{
    EXPECT_TRUE(IsHitConditionEnabled(0, HitConditionOp::EveryN, 3));
    EXPECT_FALSE(IsHitConditionEnabled(1, HitConditionOp::EveryN, 3));
    EXPECT_FALSE(IsHitConditionEnabled(2, HitConditionOp::EveryN, 3));
    EXPECT_TRUE(IsHitConditionEnabled(3, HitConditionOp::EveryN, 3));
    EXPECT_FALSE(IsHitConditionEnabled(4, HitConditionOp::EveryN, 3));
    EXPECT_TRUE(IsHitConditionEnabled(6, HitConditionOp::EveryN, 3));
    EXPECT_TRUE(IsHitConditionEnabled(1, HitConditionOp::EveryN, 1));
}

// The `%0` hit condition matches no hit, since the zero operand would divide by zero.
TEST(BreakpointHelpersHitConditionTest, DisablesHitsWithZeroOperand)
{
    EXPECT_FALSE(IsHitConditionEnabled(0, HitConditionOp::EveryN, 0));
    EXPECT_FALSE(IsHitConditionEnabled(1, HitConditionOp::EveryN, 0));
    EXPECT_FALSE(IsHitConditionEnabled(3, HitConditionOp::EveryN, 0));
}

// -----------------------------------------------------------------------------
// SkipBreakpoint()
// -----------------------------------------------------------------------------

// A method that Just My Code reports as non-user code is skipped, so the debugger does not set a breakpoint in it.
TEST_F(BreakpointHelpersTest, SkipsNonUserCodeMethod)
{
    m_function.jmcStatus = FALSE;

    EXPECT_EQ(BreakpointHelpers::SkipBreakpoint(&m_module, testMethodToken), S_SKIP);
    EXPECT_EQ(m_module.getFunctionRequests, std::vector<mdMethodDef>{testMethodToken});
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 0U);
}

// A method that Just My Code reports as user code is not skipped, and the custom attributes of the method are not
// read while Just My Code is enabled.
TEST_F(BreakpointHelpersTest, DoesNotSkipUserCodeMethod)
{
    AddHiddenAttribute(m_metaDataImport, testMethodToken);

    EXPECT_EQ(BreakpointHelpers::SkipBreakpoint(&m_module, testMethodToken), S_OK);
    EXPECT_EQ(m_function.getJMCStatusCalls, 1U);
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 0U);
    EXPECT_TRUE(m_metaDataImport.requestedAttributeObjects.empty());
}

// The failed lookup of the Just My Code status of the method is treated as user code, so the breakpoint is not
// skipped while the runtime is not synchronized.
TEST_F(BreakpointHelpersTest, TreatsFailedJustMyCodeStatusAsUserCode)
{
    m_function.getJMCStatusResult = CORDBG_E_PROCESS_NOT_SYNCHRONIZED;

    EXPECT_EQ(BreakpointHelpers::SkipBreakpoint(&m_module, testMethodToken), S_OK);
    EXPECT_EQ(m_function.getJMCStatusCalls, 1U);
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 0U);
}

// The failed lookup of the Just My Code status does not skip the check of DebuggerHiddenAttribute, so a hidden
// method is skipped even when the runtime was not synchronized.
TEST_F(BreakpointHelpersTest, SkipsHiddenMethodWhenJustMyCodeStatusLookupFails)
{
    Config::SetJustMyCode(false);
    m_function.getJMCStatusResult = E_FAIL;
    AddHiddenAttribute(m_metaDataImport, testMethodToken);

    EXPECT_EQ(BreakpointHelpers::SkipBreakpoint(&m_module, testMethodToken), S_SKIP);
    EXPECT_EQ(m_metaDataImport.requestedAttributeObjects, std::vector<mdToken>{testMethodToken});
}

// Without Just My Code, a method marked with DebuggerHiddenAttribute is skipped, and the attribute is read from the
// metadata of the module.
TEST_F(BreakpointHelpersTest, SkipsMethodWithHiddenAttributeWithoutJustMyCode)
{
    Config::SetJustMyCode(false);
    AddHiddenAttribute(m_metaDataImport, testMethodToken);

    EXPECT_EQ(BreakpointHelpers::SkipBreakpoint(&m_module, testMethodToken), S_SKIP);
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
    EXPECT_EQ(m_metaDataImport.requestedAttributeObjects, std::vector<mdToken>{testMethodToken});
    EXPECT_EQ(m_metaDataImport.requestedAttributeNames, std::vector<WSTRING>{DebuggerAttribute::GetHidden()});
}

// Without Just My Code, a method without DebuggerHiddenAttribute is not skipped, and the attribute of the method of
// the breakpoint is checked.
TEST_F(BreakpointHelpersTest, DoesNotSkipMethodWithoutHiddenAttribute)
{
    Config::SetJustMyCode(false);

    EXPECT_EQ(BreakpointHelpers::SkipBreakpoint(&m_module, testMethodToken), S_OK);
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
    EXPECT_EQ(m_metaDataImport.requestedAttributeObjects, std::vector<mdToken>{testMethodToken});
    EXPECT_EQ(m_metaDataImport.requestedAttributeNames, std::vector<WSTRING>{DebuggerAttribute::GetHidden()});
}

// DebuggerHiddenAttribute on another method token does not skip the method, so the check reads the attribute of the
// method of the breakpoint.
TEST_F(BreakpointHelpersTest, ChecksHiddenAttributeOfTheBreakpointMethod)
{
    Config::SetJustMyCode(false);
    AddHiddenAttribute(m_metaDataImport, otherMethodToken);

    EXPECT_EQ(BreakpointHelpers::SkipBreakpoint(&m_module, testMethodToken), S_OK);
    EXPECT_EQ(m_metaDataImport.requestedAttributeObjects, std::vector<mdToken>{testMethodToken});
}

// A failed lookup of the function of the method fails the check, so the breakpoint is not skipped.
TEST_F(BreakpointHelpersTest, ReportsFailureOfMethodFunction)
{
    m_module.getFunctionFromTokenResult = E_FAIL;

    EXPECT_EQ(BreakpointHelpers::SkipBreakpoint(&m_module, testMethodToken), E_FAIL);
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 0U);
}

// A function without the Just My Code interface fails the check, since the status of the method is unknown.
TEST_F(BreakpointHelpersTest, ReportsFailureWithoutJustMyCodeInterface)
{
    m_function.supportsFunction2 = false;

    EXPECT_EQ(BreakpointHelpers::SkipBreakpoint(&m_module, testMethodToken), E_NOINTERFACE);
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 0U);
}

// A failed lookup of the metadata of the module fails the check, since the attributes of the method cannot be read.
TEST_F(BreakpointHelpersTest, ReportsFailureOfModuleMetadata)
{
    Config::SetJustMyCode(false);
    m_module.getMetaDataInterfaceResult = E_FAIL;

    EXPECT_EQ(BreakpointHelpers::SkipBreakpoint(&m_module, testMethodToken), E_FAIL);
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
}

// -----------------------------------------------------------------------------
// GetBreakpointNativeAddress()
// -----------------------------------------------------------------------------

// A null breakpoint has no code point, so its native address cannot be resolved.
TEST_F(BreakpointHelpersTest, ReportsFailureForNativeAddressOfNullBreakpoint)
{
    CORDB_ADDRESS nativeAddress = otherNativeAddress;

    EXPECT_EQ(BreakpointHelpers::GetBreakpointNativeAddress(nullptr, nativeAddress), E_INVALIDARG);
    EXPECT_EQ(nativeAddress, otherNativeAddress);
    EXPECT_TRUE(GetStub().nativeAddressRequests.empty());
}

// The native address of the code point is resolved from the function and the IL offset of the breakpoint.
TEST_F(BreakpointHelpersTest, ReportsNativeAddressOfBreakpoint)
{
    ConfigureTestBreakpoint(m_breakpoint1);
    GetStub().nativeAddress = testNativeAddress;

    CORDB_ADDRESS nativeAddress = 0;
    EXPECT_EQ(BreakpointHelpers::GetBreakpointNativeAddress(&m_breakpoint1, nativeAddress), S_OK);
    EXPECT_EQ(nativeAddress, testNativeAddress);

    ASSERT_EQ(GetStub().nativeAddressRequests.size(), 1U);
    EXPECT_EQ(GetStub().nativeAddressRequests.at(0).pFunction, &m_function);
    EXPECT_EQ(GetStub().nativeAddressRequests.at(0).ilOffset, testIlOffset);
}

// A failed lookup of the function of the breakpoint fails the request, which leaves the address of the caller
// unchanged.
TEST_F(BreakpointHelpersTest, ReportsFailureOfNativeAddressFunction)
{
    ConfigureTestBreakpoint(m_breakpoint1);
    GetStub().nativeAddress = testNativeAddress;
    m_breakpoint1.getFunctionResult = E_FAIL;

    CORDB_ADDRESS nativeAddress = otherNativeAddress;
    EXPECT_EQ(BreakpointHelpers::GetBreakpointNativeAddress(&m_breakpoint1, nativeAddress), E_FAIL);
    EXPECT_EQ(nativeAddress, otherNativeAddress);
    EXPECT_TRUE(GetStub().nativeAddressRequests.empty());
}

// A failed lookup of the IL offset of the breakpoint fails the request, which leaves the address of the caller
// unchanged.
TEST_F(BreakpointHelpersTest, ReportsFailureOfNativeAddressOffset)
{
    ConfigureTestBreakpoint(m_breakpoint1);
    GetStub().nativeAddress = testNativeAddress;
    m_breakpoint1.getOffsetResult = E_FAIL;

    CORDB_ADDRESS nativeAddress = otherNativeAddress;
    EXPECT_EQ(BreakpointHelpers::GetBreakpointNativeAddress(&m_breakpoint1, nativeAddress), E_FAIL);
    EXPECT_EQ(nativeAddress, otherNativeAddress);
    EXPECT_TRUE(GetStub().nativeAddressRequests.empty());
}

// A failed resolution of the native address of the code point fails the request, which leaves the address of the
// caller unchanged.
TEST_F(BreakpointHelpersTest, ReportsFailureOfNativeAddressLookup)
{
    ConfigureTestBreakpoint(m_breakpoint1);
    GetStub().getNativeAddressResult = E_FAIL;

    CORDB_ADDRESS nativeAddress = otherNativeAddress;
    EXPECT_EQ(BreakpointHelpers::GetBreakpointNativeAddress(&m_breakpoint1, nativeAddress), E_FAIL);
    EXPECT_EQ(nativeAddress, otherNativeAddress);
}

// -----------------------------------------------------------------------------
// ActivateManagedBreakpoint()
// -----------------------------------------------------------------------------

// The first activation of a code point creates the breakpoint of the IL code, activates it and keeps a reference to
// it in the registry.
TEST_F(BreakpointHelpersTest, ActivateCreatesBreakpointOfTheCodePoint)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);

    ASSERT_EQ(m_code.createdBreakpoints.size(), 1U);
    const FakeFunctionBreakpoint &breakpoint = m_code.createdBreakpoints.at(0);
    EXPECT_EQ(trBreakpoint.GetPtr(), &breakpoint);
    EXPECT_EQ(breakpoint.pFunction, &m_function);
    EXPECT_EQ(breakpoint.ilOffset, testIlOffset);
    EXPECT_EQ(breakpoint.activateRequests, std::vector<BOOL>{TRUE});
    EXPECT_TRUE(breakpoint.isActive);
    EXPECT_EQ(m_code.createBreakpointRequests, std::vector<uint32_t>{testIlOffset});
    EXPECT_EQ(m_module.getFunctionRequests, std::vector<mdMethodDef>{testMethodToken});
    // The code object keeps a reference to the breakpoint (1), the caller owns a reference (1) and the registry of
    // the breakpoint helpers holds a reference (1).
    EXPECT_EQ(breakpoint.m_refCount, 3U);
}

// The activation of the same code point again reports the same breakpoint, which is not created or activated again.
TEST_F(BreakpointHelpersTest, ActivateSharesBreakpointOfTheCodePoint)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);
    ToRelease<ICorDebugFunctionBreakpoint> trSameBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trSameBreakpoint), S_OK);

    ASSERT_EQ(m_code.createdBreakpoints.size(), 1U);
    const FakeFunctionBreakpoint &breakpoint = m_code.createdBreakpoints.at(0);
    EXPECT_EQ(trBreakpoint.GetPtr(), &breakpoint);
    EXPECT_EQ(trSameBreakpoint.GetPtr(), &breakpoint);
    EXPECT_EQ(breakpoint.activateRequests, std::vector<BOOL>{TRUE});
    EXPECT_EQ(m_code.createBreakpointRequests.size(), 1U);
    // The code object keeps a reference to the breakpoint (1), both callers own a reference each (2) and the
    // registry of the breakpoint helpers holds a reference (1).
    EXPECT_EQ(breakpoint.m_refCount, 4U);
}

// A breakpoint of another IL offset of the same method is another managed breakpoint.
TEST_F(BreakpointHelpersTest, ActivateCreatesBreakpointOfAnotherOffset)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);

    ToRelease<ICorDebugFunctionBreakpoint> trOtherBreakpoint;
    ASSERT_EQ(BreakpointHelpers::ActivateManagedBreakpoint(testModAddress, testMethodToken, otherIlOffset, &m_module,
                                                           &trOtherBreakpoint),
              S_OK);

    const std::vector<uint32_t> expectedRequests{testIlOffset, otherIlOffset};
    EXPECT_EQ(m_code.createBreakpointRequests, expectedRequests);
    EXPECT_NE(trBreakpoint.GetPtr(), trOtherBreakpoint.GetPtr());
}

// A breakpoint of another method of the same module is another managed breakpoint.
TEST_F(BreakpointHelpersTest, ActivateCreatesBreakpointOfAnotherMethod)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);

    ToRelease<ICorDebugFunctionBreakpoint> trOtherBreakpoint;
    ASSERT_EQ(BreakpointHelpers::ActivateManagedBreakpoint(testModAddress, otherMethodToken, testIlOffset, &m_module,
                                                           &trOtherBreakpoint),
              S_OK);

    ASSERT_EQ(m_code.createdBreakpoints.size(), 1U);
    ASSERT_EQ(m_otherCode.createdBreakpoints.size(), 1U);
    EXPECT_EQ(m_otherCode.createdBreakpoints.at(0).pFunction, &m_otherFunction);
    EXPECT_NE(trBreakpoint.GetPtr(), trOtherBreakpoint.GetPtr());
}

// A breakpoint of the same method of another module is another managed breakpoint.
TEST_F(BreakpointHelpersTest, ActivateCreatesBreakpointOfAnotherModule)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);

    // The debugger reports the base address of the module of the resolved code point, so the same method of another
    // module is another code point.
    m_module.baseAddress = otherModAddress;
    ToRelease<ICorDebugFunctionBreakpoint> trOtherBreakpoint;
    ASSERT_EQ(BreakpointHelpers::ActivateManagedBreakpoint(otherModAddress, testMethodToken, testIlOffset, &m_module,
                                                           &trOtherBreakpoint),
              S_OK);

    EXPECT_EQ(m_code.createBreakpointRequests.size(), 2U);
    EXPECT_NE(trBreakpoint.GetPtr(), trOtherBreakpoint.GetPtr());
}

// The registry does not accept a null breakpoint output pointer.
TEST_F(BreakpointHelpersTest, ActivateRejectsNullOutputBreakpoint)
{
    EXPECT_EQ(
        BreakpointHelpers::ActivateManagedBreakpoint(testModAddress, testMethodToken, testIlOffset, &m_module, nullptr),
        E_INVALIDARG);
    EXPECT_TRUE(m_code.createdBreakpoints.empty());
    EXPECT_TRUE(m_module.getFunctionRequests.empty());
}

// The registry rejects a null breakpoint output pointer for an already activated code point as well, so the shared
// breakpoint is neither reported through the null pointer nor referenced again.
TEST_F(BreakpointHelpersTest, ActivateRejectsNullOutputBreakpointOfRegisteredCodePoint)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);

    EXPECT_EQ(
        BreakpointHelpers::ActivateManagedBreakpoint(testModAddress, testMethodToken, testIlOffset, &m_module, nullptr),
        E_INVALIDARG);

    ASSERT_EQ(m_code.createdBreakpoints.size(), 1U);
    const FakeFunctionBreakpoint &breakpoint = m_code.createdBreakpoints.at(0);
    EXPECT_EQ(breakpoint.activateRequests, std::vector<BOOL>{TRUE});
    // The code object, the caller and the registry of the breakpoint helpers keep their references.
    EXPECT_EQ(breakpoint.m_refCount, 3U);
}

// A failed lookup of the function of the method fails the activation, which creates no breakpoint.
TEST_F(BreakpointHelpersTest, ReportsFailureOfActivationFunction)
{
    m_module.getFunctionFromTokenResult = E_FAIL;

    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    EXPECT_EQ(ActivateTestBreakpoint(trBreakpoint), E_FAIL);
    EXPECT_EQ(trBreakpoint.GetPtr(), nullptr);
    EXPECT_TRUE(m_code.createdBreakpoints.empty());
}

// A failed lookup of the IL code of the method fails the activation, which creates no breakpoint.
TEST_F(BreakpointHelpersTest, ReportsFailureOfActivationILCode)
{
    m_function.getILCodeResult = E_FAIL;

    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    EXPECT_EQ(ActivateTestBreakpoint(trBreakpoint), E_FAIL);
    EXPECT_EQ(trBreakpoint.GetPtr(), nullptr);
    EXPECT_TRUE(m_code.createdBreakpoints.empty());
}

// A failed creation of the breakpoint fails the activation, which leaves the code point out of the registry, so the
// next activation creates the breakpoint again.
TEST_F(BreakpointHelpersTest, ReportsFailureOfActivationBreakpointCreation)
{
    m_code.createBreakpointResult = E_FAIL;

    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    EXPECT_EQ(ActivateTestBreakpoint(trBreakpoint), E_FAIL);
    EXPECT_EQ(trBreakpoint.GetPtr(), nullptr);

    m_code.createBreakpointResult = S_OK;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);
    EXPECT_EQ(m_code.createBreakpointRequests.size(), 2U);
    EXPECT_EQ(m_code.createdBreakpoints.size(), 1U);
}

// A failed activation of the created breakpoint fails the activation, which leaves the breakpoint to the caller
// and the code point out of the registry, so the next activation creates the breakpoint again.
TEST_F(BreakpointHelpersTest, ReportsFailureOfBreakpointActivation)
{
    m_code.breakpointActivateResult = E_FAIL;

    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    EXPECT_EQ(ActivateTestBreakpoint(trBreakpoint), E_FAIL);
    EXPECT_NE(trBreakpoint.GetPtr(), nullptr);

    ASSERT_EQ(m_code.createdBreakpoints.size(), 1U);
    const FakeFunctionBreakpoint &breakpoint = m_code.createdBreakpoints.at(0);
    EXPECT_EQ(trBreakpoint.GetPtr(), &breakpoint);
    EXPECT_EQ(breakpoint.activateRequests, std::vector<BOOL>{TRUE});
    EXPECT_FALSE(breakpoint.isActive);

    m_code.breakpointActivateResult = S_OK;
    ToRelease<ICorDebugFunctionBreakpoint> trNextBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trNextBreakpoint), S_OK);
    EXPECT_EQ(m_code.createdBreakpoints.size(), 2U);
    EXPECT_NE(trNextBreakpoint.GetPtr(), trBreakpoint.GetPtr());
}

// -----------------------------------------------------------------------------
// DeactivateManagedBreakpoint()
// -----------------------------------------------------------------------------

// A null breakpoint needs no deactivation, so the call succeeds without reading the debuggee.
TEST_F(BreakpointHelpersTest, DeactivateIgnoresNullBreakpoint)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;

    EXPECT_EQ(BreakpointHelpers::DeactivateManagedBreakpoint(trBreakpoint), S_OK);
    EXPECT_EQ(m_module.getBaseAddressCalls, 0U);
}

// The deactivation of the only reference of a code point deactivates the breakpoint, removes the code point from
// the registry and releases the references of the caller and of the registry.
TEST_F(BreakpointHelpersTest, DeactivateRemovesBreakpointOfTheCodePoint)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);

    EXPECT_EQ(BreakpointHelpers::DeactivateManagedBreakpoint(trBreakpoint), S_OK);
    EXPECT_EQ(trBreakpoint.GetPtr(), nullptr);

    ASSERT_EQ(m_code.createdBreakpoints.size(), 1U);
    const FakeFunctionBreakpoint &breakpoint = m_code.createdBreakpoints.at(0);
    const std::vector<BOOL> expectedActivations{TRUE, FALSE};
    EXPECT_EQ(breakpoint.activateRequests, expectedActivations);
    EXPECT_FALSE(breakpoint.isActive);
    // Only the reference of the code object remains.
    EXPECT_EQ(breakpoint.m_refCount, 1U);

    // The code point is no longer registered, so the next activation creates the breakpoint again.
    ToRelease<ICorDebugFunctionBreakpoint> trNextBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trNextBreakpoint), S_OK);
    EXPECT_EQ(m_code.createdBreakpoints.size(), 2U);
    EXPECT_NE(trNextBreakpoint.GetPtr(), &breakpoint);
}

// A breakpoint of a code point that several references share stays active until the last reference is released.
TEST_F(BreakpointHelpersTest, DeactivateKeepsSharedBreakpointUntilLastReference)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);
    ToRelease<ICorDebugFunctionBreakpoint> trSameBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trSameBreakpoint), S_OK);

    EXPECT_EQ(BreakpointHelpers::DeactivateManagedBreakpoint(trBreakpoint), S_OK);
    EXPECT_EQ(trBreakpoint.GetPtr(), nullptr);
    ASSERT_EQ(m_code.createdBreakpoints.size(), 1U);
    const FakeFunctionBreakpoint &breakpoint = m_code.createdBreakpoints.at(0);
    EXPECT_EQ(breakpoint.activateRequests, std::vector<BOOL>{TRUE});
    EXPECT_TRUE(breakpoint.isActive);

    EXPECT_EQ(BreakpointHelpers::DeactivateManagedBreakpoint(trSameBreakpoint), S_OK);
    EXPECT_EQ(trSameBreakpoint.GetPtr(), nullptr);
    const std::vector<BOOL> expectedActivations{TRUE, FALSE};
    EXPECT_EQ(breakpoint.activateRequests, expectedActivations);
    EXPECT_FALSE(breakpoint.isActive);
    // Only the reference of the code object remains.
    EXPECT_EQ(breakpoint.m_refCount, 1U);
}

// A breakpoint of a code point that the registry does not know fails the deactivation, which keeps the reference of
// the caller and the registered breakpoint.
TEST_F(BreakpointHelpersTest, ReportsFailureForDeactivationOfUnknownCodePoint)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);

    // The breakpoint of another code point of the same method is not registered.
    ConfigureTestBreakpoint(m_breakpoint1);
    m_breakpoint1.ilOffset = otherIlOffset;
    m_breakpoint1.AddRef();
    ToRelease<ICorDebugFunctionBreakpoint> trUnknownBreakpoint;
    trUnknownBreakpoint = &m_breakpoint1;

    EXPECT_EQ(BreakpointHelpers::DeactivateManagedBreakpoint(trUnknownBreakpoint), E_FAIL);
    EXPECT_EQ(trUnknownBreakpoint.GetPtr(), &m_breakpoint1);
    EXPECT_TRUE(m_breakpoint1.activateRequests.empty());

    // The registered breakpoint of the tests stays registered.
    ToRelease<ICorDebugFunctionBreakpoint> trSameBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trSameBreakpoint), S_OK);
    EXPECT_EQ(trSameBreakpoint.GetPtr(), &m_code.createdBreakpoints.at(0));
    EXPECT_EQ(m_code.createdBreakpoints.at(0).activateRequests, std::vector<BOOL>{TRUE});
}

// A failed lookup of the IL offset of the breakpoint fails the deactivation, which keeps the reference of the caller
// and the registered breakpoint.
TEST_F(BreakpointHelpersTest, ReportsFailureOfDeactivationOffset)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);

    ASSERT_EQ(m_code.createdBreakpoints.size(), 1U);
    FakeFunctionBreakpoint &breakpoint = m_code.createdBreakpoints.at(0);
    breakpoint.getOffsetResult = E_FAIL;

    EXPECT_EQ(BreakpointHelpers::DeactivateManagedBreakpoint(trBreakpoint), E_FAIL);
    EXPECT_EQ(trBreakpoint.GetPtr(), &breakpoint);
    EXPECT_EQ(breakpoint.activateRequests, std::vector<BOOL>{TRUE});
}

// A failed lookup of the function of the breakpoint fails the deactivation.
TEST_F(BreakpointHelpersTest, ReportsFailureOfDeactivationFunction)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);

    ASSERT_EQ(m_code.createdBreakpoints.size(), 1U);
    FakeFunctionBreakpoint &breakpoint = m_code.createdBreakpoints.at(0);
    breakpoint.getFunctionResult = E_FAIL;

    EXPECT_EQ(BreakpointHelpers::DeactivateManagedBreakpoint(trBreakpoint), E_FAIL);
    EXPECT_EQ(trBreakpoint.GetPtr(), &breakpoint);
    EXPECT_EQ(breakpoint.activateRequests, std::vector<BOOL>{TRUE});
}

// A failed lookup of the method token of the breakpoint fails the deactivation.
TEST_F(BreakpointHelpersTest, ReportsFailureOfDeactivationMethodToken)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);

    m_function.getTokenResult = E_FAIL;

    EXPECT_EQ(BreakpointHelpers::DeactivateManagedBreakpoint(trBreakpoint), E_FAIL);
    EXPECT_EQ(trBreakpoint.GetPtr(), &m_code.createdBreakpoints.at(0));
    EXPECT_EQ(m_code.createdBreakpoints.at(0).activateRequests, std::vector<BOOL>{TRUE});
}

// A failed lookup of the module of the breakpoint fails the deactivation.
TEST_F(BreakpointHelpersTest, ReportsFailureOfDeactivationModule)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);

    m_function.getModuleResult = E_FAIL;

    EXPECT_EQ(BreakpointHelpers::DeactivateManagedBreakpoint(trBreakpoint), E_FAIL);
    EXPECT_EQ(trBreakpoint.GetPtr(), &m_code.createdBreakpoints.at(0));
    EXPECT_EQ(m_code.createdBreakpoints.at(0).activateRequests, std::vector<BOOL>{TRUE});
}

// A failed lookup of the base address of the module of the breakpoint fails the deactivation.
TEST_F(BreakpointHelpersTest, ReportsFailureOfDeactivationModuleAddress)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);

    m_module.getBaseAddressResult = E_FAIL;

    EXPECT_EQ(BreakpointHelpers::DeactivateManagedBreakpoint(trBreakpoint), E_FAIL);
    EXPECT_EQ(trBreakpoint.GetPtr(), &m_code.createdBreakpoints.at(0));
    EXPECT_EQ(m_code.createdBreakpoints.at(0).activateRequests, std::vector<BOOL>{TRUE});
}

// A deactivation after the cleanup of the registry fails, since the registry no longer knows the code point, and
// the breakpoint of the caller stays with the caller.
TEST_F(BreakpointHelpersTest, ReportsFailureForDeactivationAfterCleanup)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);

    BreakpointHelpers::Cleanup();

    EXPECT_EQ(BreakpointHelpers::DeactivateManagedBreakpoint(trBreakpoint), E_FAIL);
    EXPECT_NE(trBreakpoint.GetPtr(), nullptr);
    ASSERT_EQ(m_code.createdBreakpoints.size(), 1U);
    EXPECT_EQ(m_code.createdBreakpoints.at(0).activateRequests, std::vector<BOOL>{TRUE});
    // Only the references of the code object and of the caller remain.
    EXPECT_EQ(m_code.createdBreakpoints.at(0).m_refCount, 2U);
}

// -----------------------------------------------------------------------------
// Cleanup()
// -----------------------------------------------------------------------------

// The cleanup removes every managed breakpoint and releases the references that the registry holds.
TEST_F(BreakpointHelpersTest, CleanupRemovesEveryManagedBreakpoint)
{
    ToRelease<ICorDebugFunctionBreakpoint> trBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trBreakpoint), S_OK);
    ToRelease<ICorDebugFunctionBreakpoint> trOtherBreakpoint;
    ASSERT_EQ(BreakpointHelpers::ActivateManagedBreakpoint(testModAddress, otherMethodToken, testIlOffset, &m_module,
                                                           &trOtherBreakpoint),
              S_OK);

    BreakpointHelpers::Cleanup();

    // Only the references of the code objects and of the callers remain.
    ASSERT_EQ(m_code.createdBreakpoints.size(), 1U);
    ASSERT_EQ(m_otherCode.createdBreakpoints.size(), 1U);
    EXPECT_EQ(m_code.createdBreakpoints.at(0).m_refCount, 2U);
    EXPECT_EQ(m_otherCode.createdBreakpoints.at(0).m_refCount, 2U);

    // The code points are no longer registered, so the next activation creates the breakpoints again.
    ToRelease<ICorDebugFunctionBreakpoint> trNextBreakpoint;
    ASSERT_EQ(ActivateTestBreakpoint(trNextBreakpoint), S_OK);
    EXPECT_EQ(m_code.createdBreakpoints.size(), 2U);
    EXPECT_NE(trNextBreakpoint.GetPtr(), trBreakpoint.GetPtr());
}

} // unnamed namespace
