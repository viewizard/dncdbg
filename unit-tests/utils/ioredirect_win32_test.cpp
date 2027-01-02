// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// IORedirect behavior of the Windows implementation. The tests start child processes inside Exec(), so the
// child inherits the redirected standard handles the way the debugger uses them.
#ifdef _WIN32

#include "unit-tests/utils/ioredirect_test_util.h"
#include "utils/ioredirect.h"
#include <cwchar>
#include <stdexcept>
#include <vector>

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
using IORedirectTestUtil::WriteStdoutBytes;

// The test executable re-launches itself to create child processes with a known behavior. The mode is
// handled before main() (see childModeResult), so GoogleTest never runs inside a child process.
constexpr std::wstring_view childSwitch = L"--dncdbg-ioredirect-test-child=";
constexpr std::wstring_view stdoutMode = L"stdout";
constexpr std::wstring_view stderrMode = L"stderr";
constexpr std::wstring_view bothMode = L"both";
constexpr std::wstring_view catMode = L"cat";
constexpr std::wstring_view closeStdinMode = L"closestdin";
constexpr std::wstring_view closeStdoutMode = L"closestdout";
constexpr std::wstring_view sleepMode = L"sleep";
constexpr std::wstring_view exitMode = L"exit:";
constexpr std::wstring_view largeMode = L"large:";
constexpr std::wstring_view largeStderrMode = L"largestderr:";

// Chunk size used by the child process for reading and writing test data.
constexpr size_t ioBufferSize = 4096;
// Upper bound for the child process to exit or to be terminated, kept below the per-test watchdog budget
// (see gtest_main.cpp).
constexpr std::chrono::milliseconds childExitTimeout{5000};
constexpr DWORD processWaitTimeoutMs = static_cast<DWORD>(childExitTimeout.count());

// Writes the whole buffer to a handle. Used only in the child process.
void WriteAll(HANDLE handle, const char *pData, size_t size)
{
    size_t total = 0;
    while (total < size)
    {
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(size - total, ioBufferSize));
        if (WriteFile(handle, pData + total, chunk, &written, nullptr) == FALSE || written == 0)
        {
            ExitProcess(1);
        }
        total += written;
    }
}

// Copies the standard input to the standard output until EOF. Used only in the child process.
void CopyStdinToStdout()
{
    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    std::array<char, ioBufferSize> buffer{};
    for (;;)
    {
        DWORD read = 0;
        if (ReadFile(input, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) == FALSE)
        {
            return; // ERROR_BROKEN_PIPE: the parent closed the stdin pipe.
        }
        if (read == 0)
        {
            return;
        }
        WriteAll(output, buffer.data(), read);
    }
}

