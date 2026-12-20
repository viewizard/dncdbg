// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNITTESTS_UTILS_DBGSHIM_TEST_UTIL_H
#define UNITTESTS_UTILS_DBGSHIM_TEST_UTIL_H

#include "utils/dbgshim.h"
#include "utils/filesystem.h"
#include <exception>
#include <filesystem>
#include <gtest/gtest.h>
#include <stdexcept>
#include <string>

// Helpers shared by the DbgShim unit tests of macOS, Linux and Windows.
namespace dbgshim_test
{

#if (defined(__APPLE__) && defined(__MACH__))
// The dbgshim library name that the default DbgShim constructor looks for next to the executable.
constexpr const char *dbgShimFileName = "libdbgshim.dylib";
#elif defined(__linux__)
constexpr const char *dbgShimFileName = "libdbgshim.so";
#elif defined(_WIN32)
constexpr const char *dbgShimFileName = "dbgshim.dll";
#else
#error "Unsupported platform"
#endif

// Returns the library path that the default DbgShim constructor builds: the platform library file
// name in the directory of the running test executable.
inline std::string DefaultLibPath()
{
    const std::filesystem::path exePath = dncdbg::GetExeAbsPath();
    return (exePath.parent_path() / dbgShimFileName).string();
}

// Every getter must return a non-null function pointer after a successful load.
inline void ExpectAllFunctionsResolved(const dncdbg::DbgShim &shim)
{
    EXPECT_NE(shim.GetCreateProcessForLaunch(), nullptr);
    EXPECT_NE(shim.GetResumeProcess(), nullptr);
    EXPECT_NE(shim.GetCloseResumeHandle(), nullptr);
    EXPECT_NE(shim.GetRegisterForRuntimeStartup(), nullptr);
    EXPECT_NE(shim.GetUnregisterForRuntimeStartup(), nullptr);
}

// Runs func() and checks that it throws std::invalid_argument with the given message. GoogleTest
// has no EXPECT_THROW variant that checks the exception text, so the exception is caught here; an
// unexpected exception type is reported as a failure as well.
template <typename Func>
void ExpectInvalidArgument(Func func, const std::string &expectedMessage)
{
    try
    {
        func();
        ADD_FAILURE() << "std::invalid_argument was not thrown";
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

} // namespace dbgshim_test

#endif // UNITTESTS_UTILS_DBGSHIM_TEST_UTIL_H
