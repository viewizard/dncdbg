// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// IORedirect behavior of the POSIX implementation (macOS and Linux). The tests start real child processes
// (/bin/sh) inside Exec(), so the pipes are checked the way the debugger uses them.
#if defined(__APPLE__) || defined(__linux__)

#include "unit-tests/utils/ioredirect_test_util.h"
#include "utils/ioredirect.h"
#include <cerrno>
#include <csignal> // NOLINT(misc-include-cleaner)
#include <dirent.h>
#include <iterator>
#include <stdexcept>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <system_error>

namespace
{

using DNCDbg::IORedirect;
using IORedirectTestUtil::AsBytes;
using IORedirectTestUtil::ElapsedTime;
using IORedirectTestUtil::GetStdStreamIdentity;
using IORedirectTestUtil::largeInputSize;
using IORedirectTestUtil::largeOutputSize;
using IORedirectTestUtil::MakePatternText;
using IORedirectTestUtil::maxReadChunkSize;
using IORedirectTestUtil::outputTimeout;
using IORedirectTestUtil::RecordOutput;
using IORedirectTestUtil::resetTimeout;
using IORedirectTestUtil::StdStreamIdentity;
using IORedirectTestUtil::StreamType;
using IORedirectTestUtil::WaitUntil;
using IORedirectTestUtil::WriteStdoutBytes;

// Upper bound for the child process to exit, kept below the per-test watchdog budget (see gtest_main.cpp).
constexpr std::chrono::milliseconds childExitTimeout{5000};
// Exit code reported by the child process when execv() fails.
constexpr int execFailureExitCode = 127;
// Soft limit of open file descriptors that leaves no free descriptor for a new pipe (descriptors 0-2 are
// already open).
constexpr rlim_t noFreeDescriptorLimit = 3;
// Directory that lists the open file descriptors of this process (a symlink to /proc/self/fd on Linux).
constexpr const char *pDescriptorDirectory = "/dev/fd";
// Time that lets a writer fill the stdin pipe and block on the rest of the input while the child process
// does not read.
constexpr std::chrono::milliseconds writeBlockDelay{200};

// Starts `/bin/sh -c <script>`. Must be called from the function passed to IORedirect::Exec(), where the
// standard streams refer to the pipes, so the child inherits them. The argument strings are copied into
// writable buffers before fork(), because execv() takes mutable strings and only async-signal-safe calls are
// allowed in the child.
pid_t StartShell(std::string_view script)
{
    std::string shellPath = "/bin/sh";
    std::string commandSwitch = "-c";
    std::string scriptArgument(script);
    std::array<char *, 4> argv{shellPath.data(), commandSwitch.data(), scriptArgument.data(), nullptr};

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
            ::kill(m_pid, SIGKILL);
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
            ::kill(m_pid, SIGKILL);
        }
    }

    // Waits until the child has exited and stores its wait status. Returns false on timeout, when waitpid()
    // fails or when the child has already been reaped.
    [[nodiscard]] bool WaitForExit(int &status, std::chrono::milliseconds timeout)
    {
        if (m_pid == -1)
        {
            // The child has already been reaped: waitpid(-1) would wait for any child process.
            return false;
        }

        pid_t result = 0;
        const bool exited = WaitUntil([this, &status, &result]
        {
            do
            {
                result = ::waitpid(m_pid, &status, WNOHANG);
            }
            while (result == -1 && errno == EINTR);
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
    redirect.Exec([&pid, script] { pid = StartShell(script); });
    if (pid == -1)
    {
        // Exec() returns without calling the function when the session cannot be started, so the test
        // must not continue with a child process that does not exist.
        throw std::runtime_error("IORedirect::Exec() did not start the child process");
    }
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
        ::setrlimit(RLIMIT_NOFILE, &m_saved);
    }

    ScopedFdLimit(const ScopedFdLimit &) = delete;
    ScopedFdLimit &operator=(const ScopedFdLimit &) = delete;
    ScopedFdLimit(ScopedFdLimit &&) = delete;
    ScopedFdLimit &operator=(ScopedFdLimit &&) = delete;

  private:

    rlimit m_saved{};
};

// Returns whether the standard descriptors are open. A closed standard descriptor is a free descriptor, so the
// test that lowers the descriptor limit relies on this.
bool AreStandardDescriptorsOpen()
{
    const std::array<int, 3> fds{STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO};
    for (const int fd : fds)
    {
        struct stat info{};
        if (::fstat(fd, &info) != 0)
        {
            return false;
        }
    }
    return true;
}

// Counts the open file descriptors of this process. The tests use it to compare the count of a redirection
// session with the count before the session, so the descriptors that the test executable has opened for its
// own needs do not affect the result.
size_t CountOpenDescriptors()
{
    DIR *pDir = ::opendir(pDescriptorDirectory);
    if (pDir == nullptr)
    {
        throw std::system_error(errno, std::system_category(), "opendir() failed");
    }

    size_t count = 0;
    for (;;)
    {
        const dirent *pEntry = ::readdir(pDir);
        if (pEntry == nullptr)
        {
            break;
        }
        // std::data() reads the fixed-size POSIX d_name array without decaying it to a pointer.
        const std::string_view name(std::data(pEntry->d_name));
        if (name != "." && name != "..")
        {
            ++count;
        }
    }

    ::closedir(pDir);
    return count;
}

class IORedirectUnixTest : public IORedirectTestUtil::IORedirectRecorderTest
{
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

TEST_F(IORedirectUnixTest, ClosedChildStdoutDoesNotStopStderrDelivery)
{
    IORedirect redirect(RecordOutput(Recorder()));
    // The child closes its stdout before it writes to stderr, so the stdout worker reaches EOF while the child
    // process is still running. The stderr worker must keep delivering data on its own.
    ShellChild child = ExecShell(redirect, "exec 1>&-; printf oops 1>&2; exec sleep 600");

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stderr, 4, outputTimeout));
    // The child is still running, so the output arrived after the stdout worker had already finished.
    int status = 0;
    EXPECT_FALSE(child.WaitForExit(status, std::chrono::milliseconds{1}));
    EXPECT_EQ(Recorder()->Stderr(), "oops");
    EXPECT_TRUE(Recorder()->Stdout().empty());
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

TEST_F(IORedirectUnixTest, ChildInheritsOnlyStandardStreams)
{
    IORedirect redirect(RecordOutput(Recorder()));
    // The debugger-side pipe ends and the wakeup self-pipe belong to the debugger: the child process must not
    // inherit them. The script prints one 'x' for every open descriptor above the standard ones and "checked" at
    // the end, so the expected output is exactly "checked".
    constexpr std::string_view script = "fd=3; while [ $fd -lt 32 ]; do "
                                        "if [ -e /dev/fd/$fd ]; then printf x; fi; "
                                        "fd=$((fd+1)); done; printf checked";
    ShellChild child = ExecShell(redirect, script);

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 7, outputTimeout));
    int status = 0;
    ASSERT_TRUE(child.WaitForExit(status, childExitTimeout));
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
    EXPECT_EQ(Recorder()->Stdout(), "checked") << "each 'x' stands for a descriptor the child process inherited";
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

