// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Literal handlers (src/debugger/evaluation/stackmachine/handler_literals.cpp): the numeric, string and character
// literals, the boolean and the null literals, and the predefined type names of the expression evaluation.
//
// The stack machine evaluates an expression by keeping the operands on the evaluation stack and letting the handler of
// every syntax kind consume them. The literal handlers parse the text of a literal or of a type name, create the value
// through the evaluation exec helpers or the primitive types layer, and push the entry onto the stack: the entry of a
// literal is marked as a literal, while the entry of a predefined type is a type. A decimal literal and the predefined
// types that are value types (`decimal`, `nint`, `nuint`) are created through the class of the type, which the system
// types layer reports, and a string literal restores the internal names that the stack machine replaces before the
// syntax analysis.
//
// The layers that the handlers call are replaced by the doubles of handler_literals_test_stub.cpp (see
// handler_literals_test_util.h), and the thread and the classes of the debuggee are served by the doubles of
// unit-tests/metadata/helpers_test_util.h. The tests check which layers the handlers called, with which arguments and
// in which order, what the pushed stack entry holds after the call, and which references to the values and to the
// classes of the debuggee the handlers released.
//
// The tests cover the integer, real, decimal, string, character, boolean and null literals, the predefined types (a
// built-in type, `object`, `string`, the native integers and `decimal`), the restoration of the internal names in a
// string literal, the replacement of the internal names of an expression, the rejection of the numeric and character
// literals that cannot be parsed, and the failures of every layer that the handlers call.

#include "debugger/evaluation/stackmachine/handler_literals.h"
#include "unit-tests/debugger/evaluation/stackmachine/handler_literals_test_util.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include <array>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <list>
#include <string>
#include <string_view>
#include <vector>

