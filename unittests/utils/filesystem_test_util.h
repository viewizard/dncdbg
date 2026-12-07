// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNITTESTS_UTILS_FILESYSTEM_TEST_UTIL_H
#define UNITTESTS_UTILS_FILESYSTEM_TEST_UTIL_H

#include <gtest/gtest.h>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <system_error>

// Helpers shared by the filesystem unit tests of macOS, Linux and Windows.
namespace filesystem_test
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

} // namespace filesystem_test

#endif // UNITTESTS_UTILS_FILESYSTEM_TEST_UTIL_H
