// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Source breakpoints (src/debugger/breakpoints/breakpoints_source.cpp): the registry of the source breakpoints
// provided by the protocol, the resolution of the source locations of the breakpoints in the loaded modules, the
// report of a hit of a resolved breakpoint, the expansion of the logpoint messages and the reset of the resolved
// breakpoints of a session.
//
// The source breakpoints layer keeps the protocol-provided breakpoints in a process-wide state, so the fixture resets
// the layer before and after every test, and the doubles of the layers that the layer under test calls start in
// their default state (see breakpoints_source_test_stub.cpp). A test describes the compiled modules and the source
// files through the doubles (see breakpoints_source_test_util.h), and the layer under test reads the requests that it
// made to the doubles. The DAP events that the layer emits are written to the protocol stream by the real protocol
// layer, which the tests capture.

#include "config/config.h"
#include "debugger/breakpoints/breakpoints_source.h"
#include "debuginfo/pdb.h"
#include "unit-tests/debugger/breakpoints/breakpoints_source_test_util.h"
#include "unit-tests/protocol/protocol_test_util.h"
#include "utils/hresult.h"
#include <cstdint>
#include <gtest/gtest.h>
#include <initializer_list>
#include <json/json.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

namespace SourceBreakpoints = DNCDbg::SourceBreakpoints;

using BreakpointsSourceTestUtil::FakeFrame;
using BreakpointsSourceTestUtil::FakeFunction;
using BreakpointsSourceTestUtil::FakeFunctionBreakpoint;
using BreakpointsSourceTestUtil::FakeModule;
using BreakpointsSourceTestUtil::FakeThread;
using BreakpointsSourceTestUtil::GetStub;
using BreakpointsSourceTestUtil::SourceBreakpointsStub;
using DNCDbg::Breakpoint;
using DNCDbg::HitCondition;
using DNCDbg::HitConditionOp;
using DNCDbg::S_SKIP;
using DNCDbg::Source;
using DNCDbg::SourceBreakpoint;
using DNCDbg::PDB::GlobalFileIndex;
using nlohmann::json;
using ProtocolTestUtil::ParseMessages;
using ProtocolTestUtil::ProtocolMessage;
using ProtocolTestUtil::StdoutCapture;

// The addresses of the modules of the tests and the native addresses of the code points of the tests.
constexpr CORDB_ADDRESS testModuleAddress = 0x10000000;
constexpr CORDB_ADDRESS otherModuleAddress = 0x20000000;
constexpr CORDB_ADDRESS testNativeAddress = 0x7FF000001000;
constexpr CORDB_ADDRESS otherNativeAddress = 0x7FF000002000;

// The source files of the tests.
constexpr const char *pSourcePath = "/src/Program.cs";
constexpr const char *pOtherSourcePath = "/src/Other.cs";

// The document indices, the source reference and the checksum of the source file of the tests.
constexpr uint32_t testFileIndex = 1;
constexpr uint32_t otherFileIndex = 2;
constexpr int32_t testSourceReference = 42;
constexpr const char *pAlgorithm = "SHA256";
constexpr const char *pChecksum = "AABBCC";

// The source lines and the columns of the tests.
constexpr int32_t testLine = 10;
constexpr int32_t testColumn = 5;
constexpr int32_t otherLine = 20;
constexpr int32_t otherColumn = 7;
constexpr int32_t testEndLine = 11;
constexpr int32_t testEndColumn = 3;

// The method tokens and the IL offsets of the code points of the tests.
constexpr mdMethodDef testMethodToken = 0x06000001;
constexpr mdMethodDef otherMethodToken = 0x06000002;
constexpr uint32_t firstIlOffset = 5;
constexpr uint32_t otherIlOffset = 9;

// The messages that the layer reports for a breakpoint without an active location.
constexpr const char *pPendingMessage = "The breakpoint is pending and will be resolved when debugging starts.";
constexpr const char *pNoSymbolsMessage =
    "The breakpoint will not currently be hit. No symbols have been loaded for this document.";
constexpr const char *pResetMessage = "Breakpoint reset at module unload.";

// The names that the layer reports for the placeholders of a logpoint message that the debugger cannot resolve.
constexpr const char *pUnknownMethodName = "[Unnamed managed method in optimized code]";
constexpr const char *pUnknownCallerName = "[Unknown Frame]";
constexpr const char *pUnknownStackName = "[Unknown Stack]";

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

// A resolved location of a module of the tests: the code point of the method `methodToken` at `ilOffset`, with the
// sequence point of `line` and `column`. An end position of zero reports a sequence point of a single position.
SourceBreakpointsStub::ResolvedLocation MakeLocation(FakeModule *pModule, mdMethodDef methodToken, uint32_t ilOffset,
                                                     int32_t line, int32_t column, int32_t endLine = 0,
                                                     int32_t endColumn = 0)
{
    SourceBreakpointsStub::ResolvedLocation location;
    location.pModule = pModule;
    location.methodToken = methodToken;
    location.ilOffset = ilOffset;
    location.startLine = line;
    location.startColumn = column;
    location.endLine = (endLine != 0) ? endLine : line;
    location.endColumn = (endColumn != 0) ? endColumn : column;
    return location;
}

