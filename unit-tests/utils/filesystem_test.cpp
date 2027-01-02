// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The parts of utils/filesystem.cpp that behave the same on every OS are covered here, so this file is built and
// run on every platform. The behavior that depends on the path separators of the current OS
// (FileSystem::pathSeparator, FileSystem::pathSeparatorSymbols, and the GetBasename() and IsFullPath() calls that
// use them) and the OS-specific implementations of GetExeAbsPath(), GetTempDir() and SetWorkDir() are tested in
// filesystem_unix_test.cpp (macOS, Linux) and filesystem_win32_test.cpp (Windows).

#include "utils/filesystem.h"
#include <array>
#include <filesystem>
#include <gtest/gtest.h>

namespace
{

namespace fs = std::filesystem;
using DNCDbg::GetBasename;
using DNCDbg::GetExeAbsPath;
using DNCDbg::GetFileName;
using DNCDbg::GetParentPath;
using DNCDbg::GetTempDir;
using DNCDbg::IsFullPath;
using DNCDbg::RemoveExtension;

// GetFileName() accepts both separators on every platform, so a path written on one OS is handled the same way
// on another one.
TEST(FileSystemTest, GetFileNameReturnsLastComponent)
{
    EXPECT_EQ(GetFileName("file.dll"), "file.dll");
    EXPECT_EQ(GetFileName("/usr/lib/file.dll"), "file.dll");
    EXPECT_EQ(GetFileName("dir\\sub\\file.dll"), "file.dll");
    EXPECT_EQ(GetFileName("C:\\dir/sub\\file.dll"), "file.dll");
    // An empty path component between two separators does not change the file name.
    EXPECT_EQ(GetFileName("dir//sub\\file.dll"), "file.dll");
    // The last component of a universal naming convention (UNC) path is the file name as well.
    EXPECT_EQ(GetFileName("\\\\server\\share\\file.dll"), "file.dll");
    // The share name is the last component of a UNC path without a file name.
    EXPECT_EQ(GetFileName("\\\\server\\share"), "share");
    // A drive letter is not a separator, so a drive-relative path is a file name without a directory part.
    EXPECT_EQ(GetFileName("C:file.dll"), "C:file.dll");
    // An extended-length path is split at its separators like any other path.
    EXPECT_EQ(GetFileName("\\\\?\\C:\\dir\\file.dll"), "file.dll");
    // The "." and ".." names are returned as they are, without normalization, with and without a directory part.
    EXPECT_EQ(GetFileName("."), ".");
    EXPECT_EQ(GetFileName(".."), "..");
    EXPECT_EQ(GetFileName("dir/."), ".");
    EXPECT_EQ(GetFileName("dir/.."), "..");
    EXPECT_EQ(GetFileName("dir\\.."), "..");
}

// A path that ends with a separator or consists of separators only has no file name to return.
TEST(FileSystemTest, GetFileNameOfEmptyAndDirectoryPaths)
{
    EXPECT_EQ(GetFileName(""), "");
    // A trailing separator leaves no file name.
    EXPECT_EQ(GetFileName("/"), "");
    EXPECT_EQ(GetFileName("\\"), "");
    EXPECT_EQ(GetFileName("dir/"), "");
    EXPECT_EQ(GetFileName("dir\\"), "");
    EXPECT_EQ(GetFileName("/usr/lib/"), "");
    EXPECT_EQ(GetFileName("dir/sub//"), "");
    // A universal naming convention (UNC) path that ends with a separator has no file name either.
    EXPECT_EQ(GetFileName("\\\\server\\share\\"), "");
    // A path that consists only of separators of both kinds has no file name either.
    EXPECT_EQ(GetFileName("\\/"), "");
}

// GetParentPath() returns the directory that contains the last path component, with the trailing separator
// included.
TEST(FileSystemTest, GetParentPathReturnsDirectoryWithTrailingSeparator)
{
    EXPECT_EQ(GetParentPath("/file.dll"), "/");
    EXPECT_EQ(GetParentPath("dir/file.dll"), "dir/");
    EXPECT_EQ(GetParentPath("dir\\file.dll"), "dir\\");
    EXPECT_EQ(GetParentPath("C:\\dir\\sub\\file.dll"), "C:\\dir\\sub\\");
    EXPECT_EQ(GetParentPath("/usr/lib/libfoo.so"), "/usr/lib/");
    // The drive root is the parent of a file in the root directory.
    EXPECT_EQ(GetParentPath("C:\\file.dll"), "C:\\");
    // Separators of both kinds may be mixed in the same path, and the result keeps them as they are.
    EXPECT_EQ(GetParentPath("C:/dir/file.dll"), "C:/dir/");
    EXPECT_EQ(GetParentPath("/usr\\lib/sub\\file.dll"), "/usr\\lib/sub\\");
    // A universal naming convention (UNC) path keeps the server and the share in the parent path.
    EXPECT_EQ(GetParentPath("\\\\server\\share\\file.dll"), "\\\\server\\share\\");
    // An extended-length path keeps its prefix in the parent path.
    EXPECT_EQ(GetParentPath("\\\\?\\C:\\dir\\file.dll"), "\\\\?\\C:\\dir\\");
    // Every directory component of a nested path is kept.
    EXPECT_EQ(GetParentPath("a/b/c"), "a/b/");
    // An empty path component between two separators is kept in the parent path.
    EXPECT_EQ(GetParentPath("dir//file.dll"), "dir//");
    // The last component of a directory path is skipped as well, so the parent of a directory is the directory
    // that contains it.
    EXPECT_EQ(GetParentPath("/usr"), "/");
    EXPECT_EQ(GetParentPath("C:\\dir"), "C:\\");
    // The "." and ".." directory components are returned as they are, without normalization.
    EXPECT_EQ(GetParentPath("./file.dll"), "./");
    EXPECT_EQ(GetParentPath("../file.dll"), "../");
    EXPECT_EQ(GetParentPath("dir/./file.dll"), "dir/./");
}

// An empty path, a bare file name and any path without a directory part have an empty parent path.
TEST(FileSystemTest, GetParentPathOfPathWithoutDirectory)
{
    // A bare file name or an empty path has no parent directory part.
    EXPECT_EQ(GetParentPath(""), "");
    EXPECT_EQ(GetParentPath("file.dll"), "");
    // The "." and ".." names without a directory part have no parent directory either.
    EXPECT_EQ(GetParentPath("."), "");
    EXPECT_EQ(GetParentPath(".."), "");
    // A drive letter is not a separator, so a drive-relative path has no parent directory part.
    EXPECT_EQ(GetParentPath("C:file.dll"), "");
    // The root of a drive, the root of the file system and any path that consists only of separators have no
    // parent directory part either.
    EXPECT_EQ(GetParentPath("/"), "");
    EXPECT_EQ(GetParentPath("//"), "");
    EXPECT_EQ(GetParentPath("\\"), "");
    EXPECT_EQ(GetParentPath("C:\\"), "");
    EXPECT_EQ(GetParentPath("C:/"), "");
}

// A trailing separator belongs to the last directory name, so it is skipped together with the name itself.
TEST(FileSystemTest, GetParentPathOfPathWithTrailingSeparators)
{
    EXPECT_EQ(GetParentPath("dir/sub/"), "dir/");
    EXPECT_EQ(GetParentPath("dir/sub\\"), "dir/");
    // Several trailing separators are all skipped.
    EXPECT_EQ(GetParentPath("dir/sub//"), "dir/");
    EXPECT_EQ(GetParentPath("dir/sub\\/\\"), "dir/");
    EXPECT_EQ(GetParentPath("/usr/lib//"), "/usr/");
    // The network share of a universal naming convention (UNC) path is the last directory name, so its parent
    // path is the server part.
    EXPECT_EQ(GetParentPath("\\\\server\\share\\"), "\\\\server\\");
    // The parent of a top-level relative directory is the current directory, i.e. an empty path.
    EXPECT_EQ(GetParentPath("dir/"), "");
    EXPECT_EQ(GetParentPath("dir//"), "");
    // The "." and ".." names are directory names as well, so the parent of such a path is the directory that
    // contains them.
    EXPECT_EQ(GetParentPath("dir/./"), "dir/");
    EXPECT_EQ(GetParentPath("dir/../"), "dir/");
    // A name that consists of dots only is a directory name as well.
    EXPECT_EQ(GetParentPath("dir/..."), "dir/");
}

// The parent path keeps the trailing separator, so the parent path and the file name put together give back the
// path of a file.
TEST(FileSystemTest, GetParentPathAndGetFileNameReconstructFilePath)
{
    constexpr std::array<const char *, 8> paths{"/file.dll",         "/usr/lib/file.dll", "dir\\sub\\file.dll",
                                                "C:\\dir\\file.dll", "C:/dir/file.dll",   "file.dll",
                                                "C:file.dll",        "dir/sub/./file.dll"};
    for (const char *pPath : paths)
    {
        const std::string path(pPath);
        EXPECT_EQ(GetParentPath(path) + GetFileName(path), pPath) << path;
    }
}

// Only the last dot of the last path component starts an extension.
TEST(FileSystemTest, RemoveExtensionStripsLastExtension)
{
    EXPECT_EQ(RemoveExtension("file.dll"), "file");
    EXPECT_EQ(RemoveExtension("file.tar.gz"), "file.tar");
    EXPECT_EQ(RemoveExtension("file."), "file");
    EXPECT_EQ(RemoveExtension("file..txt"), "file.");
    EXPECT_EQ(RemoveExtension("..x"), ".");
    // A versioned shared library name has the version as its extension.
    EXPECT_EQ(RemoveExtension("/usr/lib/libfoo.so.1"), "/usr/lib/libfoo.so");
}

// A name without a dot, a hidden file name and a name that consists of dots only have no extension to remove.
TEST(FileSystemTest, RemoveExtensionKeepsNameWithoutExtension)
{
    EXPECT_EQ(RemoveExtension(""), "");
    EXPECT_EQ(RemoveExtension("file"), "file");
    // A leading dot starts a hidden file name, not an extension.
    EXPECT_EQ(RemoveExtension(".bashrc"), ".bashrc");
    EXPECT_EQ(RemoveExtension(".hidden.txt"), ".hidden");
    EXPECT_EQ(RemoveExtension("."), ".");
    EXPECT_EQ(RemoveExtension(".."), "..");
    // The dots are the whole name of these paths, so no part of them is an extension.
    EXPECT_EQ(RemoveExtension("..."), "...");
    EXPECT_EQ(RemoveExtension("dir/..."), "dir/...");
    // A "." or a ".." name of the last path component is not an extension either.
    EXPECT_EQ(RemoveExtension("dir/."), "dir/.");
    EXPECT_EQ(RemoveExtension("dir/.."), "dir/..");
    EXPECT_EQ(RemoveExtension("dir\\.."), "dir\\..");
}

// Dots and separators of a directory part are never treated as a file name extension.
TEST(FileSystemTest, RemoveExtensionIgnoresDotsInDirectoryNames)
{
    EXPECT_EQ(RemoveExtension("dir.v1/file"), "dir.v1/file");
    EXPECT_EQ(RemoveExtension("dir.v1/file.txt"), "dir.v1/file");
    EXPECT_EQ(RemoveExtension("dir.v1/file.tar.gz"), "dir.v1/file.tar");
    EXPECT_EQ(RemoveExtension("dir.v1\\file.txt"), "dir.v1\\file");
    EXPECT_EQ(RemoveExtension("dir.v1/.hidden"), "dir.v1/.hidden");
    // A hidden directory name is a directory part as well, so its dot is kept together with the name.
    EXPECT_EQ(RemoveExtension(".hidden/file"), ".hidden/file");
    EXPECT_EQ(RemoveExtension(".hidden/file.txt"), ".hidden/file");
    // The trailing dot of a file name is an extension separator, even when the directory part contains dots as
    // well.
    EXPECT_EQ(RemoveExtension("dir.v1/file."), "dir.v1/file");
}

// A path that ends with a separator has no file name, so there is no extension to remove either.
TEST(FileSystemTest, RemoveExtensionKeepsPathEndingWithSeparator)
{
    EXPECT_EQ(RemoveExtension("/"), "/");
    EXPECT_EQ(RemoveExtension("\\\\"), "\\\\");
    EXPECT_EQ(RemoveExtension("dir/"), "dir/");
    EXPECT_EQ(RemoveExtension("dir\\"), "dir\\");
    EXPECT_EQ(RemoveExtension("dir/sub/"), "dir/sub/");
    // Dots of the directory names are kept together with the separators.
    EXPECT_EQ(RemoveExtension("dir.v1/"), "dir.v1/");
    EXPECT_EQ(RemoveExtension("file.d/"), "file.d/");
}

// The path helpers work with bytes, so a multi-byte UTF-8 name is split and shortened at the ASCII separators and
// dots only.
TEST(FileSystemTest, PathHelpersKeepUtf8NamesIntact)
{
    constexpr const char *pFilePath = "/tmp/файл.dll";
    EXPECT_EQ(GetFileName(pFilePath), "файл.dll");
    EXPECT_EQ(GetParentPath(pFilePath), "/tmp/");
    EXPECT_EQ(RemoveExtension(pFilePath), "/tmp/файл");

    constexpr const char *pDataFilePath = "/tmp/файл.данных";
    EXPECT_EQ(GetFileName(pDataFilePath), "файл.данных");
    EXPECT_EQ(RemoveExtension(pDataFilePath), "/tmp/файл");

    // A multi-byte directory name is kept unchanged as well.
    constexpr const char *pNestedFilePath = "/tmp/файл/данных.dll";
    EXPECT_EQ(GetFileName(pNestedFilePath), "данных.dll");
    EXPECT_EQ(GetParentPath(pNestedFilePath), "/tmp/файл/");
    EXPECT_EQ(RemoveExtension(pNestedFilePath), "/tmp/файл/данных");
}

// A file name has no directory part, while a path that contains a separator of the current OS has one.
TEST(FileSystemTest, IsFullPathDetectsDirectoryPart)
{
    EXPECT_FALSE(IsFullPath(""));
    EXPECT_FALSE(IsFullPath("file.dll"));
    // Dots of a file name do not start a directory part.
    EXPECT_FALSE(IsFullPath("file.with.dots.dll"));
    EXPECT_TRUE(IsFullPath("/file.dll"));
    EXPECT_TRUE(IsFullPath("dir/file.dll"));
    EXPECT_TRUE(IsFullPath("dir//file.dll"));
    EXPECT_TRUE(IsFullPath("dir/"));
    // A path that consists of separators only is a directory part as well.
    EXPECT_TRUE(IsFullPath("/"));
    EXPECT_TRUE(IsFullPath("//"));
}

// GetBasename() splits the path at the separators of the current OS, while GetFileName() accepts both separator
// kinds, so the two agree on a path that is written with the separators of the current OS. The separator values
// themselves are checked by the platform-specific tests.
TEST(FileSystemTest, GetBasenameMatchesGetFileNameOnNativeSeparator)
{
    const std::string separator(1, DNCDbg::FileSystem::pathSeparator);
    const std::string path = "dir" + separator + "sub" + separator + "file.dll";
    EXPECT_TRUE(IsFullPath(path));
    EXPECT_EQ(GetBasename(path), GetFileName(path));
    EXPECT_EQ(GetFileName(path), "file.dll");
}

// GetExeAbsPath() returns the full path of the executable that runs the tests. The platform-specific details are
// checked by the tests that compare the result with the OS API.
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

// The path of the running executable cannot change, so every call returns the same value.
TEST(FileSystemTest, GetExeAbsPathIsStableAcrossCalls)
{
    EXPECT_EQ(GetExeAbsPath(), GetExeAbsPath());
}

// The path helpers split the real path of the running executable the same way as the standard library does.
TEST(FileSystemTest, PathHelpersMatchStandardLibraryOnExeAbsPath)
{
    const std::string exePath = GetExeAbsPath();
    ASSERT_FALSE(exePath.empty());
    const fs::path path(exePath);

    const std::string fileName = GetFileName(exePath);
    EXPECT_EQ(fileName, path.filename().string());
    // The parent path keeps the trailing separator, so the two parts put together give back the original path.
    const std::string parentPath = GetParentPath(exePath);
    EXPECT_EQ(parentPath + fileName, exePath);
    EXPECT_TRUE(fs::is_directory(parentPath));
    // RemoveExtension() removes the extension of the executable file the same way as the standard library.
    EXPECT_EQ(RemoveExtension(exePath), (path.parent_path() / path.stem()).string());
}

// GetTempDir() reads the environment only once and keeps the result for the lifetime of the process, so every
// call returns the same path. The way the result is obtained from the environment is checked by the tests of the
// platform-specific implementations.
TEST(FileSystemTest, GetTempDirIsStableAcrossCalls)
{
    const std::string_view tempDir = GetTempDir();
    ASSERT_FALSE(tempDir.empty());
    EXPECT_EQ(GetTempDir(), tempDir);
}

} // unnamed namespace
