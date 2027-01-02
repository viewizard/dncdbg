// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Behavior of IORedirect that must be the same on every platform. The child process tests are in
// ioredirect_unix_test.cpp (macOS, Linux) and ioredirect_win32_test.cpp (Windows).

#include "unit-tests/utils/ioredirect_test_util.h"
#include "utils/ioredirect.h"
#include <stdexcept>
#include <type_traits>

namespace
{

using DNCDbg::IORedirect;
using IORedirectTestUtil::AsBytes;
using IORedirectTestUtil::ElapsedTime;
using IORedirectTestUtil::GetStdStreamIdentity;
using IORedirectTestUtil::OutputRecorder;
using IORedirectTestUtil::outputTimeout;
using IORedirectTestUtil::RecordOutput;
using IORedirectTestUtil::resetTimeout;
using IORedirectTestUtil::StdStreamIdentity;
using IORedirectTestUtil::StreamType;
using IORedirectTestUtil::WaitUntil;
using IORedirectTestUtil::WriteStderrBytes;
using IORedirectTestUtil::WriteStdoutBytes;

class IORedirectTest : public IORedirectTestUtil::IORedirectRecorderTest
{
};

TEST(IORedirectTypeTraitsTest, IsNotCopyableOrMovable)
{
    // The object owns pipes and worker threads, so it must not be copied or moved.
    EXPECT_FALSE(std::is_copy_constructible_v<IORedirect>);
    EXPECT_FALSE(std::is_copy_assignable_v<IORedirect>);
    EXPECT_FALSE(std::is_move_constructible_v<IORedirect>);
    EXPECT_FALSE(std::is_move_assignable_v<IORedirect>);
}

// ---------------------------------------------------------------------------
// Use without a session: every call must be safe before the first Exec().
// ---------------------------------------------------------------------------

TEST(IORedirectApiTest, ConstructAndDestroyWithoutSession)
{
    IORedirect redirect(IORedirect::OutputCallback{});
}

TEST(IORedirectApiTest, WriteStdinBeforeExecReturnsZero)
{
    IORedirect redirect(IORedirect::OutputCallback{});
    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), 0);
}

TEST(IORedirectApiTest, WriteStdinWithEmptyDataReturnsZero)
{
    IORedirect redirect(IORedirect::OutputCallback{});
    EXPECT_EQ(redirect.WriteStdin(AsBytes("")), 0);
    EXPECT_EQ(redirect.WriteStdin(gsl::span<const char>{}), 0);
}

TEST(IORedirectApiTest, CloseStdinWithoutSessionIsNoOp)
{
    IORedirect redirect(IORedirect::OutputCallback{});
    redirect.CloseStdin();
    redirect.CloseStdin();
    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), 0);
}

TEST(IORedirectApiTest, ResetWithoutSessionIsNoOp)
{
    IORedirect redirect(IORedirect::OutputCallback{});
    redirect.Reset();
    redirect.Reset();
    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), 0);
}

// ---------------------------------------------------------------------------
// Session lifecycle.
// ---------------------------------------------------------------------------

TEST_F(IORedirectTest, ExecWithoutOutputDeliversNothing)
{
    IORedirect redirect(RecordOutput(Recorder()));
    bool called = false;

    redirect.Exec([&called] { called = true; });

    EXPECT_TRUE(called);
    redirect.Reset();
    EXPECT_EQ(Recorder()->CallbackCount(), 0U);
    EXPECT_TRUE(Recorder()->Stdout().empty());
    EXPECT_TRUE(Recorder()->Stderr().empty());
}

TEST_F(IORedirectTest, ExecCallsFunctionExactlyOncePerCall)
{
    IORedirect redirect(RecordOutput(Recorder()));
    uint32_t calls = 0;

    redirect.Exec([&calls] { ++calls; });
    EXPECT_EQ(calls, 1U);

    redirect.Exec([&calls] { ++calls; });
    EXPECT_EQ(calls, 2U);
}

TEST(IORedirectApiTest, ExecWithoutCallbackKeepsSessionRunning)
{
    IORedirect redirect(IORedirect::OutputCallback{});

    redirect.Exec([] { WriteStdoutBytes("ignored"); });

    // The session starts without a callback to deliver the output to: the worker threads drain the pipes,
    // and stdin is open, so a write is attempted and fails on the child-side read end that Exec() closed.
    EXPECT_EQ(redirect.WriteStdin(AsBytes("x")), -1);
    redirect.CloseStdin();
    EXPECT_EQ(redirect.WriteStdin(AsBytes("x")), 0);
}

