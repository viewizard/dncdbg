// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef __linux__

#include "utils/waitpid.h"
#include <array>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <sys/time.h>
#include <sys/wait.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <vector>

namespace
{

constexpr std::chrono::milliseconds callbackTimeout{10000};
// Time to wait to make sure that a callback is not invoked at all.
constexpr std::chrono::milliseconds quietPeriod{300};
// Interval between polls of the exit code, used when no exit process callback is provided.
constexpr std::chrono::milliseconds exitCodePollInterval{10};
// Exit codes of the child processes used by the tests. A non-zero value makes sure that the reported
// code comes from the process exit status and not from the default exit code.
constexpr int childExitCode = 42;
constexpr int otherChildExitCode = 43;
// Exit code of the child process that did not terminate as requested, so the parent can detect a
// broken test setup.
constexpr int childFailureExitCode = 127;
// Interval of the timer that interrupts a blocking waitpid() call in the signal test below.
constexpr suseconds_t signalIntervalUs = 10000;

// Behavior of a child process created by the test fixture.
enum class ChildMode : uint8_t
{
    ExitNow,          // Exits right away with the given value as the exit code.
    ExitAfterRelease, // Blocks until the parent releases it, then exits with the given value as the exit code.
    RaiseSignal,      // Terminates itself with the given signal.
};

// Runs only in the forked child. After fork() only async-signal-safe calls are allowed here:
// no allocations, no GoogleTest, no stdio. The child never returns and never runs atexit()
// handlers, so it cannot touch the state of the test process.
[[noreturn]] void RunChild(ChildMode mode, int value, int releaseFd) noexcept
{
    switch (mode)
    {
        case ChildMode::ExitNow:
            ::_exit(value);
        case ChildMode::ExitAfterRelease:
        {
            char byte = 0;
            ::read(releaseFd, &byte, 1);
            ::_exit(value);
        }
        case ChildMode::RaiseSignal:
            ::raise(value);
            ::_exit(childFailureExitCode); // Reached only if the signal is ignored or blocked.
    }
    ::_exit(childFailureExitCode);
}

// A child process of the test executable. A pipe is used to release a blocked child, so the
// tests do not depend on timing. A child that the test did not wait for is killed and reaped
// on destruction.
class ChildProcess
{
  public:

    ChildProcess(ChildMode mode, int value)
    {
        if (::pipe(m_pipeFds.data()) == -1)
        {
            throw std::system_error(errno, std::system_category(), "pipe() failed");
        }

        m_pid = ::fork();
        if (m_pid == -1)
        {
            const int error = errno;
            CloseFds();
            throw std::system_error(error, std::system_category(), "fork() failed");
        }

        if (m_pid == 0)
        {
            // The child only reads from the pipe, so it closes the write end.
            ::close(m_pipeFds.at(1));
            RunChild(mode, value, m_pipeFds.at(0));
        }

        // The read end belongs to the child only.
        ::close(m_pipeFds.at(0));
        m_pipeFds.at(0) = -1;
    }

    ChildProcess(const ChildProcess &) = delete;
    ChildProcess &operator=(const ChildProcess &) = delete;
    ChildProcess(ChildProcess &&) = delete;
    ChildProcess &operator=(ChildProcess &&) = delete;

    ~ChildProcess()
    {
        // Only a child that is still ours can be killed: a child reaped by the watcher or by
        // the test is gone, and its PID may already be reused by another process.
        int status = 0;
        pid_t result = 0;
        do
        {
            result = ::waitpid(m_pid, &status, WNOHANG);
        }
        while (result == -1 && errno == EINTR);

        if (result == 0)
        {
            ::kill(m_pid, SIGKILL);
            while (::waitpid(m_pid, &status, 0) == -1 && errno == EINTR)
            {
            }
        }
        CloseFds();
    }

    [[nodiscard]] pid_t Pid() const noexcept
    {
        return m_pid;
    }

    // Lets an ExitAfterRelease child proceed to exit.
    void Release() const
    {
        const char byte = 'x';
        if (::write(m_pipeFds.at(1), &byte, 1) != 1)
        {
            throw std::system_error(errno, std::system_category(), "write() failed");
        }
    }

    // Waits for the child through the (hooked) waitpid(). Returns the same value as waitpid().
    [[nodiscard]] pid_t Wait(int *pStatus, int options) const
    {
        return ::waitpid(m_pid, pStatus, options);
    }

  private:

    void CloseFds() noexcept
    {
        for (int &fd : m_pipeFds)
        {
            if (fd != -1)
            {
                ::close(fd);
                fd = -1;
            }
        }
    }

    pid_t m_pid = -1;
    std::array<int, 2> m_pipeFds{-1, -1};
};

// Collects the exit codes reported by the exit process callback. It is shared with the
// callback, because the callback runs on the watcher worker thread or on the thread that
// reaped the tracked process.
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
        return m_condition.wait_for(mutexGuard, timeout, [&]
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

// Waits until the watcher has stored the exit code. It is used when no exit process callback
// is provided, so there is nothing to wait for except the exit code itself.
[[nodiscard]] bool WaitForExitCode(int expected, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (DNCDbg::WaitpidHook::GetExitCode() != expected)
    {
        if (std::chrono::steady_clock::now() >= deadline)
        {
            return false;
        }
        std::this_thread::sleep_for(exitCodePollInterval);
    }
    return true;
}

class WaitpidTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        // Another test may have left a session behind, so start from a clean state.
        DNCDbg::WaitpidHook::Cleanup();
    }

    void TearDown() override
    {
        // Stop tracking before the children are destroyed, so that no callback runs afterwards.
        DNCDbg::WaitpidHook::Cleanup();
        m_children.clear();
    }

    const ChildProcess &SpawnChild(ChildMode mode, int value)
    {
        m_children.push_back(std::make_unique<ChildProcess>(mode, value));
        return *m_children.back();
    }

  private:

    std::vector<std::unique_ptr<ChildProcess>> m_children;
};

TEST_F(WaitpidTest, ExitCodeIsZeroWithoutSession)
{
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), 0);
}

TEST_F(WaitpidTest, CleanupWithoutSessionIsNoOp)
{
    DNCDbg::WaitpidHook::Cleanup();
    DNCDbg::WaitpidHook::Cleanup();
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), 0);
}

TEST_F(WaitpidTest, HookedWaitpidRecordsExitCodeOfTrackedChild)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitNow, childExitCode);
    DNCDbg::WaitpidHook::SetupTrackingPID(child.Pid());

    int status = 0;
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), childExitCode);
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), childExitCode);
}

TEST_F(WaitpidTest, SetupTrackingPidResetsExitCode)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitNow, childExitCode);
    DNCDbg::WaitpidHook::SetupTrackingPID(child.Pid());

    int status = 0;
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());
    ASSERT_EQ(DNCDbg::WaitpidHook::GetExitCode(), childExitCode);

    // A new tracking session starts with the default exit code, as in CoreCLR.
    DNCDbg::WaitpidHook::SetupTrackingPID(child.Pid());
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), 0);
}

TEST_F(WaitpidTest, ExitOfUntrackedChildIsNotRecorded)
{
    const ChildProcess &tracked = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const ChildProcess &other = SpawnChild(ChildMode::ExitNow, otherChildExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    DNCDbg::WaitpidHook::SetupTrackingHook(tracked.Pid(), RecordTo(recorder));

    int status = 0;
    ASSERT_EQ(other.Wait(&status, 0), other.Pid());
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), otherChildExitCode);

    // The exit of the process that is not tracked must not be reported.
    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), 0);

    tracked.Release();
    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{childExitCode});
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), childExitCode);
}

TEST_F(WaitpidTest, WnohangOnRunningTrackedChildReturnsZero)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    DNCDbg::WaitpidHook::SetupTrackingPID(child.Pid());

    int status = 0;
    EXPECT_EQ(child.Wait(&status, WNOHANG), 0);
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), 0);

    child.Release();
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), childExitCode);
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), childExitCode);
}

TEST_F(WaitpidTest, NullStatusIsAcceptedAndNotRecorded)
{
    // A null status is allowed by waitpid(2). The exit status is not available, so nothing is recorded.
    const ChildProcess &child = SpawnChild(ChildMode::ExitNow, childExitCode);
    DNCDbg::WaitpidHook::SetupTrackingPID(child.Pid());

    ASSERT_EQ(child.Wait(nullptr, 0), child.Pid());
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), 0);
}

TEST_F(WaitpidTest, ErrorIsReturnedWithErrnoPreserved)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitNow, childExitCode);
    DNCDbg::WaitpidHook::SetupTrackingPID(child.Pid());

    int status = 0;
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());

    // The child has already been reaped, so there is nothing to wait for.
    errno = 0;
    const pid_t result = child.Wait(&status, 0);
    const int error = errno;

    EXPECT_EQ(result, -1);
    EXPECT_EQ(error, ECHILD);
}