namespace
{

namespace Parser = DNCDbg::Parser;

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::EvalStackMachine::EvalData;
using DNCDbg::EvalStackMachine::EvalStackEntry;
using DNCDbg::SystemTypes::SystemType;

using LiteralsTestUtil::FakeValue;
using LiteralsTestUtil::GetStub;
using LiteralsTestUtil::LiteralsStub;

using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeThread;

// The integer literal that the integer tests evaluate and the value that its text denotes.
constexpr std::string_view integerLiteralText = "42";
constexpr int32_t integerLiteralValue = 42;

// The real literal that the real tests evaluate and the value that its text denotes.
constexpr std::string_view realLiteralText = "1.5";
constexpr double realLiteralValue = 1.5;

// The text of the integer literal that the tests evaluate as a real literal, and the value that the text denotes. The
// same text has a different type, depending on whether the opcode of the literal reports it as a real literal.
constexpr std::string_view realLiteralOfIntegerText = "42";
constexpr double realLiteralOfIntegerValue = 42.0;

// The layout of the .NET Decimal value, which the expression parser produces and the handlers pass to the evaluation
// exec helpers: the flags (the scale in bits 16-23 and the sign in bit 31), the high, the low and the middle 32 bits
// of the mantissa.
struct DecimalLiteral
{
    uint32_t flags;
    uint32_t hi;
    uint32_t lo;
    uint32_t mid;
};

// The decimal literal that the decimal tests evaluate: the mantissa 15 with the scale 1, i.e. 1.5, and the position of
// the scale in the flags of the .NET Decimal value.
constexpr std::string_view decimalLiteralText = "1.5M";
constexpr uint8_t decimalScaleShiftBits = 16;
constexpr uint32_t decimalLiteralScale = 1U;
constexpr uint32_t decimalLiteralLo = 15U;
constexpr DecimalLiteral decimalLiteralValue{decimalLiteralScale << decimalScaleShiftBits, 0U, decimalLiteralLo, 0U};

// The text of the string literal that the string tests evaluate.
constexpr std::string_view stringLiteralText = "abc";

// The text of the string literal that the tests use for the restoration of the internal names: the stack machine
// replaces the internal names of the expression with the temporary replacements before the syntax analysis, and the
// string literal handler restores them.
constexpr std::string_view internalNamesLiteralText =
    "a __INTERNAL_DNCDBG_EXCEPTION_VARIABLE b __INTERNAL_DNCDBG_PID_VARIABLE c __INTERNAL_DNCDBG_TID_VARIABLE";
constexpr std::string_view internalNamesRestoredText = "a $exception b $pid c $tid";

// The text of the string literal that holds the same internal name twice, so every occurrence must be restored, and
// the text that it is restored to.
constexpr std::string_view repeatedInternalNameLiteralText =
    "a __INTERNAL_DNCDBG_PID_VARIABLE b __INTERNAL_DNCDBG_PID_VARIABLE";
constexpr std::string_view repeatedInternalNameRestoredText = "a $pid b $pid";

// The text of the string literal that holds the prefix of the temporary replacements, but no replacement of an
// internal name.
constexpr std::string_view incompleteReplacementLiteralText = "__INTERNAL_DNCDBG_OTHER";

// The text of the character literal that takes one byte of UTF-8 and the UTF-16 code unit that it denotes.
constexpr std::string_view asciiCharacterLiteralText = "a";
constexpr WCHAR asciiCharacterCodeUnit = WCHAR{0x61}; // U+0061

// The text of the character literal that holds two characters, so the conversion produces two UTF-16 code units.
constexpr std::string_view multiCharacterLiteralText = "ab";

// A character that takes more than one byte of UTF-8, as the character literal tests evaluate it: the text of the
// literal and the UTF-16 code unit that the handler creates for it.
struct CharacterCase
{
    std::string_view text;
    WCHAR codeUnit;
};

constexpr std::array multiByteCharacterCases{
    CharacterCase{"\xC3\xA9", WCHAR{0xE9}},       // U+00E9, 2 bytes of UTF-8
    CharacterCase{"\xE2\x82\xAC", WCHAR{0x20AC}}, // U+20AC, 3 bytes of UTF-8
};

// The text of the oversized character literal with a code point that a single UTF-16 code unit cannot hold: U+1F600
// takes 4 bytes of UTF-8 and a surrogate pair of UTF-16.
constexpr std::string_view oversizedCharacterLiteralText = "\xF0\x9F\x98\x80";

// A numeric literal text that the parser rejects, the count of the opcode that reports the literal as a real literal,
// and the message that the handler reports for the text.
struct InvalidNumericCase
{
    std::string_view text;
    uint32_t count;
    std::string_view message;
};

constexpr std::array invalidNumericCases{
    InvalidNumericCase{"", 0U, "Conversion error: empty numeric literal."},
    InvalidNumericCase{"12ab", 0U, "Conversion error: invalid integer literal."},
    InvalidNumericCase{realLiteralText, 0U, "Conversion error: invalid integer literal."},
    InvalidNumericCase{"1.5.2", 1U, "Conversion error: invalid argument (not a number)."},
};

// A predefined type name and the built-in element type that the predefined type maps to.
struct PredefinedTypeCase
{
    std::string_view name;
    CorElementType elemType;
};

// The predefined types that the handler creates as the default value of a built-in element type of the managed
// debugging API. The value types (`decimal`, `nint` and `nuint`), which are created through a class, and `string`,
// which is created as an empty string, are covered by their own tests.
constexpr std::array predefinedTypeCases{
    PredefinedTypeCase{"bool", ELEMENT_TYPE_BOOLEAN}, PredefinedTypeCase{"byte", ELEMENT_TYPE_U1},
    PredefinedTypeCase{"char", ELEMENT_TYPE_CHAR},    PredefinedTypeCase{"double", ELEMENT_TYPE_R8},
    PredefinedTypeCase{"float", ELEMENT_TYPE_R4},     PredefinedTypeCase{"int", ELEMENT_TYPE_I4},
    PredefinedTypeCase{"long", ELEMENT_TYPE_I8},      PredefinedTypeCase{"object", ELEMENT_TYPE_OBJECT},
    PredefinedTypeCase{"sbyte", ELEMENT_TYPE_I1},     PredefinedTypeCase{"short", ELEMENT_TYPE_I2},
    PredefinedTypeCase{"uint", ELEMENT_TYPE_U4},      PredefinedTypeCase{"ulong", ELEMENT_TYPE_U8},
    PredefinedTypeCase{"ushort", ELEMENT_TYPE_U2},
};

// The native integer predefined type names and the built-in element types whose class the handler requests from the
// system types layer to create the default value of the type.
constexpr std::array nativeIntegerCases{PredefinedTypeCase{"nint", ELEMENT_TYPE_I},
                                        PredefinedTypeCase{"nuint", ELEMENT_TYPE_U}};

// Returns the bytes of the given value as the native-endian byte sequence of the debugger, the same layout that the
// managed debugging API copies into a value.
template <typename T>
[[nodiscard]] std::vector<uint8_t> GetValueBytes(const T &value)
{
    std::vector<uint8_t> bytes(sizeof(T));
    std::memcpy(bytes.data(), &value, sizeof(value));
    return bytes;
}

// The fixture of the literal handler tests. The fixture wires the thread and the classes of the debuggee and the
// evaluation data into the handlers, keeps the output of the evaluation, and checks the stack entry that the handlers
// push onto the evaluation stack.
class LiteralsHandlerTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = LiteralsStub{};
        m_ed.pThread = &m_thread;
        m_ed.frameLevel = FrameLevel(1);
        m_ed.specifier = FormatSpecifier::HexadecimalInteger;
    }

    void TearDown() override
    {
        GetStub() = LiteralsStub{};
    }

    // Pushes an entry that holds the identifier, the way the identifier name handler does, so a test checks where a
    // literal handler pushes its value relative to the operands of the expression.
    static EvalStackEntry &PushIdentifier(std::list<EvalStackEntry> &evalStack, const std::string &identifier)
    {
        EvalStackEntry &entry = evalStack.emplace_front();
        entry.identifiers.emplace_back(identifier);
        return entry;
    }

    // Checks that a handler pushed a single stack entry that holds the created value. A literal entry is marked as a
    // literal, while an entry of a predefined type is a type rather than a literal; the rest of the state is the
    // default state of an entry that is not a variable.
    static void ExpectPushedEntry(const std::list<EvalStackEntry> &evalStack, ICorDebugValue *pValue, bool isLiteral)
    {
        ASSERT_EQ(evalStack.size(), 1U);
        const EvalStackEntry &entry = evalStack.front();
        EXPECT_EQ(entry.trValue.GetPtr(), pValue);
        EXPECT_EQ(entry.literal, isLiteral);
        EXPECT_FALSE(entry.editable);
        EXPECT_FALSE(entry.preventBinding);
        EXPECT_TRUE(entry.identifiers.empty());
        EXPECT_TRUE(entry.realDisplayTypeName.empty());
        EXPECT_TRUE(entry.trGenericTypeCache.empty());
        EXPECT_EQ(entry.setterData, nullptr);
    }

    // Calls NumericLiteralExpression() for a numeric literal of the expression.
    [[nodiscard]] HRESULT NumericLiteral(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return DNCDbg::EvalStackMachine::NumericLiteralExpression(opcode, evalStack, m_output, m_ed);
    }

    // Calls StringLiteralExpression() for a string literal of the expression.
    [[nodiscard]] HRESULT StringLiteral(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return DNCDbg::EvalStackMachine::StringLiteralExpression(opcode, evalStack, m_output, m_ed);
    }

    // Calls CharacterLiteralExpression() for a character literal of the expression.
    [[nodiscard]] HRESULT CharacterLiteral(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return DNCDbg::EvalStackMachine::CharacterLiteralExpression(opcode, evalStack, m_output, m_ed);
    }

    // Calls PredefinedType() for a predefined type name of the expression.
    [[nodiscard]] HRESULT PredefinedType(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return DNCDbg::EvalStackMachine::PredefinedType(opcode, evalStack, m_output, m_ed);
    }

    // Calls TrueLiteralExpression() for the `true` literal of the expression.
    [[nodiscard]] HRESULT TrueLiteral(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return DNCDbg::EvalStackMachine::TrueLiteralExpression(opcode, evalStack, m_output, m_ed);
    }

    // Calls FalseLiteralExpression() for the `false` literal of the expression.
    [[nodiscard]] HRESULT FalseLiteral(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return DNCDbg::EvalStackMachine::FalseLiteralExpression(opcode, evalStack, m_output, m_ed);
    }

    // Calls NullLiteralExpression() for the `null` literal of the expression.
    [[nodiscard]] HRESULT NullLiteral(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return DNCDbg::EvalStackMachine::NullLiteralExpression(opcode, evalStack, m_output, m_ed);
    }

  public:

    // The thread and the evaluation data of the handler calls, and the output of the evaluation.
    FakeThread m_thread;
    EvalData m_ed;
    std::string m_output;

    // The values that the layers of the evaluation report: the value of a literal of a built-in type, the value of a
    // value type, the string of a string literal, the value of a boolean literal and the value of a null literal.
    FakeValue m_primitiveValue;
    FakeValue m_valueTypeValue;
    FakeValue m_stringValue;
    FakeValue m_booleanValue;
    FakeValue m_nullValue;

    // The classes that the system types layer reports: the class of System.Decimal and the class of the native
    // integers.
    FakeClass m_decimalClass;
    FakeClass m_nativeIntegerClass;
};

// -----------------------------------------------------------------------------
// Numeric literals
// -----------------------------------------------------------------------------

