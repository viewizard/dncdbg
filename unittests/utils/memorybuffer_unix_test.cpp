// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// POSIX implementation of MemoryBuffer (utils/memorybuffer_unix.cpp) is used on macOS and Linux.
#if defined(__APPLE__) || defined(__linux__)

#include "utils/memorybuffer.h"
#include "memorybuffer_test_util.h"
#include <gtest/gtest.h>
#include <unistd.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <system_error>

namespace
{

using dncdbg::MemoryBuffer;
namespace fs = std::filesystem;
namespace util = memorybuffer_test;

// Spans several pages, so that the whole mapping is checked, not only its first page.
constexpr std::size_t kLargeFileSize = 1024 * 1024 + 123;
// The largest size accepted by MemoryBuffer::Open() (see maxFileSize in memorybuffer_unix.cpp).
constexpr std::uint64_t kMaxFileSize = std::numeric_limits<std::uint32_t>::max();

// Returns the number of entries in /dev/fd, i.e. the number of open file descriptors of this process.
// The directory iterator keeps one descriptor open while it runs, so the value is only compared
// between two calls, which both include that descriptor.
std::size_t CountOpenDescriptors()
{
    std::size_t count = 0;
    std::error_code ec;
    for (fs::directory_iterator it("/dev/fd", ec), end; !ec && it != end; it.increment(ec))
    {
        ++count;
    }
    return count;
}

// Creates a sparse file of the given size, so that the large sizes do not use disk space.
// Returns false if the file could not be created.
bool CreateSparseFile(const fs::path &filePath, std::uint64_t size)
{
    std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        return false;
    }
    out.seekp(static_cast<std::streamoff>(size - 1));
    out.put('\0');
    out.close();
    return !out.fail();
}

class MemoryBufferUnixTest : public ::testing::Test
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

TEST_F(MemoryBufferUnixTest, OpenDoesNotKeepDescriptorOpen)
{
    const std::string content = util::MakeBinaryContent(kLargeFileSize);
    const fs::path filePath = util::WriteTestFile(TestDir() / "file.bin", content);

    const std::size_t before = CountOpenDescriptors();
    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    EXPECT_EQ(CountOpenDescriptors(), before);
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferUnixTest, DestructionKeepsDescriptorCountUnchanged)
{
    const fs::path filePath = util::WriteTestFile(TestDir() / "file.bin", "content");

    const std::size_t before = CountOpenDescriptors();
    {
        MemoryBuffer buffer;
        ASSERT_TRUE(buffer.Open(filePath.u8string()));
    }
    EXPECT_EQ(CountOpenDescriptors(), before);
}

TEST_F(MemoryBufferUnixTest, FailedOpenDoesNotLeakDescriptor)
{
    const fs::path emptyPath = util::WriteTestFile(TestDir() / "empty.bin", "");

    const std::size_t before = CountOpenDescriptors();
    MemoryBuffer buffer;
    EXPECT_FALSE(buffer.Open((TestDir() / "missing.bin").u8string()));
    EXPECT_FALSE(buffer.Open(emptyPath.u8string()));
    EXPECT_FALSE(buffer.Open(TestDir().u8string()));
    EXPECT_EQ(CountOpenDescriptors(), before);
}

TEST_F(MemoryBufferUnixTest, ReopenDoesNotLeakDescriptor)
{
    const fs::path firstPath = util::WriteTestFile(TestDir() / "first.bin", "first");
    const fs::path secondPath = util::WriteTestFile(TestDir() / "second.bin", "second");

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(firstPath.u8string()));
    const std::size_t before = CountOpenDescriptors();
    ASSERT_TRUE(buffer.Open(secondPath.u8string()));
    EXPECT_EQ(CountOpenDescriptors(), before);
}

TEST_F(MemoryBufferUnixTest, FlushKeepsDataPointer)
{
    const std::string content = util::MakeBinaryContent(kLargeFileSize);
    const fs::path filePath = util::WriteTestFile(TestDir() / "large.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    const void *const data = buffer.Data();
    buffer.Flush();
    // madvise(MADV_DONTNEED) keeps the mapping in place, so the address does not change.
    EXPECT_EQ(buffer.Data(), data);
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferUnixTest, MappingSurvivesFileRemoval)
{
    const std::string content = "mapping keeps the file alive";
    const fs::path filePath = util::WriteTestFile(TestDir() / "file.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));

    std::error_code ec;
    ASSERT_TRUE(fs::remove(filePath, ec)) << ec.message();
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferUnixTest, OpenFileWithoutReadPermissionFails)
{
    if (::geteuid() == 0)
    {
        GTEST_SKIP() << "Root can read files without read permission";
    }

    const fs::path filePath = util::WriteTestFile(TestDir() / "locked.bin", "secret");
    std::error_code ec;
    fs::permissions(filePath, fs::perms::none, ec);
    ASSERT_FALSE(ec) << ec.message();

    MemoryBuffer buffer;
    EXPECT_FALSE(buffer.Open(filePath.u8string()));
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);

    // Restore the permission, so that the directory can be removed by the fixture.
    fs::permissions(filePath, fs::perms::owner_read | fs::perms::owner_write, ec);
}

TEST_F(MemoryBufferUnixTest, TooLargeFileIsRejected)
{
    if (std::numeric_limits<std::size_t>::max() < kMaxFileSize + 1)
    {
        GTEST_SKIP() << "A file larger than 4 GB cannot be mapped on a 32-bit platform";
    }

    const fs::path filePath = TestDir() / "too_large.bin";
    if (!CreateSparseFile(filePath, kMaxFileSize + 1))
    {
        GTEST_SKIP() << "The file system cannot create a file of 4 GB";
    }

    MemoryBuffer buffer;
    EXPECT_FALSE(buffer.Open(filePath.u8string()));
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);
}

TEST_F(MemoryBufferUnixTest, MaxSizeFileIsAccepted)
{
    // A 32-bit address space cannot hold a 4 GB mapping, even though size_t can represent the size.
    if (sizeof(void *) < sizeof(std::uint64_t))
    {
        GTEST_SKIP() << "A file of 4 GB cannot be mapped on a 32-bit platform";
    }

    const fs::path filePath = TestDir() / "max_size.bin";
    if (!CreateSparseFile(filePath, kMaxFileSize))
    {
        GTEST_SKIP() << "The file system cannot create a file of 4 GB";
    }

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    EXPECT_EQ(buffer.Size(), kMaxFileSize);
    ASSERT_NE(buffer.Data(), nullptr);
    // The file is sparse, so the first and the last bytes are zero.
    const auto *const bytes = static_cast<const unsigned char *>(buffer.Data());
    EXPECT_EQ(bytes[0], 0U);
    EXPECT_EQ(bytes[buffer.Size() - 1], 0U);
}

} // unnamed namespace

#endif // defined(__APPLE__) || defined(__linux__)
