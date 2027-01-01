// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Goto targets of a source position (src/debugger/goto.cpp): the targets that a source position resolves to, the
// protocol and the internal data of every target and the lifetime of the goto target IDs.
//
// The goto layer resolves the source position through the debug info layer: the breakpoint resolution of the
// position reports the methods that the position belongs to, the PDB reader reports the sequence point of the
// goto target of every method, and the evaluation helpers report the display method name of the method. The
// debug info layer is the real layer of the debugger, which the doubles of debuginfo_test_stub.h drive, the
// functions and the native code of the modules are the doubles of debuginfo_test_util.h, and the display method
// names are the doubles of the evaluation helpers (see frames_test_stub.cpp), which the goto layer shares with
// the frames layer.
//
// The goto target ID counter is global, so the fixture resets it, and every test starts and ends with the stub
// state cleared.

#include "config/config.h"
#include "debugger/goto.h"
#include "debuginfo/debuginfo.h"
#include "unit-tests/debugger/frames_test_util.h"
#include "unit-tests/debuginfo/debuginfo_test_stub.h"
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
namespace Goto = DNCDbg::Goto;
namespace PDB = DNCDbg::PDB;

using DNCDbg::GotoTarget;
using DNCDbg::PDBInfo;
using DNCDbg::Source;

using DebugInfoTestUtil::DebugInfoStub;
using DebugInfoTestUtil::FakeCode;
using DebugInfoTestUtil::FakeFunction;
using DebugInfoTestUtil::FakeModule;
using DebugInfoTestUtil::StubSourceFile;

using FramesTestUtil::FramesStub;

// The module address, the PDB and the source file of the tests.
constexpr CORDB_ADDRESS testModAddress = DebugInfoTestUtil::firstModAddress;
constexpr const char *pTestPdbPath = "/pdbs/test.pdb";
constexpr const char *pSourceFilePath = "/src/Program.cs";
constexpr const char *pSourceFileAlgorithm = "SHA256";
constexpr const char *pSourceFileChecksum = "AABBCCDD";
constexpr uint32_t testSourceFileIndex = 0;

// The source file of the tests is registered in the debug session under this source reference.
constexpr int32_t testSourceReference = 1;

// The method tokens of the methods under test.
constexpr mdMethodDef firstMethodToken = static_cast<mdMethodDef>(TokenFromRid(1, mdtMethodDef));
constexpr mdMethodDef secondMethodToken = static_cast<mdMethodDef>(TokenFromRid(2, mdtMethodDef));

// The display method names of the methods under test.
constexpr const char *pFirstMethodName = "Namespace.Type.FirstMethod()";
constexpr const char *pSecondMethodName = "Namespace.Type.SecondMethod()";

// The method range of the source file: the method covers the source position of the tests.
constexpr int32_t methodStartLine = 8;
constexpr int32_t methodEndLine = 20;
constexpr int32_t methodStartColumn = 1;
constexpr int32_t methodEndColumn = 80;

// The source position that the tests request the goto targets for.
constexpr int32_t requestedLine = 10;
constexpr int32_t requestedColumn = 5;

// The location of the sequence point of the goto target: the code of the target covers the requested position.
constexpr int32_t targetStartLine = 10;
constexpr int32_t targetStartColumn = 5;
constexpr int32_t targetEndLine = 10;
constexpr int32_t targetEndColumn = 20;

// The IL offset of the sequence point of the goto target and the native offset that the IL-to-native mapping of
// the method maps the IL offset to.
constexpr uint32_t targetIlOffset = 7;
constexpr uint32_t targetNativeOffset = 0x20U;

// The IL offset of the mapping entry that follows the IL offset of the target of the tests.
constexpr uint32_t laterIlOffset = targetIlOffset + 1U;

// The IL offset, the native offset and the sequence point location of the second method of the tests.
constexpr uint32_t secondIlOffset = 20;
constexpr uint32_t secondNativeOffset = 0x40U;
constexpr int32_t secondStartLine = 11;
constexpr int32_t secondStartColumn = 3;
constexpr int32_t secondEndLine = 15;
constexpr int32_t secondEndColumn = 25;

// The address of the native code of the methods under test and the instruction pointer references that the goto
// layer reports for the targets: the address of the native code plus the native offset of the target. A target
// without a resolved native address reports no instruction pointer reference.
constexpr CORDB_ADDRESS testCodeAddress = 0x10001000U;
constexpr const char *pInstructionPointerReference = "0x0000000010001020";
constexpr const char *pSecondInstructionPointerReference = "0x0000000010001040";
constexpr const char *pNoInstructionPointerReference = "";

// The reasons that the PDB reader reports for the methods without a goto target: the reason of a source position
// that has no executable code, and the reason of another skipped method of the same position.
constexpr const char *pNoExecutableCodeReason = "No executable code is associated with this line.";
constexpr const char *pOtherReason = "The source position is not covered by executable code.";

