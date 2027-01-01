// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Stack frames of a thread (src/debugger/frames.cpp): the lookup of a single frame, the stack trace of a thread
// and the first frame of the stack trace that has source data.
//
// The frames layer walks the managed stack of a thread through the managed debugging API: it enumerates the
// chains and the frames, hides the frames that the debugger does not show (the state machine kickoff methods,
// the methods and the types marked with StackTraceHiddenAttribute, the async method builder frames, the internal
// frames of the middle of the stack and the unmapped IL frames), collapses a run of non-user frames into a single
// "[External Code]" frame when Just My Code is enabled, and reports the call stack of a rethrown exception before
// the frames of the thread. The managed debugging API is served by the doubles of frames_test_util.h, the method
// names and the exception value by the doubles of frames_test_stub.cpp, and the source locations by the real
// debug info layer, which is driven by the doubles of debuginfo_test_stub.h.
//
// The frames layer is compiled into the test executable with GetFirstStackFrameWithSource() renamed (see
// unit-tests/CMakeLists.txt), because the callbacks queue tests double that function. The names of the frames layer
// functions in this file are the names of the real layer.

#include "config/config.h"
#include "debugger/frames.h"
#include "debuginfo/debuginfo.h"
#include "metadata/attributes.h"
#include "unit-tests/debugger/frames_test_util.h"
#include "unit-tests/debuginfo/debuginfo_test_stub.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <gtest/gtest.h>
#include <string>
#include <utility>
#include <vector>

