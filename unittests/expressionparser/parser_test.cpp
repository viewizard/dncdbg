// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The tests cover the opcode program and diagnostic output of Parser::GenerateProgram(). The parser uses
// only Tree-sitter and the standard library, so this file is built and run on every platform.

#include "expressionparser/parser.h"
#include <gtest/gtest.h>

namespace
{

using DNCDbg::Parser::GenerateProgram;
using DNCDbg::Parser::Opcode;
using DNCDbg::Parser::SyntaxKind;

// Runs GenerateProgram() and returns the HRESULT, the diagnostic output and the generated opcodes.
struct ProgramResult
{
    HRESULT hr = E_FAIL;
    std::string output;
    std::list<Opcode> program;
};

ProgramResult Generate(std::string_view expression)
{
    ProgramResult result;
    result.hr = GenerateProgram(expression, result.program, result.output);
    return result;
}

// Compares the opcode kinds of a successful program, in order.
std::list<SyntaxKind> KindsOf(const std::list<Opcode> &program)
{
    std::list<SyntaxKind> kinds;
    for (const Opcode &opcode : program)
    {
        kinds.push_back(opcode.kind);
    }
    return kinds;
}

// -----------------------------------------------------------------------------
// Literals and identifiers
// -----------------------------------------------------------------------------

TEST(ExpressionParserTest, IdentifierProducesIdentifierName)
{
    const ProgramResult result = Generate("abc");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    ASSERT_EQ(result.program.size(), 1U);
    EXPECT_EQ(result.program.front().kind, SyntaxKind::IdentifierName);
    EXPECT_EQ(result.program.front().str, "abc");
}

TEST(ExpressionParserTest, AsyncIsAcceptedAsIdentifier)
{
    // `async` is a contextual keyword, so it is an identifier in an expression such as an argument.
    const ProgramResult result = Generate("F(async)");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program), (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                                              SyntaxKind::InvocationExpression}));
    EXPECT_EQ(result.program.front().str, "F");
    EXPECT_EQ(result.program.back().count, 1U);
}

TEST(ExpressionParserTest, TrueAndFalseProduceBooleanLiterals)
{
    const ProgramResult trueResult = Generate("true");
    ASSERT_EQ(trueResult.hr, S_OK) << trueResult.output;
    EXPECT_EQ(KindsOf(trueResult.program), (std::list<SyntaxKind>{SyntaxKind::TrueLiteralExpression}));

    const ProgramResult falseResult = Generate("false");
    ASSERT_EQ(falseResult.hr, S_OK) << falseResult.output;
    EXPECT_EQ(KindsOf(falseResult.program), (std::list<SyntaxKind>{SyntaxKind::FalseLiteralExpression}));
}

TEST(ExpressionParserTest, NullProducesNullLiteral)
{
    const ProgramResult result = Generate("null");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program), (std::list<SyntaxKind>{SyntaxKind::NullLiteralExpression}));
}

TEST(ExpressionParserTest, ThisProducesThisExpression)
{
    const ProgramResult result = Generate("this");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program), (std::list<SyntaxKind>{SyntaxKind::ThisExpression}));
}

TEST(ExpressionParserTest, IntegerLiteralKeepsTextAndHasZeroCount)
{
    const ProgramResult result = Generate("42");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    ASSERT_EQ(result.program.size(), 1U);
    EXPECT_EQ(result.program.front().kind, SyntaxKind::NumericLiteralExpression);
    EXPECT_EQ(result.program.front().str, "42");
    EXPECT_EQ(result.program.front().count, 0U);
}

TEST(ExpressionParserTest, RealLiteralSetsRealFlagInCount)
{
    const ProgramResult result = Generate("1.5");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    ASSERT_EQ(result.program.size(), 1U);
    EXPECT_EQ(result.program.front().kind, SyntaxKind::NumericLiteralExpression);
    EXPECT_EQ(result.program.front().str, "1.5");
    EXPECT_EQ(result.program.front().count, 1U);
}

TEST(ExpressionParserTest, StringLiteralStripsQuotes)
{
    const ProgramResult result = Generate("\"hi\"");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    ASSERT_EQ(result.program.size(), 1U);
    EXPECT_EQ(result.program.front().kind, SyntaxKind::StringLiteralExpression);
    EXPECT_EQ(result.program.front().str, "hi");
}

