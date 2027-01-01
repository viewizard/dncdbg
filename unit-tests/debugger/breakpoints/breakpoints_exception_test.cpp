// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Exception breakpoints (src/debugger/breakpoints/breakpoints_exception.cpp): the registry of the exception
// breakpoints provided by the protocol, the decision whether an exception callback of the managed debugging API
// reports a stop event, the details of the stopped exception and the cleanup of the exception state.
//
// The exception breakpoints layer keeps the protocol-provided breakpoints and the per-thread exception state in a
// process-wide state, so the fixture resets the layer before and after every test, and the doubles of the layers that
// the layer under test calls start in their default state (see breakpoints_exception_test_stub.cpp). The exception
// callbacks run against the thread and the exception object of the fixture, which a test describes through the
// doubles of the metadata helpers, the walkers, the evaluation helpers and the value printer.

#include "config/config.h"
#include "debugger/breakpoints/breakpoints_exception.h"
#include "unit-tests/debugger/breakpoints/breakpoints_exception_test_util.h"
#include "utils/hresult.h"
#include "utils/utf.h"
#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace
{

namespace Config = DNCDbg::Config;
namespace ExceptionBreakpoints = DNCDbg::ExceptionBreakpoints;

using BreakpointsExceptionTestUtil::ExceptionStub;
using BreakpointsExceptionTestUtil::FakeFrame;
using BreakpointsExceptionTestUtil::FakeFunction;
using BreakpointsExceptionTestUtil::FakeModule;
using BreakpointsExceptionTestUtil::FakeThread;
using BreakpointsExceptionTestUtil::FakeValue;
using BreakpointsExceptionTestUtil::GetStub;
using DNCDbg::Breakpoint;
using DNCDbg::ExceptionBreakpoint;
using DNCDbg::ExceptionBreakpointFilter;
using DNCDbg::ExceptionCallbackType;
using DNCDbg::ExceptionCategory;
using DNCDbg::ExceptionInfo;
using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::S_IGNORE;

// The thread ID of the thread of the tests.
constexpr DWORD testThreadId = 7;

// The exception types of the tests: the type of the exception object of the tests, the type of another exception of
// the framework and the exception type of an application.
constexpr const char *pExceptionType = "System.Exception";
constexpr const char *pOtherExceptionType = "System.IO.IOException";
constexpr const char *pApplicationExceptionType = "Demo.ApplicationException";

// The message, the stack trace and the source of the exception object of the tests.
constexpr const char *pExceptionMessage = "Something went wrong";
constexpr const char *pExceptionStackTrace = "   at Demo.App.Run()";
constexpr const char *pExceptionSource = "Demo.App";

// The row number of the ExceptionDispatchInfo.Throw() method of the runtime in the method table of the metadata, the
// token of the method and the token of a method beside it.
constexpr uint32_t throwMethodRid = 5;
constexpr mdMethodDef throwMethodDef = static_cast<mdMethodDef>(TokenFromRid(throwMethodRid, mdtMethodDef));
constexpr mdMethodDef otherMethodDef = static_cast<mdMethodDef>(TokenFromRid(throwMethodRid + 1, mdtMethodDef));

// The base address of the module with ExceptionDispatchInfo.Throw() of the runtime and the base address of another
// module.
constexpr CORDB_ADDRESS coreLibBaseAddress = 0x10000000;
constexpr CORDB_ADDRESS otherModuleBaseAddress = 0x20000000;

// Provides the breakpoint IDs of the tests, the way the breakpoints facade hands its ID counter to the layer.
struct BreakpointIdSource
{
    // The ID of the next breakpoint that the layer creates.
    mutable uint32_t nextId{1};

    uint32_t operator()() const noexcept
    {
        return nextId++;
    }
};

// Builds an exception breakpoint of `filterId`, whose exception type conditions are `conditions` and whose wildcard
// conditions are `wildcardConditions`.
[[nodiscard]] ExceptionBreakpoint MakeExceptionBreakpoint(ExceptionCategory categoryHint,
                                                          ExceptionBreakpointFilter filterId,
                                                          const std::vector<std::string> &conditions,
                                                          const std::vector<std::string> &wildcardConditions = {})
{
    ExceptionBreakpoint expb(categoryHint, filterId);
    expb.conditions.insert(conditions.cbegin(), conditions.cend());
    expb.wildcardConditions = wildcardConditions;
    return expb;
}

// The fixture of the exception breakpoints tests. The layer under test, the configuration and the doubles are shared
// by the tests, so every test starts and ends with that state reset.
class ExceptionBreakpointsTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = ExceptionStub{};
        Config::Initialize({});
        Config::SetJustMyCode(false);
        // The layer keeps the protocol-provided breakpoints and the per-thread exception state in a process-wide
        // state, so the fixture resets the layer between the tests.
        ExceptionBreakpoints::Initialize();

        m_thread.threadId = testThreadId;
        m_thread.pExceptionObject = &m_exceptionValue;
    }

    void TearDown() override
    {
        ExceptionBreakpoints::Initialize();
        Config::SetJustMyCode(false);
        Config::Initialize({});
        GetStub() = ExceptionStub{};
    }

  public:

    // Sets the exception breakpoints of the tests and returns the result of the layer. The breakpoints that the layer
    // reports for the request are appended to `breakpoints`.
    [[nodiscard]] HRESULT SetExceptionBreakpoints(const std::vector<ExceptionBreakpoint> &exceptionBreakpoints,
                                                  std::vector<Breakpoint> &breakpoints)
    {
        return ExceptionBreakpoints::SetExceptionBreakpoints(exceptionBreakpoints, breakpoints, m_idSource);
    }

    // Sets the single exception breakpoint of `filterId` and returns the result of the layer.
    [[nodiscard]] HRESULT SetExceptionBreakpoint(ExceptionCategory categoryHint, ExceptionBreakpointFilter filterId,
                                                 const std::vector<std::string> &conditions = {},
                                                 const std::vector<std::string> &wildcardConditions = {})
    {
        std::vector<Breakpoint> breakpoints;
        return SetExceptionBreakpoints(
            {MakeExceptionBreakpoint(categoryHint, filterId, conditions, wildcardConditions)}, breakpoints);
    }

    // Reports the exception type name of `pValue` through the metadata helpers double.
    void SetExceptionType(ICorDebugValue *pValue, const std::string &typeName)
    {
        GetStub().displayTypeNames.insert_or_assign(pValue, typeName);
    }

    // Adds the member `memberName` of `pExceptionObject`, whose value is `pValue`.
    void AddMember(ICorDebugValue *pExceptionObject, const std::string &memberName, ICorDebugValue *pValue,
                   HRESULT getValueResult = S_OK)
    {
        GetStub().members[pExceptionObject].push_back(ExceptionStub::Member{memberName, pValue, getValueResult});
    }

    // Adds the string member `memberName` of `pExceptionObject`, whose value is `pValue` and whose text is `text`.
    void AddStringMember(ICorDebugValue *pExceptionObject, ICorDebugValue *pValue, const std::string &memberName,
                         const std::string &text)
    {
        GetStub().printedValues.insert_or_assign(pValue, text);
        AddMember(pExceptionObject, memberName, pValue);
    }

    // Reports the ExceptionDispatchInfo.Throw() method of the runtime, so the layer under test resolves the method
    // and compares it with the method of the active frame of a thread.
    void AddExceptionDispatchInfoThrow()
    {
        m_coreLibModule.baseAddress = coreLibBaseAddress;
        m_throwFunction.pModule = &m_coreLibModule;
        m_throwFunction.methodDef = throwMethodDef;
        GetStub().pExceptionDispatchInfoThrowFunction = &m_throwFunction;
    }

    // Makes the active frame of the thread of the tests execute ExceptionDispatchInfo.Throw() of the runtime, which
    // the layer treats as the internal rethrow of an async state machine.
    void SetActiveFrameToExceptionDispatchInfoThrow()
    {
        m_frame.pFunction = &m_throwFunction;
        m_thread.pActiveFrame = &m_frame;
    }

    // Adds the chain of the inner exceptions of the tests: the exception object of the tests carries the inner
    // exception, which carries the innermost exception, and every exception object of the chain reports its type
    // name.
    void AddInnerExceptionChain()
    {
        SetExceptionType(&m_exceptionValue, pExceptionType);
        SetExceptionType(&m_innerExceptionValue, pOtherExceptionType);
        SetExceptionType(&m_innermostExceptionValue, pApplicationExceptionType);
        AddMember(&m_exceptionValue, "InnerException", &m_innerExceptionValue);
        AddMember(&m_innerExceptionValue, "InnerException", &m_innermostExceptionValue);
    }

    // Reports the exception callback of `eventType` for the thread of the tests.
    [[nodiscard]] HRESULT ExceptionCallback(ExceptionCallbackType eventType)
    {
        return ExceptionBreakpoints::ManagedCallbackException(&m_thread, eventType);
    }

    // Returns the exception info of the exception that the thread of the tests stopped at.
    [[nodiscard]] HRESULT GetExceptionInfo(ExceptionInfo &exceptionInfo)
    {
        return ExceptionBreakpoints::GetExceptionInfo(&m_thread, exceptionInfo);
    }

    // Checks that the exception info of the stopped exception of the thread of the tests reports `breakMode`.
    void ExpectBreakMode(const char *pBreakMode)
    {
        ExceptionInfo exceptionInfo;
        ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);
        EXPECT_EQ(exceptionInfo.breakMode, pBreakMode);
    }

    // The exception object of the thread of the tests, the inner exception of the exception object and the exception
    // nested in the inner exception.
    FakeValue m_exceptionValue;
    FakeValue m_innerExceptionValue;
    FakeValue m_innermostExceptionValue;

    // The thread that reports the exception callbacks of the tests.
    FakeThread m_thread;

    // The module, the function and the frame that hold ExceptionDispatchInfo.Throw() of the runtime.
    FakeModule m_coreLibModule;
    FakeFunction m_throwFunction;
    FakeFrame m_frame;

    // The source of the breakpoint IDs of the tests.
    BreakpointIdSource m_idSource;
};

