// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// TerminateChildProcess() has a separate implementation in utils/platform_unix.cpp for macOS and Linux.
#if defined(__APPLE__) || defined(__linux__)

#include "utils/platform.h"
#include <gtest/gtest.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <signal.h>
#include <stdexcept>
#include <system_error>

namespace
{

// TerminateChildProcess() sleeps for this long after sending SIGTERM (see platform_unix.cpp),
// so the elapsed time is never shorter than this when the process was signaled.
constexpr std::chrono::milliseconds kTerminateGracePeriod{500};

constexpr int kChildExitCode = 3;
constexpr int kGracefulExitCode = 42;

// Behavior of a child process created by the test fixture.
enum class ChildMode
{
    Sleep,         // Terminated by the default SIGTERM action.
    IgnoreSigterm, // Ignores SIGTERM, so only SIGKILL can stop it.
    HandleSigterm, // Handles SIGTERM and exits by itself with kGracefulExitCode.
    ExitNow,       // Exits right away with kChildExitCode.
};

// Runs only in the forked child. After fork() only async-signal-safe calls are allowed here:
// no allocations, no GoogleTest, no stdio. The child never returns and never runs atexit() handlers.
void OnSigterm(int) noexcept
{
    _exit(kGracefulExitCode);
}

void SignalReady(int readyFd) noexcept
{
    const char byte = 'x';
    (void)write(readyFd, &byte, 1);
}

[[noreturn]] void RunChild(ChildMode mode, int readyFd) noexcept
{
    if (mode == ChildMode::ExitNow)
    {
        SignalReady(readyFd);
        _exit(kChildExitCode);
    }

    struct sigaction action{};
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    if (mode == ChildMode::IgnoreSigterm)
    {
        action.sa_handler = SIG_IGN;
    }
    else if (mode == ChildMode::HandleSigterm)
    {
        action.sa_handler = OnSigterm;
    }
    else
    {
        action.sa_handler = SIG_DFL;
    }
    sigaction(SIGTERM, &action, nullptr);

    // The parent waits for this byte, so the signal disposition is set before TerminateChildProcess() runs.
    SignalReady(readyFd);
    for (;;)
    {
        pause();
    }
}

// A child process created by fork(). It is killed and reaped on destruction, unless the test has
// already reaped it. A child that the test did not reap is still ours, so its PID cannot be reused.
class UnixChild
{
  public:

    explicit UnixChild(ChildMode mode)
    {
        std::array<int, 2> pipeFds{-1, -1};
        if (::pipe(pipeFds.data()) == -1)
        {
            throw std::system_error(errno, std::system_category(), "pipe() failed");
        }

        pid_ = ::fork();
        if (pid_ == -1)
        {
            const int error = errno;
            ::close(pipeFds[0]);
            ::close(pipeFds[1]);
            throw std::system_error(error, std::system_category(), "fork() failed");
        }

        if (pid_ == 0)
        {
            // The child only writes to the pipe, so it closes the read end.
            ::close(pipeFds[0]);
            RunChild(mode, pipeFds[1]);
        }

        // The write end belongs to the child only.
        ::close(pipeFds[1]);

        char byte = 0;
        ssize_t count = 0;
        do
        {
            count = ::read(pipeFds[0], &byte, 1);
        } while (count == -1 && errno == EINTR);
        ::close(pipeFds[0]);

        if (count != 1)
        {
            Cleanup();
            throw std::runtime_error("child process did not become ready");
        }
    }

    UnixChild(const UnixChild &) = delete;
    UnixChild &operator=(const UnixChild &) = delete;
    UnixChild(UnixChild &&) = delete;
    UnixChild &operator=(UnixChild &&) = delete;

    ~UnixChild()
    {
        Cleanup();
    }

    pid_t Pid() const noexcept
    {
        return pid_;
    }

    // Waits until the child has exited, but does not reap it, so its exit status is still available.
    void WaitUntilExited() const
    {
        siginfo_t info{};
        int result = -1;
        do
        {
            result = ::waitid(P_PID, static_cast<id_t>(pid_), &info, WEXITED | WNOWAIT);
        } while (result == -1 && errno == EINTR);

        if (result == -1)
        {
            throw std::system_error(errno, std::system_category(), "waitid() failed");
        }
    }

    // Reaps the child and returns its wait status.
    int Reap()
    {
        int status = 0;
        pid_t result = -1;
        do
        {
            result = ::waitpid(pid_, &status, 0);
        } while (result == -1 && errno == EINTR);

        if (result != pid_)
        {
            throw std::system_error(errno, std::system_category(), "waitpid() failed");
        }

        reaped_ = true;
        return status;
    }

  private:

    void Cleanup() noexcept
    {
        if (pid_ == -1 || reaped_)
        {
            return;
        }

        ::kill(pid_, SIGKILL);
        int status = 0;
        while (::waitpid(pid_, &status, 0) == -1 && errno == EINTR)
        {
        }
        reaped_ = true;
    }

    pid_t pid_ = -1;
    bool reaped_ = false;
};

// ---------------------------------------------------------------------------
// TerminateChildProcess
// ---------------------------------------------------------------------------

TEST(TerminateChildProcessTest, TerminatesProcessThatDoesNotHandleSigterm)
{
    UnixChild child(ChildMode::Sleep);

    const auto start = std::chrono::steady_clock::now();
    dncdbg::TerminateChildProcess(child.Pid());
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_GE(elapsed, kTerminateGracePeriod);

    const int status = child.Reap();
    EXPECT_TRUE(WIFSIGNALED(status));
    EXPECT_EQ(WTERMSIG(status), SIGTERM);
}

TEST(TerminateChildProcessTest, ProcessThatHandlesSigtermExitsOnItsOwn)
{
    UnixChild child(ChildMode::HandleSigterm);

    const auto start = std::chrono::steady_clock::now();
    dncdbg::TerminateChildProcess(child.Pid());
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_GE(elapsed, kTerminateGracePeriod);

    // The handler exited the process, so it was not killed by a signal.
    const int status = child.Reap();
    EXPECT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), kGracefulExitCode);
}

TEST(TerminateChildProcessTest, EscalatesToSigkillWhenSigtermIsIgnored)
{
    UnixChild child(ChildMode::IgnoreSigterm);

    const auto start = std::chrono::steady_clock::now();
    dncdbg::TerminateChildProcess(child.Pid());
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_GE(elapsed, kTerminateGracePeriod);

    const int status = child.Reap();
    EXPECT_TRUE(WIFSIGNALED(status));
    EXPECT_EQ(WTERMSIG(status), SIGKILL);
}

TEST(TerminateChildProcessTest, DoesNotReapExitedProcessAndKeepsItsExitStatus)
{
    UnixChild child(ChildMode::ExitNow);
    child.WaitUntilExited();

    // The process is a zombie now. SIGTERM and SIGKILL have no effect on it, and it must stay
    // unreaped, so that the watcher (see waitpid.cpp) can still collect its exit status.
    dncdbg::TerminateChildProcess(child.Pid());

    const int status = child.Reap();
    EXPECT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), kChildExitCode);
}

TEST(TerminateChildProcessTest, ReturnsImmediatelyForProcessThatDoesNotExist)
{
    UnixChild child(ChildMode::ExitNow);
    child.Reap();

    // The PID is already reaped, so kill() reports ESRCH and the function returns without the grace period.
    const auto start = std::chrono::steady_clock::now();
    dncdbg::TerminateChildProcess(child.Pid());
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_LT(elapsed, kTerminateGracePeriod);
}

} // unnamed namespace

#endif // defined(__APPLE__) || defined(__linux__)
