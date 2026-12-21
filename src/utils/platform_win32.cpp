// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef _WIN32

#include "utils/logger.h"
#include "utils/platform.h"
#include <cstdlib> // char **environ, EXIT_FAILURE

namespace dncdbg
{

// Function suspends process execution for the specified amount of time (in microseconds).
void USleep(unsigned long usec)
{
    if (usec == 0)
    {
        return;
    }

    constexpr LONGLONG ticksPerMicrosecond = 10; // 100-nanosecond intervals
    constexpr unsigned long microsecondsPerMillisecond = 1000UL;

    // Convert to 100-nanosecond intervals. A negative value indicates relative time.
    LARGE_INTEGER dueTime{};
    dueTime.QuadPart = -static_cast<LONGLONG>(usec) * ticksPerMicrosecond;

    HANDLE timer = CreateWaitableTimer(nullptr, TRUE, nullptr);
    if (timer != nullptr)
    {
        if (SetWaitableTimer(timer, &dueTime, 0, nullptr, nullptr, 0) != FALSE)
        {
            static_cast<void>(WaitForSingleObject(timer, INFINITE));
            static_cast<void>(CloseHandle(timer));
            return;
        }
        static_cast<void>(CloseHandle(timer));
    }

    // The waitable timer is unavailable, so fall back to Sleep(), which rounds the time up to milliseconds.
    const unsigned long milliseconds =
        usec / microsecondsPerMillisecond + ((usec % microsecondsPerMillisecond) != 0UL ? 1UL : 0UL);
    Sleep(static_cast<DWORD>(milliseconds));
}

// Function returns the list of environment variables (like char **environ).
char **GetSystemEnvironment()
{
    return environ;
}

void TerminateChildProcess(DWORD pid)
{
    // TerminateProcess() normally completes within a few milliseconds; the timeout is only
    // a safety net for a process stuck in the kernel (e.g., due to unfinished I/O), see
    // WaitForSingleObject() below.
    constexpr DWORD terminateWaitTimeoutMs = 500;

    // PROCESS_TERMINATE to terminate the process, SYNCHRONIZE to wait for its termination.
    HANDLE processHandle = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
    if (processHandle == nullptr)
    {
        const DWORD error = GetLastError();
        // The process may have already exited on its own (ERROR_INVALID_PARAMETER); the exit
        // is detected and reported by WinExit (see SetupTrackingHook()).
        if (error != ERROR_INVALID_PARAMETER)
        {
            LOGE(log << "OpenProcess failed for PID " << pid << ", error=" << error);
        }
        return;
    }

    // The process may have exited on its own, but its object still exists while someone holds
    // a handle to it. TerminateProcess() must not change the exit code of an exited process.
    if (WaitForSingleObject(processHandle, 0) == WAIT_OBJECT_0)
    {
        static_cast<void>(CloseHandle(processHandle));
        return;
    }

    if (TerminateProcess(processHandle, EXIT_FAILURE) == FALSE)
    {
        const DWORD error = GetLastError();
        LOGE(log << "TerminateProcess failed for PID " << pid << ", error=" << error);
        static_cast<void>(CloseHandle(processHandle));
        return;
    }

    // TerminateProcess() only requests termination; it returns immediately. Wait until the
    // process has actually terminated. The process exit itself is detected and reported by
    // WinExit (see SetupTrackingHook()).
    const DWORD waitResult = WaitForSingleObject(processHandle, terminateWaitTimeoutMs);
    if (waitResult != WAIT_OBJECT_0)
    {
        if (waitResult == WAIT_FAILED)
        {
            const DWORD error = GetLastError();
            LOGE(log << "WaitForSingleObject failed for PID " << pid << ", error=" << error);
        }
        else
        {
            // WAIT_TIMEOUT: the process has not terminated yet; its exit will be reported
            // by WinExit.
            LOGW(log << "WaitForSingleObject timed out for PID " << pid << ".");
        }
    }

    static_cast<void>(CloseHandle(processHandle));
}

} // namespace dncdbg

#endif // _WIN32
