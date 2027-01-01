// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Breakpoints facade (src/debugger/breakpoints/breakpoints.cpp): the breakpoint ID sequence of a debug session, the
// breakpoint requests of the protocol, the managed callbacks that the facade forwards to the breakpoint layers, the
// breakpoints of the application domains that the facade disables, and the debug session lifecycle.
//
// The facade hides the breakpoint layers from the rest of the debugger code, so the tests replace the layers with the
// doubles of breakpoints_test_stub.cpp and check which layers the facade called, with which arguments and in which
// order. The breakpoints of the application domains and the active frame of a stopped debuggee come from the fake
// debugger API objects of breakpoints_test_util.h: a test describes the domains, the breakpoints of the domains and
// the Just My Code status of the method of the active frame directly.
//
// The facade keeps the breakpoint ID sequence in a process-wide state, so the fixture starts a new debug session
// before and after every test, which resets the sequence.

#include "debugger/breakpoints/breakpoints.h"
#include "unit-tests/debugger/breakpoints/breakpoints_test_util.h"
#include "utils/hresult.h"
#include <cstdint>
#include <gtest/gtest.h>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace
{

namespace Breakpoints = DNCDbg::Breakpoints;

using BreakpointsTestUtil::BreakpointsStub;
using BreakpointsTestUtil::FakeAppDomain;
using BreakpointsTestUtil::FakeBreakpoint;
using BreakpointsTestUtil::FakeFrame;
using BreakpointsTestUtil::FakeFunction;
using BreakpointsTestUtil::FakeModule;
using BreakpointsTestUtil::FakeProcess;
using BreakpointsTestUtil::FakeThread;
using BreakpointsTestUtil::GetStub;

using DNCDbg::Breakpoint;
using DNCDbg::ExceptionBreakpoint;
using DNCDbg::ExceptionBreakpointFilter;
using DNCDbg::ExceptionCallbackType;
using DNCDbg::ExceptionCategory;
using DNCDbg::ExceptionInfo;
using DNCDbg::FunctionBreakpoint;
using DNCDbg::S_IGNORE;
using DNCDbg::Source;
using DNCDbg::SourceBreakpoint;
using DNCDbg::ThreadId;

// The thread ID of the last stopped thread of the break events of the tests.
constexpr DWORD testLastStoppedThreadId = 100;

// The source file of the source breakpoints of the tests, its source reference and the checksum of the file.
constexpr const char *pSourceFilePath = "/src/Program.cs";
constexpr int32_t testSourceReference = 7;
constexpr const char *pChecksumAlgorithm = "SHA256";
constexpr const char *pChecksum = "AABBCCDD";

// The source line and the column of the source breakpoints of the tests.
constexpr int32_t testLine = 10;
constexpr int32_t testColumn = 0;

// The names of the methods of the function breakpoints of the tests.
constexpr const char *pMethodName = "MethodA";
constexpr const char *pOtherMethodName = "MethodB";

// The exception type of the exception breakpoints of the tests, and the exception type of the exception info that a
// failed request must keep.
constexpr const char *pExceptionType = "System.Exception";
constexpr const char *pOtherExceptionType = "System.ArgumentException";

// The breakpoint IDs of the breakpoints that the layer doubles report for a request.
constexpr uint32_t testBreakpointId = 3;
constexpr uint32_t otherBreakpointId = 5;

// -----------------------------------------------------------------------------
// Helpers
// -----------------------------------------------------------------------------

// Checks that the doubles of the breakpoint layers recorded exactly the given calls, in the given order.
void ExpectCallLog(std::initializer_list<std::string_view> expected)
{
    EXPECT_EQ(GetStub().callLog, std::vector<std::string_view>(expected));
}

// Builds the source breakpoint request of the tests with the given condition.
[[nodiscard]] SourceBreakpoint MakeSourceBreakpoint(const std::string &condition = {})
{
    return SourceBreakpoint(testLine, testColumn, condition);
}

// Builds the function breakpoint request of the method `methodName`.
[[nodiscard]] FunctionBreakpoint MakeFunctionBreakpoint(const std::string &methodName)
{
    return {methodName, ""};
}

// Builds the exception breakpoint request that stops on the throw of the exception type of the tests.
[[nodiscard]] ExceptionBreakpoint MakeExceptionBreakpoint()
{
    ExceptionBreakpoint exceptionBreakpoint(ExceptionCategory::Clr, ExceptionBreakpointFilter::Throw);
    exceptionBreakpoint.conditions.insert(pExceptionType);
    return exceptionBreakpoint;
}

// Builds the breakpoint that the layer doubles report for a request, with `id` as the breakpoint ID.
[[nodiscard]] Breakpoint MakeBreakpoint(uint32_t id)
{
    Breakpoint breakpoint;
    breakpoint.id = id;
    breakpoint.verified = true;
    return breakpoint;
}

// -----------------------------------------------------------------------------
// Test fixture
// -----------------------------------------------------------------------------

// Fixture of the breakpoints facade tests. The facade keeps the breakpoint ID sequence in a process-wide state, so the
// fixture starts a new debug session before and after every test and drops the calls of the initialization from the
// stub.
class BreakpointsFacadeTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        Breakpoints::Initialize();
        GetStub() = BreakpointsStub{};

        m_frame.pFunction = &m_function;
        m_thread.pActiveFrame = &m_frame;
    }

    void TearDown() override
    {
        Breakpoints::Initialize();
        GetStub() = BreakpointsStub{};
    }

  public:

    // Reports a breakpoint callback of `pBreakpoint` on the thread of the tests and returns the result of the callback.
    // A hit of a breakpoint appends the IDs of the hit breakpoints to `hitBreakpointIds`, and `atEntry` reports whether
    // the breakpoint is the entry breakpoint.
    [[nodiscard]] HRESULT BreakAt(ICorDebugBreakpoint *pBreakpoint, std::vector<uint32_t> &hitBreakpointIds,
                                  bool &atEntry)
    {
        return Breakpoints::ManagedCallbackBreakpoint(&m_thread, pBreakpoint, hitBreakpointIds, atEntry);
    }

    // The thread of the stop events of the tests, the active frame of the thread and the function of the frame, whose
    // Just My Code status the facade reads to ignore a breakpoint in non-user code.
    FakeThread m_thread;
    FakeFrame m_frame;
    FakeFunction m_function;
};

