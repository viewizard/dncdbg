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
#include <cstdlib>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <sys/time.h>
#include <sys/types.h>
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

// Behavior of a child process created by the test fixture.
enum class ChildMode
{
    ExitNow,          // Exits right away with the given value as the exit code.
    ExitAfterRelease, // Blocks until the parent releases it, then exits with the given value as the exit code.
    RaiseSignal,      // Terminates itself with the signal given as the value.
};

// Runs only in the forked child. After fork() only async-signal-safe calls are allowed here:
// no allocations, no GoogleTest, no stdio. The child never returns and never runs atexit()
// handlers, so it cannot touch the state of the test process.
[[noreturn]] void RunChild(ChildMode mode, int value, int releaseFd) noexcept
{
    switch (mode)
    {
        case ChildMode::ExitNow:
            _exit(value);
        case ChildMode::ExitAfterRelease:
        {
            char byte = 0;
            (void)read(releaseFd, &byte, 1);
            _exit(value);
        }
        case ChildMode::RaiseSignal:
            raise(value);
            _exit(127); // Reached only if the signal is ignored or blocked.
    }
    _exit(127);
}

// A child process of the test executable. A pipe is used to release a blocked child, so the
// tests do not depend on timing. A child that the test did not wait for is killed and reaped
// on destruction.
class ChildProcess
{
  public:

    ChildProcess(ChildMode mode, int value)
    {
        if (pipe(pipeFds_.data()) == -1)
        {
            throw std::system_error(errno, std::system_category(), "pipe() failed");
        }

        pid_ = fork();
        if (pid_ == -1)
        {
            const int error = errno;
            CloseFds();
            throw std::system_error(error, std::system_category(), "fork() failed");
        }

        if (pid_ == 0)
        {
            // The child only reads from the pipe, so it closes the write end.
            ::close(pipeFds_[1]);
            RunChild(mode, value, pipeFds_[0]);
        }

        // The read end belongs to the child only.
        ::close(pipeFds_[0]);
        pipeFds_[0] = -1;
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
            result = ::waitpid(pid_, &status, WNOHANG);
        } while (result == -1 && errno == EINTR);

        if (result == 0)
        {
            ::kill(pid_, SIGKILL);
            while (::waitpid(pid_, &status, 0) == -1 && errno == EINTR)
            {
            }
        }
        CloseFds();
    }

    pid_t Pid() const noexcept
    {
        return pid_;
    }

    // Lets an ExitAfterRelease child proceed to exit.
    void Release() const
    {
        const char byte = 'x';
        if (write(pipeFds_[1], &byte, 1) != 1)
        {
            throw std::system_error(errno, std::system_category(), "write() failed");
        }
    }

    // Waits for the child through the (hooked) waitpid(). Returns the same value as waitpid().
    pid_t Wait(int *status, int options) const
    {
        return ::waitpid(pid_, status, options);
    }

  private:

    void CloseFds() noexcept
    {
        for (int &fd : pipeFds_)
        {
            if (fd != -1)
            {
                ::close(fd);
                fd = -1;
            }
        }
    }

    pid_t pid_ = -1;
    std::array<int, 2> pipeFds_{-1, -1};
};

// Collects the exit codes reported by the exit process callback. It is shared with the
// callback, because the callback runs on the watcher worker thread.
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

// Waits until the watcher has stored the exit code. Used when no callback is provided.
bool WaitForExitCode(int expected, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (dncdbg::WaitpidHook::GetExitCode() != expected)
    {
        if (std::chrono::steady_clock::now() >= deadline)
        {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    return true;
}

class WaitpidTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        // Another test may have left a session behind, so start from a clean state.
        dncdbg::WaitpidHook::Cleanup();
    }

    void TearDown() override
    {
        // Stop tracking before the children are destroyed, so that no callback runs afterwards.
        dncdbg::WaitpidHook::Cleanup();
        children_.clear();
    }

    ChildProcess &SpawnChild(ChildMode mode, int value)
    {
        children_.push_back(std::make_unique<ChildProcess>(mode, value));
        return *children_.back();
    }

  private:

    std::vector<std::unique_ptr<ChildProcess>> children_;
};

TEST_F(WaitpidTest, ExitCodeIsZeroWithoutSession)
{
    EXPECT_EQ(dncdbg::WaitpidHook::GetExitCode(), 0);
}

TEST_F(WaitpidTest, CleanupWithoutSessionIsNoOp)
{
    dncdbg::WaitpidHook::Cleanup();
    dncdbg::WaitpidHook::Cleanup();
    EXPECT_EQ(dncdbg::WaitpidHook::GetExitCode(), 0);
}

TEST_F(WaitpidTest, HookedWaitpidRecordsExitCodeOfTrackedChild)
{
    ChildProcess &child = SpawnChild(ChildMode::ExitNow, 3);
    dncdbg::WaitpidHook::SetupTrackingPID(child.Pid());

    int status = 0;
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 3);
    EXPECT_EQ(dncdbg::WaitpidHook::GetExitCode(), 3);
}