TEST_F(IORedirectUnixTest, ResetSignalsEofToChildStdin)
{
    IORedirect redirect(RecordOutput(Recorder()));
    ShellChild child = ExecShell(redirect, "exec cat");

    redirect.Reset();

    // cat exits only after it reads EOF on stdin, so this checks that Reset() closed the debugger-side write
    // end of the stdin pipe and that the end did not leak into the child process.
    int status = 0;
    ASSERT_TRUE(child.WaitForExit(status, childExitTimeout));
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
    EXPECT_TRUE(Recorder()->Stdout().empty());
}

TEST_F(IORedirectUnixTest, ChildClosingStdinMakesWriteFail)
{
    IORedirect redirect(RecordOutput(Recorder()));
    // The child closes its stdin and keeps running, so no process reads the pipe any more. The child process must
    // hold no other copy of the read end: with one, the write below would succeed and the data would be lost.
    const ShellChild child = ExecShell(redirect, "exec 0<&-; printf ready; exec sleep 600");
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 5, outputTimeout));

    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), -1);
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
    EXPECT_TRUE(std::all_of(output.cbegin(), output.cend(), [](char c) { return c == 'x'; }));
    // The data does not fit into one read, so it must arrive in several chunks, none larger than the buffer.
    EXPECT_GT(Recorder()->CallbackCount(), 1U);
    EXPECT_LE(Recorder()->MaxChunkSize(), maxReadChunkSize);
}