// -----------------------------------------------------------------------------
// Exception breakpoint registry
// -----------------------------------------------------------------------------

// An exception breakpoint of the protocol is reported as a verified breakpoint with an ID, which the client of the
// protocol uses to identify the breakpoint.
TEST_F(ExceptionBreakpointsTest, ReportsVerifiedBreakpointForExceptionBreakpoint)
{
    const std::vector<ExceptionBreakpoint> request{
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {})};

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(request, breakpoints), S_OK);
    ASSERT_EQ(breakpoints.size(), 1U);

    const Breakpoint &breakpoint = breakpoints.at(0);
    EXPECT_EQ(breakpoint.id, 1U);
    EXPECT_TRUE(breakpoint.verified);
    EXPECT_TRUE(breakpoint.message.empty());
    EXPECT_TRUE(breakpoint.source.name.empty());
}

// The protocol sends the whole set of exception breakpoints at once, so a breakpoint that the request repeats
// unchanged keeps the ID that the client already knows.
TEST_F(ExceptionBreakpointsTest, KeepsIdOfUnchangedExceptionBreakpoint)
{
    const std::vector<ExceptionBreakpoint> request{
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {pExceptionType})};

    std::vector<Breakpoint> firstBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(request, firstBreakpoints), S_OK);
    ASSERT_EQ(firstBreakpoints.size(), 1U);

    std::vector<Breakpoint> secondBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(request, secondBreakpoints), S_OK);
    ASSERT_EQ(secondBreakpoints.size(), 1U);

    EXPECT_EQ(secondBreakpoints.at(0).id, firstBreakpoints.at(0).id);
}

// Breakpoints of different exception types are different breakpoints, so every one of them gets an ID of its own.
TEST_F(ExceptionBreakpointsTest, AssignsDifferentIdsToDifferentExceptionTypes)
{
    const std::vector<ExceptionBreakpoint> request{
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {pExceptionType}),
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {pOtherExceptionType}),
    };

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(request, breakpoints), S_OK);
    ASSERT_EQ(breakpoints.size(), 2U);

    EXPECT_EQ(breakpoints.at(0).id, 1U);
    EXPECT_EQ(breakpoints.at(1).id, 2U);
}

// The exception type conditions of a breakpoint are a set of types, so the order in which the protocol lists the
// types does not make a new breakpoint.
TEST_F(ExceptionBreakpointsTest, IgnoresConditionOrder)
{
    std::vector<Breakpoint> firstBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints({MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw,
                                                               {pExceptionType, pOtherExceptionType})},
                                      firstBreakpoints),
              S_OK);
    ASSERT_EQ(firstBreakpoints.size(), 1U);

    std::vector<Breakpoint> secondBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints({MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw,
                                                               {pOtherExceptionType, pExceptionType})},
                                      secondBreakpoints),
              S_OK);
    ASSERT_EQ(secondBreakpoints.size(), 1U);

    EXPECT_EQ(secondBreakpoints.at(0).id, firstBreakpoints.at(0).id);
}

// The wildcard conditions of a breakpoint are matched as a set of prefixes, so a duplicate wildcard condition does not
// make a new breakpoint.
TEST_F(ExceptionBreakpointsTest, IgnoresDuplicateWildcardConditions)
{
    std::vector<Breakpoint> firstBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints({MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw,
                                                               {}, {"System.", "System."})},
                                      firstBreakpoints),
              S_OK);
    ASSERT_EQ(firstBreakpoints.size(), 1U);

    std::vector<Breakpoint> secondBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(
                  {MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {}, {"System."})},
                  secondBreakpoints),
              S_OK);
    ASSERT_EQ(secondBreakpoints.size(), 1U);

    EXPECT_EQ(secondBreakpoints.at(0).id, firstBreakpoints.at(0).id);
}

// An exception type condition of the protocol ("System.Exception") matches the exception type exactly, while a
// wildcard condition ("System.Exception*") matches the exception types that start with the same text, so the same text
// in the two groups of the conditions makes different breakpoints, even though the trailing '*' of the wildcard
// condition is stripped when the condition is stored.
TEST_F(ExceptionBreakpointsTest, CreatesNewBreakpointWhenConditionBecomesWildcard)
{
    std::vector<Breakpoint> firstBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(
                  {MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {pExceptionType})},
                  firstBreakpoints),
              S_OK);
    ASSERT_EQ(firstBreakpoints.size(), 1U);

    // The wildcard condition "System.Exception*" of the protocol is stored without the trailing '*' as
    // "System.Exception", so the second request holds the same string in the wildcard conditions. The two breakpoints
    // match the exception types differently, so the layer treats the wildcard one as a new breakpoint, which gets a
    // new ID.
    std::vector<Breakpoint> secondBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints({MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw,
                                                               {}, {pExceptionType})},
                                      secondBreakpoints),
              S_OK);
    ASSERT_EQ(secondBreakpoints.size(), 1U);
    EXPECT_EQ(secondBreakpoints.at(0).id, 2U);
}

// A condition of the protocol that holds the same exception type as an exception type condition and as a wildcard
// condition ("System.Exception, System.Exception*") makes one breakpoint, which matches the exception type both
// exactly and as a prefix, and the repeated request keeps the ID of that breakpoint.
TEST_F(ExceptionBreakpointsTest, CreatesOneBreakpointForConditionAndWildcardOfSameExceptionType)
{
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetExceptionBreakpoints({MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw,
                                                               {pExceptionType}, {pExceptionType})},
                                      breakpoints),
              S_OK);
    ASSERT_EQ(breakpoints.size(), 1U);

    std::vector<Breakpoint> secondBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints({MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw,
                                                               {pExceptionType}, {pExceptionType})},
                                      secondBreakpoints),
              S_OK);
    ASSERT_EQ(secondBreakpoints.size(), 1U);
    EXPECT_EQ(secondBreakpoints.at(0).id, breakpoints.at(0).id);
}

// The same exception type conditions make different breakpoints when the filter of the breakpoint differs, because
// the filters are handled by the callbacks of different exception events.
TEST_F(ExceptionBreakpointsTest, AssignsDifferentIdsToDifferentFilters)
{
    const std::vector<ExceptionBreakpoint> request{
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {pExceptionType}),
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::UserUnhandled, {pExceptionType}),
    };

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(request, breakpoints), S_OK);
    ASSERT_EQ(breakpoints.size(), 2U);

    EXPECT_EQ(breakpoints.at(0).id, 1U);
    EXPECT_EQ(breakpoints.at(1).id, 2U);
}

// The same exception type conditions make different breakpoints when the category hint of the breakpoint differs,
// because the layer matches the category of an exception against the hint.
TEST_F(ExceptionBreakpointsTest, AssignsDifferentIdsToDifferentCategories)
{
    const std::vector<ExceptionBreakpoint> request{
        MakeExceptionBreakpoint(ExceptionCategory::Clr, ExceptionBreakpointFilter::Throw, {pExceptionType}),
        MakeExceptionBreakpoint(ExceptionCategory::Mda, ExceptionBreakpointFilter::Throw, {pExceptionType}),
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {pExceptionType}),
    };

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(request, breakpoints), S_OK);
    ASSERT_EQ(breakpoints.size(), 3U);

    EXPECT_EQ(breakpoints.at(0).id, 1U);
    EXPECT_EQ(breakpoints.at(1).id, 2U);
    EXPECT_EQ(breakpoints.at(2).id, 3U);
}

