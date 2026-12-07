// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Behavior of MemoryBuffer that must be the same on every platform. The implementation
// details of each platform are covered in memorybuffer_unix_test.cpp and memorybuffer_win32_test.cpp.

#include "utils/memorybuffer.h"
#include "memorybuffer_test_util.h"
#include <gtest/gtest.h>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

namespace
{

using dncdbg::MemoryBuffer;
namespace fs = std::filesystem;
namespace util = memorybuffer_test;

// Spans several pages, so that the whole mapping is checked, not only its first page.
constexpr std::size_t kLargeFileSize = 1024 * 1024 + 123;
// Number of distinct byte values, so that every value appears in the mapped content.
constexpr int kByteValueCount = 256;

class MemoryBufferTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        m_dir = util::CreateTestDirectory();
    }

    void TearDown() override
    {
        util::RemoveTestDirectory(m_dir);
    }

    [[nodiscard]] const fs::path &TestDir() const
    {
        return m_dir;
    }

  private:
    fs::path m_dir;
};

TEST(MemoryBufferTypeTraitsTest, IsMoveOnlyAndNothrowMovable)
{
    EXPECT_FALSE(std::is_copy_constructible_v<MemoryBuffer>);
    EXPECT_FALSE(std::is_copy_assignable_v<MemoryBuffer>);
    EXPECT_TRUE(std::is_move_constructible_v<MemoryBuffer>);
    EXPECT_TRUE(std::is_move_assignable_v<MemoryBuffer>);
    EXPECT_TRUE(std::is_nothrow_move_constructible_v<MemoryBuffer>);
    EXPECT_TRUE(std::is_nothrow_move_assignable_v<MemoryBuffer>);
}

TEST_F(MemoryBufferTest, DefaultConstructedBufferIsClosed)
{
    MemoryBuffer buffer;
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);
}

TEST_F(MemoryBufferTest, OpenNonexistentFileFails)
{
    MemoryBuffer buffer;
    EXPECT_FALSE(buffer.Open((TestDir() / "missing.bin").u8string()));
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);
}

TEST_F(MemoryBufferTest, OpenEmptyPathFails)
{
    MemoryBuffer buffer;
    EXPECT_FALSE(buffer.Open(std::string()));
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);
}

TEST_F(MemoryBufferTest, OpenDirectoryFails)
{
    MemoryBuffer buffer;
    EXPECT_FALSE(buffer.Open(TestDir().u8string()));
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);
}

TEST_F(MemoryBufferTest, OpenEmptyFileFails)
{
    const fs::path filePath = util::WriteTestFile(TestDir() / "empty.bin", "");

    MemoryBuffer buffer;
    EXPECT_FALSE(buffer.Open(filePath.u8string()));
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);
}

