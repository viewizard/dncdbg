// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/threads.h"
#include "debugger/breakpoints/breakpoints.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/valueprint.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <mutex>
#include <shared_mutex>
#include <string_view>
#include <utility>

namespace DNCDbg::Threads
{

namespace
{

// The name reported when a thread has no name (also used as the fallback for unknown threads).
constexpr std::string_view noThreadName = "<No name>";

// The name reported for the first user thread added during startup, when the thread has no name.
constexpr std::string_view mainThreadName = "Main Thread";

// A thread ID paired with its user thread name. The threads are kept sorted by ID in a flat container: the thread
// count is small, so contiguous storage is faster (binary search, no per-thread node allocation) and smaller than
// a node-based container. clear() keeps the allocated buffer for the next debug session.
using UserThread = std::pair<ThreadId, std::string>;
using UserThreads = std::vector<UserThread>;

struct State
{
    // Guards the user threads, the main thread ID and the process attached flag.
    std::shared_mutex userThreadsMutex;
    UserThreads userThreads;
    ThreadId mainThread{ThreadId::Invalid};
    bool processAttached{false};

    // The last stopped thread ID is read by the debugger callbacks and the DAP requests, so it is kept
    // as a lock-free value instead of being guarded by a mutex (ThreadId::AllThreads is used for an unknown thread).
    std::atomic<ThreadId> lastStoppedThreadId{ThreadId::AllThreads};
};

State &GetState()
{
    static State state;
    return state;
}

// Returns the position of the thread with the given ID, or the position where the thread should be inserted.
template <typename UserThreadsType>
[[nodiscard]] auto LowerBound(UserThreadsType &userThreads, ThreadId threadId)
{
    return std::lower_bound(userThreads.begin(), userThreads.end(), threadId,
                            [](const UserThread &userThread, ThreadId id) { return userThread.first < id; });
}

void GetThreadNameInternal(ICorDebugThread *pThread, std::string &threadName)
{
    threadName = noThreadName;

    ToRelease<ICorDebugValue> trThreadObject;
    // Note, the thread has no name when the request fails or the thread has no managed object value.
    if (pThread == nullptr || FAILED(pThread->GetObject(&trThreadObject)) || trThreadObject == nullptr)
    {
        return;
    }

    HRESULT hr = S_OK;
    Walkers::WalkMembers(trThreadObject, pThread, FrameLevel{0}, false, FormatSpecifier::None,
                         [&](ICorDebugType *, bool, const std::string &memberName,
                             const Walkers::GetValueCallback &getValue, Walkers::SetterData *, std::string *) -> HRESULT
    {
        // Note, only the field is used here (not the `Name` property), since we can't guarantee code execution
        // (calling the property's getter): this thread can be in an inconsistent state for evaluation, or it could be
        // stopped in optimized code.
        if (memberName != "_name")
        {
            return S_OK;
        }

        ToRelease<ICorDebugValue> trResultValue;
        IfFailRet(getValue(&trResultValue, nullptr));
        if (trResultValue == nullptr)
        {
            return S_CAN_EXIT; // Fast exit from the loop, since the field has no value.
        }

        BOOL isNull = TRUE;
        ToRelease<ICorDebugValue> trValue;
        IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(trResultValue, &trValue, &isNull));
        if (isNull == FALSE)
        {
            IfFailRet(PrintStringValue(trValue, threadName));
        }

        return S_CAN_EXIT; // Fast exit from the loop.
    });
}

} // unnamed namespace

ThreadId GetId(ICorDebugThread *pThread)
{
    if (pThread == nullptr)
    {
        return ThreadId::Invalid;
    }

    DWORD threadId = 0; // invalid value for Win32
    const HRESULT hr = pThread->GetID(&threadId);
    return SUCCEEDED(hr) && threadId != 0 ? ThreadId{threadId} : ThreadId::Invalid;
}

void SetLastStoppedThread(ICorDebugThread *pThread)
{
    Breakpoints::SetLastStoppedIlOffset(pThread);

    // Note, an unknown thread (a null thread or a failed thread ID request) is reported as all threads.
    const ThreadId threadId = GetId(pThread);
    GetState().lastStoppedThreadId.store(threadId ? threadId : ThreadId::AllThreads, std::memory_order_release);
}

void SetLastStoppedThread(ICorDebugProcess *pProcess, ThreadId threadId)
{
    // Must be real thread ID or ThreadId::AllThreads.
    assert(threadId);

    ToRelease<ICorDebugThread> trThread;
    if (threadId != ThreadId::AllThreads && pProcess != nullptr)
    {
        // A failure here means the thread is already gone, so the last stopped thread becomes unknown.
        pProcess->GetThread(static_cast<int>(threadId), &trThread);
    }

    SetLastStoppedThread(trThread);
}