TEST(ExpressionParserTest, StringLiteralDropsUtf8EncodingSuffix)
{
    // The encoding suffix may follow a regular or a verbatim string literal.
    const std::list<std::pair<std::string_view, std::string_view>> cases = {
        {R"("hi"u8)", "hi"},
        {R"(@"hi"U8)", "hi"},
    };

    for (const auto &[expression, expected] : cases)
    {
        const ProgramResult result = Generate(expression);
        ASSERT_EQ(result.hr, S_OK) << expression << ": " << result.output;
        ASSERT_EQ(result.program.size(), 1U) << expression;
        EXPECT_EQ(result.program.front().kind, SyntaxKind::StringLiteralExpression) << expression;
        EXPECT_EQ(result.program.front().str, expected) << expression;
    }
}

TEST(ExpressionParserTest, EmptyStringLiteralHasEmptyText)
{
    const ProgramResult result = Generate("\"\"");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    ASSERT_EQ(result.program.size(), 1U);
    EXPECT_EQ(result.program.front().kind, SyntaxKind::StringLiteralExpression);
    EXPECT_TRUE(result.program.front().str.empty());
}

TEST(ExpressionParserTest, VerbatimStringLiteralCollapsesDoubledQuote)
{
    const ProgramResult result = Generate(R"(@"a""b")");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    ASSERT_EQ(result.program.size(), 1U);
    EXPECT_EQ(result.program.front().kind, SyntaxKind::StringLiteralExpression);
    EXPECT_EQ(result.program.front().str, "a\"b");
}

TEST(ExpressionParserTest, VerbatimStringLiteralKeepsBackslashes)
{
    // A backslash is not an escape character in a verbatim string literal.
    const ProgramResult result = Generate(R"(@"a\nb")");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    ASSERT_EQ(result.program.size(), 1U);
    EXPECT_EQ(result.program.front().kind, SyntaxKind::StringLiteralExpression);
    EXPECT_EQ(result.program.front().str, R"(a\nb)");
}

TEST(ExpressionParserTest, CharacterLiteralStripsQuotes)
{
    const ProgramResult result = Generate("'c'");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    ASSERT_EQ(result.program.size(), 1U);
    EXPECT_EQ(result.program.front().kind, SyntaxKind::CharacterLiteralExpression);
    EXPECT_EQ(result.program.front().str, "c");
}

TEST(ExpressionParserTest, PredefinedTypeKeepsKeyword)
{
    // A bare keyword such as `int` is not an expression in C#, so the type is taken from sizeof().
    const ProgramResult result = Generate("sizeof(int)");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    ASSERT_EQ(result.program.size(), 2U);
    EXPECT_EQ(result.program.front().kind, SyntaxKind::PredefinedType);
    EXPECT_EQ(result.program.front().str, "int");
}

// -----------------------------------------------------------------------------
// Binary expressions (binary_expression)
// -----------------------------------------------------------------------------

TEST(ExpressionParserTest, BinaryOperatorsMapToExpressionKinds)
{
    // Each operator is checked separately; operands are emitted first (post-order), then the operator.
    const std::list<std::pair<std::string_view, SyntaxKind>> cases = {
        {"a + b", SyntaxKind::AddExpression},
        {"a - b", SyntaxKind::SubtractExpression},
        {"a * b", SyntaxKind::MultiplyExpression},
        {"a / b", SyntaxKind::DivideExpression},
        {"a % b", SyntaxKind::ModuloExpression},
        {"a << b", SyntaxKind::LeftShiftExpression},
        {"a >> b", SyntaxKind::RightShiftExpression},
        {"a >>> b", SyntaxKind::UnsignedRightShiftExpression},
        {"a & b", SyntaxKind::BitwiseAndExpression},
        {"a | b", SyntaxKind::BitwiseOrExpression},
        {"a ^ b", SyntaxKind::ExclusiveOrExpression},
        {"a && b", SyntaxKind::LogicalAndExpression},
        {"a || b", SyntaxKind::LogicalOrExpression},
        {"a == b", SyntaxKind::EqualsExpression},
        {"a != b", SyntaxKind::NotEqualsExpression},
        {"a > b", SyntaxKind::GreaterThanExpression},
        {"a < b", SyntaxKind::LessThanExpression},
        {"a >= b", SyntaxKind::GreaterThanOrEqualExpression},
        {"a <= b", SyntaxKind::LessThanOrEqualExpression},
        {"a ?? b", SyntaxKind::CoalesceExpression},
    };

    for (const auto &[expression, kind] : cases)
    {
        const ProgramResult result = Generate(expression);
        ASSERT_EQ(result.hr, S_OK) << expression << ": " << result.output;
        EXPECT_EQ(KindsOf(result.program),
                  (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName, kind}))
            << expression;
    }
}

