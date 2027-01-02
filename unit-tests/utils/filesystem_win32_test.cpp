// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The Windows implementation of utils/filesystem_win32.cpp.
#ifdef _WIN32

#include "unit-tests/utils/filesystem_test_util.h"
#include <algorithm>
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

// GetBasename() returns the part of the path after the last separator of either kind.
TEST(FileSystemWin32Test, GetBasenameAcceptsBothSeparators)
{
    EXPECT_EQ(GetBasename("C:\\dir\\file.dll"), "file.dll");
    EXPECT_EQ(GetBasename("C:/dir/file.dll"), "file.dll");
    EXPECT_EQ(GetBasename("C:\\dir/sub\\file.dll"), "file.dll");
    EXPECT_EQ(GetBasename("\\\\server\\share\\file.dll"), "file.dll");
    // The share name is the last component of a universal naming convention (UNC) path without a file name.
    EXPECT_EQ(GetBasename("\\\\server\\share"), "share");
    // A drive letter is not a separator, so a drive-relative path has no directory part to split at.
    EXPECT_EQ(GetBasename("C:file.dll"), "C:file.dll");
    // An extended-length path is split at its separators like any other path.
    EXPECT_EQ(GetBasename("\\\\?\\C:\\dir\\file.dll"), "file.dll");
    EXPECT_EQ(GetBasename("dir\\"), "");
    EXPECT_EQ(GetBasename("dir/"), "");
    // The drive root and a path that consists of separators only have no file name either.
    EXPECT_EQ(GetBasename("C:\\"), "");
    EXPECT_EQ(GetBasename("\\"), "");
    EXPECT_EQ(GetBasename("\\\\"), "");
    EXPECT_EQ(GetBasename(""), "");
    // A multi-byte UTF-8 file name is returned unchanged.
    EXPECT_EQ(GetBasename("C:\\tmp\\файл.dll"), "файл.dll");
}

// A separator of either kind starts a directory name on Windows.
TEST(FileSystemWin32Test, IsFullPathAcceptsBothSeparators)
{
    EXPECT_TRUE(IsFullPath("C:\\dir\\file.dll"));
    EXPECT_TRUE(IsFullPath("C:/dir/file.dll"));
    EXPECT_TRUE(IsFullPath("\\\\server\\share"));
    EXPECT_TRUE(IsFullPath("\\\\?\\C:\\dir\\file.dll"));
    EXPECT_TRUE(IsFullPath("dir\\file.dll"));
    EXPECT_TRUE(IsFullPath("dir/"));
    EXPECT_TRUE(IsFullPath("\\"));
    EXPECT_TRUE(IsFullPath("/"));
    EXPECT_FALSE(IsFullPath("file.dll"));
    EXPECT_FALSE(IsFullPath(""));
    // A drive letter alone is not a directory part: the function looks for a separator only.
    EXPECT_FALSE(IsFullPath("C:"));
    // A drive-relative path has no separator either, since the colon is not one.
    EXPECT_FALSE(IsFullPath("C:file.dll"));
}

// GetExeAbsPath() returns the full path of the test executable, as GetModuleFileNameA() reports it.
TEST(FileSystemWin32Test, GetExeAbsPathMatchesModuleFileName)
{
    // 32767 is the maximum length of an extended-length path on Windows.
    constexpr size_t maxLongPath = 32767;
    // GetModuleFileNameA() truncates the path and returns nSize when the buffer is too small, so the buffer grows
    // until the whole path fits.
    std::string expected(MAX_PATH, '\0');
    for (;;)
    {
        const DWORD size = ::GetModuleFileNameA(nullptr, expected.data(), static_cast<DWORD>(expected.size()));
        ASSERT_GT(size, 0U) << "GetModuleFileNameA() failed, error " << ::GetLastError();
        if (static_cast<size_t>(size) < expected.size())
        {
            expected.resize(size);
            break;
        }
        ASSERT_LT(expected.size(), maxLongPath) << "The path of the test executable is too long";
        expected.resize(std::min(expected.size() * 2, maxLongPath));
    }

    EXPECT_EQ(GetExeAbsPath(), expected);
}

// GetTempDir() returns the directory reported by GetTempPathA(), which ends with a backslash.
TEST(FileSystemWin32Test, GetTempDirMatchesGetTempPath)
{
    // GetTempPathA() returns the required buffer size when the buffer is too small, so the buffer grows until
    // the whole path fits.
    std::string expected(MAX_PATH, '\0');
    for (;;)
    {
        const DWORD size = ::GetTempPathA(static_cast<DWORD>(expected.size()), expected.data());
        ASSERT_GT(size, 0U) << "GetTempPathA() failed, error " << ::GetLastError();
        const bool fits = static_cast<size_t>(size) < expected.size();
        expected.resize(size);
        if (fits)
        {
            break;
        }
    }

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
    ASSERT_TRUE(dir.IsValid());
    const util::WorkDirGuard guard;

    ASSERT_TRUE(SetWorkDir(dir.Path().string()));
    EXPECT_TRUE(util::IsWorkDir(dir.Path()));

    // A trailing separator names the same directory, so it must be accepted as well.
    EXPECT_TRUE(SetWorkDir(dir.Path().string() + '\\'));
    EXPECT_TRUE(util::IsWorkDir(dir.Path()));
}

