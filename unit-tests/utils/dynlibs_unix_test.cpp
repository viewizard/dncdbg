// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The POSIX implementation of utils/dynlibs_unix.cpp is used on macOS and Linux.
#if defined(__APPLE__) || defined(__linux__)

#include "unit-tests/utils/dynlibs_test_util.h"
#include "utils/logger.h"
#include <dlfcn.h>
#include <iostream>
#include <sstream>
#include <unistd.h>

namespace
{

namespace fs = std::filesystem;
using DNCDbg::DLClose;
using DNCDbg::DLHandle;
using DNCDbg::DLOpen;
using DNCDbg::DLSym;
using DNCDbg::Logger;
using DNCDbg::LogLevel;
using DynLibsTestUtil::DynLibsFileTest;
using DynLibsTestUtil::LoadedLibrary;
using DynLibsTestUtil::pMissingSymbol;
using DynLibsTestUtil::pSystemLibrary;

// The symbol is exported by the system library on both macOS and Linux.
constexpr const char *pSystemSymbol = "getpid";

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

// Returns the content of the file, or an empty string if the file cannot be read.
std::string ReadFile(const fs::path &filePath)
{
    const std::ifstream input(filePath, std::ios::binary);
    std::ostringstream text;
    text << input.rdbuf();
    return text.str();
}

// Redirects the standard error stream into a string, so the messages printed by the DL* functions can be
// checked. The capture starts with the object, and Stop() restores the stream and returns everything that was
// written to it. The destructor restores the stream if Stop() was not called.
class StderrCapture
{
  public:

    StderrCapture()
        : m_pSavedBuf(std::cerr.rdbuf(m_text.rdbuf()))
    {
    }

    ~StderrCapture()
    {
        Restore();
    }

    StderrCapture(const StderrCapture &) = delete;
    StderrCapture &operator=(const StderrCapture &) = delete;
    StderrCapture(StderrCapture &&) = delete;
    StderrCapture &operator=(StderrCapture &&) = delete;

    // Restores the error stream and returns everything that was written to the capture.
    [[nodiscard]] std::string Stop()
    {
        Restore();
        return m_text.str();
    }

  private:

    // Puts the original buffer back, so the output that follows goes to the error stream again.
    void Restore()
    {
        if (m_pSavedBuf == nullptr)
        {
            return;
        }

        std::cerr.rdbuf(m_pSavedBuf);
        m_pSavedBuf = nullptr;
    }

    std::ostringstream m_text;
    std::streambuf *m_pSavedBuf = nullptr;
};

class DynLibsUnixTest : public DynLibsFileTest
{
};

// Fixture for the tests that check the log records of the DL* functions: every test gets its own log file inside
// its directory. The DL* functions log their errors at the error level, which the default log level enables.
class DynLibsUnixLogTest : public DynLibsFileTest
{
  protected:

    void SetUp() override
    {
        // The log level is process-wide state that another test could have changed, so it is set explicitly, the
        // same way as in LoggerFileTest.
        Logger::SetLogLevel("INFO");
        m_logPath = Dir() / "dncdbg.log";
        const std::string path = m_logPath.string();
        Logger::OpenLogStream(path.c_str());
        // The log file must be writable, otherwise a check below would report a missing record instead of the
        // reason why the record is missing.
        ASSERT_TRUE(Logger::IsEnabled(LogLevel::ERR)) << "Unable to open the log file: '" << path << "'";
    }

    void TearDown() override
    {
        // The logger has no close function. Opening an empty name closes the current file and fails, so nothing
        // is written to the log until the next successful OpenLogStream() call.
        Logger::OpenLogStream("");
        // The log level is restored to the default value, so the other tests do not depend on this fixture.
        Logger::SetLogLevel("INFO");
    }

    // Returns the records that were written to the log file so far.
    [[nodiscard]] std::string ReadLog() const
    {
        return ReadFile(m_logPath);
    }

  private:

