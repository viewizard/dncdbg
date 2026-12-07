// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef FEATURE_PAL

#if (defined(__APPLE__) && defined(__MACH__))
#include <mach-o/dyld.h>
#endif

#include "utils/filesystem.h"
#include <array>
#include <climits> // PATH_MAX NOLINT(misc-include-cleaner)
#include <cstdlib>
#include <unistd.h>

namespace dncdbg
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
    return {buffer.data(), r < 0 ? 0 : r};
}
#endif

} // unnamed namespace

// Function returns absolute path to currently running executable.
std::string GetExeAbsPath()
{
    static const std::string result(GetExePathImpl());
    return result;
}

// Function returns path to directory, which should be used for creation of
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

// Function changes current working directory. Return value is `false` in case of error.
bool SetWorkDir(const std::string &path)
{
    return chdir(path.c_str()) == 0;
}

} // namespace dncdbg

#endif // FEATURE_PAL
