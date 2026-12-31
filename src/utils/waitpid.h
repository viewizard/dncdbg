// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UTILS_WAITPID_H
#define UTILS_WAITPID_H

#ifdef __linux__

#include <functional>
#include <sys/types.h>

namespace DNCDbg::WaitpidHook
{

void SetupTrackingPID(pid_t pid);
void SetupTrackingHook(pid_t pid, std::function<void(int)> exitProcess);
[[nodiscard]] int GetExitCode() noexcept;
void Cleanup();

} // namespace DNCDbg::WaitpidHook

#endif // __linux__

#endif // UTILS_WAITPID_H
