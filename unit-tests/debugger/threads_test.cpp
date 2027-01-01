// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// User threads of the debuggee (src/debugger/threads.cpp): the thread IDs, the user thread names, the last stopped
// thread and the state of the threads of a debug session.
//
// The threads layer reads the thread ID and the object value of a thread through the managed debugging API, which
// the doubles of threads_test_util.h serve, and resolves the user thread name through the walkers, the evaluation
// helpers, the value printer and the breakpoints layer, which are the doubles of threads_test_stub.cpp. The threads
// layer is compiled under the ThreadsTest namespace (see unit-tests/CMakeLists.txt), so the tests share the test
// executable with the tests of the other debugger layers, which double the threads layer.
//
// The threads layer keeps its state in process-wide variables, so the fixture clears the state before and after
// every test, and every test starts and ends with the doubles set to their default results.

#include "debugger/threads.h"
#include "unit-tests/debugger/threads_test_util.h"
#include <deque>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace
{

namespace Threads = DNCDbg::Threads;

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::Thread;
using DNCDbg::ThreadId;

using ThreadsTestUtil::FakeProcess;
using ThreadsTestUtil::FakeThread;
using ThreadsTestUtil::FakeValue;
using ThreadsTestUtil::GetStub;
using ThreadsTestUtil::ThreadsStub;

// The thread IDs of the threads under test. The Win32 thread ID 0 is the invalid value of a thread ID, so the
// threads of the tests have positive IDs.
constexpr DWORD firstThreadId = 10;
constexpr DWORD secondThreadId = 20;
constexpr DWORD thirdThreadId = 30;

// The thread ID of a thread that the threads layer does not track.
constexpr DWORD unknownThreadId = 40;

// The thread ID of a thread that the caller already has in the list it passes to GetThreads(), so a test checks
// that the threads layer appends the tracked threads to the threads of the caller.
constexpr DWORD callerThreadId = 99;

// The member of the thread object that keeps the user thread name, and the other members of the object that the
// walk visits before and after it.
constexpr const char *pNameMember = "_name";
constexpr const char *pFirstMember = "_managedId";
constexpr const char *pLastMember = "_priority";

// The user thread names of the threads under test.
constexpr const char *pFirstThreadName = "Worker";
constexpr const char *pSecondThreadName = "Timer";
constexpr const char *pNewThreadName = "Renamed";
constexpr const char *pCallerThreadName = "Caller thread";

// The name that the threads layer reports for a thread without a user thread name, and the name that it reports
// instead for the first thread of a launch, because the debugger shows that thread as the main thread.
constexpr const char *pNoThreadName = "<No name>";
constexpr const char *pMainThreadName = "Main Thread";

// -----------------------------------------------------------------------------
// Helpers
// -----------------------------------------------------------------------------

// The fixture of the threads tests. The threads layer and the doubles of the layers that resolve the user thread
// name are shared by the tests, so every test starts and ends with the state cleared.
class ThreadsLayerTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = ThreadsStub{};
        // The member walk reports the value of the `_name` field of a thread object, which the value printer prints
        // as the user thread name of the thread.
        GetStub().pMemberValue = &m_nameValue;
        Threads::Cleanup();
        Threads::SetProcessAttached(false);
    }

    void TearDown() override
    {
        Threads::Cleanup();
        Threads::SetProcessAttached(false);
        GetStub() = ThreadsStub{};
    }

  public:

    // Creates a thread of the debuggee with the given ID and the object value that the user thread name of the
    // thread is resolved through, and returns the thread without registering it in the threads layer. The fixture
    // owns the doubles, so a pointer to a thread stays valid while the test creates more threads.
    FakeThread &MakeThread(DWORD threadId)
    {
        m_threads.emplace_back(threadId);
        FakeThread &thread = m_threads.back();

        m_threadObjects.emplace_back();
        thread.pObject = &m_threadObjects.back();

        return thread;
    }

    // Sets the user thread name that the name resolution reports for a thread: the member walk reports the `_name`
    // field of the thread object, whose value the value printer prints as `threadName`. The name is resolved when
    // the threads layer registers or renames a thread, so a test sets the name before the call it checks.
    void SetThreadName(const std::string &threadName)
    {
        GetStub().stringValue = threadName;
        GetStub().dereferencedValueIsNull = FALSE;
    }

    // Reports the `_name` field of the thread object as a null reference, the same way as the managed debugging API
    // reports a thread without a user thread name.
    void SetUnnamedThread()
    {
        GetStub().stringValue.clear();
        GetStub().dereferencedValueIsNull = TRUE;
    }

    // Registers a thread of the debuggee with the given ID and the given user thread name in the threads layer.
    FakeThread &AddThread(DWORD threadId, const std::string &threadName)
    {
        FakeThread &thread = MakeThread(threadId);
        SetThreadName(threadName);
        Threads::Add(&thread, ThreadId{threadId});
        return thread;
    }

    // Registers the main thread of a launch. The first thread of a launch reports the main thread name, so the
    // tests that check the user thread name of another thread start with the main thread registered.
    void AddMainThread()
    {
        FakeThread &thread = MakeThread(firstThreadId);
        SetUnnamedThread();
        Threads::Add(&thread, ThreadId{firstThreadId});
    }

    // Returns the threads that the threads layer reports, in the order it reports them.
    [[nodiscard]] std::vector<Thread> GetThreads()
    {
        std::vector<Thread> threads;
        EXPECT_EQ(Threads::GetThreads(threads), S_OK);
        return threads;
    }

    // Returns the IDs of the threads that the threads layer reports, in the order it reports them.
    [[nodiscard]] std::vector<ThreadId> GetThreadIds()
    {
        std::vector<ThreadId> threadIds;
        for (const Thread &thread : GetThreads())
        {
            threadIds.push_back(thread.id);
        }

        return threadIds;
    }

    // Returns the number of references to the value of the `_name` field of the thread objects, which the member walk
    // reports for the name member.
    [[nodiscard]] ULONG GetNameValueRefCount() const
    {
        return m_nameValue.m_refCount;
    }

  private:

    // The value of the `_name` field of a thread object, which the member walk reports for the name member.
    FakeValue m_nameValue;

    // The threads of the debuggee and their object values. The containers are std::deque, because the tests keep
    // pointers to the threads while more threads are created.
    std::deque<FakeThread> m_threads;
    std::deque<FakeValue> m_threadObjects;
};

