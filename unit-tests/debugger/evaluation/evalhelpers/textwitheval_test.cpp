// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Text with eval helpers (src/debugger/evaluation/evalhelpers/textwitheval.cpp): the splitting of a text with
// `{expression}` parts into literal text and expression parts, the rewriting of the C# interpolation format strings
// of the expression parts into ToString() calls and the building of the final text by evaluating and printing the
// expression parts.
//
// The debugger shows the text of a DebuggerDisplayAttribute and the message of a logpoint by splitting the text into
// literal text and expression parts (CreateTextWithEvalParts()), rewriting the C# interpolation format strings of the
// expression parts (ApplyInterpolationFormats()) and building the final text by evaluating and printing the
// expression parts (BuildTextWithEval()). The builder passes the expression without its format specifier suffix to
// the stack machine, evaluates the expression in raw mode when a DebuggerDisplayAttribute text is built for a value,
// and appends the printed value of the result or the error text of the failed evaluation to the output.
//
// The stack machine and the value printer are replaced by the doubles of textwitheval_test_stub.cpp (see
// textwitheval_test_util.h), so a test configures the result of the evaluation and the text of the printed values,
// and checks which expressions the builder evaluated and which values it printed. The format specifier parser is
// real, so the tests check the expression and the format specifiers that the builder passes to the layers below.
//
// The helpers and the doubles of their tests are compiled with the stack machine namespace and PrintValue() renamed
// (see unit-tests/CMakeLists.txt), which lets the real helpers and the doubles of their tests be linked into the test
// executable together with the doubles of the other test suites.

#include "debugger/evaluation/evalhelpers/textwitheval.h"
#include "unit-tests/debugger/evaluation/evalhelpers/textwitheval_test_util.h"
#include <cstddef>
#include <gtest/gtest.h>
#include <string>
#include <utility>
#include <vector>

namespace
{

namespace EvalTextHelpers = DNCDbg::EvalTextHelpers;

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;

using TextWithEvalTestUtil::FakeThread;
using TextWithEvalTestUtil::FakeValue;
using TextWithEvalTestUtil::GetStub;
using TextWithEvalTestUtil::TextWithEvalStub;

// The parts of a text with eval: the text of a part and the flag that tells whether the part is an expression.
using TextWithEvalParts = std::vector<std::pair<std::string, bool>>;

// -----------------------------------------------------------------------------
// Splitting of the text
// -----------------------------------------------------------------------------

// Runs CreateTextWithEvalParts() on the text and checks the parts that the call appended.
void ExpectParts(const std::string &textWithEval, const TextWithEvalParts &expectedParts)
{
    TextWithEvalParts parts;
    EvalTextHelpers::CreateTextWithEvalParts(textWithEval, parts);
    EXPECT_EQ(parts, expectedParts) << "text: [" << textWithEval << ']';
}

// A text without braces is literal text only, and an empty text has no parts at all.
TEST(CreateTextWithEvalPartsTest, TextWithoutBracesIsLiteral)
{
    ExpectParts("", {});
    ExpectParts("text", {{"text", false}});
}

// The text before and after an expression is literal text of its own, and no empty literal text is added for an
// expression at the beginning or at the end of the text.
TEST(CreateTextWithEvalPartsTest, ExpressionBetweenLiteralTexts)
{
    ExpectParts("{x}", {{"x", true}});
    ExpectParts("a{x}", {{"a", false}, {"x", true}});
    ExpectParts("{x}b", {{"x", true}, {"b", false}});
    ExpectParts("a{x}b", {{"a", false}, {"x", true}, {"b", false}});
}

// Every expression of the text is an expression part of its own, and the adjacent expressions yield adjacent
// expression parts.
TEST(CreateTextWithEvalPartsTest, MultipleExpressions)
{
    ExpectParts("x={x}, y={y}", {{"x=", false}, {"x", true}, {", y=", false}, {"y", true}});
    ExpectParts("{x}{y}", {{"x", true}, {"y", true}});
    ExpectParts("{x}{y}{z}", {{"x", true}, {"y", true}, {"z", true}});
}

// A quote in the literal text around an expression does not start a literal of the expression, so the text still
// splits into the literal text parts and the expression parts.
TEST(CreateTextWithEvalPartsTest, QuoteInLiteralTextDoesNotHideTheExpression)
{
    ExpectParts("it's {x}", {{"it's ", false}, {"x", true}});
    ExpectParts("{x} is '{y}'", {{"x", true}, {" is '", false}, {"y", true}, {"'", false}});
}

// Empty braces yield an expression part with an empty expression, so the text of the part is kept.
TEST(CreateTextWithEvalPartsTest, EmptyExpression)
{
    ExpectParts("{}", {{"", true}});
    ExpectParts("{}{}", {{"", true}, {"", true}});
    ExpectParts("a{}{}b", {{"a", false}, {"", true}, {"", true}, {"b", false}});
}

// The braces inside an expression are nested, so the expression runs to the brace that matches its opening brace.
// The nested braces keep the brace initializers and the other braces of the code inside the expression.
TEST(CreateTextWithEvalPartsTest, NestedBracesArePartOfTheExpression)
{
    ExpectParts("{a{b}c}", {{"a{b}c", true}});
    ExpectParts("{a{b{c}d}e}", {{"a{b{c}d}e", true}});
    ExpectParts("{new[] {1, 2}.Length}", {{"new[] {1, 2}.Length", true}});
    ExpectParts("x={a{b}}", {{"x=", false}, {"a{b}", true}});
    ExpectParts("{{{a}}}", {{"{{a}}", true}});
}

// A brace inside a string or character literal is part of the literal, so it does not end the expression. A
// backslash escapes the next character of a string and of a character literal, while a verbatim string keeps its
// backslashes as literal characters and escapes a quote by doubling it. A literal may hold the other quote character,
// which does not end it. The `$` prefix of an interpolated string does not change the rules of the string.
TEST(CreateTextWithEvalPartsTest, BracesInsideLiteralsArePartOfTheExpression)
{
    ExpectParts(R"({"}"})", {{R"("}")", true}});
    ExpectParts(R"({s.Replace("}", "")})", {{R"(s.Replace("}", ""))", true}});
    ExpectParts(R"({s.Replace("{", "")})", {{R"(s.Replace("{", ""))", true}});
    ExpectParts(R"({s.Replace("\"}", "")})", {{R"(s.Replace("\"}", ""))", true}});
    ExpectParts(R"({s.Replace("\\", "}")})", {{R"(s.Replace("\\", "}"))", true}});
    ExpectParts(R"({c == '}'})", {{"c == '}'", true}});
    ExpectParts(R"({c == '{'})", {{"c == '{'", true}});
    ExpectParts(R"({c == '"'})", {{R"(c == '"')", true}});
    ExpectParts(R"({c == '\''})", {{R"(c == '\'')", true}});
    ExpectParts(R"({s == "'"})", {{R"(s == "'")", true}});
    ExpectParts(R"({s.Replace('\\', '}')})", {{R"(s.Replace('\\', '}'))", true}});
    ExpectParts(R"(x={@"{x}"})", {{"x=", false}, {"@\"{x}\"", true}});
    ExpectParts(R"({@"a}b"})", {{R"(@"a}b")", true}});
    ExpectParts(R"({@"a"""})", {{R"(@"a""")", true}});
    ExpectParts(R"({Path.GetFileName(@"C:\")})", {{R"(Path.GetFileName(@"C:\"))", true}});
    ExpectParts(R"({s.Replace(@"a""}b", "")})", {{R"(s.Replace(@"a""}b", ""))", true}});
    ExpectParts(R"(x={$@"{x}"})", {{"x=", false}, {R"($@"{x}")", true}});
    ExpectParts(R"(x={@$"{x}"})", {{"x=", false}, {R"(@$"{x}")", true}});
    ExpectParts(R"(x={$"a{{b"})", {{"x=", false}, {R"($"a{{b")", true}});
    ExpectParts(R"({s.Replace($"a\"{{b", "")})", {{R"(s.Replace($"a\"{{b", ""))", true}});
    ExpectParts(R"(x={s.Replace("}", "")} y)", {{"x=", false}, {R"(s.Replace("}", ""))", true}, {" y", false}});
}