// A breakpoint that the request no longer has is dropped, so a later request for the same breakpoint creates a new
// breakpoint with a new ID.
TEST_F(ExceptionBreakpointsTest, DropsExceptionBreakpointsMissingFromRequest)
{
    const ExceptionBreakpoint exceptionBreakpoint =
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {pExceptionType});
    const ExceptionBreakpoint otherExceptionBreakpoint =
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {pOtherExceptionType});

    std::vector<Breakpoint> firstBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints({exceptionBreakpoint, otherExceptionBreakpoint}, firstBreakpoints), S_OK);
    ASSERT_EQ(firstBreakpoints.size(), 2U);

    // The request keeps the first breakpoint only, so the second breakpoint is dropped.
    std::vector<Breakpoint> secondBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints({exceptionBreakpoint}, secondBreakpoints), S_OK);
    ASSERT_EQ(secondBreakpoints.size(), 1U);
    EXPECT_EQ(secondBreakpoints.at(0).id, firstBreakpoints.at(0).id);

    // The dropped breakpoint is a new breakpoint for the layer, so it gets a new ID.
    std::vector<Breakpoint> thirdBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints({exceptionBreakpoint, otherExceptionBreakpoint}, thirdBreakpoints), S_OK);
    ASSERT_EQ(thirdBreakpoints.size(), 2U);
    EXPECT_EQ(thirdBreakpoints.at(0).id, firstBreakpoints.at(0).id);
    EXPECT_EQ(thirdBreakpoints.at(1).id, 3U);
}

// A request without exception breakpoints drops every breakpoint, which is how the client turns the exception
// breakpoints off.
TEST_F(ExceptionBreakpointsTest, DropsAllExceptionBreakpointsOfEmptyRequest)
{
    const std::vector<ExceptionBreakpoint> request{
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {})};

    std::vector<Breakpoint> firstBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(request, firstBreakpoints), S_OK);
    ASSERT_EQ(firstBreakpoints.size(), 1U);
    ASSERT_EQ(firstBreakpoints.at(0).id, 1U);

    std::vector<Breakpoint> emptyBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints({}, emptyBreakpoints), S_OK);
    EXPECT_TRUE(emptyBreakpoints.empty());

    // The dropped breakpoint is a new breakpoint for the layer, so it gets a new ID.
    std::vector<Breakpoint> secondBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(request, secondBreakpoints), S_OK);
    ASSERT_EQ(secondBreakpoints.size(), 1U);
    EXPECT_EQ(secondBreakpoints.at(0).id, 2U);
}

// The exception breakpoints are appended to the breakpoints of the protocol request, which the other breakpoint
// layers already reported, so the layer keeps the breakpoints that it did not create.
TEST_F(ExceptionBreakpointsTest, AppendsToExistingBreakpoints)
{
    // The ID of the breakpoint that the other breakpoint layers already reported.
    constexpr uint32_t sourceBreakpointId = 42;

    Breakpoint sourceBreakpoint;
    sourceBreakpoint.id = sourceBreakpointId;
    sourceBreakpoint.verified = true;
    std::vector<Breakpoint> breakpoints{sourceBreakpoint};

    ASSERT_EQ(SetExceptionBreakpoints(
                  {MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {})}, breakpoints),
              S_OK);
    ASSERT_EQ(breakpoints.size(), 2U);

    EXPECT_EQ(breakpoints.at(0).id, sourceBreakpointId);
    EXPECT_EQ(breakpoints.at(1).id, 1U);
    EXPECT_TRUE(breakpoints.at(1).verified);
}

// -----------------------------------------------------------------------------
// Exception callbacks
// -----------------------------------------------------------------------------

// The "all" filter breaks on every thrown exception, so the first chance of the exception object of the tests stops
// the debuggee on the throw.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopWhenConditionOfAllFilterMatches)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// A breakpoint of the "all" filter with an exception type condition breaks on the exception type that the condition
// names, so another exception type continues without a stop event.
TEST_F(ExceptionBreakpointsTest, IgnoresThrowOfExceptionTypeWithoutMatchingCondition)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {pOtherExceptionType}),
              S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);

    // The callback reported no stop event, so the thread has no stopped exception to report.
    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// A new exception of the same thread resets the break mode of the previous exception, so the thread reports no
// stopped exception while the exception that no breakpoint covers is in progress.
TEST_F(ExceptionBreakpointsTest, ResetsBreakModeOnNewExceptionOfSameThread)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {pExceptionType}), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");

    // The new exception of the thread is not covered, so the break mode of the previous stop is reset.
    SetExceptionType(&m_exceptionValue, pOtherExceptionType);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// An exception type condition of a breakpoint breaks on the exception type that it names.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopWhenExceptionTypeConditionMatches)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {pExceptionType}), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// A wildcard condition of a breakpoint breaks on the exception types that the prefix matches.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopWhenWildcardConditionMatches)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {}, {"System."}), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// A wildcard condition of a breakpoint does not break on an exception type with another prefix.
TEST_F(ExceptionBreakpointsTest, IgnoresThrowOfExceptionTypeWithoutMatchingWildcardCondition)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {}, {"System.IO."}),
              S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// A breakpoint that holds exception type conditions and wildcard conditions matches an exception type through either
// group of the conditions.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopOfConditionAndWildcardOfSameBreakpoint)
{
    ASSERT_EQ(
        SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {pExceptionType}, {"Demo."}),
        S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");

    // The exception type of the application is matched by the wildcard condition of the same breakpoint.
    SetExceptionType(&m_exceptionValue, pApplicationExceptionType);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");

    // An exception type that neither group of the conditions matches continues without a stop event.
    SetExceptionType(&m_exceptionValue, pOtherExceptionType);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);
}

// A lone wildcard condition (the '*' token of the protocol, stored as an empty string) matches every exception type, so
// the "all" filter breaks on the throw of the exception.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopWhenLoneWildcardConditionMatches)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {}, {""}), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// A negated exception type condition takes priority over the positive condition of the same breakpoint, so the
// exception type that the condition negates does not break.
TEST_F(ExceptionBreakpointsTest, IgnoresThrowOfNegatedExceptionType)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw,
                                     {pExceptionType, "!System.Exception"}),
              S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// A negated wildcard condition takes priority over the lone wildcard condition of the same breakpoint, so the
// exception types with the negated prefix do not break.
TEST_F(ExceptionBreakpointsTest, IgnoresThrowOfNegatedWildcardPrefix)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {}, {"", "!System."}),
              S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);

    // The exception type outside of the negated prefix is covered by the lone wildcard condition.
    SetExceptionType(&m_exceptionValue, pApplicationExceptionType);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// A negated exception type condition of another breakpoint of the same filter takes priority over the breakpoint that
// covers every exception type.
TEST_F(ExceptionBreakpointsTest, IgnoresThrowOfExceptionTypeNegatedByAnotherBreakpoint)
{
    const std::vector<ExceptionBreakpoint> request{
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {}),
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {"!System.Exception"}),
    };

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(request, breakpoints), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// A negated wildcard condition of another breakpoint of the same filter takes priority over the breakpoint whose
// wildcard condition covers the prefix of the exception type.
TEST_F(ExceptionBreakpointsTest, IgnoresThrowOfExceptionTypeNegatedByAnotherWildcardBreakpoint)
{
    const std::vector<ExceptionBreakpoint> request{
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {}, {"System."}),
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {}, {"!System.IO."}),
    };

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(request, breakpoints), S_OK);
    SetExceptionType(&m_exceptionValue, pOtherExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);

    // The exception type outside of the negated prefix is covered by the positive wildcard condition.
    SetExceptionType(&m_exceptionValue, pExceptionType);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// A negated exception type condition of another breakpoint of the same filter takes priority over the wildcard
// condition of a breakpoint that covers the exception type.
TEST_F(ExceptionBreakpointsTest, IgnoresThrowOfExceptionTypeNegatedByConditionOverWildcard)
{
    const std::vector<ExceptionBreakpoint> request{
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {}, {"System."}),
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {"!System.Exception"}),
    };

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(request, breakpoints), S_OK);
    ASSERT_EQ(breakpoints.size(), 2U);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);

    // The exception type outside of the negated condition is covered by the wildcard condition.
    SetExceptionType(&m_exceptionValue, pOtherExceptionType);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// A negated wildcard condition of another breakpoint of the same filter takes priority over the exception type
