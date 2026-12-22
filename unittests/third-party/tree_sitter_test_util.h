// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNITTESTS_THIRD_PARTY_TREE_SITTER_TEST_UTIL_H
#define UNITTESTS_THIRD_PARTY_TREE_SITTER_TEST_UTIL_H

#include <string>
#include <tree_sitter/api.h>

// The C# grammar entry point, generated into third-party/tree-sitter-c-sharp/src/parser.c.
extern "C" const TSLanguage *tree_sitter_c_sharp();

// Helpers shared by the tree-sitter and tree-sitter-c-sharp unit tests.
namespace TreeSitterTestUtil
{

// Owns a TSParser and deletes it on destruction, so that a failing assertion does not leak it.
class ParserHandle
{
  public:

    ParserHandle()
        : m_parser(ts_parser_new())
    {
    }

    ~ParserHandle()
    {
        ts_parser_delete(m_parser);
    }

    ParserHandle(const ParserHandle &) = delete;
    ParserHandle &operator=(const ParserHandle &) = delete;

    ParserHandle(ParserHandle &&other) noexcept
        : m_parser(other.m_parser)
    {
        other.m_parser = nullptr;
    }

    ParserHandle &operator=(ParserHandle &&other) noexcept
    {
        if (this != &other)
        {
            ts_parser_delete(m_parser);
            m_parser = other.m_parser;
            other.m_parser = nullptr;
        }
        return *this;
    }

    TSParser *get() const noexcept
    {
        return m_parser;
    }

  private:

    TSParser *m_parser;
};

// Owns a TSTree and deletes it on destruction.
class TreeHandle
{
  public:

    explicit TreeHandle(TSTree *tree)
        : m_tree(tree)
    {
    }

    ~TreeHandle()
    {
        ts_tree_delete(m_tree);
    }

    TreeHandle(const TreeHandle &) = delete;
    TreeHandle &operator=(const TreeHandle &) = delete;

    TreeHandle(TreeHandle &&other) noexcept
        : m_tree(other.m_tree)
    {
        other.m_tree = nullptr;
    }

    TreeHandle &operator=(TreeHandle &&other) noexcept
    {
        if (this != &other)
        {
            ts_tree_delete(m_tree);
            m_tree = other.m_tree;
            other.m_tree = nullptr;
        }
        return *this;
    }

    TSTree *get() const noexcept
    {
        return m_tree;
    }

  private:

    TSTree *m_tree;
};

// Returns a parser configured for the C# grammar.
inline ParserHandle MakeCSharpParser()
{
    ParserHandle parser;
    ts_parser_set_language(parser.get(), tree_sitter_c_sharp());
    return parser;
}

// Parses `source` with the parser's current language. The returned tree is null if no language is set.
inline TreeHandle ParseSource(TSParser *parser, const std::string &source)
{
    return TreeHandle(ts_parser_parse_string(parser, nullptr, source.data(), static_cast<uint32_t>(source.size())));
}

// Returns the root node of a tree.
inline TSNode Root(const TreeHandle &tree)
{
    return ts_tree_root_node(tree.get());
}

} // namespace TreeSitterTestUtil

#endif // UNITTESTS_THIRD_PARTY_TREE_SITTER_TEST_UTIL_H