TEST_F(WaitpidTest, HookedWaitpidRecordsExitOfChildReapedByProcessGroup)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    DNCDbg::WaitpidHook::SetupTrackingPID(child.Pid());

    // The child is placed into its own process group, so waiting for the group reaps this child
    // only and the call cannot return the status of an unrelated child of the test process.
    ASSERT_EQ(::setpgid(child.Pid(), child.Pid()), 0);
    child.Release();

    int status = 0;
    ASSERT_EQ(::waitpid(-child.Pid(), &status, 0), child.Pid());
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), childExitCode);

    // The reaped process is identified by the PID returned by waitpid(), not by the call argument.
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), childExitCode);
}

class WaitpidExitCodeTest : public WaitpidTest, public ::testing::WithParamInterface<int>
{
};

TEST_P(WaitpidExitCodeTest, ReportsExitCodeOfExitedProcess)
{
    const int exitCode = GetParam();
    const ChildProcess &child = SpawnChild(ChildMode::ExitNow, exitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    DNCDbg::WaitpidHook::SetupTrackingHook(child.Pid(), RecordTo(recorder));

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{exitCode});
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), exitCode);
}

// Exit codes are 8-bit values as seen by waitpid(); the boundaries are included.
INSTANTIATE_TEST_SUITE_P(ExitCodes, WaitpidExitCodeTest, ::testing::Values(0, 1, 42, 127, 255));

class WaitpidSignalTest : public WaitpidTest, public ::testing::WithParamInterface<int>
{
};

TEST_P(WaitpidSignalTest, SignalTerminationIsReportedAsFailure)
{
    // A process killed by a signal has no exit code, so EXIT_FAILURE is reported (see HandleProcessExit()).
    const ChildProcess &child = SpawnChild(ChildMode::RaiseSignal, GetParam());
    const auto recorder = std::make_shared<ExitRecorder>();

    DNCDbg::WaitpidHook::SetupTrackingHook(child.Pid(), RecordTo(recorder));

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{EXIT_FAILURE});
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), EXIT_FAILURE);
}

INSTANTIATE_TEST_SUITE_P(Signals, WaitpidSignalTest, ::testing::Values(SIGUSR1, SIGKILL, SIGTERM));

TEST_F(WaitpidTest, HookedWaitpidReportsSignalTerminationAsFailure)
{
    // A process killed by a signal has no exit code, so EXIT_FAILURE is reported (see HandleProcessExit()).
    const ChildProcess &child = SpawnChild(ChildMode::RaiseSignal, SIGTERM);
    DNCDbg::WaitpidHook::SetupTrackingPID(child.Pid());

    int status = 0;
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());
    ASSERT_TRUE(WIFSIGNALED(status));
    EXPECT_EQ(WTERMSIG(status), SIGTERM);
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), EXIT_FAILURE);
}

TEST_F(WaitpidTest, NoCallbackWhileTrackedProcessIsRunning)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    DNCDbg::WaitpidHook::SetupTrackingHook(child.Pid(), RecordTo(recorder));

    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));

    child.Release();
    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{childExitCode});
}

TEST_F(WaitpidTest, ExitIsReportedOnlyOnceWhenCallerReapsTrackedChild)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    DNCDbg::WaitpidHook::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Release();

    // The watcher worker may reap the child first, so the hooked waitpid() can also fail with ECHILD.
    int status = 0;
    errno = 0;
    const pid_t result = child.Wait(&status, 0);
    const int error = errno;
    if (result == child.Pid())
    {
        ASSERT_TRUE(WIFEXITED(status));
        EXPECT_EQ(WEXITSTATUS(status), childExitCode);
    }
    else
    {
        EXPECT_EQ(result, -1);
        EXPECT_EQ(error, ECHILD);
    }

    // Whoever reaped the child, the exit is reported exactly once.
    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_FALSE(recorder->WaitForCount(2, quietPeriod));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{childExitCode});
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), childExitCode);
}

TEST_F(WaitpidTest, EmptyCallbackIsAllowed)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitNow, childExitCode);

    DNCDbg::WaitpidHook::SetupTrackingHook(child.Pid(), {});

    // The exit code is still recorded when there is no callback to invoke.
    ASSERT_TRUE(WaitForExitCode(childExitCode, callbackTimeout));
}

