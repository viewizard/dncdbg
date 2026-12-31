// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef DEBUGINFO_SOURCEFILEMAP_H
#define DEBUGINFO_SOURCEFILEMAP_H

#include <map>
#include <string>

namespace DNCDbg::SourceFileMap
{

// Returns the source path with the configured source file path mapping applied. A path that does not match any
// mapping entry is returned unchanged.
[[nodiscard]] std::string Path(const std::string &path);
// Returns true when no source file path mapping is configured, so callers can skip Path() entirely.
[[nodiscard]] bool IsEmpty() noexcept;

// Replaces the source file path mapping with the given one.
void SetSourceFileMap(std::map<std::string, std::string> &&map);

} // namespace DNCDbg::SourceFileMap

#endif // DEBUGINFO_SOURCEFILEMAP_H