// The fixture of the source breakpoints tests. The layer under test and the doubles are shared by the tests, so
// every test starts and ends with that state reset.
class SourceBreakpointsTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = SourceBreakpointsStub{};
        // The layer keeps the protocol-provided breakpoints in a process-wide state, so the fixture resets the layer
        // between the tests.
        SourceBreakpoints::Initialize();

        m_module.baseAddress = testModuleAddress;
        m_otherModule.baseAddress = otherModuleAddress;

        // The protocol stream capture requires the normal (non-server) mode, and the numbering options change the
        // lines and the columns of the emitted breakpoints, so every test starts from the documented defaults.
        DNCDbg::Config::SetServerMode(false);
        DNCDbg::Config::SetLinesStartAt1(true);
        DNCDbg::Config::SetColumnsStartAt1(true);

        // The capture is started last, so the output of the initialization of the layer does not mix with the
        // messages emitted by the test.
        m_capture.Start();
    }

    void TearDown() override
    {
        static_cast<void>(m_capture.Stop());
        SourceBreakpoints::Initialize();
        GetStub() = SourceBreakpointsStub{};
        DNCDbg::Config::SetLinesStartAt1(true);
        DNCDbg::Config::SetColumnsStartAt1(true);
    }

  public:

    // -------------------------------------------------------------------------
    // Compiled modules and source files of the tests
    // -------------------------------------------------------------------------

    // Reports the locations as the resolution of the source line `line`:column of the source file `sourcePath`, with
    // `globalFileIndex` as the document index of the file. A failed result forces the resolution to fail, and a
    // source line without a resolution has no locations, the way a source line that the PDB of the module does not
    // cover cannot be resolved.
    void SetResolution(const std::string &sourcePath, int32_t line, int32_t column,
                       const GlobalFileIndex &globalFileIndex,
                       const std::vector<SourceBreakpointsStub::ResolvedLocation> &locations, HRESULT result = S_OK)
    {
        SourceBreakpointsStub::SourceResolution resolution;
        resolution.result = result;
        resolution.globalFileIndex = globalFileIndex;
        resolution.locations = locations;
        GetStub().resolutions[{sourcePath, line, column}] = std::move(resolution);
    }

    // Reports the code point of the module as the only location that the debug info layer resolves for the source
    // line `line` of the source file of the tests.
    void SetResolution(const GlobalFileIndex &globalFileIndex, FakeModule *pModule, mdMethodDef methodToken,
                       uint32_t ilOffset, int32_t line)
    {
        SetResolution(pSourcePath, line, 0, globalFileIndex, {MakeLocation(pModule, methodToken, ilOffset, line, 0)});
    }

    // Reports the path, the checksum algorithm and the checksum of the source file that the debug info layer reports
    // for the document index `globalFileIndex`.
    void SetSourceFile(const GlobalFileIndex &globalFileIndex, const std::string &sourceFilePath,
                       const std::string &algorithm = {}, const std::string &checksum = {})
    {
        SourceBreakpointsStub::SourceFileEntry entry;
        entry.globalFileIndex = globalFileIndex;
        entry.sourceFilePath = sourceFilePath;
        entry.algorithm = algorithm;
        entry.checksum = checksum;
        GetStub().sourceFiles.push_back(std::move(entry));
    }

    // Reports `sourceReference` as the source reference of the document index `globalFileIndex`, the way the source
    // reference layer reports an embedded source. An empty `sourceFilePath` keeps the path of the caller.
    void SetSourceReference(const GlobalFileIndex &globalFileIndex, int32_t sourceReference,
                            const std::string &sourceFilePath = {})
    {
        SourceBreakpointsStub::SourceReferenceEntry entry;
        entry.globalFileIndex = globalFileIndex;
        entry.sourceReference = sourceReference;
        entry.sourceFilePath = sourceFilePath;
        GetStub().sourceReferenceEntries.push_back(std::move(entry));
    }

    // Reports the method as non-user code, the way Just My Code reports a method that the debugger does not stop at.
    void SetSkipped(FakeModule *pModule, mdMethodDef methodToken)
    {
        GetStub().skipResults[{pModule, methodToken}] = S_SKIP;
    }

    // Forces the activation of the resolved locations to fail after the given number of locations were activated, in
    // the order the layer activates them.
    void SetActivationFailure(size_t succeededCount, HRESULT result = E_FAIL)
    {
        GetStub().activateResults.assign(succeededCount, S_OK);
        GetStub().activateResults.push_back(result);
    }

    // Sets the result and the error text of the condition evaluation, the way the breakpoint helpers report the
    // result of a condition of a breakpoint.
    void SetConditionResult(const std::string &condition, HRESULT result, const std::string &output = {})
    {
        GetStub().conditionResults[condition] = SourceBreakpointsStub::ConditionResult{result, output};
    }

    // Reports whether the hit condition is met for the hit count, the way the breakpoint helpers report the result of
    // a hit condition of a breakpoint.
    void SetHitConditionEnabled(uint32_t hitCount, bool enabled)
    {
        GetStub().hitConditionEnabled[hitCount] = enabled;
    }

    // Reports the display method name that the layer reads for the $FUNCTION and the $CALLER tokens of a logpoint
    // message.
    void SetDisplayMethodName(ICorDebugFrame *pFrame, const std::string &displayMethodName)
    {
        GetStub().displayMethodNames[pFrame] = displayMethodName;
    }

    // Reports the name of the thread that the layer reads for the $TNAME token of a logpoint message.
    void SetThreadName(ICorDebugThread *pThread, const std::string &threadName)
    {
        GetStub().threadNames[pThread] = threadName;
    }

    // Reports the call stack that the layer reads for the $CALLSTACK token of a logpoint message.
    void SetStackFrames(ICorDebugThread *pThread, std::vector<std::string> frameNames, HRESULT result = S_OK)
    {
        SourceBreakpointsStub::StackFrames stackFrames;
        stackFrames.result = result;
        stackFrames.frameNames = std::move(frameNames);
        GetStub().stackFrames[pThread] = std::move(stackFrames);
    }

    // Reports the text of the evaluated expression of a logpoint message, so a test checks the output text of the
    // logpoint instead of the expression parts.
    void SetEvaluatedValue(const std::string &expression, const std::string &value)
    {
        GetStub().evaluatedValues[expression] = value;
    }

    // -------------------------------------------------------------------------
    // Requests of the layer under test
    // -------------------------------------------------------------------------

    // Sets the source breakpoints of the source file `source` and returns the result of the layer. The breakpoints
    // that the layer reports for the request are appended to `breakpoints`.
    [[nodiscard]] HRESULT SetSourceBreakpoints(bool haveProcess, const Source &source,
                                               const std::vector<SourceBreakpoint> &sourceBreakpoints,
                                               std::vector<Breakpoint> &breakpoints)
    {
        return SourceBreakpoints::SetSourceBreakpoints(haveProcess, source, sourceBreakpoints, breakpoints, m_idSource);
    }

    // Sets the source breakpoints of the source file of the tests and returns the result of the layer. The
    // breakpoints that the layer reports for the request are appended to `breakpoints`.
    [[nodiscard]] HRESULT SetSourceBreakpoints(bool haveProcess, const std::vector<SourceBreakpoint> &sourceBreakpoints,
                                               std::vector<Breakpoint> &breakpoints)
    {
        return SetSourceBreakpoints(haveProcess, Source(pSourcePath, 0), sourceBreakpoints, breakpoints);
    }

    // Sets the single source breakpoint of the source file of the tests and returns the breakpoint that the layer
    // reports for the request.
    Breakpoint SetSourceBreakpoint(bool haveProcess, const SourceBreakpoint &sourceBreakpoint)
    {
        std::vector<Breakpoint> breakpoints;
        EXPECT_EQ(SetSourceBreakpoints(haveProcess, {sourceBreakpoint}, breakpoints), S_OK);
        EXPECT_EQ(breakpoints.size(), 1U) << breakpoints.size() << " breakpoint(s) reported";
        return breakpoints.empty() ? Breakpoint{} : breakpoints.front();
    }

    // -------------------------------------------------------------------------
    // Hit of the code point of the tests
    // -------------------------------------------------------------------------

    // Reports a hit of the code point of the method `methodDef` of the module `pModule` at `ilOffset` and returns
    // the result of the layer. The IDs of the hit breakpoints are appended to `hitBreakpointIds`.
    [[nodiscard]] HRESULT CheckBreakpointHit(FakeModule *pModule, mdMethodDef methodDef, uint32_t ilOffset,
                                             std::vector<uint32_t> &hitBreakpointIds)
    {
        m_hitFunction.pModule = pModule;
        m_hitFunction.methodDef = methodDef;
        m_hitBreakpoint.pFunction = &m_hitFunction;
        m_hitBreakpoint.ilOffset = ilOffset;
        return SourceBreakpoints::CheckBreakpointHit(&m_thread, &m_hitBreakpoint, hitBreakpointIds);
    }

    // Reports the sequence point of the source line `line`:column of the source file `globalFileIndex` as the
    // sequence point of the active frame of the thread of the tests, and makes the frame the active frame of the
    // thread.
    void SetHitSequencePoint(const GlobalFileIndex &globalFileIndex, int32_t line, int32_t column = 0)
    {
        SourceBreakpointsStub::FrameSequencePoint frameSequencePoint;
        frameSequencePoint.globalFileIndex = globalFileIndex;
        frameSequencePoint.sequencePoint.startLine = line;
        frameSequencePoint.sequencePoint.startColumn = column;
        frameSequencePoint.sequencePoint.endLine = line;
        frameSequencePoint.sequencePoint.endColumn = column;
        GetStub().sequencePoints[&m_frame] = frameSequencePoint;
        m_thread.pActiveFrame = &m_frame;
    }

    // Reports the sequence point of the source line of the tests as the sequence point of the active frame of the
    // thread of the tests.
    void SetHitSequencePoint()
    {
        SetHitSequencePoint(m_fileIndex, testLine, 0);
    }

    // Reports the display method name of the active frame of the hit, which the $FUNCTION and the $CALLER tokens of
    // a logpoint message expand to.
    void SetHitDisplayMethodName(const std::string &displayMethodName)
    {
        SetDisplayMethodName(&m_frame, displayMethodName);
    }

    // Reports the caller frame of the active frame of the hit, which the $CALLER token of a logpoint message names.
    void SetHitCallerFrame(const std::string &displayMethodName)
    {
        m_frame.pCaller = &m_callerFrame;
        SetDisplayMethodName(&m_callerFrame, displayMethodName);
    }

    // Reports `nativeAddress` as the native address of the code point of the hit method at `ilOffset`.
    void SetHitNativeAddress(uint32_t ilOffset, CORDB_ADDRESS nativeAddress)
    {
        GetStub().nativeAddresses[{&m_hitFunction, ilOffset}] =
            SourceBreakpointsStub::NativeAddress{S_OK, nativeAddress};
    }

    // Reports the name of the thread of the hit, which the $TNAME token of a logpoint message expands to.
    void SetHitThreadName(const std::string &threadName)
    {
        SetThreadName(&m_thread, threadName);
    }

    // Reports the call stack of the thread of the hit, which the $CALLSTACK token of a logpoint message expands to.
    void SetHitStackFrames(std::vector<std::string> frameNames, HRESULT result = S_OK)
    {
        SetStackFrames(&m_thread, std::move(frameNames), result);
    }

    // -------------------------------------------------------------------------
    // Protocol stream of the test
    // -------------------------------------------------------------------------

    // Returns the text that the debugger wrote to the protocol stream since the previous call. The capture is
    // restarted for the next messages.
    [[nodiscard]] std::string TakeStreamText()
    {
        const std::string text = m_capture.Stop();
        m_capture.Start();
        return text;
    }

    // Returns the messages that the debugger wrote to the protocol stream since the previous call.
    [[nodiscard]] std::vector<ProtocolMessage> TakeMessages()
    {
        return ParseMessages(TakeStreamText());
    }

    // Checks that the debugger wrote no message to the protocol stream since the previous call.
    void ExpectNoMessages()
    {
        const std::vector<ProtocolMessage> messages = TakeMessages();
        EXPECT_TRUE(messages.empty()) << messages.size() << " message(s) written";
    }

    // Checks that the debugger wrote exactly the given events to the protocol stream since the previous call and
    // returns the bodies of the events, in the order the events were written.
    [[nodiscard]] std::vector<json> TakeEventBodies(std::initializer_list<std::string_view> eventNames)
    {
        const std::vector<ProtocolMessage> messages = TakeMessages();
        EXPECT_EQ(messages.size(), eventNames.size()) << messages.size() << " event(s) written";
        std::vector<json> bodies;
        if (messages.size() != eventNames.size())
        {
            return bodies;
        }

        size_t eventIndex = 0;
        for (const std::string_view eventName : eventNames)
        {
            const json &message = messages.at(eventIndex).message;
            EXPECT_EQ(message.value("type", std::string()), "event");
            EXPECT_EQ(message.value("event", std::string()), eventName);
            bodies.push_back(message.value("body", json::object()));
            ++eventIndex;
        }

        return bodies;
    }

    // Checks that the debugger wrote exactly one event with the name `eventName` to the protocol stream since the
    // previous call and returns the body of the event.
    [[nodiscard]] json TakeEventBody(std::string_view eventName)
    {
        const std::vector<json> bodies = TakeEventBodies({eventName});
        return bodies.empty() ? json::object() : bodies.front();
    }

    // -------------------------------------------------------------------------
    // Fake debuggee and doubles
    // -------------------------------------------------------------------------

    // The modules of the debuggee.
    FakeModule m_module;
    FakeModule m_otherModule;

    // The document indices of the source files of the modules of the debuggee.
    GlobalFileIndex m_fileIndex{testModuleAddress, testFileIndex};
    GlobalFileIndex m_otherFileIndex{otherModuleAddress, otherFileIndex};

    // The function and the breakpoint of the hit code point of the tests, the thread that reports the hit and the
    // active frame of the thread with the frame that called it.
    FakeFunction m_hitFunction;
    FakeFunctionBreakpoint m_hitBreakpoint;
    FakeThread m_thread;
    FakeFrame m_frame;
    FakeFrame m_callerFrame;

    // The source of the breakpoint IDs of the tests.
    BreakpointIdSource m_idSource;

    // The capture of the protocol stream, so the tests check the events that the debugger emitted.
    StdoutCapture m_capture;
};

// -----------------------------------------------------------------------------
// Source breakpoint registry
// -----------------------------------------------------------------------------

// A source breakpoint of the protocol is reported with an ID and the state of the resolution. Without a process, the
// source line cannot be resolved in a loaded module, so the breakpoint is reported as pending and the layer asks
// neither the debug info layer nor the breakpoint helpers for anything.
TEST_F(SourceBreakpointsTest, ReportsPendingBreakpointWithoutProcess)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);

    const Breakpoint breakpoint = SetSourceBreakpoint(false, SourceBreakpoint(testLine, 0));

    EXPECT_EQ(breakpoint.id, 1U);
    EXPECT_FALSE(breakpoint.verified);
    EXPECT_EQ(breakpoint.message, pPendingMessage);
    EXPECT_EQ(breakpoint.source.path, pSourcePath);
    EXPECT_EQ(breakpoint.source.name, "Program.cs");
    EXPECT_EQ(breakpoint.line, testLine);
    EXPECT_EQ(breakpoint.endLine, testLine);
    EXPECT_TRUE(GetStub().resolveRequests.empty());
    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// A source breakpoint resolves its source line in the loaded modules, and the resolved location is activated at the
// code point that the debug info layer reports for the line. The response of the request reports the resolved
// source file and the sequence point, so the layer emits no breakpoint event.
TEST_F(SourceBreakpointsTest, ReportsVerifiedBreakpointWithProcess)
{
    SetSourceFile(m_fileIndex, pSourcePath, pAlgorithm, pChecksum);
    SetSourceReference(m_fileIndex, testSourceReference);
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);

    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));

    EXPECT_EQ(breakpoint.id, 1U);
    EXPECT_TRUE(breakpoint.verified);
    EXPECT_TRUE(breakpoint.message.empty());
    EXPECT_EQ(breakpoint.source.path, pSourcePath);
    EXPECT_EQ(breakpoint.source.sourceReference, testSourceReference);
    ASSERT_EQ(breakpoint.source.checksums.size(), 1U);
    EXPECT_EQ(breakpoint.source.checksums.at(0).algorithm, pAlgorithm);
    EXPECT_EQ(breakpoint.source.checksums.at(0).checksum, pChecksum);
    EXPECT_EQ(breakpoint.line, testLine);
    EXPECT_EQ(breakpoint.endLine, testLine);
    ASSERT_EQ(GetStub().resolveRequests.size(), 1U);
    const SourceBreakpointsStub::ResolveRequest &resolveRequest = GetStub().resolveRequests.at(0);
    EXPECT_EQ(resolveRequest.modAddress, 0U);
    EXPECT_EQ(resolveRequest.sourcePath, pSourcePath);
    EXPECT_EQ(resolveRequest.line, testLine);
    EXPECT_EQ(resolveRequest.column, 0);
    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    const SourceBreakpointsStub::ActivationRequest &activateRequest = GetStub().activateRequests.at(0);
    EXPECT_EQ(activateRequest.modAddress, testModuleAddress);
    EXPECT_EQ(activateRequest.methodToken, static_cast<uint32_t>(testMethodToken));
    EXPECT_EQ(activateRequest.ilOffset, firstIlOffset);
    EXPECT_EQ(activateRequest.pModule, &m_module);
    ExpectNoMessages();
}

// The resolved breakpoint reports the sequence point of the resolved location, which is the sequence point of the
// code that the debugger stops at, so the client shows the location that the breakpoint was moved to.
TEST_F(SourceBreakpointsTest, ReportsResolvedSequencePoint)
{
    SetResolution(
        pSourcePath, testLine, testColumn, m_fileIndex,
        {MakeLocation(&m_module, testMethodToken, firstIlOffset, testLine, testColumn, testEndLine, testEndColumn)});

    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(testLine, testColumn));

    EXPECT_TRUE(breakpoint.verified);
    EXPECT_EQ(breakpoint.line, testLine);
    EXPECT_EQ(breakpoint.column, testColumn);
    EXPECT_EQ(breakpoint.endLine, testEndLine);
    EXPECT_EQ(breakpoint.endColumn, testEndColumn);
}