// Child mode, selected by the switch on the command line:
//   stdout        writes "hello" to stdout and exits with 0
//   stderr        writes "oops" to stderr and exits with 0
//   both          writes "out" to stdout and "err" to stderr and exits with 0
//   cat           copies stdin to stdout until EOF
//   closestdin    closes stdin, writes "ready" to stdout and runs until it is terminated
//   closestdout   closes stdout, writes "oops" to stderr and runs until it is terminated
//   sleep         runs until it is terminated
//   exit:<code>   exits with <code>
//   large:<count> writes <count> bytes of 'x' to stdout and exits with 0
//   largestderr:<count> writes <count> bytes of 'x' to stderr, then "done" to stdout, and exits with 0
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

    if (mode == stdoutMode)
    {
        WriteAll(GetStdHandle(STD_OUTPUT_HANDLE), "hello", 5);
        ExitProcess(0);
    }
    if (mode == stderrMode)
    {
        WriteAll(GetStdHandle(STD_ERROR_HANDLE), "oops", 4);
        ExitProcess(0);
    }
    if (mode == bothMode)
    {
        WriteAll(GetStdHandle(STD_OUTPUT_HANDLE), "out", 3);
        WriteAll(GetStdHandle(STD_ERROR_HANDLE), "err", 3);
        ExitProcess(0);
    }
    if (mode == catMode)
    {
        CopyStdinToStdout();
        ExitProcess(0);
    }
    if (mode == closeStdinMode)
    {
        // The parent must see the closed pipe: with another copy of the write end, its write would succeed and
        // the data would be lost.
        CloseHandle(GetStdHandle(STD_INPUT_HANDLE));
        WriteAll(GetStdHandle(STD_OUTPUT_HANDLE), "ready", 5);
        Sleep(INFINITE);
    }
    if (mode == closeStdoutMode)
    {
        // The parent must see the closed pipe: with another copy of the write end, its stdout read would not
        // report EOF.
        CloseHandle(GetStdHandle(STD_OUTPUT_HANDLE));
        WriteAll(GetStdHandle(STD_ERROR_HANDLE), "oops", 4);
        Sleep(INFINITE);
    }
    if (mode == sleepMode)
    {
        Sleep(INFINITE);
    }
    if (mode.substr(0, exitMode.size()) == exitMode)
    {
        const unsigned long exitCode = std::wcstoul(pModeArgument + exitMode.size(), nullptr, 10);
        ExitProcess(static_cast<UINT>(exitCode));
    }
    if (mode.substr(0, largeMode.size()) == largeMode)
    {
        const size_t count = static_cast<size_t>(std::wcstoull(pModeArgument + largeMode.size(), nullptr, 10));
        const std::vector<char> data(count, 'x');
        WriteAll(GetStdHandle(STD_OUTPUT_HANDLE), data.data(), data.size());
        ExitProcess(0);
    }
    if (mode.substr(0, largeStderrMode.size()) == largeStderrMode)
    {
        const size_t count = static_cast<size_t>(std::wcstoull(pModeArgument + largeStderrMode.size(), nullptr, 10));
        const std::vector<char> data(count, 'x');
        WriteAll(GetStdHandle(STD_ERROR_HANDLE), data.data(), data.size());
        WriteAll(GetStdHandle(STD_OUTPUT_HANDLE), "done", 4);
        ExitProcess(0);
    }

    // A mode that matches none of the handlers above would let the child process run GoogleTest, and with it the
    // tests that start child processes, so the mode is reported and the child exits with an error instead.
    constexpr std::string_view unknownModeMessage = "unknown child mode\n";
    WriteAll(GetStdHandle(STD_ERROR_HANDLE), unknownModeMessage.data(), unknownModeMessage.size());
    ExitProcess(1);
    return 0; // Unreachable: ExitProcess() does not return.
}

[[maybe_unused]] const int childModeResult = RunChildModeIfRequested();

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

// A child process of the test executable. It is created inside IORedirect::Exec(), so it inherits the
// current standard handles (the redirection pipes). The process handle is closed on destruction; a child
// that is still running is terminated first.
class ChildProcess
{
  public:

    explicit ChildProcess(std::wstring_view mode)
    {
        std::wstring commandLine =
            L"\"" + GetCurrentExecutablePath() + L"\" " + std::wstring(childSwitch) + std::wstring(mode);

        // The standard handles are passed explicitly, so the child gets exactly the redirected streams.
        STARTUPINFOW startupInfo{};
        startupInfo.cb = sizeof(startupInfo);
        startupInfo.dwFlags = STARTF_USESTDHANDLES;
        startupInfo.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        startupInfo.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        startupInfo.hStdError = GetStdHandle(STD_ERROR_HANDLE);

        if (CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                           &startupInfo, &m_processInfo) == FALSE)
        {
            throw std::runtime_error("CreateProcessW failed, error=" + std::to_string(GetLastError()));
        }
        // The primary thread handle is not needed: the child runs as soon as it is created.
        CloseHandle(m_processInfo.hThread);
        m_processInfo.hThread = nullptr;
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
    }

    // Waits until the child has exited and returns its exit code. Returns false on timeout or when
    // GetExitCodeProcess() fails.
    [[nodiscard]] bool WaitForExit(DWORD &exitCode, std::chrono::milliseconds timeout) const
    {
        const DWORD timeoutMs = static_cast<DWORD>(timeout.count());
        if (WaitForSingleObject(m_processInfo.hProcess, timeoutMs) != WAIT_OBJECT_0)
        {
            return false;
        }
        return GetExitCodeProcess(m_processInfo.hProcess, &exitCode) != FALSE;
    }

  private:

    PROCESS_INFORMATION m_processInfo{};
};

