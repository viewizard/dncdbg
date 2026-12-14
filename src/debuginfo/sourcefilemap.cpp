// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debuginfo/sourcefilemap.h"
#include <algorithm>
#include <utility>

namespace dncdbg::SourceFileMap
{

namespace
{

std::map<std::string, std::string> &GetMap()
{
    static std::map<std::string, std::string> sourceFileMap;
    return sourceFileMap;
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
    // The pointer refers to an entry of the static map, which is not modified during this call.
    const std::string *newPrefix = nullptr;

    for (const auto &[oldLocation, newLocation] : sourceFileMap)
    {
        // Find the largest possible prefix from source file map (for example, `/folder` and `/folder/folder2`, the
        // second must be used).
        if (oldLocation.size() <= oldPrefixSize ||
            // Check for prefix.
            path.size() < oldLocation.size() ||
            path.rfind(oldLocation, 0) != 0 || // Note, starts_with() is C++20, use rfind() for compatibility
            // In case this is part of path, not a file, delimiter must be the next symbol in path.
            (path.size() > oldLocation.size() &&
             path.at(oldLocation.size()) != '/' &&
             path.at(oldLocation.size()) != '\\'))
        {
            continue;
        }

        // File, just replace with new source file path.
        if (path.size() == oldLocation.size())
        {
            return newLocation;
        }

        oldPrefixSize = oldLocation.size();
        newPrefix = &newLocation;
    }

    // Not in source file map.
    if (newPrefix == nullptr)
    {
        return path;
    }

    // Find new delimiter and change delimiters to new one.
    const size_t posSlash = newPrefix->find('/');
    const size_t posBackslash = newPrefix->find('\\');
    char newDelimiter = '/';
    if ((posBackslash != std::string::npos && posSlash == std::string::npos) ||
        (posBackslash != std::string::npos && posSlash != std::string::npos && posBackslash < posSlash))
    {
        newDelimiter = '\\';
    }

    // Build the result with a single allocation: the new prefix followed by the rest of the path.
    std::string result;
    result.reserve(newPrefix->size() + path.size() - oldPrefixSize);
    result.append(*newPrefix);
    result.append(path, oldPrefixSize, std::string::npos);
    std::replace(result.begin() + static_cast<std::string::difference_type>(newPrefix->size()), result.end(),
                 newDelimiter == '/' ? '\\' : '/', newDelimiter);
    return result;
}

bool IsEmpty()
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

} // namespace dncdbg::SourceFileMap