// -----------------------------------------------------------------------------
// Helpers
// -----------------------------------------------------------------------------

// Returns the state of the doubles of the debug info layer and of the PDB reader, which serve the breakpoint
// resolution and the goto targets of the source position.
[[nodiscard]] DebugInfoStub &GetDebugInfoStub()
{
    return DebugInfoTestUtil::GetStub();
}

// Returns the state of the doubles of the evaluation helpers, which serve the display method names of the goto
// targets. The doubles are shared with the frames tests (see frames_test_stub.cpp).
[[nodiscard]] FramesStub &GetMethodNameStub()
{
    return FramesTestUtil::GetStub();
}

// Builds the source of the tests.
[[nodiscard]] Source MakeSource()
{
    return Source{pSourceFilePath, 0};
}

// Builds a sequence point of the source file with the given location and IL offset.
[[nodiscard]] PDB::SequencePoint MakeSequencePoint(int32_t startLine, int32_t startColumn, int32_t endLine,
                                                   int32_t endColumn, uint32_t ilOffset)
{
    PDB::SequencePoint sequencePoint;
    sequencePoint.startLine = startLine;
    sequencePoint.startColumn = startColumn;
    sequencePoint.endLine = endLine;
    sequencePoint.endColumn = endColumn;
    sequencePoint.ilOffset = ilOffset;
    return sequencePoint;
}

// Builds the sequence point of the goto target of the tests.
[[nodiscard]] PDB::SequencePoint MakeTargetSequencePoint()
{
    return MakeSequencePoint(targetStartLine, targetStartColumn, targetEndLine, targetEndColumn, targetIlOffset);
}

