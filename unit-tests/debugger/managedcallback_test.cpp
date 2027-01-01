// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Managed callbacks of the CLR (src/debugger/managedcallback.cpp): the ICorDebugManagedCallback handler that the
// debugger passes to the managed debugging API, the reference counting and the interface lookup of the handler, the
// callbacks that add the debuggee events to the callbacks queue, and the callbacks that report the debuggee events
// to the debugger layers and to the DAP client.
//
// The managed debugging API is served by the fake debuggee objects of the tests (see managedcallback_test_util.h),
// the debugger layers that the callbacks call are replaced by the doubles of managedcallback_test_stub.cpp and the
// doubles of the callbacks queue tests (see callbacksqueue_test_stub.cpp), and the debug info, module and DAP
// event layers are the real layers of the debugger. The debug info layer is driven by the doubles of
// debuginfo_test_stub.h, and the DAP events are written to the protocol stream, so the tests capture the stream
// and check the messages that the client receives.
//
// The callbacks queue dispatches the queued callbacks on its worker thread, so the tests wait for the worker with
// WaitForStub() and then check the state with CallbacksQueue::IsRunning(), which takes the callbacks mutex and
// therefore returns only after the worker thread has finished the dispatch it was doing.

#include "config/config.h"
#include "debugger/callbacksqueue.h"
#include "debugger/managedcallback.h"
#include "debuginfo/debuginfo.h"
#include "metadata/modules.h"
#include "unit-tests/debugger/callbacksqueue_test_util.h"
#include "unit-tests/debugger/managedcallback_test_util.h"
#include "unit-tests/debuginfo/debuginfo_test_stub.h"
#include "unit-tests/protocol/protocol_test_util.h"
#include "utils/utf.h"
#if (defined(__APPLE__) && defined(__MACH__))
#include "utils/kqueue.h"
#elif defined(__linux__)
#include "utils/waitpid.h"
#endif
#include <cstdint>
#include <deque>
#include <functional>
#include <gtest/gtest.h>
#include <initializer_list>
#include <json/json.hpp>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace
{

using nlohmann::json;

namespace CallbacksQueue = DNCDbg::CallbacksQueue;
namespace Config = DNCDbg::Config;
namespace DebugInfo = DNCDbg::DebugInfo;
namespace Modules = DNCDbg::Modules;

using CallbacksQueueTestUtil::CallbacksQueueStub;
using CallbacksQueueTestUtil::FakeBreakpoint;
using CallbacksQueueTestUtil::GetStub;
using CallbacksQueueTestUtil::GetStubMutex;
using CallbacksQueueTestUtil::NotifyStub;
using CallbacksQueueTestUtil::WaitForStub;

using ManagedCallbackTestUtil::FakeAppDomain;
using ManagedCallbackTestUtil::FakeController;
using ManagedCallbackTestUtil::FakeEval;
using ManagedCallbackTestUtil::FakeFrame;
using ManagedCallbackTestUtil::FakeFunction;
using ManagedCallbackTestUtil::FakeModule;
using ManagedCallbackTestUtil::FakeProcess;
using ManagedCallbackTestUtil::FakeThread;
using ManagedCallbackTestUtil::ManagedCallbackStub;

using ProtocolTestUtil::ParseMessages;
using ProtocolTestUtil::ProtocolMessage;
using ProtocolTestUtil::StdoutCapture;

using DNCDbg::ExceptionCallbackType;
using DNCDbg::ManagedCallback;
using DNCDbg::Module;
using DNCDbg::PDBInfo;
using DNCDbg::Source;
using DNCDbg::SymbolStatus;
using DNCDbg::ThreadId;
using DNCDbg::ToUtf16;
using DNCDbg::WSTRING;

// The thread ID of the fake thread of the tests, and the thread ID that the threads layer reports as the last
// stopped thread. The last stopped thread ID is distinct from the thread ID, so a test checks that the callbacks
// use the last stopped thread that the threads layer reports.
constexpr DWORD testThreadId = 100;
constexpr DWORD otherThreadId = 200;

// The module of the tests: its path and file name, the PDB file of the module and the source files of the PDB.
// The PDB file is registered in the debug info stub by the tests that load the symbols of the module.
constexpr const char *pTestModulePath = "/modules/test.dll";
constexpr const char *pTestModuleFileName = "test.dll";
constexpr const char *pTestPdbPath = "/pdbs/test.pdb";
constexpr const char *pSourceFilePath = "/src/Program.cs";
constexpr const char *pSourceFileName = "Program.cs";
constexpr const char *pSecondSourceFilePath = "/src/Other.cs";
constexpr const char *pSecondSourceFileName = "Other.cs";

// The path of the module of the tests that the debugger treats as the System.Private.CoreLib module.
constexpr const char *pCoreLibModulePath = "/modules/System.Private.CoreLib.dll";
constexpr const char *pCoreLibModuleFileName = "System.Private.CoreLib.dll";

// The MVID of the metadata of the modules of the tests and the module ID that the module layer reports for it.
constexpr GUID testMvid{0x01020304U, 0x0506U, 0x0708U, {0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10}};
constexpr const char *pTestModuleId = "01020304-0506-0708-090a-0b0c0d0e0f10";

// The address and the size of the module of the tests, and the address range that the module layer builds from
// them (every address is padded to 16 hexadecimal digits).
constexpr CORDB_ADDRESS testModuleBaseAddress = DebugInfoTestUtil::firstModAddress;
constexpr uint32_t testModuleSize = 0x2000U;
constexpr const char *pTestModuleAddressRange = "0x0000000010000000-0x0000000010002000";

// The symbol status texts of the module events.
constexpr const char *pSymbolsLoadedText = "Symbols loaded.";
constexpr const char *pSymbolsNotFoundText = "Symbols not found.";

// The source location of the user code frame that the log message callback reports.
constexpr int32_t testSourceLine = 10;
constexpr int32_t testSourceColumn = 5;

// The output text that the debugger reports for the log message of the tests: the debug console does not start a
// new line on its own, so the debugger appends the newline.
constexpr const char *pLogMessageOutput = "Hello from the debuggee!\n";

// Returns the state of the doubles of the managed callback tests, which the managed callbacks call directly.
[[nodiscard]] ManagedCallbackStub &GetManagedStub()
{
    return ManagedCallbackTestUtil::GetStub();
}

// Resets the stub state of the callbacks queue tests, so a test starts from the defaults.
void ResetQueueStub()
{
    const std::scoped_lock lock(GetStubMutex());
    GetStub() = CallbacksQueueStub{};
}

// Checks that the doubles of the debugger layers recorded exactly the given calls, in the given order.
void ExpectCallLog(std::initializer_list<std::string_view> expected)
{
    EXPECT_EQ(GetManagedStub().callLog, std::vector<std::string_view>(expected));
}

// Clears the calls that the doubles of the debugger layers recorded so far, so a test checks the calls of the next
// callback only.
void ClearCallLog()
{
    GetManagedStub().callLog.clear();
}

// -----------------------------------------------------------------------------
// Test fixture
// -----------------------------------------------------------------------------

// A managed callback test with a fake debuggee. The debuggee is a process with a single application domain, a
// thread of the domain and the memory image of the module of the tests. Every test starts with a freshly
// initialized callbacks queue, an empty stub state and the default debugger options, and the queue is shut down
// before the fake debuggee is destroyed.
class ManagedCallbackTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        ResetQueueStub();
        GetManagedStub() = ManagedCallbackStub{};
        DebugInfoTestUtil::GetStub() = DebugInfoTestUtil::DebugInfoStub{};

        // The protocol stream capture requires the normal (non-server) mode, and the debugger UI mode and the
        // numbering options change the event bodies, so every test starts from the documented defaults.
        Config::Initialize({});
        Config::SetServerMode(false);
        Config::SetRunningViaVsDbgUI(false);
        Config::SetLinesStartAt1(true);
        Config::SetColumnsStartAt1(true);
        // Just My Code is enabled in the debugger by default, and it changes the type of the catch handler events
        // only, so the tests that are not about Just My Code run without it.
        Config::SetJustMyCode(false);

#if (defined(__APPLE__) && defined(__MACH__))
        // The exit code of the debuggee comes from the process exit watcher, which the debugger sets up for a
        // debug session. The watcher state is cleared, so the exit code is the default exit code of a session
        // without a process exit.
        DNCDbg::MacKqueue::Cleanup();
#elif defined(__linux__)
        DNCDbg::WaitpidHook::Cleanup();
#endif

        // The module layer and the debug info layer are global state, and the metadata of the fake modules reports
        // the MVID of the tests.
        Modules::Cleanup();
        DebugInfo::Initialize();
        m_metaDataImport.mvid = testMvid;

        // The capture is started after Config::Initialize(), because the rejected environment variable values are
        // reported with output events, which must not mix with the messages emitted by the test.
        m_capture.Start();

        // The fake debuggee is a process with the single application domain of the tests, and the memory of the
        // process holds the image of the module of the tests at the module base address.
        m_appDomain.pProcess = &m_process;
        m_process.appDomains = {&m_appDomain};
        m_process.imageBase = testModuleBaseAddress;
        m_process.image = DebugInfoTestUtil::MakeModuleImage(pTestPdbPath);
        m_thread.pProcess = &m_process;

        // The debugger initializes the callbacks queue for its whole lifetime, so every test does the same.
        CallbacksQueue::Initialize([]
        {
            const std::scoped_lock lock(GetStubMutex());
            ++GetStub().notifyProcessCreatedCount;
            NotifyStub();
        });
    }

    void TearDown() override
    {
        // The worker thread is stopped before the protocol stream is restored: the worker may still dispatch a
        // queued callback and write a stopped event to the stream.
        CallbacksQueue::Shutdown();

        // Restores the debugger options, so a test that changed them does not affect the other tests.
        Config::SetJustMyCode(false);
        Config::SetRunningViaVsDbgUI(false);
        Config::SetLinesStartAt1(true);
        Config::SetColumnsStartAt1(true);
        static_cast<void>(m_capture.Stop());

        // The loaded symbols own the PDB handles that the debug info stub created, so the symbols are released
        // before the stub drops the PDB images.
        DebugInfo::Cleanup();
        Modules::Cleanup();
        DebugInfoTestUtil::GetStub() = DebugInfoTestUtil::DebugInfoStub{};
        GetManagedStub() = ManagedCallbackStub{};
        ResetQueueStub();
    }

    // Waits until the callbacks queue worker thread finishes the dispatch of the queued callback: the predicate
    // reports when the doubles recorded the layer call of the callback, and CallbacksQueue::IsRunning() then takes
    // the callbacks mutex, which is the mutex that the worker thread holds while it dispatches an entry.
    template <typename Predicate>
    void WaitForDispatch(Predicate predicate)
    {
        ASSERT_TRUE(WaitForStub(predicate));
        // The result is not checked: the call only waits for the callbacks mutex.
        CallbacksQueue::IsRunning();
    }

    // Returns the text that the debugger wrote to the protocol stream since the previous call. The capture is
    // restarted for the next messages.
    [[nodiscard]] std::string TakeStreamText()
    {
        const std::string text = m_capture.Stop();
        m_capture.Start();
        return text;
    }

    // Returns the messages that the debugger wrote to the protocol stream since the previous call.
    [[nodiscard]] std::vector<ProtocolMessage> TakeMessages()
    {
        return ParseMessages(TakeStreamText());
    }

    // Checks that the debugger wrote exactly the given events to the protocol stream since the previous call and
    // returns the bodies of the events, in the order the events were written.
    [[nodiscard]] std::vector<json> TakeEventBodies(std::initializer_list<std::string_view> eventNames)
    {
        const std::vector<ProtocolMessage> messages = TakeMessages();
        EXPECT_EQ(messages.size(), eventNames.size());
        std::vector<json> bodies;
        if (messages.size() != eventNames.size())
        {
            return bodies;
        }

        size_t eventIndex = 0;
        for (const std::string_view eventName : eventNames)
        {
            const json &message = messages.at(eventIndex).message;
            EXPECT_EQ(message.value("type", std::string()), "event");
            EXPECT_EQ(message.value("event", std::string()), eventName);
            bodies.push_back(message.value("body", json::object()));
            ++eventIndex;
        }

        return bodies;
    }

    // Checks that the debugger wrote exactly one message with the event `eventName` to the protocol stream since
    // the previous call and returns the body of the event.
    [[nodiscard]] json TakeEventBody(std::string_view eventName)
    {
        const std::vector<json> bodies = TakeEventBodies({eventName});
        return bodies.empty() ? json::object() : bodies.front();
    }

    // Checks that the debugger wrote no message to the protocol stream since the previous call.
    void ExpectNoMessages()
    {
        const std::vector<ProtocolMessage> messages = TakeMessages();
        EXPECT_TRUE(messages.empty()) << messages.size() << " message(s) written";
    }

    // Checks that the debugger wrote the stopped event with the given reason and the thread of the tests to the
    // protocol stream and returns the body of the event.
    [[nodiscard]] json TakeStoppedEventBody(std::string_view reason)
    {
        const json body = TakeEventBody("stopped");
        EXPECT_EQ(body.value("reason", std::string()), reason);
        EXPECT_EQ(body.value("threadId", int32_t{0}), static_cast<int32_t>(testThreadId));
        EXPECT_TRUE(body.value("allThreadsStopped", false));
        return body;
    }

    // Reports an exception callback of the given event type with the given frame and waits until the callbacks
    // queue worker thread dispatches the callback to the breakpoints layer.
    void DispatchException(ICorDebugFrame *pFrame, CorDebugExceptionCallbackType eventType)
    {
        ASSERT_EQ(m_callback.Exception(&m_appDomain, &m_thread, pFrame, 0, eventType, 0), S_OK);
        WaitForDispatch([] { return GetStub().exceptionCalls.size() == 1U; });
    }

    // Returns the event type that the breakpoints layer received for the exception callback that the queue worker
    // thread dispatched. The caller must wait for the dispatch first.
    [[nodiscard]] ExceptionCallbackType TakeExceptionEventType()
    {
        const std::scoped_lock lock(GetStubMutex());
        const CallbacksQueueStub &stub = GetStub();
        EXPECT_EQ(stub.exceptionCalls.size(), 1U);
        return stub.exceptionCalls.empty() ? ExceptionCallbackType::Unknown : stub.exceptionCalls.at(0).eventType;
    }

    // Adds a module of the fake debuggee with the given path, at the address of the module of the tests. When
    // `registerPdb` is set, the PDB file of the module image is registered in the debug info stub, so the debug
    // info layer loads the symbols of the module.
    FakeModule &AddModule(const std::string &modulePath, bool registerPdb = true)
    {
        if (registerPdb)
        {
            DebugInfoTestUtil::AddPdbFile(pTestPdbPath);
        }

        m_modules.emplace_back(m_process);
        FakeModule &module = m_modules.back();
        module.name = ToUtf16(modulePath);
        module.baseAddress = testModuleBaseAddress;
        module.size = testModuleSize;
        module.inMemory = true;
        module.pMetaDataImport = &m_metaDataImport;
        return module;
    }

  public:

    // The fake debuggee: the process, the application domain, the thread of the process, the breakpoint of the
    // thread, the frame of the catch handler of an exception and the function of that frame.
    FakeProcess m_process;
    FakeAppDomain m_appDomain;
    FakeThread m_thread{testThreadId};
    FakeBreakpoint m_breakpoint;
    FakeFrame m_frame;
    FakeFunction m_function;

    // The metadata import of the modules of the fake debuggee and the modules that the tests added.
    MetadataTestUtil::FakeMetaDataImport m_metaDataImport;
    std::deque<FakeModule> m_modules;

    // The capture of the protocol stream, so the tests check the messages that the debugger wrote.
    StdoutCapture m_capture;

    // Number of calls of the notify-process-exited callback of the callback under test.
    int m_processExitedCount{0};

    // The callback under test. The callback reports the process exit to the fixture, so the tests check that the
    // callback notified the debugger about the process exit.
    ManagedCallback m_callback{[this] { ++m_processExitedCount; }};
};

