// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Windows implementation of MemoryBuffer (utils/memorybuffer_win32.cpp).
#ifdef _WIN32

#include "memorybuffer_test_util.h"
#include <cstdint>
#include <limits>
#include <windows.h>
#include <winioctl.h>

namespace
{

using dncdbg::MemoryBuffer;
using memorybuffer_test::MemoryBufferFileTest;
namespace fs = std::filesystem;
namespace util = memorybuffer_test;

// The largest size accepted by MemoryBuffer::Open() (see maxFileSize in memorybuffer_win32.cpp).
constexpr uint64_t maxFileSize = std::numeric_limits<uint32_t>::max();

// Returns the number of handles opened by this process. The count includes file, mapping
// and event handles, so a leaked handle makes the value grow.
DWORD CountProcessHandles()
{
    DWORD count = 0;
    if (!GetProcessHandleCount(GetCurrentProcess(), &count))
    {
        ADD_FAILURE() << "GetProcessHandleCount failed, error=" << GetLastError();
    }
    return count;
}

// Creates a sparse file of the given size, so that the large sizes do not use disk space.
// Returns false if the file could not be created or the file system does not support sparse files.
bool CreateSparseFile(const fs::path &filePath, uint64_t size)
{
    {
        std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
        if (!out)
        {
            return false;
        }
    }

    const HANDLE handle = CreateFileW(filePath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
    {
        return false;
    }

    bool created = false;
    DWORD bytesReturned = 0;
    if (DeviceIoControl(handle, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &bytesReturned, nullptr))
    {
        LARGE_INTEGER position{};
        position.QuadPart = static_cast<LONGLONG>(size);
        // Without the sparse flag, setting the end of the file would allocate the disk space.
        created = SetFilePointerEx(handle, position, nullptr, FILE_BEGIN) && SetEndOfFile(handle);
    }
    static_cast<void>(CloseHandle(handle));
    return created;
}

class MemoryBufferWin32Test : public MemoryBufferFileTest
{
};

TEST_F(MemoryBufferWin32Test, OpenDoesNotKeepFileHandleOpen)
{
    const std::string content = util::MakeBinaryContent(util::largeFileSize);
    const fs::path filePath = util::WriteTestFile(TestDir() / "file.bin", content);

    const DWORD before = CountProcessHandles();
    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    // The file handle is closed right after the mapping is created. Only the mapping handle remains.
    EXPECT_LE(CountProcessHandles(), before + 1);
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferWin32Test, DestructionReleasesAllHandles)
{
    const fs::path filePath = util::WriteTestFile(TestDir() / "file.bin", "content");

    const DWORD before = CountProcessHandles();
    {
        MemoryBuffer buffer;
        ASSERT_TRUE(buffer.Open(filePath.u8string()));
    }
    EXPECT_EQ(CountProcessHandles(), before);
}

TEST_F(MemoryBufferWin32Test, FailedOpenDoesNotLeakHandles)
{
    const fs::path emptyPath = util::WriteTestFile(TestDir() / "empty.bin", "");

    const DWORD before = CountProcessHandles();
    MemoryBuffer buffer;
    EXPECT_FALSE(buffer.Open((TestDir() / "missing.bin").u8string()));
    EXPECT_FALSE(buffer.Open(emptyPath.u8string()));
    EXPECT_FALSE(buffer.Open(TestDir().u8string()));
    EXPECT_EQ(CountProcessHandles(), before);
}

TEST_F(MemoryBufferWin32Test, ReopenDoesNotLeakHandles)
{
    const fs::path firstPath = util::WriteTestFile(TestDir() / "first.bin", "first");
    const fs::path secondPath = util::WriteTestFile(TestDir() / "second.bin", "second");

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(firstPath.u8string()));
    const DWORD before = CountProcessHandles();
    ASSERT_TRUE(buffer.Open(secondPath.u8string()));
    EXPECT_EQ(CountProcessHandles(), before);
}

TEST_F(MemoryBufferWin32Test, OpenSucceedsWhileFileIsOpenedByAnotherReader)
{
    const std::string content = "file is shared for reading";
    const fs::path filePath = util::WriteTestFile(TestDir() / "shared.bin", content);

    // Both handles share the file for read, write and delete, so another reader must not prevent mapping.
    const HANDLE reader =
        CreateFileW(filePath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(reader, INVALID_HANDLE_VALUE) << "GetLastError=" << GetLastError();

    MemoryBuffer buffer;
    const bool opened = buffer.Open(filePath.u8string());
    static_cast<void>(CloseHandle(reader));
    ASSERT_TRUE(opened);
    util::ExpectBufferContent(buffer, content);
}

// FILE_SHARE_WRITE keeps a build process able to rewrite the mapped file instead of failing with a sharing
// violation.
TEST_F(MemoryBufferWin32Test, WriterCanOpenFileWhileMapped)
{
    const std::string content = "mapped file is shared for writing";
    const fs::path filePath = util::WriteTestFile(TestDir() / "shared.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));

    const HANDLE writer =
        CreateFileW(filePath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(writer, INVALID_HANDLE_VALUE) << "GetLastError=" << GetLastError();
    static_cast<void>(CloseHandle(writer));
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferWin32Test, FlushKeepsContent)
{
    const std::string content = util::MakeBinaryContent(util::largeFileSize);
    const fs::path filePath = util::WriteTestFile(TestDir() / "large.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    // The view is recreated on Windows, so the address may change. Only the content is checked.
    buffer.Flush();
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferWin32Test, FlushDoesNotLeakHandles)
{
    const std::string content = util::MakeBinaryContent(util::largeFileSize);
    const fs::path filePath = util::WriteTestFile(TestDir() / "large.bin", content);

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    const DWORD before = CountProcessHandles();
    for (int i = 0; i < 3; ++i)
    {
        buffer.Flush();
    }
    EXPECT_EQ(CountProcessHandles(), before);
    util::ExpectBufferContent(buffer, content);
}

TEST_F(MemoryBufferWin32Test, TooLargeFileIsRejected)
{
    if (std::numeric_limits<size_t>::max() < maxFileSize + 1)
    {
        GTEST_SKIP() << "A file larger than 4 GB cannot be mapped on a 32-bit platform";
    }

    const fs::path filePath = TestDir() / "too_large.bin";
    if (!CreateSparseFile(filePath, maxFileSize + 1))
    {
        GTEST_SKIP() << "The file system cannot create a sparse file of 4 GB";
    }

    MemoryBuffer buffer;
    EXPECT_FALSE(buffer.Open(filePath.u8string()));
    EXPECT_EQ(buffer.Data(), nullptr);
    EXPECT_EQ(buffer.Size(), 0U);
}

TEST_F(MemoryBufferWin32Test, MaxSizeFileIsAccepted)
{
    // A 32-bit address space cannot hold a 4 GB mapping, even though size_t can represent the size.
    if (sizeof(void *) < sizeof(uint64_t))
    {
        GTEST_SKIP() << "A file of 4 GB cannot be mapped on a 32-bit platform";
    }

    const fs::path filePath = TestDir() / "max_size.bin";
    if (!CreateSparseFile(filePath, maxFileSize))
    {
        GTEST_SKIP() << "The file system cannot create a sparse file of 4 GB";
    }

    MemoryBuffer buffer;
    ASSERT_TRUE(buffer.Open(filePath.u8string()));
    EXPECT_EQ(buffer.Size(), maxFileSize);
    ASSERT_NE(buffer.Data(), nullptr);
    // The file is sparse, so the first and the last bytes are zero.
    const auto *const bytes = static_cast<const unsigned char *>(buffer.Data());
    EXPECT_EQ(bytes[0], 0U);
    EXPECT_EQ(bytes[buffer.Size() - 1], 0U);
}

} // unnamed namespace

#endif // _WIN32