namespace
{

namespace Config = DNCDbg::Config;
namespace DebugInfo = DNCDbg::DebugInfo;
namespace PDB = DNCDbg::PDB;

using DNCDbg::DebuggerAttribute;
using DNCDbg::FrameId;
using DNCDbg::FrameLevel;
using DNCDbg::StackFrame;
using DNCDbg::ThreadId;
using DNCDbg::ToRelease;

using FramesTestUtil::ExceptionCallStackFrame;
using FramesTestUtil::FakeChain;
using FramesTestUtil::FakeClass;
using FramesTestUtil::FakeCode;
using FramesTestUtil::FakeFrame;
using FramesTestUtil::FakeFunction;
using FramesTestUtil::FakeModule;
using FramesTestUtil::FakeThread;
using FramesTestUtil::FakeValue;
using FramesTestUtil::FrameKind;
using FramesTestUtil::FramesStub;

using MetadataTestUtil::FakeMetaDataImport;

// Returns the state of the doubles of the frames tests: the names, the exception value and the source
// references of the tests.
[[nodiscard]] FramesStub &GetFramesStub()
{
    return FramesTestUtil::GetStub();
}

// Returns the state of the doubles of the debug info layer, which serves the source locations of the frames.
[[nodiscard]] DebugInfoTestUtil::DebugInfoStub &GetDebugInfoStub()
{
    return DebugInfoTestUtil::GetStub();
}

// The thread ID and the module addresses of the tests.
constexpr int testThreadId = 100;
constexpr CORDB_ADDRESS firstModAddress = DebugInfoTestUtil::firstModAddress;
constexpr CORDB_ADDRESS secondModAddress = DebugInfoTestUtil::secondModAddress;

// The method tokens of the methods under test.
constexpr mdMethodDef firstMethodToken = static_cast<mdMethodDef>(TokenFromRid(1, mdtMethodDef));
constexpr mdMethodDef secondMethodToken = static_cast<mdMethodDef>(TokenFromRid(2, mdtMethodDef));
constexpr mdMethodDef thirdMethodToken = static_cast<mdMethodDef>(TokenFromRid(3, mdtMethodDef));
constexpr mdMethodDef exceptionMethodToken = static_cast<mdMethodDef>(TokenFromRid(4, mdtMethodDef));

// The display method names of the methods under test.
constexpr const char *pFirstMethodName = "Namespace.Type.FirstMethod()";
constexpr const char *pSecondMethodName = "Namespace.Type.SecondMethod()";
constexpr const char *pThirdMethodName = "Namespace.Type.ThirdMethod()";
constexpr const char *pExceptionMethodName = "Namespace.Type.ThrowingMethod()";
constexpr const char *pUnnamedMethodName = "[Unnamed managed method in optimized code]";

// The PDB of the tests, its source file and the checksum of the source file.
constexpr const char *pTestPdbPath = "/pdbs/test.pdb";
constexpr const char *pSourceFilePath = "/src/Program.cs";
constexpr const char *pSourceFileAlgorithm = "SHA256";
constexpr const char *pSourceFileChecksum = "AABBCCDD";

// The sequence point of the source file and the source reference of the tests.
constexpr int32_t firstSourceLine = 10;
constexpr int32_t firstSourceColumn = 5;
constexpr int32_t lastSourceLine = 12;
constexpr int32_t lastSourceColumn = 6;
constexpr int32_t testSourceReference = 3;

// The address of the native code of the methods under test, the offset of the instruction pointer inside the
// code and the native instruction pointer of the frames.
constexpr CORDB_ADDRESS testCodeAddress = 0x10001000U;
constexpr uint32_t testCodeOffset = 0x20U;
constexpr CORDB_ADDRESS testFrameIp = testCodeAddress + testCodeOffset;

// The IL offset that the IL-to-native mapping of the native code of the methods under test reports for the
// instruction pointer of the frames.
constexpr uint32_t testIlOffset = 7;

// The IL offsets of the mapping entries of the IL-to-native mapping that the tests build.
constexpr uint32_t firstMappingIlOffset = 10;
constexpr uint32_t secondMappingIlOffset = 20;
constexpr uint32_t thirdMappingIlOffset = 30;

// The native offsets of the boundaries of the IL-to-native mapping that MakeIlToNativeMap() builds.
constexpr uint32_t mappingStartOffset = 0;
constexpr uint32_t prologStartOffset = 4;
constexpr uint32_t firstRangeStartOffset = 8;
constexpr uint32_t epilogueStartOffset = 16;
constexpr uint32_t secondRangeStartOffset = 20;
constexpr uint32_t thirdRangeStartOffset = 32;
constexpr uint32_t mappingEndOffset = 48;

// The native offsets of the instruction pointers of the foreign exception frames of the tests: inside the range of
// the runtime marker of the prolog, inside the range of the epilogue and inside the second range of IL code.
constexpr uint32_t prologMarkerOffset = 6;
constexpr uint32_t epilogueMarkerOffset = 18;
constexpr uint32_t secondRangeOffset = 24;

// The MVID of the metadata of the modules under test, and the module ID that the frames layer reports for it.
constexpr GUID testMvid{0x01020304U, 0x0506U, 0x0708U, {0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10}};
constexpr const char *pTestModuleId = "01020304-0506-0708-090a-0b0c0d0e0f10";

// The frames that the JIT did not compile are reported with these names.
constexpr const char *pExternalCodeName = "[External Code]";
constexpr const char *pClrNativeFrameName = "[CLR Native Frame]";
constexpr const char *pUnknownFrameName = "[Unknown Frame]";
constexpr const char *pTruncatedStackTraceName = "[Truncated Stack Trace]";

// The prefix of the names of the foreign exception frames.
constexpr const char *pExceptionFramePrefix = "[Exception] ";

// Builds a sequence point of the source file with the document index `sourceFileIndex` and the given location.
[[nodiscard]] PDB::SequencePoint MakeSequencePoint(int32_t startLine, int32_t startColumn, int32_t endLine,
                                                   int32_t endColumn, uint32_t sourceFileIndex = 0)
{
    PDB::SequencePoint sequencePoint;
    sequencePoint.startLine = startLine;
    sequencePoint.startColumn = startColumn;
    sequencePoint.endLine = endLine;
    sequencePoint.endColumn = endColumn;
    sequencePoint.sourceFileIndex = sourceFileIndex;
    return sequencePoint;
}

// Builds an IL-to-native mapping entry of the native code range [nativeStartOffset, nativeEndOffset) of the IL
// offset `ilOffset`.
[[nodiscard]] COR_DEBUG_IL_TO_NATIVE_MAP MakeMappingEntry(uint32_t ilOffset, uint32_t nativeStartOffset,
                                                          uint32_t nativeEndOffset)
{
    COR_DEBUG_IL_TO_NATIVE_MAP entry;
    entry.ilOffset = ilOffset;
    entry.nativeStartOffset = nativeStartOffset;
    entry.nativeEndOffset = nativeEndOffset;
    return entry;
}

// Builds the IL-to-native mapping of the native code of the methods under test: the runtime markers of the CLR
// come first, then the IL code and its epilogue.
[[nodiscard]] std::vector<COR_DEBUG_IL_TO_NATIVE_MAP> MakeIlToNativeMap()
{
    return {MakeMappingEntry(static_cast<uint32_t>(NO_MAPPING), mappingStartOffset, prologStartOffset),
            MakeMappingEntry(static_cast<uint32_t>(PROLOG), prologStartOffset, firstRangeStartOffset),
            MakeMappingEntry(firstMappingIlOffset, firstRangeStartOffset, epilogueStartOffset),
            MakeMappingEntry(static_cast<uint32_t>(EPILOG), epilogueStartOffset, secondRangeStartOffset),
            MakeMappingEntry(secondMappingIlOffset, secondRangeStartOffset, thirdRangeStartOffset),
            MakeMappingEntry(thirdMappingIlOffset, thirdRangeStartOffset, mappingEndOffset)};
}

// The fixture of the frames tests. The frames layer, the debug info layer, the known frame IDs and the stub
// state are global, so every test starts and ends with that state cleared.
class FramesTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetFramesStub() = FramesStub{};
        GetDebugInfoStub() = DebugInfoTestUtil::DebugInfoStub{};
        FrameId::Cleanup();
        Config::Initialize({});
        // Just My Code is enabled in the debugger by default, since the debugger options come from the DAP "launch"
        // request. The tests that are not about Just My Code run without it, so every frame of the stack is
        // reported.
        Config::SetJustMyCode(false);
        DebugInfo::Initialize();
        m_metaDataImport.mvid = testMvid;
    }

    void TearDown() override
    {
        // The loaded symbols own the PDB handles that the debug info stub created, so the symbols are released
        // before the stub drops the PDB images.
        DebugInfo::Cleanup();
        FrameId::Cleanup();
        GetFramesStub() = FramesStub{};
        GetDebugInfoStub() = DebugInfoTestUtil::DebugInfoStub{};
        Config::Initialize({});
        Config::SetJustMyCode(false);
    }

  public:

    // Returns the stack trace that GetStackFrames() reports for the fake thread. The frames layer reports a
    // failure of the stack enumeration as an empty stack trace, so the call always succeeds.
    [[nodiscard]] std::vector<StackFrame> TakeStackFrames(FrameLevel startFrame = FrameLevel{0}, unsigned maxFrames = 0)
    {
        std::vector<StackFrame> stackFrames;
        EXPECT_EQ(GetStackFrames(&m_thread, m_threadId, startFrame, maxFrames, stackFrames), S_OK);
        return stackFrames;
    }

    // Adds a module of the fake debuggee with the given base address and the metadata import of the fixture.
    FakeModule &AddModule(CORDB_ADDRESS baseAddress)
    {
        m_modules.emplace_back();
        FakeModule &module = m_modules.back();
        module.baseAddress = baseAddress;
        module.pMetaDataImport = &m_metaDataImport;
        return module;
    }

    // Adds a function of the module and, when the display method name is not empty, registers the display method
    // name that the frames layer resolves for the method. An empty name makes the name resolution fail, the same
    // way as a method without debug info.
    FakeFunction &AddFunction(FakeModule &module, mdMethodDef methodToken, const std::string &displayMethodName)
    {
        m_functions.emplace_back();
        FakeFunction &function = m_functions.back();
        function.pModule = &module;
        function.token = methodToken;
        module.functions.emplace(methodToken, &function);
        if (!displayMethodName.empty())
        {
            GetFramesStub().displayMethodNames[methodToken] = displayMethodName;
        }

        return function;
    }

    // Adds the native code of the function at the given address.
    FakeCode &AddCode(FakeFunction &function, CORDB_ADDRESS address)
    {
        m_codes.emplace_back();
        FakeCode &code = m_codes.back();
        code.address = address;
        function.pNativeCode = &code;
        return code;
    }

    // Sets the class that declares the function.
    FakeClass &SetClass(FakeFunction &function, mdTypeDef typeDefToken)
    {
        m_classes.emplace_back();
        FakeClass &cls = m_classes.back();
        cls.pModule = function.pModule;
        cls.token = typeDefToken;
        function.pClass = &cls;
        return cls;
    }

    // Sets the class that declares the method of the frame.
    FakeClass &SetClass(FakeFrame &frame, mdTypeDef typeDefToken)
    {
        return SetClass(*frame.pFunction, typeDefToken);
    }

    // Adds a frame of the given kind.
    FakeFrame &AddFrame(FrameKind kind)
    {
        m_frames.emplace_back();
        FakeFrame &frame = m_frames.back();
        frame.SetKind(kind);
        return frame;
    }

    // Adds a managed (JIT compiled) frame of the method of the module, with the native code of the method and the
    // instruction pointer of the frame inside that code. `userCode` is the Just My Code status of the method.
    FakeFrame &AddManagedFrame(FakeModule &module, mdMethodDef methodToken, const std::string &displayMethodName,
                               bool userCode = true)
    {
        FakeFunction &function = AddFunction(module, methodToken, displayMethodName);
        function.jmcStatus = userCode ? TRUE : FALSE;
        AddCode(function, testCodeAddress);

        FakeFrame &frame = AddFrame(FrameKind::Managed);
        frame.pFunction = &function;
        frame.functionToken = methodToken;
        frame.nativeOffset = testCodeOffset;
        return frame;
    }

    // Adds the function of a method of the fake module, with the native code of the method and the IL-to-native
    // mapping that resolves the native instruction pointers of the frames inside the code. The function serves
    // the methods of the frames of a rethrown exception, which the frames layer addresses by the native
    // instruction pointer of the frame.
    FakeFunction &AddCodeFunction(FakeModule &module, mdMethodDef methodToken, const std::string &displayMethodName)
    {
        FakeFunction &function = AddFunction(module, methodToken, displayMethodName);
        FakeCode &code = AddCode(function, testCodeAddress);
        code.ilToNativeMap.push_back(MakeMappingEntry(testIlOffset, 0, testCodeOffset + 1));

        return function;
    }

    // Adds an internal frame of the given internal frame type.
    FakeFrame &AddInternalFrame(CorDebugInternalFrameType frameType)
    {
        FakeFrame &frame = AddFrame(FrameKind::Internal);
        frame.internalFrameType = frameType;
        return frame;
    }

    // Adds a chain of the fake thread that enumerates the given frames: the active frame first.
    FakeChain &AddChain(std::vector<FakeFrame *> frames, bool isManaged = true)
    {
        m_chains.emplace_back();
        FakeChain &chain = m_chains.back();
        chain.frames = std::move(frames);
        chain.isManaged = isManaged;
        m_thread.chains.push_back(&chain);
        return chain;
    }

    // Loads the symbols of a module with the given address into the debug info layer, so the frames layer
    // resolves the sequence points and the source files of the frames of the module. The PDB of the module has
    // the given source file, and the PDB reader reports `sequencePoint` for every sequence point lookup.
    void AddModuleSymbols(CORDB_ADDRESS modAddress, DebugInfoTestUtil::StubSourceFile sourceFile,
                          const PDB::SequencePoint &sequencePoint)
    {
        DebugInfoTestUtil::AddLoadedModule(pTestPdbPath, {std::move(sourceFile)}, modAddress);
        GetDebugInfoStub().sequencePoint = sequencePoint;
    }

    // Loads the symbols of a module with the given address into the debug info layer. The PDB of the module has
    // the single source file of the tests, and the PDB reader reports `sequencePoint` for every sequence point
    // lookup.
    void AddModuleSymbols(CORDB_ADDRESS modAddress, const PDB::SequencePoint &sequencePoint)
    {
        AddModuleSymbols(modAddress, {pSourceFilePath, pSourceFileAlgorithm, pSourceFileChecksum}, sequencePoint);
    }

    // Registers the source reference that the source reference layer reports for the source file with the
    // document index `sourceFileIndex` of the module at `modAddress`. The path replaces the path read from the
    // PDB only when it is not empty.
    void AddSourceReference(CORDB_ADDRESS modAddress, uint32_t sourceFileIndex, int32_t sourceReference,
                            std::string sourceFilePath = {})
    {
        GetFramesStub().sourceReferenceEntries.push_back(
            {PDB::GlobalFileIndex{modAddress, sourceFileIndex}, sourceReference, std::move(sourceFilePath)});
    }

    // Sets the current exception of the fake thread: the exception object reports the given call stack, and the
    // thread reports that the exception is unhandled. Returns the value of the exception object.
    FakeValue &SetException(std::vector<ExceptionCallStackFrame> callStack)
    {
        m_values.emplace_back();
        FakeValue &exceptionValue = m_values.back();
        exceptionValue.exceptionCallStack = std::move(callStack);
        m_thread.hasUnhandledExceptionResult = S_OK;
        m_thread.pCurrentException = &exceptionValue;
        return exceptionValue;
    }

    // Sets up an exception of the fake thread with a single foreign frame: the frame of the native instruction
    // pointer `ip` of the method of the module. Returns the IL offset that the frames layer resolved from the native
    // instruction pointer of the frame.
    [[nodiscard]] uint32_t TakeForeignExceptionFrameIlOffset(FakeModule &module, mdMethodDef methodToken,
                                                             CORDB_ADDRESS ip)
    {
        // The debug info layer resolves the sequence point of a frame for a module with symbols only, and the
        // sequence point is requested with the IL offset that the frames layer resolved from the native instruction
        // pointer of the frame.
        AddModuleSymbols(module.baseAddress,
                         MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
        SetException({ExceptionCallStackFrame{&module, ip, methodToken, true}});

        const std::vector<StackFrame> stackFrames = TakeStackFrames();
        EXPECT_EQ(stackFrames.size(), 1U);
        if (GetDebugInfoStub().getSequencePointRequests.size() != 1U)
        {
            ADD_FAILURE() << "The frames layer did not resolve the sequence point of the foreign frame";
            return 0;
        }

        return GetDebugInfoStub().getSequencePointRequests.at(0).ilOffset;
    }

    // Adds the StackTraceHiddenAttribute to the metadata import and returns the token of the attribute
    // constructor, which the custom attributes of the methods and of the classes take.
    mdMemberRef AddStackTraceHiddenAttribute()
    {
        const mdTypeDef attributeType = m_metaDataImport.AddTypeDef(DebuggerAttribute::GetStackTraceHidden());
        return m_metaDataImport.AddMemberRef(attributeType, W(".ctor"));
    }

    // The ID of the thread under test, which the frames of the stack trace belong to.
    ThreadId m_threadId{testThreadId};

    // The thread under test and the metadata import of the modules of the fake debuggee.
    FakeThread m_thread;
    FakeMetaDataImport m_metaDataImport;

    // The objects of the fake debuggee. The containers are std::deque, because the tests keep pointers to the
    // objects while more objects are added.
    std::deque<FakeModule> m_modules;
    std::deque<FakeFunction> m_functions;
    std::deque<FakeCode> m_codes;
    std::deque<FakeClass> m_classes;
    std::deque<FakeFrame> m_frames;
    std::deque<FakeChain> m_chains;
    std::deque<FakeValue> m_values;
};

// -----------------------------------------------------------------------------
// GetFrameAt()
// -----------------------------------------------------------------------------

TEST_F(FramesTest, ReturnsActiveFrameOfLevelZeroWhenJustMyCodeIsDisabled)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &activeFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    m_thread.pActiveFrame = activeFrame.AsFrame();

    // The thread has no chains, so the frame can only come from the active frame of the thread.
    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), activeFrame.AsFrame());
}

TEST_F(FramesTest, FallsBackToWalkWhenThreadHasNoActiveFrame)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &firstFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeFrame &secondFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    AddChain({&firstFrame, &secondFrame});

    // The thread reports that it has no active frame, which is a success of the managed debugging API, so the
    // frames layer walks the chains of the thread.
    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), firstFrame.AsFrame());
}

TEST_F(FramesTest, FallsBackToWalkWhenActiveFrameCannotBeRead)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &firstFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    m_thread.pActiveFrame = firstFrame.AsFrame();
    m_thread.getActiveFrameResult = E_FAIL;
    AddChain({&firstFrame});

    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), firstFrame.AsFrame());
}

TEST_F(FramesTest, WalksFramesOfAllManagedChains)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &firstFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeFrame &secondFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    AddChain({&firstFrame});
    AddChain({&secondFrame});

    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{1}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), secondFrame.AsFrame());
}