TEST_F(IORedirectUnixTest, BothStreamsAreDrainedConcurrently)
{
    IORedirect redirect(RecordOutput(Recorder()));
    // The child fills its stderr pipe first and writes to stdout only after that. It blocks on the full stderr
    // pipe, so the stdout output arrives only if both streams are read at the same time.
    const std::string script =
        "head -c " + std::to_string(largeOutputSize) + " /dev/zero | tr '\\0' x 1>&2; printf done";
    ShellChild child = ExecShell(redirect, script);

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 4, outputTimeout));
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stderr, largeOutputSize, outputTimeout));
    int status = 0;
    ASSERT_TRUE(child.WaitForExit(status, childExitTimeout));
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
    EXPECT_EQ(Recorder()->Stdout(), "done");
    EXPECT_EQ(Recorder()->Stderr().size(), largeOutputSize);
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
    const auto elapsed = ElapsedTime([&redirect] { redirect.Reset(); });
    EXPECT_LT(elapsed, resetTimeout);
}

TEST_F(IORedirectUnixTest, ExecAfterChildExitStartsFreshSession)
{
    IORedirect redirect(RecordOutput(Recorder()));
    ShellChild child = ExecShell(redirect, "printf first");
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 5, outputTimeout));
    int status = 0;
    ASSERT_TRUE(child.WaitForExit(status, childExitTimeout));
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);

    // The workers have finished at EOF, so the next session must stop the finished one and start its own.
    redirect.Exec([] { WriteStdoutBytes("second"); });
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 11, outputTimeout));
    EXPECT_EQ(Recorder()->Stdout(), "firstsecond");
}

TEST_F(IORedirectUnixTest, ResetInterruptsBusyWorkerThreads)
{
    IORedirect redirect(RecordOutput(Recorder()));
    // The child writes continuously, so the worker threads deliver data continuously as well: Reset()
    // interrupts a session that is in the middle of its work instead of one that is idle.
    const ShellChild child = ExecShell(redirect, "exec yes");
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 4096, outputTimeout));

    const auto elapsed = ElapsedTime([&redirect] { redirect.Reset(); });

    EXPECT_LT(elapsed, resetTimeout);
    // The workers have stopped, so the amount of the busy output delivered above is final now.
    const size_t busySize = Recorder()->Stdout().size();
    // The session is over, so the object can start a new one.
    constexpr std::string_view nextOutput = "after busy session";
    redirect.Exec([nextOutput] { WriteStdoutBytes(nextOutput); });
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, busySize + nextOutput.size(), outputTimeout));
    EXPECT_EQ(Recorder()->Stdout().substr(busySize), nextOutput);
}

TEST_F(IORedirectUnixTest, ResetDoesNotWaitForChildHoldingPipesOpen)
{
    IORedirect redirect(RecordOutput(Recorder()));
    // The child keeps running with its stdout/stderr open, so the workers would wait forever for data
    // without the wakeup. Reset() must still return promptly.
    const ShellChild child = ExecShell(redirect, "exec sleep 600");

    const auto elapsed = ElapsedTime([&redirect] { redirect.Reset(); });

    EXPECT_LT(elapsed, resetTimeout);
}