// -----------------------------------------------------------------------------
// Debug session lifecycle
// -----------------------------------------------------------------------------

// A new debug session clears the protocol-provided breakpoints of the breakpoint layers before the shared registry of
// the managed breakpoints is cleared, so the resolved breakpoints release their references.
TEST_F(BreakpointsFacadeTest, InitializeClearsBreakpointLayersBeforeBreakpointRegistry)
{
    Breakpoints::Initialize();

    ExpectCallLog({"function_breakpoints.initialize", "source_breakpoints.initialize",
                   "exception_breakpoints.initialize", "break_breakpoint.cleanup", "entry_breakpoint.cleanup",
                   "breakpoint_helpers.cleanup"});
}

// The debug session cleanup resets the state of the breakpoint layers before the shared registry of the managed
// breakpoints is cleared, so the resolved breakpoints release their references.
TEST_F(BreakpointsFacadeTest, CleanupResetsBreakpointLayersBeforeBreakpointRegistry)
{
    Breakpoints::Cleanup();

    ExpectCallLog({"break_breakpoint.cleanup", "entry_breakpoint.cleanup", "function_breakpoints.cleanup",
                   "source_breakpoints.cleanup", "exception_breakpoints.cleanup", "breakpoint_helpers.cleanup"});
}

// -----------------------------------------------------------------------------
// Breakpoint IDs
// -----------------------------------------------------------------------------

// Every breakpoint layer takes the next breakpoint IDs of the debug session for its new breakpoints, so the source, the
// function and the exception breakpoints share one breakpoint ID sequence.
TEST_F(BreakpointsFacadeTest, SharesBreakpointIdSequenceBetweenBreakpointLayers)
{
    std::vector<Breakpoint> breakpoints;

    ASSERT_EQ(Breakpoints::SetFunctionBreakpoints(
                  false, {MakeFunctionBreakpoint(pMethodName), MakeFunctionBreakpoint(pOtherMethodName)}, breakpoints),
              S_OK);
    ASSERT_EQ(Breakpoints::SetSourceBreakpoints(false, Source(pSourceFilePath, testSourceReference),
                                                {MakeSourceBreakpoint(), MakeSourceBreakpoint()}, breakpoints),
              S_OK);
    ASSERT_EQ(Breakpoints::SetExceptionBreakpoints({MakeExceptionBreakpoint()}, breakpoints), S_OK);

    EXPECT_EQ(GetStub().requestedIds, (std::vector<uint32_t>{1U, 2U, 3U, 4U, 5U}));
}

// The debug session cleanup keeps the breakpoint ID sequence, so the breakpoints of the next start of the debuggee do
// not reuse the breakpoint IDs of the previous start.
TEST_F(BreakpointsFacadeTest, CleanupKeepsBreakpointIdSequence)
{
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(Breakpoints::SetFunctionBreakpoints(false, {MakeFunctionBreakpoint(pMethodName)}, breakpoints), S_OK);
    GetStub().requestedIds.clear();

    Breakpoints::Cleanup();

    ASSERT_EQ(Breakpoints::SetFunctionBreakpoints(false, {MakeFunctionBreakpoint(pOtherMethodName)}, breakpoints),
              S_OK);
    EXPECT_EQ(GetStub().requestedIds, (std::vector<uint32_t>{2U}));
}

// A new debug session starts the breakpoint ID sequence from the first breakpoint ID again.
TEST_F(BreakpointsFacadeTest, InitializeResetsBreakpointIdSequence)
{
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(Breakpoints::SetFunctionBreakpoints(false, {MakeFunctionBreakpoint(pMethodName)}, breakpoints), S_OK);
    GetStub().requestedIds.clear();

    Breakpoints::Initialize();

    ASSERT_EQ(Breakpoints::SetFunctionBreakpoints(false, {MakeFunctionBreakpoint(pOtherMethodName)}, breakpoints),
              S_OK);
    EXPECT_EQ(GetStub().requestedIds, (std::vector<uint32_t>{1U}));
}

// -----------------------------------------------------------------------------
// Breakpoint requests
// -----------------------------------------------------------------------------

// A function breakpoint request passes the process state and the requested breakpoints to the function breakpoints
// layer, and reports the breakpoints that the layer returned.
TEST_F(BreakpointsFacadeTest, PassesFunctionBreakpointsToFunctionBreakpointsLayer)
{
    const std::vector<FunctionBreakpoint> functionBreakpoints{FunctionBreakpoint(pMethodName, "", "a == 1")};
    GetStub().breakpoints = {MakeBreakpoint(testBreakpointId)};
    std::vector<Breakpoint> breakpoints{MakeBreakpoint(otherBreakpointId)};

    ASSERT_EQ(Breakpoints::SetFunctionBreakpoints(true, functionBreakpoints, breakpoints), S_OK);

    ExpectCallLog({"function_breakpoints.set_function_breakpoints"});
    ASSERT_EQ(GetStub().setFunctionBreakpointsRequests.size(), 1U);
    const BreakpointsStub::SetFunctionBreakpointsRequest &request = GetStub().setFunctionBreakpointsRequests.at(0);
    EXPECT_TRUE(request.haveProcess);
    ASSERT_EQ(request.functionBreakpoints.size(), 1U);
    EXPECT_EQ(request.functionBreakpoints.at(0).func, pMethodName);
    EXPECT_EQ(request.functionBreakpoints.at(0).params, "");
    EXPECT_EQ(request.functionBreakpoints.at(0).condition, "a == 1");

    ASSERT_EQ(breakpoints.size(), 2U);
    EXPECT_EQ(breakpoints.at(0).id, otherBreakpointId);
    EXPECT_EQ(breakpoints.at(1).id, testBreakpointId);
    EXPECT_TRUE(breakpoints.at(1).verified);
}