// Builds the sequence point of the goto target of the second method of the tests.
[[nodiscard]] PDB::SequencePoint MakeSecondSequencePoint()
{
    return MakeSequencePoint(secondStartLine, secondStartColumn, secondEndLine, secondEndColumn, secondIlOffset);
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

// Returns the PDB handle that the debug info layer holds for the module at `modAddress`, or nullptr when the
// module has no loaded symbols.
[[nodiscard]] mdhandle_t GetPdbHandle(CORDB_ADDRESS modAddress)
{
    mdhandle_t pdbHandle = nullptr;
    if (FAILED(DebugInfo::GetPDBInfo(modAddress, [&](const PDBInfo &pdbInfo) -> HRESULT
    {
        pdbHandle = pdbInfo.m_pdbHandle;
        return S_OK;
    })))
    {
        return nullptr;
    }

    return pdbHandle;
}

// Checks that `target` is the protocol goto target with the given ID, label and instruction pointer reference. The
// location of the target is the location of the sequence point of the tests.
void ExpectTarget(const GotoTarget &target, uint32_t id, const std::string &label,
                  const std::string &instructionPointerReference)
{
    EXPECT_EQ(target.id, id);
    EXPECT_EQ(target.label, label);
    EXPECT_EQ(target.line, targetStartLine);
    EXPECT_EQ(target.column, targetStartColumn);
    EXPECT_EQ(target.endLine, targetEndLine);
    EXPECT_EQ(target.endColumn, targetEndColumn);
    EXPECT_EQ(target.instructionPointerReference, instructionPointerReference);
}

// Checks that `target` is the internal data of the goto target of the tests with the given ID and method token.
void ExpectInternalTarget(const Goto::TargetInternal &target, uint32_t id, mdMethodDef methodToken)
{
    EXPECT_EQ(target.id, id);
    EXPECT_EQ(target.modAddress, testModAddress);
    EXPECT_EQ(target.methodToken, methodToken);
    EXPECT_EQ(target.ilOffset, targetIlOffset);
}

// The result of a GetTarget() request of the tests: the protocol targets, the internal targets and the reason
// reported to the caller.
struct TargetsResult
{
    HRESULT result{E_FAIL};
    std::vector<GotoTarget> targets;
    std::vector<Goto::TargetInternal> intTargets;
    std::string output;
};

// The fixture of the goto tests. The goto layer, the debug info layer, the stub state and the goto target ID
// counter are global, so every test starts and ends with that state cleared.
class GotoTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetDebugInfoStub() = DebugInfoStub{};
        GetMethodNameStub() = FramesStub{};
        Config::Initialize({});
        DebugInfo::Initialize();
        // The target IDs of a test start with the first ID of a debug session.
        Goto::Initialize();
    }

    void TearDown() override
    {
        // The loaded symbols own the PDB handles that the debug info stub created, so the symbols are released
        // before the stub drops the PDB images.
        DebugInfo::Cleanup();
        Goto::Cleanup();
        GetDebugInfoStub() = DebugInfoStub{};
        GetMethodNameStub() = FramesStub{};
        Config::Initialize({});
    }

  public:

    // Requests the goto targets of the requested position of the given source.
    [[nodiscard]] TargetsResult TakeTargets(const Source &source, int32_t line = requestedLine,
                                            int32_t column = requestedColumn)
    {
        TargetsResult targetsResult;
        targetsResult.result = Goto::GetTarget(source, line, column, targetsResult.targets, targetsResult.intTargets,
                                               targetsResult.output);
        return targetsResult;
    }

    // Requests the goto targets of the requested position of the source of the tests.
    [[nodiscard]] TargetsResult TakeTargets(int32_t line = requestedLine, int32_t column = requestedColumn)
    {
        return TakeTargets(MakeSource(), line, column);
    }

    // Loads the symbols of the module of the tests, which the goto layer resolves the goto targets of the source
    // position against. The PDB of the module has the single source file of the tests, and the method ranges of
    // the source file make the requested position belong to the method `methodToken`. The PDB reader double
    // reports the breakpoints that the test registers (see RegisterTarget()), so the method ranges only need to
    // make the requested position belong to a method.
    FakeModule &AddModuleSymbols(mdMethodDef methodToken)
    {
        GetDebugInfoStub().pdbMethodRanges[testSourceFileIndex] = {
            PDB::MethodRange{methodToken, methodStartLine, methodEndLine, methodStartColumn, methodEndColumn, false}};
        return DebugInfoTestUtil::AddLoadedModule(
            pTestPdbPath, {StubSourceFile{pSourceFilePath, pSourceFileAlgorithm, pSourceFileChecksum}}, testModAddress);
    }

    // Registers the goto target of the method: the breakpoint resolution of the requested position reports the
    // method, the PDB reader reports `sequencePoint` as the goto target of the method, and the display method name
    // of the method is `displayMethodName`. An empty display method name makes the name resolution fail, the same
    // way as a method without debug info.
    void RegisterTarget(mdMethodDef methodToken, const PDB::SequencePoint &sequencePoint,
                        const std::string &displayMethodName)
    {
        GetDebugInfoStub().pdbResolvedBreakpoints.push_back(DebugInfoStub::PdbResolvedBreakpoint{
            methodToken, sequencePoint.startLine, sequencePoint.startColumn, sequencePoint.endLine,
            sequencePoint.endColumn, sequencePoint.ilOffset});
        GetDebugInfoStub().gotoTargets[methodToken] = DebugInfoStub::PdbGotoTarget{S_OK, sequencePoint, {}};
        if (!displayMethodName.empty())
        {
            GetMethodNameStub().displayMethodNames[methodToken] = displayMethodName;
        }
    }

    // Registers the method as a goto target without executable code at the requested position: the breakpoint
    // resolution of the requested position reports the method, and the PDB reader fails the goto target of the
    // method with `result` and the reason `reason`. A method without sequence points reports no reason at all.
    void RegisterSkippedTarget(mdMethodDef methodToken, HRESULT result, std::string reason = {})
    {
        GetDebugInfoStub().pdbResolvedBreakpoints.push_back(DebugInfoStub::PdbResolvedBreakpoint{
            methodToken, requestedLine, requestedColumn, requestedLine, requestedColumn, 0});
        GetDebugInfoStub().gotoTargets[methodToken] =
            DebugInfoStub::PdbGotoTarget{result, PDB::SequencePoint{}, std::move(reason)};
    }

    // Adds the function of the method to the module.
    FakeFunction &AddFunction(FakeModule &module, mdMethodDef methodToken)
    {
        m_functions.emplace_back();
        FakeFunction &function = m_functions.back();
        function.pModule = &module;
        function.token = methodToken;
        module.functions.emplace(methodToken, &function);
        return function;
    }

    // Adds the native code of the function at the address of the native code of the tests with the given
    // IL-to-native mapping.
    FakeCode &AddNativeCode(FakeFunction &function, std::vector<COR_DEBUG_IL_TO_NATIVE_MAP> ilToNativeMap = {})
    {
        m_codes.emplace_back();
        FakeCode &code = m_codes.back();
        code.address = testCodeAddress;
        code.ilToNativeMap = std::move(ilToNativeMap);
        function.pNativeCode = &code;
        return code;
    }

    // Adds the native code of the function with the IL-to-native mapping that maps the IL offset `ilOffset` of the
    // method to the native offset `nativeOffset` of the target.
    FakeCode &AddTargetNativeCode(FakeFunction &function, uint32_t ilOffset, uint32_t nativeOffset)
    {
        return AddNativeCode(function, {MakeMappingEntry(ilOffset, nativeOffset, nativeOffset + 1U)});
    }

    // Sets up the method as a goto target of the requested position: the goto target of the method is registered
    // (see RegisterTarget()), and the method has the native code of the target.
    FakeFunction &AddTargetMethod(FakeModule &module, mdMethodDef methodToken, const std::string &displayMethodName)
    {
        RegisterTarget(methodToken, MakeTargetSequencePoint(), displayMethodName);
        FakeFunction &function = AddFunction(module, methodToken);
        AddTargetNativeCode(function, targetIlOffset, targetNativeOffset);
        return function;
    }

    // The functions and the native code of the methods of the fake debuggee. The containers are std::deque, because
    // the tests keep pointers to the objects while more objects are added.
    std::deque<FakeFunction> m_functions;
    std::deque<FakeCode> m_codes;
};

