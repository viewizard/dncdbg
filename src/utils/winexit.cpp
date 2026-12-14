// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef _WIN32

#include "utils/winexit.h"
#include "utils/logger.h"
#include <cstdint>
#include <mutex>
#include <utility>

namespace dncdbg::WinExit
{

namespace
{

HANDLE &processHandle()
{
    static HANDLE processHandle = nullptr;
    return processHandle;
}

HANDLE &waitHandle()
{
    static HANDLE waitHandle = nullptr;
    return waitHandle;
}

// Guards the session state (the process and wait handles, the session token and the exit process
// callback), which is shared by the debugger thread, Cleanup() and the thread pool callback (see
// ProcessExitCallback()). A non-recursive mutex is sufficient because no code path re-acquires the
// interlock while holding it; the exit process callback is invoked outside of it.
std::mutex &GetInterlock()
{
    static std::mutex interlock;
    return interlock;
}

// Identifies the current session. The token is incremented whenever the session state changes
// (see SetupTrackingHook(), ProcessExitCallback() and Cleanup()) and is passed to the registered
// wait as the callback context. A callback that belongs to a previous session (for example, a
// wait that could not be unregistered in Cleanup() and is still pending) is ignored, so it cannot
// report the exit of the process tracked by the current session. The token is passed as a plain
// integer, so no memory needs to be allocated for it.
uintptr_t &GetSessionToken()
{
    static uintptr_t sessionToken = 0;
    return sessionToken;
}

// Exit process callback for the current session, see SetupTrackingHook().
std::function<void(int)> &GetExitProcessCallback()
{
    static std::function<void(int)> exitProcessCallback;
    return exitProcessCallback;
}

// Thread pool callback for the registered wait, see RegisterWaitForSingleObject().
// The wait is registered with WT_EXECUTEONLYONCE, since a terminated process remains
// in the signaled state (otherwise the callback could be invoked repeatedly), and with
// the INFINITE timeout, so the callback is invoked only when the process actually exits.
// The callback is queued on a thread pool worker thread, hence no dedicated watcher
// thread is required.
void CALLBACK ProcessExitCallback(PVOID lpParameter, BOOLEAN timerOrWaitFired)
{
    std::function<void(int)> exitProcess;
    HANDLE process = nullptr;
    bool waitTimedOut = false;

    {
        const std::scoped_lock mutex_guard(GetInterlock());

        // The wait of a previous session (for example, the wait that could not be unregistered in
        // Cleanup()) must not report the exit for the current session.
        if (reinterpret_cast<uintptr_t>(lpParameter) != GetSessionToken())
        {
            return;
        }

        if (timerOrWaitFired != FALSE)
        {
            // This cannot happen with an INFINITE timeout. Do not report the exit without a valid exit code.
            waitTimedOut = true;
        }
        else
        {
            // Claim the session. The callback is moved out, so it is invoked at most once and does not
            // keep its captured state alive after the exit is reported. The token is incremented, so the
            // exit is reported only once even if the callback is somehow invoked again. The process handle
            // stays valid while the callback runs: the blocking UnregisterWaitEx() in Cleanup() waits for
            // this callback to return before the handle is closed, and a Cleanup() that started earlier
            // has already invalidated the token.
            process = processHandle();
            exitProcess = std::exchange(GetExitProcessCallback(), nullptr);
            ++GetSessionToken();
        }
    }

    // Do not hold the interlock while the exit code is queried or the callback runs, so that Cleanup()
    // is not blocked and cannot deadlock with this thread pool thread. The same applies to the logging
    // below, which acquires the logger mutex.
    if (waitTimedOut)
    {
        LOGW(log << "Process exit wait timed out.");
        return;
    }

    // The registered wait guarantees that the process has terminated, so the exit code is final
    // here and cannot be STILL_ACTIVE.
    DWORD dwExitCode = 0;
    int exitCode = 0;
    if (GetExitCodeProcess(process, &dwExitCode) != FALSE)
    {
        // Windows exit codes are full 32-bit values and can exceed INT_MAX (for example, exception
        // codes such as 0xC0000005). Pass them through unchanged by casting to a signed int.
        exitCode = static_cast<int>(dwExitCode);
    }
    else
    {
        // Capture the error right after the failing call, before any other API can overwrite it.
        const DWORD exitCodeError = GetLastError();
        LOGE(log << "GetExitCodeProcess failed, error=" << exitCodeError);
    }

    if (exitProcess)
    {
        exitProcess(exitCode);
    }
}

} // unnamed namespace

void SetupTrackingHook(DWORD pid, std::function<void(int)> exitProcess)
{
    Cleanup(); // Stop the previous session watcher, if any.

    const std::scoped_lock mutex_guard(GetInterlock());

    if (waitHandle() != nullptr)
    {
        // Cleanup() could not unregister the wait of the previous session, so its handles must stay
        // open (see Cleanup()). This session cannot be tracked without overwriting them, so tracking
        // is unavailable (see log).
        LOGE(log << "The previous process exit wait is still pending, the process exit cannot be tracked for PID "
                 << pid);
        return;
    }

    // SYNCHRONIZE to wait on the process handle and PROCESS_QUERY_LIMITED_INFORMATION
    // to query the exit code (see GetExitCodeProcess()).
    const HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr)
    {
        const DWORD error = GetLastError();
        LOGE(log << "OpenProcess failed for PID " << pid << ", error=" << error);
        // Tracking is unavailable (see log), so the process exit cannot be detected and
        // the callback cannot be invoked.
        return;
    }

