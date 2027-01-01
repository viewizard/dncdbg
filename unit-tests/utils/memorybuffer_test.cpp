// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Behavior of MemoryBuffer that must be the same on every platform. The implementation details of each
// platform are covered in memorybuffer_unix_test.cpp (macOS, Linux) and memorybuffer_win32_test.cpp (Windows).

#include "unit-tests/utils/memorybuffer_test_util.h"
#include <type_traits>
#include <utility>

namespace
{

using DNCDbg::MemoryBuffer;
using MemoryBufferTestUtil::MemoryBufferFileTest;
namespace fs = std::filesystem;
namespace util = MemoryBufferTestUtil;

TEST(MemoryBufferTypeTraitsTest, IsMoveOnlyAndNothrowMovable)
{
    EXPECT_FALSE(std::is_copy_constructible_v<MemoryBuffer>);
    EXPECT_FALSE(std::is_copy_assignable_v<MemoryBuffer>);
    EXPECT_TRUE(std::is_move_constructible_v<MemoryBuffer>);
    EXPECT_TRUE(std::is_move_assignable_v<MemoryBuffer>);
    EXPECT_TRUE(std::is_nothrow_move_constructible_v<MemoryBuffer>);
    EXPECT_TRUE(std::is_nothrow_move_assignable_v<MemoryBuffer>);
}

TEST_F(MemoryBufferFileTest, DefaultConstructedBufferIsClosed)
{
    MemoryBuffer buffer;
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);
}

TEST_F(MemoryBufferFileTest, OpenNonexistentFileFails)
{
    MemoryBuffer buffer;
    EXPECT_FALSE(buffer.Open((TestDir() / "missing.bin").u8string()));
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);
}

TEST_F(MemoryBufferFileTest, OpenEmptyPathFails)
{
    MemoryBuffer buffer;
    EXPECT_FALSE(buffer.Open(std::string()));
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);
}

TEST_F(MemoryBufferFileTest, OpenDirectoryFails)
{
    MemoryBuffer buffer;
    EXPECT_FALSE(buffer.Open(TestDir().u8string()));
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);
}

TEST_F(MemoryBufferFileTest, OpenEmptyFileFails)
{
    const fs::path filePath = util::WriteTestFile(TestDir() / "empty.bin", "");

    MemoryBuffer buffer;
    EXPECT_FALSE(buffer.Open(filePath.u8string()));
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);
}

