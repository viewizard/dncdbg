// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DAP JSON serializers (src/protocol/to_json.cpp). The tests convert the protocol types with the same
// nlohmann::json conversion that the command and event handlers use, and check the resulting object and its
// fields. The line and column fields depend on the numbering options of the `initialize` request, so the fixture
// starts every test from the default 1-based numbering and resets it after the test.

#include "config/config.h"
#include "protocol/to_json.h"
#include <array>
#include <cstdint>
#include <gtest/gtest.h>
#include <limits>
#include <vector>

namespace
{

using nlohmann::json;

namespace Config = DNCDbg::Config;

using DNCDbg::Breakpoint;
using DNCDbg::BreakpointLocation;
using DNCDbg::Checksum;
using DNCDbg::FrameId;
using DNCDbg::GotoTarget;
using DNCDbg::Module;
using DNCDbg::Scope;
using DNCDbg::Source;
using DNCDbg::StackFrame;
using DNCDbg::SymbolStatus;
using DNCDbg::Thread;
using DNCDbg::ThreadId;
using DNCDbg::Variable;

// Identifiers and offsets that the tests store in the serialized structures. The values are not meaningful for
// the serializers; they only keep the serialized fields apart from the zero values of the structures.
constexpr uint32_t testBreakpointId = 5U;
constexpr uint32_t testGotoTargetId = 7U;
constexpr uint32_t testFrameIdValue = 1001U;
constexpr uint32_t testVariablesReference = 9U;
constexpr int32_t testSourceReference = 42;
constexpr int32_t testOtherSourceReference = 5;
constexpr int32_t testLongSourceReference = 7;
constexpr int32_t testOffset = 8;
constexpr int32_t testWideOffset = 16;
constexpr int32_t testFarOffset = 32;

// Internal (1-based) source locations used by the tests that check the client numbering conversion.
constexpr int32_t testLine = 10;
constexpr int32_t testColumn = 5;
constexpr int32_t testEndLine = 12;
constexpr int32_t testEndColumn = 8;

// Serializes `value` with the DNCDbg::to_json() overload declared in protocol/to_json.h.
template <typename T>
[[nodiscard]] json Serialize(const T &value)
{
    json j;
    DNCDbg::to_json(j, value);
    return j;
}

// Checks that a serializer builds a new JSON object even when `j` already holds object content.
template <typename T>
void ExpectReplacesPreviousObjectContent(const char *pTypeName, const T &value)
{
    SCOPED_TRACE(pTypeName);

    json j = json::object();
    j.emplace("stale", true);
    DNCDbg::to_json(j, value);

    EXPECT_TRUE(j.is_object());
    EXPECT_FALSE(j.contains("stale"));
}

// Base fixture of the serializer tests. The line and column serializers read the numbering options of the
// `initialize` request, so every test starts from the defaults and resets them afterwards.
class ToJsonTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        Config::SetLinesStartAt1(true);
        Config::SetColumnsStartAt1(true);
    }

    void TearDown() override
    {
        Config::SetLinesStartAt1(true);
        Config::SetColumnsStartAt1(true);
    }
};

// -----------------------------------------------------------------------------
// nlohmann::json integration
// -----------------------------------------------------------------------------

TEST_F(ToJsonTest, AdlConversionFindsTheSerializers)
{
    // The command and event handlers pass protocol objects to nlohmann::json directly, which finds the serializers
    // through ADL, including for the elements of a container.
    const json checksumJson = Checksum{"md5", "0123456789ABCDEF"};
    ASSERT_TRUE(checksumJson.is_object());
    EXPECT_EQ(checksumJson.at("algorithm"), "md5");
    EXPECT_EQ(checksumJson.at("checksum"), "0123456789ABCDEF");

    const std::vector<Checksum> checksums{Checksum{"md5", "AABB"}, Checksum{"sha256", "CCDD"}};
    const json checksumsJson = checksums;
    ASSERT_EQ(checksumsJson.size(), 2U);
    EXPECT_EQ(checksumsJson.at(0).at("algorithm"), "md5");
    EXPECT_EQ(checksumsJson.at(0).at("checksum"), "AABB");
    EXPECT_EQ(checksumsJson.at(1).at("algorithm"), "sha256");
    EXPECT_EQ(checksumsJson.at(1).at("checksum"), "CCDD");
}