// An unclosed quote hides the closing brace, so the remainder of the text from the opening brace is literal text.
TEST(CreateTextWithEvalPartsTest, UnclosedQuoteIsLiteralText)
{
    const std::string textWithEval = R"({s + "x})";
    ExpectParts(textWithEval, {{textWithEval, false}});
    ExpectParts("a{'b}", {{"a", false}, {"{'b}", false}});
    ExpectParts(R"({@"a})", {{R"({@"a})", false}});
    ExpectParts(R"({@"a""})", {{R"({@"a""})", false}});
}

// An opening brace without a matching closing brace starts literal text that runs to the end of the text, so the
// rest of the text is not evaluated.
TEST(CreateTextWithEvalPartsTest, UnmatchedOpeningBraceIsLiteralText)
{
    ExpectParts("{", {{"{", false}});
    ExpectParts("{{", {{"{{", false}});
    ExpectParts("{x", {{"{x", false}});
    ExpectParts("a{x", {{"a", false}, {"{x", false}});
    ExpectParts("a{x}{y", {{"a", false}, {"x", true}, {"{y", false}});
    ExpectParts("a{b{c}", {{"a", false}, {"{b{c}", false}});
}

// A closing brace without an opening brace is literal text of the part that it belongs to.
TEST(CreateTextWithEvalPartsTest, UnmatchedClosingBraceIsLiteralText)
{
    ExpectParts("}", {{"}", false}});
    ExpectParts("}}", {{"}}", false}});
    ExpectParts("a}b", {{"a}b", false}});
    ExpectParts("}a{x}b}", {{"}a", false}, {"x", true}, {"b}", false}});
}

// The parts of the text, with the braces that the expressions were taken from, restore the whole text, so the split
// never drops or duplicates a character of the text.
TEST(CreateTextWithEvalPartsTest, PartsPreserveTheText)
{
    for (const std::string &textWithEval :
         {"", "text", "a{x}b", "{a{b}c}", "{", "a{x}{y", "}}{", "{}", "{x}y}", "x={x}, y={y}"})
    {
        TextWithEvalParts parts;
        EvalTextHelpers::CreateTextWithEvalParts(textWithEval, parts);

        std::string restoredText;
        for (const auto &[partText, isExpression] : parts)
        {
            if (isExpression)
            {
                restoredText += '{';
            }

            restoredText += partText;

            if (isExpression)
            {
                restoredText += '}';
            }
        }

        EXPECT_EQ(restoredText, textWithEval) << "text: [" << textWithEval << ']';
    }
}

// The parts are appended to the parts that the caller already has.
TEST(CreateTextWithEvalPartsTest, PartsAreAppendedToExistingParts)
{
    TextWithEvalParts parts{{"#", false}};
    EvalTextHelpers::CreateTextWithEvalParts("a{x}", parts);

    const TextWithEvalParts expectedParts{{"#", false}, {"a", false}, {"x", true}};
    EXPECT_EQ(parts, expectedParts);
}