// A failed function breakpoint request reports the failure of the function breakpoints layer.
TEST_F(BreakpointsFacadeTest, ReportsFailedFunctionBreakpointRequest)
{
    GetStub().setFunctionBreakpointsResult = E_FAIL;
    std::vector<Breakpoint> breakpoints;

    EXPECT_EQ(Breakpoints::SetFunctionBreakpoints(false, {MakeFunctionBreakpoint(pMethodName)}, breakpoints), E_FAIL);

    ExpectCallLog({"function_breakpoints.set_function_breakpoints"});
    ASSERT_EQ(GetStub().setFunctionBreakpointsRequests.size(), 1U);
    EXPECT_FALSE(GetStub().setFunctionBreakpointsRequests.at(0).haveProcess);
}

// A source breakpoint request passes the process state, the source and the requested breakpoints to the source
// breakpoints layer, and reports the breakpoints that the layer returned.
TEST_F(BreakpointsFacadeTest, PassesSourceBreakpointsToSourceBreakpointsLayer)
{
    Source source(pSourceFilePath, testSourceReference);
    source.checksums.emplace_back(pChecksumAlgorithm, pChecksum);
    const std::vector<SourceBreakpoint> sourceBreakpoints{MakeSourceBreakpoint("a == 1")};
    GetStub().breakpoints = {MakeBreakpoint(testBreakpointId)};
    std::vector<Breakpoint> breakpoints;

    ASSERT_EQ(Breakpoints::SetSourceBreakpoints(true, source, sourceBreakpoints, breakpoints), S_OK);

    ExpectCallLog({"source_breakpoints.set_source_breakpoints"});
    ASSERT_EQ(GetStub().setSourceBreakpointsRequests.size(), 1U);
    const BreakpointsStub::SetSourceBreakpointsRequest &request = GetStub().setSourceBreakpointsRequests.at(0);
    EXPECT_TRUE(request.haveProcess);
    EXPECT_EQ(request.source.path, pSourceFilePath);
    EXPECT_EQ(request.source.sourceReference, testSourceReference);
    ASSERT_EQ(request.source.checksums.size(), 1U);
    EXPECT_EQ(request.source.checksums.at(0).algorithm, pChecksumAlgorithm);
    EXPECT_EQ(request.source.checksums.at(0).checksum, pChecksum);
    ASSERT_EQ(request.sourceBreakpoints.size(), 1U);
    EXPECT_EQ(request.sourceBreakpoints.at(0).line, testLine);
    EXPECT_EQ(request.sourceBreakpoints.at(0).column, testColumn);
    EXPECT_EQ(request.sourceBreakpoints.at(0).condition, "a == 1");

    ASSERT_EQ(breakpoints.size(), 1U);
    EXPECT_EQ(breakpoints.at(0).id, testBreakpointId);
    EXPECT_TRUE(breakpoints.at(0).verified);
}

// A failed source breakpoint request reports the failure of the source breakpoints layer.
TEST_F(BreakpointsFacadeTest, ReportsFailedSourceBreakpointRequest)
{
    GetStub().setSourceBreakpointsResult = E_FAIL;
    std::vector<Breakpoint> breakpoints;

    EXPECT_EQ(Breakpoints::SetSourceBreakpoints(false, Source(pSourceFilePath, testSourceReference),
                                                {MakeSourceBreakpoint()}, breakpoints),
              E_FAIL);

    ExpectCallLog({"source_breakpoints.set_source_breakpoints"});
    ASSERT_EQ(GetStub().setSourceBreakpointsRequests.size(), 1U);
    EXPECT_FALSE(GetStub().setSourceBreakpointsRequests.at(0).haveProcess);
}

// An exception breakpoint request passes the requested breakpoints to the exception breakpoints layer, and reports the
// breakpoints that the layer returned.
TEST_F(BreakpointsFacadeTest, PassesExceptionBreakpointsToExceptionBreakpointsLayer)
{
    const std::vector<ExceptionBreakpoint> exceptionBreakpoints{MakeExceptionBreakpoint()};
    GetStub().breakpoints = {MakeBreakpoint(testBreakpointId)};
    std::vector<Breakpoint> breakpoints;

    ASSERT_EQ(Breakpoints::SetExceptionBreakpoints(exceptionBreakpoints, breakpoints), S_OK);

    ExpectCallLog({"exception_breakpoints.set_exception_breakpoints"});
    ASSERT_EQ(GetStub().setExceptionBreakpointsRequests.size(), 1U);
    const BreakpointsStub::SetExceptionBreakpointsRequest &request = GetStub().setExceptionBreakpointsRequests.at(0);
    ASSERT_EQ(request.exceptionBreakpoints.size(), 1U);
    EXPECT_EQ(request.exceptionBreakpoints.at(0).categoryHint, ExceptionCategory::Clr);
    EXPECT_EQ(request.exceptionBreakpoints.at(0).filterId, ExceptionBreakpointFilter::Throw);
    EXPECT_EQ(request.exceptionBreakpoints.at(0).conditions.count(pExceptionType), 1U);

    ASSERT_EQ(breakpoints.size(), 1U);
    EXPECT_EQ(breakpoints.at(0).id, testBreakpointId);
    EXPECT_TRUE(breakpoints.at(0).verified);
}