void InvalidateLastStoppedThread()
{
    SetLastStoppedThread(nullptr);
}

ThreadId GetLastStoppedThreadId()
{
    return GetState().lastStoppedThreadId.load(std::memory_order_acquire);
}

void Add(ICorDebugThread *pThread, ThreadId threadId)
{
    if (!threadId)
    {
        return; // The thread ID is unavailable, so the thread can't be tracked.
    }

    State &state = GetState();

    // Fast path for an already tracked thread: its name is kept, so the expensive name lookup is skipped.
    // Only the main thread assignment (the first thread during startup) can still change, so the fast path is
    // taken only when that assignment is not pending.
    {
        const std::shared_lock readLock(state.userThreadsMutex);
        const UserThreads &userThreads = state.userThreads;
        const auto it = LowerBound(userThreads, threadId);
        if (it != userThreads.cend() && it->first == threadId && (state.processAttached || state.mainThread))
        {
            return;
        }
    }

    // The thread name is resolved before taking the lock, since the walk over the thread object's members
    // is the most expensive part of the thread registration.
    std::string threadName;
    GetThreadNameInternal(pThread, threadName);

    const std::unique_lock writeLock(state.userThreadsMutex);

    // The first user thread added during startup is the main thread.
    if (!state.processAttached && !state.mainThread)
    {
        state.mainThread = threadId;
        if (threadName == noThreadName)
        {
            threadName = mainThreadName;
        }
    }

    UserThreads &userThreads = state.userThreads;
    const auto it = LowerBound(userThreads, threadId);
    // Note, an already tracked thread keeps its name, so only a new thread is inserted here.
    if (it == userThreads.end() || it->first != threadId)
    {
        userThreads.emplace(it, threadId, std::move(threadName));
    }
}

void SetProcessAttached(bool attached)
{
    State &state = GetState();
    const std::unique_lock writeLock(state.userThreadsMutex);
    state.processAttached = attached;
}

void ChangeName(ICorDebugThread *pThread)
{
    const ThreadId threadId = GetId(pThread);
    if (!threadId)
    {
        return;
    }

    // The thread name is resolved before taking the lock (see Add()).
    std::string threadName;
    GetThreadNameInternal(pThread, threadName);

    State &state = GetState();
    const std::unique_lock writeLock(state.userThreadsMutex);

    UserThreads &userThreads = state.userThreads;
    const auto it = LowerBound(userThreads, threadId);
    assert(it != userThreads.end() && it->first == threadId);
    if (it != userThreads.end() && it->first == threadId)
    {
        it->second = std::move(threadName);
    }
}

void Remove(ThreadId threadId)
{
    State &state = GetState();
    const std::unique_lock writeLock(state.userThreadsMutex);

    UserThreads &userThreads = state.userThreads;
    const auto it = LowerBound(userThreads, threadId);
    if (it != userThreads.end() && it->first == threadId)
    {
        userThreads.erase(it);
    }
}

HRESULT GetThreads(std::vector<Thread> &threads)
{
    State &state = GetState();
    const std::shared_lock readLock(state.userThreadsMutex);

    const UserThreads &userThreads = state.userThreads;
    threads.reserve(threads.size() + userThreads.size());
    for (const UserThread &userThread : userThreads)
    {
        threads.emplace_back(userThread.first, userThread.second);
    }

    return S_OK;
}

std::string GetThreadName(ICorDebugThread *pThread)
{
    const ThreadId threadId = GetId(pThread);
    if (!threadId)
    {
        return std::string{noThreadName}; // Unknown thread (a null thread or a failed thread ID request).
    }

    State &state = GetState();
    const std::shared_lock readLock(state.userThreadsMutex);

    const UserThreads &userThreads = state.userThreads;
    const auto it = LowerBound(userThreads, threadId);
    if (it != userThreads.cend() && it->first == threadId)
    {
        return it->second;
    }

    return std::string{noThreadName};
}

// Cleans up the Threads internal state. See CleanupDebugSession() in manageddebugger.cpp.
void Cleanup()
{
    State &state = GetState();

    {
        const std::unique_lock writeLock(state.userThreadsMutex);

        // Note, clear() keeps the allocated buffer for the next debug session.
        state.userThreads.clear();
        state.mainThread = ThreadId::Invalid;
        // Note, state.processAttached is not reset here: it is set by ManagedDebugger::Attach()/Launch()
        // for each debug session.
    }

    state.lastStoppedThreadId.store(ThreadId::AllThreads, std::memory_order_release);
}

} // namespace DNCDbg::Threads