TEST_F(ToJsonTest, SerializersReplacePreviousObjectContent)
{
    ExpectReplacesPreviousObjectContent("Checksum", Checksum{"md5", "AABB"});
    ExpectReplacesPreviousObjectContent("Source", Source{});
    ExpectReplacesPreviousObjectContent("Breakpoint", Breakpoint{});
    ExpectReplacesPreviousObjectContent("StackFrame", StackFrame(FrameId{1}));
    ExpectReplacesPreviousObjectContent("Thread", Thread{ThreadId{1}, "Main"});
    ExpectReplacesPreviousObjectContent("Scope", Scope{});
    ExpectReplacesPreviousObjectContent("Variable", Variable{});
    ExpectReplacesPreviousObjectContent("Module", Module{});
    ExpectReplacesPreviousObjectContent("GotoTarget", GotoTarget{});
    ExpectReplacesPreviousObjectContent("BreakpointLocation", BreakpointLocation{});
}

// -----------------------------------------------------------------------------
// Checksum
// -----------------------------------------------------------------------------

TEST_F(ToJsonTest, ChecksumSerializesAlgorithmAndChecksum)
{
    const json j = Serialize(Checksum{"sha256", "0123456789ABCDEF"});
    ASSERT_TRUE(j.is_object());
    ASSERT_EQ(j.size(), 2U);
    EXPECT_EQ(j.at("algorithm"), "sha256");
    EXPECT_EQ(j.at("checksum"), "0123456789ABCDEF");
}

TEST_F(ToJsonTest, ChecksumSerializesEmptyFields)
{
    // Both fields are required by the DAP specification, so an empty value is serialized instead of omitted.
    const json j = Serialize(Checksum{"", ""});
    ASSERT_EQ(j.size(), 2U);
    EXPECT_EQ(j.at("algorithm"), "");
    EXPECT_EQ(j.at("checksum"), "");
}

// -----------------------------------------------------------------------------
// Source
// -----------------------------------------------------------------------------

TEST_F(ToJsonTest, SourceSerializesFilePathNameAndReference)
{
    const json j = Serialize(Source("/app/src/main.cs", 7));
    ASSERT_TRUE(j.is_object());
    ASSERT_EQ(j.size(), 3U);
    EXPECT_EQ(j.at("name"), "main.cs");
    EXPECT_EQ(j.at("path"), "/app/src/main.cs");
    EXPECT_EQ(j.at("sourceReference"), 7);
    EXPECT_FALSE(j.contains("checksums"));
}

TEST_F(ToJsonTest, SourceSplitsWindowsFilePathIntoName)
{
    const json j = Serialize(Source("C:\\src\\main.cs", 0));
    ASSERT_EQ(j.size(), 3U);
    EXPECT_EQ(j.at("name"), "main.cs");
    EXPECT_EQ(j.at("path"), "C:\\src\\main.cs");
    // The serializer reports a zero reference as well; only a negative (invalid) value is omitted.
    EXPECT_EQ(j.at("sourceReference"), 0);
}

TEST_F(ToJsonTest, SourceSerializesDefaultAsEmptyFields)
{
    const json j = Serialize(Source{});
    ASSERT_EQ(j.size(), 3U);
    EXPECT_EQ(j.at("name"), "");
    EXPECT_EQ(j.at("path"), "");
    EXPECT_EQ(j.at("sourceReference"), 0);
}

TEST_F(ToJsonTest, SourceSerializesReferencedSourceWithoutPath)
{
    Source source;
    source.name = "embedded.cs";
    source.sourceReference = testOtherSourceReference;

    const json j = Serialize(source);
    ASSERT_EQ(j.size(), 3U);
    EXPECT_EQ(j.at("name"), "embedded.cs");
    EXPECT_EQ(j.at("path"), "");
    EXPECT_EQ(j.at("sourceReference"), testOtherSourceReference);
}

TEST_F(ToJsonTest, SourceOmitsNegativeReference)
{
    Source source;
    source.name = "embedded.cs";
    source.sourceReference = -1;

    const json j = Serialize(source);
    ASSERT_EQ(j.size(), 2U);
    EXPECT_EQ(j.at("name"), "embedded.cs");
    EXPECT_EQ(j.at("path"), "");
    EXPECT_FALSE(j.contains("sourceReference"));
}