// -----------------------------------------------------------------------------
// GetId()
// -----------------------------------------------------------------------------

// The thread ID of a thread is the ID that the managed debugging API reports for the thread.
TEST_F(ThreadsLayerTest, GetIdReportsThreadId)
{
    FakeThread &thread = MakeThread(firstThreadId);

    EXPECT_EQ(Threads::GetId(&thread), ThreadId{firstThreadId});
    EXPECT_EQ(thread.getIdCalls, 1U);
}

// A thread that the debugger does not have has no thread ID.
TEST_F(ThreadsLayerTest, GetIdReportsInvalidForNullThread)
{
    EXPECT_EQ(Threads::GetId(nullptr), ThreadId::Invalid);
}

// A thread whose ID cannot be read has no thread ID.
TEST_F(ThreadsLayerTest, GetIdReportsInvalidWhenIdCannotBeRead)
{
    FakeThread &thread = MakeThread(firstThreadId);
    thread.getIdResult = E_FAIL;

    EXPECT_EQ(Threads::GetId(&thread), ThreadId::Invalid);
}

// The Win32 thread ID 0 is the invalid value of a thread ID, so a thread that reports it has no thread ID.
TEST_F(ThreadsLayerTest, GetIdReportsInvalidForZeroThreadId)
{
    FakeThread &thread = MakeThread(0);

    EXPECT_EQ(Threads::GetId(&thread), ThreadId::Invalid);
}

// -----------------------------------------------------------------------------
// Last stopped thread
// -----------------------------------------------------------------------------

// A debug session without a stop has no last stopped thread, so the debugger reports all threads.
TEST_F(ThreadsLayerTest, LastStoppedThreadIsAllThreadsWithoutStop)
{
    EXPECT_EQ(Threads::GetLastStoppedThreadId(), ThreadId::AllThreads);
}

// The thread that stopped the debuggee is the last stopped thread of the session, and the breakpoints layer
// resolves the IL offset of the stop in that thread.
TEST_F(ThreadsLayerTest, SetLastStoppedThreadReportsThreadId)
{
    FakeThread &thread = MakeThread(firstThreadId);

    Threads::SetLastStoppedThread(&thread);

    EXPECT_EQ(Threads::GetLastStoppedThreadId(), ThreadId{firstThreadId});
    EXPECT_EQ(GetStub().lastStoppedIlOffsetThreads, (std::vector<ICorDebugThread *>{&thread}));
}

// A thread that the debugger knows nothing about (a null thread or a thread without an ID) is reported as all
// threads, and the breakpoints layer has no thread to resolve the IL offset of the stop in.
TEST_F(ThreadsLayerTest, SetLastStoppedThreadReportsAllThreadsForUnknownThread)
{
    Threads::SetLastStoppedThread(nullptr);
    EXPECT_EQ(Threads::GetLastStoppedThreadId(), ThreadId::AllThreads);

    FakeThread &thread = MakeThread(firstThreadId);
    thread.getIdResult = E_FAIL;
    Threads::SetLastStoppedThread(&thread);
    EXPECT_EQ(Threads::GetLastStoppedThreadId(), ThreadId::AllThreads);

    EXPECT_EQ(GetStub().lastStoppedIlOffsetThreads, (std::vector<ICorDebugThread *>{nullptr, &thread}));
}