// -----------------------------------------------------------------------------
// IUnknown
// -----------------------------------------------------------------------------

// The callback object counts the references that ICorDebug holds to it: the debugger creates the object without
// references, and the managed debugging API adds the references when it stores the callback object.
TEST_F(ManagedCallbackTest, InitialRefCountIsZero)
{
    EXPECT_EQ(m_callback.GetRefCount(), 0U);
}

TEST_F(ManagedCallbackTest, AddRefCountsReferences)
{
    EXPECT_EQ(m_callback.AddRef(), 1U);
    EXPECT_EQ(m_callback.GetRefCount(), 1U);
    EXPECT_EQ(m_callback.AddRef(), 2U);
    EXPECT_EQ(m_callback.GetRefCount(), 2U);
}

TEST_F(ManagedCallbackTest, ReleaseDropsReferences)
{
    m_callback.AddRef();
    m_callback.AddRef();

    EXPECT_EQ(m_callback.Release(), 1U);
    EXPECT_EQ(m_callback.GetRefCount(), 1U);
    EXPECT_EQ(m_callback.Release(), 0U);
    EXPECT_EQ(m_callback.GetRefCount(), 0U);
}

// Every managed callback interface that the object implements is reported by QueryInterface(), and a successful
// lookup adds a reference to the object.
TEST_F(ManagedCallbackTest, QueryInterfaceReturnsManagedCallback)
{
    void *pInterface = nullptr;
    EXPECT_EQ(m_callback.QueryInterface(IID_ICorDebugManagedCallback, &pInterface), S_OK);
    EXPECT_EQ(pInterface, static_cast<void *>(static_cast<ICorDebugManagedCallback *>(&m_callback)));
    EXPECT_EQ(m_callback.GetRefCount(), 1U);
}

TEST_F(ManagedCallbackTest, QueryInterfaceReturnsManagedCallback2)
{
    void *pInterface = nullptr;
    EXPECT_EQ(m_callback.QueryInterface(IID_ICorDebugManagedCallback2, &pInterface), S_OK);
    EXPECT_EQ(pInterface, static_cast<void *>(static_cast<ICorDebugManagedCallback2 *>(&m_callback)));
    EXPECT_EQ(m_callback.GetRefCount(), 1U);
}

TEST_F(ManagedCallbackTest, QueryInterfaceReturnsManagedCallback3)
{
    void *pInterface = nullptr;
    EXPECT_EQ(m_callback.QueryInterface(IID_ICorDebugManagedCallback3, &pInterface), S_OK);
    EXPECT_EQ(pInterface, static_cast<void *>(static_cast<ICorDebugManagedCallback3 *>(&m_callback)));
    EXPECT_EQ(m_callback.GetRefCount(), 1U);
}

// The IUnknown interface is the managed callback interface of the object, so the pointer is the pointer of the
// first interface that the object implements.
TEST_F(ManagedCallbackTest, QueryInterfaceReturnsIUnknown)
{
    void *pInterface = nullptr;
    EXPECT_EQ(m_callback.QueryInterface(IID_IUnknown, &pInterface), S_OK);
    EXPECT_EQ(pInterface, static_cast<void *>(static_cast<ICorDebugManagedCallback *>(&m_callback)));
    EXPECT_EQ(m_callback.GetRefCount(), 1U);
}

// An interface that the object does not implement is rejected without a reference: the output is cleared, so a
// caller does not keep a pointer that it was given before the call.
TEST_F(ManagedCallbackTest, QueryInterfaceRejectsUnknownInterface)
{
    // An interface identifier that the managed callback object does not implement.
    constexpr GUID unknownInterfaceIid{0x11111111U, 0x2222U, 0x3333U, {0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB}};

    void *pInterface = &m_breakpoint;
    EXPECT_EQ(m_callback.QueryInterface(unknownInterfaceIid, &pInterface), E_NOINTERFACE);
    EXPECT_EQ(pInterface, nullptr);
    EXPECT_EQ(m_callback.GetRefCount(), 0U);
}

TEST_F(ManagedCallbackTest, QueryInterfaceRejectsNullOutput)
{
    EXPECT_EQ(m_callback.QueryInterface(IID_ICorDebugManagedCallback, nullptr), E_POINTER);
    EXPECT_EQ(m_callback.GetRefCount(), 0U);
}

// -----------------------------------------------------------------------------
// ICorDebugManagedCallback: callbacks that the callbacks queue dispatches
// -----------------------------------------------------------------------------

// A breakpoint hit is added to the callbacks queue, and the queue dispatches it to the steppers and breakpoints
// layers and reports the stopped event to the client. The queue entry keeps the debuggee objects alive while the
// callback waits in the queue, and releases them after the dispatch.
TEST_F(ManagedCallbackTest, BreakpointQueuesBreakpointCallback)
{
    ASSERT_EQ(m_callback.Breakpoint(&m_appDomain, &m_thread, &m_breakpoint), S_OK);
    WaitForDispatch([] { return GetStub().breakpointCalls.size() == 1U; });

    {
        const std::scoped_lock lock(GetStubMutex());
        const CallbacksQueueStub &stub = GetStub();
        ASSERT_EQ(stub.stepperBreakpointCalls.size(), 1U);
        EXPECT_EQ(stub.stepperBreakpointCalls.at(0).pAppDomain, &m_appDomain);
        EXPECT_EQ(stub.stepperBreakpointCalls.at(0).pThread, &m_thread);
        ASSERT_EQ(stub.breakpointCalls.size(), 1U);
        EXPECT_EQ(stub.breakpointCalls.at(0).pThread, &m_thread);
        EXPECT_EQ(stub.breakpointCalls.at(0).pBreakpoint, &m_breakpoint);
    }

    EXPECT_EQ(m_appDomain.m_refCount, 1U);
    EXPECT_EQ(m_thread.m_refCount, 1U);
    EXPECT_EQ(m_breakpoint.m_refCount, 1U);

    const json body = TakeStoppedEventBody("breakpoint");
    EXPECT_FALSE(body.contains("hitBreakpointIds"));
    // The debuggee is not resumed: the breakpoint stopped it.
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
}

