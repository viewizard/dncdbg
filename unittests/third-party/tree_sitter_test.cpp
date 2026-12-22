// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "tree_sitter_test_util.h"
#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <string_view>
#include <tree_sitter/api.h>

namespace
{

using TreeSitterTestUtil::MakeCSharpParser;
using TreeSitterTestUtil::ParserHandle;
using TreeSitterTestUtil::ParseSource;
using TreeSitterTestUtil::Root;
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
    const TSLanguage *pLanguage = tree_sitter_c_sharp();
    ASSERT_NE(pLanguage, nullptr);

    EXPECT_GE(ts_language_abi_version(pLanguage), TREE_SITTER_MIN_COMPATIBLE_LANGUAGE_VERSION);
    EXPECT_LE(ts_language_abi_version(pLanguage), TREE_SITTER_LANGUAGE_VERSION);
    EXPECT_TRUE(ts_language_is_parseable(pLanguage));
}

TEST(TreeSitterLanguageTest, LanguageHasSymbolsAndStates)
{
    const TSLanguage *pLanguage = tree_sitter_c_sharp();
    EXPECT_GT(ts_language_symbol_count(pLanguage), 0U);
    EXPECT_GT(ts_language_state_count(pLanguage), 0U);
}

TEST(TreeSitterLanguageTest, KnownSymbolNameResolvesToId)
{
    const TSLanguage *pLanguage = tree_sitter_c_sharp();
    const std::string_view name = "binary_expression";

    const TSSymbol symbol =
        ts_language_symbol_for_name(pLanguage, name.data(), static_cast<uint32_t>(name.size()), true);
    EXPECT_NE(symbol, 0U);
    EXPECT_EQ(std::string_view(ts_language_symbol_name(pLanguage, symbol)), name);
    EXPECT_EQ(ts_language_symbol_type(pLanguage, symbol), TSSymbolTypeRegular);
}

TEST(TreeSitterLanguageTest, UnknownSymbolNameIsNotFound)
{
    const TSLanguage *pLanguage = tree_sitter_c_sharp();
    const std::string_view name = "no_such_node_type";

    EXPECT_EQ(ts_language_symbol_for_name(pLanguage, name.data(), static_cast<uint32_t>(name.size()), true), 0U);
}

TEST(TreeSitterLanguageTest, KnownFieldNameResolvesToId)
{
    const TSLanguage *pLanguage = tree_sitter_c_sharp();
    const std::string_view name = "operator";

    const TSFieldId field = ts_language_field_id_for_name(pLanguage, name.data(), static_cast<uint32_t>(name.size()));
    EXPECT_NE(field, 0U);
    EXPECT_EQ(std::string_view(ts_language_field_name_for_id(pLanguage, field)), name);
}

TEST(TreeSitterLanguageTest, UnknownFieldNameIsNotFound)
{
    const TSLanguage *pLanguage = tree_sitter_c_sharp();
    const std::string_view name = "no_such_field";

    EXPECT_EQ(ts_language_field_id_for_name(pLanguage, name.data(), static_cast<uint32_t>(name.size())), 0U);
}

// -----------------------------------------------------------------------------
// Parser and tree
// -----------------------------------------------------------------------------

TEST(TreeSitterParserTest, NewParserHasNoLanguage)
{
    const ParserHandle parser;
    EXPECT_EQ(ts_parser_language(parser.get()), nullptr);
}

TEST(TreeSitterParserTest, SetLanguageAssignsLanguage)
{
    const ParserHandle parser = MakeCSharpParser();
    EXPECT_EQ(ts_parser_language(parser.get()), tree_sitter_c_sharp());
}

TEST(TreeSitterParserTest, ValidSourceProducesTreeWithoutErrors)
{
    const ParserHandle parser = MakeCSharpParser();

    const TreeHandle tree = ParseSource(parser.get(), "class W{void M(){_ = a + b;}}");
    ASSERT_NE(tree.get(), nullptr);

    const TSNode root = Root(tree);
    EXPECT_EQ(std::string_view(ts_node_type(root)), "compilation_unit");
    EXPECT_FALSE(ts_node_has_error(root));
    EXPECT_EQ(ts_tree_language(tree.get()), tree_sitter_c_sharp());
}

TEST(TreeSitterParserTest, InvalidSourceProducesError)
{
    const ParserHandle parser = MakeCSharpParser();

    const TreeHandle tree = ParseSource(parser.get(), "class W{void M(){_ = a + ;}}");
    ASSERT_NE(tree.get(), nullptr);
    EXPECT_TRUE(ts_node_has_error(Root(tree)));
}

TEST(TreeSitterParserTest, ParserWithoutLanguageDoesNotParse)
{
    const ParserHandle parser;
    const TreeHandle tree = ParseSource(parser.get(), "class W{}");
    EXPECT_EQ(tree.get(), nullptr);
}