// A stop of another thread replaces the last stopped thread of the debug session.
TEST_F(ThreadsLayerTest, SetLastStoppedThreadReplacesPreviousThread)
{
    FakeThread &firstThread = MakeThread(firstThreadId);
    FakeThread &secondThread = MakeThread(secondThreadId);

    Threads::SetLastStoppedThread(&firstThread);
    ASSERT_EQ(Threads::GetLastStoppedThreadId(), ThreadId{firstThreadId});

    Threads::SetLastStoppedThread(&secondThread);
    EXPECT_EQ(Threads::GetLastStoppedThreadId(), ThreadId{secondThreadId});
    EXPECT_EQ(GetStub().lastStoppedIlOffsetThreads, (std::vector<ICorDebugThread *>{&firstThread, &secondThread}));
}

// The last stopped thread of the debug session is invalidated when the thread exits or the process resumes, so the
// debugger reports all threads.
TEST_F(ThreadsLayerTest, InvalidateLastStoppedThreadReportsAllThreads)
{
    FakeThread &thread = MakeThread(firstThreadId);
    Threads::SetLastStoppedThread(&thread);
    ASSERT_EQ(Threads::GetLastStoppedThreadId(), ThreadId{firstThreadId});

    Threads::InvalidateLastStoppedThread();

    EXPECT_EQ(Threads::GetLastStoppedThreadId(), ThreadId::AllThreads);
    EXPECT_EQ(GetStub().lastStoppedIlOffsetThreads, (std::vector<ICorDebugThread *>{&thread, nullptr}));
}

// The last stopped thread of a process is the thread of the stopped thread ID, which the threads layer looks up in
// the process, and the breakpoints layer resolves the IL offset of the stop in that thread.
TEST_F(ThreadsLayerTest, SetLastStoppedThreadOfProcessReportsThreadId)
{
    FakeThread &thread = MakeThread(secondThreadId);
    FakeProcess process;
    process.pThread = &thread;

    Threads::SetLastStoppedThread(&process, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetLastStoppedThreadId(), ThreadId{secondThreadId});
    EXPECT_EQ(process.getThreadRequests, (std::vector<DWORD>{secondThreadId}));
    EXPECT_EQ(GetStub().lastStoppedIlOffsetThreads, (std::vector<ICorDebugThread *>{&thread}));
}

// A thread that the process does not have has already exited, so the last stopped thread is unknown and the
// breakpoints layer has no thread to resolve the IL offset of the stop in.
TEST_F(ThreadsLayerTest, SetLastStoppedThreadOfProcessReportsAllThreadsWhenThreadIsGone)
{
    FakeProcess process;
    process.getThreadResult = E_FAIL;

    Threads::SetLastStoppedThread(&process, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetLastStoppedThreadId(), ThreadId::AllThreads);
    EXPECT_EQ(process.getThreadRequests, (std::vector<DWORD>{secondThreadId}));
    EXPECT_EQ(GetStub().lastStoppedIlOffsetThreads, (std::vector<ICorDebugThread *>{nullptr}));
}

// A thread whose ID cannot be read has no thread ID, so the last stopped thread is unknown even when the process
// still reports the thread.
TEST_F(ThreadsLayerTest, SetLastStoppedThreadOfProcessReportsAllThreadsWhenThreadIdCannotBeRead)
{
    FakeThread &thread = MakeThread(secondThreadId);
    thread.getIdResult = E_FAIL;
    FakeProcess process;
    process.pThread = &thread;

    Threads::SetLastStoppedThread(&process, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetLastStoppedThreadId(), ThreadId::AllThreads);
    EXPECT_EQ(process.getThreadRequests, (std::vector<DWORD>{secondThreadId}));
    EXPECT_EQ(GetStub().lastStoppedIlOffsetThreads, (std::vector<ICorDebugThread *>{&thread}));
}

// Without a process the thread of the stopped thread ID cannot be looked up, so the last stopped thread is unknown.
TEST_F(ThreadsLayerTest, SetLastStoppedThreadOfProcessReportsAllThreadsWithoutProcess)
{
    Threads::SetLastStoppedThread(nullptr, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetLastStoppedThreadId(), ThreadId::AllThreads);
    EXPECT_EQ(GetStub().lastStoppedIlOffsetThreads, (std::vector<ICorDebugThread *>{nullptr}));
}

// All threads is not a thread of the process, so the last stopped thread is unknown and the process is not asked
// for a thread.
TEST_F(ThreadsLayerTest, SetLastStoppedThreadOfProcessReportsAllThreadsForAllThreads)
{
    FakeThread &thread = MakeThread(secondThreadId);
    FakeProcess process;
    process.pThread = &thread;

    Threads::SetLastStoppedThread(&process, ThreadId::AllThreads);

    EXPECT_EQ(Threads::GetLastStoppedThreadId(), ThreadId::AllThreads);
    EXPECT_TRUE(process.getThreadRequests.empty());
    EXPECT_EQ(GetStub().lastStoppedIlOffsetThreads, (std::vector<ICorDebugThread *>{nullptr}));
}

// -----------------------------------------------------------------------------
// Add(), GetThreads() and GetThreadName()
// -----------------------------------------------------------------------------

