// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The POSIX implementation of utils/dynlibs_unix.cpp is used on macOS and Linux.
#if defined(__APPLE__) || defined(__linux__)

#include "unit-tests/utils/filesystem_test_util.h"
#include "utils/dynlibs.h"
#include <cstdio>
#include <dlfcn.h>
#include <fcntl.h>
#include <iostream>
#include <sstream>
#include <unistd.h>
#include <utility>

namespace
{

namespace fs = std::filesystem;
namespace util = FileSystemTestUtil;
using DNCDbg::DLClose;
using DNCDbg::DLHandle;
using DNCDbg::DLOpen;
using DNCDbg::DLSym;

#if defined(__APPLE__)
constexpr const char *pSystemLibrary = "libSystem.B.dylib";
#else
constexpr const char *pSystemLibrary = "libc.so.6";
#endif

// The symbol is exported by the system library on both macOS and Linux.
constexpr const char *pSystemSymbol = "getpid";
// The name of a symbol that no loaded library exports.
constexpr const char *pMissingSymbol = "dncdbg_no_such_symbol";
// Permissions of the file that receives the captured messages: owner read and write only.
constexpr mode_t captureFileMode = 0600;

using GetPidFn = pid_t (*)();

// Returns the full path of the system library, as reported by the loader for one of its functions.
// The path depends on the OS and, on Linux, on the distribution, so it is queried at run time.
std::string SystemLibraryFullPath()
{
    Dl_info info{};
    if (::dladdr(reinterpret_cast<const void *>(&::getpid), &info) == 0 || info.dli_fname == nullptr)
    {
        return {};
    }
    return info.dli_fname;
}

// Redirects the standard error descriptor into a file, so the messages printed by the DL* functions can be
// checked. Stop() restores the descriptor and returns everything written to the file. The destructor restores
// the descriptor if Stop() was not called.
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
    StderrCapture(StderrCapture &&) = delete;
    StderrCapture &operator=(StderrCapture &&) = delete;

    [[nodiscard]] bool Start()
    {
        std::cerr.flush();
        // open() is variadic and takes the file mode as its third argument.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
        const int fileFd = ::open(m_file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, captureFileMode);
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

    [[nodiscard]] std::string Stop()
    {
        if (m_savedFd == -1)
        {
            return {};
        }

        std::cerr.flush();
        static_cast<void>(std::fflush(stderr));
        ::dup2(m_savedFd, STDERR_FILENO);
        ::close(m_savedFd);
        m_savedFd = -1;

        const std::ifstream in(m_file, std::ios::binary);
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
    const DLHandle handle = DLOpen(pSystemLibrary);
    ASSERT_NE(handle, nullptr);
    EXPECT_TRUE(DLClose(handle));
}

TEST_F(DynLibsUnixTest, DLOpenByFullPathReturnsHandle)
{
    const std::string path = SystemLibraryFullPath();
    ASSERT_FALSE(path.empty());

    const DLHandle handle = DLOpen(path.c_str());
    ASSERT_NE(handle, nullptr);
    EXPECT_NE(DLSym(handle, pSystemSymbol), nullptr);
    EXPECT_TRUE(DLClose(handle));
}

TEST_F(DynLibsUnixTest, DLSymResolvesFunctionFromLibrary)
{
    const DLHandle handle = DLOpen(pSystemLibrary);
    ASSERT_NE(handle, nullptr);

    void *const pSymbol = DLSym(handle, pSystemSymbol);
    ASSERT_NE(pSymbol, nullptr);
    EXPECT_EQ(reinterpret_cast<GetPidFn>(pSymbol)(), ::getpid());

    EXPECT_TRUE(DLClose(handle));
}

TEST_F(DynLibsUnixTest, DLOpenTwiceReturnsIndependentlyUsableHandles)
{
    const DLHandle first = DLOpen(pSystemLibrary);
    ASSERT_NE(first, nullptr);
    const DLHandle second = DLOpen(pSystemLibrary);
    ASSERT_NE(second, nullptr);

    // Closing one reference must not invalidate the other one.
    EXPECT_TRUE(DLClose(first));
    void *const pSymbol = DLSym(second, pSystemSymbol);
    ASSERT_NE(pSymbol, nullptr);
    EXPECT_EQ(reinterpret_cast<GetPidFn>(pSymbol)(), ::getpid());

    EXPECT_TRUE(DLClose(second));
}

TEST_F(DynLibsUnixTest, DLSymMissingSymbolFails)
{
    const DLHandle handle = DLOpen(pSystemLibrary);
    ASSERT_NE(handle, nullptr);

    EXPECT_EQ(DLSym(handle, pMissingSymbol), nullptr);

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
    const DLHandle handle = DLOpen(pSystemLibrary);
    ASSERT_NE(handle, nullptr);

    StderrCapture capture(Dir() / "stderr.txt");
    ASSERT_TRUE(capture.Start());
    const void *const pSymbol = DLSym(handle, pMissingSymbol);
    const std::string output = capture.Stop();

    EXPECT_EQ(pSymbol, nullptr);
    EXPECT_NE(output.find("dlsym() error: "), std::string::npos) << output;
    EXPECT_NE(output.find(pMissingSymbol), std::string::npos) << output;

    EXPECT_TRUE(DLClose(handle));
}

// DLSym() clears the previous dlerror() state before resolving, so a successful lookup after a failed one
// must not print the stale error again.
TEST_F(DynLibsUnixTest, DLSymSuccessAfterFailureDoesNotReportStaleError)
{
    const DLHandle handle = DLOpen(pSystemLibrary);
    ASSERT_NE(handle, nullptr);
    EXPECT_EQ(DLSym(handle, pMissingSymbol), nullptr);

    StderrCapture capture(Dir() / "stderr.txt");
    ASSERT_TRUE(capture.Start());
    const void *const pSymbol = DLSym(handle, pSystemSymbol);
    const std::string output = capture.Stop();

    EXPECT_NE(pSymbol, nullptr);
    EXPECT_EQ(output.find("dlsym() error: "), std::string::npos) << output;

    EXPECT_TRUE(DLClose(handle));
}

} // unnamed namespace

#endif // defined(__APPLE__) || defined(__linux__)
