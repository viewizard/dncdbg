// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef FEATURE_PAL

#if (defined(__APPLE__) && defined(__MACH__))
#include <mach-o/dyld.h>
#endif

#include "utils/filesystem.h"
#include <array>
#include <climits> // PATH_MAX NOLINT(misc-include-cleaner)
#include <cstdio>  // NOLINT(misc-include-cleaner) - unit tests related nolint
#include <cstdlib>
#include <unistd.h>

namespace DNCDbg
{

namespace
{

#if (defined(__APPLE__) && defined(__MACH__))
std::string GetExePathImpl()
{
    uint32_t lenActualPath = 0;
    if (_NSGetExecutablePath(nullptr, &lenActualPath) == -1)
    {
        // macOS places the actual path length in lenActualPath,
        // so re-attempt the operation
        std::string resizedPath(lenActualPath, '\0');
        if (_NSGetExecutablePath(resizedPath.data(), &lenActualPath) == 0)
        {
            // The path returned by _NSGetExecutablePath() may be relative or contain symbolic links,
            // so it is resolved to the absolute canonical path (as Linux does with /proc/self/exe).
            std::array<char, PATH_MAX> resolvedPath{};
            if (realpath(resizedPath.data(), resolvedPath.data()) != nullptr)
            {
                return resolvedPath.data();
            }
            return resizedPath.data();
        }
    }
    return {};
}
#elif defined(__linux__)
std::string GetExePathImpl()
{
    static const std::string selfLink("/proc/self/exe");
    std::array<char, PATH_MAX> buffer{};
    const ssize_t r = readlink(selfLink.c_str(), buffer.data(), PATH_MAX);
    // A negative result means that the path could not be read, so there is nothing to return.
    if (r < 0)
    {
        return {};
    }
    // The length is checked to be non-negative above, so the conversion to the unsigned size type is safe.
    return {buffer.data(), static_cast<size_t>(r)};
}
#endif

} // unnamed namespace

// Function returns the absolute path to the currently running executable.
std::string GetExeAbsPath()
{
    static const std::string result(GetExePathImpl());
    return result;
}

// Function returns the path to the directory, which should be used for creation of
// temporary files. Typically this is `/tmp` on Unix and something like
// `C:\Users\localuser\AppData\Local\Temp` on Windows.
std::string_view GetTempDir()
{
    const auto getTmpDir = []
    {
        // An empty TMPDIR is treated as unset, otherwise temporary files would be created in the working directory.
        const char *pPath = std::getenv("TMPDIR");
        if (pPath != nullptr && *pPath != '\0')
        {
            return pPath;
        }
        else
        {
            return P_tmpdir;
        }
    };

    static const std::string result{getTmpDir()};
    return result;
}

// Function changes the current working directory. The return value is `false` in case of error.
bool SetWorkDir(const std::string &path)
{
    return chdir(path.c_str()) == 0;
}

} // namespace DNCDbg

#endif // FEATURE_PAL