// A registered thread is reported with the thread ID and the user thread name of the thread object.
TEST_F(ThreadsLayerTest, AddRegistersThreadWithUserName)
{
    FakeThread &thread = AddThread(firstThreadId, pFirstThreadName);

    const std::vector<Thread> threads = GetThreads();
    ASSERT_EQ(threads.size(), 1U);
    EXPECT_EQ(threads.at(0).id, ThreadId{firstThreadId});
    EXPECT_EQ(threads.at(0).name, pFirstThreadName);
    EXPECT_EQ(Threads::GetThreadName(&thread), pFirstThreadName);
}

// The user thread name is resolved by walking the members of the thread object in the frame of the thread that
// owns the object, and the walk does not provide the setter data of the members.
TEST_F(ThreadsLayerTest, AddWalksMembersOfThreadObject)
{
    FakeThread &thread = AddThread(firstThreadId, pFirstThreadName);

    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);
    const ThreadsStub::WalkMembersCall &call = GetStub().walkMembersCalls.at(0);
    EXPECT_EQ(call.pInputValue, thread.pObject);
    EXPECT_EQ(call.pThread, &thread);
    EXPECT_EQ(call.frameLevel, FrameLevel{0});
    EXPECT_FALSE(call.provideSetterData);
    EXPECT_EQ(call.specifier, FormatSpecifier::None);
}

// The values that the name resolution reads are released when the resolution is done, so a leaked reference to the
// thread object value or to the value of its `_name` field does not go unnoticed.
TEST_F(ThreadsLayerTest, AddReleasesResolvedThreadValues)
{
    FakeThread &thread = AddThread(firstThreadId, pFirstThreadName);

    ASSERT_NE(thread.pObject, nullptr);
    EXPECT_EQ(thread.pObject->m_refCount, 1U);
    EXPECT_EQ(GetNameValueRefCount(), 1U);
}

// The first thread registered during a launch has no user thread name, so the debugger reports it as the main
// thread.
TEST_F(ThreadsLayerTest, AddReportsMainThreadNameForUnnamedMainThread)
{
    FakeThread &thread = MakeThread(firstThreadId);
    SetUnnamedThread();

    Threads::Add(&thread, ThreadId{firstThreadId});

    EXPECT_EQ(Threads::GetThreadName(&thread), pMainThreadName);
}

// Only the first thread of a launch is the main thread, so the next thread without a user thread name has no name.
TEST_F(ThreadsLayerTest, AddReportsNoNameForUnnamedThreadAfterMainThread)
{
    FakeThread &mainThread = MakeThread(firstThreadId);
    SetUnnamedThread();
    Threads::Add(&mainThread, ThreadId{firstThreadId});

    FakeThread &thread = MakeThread(secondThreadId);
    SetUnnamedThread();
    Threads::Add(&thread, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetThreadName(&mainThread), pMainThreadName);
    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
}

// A main thread with a user thread name keeps the name, so the next thread without a name is not the main thread.
TEST_F(ThreadsLayerTest, AddKeepsUserNameOfMainThread)
{
    FakeThread &mainThread = MakeThread(firstThreadId);
    SetThreadName(pFirstThreadName);
    Threads::Add(&mainThread, ThreadId{firstThreadId});

    FakeThread &thread = MakeThread(secondThreadId);
    SetUnnamedThread();
    Threads::Add(&thread, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetThreadName(&mainThread), pFirstThreadName);
    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
}

// A debuggee process that the debugger attached to has no main thread of a launch, so a thread without a user
// thread name has no name.
TEST_F(ThreadsLayerTest, AddReportsNoNameForUnnamedThreadWhenProcessAttached)
{
    Threads::SetProcessAttached(true);

    FakeThread &thread = AddThread(firstThreadId, pFirstThreadName);
    EXPECT_EQ(Threads::GetThreadName(&thread), pFirstThreadName);

    FakeThread &unnamedThread = MakeThread(secondThreadId);
    SetUnnamedThread();
    Threads::Add(&unnamedThread, ThreadId{secondThreadId});
    EXPECT_EQ(Threads::GetThreadName(&unnamedThread), pNoThreadName);
}

// A thread without a thread ID cannot be tracked, so the threads layer does not resolve the user thread name of the
// thread.
TEST_F(ThreadsLayerTest, AddIgnoresInvalidThreadId)
{
    FakeThread &thread = MakeThread(firstThreadId);

    Threads::Add(&thread, ThreadId::Invalid);

    EXPECT_TRUE(GetThreads().empty());
    EXPECT_TRUE(GetStub().walkMembersCalls.empty());
    EXPECT_EQ(thread.getObjectCalls, 0U);
}

