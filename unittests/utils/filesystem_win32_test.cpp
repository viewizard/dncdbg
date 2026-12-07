// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Windows implementation of utils/filesystem_win32.cpp.
#ifdef _WIN32

#include "utils/filesystem.h"
#include "filesystem_test_util.h"
#include <gtest/gtest.h>
#include <windows.h>
#include <cstddef>
#include <filesystem>
#include <string>
#include <system_error>

namespace
{

using dncdbg::GetBasename;
using dncdbg::GetExeAbsPath;
using dncdbg::GetTempDir;
using dncdbg::IsFullPath;
using dncdbg::SetWorkDir;
namespace fs = std::filesystem;
namespace util = filesystem_test;

// Windows accepts both '\' and '/' as path separators, and FileSystem::pathSeparator is '\'.
TEST(FileSystemWin32Test, PathSeparatorIsBackslash)
{
    EXPECT_EQ(dncdbg::FileSystem::pathSeparator, '\\');
    EXPECT_EQ(dncdbg::FileSystem::pathSeparatorSymbols, "/\\");
}

TEST(FileSystemWin32Test, GetBasenameAcceptsBothSeparators)
{
    EXPECT_EQ(GetBasename("C:\\dir\\file.dll"), "file.dll");
    EXPECT_EQ(GetBasename("C:/dir/file.dll"), "file.dll");
    EXPECT_EQ(GetBasename("C:\\dir/sub\\file.dll"), "file.dll");
    EXPECT_EQ(GetBasename("dir\\"), "");
    EXPECT_EQ(GetBasename("dir/"), "");
}

TEST(FileSystemWin32Test, IsFullPathAcceptsBothSeparators)
{
    EXPECT_TRUE(IsFullPath("C:\\dir\\file.dll"));
    EXPECT_TRUE(IsFullPath("C:/dir/file.dll"));
    EXPECT_TRUE(IsFullPath("dir\\file.dll"));
    EXPECT_FALSE(IsFullPath("file.dll"));
}

// GetExeAbsPath() returns the full path of the test executable, as GetModuleFileNameA() reports it.
TEST(FileSystemWin32Test, GetExeAbsPathMatchesModuleFileName)
{
    std::string expected(MAX_PATH, '\0');
    DWORD size = ::GetModuleFileNameA(nullptr, expected.data(), static_cast<DWORD>(expected.size()));
    ASSERT_GT(size, 0U);
    ASSERT_LT(static_cast<std::size_t>(size), expected.size());
    expected.resize(size);

    EXPECT_EQ(GetExeAbsPath(), expected);
}

TEST(FileSystemWin32Test, GetExeAbsPathIsAbsoluteExistingFile)
{
    const std::string exePath = GetExeAbsPath();
    ASSERT_FALSE(exePath.empty());
    const fs::path path(exePath);
    EXPECT_TRUE(path.is_absolute());
    EXPECT_TRUE(fs::is_regular_file(path));
    EXPECT_TRUE(IsFullPath(exePath));
}

TEST(FileSystemWin32Test, GetExeAbsPathIsStableAcrossCalls)
{
    EXPECT_EQ(GetExeAbsPath(), GetExeAbsPath());
}

// GetTempDir() returns the directory reported by GetTempPathA(), which ends with a backslash.
TEST(FileSystemWin32Test, GetTempDirMatchesGetTempPath)
{
    std::string expected(MAX_PATH + 1, '\0');
    DWORD size = ::GetTempPathA(static_cast<DWORD>(expected.size()), expected.data());
    ASSERT_GT(size, 0U);
    ASSERT_LT(static_cast<std::size_t>(size), expected.size());
    expected.resize(size);

    EXPECT_EQ(GetTempDir(), expected);
    ASSERT_FALSE(GetTempDir().empty());
    EXPECT_EQ(GetTempDir().back(), '\\');
    EXPECT_TRUE(fs::is_directory(std::string(GetTempDir())));
}

// SetWorkDir() returns true and changes the working directory for an existing directory.
TEST(FileSystemWin32Test, SetWorkDirChangesWorkingDirectory)
{
    const fs::path dir = util::CreateTestDirectory();
    const fs::path before = fs::current_path();

    EXPECT_TRUE(SetWorkDir(dir.string()));
    EXPECT_EQ(fs::canonical(fs::current_path()), fs::canonical(dir));

    std::error_code ec;
    fs::current_path(before, ec);
    util::RemoveTestDirectory(dir);
}

// SetWorkDir() accepts a path with forward slashes, as the WinAPI does.
TEST(FileSystemWin32Test, SetWorkDirAcceptsForwardSlashes)
{
    const fs::path dir = util::CreateTestDirectory();
    const fs::path before = fs::current_path();
    std::string forwardSlashes = dir.string();
    for (char &c : forwardSlashes)
    {
        if (c == '\\')
        {
            c = '/';
        }
    }

    EXPECT_TRUE(SetWorkDir(forwardSlashes));
    EXPECT_EQ(fs::canonical(fs::current_path()), fs::canonical(dir));

    std::error_code ec;
    fs::current_path(before, ec);
    util::RemoveTestDirectory(dir);
}

// SetWorkDir() returns false, and the working directory stays the same, for any path that cannot be entered.
TEST(FileSystemWin32Test, SetWorkDirFailsForPathThatCannotBeEntered)
{
    const fs::path dir = util::CreateTestDirectory();
    const fs::path file = util::CreateTestFile(dir / "regular_file.txt");
    const fs::path before = fs::current_path();

    EXPECT_FALSE(SetWorkDir((dir / "missing_directory").string()));
    EXPECT_FALSE(SetWorkDir(file.string()));
    EXPECT_FALSE(SetWorkDir(""));
    EXPECT_EQ(fs::current_path(), before);

    util::RemoveTestDirectory(dir);
}

// SetWorkDir() rejects every path of MAX_PATH characters or longer, without calling SetCurrentDirectoryA().
TEST(FileSystemWin32Test, SetWorkDirRejectsPathNotShorterThanMaxPath)
{
    const fs::path before = fs::current_path();
    const std::string longPath(MAX_PATH, 'a');

    EXPECT_FALSE(SetWorkDir(longPath));
    EXPECT_EQ(fs::current_path(), before);
}

} // unnamed namespace

#endif // _WIN32
