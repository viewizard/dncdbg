// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Behavior of USleep() and GetSystemEnvironment() that is the same on every platform. The
// implementations are in utils/platform_unix.cpp and utils/platform_win32.cpp, so this file is built
// and run on every platform. The OS-specific behavior of TerminateChildProcess() is tested in
// platform_unix_test.cpp (macOS, Linux) and platform_win32_test.cpp (Windows).

#include "utils/platform.h"
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <gtest/gtest.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{

using dncdbg::GetSystemEnvironment;
using dncdbg::USleep;

constexpr const char *testVariableName = "DNCDBG_PLATFORM_TEST_VARIABLE";

// A timer may end a sleep slightly before the steady clock shows that the requested time has passed,
// so the lower bound of the sleep duration is checked with this tolerance.
constexpr std::chrono::microseconds sleepToleranceUsec{2000};

// Upper bound for a call that must not block at all. It is generous on purpose: it only exists to
// detect a hang, not to measure performance.
constexpr std::chrono::seconds noBlockLimit{1};

void SetTestVariable(const char *value)
{
#ifdef _WIN32
    // _putenv_s() updates the CRT environment, which is the one GetSystemEnvironment() returns.
    if (_putenv_s(testVariableName, value) != 0)
    {
        throw std::runtime_error("_putenv_s() failed");
    }
#else
    if (setenv(testVariableName, value, 1) != 0)
    {
        throw std::runtime_error("setenv() failed");
    }
#endif
}

void UnsetTestVariable()
{
#ifdef _WIN32
    // On Windows an empty value removes the variable from the CRT environment.
    static_cast<void>(_putenv_s(testVariableName, ""));
#else
    static_cast<void>(unsetenv(testVariableName));
#endif
}

// Returns all entries of GetSystemEnvironment() whose name is `name`, in the "NAME=VALUE" form.
std::vector<std::string> FindEnvironmentEntries(std::string_view name)
{
    std::vector<std::string> found;
    for (char *const *entry = GetSystemEnvironment(); *entry != nullptr; ++entry)
    {
        const std::string_view text(*entry);
        const size_t separator = text.find('=');
        if (separator != std::string_view::npos && text.substr(0, separator) == name)
        {
            found.emplace_back(text);
        }
    }
    return found;
}

// ---------------------------------------------------------------------------
// USleep
// ---------------------------------------------------------------------------

TEST(PlatformUSleepTest, ZeroDurationDoesNotBlock)
{
    const auto start = std::chrono::steady_clock::now();
    USleep(0);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    EXPECT_LT(elapsed, noBlockLimit);
}

class PlatformUSleepDurationTest : public ::testing::TestWithParam<unsigned long>
{
};

TEST_P(PlatformUSleepDurationTest, SleepsAtLeastRequestedDuration)
{
    const auto requested = std::chrono::microseconds(static_cast<std::chrono::microseconds::rep>(GetParam()));

    const auto start = std::chrono::steady_clock::now();
    USleep(GetParam());
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);

    EXPECT_GE(elapsed + sleepToleranceUsec, requested);
}

INSTANTIATE_TEST_SUITE_P(Durations, PlatformUSleepDurationTest, ::testing::Values(1UL, 1000UL, 20000UL),
                         [](const ::testing::TestParamInfo<unsigned long> &info)
{
    return "Usec" + std::to_string(info.param);
});

// ---------------------------------------------------------------------------
// GetSystemEnvironment
// ---------------------------------------------------------------------------

TEST(PlatformEnvironmentTest, ReturnsNonEmptyNullTerminatedList)
{
    char **const environment = GetSystemEnvironment();
    ASSERT_NE(environment, nullptr);

    size_t count = 0;
    for (char *const *entry = environment; *entry != nullptr; ++entry)
    {
        ++count;
    }
    EXPECT_GT(count, 0U);
}

TEST(PlatformEnvironmentTest, EveryEntryContainsEqualsSign)
{
    // Entries have the "NAME=VALUE" form. On Windows the hidden per-drive entries ("=C:=C:\...")
    // have an empty name, but they still contain the separator.
    for (char *const *entry = GetSystemEnvironment(); *entry != nullptr; ++entry)
    {
        EXPECT_NE(std::string_view(*entry).find('='), std::string_view::npos) << *entry;
    }
}

class PlatformEnvironmentVariableTest : public ::testing::Test
{
  protected:

    void TearDown() override
    {
        UnsetTestVariable();
    }
};

TEST_F(PlatformEnvironmentVariableTest, ContainsVariableSetByProcess)
{
    SetTestVariable("first-value");

    const std::vector<std::string> entries = FindEnvironmentEntries(testVariableName);
    ASSERT_EQ(entries.size(), 1U);
    EXPECT_EQ(entries.at(0), std::string(testVariableName) + "=first-value");

    // The list must agree with the C library lookup.
    ASSERT_NE(std::getenv(testVariableName), nullptr);
    EXPECT_STREQ(std::getenv(testVariableName), "first-value");
}

TEST_F(PlatformEnvironmentVariableTest, ReflectsUpdatedValue)
{
    SetTestVariable("first-value");
    SetTestVariable("second-value");

    const std::vector<std::string> entries = FindEnvironmentEntries(testVariableName);
    ASSERT_EQ(entries.size(), 1U);
    EXPECT_EQ(entries.at(0), std::string(testVariableName) + "=second-value");
    ASSERT_NE(std::getenv(testVariableName), nullptr);
    EXPECT_STREQ(std::getenv(testVariableName), "second-value");
}

TEST_F(PlatformEnvironmentVariableTest, KeepsValueWithEqualsSign)
{
    SetTestVariable("key=value");

    const std::vector<std::string> entries = FindEnvironmentEntries(testVariableName);
    ASSERT_EQ(entries.size(), 1U);
    EXPECT_EQ(entries.at(0), std::string(testVariableName) + "=key=value");
    ASSERT_NE(std::getenv(testVariableName), nullptr);
    EXPECT_STREQ(std::getenv(testVariableName), "key=value");
}

TEST_F(PlatformEnvironmentVariableTest, DoesNotListRemovedVariable)
{
    SetTestVariable("first-value");
    UnsetTestVariable();

    EXPECT_TRUE(FindEnvironmentEntries(testVariableName).empty());
    EXPECT_EQ(std::getenv(testVariableName), nullptr);
}

} // unnamed namespace
