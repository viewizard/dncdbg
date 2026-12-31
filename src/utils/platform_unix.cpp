// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef FEATURE_PAL

#if (defined(__APPLE__) && defined(__MACH__))
#include <crt_externs.h>
#else
#include <unistd.h> // extern char **environ; // unistd.h should have this line
#endif

#include "utils/logger.h"
#include "utils/platform.h"
#include <cerrno>
#include <csignal>
#include <ctime>
#include <system_error>

namespace DNCDbg
{

// Function suspends process execution for the specified amount of time (in microseconds).
void USleep(unsigned long usec)
{
    constexpr unsigned long microsecondsPerSecond = 1000000UL;
    constexpr unsigned long nanosecondsPerMicrosecond = 1000UL;

    timespec request{};
    request.tv_sec = static_cast<time_t>(usec / microsecondsPerSecond);
    request.tv_nsec = static_cast<long>((usec % microsecondsPerSecond) * nanosecondsPerMicrosecond);

    // A signal handler may interrupt nanosleep(), so the sleep is resumed for the remaining time.
    timespec remaining{};
    while (nanosleep(&request, &remaining) == -1 && errno == EINTR)
    {
        request = remaining;
    }
}

// Function returns the list of environment variables (like char **environ).
char **GetSystemEnvironment()
{
#if (defined(__APPLE__) && defined(__MACH__))
    return *_NSGetEnviron();
#else
    return environ;
#endif
}

void TerminateChildProcess(pid_t pid)
{
    constexpr unsigned long terminateGracePeriodUsec = 500UL * 1000UL; // 500 ms

    if (kill(pid, SIGTERM) == -1)
    {
        const int error = errno; // Save it before any other libc call can overwrite it.
        // The process may have already exited on its own (ESRCH); the process exit is detected
        // and reported by the platform-specific watcher (see WaitpidHook/MacKqueue).
        if (error != ESRCH)
        {
            LOGE(log << "kill(SIGTERM) failed for PID " << pid << ", errno=" << error << " ("
                     << std::system_category().message(error) << ")");
        }
        return;
    }

    // Give the process a chance to terminate on its own (e.g., to run its signal handlers
    // and flush the output) before escalating to SIGKILL.
    USleep(terminateGracePeriodUsec);

    // Note that kill() reports a not-yet-reaped zombie as an existing process, and SIGKILL has
    // no effect on a zombie, so the escalation is safe in either case. Process exit detection
    // and reporting is done by the platform-specific watcher (see WaitpidHook/MacKqueue),
    // hence the child process is deliberately not reaped here.
    if (kill(pid, 0) == 0 && kill(pid, SIGKILL) == -1)
    {
        const int error = errno; // Save it before any other libc call can overwrite it.
        if (error != ESRCH)
        {
            LOGE(log << "kill(SIGKILL) failed for PID " << pid << ", errno=" << error << " ("
                     << std::system_category().message(error) << ")");
        }
    }
}

} // namespace DNCDbg

#endif // FEATURE_PAL
