// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Break stop events of the debuggee (src/debugger/breakpoints/breakpoint_break.cpp): the code point of the last stop
// of the debug session, the Just My Code check of a break and the duplicate stop detection of Debugger.Break().
//
// The break breakpoint layer reads the active frame of the thread that reported the stop through the managed debugging
// API, which the doubles of breakpoint_break_test_util.h serve, resolves the thread ID through the threads layer,
// which the callbacks queue test stub doubles (see callbacksqueue_test_stub.cpp), and compares the sequence points of
// the code points through the real debug info layer, which is driven by the doubles of debuginfo_test_stub.h.
//
// The break callback reports S_IGNORE when the break must be ignored (a duplicate stop event or a break outside of
// user code), so the caller continues the debuggee without a stop event, and S_OK when the debugger reports the break
// as a stop event.
//
// The break breakpoint layer keeps the code point of the last stop in a process-wide state, so the fixture clears the
// state before and after every test, and the doubles of the debuggee start in their default state for every test.

#include "config/config.h"
#include "debugger/breakpoints/breakpoint_break.h"
#include "debuginfo/debuginfo.h"
#include "unit-tests/debugger/breakpoints/breakpoint_break_test_util.h"
#include "unit-tests/debuginfo/debuginfo_test_stub.h"
#include "utils/hresult.h"
#include <cstdint>
#include <deque>
#include <gtest/gtest.h>
#include <utility>
#include <vector>

namespace
{

namespace BreakBreakpoint = DNCDbg::BreakBreakpoint;
namespace Config = DNCDbg::Config;
namespace DebugInfo = DNCDbg::DebugInfo;
namespace PDB = DNCDbg::PDB;

using DNCDbg::S_IGNORE;
using DNCDbg::ThreadId;

using BreakpointBreakTestUtil::FakeFrame;
using BreakpointBreakTestUtil::FakeFunction;
using BreakpointBreakTestUtil::FakeModule;
using BreakpointBreakTestUtil::FakeThread;
using DebugInfoTestUtil::DebugInfoStub;
using DebugInfoTestUtil::StubSourceFile;

// The thread ID and the module addresses of the tests.
constexpr DWORD testThreadId = 100;
constexpr DWORD otherThreadId = 200;
constexpr CORDB_ADDRESS testModAddress = DebugInfoTestUtil::firstModAddress;
constexpr CORDB_ADDRESS otherModAddress = DebugInfoTestUtil::secondModAddress;

// The method tokens of the methods under test.
constexpr mdMethodDef firstMethodToken = static_cast<mdMethodDef>(TokenFromRid(1, mdtMethodDef));
constexpr mdMethodDef secondMethodToken = static_cast<mdMethodDef>(TokenFromRid(2, mdtMethodDef));

// The IL offsets of the code points of the tests: the code point of the last stop of the debug session and the code
// point of the break event of Debugger.Break(), which are different IL offsets of the same source line.
constexpr uint32_t stopIlOffset = 7;
constexpr uint32_t breakIlOffset = 9;

// The PDB of the tests, its source file and the checksum of the source file.
constexpr const char *pTestPdbPath = "/pdbs/test.pdb";
constexpr const char *pSourceFilePath = "/src/Program.cs";
constexpr const char *pSourceFileAlgorithm = "SHA256";
constexpr const char *pSourceFileChecksum = "AABBCCDD";

// The sequence point of the code points of the tests: the break event of Debugger.Break() is in the sequence point of
// the code point of the last stop, the same way as the step stop event and the break event of Debugger.Break() are on
// the same source line.
constexpr int32_t sequencePointStartLine = 10;
constexpr int32_t sequencePointStartColumn = 5;
constexpr int32_t sequencePointEndLine = 10;
constexpr int32_t sequencePointEndColumn = 30;
constexpr uint32_t sequencePointIlOffset = stopIlOffset;
constexpr uint32_t sequencePointSourceFileIndex = 0;

// -----------------------------------------------------------------------------
// Helpers
// -----------------------------------------------------------------------------

// Returns the state of the doubles of the debug info layer and of the PDB reader, which serve the sequence points of
// the code points of the tests.
[[nodiscard]] DebugInfoStub &GetDebugInfoStub()
{
    return DebugInfoTestUtil::GetStub();
}

// Builds the sequence point of the code points of the tests.
[[nodiscard]] PDB::SequencePoint MakeSequencePoint()
{
    PDB::SequencePoint sequencePoint;
    sequencePoint.startLine = sequencePointStartLine;
    sequencePoint.startColumn = sequencePointStartColumn;
    sequencePoint.endLine = sequencePointEndLine;
    sequencePoint.endColumn = sequencePointEndColumn;
    sequencePoint.ilOffset = sequencePointIlOffset;
    sequencePoint.sourceFileIndex = sequencePointSourceFileIndex;
    return sequencePoint;
}

// The fixture of the break breakpoint tests. The break breakpoint layer, the debug info layer and the stub state are
// global, so every test starts and ends with that state cleared.
class BreakBreakpointTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetDebugInfoStub() = DebugInfoStub{};
        Config::Initialize({});
        DebugInfo::Initialize();
        BreakBreakpoint::Cleanup();