// Starts a child in `mode` as part of a new redirection session.
std::unique_ptr<ChildProcess> ExecChild(IORedirect &redirect, std::wstring_view mode)
{
    std::unique_ptr<ChildProcess> child;
    redirect.Exec([&child, mode] { child = std::make_unique<ChildProcess>(mode); });
    if (child == nullptr)
    {
        // Exec() returns without calling the function when the session cannot be started, so the test must
        // not continue with a child process that does not exist.
        throw std::runtime_error("IORedirect::Exec() did not start the child process");
    }
    return child;
}

// Counts the handles opened by this process. The tests use it to compare the handle count of a redirection
// session with the count before the session, so the handles that the test executable has opened for its own
// needs do not affect the result.
DWORD CountProcessHandles()
{
    DWORD count = 0;
    if (GetProcessHandleCount(GetCurrentProcess(), &count) == FALSE)
    {
        ADD_FAILURE() << "GetProcessHandleCount failed, error=" << GetLastError();
    }
    return count;
}

class IORedirectWin32Test : public IORedirectTestUtil::IORedirectRecorderTest
{
};

// ---------------------------------------------------------------------------
// Child process output.
// ---------------------------------------------------------------------------

TEST_F(IORedirectWin32Test, ChildStdoutIsDeliveredToStdoutCallback)
{
    IORedirect redirect(RecordOutput(Recorder()));
    const auto child = ExecChild(redirect, stdoutMode);

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 5, outputTimeout));
    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, childExitTimeout));
    EXPECT_EQ(exitCode, 0U);
    EXPECT_EQ(Recorder()->Stdout(), "hello");
    EXPECT_TRUE(Recorder()->Stderr().empty());
}

TEST_F(IORedirectWin32Test, ChildStderrIsDeliveredToStderrCallback)
{
    IORedirect redirect(RecordOutput(Recorder()));
    const auto child = ExecChild(redirect, stderrMode);

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stderr, 4, outputTimeout));
    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, childExitTimeout));
    EXPECT_EQ(exitCode, 0U);
    EXPECT_EQ(Recorder()->Stderr(), "oops");
    EXPECT_TRUE(Recorder()->Stdout().empty());
}

TEST_F(IORedirectWin32Test, ChildStdoutAndStderrAreKeptSeparate)
{
    IORedirect redirect(RecordOutput(Recorder()));
    const auto child = ExecChild(redirect, bothMode);

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 3, outputTimeout));
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stderr, 3, outputTimeout));
    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, childExitTimeout));
    EXPECT_EQ(exitCode, 0U);
    EXPECT_EQ(Recorder()->Stdout(), "out");
    EXPECT_EQ(Recorder()->Stderr(), "err");
}

TEST_F(IORedirectWin32Test, ClosedChildStdoutDoesNotStopStderrDelivery)
{
    IORedirect redirect(RecordOutput(Recorder()));
    // The child closes its stdout before it writes to stderr, so the stdout worker reaches EOF while the child
    // process is still running. The stderr worker must keep delivering data on its own.
    const auto child = ExecChild(redirect, closeStdoutMode);

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stderr, 4, outputTimeout));
    // The child is still running, so the output arrived after the stdout worker had already finished.
    DWORD exitCode = 0;
    EXPECT_FALSE(child->WaitForExit(exitCode, std::chrono::milliseconds{1}));
    EXPECT_EQ(Recorder()->Stderr(), "oops");
    EXPECT_TRUE(Recorder()->Stdout().empty());
}

TEST_F(IORedirectWin32Test, ChildExitCodeIsReturned)
{
    IORedirect redirect(RecordOutput(Recorder()));
    const auto child = ExecChild(redirect, std::wstring(exitMode) + L"42");

    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, childExitTimeout));
    EXPECT_EQ(exitCode, 42U);
}

