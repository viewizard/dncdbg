// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DbgShim is a header-only class, so these tests build against src/utils/dbgshim.h on every OS.
// The library path is passed to the test executable by unittests/CMakeLists.txt (DNCDBG_DBGSHIM_PATH)
// and points to the library built from third-party/diagnostics/src/dbgshim.
// Tests that depend on the OS loader are at the end of this file: the POSIX tests (macOS, Linux) use
// DLOpen() and DLSym() from utils/dynlibs_unix.cpp, and the Windows tests use LoadLibraryExA() and
// GetProcAddress() from utils/dynlibs_win32.cpp.

#include "unittests/utils/dbgshim_test_util.h"
#include "unittests/utils/filesystem_test_util.h"
#include "utils/dbgshim.h"
#include "utils/dynlibs.h"
#include <array>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <set>
#include <string>
#include <type_traits>

#ifndef DNCDBG_DBGSHIM_PATH
#error "DNCDBG_DBGSHIM_PATH must be defined by unittests/CMakeLists.txt"
#endif

namespace
{

namespace fs = std::filesystem;
namespace util = FileSystemTestUtil;
using DbgShimTestUtil::ExpectAllFunctionsResolved;
using DbgShimTestUtil::ExpectDefaultConstructorLoadsOrThrows;
using DbgShimTestUtil::ExpectInvalidArgument;
using DbgShimTestUtil::ExpectMissingDbgShimExports;
using DNCDbg::DbgShim;
using DNCDbg::DLClose;
using DNCDbg::DLHandle;
using DNCDbg::DLOpen;
using DNCDbg::DLSym;

// The path of the dbgshim library built from third-party/diagnostics/src/dbgshim.
constexpr const char *pDbgShimPath = DNCDBG_DBGSHIM_PATH;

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
    DbgShim shim(pDbgShimPath);
    ExpectAllFunctionsResolved(shim);
}

// The getters return the same pointer on every call, because they only return stored members.
TEST_F(DbgShimTest, GettersReturnSameFunctionOnEveryCall)
{
    DbgShim shim(pDbgShimPath);
    EXPECT_EQ(shim.GetCreateProcessForLaunch(), shim.GetCreateProcessForLaunch());
    EXPECT_EQ(shim.GetResumeProcess(), shim.GetResumeProcess());
    EXPECT_EQ(shim.GetCloseResumeHandle(), shim.GetCloseResumeHandle());
    EXPECT_EQ(shim.GetRegisterForRuntimeStartup(), shim.GetRegisterForRuntimeStartup());
    EXPECT_EQ(shim.GetUnregisterForRuntimeStartup(), shim.GetUnregisterForRuntimeStartup());
}