        m_module.baseAddress = testModAddress;
        m_thread.threadId = testThreadId;
    }

    void TearDown() override
    {
        BreakBreakpoint::Cleanup();
        // The loaded symbols own the PDB handles that the debug info stub created, so the symbols are released
        // before the stub drops the PDB images.
        DebugInfo::Cleanup();
        GetDebugInfoStub() = DebugInfoStub{};
        Config::Initialize({});
    }

  public:

    // Loads the symbols of the module at `modAddress`, so the debug info layer resolves the sequence points of the
    // code points of the module through the PDB reader double.
    void AddModuleSymbols(CORDB_ADDRESS modAddress = testModAddress)
    {
        DebugInfoTestUtil::AddLoadedModule(
            pTestPdbPath, {StubSourceFile{pSourceFilePath, pSourceFileAlgorithm, pSourceFileChecksum}}, modAddress);
    }

    // Registers the sequence point that the PDB reader double reports for the code point of `methodToken` at
    // `ilOffset`.
    void SetSequencePoint(mdMethodDef methodToken, uint32_t ilOffset, const PDB::SequencePoint &sequencePoint)
    {
        GetDebugInfoStub().sequencePoints[std::make_pair(methodToken, ilOffset)] =
            DebugInfoStub::PdbSequencePoint{S_OK, sequencePoint};
    }

    // Registers the code point of `methodToken` at `ilOffset` as a code point whose sequence point lookup fails with
    // `result`.
    void SetSequencePointFailure(mdMethodDef methodToken, uint32_t ilOffset, HRESULT result)
    {
        GetDebugInfoStub().sequencePoints[std::make_pair(methodToken, ilOffset)] =
            DebugInfoStub::PdbSequencePoint{result, PDB::SequencePoint{}};
    }

    // Registers the sequence point of the tests for the stop and the break code point of the method, so a break at
    // the break code point is a duplicate stop event of the stop code point unless the break callback stops before
    // the sequence point comparison.
    void AddSequencePoints(mdMethodDef methodToken = firstMethodToken)
    {
        SetSequencePoint(methodToken, stopIlOffset, MakeSequencePoint());
        SetSequencePoint(methodToken, breakIlOffset, MakeSequencePoint());
    }

    // Sets the active frame of the thread to the frame of the code point of `methodToken` at `ilOffset` and returns
    // the frame. The function of the frame reports the module of the tests, so the break breakpoint layer resolves the
    // module of the code point through the module double.
    FakeFrame &SetActiveFrame(mdMethodDef methodToken, uint32_t ilOffset)
    {
        m_functions.emplace_back();
        FakeFunction &function = m_functions.back();
        function.pModule = &m_module;

        m_frames.emplace_back();
        FakeFrame &frame = m_frames.back();
        frame.pFunction = &function;
        frame.functionToken = methodToken;
        frame.ilOffset = ilOffset;

        m_thread.pActiveFrame = &frame;
        return frame;
    }

    // Reports the stop of the thread at the code point of `methodToken` at `ilOffset` as the last stop of the debug
    // session, the way the debugger does it on a stop event.
    void StopAt(mdMethodDef methodToken, uint32_t ilOffset)
    {
        SetActiveFrame(methodToken, ilOffset);
        BreakBreakpoint::SetLastStoppedIlOffset(&m_thread);
    }

    // Reports the break event of the thread at the code point of `methodToken` at `ilOffset`, which follows the last
    // stop of `lastStoppedThreadId`, and returns the result of the break callback.
    [[nodiscard]] HRESULT BreakAt(mdMethodDef methodToken, uint32_t ilOffset,
                                  ThreadId lastStoppedThreadId = ThreadId{testThreadId})
    {
        SetActiveFrame(methodToken, ilOffset);
        return BreakBreakpoint::ManagedCallbackBreak(&m_thread, lastStoppedThreadId);
    }

    // Checks that a break of the break code point, whose sequence point the PDB reader double reports as
    // `breakSequencePoint`, is not a duplicate stop event of the stop code point: the break callback compares the
    // sequence points and reports the break.
    void ExpectBreakAtOtherSequencePoint(const PDB::SequencePoint &breakSequencePoint)
    {
        AddModuleSymbols();
        AddSequencePoints();
        StopAt(firstMethodToken, stopIlOffset);
        SetSequencePoint(firstMethodToken, breakIlOffset, breakSequencePoint);

        EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
        EXPECT_EQ(GetSequencePointRequests().size(), 2U);
    }

    // Returns the code points that the PDB reader double reported the sequence points for, in request order.
    [[nodiscard]] const std::vector<DebugInfoStub::MethodRequest> &GetSequencePointRequests() const
    {
        return GetDebugInfoStub().getSequencePointRequests;
    }

    // The thread and the module of the debuggee that the tests report the stop and the break events for.
    FakeThread m_thread;
    FakeModule m_module;

    // The functions and the frames of the code points of the tests. The containers are std::deque, because the tests
    // keep pointers to the objects while more objects are added.
    std::deque<FakeFunction> m_functions;
    std::deque<FakeFrame> m_frames;
};

