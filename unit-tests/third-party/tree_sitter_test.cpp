// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The tests cover the Tree-sitter runtime API used by the expression parser: the C# language
// metadata, parser lifecycle, trees, nodes and field access, tree cursors and queries. The grammar
// content checks are in tree_sitter_c_sharp_test.cpp, and the shared helpers are in tree_sitter_test_util.h.

#include "unit-tests/third-party/tree_sitter_test_util.h"
#include <gtest/gtest.h>

namespace
{

using TreeSitterTestUtil::ChildByFieldName;
using TreeSitterTestUtil::FindDescendant;
using TreeSitterTestUtil::MakeCSharpParser;
using TreeSitterTestUtil::NodeType;
using TreeSitterTestUtil::ParserHandle;
using TreeSitterTestUtil::ParseSource;
using TreeSitterTestUtil::QueryCursorHandle;
using TreeSitterTestUtil::QueryHandle;
using TreeSitterTestUtil::Root;
using TreeSitterTestUtil::TreeCursorHandle;
using TreeSitterTestUtil::TreeHandle;

// -----------------------------------------------------------------------------
// Language
// -----------------------------------------------------------------------------

TEST(TreeSitterLanguageTest, CSharpLanguageIsNotNull)
{
    EXPECT_NE(tree_sitter_c_sharp(), nullptr);
}

TEST(TreeSitterLanguageTest, LanguageIsSupportedByRuntime)
{
    const TSLanguage *const pLanguage = tree_sitter_c_sharp();
    ASSERT_NE(pLanguage, nullptr);

    const uint32_t abiVersion = ts_language_abi_version(pLanguage);
    EXPECT_GE(abiVersion, static_cast<uint32_t>(TREE_SITTER_MIN_COMPATIBLE_LANGUAGE_VERSION));
    EXPECT_LE(abiVersion, static_cast<uint32_t>(TREE_SITTER_LANGUAGE_VERSION));
    EXPECT_TRUE(ts_language_is_parseable(pLanguage));
}

TEST(TreeSitterLanguageTest, LanguageHasSymbolsAndStates)
{
    const TSLanguage *const pLanguage = tree_sitter_c_sharp();
    ASSERT_NE(pLanguage, nullptr);

    EXPECT_GT(ts_language_symbol_count(pLanguage), 0U);
    EXPECT_GT(ts_language_state_count(pLanguage), 0U);
}

TEST(TreeSitterLanguageTest, KnownSymbolNameResolvesToId)
{
    const TSLanguage *const pLanguage = tree_sitter_c_sharp();
    ASSERT_NE(pLanguage, nullptr);
    constexpr std::string_view name = "binary_expression";

    const TSSymbol symbol =
        ts_language_symbol_for_name(pLanguage, name.data(), static_cast<uint32_t>(name.size()), true);
    ASSERT_NE(symbol, 0U);
    EXPECT_EQ(std::string_view(ts_language_symbol_name(pLanguage, symbol)), name);
    EXPECT_EQ(ts_language_symbol_type(pLanguage, symbol), TSSymbolTypeRegular);
}

TEST(TreeSitterLanguageTest, UnknownSymbolNameIsNotFound)
{
    const TSLanguage *const pLanguage = tree_sitter_c_sharp();
    ASSERT_NE(pLanguage, nullptr);
    constexpr std::string_view name = "no_such_node_type";

    EXPECT_EQ(ts_language_symbol_for_name(pLanguage, name.data(), static_cast<uint32_t>(name.size()), true), 0U);
}

TEST(TreeSitterLanguageTest, SymbolLookupHonorsNamedFlag)
{
    const TSLanguage *const pLanguage = tree_sitter_c_sharp();
    ASSERT_NE(pLanguage, nullptr);
    constexpr std::string_view token = "+";

    // The "+" operator is an anonymous token, so it must not be found by a named lookup.
    EXPECT_NE(ts_language_symbol_for_name(pLanguage, token.data(), static_cast<uint32_t>(token.size()), false), 0U);
    EXPECT_EQ(ts_language_symbol_for_name(pLanguage, token.data(), static_cast<uint32_t>(token.size()), true), 0U);
}

TEST(TreeSitterLanguageTest, KnownFieldNameResolvesToId)
{
    const TSLanguage *const pLanguage = tree_sitter_c_sharp();
    ASSERT_NE(pLanguage, nullptr);
    constexpr std::string_view name = "operator";

    const TSFieldId field = ts_language_field_id_for_name(pLanguage, name.data(), static_cast<uint32_t>(name.size()));
    ASSERT_NE(field, 0U);
    EXPECT_EQ(std::string_view(ts_language_field_name_for_id(pLanguage, field)), name);
}

TEST(TreeSitterLanguageTest, UnknownFieldNameIsNotFound)
{
    const TSLanguage *const pLanguage = tree_sitter_c_sharp();
    ASSERT_NE(pLanguage, nullptr);
    constexpr std::string_view name = "no_such_field";

    EXPECT_EQ(ts_language_field_id_for_name(pLanguage, name.data(), static_cast<uint32_t>(name.size())), 0U);
}

// -----------------------------------------------------------------------------
// Parser and tree
// -----------------------------------------------------------------------------

TEST(TreeSitterParserTest, NewParserHasNoLanguage)
{
    const ParserHandle parser(ts_parser_new());
    ASSERT_NE(parser.Get(), nullptr);
    EXPECT_EQ(ts_parser_language(parser.Get()), nullptr);
}

TEST(TreeSitterParserTest, SetLanguageAssignsLanguage)
{
    const ParserHandle parser(ts_parser_new());
    ASSERT_NE(parser.Get(), nullptr);

    EXPECT_TRUE(ts_parser_set_language(parser.Get(), tree_sitter_c_sharp()));
    EXPECT_EQ(ts_parser_language(parser.Get()), tree_sitter_c_sharp());
}

TEST(TreeSitterParserTest, ClearingLanguageRemovesIt)
{
    const ParserHandle parser = MakeCSharpParser();
    ASSERT_NE(parser.Get(), nullptr);
    ASSERT_EQ(ts_parser_language(parser.Get()), tree_sitter_c_sharp());

    EXPECT_TRUE(ts_parser_set_language(parser.Get(), nullptr));
    EXPECT_EQ(ts_parser_language(parser.Get()), nullptr);
}

TEST(TreeSitterParserTest, ValidSourceProducesTreeWithoutErrors)
{
    const ParserHandle parser = MakeCSharpParser();

    const TreeHandle tree = ParseSource(parser.Get(), "class W{void M(){_ = a + b;}}");
    ASSERT_NE(tree.Get(), nullptr);

    const TSNode root = Root(tree);
    EXPECT_EQ(NodeType(root), "compilation_unit");
    EXPECT_FALSE(ts_node_has_error(root));
    EXPECT_EQ(ts_tree_language(tree.Get()), tree_sitter_c_sharp());
}

TEST(TreeSitterParserTest, MalformedSourceProducesError)
{
    const ParserHandle parser = MakeCSharpParser();

    const TreeHandle tree = ParseSource(parser.Get(), "class W{void M(){_ = a + ;}}");
    ASSERT_NE(tree.Get(), nullptr);
    EXPECT_TRUE(ts_node_has_error(Root(tree)));
}

TEST(TreeSitterParserTest, MissingTokenProducesError)
{
    // The parser recovers from the missing identifier with a missing node, but the error flag is still set.
    const ParserHandle parser = MakeCSharpParser();

    const TreeHandle tree = ParseSource(parser.Get(), "class W{void M(){_ = ;}}");
    ASSERT_NE(tree.Get(), nullptr);
    EXPECT_TRUE(ts_node_has_error(Root(tree)));
}

TEST(TreeSitterParserTest, ParserWithoutLanguageDoesNotParse)
{
    const ParserHandle parser(ts_parser_new());
    ASSERT_NE(parser.Get(), nullptr);

    const TreeHandle tree = ParseSource(parser.Get(), "class W{}");
    EXPECT_EQ(tree.Get(), nullptr);
}

TEST(TreeSitterParserTest, ReusingParserForAnotherSourceWorks)
{
    const ParserHandle parser = MakeCSharpParser();

    const TreeHandle first = ParseSource(parser.Get(), "class A{void M(){_ = 1;}}");
    const TreeHandle second = ParseSource(parser.Get(), "class B{void M(){_ = 2;}}");
    ASSERT_NE(first.Get(), nullptr);
    ASSERT_NE(second.Get(), nullptr);
    EXPECT_FALSE(ts_node_has_error(Root(first)));
    EXPECT_FALSE(ts_node_has_error(Root(second)));
}

TEST(TreeSitterParserTest, ParseAfterResetCoversNewSource)
{
    const ParserHandle parser = MakeCSharpParser();

    const TreeHandle first = ParseSource(parser.Get(), "class A{void M(){_ = 1;}}");
    ASSERT_NE(first.Get(), nullptr);
    ts_parser_reset(parser.Get());

    constexpr std::string_view second = "class B{void M(){_ = 2;}}";
    const TreeHandle tree = ParseSource(parser.Get(), second);
    ASSERT_NE(tree.Get(), nullptr);
    EXPECT_EQ(ts_node_end_byte(Root(tree)), static_cast<uint32_t>(second.size()));
}

TEST(TreeSitterTreeTest, RootSpansWholeSource)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = a;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);
    const TSNode root = Root(tree);

    EXPECT_EQ(ts_node_start_byte(root), 0U);
    EXPECT_EQ(ts_node_end_byte(root), static_cast<uint32_t>(source.size()));
    EXPECT_TRUE(ts_node_is_named(root));
}

