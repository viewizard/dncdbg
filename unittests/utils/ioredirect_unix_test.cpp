// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// IORedirect behavior of the POSIX implementation (macOS and Linux). The tests start real child processes
// (/bin/sh) inside Exec(), so the pipes are checked the way the debugger uses them.
#if defined(__APPLE__) || defined(__linux__)

#include "ioredirect_test_util.h"
#include "utils/ioredirect.h"
#include <cerrno>
#include <csignal>
#include <sys/resource.h>
#include <sys/wait.h>
#include <system_error>

namespace
{

using dncdbg::IORedirect;
using ioredirect_test::AsBytes;
using ioredirect_test::ElapsedTime;
using ioredirect_test::largeInputSize;
using ioredirect_test::largeOutputSize;
using ioredirect_test::MakePatternText;
using ioredirect_test::maxReadChunkSize;
using ioredirect_test::OutputRecorder;
using ioredirect_test::outputTimeout;
using ioredirect_test::RecordOutput;
using ioredirect_test::resetTimeout;
using ioredirect_test::StreamType;
using ioredirect_test::WaitUntil;
using ioredirect_test::WriteStdoutBytes;

constexpr std::chrono::milliseconds childExitTimeout{10000};
// Exit code reported by the child process when execv() fails.
constexpr int execFailureExitCode = 127;
// Soft limit of open file descriptors that leaves no free descriptor for a new pipe (descriptors 0-2 are
// already open).
constexpr rlim_t noFreeDescriptorLimit = 3;
// Delay that lets a blocked writer fill the stdin pipe before Reset() is called.
constexpr std::chrono::milliseconds writeBlockDelay{200};

// Starts `/bin/sh -c <script>`. Must be called from the function passed to IORedirect::Exec(), where the
// standard streams refer to the pipes, so the child inherits them. The argument strings are copied into
// writable buffers before fork(), because execv() takes mutable strings and only async-signal-safe calls are
// allowed in the child.
pid_t StartShell(std::string_view script)
{
    std::string shellPath = "/bin/sh";
    std::string dashC = "-c";
    std::string scriptArgument(script);
    std::array<char *, 4> argv{shellPath.data(), dashC.data(), scriptArgument.data(), nullptr};

    const pid_t pid = ::fork();
    if (pid == -1)
    {
        throw std::system_error(errno, std::system_category(), "fork() failed");
    }
    if (pid == 0)
    {
        ::execv(shellPath.data(), argv.data());
        ::_exit(execFailureExitCode); // Reached only if execv() failed.
    }
    return pid;
}

// Owns a child process started by StartShell(). A child that is still running is killed and reaped on
// destruction, so a failing test does not leave processes behind.
class ShellChild
{
  public:

    explicit ShellChild(pid_t pid) noexcept
        : m_pid(pid)
    {
    }

    ShellChild(const ShellChild &) = delete;
    ShellChild &operator=(const ShellChild &) = delete;
    ShellChild(ShellChild &&) = delete;
    ShellChild &operator=(ShellChild &&) = delete;

    ~ShellChild()
    {
        if (m_pid != -1)
        {
            static_cast<void>(::kill(m_pid, SIGKILL));
            int status = 0;
            while (::waitpid(m_pid, &status, 0) == -1 && errno == EINTR)
            {
            }
        }
    }

    // Kills the child without reaping it, so the destructor still performs the wait.
    void Kill() const noexcept
    {
        if (m_pid != -1)
        {
            static_cast<void>(::kill(m_pid, SIGKILL));
        }
    }

    // Waits until the child has exited and stores its wait status. Returns false on timeout or when
    // waitpid() fails.
    [[nodiscard]] bool WaitForExit(int &status, std::chrono::milliseconds timeout)
    {
        pid_t result = 0;
        const bool exited = WaitUntil([this, &status, &result]
        {
            do
            {
                result = ::waitpid(m_pid, &status, WNOHANG);
            } while (result == -1 && errno == EINTR);
            return result != 0;
        }, timeout);

        if (exited && result == m_pid)
        {
            m_pid = -1; // Reaped: the destructor must not touch the PID any longer.
            return true;
        }
        return false;
    }

