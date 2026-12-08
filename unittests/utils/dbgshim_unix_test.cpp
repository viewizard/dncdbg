// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DbgShim loads the library with DLOpen() and DLSym(), which are implemented in utils/dynlibs_unix.cpp.
// The tests here cover the cases that depend on the POSIX loader and on the library name used per OS.
#if defined(__APPLE__) || defined(__linux__)

#include "utils/dbgshim.h"
#include <gtest/gtest.h>
#include <cstddef>
#include <filesystem>
#include <stdexcept>
#include <string>

namespace
{

namespace fs = std::filesystem;
using dncdbg::DbgShim;

#if defined(__APPLE__)
constexpr const char *kDbgShimFileName = "libdbgshim.dylib";
// libSystem exports many symbols, but none of them are dbgshim exports.
constexpr const char *kSystemLibrary = "libSystem.B.dylib";
#else
constexpr const char *kDbgShimFileName = "libdbgshim.so";
// libc is always loaded in a Linux process, and it does not export dbgshim symbols.
constexpr const char *kSystemLibrary = "libc.so.6";
#endif

// A library that loads successfully but does not export the dbgshim functions must be rejected by
// the dlsym check, which also releases the library handle before throwing.
TEST(DbgShimUnixTest, ConstructorThrowsWhenLibraryLacksDbgShimExports)
{
    try
    {
        DbgShim shim(kSystemLibrary);
        FAIL() << "DbgShim must throw for a library without dbgshim exports";
    }
    catch (const std::invalid_argument &e)
    {
        EXPECT_EQ(std::string(e.what()), "Unable to dlsym for dbgshim module");
    }
}

// The default constructor loads the library from the directory of the running executable. The test
// executable is not built next to libdbgshim, so the library is normally not found there. Either way,
// the constructor must succeed with all functions resolved, or throw with the expected library path.
TEST(DbgShimUnixTest, DefaultConstructorLooksForLibraryNextToExecutable)
{
    const std::string exeDir = fs::path(dncdbg::GetExeAbsPath()).parent_path().string();
    const std::string expectedPath = (fs::path(exeDir) / kDbgShimFileName).string();

    try
    {
        DbgShim shim;
        EXPECT_NE(shim.GetCreateProcessForLaunch(), nullptr);
        EXPECT_NE(shim.GetResumeProcess(), nullptr);
        EXPECT_NE(shim.GetCloseResumeHandle(), nullptr);
        EXPECT_NE(shim.GetRegisterForRuntimeStartup(), nullptr);
        EXPECT_NE(shim.GetUnregisterForRuntimeStartup(), nullptr);
    }
    catch (const std::invalid_argument &e)
    {
        EXPECT_EQ(std::string(e.what()), "Unable to load " + expectedPath);
    }
}

} // unnamed namespace

#endif // defined(__APPLE__) || defined(__linux__)
