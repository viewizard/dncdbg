// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Debug sources of the loaded modules (src/debuginfo/debugsources.cpp): the nested levels of the method ranges of
// a source file, the search for the methods that intersect a source range and the method tokens that a
// breakpoint on a source line resolves to.
//
// The PDB reader is replaced by the doubles of debuginfo_test_stub.h, so a test sets up the method ranges and the
// breakpoints that the PDB reader reports and checks what the debug sources layer requested. The module metadata
// is replaced by the doubles of debuginfo_test_util.h, so a test controls the constructors of the module. The stub
// state is global, so every test starts and ends with the state cleared.

#include "debuginfo/debugsources.h"
#include "unit-tests/debuginfo/debuginfo_test_stub.h"
#include "utils/utf.h"
#include <algorithm>
#include <dnmd.h>
#include <gtest/gtest.h>
#include <utility>
#include <vector>

namespace
{

using DebugInfoTestUtil::AddModule;
using DebugInfoTestUtil::DebugInfoStub;
using DebugInfoTestUtil::FakeModule;
using DebugInfoTestUtil::firstModAddress;
using DebugInfoTestUtil::GetStub;
using DebugInfoTestUtil::MakePdbImage;

using DNCDbg::BreakpointLocation;
using DNCDbg::PDBInfo;
using DNCDbg::PDB::MethodRange;
using DNCDbg::PDB::MethodRanges;
using DNCDbg::PDB::ResolvedBreakpoint;
using DNCDbg::PDB::SourceMethodRanges;
using DNCDbg::PDBReader::SequencePointsBuffer;

namespace DebugSources = DNCDbg::DebugSources;

// Method tokens of the methods that the tests declare in the method ranges of a source file.
constexpr mdMethodDef outerMethodToken = 0x06000001U;
constexpr mdMethodDef secondOuterMethodToken = 0x06000002U;
constexpr mdMethodDef nestedMethodToken = 0x06000003U;
constexpr mdMethodDef deeplyNestedMethodToken = 0x06000004U;

// Method tokens of the constructors that the tests declare in the module metadata. The tokens of the second and
// the third constructors are larger, because the resolver orders constructor parts that share a source range by
// token.
constexpr mdMethodDef ctorToken = 0x06000010U;
constexpr mdMethodDef secondCtorToken = 0x06000011U;
constexpr mdMethodDef staticCtorToken = 0x06000012U;
constexpr mdMethodDef thirdCtorToken = 0x06000013U;

// Type definition tokens of the module metadata of the tests.
constexpr mdTypeDef firstTypeToken = 0x02000001U;
constexpr mdTypeDef secondTypeToken = 0x02000002U;

// The closest nested method token that the debug sources layer reports for a breakpoint that belongs to no nested
// method.
constexpr mdMethodDef noNestedToken = 0;

// -----------------------------------------------------------------------------
// Helpers
// -----------------------------------------------------------------------------

// Builds a method range that covers the given columns of the start line and of the end line.
MethodRange MakeRange(mdMethodDef methodToken, int32_t startLine, int32_t startColumn, int32_t endLine,
                      int32_t endColumn, bool isCtor = false)
{
    return MethodRange{methodToken, startLine, endLine, startColumn, endColumn, isCtor};
}

// Builds a method range that starts and ends on one line, the way the sequence point of a statement on one line
// does.
MethodRange MakeLineRange(mdMethodDef methodToken, int32_t line, int32_t startColumn, int32_t endColumn,
                          bool isCtor = false)
{
    return MethodRange{methodToken, line, line, startColumn, endColumn, isCtor};
}

// Builds the method ranges of a source file: `levels` holds the ranges of every nested level, the way the PDB
// reader reports them.
SourceMethodRanges MakeSourceMethodRanges(uint32_t sourceFileIndex, MethodRanges levels)
{
    SourceMethodRanges sourceMethodRanges;
    sourceMethodRanges.emplace(sourceFileIndex, std::move(levels));
    return sourceMethodRanges;
}

// Sets the method ranges that the PDB reader double reports for a source file.
void SetPdbMethodRanges(uint32_t sourceFileIndex, std::vector<MethodRange> ranges)
{
    GetStub().pdbMethodRanges[sourceFileIndex] = std::move(ranges);
}

// Builds a breakpoint range without the end position, the way the debugger sends a breakpoint of a source line.
BreakpointLocation MakeGutterLocation(int32_t line, int32_t column = 0)
{
    BreakpointLocation location;
    location.line = line;
    location.column = column;
    return location;
}

// Builds a breakpoint range from the start and the end position of the range.
BreakpointLocation MakeLocation(int32_t line, int32_t column, int32_t endLine, int32_t endColumn)
{
    BreakpointLocation location;
    location.line = line;
    location.column = column;
    location.endLine = endLine;
    location.endColumn = endColumn;
    return location;
}

// Checks that `range` holds the same method token, source range and constructor flag as `expected`. The fields
// are compared directly, because MethodRange::operator== does not compare the constructor flag.
void ExpectRange(const MethodRange &range, const MethodRange &expected)
{
    EXPECT_EQ(range.methodToken, expected.methodToken);
    EXPECT_EQ(range.startLine, expected.startLine);
    EXPECT_EQ(range.startColumn, expected.startColumn);
    EXPECT_EQ(range.endLine, expected.endLine);
    EXPECT_EQ(range.endColumn, expected.endColumn);
    EXPECT_EQ(range.isCtor, expected.isCtor);
}

// Checks the method ranges of a source file against the expected ranges of every nested level, in the order in
// which the resolver returns them.
void ExpectMethodRanges(const MethodRanges &methodRanges, const MethodRanges &expectedLevels)
{
    ASSERT_EQ(methodRanges.size(), expectedLevels.size());

    for (size_t level = 0; level < expectedLevels.size(); ++level)
    {
        const std::vector<MethodRange> &ranges = methodRanges.at(level);
        const std::vector<MethodRange> &expectedRanges = expectedLevels.at(level);
        ASSERT_EQ(ranges.size(), expectedRanges.size()) << "level " << level;

        for (size_t index = 0; index < expectedRanges.size(); ++index)
        {
            ExpectRange(ranges.at(index), expectedRanges.at(index));
        }
    }
}

// PDB handle over the PDB image of the test. The handle is destroyed on the way out, the same way the PDB
// information of a module destroys its own handle.
class PdbHandle
{
  public:

    explicit PdbHandle(const std::vector<uint8_t> &pdbImage)
    {
        EXPECT_TRUE(md_create_handle(pdbImage.data(), pdbImage.size(), &m_pdbHandle));
    }

    ~PdbHandle()
    {
        if (m_pdbHandle != nullptr)
        {
            md_destroy_handle(m_pdbHandle);
        }
    }

    PdbHandle(const PdbHandle &) = delete;
    PdbHandle &operator=(const PdbHandle &) = delete;
    PdbHandle(PdbHandle &&) = delete;
    PdbHandle &operator=(PdbHandle &&) = delete;

    [[nodiscard]] mdhandle_t Get() const noexcept
    {
        return m_pdbHandle;
    }

  private:

