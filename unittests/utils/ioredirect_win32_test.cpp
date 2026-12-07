// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// IORedirect behavior of the Windows implementation. The tests start child processes inside Exec(), so the
// child inherits the redirected standard handles the way the debugger uses them.
#ifdef _WIN32

#include "utils/ioredirect.h"
#include "ioredirect_test_util.h"
#include <gtest/gtest.h>
#include <windows.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <cwchar>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{

using dncdbg::IORedirect;
using ioredirect_test::AsBytes;
using ioredirect_test::GetStdStreamIdentity;
using ioredirect_test::kOutputTimeout;
using ioredirect_test::kResetTimeout;
using ioredirect_test::OutputRecorder;
using ioredirect_test::RecordOutput;
using ioredirect_test::StdStreamIdentity;
using ioredirect_test::StreamType;

// The test executable re-launches itself to create child processes with a known behavior. The mode is
// handled before main() (see kChildModeInitialized), so GoogleTest never runs inside a child process.
constexpr std::wstring_view kChildSwitch = L"--dncdbg-ioredirect-test-child=";
constexpr std::wstring_view kStdoutMode = L"stdout";
constexpr std::wstring_view kStderrMode = L"stderr";
constexpr std::wstring_view kCatMode = L"cat";
constexpr std::wstring_view kSleepMode = L"sleep";
constexpr std::wstring_view kExitMode = L"exit:";
constexpr std::wstring_view kLargeMode = L"large:";

constexpr DWORD kProcessWaitTimeoutMs = 10000;
constexpr std::chrono::milliseconds kChildExitTimeout{10000};
// Must match the size of the worker read buffer in IORedirect (readBufferSize).
constexpr std::size_t kMaxReadChunkSize = 16384;

// Writes the whole buffer to a handle. Used only in the child process.
void WriteAll(HANDLE handle, const char *data, std::size_t size)
{
    std::size_t total = 0;
    while (total < size)
    {
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - total, 4096));
        if (WriteFile(handle, data + total, chunk, &written, nullptr) == FALSE || written == 0)
        {
            ExitProcess(1);
        }
        total += written;
    }
}