// A failed exception breakpoint request reports the failure of the exception breakpoints layer.
TEST_F(BreakpointsFacadeTest, ReportsFailedExceptionBreakpointRequest)
{
    GetStub().setExceptionBreakpointsResult = E_FAIL;
    std::vector<Breakpoint> breakpoints;

    EXPECT_EQ(Breakpoints::SetExceptionBreakpoints({MakeExceptionBreakpoint()}, breakpoints), E_FAIL);

    ExpectCallLog({"exception_breakpoints.set_exception_breakpoints"});
}

// -----------------------------------------------------------------------------
// Managed callbacks
// -----------------------------------------------------------------------------

// A stop event passes the stopped thread to the break breakpoint layer, which remembers the code point of the stop. A
// stop of an unknown thread passes a null thread, which clears the code point of the previous stop.
TEST_F(BreakpointsFacadeTest, SetLastStoppedIlOffsetPassesThreadToBreakBreakpointLayer)
{
    Breakpoints::SetLastStoppedIlOffset(&m_thread);
    Breakpoints::SetLastStoppedIlOffset(nullptr);

    ExpectCallLog({"break_breakpoint.set_last_stopped_il_offset", "break_breakpoint.set_last_stopped_il_offset"});
    EXPECT_EQ(GetStub().lastStoppedIlOffsetRequests, (std::vector<ICorDebugThread *>{&m_thread, nullptr}));
}

// A break event passes the thread and the last stopped thread ID to the break breakpoint layer, and reports the result
// of the layer.
TEST_F(BreakpointsFacadeTest, BreakCallbackReportsResultOfBreakBreakpointLayer)
{
    const ThreadId lastStoppedThreadId{testLastStoppedThreadId};

    GetStub().breakResult = S_IGNORE;
    EXPECT_EQ(Breakpoints::ManagedCallbackBreak(&m_thread, lastStoppedThreadId), S_IGNORE);

    GetStub().breakResult = E_FAIL;
    EXPECT_EQ(Breakpoints::ManagedCallbackBreak(&m_thread, lastStoppedThreadId), E_FAIL);

    ExpectCallLog({"break_breakpoint.managed_callback_break", "break_breakpoint.managed_callback_break"});
    ASSERT_EQ(GetStub().breakRequests.size(), 2U);
    EXPECT_EQ(GetStub().breakRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().breakRequests.at(0).lastStoppedThreadId, lastStoppedThreadId);
    EXPECT_EQ(GetStub().breakRequests.at(1).pThread, &m_thread);
    EXPECT_EQ(GetStub().breakRequests.at(1).lastStoppedThreadId, lastStoppedThreadId);
}

// An exception info request passes the thread to the exception breakpoints layer, and reports the exception info and
// the result of the layer.
TEST_F(BreakpointsFacadeTest, ExceptionInfoRequestReportsExceptionInfoOfExceptionBreakpointsLayer)
{
    GetStub().exceptionId = pExceptionType;
    GetStub().exceptionDescription = "The exception of the tests";
    GetStub().exceptionBreakMode = "throw";
    ExceptionInfo exceptionInfo;

    ASSERT_EQ(Breakpoints::GetExceptionInfo(&m_thread, exceptionInfo), S_OK);

    ExpectCallLog({"exception_breakpoints.get_exception_info"});
    EXPECT_EQ(GetStub().getExceptionInfoRequests, (std::vector<ICorDebugThread *>{&m_thread}));
    EXPECT_EQ(exceptionInfo.exceptionId, pExceptionType);
    EXPECT_EQ(exceptionInfo.description, "The exception of the tests");
    EXPECT_EQ(exceptionInfo.breakMode, "throw");
}

// A failed exception info request reports the failure of the exception breakpoints layer and leaves the exception info
// of the caller unchanged.
TEST_F(BreakpointsFacadeTest, FailedExceptionInfoRequestKeepsExceptionInfo)
{
    GetStub().exceptionId = pExceptionType;
    GetStub().getExceptionInfoResult = E_FAIL;
    ExceptionInfo exceptionInfo;
    exceptionInfo.exceptionId = pOtherExceptionType;

    EXPECT_EQ(Breakpoints::GetExceptionInfo(&m_thread, exceptionInfo), E_FAIL);
    EXPECT_EQ(exceptionInfo.exceptionId, pOtherExceptionType);
}

// An exception callback passes the thread and the exception callback type to the exception breakpoints layer, and
// reports the result of the layer.
TEST_F(BreakpointsFacadeTest, ExceptionCallbackReportsResultOfExceptionBreakpointsLayer)
{
    GetStub().exceptionCallbackResult = S_IGNORE;
    EXPECT_EQ(Breakpoints::ManagedCallbackException(&m_thread, ExceptionCallbackType::UserFirstChance), S_IGNORE);

    GetStub().exceptionCallbackResult = E_FAIL;
    EXPECT_EQ(Breakpoints::ManagedCallbackException(&m_thread, ExceptionCallbackType::Unhandled), E_FAIL);

    ExpectCallLog(
        {"exception_breakpoints.managed_callback_exception", "exception_breakpoints.managed_callback_exception"});
    ASSERT_EQ(GetStub().exceptionCallbackRequests.size(), 2U);
    EXPECT_EQ(GetStub().exceptionCallbackRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().exceptionCallbackRequests.at(0).eventType, ExceptionCallbackType::UserFirstChance);
    EXPECT_EQ(GetStub().exceptionCallbackRequests.at(1).pThread, &m_thread);
    EXPECT_EQ(GetStub().exceptionCallbackRequests.at(1).eventType, ExceptionCallbackType::Unhandled);
}

