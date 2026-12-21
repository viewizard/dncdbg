// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#if (defined(__APPLE__) && defined(__MACH__))

#include "utils/kqueue.h"
#include <array>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <mutex>
#include <sys/time.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace
{

constexpr std::chrono::milliseconds callbackTimeout{10000};
// Time to wait to make sure that a callback is not invoked at all.
constexpr std::chrono::milliseconds quietPeriod{300};
// The largest PID value cannot refer to a running process on macOS.
constexpr pid_t nonexistentPid = std::numeric_limits<pid_t>::max();
// Exit codes of the child processes used by the tests. A non-zero value makes sure that the reported
// code comes from the process exit status and not from the default exit code.
constexpr int childExitCode = 42;
constexpr int otherChildExitCode = 43;
// Exit code of the child process that did not terminate as requested, so the parent can detect a
// broken test setup.
constexpr int childFailureExitCode = 127;
// Interval of the timer that interrupts a blocking kevent() call in the signal test below.
constexpr suseconds_t signalIntervalUs = 10000;

// Behavior of a child process created by the test fixture.
enum class ChildMode : uint8_t
{
    ExitAfterRelease,       // Blocks until the parent releases it, then exits with the given value as the exit code.
    RaiseSignalAfterRelease // Blocks until the parent releases it, then terminates itself with the given signal.
};

// Runs only in the forked child. After fork() only async-signal-safe calls are allowed here:
// no allocations, no GoogleTest, no stdio. The child never returns and never runs atexit()
// handlers, so it cannot touch the state of the test process.
[[noreturn]] void RunChild(ChildMode mode, int value, int releaseFd) noexcept
{
    char byte = 0;
    static_cast<void>(::read(releaseFd, &byte, 1));

    switch (mode)
    {
        case ChildMode::ExitAfterRelease:
            ::_exit(value);
        case ChildMode::RaiseSignalAfterRelease:
            static_cast<void>(::raise(value));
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
            static_cast<void>(::close(m_pipeFds.at(1)));
            RunChild(mode, value, m_pipeFds.at(0));
        }

        // The read end belongs to the child only.
        static_cast<void>(::close(m_pipeFds.at(0)));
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
        } while (result == -1 && errno == EINTR);

        if (result == 0)
        {
            static_cast<void>(::kill(m_pid, SIGKILL));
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

    // Write end of the pipe that releases the child. It is used by the signal handler in the
    // signal-interrupted wait test, where only async-signal-safe calls are allowed.
    [[nodiscard]] int ReleaseFd() const noexcept
    {
        return m_pipeFds.at(1);
    }

    // Lets a blocked child proceed to exit.
    void Release() const
    {
        const char byte = 'x';
        if (::write(m_pipeFds.at(1), &byte, 1) != 1)
        {
            throw std::system_error(errno, std::system_category(), "write() failed");
        }
    }

    // Waits for the child with waitpid(). Returns the same value as waitpid().
    [[nodiscard]] pid_t Wait(int *status, int options) const
    {
        return ::waitpid(m_pid, status, options);
    }

  private:

    void CloseFds() noexcept
    {
        for (int &fd : m_pipeFds)
        {
            if (fd != -1)
            {
                static_cast<void>(::close(fd));
                fd = -1;
            }
        }
    }

    pid_t m_pid = -1;
    std::array<int, 2> m_pipeFds{-1, -1};
};

// Collects the exit codes reported by the exit process callback. It is shared with the
// callback, because the callback runs on the watcher worker thread.
class ExitRecorder
{
  public:

    void Record(int exitCode)
    {
        {
            const std::scoped_lock mutex_guard(m_mutex);
            m_exitCodes.push_back(exitCode);
        }
        m_condition.notify_all();
    }

    bool WaitForCount(size_t count, std::chrono::milliseconds timeout)
    {
        std::unique_lock lock(m_mutex);
        return m_condition.wait_for(lock, timeout, [&]
        {
            return m_exitCodes.size() >= count;
        });
    }

    [[nodiscard]] std::vector<int> ExitCodes() const
    {
        const std::scoped_lock mutex_guard(m_mutex);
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

// Counter of SIGALRM signals delivered to the test. It is only used to make sure that the blocking
// kevent() call was interrupted by a signal, so it must be reachable from the handler. The
// function-local static is zero-initialized at compile time, so the signal handler can use it.
volatile std::sig_atomic_t &GetSignalsDelivered() noexcept
{
    static volatile std::sig_atomic_t signalsDelivered = 0;
    return signalsDelivered;
}

// Write end of the pipe that releases the child process. It is set before the timer is armed, is
// never changed while the timer is active, and is read by the signal handler. The function-local
// static is zero-initialized at compile time, so the signal handler can use it.
int &GetReleaseFd() noexcept
{
    static int releaseFd = -1;
    return releaseFd;
}

// Releases the child process, so the retried kevent() call reports its exit right away. Only
// async-signal-safe calls are allowed here.
extern "C" void OnSignalDelivered(int) noexcept
{
    const bool firstSignal = (GetSignalsDelivered() == 0);
    GetSignalsDelivered() = GetSignalsDelivered() + 1;
    if (firstSignal)
    {
        // The child exits as soon as it reads the byte. The write is not repeated, because the
        // pipe has no readers left once the child has exited.
        const char byte = 'x';
        static_cast<void>(::write(GetReleaseFd(), &byte, 1));
    }
}

// Installs a SIGALRM handler without SA_RESTART, so a blocking system call is interrupted with EINTR.
class ScopedInterruptHandler
{
  public:

    ScopedInterruptHandler()
    {
        struct sigaction action{};
        action.sa_handler = OnSignalDelivered;
        sigemptyset(&action.sa_mask);
        action.sa_flags = 0; // No SA_RESTART on purpose.
        if (::sigaction(SIGALRM, &action, &m_previous) == -1)
        {
            throw std::system_error(errno, std::system_category(), "sigaction() failed");
        }
    }

    ~ScopedInterruptHandler()
    {
        static_cast<void>(::sigaction(SIGALRM, &m_previous, nullptr));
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
        if (::setitimer(ITIMER_REAL, &timer, nullptr) != 0)
        {
            throw std::system_error(errno, std::system_category(), "setitimer() failed");
        }
    }

    ~ScopedSignalTimer()
    {
        const itimerval disarmed{};
        static_cast<void>(::setitimer(ITIMER_REAL, &disarmed, nullptr));
    }

    ScopedSignalTimer(const ScopedSignalTimer &) = delete;
    ScopedSignalTimer &operator=(const ScopedSignalTimer &) = delete;
    ScopedSignalTimer(ScopedSignalTimer &&) = delete;
    ScopedSignalTimer &operator=(ScopedSignalTimer &&) = delete;
};

class KqueueTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        // Another test may have left a session behind, so start from a clean state.
        dncdbg::MacKqueue::Cleanup();
    }

    void TearDown() override
    {
        // Stop tracking before the children are destroyed, so that no callback runs afterwards.
        dncdbg::MacKqueue::Cleanup();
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

TEST_F(KqueueTest, ExitCodeIsZeroWithoutSession)
{
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 0);
}

TEST_F(KqueueTest, CleanupWithoutSessionIsNoOp)
{
    dncdbg::MacKqueue::Cleanup();
    dncdbg::MacKqueue::Cleanup();
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 0);
}

TEST_F(KqueueTest, SetupTrackingPidFailsForNonexistentProcess)
{
    EXPECT_FALSE(dncdbg::MacKqueue::SetupTrackingPID(nonexistentPid));

    // A failed registration leaves no session behind, so the default exit code is reported.
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 0);
}