    // Update the session token before the wait is registered, so the callback can never observe the
    // token of a previous session (see ProcessExitCallback()). The callback may be queued as soon as
    // the wait is registered, or even before RegisterWaitForSingleObject() returns if the process has
    // already exited. It blocks on the interlock until the session state is published.
    const uintptr_t sessionToken = ++GetSessionToken();

    HANDLE wait = nullptr;
    if (RegisterWaitForSingleObject(&wait, process, ProcessExitCallback, reinterpret_cast<PVOID>(sessionToken),
                                    INFINITE, WT_EXECUTEONLYONCE) == FALSE)
    {
        const DWORD error = GetLastError();
        LOGE(log << "RegisterWaitForSingleObject failed for PID " << pid << ", error=" << error);
        CloseHandle(process);
        // Tracking is unavailable (see log), so the process exit cannot be detected and
        // the callback cannot be invoked.
        return;
    }

    processHandle() = process;
    waitHandle() = wait;
    GetExitProcessCallback() = std::move(exitProcess);
}

void Cleanup()
{
    HANDLE waitHandleCopy = nullptr;

    {
        const std::scoped_lock mutex_guard(GetInterlock());
        // Invalidate the current session before the wait is unregistered. A callback that is already
        // in flight (or a stale wait that cannot be unregistered below) is ignored instead of reporting
        // the exit of an already ended session.
        ++GetSessionToken();
        // The session is over, so drop the callback now. This releases the captured state and stops
        // reporting the process exit.
        GetExitProcessCallback() = {};
        // The handle stays in the state until it is unregistered below, so a failed unregistration is
        // retried by the next Cleanup() instead of leaking the wait.
        waitHandleCopy = waitHandle();
    }

    if (waitHandleCopy != nullptr)
    {
        // The wait must be canceled even if it was registered with WT_EXECUTEONLYONCE. The blocking
        // form (INVALID_HANDLE_VALUE) waits until all in-flight ProcessExitCallback() calls complete,
        // which makes it safe to close the process handle below (per the RegisterWaitForSingleObject()
        // documentation, closing the waited-on handle while the wait is still pending is undefined).
        // Do not hold the interlock during this call, otherwise an in-flight ProcessExitCallback()
        // blocked on the interlock would deadlock. Also, Cleanup() must not be invoked from the exit
        // process callback itself, since the blocking form would wait for that callback to return.
        if (UnregisterWaitEx(waitHandleCopy, INVALID_HANDLE_VALUE) == FALSE)
        {
            const DWORD error = GetLastError();
            LOGE(log << "UnregisterWaitEx failed, error=" << error);
            // Keep the handles open: closing the waited-on handle of a still-pending wait is undefined
            // (see RegisterWaitForSingleObject()). The wait handle stays in the state, so the next
            // Cleanup() retries the unregistration, and the stale wait cannot report the exit of a new
            // session (see GetSessionToken()).
            return;
        }
    }

    const std::scoped_lock mutex_guard(GetInterlock());
    waitHandle() = nullptr;
    if (processHandle() != nullptr)
    {
        CloseHandle(processHandle());
        processHandle() = nullptr;
    }
}

} // namespace dncdbg::WinExit

#endif // _WIN32
