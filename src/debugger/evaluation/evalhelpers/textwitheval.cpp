// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/evalhelpers/textwitheval.h"
#include "debugger/evaluation/evalhelpers/formatspecifier.h"
#include "debugger/evaluation/stackmachine/stackmachine.h"
#include "debugger/valueprint.h" // NOLINT(misc-include-cleaner) - unit tests related nolint
#include "utils/torelease.h"
#include <algorithm>
#include <string_view>

namespace DNCDbg::EvalTextHelpers
{

namespace
{

// Returns the position right after the string or character literal that starts at `quotePos`, or
// std::string_view::npos when the literal is not closed. A backslash escapes the next character of a string and
// of a character literal, while a verbatim string (@"...", $@"..." or @$"...") keeps its backslashes as literal
// characters and escapes a quote by doubling it.
[[nodiscard]] size_t FindLiteralEnd(std::string_view text, size_t quotePos)
{
    const char quote = text.at(quotePos);
    const size_t textSize = text.size();

    // The '@' of a verbatim string stands right before the quote (`@"` or `$@"`), or before the '$' of `@$"`.
    const bool isVerbatim =
        (quote == '"') && ((quotePos > 0 && text.at(quotePos - 1) == '@') ||
                           (quotePos > 1 && text.at(quotePos - 1) == '$' && text.at(quotePos - 2) == '@'));

    for (size_t pos = quotePos + 1; pos < textSize; pos++)
    {
        const char c = text.at(pos);
        if (!isVerbatim && c == '\\')
        {
            // Skip the escaped character, so an escaped quote does not close the literal.
            if (pos + 1 < textSize)
            {
                pos++;
            }
        }
        else if (c == quote)
        {
            if (isVerbatim && pos + 1 < textSize && text.at(pos + 1) == '"')
            {
                // A doubled quote in a verbatim string is an escaped quote, not the end of the string.
                pos++;
                continue;
            }

            return pos + 1;
        }
    }

    return std::string_view::npos;
}

} // unnamed namespace

void CreateTextWithEvalParts(const std::string &textWithEval,
                             std::vector<std::pair<std::string, bool>> &textWithEvalParts)
{
    const size_t textSize = textWithEval.size();

    // Each '{' yields at most two parts (literal text and expression), plus the trailing literal text.
    // Reserve the worst-case size upfront, so the parts are built without vector reallocation.
    // The counting pass is a cheap linear scan.
    const size_t braceCount = static_cast<size_t>(std::count(textWithEval.cbegin(), textWithEval.cend(), '{'));
    textWithEvalParts.reserve(textWithEvalParts.size() + 2 * braceCount + 1);

    // `prevPos` is the start of the text that has not been consumed yet.
    size_t prevPos = 0;

    while (prevPos < textSize)
    {
        const size_t openPos = textWithEval.find('{', prevPos);
        if (openPos == std::string::npos)
        {
            // No more '{' - the rest of the text is literal text, which is added after the loop.
            break;
        }

        // Add the text before the '{' (if any) as literal text.
        if (openPos > prevPos)
        {
            textWithEvalParts.emplace_back(textWithEval.substr(prevPos, openPos - prevPos), false);
        }

        // Find the matching closing '}' by counting the brace depth; `endPos` ends up right after it. The string and
        // character literals inside the expression are skipped, so a brace inside a literal is part of the expression.
        size_t endPos = openPos + 1;
        size_t braceDepth = 1;
        while (endPos < textSize)
        {
            const char c = textWithEval.at(endPos);
            if (c == '"' || c == '\'')
            {
                const size_t literalEnd = FindLiteralEnd(textWithEval, endPos);
                if (literalEnd == std::string_view::npos)
                {
                    // The literal is not closed, so the closing brace cannot be reached.
                    break;
                }

                endPos = literalEnd;
                continue;
            }

            endPos++;
            if (c == '{')
            {
                braceDepth++;
            }
            else if (c == '}')
            {
                braceDepth--;
                if (braceDepth == 0)
                {
                    break;
                }
            }
        }

        if (braceDepth > 0)
        {
            // No matching closing brace found; treat everything from '{' to the end as literal text.
            textWithEvalParts.emplace_back(textWithEval.substr(openPos), false);
            return;
        }

        // Add the expression inside braces (without the braces themselves) as an expression.
        // `endPos` points to the position right after the matching '}', so the expression is [openPos+1, endPos-1).
        textWithEvalParts.emplace_back(textWithEval.substr(openPos + 1, endPos - openPos - 2), true);

        prevPos = endPos;
    }

    // Add the remaining text after the last '}' (or the entire string if no braces were found) as literal text.
    if (prevPos < textSize)
    {
        textWithEvalParts.emplace_back(textWithEval.substr(prevPos), false);
    }
}

void ApplyInterpolationFormats(std::vector<std::pair<std::string, bool>> &textWithEvalParts)
{
    // Declared outside the loop, so its buffer is reused: the swap() below leaves the replaced text
    // in `result`, and the next formatted part reuses its capacity.
    std::string result;

    for (auto &[text, isExpression] : textWithEvalParts)
    {
        if (!isExpression)
        {
            continue;
        }

        const size_t textSize = text.size();
        int depth = 0;
        size_t colon = std::string::npos;
        for (size_t i = 0; i < textSize; i++)
        {
            const char c = text.at(i);
            if (c == '"' || c == '\'')
            {
                // A colon inside a string or a character literal is not a format separator. An unclosed literal
                // runs to the end of the expression, so no separator can follow it.
                const size_t literalEnd = FindLiteralEnd(text, i);
                if (literalEnd == std::string_view::npos)
                {
                    break;
                }

                // Continue with the character after the literal.
                i = literalEnd - 1;
                continue;
            }

            if (c == '(' || c == '[' || c == '{')
            {
                depth++;
            }
            else if (c == ')' || c == ']' || c == '}')
            {
                depth--;
            }
            else if (c == ':' && depth == 0)
            {
                // Skip the '::' namespace alias qualifier, it is not a format separator.
                if (i + 1 < textSize && text.at(i + 1) == ':')
                {
                    i++;
                    continue;
                }

                colon = i;
                break;
            }
        }

        if (colon == std::string::npos || colon == 0 || colon + 1 == textSize)
        {
            continue;
        }

        // The escaped format is written straight into `result`, so no intermediate buffer is needed.
        // Its exact size is computed first: every '"' and '\\' is escaped with a backslash.
        size_t formatSize = 0;
        for (size_t i = colon + 1; i < textSize; i++)
        {
            const char c = text.at(i);
            formatSize += (c == '"' || c == '\\') ? 2 : 1;
        }

        // Build the replacement in a single pre-reserved buffer (no substr or concatenation temporaries).
        constexpr std::string_view valueOpenParen = "(";
        constexpr std::string_view toStringPrefix = ").ToString(\"";
        constexpr std::string_view toStringSuffix = "\"),nq";
        result.clear();
        result.reserve(valueOpenParen.size() + colon + toStringPrefix.size() + formatSize + toStringSuffix.size());
        result += valueOpenParen;
        result.append(text, 0, colon);
        result += toStringPrefix;

        for (size_t i = colon + 1; i < textSize; i++)
        {
            const char c = text.at(i);
            if (c == '"' || c == '\\')
            {
                result += '\\';
            }

            result += c;
        }

        result += toStringSuffix;

        // Swap instead of moving, so the replaced text buffer is kept in `result` and reused.
        text.swap(result);
    }
}

void BuildTextWithEval(ICorDebugThread *pThread, ICorDebugValue *pForcedThisValue,
                       const std::vector<std::pair<std::string, bool>> &textWithEvalParts, std::string &output)
{
    // Buffers declared outside the loop and cleared before each use so that their capacity is
    // reused (all callees assign to these strings, so clearing is safe).
    std::string expression;
    std::string value;
    std::string errorText;

    // Literal parts are appended as is, so their total length is a lower bound of the final size.
    // Reserving this bound upfront avoids most reallocations while the output grows part by part.
    size_t literalsSize = 0;
    for (const auto &[text, isExpression] : textWithEvalParts)
    {
        if (!isExpression)
        {
            literalsSize += text.size();
        }
    }

    output.reserve(output.size() + literalsSize);

    // Build the final output text by evaluating expressions.
    for (const auto &[text, isExpression] : textWithEvalParts)
    {
        if (!isExpression)
        {
            // Literal text - append directly.
            output += text;
            continue;
        }

        // Expression - evaluate it.
        FormatSpecifier specifier = FormatSpecifier::None;
        expression.clear();
        EvalFormatSpecifiers::ParseFormatSpecifier(text, expression, specifier);

        // With a forced `this` value, the expression is evaluated in raw mode.
        const FormatSpecifier evalSpecifier =
            (pForcedThisValue == nullptr) ? specifier : specifier | FormatSpecifier::DisplaysInRawMode;

        value.clear();
        errorText.clear();
        ToRelease<ICorDebugValue> trResultValue;
        if (SUCCEEDED(EvalStackMachine::EvaluateExpression(pThread, FrameLevel{0}, expression, evalSpecifier,
                                                           pForcedThisValue, &trResultValue, nullptr, errorText)) &&
            SUCCEEDED(PrintValue(pThread, trResultValue, specifier, value)))
        {
            output += value;
        }
        else if (!errorText.empty())
        {
            // Append the error text directly - no temporaries.
            output += '{';
            output += errorText;
            output += '}';
        }
        else
        {
            output += "{unknown error}";
        }
    }
}

} // namespace DNCDbg::EvalTextHelpers