TEST_F(KqueueTest, SetupTrackingPidSucceedsForRunningChild)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);

    EXPECT_TRUE(dncdbg::MacKqueue::SetupTrackingPID(child.Pid()));

    child.Release();
    int status = 0;
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), childExitCode);

    // The registration is active, so the exit code of the exited child is reported.
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), childExitCode);
}

TEST_F(KqueueTest, SetupTrackingHookWithNonexistentProcessNeverInvokesCallback)
{
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(nonexistentPid, RecordTo(recorder));

    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 0);
}

TEST_F(KqueueTest, FailedTrackingLeavesTrackingUsable)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    // The first session cannot be tracked, so the second one must still work.
    dncdbg::MacKqueue::SetupTrackingHook(nonexistentPid, RecordTo(recorder));
    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Release();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{childExitCode});
}

TEST_F(KqueueTest, SetupTrackingPidResetsExitCode)
{
    const ChildProcess &first = SpawnChild(ChildMode::ExitAfterRelease, otherChildExitCode);
    const ChildProcess &second = SpawnChild(ChildMode::ExitAfterRelease, 0);

    ASSERT_TRUE(dncdbg::MacKqueue::SetupTrackingPID(first.Pid()));
    first.Release();
    ASSERT_EQ(dncdbg::MacKqueue::GetExitCode(), otherChildExitCode);

    // A new tracking session starts with the default exit code, as in CoreCLR.
    ASSERT_TRUE(dncdbg::MacKqueue::SetupTrackingPID(second.Pid()));
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 0);

    second.Release();
}