// condition of a breakpoint that covers the exception type.
TEST_F(ExceptionBreakpointsTest, IgnoresThrowOfExceptionTypeNegatedByWildcardOverCondition)
{
    const std::vector<ExceptionBreakpoint> request{
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {pApplicationExceptionType}),
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {}, {"!System."}),
    };

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(request, breakpoints), S_OK);
    ASSERT_EQ(breakpoints.size(), 2U);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);

    // The exception type outside of the negated prefix is covered by the exception type condition.
    SetExceptionType(&m_exceptionValue, pApplicationExceptionType);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// The category hint of a breakpoint restricts the breakpoint to the exception callbacks of that category, so a
// breakpoint of an MDA does not break on a CLR exception.
TEST_F(ExceptionBreakpointsTest, IgnoresThrowOfAnotherCategory)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Mda, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// A breakpoint of the CLR category covers the exception callbacks of the CLR, so the layer breaks on the throw of the
// exception.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopOfBreakpointOfSameCategory)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Clr, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// An async state machine rethrows the exception of an async method through ExceptionDispatchInfo.Throw() of the
// runtime, and the throw of the method itself is already reported, so the internal rethrow continues without a stop
// event even when the "all" filter covers every exception type.
TEST_F(ExceptionBreakpointsTest, IgnoresInternalRethrowOfAsyncStateMachine)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    AddExceptionDispatchInfoThrow();
    SetActiveFrameToExceptionDispatchInfoThrow();

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// The layer treats an exception as the internal rethrow of an async state machine only when it resolves the module and
// the token of ExceptionDispatchInfo.Throw() of the runtime, so the rethrow breaks on the throw when the token of the
// method cannot be read, and the layer resolves the runtime method again for the next exception.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopWhenRuntimeMethodLookupFails)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    AddExceptionDispatchInfoThrow();
    SetActiveFrameToExceptionDispatchInfoThrow();
    m_throwFunction.getTokenResult = E_FAIL;

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    EXPECT_EQ(GetStub().findFunctionRequests.size(), 2U);
}

// The layer reads the base address of the module of ExceptionDispatchInfo.Throw() of the runtime, so the rethrow breaks
// on the throw when the module reports no base address, and the layer resolves the runtime method again for the next
// exception.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopWhenRuntimeModuleBaseAddressLookupFails)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    AddExceptionDispatchInfoThrow();
    SetActiveFrameToExceptionDispatchInfoThrow();
    m_coreLibModule.getBaseAddressResult = E_FAIL;

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    EXPECT_EQ(GetStub().findFunctionRequests.size(), 2U);
}

// The layer reads the module of ExceptionDispatchInfo.Throw() of the runtime, so the rethrow breaks on the throw when
// the resolved method reports no module, and the layer resolves the runtime method again for the next exception.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopWhenRuntimeFunctionModuleLookupFails)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    AddExceptionDispatchInfoThrow();
    SetActiveFrameToExceptionDispatchInfoThrow();
    m_throwFunction.pModule = nullptr;

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    EXPECT_EQ(GetStub().findFunctionRequests.size(), 2U);
}

// The layer resolves ExceptionDispatchInfo.Throw() of the runtime through the evaluation metadata helpers, so the
// request names the runtime module, the type of the method and the method itself.
TEST_F(ExceptionBreakpointsTest, ResolvesExceptionDispatchInfoThrowInCoreLib)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    AddExceptionDispatchInfoThrow();

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    const std::vector<ExceptionStub::FindFunctionRequest> &requests = GetStub().findFunctionRequests;
    ASSERT_EQ(requests.size(), 1U);
    EXPECT_EQ(requests.at(0).pThread, &m_thread);
    EXPECT_EQ(requests.at(0).moduleFileName, "System.Private.CoreLib.dll");
    EXPECT_EQ(requests.at(0).typeName, W("System.Runtime.ExceptionServices.ExceptionDispatchInfo"));
    EXPECT_EQ(requests.at(0).methodName, W("Throw"));
}

// The runtime method is resolved once per debug session, so the next exception callback does not resolve it again.
TEST_F(ExceptionBreakpointsTest, ResolvesExceptionDispatchInfoThrowOnce)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    AddExceptionDispatchInfoThrow();

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    EXPECT_EQ(GetStub().findFunctionRequests.size(), 1U);
}

// The layer treats a rethrow as the internal rethrow of an async state machine only when the active frame executes
// ExceptionDispatchInfo.Throw() of the runtime, so a method of the same runtime module with another token breaks.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopOfMethodBesideExceptionDispatchInfoThrow)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    AddExceptionDispatchInfoThrow();

    FakeFunction otherFunction;
    otherFunction.pModule = &m_coreLibModule;
    otherFunction.methodDef = otherMethodDef;
    m_frame.pFunction = &otherFunction;
    m_thread.pActiveFrame = &m_frame;

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// A method of another module with the token of ExceptionDispatchInfo.Throw() is not the internal rethrow of an async
// state machine, so the layer breaks on the throw.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopOfExceptionDispatchInfoThrowOfAnotherModule)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    AddExceptionDispatchInfoThrow();

    FakeModule otherModule;
    otherModule.baseAddress = otherModuleBaseAddress;
    FakeFunction otherFunction;
    otherFunction.pModule = &otherModule;
    otherFunction.methodDef = throwMethodDef;
    m_frame.pFunction = &otherFunction;
    m_thread.pActiveFrame = &m_frame;

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// The runtime method is compared with the method of the active frame of the thread, so the layer breaks on the throw
// when the managed debugging API cannot report the active frame of the thread.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopWhenActiveFrameLookupFails)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    AddExceptionDispatchInfoThrow();
    SetActiveFrameToExceptionDispatchInfoThrow();
    m_thread.getActiveFrameResult = E_FAIL;

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// The layer reads the method that the active frame of the thread executes, so the layer breaks on the throw when the
// managed debugging API cannot report the function of the active frame.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopWhenActiveFrameFunctionLookupFails)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    AddExceptionDispatchInfoThrow();
    SetActiveFrameToExceptionDispatchInfoThrow();
    m_frame.getFunctionResult = E_FAIL;

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// The layer compares the method of the active frame with ExceptionDispatchInfo.Throw() of the runtime by the module
// of the method, so the layer breaks on the throw when the function of the active frame reports no module.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopWhenActiveFrameFunctionModuleLookupFails)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    AddExceptionDispatchInfoThrow();

    FakeFunction frameFunction;
    frameFunction.methodDef = throwMethodDef;
    m_frame.pFunction = &frameFunction;
    m_thread.pActiveFrame = &m_frame;

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// The layer compares the module of the method of the active frame with the base address of the runtime module, so the
// layer breaks on the throw when the module of the active frame reports no base address.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopWhenActiveFrameModuleBaseAddressLookupFails)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    AddExceptionDispatchInfoThrow();

    FakeModule frameModule;
    frameModule.baseAddress = coreLibBaseAddress;
    frameModule.getBaseAddressResult = E_FAIL;
    FakeFunction frameFunction;
    frameFunction.pModule = &frameModule;
    frameFunction.methodDef = throwMethodDef;
    m_frame.pFunction = &frameFunction;
    m_thread.pActiveFrame = &m_frame;

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// The layer compares the token of the method of the active frame with the token of ExceptionDispatchInfo.Throw() of
// the runtime, so the layer breaks on the throw when the token of the method cannot be read.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopWhenActiveFrameFunctionTokenLookupFails)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    AddExceptionDispatchInfoThrow();

    FakeFunction frameFunction;
    frameFunction.pModule = &m_coreLibModule;
    frameFunction.methodDef = throwMethodDef;
    frameFunction.getTokenResult = E_FAIL;
    m_frame.pFunction = &frameFunction;
    m_thread.pActiveFrame = &m_frame;

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// The runtime method is compared with the method of the active frame of the thread, so a thread without an active
// frame breaks on the throw.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopWithoutActiveFrame)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    AddExceptionDispatchInfoThrow();

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// The user first chance of an exception that was already reported on the first chance is not reported again, so the
// "all" filter emits its stop event once per exception.
TEST_F(ExceptionBreakpointsTest, IgnoresUserFirstChanceAfterThrowStop)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::UserFirstChance), S_IGNORE);

    // The exception is still the exception that the thread of the tests stopped at.
    ExpectBreakMode("always");
}

// Without a first chance for the exception, the user first chance reports the stop event of the "all" filter.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopOnUserFirstChanceWithoutFirstChance)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::UserFirstChance), S_OK);
    ExpectBreakMode("always");
}