// -----------------------------------------------------------------------------
// Last stop code point
// -----------------------------------------------------------------------------

// A stop reports the module, the method and the IL offset of its code point as the last stop of the debug session,
// so the break callback compares the code point of the last stop with the code point of the break.
TEST_F(BreakBreakpointTest, StopStoresCodePointOfActiveFrame)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_IGNORE);

    const std::vector<DebugInfoStub::MethodRequest> &requests = GetSequencePointRequests();
    ASSERT_EQ(requests.size(), 2U);
    EXPECT_EQ(requests.at(0).methodToken, firstMethodToken);
    EXPECT_EQ(requests.at(0).ilOffset, stopIlOffset);
    EXPECT_EQ(requests.at(1).methodToken, firstMethodToken);
    EXPECT_EQ(requests.at(1).ilOffset, breakIlOffset);
}

// A stop replaces the method of the code point of the previous stop of the debug session, so the break callback
// compares the sequence points of the code point of the new stop only.
TEST_F(BreakBreakpointTest, StopReplacesMethodOfCodePoint)
{
    AddModuleSymbols();
    AddSequencePoints();
    AddSequencePoints(secondMethodToken);
    StopAt(firstMethodToken, stopIlOffset);
    StopAt(secondMethodToken, stopIlOffset);

    EXPECT_EQ(BreakAt(secondMethodToken, breakIlOffset), S_IGNORE);

    const std::vector<DebugInfoStub::MethodRequest> &requests = GetSequencePointRequests();
    ASSERT_EQ(requests.size(), 2U);
    EXPECT_EQ(requests.at(0).methodToken, secondMethodToken);
    EXPECT_EQ(requests.at(0).ilOffset, stopIlOffset);
    EXPECT_EQ(requests.at(1).methodToken, secondMethodToken);
    EXPECT_EQ(requests.at(1).ilOffset, breakIlOffset);
}

// A stop replaces the module of the code point of the previous stop of the debug session, so the break callback
// compares the sequence points of the code point of the new stop only.
TEST_F(BreakBreakpointTest, StopReplacesModuleOfCodePoint)
{
    AddModuleSymbols(testModAddress);
    AddModuleSymbols(otherModAddress);
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    m_module.baseAddress = otherModAddress;
    StopAt(firstMethodToken, stopIlOffset);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_IGNORE);
    EXPECT_EQ(GetSequencePointRequests().size(), 2U);
}