// -----------------------------------------------------------------------------
// Node
// -----------------------------------------------------------------------------

TEST(TreeSitterNodeTest, DescendantForByteRangeFindsIdentifier)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = abc;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    const auto start = static_cast<uint32_t>(source.find("abc"));
    const TSNode node = ts_node_descendant_for_byte_range(Root(tree), start, start + 3U);
    ASSERT_FALSE(ts_node_is_null(node));
    EXPECT_EQ(NodeType(node), "identifier");
    EXPECT_EQ(ts_node_start_byte(node), start);
    EXPECT_EQ(ts_node_end_byte(node), start + 3U);
    EXPECT_TRUE(ts_node_is_named(node));
}

TEST(TreeSitterNodeTest, ChildByFieldNameReturnsTheOperator)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = a + b;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    const TSNode binary = FindDescendant(Root(tree), source, "a + b");
    ASSERT_EQ(NodeType(binary), "binary_expression");

    const TSNode op = ChildByFieldName(binary, "operator");
    ASSERT_FALSE(ts_node_is_null(op));
    EXPECT_EQ(NodeType(op), "+");
    EXPECT_FALSE(ts_node_is_named(op));
}

TEST(TreeSitterNodeTest, BinaryExpressionFieldsExposeOperands)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = a + b;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    const TSNode binary = FindDescendant(Root(tree), source, "a + b");
    ASSERT_EQ(NodeType(binary), "binary_expression");

    const TSNode left = ChildByFieldName(binary, "left");
    const TSNode right = ChildByFieldName(binary, "right");
    ASSERT_FALSE(ts_node_is_null(left));
    ASSERT_FALSE(ts_node_is_null(right));
    EXPECT_EQ(NodeType(left), "identifier");
    EXPECT_EQ(NodeType(right), "identifier");
    EXPECT_TRUE(ts_node_eq(left, ts_node_named_child(binary, 0)));
    EXPECT_TRUE(ts_node_eq(right, ts_node_named_child(binary, 1)));
    EXPECT_LT(ts_node_start_byte(left), ts_node_start_byte(right));
}