// A completed step is added to the callbacks queue together with the step reason, and the queue reports the step
// to the steppers layer and the stopped event to the client.
TEST_F(ManagedCallbackTest, StepCompleteQueuesStepCompleteCallback)
{
    ASSERT_EQ(m_callback.StepComplete(&m_appDomain, &m_thread, nullptr, STEP_CALL), S_OK);
    WaitForDispatch([] { return GetStub().stepCompleteCalls.size() == 1U; });

    {
        const std::scoped_lock lock(GetStubMutex());
        const CallbacksQueueStub &stub = GetStub();
        ASSERT_EQ(stub.stepCompleteCalls.size(), 1U);
        EXPECT_EQ(stub.stepCompleteCalls.at(0).pThread, &m_thread);
        EXPECT_EQ(stub.stepCompleteCalls.at(0).reason, STEP_CALL);
    }

    EXPECT_EQ(m_appDomain.m_refCount, 1U);
    EXPECT_EQ(m_thread.m_refCount, 1U);

    static_cast<void>(TakeStoppedEventBody("step"));
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
}

// A break report is added to the callbacks queue, and the queue reports the break to the breakpoints layer with the
// last stopped thread that the threads layer knows about.
TEST_F(ManagedCallbackTest, BreakQueuesBreakCallback)
{
    const ThreadId lastStoppedThreadId{otherThreadId};
    {
        const std::scoped_lock lock(GetStubMutex());
        GetStub().lastStoppedThreadId = lastStoppedThreadId;
    }

    ASSERT_EQ(m_callback.Break(&m_appDomain, &m_thread), S_OK);
    WaitForDispatch([] { return GetStub().breakCalls.size() == 1U; });

    {
        const std::scoped_lock lock(GetStubMutex());
        const CallbacksQueueStub &stub = GetStub();
        ASSERT_EQ(stub.breakCalls.size(), 1U);
        EXPECT_EQ(stub.breakCalls.at(0).pThread, &m_thread);
        EXPECT_EQ(stub.breakCalls.at(0).lastStoppedThreadId, lastStoppedThreadId);
    }

    EXPECT_EQ(m_appDomain.m_refCount, 1U);
    EXPECT_EQ(m_thread.m_refCount, 1U);

    static_cast<void>(TakeStoppedEventBody("pause"));
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
}

// The obsolete exception callback of ICorDebugManagedCallback does not add a callback to the queue: it continues
// the application domain, so the CLR keeps running the debuggee.
TEST_F(ManagedCallbackTest, ObsoleteExceptionContinuesAppDomain)
{
    EXPECT_EQ(m_callback.Exception(&m_appDomain, &m_thread, TRUE), S_OK);

    EXPECT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
    EXPECT_TRUE(m_process.continueCalls.empty());
    ExpectNoMessages();
}

// The callbacks that add an entry to the callbacks queue require the application domain of the callback. Without
// it there is no debuggee object to continue, so the callbacks fail without reporting anything.
TEST_F(ManagedCallbackTest, QueueingCallbacksRejectNullAppDomain)
{
    EXPECT_EQ(m_callback.Breakpoint(nullptr, &m_thread, &m_breakpoint), E_INVALIDARG);
    EXPECT_EQ(m_callback.StepComplete(nullptr, &m_thread, nullptr, STEP_CALL), E_INVALIDARG);
    EXPECT_EQ(m_callback.Break(nullptr, &m_thread), E_INVALIDARG);
    EXPECT_EQ(m_callback.Exception(nullptr, &m_thread, nullptr, 0, DEBUG_EXCEPTION_FIRST_CHANCE, 0), E_INVALIDARG);

    {
        const std::scoped_lock lock(GetStubMutex());
        const CallbacksQueueStub &stub = GetStub();
        EXPECT_TRUE(stub.callLog.empty());
        EXPECT_TRUE(stub.breakpointCalls.empty());
        EXPECT_TRUE(stub.stepCompleteCalls.empty());
        EXPECT_TRUE(stub.breakCalls.empty());
        EXPECT_TRUE(stub.exceptionCalls.empty());
    }

    ExpectNoMessages();
}

// A callback that only continues the debuggee has nothing to continue without the debuggee object of the callback:
// the callback reports that the request is not implemented, and the debuggee stays stopped.
TEST_F(ManagedCallbackTest, ContinueCallbacksRejectNullDebuggee)
{
    EXPECT_EQ(m_callback.LoadClass(nullptr, nullptr), E_NOTIMPL);
    EXPECT_EQ(m_callback.Exception(nullptr, &m_thread, TRUE), E_NOTIMPL);
    EXPECT_EQ(m_callback.DebuggerError(nullptr, E_FAIL, 0), E_NOTIMPL);
    EXPECT_EQ(m_callback.ControlCTrap(nullptr), E_NOTIMPL);

    EXPECT_TRUE(m_appDomain.continueCalls.empty());
    EXPECT_TRUE(m_process.continueCalls.empty());
    EXPECT_TRUE(GetManagedStub().callLog.empty());
    ExpectNoMessages();
}

// During an evaluation the callbacks that add entries to the callbacks queue do not queue the debuggee events: the
// callback continues the application domain, so the evaluation can complete. The debuggee objects of the callback
// are not referenced, since the callback is not added to the queue.
TEST_F(ManagedCallbackTest, BreakpointDuringEvaluationContinuesAppDomain)
{
    GetStub().evalRunning = true;

    EXPECT_EQ(m_callback.Breakpoint(&m_appDomain, &m_thread, &m_breakpoint), S_OK);

    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
    EXPECT_EQ(m_appDomain.m_refCount, 1U);
    EXPECT_EQ(m_thread.m_refCount, 1U);
    EXPECT_EQ(m_breakpoint.m_refCount, 1U);
    {
        const std::scoped_lock lock(GetStubMutex());
        const CallbacksQueueStub &stub = GetStub();
        EXPECT_TRUE(stub.stepperBreakpointCalls.empty());
        EXPECT_TRUE(stub.breakpointCalls.empty());
    }
    ExpectNoMessages();
}