TEST_F(ToJsonTest, SourceSerializesChecksums)
{
    Source source("/app/src/main.cs", testLongSourceReference);
    source.checksums.emplace_back("md5", "AABB");
    source.checksums.emplace_back("sha256", "CCDD");

    const json j = Serialize(source);
    const json &checksums = j.at("checksums");
    ASSERT_TRUE(checksums.is_array());
    ASSERT_EQ(checksums.size(), 2U);
    EXPECT_EQ(checksums.at(0).at("algorithm"), "md5");
    EXPECT_EQ(checksums.at(0).at("checksum"), "AABB");
    EXPECT_EQ(checksums.at(1).at("algorithm"), "sha256");
    EXPECT_EQ(checksums.at(1).at("checksum"), "CCDD");
}

TEST_F(ToJsonTest, SourceOmitsEmptyChecksums)
{
    const json j = Serialize(Source("/app/src/main.cs", 7));
    EXPECT_FALSE(j.contains("checksums"));
}

// -----------------------------------------------------------------------------
// Breakpoint
// -----------------------------------------------------------------------------

TEST_F(ToJsonTest, BreakpointSerializesRequiredFieldsByDefault)
{
    const json j = Serialize(Breakpoint{});
    ASSERT_TRUE(j.is_object());
    ASSERT_EQ(j.size(), 2U);
    EXPECT_EQ(j.at("id"), 0U);
    EXPECT_EQ(j.at("verified"), false);
    EXPECT_FALSE(j.contains("message"));
    EXPECT_FALSE(j.contains("line"));
    EXPECT_FALSE(j.contains("column"));
    EXPECT_FALSE(j.contains("endLine"));
    EXPECT_FALSE(j.contains("endColumn"));
    EXPECT_FALSE(j.contains("source"));
    EXPECT_FALSE(j.contains("instructionReference"));
    EXPECT_FALSE(j.contains("offset"));
}

TEST_F(ToJsonTest, BreakpointSerializesEveryField)
{
    Breakpoint breakpoint;
    breakpoint.id = testBreakpointId;
    breakpoint.verified = true;
    breakpoint.message = "Breakpoint resolved.";
    breakpoint.source = Source("/app/app.cs", testSourceReference);
    breakpoint.source.checksums.emplace_back("md5", "AABB");
    breakpoint.line = testLine;
    breakpoint.column = testColumn;
    breakpoint.endLine = testEndLine;
    breakpoint.endColumn = testEndColumn;
    breakpoint.instructionReference = "0x1000";
    breakpoint.offset = testOffset;

    const json j = Serialize(breakpoint);
    ASSERT_EQ(j.size(), 10U);
    EXPECT_EQ(j.at("id"), testBreakpointId);
    EXPECT_EQ(j.at("verified"), true);
    EXPECT_EQ(j.at("message"), "Breakpoint resolved.");
    EXPECT_EQ(j.at("line"), testLine);
    EXPECT_EQ(j.at("column"), testColumn);
    EXPECT_EQ(j.at("endLine"), testEndLine);
    EXPECT_EQ(j.at("endColumn"), testEndColumn);
    EXPECT_EQ(j.at("instructionReference"), "0x1000");
    EXPECT_EQ(j.at("offset"), testOffset);
    const json &source = j.at("source");
    EXPECT_EQ(source.at("name"), "app.cs");
    EXPECT_EQ(source.at("path"), "/app/app.cs");
    EXPECT_EQ(source.at("sourceReference"), testSourceReference);
    ASSERT_EQ(source.at("checksums").size(), 1U);
    EXPECT_EQ(source.at("checksums").at(0).at("algorithm"), "md5");
    EXPECT_EQ(source.at("checksums").at(0).at("checksum"), "AABB");
}

TEST_F(ToJsonTest, BreakpointOmitsUnsetOptionalFieldsWhenVerified)
{
    Breakpoint breakpoint;
    breakpoint.id = testBreakpointId;
    breakpoint.verified = true;

    const json j = Serialize(breakpoint);
    ASSERT_EQ(j.size(), 2U);
    EXPECT_EQ(j.at("id"), testBreakpointId);
    EXPECT_EQ(j.at("verified"), true);
    EXPECT_FALSE(j.contains("message"));
    EXPECT_FALSE(j.contains("line"));
    EXPECT_FALSE(j.contains("column"));
    EXPECT_FALSE(j.contains("endLine"));
    EXPECT_FALSE(j.contains("endColumn"));
    EXPECT_FALSE(j.contains("source"));
    EXPECT_FALSE(j.contains("instructionReference"));
    EXPECT_FALSE(j.contains("offset"));
}