    mdhandle_t m_pdbHandle{nullptr};
};

// The stub state is global and the fake modules live until the stub is cleared, so every test starts and ends
// with the cleared stub and adds the modules it needs.
class DebugSourcesTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = DebugInfoStub{};
        m_pdbImage = MakePdbImage();
    }

    void TearDown() override
    {
        GetStub() = DebugInfoStub{};
    }

    // Adds a fake module without a module image: the debug sources layer reads the method ranges and the module
    // metadata only, so the module of the tests needs no PE image. The module has the metadata of the stub, see
    // GetStub().metaDataImport.
    [[nodiscard]] static FakeModule &AddModuleWithoutImage()
    {
        return AddModule(std::vector<uint8_t>{}, firstModAddress, true);
    }

    // Builds the PDB information of a module with the method ranges of the given source files, the way the debug
    // info layer builds it for a loaded module. The PDB handle is created over the PDB image of the test, so the
    // PDB information owns a real handle, and `pModule` is the module that the resolved breakpoints reference.
    [[nodiscard]] PDBInfo MakePdbInfo(ICorDebugModule *pModule, SourceMethodRanges &&sourceMethodRanges)
    {
        mdhandle_t pdbHandle = nullptr;
        EXPECT_TRUE(md_create_handle(m_pdbImage.data(), m_pdbImage.size(), &pdbHandle));
        return PDBInfo{pdbHandle, DNCDbg::MemoryBuffer{}, {}, pModule, {}, std::move(sourceMethodRanges), {}, {}};
    }

    // The PDB image that the PDB handles of the tests refer to.
    [[nodiscard]] std::vector<uint8_t> &PdbImage() noexcept
    {
        return m_pdbImage;
    }

  private:

    // The PDB image that the PDB handles of the tests refer to.
    std::vector<uint8_t> m_pdbImage;
};

// -----------------------------------------------------------------------------
// FindMethodsInRange()
// -----------------------------------------------------------------------------

TEST_F(DebugSourcesTest, FindMethodsInRangeRejectsNonPositiveLine)
{
    const MethodRange methodRange = MakeRange(outerMethodToken, 1, 1, 10, 30);
    PDBInfo pdbInfo = MakePdbInfo(nullptr, MakeSourceMethodRanges(0, {{methodRange}}));
    std::vector<mdMethodDef> methodTokens{outerMethodToken};

    // A line of 0 is not a source line, so the range is rejected and the output is cleared.
    EXPECT_EQ(DebugSources::FindMethodsInRange(pdbInfo, 0, MakeGutterLocation(0), methodTokens), E_INVALIDARG);
    EXPECT_TRUE(methodTokens.empty());

    methodTokens.push_back(outerMethodToken);
    EXPECT_EQ(DebugSources::FindMethodsInRange(pdbInfo, 0, MakeGutterLocation(-1), methodTokens), E_INVALIDARG);
    EXPECT_TRUE(methodTokens.empty());
}

TEST_F(DebugSourcesTest, FindMethodsInRangeFailsWithoutMethodRanges)
{
    const MethodRange methodRange = MakeRange(outerMethodToken, 1, 1, 10, 30);
    PDBInfo pdbInfo = MakePdbInfo(nullptr, MakeSourceMethodRanges(0, {{methodRange}}));
    std::vector<mdMethodDef> methodTokens{outerMethodToken};

    EXPECT_EQ(DebugSources::FindMethodsInRange(pdbInfo, 1, MakeGutterLocation(5), methodTokens), E_FAIL);
    EXPECT_TRUE(methodTokens.empty());
}

TEST_F(DebugSourcesTest, FindMethodsInRangeReturnsNoMethodsOfSourceFileWithoutRanges)
{
    // A source file without method ranges (for example, a source file without code) has no methods to search.
    PDBInfo pdbInfo = MakePdbInfo(nullptr, MakeSourceMethodRanges(0, {}));
    std::vector<mdMethodDef> methodTokens{outerMethodToken};

    ASSERT_EQ(DebugSources::FindMethodsInRange(pdbInfo, 0, MakeGutterLocation(5), methodTokens), S_OK);
    EXPECT_TRUE(methodTokens.empty());
}

TEST_F(DebugSourcesTest, FindMethodsInRangeReturnsMethodsOfLine)
{
    // Two methods on the same nested level: the first one covers lines 10-14 and the second one lines 20-30.
    const MethodRange firstMethodRange = MakeRange(outerMethodToken, 10, 1, 14, 30);
    const MethodRange secondMethodRange = MakeRange(nestedMethodToken, 20, 5, 30, 10);
    PDBInfo pdbInfo = MakePdbInfo(nullptr, MakeSourceMethodRanges(0, {{firstMethodRange, secondMethodRange}}));

    // A source line of the file and the method tokens that the line belongs to.
    struct LineCase
    {
        int32_t line{0};
        std::vector<mdMethodDef> expectedTokens;
    };
    const std::vector<LineCase> lineCases{
        {10, {outerMethodToken}},  // The first line of the first method.
        {12, {outerMethodToken}},  // A line inside the first method.
        {14, {outerMethodToken}},  // The last line of the first method.
        {15, {}},                  // A line without code after the first method.
        {20, {nestedMethodToken}}, // The first line of the second method.
        {30, {nestedMethodToken}}, // The last line of the second method.
        {31, {}},                  // A line after the last method.
    };

    for (const LineCase &lineCase : lineCases)
    {
        std::vector<mdMethodDef> methodTokens;
        ASSERT_EQ(DebugSources::FindMethodsInRange(pdbInfo, 0, MakeGutterLocation(lineCase.line), methodTokens), S_OK)
            << "line " << lineCase.line;
        EXPECT_EQ(methodTokens, lineCase.expectedTokens) << "line " << lineCase.line;
    }
}

TEST_F(DebugSourcesTest, FindMethodsInRangeReturnsMethodsOfRange)
{
    // Three methods on the same nested level, one line each.
    const MethodRange firstMethodRange = MakeLineRange(outerMethodToken, 5, 1, 30);
    const MethodRange secondMethodRange = MakeLineRange(secondOuterMethodToken, 10, 1, 30);
    const MethodRange thirdMethodRange = MakeLineRange(nestedMethodToken, 15, 1, 30);
    PDBInfo pdbInfo =
        MakePdbInfo(nullptr, MakeSourceMethodRanges(0, {{firstMethodRange, secondMethodRange, thirdMethodRange}}));
    std::vector<mdMethodDef> methodTokens;

    // A range that covers the second method only.
    ASSERT_EQ(DebugSources::FindMethodsInRange(pdbInfo, 0, MakeLocation(10, 0, 10, 0), methodTokens), S_OK);
    EXPECT_EQ(methodTokens, (std::vector<mdMethodDef>{secondOuterMethodToken}));

    // A range that starts in the second method and ends in the third one.
    ASSERT_EQ(DebugSources::FindMethodsInRange(pdbInfo, 0, MakeLocation(10, 5, 15, 10), methodTokens), S_OK);
    EXPECT_EQ(methodTokens, (std::vector<mdMethodDef>{secondOuterMethodToken, nestedMethodToken}));

    // A range that covers no code.
    ASSERT_EQ(DebugSources::FindMethodsInRange(pdbInfo, 0, MakeLocation(6, 0, 9, 0), methodTokens), S_OK);
    EXPECT_TRUE(methodTokens.empty());
}

TEST_F(DebugSourcesTest, FindMethodsInRangeComparesColumnsOfRangeEnd)
{
    // The method starts at column 10 of line 10.
    const MethodRange methodRange = MakeRange(outerMethodToken, 10, 10, 20, 30);
    PDBInfo pdbInfo = MakePdbInfo(nullptr, MakeSourceMethodRanges(0, {{methodRange}}));
    std::vector<mdMethodDef> methodTokens;

    // The range ends before the method starts, so the method does not intersect the range.
    ASSERT_EQ(DebugSources::FindMethodsInRange(pdbInfo, 0, MakeLocation(10, 0, 10, 9), methodTokens), S_OK);
    EXPECT_TRUE(methodTokens.empty());

    // The range ends at the column at which the method starts, so the method intersects the range.
    ASSERT_EQ(DebugSources::FindMethodsInRange(pdbInfo, 0, MakeLocation(10, 0, 10, 10), methodTokens), S_OK);
    EXPECT_EQ(methodTokens, (std::vector<mdMethodDef>{outerMethodToken}));
}

