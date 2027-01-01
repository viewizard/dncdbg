// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The tests verify that the trimmed C# grammar in third-party/tree-sitter-c-sharp/grammar.js matches
// the parser in src/expressionparser/parser.cpp: removed node types are absent, every node type, field
// name and token the parser relies on exists, and the visible grammar rules are present.

#include "unit-tests/third-party/tree_sitter_test_util.h"
#include <gtest/gtest.h>

namespace
{

// Returns true when the C# language defines a symbol with the given name.
bool HasSymbol(std::string_view name, bool isNamed)
{
    return ts_language_symbol_for_name(tree_sitter_c_sharp(), name.data(), static_cast<uint32_t>(name.size()),
                                       isNamed) != 0;
}

// Returns true when the C# language defines a named node type with the given name.
bool HasNamedSymbol(std::string_view name)
{
    return HasSymbol(name, true);
}

// Returns true when the C# language defines an anonymous token with the given text.
bool HasAnonymousSymbol(std::string_view token)
{
    return HasSymbol(token, false);
}

// Returns true when the C# language defines a field with the given name.
bool HasFieldName(std::string_view name)
{
    return ts_language_field_id_for_name(tree_sitter_c_sharp(), name.data(), static_cast<uint32_t>(name.size())) != 0;
}

// -----------------------------------------------------------------------------
// Trimmed grammar: node types removed from grammar.js must not exist.
// -----------------------------------------------------------------------------

TEST(TreeSitterCSharpGrammarTest, RemovedStatementTypesAreAbsent)
{
    for (const std::string_view name :
         {"break_statement", "continue_statement", "do_statement", "for_statement", "foreach_statement",
          "goto_statement", "if_statement", "local_declaration_statement", "lock_statement", "return_statement",
          "switch_statement", "throw_statement", "try_statement", "using_statement", "while_statement",
          "yield_statement"})
    {
        EXPECT_FALSE(HasNamedSymbol(name)) << name;
    }
}

TEST(TreeSitterCSharpGrammarTest, RemovedDeclarationTypesAreAbsent)
{
    for (const std::string_view name :
         {"constructor_declaration", "delegate_declaration", "destructor_declaration", "enum_declaration",
          "event_declaration", "field_declaration", "indexer_declaration", "interface_declaration",
          "namespace_declaration", "operator_declaration", "property_declaration", "record_declaration",
          "struct_declaration"})
    {
        EXPECT_FALSE(HasNamedSymbol(name)) << name;
    }
}

TEST(TreeSitterCSharpGrammarTest, RemovedExpressionTypesAreAbsent)
{
    for (const std::string_view name :
         {"anonymous_object_creation_expression", "array_creation_expression", "collection_expression",
          "default_expression", "implicit_array_creation_expression", "implicit_object_creation_expression",
          "range_expression", "ref_expression", "stackalloc_expression", "switch_expression", "throw_expression",
          "with_expression"})
    {
        EXPECT_FALSE(HasNamedSymbol(name)) << name;
    }
}

TEST(TreeSitterCSharpGrammarTest, RemovedPatternPreprocessorAndAttributeTypesAreAbsent)
{
    for (const std::string_view name :
         {"attribute", "attribute_argument_list", "attribute_list", "constant_pattern", "declaration_pattern",
          "list_pattern", "preproc_define", "preproc_elif", "preproc_else", "preproc_endif", "preproc_if",
          "preproc_ifdef", "recursive_pattern", "relational_pattern", "slice_pattern", "type_pattern", "var_pattern"})
    {
        EXPECT_FALSE(HasNamedSymbol(name)) << name;
    }
}

// -----------------------------------------------------------------------------
// Kept grammar: node types, fields and tokens dispatched by parser.cpp must exist.
// -----------------------------------------------------------------------------

TEST(TreeSitterCSharpGrammarTest, EveryNamedNodeTypeHandledByParserExists)
{
    // Every named node type in the NodeTypeHandler table of parser.cpp, including the handlers that
    // currently report "not implemented". The `this`, `true` and `false` handlers match anonymous keyword
    // tokens, which are checked separately below.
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

TEST(TreeSitterCSharpGrammarTest, FieldNamesUsedByParserExist)
{
    // Field names used by parser.cpp to address node children, so that comments between children cannot break lookup.
    for (const std::string_view name : {"arguments", "condition", "expression", "function", "initializer", "left",
                                        "name", "operator", "qualifier", "right", "subscript", "type"})
    {
        EXPECT_TRUE(HasFieldName(name)) << name;
    }
}

TEST(TreeSitterCSharpGrammarTest, ExternalAndAliasedSymbolsExist)
{
    // Named symbols generated for aliases and external scanner tokens in grammar.js.
    for (const std::string_view name :
         {"implicit_parameter", "interpolation_brace", "interpolation_quote", "interpolation_start",
          "raw_string_content", "raw_string_end", "raw_string_start", "string_content"})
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
                                        "character_literal_content",
                                        "checked_expression",
                                        "class_declaration",
                                        "comment",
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
    for (const std::string_view keyword : {"false", "this", "true"})
    {
        EXPECT_TRUE(HasAnonymousSymbol(keyword)) << keyword;
        EXPECT_FALSE(HasNamedSymbol(keyword)) << keyword;
    }
    EXPECT_FALSE(HasAnonymousSymbol("null"));
    EXPECT_TRUE(HasNamedSymbol("null_literal"));
}

TEST(TreeSitterCSharpGrammarTest, KeywordTokensUsedByParserExist)
{
    // Keyword tokens matched by expression handlers or compared as argument modifiers in parser.cpp.
    for (const std::string_view keyword :
         {"as", "await", "checked", "in", "is", "new", "out", "ref", "sizeof", "typeof", "unchecked"})
    {
        EXPECT_TRUE(HasAnonymousSymbol(keyword)) << keyword;
    }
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