TEST_F(FramesTest, SkipsChainsThatCannotBeEnumerated)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &firstFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeFrame &secondFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    FakeFrame &thirdFrame = AddManagedFrame(module, thirdMethodToken, pThirdMethodName);
    FakeFrame &fourthFrame = AddManagedFrame(module, exceptionMethodToken, pExceptionMethodName);

    // An unmanaged chain, a chain whose managed state cannot be read and a chain whose frames cannot be
    // enumerated are skipped.
    AddChain({&firstFrame}, false);
    AddChain({&secondFrame}).isManagedResult = E_FAIL;
    FakeChain &failingChain = AddChain({&thirdFrame});
    failingChain.enumerateFramesResult = E_FAIL;
    AddChain({&fourthFrame});

    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), fourthFrame.AsFrame());
}

TEST_F(FramesTest, RejectsLevelsOfFramesThatAreNotManaged)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &nativeFrame = AddFrame(FrameKind::Native);
    FakeFrame &internalFrame = AddInternalFrame(STUBFRAME_FUNC_EVAL);
    FakeFrame &managedFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&nativeFrame, &internalFrame, &managedFrame});

    // The native frame and the internal frame are reported as the frames of level 0 and level 1, but only a
    // managed frame can be returned to the caller.
    ToRelease<ICorDebugFrame> trFrame;
    EXPECT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), E_FAIL);
    EXPECT_EQ(trFrame.GetPtr(), nullptr);

    EXPECT_EQ(GetFrameAt(&m_thread, FrameLevel{1}, &trFrame), E_FAIL);
    EXPECT_EQ(trFrame.GetPtr(), nullptr);

    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{2}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), managedFrame.AsFrame());
}

TEST_F(FramesTest, RejectsFrameLevelPastTheStackTraceLimit)
{
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "3"}});
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &firstFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeFrame &secondFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    FakeFrame &thirdFrame = AddManagedFrame(module, thirdMethodToken, pThirdMethodName);
    FakeFrame &fourthFrame = AddManagedFrame(module, exceptionMethodToken, pExceptionMethodName);
    AddChain({&firstFrame, &secondFrame, &thirdFrame, &fourthFrame});

    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{2}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), thirdFrame.AsFrame());

    // The stack trace limit is 3, so the frame of level 3 is not part of the stack trace.
    trFrame.Free();
    EXPECT_EQ(GetFrameAt(&m_thread, FrameLevel{3}, &trFrame), E_FAIL);
    EXPECT_EQ(trFrame.GetPtr(), nullptr);
}

TEST_F(FramesTest, RejectsLevelOfCollapsedExternalFrameWithJustMyCode)
{
    Config::SetJustMyCode(true);
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &firstFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName, false);
    FakeFrame &userFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    AddChain({&firstFrame, &userFrame});

    // The first frame is not user code, so it is collapsed into the "[External Code]" frame of level 0, which
    // has no frame object to report.
    ToRelease<ICorDebugFrame> trFrame;
    EXPECT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), E_FAIL);
    EXPECT_EQ(trFrame.GetPtr(), nullptr);

    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{1}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), userFrame.AsFrame());
}

TEST_F(FramesTest, WalksFramesWhenJustMyCodeCollapsesNothing)
{
    Config::SetJustMyCode(true);
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &firstFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeFrame &secondFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    AddChain({&firstFrame, &secondFrame});

    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{1}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), secondFrame.AsFrame());
}

TEST_F(FramesTest, ReportsFailureWhenThreadHasNoFrames)
{
    ToRelease<ICorDebugFrame> trFrame;
    EXPECT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), E_FAIL);
    EXPECT_EQ(trFrame.GetPtr(), nullptr);
}

TEST_F(FramesTest, ClearsOutputFrameWhenFrameIsNotFound)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &frame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);

    // The output is defined even when the frame is not found: the value that the caller passed is replaced.
    ICorDebugFrame *pStaleFrame = frame.AsFrame();
    EXPECT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &pStaleFrame), E_FAIL);
    EXPECT_EQ(pStaleFrame, nullptr);
}

TEST_F(FramesTest, ReportsFailureWhenStackEnumerationFails)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &frame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&frame});
    m_thread.enumerateChainsResult = E_FAIL;

    ToRelease<ICorDebugFrame> trFrame;
    EXPECT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), E_FAIL);
    EXPECT_EQ(trFrame.GetPtr(), nullptr);
}

TEST_F(FramesTest, ReportsFailureWhenFrameEnumerationFails)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &frame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeChain &chain = AddChain({&frame});
    chain.frameEnum.nextResult = E_FAIL;

    ToRelease<ICorDebugFrame> trFrame;
    EXPECT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), E_FAIL);
    EXPECT_EQ(trFrame.GetPtr(), nullptr);
}

TEST_F(FramesTest, SkipsRuntimeUnwindableFrames)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &unwindableFrame = AddFrame(FrameKind::RuntimeUnwindable);
    FakeFrame &managedFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&unwindableFrame, &managedFrame});

    // A runtime-unwindable frame is not reported as a stack frame, so the managed frame is the frame of level 0.
    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), managedFrame.AsFrame());
}

TEST_F(FramesTest, SkipsFramesWithUnmappedInstructionPointer)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &unmappedFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    unmappedFrame.mappingResult = MAPPING_UNMAPPED_ADDRESS;
    FakeFrame &noInfoFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    noInfoFrame.mappingResult = MAPPING_NO_INFO;
    FakeFrame &mappedFrame = AddManagedFrame(module, thirdMethodToken, pThirdMethodName);
    AddChain({&unmappedFrame, &noInfoFrame, &mappedFrame});

    // The frames whose instruction pointer does not map to an IL offset belong to the runtime stubs.
    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), mappedFrame.AsFrame());
}

TEST_F(FramesTest, SkipsStateMachineKickoffMethods)
{
    GetDebugInfoStub().kickoffToMoveNext[firstMethodToken] = secondMethodToken;
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &kickoffFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeFrame &moveNextFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    AddChain({&kickoffFrame, &moveNextFrame});

    // The kickoff method of an async state machine is hidden, the MoveNext method of the state machine is not.
    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), moveNextFrame.AsFrame());
}

TEST_F(FramesTest, SkipsStackTraceHiddenMethods)
{
    const mdMemberRef hiddenAttributeCtor = AddStackTraceHiddenAttribute();
    m_metaDataImport.AddCustomAttribute(firstMethodToken, hiddenAttributeCtor, {});
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &hiddenFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeFrame &visibleFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    AddChain({&hiddenFrame, &visibleFrame});

    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), visibleFrame.AsFrame());
}

TEST_F(FramesTest, SkipsStackTraceHiddenClasses)
{
    const mdTypeDef classToken = m_metaDataImport.AddTypeDef(W("Namespace.Type"));
    const mdMemberRef hiddenAttributeCtor = AddStackTraceHiddenAttribute();
    m_metaDataImport.AddCustomAttribute(classToken, hiddenAttributeCtor, {});
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &hiddenFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    SetClass(hiddenFrame, classToken);
    FakeFrame &visibleFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    AddChain({&hiddenFrame, &visibleFrame});

    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), visibleFrame.AsFrame());
}

TEST_F(FramesTest, ReportsFramesWhoseMetadataIsUnavailable)
{
    FakeModule &firstModule = AddModule(firstModAddress);
    FakeFrame &noModuleFrame = AddManagedFrame(firstModule, firstMethodToken, pFirstMethodName);
    noModuleFrame.pFunction->getModuleResult = E_FAIL;
    FakeModule &secondModule = AddModule(secondModAddress);
    FakeFrame &noMetadataFrame = AddManagedFrame(secondModule, secondMethodToken, pSecondMethodName);
    secondModule.getMetaDataInterfaceResult = E_FAIL;
    AddChain({&noModuleFrame, &noMetadataFrame});

    // A frame whose metadata cannot be read is reported: it cannot be checked for StackTraceHiddenAttribute.
    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), noModuleFrame.AsFrame());

    trFrame.Free();
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{1}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), noMetadataFrame.AsFrame());
}

TEST_F(FramesTest, ReportsFrameWhoseIlOffsetCannotBeRead)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &frame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    frame.getIpResult = E_FAIL;
    AddChain({&frame});

    // The frame is reported without source data when its IL offset cannot be read.
    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
    EXPECT_EQ(stackFrames.at(0).moduleId, pTestModuleId);
    EXPECT_TRUE(stackFrames.at(0).source.IsNull());
}

TEST_F(FramesTest, ReportsFramesWhoseTokensCannotBeRead)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &noFunctionTokenFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    noFunctionTokenFrame.pFunction->getTokenResult = E_FAIL;
    FakeFrame &noClassTokenFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    FakeClass &cls = SetClass(noClassTokenFrame, m_metaDataImport.AddTypeDef(W("Namespace.Type")));
    cls.getTokenResult = E_FAIL;
    AddChain({&noFunctionTokenFrame, &noClassTokenFrame});

    // A frame whose tokens cannot be read cannot be checked for StackTraceHiddenAttribute, so it is reported.
    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 2U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
    EXPECT_EQ(stackFrames.at(1).name, pSecondMethodName);
}

TEST_F(FramesTest, SkipsAsyncMethodBuilderFrames)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &coreFrame =
        AddManagedFrame(module, firstMethodToken, "System.Runtime.CompilerServices.AsyncMethodBuilderCore.Start()");
    FakeFrame &taskFrame = AddManagedFrame(
        module, secondMethodToken, "System.Runtime.CompilerServices.AsyncTaskMethodBuilder.AwaitUnsafeOnCompleted()");
    FakeFrame &userFrame = AddManagedFrame(module, thirdMethodToken, pThirdMethodName);
    AddChain({&coreFrame, &taskFrame, &userFrame});

    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), userFrame.AsFrame());
}

TEST_F(FramesTest, SkipsActiveFrameOfThreadWithForeignExceptionFrame)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &activeFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    m_thread.pActiveFrame = activeFrame.AsFrame();
    AddChain({&activeFrame});
    AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);

    // The exception of the thread was rethrown, so the frames of its original thread are reported before the
    // frames of the thread: the active frame cannot be reported for level 0.
    SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});

    ToRelease<ICorDebugFrame> trFrame;
    EXPECT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), E_FAIL);
    EXPECT_EQ(trFrame.GetPtr(), nullptr);
}