  private:

    pid_t m_pid;
};

// Runs `script` as a child of a new redirection session.
ShellChild ExecShell(IORedirect &redirect, std::string_view script)
{
    pid_t pid = -1;
    redirect.Exec([&pid, script]
    {
        pid = StartShell(script);
    });
    return ShellChild(pid);
}

// Lowers the soft limit of open file descriptors and restores the previous limit on destruction.
class ScopedFdLimit
{
  public:

    explicit ScopedFdLimit(rlim_t softLimit)
    {
        if (::getrlimit(RLIMIT_NOFILE, &m_saved) != 0)
        {
            throw std::system_error(errno, std::system_category(), "getrlimit() failed");
        }

        rlimit lowered = m_saved;
        lowered.rlim_cur = softLimit;
        if (::setrlimit(RLIMIT_NOFILE, &lowered) != 0)
        {
            throw std::system_error(errno, std::system_category(), "setrlimit() failed");
        }
    }

    ~ScopedFdLimit()
    {
        static_cast<void>(::setrlimit(RLIMIT_NOFILE, &m_saved));
    }

    ScopedFdLimit(const ScopedFdLimit &) = delete;
    ScopedFdLimit &operator=(const ScopedFdLimit &) = delete;
    ScopedFdLimit(ScopedFdLimit &&) = delete;
    ScopedFdLimit &operator=(ScopedFdLimit &&) = delete;

  private:

    rlimit m_saved{};
};

class IORedirectUnixTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        m_recorder = std::make_shared<OutputRecorder>();
    }

    [[nodiscard]] const std::shared_ptr<OutputRecorder> &Recorder() const
    {
        return m_recorder;
    }

  private:

    std::shared_ptr<OutputRecorder> m_recorder;
};

// ---------------------------------------------------------------------------
// Child process output.
// ---------------------------------------------------------------------------

TEST_F(IORedirectUnixTest, ChildStdoutIsDeliveredToStdoutCallback)
{
    IORedirect redirect(RecordOutput(Recorder()));
    ShellChild child = ExecShell(redirect, "printf hello");

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 5, outputTimeout));
    int status = 0;
    ASSERT_TRUE(child.WaitForExit(status, childExitTimeout));
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
    EXPECT_EQ(Recorder()->Stdout(), "hello");
    EXPECT_TRUE(Recorder()->Stderr().empty());
}

TEST_F(IORedirectUnixTest, ChildStderrIsDeliveredToStderrCallback)
{
    IORedirect redirect(RecordOutput(Recorder()));
    ShellChild child = ExecShell(redirect, "printf oops 1>&2");

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stderr, 4, outputTimeout));
    int status = 0;
    ASSERT_TRUE(child.WaitForExit(status, childExitTimeout));
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
    EXPECT_EQ(Recorder()->Stderr(), "oops");
    EXPECT_TRUE(Recorder()->Stdout().empty());
}

TEST_F(IORedirectUnixTest, ChildStdoutAndStderrAreKeptSeparate)
{
    IORedirect redirect(RecordOutput(Recorder()));
    ShellChild child = ExecShell(redirect, "printf out; printf err 1>&2");

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 3, outputTimeout));
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stderr, 3, outputTimeout));
    int status = 0;
    ASSERT_TRUE(child.WaitForExit(status, childExitTimeout));
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
    EXPECT_EQ(Recorder()->Stdout(), "out");
    EXPECT_EQ(Recorder()->Stderr(), "err");
}

TEST_F(IORedirectUnixTest, ChildInheritsPipeEndsAsStandardStreams)
{
    IORedirect redirect(RecordOutput(Recorder()));
    // The child reports success on stdout only if all three standard descriptors are pipes.
    ShellChild child = ExecShell(redirect, "[ -p /dev/fd/0 ] && [ -p /dev/fd/1 ] && [ -p /dev/fd/2 ] && printf pipes");

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 5, outputTimeout));
    int status = 0;
    ASSERT_TRUE(child.WaitForExit(status, childExitTimeout));
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
    EXPECT_EQ(Recorder()->Stdout(), "pipes");
}

