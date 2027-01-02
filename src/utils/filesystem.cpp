// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "utils/filesystem.h"

namespace DNCDbg
{

namespace
{

// GetFileName(), GetParentPath() and RemoveExtension() accept both separator kinds on every platform, so a path
// written on one OS is handled the same way on another one. GetBasename() and IsFullPath() use the separators of
// the current OS instead, because they work with paths of the local file system.
constexpr std::string_view pathSeparators{"/\\"};

// Returns the part of the path after the last separator of the given separator set. The path itself is returned
// when it contains no separator.
[[nodiscard]] std::string GetLastPathComponent(const std::string &path, std::string_view separators)
{
    const size_t separatorPos = path.find_last_of(separators);
    return separatorPos == std::string::npos ? path : path.substr(separatorPos + 1);
}

} // unnamed namespace

// Function returns only the file name part of the full path. Only the path separators of the current OS split
// the path, so a backslash is an ordinary file name character on Unix. A path that ends with a separator has no
// file name, so an empty string is returned for it.
std::string GetBasename(const std::string &path)
{
    return GetLastPathComponent(path, FileSystem::pathSeparatorSymbols);
}

// Function checks whether the given path contains directory names (strictly speaking, a path separator) or
// consists only of a file name. The return value is `true` if the argument is not the file name, but the path
// which includes directory names. Only the path separators of the current OS split the path.
bool IsFullPath(const std::string &path)
{
    return path.find_last_of(FileSystem::pathSeparatorSymbols) != std::string::npos;
}

// Function returns only the file name part of the full path. Unlike GetBasename(), both '/' and '\\' are
// treated as separators on every platform. A path that ends with a separator has no file name, so an empty
// string is returned for it.
std::string GetFileName(const std::string &path)
{
    return GetLastPathComponent(path, pathSeparators);
}

// Function returns the path of the directory, which contains the last path component, with the trailing
// separator included. A path without a directory part and the root directory have an empty parent path.
std::string GetParentPath(const std::string &fullPath)
{
    // Trailing separators belong to the last directory name (e.g. "a/b/" is the directory "b"),
    // so they are skipped before searching for the separator that starts the last name.
    const size_t lastNonSeparatorPos = fullPath.find_last_not_of(pathSeparators);
    if (lastNonSeparatorPos == std::string::npos)
    {
        return {};
    }

    const size_t separatorPos = fullPath.find_last_of(pathSeparators, lastNonSeparatorPos);
    if (separatorPos == std::string::npos)
    {
        return {};
    }

    return fullPath.substr(0, separatorPos + 1);
}

// Function removes the extension of the last path component. A dot in a directory name, a leading dot of a
// hidden file name and a name that consists of dots only (the "." and ".." names included) are not treated as
// an extension. A path that ends with a separator has no file name, so it is returned unchanged.
std::string RemoveExtension(const std::string &fileName)
{
    const size_t lastSeparatorPos = fileName.find_last_of(pathSeparators);
    const size_t nameStart = lastSeparatorPos == std::string::npos ? 0 : lastSeparatorPos + 1;
    const std::string_view name = std::string_view{fileName}.substr(nameStart);
    const size_t lastDotPos = name.find_last_of('.');
    const bool isDotsOnlyName = name.find_first_not_of('.') == std::string_view::npos;
    if (lastDotPos == std::string_view::npos || lastDotPos == 0 || isDotsOnlyName)
    {
        return fileName;
    }

    return fileName.substr(0, nameStart + lastDotPos);
}

} // namespace DNCDbg
