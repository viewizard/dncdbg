// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The POSIX implementation of utils/filesystem_unix.cpp is used on macOS and Linux.
#if defined(__APPLE__) || defined(__linux__)

#include "unittests/utils/filesystem_test_util.h"
#include "utils/filesystem.h"
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <sys/wait.h>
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

// The size of the buffer that reads the output of a child process.
constexpr size_t readBufferSize = 256;

// GetTempDir() caches its result in a static variable, and the environment is process-wide. The tests that
// change TMPDIR or the working directory therefore run the code under test in a forked child, so these changes
// never leak into other tests. The parent process never calls GetTempDir() itself.
//
// Runs func() in a child process and stores the string it returns in result. The string is written to a pipe,
// so the child must not use GoogleTest. The child exits with 0 on success, 1 if func() throws, 2 if the write fails.
template <typename Func>
void RunInChild(Func func, std::string &result)
{
    std::array<int, 2> pipeFds{-1, -1};
    ASSERT_EQ(::pipe(pipeFds.data()), 0) << "pipe() failed: " << std::system_category().message(errno);

    const pid_t pid = ::fork();
    ASSERT_NE(pid, -1) << "fork() failed: " << std::system_category().message(errno);

    if (pid == 0)
    {
        // The child only writes to the pipe, so it closes the read end.
        ::close(pipeFds.at(0));
        int exitCode = 0;
        try
        {
            const std::string value = func();
            size_t total = 0;
            while (total < value.size())
            {
                const ssize_t written = ::write(pipeFds.at(1), value.data() + total, value.size() - total);
                if (written == -1 && errno == EINTR)
                {
                    continue;
                }
                if (written <= 0)
                {
                    exitCode = 2;
                    break;
                }
                total += static_cast<size_t>(written);
            }
        }
        catch (...)
        {
            exitCode = 1;
        }
        ::close(pipeFds.at(1));
        _exit(exitCode);
    }

    // The write end belongs to the child only.
    ::close(pipeFds.at(1));

    result.clear();
    std::array<char, readBufferSize> buffer{};
    for (;;)
    {
        const ssize_t count = ::read(pipeFds.at(0), buffer.data(), buffer.size());
        if (count == -1 && errno == EINTR)
        {
            continue;
        }
        if (count <= 0)
        {
            break;
        }
        result.append(buffer.data(), static_cast<size_t>(count));
    }
    ::close(pipeFds.at(0));

    int status = 0;
    pid_t waited = -1;
    do
    {
        waited = ::waitpid(pid, &status, 0);
    }
    while (waited == -1 && errno == EINTR);
    ASSERT_EQ(waited, pid) << "waitpid() failed: " << std::system_category().message(errno);
    ASSERT_TRUE(WIFEXITED(status)) << "the child did not exit normally";
    EXPECT_EQ(WEXITSTATUS(status), 0);
}