// A thread exit callback passes the exited thread to the exception breakpoints layer, and reports the result of the
// layer.
TEST_F(BreakpointsFacadeTest, ThreadExitCallbackReportsResultOfExceptionBreakpointsLayer)
{
    GetStub().exitThreadResult = E_FAIL;
    EXPECT_EQ(Breakpoints::ManagedCallbackExitThread(&m_thread), E_FAIL);

    GetStub().exitThreadResult = S_OK;
    EXPECT_EQ(Breakpoints::ManagedCallbackExitThread(&m_thread), S_OK);

    ExpectCallLog(
        {"exception_breakpoints.managed_callback_exit_thread", "exception_breakpoints.managed_callback_exit_thread"});
    EXPECT_EQ(GetStub().exitThreadRequests, (std::vector<ICorDebugThread *>{&m_thread, &m_thread}));
}

// A loaded module is passed to the entry, the function and the source breakpoint layers, so every layer resolves its
// breakpoints in the module.
TEST_F(BreakpointsFacadeTest, LoadModulePassesModuleToEveryBreakpointLayer)
{
    FakeModule module;

    ASSERT_EQ(Breakpoints::ManagedCallbackLoadModule(&module), S_OK);

    ExpectCallLog({"entry_breakpoint.managed_callback_load_module", "function_breakpoints.managed_callback_load_module",
                   "source_breakpoints.managed_callback_load_module"});
    EXPECT_EQ(GetStub().entryLoadModuleRequests, (std::vector<ICorDebugModule *>{&module}));
    EXPECT_EQ(GetStub().functionLoadModuleRequests, (std::vector<ICorDebugModule *>{&module}));
    EXPECT_EQ(GetStub().sourceLoadModuleRequests, (std::vector<ICorDebugModule *>{&module}));
}

// A breakpoint layer that fails to handle the loaded module does not prevent the other layers from handling it.
TEST_F(BreakpointsFacadeTest, LoadModuleHandlesEveryBreakpointLayerWhenALayerFails)
{
    FakeModule module;
    GetStub().entryLoadModuleResult = E_FAIL;
    GetStub().functionLoadModuleResult = E_FAIL;

    ASSERT_EQ(Breakpoints::ManagedCallbackLoadModule(&module), S_OK);

    ExpectCallLog({"entry_breakpoint.managed_callback_load_module", "function_breakpoints.managed_callback_load_module",
                   "source_breakpoints.managed_callback_load_module"});
    EXPECT_EQ(GetStub().sourceLoadModuleRequests, (std::vector<ICorDebugModule *>{&module}));
}

// An unloaded module is passed to the function and the source breakpoint layers, so every layer releases its
// breakpoints in the module.
TEST_F(BreakpointsFacadeTest, UnloadModulePassesModuleToFunctionAndSourceBreakpointLayers)
{
    FakeModule module;

    ASSERT_EQ(Breakpoints::ManagedCallbackUnloadModule(&module), S_OK);

    ExpectCallLog(
        {"function_breakpoints.managed_callback_unload_module", "source_breakpoints.managed_callback_unload_module"});
    EXPECT_EQ(GetStub().functionUnloadModuleRequests, (std::vector<ICorDebugModule *>{&module}));
    EXPECT_EQ(GetStub().sourceUnloadModuleRequests, (std::vector<ICorDebugModule *>{&module}));
}

// A breakpoint layer that fails to handle the unloaded module does not prevent the other layer from handling it.
TEST_F(BreakpointsFacadeTest, UnloadModuleHandlesEveryBreakpointLayerWhenALayerFails)
{
    FakeModule module;
    GetStub().functionUnloadModuleResult = E_FAIL;

    ASSERT_EQ(Breakpoints::ManagedCallbackUnloadModule(&module), S_OK);

    ExpectCallLog(
        {"function_breakpoints.managed_callback_unload_module", "source_breakpoints.managed_callback_unload_module"});
    EXPECT_EQ(GetStub().sourceUnloadModuleRequests, (std::vector<ICorDebugModule *>{&module}));
}

// -----------------------------------------------------------------------------
// Breakpoint callback
// -----------------------------------------------------------------------------

// A break of the entry breakpoint stops the debuggee with the entry stop reason, so the breakpoint layers are not
// checked and the callback reports no hit breakpoint IDs.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackReportsEntryBreakpoint)
{
    GetStub().entryCheckResult = S_OK;
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = false;

    ASSERT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_OK);

    EXPECT_TRUE(atEntry);
    EXPECT_TRUE(hitBreakpointIds.empty());
    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit"});
    EXPECT_EQ(GetStub().entryCheckRequests, (std::vector<ICorDebugBreakpoint *>{&breakpoint}));
}

// A hit of the entry breakpoint stops the debuggee even when Just My Code does not consider the active frame user
// code, so the Just My Code check does not ignore the entry breakpoint.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackReportsEntryBreakpointInNonUserCode)
{
    GetStub().entryCheckResult = S_OK;
    m_function.jmcStatus = FALSE;
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = false;

    ASSERT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_OK);

    EXPECT_TRUE(atEntry);
    EXPECT_TRUE(hitBreakpointIds.empty());
    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit"});
}

