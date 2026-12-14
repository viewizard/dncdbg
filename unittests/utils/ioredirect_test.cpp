// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Behavior of IORedirect that must be the same on every platform. The child process tests are in
// ioredirect_unix_test.cpp (macOS, Linux) and ioredirect_win32_test.cpp (Windows).

#include "ioredirect_test_util.h"
#include "utils/ioredirect.h"
#include <atomic>
#include <chrono>
#include <gsl/span>
#include <gtest/gtest.h>
#include <memory>
#include <stdexcept>
#include <string>

namespace
{

using dncdbg::IORedirect;
using ioredirect_test::AsBytes;
using ioredirect_test::GetStdStreamIdentity;
using ioredirect_test::OutputRecorder;
using ioredirect_test::outputTimeout;
using ioredirect_test::RecordOutput;
using ioredirect_test::resetTimeout;
using ioredirect_test::StdStreamIdentity;
using ioredirect_test::StreamType;
using ioredirect_test::WaitUntil;
using ioredirect_test::WriteStderrBytes;
using ioredirect_test::WriteStdoutBytes;

// Returns the elapsed time of the call, so that tests can check that a call does not block.
template <typename Callable>
std::chrono::milliseconds ElapsedTime(Callable callable)
{
    const auto start = std::chrono::steady_clock::now();
    callable();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
}

class IORedirectTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        recorder_ = std::make_shared<OutputRecorder>();
    }

    std::shared_ptr<OutputRecorder> recorder_;
};

// ---------------------------------------------------------------------------
// Session-less use: every call must be safe before the first Exec().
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
    IORedirect redirect(RecordOutput(recorder_));
    bool called = false;

    redirect.Exec(
        [&called]
        {
            called = true;
        });

    EXPECT_TRUE(called);
    redirect.Reset();
    EXPECT_EQ(recorder_->CallbackCount(), 0U);
    EXPECT_TRUE(recorder_->Stdout().empty());
    EXPECT_TRUE(recorder_->Stderr().empty());
}

TEST_F(IORedirectTest, ExecCallsFunctionExactlyOnce)
{
    IORedirect redirect(RecordOutput(recorder_));
    int calls = 0;

    redirect.Exec(
        [&calls]
        {
            ++calls;
        });

    EXPECT_EQ(calls, 1);
}

TEST_F(IORedirectTest, WriteStdinWithoutReaderReturnsError)
{
    // Exec() closes the child-side read end of stdin, so nobody reads the data.
    IORedirect redirect(RecordOutput(recorder_));
    redirect.Exec(
        []
        {
        });

    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), -1);
}

TEST_F(IORedirectTest, WriteStdinAfterCloseStdinReturnsZero)
{
    IORedirect redirect(RecordOutput(recorder_));
    redirect.Exec(
        []
        {
        });

    redirect.CloseStdin();
    redirect.CloseStdin();

    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), 0);
}

TEST_F(IORedirectTest, WriteStdinAfterResetReturnsZero)
{
    IORedirect redirect(RecordOutput(recorder_));
    redirect.Exec(
        []
        {
        });

    redirect.Reset();

    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), 0);
}

TEST_F(IORedirectTest, ResetIsIdempotentAfterSession)
{
    IORedirect redirect(RecordOutput(recorder_));
    redirect.Exec(
        []
        {
            WriteStdoutBytes("done");
        });
    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stdout, 4, outputTimeout));

    redirect.Reset();
    redirect.Reset();

    EXPECT_EQ(recorder_->Stdout(), "done");
}

TEST_F(IORedirectTest, ExecAfterResetStartsFreshSession)
{
    IORedirect redirect(RecordOutput(recorder_));
    redirect.Exec(
        []
        {
            WriteStdoutBytes("first");
        });
    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stdout, 5, outputTimeout));
    redirect.Reset();

    redirect.Exec(
        []
        {
            WriteStdoutBytes("second");
        });
    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stdout, 11, outputTimeout));

    EXPECT_EQ(recorder_->Stdout(), "firstsecond");
}

TEST_F(IORedirectTest, ExecReplacesPreviousSession)
{
    IORedirect redirect(RecordOutput(recorder_));
    redirect.Exec(
        []
        {
            WriteStdoutBytes("old");
        });
    // Wait until the first session has delivered its data, so the test does not depend on the race
    // between the worker thread and the session being finished.
    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stdout, 3, outputTimeout));

    redirect.Exec(
        []
        {
            WriteStdoutBytes("new");
        });
    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stdout, 6, outputTimeout));

    EXPECT_EQ(recorder_->Stdout(), "oldnew");
}

TEST_F(IORedirectTest, ExecCreatesFreshStdinPipeForEachSession)
{
    IORedirect redirect(RecordOutput(recorder_));
    redirect.Exec(
        []
        {
        });
    redirect.CloseStdin();
    ASSERT_EQ(redirect.WriteStdin(AsBytes("x")), 0);

    // The new session has its own stdin pipe: the closed one from the previous session is not reused.
    redirect.Exec(
        []
        {
        });
    EXPECT_EQ(redirect.WriteStdin(AsBytes("x")), -1); // Child-side read end is already closed.
    redirect.CloseStdin();
    EXPECT_EQ(redirect.WriteStdin(AsBytes("x")), 0);
}

TEST_F(IORedirectTest, DestructorAfterSessionIsSafe)
{
    // Destruction stops the workers, so data still unread at that moment may be dropped. The output is
    // awaited before the object is destroyed, which checks that teardown after output is clean.
    {
        IORedirect redirect(RecordOutput(recorder_));
        redirect.Exec(
            []
            {
                WriteStdoutBytes("bye");
            });
        ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stdout, 3, outputTimeout));
    }
    EXPECT_EQ(recorder_->Stdout(), "bye");
}