// A source breakpoint reports the checksum of the source file only when the debug info layer reports both the
// algorithm and the checksum of the file.
TEST_F(SourceBreakpointsTest, DoesNotReportIncompleteChecksum)
{
    SetSourceFile(m_fileIndex, pSourcePath, pAlgorithm);
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);

    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));

    EXPECT_TRUE(breakpoint.verified);
    EXPECT_TRUE(breakpoint.source.checksums.empty());
}

// The checksum of the source that the request carries is a part of the identity of the source file, so the layer
// passes it to the debug info layer together with the path of the source.
TEST_F(SourceBreakpointsTest, PassesSourceChecksumToResolution)
{
    Source source(pSourcePath, 0);
    source.checksums.emplace_back(pAlgorithm, pChecksum);
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetSourceBreakpoints(true, source, {SourceBreakpoint(testLine, 0)}, breakpoints), S_OK);

    ASSERT_EQ(GetStub().resolveRequests.size(), 1U);
    const SourceBreakpointsStub::ResolveRequest &resolveRequest = GetStub().resolveRequests.at(0);
    ASSERT_EQ(resolveRequest.checksums.size(), 1U);
    EXPECT_EQ(resolveRequest.checksums.at(0).algorithm, pAlgorithm);
    EXPECT_EQ(resolveRequest.checksums.at(0).checksum, pChecksum);
}

// A source line without loaded symbols stays unverified, and the layer emits no breakpoint event, since nothing
// changed for the client.
TEST_F(SourceBreakpointsTest, ReportsUnverifiedBreakpointWithoutSymbols)
{
    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));

    EXPECT_EQ(breakpoint.id, 1U);
    EXPECT_FALSE(breakpoint.verified);
    EXPECT_EQ(breakpoint.message, pNoSymbolsMessage);
    ASSERT_EQ(GetStub().resolveRequests.size(), 1U);
    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// A source line that the debug info layer resolves into no location stays unverified, since there is no code to
// stop at.
TEST_F(SourceBreakpointsTest, ReportsUnverifiedBreakpointWithoutResolvedLocations)
{
    SetResolution(pSourcePath, testLine, 0, m_fileIndex, {});

    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));

    EXPECT_FALSE(breakpoint.verified);
    EXPECT_EQ(breakpoint.message, pNoSymbolsMessage);
    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// A source file without a path cannot be resolved, so the layer asks the debug info layer for nothing and reports
// the breakpoint as unverified.
TEST_F(SourceBreakpointsTest, DoesNotResolveEmptySourcePath)
{
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetSourceBreakpoints(true, Source("", 0), {SourceBreakpoint(testLine, 0)}, breakpoints), S_OK);

    ASSERT_EQ(breakpoints.size(), 1U);
    EXPECT_FALSE(breakpoints.at(0).verified);
    EXPECT_EQ(breakpoints.at(0).message, pNoSymbolsMessage);
    EXPECT_TRUE(GetStub().resolveRequests.empty());
}

// A source breakpoint without a line cannot be resolved, so the layer asks the debug info layer for nothing and
// reports the breakpoint as unverified.
TEST_F(SourceBreakpointsTest, DoesNotResolveBreakpointWithoutLine)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);

    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(0, 0));

    EXPECT_FALSE(breakpoint.verified);
    EXPECT_EQ(breakpoint.message, pNoSymbolsMessage);
    EXPECT_TRUE(GetStub().resolveRequests.empty());
    ExpectNoMessages();
}

// A resolved location that the runtime fails to activate leaves the breakpoint unverified, so the client is not told
// that the debugger stops at a location that is not active.
TEST_F(SourceBreakpointsTest, ReportsUnverifiedBreakpointWhenActivationFails)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetActivationFailure(0);

    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));

    EXPECT_FALSE(breakpoint.verified);
    EXPECT_EQ(breakpoint.message, pNoSymbolsMessage);
    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    EXPECT_TRUE(GetStub().deactivateRequests.empty());
    ExpectNoMessages();
}

// A source line can resolve into several code points, for example a line in a constructor that the compiler adds to
// every class constructor. When the activation of a later code point fails, the code points activated before the
// failure are deactivated together with the breakpoint, so the breakpoint stays unverified.
TEST_F(SourceBreakpointsTest, ReportsUnverifiedBreakpointWhenLaterActivationFails)
{
    SetResolution(pSourcePath, testLine, 0, m_fileIndex,
                  {MakeLocation(&m_module, testMethodToken, firstIlOffset, testLine, 0),
                   MakeLocation(&m_module, otherMethodToken, otherIlOffset, testLine, 0)});
    SetActivationFailure(1);

    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));

    EXPECT_FALSE(breakpoint.verified);
    EXPECT_EQ(breakpoint.message, pNoSymbolsMessage);
    ASSERT_EQ(GetStub().activateRequests.size(), 2U);
    ASSERT_EQ(GetStub().deactivateRequests.size(), 1U);
    ExpectNoMessages();
}

// A resolved location whose method the breakpoint helpers fail to check fails the activation of the breakpoint, so
// the breakpoint stays unverified and no location is activated.
TEST_F(SourceBreakpointsTest, ReportsUnverifiedBreakpointWhenSkipFails)
{
    SetResolution(pSourcePath, testLine, 0, m_fileIndex,
                  {MakeLocation(&m_module, testMethodToken, firstIlOffset, testLine, 0),
                   MakeLocation(&m_module, otherMethodToken, otherIlOffset, testLine, 0)});
    GetStub().skipResults[{&m_module, testMethodToken}] = E_FAIL;

    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));

    EXPECT_FALSE(breakpoint.verified);
    EXPECT_EQ(breakpoint.message, pNoSymbolsMessage);
    ASSERT_EQ(GetStub().skipRequests.size(), 1U);
    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// A resolved location that Just My Code reports as non-user code is not activated, and the other locations of the
// source line are activated, so the breakpoint is verified.
TEST_F(SourceBreakpointsTest, SkipsNonUserCodeLocation)
{
    SetSkipped(&m_module, testMethodToken);
    SetResolution(pSourcePath, testLine, 0, m_fileIndex,
                  {MakeLocation(&m_module, testMethodToken, firstIlOffset, testLine, 0),
                   MakeLocation(&m_module, otherMethodToken, otherIlOffset, testLine, 0)});

    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));

    EXPECT_TRUE(breakpoint.verified);
    ASSERT_EQ(GetStub().skipRequests.size(), 2U);
    EXPECT_EQ(GetStub().skipRequests.at(0).methodToken, testMethodToken);
    EXPECT_EQ(GetStub().skipRequests.at(1).methodToken, otherMethodToken);
    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    EXPECT_EQ(GetStub().activateRequests.at(0).methodToken, static_cast<uint32_t>(otherMethodToken));
    EXPECT_EQ(GetStub().activateRequests.at(0).ilOffset, otherIlOffset);
    ExpectNoMessages();
}

// A source line whose every resolved location is non-user code has no location to stop at, so the breakpoint stays
// unverified.
TEST_F(SourceBreakpointsTest, ReportsUnverifiedBreakpointWhenEveryLocationIsSkipped)
{
    SetSkipped(&m_module, testMethodToken);
    SetSkipped(&m_module, otherMethodToken);
    SetResolution(pSourcePath, testLine, 0, m_fileIndex,
                  {MakeLocation(&m_module, testMethodToken, firstIlOffset, testLine, 0),
                   MakeLocation(&m_module, otherMethodToken, otherIlOffset, testLine, 0)});

    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));

    EXPECT_FALSE(breakpoint.verified);
    EXPECT_EQ(breakpoint.message, pNoSymbolsMessage);
    EXPECT_EQ(GetStub().skipRequests.size(), 2U);
    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// A source file path can be compiled into several modules, which the debugger does not support, so the layer
// activates the location of the first module and stops at that location only.
TEST_F(SourceBreakpointsTest, ActivatesLocationOfFirstModule)
{
    SetResolution(pSourcePath, testLine, 0, m_fileIndex,
                  {MakeLocation(&m_module, testMethodToken, firstIlOffset, testLine, 0),
                   MakeLocation(&m_otherModule, otherMethodToken, otherIlOffset, testLine, 0)});

    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));

    EXPECT_TRUE(breakpoint.verified);
    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    EXPECT_EQ(GetStub().activateRequests.at(0).pModule, &m_module);
    EXPECT_EQ(GetStub().activateRequests.at(0).modAddress, testModuleAddress);
    ExpectNoMessages();
}

// A breakpoint that resolves into several code points of one module activates every one of them, since the debugger
// stops at the first code point that the executed code reaches.
TEST_F(SourceBreakpointsTest, ActivatesEveryResolvedLocation)
{
    SetResolution(pSourcePath, testLine, 0, m_fileIndex,
                  {MakeLocation(&m_module, testMethodToken, firstIlOffset, testLine, 0),
                   MakeLocation(&m_module, otherMethodToken, otherIlOffset, testLine, 0)});

    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));

    EXPECT_TRUE(breakpoint.verified);
    ASSERT_EQ(GetStub().activateRequests.size(), 2U);
    EXPECT_EQ(GetStub().activateRequests.at(0).methodToken, static_cast<uint32_t>(testMethodToken));
    EXPECT_EQ(GetStub().activateRequests.at(1).methodToken, static_cast<uint32_t>(otherMethodToken));
    ExpectNoMessages();
}

// -----------------------------------------------------------------------------
// Source breakpoint updates
// -----------------------------------------------------------------------------

// The protocol sends the whole set of breakpoints of a source file at once, so a breakpoint that the request repeats
// unchanged keeps the ID that the client already knows and the locations that the layer resolved for it.
TEST_F(SourceBreakpointsTest, KeepsIdAndLocationOfUnchangedBreakpoint)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);

    const Breakpoint first = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();
    const Breakpoint second = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));

    EXPECT_EQ(second.id, first.id);
    EXPECT_TRUE(second.verified);
    ASSERT_EQ(GetStub().resolveRequests.size(), 1U);
    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    ExpectNoMessages();
}

// A breakpoint whose condition changed is reported to the client with a breakpoint event, so the client shows the new
// condition. The response of the request carries the breakpoint without the message of the event, and the hit
// evaluates the new condition.
TEST_F(SourceBreakpointsTest, ReportsChangedCondition)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "a == 1"));
    ExpectNoMessages();

    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "a == 2"));

    EXPECT_EQ(breakpoint.id, 1U);
    EXPECT_TRUE(breakpoint.message.empty());
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_EQ(breakpointBody.value("message", std::string()), "Breakpoint condition changed.");

    SetHitSequencePoint();
    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_OK);
    ASSERT_EQ(GetStub().conditionRequests.size(), 1U);
    EXPECT_EQ(GetStub().conditionRequests.at(0).condition, "a == 2");
}

// A breakpoint whose hit condition changed is reported to the client with a breakpoint event, so the client shows the
// new hit condition.
TEST_F(SourceBreakpointsTest, ReportsChangedHitCondition)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition{HitConditionOp::Equal, 2}));
    ExpectNoMessages();

    const Breakpoint breakpoint =
        SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition{HitConditionOp::Equal, 3}));

    EXPECT_EQ(breakpoint.id, 1U);
    EXPECT_TRUE(breakpoint.message.empty());
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_EQ(breakpointBody.value("message", std::string()), "Breakpoint hitCondition changed.");
}

