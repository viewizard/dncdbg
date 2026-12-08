// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DbgShim is a header-only class, so these tests build against src/utils/dbgshim.h on every OS.
// The library path is given to the test executable by unittests/CMakeLists.txt (DNCDBG_DBGSHIM_PATH),
// which is the library built from third-party/diagnostics/src/dbgshim.
// Behavior that depends on the OS loader is tested in dbgshim_unix_test.cpp (macOS, Linux) and
// dbgshim_win32_test.cpp (Windows).

#include "utils/dbgshim.h"
#include "filesystem_test_util.h"
#include <gtest/gtest.h>
#include <array>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace
{

namespace fs = std::filesystem;
namespace util = filesystem_test;
using dncdbg::DbgShim;

#ifndef DNCDBG_DBGSHIM_PATH
#error "DNCDBG_DBGSHIM_PATH must be defined by unittests/CMakeLists.txt"
#endif

constexpr const char *kDbgShimPath = DNCDBG_DBGSHIM_PATH;

// Every getter must return a non-null function pointer after a successful load.
void ExpectAllFunctionsResolved(const DbgShim &shim)
{
    EXPECT_NE(shim.GetCreateProcessForLaunch(), nullptr);
    EXPECT_NE(shim.GetResumeProcess(), nullptr);
    EXPECT_NE(shim.GetCloseResumeHandle(), nullptr);
    EXPECT_NE(shim.GetRegisterForRuntimeStartup(), nullptr);
    EXPECT_NE(shim.GetUnregisterForRuntimeStartup(), nullptr);
}

class DbgShimTest : public ::testing::Test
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

// The library is loaded by the explicit-path constructor, and all five exports are resolved.
TEST_F(DbgShimTest, ConstructorLoadsBuiltLibraryAndResolvesAllFunctions)
{
    DbgShim shim(kDbgShimPath);
    ExpectAllFunctionsResolved(shim);
}

// The getters return the same pointer on every call, because they only return stored members.
TEST_F(DbgShimTest, GettersReturnSameFunctionOnEveryCall)
{
    DbgShim shim(kDbgShimPath);
    EXPECT_EQ(shim.GetCreateProcessForLaunch(), shim.GetCreateProcessForLaunch());
    EXPECT_EQ(shim.GetResumeProcess(), shim.GetResumeProcess());
    EXPECT_EQ(shim.GetCloseResumeHandle(), shim.GetCloseResumeHandle());
    EXPECT_EQ(shim.GetRegisterForRuntimeStartup(), shim.GetRegisterForRuntimeStartup());
    EXPECT_EQ(shim.GetUnregisterForRuntimeStartup(), shim.GetUnregisterForRuntimeStartup());
}

// Each getter must return a different export, so the five pointers must not be mixed up.
TEST_F(DbgShimTest, GettersReturnDistinctFunctions)
{
    DbgShim shim(kDbgShimPath);
    const std::array<const void *, 5> functions{
        reinterpret_cast<const void *>(shim.GetCreateProcessForLaunch()),
        reinterpret_cast<const void *>(shim.GetResumeProcess()),
        reinterpret_cast<const void *>(shim.GetCloseResumeHandle()),
        reinterpret_cast<const void *>(shim.GetRegisterForRuntimeStartup()),
        reinterpret_cast<const void *>(shim.GetUnregisterForRuntimeStartup()),
    };
    const std::set<const void *> unique(functions.begin(), functions.end());
    EXPECT_EQ(unique.size(), functions.size()) << "two getters return the same function";
}

// Two instances may load the same library, each one owns its own handle.
TEST_F(DbgShimTest, TwoInstancesCanBeConstructedAndDestroyedIndependently)
{
    auto first = std::make_unique<DbgShim>(kDbgShimPath);
    DbgShim second(kDbgShimPath);
    ExpectAllFunctionsResolved(second);

    first.reset();
    ExpectAllFunctionsResolved(second);
}

TEST_F(DbgShimTest, ConstructorThrowsForMissingLibrary)
{
    const std::string path = (Dir() / "dncdbg_missing_dbgshim.so").string();
    EXPECT_THROW(DbgShim{path}, std::invalid_argument);
}

TEST_F(DbgShimTest, ConstructorThrowsForEmptyFile)
{
    const std::string path = util::CreateTestFile(Dir() / "empty_dbgshim.so").string();
    EXPECT_THROW(DbgShim{path}, std::invalid_argument);
}

TEST_F(DbgShimTest, ConstructorThrowsForTextFileWithLibraryExtension)
{
    const fs::path filePath = Dir() / "text_dbgshim.dll";
    {
        std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
        out << "This file has a library extension, but it is not a library.\n";
    }
    const std::string path = filePath.string();
    EXPECT_THROW(DbgShim{path}, std::invalid_argument);
}

TEST_F(DbgShimTest, ConstructorThrowsForDirectory)
{
    const std::string path = Dir().string();
    EXPECT_THROW(DbgShim{path}, std::invalid_argument);
}

// The thrown message names the path that could not be loaded, so the cause is visible in the log.
TEST_F(DbgShimTest, ConstructorErrorMessageContainsLibraryPath)
{
    const std::string path = (Dir() / "dncdbg_missing_dbgshim.so").string();
    try
    {
        DbgShim shim(path);
        FAIL() << "DbgShim must throw for a missing library";
    }
    catch (const std::invalid_argument &e)
    {
        EXPECT_NE(std::string(e.what()).find(path), std::string::npos) << e.what();
    }
}

// The copy and move operations are deleted, so a DbgShim object cannot be duplicated or moved.
static_assert(!std::is_copy_constructible_v<DbgShim>);
static_assert(!std::is_copy_assignable_v<DbgShim>);
static_assert(!std::is_move_constructible_v<DbgShim>);
static_assert(!std::is_move_assignable_v<DbgShim>);

} // unnamed namespace
