// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The rejection of null arguments and the failure cases of DLOpen() are the same on every OS, so this file is
// built and run on every platform. The tests that need no files use the DynLibsTest suite, and the tests that
// check how the OS loader treats a file use the DynLibsFileTest fixture, which gives every test its own temporary
// directory. Loading a library, resolving its symbols and reporting the loader errors depend on the OS API and
// are tested in dynlibs_unix_test.cpp (macOS, Linux) and dynlibs_win32_test.cpp (Windows).

#include "unit-tests/utils/dynlibs_test_util.h"

namespace
{

namespace fs = std::filesystem;
namespace util = FileSystemTestUtil;
using DNCDbg::DLClose;
using DNCDbg::DLOpen;
using DNCDbg::DLSym;
using DynLibsTestUtil::DynLibsFileTest;
using DynLibsTestUtil::LoadedLibrary;
using DynLibsTestUtil::pMissingSymbol;
using DynLibsTestUtil::pSystemLibrary;

// A null path specifies no library, so DLOpen() must reject it instead of asking the OS loader for one.
TEST(DynLibsTest, DLOpenNullPathFails)
{
    EXPECT_EQ(DLOpen(nullptr), nullptr);
}

// An empty path names no file, so the OS loader rejects it.
TEST(DynLibsTest, DLOpenEmptyPathFails)
{
    EXPECT_EQ(DLOpen(""), nullptr);
}

// A bare library name is resolved through the search path of the OS loader; a name that no search
// directory contains names no library, so the load fails.
TEST(DynLibsTest, DLOpenMissingLibraryByNameFails)
{
    EXPECT_EQ(DLOpen("dncdbg_no_such_library"), nullptr);
}

// A failed load leaves no state behind, so a library that the loader can resolve still loads after it.
TEST(DynLibsTest, DLOpenSuccessAfterFailureReturnsHandle)
{
    EXPECT_EQ(DLOpen("dncdbg_no_such_library"), nullptr);

    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    EXPECT_TRUE(library.Close());
}

// A null handle references no loaded library, so DLSym() must reject it instead of passing it to the OS loader,
// whatever the symbol name is.
TEST(DynLibsTest, DLSymNullHandleFails)
{
    EXPECT_EQ(DLSym(nullptr, pMissingSymbol), nullptr);
    EXPECT_EQ(DLSym(nullptr, nullptr), nullptr);
}

// A null symbol name names no symbol, so DLSym() must reject it instead of passing it to the OS loader.
TEST(DynLibsTest, DLSymNullSymbolNameFails)
{
    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    EXPECT_EQ(DLSym(library.Get(), nullptr), nullptr);

    EXPECT_TRUE(library.Close());
}

// A null handle references no loaded library, so DLClose() must report the failure as `false`
// instead of passing it to the OS loader.
TEST(DynLibsTest, DLCloseNullHandleFails)
{
    EXPECT_FALSE(DLClose(nullptr));
}

// A path that names no existing file cannot be loaded, so the load fails.
TEST_F(DynLibsFileTest, DLOpenMissingFileFails)
{
    const std::string path = (Dir() / "dncdbg_missing_library.so").string();
    EXPECT_EQ(DLOpen(path.c_str()), nullptr);
}

// An empty file is not a library, so the OS loader rejects it.
TEST_F(DynLibsFileTest, DLOpenEmptyFileFails)
{
    const std::string path = util::CreateTestFile(Dir() / "empty_library.so").string();
    EXPECT_EQ(DLOpen(path.c_str()), nullptr);
}

// A text file with a library file extension is not a library, so the OS loader rejects it.
TEST_F(DynLibsFileTest, DLOpenTextFileWithLibraryExtensionFails)
{
    const fs::path filePath = Dir() / "text_library.dll";
    std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
    out << "This file has a library extension, but it is not a library.\n";
    out.close();
    ASSERT_FALSE(out.fail()) << "Unable to create " << filePath.u8string();

    const std::string path = filePath.string();
    EXPECT_EQ(DLOpen(path.c_str()), nullptr);
}

// A directory is not a library, so the OS loader rejects it.
TEST_F(DynLibsFileTest, DLOpenDirectoryFails)
{
    const std::string path = Dir().string();
    EXPECT_EQ(DLOpen(path.c_str()), nullptr);
}

} // unnamed namespace
