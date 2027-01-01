// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_UTILS_MEMORYBUFFER_TEST_UTIL_H
#define UNIT_TESTS_UTILS_MEMORYBUFFER_TEST_UTIL_H

#include "utils/memorybuffer.h"
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <random>
#include <string>
#include <string_view>
#include <system_error>

// Helpers shared by the MemoryBuffer unit tests of all platforms.
namespace MemoryBufferTestUtil
{

namespace fs = std::filesystem;

// Spans several pages, so that the whole mapping is checked, not only its first page.
inline constexpr size_t largeFileSize = 1024 * 1024 + 123;

// Number of distinct byte values, so that every value appears in the generated content.
inline constexpr size_t byteValueCount = 256;

// Creates a uniquely named directory inside the system temporary directory.
inline fs::path CreateTestDirectory()
{
    std::random_device randomDevice;
    const fs::path dir = fs::temp_directory_path() / ("dncdbg_memorybuffer_test_" + std::to_string(randomDevice()));
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
    {
        ADD_FAILURE() << "Failed to create directory " << dir.u8string() << ": " << ec.message();
    }
    return dir;
}

// Removes the test directory with all its content. Errors are ignored on purpose.
inline void RemoveTestDirectory(const fs::path &dir)
{
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// Writes the content to a binary file and returns the path of the file.
inline fs::path WriteTestFile(const fs::path &filePath, std::string_view content)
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
inline std::string MakeBinaryContent(size_t size)
{
    std::string content;
    content.reserve(size);
    for (size_t i = 0; i < size; ++i)
    {
        content.push_back(static_cast<char>(i % byteValueCount));
    }
    return content;
}

// Checks that the buffer is open and its mapped data is exactly the expected content.
inline void ExpectBufferContent(const DNCDbg::MemoryBuffer &buffer, std::string_view expected)
{
    ASSERT_NE(buffer.Data(), nullptr);
    ASSERT_EQ(buffer.Size(), expected.size());
    EXPECT_EQ(std::string_view(static_cast<const char *>(buffer.Data()), buffer.Size()), expected);
}

// Base fixture: every test gets its own directory inside the system temporary directory, so tests do not
// share files, and the directory is removed with all its content when the test ends.
class MemoryBufferFileTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        m_dir = CreateTestDirectory();
    }

    void TearDown() override
    {
        RemoveTestDirectory(m_dir);
    }

    [[nodiscard]] const fs::path &TestDir() const
    {
        return m_dir;
    }

  private:

    fs::path m_dir;
};

} // namespace MemoryBufferTestUtil

#endif // UNIT_TESTS_UTILS_MEMORYBUFFER_TEST_UTIL_H
