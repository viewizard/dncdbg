// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNITTESTS_UTILS_MEMORYBUFFER_TEST_UTIL_H
#define UNITTESTS_UTILS_MEMORYBUFFER_TEST_UTIL_H

#include "utils/memorybuffer.h"
#include <gtest/gtest.h>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <string_view>
#include <system_error>

// Helpers shared by the MemoryBuffer unit tests of all platforms.
namespace memorybuffer_test
{

// Creates a uniquely named directory inside the system temporary directory.
inline std::filesystem::path CreateTestDirectory()
{
    std::random_device randomDevice;
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / ("dncdbg_memorybuffer_test_" + std::to_string(randomDevice()));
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

// Writes the content to a binary file and returns the path of the file.
inline std::filesystem::path WriteTestFile(const std::filesystem::path &filePath, std::string_view content)
{
    std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.close();
    if (out.fail())
    {
        ADD_FAILURE() << "Failed to write file " << filePath.u8string();
    }
    return filePath;
}

// Returns binary content of the given size. The content contains every byte value, including zero.
inline std::string MakeBinaryContent(std::size_t size)
{
    std::string content(size, '\0');
    for (std::size_t i = 0; i < size; ++i)
    {
        content[i] = static_cast<char>(i % 256);
    }
    return content;
}

// Checks that the buffer is open and its mapped data is exactly the expected content.
inline void ExpectBufferContent(const dncdbg::MemoryBuffer &buffer, std::string_view expected)
{
    ASSERT_NE(buffer.Data(), nullptr);
    ASSERT_EQ(buffer.Size(), expected.size());
    EXPECT_EQ(std::string_view(static_cast<const char *>(buffer.Data()), buffer.Size()), expected);
}

} // namespace memorybuffer_test

#endif // UNITTESTS_UTILS_MEMORYBUFFER_TEST_UTIL_H