// Changes the working directory to path and returns the new working directory, or an empty string if the call
// fails.
std::string EnterWorkDir(const std::string &path)
{
    if (!SetWorkDir(path))
    {
        return {};
    }
    return fs::current_path().string();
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
#endif

// Unix uses '/' as the only path separator.
TEST(FileSystemUnixTest, PathSeparatorIsSlash)
{
    EXPECT_EQ(DNCDbg::FileSystem::pathSeparator, '/');
    EXPECT_EQ(DNCDbg::FileSystem::pathSeparatorSymbols, "/");
}

// On Unix a backslash is an ordinary file name character, so it does not separate directories.
TEST(FileSystemUnixTest, BackslashIsNotPathSeparatorForBasenameAndFullPath)
{
    EXPECT_EQ(GetBasename("dir\\file.dll"), "dir\\file.dll");
    // A trailing backslash is a part of the file name as well.
    EXPECT_EQ(GetBasename("dir\\"), "dir\\");
    EXPECT_EQ(GetBasename("dir/file.dll"), "file.dll");
    EXPECT_EQ(GetBasename("/usr/lib/file.dll"), "file.dll");
    EXPECT_EQ(GetBasename("file.dll"), "file.dll");
    EXPECT_EQ(GetBasename(""), "");
    EXPECT_EQ(GetBasename("dir/"), "");

    EXPECT_FALSE(IsFullPath("dir\\file.dll"));
    EXPECT_FALSE(IsFullPath("dir\\"));
    EXPECT_TRUE(IsFullPath("dir/file.dll"));
}

// GetTempDir() returns the TMPDIR environment variable as is. When TMPDIR is not set, it falls back to P_tmpdir.
// An empty TMPDIR is treated as unset, otherwise temporary files would be created in the working directory.
TEST(FileSystemUnixTest, GetTempDirUsesTmpdirVariable)
{
    std::string result;
    RunInChild([]
    {
        setenv("TMPDIR", "/dncdbg/custom/tmp/", 1);
        return std::string(GetTempDir());
    }, result);
    EXPECT_EQ(result, "/dncdbg/custom/tmp/");
}

TEST(FileSystemUnixTest, GetTempDirFallsBackToSystemTempDirWhenTmpdirIsNotSet)
{
    std::string result;
    RunInChild([]
    {
        unsetenv("TMPDIR");
        return std::string(GetTempDir());
    }, result);
    EXPECT_EQ(result, P_tmpdir);
    EXPECT_FALSE(result.empty());
}

TEST(FileSystemUnixTest, GetTempDirFallsBackToSystemTempDirWhenTmpdirIsEmpty)
{
    std::string result;
    RunInChild([]
    {
        setenv("TMPDIR", "", 1);
        return std::string(GetTempDir());
    }, result);
    EXPECT_EQ(result, P_tmpdir);
}

TEST(FileSystemUnixTest, GetTempDirReturnsExistingDirectoryFromTmpdir)
{
    const util::TestDirectory dir;
    const std::string dirString = dir.Path().string();
    std::string result;
    RunInChild([&dirString]
    {
        setenv("TMPDIR", dirString.c_str(), 1);
        return std::string(GetTempDir());
    }, result);
    EXPECT_EQ(result, dirString);
    EXPECT_TRUE(fs::is_directory(result));
}

// GetTempDir() reads the environment only once and keeps the result for the lifetime of the process.
TEST(FileSystemUnixTest, GetTempDirKeepsFirstResultForProcessLifetime)
{
    std::string result;
    RunInChild([]
    {
        setenv("TMPDIR", "/dncdbg/first/tmp/", 1);
        GetTempDir();
        setenv("TMPDIR", "/dncdbg/second/tmp/", 1);
        return std::string(GetTempDir());
    }, result);
    EXPECT_EQ(result, "/dncdbg/first/tmp/");
}

// SetWorkDir() returns true and changes the working directory when the path is an existing directory.
TEST(FileSystemUnixTest, SetWorkDirChangesWorkingDirectory)
{
    const util::TestDirectory dir;
    const std::string dirString = dir.Path().string();
    std::string result;
    RunInChild([&dirString]
    {
        return EnterWorkDir(dirString);
    }, result);
    ASSERT_FALSE(result.empty());
    EXPECT_EQ(fs::canonical(result), fs::canonical(dir.Path()));
}

// SetWorkDir() accepts a relative path, which is resolved against the current working directory.
TEST(FileSystemUnixTest, SetWorkDirAcceptsRelativePath)
{
    const util::TestDirectory dir;
    const fs::path subDir = dir.Path() / "sub";
    std::error_code ec;
    fs::create_directory(subDir, ec);
    ASSERT_FALSE(ec) << ec.message();

    const std::string dirString = dir.Path().string();
    std::string result;
    RunInChild([&dirString]
    {
        fs::current_path(dirString);
        return EnterWorkDir("sub");
    }, result);
    ASSERT_FALSE(result.empty());
    EXPECT_EQ(fs::canonical(result), fs::canonical(subDir));
}

// SetWorkDir() returns false, and the working directory stays the same, for any path that cannot be entered.
TEST(FileSystemUnixTest, SetWorkDirFailsForPathThatCannotBeEntered)
{
    const util::TestDirectory dir;
    const fs::path file = util::CreateTestFile(dir.Path() / "regular_file.txt");
    const fs::path missingDir = dir.Path() / "missing_directory";

    const util::WorkDirGuard guard;
    const fs::path before = fs::current_path();

    EXPECT_FALSE(SetWorkDir(missingDir.string()));
    EXPECT_FALSE(SetWorkDir(file.string()));
    EXPECT_FALSE(SetWorkDir(""));
    EXPECT_EQ(fs::current_path(), before);
}

} // unnamed namespace

#endif // defined(__APPLE__) || defined(__linux__)