// A stop of an unknown thread (a null thread) has no code point, so the stop clears the code point of the previous
// stop.
TEST_F(BreakBreakpointTest, StopWithoutThreadClearsCodePoint)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    BreakBreakpoint::SetLastStoppedIlOffset(nullptr);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A stop of a thread without an active frame (a thread that runs native code) has no code point, so the stop clears
// the code point of the previous stop.
TEST_F(BreakBreakpointTest, StopWithoutActiveFrameClearsCodePoint)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    m_thread.pActiveFrame = nullptr;
    BreakBreakpoint::SetLastStoppedIlOffset(&m_thread);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A stop of a thread whose active frame cannot be looked up has no code point, so the stop clears the code point of
// the previous stop.
TEST_F(BreakBreakpointTest, StopWithFailedActiveFrameLookupClearsCodePoint)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    m_thread.getActiveFrameResult = E_FAIL;
    BreakBreakpoint::SetLastStoppedIlOffset(&m_thread);
    m_thread.getActiveFrameResult = S_OK;

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A stop of a frame whose function cannot be looked up has no code point, so the stop clears the code point of the
// previous stop.
TEST_F(BreakBreakpointTest, StopWithFailedFunctionLookupClearsCodePoint)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    FakeFrame &frame = SetActiveFrame(firstMethodToken, stopIlOffset);
    frame.getFunctionResult = E_FAIL;
    BreakBreakpoint::SetLastStoppedIlOffset(&m_thread);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A stop in a frame without the IL frame interface (a native frame) has no IL offset, so the stop clears the code
// point of the previous stop.
TEST_F(BreakBreakpointTest, StopInFrameWithoutIlOffsetClearsCodePoint)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    FakeFrame &frame = SetActiveFrame(firstMethodToken, stopIlOffset);
    frame.supportsILFrame = false;
    BreakBreakpoint::SetLastStoppedIlOffset(&m_thread);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A stop of a frame whose IL offset cannot be looked up has no code point, so the stop clears the code point of the
// previous stop.
TEST_F(BreakBreakpointTest, StopWithFailedInstructionPointerLookupClearsCodePoint)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    FakeFrame &frame = SetActiveFrame(firstMethodToken, stopIlOffset);
    frame.getIpResult = E_FAIL;
    BreakBreakpoint::SetLastStoppedIlOffset(&m_thread);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A stop of a frame whose IL offset maps to an unmapped address has no code point, so the stop clears the code point