// A breakpoint whose log message changed is reported to the client with a breakpoint event, so the client shows the
// new log message.
TEST_F(SourceBreakpointsTest, ReportsChangedLogMessage)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "first"));
    ExpectNoMessages();

    const Breakpoint breakpoint =
        SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "second"));

    EXPECT_EQ(breakpoint.id, 1U);
    EXPECT_TRUE(breakpoint.message.empty());
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_EQ(breakpointBody.value("message", std::string()), "Breakpoint logMessage changed.");
}

// A breakpoint whose condition and hit condition changed reports both of the changed properties in the message of
// the breakpoint event.
TEST_F(SourceBreakpointsTest, ReportsChangedConditionAndHitCondition)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "a == 1", HitCondition{HitConditionOp::Equal, 2}, "log"));
    ExpectNoMessages();

    const Breakpoint breakpoint = SetSourceBreakpoint(
        true, SourceBreakpoint(testLine, 0, "a == 2", HitCondition{HitConditionOp::Equal, 3}, "log"));

    EXPECT_EQ(breakpoint.id, 1U);
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.at("breakpoint").value("message", std::string()), "Breakpoint condition, hitCondition changed.");
}

// A breakpoint whose every property that the layer evaluates changed reports all of them in the message of the
// breakpoint event.
TEST_F(SourceBreakpointsTest, ReportsEveryChangedProperty)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "a == 1", HitCondition{HitConditionOp::Equal, 2}, "log"));
    ExpectNoMessages();

    const Breakpoint breakpoint = SetSourceBreakpoint(
        true, SourceBreakpoint(testLine, 0, "a == 2", HitCondition{HitConditionOp::Equal, 3}, "other log"));

    EXPECT_TRUE(breakpoint.message.empty());
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.at("breakpoint").value("message", std::string()),
              "Breakpoint condition, hitCondition, logMessage changed.");
}

// A breakpoint that the request no longer lists is removed from the layer: the resolved locations are deactivated and
// the client is told about it with a breakpoint event of the removed reason.
TEST_F(SourceBreakpointsTest, ReportsRemovedBreakpoint)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();

    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(otherLine, 0));

    EXPECT_EQ(breakpoint.id, 2U);
    ASSERT_EQ(GetStub().deactivateRequests.size(), 1U);
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "removed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_TRUE(breakpointBody.value("verified", true));
}

// A breakpoint that was never resolved is removed the same way as a resolved one, so the client is told about it
// with a breakpoint event that reports the breakpoint as unverified, and no location is deactivated.
TEST_F(SourceBreakpointsTest, ReportsRemovedUnverifiedBreakpoint)
{
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();

    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(otherLine, 0));

    EXPECT_EQ(breakpoint.id, 2U);
    EXPECT_TRUE(GetStub().deactivateRequests.empty());
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "removed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_FALSE(breakpointBody.value("verified", true));
}

// The whole set of breakpoints of a source file that the request no longer lists is removed, and the client is told
// about every removed breakpoint. The response of the request reports no breakpoints, since the request contains
// none.
TEST_F(SourceBreakpointsTest, ReportsEveryRemovedBreakpoint)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetResolution(m_fileIndex, &m_module, otherMethodToken, otherIlOffset, otherLine);
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetSourceBreakpoints(true, {SourceBreakpoint(testLine, 0), SourceBreakpoint(otherLine, 0)}, breakpoints),
              S_OK);
    ASSERT_EQ(breakpoints.size(), 2U);
    ExpectNoMessages();

    ASSERT_EQ(SetSourceBreakpoints(false, {}, breakpoints), S_OK);

    EXPECT_EQ(GetStub().deactivateRequests.size(), 2U);
    const std::vector<json> bodies = TakeEventBodies({"breakpoint", "breakpoint"});
    ASSERT_EQ(bodies.size(), 2U);
    EXPECT_EQ(bodies.at(0).at("breakpoint").value("id", 0U), 1U);
    EXPECT_TRUE(bodies.at(0).at("breakpoint").value("verified", false));
    EXPECT_EQ(bodies.at(1).at("breakpoint").value("id", 0U), 2U);
}

// A source breakpoint that is added again after it was removed is a new breakpoint for the client, so it reports a
// new ID and is resolved again.
TEST_F(SourceBreakpointsTest, DoesNotReuseIdOfRemovedBreakpoint)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetSourceBreakpoints(true, {SourceBreakpoint(testLine, 0)}, breakpoints), S_OK);
    ASSERT_EQ(SetSourceBreakpoints(false, {}, breakpoints), S_OK);
    static_cast<void>(TakeEventBody("breakpoint")); // The removed breakpoint is reported to the client.
    ASSERT_EQ(GetStub().deactivateRequests.size(), 1U);

    const Breakpoint addedAgain = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));

    EXPECT_EQ(addedAgain.id, 2U);
    EXPECT_TRUE(addedAgain.verified);
    EXPECT_EQ(GetStub().activateRequests.size(), 2U);
    ExpectNoMessages();
}

// A breakpoint that the request adds is resolved in the loaded modules, while the breakpoint that the request
// repeats unchanged keeps its resolved locations.
TEST_F(SourceBreakpointsTest, ResolvesOnlyAddedBreakpoint)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetResolution(m_fileIndex, &m_module, otherMethodToken, otherIlOffset, otherLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetSourceBreakpoints(true, {SourceBreakpoint(testLine, 0), SourceBreakpoint(otherLine, 0)}, breakpoints),
              S_OK);

    ASSERT_EQ(breakpoints.size(), 2U);
    EXPECT_EQ(breakpoints.at(0).id, 1U);
    EXPECT_EQ(breakpoints.at(1).id, 2U);
    EXPECT_TRUE(breakpoints.at(0).verified);
    EXPECT_TRUE(breakpoints.at(1).verified);
    ASSERT_EQ(GetStub().resolveRequests.size(), 2U);
    EXPECT_EQ(GetStub().resolveRequests.at(1).line, otherLine);
    ASSERT_EQ(GetStub().activateRequests.size(), 2U);
    EXPECT_EQ(GetStub().activateRequests.at(1).methodToken, static_cast<uint32_t>(otherMethodToken));
    ExpectNoMessages();
}

// The response of the request reports the breakpoints in the order of the request, the way the DAP protocol requires
// the breakpoints of the response to match the requested breakpoints by the index.
TEST_F(SourceBreakpointsTest, ReportsBreakpointsInRequestOrder)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, otherLine);
    SetResolution(m_fileIndex, &m_module, otherMethodToken, otherIlOffset, testLine);

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetSourceBreakpoints(true, {SourceBreakpoint(otherLine, 0), SourceBreakpoint(testLine, 0)}, breakpoints),
              S_OK);

    ASSERT_EQ(breakpoints.size(), 2U);
    EXPECT_EQ(breakpoints.at(0).id, 1U);
    EXPECT_EQ(breakpoints.at(0).line, otherLine);
    EXPECT_EQ(breakpoints.at(1).id, 2U);
    EXPECT_EQ(breakpoints.at(1).line, testLine);
}

// A source line can carry several breakpoints with different columns, so the breakpoints of the same line are kept
// apart and report their own IDs and locations.
TEST_F(SourceBreakpointsTest, KeepsBreakpointsOfSameLineWithDifferentColumns)
{
    SetResolution(pSourcePath, testLine, testColumn, m_fileIndex,
                  {MakeLocation(&m_module, testMethodToken, firstIlOffset, testLine, testColumn)});
    SetResolution(pSourcePath, testLine, otherColumn, m_fileIndex,
                  {MakeLocation(&m_module, otherMethodToken, otherIlOffset, testLine, otherColumn)});

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetSourceBreakpoints(
                  true, {SourceBreakpoint(testLine, testColumn), SourceBreakpoint(testLine, otherColumn)}, breakpoints),
              S_OK);

    ASSERT_EQ(breakpoints.size(), 2U);
    EXPECT_EQ(breakpoints.at(0).id, 1U);
    EXPECT_EQ(breakpoints.at(0).column, testColumn);
    EXPECT_EQ(breakpoints.at(1).id, 2U);
    EXPECT_EQ(breakpoints.at(1).column, otherColumn);
    EXPECT_EQ(GetStub().activateRequests.size(), 2U);
    ExpectNoMessages();
}

// A client can request the same source location more than once. The layer keeps a single breakpoint for the location
// and reports it for every request of the location, so a repeated request does not break the state of the layer.
TEST_F(SourceBreakpointsTest, ReportsSameBreakpointForRepeatedLocation)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetSourceBreakpoints(true, {SourceBreakpoint(testLine, 0), SourceBreakpoint(testLine, 0)}, breakpoints),
              S_OK);

    ASSERT_EQ(breakpoints.size(), 2U);
    EXPECT_EQ(breakpoints.at(0).id, 1U);
    EXPECT_EQ(breakpoints.at(1).id, 1U);
    EXPECT_TRUE(breakpoints.at(1).verified);
    ASSERT_EQ(GetStub().activateRequests.size(), 1U);

    // The next request of the location reports the same breakpoint again, and the request that removes the location
    // deactivates the single breakpoint that the layer keeps for it.
    ASSERT_EQ(SetSourceBreakpoints(true, {SourceBreakpoint(testLine, 0)}, breakpoints), S_OK);
    ASSERT_EQ(breakpoints.size(), 3U);
    EXPECT_EQ(breakpoints.at(2).id, 1U);
    ExpectNoMessages();
    ASSERT_EQ(SetSourceBreakpoints(false, {}, breakpoints), S_OK);
    EXPECT_EQ(GetStub().deactivateRequests.size(), 1U);
}

// A source location that the request repeats without a process is a single pending breakpoint, so the module load
// resolves the location once and the client is told about the one breakpoint of the location.
TEST_F(SourceBreakpointsTest, ReportsSamePendingBreakpointForRepeatedLocation)
{
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetSourceBreakpoints(false, {SourceBreakpoint(testLine, 0), SourceBreakpoint(testLine, 0)}, breakpoints),
              S_OK);

    ASSERT_EQ(breakpoints.size(), 2U);
    EXPECT_EQ(breakpoints.at(0).id, 1U);
    EXPECT_EQ(breakpoints.at(1).id, 1U);
    EXPECT_FALSE(breakpoints.at(1).verified);
    EXPECT_EQ(breakpoints.at(1).message, pPendingMessage);
    ExpectNoMessages();

    SetSourceFile(m_fileIndex, pSourcePath);
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    ASSERT_EQ(SourceBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    ASSERT_EQ(GetStub().resolveRequests.size(), 1U);
    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.at("breakpoint").value("id", 0U), 1U);
    EXPECT_TRUE(body.at("breakpoint").value("verified", false));
}

// The breakpoints of a source file are kept apart from the breakpoints of another source file, so a request of
// another source file does not change the breakpoints of this one.
TEST_F(SourceBreakpointsTest, KeepsBreakpointsOfAnotherSourceFile)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetResolution(pOtherSourcePath, otherLine, 0, m_otherFileIndex,
                  {MakeLocation(&m_otherModule, otherMethodToken, otherIlOffset, otherLine, 0)});

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetSourceBreakpoints(true, {SourceBreakpoint(testLine, 0)}, breakpoints), S_OK);
    ASSERT_EQ(SetSourceBreakpoints(true, Source(pOtherSourcePath, 0), {SourceBreakpoint(otherLine, 0)}, breakpoints),
              S_OK);

    ASSERT_EQ(breakpoints.size(), 2U);
    EXPECT_EQ(breakpoints.at(0).id, 1U);
    EXPECT_EQ(breakpoints.at(1).id, 2U);
    EXPECT_TRUE(GetStub().deactivateRequests.empty());
    ExpectNoMessages();

    // The request of the other source file removes the breakpoint of that file only.
    ASSERT_EQ(SetSourceBreakpoints(false, Source(pOtherSourcePath, 0), {}, breakpoints), S_OK);
    EXPECT_EQ(GetStub().deactivateRequests.size(), 1U);
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "removed");
    EXPECT_EQ(body.at("breakpoint").value("id", 0U), 2U);
}