TEST_F(WaitpidTest, SetupTrackingPidResetsExitCode)
{
    ChildProcess &child = SpawnChild(ChildMode::ExitNow, 3);
    dncdbg::WaitpidHook::SetupTrackingPID(child.Pid());

    int status = 0;
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());
    ASSERT_EQ(dncdbg::WaitpidHook::GetExitCode(), 3);

    // A new tracking session starts with the default exit code, as in CoreCLR.
    dncdbg::WaitpidHook::SetupTrackingPID(child.Pid());
    EXPECT_EQ(dncdbg::WaitpidHook::GetExitCode(), 0);
}

TEST_F(WaitpidTest, UntrackedChildExitIsNotRecorded)
{
    ChildProcess &tracked = SpawnChild(ChildMode::ExitAfterRelease, 3);
    ChildProcess &other = SpawnChild(ChildMode::ExitNow, 7);
    dncdbg::WaitpidHook::SetupTrackingPID(tracked.Pid());

    int status = 0;
    ASSERT_EQ(other.Wait(&status, 0), other.Pid());
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 7);
    EXPECT_EQ(dncdbg::WaitpidHook::GetExitCode(), 0);
}

TEST_F(WaitpidTest, WnohangOnRunningTrackedChildReturnsZero)
{
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, 5);
    dncdbg::WaitpidHook::SetupTrackingPID(child.Pid());

    int status = 0;
    EXPECT_EQ(child.Wait(&status, WNOHANG), 0);
    EXPECT_EQ(dncdbg::WaitpidHook::GetExitCode(), 0);

    child.Release();
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 5);
    EXPECT_EQ(dncdbg::WaitpidHook::GetExitCode(), 5);
}

TEST_F(WaitpidTest, NullStatusIsAcceptedAndNotRecorded)
{
    // A null status is allowed by waitpid(2). The exit status is not available, so nothing is recorded.
    ChildProcess &child = SpawnChild(ChildMode::ExitNow, 9);
    dncdbg::WaitpidHook::SetupTrackingPID(child.Pid());

    ASSERT_EQ(child.Wait(nullptr, 0), child.Pid());
    EXPECT_EQ(dncdbg::WaitpidHook::GetExitCode(), 0);
}

TEST_F(WaitpidTest, ErrorIsReturnedWithErrnoPreserved)
{
    ChildProcess &child = SpawnChild(ChildMode::ExitNow, 0);
    dncdbg::WaitpidHook::SetupTrackingPID(child.Pid());

    int status = 0;
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());

    // The child is already reaped, so there is nothing to wait for.
    errno = 0;
    const pid_t result = child.Wait(&status, 0);
    const int error = errno;

    EXPECT_EQ(result, -1);
    EXPECT_EQ(error, ECHILD);
}

class WaitpidExitCodeTest : public WaitpidTest, public ::testing::WithParamInterface<int>
{
};

TEST_P(WaitpidExitCodeTest, ReportsExitCodeOfExitedProcess)
{
    const int exitCode = GetParam();
    ChildProcess &child = SpawnChild(ChildMode::ExitNow, exitCode);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WaitpidHook::SetupTrackingHook(child.Pid(), RecordTo(recorder));

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{exitCode});
    EXPECT_EQ(dncdbg::WaitpidHook::GetExitCode(), exitCode);
}

// Exit codes are 8-bit values as seen by waitpid(); the boundaries are included.
INSTANTIATE_TEST_SUITE_P(ExitCodes, WaitpidExitCodeTest, ::testing::Values(0, 1, 42, 127, 255));

class WaitpidSignalTest : public WaitpidTest, public ::testing::WithParamInterface<int>
{
};

TEST_P(WaitpidSignalTest, SignalTerminationIsReportedAsFailure)
{
    // A process killed by a signal has no exit code, so EXIT_FAILURE is reported (see HandleProcessExit()).
    ChildProcess &child = SpawnChild(ChildMode::RaiseSignal, GetParam());
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WaitpidHook::SetupTrackingHook(child.Pid(), RecordTo(recorder));

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{EXIT_FAILURE});
    EXPECT_EQ(dncdbg::WaitpidHook::GetExitCode(), EXIT_FAILURE);
}

INSTANTIATE_TEST_SUITE_P(Signals, WaitpidSignalTest, ::testing::Values(SIGUSR1, SIGKILL, SIGTERM));

TEST_F(WaitpidTest, NoCallbackWhileTrackedProcessIsRunning)
{
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, 6);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WaitpidHook::SetupTrackingHook(child.Pid(), RecordTo(recorder));

    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));

    child.Release();
    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{6});
}

TEST_F(WaitpidTest, ExitIsReportedOnlyOnceWhenCallerReapsTrackedChild)
{
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, 6);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WaitpidHook::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Release();

    // The watcher worker may reap the child first, so the hooked waitpid() can also fail with ECHILD.
    int status = 0;
    errno = 0;
    const pid_t result = child.Wait(&status, 0);
    const int error = errno;
    if (result == child.Pid())
    {
        ASSERT_TRUE(WIFEXITED(status));
        EXPECT_EQ(WEXITSTATUS(status), 6);
    }
    else
    {
        EXPECT_EQ(result, -1);
        EXPECT_EQ(error, ECHILD);
    }

    // Whoever reaped the child, the exit is reported exactly once.
    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_FALSE(recorder->WaitForCount(2, quietPeriod));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{6});
    EXPECT_EQ(dncdbg::WaitpidHook::GetExitCode(), 6);
}