// -----------------------------------------------------------------------------
// GetTarget()
// -----------------------------------------------------------------------------

// A goto target of a source position is the sequence point of the method that covers the position, so the debugger
// sets the instruction pointer of the frame to the native address of the target.
TEST_F(GotoTest, ReportsTargetOfSourcePosition)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, pFirstMethodName);

    const TargetsResult result = TakeTargets();
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 1U);
    ExpectTarget(result.targets.at(0), 1U, pFirstMethodName, pInstructionPointerReference);
    ASSERT_EQ(result.intTargets.size(), 1U);
    ExpectInternalTarget(result.intTargets.at(0), 1U, firstMethodToken);
    // The reason is reported only when the source position could not be resolved.
    EXPECT_TRUE(result.output.empty());

    // The goto target is requested from the PDB of the module that the breakpoint resolution used, and for the
    // requested position.
    ASSERT_EQ(GetDebugInfoStub().getGotoTargetRequests.size(), 1U);
    const DebugInfoStub::GotoTargetRequest &request = GetDebugInfoStub().getGotoTargetRequests.at(0);
    EXPECT_EQ(request.pdbHandle, GetPdbHandle(module.baseAddress));
    EXPECT_EQ(request.methodToken, firstMethodToken);
    EXPECT_EQ(request.line, requestedLine);
    EXPECT_EQ(request.column, requestedColumn);
}

// The requested position may be moved to the first line of a method by the breakpoint resolution, but the goto
// target of the position is still the code that covers the requested position.
TEST_F(GotoTest, RequestsTargetOfRequestedPosition)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, pFirstMethodName);

    const int32_t lineBeforeMethod = methodStartLine - 1;
    const TargetsResult result = TakeTargets(lineBeforeMethod, 0);
    ASSERT_EQ(result.result, S_OK);

    ASSERT_EQ(GetDebugInfoStub().resolveBreakpointsRequests.size(), 1U);
    EXPECT_EQ(GetDebugInfoStub().resolveBreakpointsRequests.at(0).sourceLine, methodStartLine);

    ASSERT_EQ(GetDebugInfoStub().getGotoTargetRequests.size(), 1U);
    const DebugInfoStub::GotoTargetRequest &request = GetDebugInfoStub().getGotoTargetRequests.at(0);
    EXPECT_EQ(request.line, lineBeforeMethod);
    EXPECT_EQ(request.column, 0);
}

// Every method that the requested position resolves to has its own goto target, with its own sequence point and
// its own native address, and the target IDs follow the order of the resolved methods.
TEST_F(GotoTest, ReportsTargetOfEachResolvedMethod)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, pFirstMethodName);

    // The second method has another sequence point and another native address of the target.
    RegisterTarget(secondMethodToken, MakeSecondSequencePoint(), pSecondMethodName);
    AddTargetNativeCode(AddFunction(module, secondMethodToken), secondIlOffset, secondNativeOffset);

    const TargetsResult result = TakeTargets();
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 2U);
    ExpectTarget(result.targets.at(0), 1U, pFirstMethodName, pInstructionPointerReference);

    const GotoTarget &secondTarget = result.targets.at(1);
    EXPECT_EQ(secondTarget.id, 2U);
    EXPECT_EQ(secondTarget.label, pSecondMethodName);
    EXPECT_EQ(secondTarget.line, secondStartLine);
    EXPECT_EQ(secondTarget.column, secondStartColumn);
    EXPECT_EQ(secondTarget.endLine, secondEndLine);
    EXPECT_EQ(secondTarget.endColumn, secondEndColumn);
    EXPECT_EQ(secondTarget.instructionPointerReference, pSecondInstructionPointerReference);

    ASSERT_EQ(result.intTargets.size(), 2U);
    ExpectInternalTarget(result.intTargets.at(0), 1U, firstMethodToken);
    EXPECT_EQ(result.intTargets.at(1).id, 2U);
    EXPECT_EQ(result.intTargets.at(1).modAddress, testModAddress);
    EXPECT_EQ(result.intTargets.at(1).methodToken, secondMethodToken);
    EXPECT_EQ(result.intTargets.at(1).ilOffset, secondIlOffset);
}