TEST_F(ToJsonTest, BreakpointOmitsResolvedLocationWhenUnverified)
{
    Breakpoint breakpoint;
    breakpoint.id = testBreakpointId;
    breakpoint.verified = false;
    breakpoint.message = "Unbound breakpoint.";
    breakpoint.source = Source("/app/app.cs", testSourceReference);
    breakpoint.line = testLine;
    breakpoint.column = testColumn;
    breakpoint.endLine = testEndLine;
    breakpoint.endColumn = testEndColumn;
    breakpoint.instructionReference = "0x2000";
    breakpoint.offset = testWideOffset;

    const json j = Serialize(breakpoint);
    // The source and the end of the range are only reported for verified breakpoints, while the line, the column,
    // the message and the instruction reference are reported regardless of the verification state.
    ASSERT_EQ(j.size(), 7U);
    EXPECT_EQ(j.at("line"), testLine);
    EXPECT_EQ(j.at("column"), testColumn);
    EXPECT_EQ(j.at("message"), "Unbound breakpoint.");
    EXPECT_EQ(j.at("instructionReference"), "0x2000");
    EXPECT_EQ(j.at("offset"), testWideOffset);
    EXPECT_FALSE(j.contains("endLine"));
    EXPECT_FALSE(j.contains("endColumn"));
    EXPECT_FALSE(j.contains("source"));
}

TEST_F(ToJsonTest, BreakpointOmitsOffsetWithoutInstructionReference)
{
    Breakpoint breakpoint;
    breakpoint.id = testBreakpointId;
    breakpoint.verified = true;
    breakpoint.offset = testFarOffset;

    const json j = Serialize(breakpoint);
    EXPECT_FALSE(j.contains("instructionReference"));
    EXPECT_FALSE(j.contains("offset"));
}

TEST_F(ToJsonTest, BreakpointSerializesZeroOffsetWithInstructionReference)
{
    Breakpoint breakpoint;
    breakpoint.id = testBreakpointId;
    breakpoint.verified = true;
    breakpoint.instructionReference = "0x3000";

    const json j = Serialize(breakpoint);
    EXPECT_EQ(j.at("instructionReference"), "0x3000");
    EXPECT_EQ(j.at("offset"), 0);
}

TEST_F(ToJsonTest, BreakpointMapsLocationToZeroBasedClientNumbering)
{
    Config::SetLinesStartAt1(false);
    Config::SetColumnsStartAt1(false);

    Breakpoint breakpoint;
    breakpoint.id = testBreakpointId;
    breakpoint.verified = true;
    breakpoint.line = testLine;
    breakpoint.column = 1;
    breakpoint.endLine = 0;
    breakpoint.endColumn = 1;

    const json j = Serialize(breakpoint);
    EXPECT_EQ(j.at("line"), testLine - 1);
    EXPECT_EQ(j.at("column"), 0);
    EXPECT_FALSE(j.contains("endLine"));
    EXPECT_EQ(j.at("endColumn"), 0);
}

TEST_F(ToJsonTest, BreakpointMapsLinesAndColumnsIndependently)
{
    Config::SetLinesStartAt1(false);
    Config::SetColumnsStartAt1(true);

    Breakpoint breakpoint;
    breakpoint.id = testBreakpointId;
    breakpoint.verified = true;
    breakpoint.line = testLine;
    breakpoint.column = testColumn;
    breakpoint.endLine = testEndLine;
    breakpoint.endColumn = testEndColumn;

    const json j = Serialize(breakpoint);
    EXPECT_EQ(j.at("line"), testLine - 1);
    EXPECT_EQ(j.at("column"), testColumn);
    EXPECT_EQ(j.at("endLine"), testEndLine - 1);
    EXPECT_EQ(j.at("endColumn"), testEndColumn);
}

// -----------------------------------------------------------------------------
// StackFrame
// -----------------------------------------------------------------------------

