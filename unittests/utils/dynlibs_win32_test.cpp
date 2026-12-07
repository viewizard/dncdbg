// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Windows implementation of utils/dynlibs_win32.cpp.
#ifdef _WIN32

#include "utils/dynlibs.h"
#include <gtest/gtest.h>
#include <windows.h>
#include <cstddef>
#include <filesystem>
#include <string>

namespace
{

namespace fs = std::filesystem;
using dncdbg::DLClose;
using dncdbg::DLHandle;
using dncdbg::DLOpen;
using dncdbg::DLSym;

// The calling convention of a Windows API function is WINAPI (__stdcall on x86), so the pointer type must use it too.
using GetCurrentProcessIdFn = DWORD(WINAPI *)();

// kernel32.dll is always loaded in a Windows process, so it is a safe library to load and resolve symbols from.
constexpr const char *kSystemLibrary = "kernel32.dll";
constexpr const char *kSystemSymbol = "GetCurrentProcessId";

// Returns the full path of kernel32.dll in the system directory.
std::string SystemLibraryFullPath()
{
    std::string systemDir(MAX_PATH, '\0');
    const UINT size = ::GetSystemDirectoryA(systemDir.data(), static_cast<UINT>(systemDir.size()));
    EXPECT_GT(size, 0U);
    EXPECT_LT(static_cast<std::size_t>(size), systemDir.size());
    systemDir.resize(size);
    return (fs::path(systemDir) / kSystemLibrary).string();
}

TEST(DynLibsWin32Test, DLOpenSystemLibraryReturnsHandle)
{
    DLHandle handle = DLOpen(kSystemLibrary);
    ASSERT_NE(handle, nullptr);
    EXPECT_TRUE(DLClose(handle));
}

TEST(DynLibsWin32Test, DLOpenLoadedModuleReturnsSameModuleHandle)
{
    const HMODULE expected = ::GetModuleHandleA(kSystemLibrary);
    ASSERT_NE(expected, nullptr);

    DLHandle handle = DLOpen(kSystemLibrary);
    ASSERT_NE(handle, nullptr);
    EXPECT_EQ(reinterpret_cast<HMODULE>(handle), expected);

    EXPECT_TRUE(DLClose(handle));
}

TEST(DynLibsWin32Test, DLOpenByFullPathReturnsHandle)
{
    const std::string path = SystemLibraryFullPath();
    DLHandle handle = DLOpen(path.c_str());
    ASSERT_NE(handle, nullptr);
    EXPECT_EQ(reinterpret_cast<HMODULE>(handle), ::GetModuleHandleA(kSystemLibrary));

    EXPECT_TRUE(DLClose(handle));
}

TEST(DynLibsWin32Test, DLSymResolvesFunctionFromLibrary)
{
    DLHandle handle = DLOpen(kSystemLibrary);
    ASSERT_NE(handle, nullptr);

    void *symbol = DLSym(handle, kSystemSymbol);
    ASSERT_NE(symbol, nullptr);
    EXPECT_EQ(reinterpret_cast<GetCurrentProcessIdFn>(symbol)(), ::GetCurrentProcessId());

    EXPECT_TRUE(DLClose(handle));
}

TEST(DynLibsWin32Test, DLSymMissingSymbolFails)
{
    DLHandle handle = DLOpen(kSystemLibrary);
    ASSERT_NE(handle, nullptr);

    EXPECT_EQ(DLSym(handle, "dncdbg_no_such_symbol"), nullptr);

    EXPECT_TRUE(DLClose(handle));
}

TEST(DynLibsWin32Test, DLOpenTwiceReturnsIndependentlyUsableHandles)
{
    DLHandle first = DLOpen(kSystemLibrary);
    ASSERT_NE(first, nullptr);
    DLHandle second = DLOpen(kSystemLibrary);
    ASSERT_NE(second, nullptr);

    // Releasing one reference must not invalidate the other one.
    EXPECT_TRUE(DLClose(first));
    void *symbol = DLSym(second, kSystemSymbol);
    ASSERT_NE(symbol, nullptr);
    EXPECT_EQ(reinterpret_cast<GetCurrentProcessIdFn>(symbol)(), ::GetCurrentProcessId());

    EXPECT_TRUE(DLClose(second));
}

TEST(DynLibsWin32Test, DLOpenMissingLibraryByNameFails)
{
    EXPECT_EQ(DLOpen("dncdbg_no_such_library.dll"), nullptr);
}

// FreeLibrary() fails for a NULL module, so DLClose() must report the failure as `false`.
TEST(DynLibsWin32Test, DLCloseNullHandleFails)
{
    EXPECT_FALSE(DLClose(nullptr));
}

} // unnamed namespace

#endif // _WIN32