// The base address of the module is requested once for all methods that the position resolves to, because the
// breakpoint resolution resolves the position against a single PDB, so all methods belong to the same module.
TEST_F(GotoTest, RequestsModuleBaseAddressOnceForAllMethods)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, pFirstMethodName);
    RegisterTarget(secondMethodToken, MakeSecondSequencePoint(), pSecondMethodName);
    AddTargetNativeCode(AddFunction(module, secondMethodToken), secondIlOffset, secondNativeOffset);
    // The second base address request of the module fails, so both targets are reported only when the base address
    // is requested once for all methods of the module.
    module.baseAddressResults = {S_OK, E_FAIL};

    const TargetsResult result = TakeTargets();
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 2U);
    EXPECT_EQ(result.targets.at(0).label, pFirstMethodName);
    EXPECT_EQ(result.targets.at(1).label, pSecondMethodName);
}

// A source position without executable code has no goto target, and the reason that the PDB reader reports is
// passed to the caller.
TEST_F(GotoTest, ReportsNoTargetWhenPositionHasNoExecutableCode)
{
    AddModuleSymbols(firstMethodToken);
    RegisterSkippedTarget(firstMethodToken, E_INVALIDARG, pNoExecutableCodeReason);

    const TargetsResult result = TakeTargets();
    EXPECT_EQ(result.result, E_FAIL);
    EXPECT_TRUE(result.targets.empty());
    EXPECT_TRUE(result.intTargets.empty());
    EXPECT_EQ(result.output, pNoExecutableCodeReason);
}

// A method without sequence points has no goto target, and the PDB reader reports no reason for it, so the caller
// gets a failure without a reason.
TEST_F(GotoTest, ReportsNoTargetWhenMethodHasNoSequencePoints)
{
    AddModuleSymbols(firstMethodToken);
    RegisterSkippedTarget(firstMethodToken, E_FAIL);

    const TargetsResult result = TakeTargets();
    EXPECT_EQ(result.result, E_FAIL);
    EXPECT_TRUE(result.targets.empty());
    EXPECT_TRUE(result.intTargets.empty());
    EXPECT_TRUE(result.output.empty());
}

// The reason that the caller passes in the output is cleared, so a failed request of a method without sequence
// points reports no reason of a previous request.
TEST_F(GotoTest, ClearsReasonOfPreviousRequest)
{
    AddModuleSymbols(firstMethodToken);
    RegisterSkippedTarget(firstMethodToken, E_FAIL);

    std::vector<GotoTarget> targets;
    std::vector<Goto::TargetInternal> intTargets;
    std::string output = pNoExecutableCodeReason;
    EXPECT_EQ(Goto::GetTarget(MakeSource(), requestedLine, requestedColumn, targets, intTargets, output), E_FAIL);
    EXPECT_TRUE(targets.empty());
    EXPECT_TRUE(intTargets.empty());
    EXPECT_TRUE(output.empty());
}

// The methods of a source position are checked one by one, so a method without executable code at the position
// does not hide the target of another method of the same position.
TEST_F(GotoTest, SkipsMethodWithoutExecutableCodeWhenOtherMethodResolves)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    RegisterSkippedTarget(firstMethodToken, E_INVALIDARG, pNoExecutableCodeReason);
    AddTargetMethod(module, secondMethodToken, pSecondMethodName);

    const TargetsResult result = TakeTargets();
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 1U);
    ExpectTarget(result.targets.at(0), 1U, pSecondMethodName, pInstructionPointerReference);
    ASSERT_EQ(result.intTargets.size(), 1U);
    ExpectInternalTarget(result.intTargets.at(0), 1U, secondMethodToken);
    // The reason of the skipped method is not reported when the position is resolved by another method.
    EXPECT_TRUE(result.output.empty());
}

// The reason of a skipped method is not reported when another method of the position is resolved, so a successful
// request never carries the reason of a method that was skipped.
TEST_F(GotoTest, ClearsReasonOfSkippedMethodWhenOtherMethodResolves)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, pFirstMethodName);
    RegisterSkippedTarget(secondMethodToken, E_INVALIDARG, pNoExecutableCodeReason);

    const TargetsResult result = TakeTargets();
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 1U);
    ExpectTarget(result.targets.at(0), 1U, pFirstMethodName, pInstructionPointerReference);
    EXPECT_TRUE(result.output.empty());
}

// The reason of the first skipped method is kept, so the reason of another skipped method of the same position
// does not replace it.
TEST_F(GotoTest, KeepsReasonOfFirstSkippedMethod)
{
    AddModuleSymbols(firstMethodToken);
    RegisterSkippedTarget(firstMethodToken, E_INVALIDARG, pNoExecutableCodeReason);
    RegisterSkippedTarget(secondMethodToken, E_INVALIDARG, pOtherReason);

    const TargetsResult result = TakeTargets();
    EXPECT_EQ(result.result, E_FAIL);
    EXPECT_TRUE(result.targets.empty());
    EXPECT_EQ(result.output, pNoExecutableCodeReason);
}

