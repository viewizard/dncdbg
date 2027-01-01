// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The path helpers of utils/filesystem.cpp that behave the same on every OS are covered here, so this file is
// built and run on every platform. The parts of the API that depend on the separator set
// (FileSystem::pathSeparator, IsFullPath(), GetBasename()) and on the OS API (GetExeAbsPath(), GetTempDir(),
// SetWorkDir()) are tested in filesystem_unix_test.cpp (macOS, Linux) and filesystem_win32_test.cpp (Windows).

#include "utils/filesystem.h"
#include <filesystem>
#include <gtest/gtest.h>

namespace
{

namespace fs = std::filesystem;
using DNCDbg::GetExeAbsPath;
using DNCDbg::GetFileName;
using DNCDbg::GetParentPath;
using DNCDbg::IsFullPath;
using DNCDbg::RemoveExtension;

TEST(FileSystemTest, GetFileNameReturnsLastComponent)
{
    EXPECT_EQ(GetFileName("file.dll"), "file.dll");
    EXPECT_EQ(GetFileName("/usr/lib/file.dll"), "file.dll");
    EXPECT_EQ(GetFileName("dir\\sub\\file.dll"), "file.dll");
    EXPECT_EQ(GetFileName("C:\\dir/sub\\file.dll"), "file.dll");
}

TEST(FileSystemTest, GetFileNameOfEmptyAndDirectoryPaths)
{
    EXPECT_EQ(GetFileName(""), "");
    // A trailing separator leaves no file name.
    EXPECT_EQ(GetFileName("/"), "");
    EXPECT_EQ(GetFileName("dir/"), "");
    EXPECT_EQ(GetFileName("dir\\"), "");
}

TEST(FileSystemTest, GetParentPathReturnsDirectoryWithTrailingSeparator)
{
    EXPECT_EQ(GetParentPath("/file.dll"), "/");
    EXPECT_EQ(GetParentPath("dir/file.dll"), "dir/");
    EXPECT_EQ(GetParentPath("dir\\file.dll"), "dir\\");
    EXPECT_EQ(GetParentPath("C:\\dir\\sub\\file.dll"), "C:\\dir\\sub\\");
    EXPECT_EQ(GetParentPath("/usr/lib/libfoo.so"), "/usr/lib/");
    // The drive root is the parent of a file in the root directory.
    EXPECT_EQ(GetParentPath("C:\\file.dll"), "C:\\");
}

TEST(FileSystemTest, GetParentPathOfPathWithoutDirectory)
{
    // A bare file name or an empty path has no parent directory part.
    EXPECT_EQ(GetParentPath(""), "");
    EXPECT_EQ(GetParentPath("file.dll"), "");
    // The root, and any path that consists only of separators, has no parent directory part either.
    EXPECT_EQ(GetParentPath("/"), "");
    EXPECT_EQ(GetParentPath("//"), "");
}

TEST(FileSystemTest, GetParentPathOfPathWithTrailingSeparators)
{
    // A trailing separator belongs to the last directory name, so the parent of "dir/sub/" is "dir/".
    EXPECT_EQ(GetParentPath("dir/sub/"), "dir/");
    EXPECT_EQ(GetParentPath("dir/sub\\"), "dir/");
    // Several trailing separators are all skipped.
    EXPECT_EQ(GetParentPath("dir/sub//"), "dir/");
    EXPECT_EQ(GetParentPath("dir/sub\\/\\"), "dir/");
    EXPECT_EQ(GetParentPath("/usr/lib//"), "/usr/");
    // The parent of a top-level relative directory is the current directory, i.e. an empty path.
    EXPECT_EQ(GetParentPath("dir/"), "");
    EXPECT_EQ(GetParentPath("dir//"), "");
}

TEST(FileSystemTest, RemoveExtensionStripsLastExtension)
{
    EXPECT_EQ(RemoveExtension("file.dll"), "file");
    EXPECT_EQ(RemoveExtension("file.tar.gz"), "file.tar");
    EXPECT_EQ(RemoveExtension("file."), "file");
    EXPECT_EQ(RemoveExtension("..x"), ".");
}

TEST(FileSystemTest, RemoveExtensionKeepsNameWithoutExtension)
{
    EXPECT_EQ(RemoveExtension(""), "");
    EXPECT_EQ(RemoveExtension("file"), "file");
    // A leading dot starts a hidden file name, not an extension.
    EXPECT_EQ(RemoveExtension(".bashrc"), ".bashrc");
    EXPECT_EQ(RemoveExtension(".hidden.txt"), ".hidden");
    EXPECT_EQ(RemoveExtension("."), ".");
    EXPECT_EQ(RemoveExtension(".."), "..");
}

TEST(FileSystemTest, RemoveExtensionIgnoresDotsInDirectoryNames)
{
    EXPECT_EQ(RemoveExtension("dir.v1/file"), "dir.v1/file");
    EXPECT_EQ(RemoveExtension("dir.v1/file.txt"), "dir.v1/file");
    EXPECT_EQ(RemoveExtension("dir.v1\\file.txt"), "dir.v1\\file");
    EXPECT_EQ(RemoveExtension("dir.v1/.hidden"), "dir.v1/.hidden");
    // A trailing separator leaves an empty file name, which has no extension.
    EXPECT_EQ(RemoveExtension("file.d/"), "file.d/");
}

TEST(FileSystemTest, IsFullPathDetectsDirectoryPart)
{
    EXPECT_FALSE(IsFullPath(""));
    EXPECT_FALSE(IsFullPath("file.dll"));
    EXPECT_TRUE(IsFullPath("/file.dll"));
    EXPECT_TRUE(IsFullPath("dir/file.dll"));
    EXPECT_TRUE(IsFullPath("dir/"));
}

TEST(FileSystemTest, GetExeAbsPathReturnsAbsolutePathOfTestExecutable)
{
    const std::string exePath = GetExeAbsPath();
    ASSERT_FALSE(exePath.empty());
    EXPECT_TRUE(IsFullPath(exePath));
    const fs::path path(exePath);
    EXPECT_TRUE(path.is_absolute());
    EXPECT_TRUE(fs::is_regular_file(path));
    EXPECT_EQ(path.stem().string(), "dncdbg_unit_tests");
}

TEST(FileSystemTest, GetExeAbsPathIsStableAcrossCalls)
{
    EXPECT_EQ(GetExeAbsPath(), GetExeAbsPath());
}

} // unnamed namespace