TEST_F(IORedirectUnixTest, ExecReplacesSessionWhoseChildHoldsPipesOpen)
{
    IORedirect redirect(RecordOutput(Recorder()));
    const ShellChild blocked = ExecShell(redirect, "exec sleep 600");

    // The second Exec() must finish the first session without waiting for the blocked child.
    const auto elapsed = ElapsedTime([&redirect] { redirect.Exec([] { WriteStdoutBytes("next"); }); });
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
        redirect.Exec([&pid] { pid = StartShell("exec sleep 600"); });
    }
    ASSERT_NE(pid, -1) << "IORedirect::Exec() did not call the function";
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
    // With no free descriptor left, pipe() fails, so the session cannot start and the function must not run.
    if (!AreStandardDescriptorsOpen())
    {
        GTEST_SKIP() << "A closed standard descriptor leaves a free descriptor below the limit used here";
    }

    const size_t baseline = CountOpenDescriptors();
    const StdStreamIdentity before = GetStdStreamIdentity();
    IORedirect redirect(RecordOutput(Recorder()));
    bool called = false;

    {
        const ScopedFdLimit limit(noFreeDescriptorLimit);
        redirect.Exec([&called] { called = true; });
    }

    EXPECT_FALSE(called);
    // The failed session must not leak the descriptors it managed to create, redirect the standard streams or
    // leave the object unusable.
    EXPECT_EQ(CountOpenDescriptors(), baseline) << "the failed session left descriptors open";
    EXPECT_EQ(GetStdStreamIdentity(), before);
    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), 0);

    redirect.Exec([] { WriteStdoutBytes("after failure"); });
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 13, outputTimeout));
    EXPECT_EQ(Recorder()->Stdout(), "after failure");
}

// ---------------------------------------------------------------------------
// Descriptor ownership.
// ---------------------------------------------------------------------------

TEST_F(IORedirectUnixTest, SessionsDoNotLeakDescriptors)
{
    const size_t baseline = CountOpenDescriptors();
    // The standard streams are open, so the count is not zero and the test cannot pass by reading nothing.
    ASSERT_GT(baseline, 0U);

    {
        IORedirect redirect(RecordOutput(Recorder()));
        redirect.Exec([] { WriteStdoutBytes("first"); });
        ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 5, outputTimeout));
        redirect.Reset();

        // The session is over, so no descriptor of it may stay open.
        EXPECT_EQ(CountOpenDescriptors(), baseline) << "Reset() left descriptors open";

        redirect.Exec([] { WriteStdoutBytes("second"); });
        ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 11, outputTimeout));
    }

    EXPECT_EQ(CountOpenDescriptors(), baseline) << "the destructor left descriptors open";
}

TEST_F(IORedirectUnixTest, ResetReleasesDescriptorsWhileChildRuns)
{
    const size_t baseline = CountOpenDescriptors();
    IORedirect redirect(RecordOutput(Recorder()));
    // The child process owns its own copies of the child-side pipe ends, so the debugger-side descriptors
    // must be released by Reset() even though the child is still running.
    const ShellChild child = ExecShell(redirect, "exec sleep 600");

    redirect.Reset();

    EXPECT_EQ(CountOpenDescriptors(), baseline) << "Reset() left descriptors open while the child runs";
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
    std::atomic<bool> writerStarted{false};
    std::atomic<bool> writerDone{false};
    int writeResult = 0;
    std::thread writer([&redirect, &input, &writeResult, &writerStarted, &writerDone]
    {
        writerStarted = true;
        writeResult = redirect.WriteStdin(AsBytes(input));
        writerDone = true;
    });

    // Wait until the writer thread runs, so the delay below measures a blocked write and not a thread start.
    EXPECT_TRUE(WaitUntil([&writerStarted] { return writerStarted.load(); }, outputTimeout))
        << "the writer thread did not start";
    // The input does not fit into the pipe buffer, so the write must wait until the child reads the data.
    EXPECT_FALSE(WaitUntil([&writerDone] { return writerDone.load(); }, writeBlockDelay))
        << "WriteStdin() must block while the child process does not read its stdin";

    std::atomic<bool> resetDone{false};
    std::thread resetter([&redirect, &resetDone]
    {
        redirect.Reset();
        resetDone = true;
    });
    const bool finished = WaitUntil([&resetDone] { return resetDone.load(); }, resetTimeout);
    EXPECT_TRUE(finished) << "Reset() is blocked by a stdin write that waits for the child";

    // Release the stdin read end of the child, so the threads finish even if the write is still blocked.
    child.Kill();
    writer.join();
    resetter.join();

    // The child never drained the pipe, so the write cannot report a partial success: it fails (-1) when
    // the blocked wait is interrupted, or returns 0 when the session was released before the write started.
    EXPECT_LE(writeResult, 0);
}

} // unnamed namespace

#endif // defined(__APPLE__) || defined(__linux__)