TEST_F(DebugSourcesTest, FindMethodsInRangeChecksAllNestedLevels)
{
    // The nested method is inside the outer one, so the lines of the nested method belong to both methods.
    const MethodRange methodRange = MakeRange(outerMethodToken, 1, 1, 30, 10);
    const MethodRange nestedMethodRange = MakeRange(nestedMethodToken, 10, 5, 12, 20);
    PDBInfo pdbInfo = MakePdbInfo(nullptr, MakeSourceMethodRanges(0, {{methodRange}, {nestedMethodRange}}));
    std::vector<mdMethodDef> methodTokens;

    ASSERT_EQ(DebugSources::FindMethodsInRange(pdbInfo, 0, MakeGutterLocation(11), methodTokens), S_OK);
    EXPECT_EQ(methodTokens, (std::vector<mdMethodDef>{outerMethodToken, nestedMethodToken}));

    // The lines of the outer method only belong to the outer method.
    ASSERT_EQ(DebugSources::FindMethodsInRange(pdbInfo, 0, MakeGutterLocation(20), methodTokens), S_OK);
    EXPECT_EQ(methodTokens, (std::vector<mdMethodDef>{outerMethodToken}));
}

TEST_F(DebugSourcesTest, FindMethodsInRangeReportsTokenOnce)
{
    // The same method is stored on two nested levels, for example, when constructor parts share a source range:
    // the token is reported once.
    const MethodRange ctorRange = MakeLineRange(ctorToken, 5, 1, 20, true);
    PDBInfo pdbInfo = MakePdbInfo(nullptr, MakeSourceMethodRanges(0, {{ctorRange}, {ctorRange}}));
    std::vector<mdMethodDef> methodTokens;

    ASSERT_EQ(DebugSources::FindMethodsInRange(pdbInfo, 0, MakeGutterLocation(5), methodTokens), S_OK);
    EXPECT_EQ(methodTokens, (std::vector<mdMethodDef>{ctorToken}));
}

// -----------------------------------------------------------------------------
// ResolveBreakpoints()
// -----------------------------------------------------------------------------

TEST_F(DebugSourcesTest, ResolveBreakpointsFailsForUnknownSourceFile)
{
    FakeModule &module = AddModuleWithoutImage();
    const MethodRange methodRange = MakeRange(outerMethodToken, 1, 1, 10, 30);
    PDBInfo pdbInfo = MakePdbInfo(&module, MakeSourceMethodRanges(0, {{methodRange}}));
    std::vector<ResolvedBreakpoint> resolvedPoints;
    SequencePointsBuffer seqPointsBuffer;

    EXPECT_EQ(DebugSources::ResolveBreakpoints(pdbInfo, 1, 5, 0, resolvedPoints, seqPointsBuffer), E_FAIL);
    EXPECT_TRUE(resolvedPoints.empty());
    // The PDB is not searched when the source file has no method ranges.
    EXPECT_TRUE(GetStub().resolveBreakpointsRequests.empty());
}

TEST_F(DebugSourcesTest, ResolveBreakpointsFailsAfterLastMethod)
{
    FakeModule &module = AddModuleWithoutImage();
    const MethodRange methodRange = MakeRange(outerMethodToken, 1, 1, 10, 30);
    PDBInfo pdbInfo = MakePdbInfo(&module, MakeSourceMethodRanges(0, {{methodRange}}));
    std::vector<ResolvedBreakpoint> resolvedPoints;
    SequencePointsBuffer seqPointsBuffer;

    EXPECT_EQ(DebugSources::ResolveBreakpoints(pdbInfo, 0, 11, 0, resolvedPoints, seqPointsBuffer), E_FAIL);
    EXPECT_TRUE(resolvedPoints.empty());
    // The PDB is not searched when the line belongs to no method.
    EXPECT_TRUE(GetStub().resolveBreakpointsRequests.empty());
}

TEST_F(DebugSourcesTest, ResolveBreakpointsFailsWithoutMethodRangesOfSourceFile)
{
    // A source file without method ranges (for example, a source file without code) resolves no breakpoint.
    FakeModule &module = AddModuleWithoutImage();
    PDBInfo pdbInfo = MakePdbInfo(&module, MakeSourceMethodRanges(0, {}));
    std::vector<ResolvedBreakpoint> resolvedPoints;
    SequencePointsBuffer seqPointsBuffer;

    EXPECT_EQ(DebugSources::ResolveBreakpoints(pdbInfo, 0, 5, 0, resolvedPoints, seqPointsBuffer), E_FAIL);
    EXPECT_TRUE(resolvedPoints.empty());
    EXPECT_TRUE(GetStub().resolveBreakpointsRequests.empty());
}

TEST_F(DebugSourcesTest, ResolveBreakpointsResolvesFirstLineOfMethod)
{
    FakeModule &module = AddModuleWithoutImage();
    const MethodRange methodRange = MakeRange(outerMethodToken, 10, 4, 20, 30);
    constexpr DebugInfoStub::PdbResolvedBreakpoint resolvedBreakpoint{outerMethodToken, 10, 4, 10, 30, 0};
    PDBInfo pdbInfo = MakePdbInfo(&module, MakeSourceMethodRanges(0, {{methodRange}}));
    GetStub().pdbResolvedBreakpoints = {resolvedBreakpoint};
    std::vector<ResolvedBreakpoint> resolvedPoints;
    SequencePointsBuffer seqPointsBuffer;

    ASSERT_EQ(DebugSources::ResolveBreakpoints(pdbInfo, 0, 10, 0, resolvedPoints, seqPointsBuffer), S_OK);

    // The line is the first line of the method, so the line and the column of the breakpoint are passed to the PDB
    // reader as is.
    ASSERT_EQ(GetStub().resolveBreakpointsRequests.size(), 1U);
    const DebugInfoStub::ResolveBreakpointsRequest &request = GetStub().resolveBreakpointsRequests.at(0);
    EXPECT_EQ(request.methodTokens, (std::vector<mdMethodDef>{outerMethodToken}));
    EXPECT_EQ(request.nestedMethodToken, noNestedToken);
    EXPECT_EQ(request.sourceLine, 10);
    EXPECT_EQ(request.sourceColumn, 0);
}

