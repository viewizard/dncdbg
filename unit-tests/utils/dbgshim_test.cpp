// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DbgShim is a header-only class, so these tests build against src/utils/dbgshim.h on every OS.
// The library path is passed to the test executable by unit-tests/CMakeLists.txt (DNCDBG_DBGSHIM_PATH)
// and points to the library built from third-party/diagnostics/src/dbgshim.
// DbgShim loads a library with DLOpen() and DLSym() from utils/dynlibs_unix.cpp on macOS and Linux, and
// with LoadLibraryExA() and GetProcAddress() from utils/dynlibs_win32.cpp on Windows. The library names
// that the tests use are selected per platform in dbgshim_test_util.h, so the only test that needs a
// platform API to check the result is at the end of this file.

#include "unit-tests/utils/dbgshim_test_util.h"
#include "unit-tests/utils/filesystem_test_util.h"
#include <array>
#include <memory>
#include <set>
#include <type_traits>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
#endif

#ifndef DNCDBG_DBGSHIM_PATH
#error "DNCDBG_DBGSHIM_PATH must be defined by unit-tests/CMakeLists.txt"
#endif

namespace
{

namespace fs = std::filesystem;
namespace util = FileSystemTestUtil;
using DbgShimTestUtil::CopyLibrary;
using DbgShimTestUtil::ExpectAllFunctionsResolved;
using DbgShimTestUtil::ExpectDefaultConstructorLoadsOrThrows;
using DbgShimTestUtil::ExpectInvalidArgument;
using DbgShimTestUtil::ExpectLoadError;
using DbgShimTestUtil::ExpectMissingDbgShimExports;
using DbgShimTestUtil::pDbgShimFileName;
using DbgShimTestUtil::pSystemLibrary;
using DNCDbg::DbgShim;
using DNCDbg::DLClose;
using DNCDbg::DLHandle;
using DNCDbg::DLOpen;
using DNCDbg::DLSym;

// The path of the dbgshim library built from third-party/diagnostics/src/dbgshim.
constexpr const char *pDbgShimPath = DNCDBG_DBGSHIM_PATH;

// The default constructor looks for a fixed file name next to the executable, so the file name that the
// tests use must be the file name of the built library. Otherwise the tests could pass with a name that the
// real library never has.
TEST(DbgShimFileNameTest, DefaultLibraryFileNameMatchesBuiltLibrary)
{
    EXPECT_EQ(fs::path(pDbgShimPath).filename().string(), pDbgShimFileName);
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
    const DbgShim shim(pDbgShimPath);
    ExpectAllFunctionsResolved(shim);
}

// The getters return the same pointer on every call, because they only return stored members.
TEST_F(DbgShimTest, GettersReturnSameFunctionOnEveryCall)
{
    const DbgShim shim(pDbgShimPath);
    EXPECT_EQ(shim.GetCreateProcessForLaunch(), shim.GetCreateProcessForLaunch());
    EXPECT_EQ(shim.GetResumeProcess(), shim.GetResumeProcess());
    EXPECT_EQ(shim.GetCloseResumeHandle(), shim.GetCloseResumeHandle());
    EXPECT_EQ(shim.GetRegisterForRuntimeStartup(), shim.GetRegisterForRuntimeStartup());
    EXPECT_EQ(shim.GetUnregisterForRuntimeStartup(), shim.GetUnregisterForRuntimeStartup());
}

// The five getters must return five different exports, so no two of them may return the same pointer.
TEST_F(DbgShimTest, GettersReturnDistinctFunctions)
{
    const DbgShim shim(pDbgShimPath);
    const std::array functions{
        reinterpret_cast<const void *>(shim.GetCreateProcessForLaunch()),
        reinterpret_cast<const void *>(shim.GetResumeProcess()),
        reinterpret_cast<const void *>(shim.GetCloseResumeHandle()),
        reinterpret_cast<const void *>(shim.GetRegisterForRuntimeStartup()),
        reinterpret_cast<const void *>(shim.GetUnregisterForRuntimeStartup()),
    };
    const std::set<const void *> uniqueFunctions(functions.cbegin(), functions.cend());
    EXPECT_EQ(uniqueFunctions.size(), functions.size()) << "two getters return the same function";
}

// Each getter must return the export with the matching name, so the exports are not swapped.
TEST_F(DbgShimTest, GettersReturnExportsWithMatchingNames)
{
    const DbgShim shim(pDbgShimPath);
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
    const DbgShim second(pDbgShimPath);
    ExpectAllFunctionsResolved(*first);
    ExpectAllFunctionsResolved(second);

    // Destroying one instance must not invalidate the functions of the other instance.
    first.reset();
    ExpectAllFunctionsResolved(second);
}

// The library can be loaded again after the instance that loaded it is destroyed.
TEST_F(DbgShimTest, ConstructorLoadsLibraryAgainAfterDestruction)
{
    {
        const DbgShim shim(pDbgShimPath);
        ExpectAllFunctionsResolved(shim);
    }

    const DbgShim shim(pDbgShimPath);
    ExpectAllFunctionsResolved(shim);
}

// The path is passed to the OS loader unchanged, so a relative path is resolved against the working
// directory instead of the directory of the running executable.
TEST_F(DbgShimTest, ConstructorLoadsLibraryByRelativePath)
{
    const fs::path libDir = fs::path(pDbgShimPath).parent_path();
    ASSERT_FALSE(libDir.empty()) << "No directory in " << pDbgShimPath;

    const util::WorkDirGuard guard;
    std::error_code ec;
    fs::current_path(libDir, ec);
    ASSERT_FALSE(ec) << "Unable to change the working directory to " << libDir.u8string() << ": " << ec.message();

    const DbgShim shim((fs::path(".") / pDbgShimFileName).string());
    ExpectAllFunctionsResolved(shim);
}

// The explicit-path constructor loads the library that the path names, so a copy of the built library under
// another file name loads and resolves all functions; the default file name is not required.
TEST_F(DbgShimTest, ConstructorLoadsLibraryWithAnotherFileName)
{
    const fs::path defaultName(pDbgShimFileName);
    const fs::path libPath = Dir() / (defaultName.stem().string() + "_copy" + defaultName.extension().string());
    CopyLibrary(pDbgShimPath, libPath);

    const DbgShim shim(libPath.string());
    ExpectAllFunctionsResolved(shim);
}

// The path is passed to the OS loader as a whole, so spaces in the directory name and in the file name must
// not split the path.
TEST_F(DbgShimTest, ConstructorLoadsLibraryFromPathWithSpaces)
{
    const fs::path dir = Dir() / "dbgshim lib dir";
    std::error_code ec;
    fs::create_directories(dir, ec);
    ASSERT_FALSE(ec) << "Unable to create " << dir.u8string() << ": " << ec.message();

    const fs::path defaultName(pDbgShimFileName);
    const fs::path libPath = dir / (defaultName.stem().string() + " copy" + defaultName.extension().string());
    CopyLibrary(pDbgShimPath, libPath);

    const DbgShim shim(libPath.string());
    ExpectAllFunctionsResolved(shim);
}

// A path that does not exist is reported as a load failure that names the path, whether the library file
// itself or the whole directory is missing.
TEST_F(DbgShimTest, ConstructorThrowsForMissingLibrary)
{
    ExpectLoadError((Dir() / pDbgShimFileName).string());
    ExpectLoadError((Dir() / "dncdbg_missing_dir" / pDbgShimFileName).string());
}

// An empty file is not a loadable library, so the constructor reports a load failure.
TEST_F(DbgShimTest, ConstructorThrowsForEmptyFile)
{
    ExpectLoadError(util::CreateTestFile(Dir() / pDbgShimFileName).string());
}

// A text file with a library file name is not a library, so the loader rejects it.
TEST_F(DbgShimTest, ConstructorThrowsForTextFileWithLibraryFileName)
{
    const fs::path filePath = Dir() / pDbgShimFileName;
    std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
    out << "This file has a library file name, but it is not a library.\n";
    out.close();
    ASSERT_FALSE(out.fail()) << "Unable to create " << filePath.u8string();

    ExpectLoadError(filePath.string());
}

// A directory is not a library, so the constructor reports a load failure, whether the directory has the
// file name of the library or not.
TEST_F(DbgShimTest, ConstructorThrowsForDirectory)
{
    ExpectLoadError(Dir().string());

    const fs::path dirPath = Dir() / pDbgShimFileName;
    std::error_code ec;
    fs::create_directory(dirPath, ec);
    ASSERT_FALSE(ec) << "Unable to create " << dirPath.u8string() << ": " << ec.message();

    ExpectLoadError(dirPath.string());
}

// An empty path cannot name a library, so it is rejected without calling the loader, whether it comes as a
// std::string or as a C string. The message is the "Unable to load " prefix followed by the path, so an
// empty path produces a message with a trailing space.
TEST_F(DbgShimTest, ConstructorThrowsForEmptyPath)
{
    ExpectInvalidArgument([] { const DbgShim shim(std::string{}); }, "Unable to load ");
    ExpectInvalidArgument([] { const DbgShim shim(""); }, "Unable to load ");
}

// The default constructor looks for the library in the directory of the running executable, not in the
// working directory. The working directory holds a copy of the library under the default file name, so a
// constructor that looked in the working directory would load that copy instead of reporting the load
// error of the path next to the executable.
TEST_F(DbgShimTest, DefaultConstructorIgnoresLibraryInWorkingDirectory)
{
    CopyLibrary(pDbgShimPath, Dir() / pDbgShimFileName);

    const util::WorkDirGuard guard;
    std::error_code ec;
    fs::current_path(Dir(), ec);
    ASSERT_FALSE(ec) << "Unable to change the working directory to " << Dir().u8string() << ": " << ec.message();

    ExpectDefaultConstructorLoadsOrThrows();
}

// The default constructor loads the library from the directory of the running executable. The test
// executable is not built next to the dbgshim library, so the library is normally not found there; if it
// is present, the constructor must load it with all functions resolved.
TEST_F(DbgShimTest, DefaultConstructorLooksForLibraryNextToExecutable)
{
    ExpectDefaultConstructorLoadsOrThrows();
}

// A library that loads successfully but does not export the dbgshim functions must be rejected by the
// export lookup (DLSym() on macOS and Linux, GetProcAddress() on Windows).
TEST_F(DbgShimTest, ConstructorThrowsWhenLibraryLacksDbgShimExports)
{
    ExpectMissingDbgShimExports(pSystemLibrary);
}

// A failed export lookup must not leave the process in a broken state, so the dbgshim library must still
// load afterwards.
TEST_F(DbgShimTest, ConstructorLoadsLibraryAfterFailedExportLookup)
{
    ExpectMissingDbgShimExports(pSystemLibrary);

    const DbgShim shim(pDbgShimPath);
    ExpectAllFunctionsResolved(shim);
}

// A failed load must not leave the process in a broken state either, so the same path must load once the
// file becomes the real library.
TEST_F(DbgShimTest, ConstructorLoadsLibraryAfterFailedLoad)
{
    const fs::path libPath = Dir() / pDbgShimFileName;
    ExpectLoadError(util::CreateTestFile(libPath).string());
    CopyLibrary(pDbgShimPath, libPath);

    const DbgShim shim(libPath.string());
    ExpectAllFunctionsResolved(shim);
}

// The copy and move operations are deleted, so a DbgShim object cannot be duplicated or moved.
static_assert(!std::is_copy_constructible_v<DbgShim>);
static_assert(!std::is_copy_assignable_v<DbgShim>);
static_assert(!std::is_move_constructible_v<DbgShim>);
static_assert(!std::is_move_assignable_v<DbgShim>);

// Both constructors are public: the default one takes no arguments, and the other one takes the library path.
static_assert(std::is_default_constructible_v<DbgShim>);
static_assert(std::is_constructible_v<DbgShim, std::string>);
static_assert(std::is_constructible_v<DbgShim, const char *>);

// Both constructors report failures by throwing, so neither of them is noexcept.
static_assert(!std::is_nothrow_default_constructible_v<DbgShim>);
static_assert(!std::is_nothrow_constructible_v<DbgShim, std::string>);
static_assert(!std::is_nothrow_constructible_v<DbgShim, const char *>);

// The library path constructor is explicit, so a path cannot be converted to DbgShim implicitly.
static_assert(!std::is_convertible_v<std::string, DbgShim>);
static_assert(!std::is_convertible_v<const char *, DbgShim>);

// The getters only return the stored function pointers, so they are const and cannot throw.
static_assert(noexcept(std::declval<const DbgShim &>().GetCreateProcessForLaunch()));
static_assert(noexcept(std::declval<const DbgShim &>().GetResumeProcess()));
static_assert(noexcept(std::declval<const DbgShim &>().GetCloseResumeHandle()));
static_assert(noexcept(std::declval<const DbgShim &>().GetRegisterForRuntimeStartup()));
static_assert(noexcept(std::declval<const DbgShim &>().GetUnregisterForRuntimeStartup()));

// The destructor only releases the library handle, so destroying an instance cannot throw.
static_assert(std::is_nothrow_destructible_v<DbgShim>);

#if defined(_WIN32)

// FreeLibrary() unloads a module when the last handle to it is released, so the destructor must release
// the library handle and not leave dbgshim.dll loaded in the process. macOS has no counterpart of this
// test: dyld keeps libdbgshim.dylib mapped after the last handle is released, so an unload check there
// does not observe the destructor.
TEST(DbgShimWin32Test, DestructionUnloadsLibrary)
{
    {
        const DbgShim shim(pDbgShimPath);
        ExpectAllFunctionsResolved(shim);
        // The library is loaded while the instance is alive, so the check below observes the destructor.
        EXPECT_NE(::GetModuleHandleA(pDbgShimFileName), nullptr);
    }

    EXPECT_EQ(::GetModuleHandleA(pDbgShimFileName), nullptr);
}

#endif // _WIN32

} // unnamed namespace