// of the previous stop.
TEST_F(BreakBreakpointTest, StopWithUnmappedInstructionPointerClearsCodePoint)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    FakeFrame &frame = SetActiveFrame(firstMethodToken, stopIlOffset);
    frame.mappingResult = MAPPING_UNMAPPED_ADDRESS;
    BreakBreakpoint::SetLastStoppedIlOffset(&m_thread);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A stop of a frame whose IL offset maps to a prolog has a code point (an unmapped address and no mapping info are
// the only results without a code point), so the break at the same IL offset is the duplicate stop event of the same
// code point.
TEST_F(BreakBreakpointTest, StopWithPrologInstructionPointerStoresCodePoint)
{
    AddModuleSymbols();
    AddSequencePoints();

    FakeFrame &frame = SetActiveFrame(firstMethodToken, stopIlOffset);
    frame.mappingResult = MAPPING_PROLOG;
    BreakBreakpoint::SetLastStoppedIlOffset(&m_thread);

    EXPECT_EQ(BreakAt(firstMethodToken, stopIlOffset), S_IGNORE);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A stop of a frame whose IL offset has no mapping info has no code point, so the stop clears the code point of the
// previous stop.
TEST_F(BreakBreakpointTest, StopWithoutMappingInfoClearsCodePoint)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    FakeFrame &frame = SetActiveFrame(firstMethodToken, stopIlOffset);
    frame.mappingResult = MAPPING_NO_INFO;
    BreakBreakpoint::SetLastStoppedIlOffset(&m_thread);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A stop of a frame whose method token cannot be looked up has no code point, so the stop clears the code point of
// the previous stop.
TEST_F(BreakBreakpointTest, StopWithFailedMethodTokenLookupClearsCodePoint)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    FakeFrame &frame = SetActiveFrame(firstMethodToken, stopIlOffset);
    frame.getFunctionTokenResult = E_FAIL;
    BreakBreakpoint::SetLastStoppedIlOffset(&m_thread);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A stop of a frame whose module cannot be looked up has no code point, so the stop clears the code point of the
// previous stop.
TEST_F(BreakBreakpointTest, StopWithFailedModuleLookupClearsCodePoint)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    FakeFrame &frame = SetActiveFrame(firstMethodToken, stopIlOffset);
    frame.pFunction->getModuleResult = E_FAIL;
    BreakBreakpoint::SetLastStoppedIlOffset(&m_thread);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A stop of a frame whose module address cannot be looked up has no code point, so the stop clears the code point of
// the previous stop.
TEST_F(BreakBreakpointTest, StopWithFailedModuleAddressLookupClearsCodePoint)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    m_module.getBaseAddressResult = E_FAIL;
    BreakBreakpoint::SetLastStoppedIlOffset(&m_thread);
    m_module.getBaseAddressResult = S_OK;

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A stop of a frame without a method token has no code point, so the stop clears the code point of the previous stop.
TEST_F(BreakBreakpointTest, StopWithoutMethodTokenClearsCodePoint)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    SetActiveFrame(mdMethodDefNil, stopIlOffset);
    BreakBreakpoint::SetLastStoppedIlOffset(&m_thread);

    EXPECT_EQ(BreakAt(mdMethodDefNil, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A stop in a module without a base address has no code point, so the stop clears the code point of the previous
// stop.
TEST_F(BreakBreakpointTest, StopWithoutModuleAddressClearsCodePoint)
{
    m_module.baseAddress = 0;
    StopAt(firstMethodToken, stopIlOffset);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// -----------------------------------------------------------------------------
// Cleanup
// -----------------------------------------------------------------------------

// Cleanup() drops the code point of the last stop, so a new debug session starts without a stop and a break of the
// new session is reported.
TEST_F(BreakBreakpointTest, CleanupClearsCodePoint)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    BreakBreakpoint::Cleanup();

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// -----------------------------------------------------------------------------
// Break callback
// -----------------------------------------------------------------------------

// A break of an unknown thread (a null thread) has no stop event to compare with, so the debugger reports the break.
TEST_F(BreakBreakpointTest, BreakOfNullThreadStops)
{
    EXPECT_EQ(BreakBreakpoint::ManagedCallbackBreak(nullptr, ThreadId{testThreadId}), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break of a thread without an active frame has no code point, so the debugger reports the break.
TEST_F(BreakBreakpointTest, BreakWithoutActiveFrameStops)
{
    EXPECT_EQ(BreakBreakpoint::ManagedCallbackBreak(&m_thread, ThreadId{testThreadId}), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break of a thread whose active frame cannot be looked up reports the failure of the managed debugging API, so
// the caller of the callback stops the debuggee instead of ignoring the break.
TEST_F(BreakBreakpointTest, BreakWithFailedActiveFrameLookupReportsFailure)
{
    m_thread.getActiveFrameResult = E_FAIL;

    EXPECT_EQ(BreakBreakpoint::ManagedCallbackBreak(&m_thread, ThreadId{testThreadId}), E_FAIL);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break of a frame whose function cannot be looked up reports the failure of the managed debugging API, so the
// caller of the callback stops the debuggee instead of ignoring the break.
TEST_F(BreakBreakpointTest, BreakWithFailedFunctionLookupReportsFailure)
{
    FakeFrame &frame = SetActiveFrame(firstMethodToken, stopIlOffset);
    frame.getFunctionResult = E_FAIL;

    EXPECT_EQ(BreakBreakpoint::ManagedCallbackBreak(&m_thread, ThreadId{testThreadId}), E_FAIL);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break of a function without the Just My Code interface reports the missing interface, so the caller of the
// callback stops the debuggee instead of ignoring the break.
TEST_F(BreakBreakpointTest, BreakWithoutJustMyCodeInterfaceReportsFailure)
{
    FakeFrame &frame = SetActiveFrame(firstMethodToken, stopIlOffset);
    frame.pFunction->supportsFunction2 = false;

    EXPECT_EQ(BreakBreakpoint::ManagedCallbackBreak(&m_thread, ThreadId{testThreadId}), E_NOINTERFACE);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break of a method whose Just My Code status cannot be read reports the failure of the managed debugging API, so
// the caller of the callback stops the debuggee instead of ignoring the break.
TEST_F(BreakBreakpointTest, BreakWithFailedJustMyCodeStatusReportsFailure)
{
    FakeFrame &frame = SetActiveFrame(firstMethodToken, stopIlOffset);
    frame.pFunction->getJMCStatusResult = E_FAIL;

    EXPECT_EQ(BreakBreakpoint::ManagedCallbackBreak(&m_thread, ThreadId{testThreadId}), E_FAIL);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break outside of user code (a method without a loaded PDB) is ignored, so the debugger continues the debuggee
// without a stop event, the same way as a breakpoint in non-user code.
TEST_F(BreakBreakpointTest, BreakInNonUserCodeIsIgnored)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    FakeFrame &frame = SetActiveFrame(firstMethodToken, breakIlOffset);
    frame.pFunction->jmcStatus = FALSE;

    EXPECT_EQ(BreakBreakpoint::ManagedCallbackBreak(&m_thread, ThreadId{testThreadId}), S_IGNORE);
    // The break of non-user code is ignored before the thread and the code point of the break are checked.
    EXPECT_EQ(m_thread.getIdCalls, 0U);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break of a thread that is not the last stopped thread of the debug session is not a duplicate stop event, so the
// debugger reports the break without the sequence point lookup.
TEST_F(BreakBreakpointTest, BreakOfAnotherThreadStops)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset, ThreadId{otherThreadId}), S_OK);
    EXPECT_EQ(m_thread.getIdCalls, 1U);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A debug session without a last stopped thread (all threads) has no thread to compare the break with, so the
// debugger reports the break without the sequence point lookup.
TEST_F(BreakBreakpointTest, BreakWithoutLastStoppedThreadStops)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset, ThreadId::AllThreads), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break of a thread whose ID cannot be read has no thread to compare with the last stopped thread, so the debugger
// reports the break without the sequence point lookup.
TEST_F(BreakBreakpointTest, BreakOfThreadWithoutIdStops)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    m_thread.getIdResult = E_FAIL;

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_EQ(m_thread.getIdCalls, 1U);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break of a debug session without a stop has no code point of a last stop to compare with, so the debugger
// reports the break without the sequence point lookup.
TEST_F(BreakBreakpointTest, BreakWithoutStopStops)
{
    AddModuleSymbols();
    AddSequencePoints();

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break in a frame without the IL frame interface (a native frame) has no IL offset, so the debugger reports the
// break without the sequence point lookup.
TEST_F(BreakBreakpointTest, BreakInFrameWithoutIlOffsetStops)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    FakeFrame &frame = SetActiveFrame(firstMethodToken, breakIlOffset);
    frame.supportsILFrame = false;

    EXPECT_EQ(BreakBreakpoint::ManagedCallbackBreak(&m_thread, ThreadId{testThreadId}), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break of a frame whose IL offset cannot be looked up has no code point, so the debugger reports the break without
// the sequence point lookup.
TEST_F(BreakBreakpointTest, BreakWithFailedInstructionPointerLookupStops)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    FakeFrame &frame = SetActiveFrame(firstMethodToken, breakIlOffset);
    frame.getIpResult = E_FAIL;

    EXPECT_EQ(BreakBreakpoint::ManagedCallbackBreak(&m_thread, ThreadId{testThreadId}), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break of a frame whose IL offset maps to an unmapped address has no code point, so the debugger reports the break
// without the sequence point lookup.
TEST_F(BreakBreakpointTest, BreakWithUnmappedInstructionPointerStops)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    FakeFrame &frame = SetActiveFrame(firstMethodToken, breakIlOffset);
    frame.mappingResult = MAPPING_UNMAPPED_ADDRESS;

    EXPECT_EQ(BreakBreakpoint::ManagedCallbackBreak(&m_thread, ThreadId{testThreadId}), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break of a frame whose IL offset has no mapping info has no code point, so the debugger reports the break without
// the sequence point lookup.
TEST_F(BreakBreakpointTest, BreakWithoutMappingInfoStops)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    FakeFrame &frame = SetActiveFrame(firstMethodToken, breakIlOffset);
    frame.mappingResult = MAPPING_NO_INFO;

    EXPECT_EQ(BreakBreakpoint::ManagedCallbackBreak(&m_thread, ThreadId{testThreadId}), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break of a frame whose method token cannot be looked up has no code point, so the debugger reports the break
// without the sequence point lookup.
TEST_F(BreakBreakpointTest, BreakWithFailedMethodTokenLookupStops)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    FakeFrame &frame = SetActiveFrame(firstMethodToken, breakIlOffset);
    frame.getFunctionTokenResult = E_FAIL;

    EXPECT_EQ(BreakBreakpoint::ManagedCallbackBreak(&m_thread, ThreadId{testThreadId}), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break of a frame whose module cannot be looked up has no code point, so the debugger reports the break without
// the sequence point lookup.
TEST_F(BreakBreakpointTest, BreakWithFailedModuleLookupStops)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    FakeFrame &frame = SetActiveFrame(firstMethodToken, breakIlOffset);
    frame.pFunction->getModuleResult = E_FAIL;

    EXPECT_EQ(BreakBreakpoint::ManagedCallbackBreak(&m_thread, ThreadId{testThreadId}), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break of a frame whose module address cannot be looked up has no code point, so the debugger reports the break
// without the sequence point lookup.
TEST_F(BreakBreakpointTest, BreakWithFailedModuleAddressLookupStops)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    m_module.getBaseAddressResult = E_FAIL;

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// -----------------------------------------------------------------------------
// Duplicate stop detection
// -----------------------------------------------------------------------------

// A break at the same IL offset of the same method as the last stop is the duplicate stop event of the same code
// point, so the debugger ignores the break without the sequence point lookup.
TEST_F(BreakBreakpointTest, BreakAtSameIlOffsetIsIgnored)
{
    StopAt(firstMethodToken, stopIlOffset);

    EXPECT_EQ(BreakAt(firstMethodToken, stopIlOffset), S_IGNORE);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// The stop event of a step, a breakpoint or an exception and the break event of Debugger.Break() have different IL
// offsets of the same source line, so the break callback compares the sequence points and ignores the duplicate
// break. The sequence point of the last stop is requested first, the sequence point of the break second.
TEST_F(BreakBreakpointTest, BreakAtSameSequencePointIsIgnored)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_IGNORE);

    const std::vector<DebugInfoStub::MethodRequest> &requests = GetSequencePointRequests();
    ASSERT_EQ(requests.size(), 2U);
    EXPECT_EQ(requests.at(0).methodToken, firstMethodToken);
    EXPECT_EQ(requests.at(0).ilOffset, stopIlOffset);
    EXPECT_EQ(requests.at(1).methodToken, firstMethodToken);
    EXPECT_EQ(requests.at(1).ilOffset, breakIlOffset);
}

// A break in another method of the module is another code point, so the debugger reports the break without the
// sequence point lookup.
TEST_F(BreakBreakpointTest, BreakAtOtherMethodStops)
{
    AddModuleSymbols();
    AddSequencePoints();
    AddSequencePoints(secondMethodToken);
    StopAt(firstMethodToken, stopIlOffset);

    EXPECT_EQ(BreakAt(secondMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break at the same IL offset of another method is another code point, so the debugger reports the break without
// the sequence point lookup: an IL offset is compared with the IL offset of the last stop only within the same
// method.
TEST_F(BreakBreakpointTest, BreakAtSameIlOffsetOfOtherMethodStops)
{
    AddModuleSymbols();
    AddSequencePoints();
    AddSequencePoints(secondMethodToken);
    StopAt(firstMethodToken, stopIlOffset);

    EXPECT_EQ(BreakAt(secondMethodToken, stopIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break in another module is another code point, so the debugger reports the break without the sequence point
// lookup.
TEST_F(BreakBreakpointTest, BreakAtOtherModuleStops)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    m_module.baseAddress = otherModAddress;

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break at the same IL offset in another module is another code point, so the debugger reports the break without
// the sequence point lookup: an IL offset is compared with the IL offset of the last stop only within the same
// module.
TEST_F(BreakBreakpointTest, BreakAtSameIlOffsetOfOtherModuleStops)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);

    m_module.baseAddress = otherModAddress;

    EXPECT_EQ(BreakAt(firstMethodToken, stopIlOffset), S_OK);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

// A break in another sequence point of the same method is not a duplicate stop event, so the debugger reports the
// break. Only the start line of the sequence point of the break differs from the sequence point of the last stop.
TEST_F(BreakBreakpointTest, BreakAtOtherStartLineStops)
{
    PDB::SequencePoint breakSequencePoint = MakeSequencePoint();
    breakSequencePoint.startLine = sequencePointStartLine + 1;
    ExpectBreakAtOtherSequencePoint(breakSequencePoint);
}

// A break in another sequence point of the same method is not a duplicate stop event, so the debugger reports the
// break. Only the start column of the sequence point of the break differs from the sequence point of the last stop.
TEST_F(BreakBreakpointTest, BreakAtOtherStartColumnStops)
{
    PDB::SequencePoint breakSequencePoint = MakeSequencePoint();
    breakSequencePoint.startColumn = sequencePointStartColumn + 1;
    ExpectBreakAtOtherSequencePoint(breakSequencePoint);
}

// A break in another sequence point of the same method is not a duplicate stop event, so the debugger reports the
// break. Only the end line of the sequence point of the break differs from the sequence point of the last stop.
TEST_F(BreakBreakpointTest, BreakAtOtherEndLineStops)
{
    PDB::SequencePoint breakSequencePoint = MakeSequencePoint();
    breakSequencePoint.endLine = sequencePointEndLine + 1;
    ExpectBreakAtOtherSequencePoint(breakSequencePoint);
}

// A break in another sequence point of the same method is not a duplicate stop event, so the debugger reports the
// break. Only the end column of the sequence point of the break differs from the sequence point of the last stop.
TEST_F(BreakBreakpointTest, BreakAtOtherEndColumnStops)
{
    PDB::SequencePoint breakSequencePoint = MakeSequencePoint();
    breakSequencePoint.endColumn = sequencePointEndColumn + 1;
    ExpectBreakAtOtherSequencePoint(breakSequencePoint);
}

// A break in another sequence point of the same method is not a duplicate stop event, so the debugger reports the
// break. Only the IL offset of the sequence point of the break differs from the sequence point of the last stop.
TEST_F(BreakBreakpointTest, BreakAtOtherSequencePointIlOffsetStops)
{
    PDB::SequencePoint breakSequencePoint = MakeSequencePoint();
    breakSequencePoint.ilOffset = breakIlOffset;
    ExpectBreakAtOtherSequencePoint(breakSequencePoint);
}

// A break in a sequence point of another source file is not a duplicate stop event, so the debugger reports the
// break. Only the source file of the sequence point of the break differs from the sequence point of the last stop.
TEST_F(BreakBreakpointTest, BreakInOtherSourceFileStops)
{
    PDB::SequencePoint breakSequencePoint = MakeSequencePoint();
    breakSequencePoint.sourceFileIndex = sequencePointSourceFileIndex + 1U;
    ExpectBreakAtOtherSequencePoint(breakSequencePoint);
}

// A break whose sequence point of the last stop cannot be looked up reports the failure of the PDB reader instead of
// deciding that the break is a duplicate stop event, so the caller of the callback stops the debuggee.
TEST_F(BreakBreakpointTest, BreakWithFailedStopSequencePointLookupReportsFailure)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);
    SetSequencePointFailure(firstMethodToken, stopIlOffset, E_FAIL);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), E_FAIL);

    const std::vector<DebugInfoStub::MethodRequest> &requests = GetSequencePointRequests();
    ASSERT_EQ(requests.size(), 1U);
    EXPECT_EQ(requests.at(0).methodToken, firstMethodToken);
    EXPECT_EQ(requests.at(0).ilOffset, stopIlOffset);
}

// A break whose sequence point cannot be looked up reports the failure of the PDB reader instead of deciding that the
// break is a duplicate stop event, so the caller of the callback stops the debuggee.
TEST_F(BreakBreakpointTest, BreakWithFailedSequencePointLookupReportsFailure)
{
    AddModuleSymbols();
    AddSequencePoints();
    StopAt(firstMethodToken, stopIlOffset);
    SetSequencePointFailure(firstMethodToken, breakIlOffset, E_FAIL);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), E_FAIL);
    EXPECT_EQ(GetSequencePointRequests().size(), 2U);
}

// A break of a module without loaded symbols fails the sequence point lookup of the debug info layer, so the caller
// of the callback stops the debuggee.
TEST_F(BreakBreakpointTest, BreakWithoutModuleSymbolsReportsFailure)
{
    StopAt(firstMethodToken, stopIlOffset);

    EXPECT_EQ(BreakAt(firstMethodToken, breakIlOffset), E_FAIL);
    EXPECT_TRUE(GetSequencePointRequests().empty());
}

} // unnamed namespace
