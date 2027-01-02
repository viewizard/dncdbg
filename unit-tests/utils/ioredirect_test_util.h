// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_UTILS_IOREDIRECT_TEST_UTIL_H
#define UNIT_TESTS_UTILS_IOREDIRECT_TEST_UTIL_H

#include "utils/ioredirect.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
#else
#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>
#endif

// Helpers shared by the IORedirect unit tests on all platforms.
namespace IORedirectTestUtil
{

using StreamType = DNCDbg::IORedirect::StreamType;

// The wait timeouts below are a few seconds: far above what a working operation needs, so a normal run never
// reaches them, and short enough for a stuck wait to fail the expectation instead of blocking the test run.
// A test that runs into several of them is stopped by the per-test watchdog (see gtest_main.cpp).
inline constexpr std::chrono::milliseconds outputTimeout{5000};
// Upper bound for Reset() when the worker threads are blocked: they must be interrupted, not waited for.
inline constexpr std::chrono::milliseconds resetTimeout{5000};
// Must match the size of the worker read buffer in IORedirect (readBufferSize).
inline constexpr size_t maxReadChunkSize = 16384;
// Input larger than the pipe buffer, so WriteStdin() blocks until the child process reads the data.
inline constexpr size_t largeInputSize = 256 * 1024;
// Output larger than the read buffer, so it arrives in several chunks.
inline constexpr size_t largeOutputSize = 300000;

// Identifies the objects behind stdin, stdout and stderr. Equal values mean that the streams refer to the
// same objects (POSIX: device and inode; Windows: the standard handle value).
using StdStreamIdentity = std::array<std::pair<uint64_t, uint64_t>, 3>;

#if defined(_WIN32)

inline StdStreamIdentity GetStdStreamIdentity()
{
    const std::array<DWORD, 3> ids{STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    StdStreamIdentity identity{};
    for (size_t i = 0; i < ids.size(); ++i)
    {
        const auto handle = reinterpret_cast<uintptr_t>(GetStdHandle(ids.at(i)));
        identity.at(i) = {static_cast<uint64_t>(handle), 0};
    }
    return identity;
}

inline void WriteToStdHandle(DWORD id, std::string_view data)
{
    DWORD written = 0;
    const BOOL ok = WriteFile(GetStdHandle(id), data.data(), static_cast<DWORD>(data.size()), &written, nullptr);
    EXPECT_NE(ok, FALSE) << "WriteFile failed, error=" << GetLastError();
    EXPECT_EQ(static_cast<size_t>(written), data.size());
}

#else

inline StdStreamIdentity GetStdStreamIdentity()
{
    const std::array<int, 3> fds{STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO};
    StdStreamIdentity identity{};
    for (size_t i = 0; i < fds.size(); ++i)
    {
        struct stat info{};
        if (::fstat(fds.at(i), &info) == 0)
        {
            identity.at(i) = {static_cast<uint64_t>(info.st_dev), static_cast<uint64_t>(info.st_ino)};
        }
    }
    return identity;
}

inline void WriteToFd(int fd, std::string_view data)
{
    const ssize_t written = ::write(fd, data.data(), data.size());
    EXPECT_EQ(written, static_cast<ssize_t>(data.size())) << "write() failed, errno=" << errno;
}

#endif

// Writes bytes to the standard output / error the way a child process does. Inside Exec() these writes go
// to the redirection pipes, so the data is delivered through the output callback. The worker threads start
// only after Exec() returns, so the data written this way must fit into the pipe buffer.
inline void WriteStdoutBytes(std::string_view data)
{
#if defined(_WIN32)
    WriteToStdHandle(STD_OUTPUT_HANDLE, data);
#else
    WriteToFd(STDOUT_FILENO, data);
#endif
}

inline void WriteStderrBytes(std::string_view data)
{
#if defined(_WIN32)
    WriteToStdHandle(STD_ERROR_HANDLE, data);
#else
    WriteToFd(STDERR_FILENO, data);
#endif
}

inline gsl::span<const char> AsBytes(std::string_view text) noexcept
{
    return {text.data(), text.size()};
}

// Returns text of the given size with the letters 'a'..'z' repeated, so the content is printable and easy to
// verify.
inline std::string MakePatternText(size_t size)
{
    constexpr size_t alphabetSize = 26;
    std::string text(size, '\0');
    for (size_t i = 0; i < text.size(); ++i)
    {
        text.at(i) = static_cast<char>('a' + (i % alphabetSize));
    }
    return text;
}

// Polls the predicate until it returns true or the timeout expires. Returns whether the predicate became true.
template <typename Predicate>
bool WaitUntil(Predicate predicate, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!predicate())
    {
        if (std::chrono::steady_clock::now() >= deadline)
        {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    return true;
}

// Returns the elapsed time of the call, so that tests can check that a call does not block.
template <typename Callable>
std::chrono::milliseconds ElapsedTime(Callable callable)
{
    const auto start = std::chrono::steady_clock::now();
    callable();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
}

// Collects the output delivered by IORedirect. The callback runs on the worker threads, so access to the
// recorded data is protected by a mutex. Tests wait for the expected amount of data instead of relying on
// timing.
class OutputRecorder
{
  public:

    void Record(StreamType type, gsl::span<char> data)
    {
        {
            const std::scoped_lock guard(m_mutex);
            const auto size = static_cast<size_t>(data.size());
            std::string &target = (type == StreamType::Stdout) ? m_stdout : m_stderr;
            target.append(data.data(), size);
            m_maxChunkSize = std::max(m_maxChunkSize, size);
            ++m_callbackCount;
        }
        m_condition.notify_all();
    }

    [[nodiscard]] std::string Stdout() const
    {
        const std::scoped_lock guard(m_mutex);
        return m_stdout;
    }

    [[nodiscard]] std::string Stderr() const
    {
        const std::scoped_lock guard(m_mutex);
        return m_stderr;
    }

    [[nodiscard]] size_t CallbackCount() const
    {
        const std::scoped_lock guard(m_mutex);
        return m_callbackCount;
    }

    [[nodiscard]] size_t MaxChunkSize() const
    {
        const std::scoped_lock guard(m_mutex);
        return m_maxChunkSize;
    }

    // Waits until at least `size` bytes have been received on the stream.
    bool WaitForSize(StreamType type, size_t size, std::chrono::milliseconds timeout)
    {
        std::unique_lock guard(m_mutex);
        return m_condition.wait_for(guard, timeout, [this, type, size] { return Buffer(type).size() >= size; });
    }

  private:

    // The caller must hold m_mutex.
    [[nodiscard]] const std::string &Buffer(StreamType type) const
    {
        return (type == StreamType::Stdout) ? m_stdout : m_stderr;
    }

    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
    std::string m_stdout;
    std::string m_stderr;
    size_t m_maxChunkSize = 0;
    size_t m_callbackCount = 0;
};

inline DNCDbg::IORedirect::OutputCallback RecordOutput(const std::shared_ptr<OutputRecorder> &recorder)
{
    return [recorder](StreamType type, gsl::span<char> data)
    {
        recorder->Record(type, data);
    };
}

// Fixture that gives every test its own output recorder. The test files of every platform derive their
// fixtures from it, so the recorder lifetime is the same everywhere.
class IORedirectRecorderTest : public ::testing::Test
{
  protected:

    [[nodiscard]] const std::shared_ptr<OutputRecorder> &Recorder() const
    {
        return m_recorder;
    }

  private:

    std::shared_ptr<OutputRecorder> m_recorder = std::make_shared<OutputRecorder>();
};

} // namespace IORedirectTestUtil

#endif // UNIT_TESTS_UTILS_IOREDIRECT_TEST_UTIL_H
