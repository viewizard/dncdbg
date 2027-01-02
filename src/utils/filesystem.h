// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UTILS_FILESYSTEM_H
#define UTILS_FILESYSTEM_H

#include <string>
#include <string_view>

namespace DNCDbg
{

namespace FileSystem
{
#ifdef FEATURE_PAL
inline constexpr char pathSeparator = '/';
inline constexpr std::string_view pathSeparatorSymbols("/");
#else
inline constexpr char pathSeparator = '\\';
inline constexpr std::string_view pathSeparatorSymbols("/\\");
#endif
} // namespace FileSystem

// Function returns the absolute path to the currently running executable.
std::string GetExeAbsPath();

// Function returns only the file name part of the full path. Only the path separators of the current OS split
// the path, so a backslash is an ordinary file name character on Unix. A path that ends with a separator has no
// file name, so an empty string is returned for it.
std::string GetBasename(const std::string &path);

// Function changes the current working directory. The return value is `false` in case of error.
bool SetWorkDir(const std::string &path);

// Function returns the path to the directory, which should be used for creation of
// temporary files. Typically this is `/tmp` on Unix and something like
// `C:\Users\localuser\AppData\Local\Temp` on Windows.
std::string_view GetTempDir();

// Function checks whether the given path contains directory names (strictly speaking, a path separator) or
// consists only of a file name. The return value is `true` if the argument is not the file name, but the path
// which includes directory names. Only the path separators of the current OS split the path.
bool IsFullPath(const std::string &path);

// Function returns only the file name part of the full path. Unlike GetBasename(), both '/' and '\\' are
// treated as separators on every platform. A path that ends with a separator has no file name, so an empty
// string is returned for it.
std::string GetFileName(const std::string &path);

// Function returns the path of the directory, which contains the last path component, with the trailing
// separator included. A path without a directory part and the root directory have an empty parent path.
std::string GetParentPath(const std::string &fullPath);

// Function removes the extension of the last path component. A dot in a directory name, a leading dot of a
// hidden file name and a name that consists of dots only (the "." and ".." names included) are not treated as
// an extension. A path that ends with a separator has no file name, so it is returned unchanged.
std::string RemoveExtension(const std::string &fileName);

} // namespace DNCDbg

#endif // UTILS_FILESYSTEM_H