// An integer literal is created as a value of the type that the parser reports for the text, from the bytes of the
// value, and is pushed onto the stack as a literal entry.
TEST_F(LiteralsHandlerTest, IntegerLiteralIsCreated)
{
    // 42
    std::list<EvalStackEntry> evalStack;
    m_output = "sentinel";

    LiteralsStub &stub = GetStub();
    stub.valueDataSize = sizeof(integerLiteralValue);
    stub.pPrimitiveValue = &m_primitiveValue;

    ASSERT_EQ(
        NumericLiteral(Parser::Opcode(Parser::SyntaxKind::NumericLiteralExpression, std::string(integerLiteralText)),
                       evalStack),
        S_OK);
    EXPECT_EQ(m_output, "sentinel");

    // The value is created for the thread of the evaluation from the bytes of the literal.
    ASSERT_EQ(stub.createICorValueRequests.size(), 1U);
    EXPECT_EQ(stub.createICorValueRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.createICorValueRequests.at(0).elemType, ELEMENT_TYPE_I4);
    EXPECT_NE(stub.createICorValueRequests.at(0).pValueData, nullptr);
    EXPECT_EQ(stub.createICorValueRequests.at(0).valueData, GetValueBytes(integerLiteralValue));
    EXPECT_TRUE(stub.createValueTypeRequests.empty());
    EXPECT_TRUE(stub.systemClassRequests.empty());
    EXPECT_TRUE(stub.elementClassRequests.empty());

    ExpectPushedEntry(evalStack, m_primitiveValue.AsValue(), true);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(m_primitiveValue.m_refCount, 2U);

    evalStack.clear();
    EXPECT_EQ(m_primitiveValue.m_refCount, 1U);
}

// A real literal is created from the bytes of the real value that the parser converts the text to.
TEST_F(LiteralsHandlerTest, RealLiteralIsCreated)
{
    // 1.5
    std::list<EvalStackEntry> evalStack;

    LiteralsStub &stub = GetStub();
    stub.valueDataSize = sizeof(realLiteralValue);
    stub.pPrimitiveValue = &m_primitiveValue;

    ASSERT_EQ(
        NumericLiteral(Parser::Opcode(Parser::SyntaxKind::NumericLiteralExpression, std::string(realLiteralText), 1U),
                       evalStack),
        S_OK);

    ASSERT_EQ(stub.createICorValueRequests.size(), 1U);
    EXPECT_EQ(stub.createICorValueRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.createICorValueRequests.at(0).elemType, ELEMENT_TYPE_R8);
    EXPECT_EQ(stub.createICorValueRequests.at(0).valueData, GetValueBytes(realLiteralValue));
    EXPECT_TRUE(stub.createValueTypeRequests.empty());

    ExpectPushedEntry(evalStack, m_primitiveValue.AsValue(), true);
}

// The opcode of a real literal selects the real parser for the text, so a text without a decimal point is created as
// a real value of the double type rather than as an integer value.
TEST_F(LiteralsHandlerTest, RealLiteralIsParsedAsARealValue)
{
    // 42, with the opcode count of a real literal
    std::list<EvalStackEntry> evalStack;

    LiteralsStub &stub = GetStub();
    stub.valueDataSize = sizeof(realLiteralOfIntegerValue);
    stub.pPrimitiveValue = &m_primitiveValue;

    ASSERT_EQ(NumericLiteral(Parser::Opcode(Parser::SyntaxKind::NumericLiteralExpression,
                                            std::string(realLiteralOfIntegerText), 1U),
                             evalStack),
              S_OK);

    ASSERT_EQ(stub.createICorValueRequests.size(), 1U);
    EXPECT_EQ(stub.createICorValueRequests.at(0).elemType, ELEMENT_TYPE_R8);
    EXPECT_EQ(stub.createICorValueRequests.at(0).valueData, GetValueBytes(realLiteralOfIntegerValue));

    ExpectPushedEntry(evalStack, m_primitiveValue.AsValue(), true);
}

// A decimal literal is created as a value of System.Decimal: the handler reads the class of the type through the
// system types layer and passes the bytes of the decimal value to the evaluation exec helpers.
TEST_F(LiteralsHandlerTest, DecimalLiteralIsCreated)
{
    // 1.5M
    std::list<EvalStackEntry> evalStack;
    m_output = "sentinel";

    LiteralsStub &stub = GetStub();
    stub.valueDataSize = sizeof(decimalLiteralValue);
    stub.systemClasses[SystemType::Decimal] = &m_decimalClass;
    stub.pValueTypeValue = &m_valueTypeValue;

    ASSERT_EQ(NumericLiteral(
                  Parser::Opcode(Parser::SyntaxKind::NumericLiteralExpression, std::string(decimalLiteralText), 1U),
                  evalStack),
              S_OK);
    EXPECT_EQ(m_output, "sentinel");

    // The class of System.Decimal is requested once and released after the value is created.
    ASSERT_EQ(stub.systemClassRequests.size(), 1U);
    EXPECT_EQ(stub.systemClassRequests.at(0), SystemType::Decimal);
    EXPECT_TRUE(stub.elementClassRequests.empty());
    EXPECT_EQ(m_decimalClass.m_refCount, 1U);
    EXPECT_TRUE(stub.createICorValueRequests.empty());

    ASSERT_EQ(stub.createValueTypeRequests.size(), 1U);
    EXPECT_EQ(stub.createValueTypeRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.createValueTypeRequests.at(0).pClass, &m_decimalClass);
    EXPECT_NE(stub.createValueTypeRequests.at(0).pValueData, nullptr);
    EXPECT_EQ(stub.createValueTypeRequests.at(0).valueData, GetValueBytes(decimalLiteralValue));

    ExpectPushedEntry(evalStack, m_valueTypeValue.AsValue(), true);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(m_valueTypeValue.m_refCount, 2U);

    evalStack.clear();
    EXPECT_EQ(m_valueTypeValue.m_refCount, 1U);
}

// A decimal literal fails when the class of System.Decimal is not available.
TEST_F(LiteralsHandlerTest, DecimalLiteralClassLookupFailureFails)
{
    // 1.5M, without a class for System.Decimal
    std::list<EvalStackEntry> evalStack;

    const LiteralsStub &stub = GetStub();

    EXPECT_EQ(NumericLiteral(
                  Parser::Opcode(Parser::SyntaxKind::NumericLiteralExpression, std::string(decimalLiteralText), 1U),
                  evalStack),
              E_FAIL);

    ASSERT_EQ(stub.systemClassRequests.size(), 1U);
    EXPECT_EQ(stub.systemClassRequests.at(0), SystemType::Decimal);
    EXPECT_TRUE(stub.createValueTypeRequests.empty());
    EXPECT_TRUE(stub.createICorValueRequests.empty());

    // The literal entry is already pushed, but it holds no value.
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_TRUE(evalStack.front().literal);
    EXPECT_EQ(m_valueTypeValue.m_refCount, 1U);
}