TEST_F(IORedirectTest, OutputIsDeliveredOnlyAfterExecReturns)
{
    // The worker threads start after the function returns, so the output written inside the function is
    // delivered afterwards and the caller keeps control over the object while the function runs.
    IORedirect redirect(RecordOutput(Recorder()));
    bool calledInsideFunction = false;

    redirect.Exec([this, &calledInsideFunction]
    {
        WriteStdoutBytes("data");
        calledInsideFunction = (Recorder()->CallbackCount() != 0U);
    });

    EXPECT_FALSE(calledInsideFunction);
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 4, outputTimeout));
    EXPECT_EQ(Recorder()->Stdout(), "data");
}

TEST_F(IORedirectTest, WriteStdinWithoutReaderReturnsError)
{
    // Exec() closes the child-side read end of stdin, so nobody reads the data.
    IORedirect redirect(RecordOutput(Recorder()));
    redirect.Exec([] {});

    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), -1);
}

TEST_F(IORedirectTest, WriteStdinWithEmptyDataInSessionReturnsZero)
{
    // An empty write is not an error even though the child-side read end is already closed: the checks below do
    // not depend on the state of the pipe.
    IORedirect redirect(RecordOutput(Recorder()));
    redirect.Exec([] {});

    EXPECT_EQ(redirect.WriteStdin(AsBytes("")), 0);
    EXPECT_EQ(redirect.WriteStdin(gsl::span<const char>{}), 0);
    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), -1);
}

TEST_F(IORedirectTest, WriteStdinAfterCloseStdinReturnsZero)
{
    IORedirect redirect(RecordOutput(Recorder()));
    redirect.Exec([] {});

    redirect.CloseStdin();
    redirect.CloseStdin();

    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), 0);
}

TEST_F(IORedirectTest, WriteStdinAfterResetReturnsZero)
{
    IORedirect redirect(RecordOutput(Recorder()));
    redirect.Exec([] {});

    redirect.Reset();

    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), 0);
}

TEST_F(IORedirectTest, ResetIsIdempotentAfterSession)
{
    IORedirect redirect(RecordOutput(Recorder()));
    redirect.Exec([] { WriteStdoutBytes("done"); });
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 4, outputTimeout));

    redirect.Reset();
    redirect.Reset();

    EXPECT_EQ(Recorder()->Stdout(), "done");
}

TEST_F(IORedirectTest, ExecAfterResetStartsFreshSession)
{
    IORedirect redirect(RecordOutput(Recorder()));
    redirect.Exec([] { WriteStdoutBytes("first"); });
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 5, outputTimeout));
    redirect.Reset();

    redirect.Exec([] { WriteStdoutBytes("second"); });
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 11, outputTimeout));

    EXPECT_EQ(Recorder()->Stdout(), "firstsecond");
}

TEST_F(IORedirectTest, ExecReplacesPreviousSession)
{
    IORedirect redirect(RecordOutput(Recorder()));
    redirect.Exec([] { WriteStdoutBytes("old"); });
    // Wait until the first session has delivered its data, so the test does not depend on the race
    // between the worker thread and the session being replaced.
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 3, outputTimeout));

    redirect.Exec([] { WriteStdoutBytes("new"); });
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 6, outputTimeout));

    EXPECT_EQ(Recorder()->Stdout(), "oldnew");
}

TEST_F(IORedirectTest, ExecRepeatedlyStartsIndependentSessions)
{
    // Every call finishes the previous session and starts a new one, so a long series of sessions must deliver
    // each session's output exactly once and in the order of the calls.
    constexpr uint32_t sessionCount = 8;
    IORedirect redirect(RecordOutput(Recorder()));
    std::string expected;

    for (uint32_t i = 0; i < sessionCount; ++i)
    {
        const std::string chunk = "session" + std::to_string(i) + ";";
        expected += chunk;
        redirect.Exec([&chunk] { WriteStdoutBytes(chunk); });
        ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, expected.size(), outputTimeout))
            << "session " << i << " did not deliver its output";
    }

    EXPECT_EQ(Recorder()->Stdout(), expected);
}

TEST_F(IORedirectTest, ExecCreatesFreshStdinPipeForEachSession)
{
    IORedirect redirect(RecordOutput(Recorder()));
    redirect.Exec([] {});
    redirect.CloseStdin();
    ASSERT_EQ(redirect.WriteStdin(AsBytes("x")), 0);

    // The new session has its own stdin pipe: the closed one from the previous session is not reused.
    redirect.Exec([] {});
    EXPECT_EQ(redirect.WriteStdin(AsBytes("x")), -1); // Child-side read end is already closed.
    redirect.CloseStdin();
    EXPECT_EQ(redirect.WriteStdin(AsBytes("x")), 0);
}