TEST(TreeSitterParserTest, ReusingParserForAnotherSourceWorks)
{
    const ParserHandle parser = MakeCSharpParser();

    const TreeHandle first = ParseSource(parser.get(), "class A{void M(){_ = 1;}}");
    const TreeHandle second = ParseSource(parser.get(), "class B{void M(){_ = 2;}}");
    ASSERT_NE(first.get(), nullptr);
    ASSERT_NE(second.get(), nullptr);
    EXPECT_FALSE(ts_node_has_error(Root(first)));
    EXPECT_FALSE(ts_node_has_error(Root(second)));
}

TEST(TreeSitterParserTest, ParseAfterResetCoversNewSource)
{
    const ParserHandle parser = MakeCSharpParser();

    const TreeHandle first = ParseSource(parser.get(), "class A{void M(){_ = 1;}}");
    ts_parser_reset(parser.get());
    const std::string second = "class B{void M(){_ = 2;}}";
    const TreeHandle tree = ParseSource(parser.get(), second);
    ASSERT_NE(tree.get(), nullptr);
    EXPECT_EQ(ts_node_end_byte(Root(tree)), static_cast<uint32_t>(second.size()));
}

TEST(TreeSitterTreeTest, RootSpansWholeSource)
{
    const ParserHandle parser = MakeCSharpParser();

    const std::string source = "class W{void M(){_ = a;}}";
    const TreeHandle tree = ParseSource(parser.get(), source);
    const TSNode root = Root(tree);

    EXPECT_EQ(ts_node_start_byte(root), 0U);
    EXPECT_EQ(ts_node_end_byte(root), static_cast<uint32_t>(source.size()));
}

// -----------------------------------------------------------------------------
// Node
// -----------------------------------------------------------------------------

TEST(TreeSitterNodeTest, DescendantForByteRangeFindsIdentifier)
{
    const ParserHandle parser = MakeCSharpParser();

    const std::string source = "class W{void M(){_ = abc;}}";
    const TreeHandle tree = ParseSource(parser.get(), source);

    const auto start = static_cast<uint32_t>(source.find("abc"));
    const TSNode node = ts_node_descendant_for_byte_range(Root(tree), start, start + 3);
    ASSERT_FALSE(ts_node_is_null(node));
    EXPECT_EQ(std::string_view(ts_node_type(node)), "identifier");
    EXPECT_EQ(ts_node_start_byte(node), start);
    EXPECT_EQ(ts_node_end_byte(node), start + 3);
}

TEST(TreeSitterNodeTest, ChildByFieldNameReturnsTheOperator)
{
    const ParserHandle parser = MakeCSharpParser();

    const std::string source = "class W{void M(){_ = a + b;}}";
    const TreeHandle tree = ParseSource(parser.get(), source);

    const TSNode binary = ts_node_descendant_for_byte_range(Root(tree), static_cast<uint32_t>(source.find("a +")),
                                                            static_cast<uint32_t>(source.find("b;") + 1));
    ASSERT_EQ(std::string_view(ts_node_type(binary)), "binary_expression");

    const TSNode op = ts_node_child_by_field_name(binary, "operator", 8);
    EXPECT_EQ(std::string_view(ts_node_type(op)), "+");
    EXPECT_FALSE(ts_node_is_named(op));
}

TEST(TreeSitterNodeTest, MissingFieldNameReturnsNullNode)
{
    const ParserHandle parser = MakeCSharpParser();

    const std::string source = "class W{void M(){_ = a + b;}}";
    const TreeHandle tree = ParseSource(parser.get(), source);
    const TSNode binary = ts_node_descendant_for_byte_range(Root(tree), static_cast<uint32_t>(source.find("a +")),
                                                            static_cast<uint32_t>(source.find("b;") + 1));

    EXPECT_TRUE(ts_node_is_null(ts_node_child_by_field_name(binary, "no_such_field", 13)));
}

TEST(TreeSitterNodeTest, CommentIsReportedAsExtraChildBetweenOperands)
{
    const ParserHandle parser = MakeCSharpParser();

    // Comments are extras, so they appear as children between the operands.
    const std::string source = "class W{void M(){_ = a /*c*/ + b;}}";
    const TreeHandle tree = ParseSource(parser.get(), source);

    const TSNode binary = ts_node_descendant_for_byte_range(Root(tree), static_cast<uint32_t>(source.find("a /")),
                                                            static_cast<uint32_t>(source.find("b;") + 1));
    ASSERT_EQ(std::string_view(ts_node_type(binary)), "binary_expression");

    const TSNode comment = ts_node_child(binary, 1);
    EXPECT_EQ(std::string_view(ts_node_type(comment)), "comment");
    EXPECT_TRUE(ts_node_is_extra(comment));

    // Because of the comment, the operator is not at child index 1.
    const TSNode op = ts_node_child_by_field_name(binary, "operator", 8);
    EXPECT_EQ(std::string_view(ts_node_type(op)), "+");
}

