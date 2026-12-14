// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNITTESTS_UTILS_IOREDIRECT_TEST_UTIL_H
#define UNITTESTS_UTILS_IOREDIRECT_TEST_UTIL_H

#include "utils/ioredirect.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <gsl/span>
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
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

// Helpers shared by the IORedirect unit tests of all platforms.
namespace ioredirect_test
{

using StreamType = dncdbg::IORedirect::StreamType;

constexpr std::chrono::milliseconds outputTimeout{10000};
// Upper bound for Reset() when the worker threads are blocked: they must be interrupted, not waited for.
constexpr std::chrono::milliseconds resetTimeout{5000};

// Identifies the objects behind stdin, stdout and stderr. Equal values mean that the streams refer to the
// same objects (POSIX: device and inode; Windows: the standard handle value).
using StdStreamIdentity = std::array<std::pair<std::uint64_t, std::uint64_t>, 3>;

#if defined(_WIN32)

inline StdStreamIdentity GetStdStreamIdentity()
{
    const std::array<DWORD, 3> ids{STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    StdStreamIdentity identity{};
    for (size_t i = 0; i < ids.size(); ++i)
    {
        const auto handle = reinterpret_cast<uintptr_t>(GetStdHandle(ids.at(i)));
        identity.at(i) = {static_cast<std::uint64_t>(handle), 0};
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
            identity.at(i) = {static_cast<std::uint64_t>(info.st_dev), static_cast<std::uint64_t>(info.st_ino)};
        }
    }
    return identity;
}

inline void WriteToFd(int fd, std::string_view data)
{
    const ssize_t written = ::write(fd, data.data(), data.size());
    EXPECT_EQ(written, static_cast<ssize_t>(data.size()));
}

#endif

// Writes bytes to the standard output / error the way a child process does. Inside Exec() these writes go
// to the redirection pipes, so the data is delivered through the output callback.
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
    return gsl::span<const char>(text.data(), text.size());
}

// Polls the predicate until it returns true or the timeout expires. Returns the last result of the predicate.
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

// Collects the output delivered by IORedirect. The callback runs on the worker threads, so the data is
// protected by a mutex. Tests wait for the expected amount of data instead of relying on timing.
class OutputRecorder
{
  public:

    void Record(StreamType type, gsl::span<char> data)
    {
        {
            const std::scoped_lock guard(mutex_);
            const auto size = static_cast<size_t>(data.size());
            std::string &target = (type == StreamType::Stdout) ? stdout_ : stderr_;
            target.append(data.data(), size);
            maxChunkSize_ = std::max(maxChunkSize_, size);
            ++callbackCount_;
        }
        condition_.notify_all();
    }

    std::string Stdout() const
    {
        const std::scoped_lock guard(mutex_);
        return stdout_;
    }

    std::string Stderr() const
    {
        const std::scoped_lock guard(mutex_);
        return stderr_;
    }

    size_t CallbackCount() const
    {
        const std::scoped_lock guard(mutex_);
        return callbackCount_;
    }

    size_t MaxChunkSize() const
    {
        const std::scoped_lock guard(mutex_);
        return maxChunkSize_;
    }

    // Waits until at least `size` bytes have been received on the stream.
    bool WaitForSize(StreamType type, size_t size, std::chrono::milliseconds timeout)
    {
        std::unique_lock guard(mutex_);
        return condition_.wait_for(guard, timeout,
                                   [this, type, size]
                                   {
                                       return Buffer(type).size() >= size;
                                   });
    }

  private:

    // The caller must hold mutex_.
    const std::string &Buffer(StreamType type) const
    {
        return (type == StreamType::Stdout) ? stdout_ : stderr_;
    }

    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::string stdout_;
    std::string stderr_;
    size_t maxChunkSize_ = 0;
    size_t callbackCount_ = 0;
};

inline dncdbg::IORedirect::OutputCallback RecordOutput(const std::shared_ptr<OutputRecorder> &recorder)
{
    return [recorder](StreamType type, gsl::span<char> data)
    {
        recorder->Record(type, data);
    };
}

} // namespace ioredirect_test

#endif // UNITTESTS_UTILS_IOREDIRECT_TEST_UTIL_H