TEST_F(FramesTest, ReportsActiveFrameOfThreadWithExceptionWithoutForeignFrames)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &activeFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    m_thread.pActiveFrame = activeFrame.AsFrame();

    // The exception was thrown by the thread itself, so the stack trace of the thread is reported as is.
    SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, false}});

    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), activeFrame.AsFrame());
}

TEST_F(FramesTest, ReportsActiveFrameWhenThreadStateInterfaceIsUnavailable)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &activeFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    m_thread.pActiveFrame = activeFrame.AsFrame();
    SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});
    m_thread.supportsThread4 = false;

    // The state of the exception cannot be read without ICorDebugThread4, so the stack trace of the exception
    // is unknown.
    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), activeFrame.AsFrame());
}

TEST_F(FramesTest, ReportsActiveFrameWhenExceptionValueCannotBeRead)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &activeFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    m_thread.pActiveFrame = activeFrame.AsFrame();

    // The thread reports an unhandled exception, but it has no current exception value.
    m_thread.hasUnhandledExceptionResult = S_OK;

    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), activeFrame.AsFrame());
}

TEST_F(FramesTest, ReportsActiveFrameWhenExceptionValueIsNotAnExceptionObject)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &activeFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    m_thread.pActiveFrame = activeFrame.AsFrame();
    FakeValue &exceptionValue =
        SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});
    exceptionValue.supportsExceptionObject = false;

    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), activeFrame.AsFrame());
}

TEST_F(FramesTest, ReportsActiveFrameWhenExceptionDereferenceFails)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &activeFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    m_thread.pActiveFrame = activeFrame.AsFrame();
    SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});
    GetFramesStub().dereferenceAndUnboxValueResult = E_FAIL;

    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), activeFrame.AsFrame());
}

TEST_F(FramesTest, ReportsActiveFrameWhenExceptionCallStackCannotBeEnumerated)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &activeFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    m_thread.pActiveFrame = activeFrame.AsFrame();
    FakeValue &exceptionValue =
        SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});
    exceptionValue.enumerateExceptionCallStackResult = E_FAIL;

    // The call stack of the exception cannot be read, so the exception is not known to have foreign frames.
    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), activeFrame.AsFrame());
}

TEST_F(FramesTest, ReportsActiveFrameWhenExceptionCallStackEnumerationFails)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &activeFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    m_thread.pActiveFrame = activeFrame.AsFrame();
    FakeValue &exceptionValue =
        SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});
    exceptionValue.callStackEnum.nextResult = E_FAIL;

    // The frames of the call stack cannot be enumerated, so the exception is not known to have foreign frames.
    ToRelease<ICorDebugFrame> trFrame;
    ASSERT_EQ(GetFrameAt(&m_thread, FrameLevel{0}, &trFrame), S_OK);
    EXPECT_EQ(trFrame.GetPtr(), activeFrame.AsFrame());
}

// -----------------------------------------------------------------------------
// GetStackFrames()
// -----------------------------------------------------------------------------

TEST_F(FramesTest, ReportsManagedFrameWithSourceLocation)
{
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference);

    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &frame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    frame.ilOffset = testIlOffset;
    AddChain({&frame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);

    const StackFrame &stackFrame = stackFrames.at(0);
    EXPECT_EQ(stackFrame.id, FrameId(m_threadId, FrameLevel{0}));
    EXPECT_EQ(stackFrame.name, pFirstMethodName);
    EXPECT_EQ(stackFrame.presentationHint, "normal");
    EXPECT_EQ(stackFrame.source.path, pSourceFilePath);
    EXPECT_EQ(stackFrame.source.name, "Program.cs");
    EXPECT_EQ(stackFrame.source.sourceReference, testSourceReference);
    ASSERT_EQ(stackFrame.source.checksums.size(), 1U);
    EXPECT_EQ(stackFrame.source.checksums.at(0).algorithm, pSourceFileAlgorithm);
    EXPECT_EQ(stackFrame.source.checksums.at(0).checksum, pSourceFileChecksum);
    EXPECT_EQ(stackFrame.line, firstSourceLine);
    EXPECT_EQ(stackFrame.column, firstSourceColumn);
    EXPECT_EQ(stackFrame.endLine, lastSourceLine);
    EXPECT_EQ(stackFrame.endColumn, lastSourceColumn);
    EXPECT_EQ(stackFrame.moduleId, pTestModuleId);
    EXPECT_EQ(stackFrame.instructionPointerReference, "0x0000000010001020");

    // The sequence point is resolved by the IL offset of the instruction pointer of the frame.
    ASSERT_EQ(GetDebugInfoStub().getSequencePointRequests.size(), 1U);
    const DebugInfoTestUtil::DebugInfoStub::MethodRequest &request = GetDebugInfoStub().getSequencePointRequests.at(0);
    EXPECT_EQ(request.methodToken, firstMethodToken);
    EXPECT_EQ(request.ilOffset, testIlOffset);
}

TEST_F(FramesTest, ReportsManagedFrameWithoutSourceWhenSequencePointLookupFails)
{
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    GetDebugInfoStub().getSequencePointResult = E_FAIL;

    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &frame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&frame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);

    const StackFrame &stackFrame = stackFrames.at(0);
    EXPECT_EQ(stackFrame.name, pFirstMethodName);
    EXPECT_TRUE(stackFrame.source.IsNull());
    EXPECT_TRUE(stackFrame.source.checksums.empty());
    EXPECT_EQ(stackFrame.line, 0);
    EXPECT_EQ(stackFrame.endLine, 0);
    // The module of the frame is read from the metadata, so the frame still has its module ID.
    EXPECT_EQ(stackFrame.moduleId, pTestModuleId);
}

TEST_F(FramesTest, ReportsManagedFrameWithoutChecksum)
{
    AddModuleSymbols(firstModAddress, {pSourceFilePath, "", ""},
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference);

    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &frame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&frame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);

    // A source file of a PDB without a hash has no checksum, so the frame does not report an empty checksum.
    const StackFrame &stackFrame = stackFrames.at(0);
    EXPECT_EQ(stackFrame.source.path, pSourceFilePath);
    EXPECT_TRUE(stackFrame.source.checksums.empty());
}

TEST_F(FramesTest, ReportsManagedFrameWithoutModuleIdWhenMvidCannotBeRead)
{
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference);
    m_metaDataImport.getScopePropsResult = E_FAIL;

    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &frame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&frame});

    // The module ID cannot be read, but the rest of the source location of the frame is reported.
    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    const StackFrame &stackFrame = stackFrames.at(0);
    EXPECT_EQ(stackFrame.name, pFirstMethodName);
    EXPECT_EQ(stackFrame.source.path, pSourceFilePath);
    EXPECT_EQ(stackFrame.line, firstSourceLine);
    EXPECT_TRUE(stackFrame.moduleId.empty());
}

TEST_F(FramesTest, ReportsSourcePathCorrectedBySourceReferenceLayer)
{
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference, "https://example.com/src/Program.cs");

    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &frame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&frame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);

    const StackFrame &stackFrame = stackFrames.at(0);
    EXPECT_EQ(stackFrame.source.path, "https://example.com/src/Program.cs");
    EXPECT_EQ(stackFrame.source.name, "Program.cs");
    EXPECT_EQ(stackFrame.source.sourceReference, testSourceReference);
}

TEST_F(FramesTest, ReportsUnnamedMethodWhenMethodNameCannotBeResolved)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &frame = AddManagedFrame(module, firstMethodToken, "");
    AddChain({&frame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, pUnnamedMethodName);
}

TEST_F(FramesTest, ReportsManagedFrameWithoutFunction)
{
    FakeFrame &frame = AddFrame(FrameKind::Managed);
    AddChain({&frame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);

    // The frame is reported even when the function of the frame cannot be resolved.
    const StackFrame &stackFrame = stackFrames.at(0);
    EXPECT_EQ(stackFrame.id, FrameId(m_threadId, FrameLevel{0}));
    EXPECT_EQ(stackFrame.name, pUnnamedMethodName);
    EXPECT_TRUE(stackFrame.source.IsNull());
    EXPECT_TRUE(stackFrame.moduleId.empty());
    EXPECT_TRUE(stackFrame.instructionPointerReference.empty());
}

TEST_F(FramesTest, ReportsManagedFrameWithoutNativeCode)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &frame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    frame.pFunction->pNativeCode = nullptr;
    AddChain({&frame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);

    // The method is not compiled yet, so the frame has no native instruction pointer.
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
    EXPECT_TRUE(stackFrames.at(0).instructionPointerReference.empty());
}

TEST_F(FramesTest, ReportsManagedFramesWithoutInstructionPointer)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &noNativeFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    noNativeFrame.supportsNativeFrame = false;
    FakeFrame &noCodeAddressFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    noCodeAddressFrame.pFunction->pNativeCode->getAddressResult = E_FAIL;
    FakeFrame &noNativeIpFrame = AddManagedFrame(module, thirdMethodToken, pThirdMethodName);
    noNativeIpFrame.getNativeIpResult = E_FAIL;
    AddChain({&noNativeFrame, &noCodeAddressFrame, &noNativeIpFrame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 3U);

    // The instruction pointer of a managed frame is the native one, so it is not reported for a frame without the
    // native frame interface, for a frame whose native code address cannot be read and for a frame whose native
    // offset cannot be read.
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
    EXPECT_TRUE(stackFrames.at(0).instructionPointerReference.empty());
    EXPECT_EQ(stackFrames.at(1).name, pSecondMethodName);
    EXPECT_TRUE(stackFrames.at(1).instructionPointerReference.empty());
    EXPECT_EQ(stackFrames.at(2).name, pThirdMethodName);
    EXPECT_TRUE(stackFrames.at(2).instructionPointerReference.empty());
}

TEST_F(FramesTest, ReportsNativeAndUnknownFrames)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &nativeFrame = AddFrame(FrameKind::Native);
    FakeFrame &unknownFrame = AddFrame(FrameKind::Unknown);
    FakeFrame &managedFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&nativeFrame, &unknownFrame, &managedFrame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 3U);

    EXPECT_EQ(stackFrames.at(0).name, pClrNativeFrameName);
    EXPECT_EQ(stackFrames.at(0).presentationHint, "subtle");
    EXPECT_EQ(stackFrames.at(0).id, FrameId(m_threadId, FrameLevel{0}));
    EXPECT_EQ(stackFrames.at(1).name, pUnknownFrameName);
    EXPECT_EQ(stackFrames.at(1).presentationHint, "subtle");
    EXPECT_EQ(stackFrames.at(1).id, FrameId(m_threadId, FrameLevel{1}));
    EXPECT_EQ(stackFrames.at(2).name, pFirstMethodName);
    EXPECT_EQ(stackFrames.at(2).presentationHint, "normal");
    EXPECT_EQ(stackFrames.at(2).id, FrameId(m_threadId, FrameLevel{2}));
}

