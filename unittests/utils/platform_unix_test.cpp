// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The POSIX implementation of utils/platform_unix.cpp is used on macOS and Linux. This file covers the
// behavior specific to that implementation: USleep() resuming after a signal interruption and the
// termination steps of TerminateChildProcess().
#if defined(__APPLE__) || defined(__linux__)

#include "utils/platform.h"
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <gtest/gtest.h>
#include <limits>
#include <stdexcept>
#include <sys/time.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>

namespace
{

using dncdbg::TerminateChildProcess;
using dncdbg::USleep;

// ---------------------------------------------------------------------------
// USleep
// ---------------------------------------------------------------------------

// Delay of the one-shot timer that interrupts the sleep below.
constexpr suseconds_t alarmDelayUsec = 50000;
// Long enough to detect an early return when the sleep is interrupted.
constexpr unsigned long interruptedSleepUsec = 200000;
// Tolerance for the lower bound of the sleep duration, the same as in platform_test.cpp.
constexpr std::chrono::microseconds sleepToleranceUsec{2000};

// Set by the signal handler below. It only makes sure that the timer fired while the test slept.
// The function-local static is zero-initialized at compile time, so the signal handler can use it.
volatile std::sig_atomic_t &AlarmSignals() noexcept
{
    static volatile std::sig_atomic_t signals = 0;
    return signals;
}

// Counts the SIGALRM signals delivered to the test.
extern "C" void OnAlarm(int) noexcept
{
    AlarmSignals() = AlarmSignals() + 1;
}

// Installs a SIGALRM handler without SA_RESTART and arms a one-shot SIGALRM timer, so that a blocking
// system call is interrupted. The timer is disarmed and the previous handler is restored on destruction.
class ScopedInterruptingAlarm
{
  public:

    explicit ScopedInterruptingAlarm(suseconds_t delayUsec)
    {
        struct sigaction action{};
        action.sa_handler = OnAlarm;
        action.sa_flags = 0; // No SA_RESTART on purpose.
        sigemptyset(&action.sa_mask);
        if (::sigaction(SIGALRM, &action, &m_previousAction) == -1)
        {
            const int error = errno;
            throw std::system_error(error, std::system_category(), "sigaction() failed");
        }

        itimerval timer{};
        timer.it_value.tv_usec = delayUsec;
        if (::setitimer(ITIMER_REAL, &timer, nullptr) != 0)
        {
            const int error = errno;
            static_cast<void>(::sigaction(SIGALRM, &m_previousAction, nullptr));
            throw std::system_error(error, std::system_category(), "setitimer() failed");
        }
    }

    ScopedInterruptingAlarm(const ScopedInterruptingAlarm &) = delete;
    ScopedInterruptingAlarm &operator=(const ScopedInterruptingAlarm &) = delete;
    ScopedInterruptingAlarm(ScopedInterruptingAlarm &&) = delete;
    ScopedInterruptingAlarm &operator=(ScopedInterruptingAlarm &&) = delete;

    ~ScopedInterruptingAlarm()
    {
        const itimerval disarmed{};
        static_cast<void>(::setitimer(ITIMER_REAL, &disarmed, nullptr));
        static_cast<void>(::sigaction(SIGALRM, &m_previousAction, nullptr));
    }

  private:

    struct sigaction m_previousAction{};
};

TEST(PlatformUSleepUnixTest, ResumesAfterSignalInterruption)
{
    AlarmSignals() = 0;

    const auto start = std::chrono::steady_clock::now();
    const ScopedInterruptingAlarm interruptAlarm(alarmDelayUsec);
    USleep(interruptedSleepUsec);
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);

    EXPECT_GE(static_cast<int>(AlarmSignals()), 1);
    // The signal interrupted the sleep, but the total sleep time must not be shortened.
    const auto requested = std::chrono::microseconds{static_cast<std::chrono::microseconds::rep>(interruptedSleepUsec)};
    EXPECT_GE(elapsed + sleepToleranceUsec, requested);
}

// TerminateChildProcess() sleeps for this long after sending SIGTERM (see platform_unix.cpp),
// so the elapsed time is never shorter than this while the process is alive.
constexpr std::chrono::milliseconds terminateGracePeriod{500};

// Non-zero exit codes, so the status cannot be confused with the default zero value.
constexpr int childExitCode = 3;
constexpr int gracefulExitCode = 42;
// Exit code of a child that failed to set up its signal handler, so the parent can detect a broken test setup.
constexpr int childSetupFailureExitCode = 127;
// The largest PID value cannot refer to a running process.
constexpr pid_t nonexistentPid = std::numeric_limits<pid_t>::max();

// Behavior of a child process created by the test fixture.
enum class ChildMode : uint8_t
{
    Sleep,         // Terminated by the default SIGTERM action.
    IgnoreSigterm, // Ignores SIGTERM, so only SIGKILL can stop it.
    HandleSigterm, // Handles SIGTERM and exits by itself with gracefulExitCode.
    ExitNow,       // Exits right away with childExitCode.
};

// Exits the child with gracefulExitCode when SIGTERM is delivered. Only async-signal-safe calls are allowed here.
extern "C" void OnSigterm(int) noexcept
{
    ::_exit(gracefulExitCode);
}

void SignalReady(int readyFd) noexcept
{
    const char byte = 'x';
    static_cast<void>(::write(readyFd, &byte, 1));
}