// SetWorkDir() accepts a path with forward slashes, as the Windows API does.
TEST(FileSystemWin32Test, SetWorkDirAcceptsForwardSlashes)
{
    const util::TestDirectory dir;
    ASSERT_TRUE(dir.IsValid());
    const util::WorkDirGuard guard;
    std::string forwardSlashes = dir.Path().string();
    std::replace(forwardSlashes.begin(), forwardSlashes.end(), '\\', '/');
    // The path of the temporary directory has separators, so the replacement leaves forward slashes only.
    ASSERT_EQ(forwardSlashes.find('\\'), std::string::npos);
    ASSERT_NE(forwardSlashes.find('/'), std::string::npos);

    EXPECT_TRUE(SetWorkDir(forwardSlashes));
    EXPECT_TRUE(util::IsWorkDir(dir.Path()));
}

// SetWorkDir() accepts a relative path, which is resolved against the current working directory.
TEST(FileSystemWin32Test, SetWorkDirAcceptsRelativePath)
{
    const util::TestDirectory dir;
    ASSERT_TRUE(dir.IsValid());
    const util::WorkDirGuard guard;
    const fs::path subDir = dir.Path() / "sub";
    std::error_code ec;
    fs::create_directory(subDir, ec);
    ASSERT_FALSE(ec) << "Unable to create " << subDir.u8string() << ": " << ec.message();
    fs::current_path(dir.Path(), ec);
    ASSERT_FALSE(ec) << "Unable to change the working directory to " << dir.Path().u8string() << ": " << ec.message();

    EXPECT_TRUE(SetWorkDir("sub"));
    EXPECT_TRUE(util::IsWorkDir(subDir));

    // The "." component names the current working directory, and the ".." component its parent.
    EXPECT_TRUE(SetWorkDir("."));
    EXPECT_TRUE(util::IsWorkDir(subDir));
    EXPECT_TRUE(SetWorkDir(".."));
    EXPECT_TRUE(util::IsWorkDir(dir.Path()));
}

// SetWorkDir() resolves a symbolic link, so the working directory becomes the directory the link points to.
// Creating a symbolic link requires the SeCreateSymbolicLinkPrivilege (an administrator account or Developer
// Mode), so the test is skipped when the operating system refuses to create the link.
TEST(FileSystemWin32Test, SetWorkDirFollowsSymbolicLink)
{
    const util::TestDirectory dir;
    ASSERT_TRUE(dir.IsValid());
    const util::WorkDirGuard guard;
    const fs::path targetDir = dir.Path() / "target";
    std::error_code ec;
    fs::create_directory(targetDir, ec);
    ASSERT_FALSE(ec) << "Unable to create " << targetDir.u8string() << ": " << ec.message();
    const fs::path linkPath = dir.Path() / "link";
    fs::create_directory_symlink(targetDir, linkPath, ec);
    if (ec)
    {
        GTEST_SKIP() << "Unable to create a symbolic link in " << dir.Path().u8string() << ": " << ec.message();
    }

    ASSERT_TRUE(SetWorkDir(linkPath.string()));
    EXPECT_TRUE(util::IsWorkDir(targetDir));
}

// SetWorkDir() returns false, and the working directory stays the same, for any path that cannot be entered.
TEST(FileSystemWin32Test, SetWorkDirFailsForPathThatCannotBeEntered)
{
    const util::TestDirectory dir;
    ASSERT_TRUE(dir.IsValid());
    const fs::path file = util::CreateTestFile(dir.Path() / "regular_file.txt");
    const util::WorkDirGuard guard;
    const fs::path before = fs::current_path();

    EXPECT_FALSE(SetWorkDir((dir.Path() / "missing_directory").string()));
    EXPECT_FALSE(SetWorkDir(file.string()));
    // A trailing separator does not turn a file into a directory.
    EXPECT_FALSE(SetWorkDir(file.string() + '\\'));
    // A directory cannot be entered through a path that goes below a regular file.
    EXPECT_FALSE(SetWorkDir((file / "sub_directory").string()));
    EXPECT_FALSE(SetWorkDir(""));
    EXPECT_TRUE(util::IsWorkDir(before));
}

// SetWorkDir() rejects every path of MAX_PATH characters or longer, without calling SetCurrentDirectoryA(). A path
// that fits the limit is passed to the API, which fails here, because no such directory exists.
TEST(FileSystemWin32Test, SetWorkDirRejectsPathOfMaxPathLengthOrLonger)
{
    const util::WorkDirGuard guard;
    const fs::path before = fs::current_path();

    EXPECT_FALSE(SetWorkDir(std::string(MAX_PATH, 'a')));
    EXPECT_FALSE(SetWorkDir(std::string(MAX_PATH + 1, 'a')));
    // The longest path that is not rejected by the length check itself.
    EXPECT_FALSE(SetWorkDir(std::string(MAX_PATH - 1, 'a')));
    EXPECT_TRUE(util::IsWorkDir(before));
}

} // unnamed namespace

#endif // _WIN32