// A thread without a thread object cannot report a user thread name, but the thread is tracked with its ID, and the
// first thread of a launch still reports the main thread name.
TEST_F(ThreadsLayerTest, AddTracksNullThreadWithThreadId)
{
    Threads::Add(nullptr, ThreadId{firstThreadId});

    const std::vector<Thread> threads = GetThreads();
    ASSERT_EQ(threads.size(), 1U);
    EXPECT_EQ(threads.at(0).id, ThreadId{firstThreadId});
    EXPECT_EQ(threads.at(0).name, pMainThreadName);
    EXPECT_TRUE(GetStub().walkMembersCalls.empty());
}

// A thread that the threads layer already tracks keeps its user thread name, so registering the thread again does
// not walk the thread object again.
TEST_F(ThreadsLayerTest, AddKeepsNameOfTrackedThread)
{
    FakeThread &thread = AddThread(firstThreadId, pFirstThreadName);
    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);

    SetThreadName(pNewThreadName);
    Threads::Add(&thread, ThreadId{firstThreadId});

    EXPECT_EQ(Threads::GetThreadName(&thread), pFirstThreadName);
    EXPECT_EQ(GetStub().walkMembersCalls.size(), 1U);
}

// A tracked thread keeps its user thread name in a debug session that the debugger attached to as well, so
// registering the thread again does not walk the thread object again.
TEST_F(ThreadsLayerTest, AddKeepsNameOfTrackedThreadWhenProcessAttached)
{
    Threads::SetProcessAttached(true);
    FakeThread &thread = AddThread(firstThreadId, pFirstThreadName);
    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);

    SetThreadName(pNewThreadName);
    Threads::Add(&thread, ThreadId{firstThreadId});

    EXPECT_EQ(Threads::GetThreadName(&thread), pFirstThreadName);
    EXPECT_EQ(GetStub().walkMembersCalls.size(), 1U);
}

// A tracked thread keeps its user thread name even when the registration is repeated while the main thread of a
// launch is still not assigned: the fast path is not taken while that assignment is pending, so the name of the
// thread is resolved again, but the thread keeps its name and becomes the main thread of the launch.
TEST_F(ThreadsLayerTest, AddKeepsNameOfTrackedThreadWhenMainThreadIsPending)
{
    Threads::SetProcessAttached(true);
    FakeThread &thread = AddThread(firstThreadId, pFirstThreadName);
    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);

    Threads::SetProcessAttached(false);
    SetThreadName(pNewThreadName);
    Threads::Add(&thread, ThreadId{firstThreadId});

    EXPECT_EQ(Threads::GetThreadName(&thread), pFirstThreadName);
    EXPECT_EQ(GetStub().walkMembersCalls.size(), 2U);

    // The tracked thread is the main thread of the launch, so the next thread without a user thread name has no
    // name.
    FakeThread &unnamedThread = MakeThread(secondThreadId);
    SetUnnamedThread();
    Threads::Add(&unnamedThread, ThreadId{secondThreadId});
    EXPECT_EQ(Threads::GetThreadName(&unnamedThread), pNoThreadName);
}

// The thread object is walked until the `_name` field is found, so the members of the object that follow the field
// are not visited.
TEST_F(ThreadsLayerTest, AddStopsMemberWalkAfterNameField)
{
    GetStub().memberNames = {pFirstMember, pNameMember, pLastMember};
    FakeThread &thread = AddThread(firstThreadId, pFirstThreadName);

    EXPECT_EQ(Threads::GetThreadName(&thread), pFirstThreadName);
    EXPECT_EQ(GetStub().offeredMemberNames, (std::vector<std::string>{pFirstMember, pNameMember}));
    EXPECT_EQ(GetStub().getValueCalls, 1U);
}

// The threads are reported in the order of their thread IDs, regardless of the order in which the debuggee created
// them.
TEST_F(ThreadsLayerTest, GetThreadsReportsThreadsOrderedByThreadId)
{
    AddThread(thirdThreadId, pNewThreadName);
    AddThread(firstThreadId, pFirstThreadName);
    AddThread(secondThreadId, pSecondThreadName);

    const std::vector<Thread> threads = GetThreads();
    ASSERT_EQ(threads.size(), 3U);
    EXPECT_EQ(threads.at(0).id, ThreadId{firstThreadId});
    EXPECT_EQ(threads.at(0).name, pFirstThreadName);
    EXPECT_EQ(threads.at(1).id, ThreadId{secondThreadId});
    EXPECT_EQ(threads.at(1).name, pSecondThreadName);
    EXPECT_EQ(threads.at(2).id, ThreadId{thirdThreadId});
    EXPECT_EQ(threads.at(2).name, pNewThreadName);
}

// A debug session without registered threads has no threads.
TEST_F(ThreadsLayerTest, GetThreadsReportsNoThreadsWithoutRegisteredThreads)
{
    EXPECT_TRUE(GetThreads().empty());
}