TEST_F(DebugSourcesTest, ResolveBreakpointsResolvesLineInsideMethod)
{
    FakeModule &module = AddModuleWithoutImage();
    const MethodRange methodRange = MakeRange(outerMethodToken, 1, 1, 10, 30);
    constexpr DebugInfoStub::PdbResolvedBreakpoint resolvedBreakpoint{outerMethodToken, 5, 3, 5, 20, 7};
    PDBInfo pdbInfo = MakePdbInfo(&module, MakeSourceMethodRanges(0, {{methodRange}}));
    GetStub().pdbResolvedBreakpoints = {resolvedBreakpoint};
    std::vector<ResolvedBreakpoint> resolvedPoints;
    SequencePointsBuffer seqPointsBuffer;

    ASSERT_EQ(DebugSources::ResolveBreakpoints(pdbInfo, 0, 5, 3, resolvedPoints, seqPointsBuffer), S_OK);

    // The line belongs to the method, so the PDB reader receives its token and the line as is.
    ASSERT_EQ(GetStub().resolveBreakpointsRequests.size(), 1U);
    const DebugInfoStub::ResolveBreakpointsRequest &request = GetStub().resolveBreakpointsRequests.at(0);
    EXPECT_EQ(request.pdbHandle, pdbInfo.m_pdbHandle);
    EXPECT_EQ(request.methodTokens, (std::vector<mdMethodDef>{outerMethodToken}));
    EXPECT_EQ(request.nestedMethodToken, noNestedToken);
    EXPECT_EQ(request.sourceFileIndex, 0U);
    EXPECT_EQ(request.sourceLine, 5);
    EXPECT_EQ(request.sourceColumn, 3);

    // The resolved breakpoint keeps a reference to the module, so the debugger can set the breakpoint later.
    ASSERT_EQ(resolvedPoints.size(), 1U);
    const ResolvedBreakpoint &point = resolvedPoints.at(0);
    EXPECT_EQ(point.methodToken, outerMethodToken);
    EXPECT_EQ(point.startLine, 5);
    EXPECT_EQ(point.startColumn, 3);
    EXPECT_EQ(point.endLine, 5);
    EXPECT_EQ(point.endColumn, 20);
    EXPECT_EQ(point.ilOffset, 7U);
    EXPECT_EQ(point.trModule.GetPtr(), static_cast<ICorDebugModule *>(&module));
    EXPECT_EQ(module.RefCount(), 2U);
}

TEST_F(DebugSourcesTest, ResolveBreakpointsMovesLineToFirstMethodBelow)
{
    FakeModule &module = AddModuleWithoutImage();
    const MethodRange methodRange = MakeRange(outerMethodToken, 10, 4, 20, 30);
    constexpr DebugInfoStub::PdbResolvedBreakpoint resolvedBreakpoint{outerMethodToken, 10, 4, 20, 30, 0};
    PDBInfo pdbInfo = MakePdbInfo(&module, MakeSourceMethodRanges(0, {{methodRange}}));
    GetStub().pdbResolvedBreakpoints = {resolvedBreakpoint};
    std::vector<ResolvedBreakpoint> resolvedPoints;
    SequencePointsBuffer seqPointsBuffer;

    ASSERT_EQ(DebugSources::ResolveBreakpoints(pdbInfo, 0, 3, 0, resolvedPoints, seqPointsBuffer), S_OK);

    // The line has no code, so the resolver moves it to the first line and column of the method below.
    ASSERT_EQ(GetStub().resolveBreakpointsRequests.size(), 1U);
    const DebugInfoStub::ResolveBreakpointsRequest &request = GetStub().resolveBreakpointsRequests.at(0);
    EXPECT_EQ(request.methodTokens, (std::vector<mdMethodDef>{outerMethodToken}));
    EXPECT_EQ(request.sourceLine, 10);
    EXPECT_EQ(request.sourceColumn, 4);
}

TEST_F(DebugSourcesTest, ResolveBreakpointsReportsDeepestNestedMethod)
{
    // The nested method is inside the outer one, so the line of the nested method belongs to both methods and the
    // resolver reports the nested one.
    FakeModule &module = AddModuleWithoutImage();
    const MethodRange methodRange = MakeRange(outerMethodToken, 1, 1, 20, 10);
    const MethodRange nestedMethodRange = MakeRange(nestedMethodToken, 5, 3, 8, 20);
    constexpr DebugInfoStub::PdbResolvedBreakpoint resolvedBreakpoint{nestedMethodToken, 6, 3, 6, 20, 0};
    PDBInfo pdbInfo = MakePdbInfo(&module, MakeSourceMethodRanges(0, {{methodRange}, {nestedMethodRange}}));
    GetStub().pdbResolvedBreakpoints = {resolvedBreakpoint};
    std::vector<ResolvedBreakpoint> resolvedPoints;
    SequencePointsBuffer seqPointsBuffer;

    ASSERT_EQ(DebugSources::ResolveBreakpoints(pdbInfo, 0, 6, 0, resolvedPoints, seqPointsBuffer), S_OK);

    ASSERT_EQ(GetStub().resolveBreakpointsRequests.size(), 1U);
    const DebugInfoStub::ResolveBreakpointsRequest &request = GetStub().resolveBreakpointsRequests.at(0);
    EXPECT_EQ(request.methodTokens, (std::vector<mdMethodDef>{nestedMethodToken}));
    EXPECT_EQ(request.nestedMethodToken, noNestedToken);
}

TEST_F(DebugSourcesTest, ResolveBreakpointsReportsClosestNestedMethodByColumn)
{
    // A breakpoint on the first line of the nested method belongs to the outer method, and the nested method is
    // reported as the closest one when the column is at or after the column at which the nested method starts.
    FakeModule &module = AddModuleWithoutImage();
    const MethodRange methodRange = MakeRange(outerMethodToken, 1, 1, 20, 10);
    const MethodRange nestedMethodRange = MakeRange(nestedMethodToken, 5, 10, 8, 20);
    PDBInfo pdbInfo = MakePdbInfo(&module, MakeSourceMethodRanges(0, {{methodRange}, {nestedMethodRange}}));

    // The column of the breakpoint and the nested method token that the resolver must report.
    struct ColumnCase
    {
        int32_t column{0};
        mdMethodDef expectedNestedToken{noNestedToken};
    };
    const std::vector<ColumnCase> columnCases{
        {0, nestedMethodToken},  // No column: the resolver decides, the same way as before column support.
        {9, noNestedToken},      // Before the nested method starts.
        {10, nestedMethodToken}, // At the column at which the nested method starts.
        {15, nestedMethodToken}, // After the column at which the nested method starts.
    };
    constexpr DebugInfoStub::PdbResolvedBreakpoint resolvedBreakpoint{outerMethodToken, 5, 10, 5, 20, 0};
    GetStub().pdbResolvedBreakpoints = {resolvedBreakpoint};

    for (const ColumnCase &columnCase : columnCases)
    {
        std::vector<ResolvedBreakpoint> resolvedPoints;
        SequencePointsBuffer seqPointsBuffer;

        ASSERT_EQ(DebugSources::ResolveBreakpoints(pdbInfo, 0, 5, columnCase.column, resolvedPoints, seqPointsBuffer),
                  S_OK)
            << "column " << columnCase.column;

        ASSERT_EQ(GetStub().resolveBreakpointsRequests.size(), 1U);
        const DebugInfoStub::ResolveBreakpointsRequest &request = GetStub().resolveBreakpointsRequests.at(0);
        EXPECT_EQ(request.methodTokens, (std::vector<mdMethodDef>{outerMethodToken})) << "column " << columnCase.column;
        EXPECT_EQ(request.nestedMethodToken, columnCase.expectedNestedToken) << "column " << columnCase.column;
        GetStub().resolveBreakpointsRequests.clear();
    }
}