TEST_F(ToJsonTest, StackFrameSerializesBaseFieldsByDefault)
{
    const json j = Serialize(StackFrame(FrameId{100}));
    ASSERT_TRUE(j.is_object());
    ASSERT_EQ(j.size(), 7U);
    EXPECT_EQ(j.at("id"), 100);
    EXPECT_EQ(j.at("name"), "");
    EXPECT_EQ(j.at("line"), 0);
    EXPECT_EQ(j.at("column"), 0);
    EXPECT_EQ(j.at("endLine"), 0);
    EXPECT_EQ(j.at("endColumn"), 0);
    EXPECT_EQ(j.at("moduleId"), "");
    EXPECT_FALSE(j.contains("source"));
    EXPECT_FALSE(j.contains("instructionPointerReference"));
    EXPECT_FALSE(j.contains("presentationHint"));
}

TEST_F(ToJsonTest, StackFrameSerializesEveryField)
{
    StackFrame frame(FrameId{testFrameIdValue});
    frame.name = "Demo.App.Main()";
    frame.source = Source("/src/app.cs", testSourceReference);
    frame.source.checksums.emplace_back("sha256", "AABB");
    frame.line = testLine;
    frame.column = testColumn;
    frame.endLine = testEndLine;
    frame.endColumn = testEndColumn;
    frame.instructionPointerReference = "0x7FFF00001000";
    frame.moduleId = "12345678-1234-1234-1234-1234567890AB";
    frame.presentationHint = "normal";

    const json j = Serialize(frame);
    ASSERT_EQ(j.size(), 10U);
    EXPECT_EQ(j.at("id"), testFrameIdValue);
    EXPECT_EQ(j.at("name"), "Demo.App.Main()");
    EXPECT_EQ(j.at("line"), testLine);
    EXPECT_EQ(j.at("column"), testColumn);
    EXPECT_EQ(j.at("endLine"), testEndLine);
    EXPECT_EQ(j.at("endColumn"), testEndColumn);
    EXPECT_EQ(j.at("moduleId"), "12345678-1234-1234-1234-1234567890AB");
    EXPECT_EQ(j.at("instructionPointerReference"), "0x7FFF00001000");
    EXPECT_EQ(j.at("presentationHint"), "normal");
    const json &source = j.at("source");
    EXPECT_EQ(source.at("name"), "app.cs");
    EXPECT_EQ(source.at("path"), "/src/app.cs");
    EXPECT_EQ(source.at("sourceReference"), testSourceReference);
    ASSERT_EQ(source.at("checksums").size(), 1U);
    EXPECT_EQ(source.at("checksums").at(0).at("checksum"), "AABB");
}

TEST_F(ToJsonTest, StackFrameSerializesReferencedSourceWithoutPath)
{
    StackFrame frame(FrameId{testFrameIdValue});
    frame.source.sourceReference = testOtherSourceReference;

    const json j = Serialize(frame);
    ASSERT_TRUE(j.contains("source"));
    const json &source = j.at("source");
    ASSERT_EQ(source.size(), 3U);
    EXPECT_EQ(source.at("name"), "");
    EXPECT_EQ(source.at("path"), "");
    EXPECT_EQ(source.at("sourceReference"), 5);
}

TEST_F(ToJsonTest, StackFrameSerializesSourceWithNameOnly)
{
    StackFrame frame(FrameId{testFrameIdValue});
    frame.source.name = "embedded.cs";

    const json j = Serialize(frame);
    ASSERT_TRUE(j.contains("source"));
    const json &source = j.at("source");
    EXPECT_EQ(source.at("name"), "embedded.cs");
    EXPECT_EQ(source.at("path"), "");
    EXPECT_EQ(source.at("sourceReference"), 0);
}

TEST_F(ToJsonTest, StackFrameMapsLocationToZeroBasedClientNumbering)
{
    Config::SetLinesStartAt1(false);
    Config::SetColumnsStartAt1(false);

    StackFrame frame(FrameId{testFrameIdValue});
    frame.line = testLine;
    frame.column = 0;
    frame.endLine = 1;
    frame.endColumn = 1;

    const json j = Serialize(frame);
    EXPECT_EQ(j.at("line"), testLine - 1);
    // An unknown column stays zero, while internal 1-based positions are rebased to 0-based ones.
    EXPECT_EQ(j.at("column"), 0);
    EXPECT_EQ(j.at("endLine"), 0);
    EXPECT_EQ(j.at("endColumn"), 0);
}