TEST(ExpressionParserTest, BinaryPrecedenceIsPostOrder)
{
    // a + b * c parses as a + (b * c), so the opcodes are emitted as: a, b, c, *, +.
    const ProgramResult result = Generate("a + b * c");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                     SyntaxKind::MultiplyExpression, SyntaxKind::AddExpression}));
}

TEST(ExpressionParserTest, BinaryOperatorsAssociateToTheLeft)
{
    // a - b - c parses as (a - b) - c, so the opcodes are emitted as: a, b, -, c, -.
    const ProgramResult result = Generate("a - b - c");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(
        KindsOf(result.program),
        (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName, SyntaxKind::SubtractExpression,
                               SyntaxKind::IdentifierName, SyntaxKind::SubtractExpression}));
}

TEST(ExpressionParserTest, CommentBetweenOperandsIsIgnored)
{
    const ProgramResult result = Generate("a /*c*/ + b");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program), (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                                              SyntaxKind::AddExpression}));
}

TEST(ExpressionParserTest, CommentsAroundExpressionAreIgnored)
{
    const std::list<std::string_view> expressions = {
        "/*c*/ a + b", "a + b /*c*/", "/*c*/ a + b /*c*/", "// c\na + b", "a + b // c", "a + b\n// c",
    };

    for (const std::string_view expression : expressions)
    {
        const ProgramResult result = Generate(expression);
        ASSERT_EQ(result.hr, S_OK) << expression << ": " << result.output;
        EXPECT_EQ(
            KindsOf(result.program),
            (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName, SyntaxKind::AddExpression}))
            << expression;
    }
}

TEST(ExpressionParserTest, ParenthesizedExpressionIsTransparent)
{
    const ProgramResult result = Generate("(a) * (b + c)");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                     SyntaxKind::AddExpression, SyntaxKind::MultiplyExpression}));
}

TEST(ExpressionParserTest, ParenthesizedNameBeforeOperatorIsNotACast)
{
    // As in C#, a name in parentheses is a binary operand when an operator follows it: `(a) - 1`
    // subtracts, and `(a) * b` multiplies, instead of casting the unary expression.
    const std::list<std::pair<std::string_view, std::list<SyntaxKind>>> cases = {
        {"(a) - 1", {SyntaxKind::IdentifierName, SyntaxKind::NumericLiteralExpression, SyntaxKind::SubtractExpression}},
        {"(a) + b", {SyntaxKind::IdentifierName, SyntaxKind::IdentifierName, SyntaxKind::AddExpression}},
        {"(a) * b", {SyntaxKind::IdentifierName, SyntaxKind::IdentifierName, SyntaxKind::MultiplyExpression}},
        {"(a) & b", {SyntaxKind::IdentifierName, SyntaxKind::IdentifierName, SyntaxKind::BitwiseAndExpression}},
        {"(a) ^ b", {SyntaxKind::IdentifierName, SyntaxKind::IdentifierName, SyntaxKind::ExclusiveOrExpression}},
    };

    for (const auto &[expression, expected] : cases)
    {
        const ProgramResult result = Generate(expression);
        ASSERT_EQ(result.hr, S_OK) << expression << ": " << result.output;
        EXPECT_EQ(KindsOf(result.program), expected) << expression;
    }
}

TEST(ExpressionParserTest, CoalesceAssociatesToTheRight)
{
    // a ?? b ?? c is a ?? (b ?? c), so the inner coalesce is emitted before the outer one.
    const ProgramResult result = Generate("a ?? b ?? c");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                     SyntaxKind::CoalesceExpression, SyntaxKind::CoalesceExpression}));
}

// -----------------------------------------------------------------------------
// Unary expressions (prefix_unary_expression, postfix_unary_expression)
// -----------------------------------------------------------------------------