// An internal frame of the stack and the name that the frames layer reports for it.
struct InternalFrameName
{
    CorDebugInternalFrameType frameType;
    const char *pName;
};

// The internal frames that the frames layer reports in the middle of the stack trace: the frames of the calls that
// the managed code enters, which have no managed frame of their own.
constexpr std::array<InternalFrameName, 7> internalFramesInMiddle{{
    {STUBFRAME_APPDOMAIN_TRANSITION, "[Appdomain Transition]"},
    {STUBFRAME_LIGHTWEIGHT_FUNCTION, "[Lightweight function]"},
    {STUBFRAME_FUNC_EVAL, "[Func Eval]"},
    {STUBFRAME_INTERNALCALL, "[Internal Call]"},
    {STUBFRAME_CLASS_INIT, "[Class Init]"},
    {STUBFRAME_SECURITY, "[Security]"},
    {STUBFRAME_JIT_COMPILATION, "[JIT Compilation]"},
}};

// The internal frames that the frames layer hides in the middle of the stack trace: the managed-to-native and
// native-to-managed transitions are not interesting there, and an exception frame belongs to the top of the stack
// trace only. The frames layer reports these frames at the root of the stack trace, where they show where the
// managed stack ends.
constexpr std::array<InternalFrameName, 3> internalFramesAtRoot{{
    {STUBFRAME_M2U, "[Managed to Native Transition]"},
    {STUBFRAME_U2M, "[Native to Managed Transition]"},
    {STUBFRAME_EXCEPTION, "[Exception]"},
}};

TEST_F(FramesTest, ReportsInternalFramesInTheMiddleOfStackTrace)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &managedFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);

    std::vector<FakeFrame *> frames;
    frames.reserve(internalFramesInMiddle.size() + 1U);
    for (const InternalFrameName &internalFrame : internalFramesInMiddle)
    {
        frames.push_back(&AddInternalFrame(internalFrame.frameType));
    }
    frames.push_back(&managedFrame);
    AddChain(std::move(frames));

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), internalFramesInMiddle.size() + 1U);

    for (size_t index = 0; index < internalFramesInMiddle.size(); ++index)
    {
        const StackFrame &stackFrame = stackFrames.at(index);
        EXPECT_EQ(stackFrame.name, internalFramesInMiddle.at(index).pName);
        EXPECT_EQ(stackFrame.presentationHint, "subtle");
        EXPECT_EQ(stackFrame.id, FrameId(m_threadId, FrameLevel{static_cast<unsigned>(index)}));
    }
    EXPECT_EQ(stackFrames.at(internalFramesInMiddle.size()).name, pFirstMethodName);
}

TEST_F(FramesTest, HidesInternalFramesInTheMiddleOfStackTrace)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &managedFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);

    std::vector<FakeFrame *> frames;
    frames.reserve(internalFramesAtRoot.size() + 2U);
    for (const InternalFrameName &internalFrame : internalFramesAtRoot)
    {
        frames.push_back(&AddInternalFrame(internalFrame.frameType));
    }
    frames.push_back(&AddInternalFrame(STUBFRAME_NONE));
    frames.push_back(&managedFrame);
    AddChain(std::move(frames));

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
}

TEST_F(FramesTest, SkipsInternalFramesWhoseTypeCannotBeRead)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &middleInternalFrame = AddInternalFrame(STUBFRAME_FUNC_EVAL);
    middleInternalFrame.getFrameTypeResult = E_FAIL;
    FakeFrame &managedFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeFrame &rootInternalFrame = AddInternalFrame(STUBFRAME_EXCEPTION);
    rootInternalFrame.getFrameTypeResult = E_FAIL;
    AddChain({&middleInternalFrame, &managedFrame, &rootInternalFrame});

    // An internal frame whose type cannot be read is not reported, in the middle of the stack trace and at its
    // root.
    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
}

TEST_F(FramesTest, ReportsInternalFramesAtRootOfStackTrace)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &managedFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);

    std::vector<FakeFrame *> frames;
    frames.reserve(1U + internalFramesInMiddle.size() + internalFramesAtRoot.size() + 1U);
    frames.push_back(&managedFrame);
    for (const InternalFrameName &internalFrame : internalFramesInMiddle)
    {
        frames.push_back(&AddInternalFrame(internalFrame.frameType));
    }
    for (const InternalFrameName &internalFrame : internalFramesAtRoot)
    {
        frames.push_back(&AddInternalFrame(internalFrame.frameType));
    }
    // The frame of an unknown type is not reported, not even at the root of the stack trace.
    frames.push_back(&AddInternalFrame(STUBFRAME_NONE));
    AddChain(std::move(frames));

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), internalFramesInMiddle.size() + internalFramesAtRoot.size() + 1U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);

    size_t index = 1;
    for (const InternalFrameName &internalFrame : internalFramesInMiddle)
    {
        EXPECT_EQ(stackFrames.at(index).name, internalFrame.pName);
        EXPECT_EQ(stackFrames.at(index).presentationHint, "subtle");
        ++index;
    }
    for (const InternalFrameName &internalFrame : internalFramesAtRoot)
    {
        EXPECT_EQ(stackFrames.at(index).name, internalFrame.pName);
        EXPECT_EQ(stackFrames.at(index).presentationHint, "subtle");
        ++index;
    }
}

TEST_F(FramesTest, CollapsesNonUserFramesWithJustMyCode)
{
    Config::SetJustMyCode(true);
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &firstExternalFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName, false);
    FakeFrame &secondExternalFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName, false);
    FakeFrame &userFrame = AddManagedFrame(module, thirdMethodToken, pThirdMethodName);
    FakeFrame &thirdExternalFrame = AddManagedFrame(module, exceptionMethodToken, pExceptionMethodName, false);
    AddChain({&firstExternalFrame, &secondExternalFrame, &userFrame, &thirdExternalFrame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 3U);

    // The run of the two non-user frames is collapsed into a single "[External Code]" frame, the user frame is
    // reported as is, and the third non-user frame starts a new run.
    EXPECT_EQ(stackFrames.at(0).name, pExternalCodeName);
    EXPECT_EQ(stackFrames.at(0).presentationHint, "subtle");
    EXPECT_EQ(stackFrames.at(0).id, FrameId(m_threadId, FrameLevel{0}));
    EXPECT_EQ(stackFrames.at(1).name, pThirdMethodName);
    EXPECT_EQ(stackFrames.at(1).presentationHint, "normal");
    EXPECT_EQ(stackFrames.at(1).id, FrameId(m_threadId, FrameLevel{1}));
    EXPECT_EQ(stackFrames.at(2).name, pExternalCodeName);
    EXPECT_EQ(stackFrames.at(2).presentationHint, "subtle");
    EXPECT_EQ(stackFrames.at(2).id, FrameId(m_threadId, FrameLevel{2}));
}

TEST_F(FramesTest, CollapsesNonManagedFramesWithJustMyCode)
{
    Config::SetJustMyCode(true);
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &nativeFrame = AddFrame(FrameKind::Native);
    FakeFrame &internalFrame = AddInternalFrame(STUBFRAME_FUNC_EVAL);
    FakeFrame &unknownFrame = AddFrame(FrameKind::Unknown);
    FakeFrame &userFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&nativeFrame, &internalFrame, &unknownFrame, &userFrame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 2U);

    // The native, the internal and the unknown frames are not user code, so they share one "[External Code]"
    // frame.
    EXPECT_EQ(stackFrames.at(0).name, pExternalCodeName);
    EXPECT_EQ(stackFrames.at(0).presentationHint, "subtle");
    EXPECT_EQ(stackFrames.at(0).id, FrameId(m_threadId, FrameLevel{0}));
    EXPECT_EQ(stackFrames.at(1).name, pFirstMethodName);
    EXPECT_EQ(stackFrames.at(1).presentationHint, "normal");
    EXPECT_EQ(stackFrames.at(1).id, FrameId(m_threadId, FrameLevel{1}));
}

TEST_F(FramesTest, CollapsesFramesWhoseUserCodeStatusCannotBeReadWithJustMyCode)
{
    Config::SetJustMyCode(true);
    FakeModule &module = AddModule(firstModAddress);
    // The frame without a function and the frames whose Just My Code status cannot be read are not user code.
    FakeFrame &noFunctionFrame = AddFrame(FrameKind::Managed);
    FakeFrame &noFunction2InterfaceFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    noFunction2InterfaceFrame.pFunction->supportsFunction2 = false;
    FakeFrame &noJmcStatusFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    noJmcStatusFrame.pFunction->getJMCStatusResult = E_FAIL;
    FakeFrame &userFrame = AddManagedFrame(module, thirdMethodToken, pThirdMethodName);
    AddChain({&noFunctionFrame, &noFunction2InterfaceFrame, &noJmcStatusFrame, &userFrame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 2U);

    // The three frames that are not known to be user code are collapsed into a single "[External Code]" frame.
    EXPECT_EQ(stackFrames.at(0).name, pExternalCodeName);
    EXPECT_EQ(stackFrames.at(0).presentationHint, "subtle");
    EXPECT_EQ(stackFrames.at(0).id, FrameId(m_threadId, FrameLevel{0}));
    EXPECT_EQ(stackFrames.at(1).name, pThirdMethodName);
    EXPECT_EQ(stackFrames.at(1).presentationHint, "normal");
    EXPECT_EQ(stackFrames.at(1).id, FrameId(m_threadId, FrameLevel{1}));
}

TEST_F(FramesTest, TruncatesStackTraceAtLimit)
{
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "2"}});
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &firstFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeFrame &secondFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    FakeFrame &thirdFrame = AddManagedFrame(module, thirdMethodToken, pThirdMethodName);
    AddChain({&firstFrame, &secondFrame, &thirdFrame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 3U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
    EXPECT_EQ(stackFrames.at(1).name, pSecondMethodName);
    EXPECT_EQ(stackFrames.at(2).name, pTruncatedStackTraceName);
    EXPECT_EQ(stackFrames.at(2).presentationHint, "subtle");
    EXPECT_EQ(stackFrames.at(2).id, FrameId(m_threadId, FrameLevel{2}));
}

TEST_F(FramesTest, ReportsNoTruncatedMarkerWhenStackTraceFitsTheLimit)
{
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "2"}});
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &firstFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeFrame &secondFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    AddChain({&firstFrame, &secondFrame});

    // All frames of the stack fit into the stack trace limit, so the stack trace is not marked as truncated.
    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 2U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
    EXPECT_EQ(stackFrames.at(1).name, pSecondMethodName);
}

