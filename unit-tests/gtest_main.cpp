// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Entry point of the unit test executable.
//
// GoogleTest has no per-test timeout: a test that blocks forever (a wait for a thread that never
// finishes, a socket read that never returns, and so on) hangs the whole test run. The watchdog
// below runs every test under a fixed time budget and terminates the process with a failure message
// when the budget is exceeded. A hung test thread cannot be interrupted in portable C++, so the
// process is terminated instead of continuing with the remaining tests.
//
// The entry point is provided here instead of using GoogleTest's gtest_main, because the watchdog
// must be running before the tests start.
//
// On 32-bit Windows the entry point is also declared explicitly as __cdecl: gtest_main is compiled
// with the googletest target's own calling convention, which does not match the rest of the project
// on x86, while this file is compiled with the project's flags, so the CRT always calls main()
// correctly. googletest sources are not modified: the test executable links GTest::gtest instead of
// GTest::gtest_main (see unit-tests/CMakeLists.txt).

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace
{

// Time budget of a single test execution.
constexpr std::chrono::seconds testTimeout{10};
// How often the watchdog thread checks the elapsed time of the running test.
constexpr std::chrono::milliseconds watchdogPollInterval{100};

// Tracks the test that is currently running and terminates the process when it exceeds testTimeout.
// The timeout is enforced by a separate thread, so a test thread that is blocked in any way cannot
// prevent the process from being terminated.
class TestTimeoutWatchdog final
{
  public:

    TestTimeoutWatchdog()
        : m_thread(&TestTimeoutWatchdog::Watch, this)
    {
    }

    ~TestTimeoutWatchdog()
    {
        {
            const std::scoped_lock lock(m_mutex);
            m_stop = true;
        }
        m_condition.notify_all();
        // The destructor must not propagate exceptions, so a join() failure is reported to stderr
        // instead. The failure is practically impossible: the thread is always joinable here.
        try
        {
            m_thread.join();
        }
        catch (const std::exception &e)
        {
            WriteToStderr(std::string("\n[  FAILED  ] failed to join the watchdog thread: ") + e.what() + "\n");
        }
    }

    TestTimeoutWatchdog(const TestTimeoutWatchdog &) = delete;
    TestTimeoutWatchdog &operator=(const TestTimeoutWatchdog &) = delete;
    TestTimeoutWatchdog(TestTimeoutWatchdog &&) = delete;
    TestTimeoutWatchdog &operator=(TestTimeoutWatchdog &&) = delete;

    // Starts the time budget of a test, replacing the state of the previous test.
    void StartTest(std::string testName)
    {
        {
            const std::scoped_lock lock(m_mutex);
            m_testName = std::move(testName);
            m_startTime = Clock::now();
            m_testRunning = true;
        }
        m_condition.notify_all();
    }

    // Ends the time budget of the running test.
    void StopTest()
    {
        const std::scoped_lock lock(m_mutex);
        m_testRunning = false;
        m_testName.clear();
    }

  private:

    using Clock = std::chrono::steady_clock;

    // Polls the running test until its time budget is exceeded or the program ends.
    void Watch()
    {
        std::unique_lock lock(m_mutex);
        while (!m_stop)
        {
            m_condition.wait_for(lock, watchdogPollInterval, [this] { return m_stop; });
            if (m_testRunning && Clock::now() - m_startTime > testTimeout)
            {
                const std::string testName = m_testName;
                lock.unlock();
                ReportTimeout(testName);
            }
        }
    }

    // Writes the message to stderr. The write result is ignored on purpose: a failed write does not
    // change what happens next.
    static void WriteToStderr(const std::string &message) noexcept
    {
        static_cast<void>(std::fputs(message.c_str(), stderr));
        static_cast<void>(std::fflush(stderr));
    }

    [[noreturn]] static void ReportTimeout(const std::string &testName)
    {
        const std::string message =
            "\n[  FAILED  ] " + testName + " (timed out after " + std::to_string(testTimeout.count()) + " seconds)\n";
        WriteToStderr(message);
        // _Exit() does not call atexit() handlers or destroy static objects. The hung test may be
        // holding locks that a normal exit would need, so the process is terminated directly.
        std::_Exit(EXIT_FAILURE);
    }

    std::mutex m_mutex;
    std::condition_variable m_condition;
    std::string m_testName;
    Clock::time_point m_startTime{};
    bool m_testRunning = false;
    bool m_stop = false;
    std::thread m_thread; // declared last, so the thread starts after the other members are initialized
};

// Tells the watchdog which test is running. OnTestStart() is called before the fixture constructor
// and OnTestEnd() after the fixture destructor, so SetUp() and TearDown() are covered as well.
class TestTimeoutListener final : public ::testing::EmptyTestEventListener
{
  public:

    explicit TestTimeoutListener(TestTimeoutWatchdog *pWatchdog)
        : m_pWatchdog(pWatchdog)
    {
    }

    void OnTestStart(const ::testing::TestInfo &testInfo) override
    {
        m_pWatchdog->StartTest(std::string(testInfo.test_suite_name()) + "." + testInfo.name());
    }

    void OnTestEnd(const ::testing::TestInfo & /*testInfo*/) override
    {
        m_pWatchdog->StopTest();
    }

  private:

    TestTimeoutWatchdog *m_pWatchdog;
};

} // unnamed namespace

#if defined(_WIN32) && defined(_M_IX86)
int __cdecl main(int argc, char **argv)
#else
int main(int argc, char **argv)
#endif
{
    ::testing::InitGoogleTest(&argc, argv);

    // The watchdog thread makes the test process multi-threaded, so death tests are forced to the
    // "threadsafe" style. In the default "fast" style the forked child runs the test code
    // immediately and may inherit a mutex that another thread holds, which deadlocks the child; the
    // "threadsafe" child re-executes the test binary instead and runs only the death test.
    GTEST_FLAG_SET(death_test_style, "threadsafe");

    // GoogleTest takes ownership of the listener and deletes it when the test program finishes. The
    // listener is only used while RUN_ALL_TESTS() is running, so it never touches the watchdog after
    // the local watchdog object is destroyed.
    TestTimeoutWatchdog watchdog;
    auto listener = std::make_unique<TestTimeoutListener>(&watchdog);
    ::testing::UnitTest::GetInstance()->listeners().Append(listener.release());

    return RUN_ALL_TESTS();
}