// The entry breakpoint check reports a success code other than S_OK, so the facade does not treat the break as a hit
// of the entry breakpoint, and checks the hit breakpoint against the source breakpoints layer.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackChecksBreakpointWhenEntryCheckReportsOtherSuccessCode)
{
    GetStub().entryCheckResult = S_IGNORE;
    GetStub().sourceCheckResult = S_OK;
    GetStub().sourceHitBreakpointIds = {testBreakpointId};
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = true;

    ASSERT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_OK);

    EXPECT_FALSE(atEntry);
    EXPECT_EQ(hitBreakpointIds, (std::vector<uint32_t>{testBreakpointId}));
    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit", "source_breakpoints.check_breakpoint_hit"});
}

// A breakpoint in code that Just My Code does not consider user code is ignored, so the debuggee continues without a
// stop event, and the breakpoint layers are not checked.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackIgnoresBreakpointInNonUserCode)
{
    m_function.jmcStatus = FALSE;
    GetStub().sourceCheckResult = S_OK;
    GetStub().sourceHitBreakpointIds = {testBreakpointId};
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = true;

    EXPECT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_IGNORE);

    EXPECT_FALSE(atEntry);
    EXPECT_TRUE(hitBreakpointIds.empty());
    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit"});
}

// A breakpoint in code that Just My Code considers user code is checked against the source breakpoints layer, so a hit
// of the source breakpoint stops the debuggee.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackStopsAtBreakpointInUserCode)
{
    GetStub().sourceCheckResult = S_OK;
    GetStub().sourceHitBreakpointIds = {testBreakpointId};
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = false;

    ASSERT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_OK);

    EXPECT_FALSE(atEntry);
    EXPECT_EQ(hitBreakpointIds, (std::vector<uint32_t>{testBreakpointId}));
    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit", "source_breakpoints.check_breakpoint_hit"});
}

// A breakpoint of a thread without an active frame (a thread that runs native code) cannot be checked against Just My
// Code, so the source breakpoints layer is checked.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackChecksBreakpointOfThreadWithoutActiveFrame)
{
    m_thread.pActiveFrame = nullptr;
    GetStub().sourceCheckResult = S_OK;
    GetStub().sourceHitBreakpointIds = {testBreakpointId};
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = false;

    ASSERT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_OK);

    EXPECT_EQ(hitBreakpointIds, (std::vector<uint32_t>{testBreakpointId}));
    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit", "source_breakpoints.check_breakpoint_hit"});
}

// A failed lookup of the active frame of the thread does not ignore the breakpoint, so the source breakpoints layer is
// checked.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackChecksBreakpointWhenActiveFrameLookupFails)
{
    m_thread.getActiveFrameResult = E_FAIL;
    GetStub().sourceCheckResult = S_OK;
    GetStub().sourceHitBreakpointIds = {testBreakpointId};
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = false;

    ASSERT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_OK);

    EXPECT_EQ(hitBreakpointIds, (std::vector<uint32_t>{testBreakpointId}));
    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit", "source_breakpoints.check_breakpoint_hit"});
}

// A failed lookup of the function of the active frame does not ignore the breakpoint, so the source breakpoints layer
// is checked.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackChecksBreakpointWhenFunctionLookupFails)
{
    m_frame.getFunctionResult = E_FAIL;
    GetStub().sourceCheckResult = S_OK;
    GetStub().sourceHitBreakpointIds = {testBreakpointId};
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = false;

    ASSERT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_OK);

    EXPECT_EQ(hitBreakpointIds, (std::vector<uint32_t>{testBreakpointId}));
    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit", "source_breakpoints.check_breakpoint_hit"});
}

// A function without the Just My Code interface (a native or a dynamic method) cannot be checked against Just My Code,
// so the source breakpoints layer is checked.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackChecksBreakpointWithoutJustMyCodeInterface)
{
    m_function.supportsFunction2 = false;
    GetStub().sourceCheckResult = S_OK;
    GetStub().sourceHitBreakpointIds = {testBreakpointId};
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = false;

    ASSERT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_OK);

    EXPECT_EQ(hitBreakpointIds, (std::vector<uint32_t>{testBreakpointId}));
    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit", "source_breakpoints.check_breakpoint_hit"});
}

// A failed lookup of the Just My Code status of the function does not ignore the breakpoint, so the source breakpoints
// layer is checked.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackChecksBreakpointWhenJustMyCodeStatusLookupFails)
{
    m_function.getJMCStatusResult = E_FAIL;
    GetStub().sourceCheckResult = S_OK;
    GetStub().sourceHitBreakpointIds = {testBreakpointId};
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = false;

    ASSERT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_OK);

    EXPECT_EQ(hitBreakpointIds, (std::vector<uint32_t>{testBreakpointId}));
    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit", "source_breakpoints.check_breakpoint_hit"});
}

// A hit of a source breakpoint reports the IDs of the hit source breakpoints, and the function breakpoints layer is not
// checked.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackReportsSourceBreakpointHit)
{
    GetStub().sourceCheckResult = S_OK;
    GetStub().sourceHitBreakpointIds = {testBreakpointId, otherBreakpointId};
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = false;

    ASSERT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_OK);

    EXPECT_FALSE(atEntry);
    EXPECT_EQ(hitBreakpointIds, (std::vector<uint32_t>{testBreakpointId, otherBreakpointId}));
    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit", "source_breakpoints.check_breakpoint_hit"});
    ASSERT_EQ(GetStub().sourceCheckRequests.size(), 1U);
    EXPECT_EQ(GetStub().sourceCheckRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().sourceCheckRequests.at(0).pBreakpoint, &breakpoint);
    EXPECT_TRUE(GetStub().functionCheckRequests.empty());
}