TEST_F(KqueueTest, GetExitCodeWhileRunningTimesOutWithDefaultExitCode)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);

    ASSERT_TRUE(dncdbg::MacKqueue::SetupTrackingPID(child.Pid()));

    // The child is still blocked, so the blocking wait times out (3 s) and the default code is returned.
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 0);

    // The session is closed after the timeout, so the next call returns immediately with the same code.
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 0);

    child.Release();
}

TEST_F(KqueueTest, GetExitCodeTimeoutDoesNotReportExitToCallback)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));

    // The child is still blocked, so the blocking wait times out (3 s) and the default code is returned.
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 0);

    // The process exit was not observed, so the still running process must not be reported as exited.
    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));
    EXPECT_TRUE(recorder->ExitCodes().empty());

    child.Release();
}

class KqueueExitCodeTest : public KqueueTest, public ::testing::WithParamInterface<int>
{
};

TEST_P(KqueueExitCodeTest, GetExitCodeReturnsExitCodeOfExitedProcess)
{
    const int exitCode = GetParam();
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, exitCode);

    ASSERT_TRUE(dncdbg::MacKqueue::SetupTrackingPID(child.Pid()));
    child.Release();

    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), exitCode);

    // The session is closed once the exit is consumed, so the same code is still reported.
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), exitCode);
}

// Exit codes are 8-bit values as seen by waitpid(); the boundaries are included.
INSTANTIATE_TEST_SUITE_P(ExitCodes, KqueueExitCodeTest, ::testing::Values(0, 1, 42, 127, 255));

class KqueueSignalTest : public KqueueTest, public ::testing::WithParamInterface<int>
{
};

TEST_P(KqueueSignalTest, GetExitCodeReportsSignalTerminationAsFailure)
{
    // A process killed by a signal has no exit code, so EXIT_FAILURE is reported (see UpdateExitCodeFromStatus()).
    const ChildProcess &child = SpawnChild(ChildMode::RaiseSignalAfterRelease, GetParam());

    ASSERT_TRUE(dncdbg::MacKqueue::SetupTrackingPID(child.Pid()));
    child.Release();

    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), EXIT_FAILURE);
}

INSTANTIATE_TEST_SUITE_P(Signals, KqueueSignalTest, ::testing::Values(SIGUSR1, SIGKILL, SIGTERM));

class KqueueCallbackExitCodeTest : public KqueueTest, public ::testing::WithParamInterface<int>
{
};

TEST_P(KqueueCallbackExitCodeTest, CallbackReceivesExitCodeOfExitedProcess)
{
    const int exitCode = GetParam();
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, exitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Release();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_FALSE(recorder->WaitForCount(2, quietPeriod));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{exitCode});
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), exitCode);
}

INSTANTIATE_TEST_SUITE_P(ExitCodes, KqueueCallbackExitCodeTest, ::testing::Values(0, 1, 42, 127, 255));

class KqueueCallbackSignalTest : public KqueueTest, public ::testing::WithParamInterface<int>
{
};

TEST_P(KqueueCallbackSignalTest, CallbackReceivesFailureForSignalTermination)
{
    const ChildProcess &child = SpawnChild(ChildMode::RaiseSignalAfterRelease, GetParam());
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Release();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{EXIT_FAILURE});
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), EXIT_FAILURE);
}

INSTANTIATE_TEST_SUITE_P(Signals, KqueueCallbackSignalTest, ::testing::Values(SIGUSR1, SIGKILL, SIGTERM));

TEST_F(KqueueTest, NoCallbackWhileTrackedProcessIsRunning)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));

    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));

    child.Release();
    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{childExitCode});
}

TEST_F(KqueueTest, ExitIsReportedOnlyOnceWhenExitCodeIsConsumedByGetExitCode)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Release();

    // Whoever consumes the exit event (this call or the watcher), the exit is reported exactly once.
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), childExitCode);

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_FALSE(recorder->WaitForCount(2, quietPeriod));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{childExitCode});
}

