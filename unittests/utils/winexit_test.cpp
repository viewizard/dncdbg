// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef _WIN32

#include "utils/winexit.h"
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cwchar>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{

// The test executable re-launches itself to create child processes with a known behavior.
// The child mode is handled before main() (see childModeInitialized), so GoogleTest never
// runs inside a child process.
constexpr std::wstring_view childSwitch = L"--dncdbg-winexit-test-child=";
constexpr std::wstring_view exitMode = L"exit:";
constexpr std::wstring_view sleepMode = L"sleep";

// Upper bound for the child process to exit or to be terminated.
constexpr std::chrono::milliseconds childExitTimeout{10000};
constexpr DWORD processWaitTimeoutMs = static_cast<DWORD>(childExitTimeout.count());
constexpr std::chrono::milliseconds callbackTimeout{10000};
// Time to wait to make sure that a callback is not invoked at all.
constexpr std::chrono::milliseconds quietPeriod{300};

// Exit codes of the child processes. Each value is distinct, so that a wrong exit code is detected.
constexpr int failedSessionExitCode = 6;
constexpr int terminatedExitCode = 7;
constexpr int secondExitCode = 8;
constexpr int trackedExitCode = 9;
constexpr int restartExitCode = 0x42;
constexpr int sentinelExitCode = 0xDEAD;

// Boundary and special Windows exit codes, see ReportsExitCodeOfExitedProcess.
constexpr DWORD intMaxExitCode = 0x7FFFFFFF;
constexpr DWORD intMinExitCode = 0x80000000;
constexpr DWORD accessViolationExitCode = 0xC0000005;
constexpr DWORD allBitsExitCode = 0xFFFFFFFF;

// Child mode, selected by the switch on the command line:
//   exit:<code>   exits with <code>
//   sleep         runs until it is terminated
// Runs during static initialization, which is before main() and before GoogleTest starts.
int RunChildModeIfRequested()
{
    const std::wstring_view commandLine(GetCommandLineW());
    const size_t switchPos = commandLine.find(childSwitch);
    if (switchPos == std::wstring_view::npos)
    {
        return 0;
    }

    // The child mode is the last argument, so the mode string ends at the end of the command line.
    const std::wstring_view mode = commandLine.substr(switchPos + childSwitch.size());
    const wchar_t *pModeArgument = commandLine.data() + switchPos + childSwitch.size();

    if (mode.substr(0, exitMode.size()) == exitMode)
    {
        const unsigned long exitCode = std::wcstoul(pModeArgument + exitMode.size(), nullptr, 10);
        ExitProcess(static_cast<UINT>(exitCode));
    }

    if (mode == sleepMode)
    {
        Sleep(INFINITE);
    }

    return 0;
}

[[maybe_unused]] const int childModeInitialized = RunChildModeIfRequested();

[[nodiscard]] std::wstring GetCurrentExecutablePath()
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;)
    {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0)
        {
            return {};
        }

        if (static_cast<size_t>(length) < path.size())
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

    explicit ChildProcess(std::wstring_view mode)
    {
        std::wstring commandLine =
            L"\"" + GetCurrentExecutablePath() + L"\" " + std::wstring(childSwitch) + std::wstring(mode);

        STARTUPINFOW startupInfo{};
        startupInfo.cb = sizeof(startupInfo);

        if (CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                           nullptr, nullptr, &startupInfo, &m_processInfo) == FALSE)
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
        if (m_processInfo.hProcess != nullptr)
        {
            // Does nothing if the process has already exited.
            TerminateProcess(m_processInfo.hProcess, 0);
            WaitForSingleObject(m_processInfo.hProcess, processWaitTimeoutMs);
            CloseHandle(m_processInfo.hProcess);
        }

        if (m_processInfo.hThread != nullptr)
        {
            CloseHandle(m_processInfo.hThread);
        }
    }

    [[nodiscard]] DWORD Pid() const noexcept
    {
        return m_processInfo.dwProcessId;
    }

    void Resume() const
    {
        if (ResumeThread(m_processInfo.hThread) == static_cast<DWORD>(-1))
        {
            throw std::runtime_error("ResumeThread failed, error=" + std::to_string(GetLastError()));
        }
    }

    void Terminate(UINT exitCode) const
    {
        if (TerminateProcess(m_processInfo.hProcess, exitCode) == FALSE)
        {
            throw std::runtime_error("TerminateProcess failed, error=" + std::to_string(GetLastError()));
        }
    }

    [[nodiscard]] bool WaitForExit(std::chrono::milliseconds timeout = childExitTimeout) const
    {
        const DWORD timeoutMs = static_cast<DWORD>(timeout.count());
        return WaitForSingleObject(m_processInfo.hProcess, timeoutMs) == WAIT_OBJECT_0;
    }

  private:

    PROCESS_INFORMATION m_processInfo{};
};