// A NUL byte is an ordinary character of the text, so the split does not treat the text as a NUL-terminated string.
TEST(CreateTextWithEvalPartsTest, NulByteIsPartOfTheText)
{
    const std::string literalText = std::string("a") + '\0' + "b";
    const std::string textWithEval = literalText + "{x}";
    ExpectParts(textWithEval, {{literalText, false}, {"x", true}});
}

// A text with many expressions yields a literal part and an expression part for every expression.
TEST(CreateTextWithEvalPartsTest, ManyExpressions)
{
    constexpr size_t expressionCount = 16;

    std::string textWithEval;
    TextWithEvalParts expectedParts;
    for (size_t i = 0; i < expressionCount; i++)
    {
        textWithEval += "x={value}";
        expectedParts.emplace_back("x=", false);
        expectedParts.emplace_back("value", true);
    }

    ExpectParts(textWithEval, expectedParts);
}

// -----------------------------------------------------------------------------
// Interpolation format strings
// -----------------------------------------------------------------------------

// Runs ApplyInterpolationFormats() on a single expression part and checks the part after the call.
void ExpectFormattedExpression(const std::string &expression, const std::string &expectedExpression)
{
    TextWithEvalParts parts{{expression, true}};
    EvalTextHelpers::ApplyInterpolationFormats(parts);

    ASSERT_EQ(parts.size(), 1U);
    EXPECT_EQ(parts.at(0).first, expectedExpression) << "expression: [" << expression << ']';
    EXPECT_TRUE(parts.at(0).second) << "expression: [" << expression << ']';
}

// An expression without a format separator is not changed.
TEST(ApplyInterpolationFormatsTest, ExpressionWithoutFormatIsKept)
{
    ExpectFormattedExpression("", "");
    ExpectFormattedExpression("x", "x");
    ExpectFormattedExpression("this.value", "this.value");
    ExpectFormattedExpression("Method(a, b)", "Method(a, b)");
    ExpectFormattedExpression("a + b", "a + b");
}

// A format string after the expression is rewritten into a ToString() call of the expression, with the string
// printed without quotes.
TEST(ApplyInterpolationFormatsTest, FormatIsRewrittenAsToStringCall)
{
    ExpectFormattedExpression("x:F2", R"((x).ToString("F2"),nq)");
    ExpectFormattedExpression("this.price:0.00", R"((this.price).ToString("0.00"),nq)");
    ExpectFormattedExpression("date:yyyy-MM-dd", R"((date).ToString("yyyy-MM-dd"),nq)");
    ExpectFormattedExpression("time:HH:mm:ss", R"((time).ToString("HH:mm:ss"),nq)");
}

// A format after an expression with parentheses, brackets or braces is recognized, and a colon inside the nested code
// is not taken for the format separator.
TEST(ApplyInterpolationFormatsTest, FormatAfterNestedCode)
{
    ExpectFormattedExpression("items[0]:X", R"((items[0]).ToString("X"),nq)");
    ExpectFormattedExpression("Method(a, b):F2", R"((Method(a, b)).ToString("F2"),nq)");
    ExpectFormattedExpression("Method(new[] { 1, 2 }):F2", R"((Method(new[] { 1, 2 })).ToString("F2"),nq)");
    ExpectFormattedExpression("Method(a:b):F2", R"((Method(a:b)).ToString("F2"),nq)");
    ExpectFormattedExpression("(a ? b : c):F2", R"(((a ? b : c)).ToString("F2"),nq)");
}

// A colon inside a string or a character literal is not a format separator, so a literal with a colon keeps the
// expression without a format, and a bracket, a parenthesis or a brace inside a literal does not change the nesting
// depth of the expression. A backslash escapes the next character of a string and of a character literal, while a
// verbatim string keeps its backslashes as literal characters and escapes a quote by doubling it. A literal may hold
// the other quote character, which does not end it.
TEST(ApplyInterpolationFormatsTest, ColonInsideLiteralIsNotAFormatSeparator)
{
    ExpectFormattedExpression(R"("a:b")", R"("a:b")");
    ExpectFormattedExpression(R"(Method("a:b"))", R"(Method("a:b"))");
    ExpectFormattedExpression(R"(Method("a'b:c"))", R"(Method("a'b:c"))");
    ExpectFormattedExpression(R"(Method("a:b"):X)", R"((Method("a:b")).ToString("X"),nq)");
    ExpectFormattedExpression(R"(Method("a\"b:c"))", R"(Method("a\"b:c"))");
    ExpectFormattedExpression(R"(Method(':'):X)", R"((Method(':')).ToString("X"),nq)");
    ExpectFormattedExpression(R"(Method('"'):X)", R"((Method('"')).ToString("X"),nq)");
    ExpectFormattedExpression(R"(s.Replace('\\', ':'))", R"(s.Replace('\\', ':'))");
    ExpectFormattedExpression(R"(name == @"a\b:c")", R"(name == @"a\b:c")");
    ExpectFormattedExpression(R"(Method("a\\"):X)", R"((Method("a\\")).ToString("X"),nq)");
    ExpectFormattedExpression(R"(Path(@"C:\"):X)", R"((Path(@"C:\")).ToString("X"),nq)");
    ExpectFormattedExpression(R"(@"a""":X)", R"((@"a""").ToString("X"),nq)");
    ExpectFormattedExpression(R"(@"a""":X,raw)", R"((@"a""").ToString("X,raw"),nq)");
    ExpectFormattedExpression(R"(@"a""",raw,h)", R"(@"a""",raw,h)");
    ExpectFormattedExpression(R"(Method(@"a""b:c"):X)", R"((Method(@"a""b:c")).ToString("X"),nq)");
    ExpectFormattedExpression(R"(Method($@"a\:b"):X)", R"((Method($@"a\:b")).ToString("X"),nq)");
    ExpectFormattedExpression(R"(Method(@$"a\:b"):X)", R"((Method(@$"a\:b")).ToString("X"),nq)");
    ExpectFormattedExpression(R"($"a:b")", R"($"a:b")");
    ExpectFormattedExpression(R"($"a\"b:c")", R"($"a\"b:c")");
    ExpectFormattedExpression(R"(Method("("):F2)", R"((Method("(")).ToString("F2"),nq)");
    ExpectFormattedExpression(R"(Method("a)b"):F2)", R"((Method("a)b")).ToString("F2"),nq)");
    ExpectFormattedExpression(R"(Method("{"):F2)", R"((Method("{")).ToString("F2"),nq)");
    ExpectFormattedExpression(R"(Method("}"):F2)", R"((Method("}")).ToString("F2"),nq)");
    ExpectFormattedExpression(R"(Method(')'):F2)", R"((Method(')')).ToString("F2"),nq)");
}

