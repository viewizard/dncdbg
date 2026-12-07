// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef _WIN32

#include "utils/filesystem.h"
#include <windows.h>
#include <algorithm>
#include <cstddef>

namespace dncdbg
{

// Function returns absolute path to currently running executable.
std::string GetExeAbsPath()
{
    // GetModuleFileNameA() truncates the path and returns nSize when the buffer is too small, without
    // reporting an error, so the buffer grows until the whole path fits.
    // 32767 is the maximum length of an extended-length path on Windows.
    static constexpr std::size_t maxLongPath = 32767;
    static const std::string result = []
        {
            std::string path(MAX_PATH, '\0');
            for (;;)
            {
                const DWORD size = ::GetModuleFileNameA(nullptr, path.data(), static_cast<DWORD>(path.size()));
                if (size == 0)
                {
                    return std::string{};
                }

                if (static_cast<std::size_t>(size) < path.size())
                {
                    path.resize(static_cast<std::size_t>(size));
                    return path;
                }

                if (path.size() >= maxLongPath)
                {
                    return std::string{};
                }
                path.resize(std::min(path.size() * 2, maxLongPath));
            }
        }();
    return result;
}

// Function returns path to directory, which should be used for creation of
// temporary files. Typically this is `/tmp` on Unix and something like
// `C:\Users\localuser\AppData\Local\Temp` on Windows.
std::string_view GetTempDir()
{
    // GetTempPathA() returns the required size (including the terminating null character) when the buffer
    // is too small, so the buffer is resized to that size and the call is repeated.
    static const std::string result = []
        {
            std::string path(MAX_PATH, '\0');
            DWORD size = GetTempPathA(static_cast<DWORD>(path.size()), path.data());
            if (static_cast<std::size_t>(size) >= path.size())
            {
                path.resize(static_cast<std::size_t>(size));
                size = GetTempPathA(static_cast<DWORD>(path.size()), path.data());
            }

            if (size == 0 || static_cast<std::size_t>(size) >= path.size())
            {
                return std::string{};
            }

            path.resize(static_cast<std::size_t>(size));
            return path;
        }();
    return result;
}

// Function changes current working directory. Return value is `false` in case of error.
bool SetWorkDir(const std::string &path)
{
    // In the ANSI version of this function, the name is limited to MAX_PATH characters.
    // https://docs.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-setcurrentdirectory
    if (path.size() >= MAX_PATH)
    {
        return false;
    }

    return SetCurrentDirectoryA(path.c_str());
}

} // namespace dncdbg

#endif // _WIN32