TEST_F(KqueueTest, ExitOfUntrackedProcessIsNotReported)
{
    const ChildProcess &tracked = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const ChildProcess &untracked = SpawnChild(ChildMode::ExitAfterRelease, otherChildExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(tracked.Pid(), RecordTo(recorder));

    untracked.Release();
    int status = 0;
    ASSERT_EQ(untracked.Wait(&status, 0), untracked.Pid());
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), otherChildExitCode);

    // The exit of the process that is not tracked must not be reported.
    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));

    tracked.Release();
    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{childExitCode});
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), childExitCode);
}

TEST_F(KqueueTest, EmptyCallbackIsAllowed)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);

    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), {});
    child.Release();

    // The exit code is still recorded when there is no callback to invoke.
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), childExitCode);
}

TEST_F(KqueueTest, CallbackMayCallBackIntoModuleWithoutDeadlock)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    // The callback runs without the interlock held, so it can query the module.
    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), [recorder](int)
    {
        recorder->Record(dncdbg::MacKqueue::GetExitCode());
    });
    child.Release();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{childExitCode});
}

TEST_F(KqueueTest, CallbackMayCallCleanupWithoutDeadlock)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    // The callback runs on the watcher worker thread, so Cleanup() must not join that thread.
    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), [recorder](int exitCode)
    {
        dncdbg::MacKqueue::Cleanup();
        recorder->Record(exitCode);
    });
    child.Release();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{childExitCode});
    // Cleanup() was called before the exit was recorded, so the exit code is already reset.
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 0);
}

TEST_F(KqueueTest, CleanupSuppressesExitCallback)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    dncdbg::MacKqueue::Cleanup();
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 0);

    child.Release();
    int status = 0;
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());
    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));
    EXPECT_TRUE(recorder->ExitCodes().empty());
}

TEST_F(KqueueTest, CleanupResetsExitCode)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Release();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    ASSERT_EQ(dncdbg::MacKqueue::GetExitCode(), childExitCode);

    dncdbg::MacKqueue::Cleanup();
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 0);
}

TEST_F(KqueueTest, NewSessionDoesNotReportPreviousProcess)
{
    const ChildProcess &first = SpawnChild(ChildMode::ExitAfterRelease, otherChildExitCode);
    const ChildProcess &second = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto firstRecorder = std::make_shared<ExitRecorder>();
    const auto secondRecorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(first.Pid(), RecordTo(firstRecorder));

    // Starting a new session ends the previous one, so its exit must not be reported any longer.
    dncdbg::MacKqueue::SetupTrackingHook(second.Pid(), RecordTo(secondRecorder));

    first.Release();
    EXPECT_FALSE(firstRecorder->WaitForCount(1, quietPeriod));

    second.Release();
    ASSERT_TRUE(secondRecorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(secondRecorder->ExitCodes(), std::vector<int>{childExitCode});
    EXPECT_TRUE(firstRecorder->ExitCodes().empty());
}

TEST_F(KqueueTest, TrackingCanBeRestartedAfterCleanup)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    dncdbg::MacKqueue::Cleanup();

    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Release();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{childExitCode});
}

TEST_F(KqueueTest, RepeatedSessionsReportEachExitCode)
{
    constexpr std::array<int, 4> exitCodes{10, 20, 30, 40};

    for (const int exitCode : exitCodes)
    {
        const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, exitCode);
        const auto recorder = std::make_shared<ExitRecorder>();

        dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));
        child.Release();

        ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
        EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{exitCode});
        EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), exitCode);
    }
}

TEST_F(KqueueTest, GetExitCodeRetriesWaitInterruptedBySignal)
{
    const ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, childExitCode);
    ASSERT_TRUE(dncdbg::MacKqueue::SetupTrackingPID(child.Pid()));

    // The signal handler releases the child, so the blocking wait is interrupted first, and the
    // retried wait reports the exit of the child.
    const ScopedInterruptHandler handler;
    GetSignalsDelivered() = 0;
    GetReleaseFd() = child.ReleaseFd();
    const ScopedSignalTimer timer(signalIntervalUs);

    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), childExitCode);
    EXPECT_GE(static_cast<int>(GetSignalsDelivered()), 1);
}

} // unnamed namespace

#endif // (defined(__APPLE__) && defined(__MACH__))
