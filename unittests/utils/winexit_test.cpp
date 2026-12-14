// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef _WIN32

#include "utils/winexit.h"
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cwchar>
#include <functional>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <windows.h>

namespace
{

// The test executable re-launches itself to create child processes with a known behavior.
// The child mode is handled before main() (see childModeInitialized), so GoogleTest never
// runs inside a child process.
constexpr std::wstring_view childSwitch = L"--dncdbg-winexit-test-child=";
constexpr std::wstring_view exitMode = L"exit:";
constexpr std::wstring_view sleepMode = L"sleep";

constexpr DWORD processWaitTimeoutMs = 10000;
constexpr std::chrono::milliseconds callbackTimeout{10000};
// Time to wait to make sure that a callback is not invoked at all.
constexpr std::chrono::milliseconds quietPeriod{300};

// Child mode: "exit:<code>" exits with <code>, "sleep" runs until it is terminated.
// Runs during static initialization, which is before main() and before GoogleTest starts.
int RunChildModeIfRequested()
{
    const std::wstring_view commandLine(GetCommandLineW());
    const size_t switchPos = commandLine.find(childSwitch);
    if (switchPos == std::wstring_view::npos)
    {
        return 0;
    }

    // The child mode is the last argument, so the command line is null-terminated right after it.
    const std::wstring_view mode = commandLine.substr(switchPos + childSwitch.size());
    if (mode.substr(0, exitMode.size()) == exitMode)
    {
        const unsigned long exitCode =
            std::wcstoul(commandLine.data() + switchPos + childSwitch.size() + exitMode.size(), nullptr, 10);
        ExitProcess(static_cast<UINT>(exitCode));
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

// A child process of the test executable. It is created suspended, so that the exit
// tracking can be set up before the child runs. The handles are closed on destruction.
class ChildProcess
{
  public:

    explicit ChildProcess(const std::wstring &mode)
    {
        std::wstring commandLine = L"\"" + GetCurrentExecutablePath() + L"\" " + std::wstring(childSwitch) + mode;

        STARTUPINFOW startupInfo{};
        startupInfo.cb = sizeof(startupInfo);

        if (CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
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
        if (processInfo_.hProcess != nullptr)
        {
            // Does nothing if the process has already exited.
            TerminateProcess(processInfo_.hProcess, 0);
            WaitForSingleObject(processInfo_.hProcess, processWaitTimeoutMs);
            CloseHandle(processInfo_.hProcess);
        }

        if (processInfo_.hThread != nullptr)
        {
            CloseHandle(processInfo_.hThread);
        }
    }

    DWORD Pid() const
    {
        return processInfo_.dwProcessId;
    }

    void Resume() const
    {
        if (ResumeThread(processInfo_.hThread) == static_cast<DWORD>(-1))
        {
            throw std::runtime_error("ResumeThread failed, error=" + std::to_string(GetLastError()));
        }
    }

    void Terminate(UINT exitCode) const
    {
        if (TerminateProcess(processInfo_.hProcess, exitCode) == FALSE)
        {
            throw std::runtime_error("TerminateProcess failed, error=" + std::to_string(GetLastError()));
        }
    }

    bool WaitForExit(DWORD timeoutMs = processWaitTimeoutMs) const
    {
        return WaitForSingleObject(processInfo_.hProcess, timeoutMs) == WAIT_OBJECT_0;
    }

  private:

    PROCESS_INFORMATION processInfo_{};
};

// Collects the exit codes reported by the exit process callback. It is shared with the
// callback, because the callback runs on a thread pool thread.
class ExitRecorder
{
  public:

    void Record(int exitCode)
    {
        {
            const std::scoped_lock mutex_guard(mutex_);
            exitCodes_.push_back(exitCode);
        }
        condition_.notify_all();
    }

    bool WaitForCount(size_t count, std::chrono::milliseconds timeout)
    {
        std::unique_lock lock(mutex_);
        return condition_.wait_for(lock, timeout,
                                   [&]
                                   {
                                       return exitCodes_.size() >= count;
                                   });
    }

    std::vector<int> ExitCodes() const
    {
        const std::scoped_lock mutex_guard(mutex_);
        return exitCodes_;
    }

  private:

    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::vector<int> exitCodes_;
};

std::function<void(int)> RecordTo(const std::shared_ptr<ExitRecorder> &recorder)
{
    return [recorder](int exitCode)
    {
        recorder->Record(exitCode);
    };
}

class WinExitTest : public ::testing::Test
{
  protected:

    void TearDown() override
    {
        // Stop tracking before the children are destroyed, so that no callback runs afterwards.
        dncdbg::WinExit::Cleanup();
        children_.clear();
    }

    ChildProcess &SpawnChild(const std::wstring &mode)
    {
        children_.push_back(std::make_unique<ChildProcess>(mode));
        return *children_.back();
    }

  private:

    std::vector<std::unique_ptr<ChildProcess>> children_;
};

TEST_F(WinExitTest, InvalidPidIsNotTracked)
{
    // PID 0 is the System Idle Process, which cannot be opened, so OpenProcess() fails.
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(0, RecordTo(recorder));

    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));
    EXPECT_TRUE(recorder->ExitCodes().empty());
}

TEST_F(WinExitTest, FailedTrackingLeavesTrackingUsable)
{
    ChildProcess &child = SpawnChild(L"exit:9");
    const auto recorder = std::make_shared<ExitRecorder>();

    // The first session cannot be tracked, so the second one must still work.
    dncdbg::WinExit::SetupTrackingHook(0, RecordTo(recorder));
    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Resume();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{9});
}

struct ExitCodeCase
{
    DWORD childExitCode;
    int expected;
};

class WinExitExitCodeTest : public WinExitTest, public ::testing::WithParamInterface<ExitCodeCase>
{
};

TEST_P(WinExitExitCodeTest, ReportsExitCodeOfExitedProcess)
{
    const ExitCodeCase param = GetParam();
    ChildProcess &child = SpawnChild(L"exit:" + std::to_wstring(param.childExitCode));
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Resume();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{param.expected});
}

