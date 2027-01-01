// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The failure cases of DLOpen() are the same on every OS, so this file is built and run on every platform.
// Loading a real library and resolving its symbols depend on the OS API and are tested in dynlibs_unix_test.cpp
// (macOS, Linux) and dynlibs_win32_test.cpp (Windows).

#include "unit-tests/utils/filesystem_test_util.h"
#include "utils/dynlibs.h"

namespace
{

namespace fs = std::filesystem;
namespace util = FileSystemTestUtil;
using DNCDbg::DLClose;
using DNCDbg::DLOpen;

class DynLibsTest : public ::testing::Test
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

    [[nodiscard]] const fs::path &Dir() const
    {
        return m_dir;
    }

  private:

    fs::path m_dir;
};

TEST_F(DynLibsTest, DLOpenMissingFileFails)
{
    const std::string path = (Dir() / "dncdbg_missing_library.so").string();
    EXPECT_EQ(DLOpen(path.c_str()), nullptr);
}

TEST_F(DynLibsTest, DLOpenEmptyFileFails)
{
    const std::string path = util::CreateTestFile(Dir() / "empty_library.so").string();
    EXPECT_EQ(DLOpen(path.c_str()), nullptr);
}

TEST_F(DynLibsTest, DLOpenTextFileWithLibraryExtensionFails)
{
    const fs::path filePath = Dir() / "text_library.dll";
    {
        std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
        out << "This file has a library extension, but it is not a library.\n";
    }
    const std::string path = filePath.string();
    EXPECT_EQ(DLOpen(path.c_str()), nullptr);
}

TEST_F(DynLibsTest, DLOpenDirectoryFails)
{
    const std::string path = Dir().string();
    EXPECT_EQ(DLOpen(path.c_str()), nullptr);
}

// A null handle references no loaded library, so DLClose() must report the failure as `false`
// instead of passing the handle to the OS library loader.
TEST_F(DynLibsTest, DLCloseNullHandleFails)
{
    EXPECT_FALSE(DLClose(nullptr));
}

} // unnamed namespace