TEST_F(MemoryBufferFileTest, OpenMapsWholeTextContent)
{
    const std::string content = "Hello, world!\nSecond line.\n";
    const fs::path filePath = util::WriteTestFile(TestDir() / "text.txt", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferFileTest, OpenMapsBinaryContentWithAllByteValues)
{
    const std::string content = util::MakeBinaryContent(util::byteValueCount);
    const fs::path filePath = util::WriteTestFile(TestDir() / "bytes.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferFileTest, OpenMapsSingleByteFile)
{
    const std::string content = "x";
    const fs::path filePath = util::WriteTestFile(TestDir() / "one.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferFileTest, OpenMapsLargeFile)
{
    const std::string content = util::MakeBinaryContent(util::largeFileSize);
    const fs::path filePath = util::WriteTestFile(TestDir() / "large.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferFileTest, OpenFileWithNonAsciiPath)
{
    const std::string content = "non-ASCII file name";
    const std::string name = u8"caf\u00e9 \u043f\u0440\u0438\u0432\u0435\u0442.bin";
    const fs::path filePath = util::WriteTestFile(TestDir() / fs::u8path(name), content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferFileTest, OpenSameFileTwiceKeepsContent)
{
    const std::string content = "same file";
    const fs::path filePath = util::WriteTestFile(TestDir() / "same.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferFileTest, ReopenReplacesPreviouslyMappedFile)
{
    const std::string firstContent = "first file";
    const std::string secondContent = "second file, which is longer";
    const fs::path firstPath = util::WriteTestFile(TestDir() / "first.bin", firstContent);
    const fs::path secondPath = util::WriteTestFile(TestDir() / "second.bin", secondContent);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(firstPath.u8string()));
    ASSERT_TRUE(buffer.Open(secondPath.u8string()));
    util::ExpectBufferContent(buffer, secondContent);

    // Reopening the smaller file must replace the size of the longer mapping as well.
    ASSERT_TRUE(buffer.Open(firstPath.u8string()));
    util::ExpectBufferContent(buffer, firstContent);
}

TEST_F(MemoryBufferFileTest, TwoBuffersCanMapSameFile)
{
    const std::string content = "shared file";
    const fs::path filePath = util::WriteTestFile(TestDir() / "shared.bin", content);

    MemoryBuffer first;
    MemoryBuffer second;
    ASSERT_TRUE(first.Open(filePath.u8string()));
    ASSERT_TRUE(second.Open(filePath.u8string()));
    util::ExpectBufferContent(first, content);
    util::ExpectBufferContent(second, content);
}

TEST_F(MemoryBufferFileTest, FailedOpenReleasesPreviouslyMappedFile)
{
    const fs::path filePath = util::WriteTestFile(TestDir() / "first.bin", "first file");

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    EXPECT_FALSE(buffer.Open((TestDir() / "missing.bin").u8string()));
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);
}

TEST_F(MemoryBufferFileTest, BufferCanBeOpenedAgainAfterFailedOpen)
{
    const std::string content = "opened after failure";
    const fs::path filePath = util::WriteTestFile(TestDir() / "file.bin", content);

    MemoryBuffer buffer;
    EXPECT_FALSE(buffer.Open((TestDir() / "missing.bin").u8string()));
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferFileTest, FlushOnClosedBufferDoesNothing)
{
    MemoryBuffer buffer;
    buffer.Flush();
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);
}

TEST_F(MemoryBufferFileTest, FlushKeepsContentAvailable)
{
    const std::string content = util::MakeBinaryContent(util::largeFileSize);
    const fs::path filePath = util::WriteTestFile(TestDir() / "large.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    buffer.Flush();
    // The address may change after Flush() on Windows, so Data() is queried again.
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferFileTest, FlushDoesNotChangeSize)
{
    const std::string content = util::MakeBinaryContent(util::largeFileSize);
    const fs::path filePath = util::WriteTestFile(TestDir() / "large.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    buffer.Flush();
    EXPECT_EQ(buffer.Size(), content.size());
}

TEST_F(MemoryBufferFileTest, FlushCanBeCalledRepeatedly)
{
    const std::string content = util::MakeBinaryContent(util::largeFileSize);
    const fs::path filePath = util::WriteTestFile(TestDir() / "large.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    for (int i = 0; i < 3; ++i)
    {
        buffer.Flush();
        util::ExpectBufferContent(buffer, content);
    }
}

TEST_F(MemoryBufferFileTest, FlushOnMovedFromBufferDoesNothing)
{
    const std::string content = util::MakeBinaryContent(util::largeFileSize);
    const fs::path filePath = util::WriteTestFile(TestDir() / "large.bin", content);

    MemoryBuffer source;
    ASSERT_TRUE(source.Open(filePath.u8string()));
    MemoryBuffer target(std::move(source));

    source.Flush();                    // NOLINT(clang-analyzer-cplusplus.Move)
    EXPECT_EQ(source.Data(), nullptr); // NOLINT(clang-analyzer-cplusplus.Move)
    EXPECT_EQ(source.Size(), 0U);      // NOLINT(clang-analyzer-cplusplus.Move)
    util::ExpectBufferContent(target, content);
}

TEST_F(MemoryBufferFileTest, MoveConstructorTransfersMapping)
{
    const std::string content = "moved content";
    const fs::path filePath = util::WriteTestFile(TestDir() / "file.bin", content);

    MemoryBuffer source;
    ASSERT_TRUE(source.Open(filePath.u8string()));
    const void *const pData = source.Data();

    MemoryBuffer target(std::move(source));
    EXPECT_EQ(target.Data(), pData);
    util::ExpectBufferContent(target, content);

    // The moved-from state is the contract under test, so the source is intentionally read here.
    EXPECT_EQ(source.Data(), nullptr); // NOLINT(clang-analyzer-cplusplus.Move)
    EXPECT_EQ(source.Size(), 0U);      // NOLINT(clang-analyzer-cplusplus.Move)
}

TEST_F(MemoryBufferFileTest, MoveConstructorFromClosedBufferCreatesClosedBuffer)
{
    MemoryBuffer source;
    MemoryBuffer target(std::move(source));
    EXPECT_EQ(target.Data(), nullptr);
    EXPECT_EQ(target.Size(), 0U);
}

TEST_F(MemoryBufferFileTest, MoveAssignmentReplacesMappingAndClosesSource)
{
    const std::string firstContent = "target content";
    const std::string secondContent = "source content";
    const fs::path firstPath = util::WriteTestFile(TestDir() / "first.bin", firstContent);
    const fs::path secondPath = util::WriteTestFile(TestDir() / "second.bin", secondContent);

    MemoryBuffer target;
    ASSERT_TRUE(target.Open(firstPath.u8string()));

    MemoryBuffer source;
    ASSERT_TRUE(source.Open(secondPath.u8string()));
    const void *const pData = source.Data();

    target = std::move(source);
    EXPECT_EQ(target.Data(), pData);
    util::ExpectBufferContent(target, secondContent);

    // The moved-from state is the contract under test, so the source is intentionally read here.
    EXPECT_EQ(source.Data(), nullptr); // NOLINT(clang-analyzer-cplusplus.Move)
    EXPECT_EQ(source.Size(), 0U);      // NOLINT(clang-analyzer-cplusplus.Move)
}

TEST_F(MemoryBufferFileTest, MoveAssignmentFromClosedBufferClosesTarget)
{
    const fs::path filePath = util::WriteTestFile(TestDir() / "file.bin", "target content");

    MemoryBuffer target;
    ASSERT_TRUE(target.Open(filePath.u8string()));

    MemoryBuffer source;
    target = std::move(source);
    EXPECT_EQ(target.Data(), nullptr);
    EXPECT_EQ(target.Size(), 0U);
}

TEST_F(MemoryBufferFileTest, SelfMoveAssignmentKeepsMapping)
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

TEST_F(MemoryBufferFileTest, MovedFromBufferCanBeOpenedAgain)
{
    const std::string content = "reopened after move";
    const fs::path firstPath = util::WriteTestFile(TestDir() / "first.bin", "first");
    const fs::path secondPath = util::WriteTestFile(TestDir() / "second.bin", content);

    MemoryBuffer source;
    ASSERT_TRUE(source.Open(firstPath.u8string()));
    MemoryBuffer target(std::move(source));

    // A moved-from buffer can be reused: Open() sets it up for another file. The reuse is the contract under test.
    ASSERT_TRUE(source.Open(secondPath.u8string())); // NOLINT(clang-analyzer-cplusplus.Move)
    util::ExpectBufferContent(source, content);      // NOLINT(clang-analyzer-cplusplus.Move)
}

TEST_F(MemoryBufferFileTest, MovedToBufferCanBeFlushed)
{
    const std::string content = util::MakeBinaryContent(util::largeFileSize);
    const fs::path filePath = util::WriteTestFile(TestDir() / "large.bin", content);

    MemoryBuffer source;
    ASSERT_TRUE(source.Open(filePath.u8string()));
    MemoryBuffer target(std::move(source));

    target.Flush();
    util::ExpectBufferContent(target, content);
}

TEST_F(MemoryBufferFileTest, MoveAssignmentReleasesPreviouslyMappedFile)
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

    // The move assignment must release the previous mapping of the target. A leaked mapping would keep
    // the file in use (on Windows), even after the buffers are destroyed.
    std::error_code ec;
    EXPECT_TRUE(fs::remove(firstPath, ec)) << ec.message();
    EXPECT_TRUE(fs::remove(secondPath, ec)) << ec.message();
}

TEST_F(MemoryBufferFileTest, DestroyedBufferReleasesFile)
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