// A method without sequence points reports no reason at all, so the reason of a later skipped method of the same
// position is reported to the caller.
TEST_F(GotoTest, ReportsReasonOfLaterSkippedMethod)
{
    AddModuleSymbols(firstMethodToken);
    RegisterSkippedTarget(firstMethodToken, E_FAIL);
    RegisterSkippedTarget(secondMethodToken, E_INVALIDARG, pNoExecutableCodeReason);

    const TargetsResult result = TakeTargets();
    EXPECT_EQ(result.result, E_FAIL);
    EXPECT_TRUE(result.targets.empty());
    EXPECT_EQ(result.output, pNoExecutableCodeReason);
}

// A method whose module base address cannot be read has no PDB to resolve the target with, so the method is
// skipped.
TEST_F(GotoTest, SkipsMethodWhoseModuleBaseAddressCannotBeRead)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, pFirstMethodName);
    // The symbols of the module are loaded, but the module base address of the target cannot be read.
    module.baseAddressResults.push_back(E_FAIL);

    const TargetsResult result = TakeTargets();
    EXPECT_EQ(result.result, E_FAIL);
    EXPECT_TRUE(result.targets.empty());
    EXPECT_TRUE(result.output.empty());
    EXPECT_TRUE(GetDebugInfoStub().getGotoTargetRequests.empty());
}

// A method whose module has no loaded symbols at the base address that the module reports has no PDB to resolve
// the target with, so the method is skipped.
TEST_F(GotoTest, SkipsMethodWhoseSymbolsAreNotLoaded)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, pFirstMethodName);
    // The module reports the base address of another module, so the debug info layer has no symbols of it.
    module.baseAddress = DebugInfoTestUtil::secondModAddress;

    const TargetsResult result = TakeTargets();
    EXPECT_EQ(result.result, E_FAIL);
    EXPECT_TRUE(result.targets.empty());
    EXPECT_TRUE(result.output.empty());
    EXPECT_TRUE(GetDebugInfoStub().getGotoTargetRequests.empty());
}

// The instruction pointer reference is optional for the protocol, so a target whose function cannot be resolved is
// still reported.
TEST_F(GotoTest, ReportsTargetWithoutInstructionPointerReferenceWhenFunctionIsNotFound)
{
    AddModuleSymbols(firstMethodToken);
    // The module has no function of the method, so the native address of the target cannot be resolved.
    RegisterTarget(firstMethodToken, MakeTargetSequencePoint(), pFirstMethodName);

    const TargetsResult result = TakeTargets();
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 1U);
    ExpectTarget(result.targets.at(0), 1U, pFirstMethodName, pNoInstructionPointerReference);
    ASSERT_EQ(result.intTargets.size(), 1U);
    ExpectInternalTarget(result.intTargets.at(0), 1U, firstMethodToken);
}

// The function of the method cannot be read, so the native address of the target cannot be resolved and the
// target is reported without an instruction pointer reference.
TEST_F(GotoTest, ReportsTargetWithoutInstructionPointerReferenceWhenFunctionCannotBeRead)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, pFirstMethodName);
    module.functionFromTokenResult = E_FAIL;

    const TargetsResult result = TakeTargets();
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 1U);
    ExpectTarget(result.targets.at(0), 1U, pFirstMethodName, pNoInstructionPointerReference);
}

// A method that is not compiled yet has no native code, so the target is reported without an instruction pointer
// reference.
TEST_F(GotoTest, ReportsTargetWithoutInstructionPointerReferenceWhenMethodHasNoNativeCode)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    RegisterTarget(firstMethodToken, MakeTargetSequencePoint(), pFirstMethodName);
    AddFunction(module, firstMethodToken);

    const TargetsResult result = TakeTargets();
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 1U);
    ExpectTarget(result.targets.at(0), 1U, pFirstMethodName, pNoInstructionPointerReference);
}

// The native code of the method cannot be read, so the native address of the target cannot be resolved and the
// target is reported without an instruction pointer reference.
TEST_F(GotoTest, ReportsTargetWithoutInstructionPointerReferenceWhenNativeCodeCannotBeRead)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    RegisterTarget(firstMethodToken, MakeTargetSequencePoint(), pFirstMethodName);
    FakeFunction &function = AddFunction(module, firstMethodToken);
    AddTargetNativeCode(function, targetIlOffset, targetNativeOffset);
    function.nativeCodeResult = E_FAIL;

    const TargetsResult result = TakeTargets();
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 1U);
    ExpectTarget(result.targets.at(0), 1U, pFirstMethodName, pNoInstructionPointerReference);
}

// The address of the native code cannot be read, so the native address of the target cannot be resolved and the
// target is reported without an instruction pointer reference.
TEST_F(GotoTest, ReportsTargetWithoutInstructionPointerReferenceWhenCodeAddressCannotBeRead)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    RegisterTarget(firstMethodToken, MakeTargetSequencePoint(), pFirstMethodName);
    FakeCode &code = AddTargetNativeCode(AddFunction(module, firstMethodToken), targetIlOffset, targetNativeOffset);
    code.addressResult = E_FAIL;

    const TargetsResult result = TakeTargets();
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 1U);
    ExpectTarget(result.targets.at(0), 1U, pFirstMethodName, pNoInstructionPointerReference);
}