TEST_F(DebugSourcesTest, ResolveBreakpointsReportsNestedMethodAfterLineWithoutCode)
{
    // The line has no code and is inside the outer method, before the second nested method.
    FakeModule &module = AddModuleWithoutImage();
    const MethodRange methodRange = MakeRange(outerMethodToken, 1, 1, 30, 10);
    const MethodRange nestedMethodRange = MakeRange(nestedMethodToken, 5, 1, 8, 10);
    const MethodRange deeplyNestedMethodRange = MakeRange(deeplyNestedMethodToken, 15, 1, 18, 10);
    constexpr DebugInfoStub::PdbResolvedBreakpoint resolvedBreakpoint{outerMethodToken, 12, 0, 14, 0, 0};
    PDBInfo pdbInfo =
        MakePdbInfo(&module, MakeSourceMethodRanges(0, {{methodRange}, {nestedMethodRange, deeplyNestedMethodRange}}));
    GetStub().pdbResolvedBreakpoints = {resolvedBreakpoint};
    std::vector<ResolvedBreakpoint> resolvedPoints;
    SequencePointsBuffer seqPointsBuffer;

    ASSERT_EQ(DebugSources::ResolveBreakpoints(pdbInfo, 0, 12, 0, resolvedPoints, seqPointsBuffer), S_OK);

    ASSERT_EQ(GetStub().resolveBreakpointsRequests.size(), 1U);
    const DebugInfoStub::ResolveBreakpointsRequest &request = GetStub().resolveBreakpointsRequests.at(0);
    EXPECT_EQ(request.methodTokens, (std::vector<mdMethodDef>{outerMethodToken}));
    EXPECT_EQ(request.nestedMethodToken, deeplyNestedMethodToken);
    EXPECT_EQ(request.sourceLine, 12);
}

TEST_F(DebugSourcesTest, ResolveBreakpointsMovesLineToConstructorStart)
{
    // The line has no code and is before the only constructor of the source file: the resolver moves the line to
    // the start of the constructor.
    FakeModule &module = AddModuleWithoutImage();
    const MethodRange ctorRange = MakeRange(ctorToken, 10, 4, 20, 30, true);
    constexpr DebugInfoStub::PdbResolvedBreakpoint resolvedBreakpoint{ctorToken, 10, 4, 20, 30, 0};
    PDBInfo pdbInfo = MakePdbInfo(&module, MakeSourceMethodRanges(0, {{ctorRange}}));
    GetStub().pdbResolvedBreakpoints = {resolvedBreakpoint};
    std::vector<ResolvedBreakpoint> resolvedPoints;
    SequencePointsBuffer seqPointsBuffer;

    ASSERT_EQ(DebugSources::ResolveBreakpoints(pdbInfo, 0, 3, 0, resolvedPoints, seqPointsBuffer), S_OK);

    ASSERT_EQ(GetStub().resolveBreakpointsRequests.size(), 1U);
    const DebugInfoStub::ResolveBreakpointsRequest &request = GetStub().resolveBreakpointsRequests.at(0);
    EXPECT_EQ(request.methodTokens, (std::vector<mdMethodDef>{ctorToken}));
    EXPECT_EQ(request.nestedMethodToken, noNestedToken);
    EXPECT_EQ(request.sourceLine, 10);
    EXPECT_EQ(request.sourceColumn, 4);
}

TEST_F(DebugSourcesTest, ResolveBreakpointsKeepsLineBeforeNestedMethod)
{
    // The line has no code and is inside the outer method, before the only nested method: the line stays as is and
    // the nested method is reported as the closest one.
    FakeModule &module = AddModuleWithoutImage();
    const MethodRange methodRange = MakeRange(outerMethodToken, 1, 1, 30, 10);
    const MethodRange nestedMethodRange = MakeRange(nestedMethodToken, 15, 4, 18, 10);
    constexpr DebugInfoStub::PdbResolvedBreakpoint resolvedBreakpoint{outerMethodToken, 12, 0, 14, 0, 0};
    PDBInfo pdbInfo = MakePdbInfo(&module, MakeSourceMethodRanges(0, {{methodRange}, {nestedMethodRange}}));
    GetStub().pdbResolvedBreakpoints = {resolvedBreakpoint};
    std::vector<ResolvedBreakpoint> resolvedPoints;
    SequencePointsBuffer seqPointsBuffer;

    ASSERT_EQ(DebugSources::ResolveBreakpoints(pdbInfo, 0, 12, 0, resolvedPoints, seqPointsBuffer), S_OK);

    ASSERT_EQ(GetStub().resolveBreakpointsRequests.size(), 1U);
    const DebugInfoStub::ResolveBreakpointsRequest &request = GetStub().resolveBreakpointsRequests.at(0);
    EXPECT_EQ(request.methodTokens, (std::vector<mdMethodDef>{outerMethodToken}));
    EXPECT_EQ(request.nestedMethodToken, nestedMethodToken);
    EXPECT_EQ(request.sourceLine, 12);
    EXPECT_EQ(request.sourceColumn, 0);
}

TEST_F(DebugSourcesTest, ResolveBreakpointsReportsConstructorPartsOfSharedLine)
{
    // Two constructor parts that share the same line: the resolver reports the token of the part on the outer nested
    // level first, then the token of the inner one.
    FakeModule &module = AddModuleWithoutImage();
    const MethodRange ctorRange = MakeRange(ctorToken, 5, 1, 5, 30, true);
    const MethodRange secondCtorRange = MakeRange(secondCtorToken, 5, 12, 5, 25, true);
    constexpr DebugInfoStub::PdbResolvedBreakpoint resolvedBreakpoint{ctorToken, 5, 1, 5, 30, 0};
    PDBInfo pdbInfo = MakePdbInfo(&module, MakeSourceMethodRanges(0, {{ctorRange}, {secondCtorRange}}));
    GetStub().pdbResolvedBreakpoints = {resolvedBreakpoint};
    std::vector<ResolvedBreakpoint> resolvedPoints;
    SequencePointsBuffer seqPointsBuffer;

    ASSERT_EQ(DebugSources::ResolveBreakpoints(pdbInfo, 0, 5, 0, resolvedPoints, seqPointsBuffer), S_OK);

    ASSERT_EQ(GetStub().resolveBreakpointsRequests.size(), 1U);
    const DebugInfoStub::ResolveBreakpointsRequest &request = GetStub().resolveBreakpointsRequests.at(0);
    EXPECT_EQ(request.methodTokens, (std::vector<mdMethodDef>{ctorToken, secondCtorToken}));
    EXPECT_EQ(request.nestedMethodToken, noNestedToken);
    EXPECT_EQ(request.sourceLine, 5);
    EXPECT_EQ(request.sourceColumn, 0);
}

TEST_F(DebugSourcesTest, ResolveBreakpointsPrefersNestedMethodAtConstructorLine)
{
    // The nested method starts at the line of the constructor part, so the resolver prefers the nested method over
    // the constructor.
    FakeModule &module = AddModuleWithoutImage();
    const MethodRange ctorRange = MakeRange(ctorToken, 5, 1, 5, 30, true);
    const MethodRange methodRange = MakeRange(outerMethodToken, 5, 20, 5, 29);
    constexpr DebugInfoStub::PdbResolvedBreakpoint resolvedBreakpoint{outerMethodToken, 5, 20, 5, 29, 0};
    PDBInfo pdbInfo = MakePdbInfo(&module, MakeSourceMethodRanges(0, {{ctorRange}, {methodRange}}));
    GetStub().pdbResolvedBreakpoints = {resolvedBreakpoint};
    std::vector<ResolvedBreakpoint> resolvedPoints;
    SequencePointsBuffer seqPointsBuffer;

    ASSERT_EQ(DebugSources::ResolveBreakpoints(pdbInfo, 0, 5, 0, resolvedPoints, seqPointsBuffer), S_OK);

    ASSERT_EQ(GetStub().resolveBreakpointsRequests.size(), 1U);
    const DebugInfoStub::ResolveBreakpointsRequest &request = GetStub().resolveBreakpointsRequests.at(0);
    EXPECT_EQ(request.methodTokens, (std::vector<mdMethodDef>{outerMethodToken}));
    EXPECT_EQ(request.nestedMethodToken, noNestedToken);
}