// A break of a code point without a source breakpoint is checked against the function breakpoints layer, so a hit of
// the function breakpoint stops the debuggee.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackReportsFunctionBreakpointHit)
{
    GetStub().functionCheckResult = S_OK;
    GetStub().functionHitBreakpointIds = {testBreakpointId};
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = false;

    ASSERT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_OK);

    EXPECT_FALSE(atEntry);
    EXPECT_EQ(hitBreakpointIds, (std::vector<uint32_t>{testBreakpointId}));
    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit", "source_breakpoints.check_breakpoint_hit",
                   "function_breakpoints.check_breakpoint_hit"});
    ASSERT_EQ(GetStub().sourceCheckRequests.size(), 1U);
    EXPECT_EQ(GetStub().sourceCheckRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().sourceCheckRequests.at(0).pBreakpoint, &breakpoint);
    ASSERT_EQ(GetStub().functionCheckRequests.size(), 1U);
    EXPECT_EQ(GetStub().functionCheckRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().functionCheckRequests.at(0).pBreakpoint, &breakpoint);
}

// A break of a code point without a breakpoint of any breakpoint layer continues the execution without a stop event.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackIgnoresUnknownBreakpoint)
{
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = true;

    EXPECT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_IGNORE);

    EXPECT_FALSE(atEntry);
    EXPECT_TRUE(hitBreakpointIds.empty());
    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit", "source_breakpoints.check_breakpoint_hit",
                   "function_breakpoints.check_breakpoint_hit"});
}

// A failed source breakpoint check does not prevent the function breakpoints check, so the debuggee stops at a hit of
// a function breakpoint.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackChecksFunctionBreakpointsAfterFailedSourceCheck)
{
    GetStub().sourceCheckResult = E_FAIL;
    GetStub().functionCheckResult = S_OK;
    GetStub().functionHitBreakpointIds = {testBreakpointId};
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = false;

    ASSERT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_OK);

    EXPECT_EQ(hitBreakpointIds, (std::vector<uint32_t>{testBreakpointId}));
    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit", "source_breakpoints.check_breakpoint_hit",
                   "function_breakpoints.check_breakpoint_hit"});
}

// A break of a code point whose source and function breakpoint checks fail continues the execution without a stop
// event.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackIgnoresBreakpointWhenBreakpointChecksFail)
{
    GetStub().sourceCheckResult = E_FAIL;
    GetStub().functionCheckResult = E_FAIL;
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = false;

    EXPECT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_IGNORE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit", "source_breakpoints.check_breakpoint_hit",
                   "function_breakpoints.check_breakpoint_hit"});
}

// A failed entry breakpoint check does not prevent the Just My Code check and the breakpoint checks, so the debuggee
// stops at a hit of a breakpoint.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackChecksBreakpointAfterFailedEntryCheck)
{
    GetStub().entryCheckResult = E_FAIL;
    GetStub().sourceCheckResult = S_OK;
    GetStub().sourceHitBreakpointIds = {testBreakpointId};
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = false;

    ASSERT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_OK);

    EXPECT_FALSE(atEntry);
    EXPECT_EQ(hitBreakpointIds, (std::vector<uint32_t>{testBreakpointId}));
    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit", "source_breakpoints.check_breakpoint_hit"});
}

// A failed entry breakpoint check still ignores a breakpoint in non-user code.
TEST_F(BreakpointsFacadeTest, BreakpointCallbackIgnoresNonUserCodeAfterFailedEntryCheck)
{
    GetStub().entryCheckResult = E_FAIL;
    m_function.jmcStatus = FALSE;
    FakeBreakpoint breakpoint;
    std::vector<uint32_t> hitBreakpointIds;
    bool atEntry = false;

    EXPECT_EQ(BreakAt(&breakpoint, hitBreakpointIds, atEntry), S_IGNORE);

    ExpectCallLog({"entry_breakpoint.check_breakpoint_hit"});
}

// -----------------------------------------------------------------------------
// Breakpoint deactivation
// -----------------------------------------------------------------------------

// Disabling the breakpoints deactivates every breakpoint of every application domain of the process and releases the
// references that the enumerations added.
TEST_F(BreakpointsFacadeTest, DisableAllDeactivatesBreakpointsOfEveryDomain)
{
    FakeAppDomain firstDomain;
    FakeAppDomain secondDomain;
    FakeBreakpoint firstBreakpoint;
    FakeBreakpoint secondBreakpoint;
    FakeBreakpoint thirdBreakpoint;
    firstDomain.breakpoints = {&firstBreakpoint, &secondBreakpoint};
    secondDomain.breakpoints = {&thirdBreakpoint};
    FakeProcess process;
    process.domains = {&firstDomain, &secondDomain};

    ASSERT_EQ(Breakpoints::DisableAll(&process), S_OK);

    EXPECT_EQ(firstBreakpoint.activationStates, (std::vector<BOOL>{FALSE}));
    EXPECT_EQ(secondBreakpoint.activationStates, (std::vector<BOOL>{FALSE}));
    EXPECT_EQ(thirdBreakpoint.activationStates, (std::vector<BOOL>{FALSE}));

    // The facade releases the references that the enumerations added, which keeps the objects of the tests alive.
    EXPECT_EQ(process.appDomainEnum.m_refCount, 1U);
    EXPECT_EQ(firstDomain.m_refCount, 1U);
    EXPECT_EQ(secondDomain.m_refCount, 1U);
    EXPECT_EQ(firstDomain.breakpointEnum.m_refCount, 1U);
    EXPECT_EQ(secondDomain.breakpointEnum.m_refCount, 1U);
    EXPECT_EQ(firstBreakpoint.m_refCount, 1U);
    EXPECT_EQ(secondBreakpoint.m_refCount, 1U);
    EXPECT_EQ(thirdBreakpoint.m_refCount, 1U);
}