// Mapping data could be unavailable (e.g., for a lightweight or a dynamic method), so the native address of the
// target cannot be resolved and the target is reported without an instruction pointer reference.
TEST_F(GotoTest, ReportsTargetWithoutInstructionPointerReferenceWhenMappingIsUnavailable)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    RegisterTarget(firstMethodToken, MakeTargetSequencePoint(), pFirstMethodName);
    AddNativeCode(AddFunction(module, firstMethodToken));

    const TargetsResult result = TakeTargets();
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 1U);
    ExpectTarget(result.targets.at(0), 1U, pFirstMethodName, pNoInstructionPointerReference);
}

// The IL-to-native mapping of the method cannot be read, so the native address of the target cannot be resolved
// and the target is reported without an instruction pointer reference.
TEST_F(GotoTest, ReportsTargetWithoutInstructionPointerReferenceWhenMappingCannotBeRead)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    RegisterTarget(firstMethodToken, MakeTargetSequencePoint(), pFirstMethodName);
    FakeCode &code = AddTargetNativeCode(AddFunction(module, firstMethodToken), targetIlOffset, targetNativeOffset);
    code.ilToNativeMappingResult = E_FAIL;

    const TargetsResult result = TakeTargets();
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 1U);
    ExpectTarget(result.targets.at(0), 1U, pFirstMethodName, pNoInstructionPointerReference);
}

// The IL-to-native mapping of the method may have no boundary before the IL offset of the target, so the native
// address of the target cannot be resolved and the target is reported without an instruction pointer reference.
TEST_F(GotoTest, ReportsTargetWithoutInstructionPointerReferenceWhenMappingHasNoPrecedingBoundary)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    RegisterTarget(firstMethodToken, MakeTargetSequencePoint(), pFirstMethodName);
    AddNativeCode(AddFunction(module, firstMethodToken),
                  {MakeMappingEntry(laterIlOffset, targetNativeOffset, targetNativeOffset + 1U)});

    const TargetsResult result = TakeTargets();
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 1U);
    ExpectTarget(result.targets.at(0), 1U, pFirstMethodName, pNoInstructionPointerReference);
}

// A method whose name cannot be resolved is labeled with the ID of the target, so every target has a label that
// the client can show.
TEST_F(GotoTest, LabelsTargetWithTargetIdWhenMethodNameIsUnknown)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, {});
    RegisterTarget(secondMethodToken, MakeSecondSequencePoint(), {});
    AddTargetNativeCode(AddFunction(module, secondMethodToken), secondIlOffset, secondNativeOffset);

    const TargetsResult result = TakeTargets();
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 2U);
    EXPECT_EQ(result.targets.at(0).label, "1");
    EXPECT_EQ(result.targets.at(1).label, "2");
    EXPECT_EQ(GetMethodNameStub().displayMethodNameRequests,
              (std::vector<mdMethodDef>{firstMethodToken, secondMethodToken}));
}

// A source file that the debug info layer does not know has no goto target, and the PDB is not searched for it.
TEST_F(GotoTest, ReportsNoTargetForUnknownSource)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, pFirstMethodName);

    const Source unknownSource{"/src/Other.cs", 0};
    std::vector<GotoTarget> targets;
    std::vector<Goto::TargetInternal> intTargets;
    std::string output;
    EXPECT_EQ(Goto::GetTarget(unknownSource, requestedLine, requestedColumn, targets, intTargets, output), E_FAIL);
    EXPECT_TRUE(targets.empty());
    EXPECT_TRUE(intTargets.empty());
    EXPECT_TRUE(output.empty());
    EXPECT_TRUE(GetDebugInfoStub().resolveBreakpointsRequests.empty());
    EXPECT_TRUE(GetDebugInfoStub().getGotoTargetRequests.empty());
}

// A source that the client addresses by its source reference resolves its goto targets through the source
// reference of the debug session, the same way as a source that is addressed by its path.
TEST_F(GotoTest, ReportsTargetOfSourceReference)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, pFirstMethodName);
    // The source reference of the tests points to the document index of the source file of the module.
    GetDebugInfoStub().sourceReferenceEntries.push_back(
        {testSourceReference, PDB::GlobalFileIndex{testModAddress, testSourceFileIndex}});

    const TargetsResult result = TakeTargets(Source{pSourceFilePath, testSourceReference});
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 1U);
    ExpectTarget(result.targets.at(0), 1U, pFirstMethodName, pInstructionPointerReference);
    ASSERT_EQ(result.intTargets.size(), 1U);
    ExpectInternalTarget(result.intTargets.at(0), 1U, firstMethodToken);

    // The breakpoint resolution is requested for the document index of the source reference.
    ASSERT_EQ(GetDebugInfoStub().resolveBreakpointsRequests.size(), 1U);
    EXPECT_EQ(GetDebugInfoStub().resolveBreakpointsRequests.at(0).sourceFileIndex, testSourceFileIndex);
}

