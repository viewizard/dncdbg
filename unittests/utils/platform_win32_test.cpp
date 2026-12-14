// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// TerminateChildProcess() has a separate implementation in utils/platform_win32.cpp for Windows.
#ifdef _WIN32

#include "utils/platform.h"
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <gtest/gtest.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <windows.h>

namespace
{

// The test executable re-launches itself to create child processes with a known behavior.
// The child mode is handled before main() (see childModeInitialized), so GoogleTest never
// runs inside a child process.
constexpr std::wstring_view childSwitch = L"--dncdbg-platform-win32-test-child=";
constexpr std::wstring_view exitMode = L"exit";
constexpr std::wstring_view sleepMode = L"sleep";

constexpr UINT childExitCode = 3;
constexpr DWORD processWaitTimeoutMs = 10000;
// TerminateChildProcess() waits at most 500 ms for a terminated process (see platform_win32.cpp),
// so a call for a process that does not exist must return well before that.
constexpr std::chrono::milliseconds terminateWaitLimit{500};

// Child mode: "exit" exits with childExitCode, "sleep" runs until it is terminated.
// Runs during static initialization, which is before main() and before GoogleTest starts.
int RunChildModeIfRequested()
{
    const std::wstring_view commandLine(GetCommandLineW());
    const size_t switchPos = commandLine.find(childSwitch);
    if (switchPos == std::wstring_view::npos)
    {
        return 0;
    }

    // The child mode is the last argument of the command line.
    const std::wstring_view mode = commandLine.substr(switchPos + childSwitch.size());
    if (mode.substr(0, exitMode.size()) == exitMode)
    {
        ExitProcess(childExitCode);
    }

    if (mode.substr(0, sleepMode.size()) == sleepMode)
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

// A child process of the test executable. The handles are closed on destruction.
class ChildProcess
{
  public:

    explicit ChildProcess(std::wstring_view mode)
    {
        const std::wstring commandLine =
            L"\"" + GetCurrentExecutablePath() + L"\" " + std::wstring(childSwitch) + std::wstring(mode);

        STARTUPINFOW startupInfo{};
        startupInfo.cb = sizeof(startupInfo);

        if (CreateProcessW(nullptr, const_cast<LPWSTR>(commandLine.c_str()), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                           nullptr, nullptr, &startupInfo, &processInfo_) == FALSE)
        {
            throw std::runtime_error("CreateProcessW failed, error=" + std::to_string(GetLastError()));
        }
    }

    ChildProcess(const ChildProcess &) = delete;
    ChildProcess &operator=(const ChildProcess &) = delete;
    ChildProcess(ChildProcess &&) = delete;
    ChildProcess &operator=(ChildProcess &&) = delete;

    ~ChildProcess()
    {
        CloseHandles();
    }

    DWORD Pid() const
    {
        return processInfo_.dwProcessId;
    }

    bool WaitForExit(DWORD timeoutMs = processWaitTimeoutMs) const
    {
        return WaitForSingleObject(processInfo_.hProcess, timeoutMs) == WAIT_OBJECT_0;
    }

    DWORD ExitCode() const
    {
        DWORD exitCode = 0;
        if (GetExitCodeProcess(processInfo_.hProcess, &exitCode) == FALSE)
        {
            throw std::runtime_error("GetExitCodeProcess failed, error=" + std::to_string(GetLastError()));
        }
        return exitCode;
    }

    // Closes the handles. A child that is still running is terminated first.
    void CloseHandles() noexcept
    {
        if (processInfo_.hProcess != nullptr)
        {
            // Does nothing if the process has already exited.
            TerminateProcess(processInfo_.hProcess, 0);
            WaitForSingleObject(processInfo_.hProcess, processWaitTimeoutMs);
            CloseHandle(processInfo_.hProcess);
            processInfo_.hProcess = nullptr;
        }

        if (processInfo_.hThread != nullptr)
        {
            CloseHandle(processInfo_.hThread);
            processInfo_.hThread = nullptr;
        }
    }

  private:

    PROCESS_INFORMATION processInfo_{};
};

// ---------------------------------------------------------------------------
// TerminateChildProcess
// ---------------------------------------------------------------------------

TEST(TerminateChildProcessWin32Test, TerminatesRunningProcessWithFailureExitCode)
{
    ChildProcess child(sleepMode);

    dncdbg::TerminateChildProcess(child.Pid());

    ASSERT_TRUE(child.WaitForExit());
    EXPECT_EQ(child.ExitCode(), static_cast<DWORD>(EXIT_FAILURE));
}

TEST(TerminateChildProcessWin32Test, KeepsExitCodeOfProcessThatAlreadyExited)
{
    ChildProcess child(exitMode);
    ASSERT_TRUE(child.WaitForExit());

    // The process has exited on its own, so TerminateProcess() must not change its exit code.
    dncdbg::TerminateChildProcess(child.Pid());

    EXPECT_EQ(child.ExitCode(), static_cast<DWORD>(childExitCode));
}

TEST(TerminateChildProcessWin32Test, ReturnsImmediatelyForProcessThatDoesNotExist)
{
    DWORD pid = 0;
    {
        ChildProcess child(exitMode);
        pid = child.Pid();
        ASSERT_TRUE(child.WaitForExit());
        // Closing all handles destroys the process object, so the PID no longer refers to a process.
        child.CloseHandles();
    }

    const auto start = std::chrono::steady_clock::now();
    dncdbg::TerminateChildProcess(pid);
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_LT(elapsed, terminateWaitLimit);
}

} // unnamed namespace

#endif // _WIN32