// During an evaluation the step complete, break and exception callbacks do not queue the debuggee events either,
// the same way as the breakpoint callback above: the callbacks continue the application domain, so the evaluation
// can complete. The debuggee objects of the callbacks are not referenced, since the callbacks are not added to the
// queue.
TEST_F(ManagedCallbackTest, StepCompleteBreakAndExceptionDuringEvaluationContinueAppDomain)
{
    GetStub().evalRunning = true;

    EXPECT_EQ(m_callback.StepComplete(&m_appDomain, &m_thread, nullptr, STEP_CALL), S_OK);
    EXPECT_EQ(m_callback.Break(&m_appDomain, &m_thread), S_OK);
    EXPECT_EQ(m_callback.Exception(&m_appDomain, &m_thread, &m_frame, 0, DEBUG_EXCEPTION_FIRST_CHANCE, 0), S_OK);

    // Every callback continued the application domain once.
    ASSERT_EQ(m_appDomain.continueCalls.size(), 3U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
    EXPECT_EQ(m_appDomain.continueCalls.at(1), 0);
    EXPECT_EQ(m_appDomain.continueCalls.at(2), 0);
    EXPECT_EQ(m_appDomain.m_refCount, 1U);
    EXPECT_EQ(m_thread.m_refCount, 1U);
    // The exception callback did not read the frame, since the callback was not added to the queue.
    EXPECT_EQ(m_frame.getFunctionCalls, 0);
    {
        const std::scoped_lock lock(GetStubMutex());
        const CallbacksQueueStub &stub = GetStub();
        EXPECT_TRUE(stub.stepCompleteCalls.empty());
        EXPECT_TRUE(stub.breakCalls.empty());
        EXPECT_TRUE(stub.exceptionCalls.empty());
    }
    ExpectNoMessages();
}

// The event types of the exception callbacks are mapped to the exception callback types of the debugger, and the
// breakpoints layer receives the mapped type together with the thread of the exception.
TEST_F(ManagedCallbackTest, ExceptionReportsFirstChance)
{
    DispatchException(nullptr, DEBUG_EXCEPTION_FIRST_CHANCE);

    {
        const std::scoped_lock lock(GetStubMutex());
        const CallbacksQueueStub &stub = GetStub();
        ASSERT_EQ(stub.exceptionCalls.size(), 1U);
        EXPECT_EQ(stub.exceptionCalls.at(0).pThread, &m_thread);
    }
    EXPECT_EQ(TakeExceptionEventType(), ExceptionCallbackType::FirstChance);

    EXPECT_EQ(m_appDomain.m_refCount, 1U);
    EXPECT_EQ(m_thread.m_refCount, 1U);

    static_cast<void>(TakeStoppedEventBody("exception"));
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
}

TEST_F(ManagedCallbackTest, ExceptionReportsUserFirstChance)
{
    DispatchException(nullptr, DEBUG_EXCEPTION_USER_FIRST_CHANCE);
    EXPECT_EQ(TakeExceptionEventType(), ExceptionCallbackType::UserFirstChance);
}

TEST_F(ManagedCallbackTest, ExceptionReportsUnhandled)
{
    DispatchException(nullptr, DEBUG_EXCEPTION_UNHANDLED);
    EXPECT_EQ(TakeExceptionEventType(), ExceptionCallbackType::Unhandled);
}

TEST_F(ManagedCallbackTest, ExceptionReportsCatchHandler)
{
    m_frame.pFunction = &m_function;
    m_function.jmcStatus = TRUE;

    DispatchException(&m_frame, DEBUG_EXCEPTION_CATCH_HANDLER_FOUND);
    // Just My Code is disabled, so the catch handler is reported without the Just My Code status of the frame.
    EXPECT_EQ(TakeExceptionEventType(), ExceptionCallbackType::CatchHandlerFound);
}

// With Just My Code enabled, the catch handler of a user code method is reported as a user catch handler.
TEST_F(ManagedCallbackTest, ExceptionReportsUserCatchHandlerForUserCode)
{
    Config::SetJustMyCode(true);
    m_frame.pFunction = &m_function;
    m_function.jmcStatus = TRUE;

    DispatchException(&m_frame, DEBUG_EXCEPTION_CATCH_HANDLER_FOUND);
    EXPECT_EQ(TakeExceptionEventType(), ExceptionCallbackType::UserCatchHandlerFound);
    EXPECT_EQ(m_frame.getFunctionCalls, 1);
}

// The catch handler of a method that is not user code is reported as a catch handler, even with Just My Code
// enabled.
TEST_F(ManagedCallbackTest, ExceptionReportsCatchHandlerForNonUserCode)
{
    Config::SetJustMyCode(true);
    m_frame.pFunction = &m_function;
    m_function.jmcStatus = FALSE;

    DispatchException(&m_frame, DEBUG_EXCEPTION_CATCH_HANDLER_FOUND);
    EXPECT_EQ(TakeExceptionEventType(), ExceptionCallbackType::CatchHandlerFound);
}

// A catch handler without a frame cannot be checked for the Just My Code status, so it is reported as a catch
// handler.
TEST_F(ManagedCallbackTest, ExceptionReportsCatchHandlerWithoutFrame)
{
    Config::SetJustMyCode(true);

    DispatchException(nullptr, DEBUG_EXCEPTION_CATCH_HANDLER_FOUND);
    EXPECT_EQ(TakeExceptionEventType(), ExceptionCallbackType::CatchHandlerFound);
}

// A method without the Just My Code interface is reported as a catch handler.
TEST_F(ManagedCallbackTest, ExceptionReportsCatchHandlerWithoutJMCInterface)
{
    Config::SetJustMyCode(true);
    m_frame.pFunction = &m_function;
    m_function.supportsFunction2 = false;

    DispatchException(&m_frame, DEBUG_EXCEPTION_CATCH_HANDLER_FOUND);
    EXPECT_EQ(TakeExceptionEventType(), ExceptionCallbackType::CatchHandlerFound);
}

// A failed function request fails the Just My Code status check, so the catch handler is reported as a catch
// handler.
TEST_F(ManagedCallbackTest, ExceptionReportsCatchHandlerWhenFrameFunctionFails)
{
    Config::SetJustMyCode(true);
    m_frame.pFunction = &m_function;
    m_frame.getFunctionResult = E_FAIL;

    DispatchException(&m_frame, DEBUG_EXCEPTION_CATCH_HANDLER_FOUND);
    EXPECT_EQ(TakeExceptionEventType(), ExceptionCallbackType::CatchHandlerFound);
}

// A failed Just My Code status request is reported as a catch handler.
TEST_F(ManagedCallbackTest, ExceptionReportsCatchHandlerWhenJMCStatusFails)
{
    Config::SetJustMyCode(true);
    m_frame.pFunction = &m_function;
    m_function.getJMCStatusResult = E_FAIL;

    DispatchException(&m_frame, DEBUG_EXCEPTION_CATCH_HANDLER_FOUND);
    EXPECT_EQ(TakeExceptionEventType(), ExceptionCallbackType::CatchHandlerFound);
}

// The frame of the exception is checked for the Just My Code status of its method only when Just My Code is
// enabled.
TEST_F(ManagedCallbackTest, ExceptionDoesNotReadFrameWithoutJustMyCode)
{
    Config::SetJustMyCode(false);
    m_frame.pFunction = &m_function;

    DispatchException(&m_frame, DEBUG_EXCEPTION_CATCH_HANDLER_FOUND);
    EXPECT_EQ(TakeExceptionEventType(), ExceptionCallbackType::CatchHandlerFound);
    EXPECT_EQ(m_frame.getFunctionCalls, 0);
}

// -----------------------------------------------------------------------------
// ICorDebugManagedCallback: evaluation and process callbacks
// -----------------------------------------------------------------------------

// A completed evaluation is reported to the evaluation waiter together with the evaluation object, and the
// callback does not add an entry to the callbacks queue.
TEST_F(ManagedCallbackTest, EvalCompleteReportsEvaluationToEvalWaiter)
{
    FakeEval eval;

    EXPECT_EQ(m_callback.EvalComplete(nullptr, &m_thread, &eval), S_OK);

    const ManagedCallbackStub &stub = GetManagedStub();
    ASSERT_EQ(stub.evalCompleteCalls.size(), 1U);
    EXPECT_EQ(stub.evalCompleteCalls.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.evalCompleteCalls.at(0).pEval, &eval);
    // The evaluation waiter is notified directly, so the debuggee is not resumed by the callback itself, and the
    // callback keeps no reference to the debuggee objects that it reports.
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
    EXPECT_TRUE(m_process.continueCalls.empty());
    EXPECT_EQ(m_thread.m_refCount, 1U);
    EXPECT_EQ(eval.m_refCount, 1U);
    ExpectNoMessages();
}

// An evaluation that threw an exception is reported to the evaluation waiter the same way as a completed
// evaluation: the waiter reads the result of the evaluation object.
TEST_F(ManagedCallbackTest, EvalExceptionReportsEvaluationToEvalWaiter)
{
    FakeEval eval;

    EXPECT_EQ(m_callback.EvalException(nullptr, &m_thread, &eval), S_OK);

    const ManagedCallbackStub &stub = GetManagedStub();
    ASSERT_EQ(stub.evalCompleteCalls.size(), 1U);
    EXPECT_EQ(stub.evalCompleteCalls.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.evalCompleteCalls.at(0).pEval, &eval);
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
    EXPECT_EQ(m_thread.m_refCount, 1U);
    EXPECT_EQ(eval.m_refCount, 1U);
    ExpectNoMessages();
}

// The process creation callback is added to the callbacks queue for the first application domain of the process,
// and the queue invokes the notify-process-created callback of the debugger and continues the debuggee.
TEST_F(ManagedCallbackTest, CreateProcessQueuesCreateProcessCallback)
{
    ASSERT_EQ(m_callback.CreateProcess(&m_process), S_OK);
    WaitForDispatch([] { return GetStub().notifyProcessCreatedCount == 1; });

    {
        const std::scoped_lock lock(GetStubMutex());
        EXPECT_EQ(GetStub().notifyProcessCreatedCount, 1);
    }

    // The queue entry released the application domain that it kept alive while the callback waited in the queue,
    // and the queue continued the debuggee after the notification.
    EXPECT_EQ(m_appDomain.m_refCount, 1U);
    EXPECT_EQ(m_process.m_refCount, 1U);
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
    EXPECT_TRUE(m_process.continueCalls.empty());
    ExpectNoMessages();
}

// The debugger keeps a single application domain per process, so the process creation callback uses the first
// domain of the process enumeration.
TEST_F(ManagedCallbackTest, CreateProcessQueuesFirstAppDomain)
{
    FakeAppDomain otherAppDomain;
    otherAppDomain.pProcess = &m_process;
    m_process.appDomains = {&otherAppDomain, &m_appDomain};

    ASSERT_EQ(m_callback.CreateProcess(&m_process), S_OK);
    WaitForDispatch([] { return GetStub().notifyProcessCreatedCount == 1; });

    ASSERT_EQ(otherAppDomain.continueCalls.size(), 1U);
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
    EXPECT_EQ(otherAppDomain.m_refCount, 1U);
    EXPECT_EQ(m_appDomain.m_refCount, 1U);
}

// A process without an application domain cannot be reported through the queue: the callback continues the
// process, so the CLR does not keep the debuggee stopped.
TEST_F(ManagedCallbackTest, CreateProcessWithoutAppDomainContinuesProcess)
{
    m_process.appDomains.clear();

    EXPECT_EQ(m_callback.CreateProcess(&m_process), S_OK);

    {
        const std::scoped_lock lock(GetStubMutex());
        EXPECT_EQ(GetStub().notifyProcessCreatedCount, 0);
    }

    ASSERT_EQ(m_process.continueCalls.size(), 1U);
    EXPECT_EQ(m_process.continueCalls.at(0), 0);
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
    ExpectNoMessages();
}

// A failed application domain enumeration of the process creation callback continues the process.
TEST_F(ManagedCallbackTest, CreateProcessContinuesProcessWhenEnumerationFails)
{
    m_process.enumerateAppDomainsResult = E_FAIL;

    EXPECT_EQ(m_callback.CreateProcess(&m_process), S_OK);

    ASSERT_EQ(m_process.continueCalls.size(), 1U);
    EXPECT_EQ(m_process.continueCalls.at(0), 0);
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
    ExpectNoMessages();
}

// A failed application domain lookup of the process creation callback continues the process.
TEST_F(ManagedCallbackTest, CreateProcessContinuesProcessWhenNextFails)
{
    m_process.appDomainEnum.nextResult = E_FAIL;

    EXPECT_EQ(m_callback.CreateProcess(&m_process), S_OK);

    ASSERT_EQ(m_process.continueCalls.size(), 1U);
    EXPECT_EQ(m_process.continueCalls.at(0), 0);
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
    ExpectNoMessages();
}

// During an evaluation the managed callbacks must not queue the debuggee events: the process creation callback
// continues the application domain, so the evaluation can complete.
TEST_F(ManagedCallbackTest, CreateProcessDuringEvaluationContinuesAppDomain)
{
    GetStub().evalRunning = true;

    EXPECT_EQ(m_callback.CreateProcess(&m_process), S_OK);

    {
        const std::scoped_lock lock(GetStubMutex());
        EXPECT_EQ(GetStub().notifyProcessCreatedCount, 0);
    }

    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
    EXPECT_TRUE(m_process.continueCalls.empty());
    ExpectNoMessages();
}

// The process exit callback reports the exit code of the debuggee to the client, notifies the debugger about the
// process exit and reports the end of the debug session.
TEST_F(ManagedCallbackTest, ExitProcessReportsProcessExit)
{
    EXPECT_EQ(m_callback.ExitProcess(&m_process), S_OK);

    const std::vector<json> bodies = TakeEventBodies({"exited", "terminated"});
    ASSERT_EQ(bodies.size(), 2U);
    // The platform exit code source has no exit code for the debuggee of the tests (the process exit watcher is not
    // tracking a process and the fake process does not report a process handle), so the default exit code is
    // reported.
    EXPECT_EQ(bodies.at(0).value("exitCode", -1), 0);
    EXPECT_TRUE(bodies.at(1).empty());

    // A running evaluation will never complete after the process exit, so the evaluation waiter releases the
    // waiting thread.
    const ManagedCallbackStub &stub = GetManagedStub();
    ASSERT_EQ(stub.evalCompleteCalls.size(), 1U);
    EXPECT_EQ(stub.evalCompleteCalls.at(0).pThread, nullptr);
    EXPECT_EQ(stub.evalCompleteCalls.at(0).pEval, nullptr);

    EXPECT_EQ(m_processExitedCount, 1);
}

// The debugger is notified about the process exit between the exited and the terminated events of the client.
TEST_F(ManagedCallbackTest, ExitProcessNotifiesProcessExitBetweenEvents)
{
    std::string textBeforeNotify;
    ManagedCallback callback([&]
    {
        textBeforeNotify = m_capture.Stop();
        m_capture.Start();
    });

    EXPECT_EQ(callback.ExitProcess(&m_process), S_OK);

    const std::vector<ProtocolMessage> messagesBeforeNotify = ParseMessages(textBeforeNotify);
    ASSERT_EQ(messagesBeforeNotify.size(), 1U);
    EXPECT_EQ(messagesBeforeNotify.at(0).message.value("event", std::string()), "exited");
    EXPECT_TRUE(TakeEventBody("terminated").empty());
}

// The process exit is reported even while an evaluation is running: the exit is the only report that the client
// gets for the debuggee, and the evaluation waiter must release the waiting thread.
TEST_F(ManagedCallbackTest, ExitProcessDuringEvaluationReportsProcessExit)
{
    GetStub().evalRunning = true;

    EXPECT_EQ(m_callback.ExitProcess(&m_process), S_OK);

    const std::vector<json> bodies = TakeEventBodies({"exited", "terminated"});
    ASSERT_EQ(bodies.size(), 2U);
    EXPECT_EQ(m_processExitedCount, 1);
    ASSERT_EQ(GetManagedStub().evalCompleteCalls.size(), 1U);
}

// The process exit callback works without a notify-process-exited callback: the debugger may be created without
// one, and the client still receives the exit events.
TEST_F(ManagedCallbackTest, ExitProcessWithoutNotifyCallback)
{
    ManagedCallback callback{std::function<void()>()};

    EXPECT_EQ(callback.ExitProcess(&m_process), S_OK);

    const std::vector<json> bodies = TakeEventBodies({"exited", "terminated"});
    ASSERT_EQ(bodies.size(), 2U);
    EXPECT_EQ(m_processExitedCount, 0);
}

// -----------------------------------------------------------------------------
// ICorDebugManagedCallback: thread callbacks
// -----------------------------------------------------------------------------

// A new thread is added to the threads layer, the client receives the thread event, and the debuggee is resumed.
TEST_F(ManagedCallbackTest, CreateThreadAddsThreadAndReportsThreadEvent)
{
    EXPECT_EQ(m_callback.CreateThread(&m_appDomain, &m_thread), S_OK);

    const ManagedCallbackStub &stub = GetManagedStub();
    ASSERT_EQ(stub.addedThreads.size(), 1U);
    EXPECT_EQ(stub.addedThreads.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.addedThreads.at(0).threadId, ThreadId{testThreadId});

    const json body = TakeEventBody("thread");
    EXPECT_EQ(body.value("reason", std::string()), "started");
    EXPECT_EQ(body.value("threadId", int32_t{0}), static_cast<int32_t>(testThreadId));

    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
}

// The thread creation callback reports the thread even during an evaluation: the thread events are not added to
// the callbacks queue, so the evaluation is not blocked by them.
TEST_F(ManagedCallbackTest, CreateThreadDuringEvaluationAddsThread)
{
    GetStub().evalRunning = true;

    EXPECT_EQ(m_callback.CreateThread(&m_appDomain, &m_thread), S_OK);

    const ManagedCallbackStub &stub = GetManagedStub();
    ASSERT_EQ(stub.addedThreads.size(), 1U);
    const json body = TakeEventBody("thread");
    EXPECT_EQ(body.value("reason", std::string()), "started");
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
}

// A thread that exits is removed from the threads layer, the evaluation waiter is notified (a thread that runs an
// evaluation could exit during the evaluation), the breakpoints layer releases the data of the thread and the
// client receives the thread event.
TEST_F(ManagedCallbackTest, ExitThreadRemovesThreadAndReportsThreadEvent)
{
    EXPECT_EQ(m_callback.ExitThread(&m_appDomain, &m_thread), S_OK);

    const ManagedCallbackStub &stub = GetManagedStub();
    ASSERT_EQ(stub.removedThreads.size(), 1U);
    EXPECT_EQ(stub.removedThreads.at(0), ThreadId{testThreadId});
    ASSERT_EQ(stub.evalCompleteCalls.size(), 1U);
    EXPECT_EQ(stub.evalCompleteCalls.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.evalCompleteCalls.at(0).pEval, nullptr);
    ASSERT_EQ(stub.exitThreadCallbacks.size(), 1U);
    EXPECT_EQ(stub.exitThreadCallbacks.at(0), &m_thread);
    // The exited thread is not the last stopped thread, so the last stopped thread stays valid. Note, the double of
    // Threads::GetLastStoppedThreadId() records its calls in the stub of the callbacks queue tests, not here.
    EXPECT_EQ(stub.invalidateLastStoppedThreadCount, 0);
    ExpectCallLog({"threads.remove", "eval_waiter.notify_eval_complete", "breakpoints.managed_callback_exit_thread"});

    const json body = TakeEventBody("thread");
    EXPECT_EQ(body.value("reason", std::string()), "exited");
    EXPECT_EQ(body.value("threadId", int32_t{0}), static_cast<int32_t>(testThreadId));

    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
}

// A thread that exits while it is the last stopped thread of the debugger: the last stopped thread is invalidated,
// so the debugger does not use the exited thread for the next stop event.
TEST_F(ManagedCallbackTest, ExitThreadInvalidatesLastStoppedThread)
{
    {
        const std::scoped_lock lock(GetStubMutex());
        GetStub().lastStoppedThreadId = ThreadId{testThreadId};
    }

    EXPECT_EQ(m_callback.ExitThread(&m_appDomain, &m_thread), S_OK);

    EXPECT_EQ(GetManagedStub().invalidateLastStoppedThreadCount, 1);
    ExpectCallLog({"threads.remove", "eval_waiter.notify_eval_complete", "threads.invalidate_last_stopped_thread",
                   "breakpoints.managed_callback_exit_thread"});
}

// A thread that changed its name is reported to the threads layer, which reads the name of the thread, and the
// debuggee is resumed.
TEST_F(ManagedCallbackTest, NameChangeRenamesThread)
{
    EXPECT_EQ(m_callback.NameChange(&m_appDomain, &m_thread), S_OK);

    const ManagedCallbackStub &stub = GetManagedStub();
    ASSERT_EQ(stub.renamedThreads.size(), 1U);
    EXPECT_EQ(stub.renamedThreads.at(0), &m_thread);
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
    ExpectNoMessages();
}

// -----------------------------------------------------------------------------
// ICorDebugManagedCallback: module callbacks
// -----------------------------------------------------------------------------

// A loaded module is added to the module layer, the debug info layer loads the symbols of the module, the client
// receives the module event and the layers that keep the module data are notified.
TEST_F(ManagedCallbackTest, LoadModuleLoadsSymbolsAndReportsModule)
{
    FakeModule &module = AddModule(pTestModulePath);

    EXPECT_EQ(m_callback.LoadModule(&m_appDomain, &module), S_OK);

    // The module layer stores the module data that the callback and the module layer collected.
    std::vector<Module> modules;
    size_t totalModules = 0;
    Modules::GetModules(0, 0, modules, totalModules);
    ASSERT_EQ(totalModules, 1U);
    ASSERT_EQ(modules.size(), 1U);
    const Module &loadedModule = modules.front();
    EXPECT_EQ(loadedModule.id, pTestModuleId);
    EXPECT_EQ(loadedModule.name, pTestModuleFileName);
    EXPECT_EQ(loadedModule.path, pTestModulePath);
    EXPECT_EQ(loadedModule.symbolFilePath, pTestPdbPath);
    EXPECT_EQ(loadedModule.symbolStatus, SymbolStatus::Loaded);
    EXPECT_EQ(loadedModule.addressRange, pTestModuleAddressRange);
    // The fake module does not report the Just My Code interface, so the module layer does not change the
    // compilation options of the module.
    EXPECT_TRUE(loadedModule.isOptimized);
    EXPECT_FALSE(loadedModule.isUserCode);

    // The client receives the module event with the data of the module.
    const json body = TakeEventBody("module");
    EXPECT_EQ(body.value("reason", std::string()), "new");
    const json moduleBody = body.value("module", json::object());
    EXPECT_EQ(moduleBody.value("id", std::string()), pTestModuleId);
    EXPECT_EQ(moduleBody.value("name", std::string()), pTestModuleFileName);
    EXPECT_EQ(moduleBody.value("path", std::string()), pTestModulePath);
    EXPECT_EQ(moduleBody.value("symbolFilePath", std::string()), pTestPdbPath);
    EXPECT_EQ(moduleBody.value("symbolStatus", std::string()), pSymbolsLoadedText);
    EXPECT_EQ(moduleBody.value("addressRange", std::string()), pTestModuleAddressRange);
    EXPECT_TRUE(moduleBody.value("isOptimized", false));
    EXPECT_FALSE(moduleBody.value("isUserCode", true));

    // The layers that keep the module data are notified, and the debuggee is resumed.
    const ManagedCallbackStub &stub = GetManagedStub();
    ASSERT_EQ(stub.breakpointsLoadedModules.size(), 1U);
    EXPECT_EQ(stub.breakpointsLoadedModules.at(0), &module);
    ASSERT_EQ(stub.walkersLoadedModules.size(), 1U);
    EXPECT_EQ(stub.walkersLoadedModules.at(0), &module);
    // The module is not the System.Private.CoreLib module, so the evaluation helpers are not set up for it.
    EXPECT_TRUE(stub.systemTypesLoadedModules.empty());
    EXPECT_TRUE(stub.crossThreadDependencyModules.empty());
    ExpectCallLog({"breakpoints.managed_callback_load_module", "walkers.managed_callback_load_module"});
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
}

// The debug info layer reports the source files of the module as loaded new sources, so the client can request the
// source of the files that the module debug info references.
TEST_F(ManagedCallbackTest, LoadModuleReportsLoadedSources)
{
    FakeModule &module = AddModule(pTestModulePath);
    DebugInfoTestUtil::GetStub().loadedSources = {Source(pSourceFilePath, 0), Source(pSecondSourceFilePath, 0)};

    EXPECT_EQ(m_callback.LoadModule(&m_appDomain, &module), S_OK);

    // The debug info layer emits the source events while it loads the symbols, before the module event.
    const std::vector<json> bodies = TakeEventBodies({"loadedSource", "loadedSource", "module"});
    ASSERT_EQ(bodies.size(), 3U);
    EXPECT_EQ(bodies.at(0).value("reason", std::string()), "new");
    const json sourceBody = bodies.at(0).value("source", json::object());
    EXPECT_EQ(sourceBody.value("name", std::string()), pSourceFileName);
    EXPECT_EQ(sourceBody.value("path", std::string()), pSourceFilePath);
    EXPECT_EQ(bodies.at(1).value("reason", std::string()), "new");
    const json secondSourceBody = bodies.at(1).value("source", json::object());
    EXPECT_EQ(secondSourceBody.value("name", std::string()), pSecondSourceFileName);
    EXPECT_EQ(secondSourceBody.value("path", std::string()), pSecondSourceFilePath);
    EXPECT_EQ(bodies.at(2).value("reason", std::string()), "new");
}

// The System.Private.CoreLib module is the module of the system types: the evaluation waiter and the system types
// layer are set up for the module before the walkers layer scans the module.
TEST_F(ManagedCallbackTest, LoadModuleOfCoreLibSetsUpSystemTypes)
{
    FakeModule &module = AddModule(pCoreLibModulePath);

    EXPECT_EQ(m_callback.LoadModule(&m_appDomain, &module), S_OK);

    const ManagedCallbackStub &stub = GetManagedStub();
    ASSERT_EQ(stub.crossThreadDependencyModules.size(), 1U);
    EXPECT_EQ(stub.crossThreadDependencyModules.at(0), &module);
    ASSERT_EQ(stub.systemTypesLoadedModules.size(), 1U);
    EXPECT_EQ(stub.systemTypesLoadedModules.at(0), &module);
    ASSERT_EQ(stub.walkersLoadedModules.size(), 1U);
    EXPECT_EQ(stub.walkersLoadedModules.at(0), &module);
    ExpectCallLog({"breakpoints.managed_callback_load_module",
                   "eval_waiter.setup_cross_thread_dependency_notification_class",
                   "system_types.managed_callback_load_module", "walkers.managed_callback_load_module"});

    const json body = TakeEventBody("module");
    const json moduleBody = body.value("module", json::object());
    EXPECT_EQ(moduleBody.value("name", std::string()), pCoreLibModuleFileName);
}

// A failed setup of the cross thread dependency notification class does not stop the module callback: the module
// layers are still notified and the debuggee is resumed.
TEST_F(ManagedCallbackTest, LoadModuleOfCoreLibContinuesWhenSetupFails)
{
    FakeModule &module = AddModule(pCoreLibModulePath);
    GetManagedStub().setupCrossThreadDependencyResult = E_FAIL;

    EXPECT_EQ(m_callback.LoadModule(&m_appDomain, &module), S_OK);

    const ManagedCallbackStub &stub = GetManagedStub();
    ASSERT_EQ(stub.systemTypesLoadedModules.size(), 1U);
    ASSERT_EQ(stub.walkersLoadedModules.size(), 1U);
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
}

// The System.Private.CoreLib module is set up for the evaluation even when its symbols are not loaded: the setup
// works through the metadata of the module, which does not require the symbols of the module. The breakpoints layer
// is still notified about the modules with symbols only.
TEST_F(ManagedCallbackTest, LoadModuleOfCoreLibWithoutSymbolsStillSetsUpSystemTypes)
{
    FakeModule &module = AddModule(pCoreLibModulePath, false);

    EXPECT_EQ(m_callback.LoadModule(&m_appDomain, &module), S_OK);

    const ManagedCallbackStub &stub = GetManagedStub();
    ASSERT_EQ(stub.crossThreadDependencyModules.size(), 1U);
    EXPECT_EQ(stub.crossThreadDependencyModules.at(0), &module);
    ASSERT_EQ(stub.systemTypesLoadedModules.size(), 1U);
    EXPECT_EQ(stub.systemTypesLoadedModules.at(0), &module);
    EXPECT_TRUE(stub.breakpointsLoadedModules.empty());
    ASSERT_EQ(stub.walkersLoadedModules.size(), 1U);
    EXPECT_EQ(stub.walkersLoadedModules.at(0), &module);
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
}

// A module without symbols is reported to the client without the symbol status of a loaded module, and the
// breakpoints layer does not look for the breakpoints of the module.
TEST_F(ManagedCallbackTest, LoadModuleWithoutSymbolsReportsModuleWithoutSymbols)
{
    FakeModule &module = AddModule(pTestModulePath, false);

    EXPECT_EQ(m_callback.LoadModule(&m_appDomain, &module), S_OK);

    const json body = TakeEventBody("module");
    EXPECT_EQ(body.value("reason", std::string()), "new");
    const json moduleBody = body.value("module", json::object());
    EXPECT_EQ(moduleBody.value("name", std::string()), pTestModuleFileName);
    EXPECT_EQ(moduleBody.value("symbolStatus", std::string()), pSymbolsNotFoundText);
    EXPECT_FALSE(moduleBody.contains("symbolFilePath"));

    const ManagedCallbackStub &stub = GetManagedStub();
    EXPECT_TRUE(stub.breakpointsLoadedModules.empty());
    ASSERT_EQ(stub.walkersLoadedModules.size(), 1U);
    EXPECT_EQ(stub.walkersLoadedModules.at(0), &module);
    ExpectCallLog({"walkers.managed_callback_load_module"});
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
}

// A module that does not report its name is reported without the module path and the module name, and the debug
// info layer still loads the symbols of the module from the image of the module.
TEST_F(ManagedCallbackTest, LoadModuleWithoutNameReportsEmptyModulePath)
{
    FakeModule &module = AddModule(pTestModulePath);
    module.getNameResult = E_NOTIMPL;

    EXPECT_EQ(m_callback.LoadModule(&m_appDomain, &module), S_OK);

    const json body = TakeEventBody("module");
    const json moduleBody = body.value("module", json::object());
    EXPECT_EQ(moduleBody.value("name", std::string()), "");
    EXPECT_EQ(moduleBody.value("path", std::string()), "");
    EXPECT_EQ(moduleBody.value("symbolStatus", std::string()), pSymbolsLoadedText);
    EXPECT_EQ(moduleBody.value("addressRange", std::string()), pTestModuleAddressRange);

    const ManagedCallbackStub &stub = GetManagedStub();
    ASSERT_EQ(stub.breakpointsLoadedModules.size(), 1U);
    ASSERT_EQ(stub.walkersLoadedModules.size(), 1U);
}

// A module without a base address has no address range, and the module layer reports the missing address range to
// the client. The symbols of the module cannot be loaded without the base address of the module image.
TEST_F(ManagedCallbackTest, LoadModuleWithoutBaseAddressReportsMissingAddressRange)
{
    FakeModule &module = AddModule(pTestModulePath);
    module.getBaseAddressResult = E_FAIL;

    EXPECT_EQ(m_callback.LoadModule(&m_appDomain, &module), S_OK);

    const std::vector<json> bodies = TakeEventBodies({"output", "module"});
    ASSERT_EQ(bodies.size(), 2U);
    EXPECT_EQ(bodies.at(0).value("category", std::string()), "stderr");
    EXPECT_EQ(bodies.at(0).value("output", std::string()), "Could not calculate module address range.\n");
    const json moduleBody = bodies.at(1).value("module", json::object());
    EXPECT_FALSE(moduleBody.contains("addressRange"));
    EXPECT_EQ(moduleBody.value("symbolStatus", std::string()), pSymbolsNotFoundText);
}

// A module without a metadata import has no module identifier and no method ranges for the debug info layer, so the
// debug info layer and the module layer report the missing metadata to the client. The symbols of the module are
// still loaded, since the debug info layer reads the module image.
TEST_F(ManagedCallbackTest, LoadModuleWithoutMetadataReportsMissingModuleId)
{
    FakeModule &module = AddModule(pTestModulePath);
    module.pMetaDataImport = nullptr;

    EXPECT_EQ(m_callback.LoadModule(&m_appDomain, &module), S_OK);

    const std::vector<json> bodies = TakeEventBodies({"output", "output", "module"});
    ASSERT_EQ(bodies.size(), 3U);
    EXPECT_EQ(bodies.at(0).value("category", std::string()), "stderr");
    EXPECT_EQ(bodies.at(0).value("output", std::string()),
              "Could not load source lines related info from PDB file. Could produce failures during breakpoint's "
              "source path resolve in future.\n");
    EXPECT_EQ(bodies.at(1).value("category", std::string()), "stderr");
    EXPECT_EQ(bodies.at(1).value("output", std::string()),
              "Could not calculate module ID for module " + std::string(pTestModuleFileName) + ".\n");
    const json moduleBody = bodies.at(2).value("module", json::object());
    EXPECT_EQ(moduleBody.value("id", std::string()), "");
    EXPECT_EQ(moduleBody.value("symbolStatus", std::string()), pSymbolsLoadedText);
}

// An unloaded module is removed from the module layer, the debug info layer releases the symbols of the module,
// the client receives the module event and the source events of the sources that the module unload removes, and
// the layers that keep the module data are notified.
TEST_F(ManagedCallbackTest, UnloadModuleRemovesModuleAndReportsIt)
{
    FakeModule &module = AddModule(pTestModulePath);
    ASSERT_EQ(m_callback.LoadModule(&m_appDomain, &module), S_OK);
    static_cast<void>(TakeStreamText());
    ClearCallLog();
    m_appDomain.continueCalls.clear();

    // The source files that the debug info layer reports as removed with the symbols of the module.
    DebugInfoTestUtil::GetStub().unloadedSources = {Source(pSourceFilePath, 0), Source(pSecondSourceFilePath, 0)};

    EXPECT_EQ(m_callback.UnloadModule(&m_appDomain, &module), S_OK);

    // The module layer removed the module, and the debug info layer released the symbols of the module.
    std::vector<Module> modules;
    size_t totalModules = 0;
    Modules::GetModules(0, 0, modules, totalModules);
    EXPECT_EQ(totalModules, 0U);
    EXPECT_TRUE(modules.empty());
    EXPECT_EQ(DebugInfo::GetPDBInfo(testModuleBaseAddress, [](const PDBInfo &) { return S_OK; }), E_FAIL);
    // The symbols released the reference that they kept to the module.
    EXPECT_EQ(module.m_refCount, 1U);

    const std::vector<json> bodies = TakeEventBodies({"module", "loadedSource", "loadedSource"});
    ASSERT_EQ(bodies.size(), 3U);
    EXPECT_EQ(bodies.at(0).value("reason", std::string()), "removed");
    const json moduleBody = bodies.at(0).value("module", json::object());
    EXPECT_EQ(moduleBody.value("id", std::string()), pTestModuleId);
    EXPECT_EQ(moduleBody.value("name", std::string()), pTestModuleFileName);
    EXPECT_EQ(moduleBody.value("path", std::string()), pTestModulePath);
    EXPECT_EQ(moduleBody.value("symbolStatus", std::string()), pSymbolsLoadedText);
    EXPECT_EQ(bodies.at(1).value("reason", std::string()), "removed");
    const json sourceBody = bodies.at(1).value("source", json::object());
    EXPECT_EQ(sourceBody.value("name", std::string()), pSourceFileName);
    EXPECT_EQ(sourceBody.value("path", std::string()), pSourceFilePath);
    EXPECT_EQ(bodies.at(2).value("reason", std::string()), "removed");
    const json secondSourceBody = bodies.at(2).value("source", json::object());
    EXPECT_EQ(secondSourceBody.value("name", std::string()), pSecondSourceFileName);
    EXPECT_EQ(secondSourceBody.value("path", std::string()), pSecondSourceFilePath);

    const ManagedCallbackStub &stub = GetManagedStub();
    ASSERT_EQ(stub.breakpointsUnloadedModules.size(), 1U);
    EXPECT_EQ(stub.breakpointsUnloadedModules.at(0), &module);
    ASSERT_EQ(stub.walkersUnloadedModules.size(), 1U);
    EXPECT_EQ(stub.walkersUnloadedModules.at(0), &module);
    ASSERT_EQ(stub.typeProxyUnloadedModules.size(), 1U);
    EXPECT_EQ(stub.typeProxyUnloadedModules.at(0), &module);
    ExpectCallLog({"breakpoints.managed_callback_unload_module", "walkers.managed_callback_unload_module",
                   "type_proxy.managed_callback_unload_module"});
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
}

// A module that the module layer does not know is not reported to the client, but the layers that keep the module
// data are still notified and the debuggee is resumed.
TEST_F(ManagedCallbackTest, UnloadModuleOfUnknownModuleSkipsModuleEvent)
{
    FakeModule &module = AddModule(pTestModulePath);

    EXPECT_EQ(m_callback.UnloadModule(&m_appDomain, &module), S_OK);

    ExpectNoMessages();
    const ManagedCallbackStub &stub = GetManagedStub();
    ASSERT_EQ(stub.breakpointsUnloadedModules.size(), 1U);
    ASSERT_EQ(stub.walkersUnloadedModules.size(), 1U);
    ASSERT_EQ(stub.typeProxyUnloadedModules.size(), 1U);
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
}

// A module without a base address: the debug info layer cannot find the symbols of the module and reports the
// failed base address request to the client.
TEST_F(ManagedCallbackTest, UnloadModuleWithoutBaseAddressReportsMissingBaseAddress)
{
    FakeModule &module = AddModule(pTestModulePath);
    module.getBaseAddressResult = E_FAIL;

    EXPECT_EQ(m_callback.UnloadModule(&m_appDomain, &module), S_OK);

    const json body = TakeEventBody("output");
    EXPECT_EQ(body.value("category", std::string()), "stderr");
    EXPECT_EQ(body.value("output", std::string()), "Could not find module base address.\n");
}

// -----------------------------------------------------------------------------
// ICorDebugManagedCallback: log message callback
// -----------------------------------------------------------------------------

// The log message of the debuggee is reported to the client as an output event. The thread of the message has no
// user code frame, so the output event has no source location, and the debuggee is resumed.
TEST_F(ManagedCallbackTest, LogMessageReportsOutputEvent)
{
    WSTRING message = W("Hello from the debuggee!");

    EXPECT_EQ(m_callback.LogMessage(&m_appDomain, &m_thread, 0, nullptr, message.data()), S_OK);

    const json body = TakeEventBody("output");
    EXPECT_EQ(body.value("category", std::string()), "stdout");
    EXPECT_EQ(body.value("output", std::string()), pLogMessageOutput);
    EXPECT_FALSE(body.contains("source"));
    EXPECT_FALSE(body.contains("line"));
    EXPECT_FALSE(body.contains("column"));

    {
        const std::scoped_lock lock(GetStubMutex());
        const CallbacksQueueStub &stub = GetStub();
        ASSERT_EQ(stub.stackFrameCalls.size(), 1U);
        EXPECT_EQ(stub.stackFrameCalls.at(0).pThread, &m_thread);
        EXPECT_EQ(stub.stackFrameCalls.at(0).threadId, ThreadId{testThreadId});
    }

    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
}

// The log message of a thread with user code is reported with the source location of the first user code frame of
// the thread.
TEST_F(ManagedCallbackTest, LogMessageReportsSourceLocation)
{
    {
        const std::scoped_lock lock(GetStubMutex());
        CallbacksQueueStub &stub = GetStub();
        stub.threadsWithSource = {ThreadId{testThreadId}};
        stub.stackFrameSourcePath = pSourceFilePath;
        stub.stackFrameLine = testSourceLine;
        stub.stackFrameColumn = testSourceColumn;
    }

    WSTRING message = W("Hello from the debuggee!");
    EXPECT_EQ(m_callback.LogMessage(&m_appDomain, &m_thread, 0, nullptr, message.data()), S_OK);

    const json body = TakeEventBody("output");
    EXPECT_EQ(body.value("category", std::string()), "stdout");
    EXPECT_EQ(body.value("output", std::string()), pLogMessageOutput);
    const json source = body.value("source", json::object());
    EXPECT_EQ(source.value("name", std::string()), pSourceFileName);
    EXPECT_EQ(source.value("path", std::string()), pSourceFilePath);
    EXPECT_EQ(body.value("line", int32_t{0}), testSourceLine);
    EXPECT_EQ(body.value("column", int32_t{0}), testSourceColumn);
}

// A user code frame without source data: the output event has no source location, the same way as a frame that
// has no source file.
TEST_F(ManagedCallbackTest, LogMessageWithoutSourceDataReportsOutputWithoutLocation)
{
    {
        const std::scoped_lock lock(GetStubMutex());
        GetStub().threadsWithSource = {ThreadId{testThreadId}};
    }

    WSTRING message = W("Hello from the debuggee!");
    EXPECT_EQ(m_callback.LogMessage(&m_appDomain, &m_thread, 0, nullptr, message.data()), S_OK);

    const json body = TakeEventBody("output");
    EXPECT_EQ(body.value("output", std::string()), pLogMessageOutput);
    EXPECT_FALSE(body.contains("source"));
    EXPECT_FALSE(body.contains("line"));
    EXPECT_FALSE(body.contains("column"));
}

// The thread of the log message has no thread ID, so the debugger does not look for the source location of the
// message.
TEST_F(ManagedCallbackTest, LogMessageWithoutThreadIdSkipsSourceLookup)
{
    // The thread ID 0 is not a valid thread ID of the managed debugging API.
    FakeThread threadWithoutId{0};
    WSTRING message = W("Hello from the debuggee!");

    EXPECT_EQ(m_callback.LogMessage(&m_appDomain, &threadWithoutId, 0, nullptr, message.data()), S_OK);

    const json body = TakeEventBody("output");
    EXPECT_EQ(body.value("output", std::string()), pLogMessageOutput);
    EXPECT_FALSE(body.contains("source"));
    {
        const std::scoped_lock lock(GetStubMutex());
        EXPECT_TRUE(GetStub().stackFrameCalls.empty());
    }
}

// The log message callback has no thread: the debugger does not look for the source location of the message.
TEST_F(ManagedCallbackTest, LogMessageWithoutThreadSkipsSourceLookup)
{
    WSTRING message = W("Hello from the debuggee!");

    EXPECT_EQ(m_callback.LogMessage(&m_appDomain, nullptr, 0, nullptr, message.data()), S_OK);

    const json body = TakeEventBody("output");
    EXPECT_EQ(body.value("output", std::string()), pLogMessageOutput);
    EXPECT_FALSE(body.contains("source"));
    {
        const std::scoped_lock lock(GetStubMutex());
        EXPECT_TRUE(GetStub().stackFrameCalls.empty());
    }
}

// During an evaluation the log messages of the debuggee are not reported to the client: the callback continues the
// application domain, so the evaluation is not blocked by the output events.
TEST_F(ManagedCallbackTest, LogMessageDuringEvaluationContinuesAppDomain)
{
    GetStub().evalRunning = true;
    WSTRING message = W("Hello from the debuggee!");

    EXPECT_EQ(m_callback.LogMessage(&m_appDomain, &m_thread, 0, nullptr, message.data()), S_OK);

    ExpectNoMessages();
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
    {
        const std::scoped_lock lock(GetStubMutex());
        EXPECT_TRUE(GetStub().stackFrameCalls.empty());
    }
}

// -----------------------------------------------------------------------------
// ICorDebugManagedCallback2: MDA notification callback
// -----------------------------------------------------------------------------

// An MDA notification on a managed thread continues the process of the thread: the callback has nothing to report
// to the debugger, so the debuggee keeps running.
TEST_F(ManagedCallbackTest, MDANotificationWithThreadContinuesProcess)
{
    EXPECT_EQ(m_callback.MDANotification(&m_process, &m_thread, nullptr), S_OK);

    ASSERT_EQ(m_process.continueCalls.size(), 1U);
    EXPECT_EQ(m_process.continueCalls.at(0), 0);
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
    EXPECT_EQ(m_thread.m_refCount, 1U);
    EXPECT_EQ(m_process.m_refCount, 1U);
    ExpectNoMessages();
}

// An MDA notification on a native thread has no managed thread, so the debugger uses the controller of the
// callback: the controller is a process, and the process is continued.
TEST_F(ManagedCallbackTest, MDANotificationWithoutThreadContinuesProcessController)
{
    EXPECT_EQ(m_callback.MDANotification(&m_process, nullptr, nullptr), S_OK);

    ASSERT_EQ(m_process.continueCalls.size(), 1U);
    EXPECT_EQ(m_process.continueCalls.at(0), 0);
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
    EXPECT_EQ(m_process.m_refCount, 1U);
    ExpectNoMessages();
}

// An MDA notification without a managed thread and with an application domain controller: the debugger continues
// the application domain of the controller.
TEST_F(ManagedCallbackTest, MDANotificationWithoutThreadContinuesAppDomainController)
{
    EXPECT_EQ(m_callback.MDANotification(&m_appDomain, nullptr, nullptr), S_OK);

    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
    EXPECT_TRUE(m_process.continueCalls.empty());
    EXPECT_EQ(m_appDomain.m_refCount, 1U);
    ExpectNoMessages();
}

// The MDA notification callback has neither a thread nor a controller: there is no debuggee object to continue, so
// the callback reports that the request is not implemented.
TEST_F(ManagedCallbackTest, MDANotificationWithoutThreadAndControllerReturnsNotImplemented)
{
    EXPECT_EQ(m_callback.MDANotification(nullptr, nullptr, nullptr), E_NOTIMPL);

    EXPECT_TRUE(m_process.continueCalls.empty());
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
    ExpectNoMessages();
}

// The controller of the MDA notification is neither a process nor an application domain: there is no debuggee object
// to continue, so the callback reports that the request is not implemented.
TEST_F(ManagedCallbackTest, MDANotificationWithUnknownControllerReturnsNotImplemented)
{
    FakeController controller;

    EXPECT_EQ(m_callback.MDANotification(&controller, nullptr, nullptr), E_NOTIMPL);

    EXPECT_TRUE(m_process.continueCalls.empty());
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
    ExpectNoMessages();
}

// The thread of the MDA notification has no process: there is no debuggee object to continue, so the callback
// reports that the request is not implemented. The controller of the callback is not used when the thread is
// known, since the process of the thread is the process that the debugger continues.
TEST_F(ManagedCallbackTest, MDANotificationWithThreadWithoutProcessReturnsNotImplemented)
{
    m_thread.pProcess = nullptr;

    EXPECT_EQ(m_callback.MDANotification(&m_process, &m_thread, nullptr), E_NOTIMPL);

    EXPECT_TRUE(m_process.continueCalls.empty());
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
    ExpectNoMessages();
}

// During an evaluation the MDA notification continues the process of the controller, so the evaluation can
// complete.
TEST_F(ManagedCallbackTest, MDANotificationDuringEvaluationContinuesProcess)
{
    GetStub().evalRunning = true;

    EXPECT_EQ(m_callback.MDANotification(&m_process, nullptr, nullptr), S_OK);

    ASSERT_EQ(m_process.continueCalls.size(), 1U);
    EXPECT_EQ(m_process.continueCalls.at(0), 0);
    EXPECT_TRUE(m_appDomain.continueCalls.empty());
    ExpectNoMessages();
}

// -----------------------------------------------------------------------------
// ICorDebugManagedCallback3: custom notification callback
// -----------------------------------------------------------------------------

// The custom notification aborts the evaluation that runs on the thread and continues the application domain of the
// callback. The callback continues the debuggee directly, bypassing the callbacks queue, since the notification is
// a part of the evaluation.
TEST_F(ManagedCallbackTest, CustomNotificationAbortsEvaluationAndContinuesAppDomain)
{
    EXPECT_EQ(m_callback.CustomNotification(&m_thread, &m_appDomain), S_OK);

    const ManagedCallbackStub &stub = GetManagedStub();
    ASSERT_EQ(stub.customNotificationThreads.size(), 1U);
    EXPECT_EQ(stub.customNotificationThreads.at(0), &m_thread);
    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
    EXPECT_TRUE(m_process.continueCalls.empty());
    ExpectNoMessages();
}

// A failed abort of the evaluation: the callback still continues the application domain, so the debuggee does not
// stay stopped.
TEST_F(ManagedCallbackTest, CustomNotificationContinuesAppDomainWhenAbortFails)
{
    GetManagedStub().customNotificationResult = E_FAIL;

    EXPECT_EQ(m_callback.CustomNotification(&m_thread, &m_appDomain), S_OK);

    ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
    EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
    ExpectNoMessages();
}

// -----------------------------------------------------------------------------
// Managed callbacks that only continue the debuggee
// -----------------------------------------------------------------------------

// The debuggee object that a managed callback continues.
enum class ContinueTarget : uint8_t
{
    AppDomain,
    Process
};

// The managed callbacks that have nothing to report to the debugger and only continue the debuggee.
enum class SimpleCallbackCall : uint8_t
{
    LoadClass,
    UnloadClass,
    LogSwitch,
    LoadAssembly,
    UnloadAssembly,
    UpdateModuleSymbols,
    EditAndContinueRemap,
    BreakpointSetError,
    FunctionRemapOpportunity,
    ExceptionUnwind,
    FunctionRemapComplete,
    DebuggerError,
    CreateAppDomain,
    ExitAppDomain,
    ControlCTrap,
    CreateConnection,
    ChangeConnection,
    DestroyConnection
};

// One managed callback that only continues the debuggee: the name of the callback, the callback and the debuggee
// object that the callback continues.
struct SimpleCallbackCase
{
    const char *pName;
    SimpleCallbackCall call;
    ContinueTarget target;
};

// The fixture of the callbacks that only continue the debuggee: a managed callback test with the parameters of the
// callbacks.
class SimpleCallbackTest : public ManagedCallbackTest, public ::testing::WithParamInterface<SimpleCallbackCase>
{
};

// A managed callback that has nothing to report to the debugger continues the debuggee through the callbacks queue:
// the debuggee object of the callback is continued, and no other debuggee object is touched. The callback arguments
// that the callbacks do not use are left null, so the test also checks that the callbacks do not read them.
TEST_P(SimpleCallbackTest, ContinuesDebuggee)
{
    const SimpleCallbackCase &testCase = GetParam();

    HRESULT hr = E_FAIL;
    switch (testCase.call)
    {
        case SimpleCallbackCall::LoadClass:
            hr = m_callback.LoadClass(&m_appDomain, nullptr);
            break;
        case SimpleCallbackCall::UnloadClass:
            hr = m_callback.UnloadClass(&m_appDomain, nullptr);
            break;
        case SimpleCallbackCall::LogSwitch:
            hr = m_callback.LogSwitch(&m_appDomain, nullptr, 0, 0, nullptr, nullptr);
            break;
        case SimpleCallbackCall::LoadAssembly:
            hr = m_callback.LoadAssembly(&m_appDomain, nullptr);
            break;
        case SimpleCallbackCall::UnloadAssembly:
            hr = m_callback.UnloadAssembly(&m_appDomain, nullptr);
            break;
        case SimpleCallbackCall::UpdateModuleSymbols:
            hr = m_callback.UpdateModuleSymbols(&m_appDomain, nullptr, nullptr);
            break;
        case SimpleCallbackCall::EditAndContinueRemap:
            hr = m_callback.EditAndContinueRemap(&m_appDomain, nullptr, nullptr, FALSE);
            break;
        case SimpleCallbackCall::BreakpointSetError:
            hr = m_callback.BreakpointSetError(&m_appDomain, nullptr, nullptr, 0);
            break;
        case SimpleCallbackCall::FunctionRemapOpportunity:
            hr = m_callback.FunctionRemapOpportunity(&m_appDomain, nullptr, nullptr, nullptr, 0);
            break;
        case SimpleCallbackCall::ExceptionUnwind:
            hr = m_callback.ExceptionUnwind(&m_appDomain, nullptr, DEBUG_EXCEPTION_UNWIND_BEGIN, 0);
            break;
        case SimpleCallbackCall::FunctionRemapComplete:
            hr = m_callback.FunctionRemapComplete(&m_appDomain, nullptr, nullptr);
            break;
        case SimpleCallbackCall::DebuggerError:
            hr = m_callback.DebuggerError(&m_process, E_FAIL, 0);
            break;
        case SimpleCallbackCall::CreateAppDomain:
            hr = m_callback.CreateAppDomain(&m_process, nullptr);
            break;
        case SimpleCallbackCall::ExitAppDomain:
            hr = m_callback.ExitAppDomain(&m_process, nullptr);
            break;
        case SimpleCallbackCall::ControlCTrap:
            hr = m_callback.ControlCTrap(&m_process);
            break;
        case SimpleCallbackCall::CreateConnection:
            hr = m_callback.CreateConnection(&m_process, CONNID{}, nullptr);
            break;
        case SimpleCallbackCall::ChangeConnection:
            hr = m_callback.ChangeConnection(&m_process, CONNID{});
            break;
        case SimpleCallbackCall::DestroyConnection:
            hr = m_callback.DestroyConnection(&m_process, CONNID{});
            break;
    }

    EXPECT_EQ(hr, S_OK);

    if (testCase.target == ContinueTarget::AppDomain)
    {
        ASSERT_EQ(m_appDomain.continueCalls.size(), 1U);
        EXPECT_EQ(m_appDomain.continueCalls.at(0), 0);
        EXPECT_TRUE(m_process.continueCalls.empty());
    }
    else
    {
        ASSERT_EQ(m_process.continueCalls.size(), 1U);
        EXPECT_EQ(m_process.continueCalls.at(0), 0);
        EXPECT_TRUE(m_appDomain.continueCalls.empty());
    }

    EXPECT_TRUE(GetManagedStub().callLog.empty());
    ExpectNoMessages();
}

// Returns the callbacks of ICorDebugManagedCallback, ICorDebugManagedCallback2 and ICorDebugManagedCallback3 that
// the debugger ignores: the debuggee object of the callback is continued, and the CLR keeps running the debuggee.
[[nodiscard]] std::vector<SimpleCallbackCase> MakeSimpleCallbackCases()
{
    return {
        SimpleCallbackCase{"LoadClass", SimpleCallbackCall::LoadClass, ContinueTarget::AppDomain},
        SimpleCallbackCase{"UnloadClass", SimpleCallbackCall::UnloadClass, ContinueTarget::AppDomain},
        SimpleCallbackCase{"LogSwitch", SimpleCallbackCall::LogSwitch, ContinueTarget::AppDomain},
        SimpleCallbackCase{"LoadAssembly", SimpleCallbackCall::LoadAssembly, ContinueTarget::AppDomain},
        SimpleCallbackCase{"UnloadAssembly", SimpleCallbackCall::UnloadAssembly, ContinueTarget::AppDomain},
        SimpleCallbackCase{"UpdateModuleSymbols", SimpleCallbackCall::UpdateModuleSymbols, ContinueTarget::AppDomain},
        SimpleCallbackCase{"EditAndContinueRemap", SimpleCallbackCall::EditAndContinueRemap, ContinueTarget::AppDomain},
        SimpleCallbackCase{"BreakpointSetError", SimpleCallbackCall::BreakpointSetError, ContinueTarget::AppDomain},
        SimpleCallbackCase{"FunctionRemapOpportunity", SimpleCallbackCall::FunctionRemapOpportunity,
                           ContinueTarget::AppDomain},
        SimpleCallbackCase{"ExceptionUnwind", SimpleCallbackCall::ExceptionUnwind, ContinueTarget::AppDomain},
        SimpleCallbackCase{"FunctionRemapComplete", SimpleCallbackCall::FunctionRemapComplete,
                           ContinueTarget::AppDomain},
        SimpleCallbackCase{"DebuggerError", SimpleCallbackCall::DebuggerError, ContinueTarget::Process},
        SimpleCallbackCase{"CreateAppDomain", SimpleCallbackCall::CreateAppDomain, ContinueTarget::Process},
        SimpleCallbackCase{"ExitAppDomain", SimpleCallbackCall::ExitAppDomain, ContinueTarget::Process},
        SimpleCallbackCase{"ControlCTrap", SimpleCallbackCall::ControlCTrap, ContinueTarget::Process},
        SimpleCallbackCase{"CreateConnection", SimpleCallbackCall::CreateConnection, ContinueTarget::Process},
        SimpleCallbackCase{"ChangeConnection", SimpleCallbackCall::ChangeConnection, ContinueTarget::Process},
        SimpleCallbackCase{"DestroyConnection", SimpleCallbackCall::DestroyConnection, ContinueTarget::Process},
    };
}

// Returns the name of a simple callback case for the name of the test.
[[nodiscard]] std::string SimpleCallbackCaseName(const ::testing::TestParamInfo<SimpleCallbackCase> &info)
{
    return info.param.pName;
}

INSTANTIATE_TEST_SUITE_P(ManagedCallbacks, SimpleCallbackTest, ::testing::ValuesIn(MakeSimpleCallbackCases()),
                         SimpleCallbackCaseName);

} // unnamed namespace
