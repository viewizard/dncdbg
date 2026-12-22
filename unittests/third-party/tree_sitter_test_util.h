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
        : m_pParser(ts_parser_new())
    {
    }

    ~ParserHandle()
    {
        ts_parser_delete(m_pParser);
    }

    ParserHandle(const ParserHandle &) = delete;
    ParserHandle &operator=(const ParserHandle &) = delete;

    ParserHandle(ParserHandle &&other) noexcept
        : m_pParser(other.m_pParser)
    {
        other.m_pParser = nullptr;
    }

    ParserHandle &operator=(ParserHandle &&other) noexcept
    {
        if (this != &other)
        {
            ts_parser_delete(m_pParser);
            m_pParser = other.m_pParser;
            other.m_pParser = nullptr;
        }
        return *this;
    }

    TSParser *get() const noexcept
    {
        return m_pParser;
    }

  private:

    TSParser *m_pParser;
};

// Owns a TSTree and deletes it on destruction.
class TreeHandle
{
  public:

    explicit TreeHandle(TSTree *pTree)
        : m_pTree(pTree)
    {
    }

    ~TreeHandle()
    {
        ts_tree_delete(m_pTree);
    }

    TreeHandle(const TreeHandle &) = delete;
    TreeHandle &operator=(const TreeHandle &) = delete;

    TreeHandle(TreeHandle &&other) noexcept
        : m_pTree(other.m_pTree)
    {
        other.m_pTree = nullptr;
    }

    TreeHandle &operator=(TreeHandle &&other) noexcept
    {
        if (this != &other)
        {
            ts_tree_delete(m_pTree);
            m_pTree = other.m_pTree;
            other.m_pTree = nullptr;
        }
        return *this;
    }

    TSTree *get() const noexcept
    {
        return m_pTree;
    }

  private:

    TSTree *m_pTree;
};

// Returns a parser configured for the C# grammar.
inline ParserHandle MakeCSharpParser()
{
    ParserHandle parser;
    ts_parser_set_language(parser.get(), tree_sitter_c_sharp());
    return parser;
}

// Parses `source` with the parser's current language. The returned tree is null if no language is set.
inline TreeHandle ParseSource(TSParser *pParser, const std::string &source)
{
    return TreeHandle(ts_parser_parse_string(pParser, nullptr, source.data(), static_cast<uint32_t>(source.size())));
}

// Returns the root node of a tree.
inline TSNode Root(const TreeHandle &tree)
{
    return ts_tree_root_node(tree.get());
}

} // namespace TreeSitterTestUtil

#endif // UNITTESTS_THIRD_PARTY_TREE_SITTER_TEST_UTIL_H
