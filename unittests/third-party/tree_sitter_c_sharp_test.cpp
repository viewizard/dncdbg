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

// Returns true when the C# language defines a named node type with the given name.
bool HasNamedSymbol(std::string_view name)
{
    return ts_language_symbol_for_name(tree_sitter_c_sharp(), name.data(), static_cast<uint32_t>(name.size()), true) !=
           0;
}

// Returns true when the C# language defines an anonymous token with the given text.
bool HasAnonymousSymbol(std::string_view token)
{
    return ts_language_symbol_for_name(tree_sitter_c_sharp(), token.data(), static_cast<uint32_t>(token.size()),
                                       false) != 0;
}

// -----------------------------------------------------------------------------
// Trimmed grammar: node types removed from grammar.js must not exist.
// -----------------------------------------------------------------------------

TEST(TreeSitterCSharpGrammarTest, RemovedStatementTypesAreAbsent)
{
    for (const std::string_view name :
         {"if_statement", "for_statement", "while_statement", "return_statement", "switch_statement", "try_statement",
          "using_statement", "local_declaration_statement"})
    {
        EXPECT_FALSE(HasNamedSymbol(name)) << name;
    }
}

TEST(TreeSitterCSharpGrammarTest, RemovedDeclarationTypesAreAbsent)
{
    for (const std::string_view name :
         {"struct_declaration", "interface_declaration", "enum_declaration", "namespace_declaration",
          "record_declaration", "property_declaration", "field_declaration", "constructor_declaration"})
    {
        EXPECT_FALSE(HasNamedSymbol(name)) << name;
    }
}

TEST(TreeSitterCSharpGrammarTest, RemovedExpressionTypesAreAbsent)
{
    for (const std::string_view name :
         {"switch_expression", "with_expression", "range_expression", "collection_expression", "stackalloc_expression",
          "anonymous_object_creation_expression", "implicit_array_creation_expression", "array_creation_expression"})
    {
        EXPECT_FALSE(HasNamedSymbol(name)) << name;
    }
}

TEST(TreeSitterCSharpGrammarTest, RemovedPatternAndPreprocessorTypesAreAbsent)
{
    for (const std::string_view name : {"declaration_pattern", "recursive_pattern", "constant_pattern", "preproc_if",
                                        "preproc_define", "attribute_list", "attribute"})
    {
        EXPECT_FALSE(HasNamedSymbol(name)) << name;
    }
}

// -----------------------------------------------------------------------------
// Kept grammar: node types dispatched by src/expressionparser/parser.cpp must exist.
// -----------------------------------------------------------------------------

TEST(TreeSitterCSharpGrammarTest, EveryNodeTypeHandledByParserExists)
{
    // Every named node type in the NodeTypeHandler table of parser.cpp, including the handlers that
    // currently report "not implemented".
    for (const std::string_view name : {"alias_qualified_name",
                                        "argument",
                                        "as_expression",
                                        "assignment_expression",
                                        "binary_expression",
                                        "boolean_literal",
                                        "cast_expression",
                                        "character_literal",
                                        "checked_expression",
                                        "conditional_access_expression",
                                        "conditional_expression",
                                        "element_access_expression",
                                        "element_binding_expression",
                                        "generic_name",
                                        "identifier",
                                        "integer_literal",
                                        "invocation_expression",
                                        "is_expression",
                                        "lambda_expression",
                                        "member_access_expression",
                                        "member_binding_expression",
                                        "null_literal",
                                        "object_creation_expression",
                                        "parenthesized_expression",
                                        "postfix_unary_expression",
                                        "predefined_type",
                                        "prefix_unary_expression",
                                        "qualified_name",
                                        "query_expression",
                                        "real_literal",
                                        "sizeof_expression",
                                        "string_literal",
                                        "typeof_expression",
                                        "verbatim_string_literal"})
    {
        EXPECT_TRUE(HasNamedSymbol(name)) << name;
    }
}

TEST(TreeSitterCSharpGrammarTest, EveryVisibleGrammarRuleExists)
{
    // Visible rules of the trimmed grammar.js (rules starting with '_' are hidden and not listed).
    // Each one must be present in the generated parser, proving parser.c was built from this grammar.
    for (const std::string_view name : {"alias_qualified_name",
                                        "argument",
                                        "argument_list",
                                        "array_rank_specifier",
                                        "array_type",
                                        "arrow_expression_clause",
                                        "as_expression",
                                        "assignment_expression",
                                        "await_expression",
                                        "binary_expression",
                                        "block",
                                        "boolean_literal",
                                        "bracketed_argument_list",
                                        "cast_expression",
                                        "character_literal",
                                        "checked_expression",
                                        "class_declaration",
                                        "compilation_unit",
                                        "conditional_access_expression",
                                        "conditional_expression",
                                        "declaration",
                                        "declaration_list",
                                        "element_access_expression",
                                        "escape_sequence",
                                        "expression",
                                        "expression_statement",
                                        "from_clause",
                                        "generic_name",
                                        "group_clause",
                                        "identifier",
                                        "initializer_expression",
                                        "integer_literal",
                                        "interpolated_string_expression",
                                        "interpolation",
                                        "interpolation_alignment_clause",
                                        "interpolation_format_clause",
                                        "invocation_expression",
                                        "is_expression",
                                        "join_clause",
                                        "join_into_clause",
                                        "lambda_expression",
                                        "let_clause",
                                        "literal",
                                        "lvalue_expression",
                                        "member_access_expression",
                                        "member_binding_expression",
                                        "method_declaration",
                                        "modifier",
                                        "non_lvalue_expression",
                                        "null_literal",
                                        "nullable_type",
                                        "object_creation_expression",
                                        "order_by_clause",
                                        "parameter",
                                        "parameter_list",
                                        "parenthesized_expression",
                                        "pointer_type",
                                        "postfix_unary_expression",
                                        "predefined_type",
                                        "prefix_unary_expression",
                                        "qualified_name",
                                        "query_expression",
                                        "raw_string_literal",
                                        "real_literal",
                                        "select_clause",
                                        "sizeof_expression",
                                        "statement",
                                        "string_literal",
                                        "string_literal_content",
                                        "string_literal_encoding",
                                        "type",
                                        "type_argument_list",
                                        "typeof_expression",
                                        "verbatim_string_literal",
                                        "where_clause"})
    {
        EXPECT_TRUE(HasNamedSymbol(name)) << name;
    }
}

TEST(TreeSitterCSharpGrammarTest, KeywordLiteralsAreAnonymousTokens)
{
    // The keyword-based handlers (`this`, `true`, `false`) match anonymous keyword tokens. `null` is
    // not a separate token: `null_literal` is a named node whose only content is the keyword.
    for (const std::string_view keyword : {"this", "true", "false"})
    {
        EXPECT_TRUE(HasAnonymousSymbol(keyword)) << keyword;
    }
    EXPECT_FALSE(HasAnonymousSymbol("null"));
    EXPECT_TRUE(HasNamedSymbol("null_literal"));
}

TEST(TreeSitterCSharpGrammarTest, OperatorTokensUsedByParserExist)
{
    // Operator tokens matched by the binary, prefix and postfix handlers, plus the conditional access tokens.
    for (const std::string_view token : {"+", "-",  "*",  "/",  "%",  "<<", ">>", ">>>", "&",  "|",
                                         "^", "&&", "||", "==", "!=", ">",  "<",  ">=",  "<=", "??",
                                         "!", "~",  "++", "--", "?",  ":",  "->", ".",   "=>"})
    {
        EXPECT_TRUE(HasAnonymousSymbol(token)) << token;
    }
}

} // unnamed namespace
