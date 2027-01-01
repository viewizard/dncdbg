// Copyright (c) 2026-2027 Mikhail Kurinnoi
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

using DNCDbg::GetSystemEnvironment;
using DNCDbg::USleep;

constexpr const char *pTestVariableName = "DNCDBG_PLATFORM_TEST_VARIABLE";

// A timer may end a sleep slightly before the steady clock shows that the requested time has passed,
// so the lower bound of the sleep duration is checked with this tolerance.
constexpr std::chrono::microseconds sleepToleranceUsec{2000};

// Upper bound for a call that must not block at all. It is generous on purpose: it only exists to
// detect a hang, not to measure performance.
constexpr std::chrono::seconds noBlockLimit{1};

void SetTestVariable(const char *pValue)
{
#ifdef _WIN32
    // _putenv_s() updates the CRT environment, which is the one GetSystemEnvironment() returns.
    if (_putenv_s(pTestVariableName, pValue) != 0)
    {
        throw std::runtime_error("_putenv_s() failed");
    }
#else
    if (setenv(pTestVariableName, pValue, 1) != 0)
    {
        throw std::runtime_error("setenv() failed");
    }
#endif
}

void UnsetTestVariable()
{
#ifdef _WIN32
    // On Windows an empty value removes the variable from the CRT environment.
    _putenv_s(pTestVariableName, "");
#else
    unsetenv(pTestVariableName);
#endif
}

// Returns all entries of GetSystemEnvironment() whose name is `name`, in the "NAME=VALUE" form.
std::vector<std::string> FindEnvironmentEntries(std::string_view name)
{
    std::vector<std::string> found;
    for (char *const *ppEntry = GetSystemEnvironment(); *ppEntry != nullptr; ++ppEntry)
    {
        const std::string_view text(*ppEntry);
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
{ return "Usec" + std::to_string(info.param); });

// ---------------------------------------------------------------------------
// GetSystemEnvironment
// ---------------------------------------------------------------------------

TEST(PlatformEnvironmentTest, ReturnsNonEmptyNullTerminatedList)
{
    char **const ppEnvironment = GetSystemEnvironment();
    ASSERT_NE(ppEnvironment, nullptr);

    size_t count = 0;
    for (char *const *ppEntry = ppEnvironment; *ppEntry != nullptr; ++ppEntry)
    {
        ++count;
    }
    EXPECT_GT(count, 0U);
}

TEST(PlatformEnvironmentTest, EveryEntryContainsEqualsSign)
{
    // Entries have the "NAME=VALUE" form. On Windows the hidden per-drive entries ("=C:=C:\...")
    // have an empty name, but they still contain the separator.
    for (char *const *ppEntry = GetSystemEnvironment(); *ppEntry != nullptr; ++ppEntry)
    {
        EXPECT_NE(std::string_view(*ppEntry).find('='), std::string_view::npos) << *ppEntry;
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

    const std::vector<std::string> entries = FindEnvironmentEntries(pTestVariableName);
    ASSERT_EQ(entries.size(), 1U);
    EXPECT_EQ(entries.at(0), std::string(pTestVariableName) + "=first-value");

    // The list must agree with the C library lookup.
    ASSERT_NE(std::getenv(pTestVariableName), nullptr);
    EXPECT_STREQ(std::getenv(pTestVariableName), "first-value");
}

TEST_F(PlatformEnvironmentVariableTest, ReflectsUpdatedValue)
{
    SetTestVariable("first-value");
    SetTestVariable("second-value");

    const std::vector<std::string> entries = FindEnvironmentEntries(pTestVariableName);
    ASSERT_EQ(entries.size(), 1U);
    EXPECT_EQ(entries.at(0), std::string(pTestVariableName) + "=second-value");
    ASSERT_NE(std::getenv(pTestVariableName), nullptr);
    EXPECT_STREQ(std::getenv(pTestVariableName), "second-value");
}

TEST_F(PlatformEnvironmentVariableTest, KeepsValueWithEqualsSign)
{
    SetTestVariable("key=value");

    const std::vector<std::string> entries = FindEnvironmentEntries(pTestVariableName);
    ASSERT_EQ(entries.size(), 1U);
    EXPECT_EQ(entries.at(0), std::string(pTestVariableName) + "=key=value");
    ASSERT_NE(std::getenv(pTestVariableName), nullptr);
    EXPECT_STREQ(std::getenv(pTestVariableName), "key=value");
}

TEST_F(PlatformEnvironmentVariableTest, DoesNotListRemovedVariable)
{
    SetTestVariable("first-value");
    UnsetTestVariable();

    EXPECT_TRUE(FindEnvironmentEntries(pTestVariableName).empty());
    EXPECT_EQ(std::getenv(pTestVariableName), nullptr);
}

} // unnamed namespace