    fs::path m_logPath;
};

// A library that the loader resolves by name is loaded, so DLOpen() returns a handle that DLClose() releases.
TEST_F(DynLibsUnixTest, DLOpenSystemLibraryReturnsHandle)
{
    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    EXPECT_TRUE(library.Close());
}

// A successful load is no error, so nothing must be written to the error stream.
TEST_F(DynLibsUnixTest, DLOpenSystemLibraryReportsNoErrorToStderr)
{
    StderrCapture capture;
    LoadedLibrary library(pSystemLibrary);
    const std::string output = capture.Stop();

    ASSERT_NE(library.Get(), nullptr) << output;
    EXPECT_EQ(output.find("dlopen() error: "), std::string::npos) << output;

    EXPECT_TRUE(library.Close());
}

// A successful close is no error, so nothing must be written to the error stream.
TEST_F(DynLibsUnixTest, DLCloseSystemLibraryReportsNoErrorToStderr)
{
    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    StderrCapture capture;
    const bool closed = library.Close();
    const std::string output = capture.Stop();

    EXPECT_TRUE(closed) << output;
    EXPECT_EQ(output.find("dlclose() error: "), std::string::npos) << output;
}

// The null arguments are rejected before the OS loader is called, so the loader is never asked about them and no
// loader error is reported.
TEST_F(DynLibsUnixTest, NullArgumentsReportNoErrorToStderr)
{
    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    StderrCapture capture;
    const DLHandle handle = DLOpen(nullptr);
    const void *const pSymbolOfNullHandle = DLSym(nullptr, pSystemSymbol);
    const void *const pSymbolOfNullName = DLSym(library.Get(), nullptr);
    const bool closed = DLClose(nullptr);
    const std::string output = capture.Stop();

    EXPECT_EQ(handle, nullptr);
    EXPECT_EQ(pSymbolOfNullHandle, nullptr);
    EXPECT_EQ(pSymbolOfNullName, nullptr);
    EXPECT_FALSE(closed);
    EXPECT_TRUE(output.empty()) << output;

    EXPECT_TRUE(library.Close());
}

// The full path is passed to the OS loader unchanged, so the library it names is loaded and its symbols resolve.
TEST_F(DynLibsUnixTest, DLOpenByFullPathReturnsHandle)
{
    const std::string path = SystemLibraryFullPath();
    ASSERT_FALSE(path.empty());

    LoadedLibrary library(path.c_str());
    ASSERT_NE(library.Get(), nullptr);

    EXPECT_NE(DLSym(library.Get(), pSystemSymbol), nullptr);
    EXPECT_TRUE(library.Close());
}

// The loader resolves a symbolic link, so the library behind the link is loaded.
TEST_F(DynLibsUnixTest, DLOpenSymbolicLinkLoadsTargetLibrary)
{
    const std::string targetPath = SystemLibraryFullPath();
    ASSERT_FALSE(targetPath.empty());

    // macOS keeps the system library in the dyld shared cache, so the path reported by the loader may have no
    // file in the file system; a symbolic link to such a path would be dangling and could not be loaded.
    std::error_code ec;
    const bool targetHasFile = fs::exists(targetPath, ec);
    ASSERT_FALSE(ec) << "Unable to check " << targetPath << ": " << ec.message();
    if (!targetHasFile)
    {
        GTEST_SKIP() << "The system library has no file in the file system: " << targetPath;
    }

    const fs::path linkPath = Dir() / "dncdbg_system_library_link";
    fs::create_symlink(targetPath, linkPath, ec);
    ASSERT_FALSE(ec) << "Unable to create a symbolic link to " << targetPath << ": " << ec.message();

    LoadedLibrary library(linkPath.c_str());
    ASSERT_NE(library.Get(), nullptr);

    EXPECT_NE(DLSym(library.Get(), pSystemSymbol), nullptr);
    EXPECT_TRUE(library.Close());
}

// A symbolic link whose target does not exist names no library, so the load fails.
TEST_F(DynLibsUnixTest, DLOpenDanglingSymbolicLinkFails)
{
    const fs::path linkPath = Dir() / "dncdbg_dangling_symbolic_link";
    std::error_code ec;
    fs::create_symlink(Dir() / "dncdbg_missing_library.so", linkPath, ec);
    ASSERT_FALSE(ec) << "Unable to create a symbolic link in " << Dir().u8string() << ": " << ec.message();

    const std::string path = linkPath.string();
    EXPECT_EQ(DLOpen(path.c_str()), nullptr);
}

// The resolved function address can be called, so DLSym() returns the address of the actual function.
TEST_F(DynLibsUnixTest, DLSymResolvesFunctionFromLibrary)
{
    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    void *const pSymbol = DLSym(library.Get(), pSystemSymbol);
    ASSERT_NE(pSymbol, nullptr);
    EXPECT_EQ(reinterpret_cast<GetPidFn>(pSymbol)(), ::getpid());

    EXPECT_TRUE(library.Close());
}

// A handle stays usable after DLClose() releases another handle to the same library.
TEST_F(DynLibsUnixTest, DLOpenTwiceReturnsIndependentlyUsableHandles)
{
    LoadedLibrary firstLibrary(pSystemLibrary);
    ASSERT_NE(firstLibrary.Get(), nullptr);
    LoadedLibrary secondLibrary(pSystemLibrary);
    ASSERT_NE(secondLibrary.Get(), nullptr);

    EXPECT_TRUE(firstLibrary.Close());
    void *const pSymbol = DLSym(secondLibrary.Get(), pSystemSymbol);
    ASSERT_NE(pSymbol, nullptr);
    EXPECT_EQ(reinterpret_cast<GetPidFn>(pSymbol)(), ::getpid());

    EXPECT_TRUE(secondLibrary.Close());
}

// A library that is already loaded keeps its handle, so the loader returns the same handle for a
// repeated load of the same library.
TEST_F(DynLibsUnixTest, DLOpenLoadedLibraryReturnsSameHandle)
{
    LoadedLibrary firstLibrary(pSystemLibrary);
    ASSERT_NE(firstLibrary.Get(), nullptr);
    LoadedLibrary secondLibrary(pSystemLibrary);
    ASSERT_NE(secondLibrary.Get(), nullptr);

    EXPECT_EQ(secondLibrary.Get(), firstLibrary.Get());

    EXPECT_TRUE(firstLibrary.Close());
    EXPECT_TRUE(secondLibrary.Close());
}

// A closed library can be loaded again, so the loader returns a usable handle for it.
TEST_F(DynLibsUnixTest, DLOpenAfterCloseReturnsUsableHandle)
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

// A name that no library exports names no symbol, so the lookup fails.
TEST_F(DynLibsUnixTest, DLSymMissingSymbolFails)
{
    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    EXPECT_EQ(DLSym(library.Get(), pMissingSymbol), nullptr);

    EXPECT_TRUE(library.Close());
}

// An empty symbol name matches no symbol, so the lookup fails and the loader error is reported.
TEST_F(DynLibsUnixTest, DLSymEmptySymbolNameReportsErrorToStderr)
{
    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    StderrCapture capture;
    const void *const pSymbol = DLSym(library.Get(), "");
    const std::string output = capture.Stop();

    EXPECT_EQ(pSymbol, nullptr);
    EXPECT_NE(output.find("dlsym() error: "), std::string::npos) << output;

    EXPECT_TRUE(library.Close());
}

// A failed load reports the loader error message to the error stream, and the message names the requested file.
TEST_F(DynLibsUnixTest, DLOpenMissingFileReportsErrorToStderr)
{
    const std::string path = (Dir() / "dncdbg_missing_library.so").string();

    StderrCapture capture;
    const DLHandle handle = DLOpen(path.c_str());
    const std::string output = capture.Stop();

    EXPECT_EQ(handle, nullptr);
    EXPECT_NE(output.find("dlopen() error: "), std::string::npos) << output;
    EXPECT_NE(output.find("dncdbg_missing_library"), std::string::npos) << output;
}

// A failed lookup reports the loader error message to the error stream, and the message names the requested symbol.
TEST_F(DynLibsUnixTest, DLSymMissingSymbolReportsErrorToStderr)
{
    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    StderrCapture capture;
    const void *const pSymbol = DLSym(library.Get(), pMissingSymbol);
    const std::string output = capture.Stop();

    EXPECT_EQ(pSymbol, nullptr);
    EXPECT_NE(output.find("dlsym() error: "), std::string::npos) << output;
    EXPECT_NE(output.find(pMissingSymbol), std::string::npos) << output;

    EXPECT_TRUE(library.Close());
}

// DLSym() clears the previous dlerror() state before resolving, so a successful lookup after a failed one
// must not print the stale error again.
TEST_F(DynLibsUnixTest, DLSymSuccessAfterFailureDoesNotReportStaleError)
{
    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);
    EXPECT_EQ(DLSym(library.Get(), pMissingSymbol), nullptr);