TEST(TreeSitterNodeTest, MissingFieldNameReturnsNullNode)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = a + b;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);
    const TSNode binary = FindDescendant(Root(tree), source, "a + b");
    ASSERT_EQ(NodeType(binary), "binary_expression");

    EXPECT_TRUE(ts_node_is_null(ChildByFieldName(binary, "no_such_field")));
}

TEST(TreeSitterNodeTest, CommentIsReportedAsExtraChildBetweenOperands)
{
    const ParserHandle parser = MakeCSharpParser();

    // Comments are extras, so the comment is a child between the left operand and the operator.
    constexpr std::string_view source = "class W{void M(){_ = a /*c*/ + b;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    const TSNode binary = FindDescendant(Root(tree), source, "a /*c*/ + b");
    ASSERT_EQ(NodeType(binary), "binary_expression");
    ASSERT_EQ(ts_node_child_count(binary), 4U);

    const TSNode comment = ts_node_child(binary, 1);
    ASSERT_FALSE(ts_node_is_null(comment));
    EXPECT_EQ(NodeType(comment), "comment");
    EXPECT_TRUE(ts_node_is_extra(comment));

    // Field lookup skips extras, so the operator is still found even though the comment shifted it.
    const TSNode op = ChildByFieldName(binary, "operator");
    ASSERT_FALSE(ts_node_is_null(op));
    EXPECT_EQ(NodeType(op), "+");
    EXPECT_TRUE(ts_node_eq(ts_node_child(binary, 2), op));
}

