// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Platform-neutral part of the Diagnostic IPC client (utils/diagnostic_client.cpp): the lookup failure
// paths that do not need a live runtime endpoint. The full ResumeRuntime exchange is covered by
// diagnostic_client_unix_test.cpp (macOS / Linux) and diagnostic_client_win32_test.cpp (Windows).
// Built on all platforms.

#include "utils/diagnostic_client.h"
#include <gtest/gtest.h>
#include <cstdint>
#include <limits>

#ifndef _WIN32
#include <palrt.h> // S_OK, FAILED, HRESULT_FROM_WIN32 (the Windows build gets them from winerror.h)
#endif

namespace
{

namespace client = dncdbg::DiagnosticClient;

// No live process can own this PID: it is far above pid_max on Linux and macOS, and the Windows
// pipe name derived from it does not exist.
constexpr uint32_t kUnusedPid = 0x7FFFFFF0U;

TEST(DiagnosticClientTest, ResumeRuntimeReturnsNotFoundWhenNoEndpointExists)
{
    EXPECT_EQ(client::ResumeRuntime(kUnusedPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

TEST(DiagnosticClientTest, ResumeRuntimeReturnsNotFoundForPidZero)
{
    EXPECT_EQ(client::ResumeRuntime(0), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

TEST(DiagnosticClientTest, ResumeRuntimeReturnsNotFoundForMaximumPid)
{
    EXPECT_EQ(client::ResumeRuntime(std::numeric_limits<uint32_t>::max()), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

TEST(DiagnosticClientTest, ResumeRuntimeFailureIsFailedHResult)
{
    const HRESULT result = client::ResumeRuntime(kUnusedPid);
    EXPECT_TRUE(FAILED(result));
    EXPECT_NE(result, S_OK);
}

TEST(DiagnosticClientTest, ResumeRuntimeKeepsNoStateBetweenCalls)
{
    // The client is stateless: a failed call must not change the result of the next one.
    EXPECT_EQ(client::ResumeRuntime(kUnusedPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    EXPECT_EQ(client::ResumeRuntime(0), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    EXPECT_EQ(client::ResumeRuntime(kUnusedPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

} // unnamed namespace