// The user first chance of an exception that no breakpoint covers continues without a stop event.
TEST_F(ExceptionBreakpointsTest, IgnoresUserFirstChanceOfUncoveredException)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {pOtherExceptionType}),
              S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::UserFirstChance), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// A user-unhandled breakpoint reports only the exceptions that are not handled in user code, which the runtime can
// report only when Just My Code is enabled, so without Just My Code the catch handler found callback continues.
TEST_F(ExceptionBreakpointsTest, IgnoresCatchHandlerFoundWithoutJustMyCode)
{
    Config::SetJustMyCode(false);
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::UserUnhandled), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::UserFirstChance), S_IGNORE);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::CatchHandlerFound), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// The catch handler found callback of an exception that was already reported on the throw continues without a stop
// event, so the throw of the exception is reported once.
TEST_F(ExceptionBreakpointsTest, IgnoresCatchHandlerFoundAfterThrowStop)
{
    Config::SetJustMyCode(true);
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::CatchHandlerFound), S_IGNORE);

    // The catch handler found callback does not change the break mode of the throw stop of the exception.
    ExpectBreakMode("always");
}

// An exception that leaves user code and is caught outside of it is not handled in user code, so the catch handler
// found callback stops the debuggee on the user-unhandled exception.
TEST_F(ExceptionBreakpointsTest, ReportsUserUnhandledStopWhenCatchHandlerIsOutsideUserCode)
{
    Config::SetJustMyCode(true);
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::UserUnhandled), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::UserFirstChance), S_IGNORE);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::CatchHandlerFound), S_OK);
    ExpectBreakMode("userUnhandled");
}

// A throw-and-user-unhandled breakpoint covers the throw of an exception and the exception that leaves user code, so
// the layer reports the throw and then the user-unhandled stop of the same exception.
TEST_F(ExceptionBreakpointsTest, ReportsThrowAndUserUnhandledStopsOfThrowUserUnhandledFilter)
{
    Config::SetJustMyCode(true);
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Clr, ExceptionBreakpointFilter::ThrowUserUnhandled), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::UserFirstChance), S_IGNORE);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::CatchHandlerFound), S_OK);
    ExpectBreakMode("userUnhandled");
}

// An exception that is thrown and caught in user code is handled in user code, so the catch handler found callback
// continues without a stop event.
TEST_F(ExceptionBreakpointsTest, IgnoresUserCatchHandlerFoundOfExceptionCaughtInUserCode)
{
    Config::SetJustMyCode(true);
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::UserUnhandled), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::UserFirstChance), S_IGNORE);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::UserCatchHandlerFound), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// An exception that is thrown outside of user code is caught in user code, so the catch handler found callback
// continues without a stop event.
TEST_F(ExceptionBreakpointsTest, IgnoresUserCatchHandlerFoundAfterThrowOutsideUserCode)
{
    Config::SetJustMyCode(true);
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::UserUnhandled), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::UserCatchHandlerFound), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// An exception without a user first chance was thrown outside of user code, so the catch handler found callback
// continues without a stop event even when Just My Code is enabled.
TEST_F(ExceptionBreakpointsTest, IgnoresCatchHandlerFoundOfExceptionThrownOutsideUserCode)
{
    Config::SetJustMyCode(true);
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::UserUnhandled), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::CatchHandlerFound), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// A user-unhandled breakpoint with an exception type condition does not stop on another exception type.
TEST_F(ExceptionBreakpointsTest, IgnoresUserUnhandledStopOfUncoveredException)
{
    Config::SetJustMyCode(true);
    ASSERT_EQ(
        SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::UserUnhandled, {pOtherExceptionType}),
        S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::UserFirstChance), S_IGNORE);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::CatchHandlerFound), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// An unhandled exception stops the debuggee by default, even when the client configured no exception breakpoint at
// all, because the debuggee cannot continue past it.
TEST_F(ExceptionBreakpointsTest, ReportsUnhandledStopByDefault)
{
    SetExceptionType(&m_exceptionValue, pExceptionType);

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::UserFirstChance), S_IGNORE);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::Unhandled), S_OK);
    ExpectBreakMode("unhandled");
}

// A negated exception type condition of the "unhandled" filter suppresses the unhandled exception that it names.
TEST_F(ExceptionBreakpointsTest, IgnoresUnhandledExceptionWithNegatedCondition)
{
    ASSERT_EQ(
        SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Unhandled, {"!System.Exception"}),
        S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::Unhandled), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);

    // Another exception type is still reported, because the unhandled exception is reported by default.
    SetExceptionType(&m_exceptionValue, pOtherExceptionType);
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::Unhandled), S_OK);
    ExpectBreakMode("unhandled");
}

// A lone negated wildcard condition (the "!*" token of the protocol, stored as "!") of the "unhandled" filter
// suppresses every unhandled exception.
TEST_F(ExceptionBreakpointsTest, IgnoresUnhandledExceptionWithNegatedLoneWildcard)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Unhandled, {}, {"!"}), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::Unhandled), S_IGNORE);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// The unhandled exception is reported by default, so an exception type condition of the "unhandled" filter does not
// suppress the exception types that the condition does not name.
TEST_F(ExceptionBreakpointsTest, ReportsUnhandledStopOfUnnamedExceptionType)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Unhandled, {pExceptionType}),
              S_OK);
    SetExceptionType(&m_exceptionValue, pOtherExceptionType);

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::Unhandled), S_OK);
    ExpectBreakMode("unhandled");
}

// A new exception of the same thread starts a new exception state after the unhandled stop, so the layer reports the
// throw of the new exception.
TEST_F(ExceptionBreakpointsTest, ReportsThrowStopOfNewExceptionAfterUnhandledStop)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::Unhandled), S_OK);
    ExpectBreakMode("unhandled");

    SetExceptionType(&m_exceptionValue, pOtherExceptionType);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// The exception callbacks report the exception of the thread, so the layer fails when the thread reports no thread ID.
TEST_F(ExceptionBreakpointsTest, FailsExceptionCallbackWithoutThreadId)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    m_thread.getIdResult = E_FAIL;

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), E_FAIL);
    EXPECT_EQ(m_thread.getCurrentExceptionCalls, 0U);
}

// The exception callbacks report the exception of the thread, so the layer fails when the thread reports no exception
// in progress.
TEST_F(ExceptionBreakpointsTest, FailsExceptionCallbackWithoutExceptionObject)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    m_thread.pExceptionObject = nullptr;

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), E_FAIL);
}

// The layer fails the exception callback when the managed debugging API cannot report the exception of the thread.
TEST_F(ExceptionBreakpointsTest, FailsExceptionCallbackWhenExceptionObjectLookupFails)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    m_thread.getCurrentExceptionResult = E_FAIL;

    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), E_FAIL);
}

// The layer knows the exception callback types of the managed debugging API, so another callback type is rejected.
TEST_F(ExceptionBreakpointsTest, RejectsUnknownExceptionCallbackType)
{
    SetExceptionType(&m_exceptionValue, pExceptionType);

#if !defined(NDEBUG)
    // The layer asserts that the managed debugging API reports a known exception callback type, so the result of the
    // callback is checked in the builds without assertions only.
    GTEST_SKIP() << "The layer asserts on an unknown exception callback type in a build with assertions";
#else
    EXPECT_EQ(ExceptionCallback(ExceptionCallbackType::Unknown), E_INVALIDARG);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
#endif
}

// The exception state of a thread is released when the thread exits, so the exception callbacks of a later exception
// start with a clean state.
TEST_F(ExceptionBreakpointsTest, ReleasesExceptionStateWhenThreadExits)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ASSERT_EQ(ExceptionBreakpoints::ManagedCallbackExitThread(&m_thread), S_OK);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);

    // The exception of the thread is reported again after the thread exit, so the state is a new state.
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// The exception state is per thread, so the uncovered exception of another thread does not change the stopped
// exception of the thread of the tests.
TEST_F(ExceptionBreakpointsTest, KeepsStoppedExceptionOfAnotherThread)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {pExceptionType}), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");

    // Another thread throws another exception, which no breakpoint covers.
    FakeThread otherThread;
    otherThread.threadId = testThreadId + 1;
    otherThread.pExceptionObject = &m_innerExceptionValue;
    SetExceptionType(&m_innerExceptionValue, pOtherExceptionType);
    EXPECT_EQ(ExceptionBreakpoints::ManagedCallbackException(&otherThread, ExceptionCallbackType::FirstChance),
              S_IGNORE);

    ExpectBreakMode("always");
}

// The thread exit callback releases the exception state of the thread, so the layer fails when the thread reports no
// thread ID.
TEST_F(ExceptionBreakpointsTest, FailsThreadExitCallbackWithoutThreadId)
{
    m_thread.getIdResult = E_FAIL;

    EXPECT_EQ(ExceptionBreakpoints::ManagedCallbackExitThread(&m_thread), E_FAIL);
}