// ---------------------------------------------------------------------------
// Child process input.
// ---------------------------------------------------------------------------

TEST_F(IORedirectUnixTest, WriteStdinIsReadByChildAndCloseStdinSignalsEof)
{
    IORedirect redirect(RecordOutput(Recorder()));
    ShellChild child = ExecShell(redirect, "exec cat");

    const std::string input = "line one\nline two\n";
    EXPECT_EQ(redirect.WriteStdin(AsBytes(input)), static_cast<int>(input.size()));
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, input.size(), outputTimeout));
    redirect.CloseStdin();

    // cat exits only after it reads EOF, so this also checks that the parent's copy of the stdin
    // write end did not leak into the child.
    int status = 0;
    ASSERT_TRUE(child.WaitForExit(status, childExitTimeout));
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
    EXPECT_EQ(Recorder()->Stdout(), input);
}

TEST_F(IORedirectUnixTest, WriteStdinAfterChildExitReturnsError)
{
    IORedirect redirect(RecordOutput(Recorder()));
    ShellChild child = ExecShell(redirect, "exit 0");

    int status = 0;
    ASSERT_TRUE(child.WaitForExit(status, childExitTimeout));

    // The read end is gone, so the write fails with EPIPE (SIGPIPE is ignored by the implementation).
    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), -1);
}

TEST_F(IORedirectUnixTest, LargeStdinIsEchoedWithoutDeadlock)
{
    IORedirect redirect(RecordOutput(Recorder()));
    ShellChild child = ExecShell(redirect, "exec cat");

    // The input is larger than the pipe buffer, so WriteStdin() blocks until cat reads the data. The echoed
    // output must be drained concurrently, otherwise both sides would wait forever.
    const std::string input = MakePatternText(largeInputSize);

    EXPECT_EQ(redirect.WriteStdin(AsBytes(input)), static_cast<int>(input.size()));
    redirect.CloseStdin();

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, input.size(), outputTimeout));
    int status = 0;
    ASSERT_TRUE(child.WaitForExit(status, childExitTimeout));
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
    EXPECT_TRUE(Recorder()->Stdout() == input) << "echoed data differs from the data written to stdin";
}

// ---------------------------------------------------------------------------
// Large output, exit status and Reset().
// ---------------------------------------------------------------------------

TEST_F(IORedirectUnixTest, LargeOutputIsDeliveredInChunksWithoutLoss)
{
    IORedirect redirect(RecordOutput(Recorder()));
    const std::string script = "head -c " + std::to_string(largeOutputSize) + " /dev/zero | tr '\\0' x";
    ShellChild child = ExecShell(redirect, script);

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, largeOutputSize, outputTimeout));
    int status = 0;
    ASSERT_TRUE(child.WaitForExit(status, childExitTimeout));
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);

    const std::string output = Recorder()->Stdout();
    EXPECT_EQ(output.size(), largeOutputSize);
    EXPECT_TRUE(std::all_of(output.begin(), output.end(), [](char c)
    {
        return c == 'x';
    }));
    // The data does not fit into one read, so it must arrive in several chunks, none larger than the buffer.
    EXPECT_GT(Recorder()->CallbackCount(), 1U);
    EXPECT_LE(Recorder()->MaxChunkSize(), maxReadChunkSize);
}

TEST_F(IORedirectUnixTest, ChildExitStatusIsReturnedAndResetIsPrompt)
{
    IORedirect redirect(RecordOutput(Recorder()));
    ShellChild child = ExecShell(redirect, "exit 42");

    int status = 0;
    ASSERT_TRUE(child.WaitForExit(status, childExitTimeout));
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 42);

    // The child has exited, so its pipe ends are closed and the workers finish at EOF.
    const auto elapsed = ElapsedTime([&redirect]
    {
        redirect.Reset();
    });
    EXPECT_LT(elapsed, resetTimeout);
}

