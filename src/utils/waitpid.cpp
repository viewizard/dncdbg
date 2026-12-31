// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef __linux__

#include "utils/waitpid.h"
#include "utils/logger.h"
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <dlfcn.h>
#include <mutex>
#include <sys/wait.h>
#include <system_error>
#include <thread>
#include <utility>

namespace DNCDbg::WaitpidHook
{

namespace
{

using Signature = pid_t (*)(pid_t pid, int *pStatus, int options);

constexpr pid_t notConfigured = -1;
// How often the watcher worker re-checks the state of the tracked process.
constexpr auto pollInterval = std::chrono::milliseconds{500};

// The resolved libc waitpid(). Written once by init() and never changed afterwards, so the
// hooked waitpid() reads it without any locking. The function-local static is
// constant-initialized, so this accessor needs no guard on the hot path.
std::atomic<Signature> &original()
{
    static std::atomic<Signature> original{nullptr};
    return original;
}

std::once_flag &originalOnce()
{
    static std::once_flag originalOnce;
    return originalOnce;
}

// PID of the process whose exit is tracked. Read by the hooked waitpid() on every call,
// including the calls for other children, hence it is atomic and read without the interlock.
std::atomic<pid_t> &trackPID()
{
    static std::atomic<pid_t> trackPID{notConfigured};
    return trackPID;
}

// Exit code of the tracked process. Written by the exit reporting path and read by
// GetExitCode() (possibly from a different thread), so it is atomic and lock-free.
std::atomic<int> &exitCode()
{
    static std::atomic<int> exitCode{0}; // Same behavior as CoreCLR: by default, exit code is 0
    return exitCode;
}

// Serializes access to the session state (the exit process callback and the watcher worker)
// between the debugger thread, the watcher worker and the hooked waitpid() callers.
std::mutex &GetInterlock()
{
    static std::mutex interlock;
    return interlock;
}

// Set when the watcher worker must stop (see Cleanup()) or when the process exit has been
// reported already, so the exit is reported only once.
std::atomic<bool> &GetStopRequested()
{
    static std::atomic<bool> stopRequested{false};
    return stopRequested;
}

// Wakes the watcher worker as soon as a stop is requested, so Cleanup() does not have to
// wait for the next poll interval.
std::condition_variable &GetStopEvent()
{
    static std::condition_variable stopEvent;
    return stopEvent;
}

void init() noexcept
{
    auto *pSymbol = dlsym(RTLD_NEXT, "waitpid");
    if (pSymbol == nullptr)
    {
        LOGE(log << "Could not find original function waitpid");
        abort();
    }
    original().store(reinterpret_cast<Signature>(pSymbol), std::memory_order_release);
}

Signature ResolveOriginal()
{
    Signature resolved = original().load(std::memory_order_acquire);
    if (resolved == nullptr)
    {
        // dlsym() is called only once per process; after that, the atomic load above is enough.
        // std::call_once() is used instead of the interlock, so the lookup can never stall
        // the watcher worker or the session cleanup.
        std::call_once(originalOnce(), init);
        resolved = original().load(std::memory_order_acquire);
    }
    return resolved;
}

pid_t CallOriginal(pid_t pid, int *pStatus, int options) // NOLINT(misc-const-correctness)
{
    // The interlock is deliberately not taken here: a blocking waitpid() (options without
    // WNOHANG) does not return until the child process exits, so holding the interlock
    // across the call would stall the watcher worker and the session cleanup.
    return ResolveOriginal()(pid, pStatus, options);
}

// Returns true if the PID is the PID of the process whose exit is tracked.
bool IsTrackedPID(pid_t pid)
{
    const pid_t tracked = trackPID().load(std::memory_order_acquire);
    return tracked != notConfigured && tracked == pid;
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

void SetExitCode(pid_t pid, int code)
{
    // Fast path: the exit status of any other child (the PAL waits for its own children as
    // well) is ignored without touching the interlock.
    if (!IsTrackedPID(pid))
    {
        return;
    }

    std::function<void(int)> exitProcess;
    {
        const std::scoped_lock mutexGuard(GetInterlock());

        // Check again under the interlock: the session may have been cleaned up and a new one
        // started while this call was on its way here. The exit of the previous process must
        // not be reported for the new session.
        if (!IsTrackedPID(pid))
        {
            return;
        }

        // The exit code is stored under the interlock, so the cleanup path (see Cleanup()) cannot
        // reset the exit code of a new session after it was written here. It is stored before
        // the report-once check below: in debug mode no exit callback is set, the exit code is
        // read later through GetExitCode(), and the stop flag may already be set by Cleanup().
        exitCode().store(code, std::memory_order_release);

        // The process exit is reported only once: HandleProcessExit() can be called for the
        // tracked process both from the watcher worker (see WaiterWorker()) and from the
        // waitpid() hook (the PAL calls the hooked waitpid() as well), but the callback must
        // not emit the `exited` and `terminated` events twice. This mirrors the Windows
        // implementation (see WinExit::ProcessExitCallback()).
        if (GetStopRequested().exchange(true, std::memory_order_acq_rel))
        {
            return;
        }

        // Move the callback out instead of copying it, as it is invoked only once.
        exitProcess = std::exchange(GetExitProcessCallback(), nullptr);
    }

    // Wake the watcher worker so it stops polling without waiting for the poll interval.
    GetStopEvent().notify_all();

    // NoDebug mode: the callback is provided by SetupTrackingHook() and must be invoked
    // when the process exits, since no ICorDebug callbacks are delivered in this mode.
    // If the debug session has been cleaned up in the meantime, the callback is empty here,
    // so the exit is not reported. The callback is invoked without the interlock (see
    // WinExit::ProcessExitCallback()), so it can safely call back into this module.
    if (exitProcess)
    {
        exitProcess(code);
    }
}

// The same logic as the PAL uses, see PROCGetProcessStatus() and CPalSynchronizationManager::HasProcessExited()
void HandleProcessExit(pid_t pid, int status)
{
    if (WIFEXITED(status))
    {
        SetExitCode(pid, WEXITSTATUS(status));
    }
    else if (WIFSIGNALED(status))
    {
        LOGW(log << "Process terminated without exiting, can't get exit code. Killed by signal " << WTERMSIG(status)
                 << ". Assuming EXIT_FAILURE.");
        SetExitCode(pid, EXIT_FAILURE);
    }
}

void WaiterWorker(pid_t pid)
{
    // The process is polled with WNOHANG instead of blocking in waitpid(), since a blocking
    // call would hide the child status from the PAL, which reaps its children on its own
    // (see PROCGetProcessStatus()).
    std::unique_lock mutexGuard(GetInterlock());

    for (;;)
    {
        if (GetStopRequested().load(std::memory_order_acquire))
        {
            break;
        }

        // Release the interlock around the waitpid() call: the hook may be invoked from the
        // PAL threads, and the exit callback (see SetExitCode()) may re-enter this module.
        mutexGuard.unlock();

        int status = 0;
        const pid_t pidWaitRetval = CallOriginal(pid, &status, WNOHANG);

        if (pidWaitRetval == pid)
        {
            HandleProcessExit(pid, status);
            break; // The process has exited, and its exit code has been reported.
        }

        if (pidWaitRetval == -1)
        {
            const int error = errno; // Save it before any other libc call can overwrite it.
            if (error == EINTR)
            {
                mutexGuard.lock();
                continue; // Interrupted by a signal; retry the wait.
            }
            if (error == ECHILD)
            {
                // The process has already been reaped (for example, by the PAL through the hooked
                // waitpid()), and its exit has been reported by the reaping path.
                LOGD(log << "waitpid(): the tracked process was already reaped.");
                break;
            }
            LOGE(log << "waitpid() failed: " << std::system_category().message(error));
            break;
        }

        // The process is still running: wait until the next poll, or until a stop is requested
        // (see Cleanup() and SetExitCode()), whichever comes first.
        mutexGuard.lock();
        GetStopEvent().wait_for(mutexGuard, pollInterval,
                                [] { return GetStopRequested().load(std::memory_order_acquire); });
    }
}

} // unnamed namespace

void SetupTrackingPID(pid_t pid)
{
    // The exit code is reset before the PID is published, so a reader that observes the new
    // PID also observes the reset exit code (see IsTrackedPID()).
    exitCode().store(0, std::memory_order_relaxed); // Same behavior as CoreCLR: by default, exit code is 0

    // The interlock is not needed here, as the tracked PID is atomic. The tracking is set up
    // while the process is still suspended (see SetupTrackingHook() and manageddebugger.cpp),
    // so the store cannot race with the exit of the tracked process.
    trackPID().store(pid, std::memory_order_release);
}

int GetExitCode() noexcept
{
    // Lock-free: the exit code is atomic, and the interlock must not be taken here, since
    // this function may be called from the exit reporting path itself.
    return exitCode().load(std::memory_order_acquire);
}

void SetupTrackingHook(pid_t pid, std::function<void(int)> exitProcess)
{
    Cleanup(); // Stop the previous session watcher, if any.

    const std::scoped_lock mutexGuard(GetInterlock());

    // NoDebug mode: no ICorDebug callbacks are delivered, hence nobody calls GetExitCode()
    // through ManagedCallback::ExitProcess(). Watch the process in a worker thread and
    // report the exit code once the process exits. The callback is set before tracking
    // starts, so a process exit cannot be missed.
    GetExitProcessCallback() = std::move(exitProcess);
    GetStopRequested().store(false, std::memory_order_release);
    SetupTrackingPID(pid);

    // Cleanup() above leaves no joinable worker behind, so the thread object can be assigned.
    // The new worker blocks on the interlock until this function returns, so it cannot observe
    // a partially initialized session.
    try
    {
        GetWaiterWorker() = std::thread{WaiterWorker, pid};
    }
    catch (const std::system_error &e)
    {
        // Without the worker, the process exit cannot be detected, so the session must not be
        // left half-initialized (see Cleanup()).
        LOGE(log << "Failed to start the process exit watcher: " << e.what());
        GetExitProcessCallback() = {};
        GetStopRequested().store(true, std::memory_order_release);
    }
}

void Cleanup()
{
    std::thread waiterWorker;

    {
        const std::scoped_lock mutexGuard(GetInterlock());
        // The session is over: stop the watcher worker, so it does not report the process exit.
        GetStopRequested().store(true, std::memory_order_release);
        // Drop the callback right away, so a concurrently reported exit cannot invoke it.
        GetExitProcessCallback() = {};
        waiterWorker = std::move(GetWaiterWorker());
    }

    // Wake the worker so it does not wait for the next poll interval. The interlock must not be
    // held while joining, since the worker may still need it while leaving its loop (see
    // WaiterWorker()), and SetExitCode() invokes the exit callback without it.
    GetStopEvent().notify_all();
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

    const std::scoped_lock mutexGuard(GetInterlock());
    trackPID().store(notConfigured, std::memory_order_release);
    exitCode().store(0, std::memory_order_relaxed); // Same behavior as CoreCLR: by default, exit code is 0
}

// Note, the `waitpid()` hook is guaranteed to work only during debuggee process execution;
// it is intended only for intercepting PAL's `waitpid()` calls.
// NOLINTNEXTLINE(readability-inconsistent-declaration-parameter-name)
extern "C" pid_t waitpid(pid_t pid, int *status, int options)
{
    const pid_t pidWaitRetval = CallOriginal(pid, status, options);

    // The status is filled only for a reaped child, and the caller is allowed to pass a null
    // status (see waitpid(2)), so it must be checked before it is dereferenced. The reaped
    // process is identified by the returned PID, since the call is not limited to a single
    // process: pid may be -1, 0 or a negative process group ID (see waitpid(2)). The tracked
    // PID check keeps the status parsing and logging away from the calls that reaped another
    // child.
    if (pidWaitRetval > 0 && status != nullptr && IsTrackedPID(pidWaitRetval))
    {
        HandleProcessExit(pidWaitRetval, *status);
    }

    return pidWaitRetval;
}

} // namespace DNCDbg::WaitpidHook

#endif // __linux__