// A source reference that the debug session does not know belongs to no source file, so the source has no goto
// target and the PDB is not searched for it.
TEST_F(GotoTest, ReportsNoTargetForUnknownSourceReference)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, pFirstMethodName);

    const TargetsResult result = TakeTargets(Source{pSourceFilePath, testSourceReference});
    EXPECT_EQ(result.result, E_INVALIDARG);
    EXPECT_TRUE(result.targets.empty());
    EXPECT_TRUE(result.intTargets.empty());
    EXPECT_TRUE(result.output.empty());
    EXPECT_TRUE(GetDebugInfoStub().resolveBreakpointsRequests.empty());
    EXPECT_TRUE(GetDebugInfoStub().getGotoTargetRequests.empty());
}

// A source reference that points to a module without loaded symbols belongs to no known source file, so the source
// has no goto target and the PDB is not searched for it.
TEST_F(GotoTest, ReportsNoTargetForSourceReferenceOfModuleWithoutSymbols)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, pFirstMethodName);
    // The source reference of the tests points to the document index of a module that has no loaded symbols.
    GetDebugInfoStub().sourceReferenceEntries.push_back(
        {testSourceReference, PDB::GlobalFileIndex{DebugInfoTestUtil::secondModAddress, testSourceFileIndex}});

    const TargetsResult result = TakeTargets(Source{pSourceFilePath, testSourceReference});
    EXPECT_EQ(result.result, E_FAIL);
    EXPECT_TRUE(result.targets.empty());
    EXPECT_TRUE(result.intTargets.empty());
    EXPECT_TRUE(result.output.empty());
    EXPECT_TRUE(GetDebugInfoStub().resolveBreakpointsRequests.empty());
    EXPECT_TRUE(GetDebugInfoStub().getGotoTargetRequests.empty());
}

// A source position that belongs to no method has no goto target, and the PDB is not searched for it.
TEST_F(GotoTest, ReportsNoTargetForPositionOutsideMethods)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, pFirstMethodName);

    const TargetsResult result = TakeTargets(methodEndLine + 1, 0);
    EXPECT_EQ(result.result, E_FAIL);
    EXPECT_TRUE(result.targets.empty());
    EXPECT_TRUE(result.intTargets.empty());
    EXPECT_TRUE(result.output.empty());
    EXPECT_TRUE(GetDebugInfoStub().getGotoTargetRequests.empty());
}

// The target IDs are unique for the whole debug session, so every request gets a new ID, even for the same source
// position.
TEST_F(GotoTest, IncrementsTargetIdForEveryRequest)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, pFirstMethodName);

    const TargetsResult firstResult = TakeTargets();
    ASSERT_EQ(firstResult.result, S_OK);
    ASSERT_EQ(firstResult.targets.size(), 1U);
    ExpectTarget(firstResult.targets.at(0), 1U, pFirstMethodName, pInstructionPointerReference);

    const TargetsResult secondResult = TakeTargets();
    ASSERT_EQ(secondResult.result, S_OK);
    ASSERT_EQ(secondResult.targets.size(), 1U);
    ExpectTarget(secondResult.targets.at(0), 2U, pFirstMethodName, pInstructionPointerReference);
    ASSERT_EQ(secondResult.intTargets.size(), 1U);
    ExpectInternalTarget(secondResult.intTargets.at(0), 2U, firstMethodToken);
}

// The cleanup of the debug session keeps the target ID counter, so the targets of a restart do not repeat the IDs
// of the targets of the previous session.
TEST_F(GotoTest, KeepsTargetIdAfterCleanup)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, pFirstMethodName);
    ASSERT_EQ(TakeTargets().result, S_OK);

    Goto::Cleanup();
    const TargetsResult result = TakeTargets();
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 1U);
    ExpectTarget(result.targets.at(0), 2U, pFirstMethodName, pInstructionPointerReference);
}

// A new debug session starts with the first target ID.
TEST_F(GotoTest, ResetsTargetIdOnInitialize)
{
    FakeModule &module = AddModuleSymbols(firstMethodToken);
    AddTargetMethod(module, firstMethodToken, pFirstMethodName);
    ASSERT_EQ(TakeTargets().result, S_OK);

    Goto::Initialize();
    const TargetsResult result = TakeTargets();
    ASSERT_EQ(result.result, S_OK);
    ASSERT_EQ(result.targets.size(), 1U);
    ExpectTarget(result.targets.at(0), 1U, pFirstMethodName, pInstructionPointerReference);
}

} // unnamed namespace