// The thread exit of a thread without an exception state releases nothing, so the callback succeeds.
TEST_F(ExceptionBreakpointsTest, SucceedsThreadExitCallbackWithoutExceptionState)
{
    EXPECT_EQ(ExceptionBreakpoints::ManagedCallbackExitThread(&m_thread), S_OK);
}

// -----------------------------------------------------------------------------
// Exception info
// -----------------------------------------------------------------------------

// The exception info of a stopped throw reports the break mode of the stop, the exception type, the message, the
// module of the source of the exception and the stack trace of the exception.
TEST_F(ExceptionBreakpointsTest, ReportsThrowExceptionInfo)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue messageValue;
    FakeValue stackTraceValue;
    FakeValue sourceValue;
    AddStringMember(&m_exceptionValue, &messageValue, "_message", pExceptionMessage);
    AddStringMember(&m_exceptionValue, &stackTraceValue, "StackTrace", pExceptionStackTrace);
    AddStringMember(&m_exceptionValue, &sourceValue, "Source", pExceptionSource);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.breakMode, "always");
    EXPECT_EQ(exceptionInfo.exceptionId, std::string("CLR/") + pExceptionType);
    EXPECT_EQ(exceptionInfo.description, std::string("Exception thrown: '") +
                                             pExceptionType +
                                             "' in " +
                                             pExceptionSource +
                                             ".dll: '" +
                                             pExceptionMessage +
                                             "'");

    const DNCDbg::ExceptionDetails &details = exceptionInfo.details;
    EXPECT_EQ(details.message, pExceptionMessage);
    EXPECT_EQ(details.stackTrace, pExceptionStackTrace);
    EXPECT_EQ(details.source, pExceptionSource);
    EXPECT_EQ(details.fullTypeName, pExceptionType);
    EXPECT_EQ(details.typeName, "Exception");
    EXPECT_EQ(details.evaluateName, "$exception");
    EXPECT_EQ(details.formattedDescription, std::string("**") + pExceptionType + "** '" + pExceptionMessage + "'");
    EXPECT_EQ(details.innerException, nullptr);
}

// The exception info of a stopped user-unhandled exception reports the exception that was not handled in user code.
TEST_F(ExceptionBreakpointsTest, ReportsUserUnhandledExceptionInfo)
{
    Config::SetJustMyCode(true);
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::UserUnhandled), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue messageValue;
    FakeValue sourceValue;
    AddStringMember(&m_exceptionValue, &messageValue, "_message", pExceptionMessage);
    AddStringMember(&m_exceptionValue, &sourceValue, "Source", pExceptionSource);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::UserFirstChance), S_IGNORE);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::CatchHandlerFound), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.breakMode, "userUnhandled");
    EXPECT_EQ(exceptionInfo.description, std::string("An exception of type '") +
                                             pExceptionType +
                                             "' occurred in " +
                                             pExceptionSource +
                                             ".dll but was not handled in user code: '" +
                                             pExceptionMessage +
                                             "'");
}

// The exception info of a stopped unhandled exception reports the exception that the debuggee could not handle.
TEST_F(ExceptionBreakpointsTest, ReportsUnhandledExceptionInfo)
{
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue messageValue;
    FakeValue sourceValue;
    AddStringMember(&m_exceptionValue, &messageValue, "_message", pExceptionMessage);
    AddStringMember(&m_exceptionValue, &sourceValue, "Source", pExceptionSource);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::Unhandled), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.breakMode, "unhandled");
    EXPECT_EQ(exceptionInfo.description, std::string("An unhandled exception of type '") +
                                             pExceptionType +
                                             "' occurred in " +
                                             pExceptionSource +
                                             ".dll: '" +
                                             pExceptionMessage +
                                             "'");
}

// An exception without a source (for example, an exception that the debuggee did not throw yet) belongs to no module,
// so the description of the exception reports an unknown module.
TEST_F(ExceptionBreakpointsTest, ReportsUnknownModuleWithoutExceptionSource)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue messageValue;
    AddStringMember(&m_exceptionValue, &messageValue, "_message", pExceptionMessage);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.source, "");
    EXPECT_EQ(
        exceptionInfo.description,
        std::string("Exception thrown: '") + pExceptionType + "' in <unknown module>: '" + pExceptionMessage + "'");
}

// The layer reports an exception whose type has no metadata as an unknown exception, so the client still receives the
// exception of the debuggee.
TEST_F(ExceptionBreakpointsTest, ReportsUnknownExceptionType)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.exceptionId, "CLR/<unknown exception>");
    EXPECT_EQ(exceptionInfo.details.fullTypeName, "<unknown exception>");
    EXPECT_EQ(exceptionInfo.details.typeName, "<unknown exception>");
    EXPECT_EQ(exceptionInfo.description, "Exception thrown: '<unknown exception>' in <unknown module>");
}

// The layer reports the type name of an exception without the namespace of the type, which the client shows next to
// the message of the exception.
TEST_F(ExceptionBreakpointsTest, ReportsTypeNameWithoutNamespace)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Clr, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pApplicationExceptionType);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.fullTypeName, pApplicationExceptionType);
    EXPECT_EQ(exceptionInfo.details.typeName, "ApplicationException");
}

// An exception type without a namespace is its own type name.
TEST_F(ExceptionBreakpointsTest, ReportsTypeNameOfExceptionTypeWithoutNamespace)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Clr, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, "GlobalException");
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.fullTypeName, "GlobalException");
    EXPECT_EQ(exceptionInfo.details.typeName, "GlobalException");
}

// The description of an exception without a message reports the exception type and the module only, and the formatted
// description of the exception keeps the type in bold without a message.
TEST_F(ExceptionBreakpointsTest, ReportsExceptionWithoutMessage)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue sourceValue;
    AddStringMember(&m_exceptionValue, &sourceValue, "Source", pExceptionSource);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.message, "");
    EXPECT_EQ(exceptionInfo.description,
              std::string("Exception thrown: '") + pExceptionType + "' in " + pExceptionSource + ".dll");
    EXPECT_EQ(exceptionInfo.details.formattedDescription, std::string("**") + pExceptionType + "**");
}

// The layer walks the members of the exception object at the top frame with the forced evaluation of the properties
// of the exception, and it prints the text of the string members without quotes.
TEST_F(ExceptionBreakpointsTest, WalksMembersOfExceptionObject)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue messageValue;
    AddStringMember(&m_exceptionValue, &messageValue, "_message", pExceptionMessage);
    AddMember(&m_exceptionValue, "HResult", nullptr);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    const std::vector<ExceptionStub::WalkMembersCall> &calls = GetStub().walkMembersCalls;
    ASSERT_EQ(calls.size(), 1U);
    EXPECT_EQ(calls.at(0).pValue, &m_exceptionValue);
    EXPECT_EQ(calls.at(0).pThread, &m_thread);
    EXPECT_EQ(calls.at(0).frameLevel, FrameLevel{0});
    EXPECT_FALSE(calls.at(0).provideSetterData);
    EXPECT_EQ(calls.at(0).specifier, FormatSpecifier::ForceEvaluation);
    EXPECT_EQ(calls.at(0).offeredNames, (std::vector<std::string>{"_message", "HResult"}));

    const std::vector<ExceptionStub::PrintValueCall> &printCalls = GetStub().printValueCalls;
    ASSERT_EQ(printCalls.size(), 1U);
    EXPECT_EQ(printCalls.at(0).pThread, &m_thread);
    EXPECT_EQ(printCalls.at(0).pValue, &messageValue);
    EXPECT_EQ(printCalls.at(0).specifier, FormatSpecifier::StringWithNoQuotes);

    // The layer dereferences the string member before it prints the text of the member.
    EXPECT_EQ(GetStub().dereferenceRequests, (std::vector<ICorDebugValue *>{&messageValue}));
}

// The layer reports the exception even when it cannot walk the members of the exception object, so the client still
// receives the exception type and the module of the stopped exception.
TEST_F(ExceptionBreakpointsTest, ReportsExceptionWithoutMembersWhenWalkFails)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue messageValue;
    FakeValue sourceValue;
    AddStringMember(&m_exceptionValue, &messageValue, "_message", pExceptionMessage);
    AddStringMember(&m_exceptionValue, &sourceValue, "Source", pExceptionSource);
    GetStub().walkMembersResult = E_FAIL;
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.message, "");
    EXPECT_EQ(exceptionInfo.details.source, "");
    EXPECT_EQ(exceptionInfo.exceptionId, std::string("CLR/") + pExceptionType);
    EXPECT_EQ(exceptionInfo.description, std::string("Exception thrown: '") + pExceptionType + "' in <unknown module>");
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// The layer reads a string member of the exception object only, so a member of another type is not a message, and the
// layer continues with the other members of the exception.
TEST_F(ExceptionBreakpointsTest, IgnoresMessageMemberOfNonStringType)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue messageValue;
    messageValue.elemType = ELEMENT_TYPE_I4;
    FakeValue stackTraceValue;
    AddStringMember(&m_exceptionValue, &messageValue, "_message", pExceptionMessage);
    AddStringMember(&m_exceptionValue, &stackTraceValue, "StackTrace", pExceptionStackTrace);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.message, "");
    EXPECT_EQ(exceptionInfo.details.stackTrace, pExceptionStackTrace);
}