TEST(ExpressionParserTest, PrefixUnaryOperatorsMapToExpressionKinds)
{
    const std::list<std::pair<std::string_view, SyntaxKind>> cases = {
        {"+x", SyntaxKind::UnaryPlusExpression},
        {"-x", SyntaxKind::UnaryMinusExpression},
        {"!x", SyntaxKind::LogicalNotExpression},
        {"~x", SyntaxKind::BitwiseNotExpression},
    };

    for (const auto &[expression, kind] : cases)
    {
        const ProgramResult result = Generate(expression);
        ASSERT_EQ(result.hr, S_OK) << expression << ": " << result.output;
        EXPECT_EQ(KindsOf(result.program), (std::list<SyntaxKind>{SyntaxKind::IdentifierName, kind})) << expression;
    }
}

TEST(ExpressionParserTest, NestedPrefixUnaryOperatorsEmitInnerFirst)
{
    // -!x parses as -(!x), so the opcodes are emitted as: x, !, -.
    const ProgramResult result = Generate("-!x");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::LogicalNotExpression,
                                     SyntaxKind::UnaryMinusExpression}));
}

TEST(ExpressionParserTest, UnaryBindsTighterThanBinary)
{
    // -a * b parses as (-a) * b, so the opcodes are emitted as: a, unary -, b, *.
    const ProgramResult result = Generate("-a * b");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::UnaryMinusExpression,
                                     SyntaxKind::IdentifierName, SyntaxKind::MultiplyExpression}));
}

TEST(ExpressionParserTest, PreIncrementAndDecrementAreNotImplemented)
{
    const ProgramResult inc = Generate("++x");
    EXPECT_EQ(inc.hr, E_NOTIMPL);
    EXPECT_EQ(inc.output, "Pre-increment expression not implemented.");

    const ProgramResult dec = Generate("--x");
    EXPECT_EQ(dec.hr, E_NOTIMPL);
    EXPECT_EQ(dec.output, "Pre-decrement expression not implemented.");
}

TEST(ExpressionParserTest, PostIncrementAndDecrementAreNotImplemented)
{
    const ProgramResult inc = Generate("x++");
    EXPECT_EQ(inc.hr, E_NOTIMPL);
    EXPECT_EQ(inc.output, "Post-increment expression not implemented.");

    const ProgramResult dec = Generate("x--");
    EXPECT_EQ(dec.hr, E_NOTIMPL);
    EXPECT_EQ(dec.output, "Post-decrement expression not implemented.");
}

TEST(ExpressionParserTest, DereferenceAndAddressOfAreRejected)
{
    // The grammar aliases address-of and pointer indirection to prefix_unary_expression, but the parser
    // has no SyntaxKind for `*` and `&`, so they are reported as unknown.
    const ProgramResult deref = Generate("*p");
    EXPECT_EQ(deref.hr, E_INVALIDARG);
    EXPECT_EQ(deref.output, "Unknown prefix unary expression: *p");

    const ProgramResult addr = Generate("&x");
    EXPECT_EQ(addr.hr, E_INVALIDARG);
    EXPECT_EQ(addr.output, "Unknown prefix unary expression: &x");
}

TEST(ExpressionParserTest, DereferenceAndAddressOfIncrementAreRejected)
{
    // Postfix and prefix increment bind tighter than `*` and `&`, so `*p++` is `*(p++)`, `*++p`
    // is `*(++p)` and `&a++` is `&(a++)`: the outer node is the unknown prefix operator.
    const std::list<std::pair<std::string_view, std::string_view>> cases = {
        {"*p++", "Unknown prefix unary expression: *p++"},
        {"*++p", "Unknown prefix unary expression: *++p"},
        {"&a++", "Unknown prefix unary expression: &a++"},
    };

    for (const auto &[expression, expected] : cases)
    {
        const ProgramResult result = Generate(expression);
        EXPECT_EQ(result.hr, E_INVALIDARG) << expression;
        EXPECT_EQ(result.output, expected) << expression;
        EXPECT_TRUE(result.program.empty()) << expression;
    }
}

TEST(ExpressionParserTest, DereferenceOfPointerCastOperandIsRejected)
{
    // `*(T*)p++` is `*((T*)(p++))` and `*(T*)p++->q` is `*((T*)(p++->q))`: the value of a pointer
    // cast may be a postfix expression or a cast or step expression, so the input parses and the
    // unknown `*` prefix operator is reported.
    const std::list<std::pair<std::string_view, std::string_view>> cases = {
        {"*(T*)p++", "Unknown prefix unary expression: *(T*)p++"},
        {"*(T*)p++->q", "Unknown prefix unary expression: *(T*)p++->q"},
        {"*(T*)++p", "Unknown prefix unary expression: *(T*)++p"},
    };

    for (const auto &[expression, expected] : cases)
    {
        const ProgramResult result = Generate(expression);
        EXPECT_EQ(result.hr, E_INVALIDARG) << expression;
        EXPECT_EQ(result.output, expected) << expression;
        EXPECT_TRUE(result.program.empty()) << expression;
    }
}