// A quote that is not closed before the end of the expression hides the separator, so the expression is kept. A
// backslash at the end of the expression escapes no character, since there is no character after it.
TEST(ApplyInterpolationFormatsTest, UnclosedQuoteHidesTheSeparator)
{
    ExpectFormattedExpression(R"(Method("a:b))", R"(Method("a:b))");
    ExpectFormattedExpression(R"("a\)", R"("a\)");
    ExpectFormattedExpression(R"(@"a:b)", R"(@"a:b)");
}

// The namespace alias qualifier is not a format separator, so a type name with '::' stays in the expression.
TEST(ApplyInterpolationFormatsTest, NamespaceAliasQualifierIsNotAFormatSeparator)
{
    ExpectFormattedExpression("global::System.Math.PI", "global::System.Math.PI");
    ExpectFormattedExpression("global::System.Math.PI:F2", R"((global::System.Math.PI).ToString("F2"),nq)");
    ExpectFormattedExpression("Ns::Type::Name:X", R"((Ns::Type::Name).ToString("X"),nq)");
    ExpectFormattedExpression("a::", "a::");
}

// An opening bracket or parenthesis without a closing one hides the separator, so the expression is kept.
TEST(ApplyInterpolationFormatsTest, UnclosedBracketHidesTheSeparator)
{
    ExpectFormattedExpression("Method(a:F2", "Method(a:F2");
    ExpectFormattedExpression("items[0:F2", "items[0:F2");
    ExpectFormattedExpression("(a:F2", "(a:F2");
}

// The first colon of the expression is the format separator, so the whole text after it, including its colons and
// commas, is the format string, and a separator without an expression or without a format is not a format at all.
TEST(ApplyInterpolationFormatsTest, FormatSeparatorIsTheFirstColon)
{
    ExpectFormattedExpression("x:F2:more", R"((x).ToString("F2:more"),nq)");
    ExpectFormattedExpression("x:F2,raw", R"((x).ToString("F2,raw"),nq)");
    ExpectFormattedExpression("x:#,##0", R"((x).ToString("#,##0"),nq)");
    ExpectFormattedExpression(":F2", ":F2");
    ExpectFormattedExpression(":", ":");
    ExpectFormattedExpression("x:", "x:");
    ExpectFormattedExpression("Method(a:b):", "Method(a:b):");
}

// A conditional operator must be parenthesized, the same as in a C# interpolated string, so the separator of an
// unparenthesized conditional expression is taken for the format separator.
TEST(ApplyInterpolationFormatsTest, UnparenthesizedConditionalIsSplitAtTheSeparator)
{
    ExpectFormattedExpression("a ? b : c", R"((a ? b ).ToString(" c"),nq)");
}

// The quotes and the backslashes of a format string are escaped in the string literal of the ToString() call.
TEST(ApplyInterpolationFormatsTest, FormatStringIsEscaped)
{
    ExpectFormattedExpression(R"(ts:hh\:mm)", R"((ts).ToString("hh\\:mm"),nq)");
    ExpectFormattedExpression(R"(x:a"b)", R"((x).ToString("a\"b"),nq)");
    ExpectFormattedExpression(R"(x:\\server\share)", R"((x).ToString("\\\\server\\share"),nq)");
}

// The literal parts of the text are not changed, and every expression part is rewritten on its own.
TEST(ApplyInterpolationFormatsTest, LiteralPartsAreNotChanged)
{
    TextWithEvalParts parts{
        {"total: {x:F2} -> ", false}, {"x:F2", true}, {" at ", false}, {"time:HH:mm", true}, {" end", false}};
    EvalTextHelpers::ApplyInterpolationFormats(parts);

    const TextWithEvalParts expectedParts{{"total: {x:F2} -> ", false},
                                          {R"((x).ToString("F2"),nq)", true},
                                          {" at ", false},
                                          {R"((time).ToString("HH:mm"),nq)", true},
                                          {" end", false}};
    EXPECT_EQ(parts, expectedParts);
}

// An empty list of parts is left unchanged.
TEST(ApplyInterpolationFormatsTest, EmptyParts)
{
    TextWithEvalParts parts;
    EvalTextHelpers::ApplyInterpolationFormats(parts);
    EXPECT_TRUE(parts.empty());
}

// A short format after a long one is rewritten without keeping the text of the previous part.
TEST(ApplyInterpolationFormatsTest, ReplacementLengthDoesNotDependOnPreviousPart)
{
    TextWithEvalParts parts{{"longExpressionName:yyyy-MM-dd HH:mm:ss", true}, {"x", true}, {"y:G", true}};
    EvalTextHelpers::ApplyInterpolationFormats(parts);

    const TextWithEvalParts expectedParts{{R"((longExpressionName).ToString("yyyy-MM-dd HH:mm:ss"),nq)", true},
                                          {"x", true},
                                          {R"((y).ToString("G"),nq)", true}};
    EXPECT_EQ(parts, expectedParts);
}

// -----------------------------------------------------------------------------
// Building of the final text
// -----------------------------------------------------------------------------

// The fixture of the text with eval builder tests. The fixture serves the thread and the values of the fake debuggee
// and resets the stub state before and after every test.
class BuildTextWithEvalTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = TextWithEvalStub{};
    }

    void TearDown() override
    {
        GetStub() = TextWithEvalStub{};
    }

    // Configures the evaluation to succeed with the result value and the print of that value to report the text.
    void UsePrintedValue(FakeValue &resultValue, const std::string &printedText)
    {
        TextWithEvalStub &stub = GetStub();
        stub.evaluateExpressionResults = {{S_OK, "", resultValue.AsValue()}};
        stub.printedValues.emplace(resultValue.AsValue(), printedText);
    }

    // Checks the arguments of the EvaluateExpression() call with the given index.
    void ExpectEvaluatedExpression(size_t callIndex, const std::string &expectedExpression,
                                   FormatSpecifier expectedSpecifier, ICorDebugValue *pExpectedForcedThisValue)
    {
        const TextWithEvalStub &stub = GetStub();
        ASSERT_GT(stub.evaluateExpressionCalls.size(), callIndex);
        const TextWithEvalStub::EvaluateExpressionCall &call = stub.evaluateExpressionCalls.at(callIndex);
        EXPECT_EQ(call.pThread, &m_thread);
        EXPECT_EQ(call.frameLevel, FrameLevel{0});
        EXPECT_EQ(call.expression, expectedExpression);
        EXPECT_EQ(call.specifier, expectedSpecifier);
        EXPECT_EQ(call.pForcedThisValue, pExpectedForcedThisValue);
        EXPECT_FALSE(call.hasRealDisplayTypeName);
        EXPECT_FALSE(call.hasEditableFlag);
        EXPECT_FALSE(call.hasSetterData);
    }

    // Checks the arguments of the PrintValue() call with the given index.
    void ExpectPrintedValue(size_t callIndex, ICorDebugValue *pExpectedValue, FormatSpecifier expectedSpecifier)
    {
        const TextWithEvalStub &stub = GetStub();
        ASSERT_GT(stub.printValueCalls.size(), callIndex);
        const TextWithEvalStub::PrintValueCall &call = stub.printValueCalls.at(callIndex);
        EXPECT_EQ(call.pThread, &m_thread);
        EXPECT_EQ(call.pValue, pExpectedValue);
        EXPECT_EQ(call.specifier, expectedSpecifier);
    }

  public:

    FakeThread m_thread;
    FakeValue m_firstValue;
    FakeValue m_secondValue;
    FakeValue m_forcedThisValue;
};

