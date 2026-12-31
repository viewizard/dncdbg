// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UTILS_UTFTOUPPER_H
#define UTILS_UTFTOUPPER_H

#include <string>
#include <string_view>

namespace DNCDbg
{

// Convert a UTF-8 string to uppercase.
[[nodiscard]] std::string ToUppercase(std::string_view input);

} // namespace DNCDbg

#endif // UTILS_UTFTOUPPER_H
