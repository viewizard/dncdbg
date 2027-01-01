// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Windows implementation of utils/filesystem_win32.cpp.
#ifdef _WIN32

#include "unit-tests/utils/filesystem_test_util.h"
#include "utils/filesystem.h"
#include <cstddef>
#include <windows.h>

namespace
{

namespace fs = std::filesystem;
namespace util = FileSystemTestUtil;
using DNCDbg::GetBasename;
using DNCDbg::GetExeAbsPath;
using DNCDbg::GetTempDir;
using DNCDbg::IsFullPath;
using DNCDbg::SetWorkDir;

// Windows accepts both '\' and '/' as path separators, and FileSystem::pathSeparator is '\'.
TEST(FileSystemWin32Test, PathSeparatorIsBackslash)
{
    EXPECT_EQ(DNCDbg::FileSystem::pathSeparator, '\\');
    EXPECT_EQ(DNCDbg::FileSystem::pathSeparatorSymbols, "/\\");
}

TEST(FileSystemWin32Test, GetBasenameAcceptsBothSeparators)
{
    EXPECT_EQ(GetBasename("C:\\dir\\file.dll"), "file.dll");
    EXPECT_EQ(GetBasename("C:/dir/file.dll"), "file.dll");
    EXPECT_EQ(GetBasename("C:\\dir/sub\\file.dll"), "file.dll");
    EXPECT_EQ(GetBasename("dir\\"), "");
    EXPECT_EQ(GetBasename("dir/"), "");
    // The drive root leaves no file name either.
    EXPECT_EQ(GetBasename("C:\\"), "");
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
    const DWORD size = ::GetModuleFileNameA(nullptr, expected.data(), static_cast<DWORD>(expected.size()));
    ASSERT_GT(size, 0U) << "GetModuleFileNameA() failed, error " << ::GetLastError();
    // GetModuleFileNameA() truncates the path and returns nSize when the buffer is too small.
    ASSERT_LT(static_cast<size_t>(size), expected.size());
    expected.resize(size);

    EXPECT_EQ(GetExeAbsPath(), expected);
}

// GetTempDir() returns the directory reported by GetTempPathA(), which ends with a backslash.
TEST(FileSystemWin32Test, GetTempDirMatchesGetTempPath)
{
    std::string expected(MAX_PATH + 1, '\0');
    const DWORD size = ::GetTempPathA(static_cast<DWORD>(expected.size()), expected.data());
    ASSERT_GT(size, 0U) << "GetTempPathA() failed, error " << ::GetLastError();
    ASSERT_LT(static_cast<size_t>(size), expected.size());
    expected.resize(size);

    const std::string tempDir(GetTempDir());
    ASSERT_FALSE(tempDir.empty());
    EXPECT_EQ(tempDir, expected);
    EXPECT_EQ(tempDir.back(), '\\');
    EXPECT_TRUE(fs::is_directory(tempDir));
}

// SetWorkDir() returns true and changes the working directory for an existing directory.
TEST(FileSystemWin32Test, SetWorkDirChangesWorkingDirectory)
{
    const util::TestDirectory dir;
    const util::WorkDirGuard guard;

    EXPECT_TRUE(SetWorkDir(dir.Path().string()));
    EXPECT_EQ(fs::canonical(fs::current_path()), fs::canonical(dir.Path()));
}

// SetWorkDir() accepts a path with forward slashes, as the Windows API does.
TEST(FileSystemWin32Test, SetWorkDirAcceptsForwardSlashes)
{
    const util::TestDirectory dir;
    const util::WorkDirGuard guard;
    std::string forwardSlashes = dir.Path().string();
    for (char &c : forwardSlashes)
    {
        if (c == '\\')
        {
            c = '/';
        }
    }

    EXPECT_TRUE(SetWorkDir(forwardSlashes));
    EXPECT_EQ(fs::canonical(fs::current_path()), fs::canonical(dir.Path()));
}

// SetWorkDir() accepts a relative path, which is resolved against the current working directory.
TEST(FileSystemWin32Test, SetWorkDirAcceptsRelativePath)
{
    const util::TestDirectory dir;
    const util::WorkDirGuard guard;
    const fs::path subDir = dir.Path() / "sub";
    std::error_code ec;
    fs::create_directory(subDir, ec);
    ASSERT_FALSE(ec) << ec.message();
    fs::current_path(dir.Path(), ec);
    ASSERT_FALSE(ec) << ec.message();

    EXPECT_TRUE(SetWorkDir("sub"));
    EXPECT_EQ(fs::canonical(fs::current_path()), fs::canonical(subDir));
}

// SetWorkDir() returns false, and the working directory stays the same, for any path that cannot be entered.
TEST(FileSystemWin32Test, SetWorkDirFailsForPathThatCannotBeEntered)
{
    const util::TestDirectory dir;
    const fs::path file = util::CreateTestFile(dir.Path() / "regular_file.txt");
    const util::WorkDirGuard guard;
    const fs::path before = fs::current_path();

    EXPECT_FALSE(SetWorkDir((dir.Path() / "missing_directory").string()));
    EXPECT_FALSE(SetWorkDir(file.string()));
    EXPECT_FALSE(SetWorkDir(""));
    EXPECT_EQ(fs::current_path(), before);
}

// SetWorkDir() rejects every path of MAX_PATH characters or longer, without calling SetCurrentDirectoryA().
TEST(FileSystemWin32Test, SetWorkDirRejectsPathOfMaxPathLength)
{
    const fs::path before = fs::current_path();
    const std::string longPath(MAX_PATH, 'a');

    EXPECT_FALSE(SetWorkDir(longPath));
    EXPECT_EQ(fs::current_path(), before);
}

} // unnamed namespace

#endif // _WIN32
