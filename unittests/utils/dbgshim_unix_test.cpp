// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DbgShim loads the library with DLOpen() and DLSym(), which are implemented in utils/dynlibs_unix.cpp.
// The tests here cover the cases that depend on the POSIX loader and on the library name used per OS.
#if defined(__APPLE__) || defined(__linux__)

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

#if defined(__APPLE__)
// libSystem exports many symbols, but none of them are dbgshim exports.
constexpr const char *systemLibrary = "libSystem.B.dylib";
#else
// libc is always loaded in a Linux process, and it does not export dbgshim symbols.
constexpr const char *systemLibrary = "libc.so.6";
#endif

// A library that loads successfully but does not export the dbgshim functions must be rejected by
// the DLSym() check, which also releases the library handle before throwing.
TEST(DbgShimUnixTest, ConstructorThrowsWhenLibraryLacksDbgShimExports)
{
    ExpectInvalidArgument([]
    {
        DbgShim shim(systemLibrary);
    }, "Unable to dlsym for dbgshim module");
}

// The default constructor loads the library from the directory of the running executable. The test
// executable is not built next to the dbgshim library, so the library is normally not found there;
// if it is present, the constructor must load it with all functions resolved.
TEST(DbgShimUnixTest, DefaultConstructorLooksForLibraryNextToExecutable)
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

#endif // defined(__APPLE__) || defined(__linux__)