// Copies the standard input to the standard output until EOF. Used only in the child process.
void CopyStdinToStdout()
{
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    std::array<char, 4096> buffer{};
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
//   cat           copies stdin to stdout until EOF
//   sleep         runs until it is terminated
//   exit:<code>   exits with <code>
//   large:<count> writes <count> bytes of 'x' to stdout and exits with 0
// Runs during static initialization, which is before main() and before GoogleTest starts.
int RunChildModeIfRequested()
{
    const std::wstring_view commandLine(GetCommandLineW());
    const std::size_t switchPos = commandLine.find(kChildSwitch);
    if (switchPos == std::wstring_view::npos)
    {
        return 0;
    }

    // The child mode is the last argument, so the command line is null-terminated right after it.
    const std::wstring_view mode = commandLine.substr(switchPos + kChildSwitch.size());
    const wchar_t *modeArgument = commandLine.data() + switchPos + kChildSwitch.size();

    if (mode == kStdoutMode)
    {
        WriteAll(GetStdHandle(STD_OUTPUT_HANDLE), "hello", 5);
        ExitProcess(0);
    }
    if (mode == kStderrMode)
    {
        WriteAll(GetStdHandle(STD_ERROR_HANDLE), "oops", 4);
        ExitProcess(0);
    }
    if (mode == kCatMode)
    {
        CopyStdinToStdout();
        ExitProcess(0);
    }
    if (mode == kSleepMode)
    {
        Sleep(INFINITE);
    }
    if (mode.substr(0, kExitMode.size()) == kExitMode)
    {
        const unsigned long exitCode = std::wcstoul(modeArgument + kExitMode.size(), nullptr, 10);
        ExitProcess(static_cast<UINT>(exitCode));
    }
    if (mode.substr(0, kLargeMode.size()) == kLargeMode)
    {
        const std::size_t count = static_cast<std::size_t>(std::wcstoull(modeArgument + kLargeMode.size(), nullptr, 10));
        const std::vector<char> data(count, 'x');
        WriteAll(GetStdHandle(STD_OUTPUT_HANDLE), data.data(), data.size());
        ExitProcess(0);
    }

    return 0;
}

[[maybe_unused]] const int kChildModeInitialized = RunChildModeIfRequested();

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
// current standard handles (the redirection pipes). The handles are closed on destruction; a child that is
// still running is terminated first.
class ChildProcess
{
  public:

    explicit ChildProcess(const std::wstring &mode)
    {
        std::wstring commandLine = L"\"" + GetCurrentExecutablePath() + L"\" " + std::wstring(kChildSwitch) + mode;

        // The standard handles are passed explicitly, so the child gets exactly the redirected streams.
        STARTUPINFOW startupInfo{};
        startupInfo.cb = sizeof(startupInfo);
        startupInfo.dwFlags = STARTF_USESTDHANDLES;
        startupInfo.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        startupInfo.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        startupInfo.hStdError = GetStdHandle(STD_ERROR_HANDLE);

        if (CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                           &startupInfo, &processInfo_) == FALSE)
        {
            throw std::runtime_error("CreateProcessW failed, error=" + std::to_string(GetLastError()));
        }
        // The primary thread is not needed: the child runs as soon as it is created.
        CloseHandle(processInfo_.hThread);
        processInfo_.hThread = nullptr;
    }

    ChildProcess(const ChildProcess &) = delete;
    ChildProcess &operator=(const ChildProcess &) = delete;
    ChildProcess(ChildProcess &&) = delete;
    ChildProcess &operator=(ChildProcess &&) = delete;

    ~ChildProcess()
    {
        if (processInfo_.hProcess != nullptr)
        {
            // Does nothing if the process has already exited.
            TerminateProcess(processInfo_.hProcess, 0);
            WaitForSingleObject(processInfo_.hProcess, kProcessWaitTimeoutMs);
            CloseHandle(processInfo_.hProcess);
        }
    }

    // Waits until the child has exited and returns its exit code. Returns false on timeout.
    bool WaitForExit(DWORD &exitCode, std::chrono::milliseconds timeout) const
    {
        const DWORD timeoutMs = static_cast<DWORD>(timeout.count());
        if (WaitForSingleObject(processInfo_.hProcess, timeoutMs) != WAIT_OBJECT_0)
        {
            return false;
        }
        return GetExitCodeProcess(processInfo_.hProcess, &exitCode) != FALSE;
    }

  private:

    PROCESS_INFORMATION processInfo_{};
};

// Starts a child in `mode` as part of a new redirection session.
std::unique_ptr<ChildProcess> ExecChild(IORedirect &redirect, const std::wstring &mode)
{
    std::unique_ptr<ChildProcess> child;
    redirect.Exec([&child, &mode] { child = std::make_unique<ChildProcess>(mode); });
    return child;
}

class IORedirectWin32Test : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        recorder_ = std::make_shared<OutputRecorder>();
    }

    std::shared_ptr<OutputRecorder> recorder_;
};

// ---------------------------------------------------------------------------
// Child process output.
// ---------------------------------------------------------------------------

TEST_F(IORedirectWin32Test, ChildStdoutIsDeliveredToStdoutCallback)
{
    IORedirect redirect(RecordOutput(recorder_));
    const auto child = ExecChild(redirect, std::wstring(L"stdout"));

    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stdout, 5, kOutputTimeout));
    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, kChildExitTimeout));
    EXPECT_EQ(exitCode, 0U);
    EXPECT_EQ(recorder_->Stdout(), "hello");
    EXPECT_TRUE(recorder_->Stderr().empty());
}

TEST_F(IORedirectWin32Test, ChildStderrIsDeliveredToStderrCallback)
{
    IORedirect redirect(RecordOutput(recorder_));
    const auto child = ExecChild(redirect, std::wstring(L"stderr"));

    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stderr, 4, kOutputTimeout));
    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, kChildExitTimeout));
    EXPECT_EQ(recorder_->Stderr(), "oops");
    EXPECT_TRUE(recorder_->Stdout().empty());
}

TEST_F(IORedirectWin32Test, ChildExitCodeIsReturned)
{
    IORedirect redirect(RecordOutput(recorder_));
    const auto child = ExecChild(redirect, std::wstring(L"exit:42"));

    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, kChildExitTimeout));
    EXPECT_EQ(exitCode, 42U);
}

