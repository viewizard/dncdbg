// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DbgShim loads the library with LoadLibraryExA() and GetProcAddress(), which are implemented in
// utils/dynlibs_win32.cpp. The tests here cover the cases that depend on the Windows loader.
#ifdef _WIN32

#include "dbgshim_test_util.h"
#include "utils/dbgshim.h"
#include <filesystem>
#include <gtest/gtest.h>
#include <string>

namespace
{

namespace fs = std::filesystem;
using dbgshim_test::DefaultLibPath;
using dbgshim_test::ExpectAllFunctionsResolved;
using dbgshim_test::ExpectInvalidArgument;
using dncdbg::DbgShim;

// kernel32.dll is always loaded in a Windows process, and it does not export dbgshim functions.
constexpr const char *systemLibrary = "kernel32.dll";

// A library that loads successfully but does not export the dbgshim functions must be rejected by
// the GetProcAddress() check, which also releases the library handle before throwing.
TEST(DbgShimWin32Test, ConstructorThrowsWhenLibraryLacksDbgShimExports)
{
    ExpectInvalidArgument([]
    {
        DbgShim shim(systemLibrary);
    }, "Unable to dlsym for dbgshim module");
}

// The default constructor loads dbgshim.dll from the directory of the running executable. The test
// executable is not built next to dbgshim.dll, so the library is normally not found there; if it is
// present, the constructor must load it with all functions resolved.
TEST(DbgShimWin32Test, DefaultConstructorLooksForLibraryNextToExecutable)
{
    const std::string expectedPath = DefaultLibPath();
    if (fs::exists(expectedPath))
    {
        DbgShim shim;
        ExpectAllFunctionsResolved(shim);
    }
    else
    {
        ExpectInvalidArgument([]
        {
            DbgShim shim;
        }, "Unable to load " + expectedPath);
    }
}

} // unnamed namespace

#endif // _WIN32