// -----------------------------------------------------------------------------
// Member access and invocation
// -----------------------------------------------------------------------------

TEST(ExpressionParserTest, SimpleMemberAccessEmitsOperandsThenAccess)
{
    const ProgramResult result = Generate("a.b");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program), (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                                              SyntaxKind::SimpleMemberAccessExpression}));
}

TEST(ExpressionParserTest, CommentsAroundMemberAccessAreIgnored)
{
    const ProgramResult result = Generate("a /*c*/ . /*c*/ b");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program), (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                                              SyntaxKind::SimpleMemberAccessExpression}));
}

TEST(ExpressionParserTest, PointerMemberAccessIsNotImplemented)
{
    const ProgramResult result = Generate("a->b");
    EXPECT_EQ(result.hr, E_NOTIMPL);
    EXPECT_EQ(result.output, "Pointer member access expression not implemented.");
}

TEST(ExpressionParserTest, QualifiedNameInTypeContextEmitsBothParts)
{
    // In expression context `System.Int32` is a member access, so the qualified name is taken from a type.
    const ProgramResult result = Generate("sizeof(System.Int32)");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName, SyntaxKind::QualifiedName,
                                     SyntaxKind::SizeOfExpression}));
}

TEST(ExpressionParserTest, DottedNameInExpressionIsMemberAccess)
{
    const ProgramResult result = Generate("System.Int32");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program), (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                                              SyntaxKind::SimpleMemberAccessExpression}));
}

TEST(ExpressionParserTest, AliasQualifiedNameIsNotImplemented)
{
    const ProgramResult result = Generate("global::System.String");
    EXPECT_EQ(result.hr, E_NOTIMPL);
    EXPECT_EQ(result.output, "Alias qualified name not implemented.");
}

TEST(ExpressionParserTest, InvocationEmitsFunctionThenArguments)
{
    const ProgramResult result = Generate("Foo(x, y)");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                     SyntaxKind::InvocationExpression}));
    EXPECT_EQ(result.program.back().count, 2U);
}

TEST(ExpressionParserTest, InvocationOnMemberCountsOnlyArguments)
{
    const ProgramResult result = Generate("a.b(c)");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                     SyntaxKind::SimpleMemberAccessExpression, SyntaxKind::IdentifierName,
                                     SyntaxKind::InvocationExpression}));
    EXPECT_EQ(result.program.back().count, 1U);
}

TEST(ExpressionParserTest, CommentsInInvocationAreIgnored)
{
    const ProgramResult result = Generate("Foo(/*c*/ x /*c*/, /*c*/ y /*c*/)");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                     SyntaxKind::InvocationExpression}));
    EXPECT_EQ(result.program.back().count, 2U);
}

TEST(ExpressionParserTest, GenericMemberInvocationEmitsTypeArgumentAndArguments)
{
    const ProgramResult result = Generate("a.M<int>(x)");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::PredefinedType, SyntaxKind::GenericName,
                                     SyntaxKind::SimpleMemberAccessExpression, SyntaxKind::IdentifierName,
                                     SyntaxKind::InvocationExpression}));
    EXPECT_EQ(result.program.back().count, 1U);
}

TEST(ExpressionParserTest, NamedArgumentIsNotImplemented)
{
    // `async` and `await` are keywords elsewhere, but names before the `:` of an argument.
    for (const std::string_view expression : {"Foo(x: 1)", "Foo(async: 1)", "Foo(await: 1)"})
    {
        const ProgramResult result = Generate(expression);
        EXPECT_EQ(result.hr, E_NOTIMPL) << expression;
        EXPECT_EQ(result.output, "Named argument (x: value) not implemented.") << expression;
        EXPECT_TRUE(result.program.empty()) << expression;
    }
}

TEST(ExpressionParserTest, RefOutAndInArgumentsAreNotImplemented)
{
    // A comment before the modifier must not hide the modifier token.
    for (const std::string_view expression : {"M(ref x)", "M(out x)", "M(in x)", "M(/*c*/ ref x)"})
    {
        const ProgramResult result = Generate(expression);
        EXPECT_EQ(result.hr, E_NOTIMPL) << expression;
        EXPECT_EQ(result.output, "ref/out/in modifiers not implemented.") << expression;
        EXPECT_TRUE(result.program.empty()) << expression;
    }
}