TEST(TreeSitterNodeTest, NamedAndAnonymousChildrenAreDistinguished)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = a + b;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);
    const TSNode binary = FindDescendant(Root(tree), source, "a + b");
    ASSERT_EQ(NodeType(binary), "binary_expression");

    EXPECT_EQ(ts_node_named_child_count(binary), 2U);
    EXPECT_EQ(ts_node_child_count(binary), 3U);
    EXPECT_TRUE(ts_node_is_named(ts_node_named_child(binary, 0)));
    EXPECT_TRUE(ts_node_is_named(ts_node_named_child(binary, 1)));

    const TSNode op = ts_node_child(binary, 1);
    EXPECT_EQ(NodeType(op), "+");
    EXPECT_FALSE(ts_node_is_named(op));
}

TEST(TreeSitterNodeTest, BinaryOperatorsFollowPrecedence)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = a + b * c;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    // Multiplication binds tighter than addition, so "b * c" is the right operand of the outer "+".
    const TSNode binary = FindDescendant(Root(tree), source, "a + b * c");
    ASSERT_EQ(NodeType(binary), "binary_expression");
    EXPECT_EQ(NodeType(ChildByFieldName(binary, "operator")), "+");
    EXPECT_EQ(NodeType(ChildByFieldName(binary, "left")), "identifier");

    const TSNode right = ChildByFieldName(binary, "right");
    ASSERT_EQ(NodeType(right), "binary_expression");
    EXPECT_EQ(NodeType(ChildByFieldName(right, "operator")), "*");
}

TEST(TreeSitterNodeTest, BinaryOperatorsAssociateToTheLeft)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = a - b - c;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    // Subtraction is left-associative, so "a - b" is the left operand of the outer "-".
    const TSNode binary = FindDescendant(Root(tree), source, "a - b - c");
    ASSERT_EQ(NodeType(binary), "binary_expression");
    EXPECT_EQ(NodeType(ChildByFieldName(binary, "operator")), "-");
    EXPECT_EQ(NodeType(ChildByFieldName(binary, "right")), "identifier");

    const TSNode left = ChildByFieldName(binary, "left");
    ASSERT_EQ(NodeType(left), "binary_expression");
    EXPECT_EQ(NodeType(ChildByFieldName(left, "left")), "identifier");
    EXPECT_EQ(NodeType(ChildByFieldName(left, "right")), "identifier");
}

