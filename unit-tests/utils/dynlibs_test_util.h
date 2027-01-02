// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_UTILS_DYNLIBS_TEST_UTIL_H
#define UNIT_TESTS_UTILS_DYNLIBS_TEST_UTIL_H

#include "unit-tests/utils/filesystem_test_util.h"
#include "utils/dynlibs.h"
#include <filesystem>
#include <gtest/gtest.h>

// Helpers shared by the DynLibs unit tests on all platforms.
namespace DynLibsTestUtil
{

using DNCDbg::DLClose;
using DNCDbg::DLHandle;
using DNCDbg::DLOpen;

// The name of a library that the OS loader resolves by name and that every process has already loaded, so the
// tests can load it and resolve its symbols without a library file of their own. The name depends on the
// platform:
#if (defined(__APPLE__) && defined(__MACH__))
inline constexpr const char *pSystemLibrary = "libSystem.B.dylib";
#elif defined(__linux__)
inline constexpr const char *pSystemLibrary = "libc.so.6";
#elif defined(_WIN32)
inline constexpr const char *pSystemLibrary = "kernel32.dll";
#else
#error "Unsupported platform"
#endif

// The name of a symbol that no loaded library exports.
inline constexpr const char *pMissingSymbol = "dncdbg_no_such_symbol";

// Owns a library handle and releases it on destruction, so a test that fails before it calls Close() does not
// leave the library loaded. Close() releases the handle explicitly, which lets a test check the result of
// DLClose().
class LoadedLibrary
{
  public:

    explicit LoadedLibrary(const char *pPath)
        : m_handle(DLOpen(pPath))
    {
    }

    ~LoadedLibrary()
    {
        static_cast<void>(Close());
    }

    LoadedLibrary(const LoadedLibrary &) = delete;
    LoadedLibrary &operator=(const LoadedLibrary &) = delete;
    LoadedLibrary(LoadedLibrary &&) = delete;
    LoadedLibrary &operator=(LoadedLibrary &&) = delete;

    [[nodiscard]] DLHandle Get() const noexcept
    {
        return m_handle;
    }

    // Closes the handle once, so a repeated call reports a failure instead of releasing a stale handle.
    [[nodiscard]] bool Close()
    {
        if (m_handle == nullptr)
        {
            return false;
        }
        const bool closed = DLClose(m_handle);
        m_handle = nullptr;
        return closed;
    }

  private:

    DLHandle m_handle = nullptr;
};

// Base fixture: every test gets its own directory inside the system temporary directory, so tests do not
// share files, and the directory is removed with all its content when the test ends. The directory is a member
// of the fixture, so it is also removed when a test fails or reports a fatal error before its end.
class DynLibsFileTest : public ::testing::Test
{
  protected:

    [[nodiscard]] const std::filesystem::path &Dir() const
    {
        return m_dir.Path();
    }

  private:

    FileSystemTestUtil::TestDirectory m_dir;
};

} // namespace DynLibsTestUtil

#endif // UNIT_TESTS_UTILS_DYNLIBS_TEST_UTIL_H