// Collects the exit codes reported by the exit process callback. It is shared with the
// callback, because the callback runs on a thread pool thread.
class ExitRecorder
{
  public:

    void Record(int exitCode)
    {
        {
            const std::scoped_lock mutexGuard(m_mutex);
            m_exitCodes.push_back(exitCode);
        }
        m_condition.notify_all();
    }

    [[nodiscard]] bool WaitForCount(size_t count, std::chrono::milliseconds timeout)
    {
        std::unique_lock mutexGuard(m_mutex);
        return m_condition.wait_for(mutexGuard, timeout, [this, count]
        {
            return m_exitCodes.size() >= count;
        });
    }

    [[nodiscard]] std::vector<int> ExitCodes() const
    {
        const std::scoped_lock mutexGuard(m_mutex);
        return m_exitCodes;
    }

  private:

    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
    std::vector<int> m_exitCodes;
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

    void SetUp() override
    {
        // Another test may have left a session behind, so start from a clean state.
        dncdbg::WinExit::Cleanup();
    }

    void TearDown() override
    {
        // Stop tracking before the children are destroyed, so that no callback runs afterwards.
        dncdbg::WinExit::Cleanup();
        m_children.clear();
    }

    const ChildProcess &SpawnChild(std::wstring_view mode)
    {
        m_children.push_back(std::make_unique<ChildProcess>(mode));
        return *m_children.back();
    }

  private:

    std::vector<std::unique_ptr<ChildProcess>> m_children;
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
    const ChildProcess &child = SpawnChild(L"exit:" + std::to_wstring(trackedExitCode));
    const auto recorder = std::make_shared<ExitRecorder>();

    // The first session cannot be tracked, so the second one must still work.
    dncdbg::WinExit::SetupTrackingHook(0, RecordTo(recorder));
    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Resume();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{trackedExitCode});
}

TEST_F(WinExitTest, FailedTrackingEndsPreviousSession)
{
    const ChildProcess &child = SpawnChild(L"sleep");
    const auto firstRecorder = std::make_shared<ExitRecorder>();
    const auto secondRecorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(firstRecorder));
    child.Resume();

    // Starting a session that cannot be tracked still ends the previous one.
    dncdbg::WinExit::SetupTrackingHook(0, RecordTo(secondRecorder));
    child.Terminate(failedSessionExitCode);

    ASSERT_TRUE(child.WaitForExit());
    EXPECT_FALSE(firstRecorder->WaitForCount(1, quietPeriod));
    EXPECT_TRUE(firstRecorder->ExitCodes().empty());
    EXPECT_TRUE(secondRecorder->ExitCodes().empty());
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
    const ExitCodeCase &param = GetParam();
    const ChildProcess &child = SpawnChild(L"exit:" + std::to_wstring(param.childExitCode));
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Resume();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{param.expected});
}

// Windows exit codes are unsigned 32-bit values; they are passed through as a signed int.
INSTANTIATE_TEST_SUITE_P(ExitCodes, WinExitExitCodeTest,
                         ::testing::Values(ExitCodeCase{0, 0}, ExitCodeCase{1, 1},
                                           ExitCodeCase{intMaxExitCode, std::numeric_limits<int>::max()},
                                           ExitCodeCase{intMinExitCode, std::numeric_limits<int>::min()},
                                           ExitCodeCase{accessViolationExitCode,
                                                        static_cast<int>(accessViolationExitCode)},
                                           ExitCodeCase{allBitsExitCode, -1}));

TEST_F(WinExitTest, NoCallbackWhileProcessIsRunning)
{
    const ChildProcess &child = SpawnChild(L"sleep");
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Resume();

    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));
}

TEST_F(WinExitTest, ReportsExitCodeOfTerminatedProcess)
{
    const ChildProcess &child = SpawnChild(L"sleep");
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Resume();
    child.Terminate(sentinelExitCode);

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{sentinelExitCode});
}

TEST_F(WinExitTest, ReportsExitCodeOfProcessExitedBeforeSetup)
{
    const ChildProcess &child = SpawnChild(L"exit:3");
    child.Resume();
    ASSERT_TRUE(child.WaitForExit());

    const auto recorder = std::make_shared<ExitRecorder>();

    // The process has already exited, so the registered wait is signaled right away.
    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{3});
}

TEST_F(WinExitTest, ExitIsReportedOnlyOnce)
{
    const ChildProcess &child = SpawnChild(L"exit:4");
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
    const ChildProcess &child = SpawnChild(L"sleep");
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Resume();
    dncdbg::WinExit::Cleanup();
    child.Terminate(terminatedExitCode);

    ASSERT_TRUE(child.WaitForExit());
    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));
    EXPECT_TRUE(recorder->ExitCodes().empty());
}