TEST_F(DebugSourcesTest, ResolveBreakpointsReportsConstructorPartsOfNestedRanges)
{
    // The inner constructor part is nested into the outer one, and the line belongs to both parts.
    FakeModule &module = AddModuleWithoutImage();
    const MethodRange ctorRange = MakeRange(ctorToken, 5, 1, 10, 30, true);
    const MethodRange secondCtorRange = MakeRange(secondCtorToken, 7, 1, 8, 20, true);
    constexpr DebugInfoStub::PdbResolvedBreakpoint resolvedBreakpoint{secondCtorToken, 8, 1, 8, 20, 0};
    PDBInfo pdbInfo = MakePdbInfo(&module, MakeSourceMethodRanges(0, {{ctorRange}, {secondCtorRange}}));
    GetStub().pdbResolvedBreakpoints = {resolvedBreakpoint};
    std::vector<ResolvedBreakpoint> resolvedPoints;
    SequencePointsBuffer seqPointsBuffer;

    ASSERT_EQ(DebugSources::ResolveBreakpoints(pdbInfo, 0, 8, 0, resolvedPoints, seqPointsBuffer), S_OK);

    ASSERT_EQ(GetStub().resolveBreakpointsRequests.size(), 1U);
    const DebugInfoStub::ResolveBreakpointsRequest &request = GetStub().resolveBreakpointsRequests.at(0);
    EXPECT_EQ(request.methodTokens, (std::vector<mdMethodDef>{ctorToken, secondCtorToken}));
    EXPECT_EQ(request.nestedMethodToken, noNestedToken);
}

TEST_F(DebugSourcesTest, ResolveBreakpointsReportsPdbReaderFailure)
{
    FakeModule &module = AddModuleWithoutImage();
    const MethodRange methodRange = MakeRange(outerMethodToken, 1, 1, 10, 30);
    PDBInfo pdbInfo = MakePdbInfo(&module, MakeSourceMethodRanges(0, {{methodRange}}));
    GetStub().resolveBreakpointsResult = E_FAIL;
    std::vector<ResolvedBreakpoint> resolvedPoints;
    SequencePointsBuffer seqPointsBuffer;

    EXPECT_EQ(DebugSources::ResolveBreakpoints(pdbInfo, 0, 5, 0, resolvedPoints, seqPointsBuffer), E_FAIL);
    EXPECT_TRUE(resolvedPoints.empty());
    // The module is not referenced when the PDB reader reports a failure.
    EXPECT_EQ(module.RefCount(), 1U);
}

TEST_F(DebugSourcesTest, ResolveBreakpointsSetsModuleOfEveryResolvedPoint)
{
    FakeModule &module = AddModuleWithoutImage();
    const MethodRange methodRange = MakeRange(outerMethodToken, 1, 1, 10, 30);
    constexpr DebugInfoStub::PdbResolvedBreakpoint firstResolvedBreakpoint{outerMethodToken, 5, 3, 5, 20, 7};
    constexpr DebugInfoStub::PdbResolvedBreakpoint secondResolvedBreakpoint{nestedMethodToken, 8, 3, 8, 20, 12};
    PDBInfo pdbInfo = MakePdbInfo(&module, MakeSourceMethodRanges(0, {{methodRange}}));
    GetStub().pdbResolvedBreakpoints = {firstResolvedBreakpoint, secondResolvedBreakpoint};
    std::vector<ResolvedBreakpoint> resolvedPoints;
    SequencePointsBuffer seqPointsBuffer;

    ASSERT_EQ(DebugSources::ResolveBreakpoints(pdbInfo, 0, 5, 0, resolvedPoints, seqPointsBuffer), S_OK);

    // Every resolved point keeps its own reference to the module.
    ASSERT_EQ(resolvedPoints.size(), 2U);
    for (const ResolvedBreakpoint &point : resolvedPoints)
    {
        EXPECT_EQ(point.trModule.GetPtr(), static_cast<ICorDebugModule *>(&module));
    }
    EXPECT_EQ(module.RefCount(), 3U);
}

// -----------------------------------------------------------------------------
// FillMethodRanges()
// -----------------------------------------------------------------------------

TEST_F(DebugSourcesTest, FillMethodRangesFailsWithoutModuleMetadata)
{
    FakeModule &module = AddModuleWithoutImage();
    // A module without a metadata import reports that it has no metadata.
    module.pMetaDataImport = nullptr;
    const PdbHandle pdbHandle{PdbImage()};
    SourceMethodRanges sourceMethodRanges;

    EXPECT_EQ(DebugSources::FillMethodRanges(&module, pdbHandle.Get(), sourceMethodRanges), E_NOINTERFACE);
    // The PDB is not read when the constructors of the module are unknown.
    EXPECT_TRUE(GetStub().getMethodsRangesRequests.empty());
}

TEST_F(DebugSourcesTest, FillMethodRangesReportsConstructorsOfModule)
{
    GetStub().metaDataImport.AddType(firstTypeToken);
    GetStub().metaDataImport.AddMethod(firstTypeToken, ctorToken, W(".ctor"));
    GetStub().metaDataImport.AddMethod(firstTypeToken, secondCtorToken, W(".ctor"));
    GetStub().metaDataImport.AddMethod(firstTypeToken, outerMethodToken, W("Method"));
    GetStub().metaDataImport.AddType(secondTypeToken);
    GetStub().metaDataImport.AddMethod(secondTypeToken, staticCtorToken, W(".cctor"));
    GetStub().metaDataImport.AddMethod(secondTypeToken, nestedMethodToken, W("Method"));
    FakeModule &module = AddModuleWithoutImage();
    const PdbHandle pdbHandle{PdbImage()};
    SourceMethodRanges sourceMethodRanges;

    ASSERT_EQ(DebugSources::FillMethodRanges(&module, pdbHandle.Get(), sourceMethodRanges), S_OK);
    EXPECT_TRUE(sourceMethodRanges.empty());

    // The PDB reader receives the tokens of all constructors of the module, including the overloads of a
    // constructor and the static constructors, and no token of a normal method.
    ASSERT_EQ(GetStub().getMethodsRangesRequests.size(), 1U);
    const DebugInfoStub::GetMethodsRangesRequest &request = GetStub().getMethodsRangesRequests.at(0);
    EXPECT_EQ(request.pdbHandle, pdbHandle.Get());
    std::vector<mdMethodDef> constrTokens(request.constrTokens.cbegin(), request.constrTokens.cend());
    std::sort(constrTokens.begin(), constrTokens.end());
    EXPECT_EQ(constrTokens, (std::vector<mdMethodDef>{ctorToken, secondCtorToken, staticCtorToken}));
}

TEST_F(DebugSourcesTest, FillMethodRangesAcceptsModuleWithoutConstructors)
{
    // A module whose types declare no constructors has no constructor tokens, and the PDB is read the same way.
    GetStub().metaDataImport.AddType(firstTypeToken);
    GetStub().metaDataImport.AddMethod(firstTypeToken, outerMethodToken, W("Method"));
    FakeModule &module = AddModuleWithoutImage();
    const PdbHandle pdbHandle{PdbImage()};
    SourceMethodRanges sourceMethodRanges;

    ASSERT_EQ(DebugSources::FillMethodRanges(&module, pdbHandle.Get(), sourceMethodRanges), S_OK);
    ASSERT_EQ(GetStub().getMethodsRangesRequests.size(), 1U);
    EXPECT_TRUE(GetStub().getMethodsRangesRequests.at(0).constrTokens.empty());
}