// The threads that the threads layer reports are appended to the threads of the caller, so a caller can collect the
// threads of several debuggee processes in one list.
TEST_F(ThreadsLayerTest, GetThreadsAppendsToCallerThreads)
{
    AddThread(firstThreadId, pFirstThreadName);

    std::vector<Thread> threads;
    threads.emplace_back(ThreadId{callerThreadId}, pCallerThreadName);
    ASSERT_EQ(Threads::GetThreads(threads), S_OK);

    ASSERT_EQ(threads.size(), 2U);
    EXPECT_EQ(threads.at(0).id, ThreadId{callerThreadId});
    EXPECT_EQ(threads.at(0).name, pCallerThreadName);
    EXPECT_EQ(threads.at(1).id, ThreadId{firstThreadId});
    EXPECT_EQ(threads.at(1).name, pFirstThreadName);
}

// A thread that the threads layer does not track has no user thread name, and the threads layer does not walk the
// thread object of the thread.
TEST_F(ThreadsLayerTest, GetThreadNameReportsNoNameForUnknownThread)
{
    FakeThread &thread = MakeThread(firstThreadId);
    SetThreadName(pFirstThreadName);

    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
    EXPECT_TRUE(GetStub().walkMembersCalls.empty());
    EXPECT_EQ(thread.getObjectCalls, 0U);
}

// A thread without a thread object has no user thread name.
TEST_F(ThreadsLayerTest, GetThreadNameReportsNoNameForNullThread)
{
    EXPECT_EQ(Threads::GetThreadName(nullptr), pNoThreadName);
}

// A thread whose ID cannot be read has no user thread name, since the threads layer cannot look the thread up.
TEST_F(ThreadsLayerTest, GetThreadNameReportsNoNameWhenIdCannotBeRead)
{
    FakeThread &thread = AddThread(firstThreadId, pFirstThreadName);
    thread.getIdResult = E_FAIL;

    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
    // The only walk of the thread object is the walk of the registration.
    EXPECT_EQ(thread.getObjectCalls, 1U);
    EXPECT_EQ(GetStub().walkMembersCalls.size(), 1U);
}