// An empty list of parts leaves the output of the caller unchanged and calls no layers.
TEST_F(BuildTextWithEvalTest, EmptyPartsKeepOutput)
{
    std::string output = "prefix";
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, {}, output);

    EXPECT_EQ(output, "prefix");
    EXPECT_TRUE(GetStub().evaluateExpressionCalls.empty());
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// The literal parts are appended to the output as is and are not evaluated, so the braces in a literal part stay part
// of the output instead of being treated as an expression.
TEST_F(BuildTextWithEvalTest, LiteralPartsAreAppendedAsIs)
{
    std::string output = "prefix";
    const TextWithEvalParts parts{{" ", false}, {"{literal}", false}, {" value", false}};
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, parts, output);

    EXPECT_EQ(output, "prefix {literal} value");
    EXPECT_TRUE(GetStub().evaluateExpressionCalls.empty());
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// The expression part is evaluated and the printed value of the result is appended to the output, which keeps the
// text that the caller already has.
TEST_F(BuildTextWithEvalTest, ExpressionIsEvaluatedAndPrinted)
{
    UsePrintedValue(m_firstValue, "42");

    std::string output = "value=";
    const TextWithEvalParts parts{{"x", true}};
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, parts, output);

    EXPECT_EQ(output, "value=42");
    ASSERT_EQ(GetStub().evaluateExpressionCalls.size(), 1U);
    ExpectEvaluatedExpression(0, "x", FormatSpecifier::None, nullptr);
    ASSERT_EQ(GetStub().printValueCalls.size(), 1U);
    ExpectPrintedValue(0, m_firstValue.AsValue(), FormatSpecifier::None);
}

// A format specifier suffix of the expression is removed before the evaluation, and its flags are passed to the
// evaluation and to the value printer.
TEST_F(BuildTextWithEvalTest, FormatSpecifierIsPassedToEvaluationAndPrint)
{
    UsePrintedValue(m_firstValue, "0x2A");

    std::string output;
    const TextWithEvalParts parts{{"x,raw,h", true}};
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, parts, output);

    EXPECT_EQ(output, "0x2A");
    ExpectEvaluatedExpression(0, "x", FormatSpecifier::DisplaysInRawMode | FormatSpecifier::HexadecimalInteger,
                              nullptr);
    ExpectPrintedValue(0, m_firstValue.AsValue(),
                       FormatSpecifier::DisplaysInRawMode | FormatSpecifier::HexadecimalInteger);
}

