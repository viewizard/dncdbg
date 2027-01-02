// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Platform-neutral part of the Diagnostic IPC client (utils/diagnostic_client.cpp): the endpoint lookup failures,
// which need no live runtime. The full ResumeRuntime exchange is covered by diagnostic_client_unix_test.cpp
// (macOS / Linux) and diagnostic_client_win32_test.cpp (Windows). Built on all platforms.

#include "utils/diagnostic_client.h"
#include <gtest/gtest.h>
#include <limits>

#ifndef _WIN32
// S_OK, HRESULT_FROM_WIN32, ERROR_FILE_NOT_FOUND (the Windows build gets them from winerror.h).
#include <palrt.h>
#endif

namespace
{

namespace client = DNCDbg::DiagnosticClient;

// No live process can own this PID: it is far above the maximum PID of Linux and macOS, and no diagnostic pipe
// for it exists on Windows.
constexpr uint32_t unusedPid = 0x7FFFFFF0U;

// Covers the PIDs that no runtime endpoint can exist for: zero, a PID far above the range of a live process, and
// the largest 32-bit value. The endpoint name is derived from the PID on every platform, so each value gets a case
// of its own.
class DiagnosticClientUnknownPidTest : public ::testing::TestWithParam<uint32_t>
{
};

TEST_P(DiagnosticClientUnknownPidTest, ResumeRuntimeReportsNotFoundAsFailedHResult)
{
    // A missing endpoint is reported as the "file not found" failure HRESULT: any other value, a success code in
    // particular, would make an impossible resume look successful.
    const HRESULT hr = client::ResumeRuntime(GetParam());
    EXPECT_EQ(hr, HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    EXPECT_NE(hr, S_OK);
}

INSTANTIATE_TEST_SUITE_P(UnknownPids, DiagnosticClientUnknownPidTest,
                         ::testing::Values(0U, unusedPid, std::numeric_limits<uint32_t>::max()));

TEST(DiagnosticClientTest, ResumeRuntimeIsRepeatableAcrossCalls)
{
    // The client holds no state: a failed lookup must not change the result of the next one.
    EXPECT_EQ(client::ResumeRuntime(unusedPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    EXPECT_EQ(client::ResumeRuntime(std::numeric_limits<uint32_t>::max()), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    EXPECT_EQ(client::ResumeRuntime(unusedPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

} // unnamed namespace