// Without a process, a breakpoint that the request repeats unchanged keeps its ID and stays pending, so the layer
// neither resolves its source line nor reports the breakpoint to the client again.
TEST_F(SourceBreakpointsTest, KeepsPendingBreakpointOnRepeatedRequest)
{
    const Breakpoint first = SetSourceBreakpoint(false, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();

    const Breakpoint second = SetSourceBreakpoint(false, SourceBreakpoint(testLine, 0));

    EXPECT_EQ(second.id, first.id);
    EXPECT_FALSE(second.verified);
    EXPECT_EQ(second.message, pPendingMessage);
    EXPECT_EQ(second.line, testLine);
    EXPECT_TRUE(GetStub().resolveRequests.empty());
    ExpectNoMessages();
}

// A breakpoint of a source file whose symbols were not loaded when the process started is reported as unverified on
// the next request as well, until the module that carries the source file is loaded.
TEST_F(SourceBreakpointsTest, KeepsUnverifiedBreakpointOnRepeatedRequest)
{
    const Breakpoint first = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();
    ASSERT_EQ(GetStub().resolveRequests.size(), 1U);

    const Breakpoint second = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));

    EXPECT_EQ(second.id, first.id);
    EXPECT_FALSE(second.verified);
    EXPECT_EQ(second.message, pNoSymbolsMessage);
    EXPECT_EQ(GetStub().resolveRequests.size(), 1U);
    ExpectNoMessages();
}

// -----------------------------------------------------------------------------
// Module load
// -----------------------------------------------------------------------------

// Without source breakpoints, a module load neither resolves a source line nor reports an event to the client.
TEST_F(SourceBreakpointsTest, DoesNotResolveWithoutBreakpoints)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_TRUE(GetStub().resolveRequests.empty());
    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// A source breakpoint that the process could not resolve is resolved when the module that carries its source file is
// loaded, and the client is told about it with a breakpoint event of the changed reason.
TEST_F(SourceBreakpointsTest, ResolvesPendingBreakpointOnModuleLoad)
{
    SetSourceFile(m_fileIndex, pSourcePath, pAlgorithm, pChecksum);
    SetSourceReference(m_fileIndex, testSourceReference);
    SetSourceBreakpoint(false, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    ASSERT_EQ(GetStub().resolveRequests.size(), 1U);
    EXPECT_EQ(GetStub().resolveRequests.at(0).modAddress, testModuleAddress);
    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    EXPECT_EQ(GetStub().activateRequests.at(0).modAddress, testModuleAddress);
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_TRUE(breakpointBody.value("verified", false));
    EXPECT_EQ(breakpointBody.value("line", 0), testLine);
    EXPECT_EQ(breakpointBody.value("message", std::string()), std::string());
    EXPECT_EQ(breakpointBody.at("source").value("path", std::string()), pSourcePath);
    EXPECT_EQ(breakpointBody.at("source").value("sourceReference", 0), testSourceReference);
    ASSERT_EQ(breakpointBody.at("source").at("checksums").size(), 1U);
}

// A pending breakpoint keeps the condition that the request provided, so the module load resolves the breakpoint
// with the condition, and the hit of the resolved breakpoint evaluates it.
TEST_F(SourceBreakpointsTest, ResolvesPendingBreakpointWithCondition)
{
    SetSourceFile(m_fileIndex, pSourcePath);
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    const std::string condition = "a == 1";
    SetSourceBreakpoint(false, SourceBreakpoint(testLine, 0, condition));
    ExpectNoMessages();
    SetConditionResult(condition, S_FALSE);

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);
    static_cast<void>(TakeEventBody("breakpoint")); // The resolved breakpoint is reported to the client.
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    ASSERT_EQ(GetStub().conditionRequests.size(), 1U);
    EXPECT_EQ(GetStub().conditionRequests.at(0).condition, condition);
}

// A source breakpoint that the process already resolved is not resolved again when another module is loaded, so the
// layer neither activates a second location nor reports the breakpoint to the client again.
TEST_F(SourceBreakpointsTest, DoesNotResolveResolvedBreakpointOnModuleLoad)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_EQ(GetStub().resolveRequests.size(), 1U);
    EXPECT_EQ(GetStub().activateRequests.size(), 1U);
    ExpectNoMessages();
}

// A module that carries no code of the pending source line keeps the breakpoint pending, so the next module load
// resolves the breakpoint.
TEST_F(SourceBreakpointsTest, KeepsPendingBreakpointWithoutResolution)
{
    SetSourceBreakpoint(false, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);
    ASSERT_EQ(GetStub().resolveRequests.size(), 1U);
    ExpectNoMessages();

    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    ASSERT_EQ(SourceBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    ASSERT_EQ(GetStub().resolveRequests.size(), 2U);
    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    EXPECT_TRUE(body.at("breakpoint").value("verified", false));
}

// A pending breakpoint whose location the runtime fails to activate stays pending without an event to the client,
// and the next module load resolves the breakpoint again.
TEST_F(SourceBreakpointsTest, KeepsPendingBreakpointWhenActivationFails)
{
    SetSourceBreakpoint(false, SourceBreakpoint(testLine, 0));
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetActivationFailure(0);

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    ExpectNoMessages();

    GetStub().activateResults.clear();
    ASSERT_EQ(SourceBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    ASSERT_EQ(GetStub().activateRequests.size(), 2U);
    const json body = TakeEventBody("breakpoint");
    EXPECT_TRUE(body.at("breakpoint").value("verified", false));
}

// A pending breakpoint whose later resolved location fails to activate stays pending without an event to the
// client, and the location that was activated before the failure is deactivated together with the temporary
// breakpoint.
TEST_F(SourceBreakpointsTest, DeactivatesLocationWhenModuleLoadActivationFails)
{
    SetSourceBreakpoint(false, SourceBreakpoint(testLine, 0));
    SetResolution(pSourcePath, testLine, 0, m_fileIndex,
                  {MakeLocation(&m_module, testMethodToken, firstIlOffset, testLine, 0),
                   MakeLocation(&m_module, otherMethodToken, otherIlOffset, testLine, 0)});
    SetActivationFailure(1);

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    ASSERT_EQ(GetStub().activateRequests.size(), 2U);
    EXPECT_EQ(GetStub().deactivateRequests.size(), 1U);
    ExpectNoMessages();
}

// The module load resolves every pending breakpoint of the source file, and the client is told about every resolved
// breakpoint.
TEST_F(SourceBreakpointsTest, ResolvesEveryPendingBreakpointOnModuleLoad)
{
    SetSourceFile(m_fileIndex, pSourcePath);
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetResolution(m_fileIndex, &m_module, otherMethodToken, otherIlOffset, otherLine);
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetSourceBreakpoints(false, {SourceBreakpoint(testLine, 0), SourceBreakpoint(otherLine, 0)}, breakpoints),
              S_OK);
    ExpectNoMessages();

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    ASSERT_EQ(GetStub().activateRequests.size(), 2U);
    const std::vector<json> bodies = TakeEventBodies({"breakpoint", "breakpoint"});
    ASSERT_EQ(bodies.size(), 2U);
    EXPECT_EQ(bodies.at(0).at("breakpoint").value("id", 0U), 1U);
    EXPECT_EQ(bodies.at(1).at("breakpoint").value("id", 0U), 2U);
}

// A source line whose every location is non-user code is not activated when the module is loaded, so the breakpoint
// stays pending without an event to the client.
TEST_F(SourceBreakpointsTest, SkipsNonUserCodeLocationOnModuleLoad)
{
    SetSkipped(&m_module, testMethodToken);
    SetSourceBreakpoint(false, SourceBreakpoint(testLine, 0));
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_EQ(GetStub().skipRequests.size(), 1U);
    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// The module load callback resolves the breakpoints of a source file in the module that the debugger loads, so the
// breakpoint activates the location of the loaded module and reports the source file of that module.
TEST_F(SourceBreakpointsTest, ResolvesBreakpointOfLoadedModule)
{
    SetSourceFile(m_otherFileIndex, pOtherSourcePath);
    SetResolution(pOtherSourcePath, testLine, 0, m_otherFileIndex,
                  {MakeLocation(&m_otherModule, testMethodToken, firstIlOffset, testLine, 0)});
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetSourceBreakpoints(false, Source(pOtherSourcePath, 0), {SourceBreakpoint(testLine, 0)}, breakpoints),
              S_OK);
    ExpectNoMessages();

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackLoadModule(&m_otherModule), S_OK);

    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    EXPECT_EQ(GetStub().activateRequests.at(0).pModule, &m_otherModule);
    EXPECT_EQ(GetStub().activateRequests.at(0).modAddress, otherModuleAddress);
    const json body = TakeEventBody("breakpoint");
    EXPECT_TRUE(body.at("breakpoint").value("verified", false));
    EXPECT_EQ(body.at("breakpoint").at("source").value("path", std::string()), pOtherSourcePath);
}

// -----------------------------------------------------------------------------
// Module unload
// -----------------------------------------------------------------------------

// A module that the debugger unloads removes the breakpoints that were resolved in it, and the client is told that
// the breakpoint is reset.
TEST_F(SourceBreakpointsTest, ResetsBreakpointAtModuleUnload)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackUnloadModule(&m_module), S_OK);

    EXPECT_EQ(GetStub().deactivateRequests.size(), 1U);
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_FALSE(breakpointBody.value("verified", true));
    EXPECT_EQ(breakpointBody.value("message", std::string()), pResetMessage);

    // The code point of the unloaded module reports no hit.
    SetHitSequencePoint();
    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// A source breakpoint resolves every code point of its source line, so a module unload deactivates all of them and
// reports the breakpoint as reset once.
TEST_F(SourceBreakpointsTest, ResetsEveryLocationOfModuleAtUnload)
{
    SetResolution(pSourcePath, testLine, 0, m_fileIndex,
                  {MakeLocation(&m_module, testMethodToken, firstIlOffset, testLine, 0),
                   MakeLocation(&m_module, otherMethodToken, otherIlOffset, testLine, 0)});
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();
    ASSERT_EQ(GetStub().activateRequests.size(), 2U);

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackUnloadModule(&m_module), S_OK);

    EXPECT_EQ(GetStub().deactivateRequests.size(), 2U);
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.at("breakpoint").value("message", std::string()), pResetMessage);
}

// The module that the debugger unloads has no resolved location of a breakpoint of another module, so the layer
// keeps the breakpoint and reports no event to the client.
TEST_F(SourceBreakpointsTest, DoesNotResetBreakpointOfAnotherModule)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackUnloadModule(&m_otherModule), S_OK);

    EXPECT_TRUE(GetStub().deactivateRequests.empty());
    ExpectNoMessages();
    SetHitSequencePoint();
    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_OK);
    EXPECT_EQ(hitBreakpointIds, std::vector<uint32_t>{1U});
}