TEST_F(ToJsonTest, StackFrameMapsLinesAndColumnsIndependently)
{
    Config::SetLinesStartAt1(false);
    Config::SetColumnsStartAt1(true);

    StackFrame frame(FrameId{testFrameIdValue});
    frame.line = testLine;
    frame.column = testColumn;
    frame.endLine = testEndLine;
    frame.endColumn = testEndColumn;

    const json j = Serialize(frame);
    EXPECT_EQ(j.at("line"), testLine - 1);
    EXPECT_EQ(j.at("column"), testColumn);
    EXPECT_EQ(j.at("endLine"), testEndLine - 1);
    EXPECT_EQ(j.at("endColumn"), testEndColumn);
}

// -----------------------------------------------------------------------------
// Thread
// -----------------------------------------------------------------------------

TEST_F(ToJsonTest, ThreadSerializesIdAndName)
{
    const json j = Serialize(Thread{ThreadId{7}, "Main Thread"});
    ASSERT_TRUE(j.is_object());
    ASSERT_EQ(j.size(), 2U);
    EXPECT_EQ(j.at("id"), 7);
    EXPECT_EQ(j.at("name"), "Main Thread");
}

TEST_F(ToJsonTest, ThreadSerializesEmptyName)
{
    const json j = Serialize(Thread{ThreadId{8}, ""});
    ASSERT_EQ(j.size(), 2U);
    EXPECT_EQ(j.at("id"), 8);
    EXPECT_EQ(j.at("name"), "");
}

// -----------------------------------------------------------------------------
// Scope
// -----------------------------------------------------------------------------

TEST_F(ToJsonTest, ScopeSerializesEveryField)
{
    constexpr uint32_t maxVariablesReference = std::numeric_limits<uint32_t>::max();
    Scope scope{maxVariablesReference, "Locals"};
    scope.expensive = true;

    const json j = Serialize(scope);
    ASSERT_TRUE(j.is_object());
    ASSERT_EQ(j.size(), 3U);
    EXPECT_EQ(j.at("name"), "Locals");
    EXPECT_EQ(j.at("variablesReference"), maxVariablesReference);
    EXPECT_EQ(j.at("expensive"), true);
}

TEST_F(ToJsonTest, ScopeSerializesDefaultFields)
{
    const json j = Serialize(Scope{});
    ASSERT_EQ(j.size(), 3U);
    EXPECT_EQ(j.at("name"), "");
    EXPECT_EQ(j.at("variablesReference"), 0U);
    EXPECT_EQ(j.at("expensive"), false);
}

// -----------------------------------------------------------------------------
// Variable
// -----------------------------------------------------------------------------

TEST_F(ToJsonTest, VariableSerializesEveryField)
{
    Variable variable;
    variable.name = "count";
    variable.value = "42";
    variable.type = "System.Int32";
    variable.evaluateName = "count";
    variable.variablesReference = testVariablesReference;
    variable.memoryReference = "0x1000";
    // Variable.presentationHint is not supported, so it is not part of the serialized object even when set.
    variable.presentationHint.kind = "virtual";
    variable.presentationHint.attributes = {"readOnly"};
    variable.presentationHint.visibility = "public";

    const json j = Serialize(variable);
    ASSERT_TRUE(j.is_object());
    ASSERT_EQ(j.size(), 6U);
    EXPECT_EQ(j.at("name"), "count");
    EXPECT_EQ(j.at("value"), "42");
    EXPECT_EQ(j.at("type"), "System.Int32");
    EXPECT_EQ(j.at("evaluateName"), "count");
    EXPECT_EQ(j.at("variablesReference"), testVariablesReference);
    EXPECT_EQ(j.at("memoryReference"), "0x1000");
    EXPECT_FALSE(j.contains("presentationHint"));
}

TEST_F(ToJsonTest, VariableSerializesDefaultFields)
{
    const json j = Serialize(Variable{});
    ASSERT_EQ(j.size(), 5U);
    EXPECT_EQ(j.at("name"), "");
    EXPECT_EQ(j.at("value"), "");
    EXPECT_EQ(j.at("type"), "");
    EXPECT_EQ(j.at("evaluateName"), "");
    EXPECT_EQ(j.at("variablesReference"), 0U);
    EXPECT_FALSE(j.contains("memoryReference"));
    EXPECT_FALSE(j.contains("presentationHint"));
}

