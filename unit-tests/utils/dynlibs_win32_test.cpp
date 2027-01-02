// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Tests for the Windows implementation in utils/dynlibs_win32.cpp.
#ifdef _WIN32

#include "unit-tests/utils/dynlibs_test_util.h"
#include <windows.h>

namespace
{

namespace fs = std::filesystem;
using DNCDbg::DLOpen;
using DNCDbg::DLSym;
using DynLibsTestUtil::LoadedLibrary;
using DynLibsTestUtil::pMissingSymbol;
using DynLibsTestUtil::pSystemLibrary;

// The calling convention of a Windows API function is WINAPI (__stdcall on x86), so the pointer type must use it too.
using GetCurrentProcessIdFn = DWORD(WINAPI *)();

// The symbol is exported by kernel32.dll.
constexpr const char *pSystemSymbol = "GetCurrentProcessId";

// Returns the full path of kernel32.dll in the system directory.
std::string SystemLibraryFullPath()
{
    std::string systemDir(MAX_PATH, '\0');
    UINT size = ::GetSystemDirectoryA(systemDir.data(), static_cast<UINT>(systemDir.size()));
    if (size >= systemDir.size())
    {
        // A buffer that is too small receives the required size, including the terminating null character, so the
        // buffer is resized to that size and the path is requested again.
        systemDir.resize(size);
        size = ::GetSystemDirectoryA(systemDir.data(), static_cast<UINT>(systemDir.size()));
    }
    if (size == 0 || size >= systemDir.size())
    {
        // The error code is read before ADD_FAILURE(), because the reporting code may change it.
        const DWORD lastError = ::GetLastError();
        ADD_FAILURE() << "GetSystemDirectoryA() failed, error " << lastError << ", reported size " << size;
        return {};
    }
    systemDir.resize(size);
    return (fs::path(systemDir) / pSystemLibrary).string();
}

// A module that the loader resolves by name is loaded, so DLOpen() returns a handle that DLClose() releases.
TEST(DynLibsWin32Test, DLOpenSystemLibraryReturnsHandle)
{
    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    EXPECT_TRUE(library.Close());
}

// A module that is already loaded keeps its base address, so the loader returns the handle that
// GetModuleHandleA() reports for it.
TEST(DynLibsWin32Test, DLOpenLoadedModuleReturnsSameModuleHandle)
{
    const HMODULE expected = ::GetModuleHandleA(pSystemLibrary);
    ASSERT_NE(expected, nullptr);

    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    EXPECT_EQ(reinterpret_cast<HMODULE>(library.Get()), expected);
    EXPECT_TRUE(library.Close());
}

// The full path is passed to the OS loader unchanged, so the loaded module is the one GetModuleHandleA() reports
// for the library name, and its symbols resolve.
TEST(DynLibsWin32Test, DLOpenByFullPathReturnsHandle)
{
    const std::string path = SystemLibraryFullPath();
    ASSERT_FALSE(path.empty());

    const HMODULE expected = ::GetModuleHandleA(pSystemLibrary);
    ASSERT_NE(expected, nullptr);

    LoadedLibrary library(path.c_str());
    ASSERT_NE(library.Get(), nullptr);

    EXPECT_EQ(reinterpret_cast<HMODULE>(library.Get()), expected);
    EXPECT_NE(DLSym(library.Get(), pSystemSymbol), nullptr);
    EXPECT_TRUE(library.Close());
}

// The resolved function address can be called, so DLSym() returns the address of the actual function.
TEST(DynLibsWin32Test, DLSymResolvesFunctionFromLibrary)
{
    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    void *const pSymbol = DLSym(library.Get(), pSystemSymbol);
    ASSERT_NE(pSymbol, nullptr);
    EXPECT_EQ(reinterpret_cast<GetCurrentProcessIdFn>(pSymbol)(), ::GetCurrentProcessId());

    EXPECT_TRUE(library.Close());
}

// A name that no module exports names no export, so the lookup fails.
TEST(DynLibsWin32Test, DLSymMissingSymbolFails)
{
    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    EXPECT_EQ(DLSym(library.Get(), pMissingSymbol), nullptr);

    EXPECT_TRUE(library.Close());
}

// An empty symbol name matches no export, so the lookup fails.
TEST(DynLibsWin32Test, DLSymEmptySymbolNameFails)
{
    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    EXPECT_EQ(DLSym(library.Get(), ""), nullptr);

    EXPECT_TRUE(library.Close());
}

// A failed lookup leaves no state behind, so the following lookup of an exported symbol still resolves.
TEST(DynLibsWin32Test, DLSymSuccessAfterFailureReturnsSymbol)
{
    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);
    EXPECT_EQ(DLSym(library.Get(), pMissingSymbol), nullptr);

    EXPECT_NE(DLSym(library.Get(), pSystemSymbol), nullptr);

    EXPECT_TRUE(library.Close());
}

// A handle stays usable after DLClose() releases another handle to the same module.
TEST(DynLibsWin32Test, DLOpenTwiceReturnsIndependentlyUsableHandles)
{
    LoadedLibrary firstLibrary(pSystemLibrary);
    ASSERT_NE(firstLibrary.Get(), nullptr);
    LoadedLibrary secondLibrary(pSystemLibrary);
    ASSERT_NE(secondLibrary.Get(), nullptr);

    EXPECT_TRUE(firstLibrary.Close());
    void *const pSymbol = DLSym(secondLibrary.Get(), pSystemSymbol);
    ASSERT_NE(pSymbol, nullptr);
    EXPECT_EQ(reinterpret_cast<GetCurrentProcessIdFn>(pSymbol)(), ::GetCurrentProcessId());

    EXPECT_TRUE(secondLibrary.Close());
}

// A closed module can be loaded again, so the loader returns a usable handle for it.
TEST(DynLibsWin32Test, DLOpenAfterCloseReturnsUsableHandle)
{
    {
        LoadedLibrary library(pSystemLibrary);
        ASSERT_NE(library.Get(), nullptr);
        EXPECT_TRUE(library.Close());
    }

    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    EXPECT_NE(DLSym(library.Get(), pSystemSymbol), nullptr);
    EXPECT_TRUE(library.Close());
}

} // unnamed namespace

#endif // _WIN32
