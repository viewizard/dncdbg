// Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UTILS_PLATFORM_H
#define UTILS_PLATFORM_H

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/types.h>
#endif

namespace DNCDbg
{

// Function suspends process execution for the specified amount of time (in microseconds).
void USleep(unsigned long usec);

// Function returns the list of environment variables (like char **environ).
char **GetSystemEnvironment();

// Function terminates the child process with the specified PID.
#ifdef _WIN32
void TerminateChildProcess(DWORD pid);
#else
void TerminateChildProcess(pid_t pid);
#endif

} // namespace DNCDbg

#endif // UTILS_PLATFORM_H
