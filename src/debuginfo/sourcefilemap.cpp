// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debuginfo/sourcefilemap.h"
#include <algorithm>
#include <utility>

namespace DNCDbg::SourceFileMap
{

namespace
{

std::map<std::string, std::string> &GetMap()
{
    static std::map<std::string, std::string> sourceFileMap;
    return sourceFileMap;
}

// Returns the location size without the trailing delimiters, so `/folder`, `/folder/` and `/folder//` denote the
// same location. A location that consists of a single delimiter (the root) is kept as is.
size_t GetLocationSize(const std::string &location)
{
    size_t locationSize = location.size();
    while (locationSize > 1 && (location.at(locationSize - 1) == '/' || location.at(locationSize - 1) == '\\'))
    {
        --locationSize;
    }
    return locationSize;
}

} // unnamed namespace

std::string Path(const std::string &path)
{
    const std::map<std::string, std::string> &sourceFileMap = GetMap();
    if (sourceFileMap.empty())
    {
        return path;
    }

    // https://code.visualstudio.com/docs/csharp/debugger-settings#_source-file-map
    // It can either be a directory that has source files under it,
    // or a complete path to a source file (example: c:\foo\program.cs).

    size_t oldPrefixSize = 0;
    size_t newPrefixSize = 0;
    // The pointer refers to an entry of the static map, which is not modified during this call.
    const std::string *pNewPrefix = nullptr;

    for (const auto &[oldLocation, newLocation] : sourceFileMap)
    {
        // Trailing delimiters are not significant, so `C:\Dir1` and `C:\Dir1\` are the same location, and `C:\`
        // maps the whole drive.
        const size_t oldLocationSize = GetLocationSize(oldLocation);

        // Find the largest possible prefix from source file map (for example, `/folder` and `/folder/folder2`, the
        // second must be used).
        if (oldLocationSize <= oldPrefixSize ||
            // Check for prefix. Note, starts_with() is C++20, use compare() for compatibility.
            path.size() < oldLocationSize ||
            path.compare(0, oldLocationSize, oldLocation, 0, oldLocationSize) != 0 ||
            // In case this is part of path, not a file, delimiter must be the next symbol in path.
            (path.size() > oldLocationSize && path.at(oldLocationSize) != '/' && path.at(oldLocationSize) != '\\'))
        {
            continue;
        }

        // Complete path to a source file, just replace it with the new one.
        if (path.size() == oldLocationSize)
        {
            return newLocation;
        }

        oldPrefixSize = oldLocationSize;
        pNewPrefix = &newLocation;
        // Drop the trailing delimiters of the new location, otherwise they would double the delimiter at the join.
        newPrefixSize = GetLocationSize(newLocation);
    }

    // Not in source file map.
    if (pNewPrefix == nullptr)
    {
        return path;
    }

    // Build the result with a single allocation: the new prefix followed by the rest of the path.
    std::string result;
    result.reserve(newPrefixSize + path.size() - oldPrefixSize);
    result.append(*pNewPrefix, 0, newPrefixSize);
    result.append(path, oldPrefixSize, std::string::npos);

    // Change delimiters of the appended part to the delimiter used by the new location, which is its first
    // delimiter: `C:\Dir2` gives '\\', `/dir1` gives '/'. The new prefix itself is kept as provided by the user.
    const size_t firstDelimiterPos = pNewPrefix->find_first_of("/\\");
    const bool isBackslash = firstDelimiterPos != std::string::npos && (*pNewPrefix).at(firstDelimiterPos) == '\\';
    const char newDelimiter = isBackslash ? '\\' : '/';
    const char oldDelimiter = isBackslash ? '/' : '\\';
    std::replace(result.begin() + static_cast<std::string::difference_type>(newPrefixSize), result.end(), oldDelimiter,
                 newDelimiter);
    return result;
}

bool IsEmpty() noexcept
{
    return GetMap().empty();
}

// Note, this module intentionally has no Cleanup(): the map is protocol configuration
// provided by the `initialize` request (not re-sent on `restart`), so it must survive
// a debug session restart. SetSourceFileMap() always replaces the whole map, so the
// state can't go stale between sessions.
void SetSourceFileMap(std::map<std::string, std::string> &&map)
{
    GetMap() = std::move(map);
}

} // namespace DNCDbg::SourceFileMap
