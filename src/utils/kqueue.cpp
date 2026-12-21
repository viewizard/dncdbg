// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#if (defined(__APPLE__) && defined(__MACH__))

#include "utils/kqueue.h"
#include "utils/logger.h"
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <mutex>
#include <sys/event.h>
#include <sys/wait.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <utility>

namespace dncdbg::MacKqueue
{

namespace
{

// Descriptor of the kqueue that watches the tracked process, or -1 when there is no active session.
int &GetKqueueDescriptor()
{
    static int kqueueDescriptor = -1;
    return kqueueDescriptor;
}

// Closes the kqueue descriptor, if any. Requires the interlock to be held.
void CloseKqueueDescriptor()
{
    if (GetKqueueDescriptor() != -1)
    {
        close(GetKqueueDescriptor());
        GetKqueueDescriptor() = -1;
    }
}

// Written by the watcher worker and read by GetExitCode(), possibly from different threads,
// hence it is atomic. Only atomicity is needed here, as the interlock already provides ordering.
std::atomic<int> &GetExitCodeValue()
{
    static std::atomic<int> exitCodeValue{0}; // Same behavior as CoreCLR: by default, exit code is 0
    return exitCodeValue;
}

// Serializes access to the kqueue descriptor and the watcher state between the debugger
// thread, the watcher worker and the cleanup path.
std::mutex &GetInterlock()
{
    static std::mutex interlock;
    return interlock;
}

// Interpret the kevent NOTE_EXITSTATUS data (a waitpid()-style status) and update the exit code.
void UpdateExitCodeFromStatus(int status)
{
    if (WIFEXITED(status))
    {
        GetExitCodeValue().store(WEXITSTATUS(status), std::memory_order_relaxed);
    }
    else if (WIFSIGNALED(status))
    {
        LOGW(log << "Process terminated by signal " << WTERMSIG(status) << ". Assuming EXIT_FAILURE.");
        GetExitCodeValue().store(EXIT_FAILURE, std::memory_order_relaxed);
    }
}

// Set when the watcher worker must stop (see Cleanup()), so it does not report the process exit.
std::atomic<bool> &GetStopRequested()
{
    static std::atomic<bool> stopRequested{false};
    return stopRequested;
}

// Set when the process exit event has been consumed, either by the watcher worker or by GetExitCode().
// The exit is reported to the callback only if it was observed, so a still running process is never
// reported as exited. Accessed under the interlock only.
bool &GetExitObserved()
{
    static bool exitObserved = false;
    return exitObserved;
}

// Exit process callback for the current session, see SetupTrackingHook().
std::function<void(int)> &GetExitProcessCallback()
{
    static std::function<void(int)> exitProcessCallback;
    return exitProcessCallback;
}

std::thread &GetWaiterWorker()
{
    static std::thread waiterWorker;
    return waiterWorker;
}

// Waits for the process exit event on the kqueue descriptor. The wait is retried when it is interrupted
// by a signal. Returns the same value as kevent(), and stores the error code in error when the wait fails.
[[nodiscard]] int WaitForExitEvent(int descriptor, const timespec &timeout, struct kevent &event, int &error)
{
    for (;;)
    {
        const int eventCount = kevent(descriptor, nullptr, 0, &event, 1, &timeout);
        if (eventCount != -1)
        {
            return eventCount;
        }
        error = errno; // Save it before any other libc call can overwrite it.
        if (error != EINTR)
        {
            return eventCount;
        }
        // Interrupted by a signal; retry the wait.
    }
}

void WaiterWorker()
{
    constexpr long pollIntervalNs = 500L * 1000L * 1000L; // 500 ms
    const timespec timeout{0, pollIntervalNs};

    for (;;)
    {
        // The interlock is held across kevent(), so the descriptor cannot be closed
        // underneath the wait (see GetExitCode() and Cleanup()).
        const std::scoped_lock lock(GetInterlock());
        if (GetStopRequested().load(std::memory_order_acquire))
        {
            break;
        }

        const int descriptor = GetKqueueDescriptor();
        if (descriptor == -1)
        {
            break;
        }

        struct kevent event{};
        int error = 0;
        const int eventCount = WaitForExitEvent(descriptor, timeout, event, error);

        if (eventCount == 0)
        {
            continue; // Timeout: the process is still running; re-check the stop flag.
        }

        if (eventCount == -1)
        {
            // std::system_category().message() is thread-safe, unlike strerror() which may return a shared buffer.
            LOGE(log << "kevent() failed: " << std::system_category().message(error));
            break;
        }

        if (event.filter != EVFILT_PROC || ((event.fflags & NOTE_EXIT) == 0U))
        {
            continue; // Unexpected filter for this registration; keep waiting.
        }

        UpdateExitCodeFromStatus(static_cast<int>(event.data));
        GetExitObserved() = true;
        CloseKqueueDescriptor();
        break;
    }

    // If the debug session has not been cleaned up in the meantime, report the process exit to the caller.
    std::function<void(int)> exitProcess;
    int code = 0;
    {
        const std::scoped_lock lock(GetInterlock());
        // Release the descriptor if the loop was interrupted before the process exit event.
        CloseKqueueDescriptor();
        // Re-check under the interlock: Cleanup() sets the flag before joining this worker.
        if (GetStopRequested().load(std::memory_order_acquire))
        {
            return;
        }
        // The exit is reported only if it was observed, either by this worker or by GetExitCode();
        // the session may also end without the process exit (see GetExitCode()).
        if (!GetExitObserved())
        {
            return;
        }
        // Move the callback out instead of copying it, as it is invoked only once.
        exitProcess = std::exchange(GetExitProcessCallback(), nullptr);
        code = GetExitCodeValue().load(std::memory_order_relaxed);
    }

    // Invoke the callback without holding the interlock, so it can safely call back into this module.
    if (exitProcess)
    {
        exitProcess(code);
    }
}

} // unnamed namespace

bool SetupTrackingPID(pid_t pid)
{
    const std::scoped_lock lock(GetInterlock());

    // Do not leak a descriptor left from a previous session.
    CloseKqueueDescriptor();

    GetExitCodeValue().store(0, std::memory_order_relaxed); // Same behavior as CoreCLR: by default, exit code is 0
    GetExitObserved() = false;

    const int descriptor = kqueue();
    if (descriptor == -1)
    {
        const int error = errno; // Save it before any other libc call can overwrite it.
        LOGE(log << "Failed to create kqueue: " << std::system_category().message(error));
        return false;
    }
    GetKqueueDescriptor() = descriptor;

    struct kevent change{};
    EV_SET(&change, pid, EVFILT_PROC, EV_ADD | EV_ENABLE, NOTE_EXIT | NOTE_EXITSTATUS, 0, nullptr);
    if (kevent(descriptor, &change, 1, nullptr, 0, nullptr) == -1)
    {
        const int error = errno; // Save it before any other libc call can overwrite it.
        LOGE(log << "Failed to register kevent for PID " << pid << ": " << std::system_category().message(error));
        CloseKqueueDescriptor();
        return false;
    }

    return true;
}

void SetupTrackingHook(pid_t pid, std::function<void(int)> exitProcess)
{
    Cleanup(); // Stop the previous session watcher, if any.

    if (!SetupTrackingPID(pid))
    {
        // Tracking is unavailable (see SetupTrackingPID() log), so the process exit cannot
        // be detected and the callback cannot be invoked.
        return;
    }

    // NoDebug mode: no ICorDebug callbacks are delivered, hence nobody calls
    // GetExitCode() through ManagedCallback::ExitProcess(). Watch the process in a
    // worker thread and report the exit code once the process exits.
    {
        const std::scoped_lock lock(GetInterlock());
        GetExitProcessCallback() = std::move(exitProcess);
        GetStopRequested().store(false, std::memory_order_release);
    }

    try
    {
        // Cleanup() above leaves no joinable worker behind, so the thread object can be assigned.
        GetWaiterWorker() = std::thread{WaiterWorker};
    }
    catch (const std::system_error &e)
    {
        LOGE(log << "Failed to start the process exit watcher: " << e.what());
        // Without the worker the process exit cannot be detected, so the session must not be
        // left half-initialized.
        Cleanup();
    }
}

int GetExitCode()
{
    // Hold the interlock across the blocking kevent(), so the descriptor cannot be
    // closed by the watcher worker or the cleanup path while it is in use.
    const std::scoped_lock lock(GetInterlock());

    const int descriptor = GetKqueueDescriptor();
    if (descriptor == -1)
    {
        return GetExitCodeValue().load(std::memory_order_relaxed);
    }

    // Note, this function is triggered by ManagedCallback::ExitProcess() after the
    // child process has already exited. We use a blocking kevent() call with a
    // 3-second timeout as a fallback mechanism, in case the kevent registration
    // in kqueue is still lagging.
    constexpr long timeoutSeconds = 3;
    const timespec timeout{timeoutSeconds, 0};

    struct kevent event{};
    int error = 0;
    const int eventCount = WaitForExitEvent(descriptor, timeout, event, error);

    if (eventCount > 0 && event.filter == EVFILT_PROC && ((event.fflags & NOTE_EXIT) != 0U))
    {
        UpdateExitCodeFromStatus(static_cast<int>(event.data));
        GetExitObserved() = true;
    }
    else if (eventCount == 0)
    {
        LOGE(log << "kevent() timeout.");
    }
    else if (eventCount == -1)
    {
        LOGE(log << "kevent() failed: " << std::system_category().message(error));
    }

    if (!GetExitObserved())
    {
        // The process exit was not observed, so the session is over: the watcher worker, if any,
        // must not report the exit of a still running process.
        GetStopRequested().store(true, std::memory_order_release);
    }

    CloseKqueueDescriptor();

    return GetExitCodeValue().load(std::memory_order_relaxed);
}

void Cleanup()
{
    std::thread waiterWorker;

    {
        const std::scoped_lock lock(GetInterlock());
        // The session is over: stop the watcher worker, so it does not report the process exit.
        GetStopRequested().store(true, std::memory_order_release);
        // Drop the callback right away, so a concurrently reported exit cannot invoke it.
        GetExitProcessCallback() = {};
        GetExitObserved() = false;
        waiterWorker = std::move(GetWaiterWorker());
    }

    // The interlock must not be held while joining, since the worker may still need it while
    // leaving its loop, and the exit callback is invoked without it.
    if (waiterWorker.joinable())
    {
        // Cleanup() may be invoked from the exit callback, which runs on the worker thread itself.
        // Joining the current thread would throw std::system_error, so the worker is detached instead;
        // it is already leaving its loop and touches no session state after the callback returns.
        if (waiterWorker.get_id() == std::this_thread::get_id())
        {
            waiterWorker.detach();
        }
        else
        {
            waiterWorker.join();
        }
    }

    const std::scoped_lock lock(GetInterlock());
    CloseKqueueDescriptor();

    GetExitCodeValue().store(0, std::memory_order_relaxed); // Same behavior as CoreCLR: by default, exit code is 0
}

} // namespace dncdbg::MacKqueue

#endif // (defined(__APPLE__) && defined(__MACH__))