// A decimal literal fails when the evaluation cannot create the value of the type.
TEST_F(LiteralsHandlerTest, DecimalLiteralValueCreationFailureFails)
{
    // 1.5M
    std::list<EvalStackEntry> evalStack;

    LiteralsStub &stub = GetStub();
    stub.systemClasses[SystemType::Decimal] = &m_decimalClass;
    stub.createValueTypeResult = E_UNEXPECTED;

    EXPECT_EQ(NumericLiteral(
                  Parser::Opcode(Parser::SyntaxKind::NumericLiteralExpression, std::string(decimalLiteralText), 1U),
                  evalStack),
              E_UNEXPECTED);

    ASSERT_EQ(stub.systemClassRequests.size(), 1U);
    ASSERT_EQ(stub.createValueTypeRequests.size(), 1U);
    EXPECT_EQ(stub.createValueTypeRequests.at(0).pClass, &m_decimalClass);
    EXPECT_EQ(m_decimalClass.m_refCount, 1U);
    EXPECT_EQ(m_valueTypeValue.m_refCount, 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_TRUE(evalStack.front().literal);
}

// An integer literal fails when the primitive types layer cannot create the value.
TEST_F(LiteralsHandlerTest, IntegerLiteralValueCreationFailureFails)
{
    // 42
    std::list<EvalStackEntry> evalStack;

    LiteralsStub &stub = GetStub();
    stub.createICorValueResult = E_UNEXPECTED;

    EXPECT_EQ(
        NumericLiteral(Parser::Opcode(Parser::SyntaxKind::NumericLiteralExpression, std::string(integerLiteralText)),
                       evalStack),
        E_UNEXPECTED);

    ASSERT_EQ(stub.createICorValueRequests.size(), 1U);
    EXPECT_EQ(stub.createICorValueRequests.at(0).elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(m_primitiveValue.m_refCount, 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_TRUE(evalStack.front().literal);
}

// A numeric literal that the parser rejects fails with the message of the parser, pushes no stack entry and creates
// no value.
TEST_F(LiteralsHandlerTest, InvalidNumericLiteralFails)
{
    for (const InvalidNumericCase &testCase : invalidNumericCases)
    {
        std::list<EvalStackEntry> evalStack;
        m_output.clear();

        const HRESULT hr = NumericLiteral(
            Parser::Opcode(Parser::SyntaxKind::NumericLiteralExpression, std::string(testCase.text), testCase.count),
            evalStack);
        EXPECT_EQ(hr, E_INVALIDARG) << testCase.text;
        EXPECT_EQ(m_output, testCase.message) << testCase.text;
        EXPECT_TRUE(evalStack.empty()) << testCase.text;
    }

    const LiteralsStub &stub = GetStub();
    EXPECT_TRUE(stub.createICorValueRequests.empty());
    EXPECT_TRUE(stub.createValueTypeRequests.empty());
    EXPECT_TRUE(stub.systemClassRequests.empty());
}

// -----------------------------------------------------------------------------
// String literals
// -----------------------------------------------------------------------------

// A string literal is created from the text of the literal and is pushed onto the stack as a literal entry.
TEST_F(LiteralsHandlerTest, StringLiteralIsCreated)
{
    // "abc"
    std::list<EvalStackEntry> evalStack;
    m_output = "sentinel";

    LiteralsStub &stub = GetStub();
    stub.pStringValue = &m_stringValue;

    ASSERT_EQ(StringLiteral(Parser::Opcode(Parser::SyntaxKind::StringLiteralExpression, std::string(stringLiteralText)),
                            evalStack),
              S_OK);
    EXPECT_EQ(m_output, "sentinel");

    // The string is created for the thread of the evaluation, without a class lookup.
    ASSERT_EQ(stub.createStringRequests.size(), 1U);
    EXPECT_EQ(stub.createStringRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.createStringRequests.at(0).value, stringLiteralText);
    EXPECT_TRUE(stub.createICorValueRequests.empty());
    EXPECT_TRUE(stub.createValueTypeRequests.empty());
    EXPECT_TRUE(stub.systemClassRequests.empty());

    ExpectPushedEntry(evalStack, m_stringValue.AsValue(), true);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(m_stringValue.m_refCount, 2U);

    evalStack.clear();
    EXPECT_EQ(m_stringValue.m_refCount, 1U);
}

// The string literal handler restores the internal names that the stack machine replaces before the syntax analysis,
// so the string of the literal holds the original names of the variables of the debuggee.
TEST_F(LiteralsHandlerTest, StringLiteralWithInternalNamesIsRestored)
{
    // "a __INTERNAL_DNCDBG_EXCEPTION_VARIABLE b __INTERNAL_DNCDBG_PID_VARIABLE c __INTERNAL_DNCDBG_TID_VARIABLE"
    std::list<EvalStackEntry> evalStack;
    const Parser::Opcode opcode(Parser::SyntaxKind::StringLiteralExpression, std::string(internalNamesLiteralText));

    LiteralsStub &stub = GetStub();
    stub.pStringValue = &m_stringValue;

    ASSERT_EQ(StringLiteral(opcode, evalStack), S_OK);

    // The internal names are restored, while the text between them is kept, and the text of the literal itself stays
    // unchanged, since the restoration works on a copy.
    ASSERT_EQ(stub.createStringRequests.size(), 1U);
    EXPECT_EQ(stub.createStringRequests.at(0).value, internalNamesRestoredText);
    EXPECT_EQ(opcode.str, internalNamesLiteralText);

    ExpectPushedEntry(evalStack, m_stringValue.AsValue(), true);
}

// Every occurrence of an internal name is restored, not only the first one.
TEST_F(LiteralsHandlerTest, StringLiteralWithRepeatedInternalNameIsRestored)
{
    // "a __INTERNAL_DNCDBG_PID_VARIABLE b __INTERNAL_DNCDBG_PID_VARIABLE"
    std::list<EvalStackEntry> evalStack;

    LiteralsStub &stub = GetStub();
    stub.pStringValue = &m_stringValue;

    ASSERT_EQ(StringLiteral(Parser::Opcode(Parser::SyntaxKind::StringLiteralExpression,
                                           std::string(repeatedInternalNameLiteralText)),
                            evalStack),
              S_OK);

    ASSERT_EQ(stub.createStringRequests.size(), 1U);
    EXPECT_EQ(stub.createStringRequests.at(0).value, repeatedInternalNameRestoredText);

    ExpectPushedEntry(evalStack, m_stringValue.AsValue(), true);
}

// A string literal that holds the prefix of the temporary replacements, but no replacement of an internal name, is
// passed to the string creation unchanged.
TEST_F(LiteralsHandlerTest, StringLiteralWithIncompleteReplacementIsKept)
{
    // "__INTERNAL_DNCDBG_OTHER"
    std::list<EvalStackEntry> evalStack;

    LiteralsStub &stub = GetStub();
    stub.pStringValue = &m_stringValue;

    ASSERT_EQ(StringLiteral(Parser::Opcode(Parser::SyntaxKind::StringLiteralExpression,
                                           std::string(incompleteReplacementLiteralText)),
                            evalStack),
              S_OK);

    ASSERT_EQ(stub.createStringRequests.size(), 1U);
    EXPECT_EQ(stub.createStringRequests.at(0).value, incompleteReplacementLiteralText);

    ExpectPushedEntry(evalStack, m_stringValue.AsValue(), true);
}

// A string literal fails when the evaluation cannot create the string, and the pushed entry holds no value.
TEST_F(LiteralsHandlerTest, StringLiteralCreationFailureFails)
{
    // "abc"
    std::list<EvalStackEntry> evalStack;

    LiteralsStub &stub = GetStub();
    stub.createStringResult = E_UNEXPECTED;

    EXPECT_EQ(StringLiteral(Parser::Opcode(Parser::SyntaxKind::StringLiteralExpression, std::string(stringLiteralText)),
                            evalStack),
              E_UNEXPECTED);

    ASSERT_EQ(stub.createStringRequests.size(), 1U);
    EXPECT_EQ(m_stringValue.m_refCount, 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_TRUE(evalStack.front().literal);
}

// -----------------------------------------------------------------------------
// Internal name replacement
// -----------------------------------------------------------------------------

// The stack machine replaces the internal names of an expression with the temporary replacements before the syntax
// analysis, and the replacements share the prefix that the string literal handler checks for.
TEST(InternalNameReplacementTest, InternalNamesAreReplaced)
{
    std::string expression = "$exception $pid $tid $pid";
    DNCDbg::EvalStackMachine::ReplaceInternalNames(expression);

    EXPECT_EQ(expression, "__INTERNAL_DNCDBG_EXCEPTION_VARIABLE __INTERNAL_DNCDBG_PID_VARIABLE "
                          "__INTERNAL_DNCDBG_TID_VARIABLE __INTERNAL_DNCDBG_PID_VARIABLE");
    EXPECT_EQ(expression.find(DNCDbg::EvalStackMachine::internalReplacementPrefix), 0U);
}

// An expression without internal names is left unchanged.
TEST(InternalNameReplacementTest, TextWithoutInternalNamesIsUnchanged)
{
    std::string expression = "a + b";
    DNCDbg::EvalStackMachine::ReplaceInternalNames(expression);

    EXPECT_EQ(expression, "a + b");
}

// -----------------------------------------------------------------------------
// Character literals
// -----------------------------------------------------------------------------

// A character literal is created as a char value from the UTF-16 code unit that the text of the literal denotes, and
// is pushed onto the stack as a literal entry.
TEST_F(LiteralsHandlerTest, CharacterLiteralIsCreated)
{
    // 'a'
    std::list<EvalStackEntry> evalStack;
    m_output = "sentinel";

    LiteralsStub &stub = GetStub();
    stub.valueDataSize = sizeof(WCHAR);
    stub.pPrimitiveValue = &m_primitiveValue;

    ASSERT_EQ(CharacterLiteral(Parser::Opcode(Parser::SyntaxKind::CharacterLiteralExpression,
                                              std::string(asciiCharacterLiteralText)),
                               evalStack),
              S_OK);
    EXPECT_EQ(m_output, "sentinel");

    ASSERT_EQ(stub.createICorValueRequests.size(), 1U);
    EXPECT_EQ(stub.createICorValueRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.createICorValueRequests.at(0).elemType, ELEMENT_TYPE_CHAR);
    EXPECT_NE(stub.createICorValueRequests.at(0).pValueData, nullptr);
    EXPECT_EQ(stub.createICorValueRequests.at(0).valueData, GetValueBytes(asciiCharacterCodeUnit));
    EXPECT_TRUE(stub.createValueTypeRequests.empty());

    ExpectPushedEntry(evalStack, m_primitiveValue.AsValue(), true);
}

// The text of a character literal is the UTF-8 form of the character, so a character that takes two or three bytes of
// UTF-8 is converted to the single UTF-16 code unit of the char value.
TEST_F(LiteralsHandlerTest, MultiByteCharacterLiteralIsCreated)
{
    for (const CharacterCase &testCase : multiByteCharacterCases)
    {
        std::list<EvalStackEntry> evalStack;

        GetStub() = LiteralsStub{};
        LiteralsStub &stub = GetStub();
        stub.valueDataSize = sizeof(WCHAR);
        stub.pPrimitiveValue = &m_primitiveValue;

        ASSERT_EQ(
            CharacterLiteral(Parser::Opcode(Parser::SyntaxKind::CharacterLiteralExpression, std::string(testCase.text)),
                             evalStack),
            S_OK)
            << testCase.text;

        ASSERT_EQ(stub.createICorValueRequests.size(), 1U) << testCase.text;
        EXPECT_EQ(stub.createICorValueRequests.at(0).elemType, ELEMENT_TYPE_CHAR) << testCase.text;
        EXPECT_EQ(stub.createICorValueRequests.at(0).valueData, GetValueBytes(testCase.codeUnit)) << testCase.text;

        ExpectPushedEntry(evalStack, m_primitiveValue.AsValue(), true);
        evalStack.clear();
        EXPECT_EQ(m_primitiveValue.m_refCount, 1U) << testCase.text;
    }
}

// The text of a character literal that holds more than one character is converted to more than one UTF-16 code unit,
// so the handler rejects it without a value creation.
TEST_F(LiteralsHandlerTest, MultiCharacterLiteralFails)
{
    std::list<EvalStackEntry> evalStack;

    const LiteralsStub &stub = GetStub();

    EXPECT_EQ(CharacterLiteral(Parser::Opcode(Parser::SyntaxKind::CharacterLiteralExpression,
                                              std::string(multiCharacterLiteralText)),
                               evalStack),
              E_INVALIDARG);
    EXPECT_EQ(m_output, "Failed to parse character.");
    EXPECT_TRUE(evalStack.empty());
    EXPECT_TRUE(stub.createICorValueRequests.empty());
    EXPECT_EQ(m_primitiveValue.m_refCount, 1U);
}

// An empty character literal fails without a value creation, since the text of the literal holds no character.
TEST_F(LiteralsHandlerTest, EmptyCharacterLiteralFails)
{
    std::list<EvalStackEntry> evalStack;

    const LiteralsStub &stub = GetStub();

    EXPECT_EQ(
        CharacterLiteral(Parser::Opcode(Parser::SyntaxKind::CharacterLiteralExpression, std::string()), evalStack),
        E_INVALIDARG);
    EXPECT_EQ(m_output, "Failed to parse character.");
    EXPECT_TRUE(evalStack.empty());
    EXPECT_TRUE(stub.createICorValueRequests.empty());
    EXPECT_EQ(m_primitiveValue.m_refCount, 1U);
}

// A character literal that takes more than three bytes of UTF-8 can never be a single UTF-16 code unit, so the handler
// rejects it before the conversion.
TEST_F(LiteralsHandlerTest, OversizedCharacterLiteralFails)
{
    std::list<EvalStackEntry> evalStack;

    const LiteralsStub &stub = GetStub();

    EXPECT_EQ(CharacterLiteral(Parser::Opcode(Parser::SyntaxKind::CharacterLiteralExpression,
                                              std::string(oversizedCharacterLiteralText)),
                               evalStack),
              E_INVALIDARG);
    EXPECT_EQ(m_output, "Failed to parse character.");
    EXPECT_TRUE(evalStack.empty());
    EXPECT_TRUE(stub.createICorValueRequests.empty());
    EXPECT_EQ(m_primitiveValue.m_refCount, 1U);
}

#ifndef _WIN32
// On Windows, the Win32 conversion APIs replace invalid input with U+FFFD instead of failing, so the rejected
// conversion below is specific to the iconv implementation (see unit-tests/utils/utf_test.cpp).

// A character literal that is not valid UTF-8 fails without a value creation.
TEST_F(LiteralsHandlerTest, MalformedCharacterLiteralFails)
{
    // A truncated 2-byte sequence of UTF-8.
    std::list<EvalStackEntry> evalStack;

    const LiteralsStub &stub = GetStub();

    EXPECT_EQ(CharacterLiteral(Parser::Opcode(Parser::SyntaxKind::CharacterLiteralExpression, std::string("\xC3")),
                               evalStack),
              E_INVALIDARG);
    EXPECT_EQ(m_output, "Failed to parse character.");
    EXPECT_TRUE(evalStack.empty());
    EXPECT_TRUE(stub.createICorValueRequests.empty());
    EXPECT_EQ(m_primitiveValue.m_refCount, 1U);
}
#endif // _WIN32

// A character literal fails when the primitive types layer cannot create the value, and the pushed entry holds no
// value.
TEST_F(LiteralsHandlerTest, CharacterLiteralValueCreationFailureFails)
{
    // 'a'
    std::list<EvalStackEntry> evalStack;

    LiteralsStub &stub = GetStub();
    stub.createICorValueResult = E_UNEXPECTED;

    EXPECT_EQ(CharacterLiteral(Parser::Opcode(Parser::SyntaxKind::CharacterLiteralExpression,
                                              std::string(asciiCharacterLiteralText)),
                               evalStack),
              E_UNEXPECTED);

    ASSERT_EQ(stub.createICorValueRequests.size(), 1U);
    EXPECT_EQ(stub.createICorValueRequests.at(0).elemType, ELEMENT_TYPE_CHAR);
    EXPECT_EQ(m_primitiveValue.m_refCount, 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_TRUE(evalStack.front().literal);
}

// -----------------------------------------------------------------------------
// Predefined types
// -----------------------------------------------------------------------------

// A predefined type is created as the default value of its built-in type, without value data. The predefined type is
// a type rather than a literal, so the pushed entry is not marked as a literal.
TEST_F(LiteralsHandlerTest, PrimitivePredefinedTypeIsCreated)
{
    for (const PredefinedTypeCase &testCase : predefinedTypeCases)
    {
        GetStub() = LiteralsStub{};
        LiteralsStub &stub = GetStub();
        stub.pPrimitiveValue = &m_primitiveValue;
        std::list<EvalStackEntry> evalStack;
        m_output = "sentinel";

        ASSERT_EQ(
            PredefinedType(Parser::Opcode(Parser::SyntaxKind::PredefinedType, std::string(testCase.name)), evalStack),
            S_OK)
            << testCase.name;
        EXPECT_EQ(m_output, "sentinel") << testCase.name;

        ASSERT_EQ(stub.createICorValueRequests.size(), 1U) << testCase.name;
        EXPECT_EQ(stub.createICorValueRequests.at(0).pThread, &m_thread) << testCase.name;
        EXPECT_EQ(stub.createICorValueRequests.at(0).elemType, testCase.elemType) << testCase.name;
        EXPECT_EQ(stub.createICorValueRequests.at(0).pValueData, nullptr) << testCase.name;
        EXPECT_TRUE(stub.createICorValueRequests.at(0).valueData.empty()) << testCase.name;
        EXPECT_TRUE(stub.createValueTypeRequests.empty()) << testCase.name;
        EXPECT_TRUE(stub.systemClassRequests.empty()) << testCase.name;
        EXPECT_TRUE(stub.elementClassRequests.empty()) << testCase.name;

        ExpectPushedEntry(evalStack, m_primitiveValue.AsValue(), false);
        evalStack.clear();
        EXPECT_EQ(m_primitiveValue.m_refCount, 1U) << testCase.name;
    }
}

// The decimal predefined type is created as the default value of System.Decimal through the class of the type, the
// same way as a decimal literal, but without value data.
TEST_F(LiteralsHandlerTest, DecimalPredefinedTypeIsCreated)
{
    // decimal
    std::list<EvalStackEntry> evalStack;

    LiteralsStub &stub = GetStub();
    stub.systemClasses[SystemType::Decimal] = &m_decimalClass;
    stub.pValueTypeValue = &m_valueTypeValue;

    ASSERT_EQ(PredefinedType(Parser::Opcode(Parser::SyntaxKind::PredefinedType, "decimal"), evalStack), S_OK);

    ASSERT_EQ(stub.systemClassRequests.size(), 1U);
    EXPECT_EQ(stub.systemClassRequests.at(0), SystemType::Decimal);
    EXPECT_TRUE(stub.elementClassRequests.empty());
    EXPECT_EQ(m_decimalClass.m_refCount, 1U);
    EXPECT_TRUE(stub.createICorValueRequests.empty());

    ASSERT_EQ(stub.createValueTypeRequests.size(), 1U);
    EXPECT_EQ(stub.createValueTypeRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.createValueTypeRequests.at(0).pClass, &m_decimalClass);
    EXPECT_EQ(stub.createValueTypeRequests.at(0).pValueData, nullptr);
    EXPECT_TRUE(stub.createValueTypeRequests.at(0).valueData.empty());

    ExpectPushedEntry(evalStack, m_valueTypeValue.AsValue(), false);
}

// The native integer predefined types are created as the default values of System.IntPtr and System.UIntPtr through
// the classes of their element types.
TEST_F(LiteralsHandlerTest, NativeIntegerPredefinedTypeIsCreated)
{
    // nint, nuint
    for (const PredefinedTypeCase &testCase : nativeIntegerCases)
    {
        GetStub() = LiteralsStub{};
        LiteralsStub &stub = GetStub();
        stub.elementClasses[testCase.elemType] = &m_nativeIntegerClass;
        stub.pValueTypeValue = &m_valueTypeValue;
        std::list<EvalStackEntry> evalStack;

        ASSERT_EQ(
            PredefinedType(Parser::Opcode(Parser::SyntaxKind::PredefinedType, std::string(testCase.name)), evalStack),
            S_OK)
            << testCase.name;

        EXPECT_TRUE(stub.systemClassRequests.empty()) << testCase.name;
        ASSERT_EQ(stub.elementClassRequests.size(), 1U) << testCase.name;
        EXPECT_EQ(stub.elementClassRequests.at(0), testCase.elemType) << testCase.name;
        EXPECT_EQ(m_nativeIntegerClass.m_refCount, 1U) << testCase.name;
        EXPECT_TRUE(stub.createICorValueRequests.empty()) << testCase.name;

        ASSERT_EQ(stub.createValueTypeRequests.size(), 1U) << testCase.name;
        EXPECT_EQ(stub.createValueTypeRequests.at(0).pThread, &m_thread) << testCase.name;
        EXPECT_EQ(stub.createValueTypeRequests.at(0).pClass, &m_nativeIntegerClass) << testCase.name;
        EXPECT_EQ(stub.createValueTypeRequests.at(0).pValueData, nullptr) << testCase.name;

        ExpectPushedEntry(evalStack, m_valueTypeValue.AsValue(), false);
        evalStack.clear();
        EXPECT_EQ(m_valueTypeValue.m_refCount, 1U) << testCase.name;
    }
}

// The string predefined type is created as an empty string.
TEST_F(LiteralsHandlerTest, StringPredefinedTypeIsCreated)
{
    // string
    std::list<EvalStackEntry> evalStack;

    LiteralsStub &stub = GetStub();
    stub.pStringValue = &m_stringValue;

    ASSERT_EQ(PredefinedType(Parser::Opcode(Parser::SyntaxKind::PredefinedType, "string"), evalStack), S_OK);

    ASSERT_EQ(stub.createStringRequests.size(), 1U);
    EXPECT_EQ(stub.createStringRequests.at(0).pThread, &m_thread);
    EXPECT_TRUE(stub.createStringRequests.at(0).value.empty());
    EXPECT_TRUE(stub.createICorValueRequests.empty());
    EXPECT_TRUE(stub.createValueTypeRequests.empty());
    EXPECT_TRUE(stub.systemClassRequests.empty());

    ExpectPushedEntry(evalStack, m_stringValue.AsValue(), false);
}

// A predefined type fails when the parser does not know the name, without a value creation and without a stack entry.
TEST_F(LiteralsHandlerTest, UnknownPredefinedTypeFails)
{
    // var
    std::list<EvalStackEntry> evalStack;

    const LiteralsStub &stub = GetStub();

    EXPECT_EQ(PredefinedType(Parser::Opcode(Parser::SyntaxKind::PredefinedType, "var"), evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "Unknown predefined type: var");
    EXPECT_TRUE(evalStack.empty());
    EXPECT_TRUE(stub.createICorValueRequests.empty());
    EXPECT_TRUE(stub.createValueTypeRequests.empty());
    EXPECT_TRUE(stub.createStringRequests.empty());
    EXPECT_TRUE(stub.systemClassRequests.empty());
    EXPECT_TRUE(stub.elementClassRequests.empty());
}

// The decimal predefined type fails when the class of System.Decimal is not available.
TEST_F(LiteralsHandlerTest, DecimalPredefinedTypeClassLookupFailureFails)
{
    // decimal, without a class for System.Decimal
    std::list<EvalStackEntry> evalStack;

    const LiteralsStub &stub = GetStub();

    EXPECT_EQ(PredefinedType(Parser::Opcode(Parser::SyntaxKind::PredefinedType, "decimal"), evalStack), E_FAIL);

    ASSERT_EQ(stub.systemClassRequests.size(), 1U);
    EXPECT_EQ(stub.systemClassRequests.at(0), SystemType::Decimal);
    EXPECT_TRUE(stub.createValueTypeRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_FALSE(evalStack.front().literal);
}

// A native integer predefined type fails when the class of its element type is not available.
TEST_F(LiteralsHandlerTest, NativeIntegerClassLookupFailureFails)
{
    // nint, without a class for ELEMENT_TYPE_I
    std::list<EvalStackEntry> evalStack;

    const LiteralsStub &stub = GetStub();

    EXPECT_EQ(PredefinedType(Parser::Opcode(Parser::SyntaxKind::PredefinedType, "nint"), evalStack), E_FAIL);

    ASSERT_EQ(stub.elementClassRequests.size(), 1U);
    EXPECT_EQ(stub.elementClassRequests.at(0), ELEMENT_TYPE_I);
    EXPECT_TRUE(stub.createValueTypeRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_FALSE(evalStack.front().literal);
}

// A predefined type of a value type fails when the evaluation cannot create the value.
TEST_F(LiteralsHandlerTest, PredefinedValueTypeCreationFailureFails)
{
    // decimal
    std::list<EvalStackEntry> evalStack;

    LiteralsStub &stub = GetStub();
    stub.systemClasses[SystemType::Decimal] = &m_decimalClass;
    stub.createValueTypeResult = E_UNEXPECTED;

    EXPECT_EQ(PredefinedType(Parser::Opcode(Parser::SyntaxKind::PredefinedType, "decimal"), evalStack), E_UNEXPECTED);

    ASSERT_EQ(stub.createValueTypeRequests.size(), 1U);
    EXPECT_EQ(stub.createValueTypeRequests.at(0).pClass, &m_decimalClass);
    EXPECT_EQ(m_decimalClass.m_refCount, 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_FALSE(evalStack.front().literal);
}

// The string predefined type fails when the evaluation cannot create the string.
TEST_F(LiteralsHandlerTest, PredefinedStringCreationFailureFails)
{
    // string
    std::list<EvalStackEntry> evalStack;

    LiteralsStub &stub = GetStub();
    stub.createStringResult = E_UNEXPECTED;

    EXPECT_EQ(PredefinedType(Parser::Opcode(Parser::SyntaxKind::PredefinedType, "string"), evalStack), E_UNEXPECTED);

    ASSERT_EQ(stub.createStringRequests.size(), 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_FALSE(evalStack.front().literal);
}

// A predefined type of a built-in type fails when the primitive types layer cannot create the value.
TEST_F(LiteralsHandlerTest, PredefinedPrimitiveValueCreationFailureFails)
{
    // int
    std::list<EvalStackEntry> evalStack;

    LiteralsStub &stub = GetStub();
    stub.createICorValueResult = E_UNEXPECTED;

    EXPECT_EQ(PredefinedType(Parser::Opcode(Parser::SyntaxKind::PredefinedType, "int"), evalStack), E_UNEXPECTED);

    ASSERT_EQ(stub.createICorValueRequests.size(), 1U);
    EXPECT_EQ(stub.createICorValueRequests.at(0).elemType, ELEMENT_TYPE_I4);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_FALSE(evalStack.front().literal);
}

// -----------------------------------------------------------------------------
// Boolean and null literals
// -----------------------------------------------------------------------------

// The `true` literal is created as a boolean value of the debuggee and is pushed onto the stack as a literal entry.
TEST_F(LiteralsHandlerTest, TrueLiteralIsCreated)
{
    // true
    std::list<EvalStackEntry> evalStack;
    m_output = "sentinel";

    LiteralsStub &stub = GetStub();
    stub.pBooleanValue = &m_booleanValue;

    ASSERT_EQ(TrueLiteral(Parser::Opcode(Parser::SyntaxKind::TrueLiteralExpression), evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    ASSERT_EQ(stub.createBooleanValueRequests.size(), 1U);
    EXPECT_EQ(stub.createBooleanValueRequests.at(0).pThread, &m_thread);
    EXPECT_TRUE(stub.createBooleanValueRequests.at(0).setToTrue);
    EXPECT_TRUE(stub.createICorValueRequests.empty());
    EXPECT_TRUE(stub.createValueTypeRequests.empty());
    EXPECT_TRUE(stub.createNullValueRequests.empty());

    ExpectPushedEntry(evalStack, m_booleanValue.AsValue(), true);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(m_booleanValue.m_refCount, 2U);

    evalStack.clear();
    EXPECT_EQ(m_booleanValue.m_refCount, 1U);
}

// The `false` literal is created as a boolean value of the debuggee, the same way as the `true` literal, but the
// created value is not set to true.
TEST_F(LiteralsHandlerTest, FalseLiteralIsCreated)
{
    // false
    std::list<EvalStackEntry> evalStack;

    LiteralsStub &stub = GetStub();
    stub.pBooleanValue = &m_booleanValue;

    ASSERT_EQ(FalseLiteral(Parser::Opcode(Parser::SyntaxKind::FalseLiteralExpression), evalStack), S_OK);

    ASSERT_EQ(stub.createBooleanValueRequests.size(), 1U);
    EXPECT_EQ(stub.createBooleanValueRequests.at(0).pThread, &m_thread);
    EXPECT_FALSE(stub.createBooleanValueRequests.at(0).setToTrue);

    ExpectPushedEntry(evalStack, m_booleanValue.AsValue(), true);
}

// The `null` literal is created as the null reference value of the debuggee and is pushed onto the stack as a literal
// entry.
TEST_F(LiteralsHandlerTest, NullLiteralIsCreated)
{
    // null
    std::list<EvalStackEntry> evalStack;
    m_output = "sentinel";

    LiteralsStub &stub = GetStub();
    stub.pNullValue = &m_nullValue;

    ASSERT_EQ(NullLiteral(Parser::Opcode(Parser::SyntaxKind::NullLiteralExpression), evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    ASSERT_EQ(stub.createNullValueRequests.size(), 1U);
    EXPECT_EQ(stub.createNullValueRequests.at(0), &m_thread);
    EXPECT_TRUE(stub.createICorValueRequests.empty());
    EXPECT_TRUE(stub.createValueTypeRequests.empty());
    EXPECT_TRUE(stub.createBooleanValueRequests.empty());

    ExpectPushedEntry(evalStack, m_nullValue.AsValue(), true);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(m_nullValue.m_refCount, 2U);

    evalStack.clear();
    EXPECT_EQ(m_nullValue.m_refCount, 1U);
}

// A boolean literal fails when the evaluation cannot create the boolean value, for both literals, and the pushed entry
// holds no value.
TEST_F(LiteralsHandlerTest, BooleanLiteralCreationFailureFails)
{
    // true
    std::list<EvalStackEntry> evalStack;

    LiteralsStub &stub = GetStub();
    stub.createBooleanValueResult = E_UNEXPECTED;

    EXPECT_EQ(TrueLiteral(Parser::Opcode(Parser::SyntaxKind::TrueLiteralExpression), evalStack), E_UNEXPECTED);

    ASSERT_EQ(stub.createBooleanValueRequests.size(), 1U);
    EXPECT_TRUE(stub.createBooleanValueRequests.at(0).setToTrue);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_TRUE(evalStack.front().literal);

    // false
    evalStack.clear();

    EXPECT_EQ(FalseLiteral(Parser::Opcode(Parser::SyntaxKind::FalseLiteralExpression), evalStack), E_UNEXPECTED);

    ASSERT_EQ(stub.createBooleanValueRequests.size(), 2U);
    EXPECT_FALSE(stub.createBooleanValueRequests.at(1).setToTrue);
    EXPECT_EQ(m_booleanValue.m_refCount, 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_TRUE(evalStack.front().literal);
}

// The `null` literal fails when the evaluation cannot create the null value, and the pushed entry holds no value.
TEST_F(LiteralsHandlerTest, NullLiteralCreationFailureFails)
{
    // null
    std::list<EvalStackEntry> evalStack;

    LiteralsStub &stub = GetStub();
    stub.createNullValueResult = E_UNEXPECTED;

    EXPECT_EQ(NullLiteral(Parser::Opcode(Parser::SyntaxKind::NullLiteralExpression), evalStack), E_UNEXPECTED);

    ASSERT_EQ(stub.createNullValueRequests.size(), 1U);
    EXPECT_EQ(stub.createNullValueRequests.at(0), &m_thread);
    EXPECT_EQ(m_nullValue.m_refCount, 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_TRUE(evalStack.front().literal);
}

// A literal handler pushes the value onto the front of the evaluation stack, above the operands of the expression
// that are already there, and leaves those operands unchanged.
TEST_F(LiteralsHandlerTest, LiteralIsPushedOnTopOfTheStack)
{
    // a = true
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &identifierEntry = PushIdentifier(evalStack, "a");
    identifierEntry.editable = true;

    LiteralsStub &stub = GetStub();
    stub.pBooleanValue = &m_booleanValue;

    ASSERT_EQ(TrueLiteral(Parser::Opcode(Parser::SyntaxKind::TrueLiteralExpression), evalStack), S_OK);

    ASSERT_EQ(evalStack.size(), 2U);
    const EvalStackEntry &literalEntry = evalStack.front();
    EXPECT_EQ(literalEntry.trValue.GetPtr(), m_booleanValue.AsValue());
    EXPECT_TRUE(literalEntry.literal);
    EXPECT_FALSE(literalEntry.editable);
    EXPECT_TRUE(literalEntry.identifiers.empty());

    EXPECT_EQ(&evalStack.back(), &identifierEntry);
    EXPECT_EQ(identifierEntry.identifiers, std::vector<std::string>({"a"}));
    EXPECT_EQ(identifierEntry.trValue.GetPtr(), nullptr);
    EXPECT_TRUE(identifierEntry.editable);
}

} // unnamed namespace