TEST(TreeSitterNodeTest, ParenthesesGroupTheInnerExpression)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = (a + b) * c;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    const TSNode binary = FindDescendant(Root(tree), source, "(a + b) * c");
    ASSERT_EQ(NodeType(binary), "binary_expression");
    EXPECT_EQ(NodeType(ChildByFieldName(binary, "operator")), "*");

    // The opening parenthesis, the inner expression and the closing parenthesis are the three children.
    const TSNode parenthesized = ChildByFieldName(binary, "left");
    ASSERT_EQ(NodeType(parenthesized), "parenthesized_expression");
    ASSERT_EQ(ts_node_child_count(parenthesized), 3U);
    EXPECT_EQ(NodeType(ts_node_child(parenthesized, 0)), "(");
    EXPECT_EQ(NodeType(ts_node_child(parenthesized, 1)), "binary_expression");
    EXPECT_EQ(NodeType(ts_node_child(parenthesized, 2)), ")");
}

TEST(TreeSitterNodeTest, ParentOfIdentifierIsBinaryExpression)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = a + b;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);
    const TSNode binary = FindDescendant(Root(tree), source, "a + b");
    ASSERT_EQ(NodeType(binary), "binary_expression");
    const TSNode left = ts_node_named_child(binary, 0);

    const TSNode parent = ts_node_parent(left);
    EXPECT_EQ(NodeType(parent), "binary_expression");
    EXPECT_TRUE(ts_node_eq(parent, binary));
}

TEST(TreeSitterNodeTest, RootHasNoParent)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = a;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    EXPECT_TRUE(ts_node_is_null(ts_node_parent(Root(tree))));
}

TEST(TreeSitterNodeTest, NodeEqualityIdentifiesSameNode)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = a + b;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);
    const TSNode binary = FindDescendant(Root(tree), source, "a + b");
    ASSERT_EQ(NodeType(binary), "binary_expression");

    const TSNode left = ChildByFieldName(binary, "left");
    const TSNode leftAgain = ts_node_named_child(binary, 0);
    const TSNode right = ChildByFieldName(binary, "right");
    EXPECT_TRUE(ts_node_eq(left, leftAgain));
    EXPECT_FALSE(ts_node_eq(left, right));
}

TEST(TreeSitterNodeTest, ConditionalAccessExposesConditionAndMemberBinding)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = user?.Name;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    const TSNode conditional = FindDescendant(Root(tree), source, "user?.Name");
    ASSERT_EQ(NodeType(conditional), "conditional_access_expression");
    EXPECT_EQ(NodeType(ChildByFieldName(conditional, "condition")), "identifier");

    // The condition, the '?' token and the binding are the three children, so the binding is at index 2.
    ASSERT_EQ(ts_node_child_count(conditional), 3U);
    const TSNode binding = ts_node_child(conditional, 2);
    ASSERT_EQ(NodeType(binding), "member_binding_expression");
    EXPECT_EQ(NodeType(ChildByFieldName(binding, "name")), "identifier");
}

TEST(TreeSitterNodeTest, ConditionalAccessExposesElementBinding)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = array?[0];}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    const TSNode conditional = FindDescendant(Root(tree), source, "array?[0]");
    ASSERT_EQ(NodeType(conditional), "conditional_access_expression");
    EXPECT_EQ(NodeType(ChildByFieldName(conditional, "condition")), "identifier");

    ASSERT_EQ(ts_node_child_count(conditional), 3U);
    const TSNode binding = ts_node_child(conditional, 2);
    ASSERT_EQ(NodeType(binding), "element_binding_expression");
    EXPECT_EQ(ts_node_named_child_count(binding), 1U);
    EXPECT_EQ(NodeType(ts_node_named_child(binding, 0)), "argument");
}

TEST(TreeSitterNodeTest, MemberAccessExposesExpressionAndName)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = a.b;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    const TSNode member = FindDescendant(Root(tree), source, "a.b");
    ASSERT_EQ(NodeType(member), "member_access_expression");
    EXPECT_EQ(NodeType(ChildByFieldName(member, "expression")), "identifier");
    EXPECT_EQ(NodeType(ChildByFieldName(member, "name")), "identifier");
    ASSERT_EQ(ts_node_child_count(member), 3U);
    EXPECT_EQ(NodeType(ts_node_child(member, 1)), ".");
}

