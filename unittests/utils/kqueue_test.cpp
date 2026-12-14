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
#include <cstdlib>
#include <functional>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <mutex>
#include <sys/types.h>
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

// Behavior of a child process created by the test fixture.
enum class ChildMode
{
    ExitAfterRelease,       // Blocks until the parent releases it, then exits with the given value as the exit code.
    RaiseSignalAfterRelease // Blocks until the parent releases it, then terminates itself with the signal given as the
                            // value.
};

// Runs only in the forked child. After fork() only async-signal-safe calls are allowed here:
// no allocations, no GoogleTest, no stdio. The child never returns and never runs atexit()
// handlers, so it cannot touch the state of the test process.
[[noreturn]] void RunChild(ChildMode mode, int value, int releaseFd) noexcept
{
    char byte = 0;
    (void)read(releaseFd, &byte, 1);

    switch (mode)
    {
        case ChildMode::ExitAfterRelease:
            _exit(value);
        case ChildMode::RaiseSignalAfterRelease:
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

    // Lets a blocked child proceed to exit.
    void Release() const
    {
        const char byte = 'x';
        if (write(pipeFds_[1], &byte, 1) != 1)
        {
            throw std::system_error(errno, std::system_category(), "write() failed");
        }
    }

    // Waits for the child with waitpid(). Returns the same value as waitpid().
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
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, 0);

    EXPECT_TRUE(dncdbg::MacKqueue::SetupTrackingPID(child.Pid()));

    child.Release();
    int status = 0;
    ASSERT_EQ(child.Wait(&status, 0), child.Pid());
}

TEST_F(KqueueTest, SetupTrackingHookWithNonexistentProcessNeverInvokesCallback)
{
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(nonexistentPid, RecordTo(recorder));

    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 0);
}

TEST_F(KqueueTest, SetupTrackingPidResetsExitCode)
{
    ChildProcess &first = SpawnChild(ChildMode::ExitAfterRelease, 3);
    ChildProcess &second = SpawnChild(ChildMode::ExitAfterRelease, 0);

    ASSERT_TRUE(dncdbg::MacKqueue::SetupTrackingPID(first.Pid()));
    first.Release();
    ASSERT_EQ(dncdbg::MacKqueue::GetExitCode(), 3);

    // A new tracking session starts with the default exit code, as in CoreCLR.
    ASSERT_TRUE(dncdbg::MacKqueue::SetupTrackingPID(second.Pid()));
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 0);

    second.Release();
}

TEST_F(KqueueTest, GetExitCodeWhileRunningTimesOutWithDefaultExitCode)
{
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, 9);

    ASSERT_TRUE(dncdbg::MacKqueue::SetupTrackingPID(child.Pid()));

    // The child is still blocked, so the blocking wait times out (3 s) and the default code is returned.
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 0);

    // The session is closed after the timeout, so the next call returns immediately with the same code.
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 0);

    child.Release();
}

class KqueueExitCodeTest : public KqueueTest, public ::testing::WithParamInterface<int>
{
};

TEST_P(KqueueExitCodeTest, GetExitCodeReturnsExitCodeOfExitedProcess)
{
    const int exitCode = GetParam();
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, exitCode);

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
    ChildProcess &child = SpawnChild(ChildMode::RaiseSignalAfterRelease, GetParam());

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
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, exitCode);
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
    ChildProcess &child = SpawnChild(ChildMode::RaiseSignalAfterRelease, GetParam());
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
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, 6);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));

    EXPECT_FALSE(recorder->WaitForCount(1, quietPeriod));

    child.Release();
    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{6});
}

TEST_F(KqueueTest, ExitIsReportedOnlyOnceWhenExitCodeIsConsumedByGetExitCode)
{
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, 6);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Release();

    // Whoever consumes the exit event (this call or the watcher), the exit is reported exactly once.
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 6);

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_FALSE(recorder->WaitForCount(2, quietPeriod));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{6});
}

TEST_F(KqueueTest, EmptyCallbackIsAllowed)
{
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, 2);

    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), {});
    child.Release();

    // The exit code is still recorded when there is no callback to invoke.
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 2);
}

TEST_F(KqueueTest, CallbackMayCallBackIntoModuleWithoutDeadlock)
{
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, 12);
    const auto recorder = std::make_shared<ExitRecorder>();

    // The callback runs without the interlock held, so it can query the module.
    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(),
                                         [recorder](int)
                                         {
                                             recorder->Record(dncdbg::MacKqueue::GetExitCode());
                                         });
    child.Release();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{12});
}

TEST_F(KqueueTest, CleanupSuppressesExitCallback)
{
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, 8);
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
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, 8);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Release();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    ASSERT_EQ(dncdbg::MacKqueue::GetExitCode(), 8);

    dncdbg::MacKqueue::Cleanup();
    EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), 0);
}

TEST_F(KqueueTest, NewSessionDoesNotReportPreviousProcess)
{
    ChildProcess &first = SpawnChild(ChildMode::ExitAfterRelease, 7);
    ChildProcess &second = SpawnChild(ChildMode::ExitAfterRelease, 8);
    const auto firstRecorder = std::make_shared<ExitRecorder>();
    const auto secondRecorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(first.Pid(), RecordTo(firstRecorder));

    // Starting a new session ends the previous one, so its exit must not be reported anymore.
    dncdbg::MacKqueue::SetupTrackingHook(second.Pid(), RecordTo(secondRecorder));

    first.Release();
    EXPECT_FALSE(firstRecorder->WaitForCount(1, quietPeriod));

    second.Release();
    ASSERT_TRUE(secondRecorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(secondRecorder->ExitCodes(), std::vector<int>{8});
    EXPECT_TRUE(firstRecorder->ExitCodes().empty());
}

TEST_F(KqueueTest, TrackingCanBeRestartedAfterCleanup)
{
    ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, 12);
    const auto recorder = std::make_shared<ExitRecorder>();

    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    dncdbg::MacKqueue::Cleanup();

    dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));
    child.Release();

    ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
    EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{12});
}

TEST_F(KqueueTest, RepeatedSessionsReportEachExitCode)
{
    constexpr std::array<int, 4> exitCodes{10, 20, 30, 40};

    for (const int exitCode : exitCodes)
    {
        ChildProcess &child = SpawnChild(ChildMode::ExitAfterRelease, exitCode);
        const auto recorder = std::make_shared<ExitRecorder>();

        dncdbg::MacKqueue::SetupTrackingHook(child.Pid(), RecordTo(recorder));
        child.Release();

        ASSERT_TRUE(recorder->WaitForCount(1, callbackTimeout));
        EXPECT_EQ(recorder->ExitCodes(), std::vector<int>{exitCode});
        EXPECT_EQ(dncdbg::MacKqueue::GetExitCode(), exitCode);
    }
}

} // unnamed namespace

#endif // (defined(__APPLE__) && defined(__MACH__))