TEST_F(WaitpidTest, CleanupSuppressesExitCallback)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    DNCDbg::WaitpidHook::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    DNCDbg::WaitpidHook::Cleanup();
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), 0);

    child.Release();
    int status = 0;
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());
    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));
    EXPECT_TRUE(recorder->ExitCodes().empty());
}

TEST_F(WaitpidTest, CleanupIsIdempotentAfterSession)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    DNCDbg::WaitpidHook::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    DNCDbg::WaitpidHook::Cleanup();
    DNCDbg::WaitpidHook::Cleanup();

    child.Release();
    int status = 0;
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());
    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));
    EXPECT_TRUE(recorder->ExitCodes().empty());
}

TEST_F(WaitpidTest, CleanupResetsExitCode)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitNow, childExitCode);
    DNCDbg::WaitpidHook::SetupTrackingPID(child.Pid());

    int status = 0;
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());
    ASSERT_EQ(DNCDbg::WaitpidHook::GetExitCode(), childExitCode);

    DNCDbg::WaitpidHook::Cleanup();
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), 0);
}

TEST_F(WaitpidTest, NewSessionDoesNotReportPreviousProcess)
{
    const ChildProcess &first = SpawnChild(ChildMode::ExitAfterRelease, otherChildExitCode);
    const ChildProcess &second = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto firstRecorder = std::make_shared<ExitRecorder>();
    const auto secondRecorder = std::make_shared<ExitRecorder>();

    DNCDbg::WaitpidHook::SetupTrackingHook(first.Pid(), RecordTo(firstRecorder));

    // Starting a new session ends the previous one, so its exit must not be reported any more.
    DNCDbg::WaitpidHook::SetupTrackingHook(second.Pid(), RecordTo(secondRecorder));

    first.Release();
    int status = 0;
    ASSERT_EQ(first.Wait(&status, 0), first.Pid());
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), otherChildExitCode);
    EXPECT_FALSE(firstRecorder->WaitForCount(1, quietPeriod));

    second.Release();
    ASSERT_TRUE(secondRecorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(secondRecorder->ExitCodes(), std::vector<int>{childExitCode});
    EXPECT_TRUE(firstRecorder->ExitCodes().empty());
}

TEST_F(WaitpidTest, TrackingCanBeRestartedAfterCleanup)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    DNCDbg::WaitpidHook::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    DNCDbg::WaitpidHook::Cleanup();

    DNCDbg::WaitpidHook::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Release();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{childExitCode});
}

TEST_F(WaitpidTest, RepeatedSessionsReportEachExitCode)
{
    constexpr std::array<int, 4> exitCodes{10, 20, 30, 40};

    for (const int exitCode : exitCodes)
    {
        const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, exitCode);
        const auto recorder = std::make_shared<ExitRecorder>();

        DNCDbg::WaitpidHook::SetupTrackingHook(child.Pid(), RecordTo(recorder));
        child.Release();

        ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
        EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{exitCode});
        EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), exitCode);
    }
}

TEST_F(WaitpidTest, RepeatedTrackingPidSessionsRecordExitCodes)
{
    constexpr std::array<int, 4> exitCodes{10, 20, 30, 40};

    for (const int exitCode : exitCodes)
    {
        const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, exitCode);

        DNCDbg::WaitpidHook::SetupTrackingPID(child.Pid());
        child.Release();

        int status = 0;
        ASSERT_EQ(child.Wait(&status, 0), child.Pid());
        ASSERT_TRUE(WIFEXITED(status));
        EXPECT_EQ(WEXITSTATUS(status), exitCode);
        EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), exitCode);
    }
}

TEST_F(WaitpidTest, CallbackMayCallBackIntoModuleWithoutDeadlock)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    // The exit code is stored before the callback is invoked, and the callback runs without the
    // interlock held, so the callback can call GetExitCode() without deadlocking.
    DNCDbg::WaitpidHook::SetupTrackingHook(child.Pid(), [recorder](int /*exitCode*/)
    {
        recorder->Record(DNCDbg::WaitpidHook::GetExitCode());
    });
    child.Release();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{childExitCode});
}

TEST_F(WaitpidTest, CallbackMayCallCleanupWithoutDeadlock)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    // The callback runs on the watcher worker thread, so Cleanup() must not join that thread.
    DNCDbg::WaitpidHook::SetupTrackingHook(child.Pid(), [recorder](int exitCode)
    {
        DNCDbg::WaitpidHook::Cleanup();
        recorder->Record(exitCode);
    });
    child.Release();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{childExitCode});
    // Cleanup() was called before the exit was recorded, so the exit code is already reset.
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), 0);
}

