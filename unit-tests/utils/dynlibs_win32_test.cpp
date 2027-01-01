// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Windows implementation of utils/dynlibs_win32.cpp.
#ifdef _WIN32

#include "utils/dynlibs.h"
#include <cstddef>
#include <filesystem>
#include <gtest/gtest.h>
#include <string>
#include <windows.h>

namespace
{

namespace fs = std::filesystem;
using DNCDbg::DLClose;
using DNCDbg::DLHandle;
using DNCDbg::DLOpen;
using DNCDbg::DLSym;

// The calling convention of a Windows API function is WINAPI (__stdcall on x86), so the pointer type must use it too.
using GetCurrentProcessIdFn = DWORD(WINAPI *)();

// kernel32.dll is always loaded in a Windows process, so it is a safe library to load and resolve symbols from.
constexpr const char *pSystemLibrary = "kernel32.dll";
constexpr const char *pSystemSymbol = "GetCurrentProcessId";
// The name of a symbol that no loaded library exports.
constexpr const char *pMissingSymbol = "dncdbg_no_such_symbol";

// Returns the full path of kernel32.dll in the system directory.
std::string SystemLibraryFullPath()
{
    std::string systemDir(MAX_PATH, '\0');
    const UINT size = ::GetSystemDirectoryA(systemDir.data(), static_cast<UINT>(systemDir.size()));
    if (size == 0 || static_cast<size_t>(size) >= systemDir.size())
    {
        ADD_FAILURE() << "GetSystemDirectoryA() failed, error " << ::GetLastError();
        return {};
    }
    systemDir.resize(size);
    return (fs::path(systemDir) / pSystemLibrary).string();
}

TEST(DynLibsWin32Test, DLOpenSystemLibraryReturnsHandle)
{
    const DLHandle handle = DLOpen(pSystemLibrary);
    ASSERT_NE(handle, nullptr);
    EXPECT_TRUE(DLClose(handle));
}

// A module that is already loaded keeps its base address, so the loader returns the handle that
// GetModuleHandleA() reports for it.
TEST(DynLibsWin32Test, DLOpenLoadedModuleReturnsSameModuleHandle)
{
    const HMODULE expected = ::GetModuleHandleA(pSystemLibrary);
    ASSERT_NE(expected, nullptr);

    const DLHandle handle = DLOpen(pSystemLibrary);
    ASSERT_NE(handle, nullptr);
    EXPECT_EQ(reinterpret_cast<HMODULE>(handle), expected);

    EXPECT_TRUE(DLClose(handle));
}

TEST(DynLibsWin32Test, DLOpenByFullPathReturnsHandle)
{
    const std::string path = SystemLibraryFullPath();
    ASSERT_FALSE(path.empty());

    const DLHandle handle = DLOpen(path.c_str());
    ASSERT_NE(handle, nullptr);
    EXPECT_EQ(reinterpret_cast<HMODULE>(handle), ::GetModuleHandleA(pSystemLibrary));

    EXPECT_TRUE(DLClose(handle));
}

TEST(DynLibsWin32Test, DLSymResolvesFunctionFromLibrary)
{
    const DLHandle handle = DLOpen(pSystemLibrary);
    ASSERT_NE(handle, nullptr);

    void *const pSymbol = DLSym(handle, pSystemSymbol);
    ASSERT_NE(pSymbol, nullptr);
    EXPECT_EQ(reinterpret_cast<GetCurrentProcessIdFn>(pSymbol)(), ::GetCurrentProcessId());

    EXPECT_TRUE(DLClose(handle));
}

TEST(DynLibsWin32Test, DLSymMissingSymbolFails)
{
    const DLHandle handle = DLOpen(pSystemLibrary);
    ASSERT_NE(handle, nullptr);

    EXPECT_EQ(DLSym(handle, pMissingSymbol), nullptr);

    EXPECT_TRUE(DLClose(handle));
}

TEST(DynLibsWin32Test, DLOpenTwiceReturnsIndependentlyUsableHandles)
{
    const DLHandle first = DLOpen(pSystemLibrary);
    ASSERT_NE(first, nullptr);
    const DLHandle second = DLOpen(pSystemLibrary);
    ASSERT_NE(second, nullptr);

    // Releasing one reference must not invalidate the other one.
    EXPECT_TRUE(DLClose(first));
    void *const pSymbol = DLSym(second, pSystemSymbol);
    ASSERT_NE(pSymbol, nullptr);
    EXPECT_EQ(reinterpret_cast<GetCurrentProcessIdFn>(pSymbol)(), ::GetCurrentProcessId());

    EXPECT_TRUE(DLClose(second));
}

TEST(DynLibsWin32Test, DLOpenMissingLibraryByNameFails)
{
    EXPECT_EQ(DLOpen("dncdbg_no_such_library.dll"), nullptr);
}

} // unnamed namespace

#endif // _WIN32