TEST_F(WaitpidTest, EmptyCallbackIsAllowed)
{
    ChildProcess &child = SpawnChild(ChildMode::ExitNow, 2);

    dncdbg::WaitpidHook::SetupTrackingHook(child.Pid(), {});

    // The exit code is still recorded when there is no callback to invoke.
    ASSERT_TRUE(WaitForExitCode(2, callbackTimeout));
}

TEST_F(WaitpidTest, CleanupSuppressesExitCallback)
{
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, 8);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WaitpidHook::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    dncdbg::WaitpidHook::Cleanup();
    EXPECT_EQ(dncdbg::WaitpidHook::GetExitCode(), 0);

    child.Release();
    int status = 0;
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());
    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));
    EXPECT_TRUE(recorder->ExitCodes().empty());
}

TEST_F(WaitpidTest, NewSessionDoesNotReportPreviousProcess)
{
    ChildProcess &first = SpawnChild(ChildMode::ExitAfterRelease, 7);
    ChildProcess &second = SpawnChild(ChildMode::ExitAfterRelease, 8);
    const auto firstRecorder = std::make_shared<ExitRecorder>();
    const auto secondRecorder = std::make_shared<ExitRecorder>();

    dncdbg::WaitpidHook::SetupTrackingHook(first.Pid(), RecordTo(firstRecorder));

    // Starting a new session ends the previous one, so its exit must not be reported anymore.
    dncdbg::WaitpidHook::SetupTrackingHook(second.Pid(), RecordTo(secondRecorder));

    first.Release();
    int status = 0;
    ASSERT_EQ(first.Wait(&status, 0), first.Pid());
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 7);
    EXPECT_FALSE(firstRecorder->WaitForCount(1, quietPeriod));

    second.Release();
    ASSERT_TRUE(secondRecorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(secondRecorder->ExitCodes(), std::vector<int>{8});
    EXPECT_TRUE(firstRecorder->ExitCodes().empty());
}

TEST_F(WaitpidTest, TrackingCanBeRestartedAfterCleanup)
{
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, 12);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::WaitpidHook::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    dncdbg::WaitpidHook::Cleanup();

    dncdbg::WaitpidHook::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Release();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{12});
}

// Set by the no-op handler below. It is only used to make a blocking waitpid() return EINTR.
volatile std::sig_atomic_t signalsDelivered = 0;

extern "C" void OnSignalDelivered(int) noexcept
{
    signalsDelivered = signalsDelivered + 1;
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
        if (sigaction(SIGALRM, &action, &previous_) == -1)
        {
            throw std::system_error(errno, std::system_category(), "sigaction() failed");
        }
    }

    ~ScopedInterruptHandler()
    {
        sigaction(SIGALRM, &previous_, nullptr);
    }

    ScopedInterruptHandler(const ScopedInterruptHandler &) = delete;
    ScopedInterruptHandler &operator=(const ScopedInterruptHandler &) = delete;
    ScopedInterruptHandler(ScopedInterruptHandler &&) = delete;
    ScopedInterruptHandler &operator=(ScopedInterruptHandler &&) = delete;

  private:

    struct sigaction previous_{};
};

TEST_F(WaitpidTest, BlockingWaitpidInterruptedBySignalReturnsEintr)
{
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, 11);
    dncdbg::WaitpidHook::SetupTrackingPID(child.Pid());

    const ScopedInterruptHandler handler;
    signalsDelivered = 0;

    // A repeating timer keeps interrupting until it is disarmed. The child is released only after
    // the call returns, so the blocking waitpid() is always interrupted: a single signal sent
    // before the call would otherwise leave it blocked forever.
    itimerval timer{};
    timer.it_value.tv_usec = 10000;
    timer.it_interval.tv_usec = 10000;
    ASSERT_EQ(setitimer(ITIMER_REAL, &timer, nullptr), 0);

    int status = 0;
    errno = 0;
    const pid_t result = child.Wait(&status, 0);
    const int error = errno;

    // Disarm the timer before anything else, so no further signal can interrupt the test.
    const itimerval disarm{};
    ASSERT_EQ(setitimer(ITIMER_REAL, &disarm, nullptr), 0);

    EXPECT_EQ(result, -1);
    EXPECT_EQ(error, EINTR);
    EXPECT_GE(static_cast<int>(signalsDelivered), 1);
    EXPECT_EQ(dncdbg::WaitpidHook::GetExitCode(), 0);

    // The interrupted call did not reap the child, so the next call still does.
    child.Release();
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 11);
    EXPECT_EQ(dncdbg::WaitpidHook::GetExitCode(), 11);
}

} // unnamed namespace

#endif // __linux__