// A module unload changes the breakpoints that the module carries only, so the breakpoints of another module stay
// verified.
TEST_F(SourceBreakpointsTest, ResetsBreakpointOfUnloadedModuleOnly)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetResolution(pOtherSourcePath, otherLine, 0, m_otherFileIndex,
                  {MakeLocation(&m_otherModule, otherMethodToken, otherIlOffset, otherLine, 0)});
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetSourceBreakpoints(true, {SourceBreakpoint(testLine, 0)}, breakpoints), S_OK);
    ASSERT_EQ(SetSourceBreakpoints(true, Source(pOtherSourcePath, 0), {SourceBreakpoint(otherLine, 0)}, breakpoints),
              S_OK);
    ExpectNoMessages();

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackUnloadModule(&m_module), S_OK);

    EXPECT_EQ(GetStub().deactivateRequests.size(), 1U);
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.at("breakpoint").value("id", 0U), 1U);
    EXPECT_EQ(body.at("breakpoint").value("message", std::string()), pResetMessage);
}

// A module whose base address cannot be read fails the unload callback, and the resolved breakpoints of the module
// stay in the layer.
TEST_F(SourceBreakpointsTest, ReportsFailureOfModuleAddressAtUnload)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();
    m_module.getBaseAddressResult = E_FAIL;

    EXPECT_EQ(SourceBreakpoints::ManagedCallbackUnloadModule(&m_module), E_FAIL);
    EXPECT_TRUE(GetStub().deactivateRequests.empty());
    ExpectNoMessages();
}

// A breakpoint without a resolved location is not verified, so a module unload neither deactivates a breakpoint nor
// reports the breakpoint to the client again.
TEST_F(SourceBreakpointsTest, DoesNotReportPendingBreakpointAtModuleUnload)
{
    SetSourceBreakpoint(false, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackUnloadModule(&m_module), S_OK);

    EXPECT_TRUE(GetStub().deactivateRequests.empty());
    ExpectNoMessages();
}

// Without source breakpoints, a module unload reports no event to the client.
TEST_F(SourceBreakpointsTest, DoesNotReportUnloadWithoutBreakpoints)
{
    ASSERT_EQ(SourceBreakpoints::ManagedCallbackUnloadModule(&m_module), S_OK);

    ExpectNoMessages();
}

// -----------------------------------------------------------------------------
// Breakpoint hit
// -----------------------------------------------------------------------------

// Without source breakpoints, a stop of the debuggee reports no breakpoint hit and the layer does not inspect the
// breakpoint of the stop.
TEST_F(SourceBreakpointsTest, DoesNotInspectBreakpointWithoutBreakpoints)
{
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_EQ(m_hitBreakpoint.getOffsetCalls, 0U);
    EXPECT_EQ(m_thread.getActiveFrameCalls, 0U);
}

// The last source breakpoint of a source file was removed, so a stop of the debuggee reports no breakpoint hit
// without inspecting the breakpoint of the stop.
TEST_F(SourceBreakpointsTest, DoesNotInspectBreakpointAfterAllBreakpointsRemoved)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetSourceBreakpoints(false, {}, breakpoints), S_OK);
    static_cast<void>(TakeEventBody("breakpoint")); // The removed breakpoint is reported to the client.
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_EQ(m_hitBreakpoint.getOffsetCalls, 0U);
    EXPECT_EQ(m_thread.getActiveFrameCalls, 0U);
}

// A breakpoint that the request replaces with a breakpoint of another location is removed with its resolved location,
// and the file entry of the removed breakpoint is dropped as well, so a stop at the code point of the removed
// breakpoint reports no hit without inspecting the breakpoint of the stop.
TEST_F(SourceBreakpointsTest, DoesNotInspectBreakpointAfterBreakpointReplaced)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();

    const Breakpoint breakpoint = SetSourceBreakpoint(true, SourceBreakpoint(otherLine, 0));

    EXPECT_EQ(breakpoint.id, 2U);
    ASSERT_EQ(GetStub().deactivateRequests.size(), 1U);
    static_cast<void>(TakeEventBody("breakpoint")); // The removed breakpoint is reported to the client.
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_EQ(m_hitBreakpoint.getOffsetCalls, 0U);
}

// A stop at the code point of a resolved location reports the ID of the breakpoint and evaluates the hit condition
// with the number of the hit, so the debugger reports the stop to the client.
TEST_F(SourceBreakpointsTest, ReportsHitOfResolvedLocation)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition{HitConditionOp::EveryN, 3}));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_OK);

    ASSERT_EQ(hitBreakpointIds.size(), 1U);
    EXPECT_EQ(hitBreakpointIds.at(0), 1U);
    ASSERT_EQ(GetStub().hitConditionRequests.size(), 1U);
    EXPECT_EQ(GetStub().hitConditionRequests.at(0).hitCount, 1U);
    EXPECT_EQ(GetStub().hitConditionRequests.at(0).hitCondition, (HitCondition{HitConditionOp::EveryN, 3}));
    ExpectNoMessages();
}

// A stop at another IL offset of the method of a resolved location reports no breakpoint hit, and the layer does not
// evaluate the condition of the breakpoint.
TEST_F(SourceBreakpointsTest, DoesNotReportHitOfAnotherCodePoint)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "a == 1"));
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, otherIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_TRUE(GetStub().conditionRequests.empty());
}

// A resolved location carries the token of the method of the code point, so a stop at another method of the module
// with the same IL offset reports no breakpoint hit.
TEST_F(SourceBreakpointsTest, DoesNotReportHitOfAnotherMethod)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, otherMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_TRUE(GetStub().hitConditionRequests.empty());
}

// A resolved location carries the address of the module of the code point, so a stop at the code point of another
// module reports no breakpoint hit.
TEST_F(SourceBreakpointsTest, DoesNotReportHitOfAnotherModule)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_otherModule, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_TRUE(GetStub().hitConditionRequests.empty());
}

// A stop at another source line of the same source file reports no breakpoint hit, since the layer matches the
// sequence point of the stopped frame with the locations of the resolved breakpoints.
TEST_F(SourceBreakpointsTest, DoesNotReportHitOfAnotherSourceLine)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();
    SetHitSequencePoint(m_fileIndex, otherLine, 0);

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_TRUE(GetStub().hitConditionRequests.empty());
}

// A stop at another column of the same source line reports no breakpoint hit, since the layer matches the sequence
// point of the stopped frame with the locations of the resolved breakpoints.
TEST_F(SourceBreakpointsTest, DoesNotReportHitOfAnotherSourceColumn)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();
    SetHitSequencePoint(m_fileIndex, testLine, otherColumn);

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_TRUE(GetStub().hitConditionRequests.empty());
}

// A stop at a source file that the debugger does not know fails the request, so the caller continues the debuggee
// without a breakpoint hit.
TEST_F(SourceBreakpointsTest, ReportsFailureOfUnknownSourceFile)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    SetHitSequencePoint(m_otherFileIndex, testLine, 0);

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), E_FAIL);

    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_TRUE(GetStub().hitConditionRequests.empty());
}

// Several source breakpoints can resolve to the same code point, for example a breakpoint of the source line and a
// breakpoint that the debugger moved to this line, so a stop at the code point reports the ID of every one of them.
TEST_F(SourceBreakpointsTest, ReportsHitOfEveryBreakpointOfTheLocation)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetResolution(pSourcePath, otherLine, 0, m_fileIndex,
                  {MakeLocation(&m_module, testMethodToken, firstIlOffset, testLine, 0)});
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetSourceBreakpoints(true, {SourceBreakpoint(testLine, 0), SourceBreakpoint(otherLine, 0)}, breakpoints),
              S_OK);
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_OK);

    EXPECT_EQ(hitBreakpointIds, (std::vector<uint32_t>{1U, 2U}));
    EXPECT_EQ(GetStub().hitConditionRequests.size(), 2U);
}

// A source breakpoint that resolves into several code points reports a hit at every location that it resolved, so a
// stop at the code point of the second location reports the breakpoint as well.
TEST_F(SourceBreakpointsTest, ReportsHitOfEveryResolvedLocation)
{
    SetResolution(pSourcePath, testLine, 0, m_fileIndex,
                  {MakeLocation(&m_module, testMethodToken, firstIlOffset, testLine, 0),
                   MakeLocation(&m_module, otherMethodToken, otherIlOffset, testLine, 0)});
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_OK);
    ASSERT_EQ(CheckBreakpointHit(&m_module, otherMethodToken, otherIlOffset, hitBreakpointIds), S_OK);

    EXPECT_EQ(hitBreakpointIds, (std::vector<uint32_t>{1U, 1U}));
    EXPECT_EQ(GetStub().hitConditionRequests.size(), 2U);
}

// A stop reports the breakpoint that the debugger stopped at, and only a function breakpoint carries the code point
// that it stops at, so a breakpoint of another kind is rejected.
TEST_F(SourceBreakpointsTest, RejectsBreakpointOfAnotherKind)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    SetHitSequencePoint();
    m_hitBreakpoint.supportFunctionBreakpoint = false;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), E_NOINTERFACE);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// A stop whose breakpoint does not report the IL offset of the hit code point fails the request, so the caller
// continues the debuggee without a breakpoint hit.
TEST_F(SourceBreakpointsTest, ReportsFailureOfHitOffset)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    SetHitSequencePoint();
    m_hitBreakpoint.getOffsetResult = E_FAIL;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), E_FAIL);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// A stop whose breakpoint does not report the function of the hit code point fails the request, since the layer
// cannot identify the method that the debugger stopped at.
TEST_F(SourceBreakpointsTest, ReportsFailureOfHitFunction)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    SetHitSequencePoint();
    m_hitBreakpoint.getFunctionResult = E_FAIL;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), E_FAIL);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// A stop whose code point the debugger cannot describe fails the request, so the caller continues the debuggee
// without a breakpoint hit.
TEST_F(SourceBreakpointsTest, ReportsFailureOfHitCodePoint)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    SetHitSequencePoint();
    m_hitFunction.getTokenResult = E_FAIL;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), E_FAIL);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// A stop whose function does not report its module fails the request, since the layer cannot identify the module of
// the hit code point.
TEST_F(SourceBreakpointsTest, ReportsFailureOfHitFunctionModule)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    SetHitSequencePoint();
    m_hitFunction.getModuleResult = E_FAIL;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), E_FAIL);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// A stop whose module does not report its base address fails the request, since the layer cannot match the hit code
// point with the resolved locations.
TEST_F(SourceBreakpointsTest, ReportsFailureOfHitModuleAddress)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    SetHitSequencePoint();
    m_module.getBaseAddressResult = E_FAIL;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), E_FAIL);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// A stop of a thread without an active frame fails the request, since the layer cannot read the source location of
// the stopped code.
TEST_F(SourceBreakpointsTest, ReportsFailureWithoutActiveFrame)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    m_thread.pActiveFrame = nullptr;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), E_FAIL);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// A stop whose thread does not report the active frame fails the request, so the caller continues the debuggee
// without a breakpoint hit.
TEST_F(SourceBreakpointsTest, ReportsFailureOfActiveFrame)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    SetHitSequencePoint();
    m_thread.getActiveFrameResult = E_FAIL;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), E_FAIL);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// A stop whose frame has no sequence point fails the request, since the layer cannot tell which source line the
// debugger stopped at.
TEST_F(SourceBreakpointsTest, ReportsFailureOfSequencePoint)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    SetHitSequencePoint();
    GetStub().sequencePoints[&m_frame].result = E_FAIL;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), E_FAIL);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// The native address of a code point can change, for example when the runtime compiles the method again. A stop at
