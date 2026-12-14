// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/evalhelpers/formatspecifier.h"
#include <algorithm>
#include <array>
#include <cstddef>

namespace dncdbg::EvalFormatSpecifiers
{

namespace
{

struct FormatSpecifierEntry
{
    std::string_view name;
    FormatSpecifier specifier;
};

// Format specifiers
// https://learn.microsoft.com/en-us/visualstudio/debugger/format-specifiers-in-csharp?view=visualstudio
// The table is sorted by `name`, so ParseFormatSpecifier() binary-searches it. This keeps the parse
// free of hashing, heap allocations and the dynamic initialization of a lookup container.
constexpr std::array formatSpecifiers{
    // clang-format off
    FormatSpecifierEntry{"ac",      FormatSpecifier::ForceEvaluation},
    FormatSpecifierEntry{"d",       FormatSpecifier::DecimalInteger},
    FormatSpecifierEntry{"dynamic", FormatSpecifier::Dynamic},
    FormatSpecifierEntry{"h",       FormatSpecifier::HexadecimalInteger},
    FormatSpecifierEntry{"hidden",  FormatSpecifier::DisplaysHiddenMembers},
    FormatSpecifierEntry{"nq",      FormatSpecifier::StringWithNoQuotes},
    FormatSpecifierEntry{"nse",     FormatSpecifier::EvaluatesWithNoSideEffects},
    FormatSpecifierEntry{"raw",     FormatSpecifier::DisplaysInRawMode},
    FormatSpecifierEntry{"results", FormatSpecifier::Results}
    // clang-format on
};

// Checks at compile time that the table is strictly ascending by name, as std::lower_bound() requires.
// Starting from an empty `previous` also rejects an empty name, which would otherwise let a trailing
// comma, as in "expr,", match a table entry.
constexpr bool IsFormatSpecifierTableSorted()
{
    std::string_view previous;
    for (const FormatSpecifierEntry &entry : formatSpecifiers)
    {
        if (entry.name <= previous)
        {
            return false;
        }

        previous = entry.name;
    }

    return true;
}

static_assert(IsFormatSpecifierTableSorted(), "The format specifier table must be strictly sorted by name.");

} // unnamed namespace

void ParseFormatSpecifier(std::string_view expressionWithFormat, std::string &expression, FormatSpecifier &specifier)
{
    specifier = FormatSpecifier::None;

    // `candidate` views the part of the input that is not resolved yet, so the suffixes are peeled off
    // without building intermediate strings.
    std::string_view candidate = expressionWithFormat;

    for (size_t commaPos = candidate.rfind(','); commaPos != std::string_view::npos; commaPos = candidate.rfind(','))
    {
        // The text strictly after the last comma is the candidate format specifier name.
        const std::string_view name = candidate.substr(commaPos + 1);

        const auto found = std::lower_bound(formatSpecifiers.cbegin(), formatSpecifiers.cend(), name,
                                            [](const FormatSpecifierEntry &entry, std::string_view formatName)
        {
            return entry.name < formatName;
        });
        if (found == formatSpecifiers.cend() || found->name != name)
        {
            // Stop as soon as a comma-separated tail is not a known specifier:
            // the remaining text is the actual expression, which may legitimately
            // contain commas (e.g. multi-dimensional array access like arr[0,1]).
            break;
        }

        specifier = specifier | found->specifier;
        candidate = candidate.substr(0, commaPos);
    }

    // Only the expression part is copied; the discarded suffix is never materialized.
    expression.assign(candidate);
}

} // namespace dncdbg::EvalFormatSpecifiers