TEST_F(IORedirectWin32Test, LargeOutputIsDeliveredInChunksWithoutLoss)
{
    constexpr std::size_t kSize = 300000;
    IORedirect redirect(RecordOutput(recorder_));
    const auto child = ExecChild(redirect, L"large:" + std::to_wstring(kSize));

    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stdout, kSize, kOutputTimeout));
    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, kChildExitTimeout));

    const std::string output = recorder_->Stdout();
    EXPECT_EQ(output.size(), kSize);
    EXPECT_TRUE(std::all_of(output.begin(), output.end(), [](char c) { return c == 'x'; }));
    // The data does not fit into one read, so it must arrive in several chunks, none larger than the buffer.
    EXPECT_GT(recorder_->CallbackCount(), 1U);
    EXPECT_LE(recorder_->MaxChunkSize(), kMaxReadChunkSize);
}

// ---------------------------------------------------------------------------
// Child process input.
// ---------------------------------------------------------------------------

TEST_F(IORedirectWin32Test, WriteStdinIsReadByChildAndCloseStdinSignalsEof)
{
    IORedirect redirect(RecordOutput(recorder_));
    const auto child = ExecChild(redirect, std::wstring(L"cat"));

    const std::string input = "line one\nline two\n";
    EXPECT_EQ(redirect.WriteStdin(AsBytes(input)), static_cast<int>(input.size()));
    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stdout, input.size(), kOutputTimeout));
    redirect.CloseStdin();

    // cat-style copy exits only after it reads EOF on stdin.
    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, kChildExitTimeout));
    EXPECT_EQ(exitCode, 0U);
    EXPECT_EQ(recorder_->Stdout(), input);
}

TEST_F(IORedirectWin32Test, LargeStdinIsEchoedWithoutDeadlock)
{
    IORedirect redirect(RecordOutput(recorder_));
    const auto child = ExecChild(redirect, std::wstring(L"cat"));

    // 256 KiB is larger than the pipe buffer, so WriteStdin() blocks until the child reads the data. The
    // echoed output must be drained concurrently, otherwise both sides would wait forever.
    std::string input(256 * 1024, '\0');
    for (std::size_t i = 0; i < input.size(); ++i)
    {
        input[i] = static_cast<char>('a' + (i % 26));
    }

    EXPECT_EQ(redirect.WriteStdin(AsBytes(input)), static_cast<int>(input.size()));
    redirect.CloseStdin();

    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stdout, input.size(), kOutputTimeout));
    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, kChildExitTimeout));
    EXPECT_TRUE(recorder_->Stdout() == input) << "echoed data differs from the data written to stdin";
}

TEST_F(IORedirectWin32Test, WriteStdinAfterChildExitReturnsError)
{
    IORedirect redirect(RecordOutput(recorder_));
    const auto child = ExecChild(redirect, std::wstring(L"exit:0"));

    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, kChildExitTimeout));

    // The read end is gone, so the write fails and WritePipe() reports -1.
    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), -1);
}

// ---------------------------------------------------------------------------
// Reset() and standard handle restoration.
// ---------------------------------------------------------------------------

TEST_F(IORedirectWin32Test, ResetDoesNotWaitForChildHoldingPipesOpen)
{
    IORedirect redirect(RecordOutput(recorder_));
    // The child keeps running with its stdout/stderr open, so the overlapped reads stay pending.
    // Reset() must cancel them and return promptly.
    const auto child = ExecChild(redirect, std::wstring(L"sleep"));
    ASSERT_NE(child, nullptr);

    const auto start = std::chrono::steady_clock::now();
    redirect.Reset();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);

    EXPECT_LT(elapsed, kResetTimeout);
}

TEST_F(IORedirectWin32Test, ExecRestoresStandardHandlesAfterChild)
{
    const StdStreamIdentity before = GetStdStreamIdentity();
    IORedirect redirect(RecordOutput(recorder_));
    const auto child = ExecChild(redirect, std::wstring(L"stdout"));

    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stdout, 5, kOutputTimeout));
    DWORD exitCode = 0;
    ASSERT_TRUE(child->WaitForExit(exitCode, kChildExitTimeout));

    EXPECT_EQ(GetStdStreamIdentity(), before);
}

} // unnamed namespace

#endif // _WIN32