// Windows exit codes are unsigned 32-bit values; they are passed through as a signed int.
INSTANTIATE_TEST_SUITE_P(ExitCodes, WinExitExitCodeTest,
                         ::testing::Values(ExitCodeCase{0, 0}, ExitCodeCase{1, 1},
                                           ExitCodeCase{0x7FFFFFFF, std::numeric_limits<int>::max()},
                                           ExitCodeCase{0x80000000, std::numeric_limits<int>::min()},
                                           ExitCodeCase{0xC0000005, static_cast<int>(0xC0000005)},
                                           ExitCodeCase{0xFFFFFFFF, -1}));

TEST_F(WinExitTest, NoCallbackWhileProcessIsRunning)
{
    ChildProcess &child = SpawnChild(L"sleep");
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Resume();

    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));
}

TEST_F(WinExitTest, ReportsExitCodeOfTerminatedProcess)
{
    ChildProcess &child = SpawnChild(L"sleep");
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Resume();
    child.Terminate(0xDEAD);

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{0xDEAD});
}

TEST_F(WinExitTest, ExitIsReportedOnlyOnce)
{
    ChildProcess &child = SpawnChild(L"exit:4");
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Resume();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    ASSERT_TRUE(child.WaitForExit());
    // The process is already gone, so a second report would have arrived during this quiet period.
    EXPECT_FALSE(recorder->WaitForCount(2, quietPeriod));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{4});
}

TEST_F(WinExitTest, CleanupPreventsExitCallback)
{
    ChildProcess &child = SpawnChild(L"sleep");
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Resume();
    dncdbg::WinExit::Cleanup();
    child.Terminate(7);

    ASSERT_TRUE(child.WaitForExit());
    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));
    EXPECT_TRUE(recorder->ExitCodes().empty());
}

TEST_F(WinExitTest, CleanupWithoutSessionIsNoOp)
{
    // Nothing is tracked, so repeated calls must not fail or crash.
    dncdbg::WinExit::Cleanup();
    dncdbg::WinExit::Cleanup();
}

TEST_F(WinExitTest, CleanupIsIdempotentAfterSession)
{
    ChildProcess &child = SpawnChild(L"sleep");
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Resume();
    dncdbg::WinExit::Cleanup();
    dncdbg::WinExit::Cleanup();
    child.Terminate(7);

    ASSERT_TRUE(child.WaitForExit());
    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));
}

TEST_F(WinExitTest, TrackingCanBeRestartedAfterCleanup)
{
    ChildProcess &child = SpawnChild(L"sleep");
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Resume();
    dncdbg::WinExit::Cleanup();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Terminate(0x42);

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{0x42});
}

TEST_F(WinExitTest, NewSessionReplacesPreviousSession)
{
    ChildProcess &first = SpawnChild(L"sleep");
    ChildProcess &second = SpawnChild(L"sleep");
    const auto firstRecorder = std::make_shared<ExitRecorder>();
    const auto secondRecorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(first.Pid(), RecordTo(firstRecorder));
    first.Resume();

    // Starting a new session ends the previous one, so its exit must not be reported anymore.
    dncdbg::WinExit::SetupTrackingHook(second.Pid(), RecordTo(secondRecorder));
    second.Resume();

    first.Terminate(7);
    ASSERT_TRUE(first.WaitForExit());
    EXPECT_FALSE(firstRecorder->WaitForCount(1, quietPeriod));

    second.Terminate(8);
    ASSERT_TRUE(secondRecorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(secondRecorder->ExitCodes(), std::vector<int>{8});
    EXPECT_TRUE(firstRecorder->ExitCodes().empty());
}

TEST_F(WinExitTest, EmptyCallbackIsAllowed)
{
    ChildProcess &child = SpawnChild(L"exit:2");

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), {});
    child.Resume();

    ASSERT_TRUE(child.WaitForExit());
    // Cleanup() waits for an in-flight callback to finish, so nothing runs after this point.
    dncdbg::WinExit::Cleanup();
}

} // unnamed namespace

#endif // _WIN32