// A thread whose object value cannot be read has no user thread name, and the threads layer does not walk the
// object.
TEST_F(ThreadsLayerTest, AddReportsNoNameWhenThreadObjectCannotBeRead)
{
    AddMainThread();

    FakeThread &thread = MakeThread(secondThreadId);
    thread.getObjectResult = E_FAIL;
    SetThreadName(pFirstThreadName);
    Threads::Add(&thread, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
    // The only walk of the test is the walk of the main thread.
    EXPECT_EQ(GetStub().walkMembersCalls.size(), 1U);
}

// A thread without an object value has no user thread name, and the threads layer does not walk a null object.
TEST_F(ThreadsLayerTest, AddReportsNoNameWhenThreadHasNoObjectValue)
{
    AddMainThread();

    FakeThread &thread = MakeThread(secondThreadId);
    thread.pObject = nullptr;
    SetThreadName(pFirstThreadName);
    Threads::Add(&thread, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
    EXPECT_EQ(thread.getObjectCalls, 1U);
    // The only walk of the test is the walk of the main thread.
    EXPECT_EQ(GetStub().walkMembersCalls.size(), 1U);
}

// The `_name` field is reported without a value, so the thread has no user thread name and the value is not
// dereferenced.
TEST_F(ThreadsLayerTest, AddReportsNoNameWhenNameValueIsNull)
{
    AddMainThread();

    FakeThread &thread = MakeThread(secondThreadId);
    SetThreadName(pFirstThreadName);
    GetStub().pMemberValue = nullptr;
    Threads::Add(&thread, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
    EXPECT_EQ(GetStub().getValueCalls, 2U);
    // The only dereference of the test is the dereference of the `_name` field of the main thread.
    EXPECT_EQ(GetStub().dereferenceAndUnboxValueRequests.size(), 1U);
    EXPECT_TRUE(GetStub().printStringValueRequests.empty());
}

// A thread without a user thread name has a null `_name` field, whose value the threads layer does not print.
TEST_F(ThreadsLayerTest, AddReportsNoNameWhenNameFieldIsNull)
{
    AddMainThread();

    FakeThread &thread = MakeThread(secondThreadId);
    SetUnnamedThread();
    Threads::Add(&thread, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
    // Both threads have a `_name` field, whose null value the value printer never sees.
    EXPECT_EQ(GetStub().dereferenceAndUnboxValueRequests.size(), 2U);
    EXPECT_TRUE(GetStub().printStringValueRequests.empty());
}

// A thread object without the name member (for example, an object of another type) has no user thread name, and the
// walk visits the other members of the object.
TEST_F(ThreadsLayerTest, AddReportsNoNameWhenThreadObjectHasNoNameMember)
{
    AddMainThread();
    GetStub().memberNames = {pFirstMember};

    FakeThread &thread = MakeThread(secondThreadId);
    SetThreadName(pFirstThreadName);
    Threads::Add(&thread, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
    EXPECT_EQ(GetStub().offeredMemberNames, (std::vector<std::string>{pNameMember, pFirstMember}));
    // The only read of a member value is the read of the `_name` field of the main thread.
    EXPECT_EQ(GetStub().getValueCalls, 1U);
}

// The value of the `_name` field cannot be read, so the thread has no user thread name.
TEST_F(ThreadsLayerTest, AddReportsNoNameWhenNameFieldCannotBeRead)
{
    AddMainThread();
    GetStub().getValueResult = E_FAIL;

    FakeThread &thread = MakeThread(secondThreadId);
    SetThreadName(pFirstThreadName);
    Threads::Add(&thread, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
    EXPECT_EQ(GetStub().dereferenceAndUnboxValueRequests.size(), 1U);
    EXPECT_TRUE(GetStub().printStringValueRequests.empty());
}

// The value of the `_name` field cannot be dereferenced, so the thread has no user thread name.
TEST_F(ThreadsLayerTest, AddReportsNoNameWhenNameValueCannotBeDereferenced)
{
    AddMainThread();
    GetStub().dereferenceAndUnboxValueResult = E_FAIL;

    FakeThread &thread = MakeThread(secondThreadId);
    SetThreadName(pFirstThreadName);
    Threads::Add(&thread, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
    EXPECT_TRUE(GetStub().printStringValueRequests.empty());
}

// The value of the `_name` field cannot be printed, so the thread has no user thread name.
TEST_F(ThreadsLayerTest, AddReportsNoNameWhenNameValueCannotBePrinted)
{
    AddMainThread();
    GetStub().printStringValueResult = E_FAIL;

    FakeThread &thread = MakeThread(secondThreadId);
    SetThreadName(pFirstThreadName);
    Threads::Add(&thread, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
    EXPECT_EQ(GetStub().printStringValueRequests.size(), 1U);
}

// The member walk fails before it visits the `_name` field, so the thread has no user thread name.
TEST_F(ThreadsLayerTest, AddReportsNoNameWhenMemberWalkFails)
{
    AddMainThread();
    GetStub().walkMembersResult = E_FAIL;

    FakeThread &thread = MakeThread(secondThreadId);
    SetThreadName(pFirstThreadName);
    Threads::Add(&thread, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
    EXPECT_EQ(GetStub().dereferenceAndUnboxValueRequests.size(), 1U);
    EXPECT_TRUE(GetStub().printStringValueRequests.empty());
}

// -----------------------------------------------------------------------------
// Remove()
// -----------------------------------------------------------------------------

// A thread that exits is no longer tracked, so the debugger does not report the thread and the thread has no user
// thread name.
TEST_F(ThreadsLayerTest, RemoveRemovesThread)
{
    FakeThread &firstThread = AddThread(firstThreadId, pFirstThreadName);
    FakeThread &secondThread = AddThread(secondThreadId, pSecondThreadName);

    Threads::Remove(ThreadId{firstThreadId});

    EXPECT_EQ(GetThreadIds(), (std::vector<ThreadId>{ThreadId{secondThreadId}}));
    EXPECT_EQ(Threads::GetThreadName(&firstThread), pNoThreadName);
    EXPECT_EQ(Threads::GetThreadName(&secondThread), pSecondThreadName);
}

// A thread that the threads layer does not track is not reported either, so removing the thread changes nothing.
TEST_F(ThreadsLayerTest, RemoveIgnoresUnknownThread)
{
    AddThread(firstThreadId, pFirstThreadName);

    Threads::Remove(ThreadId{unknownThreadId});
    Threads::Remove(ThreadId::Invalid);

    EXPECT_EQ(GetThreadIds(), (std::vector<ThreadId>{ThreadId{firstThreadId}}));
}

// A thread that exits and is created again with the same thread ID is tracked again, and the thread reports the
// user thread name of the new thread.
TEST_F(ThreadsLayerTest, AddTracksRemovedThreadAgain)
{
    AddThread(secondThreadId, pSecondThreadName);
    Threads::Remove(ThreadId{secondThreadId});
    ASSERT_TRUE(GetThreads().empty());

    FakeThread &thread = AddThread(secondThreadId, pNewThreadName);

    const std::vector<Thread> threads = GetThreads();
    ASSERT_EQ(threads.size(), 1U);
    EXPECT_EQ(threads.at(0).id, ThreadId{secondThreadId});
    EXPECT_EQ(threads.at(0).name, pNewThreadName);
    EXPECT_EQ(Threads::GetThreadName(&thread), pNewThreadName);
}

// The main thread of a launch stays the main thread after it exits, so the next thread without a user thread name
// is not the main thread.
TEST_F(ThreadsLayerTest, RemoveKeepsMainThreadOfLaunch)
{
    FakeThread &mainThread = MakeThread(firstThreadId);
    SetUnnamedThread();
    Threads::Add(&mainThread, ThreadId{firstThreadId});
    ASSERT_EQ(Threads::GetThreadName(&mainThread), pMainThreadName);

    Threads::Remove(ThreadId{firstThreadId});

    FakeThread &thread = MakeThread(secondThreadId);
    SetUnnamedThread();
    Threads::Add(&thread, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
}

// -----------------------------------------------------------------------------
// ChangeName()
// -----------------------------------------------------------------------------

// The user thread name of a tracked thread is updated when the debuggee names the thread.
TEST_F(ThreadsLayerTest, ChangeNameUpdatesThreadName)
{
    FakeThread &thread = AddThread(firstThreadId, pFirstThreadName);
    ASSERT_EQ(Threads::GetThreadName(&thread), pFirstThreadName);

    SetThreadName(pNewThreadName);
    Threads::ChangeName(&thread);

    EXPECT_EQ(Threads::GetThreadName(&thread), pNewThreadName);
    const std::vector<Thread> threads = GetThreads();
    ASSERT_EQ(threads.size(), 1U);
    EXPECT_EQ(threads.at(0).name, pNewThreadName);
    // The name of the thread is resolved again, so the thread object is walked again.
    EXPECT_EQ(GetStub().walkMembersCalls.size(), 2U);
}

// A thread whose user thread name the debuggee clears has no user thread name.
TEST_F(ThreadsLayerTest, ChangeNameReportsNoNameWhenNameIsCleared)
{
    FakeThread &thread = AddThread(firstThreadId, pFirstThreadName);

    SetUnnamedThread();
    Threads::ChangeName(&thread);

    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
}

// A thread whose object value cannot be read has no user thread name after the debuggee renames the thread, so the
// user thread name of the thread is not kept.
TEST_F(ThreadsLayerTest, ChangeNameReportsNoNameWhenThreadObjectCannotBeRead)
{
    FakeThread &thread = AddThread(firstThreadId, pFirstThreadName);

    thread.getObjectResult = E_FAIL;
    Threads::ChangeName(&thread);

    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
    // The thread object is requested again by the rename, and the member walk is not repeated.
    EXPECT_EQ(thread.getObjectCalls, 2U);
    EXPECT_EQ(GetStub().walkMembersCalls.size(), 1U);
}

// The user thread name of a thread that the threads layer cannot track (a null thread or a thread without an ID)
// is not resolved, so the tracked threads keep their names.
TEST_F(ThreadsLayerTest, ChangeNameIgnoresThreadWithoutId)
{
    AddThread(secondThreadId, pSecondThreadName);
    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);

    FakeThread &thread = MakeThread(firstThreadId);
    thread.getIdResult = E_FAIL;
    Threads::ChangeName(&thread);
    Threads::ChangeName(nullptr);

    EXPECT_EQ(GetThreadIds(), (std::vector<ThreadId>{ThreadId{secondThreadId}}));
    EXPECT_EQ(GetStub().walkMembersCalls.size(), 1U);
    EXPECT_EQ(thread.getObjectCalls, 0U);
}

// -----------------------------------------------------------------------------
// SetProcessAttached() and Cleanup()
// -----------------------------------------------------------------------------

// The cleanup of a debug session drops the tracked threads and the last stopped thread, so the next debug session
// starts without threads, and the next thread of a launch reports the main thread name again.
TEST_F(ThreadsLayerTest, CleanupClearsThreadsAndLastStoppedThread)
{
    FakeThread &thread = AddThread(firstThreadId, pFirstThreadName);
    Threads::SetLastStoppedThread(&thread);

    Threads::Cleanup();

    EXPECT_TRUE(GetThreads().empty());
    EXPECT_EQ(Threads::GetLastStoppedThreadId(), ThreadId::AllThreads);
    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);

    FakeThread &newThread = MakeThread(secondThreadId);
    SetUnnamedThread();
    Threads::Add(&newThread, ThreadId{secondThreadId});
    EXPECT_EQ(Threads::GetThreadName(&newThread), pMainThreadName);
}

// The cleanup of a debug session keeps the mode of the session, which the next attach or launch sets, so a debug
// session that the debugger attached to does not report an unnamed thread as the main thread.
TEST_F(ThreadsLayerTest, CleanupKeepsProcessAttached)
{
    Threads::SetProcessAttached(true);
    AddThread(firstThreadId, pFirstThreadName);

    Threads::Cleanup();

    FakeThread &thread = MakeThread(secondThreadId);
    SetUnnamedThread();
    Threads::Add(&thread, ThreadId{secondThreadId});
    EXPECT_EQ(Threads::GetThreadName(&thread), pNoThreadName);
}

// A launch after an attach reports the first thread without a user thread name as the main thread.
TEST_F(ThreadsLayerTest, SetProcessAttachedReportsMainThreadOfLaunch)
{
    Threads::SetProcessAttached(true);
    AddThread(firstThreadId, pFirstThreadName);
    Threads::Cleanup();

    Threads::SetProcessAttached(false);
    FakeThread &thread = MakeThread(secondThreadId);
    SetUnnamedThread();
    Threads::Add(&thread, ThreadId{secondThreadId});

    EXPECT_EQ(Threads::GetThreadName(&thread), pMainThreadName);
}

} // unnamed namespace
