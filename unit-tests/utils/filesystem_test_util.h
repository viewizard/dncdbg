// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_UTILS_FILESYSTEM_TEST_UTIL_H
#define UNIT_TESTS_UTILS_FILESYSTEM_TEST_UTIL_H

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <random>
#include <string>
#include <system_error>

// Helpers shared by the unit tests that work with files and directories of the local file system.
namespace FileSystemTestUtil
{

// Creates a uniquely named directory inside the system temporary directory.
inline std::filesystem::path CreateTestDirectory()
{
    std::random_device randomDevice;
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / ("dncdbg_filesystem_test_" + std::to_string(randomDevice()));
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec)
    {
        ADD_FAILURE() << "Failed to create directory " << dir.u8string() << ": " << ec.message();
    }
    return dir;
}

// Removes the test directory with all its content. Errors are ignored on purpose.
inline void RemoveTestDirectory(const std::filesystem::path &dir)
{
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

// Creates an empty regular file and returns its path.
inline std::filesystem::path CreateTestFile(const std::filesystem::path &filePath)
{
    std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
    out.close();
    if (out.fail())
    {
        ADD_FAILURE() << "Failed to create file " << filePath.u8string();
    }
    return filePath;
}

// A uniquely named directory inside the system temporary directory. The directory is removed with all its
// content on destruction, so a failed check does not leave it behind.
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

    [[nodiscard]] const std::filesystem::path &Path() const
    {
        return m_path;
    }

  private:

    std::filesystem::path m_path;
};

// Restores the working directory of the test process on destruction.
class WorkDirGuard
{
  public:

    WorkDirGuard()
        : m_savedPath(std::filesystem::current_path())
    {
    }

    ~WorkDirGuard()
    {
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

} // namespace FileSystemTestUtil

#endif // UNIT_TESTS_UTILS_FILESYSTEM_TEST_UTIL_H