TEST_F(DebugSourcesTest, FillMethodRangesReportsPdbReaderFailure)
{
    FakeModule &module = AddModuleWithoutImage();
    const PdbHandle pdbHandle{PdbImage()};
    GetStub().getMethodsRangesResult = E_FAIL;
    SourceMethodRanges sourceMethodRanges;

    EXPECT_EQ(DebugSources::FillMethodRanges(&module, pdbHandle.Get(), sourceMethodRanges), E_FAIL);
    EXPECT_TRUE(sourceMethodRanges.empty());
}

TEST_F(DebugSourcesTest, FillMethodRangesClearsRangesWhenPdbHasNoMethods)
{
    FakeModule &module = AddModuleWithoutImage();
    const PdbHandle pdbHandle{PdbImage()};
    const MethodRange methodRange = MakeRange(outerMethodToken, 1, 1, 10, 30);
    SourceMethodRanges sourceMethodRanges;
    sourceMethodRanges.emplace(0, MethodRanges{{methodRange}});

    ASSERT_EQ(DebugSources::FillMethodRanges(&module, pdbHandle.Get(), sourceMethodRanges), S_OK);
    EXPECT_TRUE(sourceMethodRanges.empty());
}

TEST_F(DebugSourcesTest, FillMethodRangesSortsRangesIntoNestedLevels)
{
    // The nested method is inside the first outer method, so it goes to the next nested level.
    FakeModule &module = AddModuleWithoutImage();
    const PdbHandle pdbHandle{PdbImage()};
    const MethodRange outerRange = MakeRange(outerMethodToken, 1, 1, 20, 30);
    const MethodRange secondOuterRange = MakeRange(secondOuterMethodToken, 30, 1, 40, 30);
    const MethodRange nestedRange = MakeRange(nestedMethodToken, 5, 3, 8, 20);
    SetPdbMethodRanges(0, {outerRange, secondOuterRange, nestedRange});
    SourceMethodRanges sourceMethodRanges;

    ASSERT_EQ(DebugSources::FillMethodRanges(&module, pdbHandle.Get(), sourceMethodRanges), S_OK);
    ASSERT_EQ(sourceMethodRanges.size(), 1U);
    ExpectMethodRanges(sourceMethodRanges.at(0), {{outerRange, secondOuterRange}, {nestedRange}});
}

TEST_F(DebugSourcesTest, FillMethodRangesSortsRangesIntoNestedLevelsRegardlessOfOrder)
{
    // The ranges of FillMethodRangesSortsRangesIntoNestedLevels() in the orders that are not ideal for the
    // resolver: the nested method is reported first, or the outer method that precedes the other one is reported
    // last. The nested levels must not depend on the order.
    const MethodRange outerRange = MakeRange(outerMethodToken, 1, 1, 20, 30);
    const MethodRange secondOuterRange = MakeRange(secondOuterMethodToken, 30, 1, 40, 30);
    const MethodRange nestedRange = MakeRange(nestedMethodToken, 5, 3, 8, 20);

    for (const std::vector<MethodRange> &ranges : {std::vector<MethodRange>{nestedRange, secondOuterRange, outerRange},
                                                   std::vector<MethodRange>{secondOuterRange, outerRange, nestedRange}})
    {
        FakeModule &module = AddModuleWithoutImage();
        const PdbHandle pdbHandle{PdbImage()};
        SetPdbMethodRanges(0, ranges);
        SourceMethodRanges sourceMethodRanges;

        ASSERT_EQ(DebugSources::FillMethodRanges(&module, pdbHandle.Get(), sourceMethodRanges), S_OK);
        ASSERT_EQ(sourceMethodRanges.size(), 1U);
        ExpectMethodRanges(sourceMethodRanges.at(0), {{outerRange, secondOuterRange}, {nestedRange}});
    }
}

TEST_F(DebugSourcesTest, FillMethodRangesSortsRangesIntoDeeplyNestedLevels)
{
    // Every method is inside the method of the previous nested level.
    FakeModule &module = AddModuleWithoutImage();
    const PdbHandle pdbHandle{PdbImage()};
    const MethodRange methodRange = MakeRange(outerMethodToken, 1, 1, 40, 30);
    const MethodRange nestedMethodRange = MakeRange(nestedMethodToken, 5, 3, 30, 20);
    const MethodRange deeplyNestedMethodRange = MakeRange(deeplyNestedMethodToken, 10, 5, 12, 10);
    SetPdbMethodRanges(0, {methodRange, nestedMethodRange, deeplyNestedMethodRange});
    SourceMethodRanges sourceMethodRanges;

    ASSERT_EQ(DebugSources::FillMethodRanges(&module, pdbHandle.Get(), sourceMethodRanges), S_OK);
    ASSERT_EQ(sourceMethodRanges.size(), 1U);
    ExpectMethodRanges(sourceMethodRanges.at(0), {{methodRange}, {nestedMethodRange}, {deeplyNestedMethodRange}});
}

TEST_F(DebugSourcesTest, FillMethodRangesSortsRangesIntoDeeplyNestedLevelsRegardlessOfOrder)
{
    // The ranges of FillMethodRangesSortsRangesIntoDeeplyNestedLevels() in the orders that are not ideal for the
    // resolver: the deeply nested method is reported first, or the method that contains it is reported after it.
    // A range that is added around the ranges that are already on a level moves them to the next nested level, so
    // the nested levels must not depend on the order.
    const MethodRange methodRange = MakeRange(outerMethodToken, 1, 1, 40, 30);
    const MethodRange nestedMethodRange = MakeRange(nestedMethodToken, 5, 3, 30, 20);
    const MethodRange deeplyNestedMethodRange = MakeRange(deeplyNestedMethodToken, 10, 5, 12, 10);

    for (const std::vector<MethodRange> &ranges :
         {std::vector<MethodRange>{deeplyNestedMethodRange, nestedMethodRange, methodRange},
          std::vector<MethodRange>{methodRange, deeplyNestedMethodRange, nestedMethodRange}})
    {
        FakeModule &module = AddModuleWithoutImage();
        const PdbHandle pdbHandle{PdbImage()};
        SetPdbMethodRanges(0, ranges);
        SourceMethodRanges sourceMethodRanges;

        ASSERT_EQ(DebugSources::FillMethodRanges(&module, pdbHandle.Get(), sourceMethodRanges), S_OK);
        ASSERT_EQ(sourceMethodRanges.size(), 1U);
        ExpectMethodRanges(sourceMethodRanges.at(0), {{methodRange}, {nestedMethodRange}, {deeplyNestedMethodRange}});
    }
}

TEST_F(DebugSourcesTest, FillMethodRangesSortsRangesOfEachSourceFile)
{
    FakeModule &module = AddModuleWithoutImage();
    const PdbHandle pdbHandle{PdbImage()};
    const MethodRange outerRange = MakeRange(outerMethodToken, 1, 1, 20, 30);
    const MethodRange nestedRange = MakeRange(nestedMethodToken, 5, 3, 8, 20);
    SetPdbMethodRanges(0, {outerRange});
    SetPdbMethodRanges(1, {outerRange, nestedRange});
    SourceMethodRanges sourceMethodRanges;

    ASSERT_EQ(DebugSources::FillMethodRanges(&module, pdbHandle.Get(), sourceMethodRanges), S_OK);
    ASSERT_EQ(sourceMethodRanges.size(), 2U);
    ExpectMethodRanges(sourceMethodRanges.at(0), {{outerRange}});
    ExpectMethodRanges(sourceMethodRanges.at(1), {{outerRange}, {nestedRange}});
}