TEST_F(IORedirectWin32Test, ExecAfterChildExitStartsFreshSession)
{
    IORedirect redirect(RecordOutput(Recorder()));
    const auto child = ExecChild(redirect, stdoutMode);
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 5, outputTimeout));
    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, childExitTimeout));
    EXPECT_EQ(exitCode, 0U);

    // The workers have finished at EOF, so the next session must stop the finished one and start its own.
    redirect.Exec([] { WriteStdoutBytes("second"); });
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 11, outputTimeout));
    EXPECT_EQ(Recorder()->Stdout(), "hellosecond");
}

TEST_F(IORedirectWin32Test, LargeOutputIsDeliveredInChunksWithoutLoss)
{
    IORedirect redirect(RecordOutput(Recorder()));
    const auto child = ExecChild(redirect, std::wstring(largeMode) + std::to_wstring(largeOutputSize));

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, largeOutputSize, outputTimeout));
    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, childExitTimeout));
    EXPECT_EQ(exitCode, 0U);

    const std::string output = Recorder()->Stdout();
    EXPECT_EQ(output.size(), largeOutputSize);
    EXPECT_TRUE(std::all_of(output.cbegin(), output.cend(), [](char c) { return c == 'x'; }));
    // The data does not fit into one read, so it must arrive in several chunks, none larger than the buffer.
    EXPECT_GT(Recorder()->CallbackCount(), 1U);
    EXPECT_LE(Recorder()->MaxChunkSize(), maxReadChunkSize);
}

TEST_F(IORedirectWin32Test, BothStreamsAreDrainedConcurrently)
{
    IORedirect redirect(RecordOutput(Recorder()));
    // The child fills its stderr pipe first and writes to stdout only after that. It blocks on the full stderr
    // pipe, so the stdout output arrives only if both streams are read at the same time.
    const auto child = ExecChild(redirect, std::wstring(largeStderrMode) + std::to_wstring(largeOutputSize));

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 4, outputTimeout));
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stderr, largeOutputSize, outputTimeout));
    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, childExitTimeout));
    EXPECT_EQ(exitCode, 0U);
    EXPECT_EQ(Recorder()->Stdout(), "done");
    EXPECT_EQ(Recorder()->Stderr().size(), largeOutputSize);
}

// ---------------------------------------------------------------------------
// Child process input.
// ---------------------------------------------------------------------------

TEST_F(IORedirectWin32Test, WriteStdinIsReadByChildAndCloseStdinSignalsEof)
{
    IORedirect redirect(RecordOutput(Recorder()));
    const auto child = ExecChild(redirect, catMode);

    const std::string input = "line one\nline two\n";
    EXPECT_EQ(redirect.WriteStdin(AsBytes(input)), static_cast<int>(input.size()));
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, input.size(), outputTimeout));
    redirect.CloseStdin();

    // The cat-style child exits only after it reads EOF on stdin.
    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, childExitTimeout));
    EXPECT_EQ(exitCode, 0U);
    EXPECT_EQ(Recorder()->Stdout(), input);
}

TEST_F(IORedirectWin32Test, LargeStdinIsEchoedWithoutDeadlock)
{
    IORedirect redirect(RecordOutput(Recorder()));
    const auto child = ExecChild(redirect, catMode);

    // The input is larger than the pipe buffer, so WriteStdin() blocks until the child reads the data. The
    // echoed output must be drained concurrently, otherwise both sides would wait forever.
    const std::string input = MakePatternText(largeInputSize);

    EXPECT_EQ(redirect.WriteStdin(AsBytes(input)), static_cast<int>(input.size()));
    redirect.CloseStdin();

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, input.size(), outputTimeout));
    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, childExitTimeout));
    EXPECT_EQ(exitCode, 0U);
    EXPECT_TRUE(Recorder()->Stdout() == input) << "echoed data differs from the data written to stdin";
}

TEST_F(IORedirectWin32Test, ResetSignalsEofToChildStdin)
{
    IORedirect redirect(RecordOutput(Recorder()));
    const auto child = ExecChild(redirect, catMode);

    redirect.Reset();

    // The cat-style child exits only after it reads EOF on stdin, so this checks that Reset() closed the
    // debugger-side write end of the stdin pipe and that the end did not leak into the child process.
    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, childExitTimeout));
    EXPECT_EQ(exitCode, 0U);
    EXPECT_TRUE(Recorder()->Stdout().empty());
}