// Runs only in the forked child. After fork() only async-signal-safe calls are allowed here:
// no allocations, no GoogleTest, no stdio. The child never returns and never runs atexit() handlers.
[[noreturn]] void RunChild(ChildMode mode, int readyFd) noexcept
{
    if (mode == ChildMode::ExitNow)
    {
        SignalReady(readyFd);
        ::_exit(childExitCode);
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
    if (::sigaction(SIGTERM, &action, nullptr) == -1)
    {
        ::_exit(childSetupFailureExitCode);
    }

    // The parent waits for this byte, so the signal disposition is set before TerminateChildProcess() runs.
    SignalReady(readyFd);
    for (;;)
    {
        static_cast<void>(::pause());
    }
}

// Owns a child process created by fork(). It is killed and reaped on destruction unless the test has
// already reaped it. An unreaped child still belongs to the test, so its PID cannot be reused.
class UnixChild
{
  public:

    explicit UnixChild(ChildMode mode)
    {
        std::array<int, 2> pipeFds{-1, -1};
        if (::pipe(pipeFds.data()) == -1)
        {
            const int error = errno;
            throw std::system_error(error, std::system_category(), "pipe() failed");
        }

        m_pid = ::fork();
        if (m_pid == -1)
        {
            const int error = errno;
            static_cast<void>(::close(pipeFds.at(0)));
            static_cast<void>(::close(pipeFds.at(1)));
            throw std::system_error(error, std::system_category(), "fork() failed");
        }

        if (m_pid == 0)
        {
            // The child only writes to the pipe, so it closes the read end.
            static_cast<void>(::close(pipeFds.at(0)));
            RunChild(mode, pipeFds.at(1));
        }

        // The write end belongs to the child only.
        static_cast<void>(::close(pipeFds.at(1)));

        char byte = 0;
        ssize_t count = 0;
        do
        {
            count = ::read(pipeFds.at(0), &byte, 1);
        } while (count == -1 && errno == EINTR);
        static_cast<void>(::close(pipeFds.at(0)));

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

    [[nodiscard]] pid_t Pid() const noexcept
    {
        return m_pid;
    }

    // Waits until the child has exited, but does not reap it, so its exit status is still available.
    void WaitUntilExited() const
    {
        siginfo_t info{};
        int result = -1;
        do
        {
            result = ::waitid(P_PID, static_cast<id_t>(m_pid), &info, WEXITED | WNOWAIT);
        } while (result == -1 && errno == EINTR);

        if (result == -1)
        {
            const int error = errno;
            throw std::system_error(error, std::system_category(), "waitid() failed");
        }
    }

    // Reaps the child and returns its wait status.
    int Reap()
    {
        int status = 0;
        pid_t result = -1;
        do
        {
            result = ::waitpid(m_pid, &status, 0);
        } while (result == -1 && errno == EINTR);

        if (result != m_pid)
        {
            const int error = errno;
            throw std::system_error(error, std::system_category(), "waitpid() failed");
        }

        m_reaped = true;
        return status;
    }

  private:

    void Cleanup() noexcept
    {
        if (m_pid == -1 || m_reaped)
        {
            return;
        }

        static_cast<void>(::kill(m_pid, SIGKILL));
        int status = 0;
        while (::waitpid(m_pid, &status, 0) == -1 && errno == EINTR)
        {
        }
        m_reaped = true;
    }

    pid_t m_pid = -1;
    bool m_reaped = false;
};

// ---------------------------------------------------------------------------
// TerminateChildProcess
// ---------------------------------------------------------------------------

TEST(TerminateChildProcessTest, TerminatesProcessThatDoesNotHandleSigterm)
{
    UnixChild child(ChildMode::Sleep);

    const auto start = std::chrono::steady_clock::now();
    TerminateChildProcess(child.Pid());
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_GE(elapsed, terminateGracePeriod);

    const int status = child.Reap();
    ASSERT_TRUE(WIFSIGNALED(status));
    EXPECT_EQ(WTERMSIG(status), SIGTERM);
}

TEST(TerminateChildProcessTest, ProcessThatHandlesSigtermExitsOnItsOwn)
{
    UnixChild child(ChildMode::HandleSigterm);

    const auto start = std::chrono::steady_clock::now();
    TerminateChildProcess(child.Pid());
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_GE(elapsed, terminateGracePeriod);

    // The handler exited the process, so it was not killed by a signal.
    const int status = child.Reap();
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), gracefulExitCode);
}

TEST(TerminateChildProcessTest, EscalatesToSigkillWhenSigtermIsIgnored)
{
    UnixChild child(ChildMode::IgnoreSigterm);

    const auto start = std::chrono::steady_clock::now();
    TerminateChildProcess(child.Pid());
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_GE(elapsed, terminateGracePeriod);

    const int status = child.Reap();
    ASSERT_TRUE(WIFSIGNALED(status));
    EXPECT_EQ(WTERMSIG(status), SIGKILL);
}

TEST(TerminateChildProcessTest, DoesNotReapExitedProcessAndKeepsItsExitStatus)
{
    UnixChild child(ChildMode::ExitNow);
    child.WaitUntilExited();

    // The process is a zombie now. SIGTERM and SIGKILL have no effect on it, and it must stay
    // unreaped, so that the watcher (see waitpid.cpp) can still collect its exit status.
    TerminateChildProcess(child.Pid());

    const int status = child.Reap();
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), childExitCode);
}

TEST(TerminateChildProcessTest, ReturnsImmediatelyForProcessThatDoesNotExist)
{
    // kill() reports ESRCH for this PID, so the function returns without the grace period.
    const auto start = std::chrono::steady_clock::now();
    TerminateChildProcess(nonexistentPid);
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_LT(elapsed, terminateGracePeriod);
}

} // unnamed namespace

#endif // defined(__APPLE__) || defined(__linux__)