TEST(TreeSitterNodeTest, NamedAndAnonymousChildrenAreDistinguished)
{
    const ParserHandle parser = MakeCSharpParser();

    const std::string source = "class W{void M(){_ = a + b;}}";
    const TreeHandle tree = ParseSource(parser.get(), source);
    const TSNode binary = ts_node_descendant_for_byte_range(Root(tree), static_cast<uint32_t>(source.find("a +")),
                                                            static_cast<uint32_t>(source.find("b;") + 1));

    EXPECT_EQ(ts_node_named_child_count(binary), 2U);
    EXPECT_EQ(ts_node_child_count(binary), 3U);
    EXPECT_TRUE(ts_node_is_named(ts_node_named_child(binary, 0)));
    EXPECT_TRUE(ts_node_is_named(ts_node_named_child(binary, 1)));
}

TEST(TreeSitterNodeTest, ParentOfIdentifierIsBinaryExpression)
{
    const ParserHandle parser = MakeCSharpParser();

    const std::string source = "class W{void M(){_ = a + b;}}";
    const TreeHandle tree = ParseSource(parser.get(), source);
    const TSNode binary = ts_node_descendant_for_byte_range(Root(tree), static_cast<uint32_t>(source.find("a +")),
                                                            static_cast<uint32_t>(source.find("b;") + 1));
    const TSNode left = ts_node_named_child(binary, 0);

    const TSNode parent = ts_node_parent(left);
    EXPECT_TRUE(ts_node_eq(parent, binary));
}

TEST(TreeSitterNodeTest, NodeEqualityIdentifiesSameNode)
{
    const ParserHandle parser = MakeCSharpParser();

    const std::string source = "class W{void M(){_ = abc;}}";
    const TreeHandle tree = ParseSource(parser.get(), source);
    const auto start = static_cast<uint32_t>(source.find("abc"));

    const TSNode first = ts_node_descendant_for_byte_range(Root(tree), start, start + 3);
    const TSNode second = ts_node_descendant_for_byte_range(Root(tree), start, start + 3);
    EXPECT_TRUE(ts_node_eq(first, second));
}

// -----------------------------------------------------------------------------
// Tree cursor
// -----------------------------------------------------------------------------

TEST(TreeSitterCursorTest, CursorWalksChildrenInOrder)
{
    const ParserHandle parser = MakeCSharpParser();

    const std::string source = "class W{void M(){_ = a + b;}}";
    const TreeHandle tree = ParseSource(parser.get(), source);
    const TSNode binary = ts_node_descendant_for_byte_range(Root(tree), static_cast<uint32_t>(source.find("a +")),
                                                            static_cast<uint32_t>(source.find("b;") + 1));

    TSTreeCursor cursor = ts_tree_cursor_new(binary);
    ASSERT_TRUE(ts_tree_cursor_goto_first_child(&cursor));
    EXPECT_EQ(std::string_view(ts_node_type(ts_tree_cursor_current_node(&cursor))), "identifier");

    ASSERT_TRUE(ts_tree_cursor_goto_next_sibling(&cursor));
    EXPECT_EQ(std::string_view(ts_node_type(ts_tree_cursor_current_node(&cursor))), "+");

    ASSERT_TRUE(ts_tree_cursor_goto_next_sibling(&cursor));
    EXPECT_EQ(std::string_view(ts_node_type(ts_tree_cursor_current_node(&cursor))), "identifier");

    EXPECT_FALSE(ts_tree_cursor_goto_next_sibling(&cursor));
    ts_tree_cursor_delete(&cursor);
}

// -----------------------------------------------------------------------------
// Query
// -----------------------------------------------------------------------------

TEST(TreeSitterQueryTest, QueryCapturesAllBinaryExpressions)
{
    const ParserHandle parser = MakeCSharpParser();

    const std::string source = "class W{void M(){_ = a + b * c;}}";
    const TreeHandle tree = ParseSource(parser.get(), source);

    const std::string pattern = "(binary_expression) @bin";
    uint32_t errorOffset = 0;
    TSQueryError errorType = TSQueryErrorNone;
    TSQuery *pQuery = ts_query_new(tree_sitter_c_sharp(), pattern.data(), static_cast<uint32_t>(pattern.size()),
                                   &errorOffset, &errorType);
    ASSERT_NE(pQuery, nullptr) << "query error type " << errorType << " at offset " << errorOffset;

    TSQueryCursor *pCursor = ts_query_cursor_new();
    ts_query_cursor_exec(pCursor, pQuery, Root(tree));

    uint32_t captureCount = 0;
    TSQueryMatch match{};
    while (ts_query_cursor_next_match(pCursor, &match))
    {
        captureCount += match.capture_count;
    }
    // "a + b * c" contains two binary expressions: "a + (b * c)" and "b * c".
    EXPECT_EQ(captureCount, 2U);

    ts_query_cursor_delete(pCursor);
    ts_query_delete(pQuery);
}

TEST(TreeSitterQueryTest, UnknownNodeTypeIsRejected)
{
    const std::string pattern = "(no_such_node_type) @x";
    uint32_t errorOffset = 0;
    TSQueryError errorType = TSQueryErrorNone;
    TSQuery *pQuery = ts_query_new(tree_sitter_c_sharp(), pattern.data(), static_cast<uint32_t>(pattern.size()),
                                   &errorOffset, &errorType);
    EXPECT_EQ(pQuery, nullptr);
    EXPECT_EQ(errorType, TSQueryErrorNodeType);
}

} // unnamed namespace