// -----------------------------------------------------------------------------
// Element access and conditional access
// -----------------------------------------------------------------------------

TEST(ExpressionParserTest, ElementAccessEmitsIndexesAndCount)
{
    const ProgramResult result = Generate("arr[1, 2]");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::NumericLiteralExpression,
                                     SyntaxKind::NumericLiteralExpression, SyntaxKind::ElementAccessExpression}));
    EXPECT_EQ(result.program.back().count, 2U);
}

TEST(ExpressionParserTest, ParenthesizedExpressionElementAccessIsNotACast)
{
    // `(a)[0]` indexes the parenthesized expression; it is not a cast of an element binding.
    const ProgramResult result = Generate("(a)[0]");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::NumericLiteralExpression,
                                     SyntaxKind::ElementAccessExpression}));
}

TEST(ExpressionParserTest, ConditionalAccessWithIndexKeepsEveryIndex)
{
    const ProgramResult result = Generate("a?[1, 2]");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::NumericLiteralExpression,
                                     SyntaxKind::NumericLiteralExpression, SyntaxKind::ElementBindingExpression}));
    EXPECT_EQ(result.program.back().count, 2U);
}

TEST(ExpressionParserTest, ConditionalAccessWithMemberEmitsBinding)
{
    const ProgramResult result = Generate("a?.b");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program), (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                                              SyntaxKind::MemberBindingExpression}));
}

TEST(ExpressionParserTest, ConditionalAccessAfterMemberChainEmitsEachBinding)
{
    const ProgramResult result = Generate("a?.b?[1]");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                     SyntaxKind::MemberBindingExpression, SyntaxKind::NumericLiteralExpression,
                                     SyntaxKind::ElementBindingExpression}));
}

TEST(ExpressionParserTest, ConditionalAccessInvocationEmitsBindingThenInvocation)
{
    const ProgramResult result = Generate("a?.M(1)");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                     SyntaxKind::MemberBindingExpression, SyntaxKind::NumericLiteralExpression,
                                     SyntaxKind::InvocationExpression}));
    EXPECT_EQ(result.program.back().count, 1U);
}

TEST(ExpressionParserTest, ConditionalExpressionIsNotImplemented)
{
    const ProgramResult result = Generate("x ? 1 : 2");
    EXPECT_EQ(result.hr, E_NOTIMPL);
    EXPECT_EQ(result.output, "Conditional expression not implemented.");
}

// -----------------------------------------------------------------------------
// Object creation, sizeof and type-based expressions
// -----------------------------------------------------------------------------

TEST(ExpressionParserTest, ObjectCreationEmitsTypeThenArguments)
{
    const ProgramResult result = Generate("new Foo(1, 2)");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::NumericLiteralExpression,
                                     SyntaxKind::NumericLiteralExpression, SyntaxKind::ObjectCreationExpression}));
    EXPECT_EQ(result.program.back().count, 2U);
}

TEST(ExpressionParserTest, ObjectCreationWithoutArgumentsHasZeroCount)
{
    const ProgramResult result = Generate("new Foo()");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::ObjectCreationExpression}));
    EXPECT_EQ(result.program.back().count, 0U);
}

TEST(ExpressionParserTest, ObjectCreationWithGenericTypeEmitsTypeArguments)
{
    const ProgramResult result = Generate("new List<int>(1)");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::PredefinedType, SyntaxKind::GenericName,
                                     SyntaxKind::NumericLiteralExpression, SyntaxKind::ObjectCreationExpression}));
    EXPECT_EQ(result.program.back().count, 1U);
}

TEST(ExpressionParserTest, ObjectInitializerIsRejectedWithClearError)
{
    constexpr std::string_view expected =
        "Object/collection initializers are not implemented (only plain constructor calls, "
        "e.g. `new Foo(1, 2)`).";

    for (const std::string_view expression : {"new Foo { X = 1 }", "new Foo(1) { X = 1 }"})
    {
        const ProgramResult result = Generate(expression);
        EXPECT_EQ(result.hr, E_NOTIMPL) << expression;
        EXPECT_EQ(result.output, expected) << expression;
        EXPECT_TRUE(result.program.empty()) << expression;
    }
}