TEST(TreeSitterNodeTest, PointerMemberAccessUsesArrowToken)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = p->x;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    const TSNode member = FindDescendant(Root(tree), source, "p->x");
    ASSERT_EQ(NodeType(member), "member_access_expression");
    ASSERT_EQ(ts_node_child_count(member), 3U);
    EXPECT_EQ(NodeType(ts_node_child(member, 1)), "->");
    EXPECT_EQ(NodeType(ChildByFieldName(member, "expression")), "identifier");
    EXPECT_EQ(NodeType(ChildByFieldName(member, "name")), "identifier");
}

TEST(TreeSitterNodeTest, InvocationExposesFunctionAndArguments)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = Foo(1, 2);}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    const TSNode invocation = FindDescendant(Root(tree), source, "Foo(1, 2)");
    ASSERT_EQ(NodeType(invocation), "invocation_expression");
    EXPECT_EQ(NodeType(ChildByFieldName(invocation, "function")), "identifier");

    const TSNode argList = ChildByFieldName(invocation, "arguments");
    ASSERT_EQ(NodeType(argList), "argument_list");
    EXPECT_EQ(ts_node_named_child_count(argList), 2U);
    EXPECT_EQ(NodeType(ts_node_named_child(argList, 0)), "argument");
    EXPECT_EQ(NodeType(ts_node_named_child(argList, 1)), "argument");
}

TEST(TreeSitterNodeTest, ObjectCreationExposesTypeAndArguments)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = new Foo(1, 2);}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    const TSNode creation = FindDescendant(Root(tree), source, "new Foo(1, 2)");
    ASSERT_EQ(NodeType(creation), "object_creation_expression");
    EXPECT_EQ(NodeType(ChildByFieldName(creation, "type")), "identifier");

    const TSNode argList = ChildByFieldName(creation, "arguments");
    ASSERT_EQ(NodeType(argList), "argument_list");
    EXPECT_EQ(ts_node_named_child_count(argList), 2U);
    EXPECT_TRUE(ts_node_is_null(ChildByFieldName(creation, "initializer")));
}

TEST(TreeSitterNodeTest, ElementAccessExposesExpressionAndSubscript)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = a[1, 2];}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    const TSNode element = FindDescendant(Root(tree), source, "a[1, 2]");
    ASSERT_EQ(NodeType(element), "element_access_expression");
    EXPECT_EQ(NodeType(ChildByFieldName(element, "expression")), "identifier");

    const TSNode subscript = ChildByFieldName(element, "subscript");
    ASSERT_EQ(NodeType(subscript), "bracketed_argument_list");
    EXPECT_EQ(ts_node_named_child_count(subscript), 2U);
    EXPECT_EQ(NodeType(ts_node_named_child(subscript, 0)), "argument");
    EXPECT_EQ(NodeType(ts_node_named_child(subscript, 1)), "argument");
}

TEST(TreeSitterNodeTest, GenericNameExposesTypeArguments)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = List<int>;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    // The generic name has the name and the type argument list as its two children.
    const TSNode generic = FindDescendant(Root(tree), source, "List<int>");
    ASSERT_EQ(NodeType(generic), "generic_name");
    ASSERT_EQ(ts_node_child_count(generic), 2U);
    EXPECT_EQ(NodeType(ts_node_child(generic, 0)), "identifier");

    const TSNode typeArgs = ts_node_child(generic, 1);
    ASSERT_EQ(NodeType(typeArgs), "type_argument_list");
    EXPECT_EQ(ts_node_named_child_count(typeArgs), 1U);
    EXPECT_EQ(NodeType(ts_node_named_child(typeArgs, 0)), "predefined_type");
}

