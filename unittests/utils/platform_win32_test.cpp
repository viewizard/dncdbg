// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The Windows implementation of utils/platform_win32.cpp is used for TerminateChildProcess().
// USleep() and GetSystemEnvironment() have the same contract on every OS and are covered by platform_test.cpp.
#ifdef _WIN32

#include "utils/platform.h"
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <gtest/gtest.h>
#include <stdexcept>
#include <string>
#include <string_view>

namespace
{

using dncdbg::TerminateChildProcess;

// The test executable re-launches itself to create child processes with a known behavior.
// The child mode is handled before main() (see childModeInitialized), so GoogleTest never
// runs inside a child process.
constexpr std::wstring_view childSwitch = L"--dncdbg-platform-win32-test-child=";
constexpr std::wstring_view exitMode = L"exit";
constexpr std::wstring_view sleepMode = L"sleep";

// Non-zero exit code, so the status cannot be confused with the default zero value.
constexpr UINT childExitCode = 3;
// Upper bound for the child process to exit or to be terminated.
constexpr DWORD processWaitTimeoutMs = 10000;
// TerminateChildProcess() waits up to 500 ms for the process to terminate (see platform_win32.cpp),
// so a call for a process that does not exist must return well before that.
constexpr std::chrono::milliseconds terminateWaitLimit{500};

// Child mode, selected by the switch on the command line:
//   exit   exits with childExitCode
//   sleep  runs until it is terminated
// Runs during static initialization, which is before main() and before GoogleTest starts.
int RunChildModeIfRequested() noexcept
{
    const std::wstring_view commandLine(GetCommandLineW());
    const size_t switchPos = commandLine.find(childSwitch);
    if (switchPos == std::wstring_view::npos)
    {
        return 0;
    }

    // The child mode is the last argument of the command line.
    const std::wstring_view mode = commandLine.substr(switchPos + childSwitch.size());
    if (mode == exitMode)
    {
        ExitProcess(childExitCode);
    }

    if (mode == sleepMode)
    {
        Sleep(INFINITE);
    }

    return 0;
}

[[maybe_unused]] const int childModeInitialized = RunChildModeIfRequested();

std::wstring GetCurrentExecutablePath()
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;)
    {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0)
        {
            return {};
        }

        if (length < path.size())
        {
            path.resize(length);
            return path;
        }

        path.resize(path.size() * 2);
    }
}

// A child process of the test executable. The process handle is closed on destruction; a child that is
// still running is terminated first.
class ChildProcess
{
  public:

    explicit ChildProcess(std::wstring_view mode)
    {
        std::wstring commandLine =
            L"\"" + GetCurrentExecutablePath() + L"\" " + std::wstring(childSwitch) + std::wstring(mode);

        STARTUPINFOW startupInfo{};
        startupInfo.cb = sizeof(startupInfo);

        if (CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                           &startupInfo, &m_processInfo) == FALSE)
        {
            const DWORD error = GetLastError();
            throw std::runtime_error("CreateProcessW failed, error=" + std::to_string(error));
        }

        // The primary thread handle is not needed: the child runs as soon as it is created.
        static_cast<void>(CloseHandle(m_processInfo.hThread));
        m_processInfo.hThread = nullptr;
    }

    ChildProcess(const ChildProcess &) = delete;
    ChildProcess &operator=(const ChildProcess &) = delete;
    ChildProcess(ChildProcess &&) = delete;
    ChildProcess &operator=(ChildProcess &&) = delete;

    ~ChildProcess()
    {
        CloseProcessHandle();
    }

    [[nodiscard]] DWORD Pid() const noexcept
    {
        return m_processInfo.dwProcessId;
    }

    [[nodiscard]] bool WaitForExit(DWORD timeoutMs = processWaitTimeoutMs) const
    {
        return WaitForSingleObject(m_processInfo.hProcess, timeoutMs) == WAIT_OBJECT_0;
    }

    [[nodiscard]] DWORD ExitCode() const
    {
        DWORD exitCode = 0;
        if (GetExitCodeProcess(m_processInfo.hProcess, &exitCode) == FALSE)
        {
            const DWORD error = GetLastError();
            throw std::runtime_error("GetExitCodeProcess failed, error=" + std::to_string(error));
        }
        return exitCode;
    }

    // Closes the process handle. A child that is still running is terminated first.
    void CloseProcessHandle() noexcept
    {
        if (m_processInfo.hProcess != nullptr)
        {
            // Does nothing if the process has already exited.
            static_cast<void>(TerminateProcess(m_processInfo.hProcess, 0));
            static_cast<void>(WaitForSingleObject(m_processInfo.hProcess, processWaitTimeoutMs));
            static_cast<void>(CloseHandle(m_processInfo.hProcess));
            m_processInfo.hProcess = nullptr;
        }
    }

  private:

    PROCESS_INFORMATION m_processInfo{};
};

// ---------------------------------------------------------------------------
// TerminateChildProcess
// ---------------------------------------------------------------------------

TEST(TerminateChildProcessWin32Test, TerminatesRunningProcessWithFailureExitCode)
{
    const ChildProcess child(sleepMode);

    TerminateChildProcess(child.Pid());

    // TerminateChildProcess() waits until the process has terminated, so the process handle is already signaled.
    EXPECT_TRUE(child.WaitForExit(0));
    EXPECT_EQ(child.ExitCode(), static_cast<DWORD>(EXIT_FAILURE));
}

TEST(TerminateChildProcessWin32Test, KeepsExitCodeOfProcessThatAlreadyExited)
{
    const ChildProcess child(exitMode);
    ASSERT_TRUE(child.WaitForExit());
    ASSERT_EQ(child.ExitCode(), static_cast<DWORD>(childExitCode));

    // The process has exited on its own, so TerminateProcess() must not change its exit code.
    TerminateChildProcess(child.Pid());

    EXPECT_EQ(child.ExitCode(), static_cast<DWORD>(childExitCode));
}

TEST(TerminateChildProcessWin32Test, ReturnsImmediatelyForProcessThatDoesNotExist)
{
    DWORD pid = 0;
    {
        ChildProcess child(exitMode);
        pid = child.Pid();
        ASSERT_TRUE(child.WaitForExit());
        // Closing the process handle destroys the process object, so the PID no longer refers to a process.
        child.CloseProcessHandle();
    }

    const auto start = std::chrono::steady_clock::now();
    TerminateChildProcess(pid);
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_LT(elapsed, terminateWaitLimit);
}

} // unnamed namespace

#endif // _WIN32
