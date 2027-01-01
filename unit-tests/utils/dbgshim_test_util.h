// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_UTILS_DBGSHIM_TEST_UTIL_H
#define UNIT_TESTS_UTILS_DBGSHIM_TEST_UTIL_H

#include "utils/dbgshim.h"
#include <exception>
#include <filesystem>
#include <gtest/gtest.h>
#include <string>
#include <system_error>

// Helpers shared by the DbgShim unit tests on macOS, Linux and Windows.
namespace DbgShimTestUtil
{

// The library names selected by the platform:
//
// pDbgShimFileName is the file name of the dbgshim library that the default DbgShim constructor looks for
// next to the running executable. The name is duplicated here on purpose, so the tests check the path that
// the constructor builds instead of taking the name from the implementation.
//
// pSystemLibrary is the name of a library that the OS loader accepts, but that does not export the dbgshim
// functions, so the DbgShim constructor loads it and then rejects it in the export lookup. The library is
// already loaded into the process on every platform, so the tests do not need a library file on disk.
#if (defined(__APPLE__) && defined(__MACH__))
inline constexpr const char *pDbgShimFileName = "libdbgshim.dylib";
inline constexpr const char *pSystemLibrary = "libSystem.B.dylib";
#elif defined(__linux__)
inline constexpr const char *pDbgShimFileName = "libdbgshim.so";
inline constexpr const char *pSystemLibrary = "libc.so.6";
#elif defined(_WIN32)
inline constexpr const char *pDbgShimFileName = "dbgshim.dll";
inline constexpr const char *pSystemLibrary = "kernel32.dll";
#else
#error "Unsupported platform"
#endif

// Returns the library path that the default DbgShim constructor builds: the platform library file name in
// the directory of the running test executable.
[[nodiscard]] inline std::string DefaultLibPath()
{
    const std::filesystem::path exePath = DNCDbg::GetExeAbsPath();
    return (exePath.parent_path() / pDbgShimFileName).string();
}

// Copies a library file to targetPath, overwriting the target file if it exists. The tests use it to load
// the dbgshim library from a path of their own.
inline void CopyLibrary(const std::filesystem::path &sourcePath, const std::filesystem::path &targetPath)
{
    std::error_code ec;
    std::filesystem::copy_file(sourcePath, targetPath, std::filesystem::copy_options::overwrite_existing, ec);
    ASSERT_FALSE(ec) << "Unable to copy " << sourcePath.u8string() << " to " << targetPath.u8string() << ": "
                     << ec.message();
}

// Checks that every getter returns a non-null function pointer after a successful load.
inline void ExpectAllFunctionsResolved(const DNCDbg::DbgShim &shim)
{
    EXPECT_NE(shim.GetCreateProcessForLaunch(), nullptr);
    EXPECT_NE(shim.GetResumeProcess(), nullptr);
    EXPECT_NE(shim.GetCloseResumeHandle(), nullptr);
    EXPECT_NE(shim.GetRegisterForRuntimeStartup(), nullptr);
    EXPECT_NE(shim.GetUnregisterForRuntimeStartup(), nullptr);
}

// Runs func() and checks that it throws std::invalid_argument with the expected message. GoogleTest has
// no EXPECT_THROW variant that checks the exception text, so the exception is caught here; an unexpected
// exception type is reported as a failure as well. The callable is passed by const reference, so a test
// lambda is not copied.
template <typename Func>
void ExpectInvalidArgument(const Func &func, const std::string &expectedMessage)
{
    try
    {
        func();
        ADD_FAILURE() << "std::invalid_argument was not thrown, the expected message is: " << expectedMessage;
    }
    catch (const std::invalid_argument &e)
    {
        EXPECT_EQ(e.what(), expectedMessage);
    }
    catch (const std::exception &e)
    {
        ADD_FAILURE() << "unexpected exception type: " << e.what();
    }
    catch (...)
    {
        ADD_FAILURE() << "unexpected non-standard exception";
    }
}

// Checks that the DbgShim constructor rejects the given path with the load error message that names the
// path.
inline void ExpectLoadError(const std::string &path)
{
    ExpectInvalidArgument([&path] { const DNCDbg::DbgShim shim(path); }, "Unable to load " + path);
}

// Checks that DbgShim rejects a library that the OS loader accepts but that does not export the dbgshim
// functions: the constructor must throw std::invalid_argument with the export lookup error message.
inline void ExpectMissingDbgShimExports(const char *pLibraryName)
{
    ExpectInvalidArgument([pLibraryName] { const DNCDbg::DbgShim shim(pLibraryName); },
                          "Unable to dlsym for dbgshim module");
}

// Checks the default constructor: if the library is next to the running executable, it must be loaded with
// all functions resolved; otherwise, the constructor must throw and name the path that it looked for.
inline void ExpectDefaultConstructorLoadsOrThrows()
{
    // The default constructor throws std::runtime_error when the executable path cannot be determined, so
    // nothing can be checked in that case; the supported platforms are not expected to hit it.
    ASSERT_FALSE(DNCDbg::GetExeAbsPath().empty()) << "Unable to detect the executable path";

    const std::string expectedPath = DefaultLibPath();
    std::error_code ec;
    const bool libraryExists = std::filesystem::exists(expectedPath, ec);
    ASSERT_FALSE(ec) << "Unable to check " << expectedPath << ": " << ec.message();

    if (libraryExists)
    {
        const DNCDbg::DbgShim shim;
        ExpectAllFunctionsResolved(shim);
    }
    else
    {
        ExpectInvalidArgument([] { const DNCDbg::DbgShim shim; }, "Unable to load " + expectedPath);
    }
}

} // namespace DbgShimTestUtil

#endif // UNIT_TESTS_UTILS_DBGSHIM_TEST_UTIL_H
