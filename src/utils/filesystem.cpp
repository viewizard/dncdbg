// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "utils/filesystem.h"

namespace dncdbg
{

namespace
{

// Both separator kinds are accepted on every platform, so the path helpers below behave the same everywhere.
constexpr std::string_view kPathSeparators{"/\\"};

} // unnamed namespace

// Function returns only file name part of the full path.
std::string GetBasename(const std::string &path)
{
    const size_t i = path.find_last_of(FileSystem::pathSeparatorSymbols);
    return i == std::string::npos ? path : path.substr(i + 1);
}

// Function checks, if given path contains directory names (strictly speaking,
// contains path separator) or consists only of a file name. Return value is `true`
// if argument is not the file name, but the path which includes directory names.
bool IsFullPath(const std::string &path)
{
    const size_t pos = path.find_last_of(FileSystem::pathSeparatorSymbols);
    return pos != std::string::npos;
}

std::string GetFileName(const std::string &path)
{
    const std::size_t i = path.find_last_of(kPathSeparators);
    return i == std::string::npos ? path : path.substr(i + 1);
}

std::string GetParentPath(const std::string &fullPath)
{
    // Trailing separators belong to the last directory name (e.g. "a/b/" is the directory "b"),
    // so they are skipped before searching for the separator that starts the last name.
    const std::size_t last = fullPath.find_last_not_of(kPathSeparators);
    if (last == std::string::npos)
    {
        return {};
    }

    const std::size_t found = fullPath.find_last_of(kPathSeparators, last);
    if (found == std::string::npos)
    {
        return {};
    }

    return fullPath.substr(0, found + 1);
}

std::string RemoveExtension(const std::string &fileName)
{
    // Only the last path component can have an extension. A dot in a directory name (e.g. "dir.v1/file"),
    // a leading dot of a hidden file name (e.g. ".bashrc") and the "." and ".." names have no extension.
    const std::size_t lastSeparator = fileName.find_last_of(kPathSeparators);
    const std::size_t nameStart = lastSeparator == std::string::npos ? 0 : lastSeparator + 1;
    const std::string_view name = std::string_view{fileName}.substr(nameStart);
    const std::size_t lastDot = name.find_last_of('.');
    if (lastDot == std::string_view::npos || lastDot == 0 || name == "..")
    {
        return fileName;
    }

    return fileName.substr(0, nameStart + lastDot);
}

} // namespace dncdbg