TEST_F(FramesTest, ReportsFramesStartingAtStartFrame)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &firstFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeFrame &secondFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    FakeFrame &thirdFrame = AddManagedFrame(module, thirdMethodToken, pThirdMethodName);
    AddChain({&firstFrame, &secondFrame, &thirdFrame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames(FrameLevel{1});
    ASSERT_EQ(stackFrames.size(), 2U);

    // The frames keep the levels of the whole stack trace, so the first reported frame has the level of the
    // requested start frame.
    EXPECT_EQ(stackFrames.at(0).name, pSecondMethodName);
    EXPECT_EQ(stackFrames.at(0).id, FrameId(m_threadId, FrameLevel{1}));
    EXPECT_EQ(stackFrames.at(1).name, pThirdMethodName);
    EXPECT_EQ(stackFrames.at(1).id, FrameId(m_threadId, FrameLevel{2}));
}

TEST_F(FramesTest, ReportsAtMostMaxFrames)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &firstFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeFrame &secondFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    FakeFrame &thirdFrame = AddManagedFrame(module, thirdMethodToken, pThirdMethodName);
    AddChain({&firstFrame, &secondFrame, &thirdFrame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames(FrameLevel{0}, 2U);
    ASSERT_EQ(stackFrames.size(), 2U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
    EXPECT_EQ(stackFrames.at(1).name, pSecondMethodName);
}

TEST_F(FramesTest, ReportsAtMostMaxFramesStartingAtStartFrame)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &firstFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeFrame &secondFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    FakeFrame &thirdFrame = AddManagedFrame(module, thirdMethodToken, pThirdMethodName);
    FakeFrame &fourthFrame = AddManagedFrame(module, exceptionMethodToken, pExceptionMethodName);
    AddChain({&firstFrame, &secondFrame, &thirdFrame, &fourthFrame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames(FrameLevel{1}, 2U);
    ASSERT_EQ(stackFrames.size(), 2U);
    EXPECT_EQ(stackFrames.at(0).name, pSecondMethodName);
    EXPECT_EQ(stackFrames.at(1).name, pThirdMethodName);
}

TEST_F(FramesTest, ReportsAtMostMaxFramesCountingInternalFrames)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &firstFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeFrame &secondFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    AddChain({&firstFrame, &AddInternalFrame(STUBFRAME_FUNC_EVAL), &secondFrame});

    // The internal frames buffered before the next regular frame count toward maxFrames, so the walk stops
    // while they are reported and the frame that follows them is not resolved.
    const std::vector<StackFrame> stackFrames = TakeStackFrames(FrameLevel{0}, 1U);
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
}

TEST_F(FramesTest, SkipsNullChainsAndFrames)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &frame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({nullptr, &frame});
    m_thread.chains.insert(m_thread.chains.begin(), nullptr);

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
}

TEST_F(FramesTest, ReportsNoFramesWhenStackEnumerationFails)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &frame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&frame});
    m_thread.enumerateChainsResult = E_FAIL;

    // The frames layer reports the failure of the stack enumeration as an empty stack trace.
    EXPECT_TRUE(TakeStackFrames().empty());
}

TEST_F(FramesTest, ReportsNoFramesWhenChainEnumerationFails)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &frame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&frame});
    m_thread.chainEnum.nextResult = E_FAIL;

    // The frames layer reports the failure of the chain enumeration as an empty stack trace.
    EXPECT_TRUE(TakeStackFrames().empty());
}

TEST_F(FramesTest, ReportsNoFramesWhenStartFrameIsPastTheStackTraceEnd)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &firstFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeFrame &secondFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    AddChain({&firstFrame, &secondFrame});

    // No frame of the stack belongs to the requested range, so the stack trace is empty and is not marked
    // as truncated.
    EXPECT_TRUE(TakeStackFrames(FrameLevel{2}).empty());
}

TEST_F(FramesTest, ReportsForeignExceptionFrameWithSource)
{
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference);

    FakeModule &module = AddModule(firstModAddress);
    AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);
    SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});

    FakeFrame &threadFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&threadFrame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 2U);

    // The frame of the original thread of the rethrown exception is reported before the frames of the thread,
    // with the source location of the frame of the original thread.
    const StackFrame &exceptionFrame = stackFrames.at(0);
    EXPECT_EQ(exceptionFrame.id, FrameId(m_threadId, FrameLevel{0}));
    EXPECT_EQ(exceptionFrame.name, std::string(pExceptionFramePrefix) + pExceptionMethodName);
    EXPECT_EQ(exceptionFrame.presentationHint, "normal");
    EXPECT_EQ(exceptionFrame.source.path, pSourceFilePath);
    EXPECT_EQ(exceptionFrame.source.sourceReference, testSourceReference);
    ASSERT_EQ(exceptionFrame.source.checksums.size(), 1U);
    EXPECT_EQ(exceptionFrame.source.checksums.at(0).checksum, pSourceFileChecksum);
    EXPECT_EQ(exceptionFrame.line, firstSourceLine);
    EXPECT_EQ(exceptionFrame.endLine, lastSourceLine);
    EXPECT_EQ(exceptionFrame.instructionPointerReference, "0x0000000010001020");

    const StackFrame &threadStackFrame = stackFrames.at(1);
    EXPECT_EQ(threadStackFrame.id, FrameId(m_threadId, FrameLevel{1}));
    EXPECT_EQ(threadStackFrame.name, pFirstMethodName);

    // The source location of the foreign frame is resolved by the IL offset of the native instruction pointer of
    // the frame.
    ASSERT_EQ(GetDebugInfoStub().getSequencePointRequests.size(), 2U);
    const DebugInfoTestUtil::DebugInfoStub::MethodRequest &exceptionRequest =
        GetDebugInfoStub().getSequencePointRequests.at(0);
    EXPECT_EQ(exceptionRequest.methodToken, exceptionMethodToken);
    EXPECT_EQ(exceptionRequest.ilOffset, testIlOffset);
    const DebugInfoTestUtil::DebugInfoStub::MethodRequest &threadRequest =
        GetDebugInfoStub().getSequencePointRequests.at(1);
    EXPECT_EQ(threadRequest.methodToken, firstMethodToken);
}

TEST_F(FramesTest, ReportsForeignExceptionFrameWithoutChecksum)
{
    AddModuleSymbols(firstModAddress, {pSourceFilePath, "", ""},
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference);

    FakeModule &module = AddModule(firstModAddress);
    AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);
    SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);

    // A source file of a PDB without a hash has no checksum, so the frame does not report an empty checksum.
    const StackFrame &exceptionFrame = stackFrames.at(0);
    EXPECT_EQ(exceptionFrame.source.path, pSourceFilePath);
    EXPECT_TRUE(exceptionFrame.source.checksums.empty());
}

TEST_F(FramesTest, ReportsForeignExceptionFrameWithoutSource)
{
    FakeModule &module = AddModule(firstModAddress);
    AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);
    SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);

    // The last frame of the original thread is reported even without source data, so the client can see where the
    // stack trace of the exception continues on the thread.
    const StackFrame &exceptionFrame = stackFrames.at(0);
    EXPECT_EQ(exceptionFrame.name, std::string(pExceptionFramePrefix) + pExceptionMethodName);
    EXPECT_EQ(exceptionFrame.presentationHint, "normal");
    EXPECT_TRUE(exceptionFrame.source.IsNull());
    EXPECT_EQ(exceptionFrame.line, 0);
    EXPECT_EQ(exceptionFrame.instructionPointerReference, "0x0000000010001020");
}

TEST_F(FramesTest, ReportsOnlyLastForeignExceptionFrameWithoutSource)
{
    FakeModule &module = AddModule(firstModAddress);
    AddCodeFunction(module, firstMethodToken, pFirstMethodName);
    AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);

    // Neither frame of the original thread has source data: only the last frame is reported, so the client can
    // see where the stack trace of the exception continues on the thread.
    SetException({ExceptionCallStackFrame{&module, testFrameIp, firstMethodToken, false},
                  ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, std::string(pExceptionFramePrefix) + pExceptionMethodName);
}

TEST_F(FramesTest, SkipsForeignExceptionFramesWithoutModuleOrFunction)
{
    FakeModule &module = AddModule(firstModAddress);
    AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);

    // The first frame belongs to no module, the second frame to a method that the module does not have, so only
    // the third frame is reported.
    SetException({ExceptionCallStackFrame{nullptr, testFrameIp, firstMethodToken, false},
                  ExceptionCallStackFrame{&module, testFrameIp, secondMethodToken, false},
                  ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, std::string(pExceptionFramePrefix) + pExceptionMethodName);
}

TEST_F(FramesTest, SkipsForeignExceptionFramesWithUnresolvableNativeAddress)
{
    FakeModule &module = AddModule(firstModAddress);
    AddCodeFunction(module, firstMethodToken, pFirstMethodName);
    // The method without the native code mapping data, for example a lightweight method.
    FakeFunction &noMappingFunction = AddFunction(module, secondMethodToken, pSecondMethodName);
    AddCode(noMappingFunction, testCodeAddress);
    AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);

    // The first frame points below the native code of its method, the second method has no IL-to-native mapping,
    // so only the third frame is reported.
    SetException({ExceptionCallStackFrame{&module, testCodeAddress - 1, firstMethodToken, false},
                  ExceptionCallStackFrame{&module, testFrameIp, secondMethodToken, false},
                  ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, std::string(pExceptionFramePrefix) + pExceptionMethodName);
}