// a code point whose native address differs from the address of the resolved location updates the location and
// reports the breakpoint to the client with the new instruction reference.
TEST_F(SourceBreakpointsTest, ReportsChangedNativeAddress)
{
    SetSourceFile(m_fileIndex, pSourcePath, pAlgorithm, pChecksum);
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    GetStub().resolvedNativeAddress = testNativeAddress;
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    SetHitSequencePoint();
    SetHitNativeAddress(firstIlOffset, otherNativeAddress);

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_OK);

    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_EQ(breakpointBody.value("instructionReference", std::string()), "0x00007ff000002000");
    EXPECT_EQ(breakpointBody.at("source").value("path", std::string()), pSourcePath);
    EXPECT_EQ(hitBreakpointIds, std::vector<uint32_t>{1U});

    // The resolved location keeps the new address, so a stop of the same code point reports no change again.
    std::vector<uint32_t> secondHitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, secondHitBreakpointIds), S_OK);
    EXPECT_EQ(secondHitBreakpointIds.size(), 1U);
    ExpectNoMessages();
}

// A method that the runtime did not compile when the breakpoint was resolved has no native address yet, so the first
// hit of the code point reports the breakpoint with the instruction reference of the compiled code.
TEST_F(SourceBreakpointsTest, ReportsNativeAddressAtFirstHit)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();
    SetHitSequencePoint();
    SetHitNativeAddress(firstIlOffset, testNativeAddress);

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_OK);

    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    EXPECT_EQ(body.at("breakpoint").value("instructionReference", std::string()), "0x00007ff000001000");
    EXPECT_EQ(hitBreakpointIds, std::vector<uint32_t>{1U});
}

// A stop at a code point whose native address equals the address of the resolved location reports the hit only, so
// the client is not told about a change that did not happen.
TEST_F(SourceBreakpointsTest, DoesNotReportUnchangedNativeAddress)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    GetStub().resolvedNativeAddress = testNativeAddress;
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    SetHitSequencePoint();
    SetHitNativeAddress(firstIlOffset, testNativeAddress);

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_OK);

    EXPECT_EQ(hitBreakpointIds.size(), 1U);
    ExpectNoMessages();
}

// A code point without a native address keeps the address of the resolved location, so the client is not told about
// a change that the layer cannot confirm.
TEST_F(SourceBreakpointsTest, DoesNotReportUnknownNativeAddress)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    GetStub().resolvedNativeAddress = testNativeAddress;
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_OK);

    EXPECT_EQ(hitBreakpointIds.size(), 1U);
    ExpectNoMessages();
}

// A condition that is not met suppresses the hit and is not counted as a hit of the breakpoint, so the next stop that
// meets the condition is the first hit of the breakpoint.
TEST_F(SourceBreakpointsTest, DoesNotReportHitWhenConditionIsNotMet)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    const std::string condition = "a == 1";
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, condition));
    SetConditionResult(condition, S_FALSE);
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);
    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_TRUE(GetStub().hitConditionRequests.empty());

    SetConditionResult(condition, S_OK);
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_OK);
    ASSERT_EQ(GetStub().hitConditionRequests.size(), 1U);
    EXPECT_EQ(GetStub().hitConditionRequests.at(0).hitCount, 1U);
}

// A condition that cannot be evaluated suppresses the hit without a report to the client, the same way as a
// condition that is not met, and the stop is not counted as a hit of the breakpoint.
TEST_F(SourceBreakpointsTest, DoesNotReportHitWhenConditionCannotBeEvaluated)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    const std::string condition = "a == 1";
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, condition));
    SetConditionResult(condition, E_FAIL);
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_TRUE(GetStub().hitConditionRequests.empty());
    ExpectNoMessages();
}

// A condition whose evaluation fails reports the error to the client with an output event and a breakpoint event,
// removes the condition from the breakpoint, and reports the hit.
TEST_F(SourceBreakpointsTest, ReportsConditionError)
{
    SetSourceFile(m_fileIndex, pSourcePath);
    SetResolution(pSourcePath, testLine, testColumn, m_fileIndex,
                  {MakeLocation(&m_module, testMethodToken, firstIlOffset, testLine, testColumn)});
    const std::string condition = "a == 1";
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, testColumn, condition));
    SetConditionResult(condition, S_OK, "boom");
    SetHitSequencePoint(m_fileIndex, testLine, testColumn);

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_OK);

    const std::string expectedMessage =
        "Breakpoint error: The condition for a breakpoint failed to evaluate and will be removed. The condition was "
        "'a == 1'. The error returned was 'boom'. - /src/Program.cs:10:5\n";
    const std::vector<json> bodies = TakeEventBodies({"output", "breakpoint"});
    ASSERT_EQ(bodies.size(), 2U);
    EXPECT_EQ(bodies.at(0).value("category", std::string()), "stderr");
    EXPECT_EQ(bodies.at(0).value("output", std::string()), expectedMessage);
    EXPECT_EQ(bodies.at(1).value("reason", std::string()), "changed");
    EXPECT_EQ(bodies.at(1).at("breakpoint").value("message", std::string()), expectedMessage);
    EXPECT_EQ(hitBreakpointIds, std::vector<uint32_t>{1U});

    // The condition is removed, so the next stop of the code point reports the hit without evaluating the condition
    // again.
    std::vector<uint32_t> secondHitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, secondHitBreakpointIds), S_OK);
    EXPECT_EQ(secondHitBreakpointIds.size(), 1U);
    EXPECT_EQ(GetStub().conditionRequests.size(), 1U);
    ExpectNoMessages();
}

// A hit condition that is not met suppresses the hit, but the stop is a hit of the breakpoint, so the next stop of
// the code point evaluates the hit condition with the next hit count.
TEST_F(SourceBreakpointsTest, DoesNotReportHitWhenHitConditionIsNotMet)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition{HitConditionOp::EveryN, 2}));
    SetHitConditionEnabled(1, false);
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);
    EXPECT_TRUE(hitBreakpointIds.empty());

    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_OK);
    EXPECT_EQ(hitBreakpointIds, std::vector<uint32_t>{1U});
    ASSERT_EQ(GetStub().hitConditionRequests.size(), 2U);
    EXPECT_EQ(GetStub().hitConditionRequests.at(1).hitCount, 2U);
    EXPECT_EQ(GetStub().hitConditionRequests.at(1).hitCondition, (HitCondition{HitConditionOp::EveryN, 2}));
}

// -----------------------------------------------------------------------------
// Logpoint message
// -----------------------------------------------------------------------------

// A breakpoint with a log message reports the text to the client with an output event of the console category
// instead of reporting a hit, so the debuggee is not stopped.
TEST_F(SourceBreakpointsTest, ReportsLogMessageOutput)
{
    SetSourceFile(m_fileIndex, pSourcePath, pAlgorithm, pChecksum);
    SetSourceReference(m_fileIndex, testSourceReference);
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "hello"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_EQ(GetStub().hitConditionRequests.size(), 1U);
    const json body = TakeEventBody("output");
    EXPECT_EQ(body.value("category", std::string()), "console");
    EXPECT_EQ(body.value("output", std::string()), "hello\n");
    EXPECT_EQ(body.value("line", 0), testLine);
    EXPECT_EQ(body.value("column", -1), 0);
    EXPECT_EQ(body.at("source").value("path", std::string()), pSourcePath);
    EXPECT_EQ(body.at("source").value("sourceReference", 0), testSourceReference);
    ASSERT_EQ(body.at("source").at("checksums").size(), 1U);
}

// The expression parts of a logpoint message are evaluated, while the literal text is reported as is.
TEST_F(SourceBreakpointsTest, EvaluatesLogMessageExpression)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetEvaluatedValue("x", "42");
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "x = {x}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    ASSERT_EQ(GetStub().buildTextRequests.size(), 1U);
    EXPECT_EQ(GetStub().buildTextRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().buildTextRequests.at(0).pForcedThisValue, nullptr);
    EXPECT_EQ(GetStub().buildTextRequests.at(0).parts,
              (std::vector<std::pair<std::string, bool>>{{"x = ", false}, {"x", true}}));
    const json body = TakeEventBody("output");
    EXPECT_EQ(body.value("output", std::string()), "x = 42\n");
}

// A logpoint message is parsed and its special tokens are searched only once, so the stops of the same code point
// evaluate the parts that the layer keeps for the breakpoint.
TEST_F(SourceBreakpointsTest, ParsesLogMessageOnce)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{x}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);
    static_cast<void>(TakeEventBody("output"));

    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);
    static_cast<void>(TakeEventBody("output"));

    EXPECT_EQ(GetStub().textHelperCalls,
              (std::vector<std::string>{"create_parts", "apply_formats", "build_text", "build_text"}));
    EXPECT_EQ(GetStub().buildTextRequests.size(), 2U);
    EXPECT_EQ(GetStub().buildTextRequests.at(1).parts, (std::vector<std::pair<std::string, bool>>{{"x", true}}));
}

// A logpoint message that the request changes is parsed again, so the stops of the code point report the new
// message.
TEST_F(SourceBreakpointsTest, ParsesChangedLogMessage)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{x}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);
    static_cast<void>(TakeEventBody("output"));

    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{y}"));
    static_cast<void>(TakeEventBody("breakpoint")); // The changed breakpoint is reported to the client.
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_EQ(GetStub().buildTextRequests.size(), 2U);
    EXPECT_EQ(GetStub().buildTextRequests.at(1).parts, (std::vector<std::pair<std::string, bool>>{{"y", true}}));
    const json body = TakeEventBody("output");
    EXPECT_EQ(body.value("output", std::string()), "{y}\n");
}

// A logpoint message that occurs on a stop whose condition is not met is neither parsed nor reported to the client.
TEST_F(SourceBreakpointsTest, DoesNotReportLogMessageWithoutCondition)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    const std::string condition = "a == 1";
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, condition, HitCondition(), "hello"));
    SetConditionResult(condition, S_FALSE);
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(GetStub().textHelperCalls.empty());
    ExpectNoMessages();
}

// A logpoint message that occurs on a stop whose hit condition is not met is neither parsed nor reported to the
// client.
TEST_F(SourceBreakpointsTest, DoesNotReportLogMessageWithoutHitCondition)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition{HitConditionOp::EveryN, 2}, "hello"));
    SetHitConditionEnabled(1, false);
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(GetStub().textHelperCalls.empty());
    ExpectNoMessages();
}

// The source file position token of a logpoint message expands to the verbatim string literal of the path of the
// source file and the line of the breakpoint.
TEST_F(SourceBreakpointsTest, ExpandsFilePositionToken)
{
    SetSourceFile(m_fileIndex, pSourcePath);
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{$FILEPOS}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_EQ(GetStub().buildTextRequests.at(0).parts,
              (std::vector<std::pair<std::string, bool>>{{"@\"/src/Program.cs:10\"", true}}));
}

// The address token of a logpoint message expands to the verbatim string literal of the native address of the
// resolved breakpoint.
TEST_F(SourceBreakpointsTest, ExpandsAddressToken)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    GetStub().resolvedNativeAddress = testNativeAddress;
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{$ADDRESS}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_EQ(GetStub().buildTextRequests.at(0).parts,
              (std::vector<std::pair<std::string, bool>>{{"@\"0x00007ff000001000\"", true}}));
}

// The thread and the process tokens of a logpoint message expand to the pseudo-variables that the evaluator resolves
// to the IDs of the thread and of the process of the hit.
TEST_F(SourceBreakpointsTest, ExpandsThreadAndProcessTokens)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{$TID} {$PID}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_EQ(GetStub().buildTextRequests.at(0).parts,
              (std::vector<std::pair<std::string, bool>>{{"$tid", true}, {" ", false}, {"$pid", true}}));
}

// The hit count token of a logpoint message expands to the number of the hit of the breakpoint.
TEST_F(SourceBreakpointsTest, ExpandsHitCountToken)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{$HITCOUNT}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);
    EXPECT_EQ(GetStub().buildTextRequests.at(0).parts, (std::vector<std::pair<std::string, bool>>{{"1", true}}));

    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);
    EXPECT_EQ(GetStub().buildTextRequests.at(1).parts, (std::vector<std::pair<std::string, bool>>{{"2", true}}));
}