TEST_F(IORedirectUnixTest, ResetDoesNotWaitForChildHoldingPipesOpen)
{
    IORedirect redirect(RecordOutput(Recorder()));
    // The child keeps running with its stdout/stderr open, so the workers would wait forever for data
    // without the wakeup. Reset() must still return promptly.
    const ShellChild child = ExecShell(redirect, "exec sleep 600");

    const auto elapsed = ElapsedTime([&redirect]
    {
        redirect.Reset();
    });

    EXPECT_LT(elapsed, resetTimeout);
}

TEST_F(IORedirectUnixTest, ExecReplacesSessionWhoseChildHoldsPipesOpen)
{
    IORedirect redirect(RecordOutput(Recorder()));
    const ShellChild blocked = ExecShell(redirect, "exec sleep 600");

    // The second Exec() must finish the first session without waiting for the blocked child.
    const auto elapsed = ElapsedTime([&redirect]
    {
        redirect.Exec([]
        {
            WriteStdoutBytes("next");
        });
    });
    EXPECT_LT(elapsed, resetTimeout);

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 4, outputTimeout));
    EXPECT_EQ(Recorder()->Stdout(), "next");
}

TEST_F(IORedirectUnixTest, DestructorDoesNotWaitForChildHoldingPipesOpen)
{
    // The child outlives the IORedirect object. Its PID is wrapped in ShellChild right after the scope,
    // so the child is killed and reaped when the test ends.
    pid_t pid = -1;
    {
        IORedirect redirect(RecordOutput(Recorder()));
        redirect.Exec([&pid]
        {
            pid = StartShell("exec sleep 600");
        });
    }
    ShellChild child(pid);

    // Reaching this point means the destructor returned: nothing waits for the child.
    int status = 0;
    EXPECT_FALSE(child.WaitForExit(status, std::chrono::milliseconds{1}));
}

// ---------------------------------------------------------------------------
// Failure paths.
// ---------------------------------------------------------------------------

TEST_F(IORedirectUnixTest, ExecDoesNotCallFunctionWhenPipesCannotBeCreated)
{
    // With no free descriptor left, pipe() fails, so the session cannot start and the function must not
    // run. Descriptors 0-2 are already open, so the soft limit below leaves no free descriptor for the new
    // pipes.
    IORedirect redirect(RecordOutput(Recorder()));
    bool called = false;

    {
        const ScopedFdLimit limit(noFreeDescriptorLimit);
        redirect.Exec([&called]
        {
            called = true;
        });
    }

    EXPECT_FALSE(called);
    // The object is still usable after the failed session.
    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), 0);

    redirect.Exec([]
    {
        WriteStdoutBytes("after failure");
    });
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 13, outputTimeout));
    EXPECT_EQ(Recorder()->Stdout(), "after failure");
}

// ---------------------------------------------------------------------------
// Blocked stdin writes.
// ---------------------------------------------------------------------------

TEST_F(IORedirectUnixTest, ResetDoesNotWaitForStdinWriteBlockedByChild)
{
    IORedirect redirect(RecordOutput(Recorder()));
    // The child never reads its stdin, so the write below blocks once the pipe buffer is full.
    const ShellChild child = ExecShell(redirect, "exec sleep 600");

    const std::string input(largeInputSize, 'x');
    std::thread writer([&redirect, &input]
    {
        static_cast<void>(redirect.WriteStdin(AsBytes(input)));
    });
    // The write cannot be observed while it is blocked, so a short pause lets the writer fill the pipe.
    std::this_thread::sleep_for(writeBlockDelay);

    std::atomic<bool> resetDone{false};
    std::thread resetter([&redirect, &resetDone]
    {
        redirect.Reset();
        resetDone = true;
    });
    const bool finished = WaitUntil([&resetDone]
    {
        return resetDone.load();
    }, resetTimeout);
    EXPECT_TRUE(finished) << "Reset() is blocked by a stdin write that waits for the child";

    // Killing the child closes its stdin read end, so the blocked write fails and the threads can finish.
    child.Kill();
    writer.join();
    resetter.join();
}

} // unnamed namespace

#endif // defined(__APPLE__) || defined(__linux__)