// Each getter must return a different export, so the five pointers must not be mixed up.
TEST_F(DbgShimTest, GettersReturnDistinctFunctions)
{
    DbgShim shim(pDbgShimPath);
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

// Each getter must return the export with the matching name, so the exports are not swapped.
TEST_F(DbgShimTest, GettersReturnExportsWithMatchingNames)
{
    DbgShim shim(pDbgShimPath);
    const DLHandle handle = DLOpen(pDbgShimPath);
    ASSERT_NE(handle, nullptr);

    EXPECT_EQ(reinterpret_cast<const void *>(shim.GetCreateProcessForLaunch()),
              reinterpret_cast<const void *>(DLSym(handle, "CreateProcessForLaunch")));
    EXPECT_EQ(reinterpret_cast<const void *>(shim.GetResumeProcess()),
              reinterpret_cast<const void *>(DLSym(handle, "ResumeProcess")));
    EXPECT_EQ(reinterpret_cast<const void *>(shim.GetCloseResumeHandle()),
              reinterpret_cast<const void *>(DLSym(handle, "CloseResumeHandle")));
    EXPECT_EQ(reinterpret_cast<const void *>(shim.GetRegisterForRuntimeStartup()),
              reinterpret_cast<const void *>(DLSym(handle, "RegisterForRuntimeStartup")));
    EXPECT_EQ(reinterpret_cast<const void *>(shim.GetUnregisterForRuntimeStartup()),
              reinterpret_cast<const void *>(DLSym(handle, "UnregisterForRuntimeStartup")));

    EXPECT_TRUE(DLClose(handle));
}

// Two instances may load the same library; each one owns its own handle.
TEST_F(DbgShimTest, TwoInstancesCanBeConstructedAndDestroyedIndependently)
{
    auto first = std::make_unique<DbgShim>(pDbgShimPath);
    DbgShim second(pDbgShimPath);
    ExpectAllFunctionsResolved(*first);
    ExpectAllFunctionsResolved(second);

    // Destroying one instance must not invalidate the functions of the other instance.
    first.reset();
    ExpectAllFunctionsResolved(second);
}

// A path that does not exist is reported as a load failure that names the path.
TEST_F(DbgShimTest, ConstructorThrowsForMissingLibrary)
{
    const std::string path = (Dir() / "dncdbg_missing_dbgshim.so").string();
    ExpectInvalidArgument([&path]
    {
        DbgShim shim(path);
    }, "Unable to load " + path);
}

// An empty file is not a loadable library, so the constructor reports a load failure.
TEST_F(DbgShimTest, ConstructorThrowsForEmptyFile)
{
    const std::string path = util::CreateTestFile(Dir() / "empty_dbgshim.so").string();
    ExpectInvalidArgument([&path]
    {
        DbgShim shim(path);
    }, "Unable to load " + path);
}

// A library extension does not make a text file a library, so the loader rejects it.
TEST_F(DbgShimTest, ConstructorThrowsForTextFileWithLibraryExtension)
{
    const fs::path filePath = Dir() / "text_dbgshim.dll";
    {
        std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
        out << "This file has a library extension, but it is not a library.\n";
    }
    const std::string path = filePath.string();
    ExpectInvalidArgument([&path]
    {
        DbgShim shim(path);
    }, "Unable to load " + path);
}

// A directory is not a library, so the constructor reports a load failure.
TEST_F(DbgShimTest, ConstructorThrowsForDirectory)
{
    const std::string path = Dir().string();
    ExpectInvalidArgument([&path]
    {
        DbgShim shim(path);
    }, "Unable to load " + path);
}

// An empty path cannot name a library, so it is rejected without calling the loader.
TEST_F(DbgShimTest, ConstructorThrowsForEmptyPath)
{
    ExpectInvalidArgument([]
    {
        DbgShim shim(std::string{});
    }, "Unable to load ");
}

// The copy and move operations are deleted, so a DbgShim object cannot be duplicated or moved.
static_assert(!std::is_copy_constructible_v<DbgShim>);
static_assert(!std::is_copy_assignable_v<DbgShim>);
static_assert(!std::is_move_constructible_v<DbgShim>);
static_assert(!std::is_move_assignable_v<DbgShim>);

// The library path constructor is explicit, so a path cannot be converted to DbgShim implicitly.
static_assert(!std::is_convertible_v<std::string, DbgShim>);
static_assert(!std::is_convertible_v<const char *, DbgShim>);

#if defined(__APPLE__) || defined(__linux__)

#if defined(__APPLE__)
// libSystem exports many symbols, but none of them are dbgshim exports.
constexpr const char *pSystemLibrary = "libSystem.B.dylib";
#else
// libc is always loaded in a Linux process, and it does not export dbgshim symbols.
constexpr const char *pSystemLibrary = "libc.so.6";
#endif

// A library that loads successfully but does not export the dbgshim functions must be rejected by
// the DLSym() check, which also releases the library handle before throwing.
TEST(DbgShimUnixTest, ConstructorThrowsWhenLibraryLacksDbgShimExports)
{
    ExpectMissingDbgShimExports(pSystemLibrary);
}

// The default constructor loads the library from the directory of the running executable. The test
// executable is not built next to the dbgshim library, so the library is normally not found there;
// if it is present, the constructor must load it with all functions resolved.
TEST(DbgShimUnixTest, DefaultConstructorLooksForLibraryNextToExecutable)
{
    ExpectDefaultConstructorLoadsOrThrows();
}

#endif // defined(__APPLE__) || defined(__linux__)

#ifdef _WIN32

// kernel32.dll is always loaded in a Windows process, and it does not export dbgshim functions.
constexpr const char *pSystemLibrary = "kernel32.dll";

// A library that loads successfully but does not export the dbgshim functions must be rejected by
// the GetProcAddress() check, which also releases the library handle before throwing.
TEST(DbgShimWin32Test, ConstructorThrowsWhenLibraryLacksDbgShimExports)
{
    ExpectMissingDbgShimExports(pSystemLibrary);
}

// The default constructor loads dbgshim.dll from the directory of the running executable. The test
// executable is not built next to dbgshim.dll, so the library is normally not found there; if it is
// present, the constructor must load it with all functions resolved.
TEST(DbgShimWin32Test, DefaultConstructorLooksForLibraryNextToExecutable)
{
    ExpectDefaultConstructorLoadsOrThrows();
}

#endif // _WIN32

} // unnamed namespace
