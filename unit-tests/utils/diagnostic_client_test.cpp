// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Platform-neutral part of the Diagnostic IPC client (utils/diagnostic_client.cpp): the lookup failure
// paths that do not need a live runtime endpoint. The full ResumeRuntime exchange is covered by
// diagnostic_client_unix_test.cpp (macOS / Linux) and diagnostic_client_win32_test.cpp (Windows).
// Built on all platforms.

#include "utils/diagnostic_client.h"
#include <gtest/gtest.h>
#include <limits>

#ifndef _WIN32
#include <palrt.h> // S_OK, FAILED, HRESULT_FROM_WIN32 (the Windows build gets them from winerror.h)
#endif

namespace
{

namespace client = DNCDbg::DiagnosticClient;

// No live process can own this PID: it is far above the maximum PID of Linux and macOS, and no
// diagnostic pipe for it exists on Windows.
constexpr uint32_t unusedPid = 0x7FFFFFF0U;

TEST(DiagnosticClientTest, ResumeRuntimeReturnsNotFoundWhenNoEndpointExists)
{
    EXPECT_EQ(client::ResumeRuntime(unusedPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

TEST(DiagnosticClientTest, ResumeRuntimeReturnsNotFoundForPidZero)
{
    EXPECT_EQ(client::ResumeRuntime(0), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

TEST(DiagnosticClientTest, ResumeRuntimeReturnsNotFoundForMaximumPid)
{
    EXPECT_EQ(client::ResumeRuntime(std::numeric_limits<uint32_t>::max()), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

TEST(DiagnosticClientTest, ResumeRuntimeReportsFailureAsFailedHResult)
{
    for (const uint32_t pid : {0U, unusedPid, std::numeric_limits<uint32_t>::max()})
    {
        const HRESULT hr = client::ResumeRuntime(pid);
        EXPECT_TRUE(FAILED(hr)) << "PID " << pid;
        EXPECT_NE(hr, S_OK) << "PID " << pid;
    }
}

TEST(DiagnosticClientTest, ResumeRuntimeIsRepeatableAcrossCalls)
{
    // The client is stateless: a failed call must not change the result of the next one.
    EXPECT_EQ(client::ResumeRuntime(unusedPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    EXPECT_EQ(client::ResumeRuntime(0), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    EXPECT_EQ(client::ResumeRuntime(unusedPid), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
}

} // unnamed namespace