TEST(ExpressionParserTest, SizeOfEmitsTypeThenOperator)
{
    const ProgramResult result = Generate("sizeof(int)");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::PredefinedType, SyntaxKind::SizeOfExpression}));
}

TEST(ExpressionParserTest, GenericNameEmitsTypeArgumentsThenName)
{
    const ProgramResult result = Generate("List<int>");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    ASSERT_EQ(result.program.size(), 2U);
    EXPECT_EQ(result.program.front().kind, SyntaxKind::PredefinedType);
    EXPECT_EQ(result.program.back().kind, SyntaxKind::GenericName);
    EXPECT_EQ(result.program.back().str, "List");
    EXPECT_EQ(result.program.back().count, 1U);
}

TEST(ExpressionParserTest, GenericNameWithMultipleTypeArgumentsEmitsEachArgument)
{
    const ProgramResult result = Generate("Dictionary<int, string>");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::PredefinedType, SyntaxKind::PredefinedType, SyntaxKind::GenericName}));
    EXPECT_EQ(result.program.back().str, "Dictionary");
    EXPECT_EQ(result.program.back().count, 2U);
}

TEST(ExpressionParserTest, TypeOfIsNotImplemented)
{
    const ProgramResult result = Generate("typeof(int)");
    EXPECT_EQ(result.hr, E_NOTIMPL);
    EXPECT_EQ(result.output, "'typeof' expression not implemented.");
    EXPECT_TRUE(result.program.empty());
}

TEST(ExpressionParserTest, CastAsAndIsAreNotImplemented)
{
    const ProgramResult castResult = Generate("(int)x");
    EXPECT_EQ(castResult.hr, E_NOTIMPL);
    EXPECT_EQ(castResult.output, "Cast expression not implemented.");
    EXPECT_TRUE(castResult.program.empty());

    const ProgramResult asResult = Generate("a as B");
    EXPECT_EQ(asResult.hr, E_NOTIMPL);
    EXPECT_EQ(asResult.output, "'as' expression not implemented.");
    EXPECT_TRUE(asResult.program.empty());

    const ProgramResult isResult = Generate("a is B");
    EXPECT_EQ(isResult.hr, E_NOTIMPL);
    EXPECT_EQ(isResult.output, "'is' expression not implemented.");
    EXPECT_TRUE(isResult.program.empty());
}

TEST(ExpressionParserTest, ParenthesizedTypeBeforeOperatorIsStillACast)
{
    // A predefined type cannot be an expression, so `(int) - 1` stays a cast of the unary expression.
    const ProgramResult result = Generate("(int) - 1");
    EXPECT_EQ(result.hr, E_NOTIMPL);
    EXPECT_EQ(result.output, "Cast expression not implemented.");
    EXPECT_TRUE(result.program.empty());
}

TEST(ExpressionParserTest, GenericTypeInParenthesesBeforeIndexIsACast)
{
    // As in C#, `(A<B>)[0]` is a cast, not an element access of the parenthesized generic name.
    const ProgramResult result = Generate("(A<B>)[0]");
    EXPECT_EQ(result.hr, E_NOTIMPL);
    EXPECT_EQ(result.output, "Cast expression not implemented.");
    EXPECT_TRUE(result.program.empty());
}

TEST(ExpressionParserTest, GenericTypeInParenthesesBeforeOperatorIsNotACast)
{
    // `(A<B>) - 1` subtracts: the generic name is an expression operand, not a cast type.
    const ProgramResult result = Generate("(A<B>) - 1");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::GenericName,
                                     SyntaxKind::NumericLiteralExpression, SyntaxKind::SubtractExpression}));
}

TEST(ExpressionParserTest, CheckedAndUncheckedAreNotImplemented)
{
    for (const std::string_view expression : {"checked(a)", "unchecked(a)"})
    {
        const ProgramResult result = Generate(expression);
        EXPECT_EQ(result.hr, E_NOTIMPL) << expression;
        EXPECT_EQ(result.output, "Checked and Unchecked expressions not implemented.") << expression;
        EXPECT_TRUE(result.program.empty()) << expression;
    }
}

TEST(ExpressionParserTest, CheckedAndUncheckedAreAssignmentTargets)
{
    // `unchecked(x) = v` assigns to the checked expression, so the outer node is an assignment.
    for (const std::string_view expression : {"checked(a) = 1", "unchecked(a) = 1"})
    {
        const ProgramResult result = Generate(expression);
        EXPECT_EQ(result.hr, E_NOTIMPL) << expression;
        EXPECT_EQ(result.output, "Assignment expressions not implemented.") << expression;
        EXPECT_TRUE(result.program.empty()) << expression;
    }
}