// Disabling the breakpoints of a process without application domains reports success.
TEST_F(BreakpointsFacadeTest, DisableAllWithoutDomainsSucceeds)
{
    FakeProcess process;

    EXPECT_EQ(Breakpoints::DisableAll(&process), S_OK);
    EXPECT_EQ(process.appDomainEnum.nextCalls, 1U);
}

// A failed application domain enumeration fails the request, so the facade does not visit the domains of the process.
TEST_F(BreakpointsFacadeTest, DisableAllReportsFailedDomainEnumeration)
{
    FakeAppDomain domain;
    FakeBreakpoint breakpoint;
    domain.breakpoints = {&breakpoint};
    FakeProcess process;
    process.domains = {&domain};
    process.enumerateAppDomainsResult = E_FAIL;

    EXPECT_EQ(Breakpoints::DisableAll(&process), E_FAIL);

    EXPECT_EQ(process.appDomainEnum.nextCalls, 0U);
    EXPECT_TRUE(breakpoint.activationStates.empty());
}

// A failed application domain enumeration stops the enumeration, so the domains of the process are not visited and the
// request reports success.
TEST_F(BreakpointsFacadeTest, DisableAllStopsDomainEnumerationOnFailure)
{
    FakeAppDomain domain;
    FakeBreakpoint breakpoint;
    domain.breakpoints = {&breakpoint};
    FakeProcess process;
    process.domains = {&domain};
    process.appDomainEnum.nextResult = E_FAIL;

    ASSERT_EQ(Breakpoints::DisableAll(&process), S_OK);

    EXPECT_EQ(process.appDomainEnum.nextCalls, 1U);
    EXPECT_TRUE(breakpoint.activationStates.empty());
}

// An exhausted application domain enumeration that reports success without a domain stops the enumeration, so the
// domains of the process are not visited and the request reports success.
TEST_F(BreakpointsFacadeTest, DisableAllStopsDomainEnumerationWithoutDomain)
{
    FakeProcess process;
    process.appDomainEnum.exhaustedResult = S_OK;

    EXPECT_EQ(Breakpoints::DisableAll(&process), S_OK);
    EXPECT_EQ(process.appDomainEnum.nextCalls, 1U);
}

// A domain whose breakpoint enumeration fails is skipped, so the breakpoints of the other domains are still disabled.
TEST_F(BreakpointsFacadeTest, DisableAllSkipsDomainWithFailedBreakpointEnumeration)
{
    FakeAppDomain failedDomain;
    failedDomain.enumerateBreakpointsResult = E_FAIL;
    FakeAppDomain domain;
    FakeBreakpoint breakpoint;
    domain.breakpoints = {&breakpoint};
    FakeProcess process;
    process.domains = {&failedDomain, &domain};

    ASSERT_EQ(Breakpoints::DisableAll(&process), S_OK);

    EXPECT_EQ(failedDomain.breakpointEnum.nextCalls, 0U);
    EXPECT_EQ(breakpoint.activationStates, (std::vector<BOOL>{FALSE}));
}

// A failed breakpoint enumeration stops the enumeration of the domain, so the breakpoints of the other domains are
// still disabled.
TEST_F(BreakpointsFacadeTest, DisableAllStopsBreakpointEnumerationOnFailure)
{
    FakeAppDomain firstDomain;
    FakeBreakpoint firstBreakpoint;
    firstDomain.breakpoints = {&firstBreakpoint};
    firstDomain.breakpointEnum.nextResult = E_FAIL;
    FakeAppDomain secondDomain;
    FakeBreakpoint secondBreakpoint;
    secondDomain.breakpoints = {&secondBreakpoint};
    FakeProcess process;
    process.domains = {&firstDomain, &secondDomain};

    ASSERT_EQ(Breakpoints::DisableAll(&process), S_OK);

    EXPECT_EQ(firstDomain.breakpointEnum.nextCalls, 1U);
    EXPECT_TRUE(firstBreakpoint.activationStates.empty());
    EXPECT_EQ(secondBreakpoint.activationStates, (std::vector<BOOL>{FALSE}));
}

// An exhausted breakpoint enumeration that reports success without a breakpoint stops the enumeration, so the domain
// has no breakpoint to disable and the request reports success.
TEST_F(BreakpointsFacadeTest, DisableAllStopsBreakpointEnumerationWithoutBreakpoint)
{
    FakeAppDomain domain;
    domain.breakpointEnum.exhaustedResult = S_OK;
    FakeProcess process;
    process.domains = {&domain};

    EXPECT_EQ(Breakpoints::DisableAll(&process), S_OK);
    EXPECT_EQ(domain.breakpointEnum.nextCalls, 1U);
}

// A breakpoint that fails to deactivate does not prevent the deactivation of the other breakpoints.
TEST_F(BreakpointsFacadeTest, DisableAllIgnoresFailedBreakpointDeactivation)
{
    FakeAppDomain domain;
    FakeBreakpoint failedBreakpoint;
    failedBreakpoint.activateResult = E_FAIL;
    FakeBreakpoint breakpoint;
    domain.breakpoints = {&failedBreakpoint, &breakpoint};
    FakeProcess process;
    process.domains = {&domain};

    ASSERT_EQ(Breakpoints::DisableAll(&process), S_OK);

    EXPECT_EQ(failedBreakpoint.activationStates, (std::vector<BOOL>{FALSE}));
    EXPECT_EQ(breakpoint.activationStates, (std::vector<BOOL>{FALSE}));
}

} // unnamed namespace
