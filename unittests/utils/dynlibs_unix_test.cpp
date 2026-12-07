// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// POSIX implementation of utils/dynlibs_unix.cpp is used on macOS and Linux.
#if defined(__APPLE__) || defined(__linux__)

#include "utils/dynlibs.h"
#include "filesystem_test_util.h"
#include <gtest/gtest.h>
#include <fcntl.h>
#include <sys/types.h>
#include <unistd.h>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <utility>

namespace
{

namespace fs = std::filesystem;
namespace util = filesystem_test;
using dncdbg::DLClose;
using dncdbg::DLHandle;
using dncdbg::DLOpen;
using dncdbg::DLSym;

#if defined(__APPLE__)
constexpr const char *kSystemLibrary = "libSystem.B.dylib";
#else
constexpr const char *kSystemLibrary = "libc.so.6";
#endif

// The symbol is exported by the system library on both macOS and Linux.
constexpr const char *kSystemSymbol = "getpid";

using GetPidFn = pid_t (*)();

// Redirects the standard error descriptor into a file, so the messages printed by the DL* functions can be checked.
// Stop() restores the descriptor and returns everything written to it. The destructor restores it if Stop() was not called.
class StderrCapture
{
  public:
    explicit StderrCapture(fs::path file)
        : m_file(std::move(file))
    {
    }

    ~StderrCapture()
    {
        static_cast<void>(Stop());
    }

    StderrCapture(const StderrCapture &) = delete;
    StderrCapture &operator=(const StderrCapture &) = delete;

    [[nodiscard]] bool Start()
    {
        std::cerr.flush();
        const int fileFd = ::open(m_file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fileFd == -1)
        {
            return false;
        }

        m_savedFd = ::dup(STDERR_FILENO);
        if (m_savedFd == -1 || ::dup2(fileFd, STDERR_FILENO) == -1)
        {
            ::close(fileFd);
            if (m_savedFd != -1)
            {
                ::close(m_savedFd);
                m_savedFd = -1;
            }
            return false;
        }

        ::close(fileFd);
        return true;
    }

    std::string Stop()
    {
        if (m_savedFd == -1)
        {
            return {};
        }

        std::cerr.flush();
        std::fflush(stderr);
        ::dup2(m_savedFd, STDERR_FILENO);
        ::close(m_savedFd);
        m_savedFd = -1;

        std::ifstream in(m_file, std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        return text.str();
    }

  private:
    fs::path m_file;
    int m_savedFd = -1;
};

class DynLibsUnixTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        m_dir = util::CreateTestDirectory();
    }

    void TearDown() override
    {
        util::RemoveTestDirectory(m_dir);
    }

    [[nodiscard]] const fs::path &Dir() const
    {
        return m_dir;
    }

  private:
    fs::path m_dir;
};

TEST_F(DynLibsUnixTest, DLOpenSystemLibraryReturnsHandle)
{
    DLHandle handle = DLOpen(kSystemLibrary);
    ASSERT_NE(handle, nullptr);
    EXPECT_TRUE(DLClose(handle));
}

TEST_F(DynLibsUnixTest, DLSymResolvesFunctionFromLibrary)
{
    DLHandle handle = DLOpen(kSystemLibrary);
    ASSERT_NE(handle, nullptr);

    void *symbol = DLSym(handle, kSystemSymbol);
    ASSERT_NE(symbol, nullptr);
    EXPECT_EQ(reinterpret_cast<GetPidFn>(symbol)(), ::getpid());

    EXPECT_TRUE(DLClose(handle));
}

TEST_F(DynLibsUnixTest, DLOpenTwiceReturnsIndependentlyUsableHandles)
{
    DLHandle first = DLOpen(kSystemLibrary);
    ASSERT_NE(first, nullptr);
    DLHandle second = DLOpen(kSystemLibrary);
    ASSERT_NE(second, nullptr);

    // Closing one reference must not invalidate the other one.
    EXPECT_TRUE(DLClose(first));
    void *symbol = DLSym(second, kSystemSymbol);
    ASSERT_NE(symbol, nullptr);
    EXPECT_EQ(reinterpret_cast<GetPidFn>(symbol)(), ::getpid());

    EXPECT_TRUE(DLClose(second));
}

TEST_F(DynLibsUnixTest, DLSymMissingSymbolFails)
{
    DLHandle handle = DLOpen(kSystemLibrary);
    ASSERT_NE(handle, nullptr);

    EXPECT_EQ(DLSym(handle, "dncdbg_no_such_symbol"), nullptr);

    EXPECT_TRUE(DLClose(handle));
}

TEST_F(DynLibsUnixTest, DLOpenMissingFileReportsErrorToStderr)
{
    const std::string path = (Dir() / "dncdbg_missing_library.so").string();

    StderrCapture capture(Dir() / "stderr.txt");
    ASSERT_TRUE(capture.Start());
    const DLHandle handle = DLOpen(path.c_str());
    const std::string output = capture.Stop();

    EXPECT_EQ(handle, nullptr);
    EXPECT_NE(output.find("dlopen() error: "), std::string::npos) << output;
    EXPECT_NE(output.find("dncdbg_missing_library"), std::string::npos) << output;
}

TEST_F(DynLibsUnixTest, DLSymMissingSymbolReportsErrorToStderr)
{
    DLHandle handle = DLOpen(kSystemLibrary);
    ASSERT_NE(handle, nullptr);

    StderrCapture capture(Dir() / "stderr.txt");
    ASSERT_TRUE(capture.Start());
    const void *symbol = DLSym(handle, "dncdbg_no_such_symbol");
    const std::string output = capture.Stop();

    EXPECT_EQ(symbol, nullptr);
    EXPECT_NE(output.find("dlsym() error: "), std::string::npos) << output;

    EXPECT_TRUE(DLClose(handle));
}

// DLSym() clears the previous dlerror() state before resolving, so a successful lookup after a failed one
// must not print the stale error again.
TEST_F(DynLibsUnixTest, DLSymSuccessAfterFailureDoesNotReportStaleError)
{
    DLHandle handle = DLOpen(kSystemLibrary);
    ASSERT_NE(handle, nullptr);
    EXPECT_EQ(DLSym(handle, "dncdbg_no_such_symbol"), nullptr);

    StderrCapture capture(Dir() / "stderr.txt");
    ASSERT_TRUE(capture.Start());
    const void *symbol = DLSym(handle, kSystemSymbol);
    const std::string output = capture.Stop();

    EXPECT_NE(symbol, nullptr);
    EXPECT_EQ(output.find("dlsym() error: "), std::string::npos) << output;

    EXPECT_TRUE(DLClose(handle));
}

} // unnamed namespace

#endif // defined(__APPLE__) || defined(__linux__)