// A member that is a null reference has no value, so the layer continues with the other members of the exception.
TEST_F(ExceptionBreakpointsTest, IgnoresNullReferenceMember)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue messageValue;
    messageValue.isNull = true;
    FakeValue stackTraceValue;
    AddStringMember(&m_exceptionValue, &messageValue, "_message", pExceptionMessage);
    AddStringMember(&m_exceptionValue, &stackTraceValue, "StackTrace", pExceptionStackTrace);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.message, "");
    EXPECT_EQ(exceptionInfo.details.stackTrace, pExceptionStackTrace);
}

// The layer skips a member whose null state the managed debugging API cannot report, so the layer continues with the
// other members of the exception.
TEST_F(ExceptionBreakpointsTest, IgnoresMemberWhoseNullStateCannotBeRead)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue messageValue;
    messageValue.isNullResult = E_FAIL;
    FakeValue stackTraceValue;
    AddStringMember(&m_exceptionValue, &messageValue, "_message", pExceptionMessage);
    AddStringMember(&m_exceptionValue, &stackTraceValue, "StackTrace", pExceptionStackTrace);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.message, "");
    EXPECT_EQ(exceptionInfo.details.stackTrace, pExceptionStackTrace);
}

// A member that is not a reference has no reference that the layer could dereference, so the layer continues with the
// other members of the exception.
TEST_F(ExceptionBreakpointsTest, IgnoresMemberWithoutReferenceInterface)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue messageValue;
    messageValue.supportReferenceValue = false;
    FakeValue stackTraceValue;
    AddStringMember(&m_exceptionValue, &messageValue, "_message", pExceptionMessage);
    AddStringMember(&m_exceptionValue, &stackTraceValue, "StackTrace", pExceptionStackTrace);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.message, "");
    EXPECT_EQ(exceptionInfo.details.stackTrace, pExceptionStackTrace);
}

// The layer reads only the members that it knows, so a member of another name is not read and not printed.
TEST_F(ExceptionBreakpointsTest, IgnoresMemberWithAnotherName)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue messageValue;
    AddStringMember(&m_exceptionValue, &messageValue, "Message", pExceptionMessage);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.message, "");
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// The layer skips a member whose value the walkers cannot report, and it continues with the other members of the
// exception.
TEST_F(ExceptionBreakpointsTest, IgnoresMemberWithFailedValueLookup)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    AddMember(&m_exceptionValue, "_message", nullptr, E_FAIL);
    FakeValue stackTraceValue;
    AddStringMember(&m_exceptionValue, &stackTraceValue, "StackTrace", pExceptionStackTrace);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.message, "");
    EXPECT_EQ(exceptionInfo.details.stackTrace, pExceptionStackTrace);
}

// A member that the walkers report without a value has no text, so the layer continues with the other members of the
// exception.
TEST_F(ExceptionBreakpointsTest, IgnoresMemberWithoutValue)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    AddMember(&m_exceptionValue, "_message", nullptr);
    FakeValue stackTraceValue;
    AddStringMember(&m_exceptionValue, &stackTraceValue, "StackTrace", pExceptionStackTrace);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.message, "");
    EXPECT_EQ(exceptionInfo.details.stackTrace, pExceptionStackTrace);
}

// The layer skips a member whose element type the managed debugging API cannot report, and it continues with the
// other members of the exception.
TEST_F(ExceptionBreakpointsTest, IgnoresMemberWithFailedTypeLookup)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue messageValue;
    messageValue.getTypeResult = E_FAIL;
    FakeValue stackTraceValue;
    AddStringMember(&m_exceptionValue, &messageValue, "_message", pExceptionMessage);
    AddStringMember(&m_exceptionValue, &stackTraceValue, "StackTrace", pExceptionStackTrace);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.message, "");
    EXPECT_EQ(exceptionInfo.details.stackTrace, pExceptionStackTrace);
}

// The layer skips the string members of the exception object when the managed debugging API cannot dereference them.
TEST_F(ExceptionBreakpointsTest, IgnoresStringMembersWhenDereferenceFails)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue messageValue;
    FakeValue stackTraceValue;
    AddStringMember(&m_exceptionValue, &messageValue, "_message", pExceptionMessage);
    AddStringMember(&m_exceptionValue, &stackTraceValue, "StackTrace", pExceptionStackTrace);
    GetStub().dereferenceResult = E_FAIL;
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.message, "");
    EXPECT_EQ(exceptionInfo.details.stackTrace, "");
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// The layer skips a string member whose text the value printer cannot format, and it continues with the other
// members of the exception.
TEST_F(ExceptionBreakpointsTest, IgnoresMemberWhoseTextCannotBePrinted)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue messageValue;
    AddMember(&m_exceptionValue, "_message", &messageValue);
    FakeValue stackTraceValue;
    AddStringMember(&m_exceptionValue, &stackTraceValue, "StackTrace", pExceptionStackTrace);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.message, "");
    EXPECT_EQ(exceptionInfo.details.stackTrace, pExceptionStackTrace);
}

// -----------------------------------------------------------------------------
// Inner exceptions
// -----------------------------------------------------------------------------

// An exception that carries another exception in its InnerException member reports the chain of the inner exceptions,
// and the description of the exception points the client to the innermost exception of the chain.
TEST_F(ExceptionBreakpointsTest, ReportsInnerExceptionChain)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue messageValue;
    FakeValue sourceValue;
    FakeValue innerExceptionValue;
    FakeValue innerMessageValue;
    FakeValue innermostExceptionValue;
    FakeValue innermostMessageValue;
    SetExceptionType(&innerExceptionValue, pOtherExceptionType);
    SetExceptionType(&innermostExceptionValue, pApplicationExceptionType);

    AddStringMember(&m_exceptionValue, &messageValue, "_message", pExceptionMessage);
    AddStringMember(&m_exceptionValue, &sourceValue, "Source", pExceptionSource);
    AddMember(&m_exceptionValue, "InnerException", &innerExceptionValue);
    AddStringMember(&innerExceptionValue, &innerMessageValue, "_message", "Inner message");
    AddMember(&innerExceptionValue, "InnerException", &innermostExceptionValue);
    AddStringMember(&innermostExceptionValue, &innermostMessageValue, "_message", "Innermost message");
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    const DNCDbg::ExceptionDetails &details = exceptionInfo.details;
    EXPECT_EQ(details.fullTypeName, pExceptionType);
    EXPECT_EQ(details.message, pExceptionMessage);

    ASSERT_NE(details.innerException, nullptr);
    const DNCDbg::ExceptionDetails &inner = *details.innerException;
    EXPECT_EQ(inner.fullTypeName, pOtherExceptionType);
    EXPECT_EQ(inner.typeName, "IOException");
    EXPECT_EQ(inner.message, "Inner message");
    EXPECT_EQ(inner.evaluateName, "$exception");
    EXPECT_EQ(inner.formattedDescription, "**System.IO.IOException** 'Inner message'");

    ASSERT_NE(inner.innerException, nullptr);
    const DNCDbg::ExceptionDetails &innermost = *inner.innerException;
    EXPECT_EQ(innermost.fullTypeName, pApplicationExceptionType);
    EXPECT_EQ(innermost.message, "Innermost message");
    EXPECT_EQ(innermost.formattedDescription, "**Demo.ApplicationException** 'Innermost message'");
    EXPECT_EQ(innermost.innerException, nullptr);

    EXPECT_EQ(exceptionInfo.description,
              std::string("Exception thrown: '") +
                  pExceptionType +
                  "' in " +
                  pExceptionSource +
                  ".dll: '" +
                  pExceptionMessage +
                  "'\n Inner exceptions found, see $exception in variables window for more details."
                  "\n Innermost exception: Demo.ApplicationException");

    // The exception callback resolves the type name of the stopped exception, and the exception info resolves the type
    // name of every exception of the chain, so every exception reports its own type.
    EXPECT_EQ(GetStub().displayTypeNameRequests,
              (std::vector<ICorDebugValue *>{&m_exceptionValue, &m_exceptionValue, &innerExceptionValue,
                                             &innermostExceptionValue}));
}