TEST_F(FramesTest, SkipsForeignExceptionFramesWithUnresolvableMappingOrModuleAddress)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeModule &noAddressModule = AddModule(secondModAddress);
    noAddressModule.getBaseAddressResult = E_FAIL;
    // The method whose IL-to-native mapping cannot be read.
    FakeFunction &noMappingFunction = AddFunction(module, firstMethodToken, pFirstMethodName);
    AddCode(noMappingFunction, testCodeAddress).getILToNativeMappingResult = E_FAIL;
    FakeFunction &noAddressFunction = AddFunction(noAddressModule, secondMethodToken, pSecondMethodName);
    AddCode(noAddressFunction, testCodeAddress);
    AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);

    // The base address of the module of the second frame cannot be read and the IL-to-native mapping of the
    // method of the first frame cannot be read, so only the third frame is reported.
    SetException({ExceptionCallStackFrame{&module, testFrameIp, firstMethodToken, false},
                  ExceptionCallStackFrame{&noAddressModule, testFrameIp, secondMethodToken, false},
                  ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, std::string(pExceptionFramePrefix) + pExceptionMethodName);
}

TEST_F(FramesTest, SkipsFramesAfterLastForeignExceptionFrame)
{
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference);

    FakeModule &module = AddModule(firstModAddress);
    AddCodeFunction(module, firstMethodToken, pFirstMethodName);
    AddCodeFunction(module, secondMethodToken, pSecondMethodName);
    AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);

    // The call stack of the exception continues on the current thread, so the frames after the last foreign frame
    // belong to the current thread and are not part of the frames of the exception.
    SetException({ExceptionCallStackFrame{&module, testFrameIp, firstMethodToken, false},
                  ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true},
                  ExceptionCallStackFrame{&module, testFrameIp, secondMethodToken, false}});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 2U);
    EXPECT_EQ(stackFrames.at(0).name, std::string(pExceptionFramePrefix) + pFirstMethodName);
    EXPECT_EQ(stackFrames.at(1).name, std::string(pExceptionFramePrefix) + pExceptionMethodName);
}

TEST_F(FramesTest, ReportsUnnamedForeignExceptionFrame)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFunction &function = AddFunction(module, exceptionMethodToken, "");
    FakeCode &code = AddCode(function, testCodeAddress);
    code.ilToNativeMap.push_back(MakeMappingEntry(testIlOffset, 0, testCodeOffset + 1));
    SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});

    // The method name of the frame cannot be resolved, so the frame reports the unnamed method placeholder.
    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, std::string(pExceptionFramePrefix) + pUnnamedMethodName);
}

TEST_F(FramesTest, ResolvesClosestPrecedingBoundaryOfNativeAddress)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFunction &function = AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);
    function.pNativeCode->ilToNativeMap = MakeIlToNativeMap();

    // The native offset 18 is inside the range of the epilogue runtime marker, which has no IL code, so the IL
    // range of the first mapping entry is the closest preceding boundary.
    EXPECT_EQ(TakeForeignExceptionFrameIlOffset(module, exceptionMethodToken, testCodeAddress + epilogueMarkerOffset),
              firstMappingIlOffset);
}

TEST_F(FramesTest, ResolvesClosestPrecedingBoundaryInsideIlRange)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFunction &function = AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);
    function.pNativeCode->ilToNativeMap = MakeIlToNativeMap();

    // The native offset 24 points inside the IL range that starts at 20.
    EXPECT_EQ(TakeForeignExceptionFrameIlOffset(module, exceptionMethodToken, testCodeAddress + secondRangeOffset),
              secondMappingIlOffset);
}

TEST_F(FramesTest, ResolvesExactBoundaryOfNativeAddress)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFunction &function = AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);
    function.pNativeCode->ilToNativeMap = MakeIlToNativeMap();

    // The native offset 32 is the start of the third IL range, so the mapping entry matches it exactly.
    EXPECT_EQ(TakeForeignExceptionFrameIlOffset(module, exceptionMethodToken, testCodeAddress + thirdRangeStartOffset),
              thirdMappingIlOffset);
}

TEST_F(FramesTest, ReportsZeroIlOffsetBeforeFirstBoundaryOfNativeAddress)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFunction &function = AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);
    function.pNativeCode->ilToNativeMap = MakeIlToNativeMap();

    // The native offset 6 is inside the range of the runtime marker of the prolog, so no IL range precedes it.
    EXPECT_EQ(TakeForeignExceptionFrameIlOffset(module, exceptionMethodToken, testCodeAddress + prologMarkerOffset),
              0U);
}

TEST_F(FramesTest, ResolvesIlOffsetOfLargeIlToNativeMapping)
{
    // The mapping data of a method with many IL ranges does not fit into the stack buffer of the frames layer,
    // which reads the mapping into a heap buffer in that case.
    constexpr uint32_t mappingEntries = 40;
    constexpr uint32_t rangeSize = 16;
    constexpr uint32_t ilStep = 10;
    constexpr uint32_t targetIndex = 35;
    constexpr uint32_t targetOffset = 3;

    FakeModule &module = AddModule(firstModAddress);
    FakeFunction &function = AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);
    FakeCode &code = *function.pNativeCode;
    code.ilToNativeMap.clear();
    for (uint32_t index = 0; index < mappingEntries; ++index)
    {
        code.ilToNativeMap.push_back(MakeMappingEntry(index * ilStep, index * rangeSize, (index + 1) * rangeSize));
    }

    const CORDB_ADDRESS ip = testCodeAddress + (targetIndex * rangeSize) + targetOffset;
    EXPECT_EQ(TakeForeignExceptionFrameIlOffset(module, exceptionMethodToken, ip), targetIndex * ilStep);
}

TEST_F(FramesTest, ReportsForeignExceptionFrameWithJustMyCode)
{
    Config::SetJustMyCode(true);
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference);

    FakeModule &module = AddModule(firstModAddress);
    AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);
    SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});

    // The frame of the original thread is user code, so it is numbered as a frame and does not join the run of
    // the non-user frames of the thread.
    FakeFrame &externalFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName, false);
    FakeFrame &userFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    AddChain({&externalFrame, &userFrame});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 3U);
    EXPECT_EQ(stackFrames.at(0).name, std::string(pExceptionFramePrefix) + pExceptionMethodName);
    EXPECT_EQ(stackFrames.at(0).presentationHint, "normal");
    EXPECT_EQ(stackFrames.at(0).id, FrameId(m_threadId, FrameLevel{0}));
    EXPECT_EQ(stackFrames.at(1).name, pExternalCodeName);
    EXPECT_EQ(stackFrames.at(1).presentationHint, "subtle");
    EXPECT_EQ(stackFrames.at(1).id, FrameId(m_threadId, FrameLevel{1}));
    EXPECT_EQ(stackFrames.at(2).name, pSecondMethodName);
    EXPECT_EQ(stackFrames.at(2).id, FrameId(m_threadId, FrameLevel{2}));
}

TEST_F(FramesTest, ReportsAtMostMaxFramesCountingForeignExceptionFrames)
{
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference);

    FakeModule &module = AddModule(firstModAddress);
    AddCodeFunction(module, firstMethodToken, pFirstMethodName);
    AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);
    SetException({ExceptionCallStackFrame{&module, testFrameIp, firstMethodToken, false},
                  ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});
    FakeFrame &threadFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    AddChain({&threadFrame});

    // The second foreign frame is past maxFrames, so the walk stops before the frames of the thread.
    const std::vector<StackFrame> stackFrames = TakeStackFrames(FrameLevel{0}, 1U);
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, std::string(pExceptionFramePrefix) + pFirstMethodName);
}

TEST_F(FramesTest, ReportsAtMostMaxFramesCountingForeignExceptionFrameWithoutSource)
{
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference);

    // The frame of the original thread with source data and the last frame of the original thread in a module
    // without symbols.
    FakeModule &symbolsModule = AddModule(firstModAddress);
    AddCodeFunction(symbolsModule, firstMethodToken, pFirstMethodName);
    FakeModule &noSymbolsModule = AddModule(secondModAddress);
    AddCodeFunction(noSymbolsModule, exceptionMethodToken, pExceptionMethodName);
    SetException({ExceptionCallStackFrame{&symbolsModule, testFrameIp, firstMethodToken, false},
                  ExceptionCallStackFrame{&noSymbolsModule, testFrameIp, exceptionMethodToken, true}});
    FakeFrame &threadFrame = AddManagedFrame(symbolsModule, secondMethodToken, pSecondMethodName);
    AddChain({&threadFrame});

    // The last foreign frame is reported without source data, and it is past maxFrames as well.
    const std::vector<StackFrame> stackFrames = TakeStackFrames(FrameLevel{0}, 1U);
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, std::string(pExceptionFramePrefix) + pFirstMethodName);
}

TEST_F(FramesTest, ReportsThreadFramesWhenExceptionStateInterfaceIsUnavailable)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &threadFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&threadFrame});
    SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});
    m_thread.supportsThread4 = false;

    // The state of the exception cannot be read without ICorDebugThread4, so the stack trace of the thread is
    // reported without the frames of the exception.
    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
}

TEST_F(FramesTest, ReportsThreadFramesWhenUnhandledExceptionStateFails)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &threadFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&threadFrame});
    m_thread.hasUnhandledExceptionResult = E_FAIL;

    // The unhandled exception state of the thread cannot be read, so the stack trace of the thread is reported
    // without the frames of the exception.
    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
}

TEST_F(FramesTest, ReportsThreadFramesWhenCurrentExceptionLookupFails)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &threadFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&threadFrame});
    SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});
    m_thread.getCurrentExceptionResult = E_FAIL;

    // The current exception value cannot be read, so the stack trace of the thread is reported without the
    // frames of the exception.
    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
}

TEST_F(FramesTest, ReportsThreadFramesWhenExceptionValueCannotBeRead)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &threadFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&threadFrame});

    // The thread reports an unhandled exception, but it has no current exception value.
    m_thread.hasUnhandledExceptionResult = S_OK;

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
}

TEST_F(FramesTest, ReportsThreadFramesWhenExceptionDereferenceFails)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &threadFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&threadFrame});
    SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});
    GetFramesStub().dereferenceAndUnboxValueResult = E_FAIL;

    // The exception value cannot be dereferenced, so the stack trace of the thread is reported without the frames
    // of the exception.
    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
}

TEST_F(FramesTest, ReportsThreadFramesWhenExceptionIsNotAnExceptionObject)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &threadFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&threadFrame});
    FakeValue &exceptionValue =
        SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});
    exceptionValue.supportsExceptionObject = false;

    // The exception value is not an exception object, so the stack trace of the exception cannot be read.
    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
}

TEST_F(FramesTest, ReportsThreadFramesWhenExceptionHasNoForeignFrames)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &threadFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&threadFrame});

    // The exception was thrown by the thread itself, so the stack trace of the thread is reported as is.
    SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, false}});

    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
}