// The format specifier flags of an expression part are not kept for the next expression part, which is evaluated and
// printed without the flags of the previous part.
TEST_F(BuildTextWithEvalTest, FormatSpecifierOfPreviousPartIsNotKept)
{
    TextWithEvalStub &stub = GetStub();
    stub.evaluateExpressionResults = {{S_OK, "", m_firstValue.AsValue()}, {S_OK, "", m_secondValue.AsValue()}};
    stub.printedValues.emplace(m_firstValue.AsValue(), "0x1F");
    stub.printedValues.emplace(m_secondValue.AsValue(), "2");

    std::string output;
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, {{"x,h", true}, {"y", true}}, output);

    EXPECT_EQ(output, "0x1F2");
    ASSERT_EQ(stub.evaluateExpressionCalls.size(), 2U);
    ExpectEvaluatedExpression(0, "x", FormatSpecifier::HexadecimalInteger, nullptr);
    ExpectEvaluatedExpression(1, "y", FormatSpecifier::None, nullptr);
    ASSERT_EQ(stub.printValueCalls.size(), 2U);
    ExpectPrintedValue(0, m_firstValue.AsValue(), FormatSpecifier::HexadecimalInteger);
    ExpectPrintedValue(1, m_secondValue.AsValue(), FormatSpecifier::None);
}

// An expression with an interpolation format string is evaluated and printed as the ToString() call that
// ApplyInterpolationFormats() builds, which prints the string without quotes.
TEST_F(BuildTextWithEvalTest, InterpolationFormatIsEvaluatedAndPrinted)
{
    UsePrintedValue(m_firstValue, "1.50");

    std::string output;
    const TextWithEvalParts parts{{R"((value).ToString("F2"),nq)", true}};
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, parts, output);

    EXPECT_EQ(output, "1.50");
    ExpectEvaluatedExpression(0, R"((value).ToString("F2"))", FormatSpecifier::StringWithNoQuotes, nullptr);
    ExpectPrintedValue(0, m_firstValue.AsValue(), FormatSpecifier::StringWithNoQuotes);
}

// The parts are built in order: the literal parts are appended as is and every expression part is evaluated and
// printed in a call of its own.
TEST_F(BuildTextWithEvalTest, PartsAreBuiltInOrder)
{
    TextWithEvalStub &stub = GetStub();
    stub.evaluateExpressionResults = {{S_OK, "", m_firstValue.AsValue()}, {S_OK, "", m_secondValue.AsValue()}};
    stub.printedValues.emplace(m_firstValue.AsValue(), "1");
    stub.printedValues.emplace(m_secondValue.AsValue(), "two");

    std::string output = "start: ";
    const TextWithEvalParts parts{{"x=", false}, {"x", true}, {", y=", false}, {"y", true}, {"!", false}};
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, parts, output);

    EXPECT_EQ(output, "start: x=1, y=two!");
    ASSERT_EQ(stub.evaluateExpressionCalls.size(), 2U);
    ExpectEvaluatedExpression(0, "x", FormatSpecifier::None, nullptr);
    ExpectEvaluatedExpression(1, "y", FormatSpecifier::None, nullptr);
    ASSERT_EQ(stub.printValueCalls.size(), 2U);
    ExpectPrintedValue(0, m_firstValue.AsValue(), FormatSpecifier::None);
    ExpectPrintedValue(1, m_secondValue.AsValue(), FormatSpecifier::None);
}

// Every expression part is evaluated in a call of its own, even when the parts have the same expression.
TEST_F(BuildTextWithEvalTest, SameExpressionIsEvaluatedForEveryPart)
{
    UsePrintedValue(m_firstValue, "1");

    std::string output;
    const TextWithEvalParts parts{{"x", true}, {"x", true}, {"x", true}};
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, parts, output);

    EXPECT_EQ(output, "111");
    EXPECT_EQ(GetStub().evaluateExpressionCalls.size(), 3U);
    EXPECT_EQ(GetStub().printValueCalls.size(), 3U);
}

// A failed evaluation appends the error text of the evaluation in braces, and the result value is not printed.
TEST_F(BuildTextWithEvalTest, EvaluationErrorTextIsAppendedInBraces)
{
    GetStub().evaluateExpressionResults = {{E_FAIL, "The name 'z' does not exist in the current context", nullptr}};

    std::string output = "z=";
    const TextWithEvalParts parts{{"z", true}};
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, parts, output);

    EXPECT_EQ(output, "z={The name 'z' does not exist in the current context}");
    ExpectEvaluatedExpression(0, "z", FormatSpecifier::None, nullptr);
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// A failed evaluation without an error text reports an unknown error in braces.
TEST_F(BuildTextWithEvalTest, EvaluationFailureWithoutErrorTextReportsUnknownError)
{
    GetStub().evaluateExpressionResults = {{E_FAIL, "", nullptr}};

    std::string output = "before ";
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, {{"x", true}}, output);

    EXPECT_EQ(output, "before {unknown error}");
    EXPECT_EQ(GetStub().evaluateExpressionCalls.size(), 1U);
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// A failed print of the result value reports an unknown error in braces.
TEST_F(BuildTextWithEvalTest, PrintFailureReportsUnknownError)
{
    UsePrintedValue(m_firstValue, "42");
    GetStub().printValueResult = E_FAIL;

    std::string output;
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, {{"x", true}}, output);

    EXPECT_EQ(output, "{unknown error}");
    ExpectEvaluatedExpression(0, "x", FormatSpecifier::None, nullptr);
    ExpectPrintedValue(0, m_firstValue.AsValue(), FormatSpecifier::None);
}

// A successful evaluation without a result value cannot be printed, which reports an unknown error in braces.
TEST_F(BuildTextWithEvalTest, EvaluationWithoutResultValueReportsUnknownError)
{
    GetStub().evaluateExpressionResults = {{S_OK, "", nullptr}};

    std::string output;
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, {{"x", true}}, output);

    EXPECT_EQ(output, "{unknown error}");
    ExpectEvaluatedExpression(0, "x", FormatSpecifier::None, nullptr);
    ExpectPrintedValue(0, nullptr, FormatSpecifier::None);
}

