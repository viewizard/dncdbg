// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_THIRD_PARTY_TREE_SITTER_TEST_UTIL_H
#define UNIT_TESTS_THIRD_PARTY_TREE_SITTER_TEST_UTIL_H

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <tree_sitter/api.h>

// The C# grammar entry point, generated into third-party/tree-sitter-c-sharp/src/parser.c.
extern "C" const TSLanguage *tree_sitter_c_sharp();

// Helpers shared by the tree-sitter and tree-sitter-c-sharp unit tests.
namespace TreeSitterTestUtil
{

// Owns a pointer-based Tree-sitter object and releases it with the given function on destruction, so that
// a failing assertion does not leak it. Handles are move-only, like std::unique_ptr.
template <typename T, void (*ReleaseFunc)(T *)>
class Handle
{
  public:

    Handle() = default;

    explicit Handle(T *pObject)
        : m_pObject(pObject)
    {
    }

    ~Handle()
    {
        Reset();
    }

    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;

    Handle(Handle &&other) noexcept
        : m_pObject(other.m_pObject)
    {
        other.m_pObject = nullptr;
    }

    Handle &operator=(Handle &&other) noexcept
    {
        if (this != &other)
        {
            Reset();
            m_pObject = other.m_pObject;
            other.m_pObject = nullptr;
        }
        return *this;
    }

    void Reset() noexcept
    {
        if (m_pObject != nullptr)
        {
            ReleaseFunc(m_pObject);
            m_pObject = nullptr;
        }
    }

    [[nodiscard]] T *Get() const noexcept
    {
        return m_pObject;
    }

  private:

    T *m_pObject = nullptr;
};

using ParserHandle = Handle<TSParser, ts_parser_delete>;
using QueryHandle = Handle<TSQuery, ts_query_delete>;
using QueryCursorHandle = Handle<TSQueryCursor, ts_query_cursor_delete>;
using TreeHandle = Handle<TSTree, ts_tree_delete>;

// Owns a TSTreeCursor and deletes it on destruction. The cursor is not copyable or movable, because its
// internal stack must not be shared between two owners.
class TreeCursorHandle
{
  public:

    explicit TreeCursorHandle(TSNode node)
        : m_cursor(ts_tree_cursor_new(node))
    {
    }

    ~TreeCursorHandle()
    {
        ts_tree_cursor_delete(&m_cursor);
    }

    TreeCursorHandle(const TreeCursorHandle &) = delete;
    TreeCursorHandle &operator=(const TreeCursorHandle &) = delete;
    TreeCursorHandle(TreeCursorHandle &&) = delete;
    TreeCursorHandle &operator=(TreeCursorHandle &&) = delete;

    [[nodiscard]] TSTreeCursor *Get() noexcept
    {
        return &m_cursor;
    }

  private:

    TSTreeCursor m_cursor;
};

// Returns the node type name of a non-null node.
[[nodiscard]] inline std::string_view NodeType(TSNode node)
{
    return ts_node_type(node);
}

// Returns the child stored under a grammar field, or a null node when the field is absent.
[[nodiscard]] inline TSNode ChildByFieldName(TSNode node, std::string_view fieldName)
{
    return ts_node_child_by_field_name(node, fieldName.data(), static_cast<uint32_t>(fieldName.size()));
}

// Returns the smallest node spanning the first occurrence of `text` in `source`, or a null node if there is none.
[[nodiscard]] inline TSNode FindDescendant(TSNode node, std::string_view source, std::string_view text)
{
    const size_t start = source.find(text);
    if (start == std::string_view::npos)
    {
        return TSNode{};
    }

    return ts_node_descendant_for_byte_range(node, static_cast<uint32_t>(start),
                                             static_cast<uint32_t>(start + text.size()));
}

// Returns a parser configured for the C# grammar.
[[nodiscard]] inline ParserHandle MakeCSharpParser()
{
    ParserHandle parser(ts_parser_new());
    ts_parser_set_language(parser.Get(), tree_sitter_c_sharp());
    return parser;
}

// Parses `source` with the parser's current language. The returned tree is null if no language is set.
[[nodiscard]] inline TreeHandle ParseSource(TSParser *pParser, std::string_view source)
{
    return TreeHandle(ts_parser_parse_string(pParser, nullptr, source.data(), static_cast<uint32_t>(source.size())));
}

// Returns the root node of a tree.
[[nodiscard]] inline TSNode Root(const TreeHandle &tree)
{
    return ts_tree_root_node(tree.Get());
}

} // namespace TreeSitterTestUtil

#endif // UNIT_TESTS_THIRD_PARTY_TREE_SITTER_TEST_UTIL_H