TEST_F(FramesTest, ReportsThreadFramesWhenExceptionCallStackCannotBeEnumerated)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &threadFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&threadFrame});
    FakeValue &exceptionValue =
        SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});
    exceptionValue.enumerateExceptionCallStackResult = E_FAIL;

    // The frames layer reports the frames of the thread when the call stack of the exception cannot be read.
    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
}

TEST_F(FramesTest, ReportsThreadFramesWhenExceptionCallStackEnumerationFails)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &threadFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&threadFrame});
    FakeValue &exceptionValue =
        SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});
    exceptionValue.callStackEnum.nextResult = E_FAIL;

    // The frames layer stops reading the call stack of the exception when the enumeration fails, and reports the
    // frames of the thread, since no foreign exception frame was read.
    const std::vector<StackFrame> stackFrames = TakeStackFrames();
    ASSERT_EQ(stackFrames.size(), 1U);
    EXPECT_EQ(stackFrames.at(0).name, pFirstMethodName);
}

// -----------------------------------------------------------------------------
// GetFirstStackFrameWithSource()
// -----------------------------------------------------------------------------

TEST_F(FramesTest, ReportsFirstManagedFrameWithSource)
{
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference);

    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &firstFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    FakeFrame &secondFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    AddChain({&firstFrame, &secondFrame});

    StackFrame stackFrame;
    ASSERT_EQ(GetFirstStackFrameWithSource(&m_thread, m_threadId, stackFrame), S_OK);
    EXPECT_EQ(stackFrame.id, FrameId(m_threadId, FrameLevel{0}));
    EXPECT_EQ(stackFrame.name, pFirstMethodName);
    EXPECT_EQ(stackFrame.presentationHint, "normal");
    EXPECT_EQ(stackFrame.source.path, pSourceFilePath);
    EXPECT_EQ(stackFrame.source.sourceReference, testSourceReference);
    EXPECT_EQ(stackFrame.line, firstSourceLine);
    EXPECT_EQ(stackFrame.column, firstSourceColumn);
    EXPECT_EQ(stackFrame.endLine, lastSourceLine);
    EXPECT_EQ(stackFrame.endColumn, lastSourceColumn);
    EXPECT_EQ(stackFrame.instructionPointerReference, "0x0000000010001020");

    // The walk stops at the first frame with source data, so the source location of the second frame is not
    // resolved.
    EXPECT_EQ(GetDebugInfoStub().getSequencePointRequests.size(), 1U);
}

TEST_F(FramesTest, ReportsFirstManagedFrameWithSourceWithoutInstructionPointer)
{
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference);

    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &frame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    frame.pFunction->pNativeCode = nullptr;
    AddChain({&frame});

    // The method is not compiled yet, so the frame has source data but no native instruction pointer.
    StackFrame stackFrame;
    ASSERT_EQ(GetFirstStackFrameWithSource(&m_thread, m_threadId, stackFrame), S_OK);
    EXPECT_EQ(stackFrame.name, pFirstMethodName);
    EXPECT_EQ(stackFrame.source.path, pSourceFilePath);
    EXPECT_TRUE(stackFrame.instructionPointerReference.empty());
}

TEST_F(FramesTest, SkipsManagedFramesWithoutSource)
{
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference);

    // The first frame belongs to a module without symbols, the second frame to the module with the symbols.
    FakeModule &noSymbolsModule = AddModule(secondModAddress);
    FakeModule &symbolsModule = AddModule(firstModAddress);
    FakeFrame &noSourceFrame = AddManagedFrame(noSymbolsModule, firstMethodToken, pFirstMethodName);
    FakeFrame &sourceFrame = AddManagedFrame(symbolsModule, secondMethodToken, pSecondMethodName);
    AddChain({&noSourceFrame, &sourceFrame});

    StackFrame stackFrame;
    ASSERT_EQ(GetFirstStackFrameWithSource(&m_thread, m_threadId, stackFrame), S_OK);
    EXPECT_EQ(stackFrame.id, FrameId(m_threadId, FrameLevel{1}));
    EXPECT_EQ(stackFrame.name, pSecondMethodName);
    EXPECT_EQ(stackFrame.source.path, pSourceFilePath);
    EXPECT_EQ(stackFrame.line, firstSourceLine);
}

TEST_F(FramesTest, SkipsForeignExceptionFrameWithoutSource)
{
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference);

    // The original thread of the exception runs a module without symbols, and the current thread runs a module
    // with the symbols of the tests, so the foreign exception frame has no source data and the current thread frame
    // has.
    FakeModule &noSymbolsModule = AddModule(secondModAddress);
    AddCodeFunction(noSymbolsModule, exceptionMethodToken, pExceptionMethodName);
    SetException({ExceptionCallStackFrame{&noSymbolsModule, testFrameIp, exceptionMethodToken, true}});
    FakeModule &symbolsModule = AddModule(firstModAddress);
    FakeFrame &threadFrame = AddManagedFrame(symbolsModule, firstMethodToken, pFirstMethodName);
    AddChain({&threadFrame});

    StackFrame stackFrame;
    ASSERT_EQ(GetFirstStackFrameWithSource(&m_thread, m_threadId, stackFrame), S_OK);
    EXPECT_EQ(stackFrame.id, FrameId(m_threadId, FrameLevel{1}));
    EXPECT_EQ(stackFrame.name, pFirstMethodName);
    EXPECT_EQ(stackFrame.source.path, pSourceFilePath);
    EXPECT_EQ(stackFrame.line, firstSourceLine);
}

TEST_F(FramesTest, SkipsForeignExceptionFrameWithNullSource)
{
    // A source file without a path and without a source reference is a null source.
    AddModuleSymbols(firstModAddress, {"", "", ""},
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, 0);

    FakeModule &module = AddModule(firstModAddress);
    AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);
    SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});

    // The foreign exception frame has a null source, so the frame is skipped and the call fails, since the thread
    // has no frames with source data.
    StackFrame stackFrame;
    EXPECT_EQ(GetFirstStackFrameWithSource(&m_thread, m_threadId, stackFrame), E_FAIL);
    EXPECT_TRUE(stackFrame.source.IsNull());
}

TEST_F(FramesTest, ReportsForeignExceptionFrameWithSourceAsFirstFrame)
{
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference);

    FakeModule &module = AddModule(firstModAddress);
    AddCodeFunction(module, exceptionMethodToken, pExceptionMethodName);
    SetException({ExceptionCallStackFrame{&module, testFrameIp, exceptionMethodToken, true}});

    FakeFrame &threadFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&threadFrame});

    StackFrame stackFrame;
    ASSERT_EQ(GetFirstStackFrameWithSource(&m_thread, m_threadId, stackFrame), S_OK);
    EXPECT_EQ(stackFrame.id, FrameId(m_threadId, FrameLevel{0}));
    EXPECT_EQ(stackFrame.name, std::string(pExceptionFramePrefix) + pExceptionMethodName);
    EXPECT_EQ(stackFrame.presentationHint, "normal");
    EXPECT_EQ(stackFrame.source.path, pSourceFilePath);
    EXPECT_EQ(stackFrame.line, firstSourceLine);
    EXPECT_EQ(stackFrame.endLine, lastSourceLine);
    EXPECT_EQ(stackFrame.instructionPointerReference, "0x0000000010001020");
}

TEST_F(FramesTest, ReportsFailureWhenNoFrameHasSource)
{
    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &nativeFrame = AddFrame(FrameKind::Native);
    FakeFrame &internalFrame = AddInternalFrame(STUBFRAME_FUNC_EVAL);
    FakeFrame &unknownFrame = AddFrame(FrameKind::Unknown);
    FakeFrame &noFunctionFrame = AddFrame(FrameKind::Managed);
    FakeFrame &managedFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName);
    AddChain({&nativeFrame, &internalFrame, &unknownFrame, &noFunctionFrame, &managedFrame});

    // The native, the internal and the unknown frames, the frame without a function and the managed frame
    // without symbols have no source data.
    StackFrame stackFrame;
    EXPECT_EQ(GetFirstStackFrameWithSource(&m_thread, m_threadId, stackFrame), E_FAIL);
    EXPECT_TRUE(stackFrame.source.IsNull());
}

TEST_F(FramesTest, SkipsCollapsedExternalFramesWithJustMyCode)
{
    Config::SetJustMyCode(true);
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference);

    FakeModule &module = AddModule(firstModAddress);
    FakeFrame &externalFrame = AddManagedFrame(module, firstMethodToken, pFirstMethodName, false);
    FakeFrame &userFrame = AddManagedFrame(module, secondMethodToken, pSecondMethodName);
    AddChain({&externalFrame, &userFrame});

    // The non-user frame is collapsed into the "[External Code]" frame, which has no source data.
    StackFrame stackFrame;
    ASSERT_EQ(GetFirstStackFrameWithSource(&m_thread, m_threadId, stackFrame), S_OK);
    EXPECT_EQ(stackFrame.id, FrameId(m_threadId, FrameLevel{1}));
    EXPECT_EQ(stackFrame.name, pSecondMethodName);
    EXPECT_EQ(stackFrame.source.path, pSourceFilePath);
}

TEST_F(FramesTest, ReportsFailureWhenFrameWithSourceIsPastStackTraceLimit)
{
    Config::Initialize({{"DNCDBG_STACKTRACE_LIMIT", "1"}});
    AddModuleSymbols(firstModAddress,
                     MakeSequencePoint(firstSourceLine, firstSourceColumn, lastSourceLine, lastSourceColumn));
    AddSourceReference(firstModAddress, 0, testSourceReference);

    FakeModule &noSymbolsModule = AddModule(secondModAddress);
    FakeModule &symbolsModule = AddModule(firstModAddress);
    FakeFrame &noSourceFrame = AddManagedFrame(noSymbolsModule, firstMethodToken, pFirstMethodName);
    FakeFrame &sourceFrame = AddManagedFrame(symbolsModule, secondMethodToken, pSecondMethodName);
    AddChain({&noSourceFrame, &sourceFrame});

    // The frame with the source data is not part of the stack trace, since the stack trace limit is 1.
    StackFrame stackFrame;
    EXPECT_EQ(GetFirstStackFrameWithSource(&m_thread, m_threadId, stackFrame), E_FAIL);
    EXPECT_TRUE(stackFrame.source.IsNull());
}

} // unnamed namespace