// The error text of a failed evaluation is not kept for the next expression part, which reports an unknown error
// when its own evaluation fails without an error text.
TEST_F(BuildTextWithEvalTest, ErrorTextIsNotKeptForTheNextExpression)
{
    GetStub().evaluateExpressionResults = {{E_FAIL, "first error", nullptr}, {E_FAIL, "", nullptr}};

    std::string output;
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, {{"x", true}, {"y", true}}, output);

    EXPECT_EQ(output, "{first error}{unknown error}");
    ASSERT_EQ(GetStub().evaluateExpressionCalls.size(), 2U);
    ExpectEvaluatedExpression(0, "x", FormatSpecifier::None, nullptr);
    ExpectEvaluatedExpression(1, "y", FormatSpecifier::None, nullptr);
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// An expression after a failed expression is evaluated and printed, so the error text of the failed expression does
// not replace the printed value.
TEST_F(BuildTextWithEvalTest, ExpressionAfterFailedExpressionIsPrinted)
{
    TextWithEvalStub &stub = GetStub();
    stub.evaluateExpressionResults = {{E_FAIL, "error", nullptr}, {S_OK, "", m_firstValue.AsValue()}};
    stub.printedValues.emplace(m_firstValue.AsValue(), "ok");

    std::string output;
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, {{"x", true}, {"y", true}}, output);

    EXPECT_EQ(output, "{error}ok");
    ASSERT_EQ(stub.printValueCalls.size(), 1U);
    ExpectPrintedValue(0, m_firstValue.AsValue(), FormatSpecifier::None);
}

// The text of a printed expression is kept when a later expression fails, so the error text of the failed
// evaluation is appended to the printed value of the previous expression.
TEST_F(BuildTextWithEvalTest, PrintedValueIsKeptWhenNextExpressionFails)
{
    TextWithEvalStub &stub = GetStub();
    stub.evaluateExpressionResults = {{S_OK, "", m_firstValue.AsValue()}, {E_FAIL, "error", nullptr}};
    stub.printedValues.emplace(m_firstValue.AsValue(), "1");

    std::string output = "before ";
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, {{"x", true}, {"y", true}}, output);

    EXPECT_EQ(output, "before 1{error}");
    ASSERT_EQ(stub.evaluateExpressionCalls.size(), 2U);
    ExpectEvaluatedExpression(0, "x", FormatSpecifier::None, nullptr);
    ExpectEvaluatedExpression(1, "y", FormatSpecifier::None, nullptr);
    ASSERT_EQ(stub.printValueCalls.size(), 1U);
    ExpectPrintedValue(0, m_firstValue.AsValue(), FormatSpecifier::None);
}

// A forced value of `this` is passed to the evaluation, which evaluates the DebuggerDisplayAttribute expression in
// raw mode, while the printed value keeps the format specifier of the text.
TEST_F(BuildTextWithEvalTest, ForcedThisValueIsEvaluatedInRawMode)
{
    UsePrintedValue(m_firstValue, "text");

    std::string output;
    EvalTextHelpers::BuildTextWithEval(&m_thread, m_forcedThisValue.AsValue(), {{"Name", true}}, output);

    EXPECT_EQ(output, "text");
    ExpectEvaluatedExpression(0, "Name", FormatSpecifier::DisplaysInRawMode, m_forcedThisValue.AsValue());
    ExpectPrintedValue(0, m_firstValue.AsValue(), FormatSpecifier::None);
}

// The format specifier flags of the text are combined with the raw mode of the forced `this` value for the
// evaluation, while the value printer receives the flags of the text.
TEST_F(BuildTextWithEvalTest, ForcedThisValueCombinesRawModeWithUserSpecifier)
{
    UsePrintedValue(m_firstValue, "0x0F");

    std::string output;
    EvalTextHelpers::BuildTextWithEval(&m_thread, m_forcedThisValue.AsValue(), {{"x,h", true}}, output);

    EXPECT_EQ(output, "0x0F");
    ExpectEvaluatedExpression(0, "x", FormatSpecifier::DisplaysInRawMode | FormatSpecifier::HexadecimalInteger,
                              m_forcedThisValue.AsValue());
    ExpectPrintedValue(0, m_firstValue.AsValue(), FormatSpecifier::HexadecimalInteger);
}

// The builder holds the result value that the evaluation reports only for the time of the print, so the value is
// released after the expression is built.
TEST_F(BuildTextWithEvalTest, ResultValueIsReleasedAfterPrint)
{
    UsePrintedValue(m_firstValue, "42");

    std::string output;
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, {{"x", true}}, output);

    EXPECT_EQ(m_firstValue.m_refCount, 1U);
}

// The result value is released as well when the value printer fails.
TEST_F(BuildTextWithEvalTest, ResultValueIsReleasedAfterFailedPrint)
{
    UsePrintedValue(m_firstValue, "42");
    GetStub().printValueResult = E_FAIL;

    std::string output;
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, {{"x", true}}, output);

    EXPECT_EQ(output, "{unknown error}");
    EXPECT_EQ(m_firstValue.m_refCount, 1U);
}

// The three helpers build the text of a DebuggerDisplayAttribute or of a logpoint message: the text is split into
// parts, the interpolation format string is rewritten into a ToString() call and the expression is evaluated and
// printed.
TEST_F(BuildTextWithEvalTest, InterpolationFormatTextIsBuilt)
{
    UsePrintedValue(m_firstValue, "5.25");

    TextWithEvalParts parts;
    EvalTextHelpers::CreateTextWithEvalParts("price={price:F2}", parts);
    EvalTextHelpers::ApplyInterpolationFormats(parts);

    std::string output;
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, parts, output);

    EXPECT_EQ(output, "price=5.25");
    ExpectEvaluatedExpression(0, R"((price).ToString("F2"))", FormatSpecifier::StringWithNoQuotes, nullptr);
    ExpectPrintedValue(0, m_firstValue.AsValue(), FormatSpecifier::StringWithNoQuotes);
}