TEST(TreeSitterNodeTest, PrefixUnaryExpressionExposesOperatorAndOperand)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = -x;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    const TSNode prefix = FindDescendant(Root(tree), source, "-x");
    ASSERT_EQ(NodeType(prefix), "prefix_unary_expression");
    ASSERT_EQ(ts_node_child_count(prefix), 2U);
    EXPECT_EQ(NodeType(ts_node_child(prefix, 0)), "-");
    EXPECT_EQ(NodeType(ts_node_child(prefix, 1)), "identifier");
}

TEST(TreeSitterNodeTest, PostfixUnaryExpressionExposesOperandAndOperator)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = x++;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    const TSNode postfix = FindDescendant(Root(tree), source, "x++");
    ASSERT_EQ(NodeType(postfix), "postfix_unary_expression");
    ASSERT_EQ(ts_node_child_count(postfix), 2U);
    EXPECT_EQ(NodeType(ts_node_child(postfix, 0)), "identifier");
    EXPECT_EQ(NodeType(ts_node_child(postfix, 1)), "++");
}

TEST(TreeSitterNodeTest, NamedArgumentExposesNameAndValue)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = Foo(x: 1);}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    const TSNode invocation = FindDescendant(Root(tree), source, "Foo(x: 1)");
    ASSERT_EQ(NodeType(invocation), "invocation_expression");
    const TSNode argList = ChildByFieldName(invocation, "arguments");
    ASSERT_EQ(NodeType(argList), "argument_list");

    // The value expression is the last child, after the name and the ':' token.
    const TSNode argument = ts_node_named_child(argList, 0);
    ASSERT_EQ(NodeType(argument), "argument");
    EXPECT_EQ(NodeType(ChildByFieldName(argument, "name")), "identifier");
    ASSERT_EQ(ts_node_child_count(argument), 3U);
    EXPECT_EQ(NodeType(ts_node_child(argument, 0)), "identifier");
    EXPECT_EQ(NodeType(ts_node_child(argument, 1)), ":");
    EXPECT_EQ(NodeType(ts_node_child(argument, 2)), "integer_literal");
}

TEST(TreeSitterNodeTest, ModifierArgumentExposesModifierAndValue)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = Foo(ref x);}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    const TSNode invocation = FindDescendant(Root(tree), source, "Foo(ref x)");
    ASSERT_EQ(NodeType(invocation), "invocation_expression");
    const TSNode argList = ChildByFieldName(invocation, "arguments");
    ASSERT_EQ(NodeType(argList), "argument_list");

    const TSNode argument = ts_node_named_child(argList, 0);
    ASSERT_EQ(NodeType(argument), "argument");
    EXPECT_TRUE(ts_node_is_null(ChildByFieldName(argument, "name")));
    ASSERT_EQ(ts_node_child_count(argument), 2U);
    EXPECT_EQ(NodeType(ts_node_child(argument, 0)), "ref");
    EXPECT_EQ(NodeType(ts_node_child(argument, 1)), "identifier");
}

// -----------------------------------------------------------------------------
// Tree cursor
// -----------------------------------------------------------------------------

TEST(TreeSitterCursorTest, CursorWalksChildrenInOrder)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = a + b;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);
    const TSNode binary = FindDescendant(Root(tree), source, "a + b");
    ASSERT_EQ(NodeType(binary), "binary_expression");

    TreeCursorHandle cursor(binary);
    ASSERT_TRUE(ts_tree_cursor_goto_first_child(cursor.Get()));
    EXPECT_EQ(NodeType(ts_tree_cursor_current_node(cursor.Get())), "identifier");

    ASSERT_TRUE(ts_tree_cursor_goto_next_sibling(cursor.Get()));
    EXPECT_EQ(NodeType(ts_tree_cursor_current_node(cursor.Get())), "+");

    ASSERT_TRUE(ts_tree_cursor_goto_next_sibling(cursor.Get()));
    EXPECT_EQ(NodeType(ts_tree_cursor_current_node(cursor.Get())), "identifier");

    EXPECT_FALSE(ts_tree_cursor_goto_next_sibling(cursor.Get()));
}

