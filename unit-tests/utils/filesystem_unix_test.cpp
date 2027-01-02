// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The POSIX implementation of utils/filesystem_unix.cpp is used on macOS and Linux.
#if defined(__APPLE__) || defined(__linux__)

#include "unit-tests/utils/filesystem_test_util.h"
#if (defined(__APPLE__) && defined(__MACH__))
#include <array>
#include <cstdint>
#include <mach-o/dyld.h>
#endif
#include <climits> // PATH_MAX NOLINT(misc-include-cleaner)
#include <cstdio>
#include <cstdlib>
#include <unistd.h>

namespace
{

namespace fs = std::filesystem;
namespace util = FileSystemTestUtil;
using DNCDbg::GetBasename;
using DNCDbg::GetExeAbsPath;
using DNCDbg::GetTempDir;
using DNCDbg::IsFullPath;
using DNCDbg::SetWorkDir;

// Exit codes of the death test children. A child reports a failed check with exitCodeFailedCheck, so the
// expectation of the parent process fails.
constexpr int exitCodeSuccess = 0;
constexpr int exitCodeFailedCheck = 1;

// Exits the death test child process with exitCodeSuccess when passed is true. Otherwise the message is written
// to the error stream, so the parent process reports it together with the failed expectation, and the child exits
// with exitCodeFailedCheck.
[[noreturn]] void ExitChild(bool passed, const std::string &message)
{
    if (passed)
    {
        ::_exit(exitCodeSuccess);
    }

    static_cast<void>(std::fwrite(message.data(), 1, message.size(), stderr));
    static_cast<void>(std::fputc('\n', stderr));
    // _exit() terminates the process without flushing the stream buffers, so the message is flushed explicitly.
    static_cast<void>(std::fflush(stderr));
    ::_exit(exitCodeFailedCheck);
}

// Builds the message that a death test child writes when GetTempDir() returns a value other than expected.
std::string TempDirMismatchMessage(std::string_view actual, std::string_view expected)
{
    return "GetTempDir() returned \"" + std::string(actual) + "\", expected \"" + std::string(expected) + "\"";
}

// Sets the TMPDIR environment variable of a death test child process. A child cannot report a failed setup with an
// assertion, so the failure is reported through ExitChild().
void SetTmpDirInChild(const char *pTmpDirValue)
{
    if (::setenv("TMPDIR", pTmpDirValue, 1) != 0)
    {
        ExitChild(false, "Unable to set the TMPDIR environment variable");
    }
}

// The result of GetExeAbsPath() is an absolute, canonical path: it has no symbolic links and no "." or ".."
// components (on Linux it is read from /proc/self/exe, on macOS it is resolved with realpath()).
TEST(FileSystemUnixTest, GetExeAbsPathIsCanonicalAbsolutePath)
{
    const std::string exePath = GetExeAbsPath();
    ASSERT_FALSE(exePath.empty());
    const fs::path path(exePath);
    EXPECT_TRUE(path.is_absolute());
    EXPECT_TRUE(fs::is_regular_file(path));
    EXPECT_EQ(fs::canonical(path), path);
    EXPECT_TRUE(IsFullPath(exePath));
}

#ifdef __linux__
// Linux reports the path of the running executable through a symbolic link, so GetExeAbsPath() is expected to
// return exactly the value of that link.
TEST(FileSystemUnixTest, GetExeAbsPathMatchesProcSelfExe)
{
    std::error_code ec;
    const fs::path procExe = fs::read_symlink("/proc/self/exe", ec);
    ASSERT_FALSE(ec) << ec.message();
    EXPECT_EQ(GetExeAbsPath(), procExe.string());
}
#endif // defined(__linux__)

#if (defined(__APPLE__) && defined(__MACH__))
// macOS reports the path of the running executable through dyld, and that path may be relative or contain
// symbolic links, so GetExeAbsPath() is expected to return the canonical path of the reported one.
TEST(FileSystemUnixTest, GetExeAbsPathMatchesResolvedExecutablePath)
{
    std::array<char, PATH_MAX> reportedPath{};
    auto reportedSize = static_cast<uint32_t>(reportedPath.size());
    ASSERT_EQ(::_NSGetExecutablePath(reportedPath.data(), &reportedSize), 0)
        << "Unable to get the path of the running executable";

    std::array<char, PATH_MAX> resolvedPath{};
    ASSERT_NE(::realpath(reportedPath.data(), resolvedPath.data()), nullptr)
        << "Unable to resolve the path of the running executable";

    EXPECT_EQ(GetExeAbsPath(), resolvedPath.data());
}
#endif // defined(__APPLE__) && defined(__MACH__)

// Unix uses '/' as the only path separator.
TEST(FileSystemUnixTest, PathSeparatorIsSlash)
{
    EXPECT_EQ(DNCDbg::FileSystem::pathSeparator, '/');
    EXPECT_EQ(DNCDbg::FileSystem::pathSeparatorSymbols, "/");
}

// On Unix a backslash is an ordinary file name character, so GetBasename() splits the path at the last '/' only.
TEST(FileSystemUnixTest, GetBasenameSplitsPathAtSlashOnly)
{
    EXPECT_EQ(GetBasename("dir\\file.dll"), "dir\\file.dll");
    // A trailing backslash is a part of the file name as well.
    EXPECT_EQ(GetBasename("dir\\"), "dir\\");
    // A path that consists of backslashes only is a file name too, since no separator is found in it.
    EXPECT_EQ(GetBasename("\\"), "\\");
    EXPECT_EQ(GetBasename("\\\\"), "\\\\");
    // A slash splits the path even when the directory part contains backslashes.
    EXPECT_EQ(GetBasename("dir\\sub/file.dll"), "file.dll");
    EXPECT_EQ(GetBasename("dir/file.dll"), "file.dll");
    EXPECT_EQ(GetBasename("/usr/lib/file.dll"), "file.dll");
    EXPECT_EQ(GetBasename("file.dll"), "file.dll");
    EXPECT_EQ(GetBasename(""), "");
    EXPECT_EQ(GetBasename("dir/"), "");
    EXPECT_EQ(GetBasename("dir//"), "");
    EXPECT_EQ(GetBasename("/usr/lib/"), "");
    // A path that consists of slashes only has no file name either.
    EXPECT_EQ(GetBasename("/"), "");
    EXPECT_EQ(GetBasename("///"), "");
    // The "." and ".." names are returned as they are, without normalization.
    EXPECT_EQ(GetBasename("."), ".");
    EXPECT_EQ(GetBasename("/usr/lib/.."), "..");
    // A multi-byte UTF-8 file name is returned unchanged.
    EXPECT_EQ(GetBasename("/tmp/файл.dll"), "файл.dll");
}

// A backslash does not start a directory name on Unix, so a path with backslashes has no directory part.
TEST(FileSystemUnixTest, IsFullPathAcceptsSlashOnly)
{
    EXPECT_FALSE(IsFullPath("dir\\file.dll"));
    EXPECT_FALSE(IsFullPath("dir\\"));
    EXPECT_FALSE(IsFullPath("\\"));
    EXPECT_FALSE(IsFullPath("file.dll"));
    EXPECT_TRUE(IsFullPath("dir/file.dll"));
    EXPECT_TRUE(IsFullPath("dir/"));
    EXPECT_TRUE(IsFullPath("/"));
}

// GetTempDir() returns the value of the TMPDIR environment variable, or the system temporary directory when the
// variable is not set or is empty. This test checks the value that the environment of the test process selects.
// The tests below change the environment, so they need a process where GetTempDir() has not been called yet and
// therefore run as death tests: gtest_main.cpp forces the "threadsafe" death test style, so a child process
// re-executes the test executable and runs only the death test, which sees a fresh GetTempDir(). A child created
// by fork() cannot be used for this, because the test process is multi-threaded (the test watchdog runs in a
// thread) and only async-signal-safe functions may be called in the child after fork(), while GetTempDir() reads
// the environment and allocates memory.
TEST(FileSystemUnixTest, GetTempDirMatchesEnvironment)
{
    const char *pTmpDirValue = std::getenv("TMPDIR");
    const bool isTmpDirSet = pTmpDirValue != nullptr && *pTmpDirValue != '\0';
    const std::string_view expected = isTmpDirSet ? std::string_view(pTmpDirValue) : std::string_view(P_tmpdir);
    EXPECT_EQ(GetTempDir(), expected);
}

// GetTempDir() returns the value of the TMPDIR environment variable unchanged, without normalizing the separators.
TEST(FileSystemUnixTest, GetTempDirUsesTmpDirVariable)
{
    EXPECT_EXIT(
        {
            constexpr const char *pTmpDirValue = "/dncdbg/custom/tmp/";
            SetTmpDirInChild(pTmpDirValue);

            const std::string_view tempDir = GetTempDir();
            ExitChild(tempDir == pTmpDirValue, TempDirMismatchMessage(tempDir, pTmpDirValue));
        },
        ::testing::ExitedWithCode(exitCodeSuccess), "");
}

// When TMPDIR is not set, GetTempDir() falls back to the system temporary directory, which exists.
TEST(FileSystemUnixTest, GetTempDirFallsBackToSystemTempDirectoryWhenTmpDirIsNotSet)
{
    EXPECT_EXIT(
        {
            if (::unsetenv("TMPDIR") != 0)
            {
                ExitChild(false, "Unable to unset the TMPDIR environment variable");
            }

            const std::string_view tempDir = GetTempDir();
            std::error_code ec;
            const bool isDirectory = fs::is_directory(fs::path(tempDir), ec);
            const std::string message = TempDirMismatchMessage(tempDir, P_tmpdir) +
                                        (isDirectory ? "" : " (the returned path is not an existing directory)");
            ExitChild(tempDir == P_tmpdir && isDirectory, message);
        },
        ::testing::ExitedWithCode(exitCodeSuccess), "");
}

// An empty TMPDIR is treated as an unset one, otherwise temporary files would be created in the working
// directory.
TEST(FileSystemUnixTest, GetTempDirFallsBackToSystemTempDirectoryWhenTmpDirIsEmpty)
{
    EXPECT_EXIT(
        {
            SetTmpDirInChild("");

            const std::string_view tempDir = GetTempDir();
            ExitChild(tempDir == P_tmpdir, TempDirMismatchMessage(tempDir, P_tmpdir));
        },
        ::testing::ExitedWithCode(exitCodeSuccess), "");
}

// GetTempDir() reads the environment only once and keeps the result for the lifetime of the process. The
// returned value stays valid and unchanged when the environment is changed afterwards.
TEST(FileSystemUnixTest, GetTempDirKeepsFirstResultForProcessLifetime)
{
    EXPECT_EXIT(
        {
            constexpr const char *pFirstTmpDir = "/dncdbg/first/tmp/";
            constexpr const char *pSecondTmpDir = "/dncdbg/second/tmp/";
            SetTmpDirInChild(pFirstTmpDir);
            const std::string_view firstTempDir = GetTempDir();
            if (firstTempDir != pFirstTmpDir)
            {
                ExitChild(false, TempDirMismatchMessage(firstTempDir, pFirstTmpDir));
            }
            SetTmpDirInChild(pSecondTmpDir);

            const std::string_view tempDir = GetTempDir();
            ExitChild(tempDir == pFirstTmpDir, TempDirMismatchMessage(tempDir, pFirstTmpDir));
        },
        ::testing::ExitedWithCode(exitCodeSuccess), "");
}

// SetWorkDir() returns true and changes the working directory when the path is an existing directory.
TEST(FileSystemUnixTest, SetWorkDirChangesWorkingDirectory)
{
    const util::TestDirectory dir;
    ASSERT_TRUE(dir.IsValid());
    const util::WorkDirGuard guard;

    ASSERT_TRUE(SetWorkDir(dir.Path().string()));
    EXPECT_TRUE(util::IsWorkDir(dir.Path()));

    // A trailing separator names the same directory, so it must be accepted as well.
    EXPECT_TRUE(SetWorkDir(dir.Path().string() + '/'));
    EXPECT_TRUE(util::IsWorkDir(dir.Path()));

    // Several trailing separators name the same directory as well.
    EXPECT_TRUE(SetWorkDir(dir.Path().string() + "//"));
    EXPECT_TRUE(util::IsWorkDir(dir.Path()));
}

// SetWorkDir() accepts a relative path, which is resolved against the current working directory.
TEST(FileSystemUnixTest, SetWorkDirAcceptsRelativePath)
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
TEST(FileSystemUnixTest, SetWorkDirFollowsSymbolicLink)
{
    const util::TestDirectory dir;
    ASSERT_TRUE(dir.IsValid());
    const util::WorkDirGuard guard;
    const fs::path linkPath = dir.Path() / "link";
    std::error_code ec;
    fs::create_directory_symlink(dir.Path(), linkPath, ec);
    ASSERT_FALSE(ec) << "Unable to create a symbolic link in " << dir.Path().u8string() << ": " << ec.message();

    ASSERT_TRUE(SetWorkDir(linkPath.string()));
    EXPECT_TRUE(util::IsWorkDir(dir.Path()));
}

// SetWorkDir() returns false, and the working directory stays the same, for every path that cannot be entered.
TEST(FileSystemUnixTest, SetWorkDirFailsForPathThatCannotBeEntered)
{
    const util::TestDirectory dir;
    ASSERT_TRUE(dir.IsValid());
    const util::WorkDirGuard guard;
    const fs::path file = util::CreateTestFile(dir.Path() / "regular_file.txt");
    // A symbolic link is entered through its target, so a link to a missing directory names no directory.
    const fs::path danglingLink = dir.Path() / "dangling_link";
    std::error_code ec;
    fs::create_directory_symlink(dir.Path() / "missing_target", danglingLink, ec);
    ASSERT_FALSE(ec) << "Unable to create a symbolic link in " << dir.Path().u8string() << ": " << ec.message();
    const fs::path before = fs::current_path();

    EXPECT_FALSE(SetWorkDir((dir.Path() / "missing_directory").string()));
    EXPECT_FALSE(SetWorkDir(danglingLink.string()));
    EXPECT_FALSE(SetWorkDir(file.string()));
    // A trailing separator does not turn a file into a directory.
    EXPECT_FALSE(SetWorkDir(file.string() + '/'));
    // A directory cannot be entered through a path that goes below a regular file.
    EXPECT_FALSE(SetWorkDir((file / "sub_directory").string()));
    EXPECT_FALSE(SetWorkDir(""));
    EXPECT_TRUE(util::IsWorkDir(before));
}

// SetWorkDir() has no length check on Unix, so an over-long path is rejected by the operating system and the
// working directory stays the same.
TEST(FileSystemUnixTest, SetWorkDirFailsForPathLongerThanPathMax)
{
    const util::WorkDirGuard guard;
    const fs::path before = fs::current_path();

    EXPECT_FALSE(SetWorkDir(std::string(PATH_MAX + 1, 'a')));
    EXPECT_TRUE(util::IsWorkDir(before));
}

} // unnamed namespace

#endif // defined(__APPLE__) || defined(__linux__)
