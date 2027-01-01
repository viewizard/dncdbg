// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Parsing of the format specifier suffix of the expression to evaluate
// (src/debugger/evaluation/evalhelpers/formatspecifier.cpp): the expression without the suffix, the flags of the
// recognized specifiers, the whole-name lookup of the specifier names and the output parameters of the call.
//
// A format specifier of the C# debugger follows the expression that it applies to, separated by a comma, for example
// "value,raw,h". The parser peels the comma-separated tail off the end of the text while the tail is a known
// specifier name, so the specifiers of one expression may be written in any order and may be repeated, and the
// expression keeps its own commas once a tail is not a known specifier name. The recognized names and their
// flags follow the table of the Visual Studio format specifiers:
// https://learn.microsoft.com/en-us/visualstudio/debugger/format-specifiers-in-csharp?view=visualstudio
//
// The parser works on the text only and does not parse the C# expression, so the tests check the suffix peeling, the
// lookup of every specifier name and the texts that must remain the expression to evaluate.

#include "debugger/evaluation/evalhelpers/formatspecifier.h"
#include <array>
#include <gtest/gtest.h>

namespace
{

using DNCDbg::FormatSpecifier;
using DNCDbg::EvalFormatSpecifiers::ParseFormatSpecifier;

// A format specifier name of the C# debugger and the flag that the parser reports for it.
struct SpecifierNameCase
{
    std::string_view name;
    FormatSpecifier specifier;
};

// The format specifier names of the Visual Studio debugger and the flag of each of them, sorted by name like the table
// of the parser, so the reported names of a flag set always have the same order.
// https://learn.microsoft.com/en-us/visualstudio/debugger/format-specifiers-in-csharp?view=visualstudio
constexpr std::array specifierNameCases{SpecifierNameCase{"ac", FormatSpecifier::ForceEvaluation},
                                        SpecifierNameCase{"d", FormatSpecifier::DecimalInteger},
                                        SpecifierNameCase{"dynamic", FormatSpecifier::Dynamic},
                                        SpecifierNameCase{"h", FormatSpecifier::HexadecimalInteger},
                                        SpecifierNameCase{"hidden", FormatSpecifier::DisplaysHiddenMembers},
                                        SpecifierNameCase{"nq", FormatSpecifier::StringWithNoQuotes},
                                        SpecifierNameCase{"nse", FormatSpecifier::EvaluatesWithNoSideEffects},
                                        SpecifierNameCase{"raw", FormatSpecifier::DisplaysInRawMode},
                                        SpecifierNameCase{"results", FormatSpecifier::Results}};

// Result of a ParseFormatSpecifier() call: the expression without the format specifier suffix and the flags of the
// recognized format specifiers.
struct ParseResult
{
    std::string expression;
    FormatSpecifier specifier = FormatSpecifier::None;
};

// Runs ParseFormatSpecifier() with fresh output variables.
[[nodiscard]] ParseResult Parse(std::string_view expressionWithFormat)
{
    ParseResult result;
    ParseFormatSpecifier(expressionWithFormat, result.expression, result.specifier);
    return result;
}

// Returns the names of the flags of `specifier` joined by '|' in the order of the case table, for example "h|raw", or
// "None" without flags, so a failed comparison reports readable flags instead of the underlying value of the enum.
[[nodiscard]] std::string SpecifierNames(FormatSpecifier specifier)
{
    if (specifier == FormatSpecifier::None)
    {
        return "None";
    }

    std::string names;
    FormatSpecifier namedFlags = FormatSpecifier::None;
    for (const SpecifierNameCase &testCase : specifierNameCases)
    {
        if ((specifier & testCase.specifier) == FormatSpecifier::None)
        {
            continue;
        }

        if (!names.empty())
        {
            names += '|';
        }
        names += testCase.name;
        namedFlags = namedFlags | testCase.specifier;
    }

    // A flag without a specifier name, for example the internal WalkContainerMembers flag, has no name to report.
    if (namedFlags != specifier)
    {
        if (!names.empty())
        {
            names += '|';
        }
        names += "unknown";
    }

    return names;
}

// Checks the result of a ParseFormatSpecifier() call: the expression without the format specifier suffix and the
// exact set of the specifier flags.
void ExpectParsed(const ParseResult &result, std::string_view expressionWithFormat, std::string_view expectedExpression,
                  FormatSpecifier expectedSpecifier)
{
    EXPECT_EQ(result.expression, expectedExpression) << "text: [" << expressionWithFormat << ']';
    EXPECT_EQ(result.specifier, expectedSpecifier)
        << "text: [" << expressionWithFormat << "], expected: " << SpecifierNames(expectedSpecifier)
        << ", actual: " << SpecifierNames(result.specifier);
}

// Parses the text and checks the result.
void ExpectParsed(std::string_view expressionWithFormat, std::string_view expectedExpression,
                  FormatSpecifier expectedSpecifier)
{
    ExpectParsed(Parse(expressionWithFormat), expressionWithFormat, expectedExpression, expectedSpecifier);
}

// -----------------------------------------------------------------------------
// Texts without a format specifier
// -----------------------------------------------------------------------------

// A text without a comma has no format specifier suffix, so the whole text is the expression to evaluate.
TEST(ParseFormatSpecifierTest, TextWithoutCommaIsTheExpression)
{
    ExpectParsed("", "", FormatSpecifier::None);
    ExpectParsed("value", "value", FormatSpecifier::None);
    ExpectParsed("  value  ", "  value  ", FormatSpecifier::None);
    ExpectParsed("this.items[0].name", "this.items[0].name", FormatSpecifier::None);
    ExpectParsed("a + b", "a + b", FormatSpecifier::None);
    ExpectParsed("first\nsecond", "first\nsecond", FormatSpecifier::None);

    // A specifier name without the comma that starts the suffix is an ordinary expression.
    for (const SpecifierNameCase &testCase : specifierNameCases)
    {
        ExpectParsed(testCase.name, testCase.name, FormatSpecifier::None);
    }
}

// -----------------------------------------------------------------------------
// Format specifier names
// -----------------------------------------------------------------------------

// Every format specifier name of the debugger sets its own flag, and the suffix is removed from the expression
// together with the comma that starts it.
TEST(ParseFormatSpecifierTest, EachSpecifierNameSetsItsFlag)
{
    for (const SpecifierNameCase &testCase : specifierNameCases)
    {
        const std::string text = "value," + std::string(testCase.name);
        ExpectParsed(text, "value", testCase.specifier);
    }
}

// The specifiers of one expression may follow the expression in any order, so the flags do not depend on the order of
// the names.
TEST(ParseFormatSpecifierTest, SpecifiersAreCombinedInAnyOrder)
{
    ExpectParsed("value,raw,h", "value", FormatSpecifier::DisplaysInRawMode | FormatSpecifier::HexadecimalInteger);
    ExpectParsed("value,h,raw", "value", FormatSpecifier::DisplaysInRawMode | FormatSpecifier::HexadecimalInteger);
    ExpectParsed("value,h,d", "value", FormatSpecifier::HexadecimalInteger | FormatSpecifier::DecimalInteger);
    ExpectParsed("value,nse,nq", "value",
                 FormatSpecifier::EvaluatesWithNoSideEffects | FormatSpecifier::StringWithNoQuotes);
    ExpectParsed("value,hidden,ac,results", "value",
                 FormatSpecifier::DisplaysHiddenMembers | FormatSpecifier::ForceEvaluation | FormatSpecifier::Results);
}

// A repeated specifier sets its flag once, so the flags do not depend on how many times a specifier is written.
TEST(ParseFormatSpecifierTest, RepeatedSpecifierSetsItsFlagOnce)
{
    ExpectParsed("value,h,h", "value", FormatSpecifier::HexadecimalInteger);
    ExpectParsed("value,raw,h,raw,h", "value",
                 FormatSpecifier::DisplaysInRawMode | FormatSpecifier::HexadecimalInteger);
}

// When the text before the comma is itself a specifier name, there is no comma left to peel, so that name stays the
// expression and only the names after it are the specifiers.
TEST(ParseFormatSpecifierTest, ExpressionThatIsASpecifierNameIsKept)
{
    ExpectParsed("h,h", "h", FormatSpecifier::HexadecimalInteger);
    ExpectParsed("raw,raw", "raw", FormatSpecifier::DisplaysInRawMode);
    ExpectParsed("h,h,h", "h", FormatSpecifier::HexadecimalInteger);
}

// All format specifiers of the debugger written after one expression set every specifier flag.
TEST(ParseFormatSpecifierTest, AllSpecifierNamesSetAllFlags)
{
    std::string text = "value";
    FormatSpecifier expectedSpecifier = FormatSpecifier::None;
    for (const SpecifierNameCase &testCase : specifierNameCases)
    {
        text += ',';
        text += testCase.name;
        expectedSpecifier = expectedSpecifier | testCase.specifier;
    }

    const ParseResult result = Parse(text);
    ExpectParsed(result, text, "value", expectedSpecifier);

    // The text sets exactly the flags of the table: the WalkContainerMembers flag is internal to the debugger and has
    // no specifier name, so it is not set.
    EXPECT_EQ(result.specifier & FormatSpecifier::WalkContainerMembers, FormatSpecifier::None)
        << SpecifierNames(result.specifier);
}

// Every format specifier name of the table has its own flag, and together they cover exactly the flags that a format
// specifier name can set.
TEST(ParseFormatSpecifierTest, SpecifierNameCasesCoverEveryFlag)
{
    FormatSpecifier allFlags = FormatSpecifier::None;
    for (const SpecifierNameCase &testCase : specifierNameCases)
    {
        // A flag that is already set means that two specifier names share it.
        EXPECT_EQ(allFlags & testCase.specifier, FormatSpecifier::None) << testCase.name;
        allFlags = allFlags | testCase.specifier;
    }

    // The flags of the debugger that have a format specifier name. The internal WalkContainerMembers flag is not one
    // of them, since the evaluation adds it to the specifier itself.
    constexpr std::array publicFlags{
        FormatSpecifier::ForceEvaluation,
        FormatSpecifier::DecimalInteger,
        FormatSpecifier::HexadecimalInteger,
        FormatSpecifier::Dynamic,
        FormatSpecifier::EvaluatesWithNoSideEffects,
        FormatSpecifier::StringWithNoQuotes,
        FormatSpecifier::DisplaysHiddenMembers,
        FormatSpecifier::DisplaysInRawMode,
        FormatSpecifier::Results,
    };

    FormatSpecifier expectedFlags = FormatSpecifier::None;
    for (const FormatSpecifier flag : publicFlags)
    {
        expectedFlags = expectedFlags | flag;
    }

    EXPECT_EQ(allFlags, expectedFlags) << SpecifierNames(allFlags);
}

// -----------------------------------------------------------------------------
// Commas of the expression
// -----------------------------------------------------------------------------

// A comma that does not start a known format specifier belongs to the expression, so the whole text stays the
// expression to evaluate.
TEST(ParseFormatSpecifierTest, CommaOfExpressionIsKept)
{
    ExpectParsed("arr[0,1]", "arr[0,1]", FormatSpecifier::None);
    ExpectParsed("Method(a,b)", "Method(a,b)", FormatSpecifier::None);
    ExpectParsed("new[] {1, 2}", "new[] {1, 2}", FormatSpecifier::None);
    ExpectParsed(R"("a,h")", R"("a,h")", FormatSpecifier::None);
    ExpectParsed("a,b,c", "a,b,c", FormatSpecifier::None);
    ExpectParsed("value,", "value,", FormatSpecifier::None);
    ExpectParsed(",", ",", FormatSpecifier::None);
    ExpectParsed(",,", ",,", FormatSpecifier::None);

    // Only the comma-separated tail is peeled, so a text that starts with a specifier name keeps it in the expression.
    ExpectParsed("h,value", "h,value", FormatSpecifier::None);
}

// A format specifier suffix after an expression with commas is recognized, and the commas of the expression stay in
// the expression.
TEST(ParseFormatSpecifierTest, SpecifierSuffixAfterExpressionWithCommas)
{
    ExpectParsed("arr[0,1],h", "arr[0,1]", FormatSpecifier::HexadecimalInteger);
    ExpectParsed("Method(a,b),raw,h", "Method(a,b)",
                 FormatSpecifier::DisplaysInRawMode | FormatSpecifier::HexadecimalInteger);
    ExpectParsed(R"("text",h)", R"("text")", FormatSpecifier::HexadecimalInteger);

    // Only the tail of the text is peeled, so a specifier name inside the expression is not taken for a suffix.
    ExpectParsed("Method(a,h),raw", "Method(a,h)", FormatSpecifier::DisplaysInRawMode);

    // The parse works on the text only and does not parse the call, so the last argument of a call is taken for a
    // format specifier name as soon as it matches one.
    ExpectParsed("a,b,d", "a,b", FormatSpecifier::DecimalInteger);
}

// A tail that is not a known specifier stops the peeling, so the text up to that tail, including the known specifier
// names in it, stays the expression.
TEST(ParseFormatSpecifierTest, UnknownTailIsKeptInExpression)
{
    ExpectParsed("value,foo", "value,foo", FormatSpecifier::None);
    ExpectParsed("value,rawx", "value,rawx", FormatSpecifier::None);
    ExpectParsed("value,h,foo", "value,h,foo", FormatSpecifier::None);

    // The known specifier names at the end of the text are peeled off before the unknown tail stops the peeling.
    ExpectParsed("value,foo,raw", "value,foo", FormatSpecifier::DisplaysInRawMode);
    ExpectParsed("value,foo,h,raw", "value,foo",
                 FormatSpecifier::DisplaysInRawMode | FormatSpecifier::HexadecimalInteger);
    ExpectParsed("value,raw,x,raw", "value,raw,x", FormatSpecifier::DisplaysInRawMode);
    ExpectParsed("value,h,foo,d", "value,h,foo", FormatSpecifier::DecimalInteger);
}

// An empty name between commas is not a specifier: the peeling stops there, so the text up to that comma stays the
// expression, while the specifier names after it still set their flags. A trailing comma ends the text with an empty
// name, so the text, including the specifier names before that comma, stays the expression.
TEST(ParseFormatSpecifierTest, EmptyNameIsNotASpecifier)
{
    ExpectParsed("value,h,", "value,h,", FormatSpecifier::None);
    ExpectParsed("value,raw,h,", "value,raw,h,", FormatSpecifier::None);

    ExpectParsed(",,h", ",", FormatSpecifier::HexadecimalInteger);
    ExpectParsed("value,,h", "value,", FormatSpecifier::HexadecimalInteger);
    ExpectParsed("value,,raw,h", "value,", FormatSpecifier::DisplaysInRawMode | FormatSpecifier::HexadecimalInteger);
}

// -----------------------------------------------------------------------------
// Specifier name lookup
// -----------------------------------------------------------------------------

// A specifier name is matched as a whole, so a prefix, an extension or a different case of a specifier name is not a
// format specifier and the whole text stays the expression.
TEST(ParseFormatSpecifierTest, SpecifierNameIsMatchedAsAWhole)
{
    // Names that are a prefix of a specifier name and names that extend a specifier name.
    ExpectParsed("value,a", "value,a", FormatSpecifier::None);
    ExpectParsed("value,ac1", "value,ac1", FormatSpecifier::None);
    ExpectParsed("value,d1", "value,d1", FormatSpecifier::None);
    ExpectParsed("value,dyn", "value,dyn", FormatSpecifier::None);
    ExpectParsed("value,h1", "value,h1", FormatSpecifier::None);
    ExpectParsed("value,hidde", "value,hidde", FormatSpecifier::None);
    ExpectParsed("value,hidden1", "value,hidden1", FormatSpecifier::None);
    ExpectParsed("value,n", "value,n", FormatSpecifier::None);
    ExpectParsed("value,nq1", "value,nq1", FormatSpecifier::None);
    ExpectParsed("value,ns", "value,ns", FormatSpecifier::None);
    ExpectParsed("value,nse1", "value,nse1", FormatSpecifier::None);
    ExpectParsed("value,raw1", "value,raw1", FormatSpecifier::None);
    ExpectParsed("value,res", "value,res", FormatSpecifier::None);
    ExpectParsed("value,results1", "value,results1", FormatSpecifier::None);

    // Names that sort before the first specifier name and after the last one.
    ExpectParsed("value,aaa", "value,aaa", FormatSpecifier::None);
    ExpectParsed("value,zzz", "value,zzz", FormatSpecifier::None);

    // The specifier names are case-sensitive.
    ExpectParsed("value,AC", "value,AC", FormatSpecifier::None);
    ExpectParsed("value,D", "value,D", FormatSpecifier::None);
    ExpectParsed("value,H", "value,H", FormatSpecifier::None);
    ExpectParsed("value,NQ", "value,NQ", FormatSpecifier::None);
    ExpectParsed("value,Raw", "value,Raw", FormatSpecifier::None);
    ExpectParsed("value,Results", "value,Results", FormatSpecifier::None);
}

// Whitespace around a specifier name is not skipped: a name with surrounding whitespace is not a specifier, so the
// text stays the expression, and the whitespace before the comma stays in the expression.
TEST(ParseFormatSpecifierTest, WhitespaceIsNotSkipped)
{
    ExpectParsed("value, h", "value, h", FormatSpecifier::None);
    ExpectParsed("value,h ", "value,h ", FormatSpecifier::None);
    ExpectParsed("value, ", "value, ", FormatSpecifier::None);
    ExpectParsed("value,ac d", "value,ac d", FormatSpecifier::None);
    ExpectParsed("a, b, h", "a, b, h", FormatSpecifier::None);

    // The whitespace before the comma stays in the expression, since only the suffix is removed.
    ExpectParsed("value ,h", "value ", FormatSpecifier::HexadecimalInteger);
    ExpectParsed("value\t,h", "value\t", FormatSpecifier::HexadecimalInteger);
    ExpectParsed("value\n,h", "value\n", FormatSpecifier::HexadecimalInteger);
}

// A text without an expression before the comma reports an empty expression, since the suffix starts at the first
// character of the text.
TEST(ParseFormatSpecifierTest, SpecifierWithoutExpressionIsRecognized)
{
    ExpectParsed(",h", "", FormatSpecifier::HexadecimalInteger);
    ExpectParsed(",raw,h", "", FormatSpecifier::DisplaysInRawMode | FormatSpecifier::HexadecimalInteger);
    ExpectParsed(",nq,h", "", FormatSpecifier::StringWithNoQuotes | FormatSpecifier::HexadecimalInteger);
}

// The text is parsed up to the length of the view, without reading past its end.
TEST(ParseFormatSpecifierTest, TextIsParsedUpToTheViewLength)
{
    // The view ends inside the "hidden" specifier name of the buffer, so the text is "value,h" and the "idden" that
    // follows it in the buffer is not part of the text.
    const std::string buffer = "value,hidden";
    constexpr std::string_view shortText = "value,h";
    const std::string_view prefix(buffer.data(), shortText.size());

    const ParseResult result = Parse(prefix);
    ExpectParsed(result, prefix, "value", FormatSpecifier::HexadecimalInteger);
}

// A NUL byte is an ordinary character of the text, so the parse does not treat the text as a NUL-terminated string.
TEST(ParseFormatSpecifierTest, NulByteIsPartOfTheText)
{
    // The NUL byte is part of the expression, and the specifier name after it is still recognized.
    constexpr std::string_view textWithNul("a\0,h", 4);
    constexpr std::string_view expectedExpression("a\0", 2);
    ExpectParsed(textWithNul, expectedExpression, FormatSpecifier::HexadecimalInteger);
}

// -----------------------------------------------------------------------------
// Output parameters
// -----------------------------------------------------------------------------

// The output parameters receive the result of the call: the expression is replaced and the flags of the previous
// call do not combine with the flags of the next call.
TEST(ParseFormatSpecifierTest, OutputParametersAreOverwritten)
{
    std::string expression = "previous";
    FormatSpecifier specifier = FormatSpecifier::Results;

    // The expression output is replaced with a shorter text and the flags that the caller passed are reset.
    ParseFormatSpecifier("value", expression, specifier);
    EXPECT_EQ(expression, "value");
    EXPECT_EQ(specifier, FormatSpecifier::None) << SpecifierNames(specifier);

    // The expression output is replaced with a longer text, and the flags of the previous call do not combine with
    // the flags of the next call.
    specifier = FormatSpecifier::Results;
    ParseFormatSpecifier("Method(a,b),raw,h", expression, specifier);
    EXPECT_EQ(expression, "Method(a,b)");
    EXPECT_EQ(specifier, FormatSpecifier::DisplaysInRawMode | FormatSpecifier::HexadecimalInteger)
        << SpecifierNames(specifier);

    // A text without an expression before the suffix clears the expression output.
    specifier = FormatSpecifier::Results;
    ParseFormatSpecifier(",h", expression, specifier);
    EXPECT_EQ(expression, "");
    EXPECT_EQ(specifier, FormatSpecifier::HexadecimalInteger) << SpecifierNames(specifier);

    // A long expression replaces the empty output, so the result does not depend on the length of the previous text.
    specifier = FormatSpecifier::Results;
    ParseFormatSpecifier("firstItem.secondItem[0].thirdItem,ac,d", expression, specifier);
    EXPECT_EQ(expression, "firstItem.secondItem[0].thirdItem");
    EXPECT_EQ(specifier, FormatSpecifier::ForceEvaluation | FormatSpecifier::DecimalInteger)
        << SpecifierNames(specifier);
}

// A text without a known specifier resets the flags that the caller passed, so a failed parse of the suffix does not
// report the flags of an earlier call.
TEST(ParseFormatSpecifierTest, UnknownTailResetsSpecifierFlags)
{
    std::string expression = "previous";
    FormatSpecifier specifier = FormatSpecifier::Results;

    ParseFormatSpecifier("value,foo", expression, specifier);
    EXPECT_EQ(expression, "value,foo");
    EXPECT_EQ(specifier, FormatSpecifier::None) << SpecifierNames(specifier);
}

} // unnamed namespace