TEST_F(IORedirectWin32Test, ChildClosingStdinMakesWriteFail)
{
    IORedirect redirect(RecordOutput(Recorder()));
    // The child closes its stdin and keeps running, so no process reads the pipe any more. The child process must
    // hold no other copy of the read end: with one, the write below would succeed and the data would be lost.
    const auto child = ExecChild(redirect, closeStdinMode);
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 5, outputTimeout));

    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), -1);
}

TEST_F(IORedirectWin32Test, WriteStdinAfterChildExitReturnsError)
{
    IORedirect redirect(RecordOutput(Recorder()));
    const auto child = ExecChild(redirect, std::wstring(exitMode) + L"0");

    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, childExitTimeout));

    // The read end is gone, so the write fails and WriteStdin() returns -1.
    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), -1);
}

// ---------------------------------------------------------------------------
// Handle ownership.
// ---------------------------------------------------------------------------

TEST_F(IORedirectWin32Test, SessionsDoNotLeakHandles)
{
    const DWORD baseline = CountProcessHandles();

    {
        IORedirect redirect(RecordOutput(Recorder()));
        redirect.Exec([] { WriteStdoutBytes("first"); });
        ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 5, outputTimeout));
        redirect.Reset();

        // The session is over, so no handle of it may stay open.
        EXPECT_EQ(CountProcessHandles(), baseline) << "Reset() left handles open";

        redirect.Exec([] { WriteStdoutBytes("second"); });
        ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 11, outputTimeout));
    }

    EXPECT_EQ(CountProcessHandles(), baseline) << "the destructor left handles open";
}

// ---------------------------------------------------------------------------
// Reset() and standard handle restoration.
// ---------------------------------------------------------------------------

TEST_F(IORedirectWin32Test, ResetDoesNotWaitForChildHoldingPipesOpen)
{
    IORedirect redirect(RecordOutput(Recorder()));
    // The child keeps running with its stdout/stderr open, so the overlapped reads stay pending.
    // Reset() must cancel them and return promptly.
    const auto child = ExecChild(redirect, sleepMode);

    const auto elapsed = ElapsedTime([&redirect] { redirect.Reset(); });

    EXPECT_LT(elapsed, resetTimeout);
}

TEST_F(IORedirectWin32Test, ExecReplacesSessionWhoseChildHoldsPipesOpen)
{
    IORedirect redirect(RecordOutput(Recorder()));
    const auto blocked = ExecChild(redirect, sleepMode);

    // The second Exec() must finish the first session without waiting for the blocked child.
    const auto elapsed = ElapsedTime([&redirect] { redirect.Exec([] { WriteStdoutBytes("next"); }); });
    EXPECT_LT(elapsed, resetTimeout);

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 4, outputTimeout));
    EXPECT_EQ(Recorder()->Stdout(), "next");
}

TEST_F(IORedirectWin32Test, DestructorDoesNotWaitForChildHoldingPipesOpen)
{
    // The child outlives the IORedirect object. The ChildProcess wrapper terminates and closes the child
    // when it is destroyed at the end of the test.
    std::unique_ptr<ChildProcess> child;
    {
        IORedirect redirect(RecordOutput(Recorder()));
        child = ExecChild(redirect, sleepMode);
    }

    // Reaching this point means the destructor returned: nothing waits for the child.
    DWORD exitCode = 0;
    EXPECT_FALSE(child->WaitForExit(exitCode, std::chrono::milliseconds{1}));
}

TEST_F(IORedirectWin32Test, ExecRestoresStandardHandlesAfterChild)
{
    const StdStreamIdentity before = GetStdStreamIdentity();
    IORedirect redirect(RecordOutput(Recorder()));
    const auto child = ExecChild(redirect, stdoutMode);

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 5, outputTimeout));
    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, childExitTimeout));

    EXPECT_EQ(GetStdStreamIdentity(), before);
}

} // unnamed namespace

#endif // _WIN32
