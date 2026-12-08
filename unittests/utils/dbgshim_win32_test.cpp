// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DbgShim loads the library with LoadLibraryExA() and GetProcAddress(), which are implemented in
// utils/dynlibs_win32.cpp. The tests here cover the cases that depend on the Windows loader.
#ifdef _WIN32

#include "utils/dbgshim.h"
#include <gtest/gtest.h>
#include <windows.h>
#include <filesystem>
#include <stdexcept>
#include <string>

namespace
{

namespace fs = std::filesystem;
using dncdbg::DbgShim;

// kernel32.dll is always loaded in a Windows process, and it does not export dbgshim functions.
constexpr const char *kSystemLibrary = "kernel32.dll";

// A library that loads successfully but does not export the dbgshim functions must be rejected by
// the GetProcAddress() check.
TEST(DbgShimWin32Test, ConstructorThrowsWhenLibraryLacksDbgShimExports)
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

// The default constructor loads dbgshim.dll from the directory of the running executable. The test
// executable is not built next to dbgshim.dll, so the library is normally not found there. Either way,
// the constructor must succeed with all functions resolved, or throw with the expected library path.
TEST(DbgShimWin32Test, DefaultConstructorLooksForLibraryNextToExecutable)
{
    const std::string exeDir = fs::path(dncdbg::GetExeAbsPath()).parent_path().string();
    const std::string expectedPath = (fs::path(exeDir) / "dbgshim.dll").string();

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

#endif // _WIN32
