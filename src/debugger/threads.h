// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef DEBUGGER_THREADS_H
#define DEBUGGER_THREADS_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/protocol.h"
#include "types/types.h"
#include <string>
#include <vector>

namespace DNCDbg::Threads
{

[[nodiscard]] ThreadId GetId(ICorDebugThread *pThread);

void SetLastStoppedThread(ICorDebugThread *pThread);
void SetLastStoppedThread(ICorDebugProcess *pProcess, ThreadId threadId);
void InvalidateLastStoppedThread();
[[nodiscard]] ThreadId GetLastStoppedThreadId();

void Add(ICorDebugThread *pThread, ThreadId threadId);
void SetProcessAttached(bool attached);
void ChangeName(ICorDebugThread *pThread);
void Remove(ThreadId threadId);
HRESULT GetThreads(std::vector<Thread> &threads);
// Returns the user thread name, or "<No name>" if the thread is unknown.
[[nodiscard]] std::string GetThreadName(ICorDebugThread *pThread);

// Cleans up the Threads internal state. See CleanupDebugSession() in manageddebugger.cpp.
void Cleanup();

} // namespace DNCDbg::Threads

#endif // DEBUGGER_THREADS_H