// -----------------------------------------------------------------------------
// Query
// -----------------------------------------------------------------------------

TEST(TreeSitterQueryTest, QueryCapturesAllBinaryExpressions)
{
    const ParserHandle parser = MakeCSharpParser();

    constexpr std::string_view source = "class W{void M(){_ = a + b * c;}}";
    const TreeHandle tree = ParseSource(parser.Get(), source);
    ASSERT_NE(tree.Get(), nullptr);

    constexpr std::string_view pattern = "(binary_expression) @bin";
    uint32_t errorOffset = 0;
    TSQueryError errorType = TSQueryErrorNone;
    const QueryHandle query(ts_query_new(tree_sitter_c_sharp(), pattern.data(), static_cast<uint32_t>(pattern.size()),
                                         &errorOffset, &errorType));
    ASSERT_NE(query.Get(), nullptr) << "query error type " << errorType << " at offset " << errorOffset;

    QueryCursorHandle cursor(ts_query_cursor_new());
    ASSERT_NE(cursor.Get(), nullptr);
    ts_query_cursor_exec(cursor.Get(), query.Get(), Root(tree));

    uint32_t matchCount = 0;
    TSQueryMatch match{};
    while (ts_query_cursor_next_match(cursor.Get(), &match))
    {
        ASSERT_EQ(match.capture_count, 1U);
        EXPECT_EQ(NodeType(match.captures[0].node), "binary_expression");
        ++matchCount;
    }
    // "a + b * c" contains two binary expressions: "a + (b * c)" and "b * c".
    EXPECT_EQ(matchCount, 2U);
}

TEST(TreeSitterQueryTest, QueryExposesPatternsAndCaptureNames)
{
    constexpr std::string_view pattern = "(binary_expression) @bin";
    uint32_t errorOffset = 0;
    TSQueryError errorType = TSQueryErrorNone;
    const QueryHandle query(ts_query_new(tree_sitter_c_sharp(), pattern.data(), static_cast<uint32_t>(pattern.size()),
                                         &errorOffset, &errorType));
    ASSERT_NE(query.Get(), nullptr) << "query error type " << errorType << " at offset " << errorOffset;

    EXPECT_EQ(ts_query_pattern_count(query.Get()), 1U);
    ASSERT_EQ(ts_query_capture_count(query.Get()), 1U);

    uint32_t captureLength = 0;
    const char *const pCaptureName = ts_query_capture_name_for_id(query.Get(), 0, &captureLength);
    ASSERT_NE(pCaptureName, nullptr);
    EXPECT_EQ(std::string_view(pCaptureName, captureLength), "bin");
}

TEST(TreeSitterQueryTest, UnknownNodeTypeIsRejected)
{
    constexpr std::string_view pattern = "(no_such_node_type) @x";
    uint32_t errorOffset = 0;
    TSQueryError errorType = TSQueryErrorNone;
    const QueryHandle query(ts_query_new(tree_sitter_c_sharp(), pattern.data(), static_cast<uint32_t>(pattern.size()),
                                         &errorOffset, &errorType));
    EXPECT_EQ(query.Get(), nullptr);
    EXPECT_EQ(errorType, TSQueryErrorNodeType);
    EXPECT_GT(errorOffset, 0U);
}

TEST(TreeSitterQueryTest, MalformedPatternIsRejected)
{
    constexpr std::string_view pattern = "(binary_expression";
    uint32_t errorOffset = 0;
    TSQueryError errorType = TSQueryErrorNone;
    const QueryHandle query(ts_query_new(tree_sitter_c_sharp(), pattern.data(), static_cast<uint32_t>(pattern.size()),
                                         &errorOffset, &errorType));
    EXPECT_EQ(query.Get(), nullptr);
    EXPECT_EQ(errorType, TSQueryErrorSyntax);
    EXPECT_GT(errorOffset, 0U);
}

} // unnamed namespace