// -----------------------------------------------------------------------------
// Module
// -----------------------------------------------------------------------------

TEST_F(ToJsonTest, ModuleSerializesEveryField)
{
    Module module;
    module.id = "12345678-1234-1234-1234-1234567890AB";
    module.name = "app.dll";
    module.path = "/app/app.dll";
    module.isOptimized = false;
    module.isUserCode = true;
    module.symbolStatus = SymbolStatus::Loaded;
    module.symbolFilePath = "/app/app.pdb";
    module.addressRange = "0x0000000000001000-0x0000000000002000";

    const json j = Serialize(module);
    ASSERT_TRUE(j.is_object());
    ASSERT_EQ(j.size(), 8U);
    EXPECT_EQ(j.at("id"), "12345678-1234-1234-1234-1234567890AB");
    EXPECT_EQ(j.at("name"), "app.dll");
    EXPECT_EQ(j.at("path"), "/app/app.dll");
    EXPECT_EQ(j.at("isOptimized"), false);
    EXPECT_EQ(j.at("isUserCode"), true);
    EXPECT_EQ(j.at("symbolStatus"), "Symbols loaded.");
    EXPECT_EQ(j.at("symbolFilePath"), "/app/app.pdb");
    EXPECT_EQ(j.at("addressRange"), "0x0000000000001000-0x0000000000002000");
}

TEST_F(ToJsonTest, ModuleSerializesDefaultFields)
{
    const json j = Serialize(Module{});
    ASSERT_EQ(j.size(), 6U);
    EXPECT_EQ(j.at("id"), "");
    EXPECT_EQ(j.at("name"), "");
    EXPECT_EQ(j.at("path"), "");
    EXPECT_EQ(j.at("isOptimized"), true);
    EXPECT_EQ(j.at("isUserCode"), false);
    EXPECT_EQ(j.at("symbolStatus"), "Skipped loading symbols.");
    EXPECT_FALSE(j.contains("symbolFilePath"));
    EXPECT_FALSE(j.contains("addressRange"));
}

TEST_F(ToJsonTest, ModuleSerializesEverySymbolStatus)
{
    struct SymbolStatusCase
    {
        SymbolStatus status;
        const char *pText;
    };
    constexpr std::array cases{
        SymbolStatusCase{SymbolStatus::Skipped, "Skipped loading symbols."},
        SymbolStatusCase{SymbolStatus::Loaded, "Symbols loaded."},
        SymbolStatusCase{SymbolStatus::NotFound, "Symbols not found."},
    };

    for (const SymbolStatusCase &testCase : cases)
    {
        SCOPED_TRACE(testCase.pText);
        Module module;
        module.symbolStatus = testCase.status;
        const json j = Serialize(module);
        EXPECT_EQ(j.at("symbolStatus"), testCase.pText);
    }
}

// -----------------------------------------------------------------------------
// GotoTarget
// -----------------------------------------------------------------------------

TEST_F(ToJsonTest, GotoTargetSerializesRequiredFieldsOnlyByDefault)
{
    const json j = Serialize(GotoTarget{});
    ASSERT_TRUE(j.is_object());
    ASSERT_EQ(j.size(), 3U);
    EXPECT_EQ(j.at("id"), 0U);
    EXPECT_EQ(j.at("label"), "");
    EXPECT_EQ(j.at("line"), 0);
    EXPECT_FALSE(j.contains("column"));
    EXPECT_FALSE(j.contains("endLine"));
    EXPECT_FALSE(j.contains("endColumn"));
    EXPECT_FALSE(j.contains("instructionPointerReference"));
}

TEST_F(ToJsonTest, GotoTargetSerializesEveryField)
{
    GotoTarget target;
    target.id = testGotoTargetId;
    target.label = "Demo.App.Main()";
    target.line = testLine;
    target.column = testColumn;
    target.endLine = testEndLine;
    target.endColumn = testEndColumn;
    target.instructionPointerReference = "0x7FFF00001020";

    const json j = Serialize(target);
    ASSERT_EQ(j.size(), 7U);
    EXPECT_EQ(j.at("id"), testGotoTargetId);
    EXPECT_EQ(j.at("label"), "Demo.App.Main()");
    EXPECT_EQ(j.at("line"), testLine);
    EXPECT_EQ(j.at("column"), testColumn);
    EXPECT_EQ(j.at("endLine"), testEndLine);
    EXPECT_EQ(j.at("endColumn"), testEndColumn);
    EXPECT_EQ(j.at("instructionPointerReference"), "0x7FFF00001020");
}