TEST_F(IORedirectTest, DestructorAfterSessionIsSafe)
{
    // Destruction stops the workers, so data still unread at that moment may be dropped. The output is
    // awaited before the object is destroyed, which checks that the teardown after output delivery is clean.
    {
        IORedirect redirect(RecordOutput(Recorder()));
        redirect.Exec([] { WriteStdoutBytes("bye"); });
        ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 3, outputTimeout));
    }
    EXPECT_EQ(Recorder()->Stdout(), "bye");
}

TEST_F(IORedirectTest, InstancesDeliverOutputIndependently)
{
    // Every object owns its own pipes and worker threads, so the session of one instance must neither take
    // over the output of another nor close the session of another.
    const auto secondRecorder = std::make_shared<OutputRecorder>();
    IORedirect first(RecordOutput(Recorder()));
    IORedirect second(RecordOutput(secondRecorder));

    first.Exec([] { WriteStdoutBytes("first"); });
    second.Exec([] { WriteStdoutBytes("second"); });

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 5, outputTimeout));
    ASSERT_TRUE(secondRecorder->WaitForSize(StreamType::Stdout, 6, outputTimeout));
    EXPECT_EQ(Recorder()->Stdout(), "first");
    EXPECT_EQ(secondRecorder->Stdout(), "second");
    // The session of the first instance is still running: its stdin is open, while the child-side read end
    // was closed by the Exec() call.
    EXPECT_EQ(first.WriteStdin(AsBytes("x")), -1);
}

// ---------------------------------------------------------------------------
// Output routing (in-process writes stand in for the child process).
// ---------------------------------------------------------------------------

TEST_F(IORedirectTest, StdoutWrittenInsideExecIsDeliveredToStdoutCallback)
{
    IORedirect redirect(RecordOutput(Recorder()));

    redirect.Exec([] { WriteStdoutBytes("stdout-data"); });

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 11, outputTimeout));
    EXPECT_EQ(Recorder()->Stdout(), "stdout-data");
    EXPECT_TRUE(Recorder()->Stderr().empty());
}

TEST_F(IORedirectTest, BinaryDataIsDeliveredWithoutTruncation)
{
    // The data contains null bytes, so the output must be delivered by its length and not up to the first
    // null character.
    IORedirect redirect(RecordOutput(Recorder()));
    const std::string data("a\0b\0c", 5);

    redirect.Exec([&data] { WriteStdoutBytes(data); });

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, data.size(), outputTimeout));
    EXPECT_EQ(Recorder()->Stdout(), data);
}

TEST_F(IORedirectTest, StderrWrittenInsideExecIsDeliveredToStderrCallback)
{
    IORedirect redirect(RecordOutput(Recorder()));

    redirect.Exec([] { WriteStderrBytes("stderr-data"); });

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stderr, 11, outputTimeout));
    EXPECT_EQ(Recorder()->Stderr(), "stderr-data");
    EXPECT_TRUE(Recorder()->Stdout().empty());
}

TEST_F(IORedirectTest, StdoutAndStderrAreKeptSeparate)
{
    IORedirect redirect(RecordOutput(Recorder()));

    redirect.Exec([]
    {
        WriteStdoutBytes("out1");
        WriteStderrBytes("err1");
        WriteStdoutBytes("out2");
    });

    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 8, outputTimeout));
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stderr, 4, outputTimeout));
    EXPECT_EQ(Recorder()->Stdout(), "out1out2");
    EXPECT_EQ(Recorder()->Stderr(), "err1");
}

TEST_F(IORedirectTest, CloseStdinDoesNotStopOutputDelivery)
{
    IORedirect redirect(RecordOutput(Recorder()));

    redirect.Exec([]
    {
        WriteStdoutBytes("out");
        WriteStderrBytes("err");
    });
    redirect.CloseStdin();

    // Closing stdin signals EOF to the child process only, so the output that has already been written to
    // the pipes is still delivered.
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 3, outputTimeout));
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stderr, 3, outputTimeout));
    EXPECT_EQ(Recorder()->Stdout(), "out");
    EXPECT_EQ(Recorder()->Stderr(), "err");
}