TEST_F(MemoryBufferTest, OpenMapsWholeTextContent)
{
    const std::string content = "Hello, world!\nSecond line.\n";
    const fs::path filePath = util::WriteTestFile(TestDir() / "text.txt", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferTest, OpenMapsBinaryContentWithAllByteValues)
{
    std::string content;
    for (int value = 0; value < kByteValueCount; ++value)
    {
        content.push_back(static_cast<char>(value));
    }
    const fs::path filePath = util::WriteTestFile(TestDir() / "bytes.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferTest, OpenMapsSingleByteFile)
{
    const std::string content = "x";
    const fs::path filePath = util::WriteTestFile(TestDir() / "one.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferTest, OpenMapsLargeFile)
{
    const std::string content = util::MakeBinaryContent(kLargeFileSize);
    const fs::path filePath = util::WriteTestFile(TestDir() / "large.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferTest, OpenFileWithNonAsciiPath)
{
    const std::string content = "non-ASCII file name";
    const std::string name = u8"caf\u00e9 \u043f\u0440\u0438\u0432\u0435\u0442.bin";
    const fs::path filePath = util::WriteTestFile(TestDir() / fs::u8path(name), content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferTest, OpenSameFileTwiceKeepsContent)
{
    const std::string content = "same file";
    const fs::path filePath = util::WriteTestFile(TestDir() / "same.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferTest, ReopenReplacesPreviouslyMappedFile)
{
    const std::string firstContent = "first file";
    const std::string secondContent = "second file, which is longer";
    const fs::path firstPath = util::WriteTestFile(TestDir() / "first.bin", firstContent);
    const fs::path secondPath = util::WriteTestFile(TestDir() / "second.bin", secondContent);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(firstPath.u8string()));
    ASSERT_TRUE(buffer.Open(secondPath.u8string()));
    util::ExpectBufferContent(buffer, secondContent);
}

TEST_F(MemoryBufferTest, FailedOpenReleasesPreviouslyMappedFile)
{
    const fs::path filePath = util::WriteTestFile(TestDir() / "first.bin", "first file");

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    EXPECT_FALSE(buffer.Open((TestDir() / "missing.bin").u8string()));
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);
}

TEST_F(MemoryBufferTest, BufferCanBeOpenedAgainAfterFailedOpen)
{
    const std::string content = "opened after failure";
    const fs::path filePath = util::WriteTestFile(TestDir() / "file.bin", content);

    MemoryBuffer buffer;
    EXPECT_FALSE(buffer.Open((TestDir() / "missing.bin").u8string()));
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferTest, FlushOnClosedBufferDoesNothing)
{
    MemoryBuffer buffer;
    buffer.Flush();
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);
}

TEST_F(MemoryBufferTest, FlushKeepsContentAvailable)
{
    const std::string content = util::MakeBinaryContent(kLargeFileSize);
    const fs::path filePath = util::WriteTestFile(TestDir() / "large.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    buffer.Flush();
    // The address may change after Flush() on Windows, so Data() is queried again.
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferTest, FlushDoesNotChangeSize)
{
    const std::string content = util::MakeBinaryContent(kLargeFileSize);
    const fs::path filePath = util::WriteTestFile(TestDir() / "large.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    buffer.Flush();
    EXPECT_EQ(buffer.Size(), content.size());
}

TEST_F(MemoryBufferTest, FlushCanBeCalledRepeatedly)
{
    const std::string content = util::MakeBinaryContent(kLargeFileSize);
    const fs::path filePath = util::WriteTestFile(TestDir() / "large.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    for (int i = 0; i < 3; ++i)
    {
        buffer.Flush();
        util::ExpectBufferContent(buffer, content);
    }
}

TEST_F(MemoryBufferTest, MoveConstructorTransfersMapping)
{
    const std::string content = "moved content";
    const fs::path filePath = util::WriteTestFile(TestDir() / "file.bin", content);

    MemoryBuffer source;
    ASSERT_TRUE(source.Open(filePath.u8string()));
    const void *const data = source.Data();

    MemoryBuffer target(std::move(source));
    EXPECT_EQ(target.Data(), data);
    util::ExpectBufferContent(target, content);

    // The moved-from state is the contract under test, so the source is intentionally read here.
    EXPECT_EQ(source.Data(), nullptr); // NOLINT(clang-analyzer-cplusplus.Move)
    EXPECT_EQ(source.Size(), 0U);      // NOLINT(clang-analyzer-cplusplus.Move)
}

TEST_F(MemoryBufferTest, MoveConstructorFromClosedBufferCreatesClosedBuffer)
{
    MemoryBuffer source;
    MemoryBuffer target(std::move(source));
    EXPECT_EQ(target.Data(), nullptr);
    EXPECT_EQ(target.Size(), 0U);
}

TEST_F(MemoryBufferTest, MoveAssignmentReplacesMappingAndClosesSource)
{
    const std::string firstContent = "target content";
    const std::string secondContent = "source content";
    const fs::path firstPath = util::WriteTestFile(TestDir() / "first.bin", firstContent);
    const fs::path secondPath = util::WriteTestFile(TestDir() / "second.bin", secondContent);

    MemoryBuffer target;
    ASSERT_TRUE(target.Open(firstPath.u8string()));

    MemoryBuffer source;
    ASSERT_TRUE(source.Open(secondPath.u8string()));
    const void *const data = source.Data();

    target = std::move(source);
    EXPECT_EQ(target.Data(), data);
    util::ExpectBufferContent(target, secondContent);

    // The moved-from state is the contract under test, so the source is intentionally read here.
    EXPECT_EQ(source.Data(), nullptr); // NOLINT(clang-analyzer-cplusplus.Move)
    EXPECT_EQ(source.Size(), 0U);      // NOLINT(clang-analyzer-cplusplus.Move)
}

TEST_F(MemoryBufferTest, MoveAssignmentFromClosedBufferClosesTarget)
{
    const fs::path filePath = util::WriteTestFile(TestDir() / "file.bin", "target content");

    MemoryBuffer target;
    ASSERT_TRUE(target.Open(filePath.u8string()));

    MemoryBuffer source;
    target = std::move(source);
    EXPECT_EQ(target.Data(), nullptr);
    EXPECT_EQ(target.Size(), 0U);
}

TEST_F(MemoryBufferTest, SelfMoveAssignmentKeepsMapping)
{
    const std::string content = "self move";
    const fs::path filePath = util::WriteTestFile(TestDir() / "file.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));

    // A reference is used so that the self-move is not reported as a compile-time error.
    MemoryBuffer &alias = buffer;
    buffer = std::move(alias);
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferTest, MovedFromBufferCanBeOpenedAgain)
{
    const std::string content = "reopened after move";
    const fs::path firstPath = util::WriteTestFile(TestDir() / "first.bin", "first");
    const fs::path secondPath = util::WriteTestFile(TestDir() / "second.bin", content);

    MemoryBuffer source;
    ASSERT_TRUE(source.Open(firstPath.u8string()));
    MemoryBuffer target(std::move(source));

    // The moved-from object is reused, which is allowed after Open(). The reuse is the contract under test.
    ASSERT_TRUE(source.Open(secondPath.u8string())); // NOLINT(clang-analyzer-cplusplus.Move)
    util::ExpectBufferContent(source, content);     // NOLINT(clang-analyzer-cplusplus.Move)
}

TEST_F(MemoryBufferTest, MovedToBufferCanBeFlushed)
{
    const std::string content = util::MakeBinaryContent(kLargeFileSize);
    const fs::path filePath = util::WriteTestFile(TestDir() / "large.bin", content);

    MemoryBuffer source;
    ASSERT_TRUE(source.Open(filePath.u8string()));
    MemoryBuffer target(std::move(source));

    target.Flush();
    util::ExpectBufferContent(target, content);
}

TEST_F(MemoryBufferTest, MoveAssignmentReleasesPreviouslyMappedFile)
{
    const fs::path firstPath = util::WriteTestFile(TestDir() / "first.bin", "target content");
    const fs::path secondPath = util::WriteTestFile(TestDir() / "second.bin", "source content");

    {
        MemoryBuffer target;
        ASSERT_TRUE(target.Open(firstPath.u8string()));

        MemoryBuffer source;
        ASSERT_TRUE(source.Open(secondPath.u8string()));
        target = std::move(source);
    }

    // The previous mapping of the target must be released, otherwise the file stays in use (on Windows).
    std::error_code ec;
    EXPECT_TRUE(fs::remove(firstPath, ec)) << ec.message();
    EXPECT_TRUE(fs::remove(secondPath, ec)) << ec.message();
}

TEST_F(MemoryBufferTest, DestroyedBufferReleasesFile)
{
    const fs::path filePath = util::WriteTestFile(TestDir() / "file.bin", "released on destruction");

    {
        MemoryBuffer buffer;
        ASSERT_TRUE(buffer.Open(filePath.u8string()));
    }

    // The mapping is released once the buffer is destroyed, so the file can be removed on every platform.
    std::error_code ec;
    EXPECT_TRUE(fs::remove(filePath, ec)) << ec.message();
}

} // unnamed namespace