    StderrCapture capture;
    const void *const pSymbol = DLSym(library.Get(), pSystemSymbol);
    const std::string output = capture.Stop();

    EXPECT_NE(pSymbol, nullptr);
    EXPECT_EQ(output.find("dlsym() error: "), std::string::npos) << output;

    EXPECT_TRUE(library.Close());
}

// A failed load reports its error, but a successful load after it is no error, so the stale message of the
// failed load must not be printed again.
TEST_F(DynLibsUnixTest, DLOpenSuccessAfterFailureDoesNotReportStaleError)
{
    const std::string missingPath = (Dir() / "dncdbg_missing_library.so").string();
    EXPECT_EQ(DLOpen(missingPath.c_str()), nullptr);

    StderrCapture capture;
    LoadedLibrary library(pSystemLibrary);
    const std::string output = capture.Stop();

    ASSERT_NE(library.Get(), nullptr) << output;
    EXPECT_EQ(output.find("dlopen() error: "), std::string::npos) << output;

    EXPECT_TRUE(library.Close());
}

// A failed load is written to the log stream as well, so the failure is recorded when the error stream is not
// watched.
TEST_F(DynLibsUnixLogTest, DLOpenFailureIsLogged)
{
    const std::string path = (Dir() / "dncdbg_missing_library.so").string();

    EXPECT_EQ(DLOpen(path.c_str()), nullptr);

    const std::string log = ReadLog();
    EXPECT_NE(log.find("dlopen() error: "), std::string::npos) << log;
}

// A successful load is no error, so nothing must be written to the log stream.
TEST_F(DynLibsUnixLogTest, DLOpenSystemLibraryWritesNothingToLog)
{
    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    const std::string log = ReadLog();
    EXPECT_TRUE(log.empty()) << log;

    EXPECT_TRUE(library.Close());
}

// A failed lookup is written to the log stream as well, so the failure is recorded when the error stream is not
// watched.
TEST_F(DynLibsUnixLogTest, DLSymFailureIsLogged)
{
    LoadedLibrary library(pSystemLibrary);
    ASSERT_NE(library.Get(), nullptr);

    EXPECT_EQ(DLSym(library.Get(), pMissingSymbol), nullptr);

    const std::string log = ReadLog();
    EXPECT_NE(log.find("dlsym() error: "), std::string::npos) << log;

    EXPECT_TRUE(library.Close());
}

} // unnamed namespace

#endif // defined(__APPLE__) || defined(__linux__)