// Several special tokens of one expression part of a logpoint message expand in place, and the text between them
// stays as is.
TEST_F(SourceBreakpointsTest, ExpandsEveryTokenOfExpression)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{$HITCOUNT + $TID}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_EQ(GetStub().buildTextRequests.at(0).parts, (std::vector<std::pair<std::string, bool>>{{"1 + $tid", true}}));
}

// The function and the caller tokens of a logpoint message expand to the verbatim string literals of the display
// names of the method of the frame and of the method that called it.
TEST_F(SourceBreakpointsTest, ExpandsFunctionAndCallerTokens)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetHitDisplayMethodName("Program.ClassA.MethodA");
    SetHitCallerFrame("Program.Main");
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{$FUNCTION} {$CALLER}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_EQ(GetStub().buildTextRequests.at(0).parts,
              (std::vector<std::pair<std::string, bool>>{
                  {"@\"Program.ClassA.MethodA\"", true}, {" ", false}, {"@\"Program.Main\"", true}}));
}

// A method whose display name the debugger cannot resolve and a frame without a caller expand to the placeholders
// that the logpoint message reports instead.
TEST_F(SourceBreakpointsTest, ExpandsUnknownMethodAndCallerNames)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{$FUNCTION} {$CALLER}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_EQ(GetStub().buildTextRequests.at(0).parts,
              (std::vector<std::pair<std::string, bool>>{{"@\"[Unnamed managed method in optimized code]\"", true},
                                                         {" ", false},
                                                         {"@\"[Unknown Frame]\"", true}}));
}

// A frame whose caller the debugger cannot read expands to the placeholder of the caller name, the same way as a
// frame without a caller.
TEST_F(SourceBreakpointsTest, ExpandsUnknownCallerWithoutCallerFrame)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{$CALLER}"));
    ExpectNoMessages();
    SetHitSequencePoint();
    m_frame.getCallerResult = E_FAIL;

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_EQ(GetStub().buildTextRequests.at(0).parts,
              (std::vector<std::pair<std::string, bool>>{{"@\"[Unknown Frame]\"", true}}));
}

// The thread name token of a logpoint message expands to the verbatim string literal of the name of the thread, and
// the double quotes of the name are doubled, as the literal syntax requires.
TEST_F(SourceBreakpointsTest, EscapesQuotesOfExpandedThreadName)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetHitThreadName("Main \"worker\" thread");
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{$TNAME}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_EQ(GetStub().buildTextRequests.at(0).parts,
              (std::vector<std::pair<std::string, bool>>{{"@\"Main \"\"worker\"\" thread\"", true}}));
}

// The call stack token of a logpoint message expands to the verbatim string literal of the names of the frames of
// the thread, separated by newlines.
TEST_F(SourceBreakpointsTest, ExpandsCallStackToken)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetHitStackFrames({"Program.ClassA.MethodA", "Program.Main"});
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{$CALLSTACK}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_EQ(GetStub().buildTextRequests.at(0).parts,
              (std::vector<std::pair<std::string, bool>>{{"@\"Program.ClassA.MethodA\nProgram.Main\"", true}}));
}

// A thread whose call stack the debugger cannot retrieve reports the placeholder of the call stack in the logpoint
// message, whatever the reason of the failure is.
TEST_F(SourceBreakpointsTest, ExpandsUnknownCallStack)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{$CALLSTACK}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);
    EXPECT_EQ(GetStub().buildTextRequests.at(0).parts,
              (std::vector<std::pair<std::string, bool>>{{"@\"[Unknown Stack]\"", true}}));

    // A thread without frames reports the same placeholder.
    SetHitStackFrames({});
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);
    EXPECT_EQ(GetStub().buildTextRequests.at(1).parts,
              (std::vector<std::pair<std::string, bool>>{{"@\"[Unknown Stack]\"", true}}));
}

// The tick count token of a logpoint message expands to the number of the milliseconds that the steady clock reports,
// which is a decimal number.
TEST_F(SourceBreakpointsTest, ExpandsTickCountToken)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{$TICK}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    ASSERT_EQ(GetStub().buildTextRequests.at(0).parts.size(), 1U);
    EXPECT_TRUE(GetStub().buildTextRequests.at(0).parts.at(0).second);
    const std::string &tickCount = GetStub().buildTextRequests.at(0).parts.at(0).first;
    EXPECT_FALSE(tickCount.empty());
    EXPECT_NE(tickCount, "$TICK");
    EXPECT_EQ(tickCount.find_first_not_of("0123456789"), std::string::npos) << tickCount;
}

// A token that the layer does not support stays in the expression of the logpoint message, so the evaluator reports
// it the same way as any other unknown expression.
TEST_F(SourceBreakpointsTest, KeepsUnknownToken)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{x + $UNKNOWN}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_EQ(GetStub().buildTextRequests.at(0).parts,
              (std::vector<std::pair<std::string, bool>>{{"x + $UNKNOWN", true}}));
}

// A substituted value that looks like a special token is not expanded again, since the tokens are expanded from
// left to right.
TEST_F(SourceBreakpointsTest, DoesNotExpandSubstitutedTokenValue)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetHitDisplayMethodName("$ADDRESS");
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "{$FUNCTION}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_EQ(GetStub().buildTextRequests.at(0).parts,
              (std::vector<std::pair<std::string, bool>>{{"@\"$ADDRESS\"", true}}));
}

// The special tokens are expanded in the expression parts of a logpoint message only, so the literal text that looks
// like a token is reported as is.
TEST_F(SourceBreakpointsTest, DoesNotExpandTokensInTextParts)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, "", HitCondition(), "$HITCOUNT {$HITCOUNT}"));
    ExpectNoMessages();
    SetHitSequencePoint();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_EQ(GetStub().buildTextRequests.at(0).parts,
              (std::vector<std::pair<std::string, bool>>{{"$HITCOUNT ", false}, {"1", true}}));
}

// -----------------------------------------------------------------------------
// Session state
// -----------------------------------------------------------------------------

// A new debug session drops the source breakpoints of the previous session, and the resolved breakpoints are
// deactivated before the state is released.
TEST_F(SourceBreakpointsTest, ClearsBreakpointsOfPreviousSession)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();

    SourceBreakpoints::Initialize();
    ExpectNoMessages();

    EXPECT_EQ(GetStub().deactivateRequests.size(), 1U);
    // A stop after the initialization reports no hit and does not inspect the breakpoint of the stop.
    SetHitSequencePoint();
    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);
    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_EQ(m_hitBreakpoint.getOffsetCalls, 0U);
}

// The debug session cleanup resets the resolved breakpoints of the breakpoints that the session keeps: the resolved
// breakpoints are deactivated, the hit count starts from the first hit again, and the condition stays.
TEST_F(SourceBreakpointsTest, CleanupResetsResolvedBreakpoints)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    const std::string condition = "a == 1";
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0, condition));
    SetHitSequencePoint();
    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_OK);

    SourceBreakpoints::Cleanup();

    EXPECT_EQ(GetStub().deactivateRequests.size(), 1U);
    hitBreakpointIds.clear();
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);
    // The condition is not evaluated without a resolved breakpoint.
    EXPECT_EQ(GetStub().conditionRequests.size(), 1U);

    // The next session resolves the breakpoint of the module again, with the condition and the first hit count.
    ASSERT_EQ(SourceBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);
    static_cast<void>(TakeEventBody("breakpoint")); // The resolved breakpoint is reported to the client.
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_OK);
    ASSERT_EQ(GetStub().conditionRequests.size(), 2U);
    EXPECT_EQ(GetStub().conditionRequests.at(1).condition, condition);
    ASSERT_EQ(GetStub().hitConditionRequests.size(), 2U);
    EXPECT_EQ(GetStub().hitConditionRequests.at(1).hitCount, 1U);
}

// The debug session cleanup keeps the breakpoint that the session holds, so a request of the next session reports the
// same breakpoint ID.
TEST_F(SourceBreakpointsTest, CleanupKeepsBreakpointOfSession)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    const Breakpoint first = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();

    SourceBreakpoints::Cleanup();
    const Breakpoint second = SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));

    EXPECT_EQ(second.id, first.id);
    EXPECT_FALSE(second.verified);
    EXPECT_EQ(second.message, pNoSymbolsMessage);
    ExpectNoMessages();
}

// A breakpoint that a module unload reset is resolved again when the module is loaded again, and the client is told
// that the breakpoint is verified once more.
TEST_F(SourceBreakpointsTest, ResolvesBreakpointAgainAfterModuleUnload)
{
    SetResolution(m_fileIndex, &m_module, testMethodToken, firstIlOffset, testLine);
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();
    ASSERT_EQ(SourceBreakpoints::ManagedCallbackUnloadModule(&m_module), S_OK);
    static_cast<void>(TakeEventBody("breakpoint")); // The reset breakpoint is reported to the client.

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    ASSERT_EQ(GetStub().activateRequests.size(), 2U);
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_TRUE(breakpointBody.value("verified", false));

    SetHitSequencePoint();
    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_OK);
    EXPECT_EQ(hitBreakpointIds, std::vector<uint32_t>{1U});
}

// A module unload drops every resolved location of the module, so a module load that follows resolves the same
// locations again without keeping a stale location or adding a duplicate one. The client events of the reset and of
// the re-resolved breakpoint are covered by ResolvesBreakpointAgainAfterModuleUnload.
TEST_F(SourceBreakpointsTest, ResolvesEveryLocationAgainAfterModuleUnload)
{
    SetResolution(pSourcePath, testLine, 0, m_fileIndex,
                  {MakeLocation(&m_module, testMethodToken, firstIlOffset, testLine, 0),
                   MakeLocation(&m_module, otherMethodToken, otherIlOffset, testLine, 0)});
    SetSourceBreakpoint(true, SourceBreakpoint(testLine, 0));
    ExpectNoMessages();
    ASSERT_EQ(GetStub().activateRequests.size(), 2U);

    ASSERT_EQ(SourceBreakpoints::ManagedCallbackUnloadModule(&m_module), S_OK);

    // The unload removes every resolved location of the module, so its code points report no hit.
    ASSERT_EQ(GetStub().deactivateRequests.size(), 2U);
    static_cast<void>(TakeEventBody("breakpoint")); // The reset breakpoint is reported to the client.
    SetHitSequencePoint();
    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_FALSE);
    EXPECT_EQ(CheckBreakpointHit(&m_module, otherMethodToken, otherIlOffset, hitBreakpointIds), S_FALSE);
    EXPECT_TRUE(hitBreakpointIds.empty());

    // The module load resolves the same two locations again, so both code points report the breakpoint once.
    ASSERT_EQ(SourceBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);
    ASSERT_EQ(GetStub().activateRequests.size(), 4U);
    static_cast<void>(TakeEventBody("breakpoint")); // The re-resolved breakpoint is reported to the client.
    const std::vector<uint32_t> expectedHitBreakpointIds{1U};
    ASSERT_EQ(CheckBreakpointHit(&m_module, testMethodToken, firstIlOffset, hitBreakpointIds), S_OK);
    EXPECT_EQ(hitBreakpointIds, expectedHitBreakpointIds);
    hitBreakpointIds.clear();
    ASSERT_EQ(CheckBreakpointHit(&m_module, otherMethodToken, otherIlOffset, hitBreakpointIds), S_OK);
    EXPECT_EQ(hitBreakpointIds, expectedHitBreakpointIds);
}

} // unnamed namespace