// The whole text after the interpolation format separator is the format string, the same as in a C# interpolated
// string, so the debugger specifiers written after the format are part of the format and not specifiers of the print.
TEST_F(BuildTextWithEvalTest, DebuggerSpecifiersAfterInterpolationFormatArePartOfTheFormat)
{
    UsePrintedValue(m_firstValue, "A");

    TextWithEvalParts parts;
    EvalTextHelpers::CreateTextWithEvalParts(R"({@"a""":X,raw})", parts);
    EvalTextHelpers::ApplyInterpolationFormats(parts);

    std::string output;
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, parts, output);

    EXPECT_EQ(output, "A");
    ExpectEvaluatedExpression(0, R"((@"a""").ToString("X,raw"))", FormatSpecifier::StringWithNoQuotes, nullptr);
    ExpectPrintedValue(0, m_firstValue.AsValue(), FormatSpecifier::StringWithNoQuotes);
}

// A comma of the format string is not a separator of the debugger specifiers, since the rewrite appends its own
// specifier after the ToString() call, so the format with commas stays in the expression.
TEST_F(BuildTextWithEvalTest, CommaOfInterpolationFormatIsNotASpecifierSeparator)
{
    UsePrintedValue(m_firstValue, "1,024");

    TextWithEvalParts parts;
    EvalTextHelpers::CreateTextWithEvalParts("{x:#,##0}", parts);
    EvalTextHelpers::ApplyInterpolationFormats(parts);

    std::string output;
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, parts, output);

    EXPECT_EQ(output, "1,024");
    ExpectEvaluatedExpression(0, R"((x).ToString("#,##0"))", FormatSpecifier::StringWithNoQuotes, nullptr);
    ExpectPrintedValue(0, m_firstValue.AsValue(), FormatSpecifier::StringWithNoQuotes);
}

// The debugger specifiers that follow a verbatim string literal ending with a doubled quote stay out of the literal,
// so the expression is the literal itself and the specifiers are applied to it.
TEST_F(BuildTextWithEvalTest, DebuggerSpecifiersAfterVerbatimStringAreNotPartOfTheLiteral)
{
    UsePrintedValue(m_firstValue, "0x2A");

    TextWithEvalParts parts;
    EvalTextHelpers::CreateTextWithEvalParts(R"({@"a""",raw,h})", parts);
    EvalTextHelpers::ApplyInterpolationFormats(parts);

    std::string output;
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, parts, output);

    EXPECT_EQ(output, "0x2A");
    ExpectEvaluatedExpression(0, R"(@"a""")", FormatSpecifier::DisplaysInRawMode | FormatSpecifier::HexadecimalInteger,
                              nullptr);
    ExpectPrintedValue(0, m_firstValue.AsValue(),
                       FormatSpecifier::DisplaysInRawMode | FormatSpecifier::HexadecimalInteger);
}

// Empty braces yield an empty expression part, which the builder evaluates as an empty expression, so the error text
// of the layer below is appended to the output.
TEST_F(BuildTextWithEvalTest, EmptyBracesAreEvaluatedAsEmptyExpression)
{
    GetStub().evaluateExpressionResults = {{E_FAIL, "Expression expected", nullptr}};

    TextWithEvalParts parts;
    EvalTextHelpers::CreateTextWithEvalParts("{}", parts);
    EvalTextHelpers::ApplyInterpolationFormats(parts);

    std::string output;
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, parts, output);

    EXPECT_EQ(output, "{Expression expected}");
    ExpectEvaluatedExpression(0, "", FormatSpecifier::None, nullptr);
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// The brace inside a string literal of the expression is part of the expression, so the text is split at the closing
// brace of the expression and the whole expression is evaluated.
TEST_F(BuildTextWithEvalTest, BraceInsideLiteralIsPartOfTheExpression)
{
    UsePrintedValue(m_firstValue, "x}y");

    TextWithEvalParts parts;
    EvalTextHelpers::CreateTextWithEvalParts(R"({s.Replace("}", "")})", parts);
    EvalTextHelpers::ApplyInterpolationFormats(parts);

    std::string output;
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, parts, output);

    EXPECT_EQ(output, "x}y");
    ExpectEvaluatedExpression(0, R"(s.Replace("}", ""))", FormatSpecifier::None, nullptr);
    ExpectPrintedValue(0, m_firstValue.AsValue(), FormatSpecifier::None);
}

// The brace inside a string literal of the expression is part of the expression, so the interpolation format after
// the literal is applied to the whole expression.
TEST_F(BuildTextWithEvalTest, InterpolationFormatAfterLiteralWithBraceIsBuilt)
{
    UsePrintedValue(m_firstValue, "x}y");

    TextWithEvalParts parts;
    EvalTextHelpers::CreateTextWithEvalParts(R"({s.Replace("}", ""):X})", parts);
    EvalTextHelpers::ApplyInterpolationFormats(parts);

    std::string output;
    EvalTextHelpers::BuildTextWithEval(&m_thread, nullptr, parts, output);

    EXPECT_EQ(output, "x}y");
    ExpectEvaluatedExpression(0, R"((s.Replace("}", "")).ToString("X"))", FormatSpecifier::StringWithNoQuotes, nullptr);
    ExpectPrintedValue(0, m_firstValue.AsValue(), FormatSpecifier::StringWithNoQuotes);
}

} // unnamed namespace