TEST(ExpressionParserTest, LambdaAndQueryAreNotImplemented)
{
    for (const std::string_view expression : {"x => x", "() => 1", "(ref @class) => 1", "(out x, @ref) => 1",
                                              // A non-ASCII space between the modifier and the name: the scanner
                                              // matches the grammar extras, independent of the process locale.
                                              "(ref\xC2\xA0x) => 1"})
    {
        const ProgramResult result = Generate(expression);
        EXPECT_EQ(result.hr, E_NOTIMPL) << expression;
        EXPECT_EQ(result.output, "Lambda expressions not implemented.") << expression;
        EXPECT_TRUE(result.program.empty()) << expression;
    }

    // `_` is a discard in patterns, but an ordinary range variable name in a query.
    for (const std::string_view expression : {"from x in y select x", "from _ in y select y"})
    {
        const ProgramResult result = Generate(expression);
        EXPECT_EQ(result.hr, E_NOTIMPL) << expression;
        EXPECT_EQ(result.output, "LINQ query expression not implemented.") << expression;
        EXPECT_TRUE(result.program.empty()) << expression;
    }
}

TEST(ExpressionParserTest, AssignmentIsNotImplemented)
{
    for (const std::string_view expression : {"a = 1", "a += 1", "a <<= 1", "a >>>= 1"})
    {
        const ProgramResult result = Generate(expression);
        EXPECT_EQ(result.hr, E_NOTIMPL) << expression;
        EXPECT_EQ(result.output, "Assignment expressions not implemented.") << expression;
        EXPECT_TRUE(result.program.empty()) << expression;
    }
}

// -----------------------------------------------------------------------------
// Input handling and error paths
// -----------------------------------------------------------------------------

TEST(ExpressionParserTest, EmptyAndWhitespaceOnlyInputIsRejected)
{
    for (const std::string_view expression : {"", "   ", "\t \n"})
    {
        const ProgramResult result = Generate(expression);
        EXPECT_EQ(result.hr, E_INVALIDARG) << "[" << expression << "]";
        EXPECT_EQ(result.output, "Expression is empty.") << "[" << expression << "]";
        EXPECT_TRUE(result.program.empty()) << "[" << expression << "]";
    }
}

TEST(ExpressionParserTest, LeadingAndTrailingWhitespaceIsIgnored)
{
    const ProgramResult result = Generate("  a + b  ");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program), (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                                              SyntaxKind::AddExpression}));
}

TEST(ExpressionParserTest, MalformedExpressionIsRejected)
{
    for (const std::string_view expression : {"a b", "a +", "a, b", "a; b", "(a", "a)", "Foo(,)"})
    {
        const ProgramResult result = Generate(expression);
        EXPECT_EQ(result.hr, E_INVALIDARG) << expression;
        EXPECT_EQ(result.output, "Expression has malformed or incomplete syntax.") << expression;
        EXPECT_TRUE(result.program.empty()) << expression;
    }
}

TEST(ExpressionParserTest, UnsupportedNodeTypeIsRejected)
{
    const std::list<std::pair<std::string_view, std::string_view>> cases = {
        {R"($"x")", "interpolated_string_expression"},
        {R"($"{b://c}")", "interpolated_string_expression"},
        {R"($"{b:}")", "interpolated_string_expression"},
        {R"("""raw""")", "raw_string_literal"},
        {"await x", "await_expression"},
    };

    for (const auto &[expression, nodeType] : cases)
    {
        const ProgramResult result = Generate(expression);
        const std::string expectedOutput =
            "Failed to parse node type: '" + std::string(nodeType) + "' expression: '" + std::string(expression) + "'";
        EXPECT_EQ(result.hr, E_INVALIDARG) << expression;
        EXPECT_EQ(result.output, expectedOutput) << expression;
        EXPECT_TRUE(result.program.empty()) << expression;
    }
}

TEST(ExpressionParserTest, FailedGenerationLeavesNoOpcodes)
{
    // A handler that fails midway must not leave partial opcodes behind.
    const ProgramResult result = Generate("a + ++b");
    EXPECT_EQ(result.hr, E_NOTIMPL);
    EXPECT_EQ(result.output, "Pre-increment expression not implemented.");
    EXPECT_TRUE(result.program.empty());
}

} // unnamed namespace