TEST_F(WinExitTest, CleanupReleasesCallbackState)
{
    const ChildProcess &child = SpawnChild(L"sleep");
    auto recorder = std::make_shared<ExitRecorder>();
    const std::weak_ptr<ExitRecorder> recorderWeak = recorder;

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    recorder.reset();
    // The callback owns the recorder while the session is active.
    ASSERT_FALSE(recorderWeak.expired());

    dncdbg::WinExit::Cleanup();
    // The session is over, so the callback and its captured state are released.
    EXPECT_TRUE(recorderWeak.expired());
}

TEST_F(WinExitTest, CleanupWithoutSessionIsNoOp)
{
    // Nothing is tracked, so repeated calls must not fail or crash.
    dncdbg::WinExit::Cleanup();
    dncdbg::WinExit::Cleanup();
}

TEST_F(WinExitTest, CleanupIsIdempotentAfterSession)
{
    const ChildProcess &child = SpawnChild(L"sleep");
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Resume();
    dncdbg::WinExit::Cleanup();
    dncdbg::WinExit::Cleanup();
    child.Terminate(terminatedExitCode);

    ASSERT_TRUE(child.WaitForExit());
    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));
}

TEST_F(WinExitTest, TrackingCanBeRestartedAfterCleanup)
{
    const ChildProcess &child = SpawnChild(L"sleep");
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Resume();
    dncdbg::WinExit::Cleanup();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Terminate(restartExitCode);

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{restartExitCode});
}

TEST_F(WinExitTest, NewSessionReplacesPreviousSession)
{
    const ChildProcess &first = SpawnChild(L"sleep");
    const ChildProcess &second = SpawnChild(L"sleep");
    const auto firstRecorder = std::make_shared<ExitRecorder>();
    const auto secondRecorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(first.Pid(), RecordTo(firstRecorder));
    first.Resume();

    // Starting a new session ends the previous one, so its exit must no longer be reported.
    dncdbg::WinExit::SetupTrackingHook(second.Pid(), RecordTo(secondRecorder));
    second.Resume();

    first.Terminate(terminatedExitCode);
    ASSERT_TRUE(first.WaitForExit());
    EXPECT_FALSE(firstRecorder->WaitForCount(1, quietPeriod));

    second.Terminate(secondExitCode);
    ASSERT_TRUE(secondRecorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(secondRecorder->ExitCodes(), std::vector<int>{secondExitCode});
    EXPECT_TRUE(firstRecorder->ExitCodes().empty());
}

TEST_F(WinExitTest, NewSessionAfterCleanupIgnoresPreviousProcess)
{
    const ChildProcess &first = SpawnChild(L"sleep");
    const ChildProcess &second = SpawnChild(L"sleep");
    const auto firstRecorder = std::make_shared<ExitRecorder>();
    const auto secondRecorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(first.Pid(), RecordTo(firstRecorder));
    first.Resume();
    dncdbg::WinExit::Cleanup();

    dncdbg::WinExit::SetupTrackingHook(second.Pid(), RecordTo(secondRecorder));
    second.Resume();

    first.Terminate(terminatedExitCode);
    ASSERT_TRUE(first.WaitForExit());
    // The exit of the process from the cleaned-up session must not be reported for the new session.
    EXPECT_FALSE(secondRecorder->WaitForCount(1, quietPeriod));

    second.Terminate(secondExitCode);
    ASSERT_TRUE(secondRecorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(secondRecorder->ExitCodes(), std::vector<int>{secondExitCode});
    EXPECT_TRUE(firstRecorder->ExitCodes().empty());
}

TEST_F(WinExitTest, RepeatedSessionsReportEachExitCode)
{
    constexpr std::array<int, 4> exitCodes{10, 20, 30, 40};

    for (const int exitCode : exitCodes)
    {
        const ChildProcess &child = SpawnChild(L"exit:" + std::to_wstring(exitCode));
        const auto recorder = std::make_shared<ExitRecorder>();

        dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
        child.Resume();

        ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
        EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{exitCode});
    }
}

TEST_F(WinExitTest, EmptyCallbackIsAllowed)
{
    const ChildProcess &child = SpawnChild(L"exit:2");

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), {});
    child.Resume();

    ASSERT_TRUE(child.WaitForExit());
    // Cleanup() waits for an in-flight callback to finish, so nothing runs after this point.
    dncdbg::WinExit::Cleanup();
}

TEST_F(WinExitTest, EmptyCallbackReplacesPreviousCallback)
{
    const ChildProcess &child = SpawnChild(L"exit:2");
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WinExit::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    // A new session with an empty callback still ends the previous one.
    dncdbg::WinExit::SetupTrackingHook(child.Pid(), {});
    child.Resume();

    ASSERT_TRUE(child.WaitForExit());
    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));
    EXPECT_TRUE(recorder->ExitCodes().empty());
}

} // unnamed namespace

#endif // _WIN32