TEST_F(IORedirectTest, StandardStreamsPointToPipesInsideExec)
{
    const StdStreamIdentity before = GetStdStreamIdentity();
    StdStreamIdentity inside{};
    IORedirect redirect(RecordOutput(Recorder()));

    redirect.Exec([&inside] { inside = GetStdStreamIdentity(); });

    // Every standard stream is redirected to its own pipe, so none of them still refers to its original object or
    // shares a pipe with another stream.
    for (size_t i = 0; i < inside.size(); ++i)
    {
        EXPECT_NE(inside.at(i), before.at(i)) << "standard stream " << i << " was not redirected";
        for (size_t j = i + 1; j < inside.size(); ++j)
        {
            EXPECT_NE(inside.at(i), inside.at(j)) << "standard streams " << i << " and " << j << " share a pipe";
        }
    }
}

TEST_F(IORedirectTest, ExecRestoresStandardStreams)
{
    const StdStreamIdentity before = GetStdStreamIdentity();
    IORedirect redirect(RecordOutput(Recorder()));

    redirect.Exec([] { WriteStdoutBytes("x"); });
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 1, outputTimeout));

    EXPECT_EQ(GetStdStreamIdentity(), before);
}

TEST_F(IORedirectTest, OutputCallbackRunsOnWorkerThread)
{
    // The callback is invoked from a worker thread, so a slow callback cannot block the Exec() call and the
    // caller keeps control over the object while the output is delivered.
    const std::thread::id callerThread = std::this_thread::get_id();
    std::atomic<std::thread::id> callbackThread{};
    IORedirect redirect([&callbackThread](StreamType, gsl::span<char>)
    { callbackThread = std::this_thread::get_id(); });

    redirect.Exec([] { WriteStdoutBytes("data"); });

    ASSERT_TRUE(WaitUntil([&callbackThread] { return callbackThread.load() != std::thread::id{}; }, outputTimeout));
    EXPECT_NE(callbackThread.load(), callerThread);
}

// ---------------------------------------------------------------------------
// Exception safety.
// ---------------------------------------------------------------------------

TEST_F(IORedirectTest, ExceptionFromFunctionIsPropagated)
{
    IORedirect redirect(RecordOutput(Recorder()));

    EXPECT_THROW(redirect.Exec([] { throw std::runtime_error("launch failed"); }), std::runtime_error);
}

TEST_F(IORedirectTest, ExceptionFromFunctionRestoresStandardStreams)
{
    const StdStreamIdentity before = GetStdStreamIdentity();
    IORedirect redirect(RecordOutput(Recorder()));

    EXPECT_THROW(redirect.Exec([] { throw std::runtime_error("launch failed"); }), std::runtime_error);

    EXPECT_EQ(GetStdStreamIdentity(), before);
}

TEST_F(IORedirectTest, ExceptionFromFunctionReleasesSession)
{
    IORedirect redirect(RecordOutput(Recorder()));
    EXPECT_THROW(redirect.Exec([] { throw std::runtime_error("launch failed"); }), std::runtime_error);

    // The session has been released, so stdin is closed and the object can start a new session.
    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), 0);

    redirect.Exec([] { WriteStdoutBytes("again"); });
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 5, outputTimeout));
    EXPECT_EQ(Recorder()->Stdout(), "again");
}

TEST_F(IORedirectTest, ExceptionFromCallbackDoesNotEscapeWorkerThread)
{
    // An exception escaping a worker thread terminates the process, so reaching the end of the test
    // proves that the exception was contained.
    std::atomic<uint32_t> calls{0};
    IORedirect redirect([&calls](StreamType, gsl::span<char>)
    {
        ++calls;
        throw std::runtime_error("callback failed");
    });

    redirect.Exec([] { WriteStdoutBytes("data"); });

    ASSERT_TRUE(WaitUntil([&calls] { return calls.load() >= 1U; }, outputTimeout));
    redirect.Reset();
    EXPECT_EQ(calls.load(), 1U);
}

// ---------------------------------------------------------------------------
// Reset() timing.
// ---------------------------------------------------------------------------

TEST_F(IORedirectTest, ResetReturnsPromptlyAfterSession)
{
    IORedirect redirect(RecordOutput(Recorder()));
    redirect.Exec([] { WriteStdoutBytes("x"); });
    ASSERT_TRUE(Recorder()->WaitForSize(StreamType::Stdout, 1, outputTimeout));

    const auto elapsed = ElapsedTime([&redirect] { redirect.Reset(); });

    EXPECT_LT(elapsed, resetTimeout);
}

} // unnamed namespace