// ---------------------------------------------------------------------------
// Output routing (in-process writes stand in for the child process).
// ---------------------------------------------------------------------------

TEST_F(IORedirectTest, StdoutWrittenInsideExecIsDeliveredToStdoutCallback)
{
    IORedirect redirect(RecordOutput(recorder_));

    redirect.Exec(
        []
        {
            WriteStdoutBytes("stdout-data");
        });

    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stdout, 11, outputTimeout));
    EXPECT_EQ(recorder_->Stdout(), "stdout-data");
    EXPECT_TRUE(recorder_->Stderr().empty());
}

TEST_F(IORedirectTest, StderrWrittenInsideExecIsDeliveredToStderrCallback)
{
    IORedirect redirect(RecordOutput(recorder_));

    redirect.Exec(
        []
        {
            WriteStderrBytes("stderr-data");
        });

    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stderr, 11, outputTimeout));
    EXPECT_EQ(recorder_->Stderr(), "stderr-data");
    EXPECT_TRUE(recorder_->Stdout().empty());
}

TEST_F(IORedirectTest, StdoutAndStderrAreKeptSeparate)
{
    IORedirect redirect(RecordOutput(recorder_));

    redirect.Exec(
        []
        {
            WriteStdoutBytes("out1");
            WriteStderrBytes("err1");
            WriteStdoutBytes("out2");
        });

    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stdout, 8, outputTimeout));
    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stderr, 4, outputTimeout));
    EXPECT_EQ(recorder_->Stdout(), "out1out2");
    EXPECT_EQ(recorder_->Stderr(), "err1");
}

TEST_F(IORedirectTest, StandardStreamsPointToPipesInsideExec)
{
    const StdStreamIdentity before = GetStdStreamIdentity();
    StdStreamIdentity inside{};
    IORedirect redirect(RecordOutput(recorder_));

    redirect.Exec(
        [&inside]
        {
            inside = GetStdStreamIdentity();
        });

    EXPECT_NE(inside, before);
}

TEST_F(IORedirectTest, ExecRestoresStandardStreams)
{
    const StdStreamIdentity before = GetStdStreamIdentity();
    IORedirect redirect(RecordOutput(recorder_));

    redirect.Exec(
        []
        {
            WriteStdoutBytes("x");
        });
    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stdout, 1, outputTimeout));

    EXPECT_EQ(GetStdStreamIdentity(), before);
}

TEST(IORedirectApiTest, ExecWithoutCallbackDoesNotCrash)
{
    IORedirect redirect(IORedirect::OutputCallback{});

    redirect.Exec(
        []
        {
            WriteStdoutBytes("ignored");
        });
    redirect.Reset();
}

// ---------------------------------------------------------------------------
// Exception safety.
// ---------------------------------------------------------------------------

TEST_F(IORedirectTest, ExceptionFromFunctionIsPropagated)
{
    IORedirect redirect(RecordOutput(recorder_));

    EXPECT_THROW(redirect.Exec(
                     []
                     {
                         throw std::runtime_error("launch failed");
                     }),
                 std::runtime_error);
}

TEST_F(IORedirectTest, ExceptionFromFunctionRestoresStandardStreams)
{
    const StdStreamIdentity before = GetStdStreamIdentity();
    IORedirect redirect(RecordOutput(recorder_));

    EXPECT_THROW(redirect.Exec(
                     []
                     {
                         throw std::runtime_error("launch failed");
                     }),
                 std::runtime_error);

    EXPECT_EQ(GetStdStreamIdentity(), before);
}

TEST_F(IORedirectTest, ExceptionFromFunctionReleasesSession)
{
    IORedirect redirect(RecordOutput(recorder_));
    EXPECT_THROW(redirect.Exec(
                     []
                     {
                         throw std::runtime_error("launch failed");
                     }),
                 std::runtime_error);

    // The session has been released, so stdin is closed and the object can start a new session.
    EXPECT_EQ(redirect.WriteStdin(AsBytes("data")), 0);

    redirect.Exec(
        []
        {
            WriteStdoutBytes("again");
        });
    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stdout, 5, outputTimeout));
    EXPECT_EQ(recorder_->Stdout(), "again");
}

TEST_F(IORedirectTest, ExceptionFromCallbackDoesNotEscapeWorkerThread)
{
    // An exception escaping a worker thread terminates the process, so reaching the end of the test
    // proves that the exception was contained.
    std::atomic<int> calls{0};
    IORedirect redirect(
        [&calls](StreamType, gsl::span<char>)
        {
            ++calls;
            throw std::runtime_error("callback failed");
        });

    redirect.Exec(
        []
        {
            WriteStdoutBytes("data");
        });

    ASSERT_TRUE(WaitUntil(
        [&calls]
        {
            return calls.load() >= 1;
        },
        outputTimeout));
    redirect.Reset();
    EXPECT_EQ(calls.load(), 1);
}

// ---------------------------------------------------------------------------
// Reset() timing.
// ---------------------------------------------------------------------------

TEST_F(IORedirectTest, ResetReturnsPromptlyAfterSession)
{
    IORedirect redirect(RecordOutput(recorder_));
    redirect.Exec(
        []
        {
            WriteStdoutBytes("x");
        });
    ASSERT_TRUE(recorder_->WaitForSize(StreamType::Stdout, 1, outputTimeout));

    const auto elapsed = ElapsedTime(
        [&redirect]
        {
            redirect.Reset();
        });

    EXPECT_LT(elapsed, resetTimeout);
}

} // unnamed namespace