// Counter of SIGALRM signals delivered to the test. It is only used to make sure that the blocking
// waitpid() call was interrupted by a signal, so it must be reachable from the handler. The
// function-local static is constant-initialized, so the signal handler can use it without a guard.
volatile std::sig_atomic_t &GetSignalsDelivered() noexcept
{
    static volatile std::sig_atomic_t signalsDelivered = 0;
    return signalsDelivered;
}

// Counts the SIGALRM signals delivered to the test. Only async-signal-safe calls are allowed here.
extern "C" void OnSignalDelivered(int /*signalNumber*/) noexcept
{
    GetSignalsDelivered() = GetSignalsDelivered() + 1;
}

// Installs a SIGALRM handler without SA_RESTART, so a blocking system call is interrupted with EINTR.
class ScopedInterruptHandler
{
  public:

    ScopedInterruptHandler()
    {
        struct sigaction action{};
        action.sa_handler = OnSignalDelivered;
        ::sigemptyset(&action.sa_mask);
        action.sa_flags = 0; // No SA_RESTART on purpose.
        if (::sigaction(SIGALRM, &action, &m_previous) == -1)
        {
            const int error = errno;
            throw std::system_error(error, std::system_category(), "sigaction() failed");
        }
    }

    ~ScopedInterruptHandler()
    {
        ::sigaction(SIGALRM, &m_previous, nullptr);
    }

    ScopedInterruptHandler(const ScopedInterruptHandler &) = delete;
    ScopedInterruptHandler &operator=(const ScopedInterruptHandler &) = delete;
    ScopedInterruptHandler(ScopedInterruptHandler &&) = delete;
    ScopedInterruptHandler &operator=(ScopedInterruptHandler &&) = delete;

  private:

    struct sigaction m_previous{};
};

// Arms a repeating SIGALRM timer, so a blocking system call is interrupted with EINTR until the
// timer is disarmed. The timer is disarmed on destruction, before the signal handler is restored.
class ScopedSignalTimer
{
  public:

    explicit ScopedSignalTimer(suseconds_t intervalUs)
    {
        itimerval timer{};
        timer.it_value.tv_usec = intervalUs;
        timer.it_interval.tv_usec = intervalUs;
        if (::setitimer(ITIMER_REAL, &timer, nullptr) == -1)
        {
            const int error = errno;
            throw std::system_error(error, std::system_category(), "setitimer() failed");
        }
    }

    ~ScopedSignalTimer()
    {
        const itimerval disarmed{};
        ::setitimer(ITIMER_REAL, &disarmed, nullptr);
    }

    ScopedSignalTimer(const ScopedSignalTimer &) = delete;
    ScopedSignalTimer &operator=(const ScopedSignalTimer &) = delete;
    ScopedSignalTimer(ScopedSignalTimer &&) = delete;
    ScopedSignalTimer &operator=(ScopedSignalTimer &&) = delete;
};

TEST_F(WaitpidTest, BlockingWaitpidInterruptedBySignalReturnsEintr)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, otherChildExitCode);
    DNCDbg::WaitpidHook::SetupTrackingPID(child.Pid());

    const ScopedInterruptHandler handler;
    GetSignalsDelivered() = 0;

    // A repeating timer keeps interrupting until it is disarmed. The child is released only after
    // the call returns, so the blocking waitpid() is always interrupted: a single signal sent
    // before the call would otherwise leave it blocked forever.
    int status = 0;
    pid_t result = 0;
    int error = 0;
    {
        const ScopedSignalTimer timer(signalIntervalUs);
        errno = 0;
        result = child.Wait(&status, 0);
        error = errno;
    }

    EXPECT_EQ(result, -1);
    EXPECT_EQ(error, EINTR);
    EXPECT_GE(static_cast<int>(GetSignalsDelivered()), 1);
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), 0);

    // The interrupted call did not reap the child, so the next call still does.
    child.Release();
    pid_t waited = -1;
    do
    {
        waited = child.Wait(&status, 0);
    }
    while (waited == -1 && errno == EINTR);
    ASSERT_EQ(waited, child.Pid());
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), otherChildExitCode);
    EXPECT_EQ(DNCDbg::WaitpidHook::GetExitCode(), otherChildExitCode);
}

} // unnamed namespace

#endif // __linux__