TEST_F(DebugSourcesTest, FillMethodRangesMergesPartsOfConstructor)
{
    // The parts of the constructor (the sequence points of its statements) are merged into one range, and the
    // range of another constructor is left as is.
    FakeModule &module = AddModuleWithoutImage();
    const PdbHandle pdbHandle{PdbImage()};
    const MethodRange firstCtorPartRange = MakeLineRange(ctorToken, 5, 1, 30, true);
    const MethodRange secondCtorPartRange = MakeLineRange(ctorToken, 7, 1, 20, true);
    const MethodRange mergedCtorRange = MakeRange(ctorToken, 5, 1, 7, 20, true);
    const MethodRange otherCtorRange = MakeLineRange(secondCtorToken, 10, 1, 15, true);
    SetPdbMethodRanges(0, {firstCtorPartRange, secondCtorPartRange, otherCtorRange});
    SourceMethodRanges sourceMethodRanges;

    ASSERT_EQ(DebugSources::FillMethodRanges(&module, pdbHandle.Get(), sourceMethodRanges), S_OK);
    ASSERT_EQ(sourceMethodRanges.size(), 1U);
    ExpectMethodRanges(sourceMethodRanges.at(0), {{mergedCtorRange, otherCtorRange}});
}

TEST_F(DebugSourcesTest, FillMethodRangesMergesPartsOfConstructorRegardlessOfOrder)
{
    // The ranges of FillMethodRangesMergesPartsOfConstructor() in the reverse order: the parts of the constructor
    // are reported last-to-first, so the parts are placed before the ranges that are already on the level.
    FakeModule &module = AddModuleWithoutImage();
    const PdbHandle pdbHandle{PdbImage()};
    const MethodRange firstCtorPartRange = MakeLineRange(ctorToken, 5, 1, 30, true);
    const MethodRange secondCtorPartRange = MakeLineRange(ctorToken, 7, 1, 20, true);
    const MethodRange mergedCtorRange = MakeRange(ctorToken, 5, 1, 7, 20, true);
    const MethodRange otherCtorRange = MakeLineRange(secondCtorToken, 10, 1, 15, true);
    SetPdbMethodRanges(0, {otherCtorRange, secondCtorPartRange, firstCtorPartRange});
    SourceMethodRanges sourceMethodRanges;

    ASSERT_EQ(DebugSources::FillMethodRanges(&module, pdbHandle.Get(), sourceMethodRanges), S_OK);
    ASSERT_EQ(sourceMethodRanges.size(), 1U);
    ExpectMethodRanges(sourceMethodRanges.at(0), {{mergedCtorRange, otherCtorRange}});
}

TEST_F(DebugSourcesTest, FillMethodRangesKeepsSharedConstructorPartsOnSeparateLevels)
{
    // Constructor parts that share the same source range (for example, `int i = 0;`) are nested into one another,
    // so they are placed on separate nested levels. The part with the smaller method token goes to the outer
    // level, whatever order the PDB reader reports the parts in.
    const MethodRange firstPart = MakeLineRange(ctorToken, 5, 1, 20, true);
    const MethodRange secondPart = MakeLineRange(secondCtorToken, 5, 1, 20, true);

    for (const std::vector<MethodRange> &ranges :
         {std::vector<MethodRange>{firstPart, secondPart}, std::vector<MethodRange>{secondPart, firstPart}})
    {
        FakeModule &module = AddModuleWithoutImage();
        const PdbHandle pdbHandle{PdbImage()};
        SetPdbMethodRanges(0, ranges);
        SourceMethodRanges sourceMethodRanges;

        ASSERT_EQ(DebugSources::FillMethodRanges(&module, pdbHandle.Get(), sourceMethodRanges), S_OK);
        ASSERT_EQ(sourceMethodRanges.size(), 1U);
        ExpectMethodRanges(sourceMethodRanges.at(0), {{firstPart}, {secondPart}});
    }
}

TEST_F(DebugSourcesTest, FillMethodRangesKeepsThreeSharedConstructorPartsOnSeparateLevels)
{
    // Three constructor parts that share the same source range are nested into one another as well, so every part
    // goes to its own nested level: the part with the smaller method token displaces the part with the larger one
    // to the next level, and the displaced part displaces the part that is already there, if any. The nested
    // levels must not depend on the order of the input data.
    const MethodRange firstPart = MakeLineRange(ctorToken, 5, 1, 20, true);
    const MethodRange secondPart = MakeLineRange(secondCtorToken, 5, 1, 20, true);
    const MethodRange thirdPart = MakeLineRange(thirdCtorToken, 5, 1, 20, true);

    for (const std::vector<MethodRange> &ranges : {std::vector<MethodRange>{firstPart, secondPart, thirdPart},
                                                   std::vector<MethodRange>{thirdPart, secondPart, firstPart}})
    {
        FakeModule &module = AddModuleWithoutImage();
        const PdbHandle pdbHandle{PdbImage()};
        SetPdbMethodRanges(0, ranges);
        SourceMethodRanges sourceMethodRanges;

        ASSERT_EQ(DebugSources::FillMethodRanges(&module, pdbHandle.Get(), sourceMethodRanges), S_OK);
        ASSERT_EQ(sourceMethodRanges.size(), 1U);
        ExpectMethodRanges(sourceMethodRanges.at(0), {{firstPart}, {secondPart}, {thirdPart}});
    }
}

TEST_F(DebugSourcesTest, FillMethodRangesSortsAllRangesOfSourceFileRegardlessOfOrder)
{
    // A source file with methods of two nested levels and the parts of a constructor, reported in the order that is
    // ideal for the resolver and in the reverse one. The nested levels of the whole file must not depend on the
    // order of the input data.
    const MethodRange outerRange = MakeRange(outerMethodToken, 1, 1, 20, 30);
    const MethodRange secondOuterRange = MakeRange(secondOuterMethodToken, 30, 1, 40, 30);
    const MethodRange nestedRange = MakeRange(nestedMethodToken, 5, 3, 8, 20);
    const MethodRange firstCtorPartRange = MakeLineRange(ctorToken, 22, 1, 30, true);
    const MethodRange secondCtorPartRange = MakeLineRange(ctorToken, 23, 1, 20, true);
    const MethodRange mergedCtorRange = MakeRange(ctorToken, 22, 1, 23, 20, true);

    for (const std::vector<MethodRange> &ranges :
         {std::vector<MethodRange>{outerRange, secondOuterRange, nestedRange, firstCtorPartRange, secondCtorPartRange},
          std::vector<MethodRange>{secondCtorPartRange, firstCtorPartRange, nestedRange, secondOuterRange, outerRange}})
    {
        FakeModule &module = AddModuleWithoutImage();
        const PdbHandle pdbHandle{PdbImage()};
        SetPdbMethodRanges(0, ranges);
        SourceMethodRanges sourceMethodRanges;

        ASSERT_EQ(DebugSources::FillMethodRanges(&module, pdbHandle.Get(), sourceMethodRanges), S_OK);
        ASSERT_EQ(sourceMethodRanges.size(), 1U);
        ExpectMethodRanges(sourceMethodRanges.at(0), {{outerRange, mergedCtorRange, secondOuterRange}, {nestedRange}});
    }
}

} // unnamed namespace
