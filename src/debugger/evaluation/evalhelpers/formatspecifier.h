// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef DEBUGGER_EVALUATION_EVALHELPERS_FORMATSPECIFIER_H
#define DEBUGGER_EVALUATION_EVALHELPERS_FORMATSPECIFIER_H

#include "types/types.h"
#include <string>
#include <string_view>

namespace DNCDbg::EvalFormatSpecifiers
{

// Splits an expression with a format specifier suffix (e.g. "expression,raw,h") into the expression to evaluate and
// the format specifier flags:
// "expression" receives the expression without the format specifier suffix,
// "specifier" receives the flags of all recognized format specifiers.
// Both outputs are overwritten, so the flags that the caller passes in "specifier" are not preserved.
void ParseFormatSpecifier(std::string_view expressionWithFormat, std::string &expression, FormatSpecifier &specifier);

} // namespace DNCDbg::EvalFormatSpecifiers

#endif // DEBUGGER_EVALUATION_EVALHELPERS_FORMATSPECIFIER_H
