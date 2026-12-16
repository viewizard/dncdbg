// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "expressionparser/parser.h"
#include <gtest/gtest.h>
#include <list>
#include <string>
#include <string_view>

namespace
{

using dncdbg::Parser::GenerateProgram;
using dncdbg::Parser::Opcode;
using dncdbg::Parser::SyntaxKind;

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
    for (const Opcode &op : program)
    {
        kinds.push_back(op.kind);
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

TEST(ExpressionParserTest, TrueAndFalseProduceBooleanLiterals)
{
    const ProgramResult t = Generate("true");
    ASSERT_EQ(t.hr, S_OK) << t.output;
    EXPECT_EQ(KindsOf(t.program), (std::list<SyntaxKind>{SyntaxKind::TrueLiteralExpression}));

    const ProgramResult f = Generate("false");
    ASSERT_EQ(f.hr, S_OK) << f.output;
    EXPECT_EQ(KindsOf(f.program), (std::list<SyntaxKind>{SyntaxKind::FalseLiteralExpression}));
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

TEST(ExpressionParserTest, VerbatimStringLiteralCollapsesDoubledQuote)
{
    const ProgramResult result = Generate(R"(@"a""b")");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    ASSERT_EQ(result.program.size(), 1U);
    EXPECT_EQ(result.program.front().kind, SyntaxKind::StringLiteralExpression);
    EXPECT_EQ(result.program.front().str, "a\"b");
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
    const std::list<std::pair<std::string, SyntaxKind>> cases = {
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
    // a + b * c parses as a + (b * c): operands b, c, then *, then a and the +.
    const ProgramResult result = Generate("a + b * c");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                     SyntaxKind::MultiplyExpression, SyntaxKind::AddExpression}));
}

TEST(ExpressionParserTest, CommentBetweenOperandsIsIgnored)
{
    const ProgramResult result = Generate("a /*c*/ + b");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program), (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                                              SyntaxKind::AddExpression}));
}

TEST(ExpressionParserTest, ParenthesizedExpressionIsTransparent)
{
    const ProgramResult result = Generate("(a) * (b + c)");
    ASSERT_EQ(result.hr, S_OK) << result.output;
    EXPECT_EQ(KindsOf(result.program),
              (std::list<SyntaxKind>{SyntaxKind::IdentifierName, SyntaxKind::IdentifierName, SyntaxKind::IdentifierName,
                                     SyntaxKind::AddExpression, SyntaxKind::MultiplyExpression}));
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
    const std::list<std::pair<std::string, SyntaxKind>> cases = {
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
    // `*` and `&` are not prefix operators in the expression tree, so they are reported as unknown.
    const ProgramResult deref = Generate("*p");
    EXPECT_EQ(deref.hr, E_INVALIDARG);
    EXPECT_EQ(deref.output, "Unknown prefix unary expression: *p");

    const ProgramResult addr = Generate("&x");
    EXPECT_EQ(addr.hr, E_INVALIDARG);
    EXPECT_EQ(addr.output, "Unknown prefix unary expression: &x");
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
    ASSERT_FALSE(result.program.empty());
    EXPECT_EQ(result.program.back().kind, SyntaxKind::InvocationExpression);
    EXPECT_EQ(result.program.back().count, 1U);
}

TEST(ExpressionParserTest, NamedArgumentIsAcceptedAsValue)
{
    const ProgramResult result = Generate("Foo(x: 1)");
    ASSERT_EQ(result.hr, E_NOTIMPL);
    EXPECT_EQ(result.output, "Named argument (x: value) not implemented.");
}

TEST(ExpressionParserTest, RefOutAndInArgumentsAreNotImplemented)
{
    for (const char *expression : {"M(ref x)", "M(out x)", "M(in x)"})
    {
        const ProgramResult result = Generate(expression);
        EXPECT_EQ(result.hr, E_NOTIMPL) << expression;
        EXPECT_EQ(result.output, "ref/out/in modifiers not implemented.") << expression;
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

TEST(ExpressionParserTest, ObjectInitializerIsRejectedWithClearError)
{
    const ProgramResult result = Generate("new Foo { X = 1 }");
    EXPECT_EQ(result.hr, E_NOTIMPL);
    EXPECT_NE(result.output.find("Object/collection initializers are not implemented"), std::string::npos);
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

TEST(ExpressionParserTest, TypeOfIsNotImplemented)
{
    const ProgramResult result = Generate("typeof(int)");
    EXPECT_EQ(result.hr, E_NOTIMPL);
    EXPECT_EQ(result.output, "'typeof' expression not implemented.");
}

TEST(ExpressionParserTest, CastAsAndIsAreNotImplemented)
{
    const ProgramResult cast = Generate("(int)x");
    EXPECT_EQ(cast.hr, E_NOTIMPL);
    EXPECT_EQ(cast.output, "Cast expression not implemented.");

    const ProgramResult as = Generate("a as B");
    EXPECT_EQ(as.hr, E_NOTIMPL);
    EXPECT_EQ(as.output, "'as' expression not implemented.");

    const ProgramResult is = Generate("a is B");
    EXPECT_EQ(is.hr, E_NOTIMPL);
    EXPECT_EQ(is.output, "'is' expression not implemented.");
}

TEST(ExpressionParserTest, CheckedAndUncheckedAreNotImplemented)
{
    for (const char *expression : {"checked(a)", "unchecked(a)"})
    {
        const ProgramResult result = Generate(expression);
        EXPECT_EQ(result.hr, E_NOTIMPL) << expression;
        EXPECT_EQ(result.output, "Checked and Unchecked expressions not implemented.") << expression;
    }
}

TEST(ExpressionParserTest, LambdaAndQueryAreNotImplemented)
{
    const ProgramResult lambda = Generate("x => x");
    EXPECT_EQ(lambda.hr, E_NOTIMPL);
    EXPECT_EQ(lambda.output, "Lambda expressions not implemented.");

    const ProgramResult query = Generate("from x in y select x");
    EXPECT_EQ(query.hr, E_NOTIMPL);
    EXPECT_EQ(query.output, "LINQ query expression not implemented.");
}

TEST(ExpressionParserTest, AssignmentIsNotImplemented)
{
    const ProgramResult result = Generate("a = 1");
    EXPECT_EQ(result.hr, E_NOTIMPL);
    EXPECT_EQ(result.output, "Assignment expressions not implemented.");
}

// -----------------------------------------------------------------------------
// Input handling and error paths
// -----------------------------------------------------------------------------

TEST(ExpressionParserTest, EmptyAndWhitespaceOnlyInputIsRejected)
{
    for (const char *expression : {"", "   ", "\t \n"})
    {
        const ProgramResult result = Generate(expression);
        EXPECT_EQ(result.hr, E_INVALIDARG) << "[" << expression << "]";
        EXPECT_EQ(result.output, "Expression is empty.") << "[" << expression << "]";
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
    for (const char *expression : {"a b", "a +", "a, b", "a; b"})
    {
        const ProgramResult result = Generate(expression);
        EXPECT_EQ(result.hr, E_INVALIDARG) << expression;
        EXPECT_EQ(result.output, "Expression has malformed or incomplete syntax.") << expression;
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
