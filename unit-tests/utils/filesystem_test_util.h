// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_UTILS_FILESYSTEM_TEST_UTIL_H
#define UNIT_TESTS_UTILS_FILESYSTEM_TEST_UTIL_H

#include "utils/filesystem.h"
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <random>
#include <string>
#include <system_error>

// Helpers shared by the unit tests that work with files and directories of the local file system.
namespace FileSystemTestUtil
{

// Creates an empty directory with a unique name inside the system temporary directory and returns its path. The
// name contains a random value and a per-process counter, so the directories created by the tests of one run never
// collide with each other. create_directory() is used instead of create_directories(), because it returns false
// when the directory already exists: a directory of an aborted previous run is never reused together with the
// files that it left behind.
[[nodiscard]] inline std::filesystem::path CreateTestDirectory()
{
    constexpr uint32_t maxAttempts = 100;
    static std::atomic<uint32_t> counter{0};

    std::error_code ec;
    // On Unix temp_directory_path() fails when the TMPDIR environment variable is set to an empty value or to a
    // path that is not a directory, while GetTempDir() treats an empty value as an unset one, so the latter is used
    // as a fallback.
    std::filesystem::path tempDir = std::filesystem::temp_directory_path(ec);
    if (ec || tempDir.empty())
    {
        tempDir = DNCDbg::GetTempDir();
    }

    if (tempDir.empty())
    {
        std::string message = "Failed to get the system temporary directory";
        if (ec)
        {
            message += ": " + ec.message();
        }
        ADD_FAILURE() << message;
        return {};
    }

    std::random_device randomDevice;
    for (uint32_t attempt = 0; attempt < maxAttempts; ++attempt)
    {
        const std::string dirName =
            "dncdbg_filesystem_test_" + std::to_string(randomDevice()) + "_" + std::to_string(counter.fetch_add(1));
        std::filesystem::path dir = tempDir / dirName;
        if (std::filesystem::create_directory(dir, ec))
        {
            return dir;
        }
        if (ec)
        {
            ADD_FAILURE() << "Failed to create directory " << dir.u8string() << ": " << ec.message();
            return {};
        }
    }

    ADD_FAILURE() << "Failed to create a uniquely named directory in " << tempDir.u8string();
    return {};
}

// Removes the test directory with all its content. Errors are ignored on purpose: a test that already failed
// must not fail again because a file in the directory is still in use.
inline void RemoveTestDirectory(const std::filesystem::path &dir) noexcept
{
    // An empty path names no directory, so there is nothing to remove.
    if (dir.empty())
    {
        return;
    }

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

// Creates an empty regular file and returns its path. The creation and the closing of the file are reported
// separately, so a failed check points to the operation that failed.
[[nodiscard]] inline std::filesystem::path CreateTestFile(const std::filesystem::path &filePath)
{
    std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
    if (!out.is_open())
    {
        ADD_FAILURE() << "Failed to create file " << filePath.u8string();
        return filePath;
    }

    out.close();
    if (out.fail())
    {
        ADD_FAILURE() << "Failed to close file " << filePath.u8string();
    }
    return filePath;
}

// Owns a directory with a unique name inside the system temporary directory. The directory is removed with all
// its content on destruction, so a failed check does not leave it behind.
class TestDirectory
{
  public:

    TestDirectory()
        : m_path(CreateTestDirectory())
    {
    }

    ~TestDirectory()
    {
        RemoveTestDirectory(m_path);
    }

    TestDirectory(const TestDirectory &) = delete;
    TestDirectory &operator=(const TestDirectory &) = delete;
    TestDirectory(TestDirectory &&) = delete;
    TestDirectory &operator=(TestDirectory &&) = delete;

    [[nodiscard]] const std::filesystem::path &Path() const noexcept
    {
        return m_path;
    }

    // Returns true when the directory was created. The failure is already reported by CreateTestDirectory(), and
    // the path stays empty in that case, so a test checks this before it uses the path: a file created from an
    // empty path would be created in the working directory of the test process instead of the temporary one.
    [[nodiscard]] bool IsValid() const noexcept
    {
        return !m_path.empty();
    }

  private:

    std::filesystem::path m_path;
};

// Saves the working directory of the test process on construction and restores it on destruction. A failure to
// read the working directory is reported, and there is nothing to restore in that case.
class WorkDirGuard
{
  public:

    WorkDirGuard()
    {
        std::error_code ec;
        m_savedPath = std::filesystem::current_path(ec);
        if (ec)
        {
            ADD_FAILURE() << "Failed to get the working directory: " << ec.message();
        }
    }

    ~WorkDirGuard()
    {
        // An empty path means that the working directory could not be read, so there is nothing to restore.
        if (m_savedPath.empty())
        {
            return;
        }

        // A destructor must not throw, and there is nothing the test can do about a failure here, so the error
        // is ignored.
        std::error_code ec;
        std::filesystem::current_path(m_savedPath, ec);
    }

    WorkDirGuard(const WorkDirGuard &) = delete;
    WorkDirGuard &operator=(const WorkDirGuard &) = delete;
    WorkDirGuard(WorkDirGuard &&) = delete;
    WorkDirGuard &operator=(WorkDirGuard &&) = delete;

  private:

    std::filesystem::path m_savedPath;
};

// Returns true when the working directory of the test process is the given directory. The two paths are compared
// by the file system entry they name, so a relative path, a path with "." or ".." components and a symbolic link
// to the directory are all resolved by the operating system itself. A failure of the comparison itself is
// reported with ADD_FAILURE(), because the reason is not visible in the boolean result.
[[nodiscard]] inline bool IsWorkDir(const std::filesystem::path &dir)
{
    std::error_code ec;
    const std::filesystem::path workDir = std::filesystem::current_path(ec);
    if (ec)
    {
        ADD_FAILURE() << "Failed to get the working directory: " << ec.message();
        return false;
    }

    const bool isWorkDir = std::filesystem::equivalent(workDir, dir, ec);
    if (ec)
    {
        ADD_FAILURE() << "Failed to compare " << workDir.u8string() << " and " << dir.u8string() << ": "
                      << ec.message();
        return false;
    }
    return isWorkDir;
}

} // namespace FileSystemTestUtil

#endif // UNIT_TESTS_UTILS_FILESYSTEM_TEST_UTIL_H