// The layer walks the members of every exception object of the chain, so every inner exception reports its own
// members.
TEST_F(ExceptionBreakpointsTest, WalksMembersOfEveryInnerException)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue innerExceptionValue;
    SetExceptionType(&innerExceptionValue, pOtherExceptionType);
    AddMember(&m_exceptionValue, "InnerException", &innerExceptionValue);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    const std::vector<ExceptionStub::WalkMembersCall> &calls = GetStub().walkMembersCalls;
    ASSERT_EQ(calls.size(), 2U);
    EXPECT_EQ(calls.at(0).pValue, &m_exceptionValue);
    EXPECT_EQ(calls.at(1).pValue, &innerExceptionValue);
    EXPECT_EQ(calls.at(1).pThread, &m_thread);
    EXPECT_EQ(calls.at(1).frameLevel, FrameLevel{0});
    EXPECT_EQ(calls.at(1).specifier, FormatSpecifier::ForceEvaluation);
}

// The number of the inner exceptions that the layer walks is limited by the configuration, so the chain of the
// details stops at the limit and the last exception of the chain is fully populated.
TEST_F(ExceptionBreakpointsTest, StopsInnerExceptionChainAtWalkLimit)
{
    Config::Initialize({{"DNCDBG_INNER_EXCEPTION_WALK_LIMIT", "1"}});
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    AddInnerExceptionChain();
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    const DNCDbg::ExceptionDetails &details = exceptionInfo.details;
    ASSERT_NE(details.innerException, nullptr);

    // The limit counts the inner exceptions of the walked exception, so the inner exception of the details has no
    // inner exception of its own and reports the type name of the exception.
    const DNCDbg::ExceptionDetails &inner = *details.innerException;
    EXPECT_EQ(inner.fullTypeName, pOtherExceptionType);
    EXPECT_EQ(inner.innerException, nullptr);
    EXPECT_EQ(exceptionInfo.description,
              std::string("Exception thrown: '") +
                  pExceptionType +
                  "' in <unknown module>\n Inner exceptions found, see $exception in variables window for more"
                  " details.\n Innermost exception: System.IO.IOException");
}

// A walk limit of zero disables the walk of the inner exceptions, so the details of the exception report no inner
// exception and the description does not mention an innermost exception.
TEST_F(ExceptionBreakpointsTest, ReportsExceptionWithoutInnerExceptionAtZeroWalkLimit)
{
    Config::Initialize({{"DNCDBG_INNER_EXCEPTION_WALK_LIMIT", "0"}});
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    AddInnerExceptionChain();
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.innerException, nullptr);
    EXPECT_EQ(exceptionInfo.description, std::string("Exception thrown: '") + pExceptionType + "' in <unknown module>");

    // The layer walks the members of the exception object only, so it reads nothing of the inner exceptions.
    EXPECT_EQ(GetStub().walkMembersCalls.size(), 1U);
}

// An exception without an inner exception reports no inner exception, so the client shows the details of the
// exception only.
TEST_F(ExceptionBreakpointsTest, ReportsExceptionWithoutInnerException)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue innerExceptionValue;
    innerExceptionValue.isNull = true;
    AddMember(&m_exceptionValue, "InnerException", &innerExceptionValue);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.innerException, nullptr);
    EXPECT_EQ(exceptionInfo.description, std::string("Exception thrown: '") + pExceptionType + "' in <unknown module>");
}

// A value of the InnerException member that is not a reference carries no exception, so the details of the exception
// report no inner exception.
TEST_F(ExceptionBreakpointsTest, IgnoresInnerExceptionWithoutReferenceInterface)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);

    FakeValue innerExceptionValue;
    innerExceptionValue.supportReferenceValue = false;
    AddMember(&m_exceptionValue, "InnerException", &innerExceptionValue);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    EXPECT_EQ(exceptionInfo.details.innerException, nullptr);
}

// The layer stops the walk of the inner exceptions when an exception of the chain carries no inner exception.
TEST_F(ExceptionBreakpointsTest, StopsInnerExceptionChainAtExceptionWithoutInnerException)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    SetExceptionType(&m_innerExceptionValue, pOtherExceptionType);
    AddMember(&m_exceptionValue, "InnerException", &m_innerExceptionValue);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionInfo exceptionInfo;
    ASSERT_EQ(GetExceptionInfo(exceptionInfo), S_OK);

    ASSERT_NE(exceptionInfo.details.innerException, nullptr);
    EXPECT_EQ(exceptionInfo.details.innerException->fullTypeName, pOtherExceptionType);
    EXPECT_EQ(exceptionInfo.details.innerException->innerException, nullptr);
    EXPECT_EQ(exceptionInfo.description,
              std::string("Exception thrown: '") +
                  pExceptionType +
                  "' in <unknown module>\n Inner exceptions found, see $exception in variables window for more"
                  " details.\n Innermost exception: System.IO.IOException");
}

// -----------------------------------------------------------------------------
// Exception info failures
// -----------------------------------------------------------------------------

// The exception info of the stopped thread reports the exception of the thread, so the layer fails when the thread
// reports no thread ID.
TEST_F(ExceptionBreakpointsTest, FailsExceptionInfoWithoutThreadId)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    m_thread.getIdResult = E_FAIL;

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// The exception info of the stopped thread reports the exception of the thread, so the layer fails when the thread
// reports no exception in progress.
TEST_F(ExceptionBreakpointsTest, FailsExceptionInfoWithoutExceptionObject)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    m_thread.pExceptionObject = nullptr;

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// The layer fails the exception info when the managed debugging API cannot report the exception of the thread.
TEST_F(ExceptionBreakpointsTest, FailsExceptionInfoWhenExceptionObjectLookupFails)
{
    ASSERT_EQ(SetExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    m_thread.getCurrentExceptionResult = E_FAIL;

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// The exception info reports the exception that the debuggee stopped at, so a thread that has an exception but did not
// stop at it has no exception info.
TEST_F(ExceptionBreakpointsTest, FailsExceptionInfoWithoutStoppedException)
{
    SetExceptionType(&m_exceptionValue, pExceptionType);

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);
}

// -----------------------------------------------------------------------------
// Exception state lifetime
// -----------------------------------------------------------------------------

// The cleanup of the debug session releases the exception state of the threads, which belongs to the stopped process,
// and it keeps the exception breakpoints that the protocol provided, so the restarted process reports the same
// exception breakpoints and the same break mode.
TEST_F(ExceptionBreakpointsTest, KeepsExceptionBreakpointsOnCleanup)
{
    const std::vector<ExceptionBreakpoint> request{
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {})};

    std::vector<Breakpoint> firstBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(request, firstBreakpoints), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionBreakpoints::Cleanup();

    // The exception state of the stopped process is released with the session.
    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);

    // The exception breakpoint survives the cleanup, so it keeps its ID and it still reports the throw of the
    // exception.
    std::vector<Breakpoint> secondBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(request, secondBreakpoints), S_OK);
    ASSERT_EQ(secondBreakpoints.size(), 1U);
    EXPECT_EQ(secondBreakpoints.at(0).id, firstBreakpoints.at(0).id);

    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);
    ExpectBreakMode("always");
}

// The initialization of a new debug session releases the exception breakpoints and the exception state, so the
// protocol sets the exception breakpoints of the new session from scratch.
TEST_F(ExceptionBreakpointsTest, ReleasesExceptionBreakpointsOnInitialize)
{
    const std::vector<ExceptionBreakpoint> request{
        MakeExceptionBreakpoint(ExceptionCategory::Any, ExceptionBreakpointFilter::Throw, {})};

    std::vector<Breakpoint> firstBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(request, firstBreakpoints), S_OK);
    SetExceptionType(&m_exceptionValue, pExceptionType);
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_OK);

    ExceptionBreakpoints::Initialize();

    ExceptionInfo exceptionInfo;
    EXPECT_EQ(GetExceptionInfo(exceptionInfo), E_FAIL);

    // Without the exception breakpoints of the previous session, the exception of the new session is not covered.
    ASSERT_EQ(ExceptionCallback(ExceptionCallbackType::FirstChance), S_IGNORE);

    std::vector<Breakpoint> secondBreakpoints;
    ASSERT_EQ(SetExceptionBreakpoints(request, secondBreakpoints), S_OK);
    ASSERT_EQ(secondBreakpoints.size(), 1U);
    EXPECT_EQ(secondBreakpoints.at(0).id, 2U);
}

} // unnamed namespace