TEST_F(ToJsonTest, GotoTargetMapsLocationToZeroBasedClientNumbering)
{
    Config::SetLinesStartAt1(false);
    Config::SetColumnsStartAt1(false);

    GotoTarget target;
    target.id = testGotoTargetId;
    target.label = "Target";
    target.line = 0;
    target.column = 1;
    target.endLine = testEndLine;
    target.endColumn = 0;

    const json j = Serialize(target);
    // An unknown line is reported as zero; the zero end column is omitted because it means "not provided".
    EXPECT_EQ(j.at("line"), 0);
    EXPECT_EQ(j.at("column"), 0);
    EXPECT_EQ(j.at("endLine"), testEndLine - 1);
    EXPECT_FALSE(j.contains("endColumn"));
}

TEST_F(ToJsonTest, GotoTargetMapsLinesAndColumnsIndependently)
{
    Config::SetLinesStartAt1(false);
    Config::SetColumnsStartAt1(true);

    GotoTarget target;
    target.id = testGotoTargetId;
    target.label = "Target";
    target.line = testLine;
    target.column = testColumn;
    target.endLine = testEndLine;
    target.endColumn = testEndColumn;

    const json j = Serialize(target);
    EXPECT_EQ(j.at("line"), testLine - 1);
    EXPECT_EQ(j.at("column"), testColumn);
    EXPECT_EQ(j.at("endLine"), testEndLine - 1);
    EXPECT_EQ(j.at("endColumn"), testEndColumn);
}

// -----------------------------------------------------------------------------
// BreakpointLocation
// -----------------------------------------------------------------------------

TEST_F(ToJsonTest, BreakpointLocationSerializesRequiredFieldsOnlyByDefault)
{
    const json j = Serialize(BreakpointLocation{});
    ASSERT_TRUE(j.is_object());
    ASSERT_EQ(j.size(), 1U);
    EXPECT_EQ(j.at("line"), 0);
    EXPECT_FALSE(j.contains("column"));
    EXPECT_FALSE(j.contains("endLine"));
    EXPECT_FALSE(j.contains("endColumn"));
}

TEST_F(ToJsonTest, BreakpointLocationSerializesEveryField)
{
    const BreakpointLocation location{testLine, testColumn, testEndLine, testEndColumn};
    const json j = Serialize(location);
    ASSERT_EQ(j.size(), 4U);
    EXPECT_EQ(j.at("line"), testLine);
    EXPECT_EQ(j.at("column"), testColumn);
    EXPECT_EQ(j.at("endLine"), testEndLine);
    EXPECT_EQ(j.at("endColumn"), testEndColumn);
}

TEST_F(ToJsonTest, BreakpointLocationMapsLocationToZeroBasedClientNumbering)
{
    Config::SetLinesStartAt1(false);
    Config::SetColumnsStartAt1(false);

    const BreakpointLocation location{0, 1, testEndLine, 0};
    const json j = Serialize(location);
    // An unknown line is reported as zero; the zero end column is omitted because it means "not provided".
    EXPECT_EQ(j.at("line"), 0);
    EXPECT_EQ(j.at("column"), 0);
    EXPECT_EQ(j.at("endLine"), testEndLine - 1);
    EXPECT_FALSE(j.contains("endColumn"));
}

TEST_F(ToJsonTest, BreakpointLocationMapsLinesAndColumnsIndependently)
{
    Config::SetLinesStartAt1(false);
    Config::SetColumnsStartAt1(true);

    const BreakpointLocation location{testLine, testColumn, testEndLine, testEndColumn};
    const json j = Serialize(location);
    EXPECT_EQ(j.at("line"), testLine - 1);
    EXPECT_EQ(j.at("column"), testColumn);
    EXPECT_EQ(j.at("endLine"), testEndLine - 1);
    EXPECT_EQ(j.at("endColumn"), testEndColumn);
}

} // unnamed namespace
