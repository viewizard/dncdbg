// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DAP protocol loop (src/protocol/dap.cpp). The tests feed Content-Length framed requests to CommandLoop() through
// the standard input stream and check the messages written to the standard output stream. The debugger is
// represented by the shared ManagedDebugger test double (protocol/debugger_test_stub.h).

#include "config/config.h"
#include "protocol/dap.h"
#include "protocol/internal_helpers.h"
#include "unit-tests/protocol/debugger_test_stub.h"
#include "unit-tests/protocol/protocol_test_util.h"
#include "unit-tests/utils/filesystem_test_util.h"
#include "unit-tests/utils/remote_server_test_util.h"
#include "utils/print.h"
#include "utils/remote_server.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <gtest/gtest.h>
#include <iostream>
#include <iterator>
#include <json/json.hpp>
#include <memory>
#include <mutex>
#include <sstream>
#include <streambuf>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace
{

using nlohmann::json;

namespace Config = DNCDbg::Config;
namespace DAP = DNCDbg::DAP;
namespace Debugger = DNCDbg::ManagedDebugger;

using DNCDbg::StepType;
using DNCDbg::ThreadId;

using ProtocolTestUtil::DebuggerCallBlocker;
using ProtocolTestUtil::DebuggerStub;
using ProtocolTestUtil::ParseMessages;
using ProtocolTestUtil::ProtocolMessage;
using ProtocolTestUtil::Stub;

// Defaults of the DAP settings that the tests override where needed, so the tests do not depend on the
// environment of the test run.
constexpr uint32_t defaultDapRequestTimeoutMs = 15000;
constexpr uint32_t defaultDapRequestBodyLimit = 50U * 1024U * 1024U;

// Number of decimal digits in the largest 32-bit unsigned value, which is the longest Content-Length value.
constexpr size_t maxContentLengthDigits = 10;

// Upper bound for every test step that waits for another thread, so a broken implementation fails the test
// instead of hanging the whole test run.
constexpr std::chrono::milliseconds testTimeout{10000};

// Sequence number of the terminating `configurationDone` request appended by RunRequests(). Its response is also
// written to the protocol stream and the protocol log.
constexpr int32_t terminatingRequestSeq = 1000000;

// Size of the client receive buffer in the server mode test. One protocol message easily fits into it.
constexpr size_t serverReceiveBufferSize = 64 * 1024;

// Identifiers that the request handlers and the debugger test double report back.
constexpr int32_t testThreadId = 7;
constexpr int32_t stoppedThreadId = 42;
constexpr DWORD testProcessId = 4321;

// Values that the request tests send in the protocol messages: the line of the breakpoint of the
// setBreakpoints request, the sequence number of a response and the size of the large request body.
constexpr int32_t breakpointLine = 10;
constexpr int32_t responseSequenceNumber = 5;
constexpr size_t largeBodyPaddingSize = 70 * 1024;

// Captures the standard output stream into an internal buffer. The buffer is protected by a mutex, so a test can
// wait for a text fragment written by another thread, for example the command worker thread that emits a message.
// Unlike ProtocolTestUtil::StdoutCapture, the buffer is thread-safe, because the command loop writes to the stream
// from the command worker thread.
class StdoutCapture : public std::streambuf
{
  public:

    StdoutCapture() = default;

    ~StdoutCapture() override
    {
        static_cast<void>(Stop());
    }

    StdoutCapture(const StdoutCapture &) = delete;
    StdoutCapture &operator=(const StdoutCapture &) = delete;
    StdoutCapture(StdoutCapture &&) = delete;
    StdoutCapture &operator=(StdoutCapture &&) = delete;

    // Redirects std::cout into the internal buffer. Data written to the stream before the call is discarded.
    void Start()
    {
        static_cast<void>(Stop());
        {
            const std::scoped_lock lock(m_mutex);
            m_text.clear();
        }
        m_pSavedBuffer = std::cout.rdbuf(this);
    }

    // Restores std::cout and returns everything written to the stream since the matching Start() call. A call
    // without a matching Start() returns an empty string.
    [[nodiscard]] std::string Stop()
    {
        if (m_pSavedBuffer == nullptr)
        {
            return {};
        }

        std::cout.flush();
        std::cout.rdbuf(m_pSavedBuffer);
        m_pSavedBuffer = nullptr;
        const std::scoped_lock lock(m_mutex);
        return m_text;
    }

    // Returns true once the captured stream contains `text`. The call waits for at most `timeout`.
    [[nodiscard]] bool WaitForText(std::string_view text, std::chrono::milliseconds timeout)
    {
        std::unique_lock lock(m_mutex);
        return m_condition.wait_for(lock, timeout, [this, text]
        { return std::string_view(m_text).find(text) != std::string_view::npos; });
    }

  protected:

    int_type overflow(int_type ch) override
    {
        if (ch == traits_type::eof())
        {
            return traits_type::not_eof(ch);
        }

        const char value = traits_type::to_char_type(ch);
        Append(&value, 1);
        return ch;
    }

    std::streamsize xsputn(const char *pData, std::streamsize count) override
    {
        if (count <= 0)
        {
            return 0;
        }

        Append(pData, static_cast<size_t>(count));
        return count;
    }

    int sync() override
    {
        return 0;
    }

  private:

    void Append(const char *pData, size_t size)
    {
        {
            const std::scoped_lock lock(m_mutex);
            m_text.append(pData, size);
        }
        m_condition.notify_all();
    }

    std::mutex m_mutex;
    std::condition_variable m_condition;
    std::string m_text;
    std::streambuf *m_pSavedBuffer = nullptr;
};

// Redirects the standard input stream to an in-memory buffer that contains the protocol requests, and restores
// the stream on destruction.
class StdinRedirect
{
  public:

    explicit StdinRedirect(const std::string &input)
        : m_stream(input),
          m_pSavedBuffer(std::cin.rdbuf(m_stream.rdbuf()))
    {
        std::cin.clear();
    }

    ~StdinRedirect()
    {
        std::cin.rdbuf(m_pSavedBuffer);
        std::cin.clear();
    }

    StdinRedirect(const StdinRedirect &) = delete;
    StdinRedirect &operator=(const StdinRedirect &) = delete;
    StdinRedirect(StdinRedirect &&) = delete;
    StdinRedirect &operator=(StdinRedirect &&) = delete;

  private:

    std::istringstream m_stream;
    std::streambuf *m_pSavedBuffer = nullptr;
};

// A blocking input stream buffer that lets a test feed protocol requests in stages while CommandLoop() runs in
// another thread. Reading blocks until the test sends more data or closes the buffer, like a real protocol client.
class BlockingInputBuffer : public std::streambuf
{
  public:

    BlockingInputBuffer() = default;
    ~BlockingInputBuffer() override = default;

    BlockingInputBuffer(const BlockingInputBuffer &) = delete;
    BlockingInputBuffer &operator=(const BlockingInputBuffer &) = delete;
    BlockingInputBuffer(BlockingInputBuffer &&) = delete;
    BlockingInputBuffer &operator=(BlockingInputBuffer &&) = delete;

    // Appends the request text and wakes up a reader waiting for input.
    void Push(std::string_view text)
    {
        {
            const std::scoped_lock lock(m_mutex);
            m_text.append(text);
        }
        m_condition.notify_all();
    }

    // Marks the end of input, so pending and future reads report end of stream once the queued data is read.
    void Close()
    {
        {
            const std::scoped_lock lock(m_mutex);
            m_closed = true;
        }
        m_condition.notify_all();
    }

  protected:

    int_type underflow() override
    {
        std::unique_lock lock(m_mutex);
        m_condition.wait(lock, [this] { return m_position < m_text.size() || m_closed; });
        if (m_position >= m_text.size())
        {
            return traits_type::eof();
        }
        return traits_type::to_int_type(m_text.at(m_position));
    }

    int_type uflow() override
    {
        std::unique_lock lock(m_mutex);
        m_condition.wait(lock, [this] { return m_position < m_text.size() || m_closed; });
        if (m_position >= m_text.size())
        {
            return traits_type::eof();
        }
        return traits_type::to_int_type(m_text.at(m_position++));
    }

    std::streamsize xsgetn(char *pData, std::streamsize count) override
    {
        if (pData == nullptr || count <= 0)
        {
            return 0;
        }

        std::unique_lock lock(m_mutex);
        std::streamsize copied = 0;
        while (copied < count)
        {
            m_condition.wait(lock, [this] { return m_position < m_text.size() || m_closed; });
            const size_t available = m_text.size() - m_position;
            if (available == 0)
            {
                break;
            }

            const size_t chunk = std::min(static_cast<size_t>(count - copied), available);
            m_text.copy(pData + copied, chunk, m_position);
            m_position += chunk;
            copied += static_cast<std::streamsize>(chunk);
        }
        return copied;
    }

  private:

    std::mutex m_mutex;
    std::condition_variable m_condition;
    std::string m_text;
    size_t m_position{0};
    bool m_closed{false};
};

// Redirects the standard input stream to a BlockingInputBuffer and restores the stream on destruction.
class BlockingStdin
{
  public:

    BlockingStdin()
        : m_pSavedBuffer(std::cin.rdbuf(&m_buffer))
    {
        std::cin.clear();
    }

    ~BlockingStdin()
    {
        std::cin.rdbuf(m_pSavedBuffer);
        std::cin.clear();
    }

    BlockingStdin(const BlockingStdin &) = delete;
    BlockingStdin &operator=(const BlockingStdin &) = delete;
    BlockingStdin(BlockingStdin &&) = delete;
    BlockingStdin &operator=(BlockingStdin &&) = delete;

    void Send(std::string_view text)
    {
        m_buffer.Push(text);
    }

    void Close()
    {
        m_buffer.Close();
    }

  private:

    BlockingInputBuffer m_buffer;
    std::streambuf *m_pSavedBuffer = nullptr;
};

// Builds a DAP request object with the `arguments` field. The client sequence number is stored in `seq`.
json MakeRequest(int32_t seq, std::string_view command, const json &arguments = json::object())
{
    json request = json::object();
    request.emplace("seq", seq);
    request.emplace("type", "request");
    request.emplace("command", std::string(command));
    request.emplace("arguments", arguments);
    return request;
}

// Adds the Content-Length header to the JSON text of a DAP message.
std::string FrameMessage(std::string_view jsonText)
{
    std::string message = "Content-Length: ";
    message += std::to_string(jsonText.size());
    message += "\r\n\r\n";
    message.append(jsonText);
    return message;
}

// Builds a framed DAP request that a test sends through CommandLoop().
std::string SendRequest(int32_t seq, std::string_view command, const json &arguments = json::object())
{
    return FrameMessage(MakeRequest(seq, command, arguments).dump());
}

// Returns the arguments of a `setBreakpoints` request with one breakpoint at line 10 of "/app/app.cs".
json MakeSourceBreakpointsArguments()
{
    json breakpoint = json::object();
    breakpoint.emplace("line", breakpointLine);
    json breakpoints = json::array();
    breakpoints.push_back(std::move(breakpoint));
    json source = json::object();
    source.emplace("path", "/app/app.cs");
    json arguments = json::object();
    arguments.emplace("breakpoints", std::move(breakpoints));
    arguments.emplace("source", std::move(source));
    return arguments;
}

// Returns the arguments of a `setFunctionBreakpoints` request with one function breakpoint.
json MakeFunctionBreakpointsArguments()
{
    json breakpoint = json::object();
    breakpoint.emplace("name", "Demo.App.Main");
    json breakpoints = json::array();
    breakpoints.push_back(std::move(breakpoint));
    json arguments = json::object();
    arguments.emplace("breakpoints", std::move(breakpoints));
    return arguments;
}

// Returns the response message for `requestSeq`, or nullptr if there is no such response.
const json *FindResponse(const std::vector<ProtocolMessage> &messages, int32_t requestSeq)
{
    for (const ProtocolMessage &protocolMessage : messages)
    {
        const json &message = protocolMessage.message;
        if (message.value("type", std::string()) != "response" || !message.contains("request_seq"))
        {
            continue;
        }
        if (message.at("request_seq") == requestSeq)
        {
            return &message;
        }
    }
    return nullptr;
}

// Checks that the `message` field of a failed response starts with `prefix`. Error texts produced by
// nlohmann::json contain library-specific details after the prefix, so the tests do not compare them fully.
void ExpectMessageStartsWith(const json &response, std::string_view prefix)
{
    const std::string message = response.at("message");
    EXPECT_GE(message.size(), prefix.size()) << message;
    EXPECT_EQ(std::string_view(message).substr(0, prefix.size()), prefix);
}

// Checks the fields that every command response shares: the message type, the request sequence number, the
// echoed command name and the success flag. The `seq` field is assigned by the protocol layer.
void ExpectResponseFields(const json &response, int32_t requestSeq, std::string_view command, bool success)
{
    EXPECT_EQ(response.at("type"), "response");
    EXPECT_EQ(response.at("request_seq"), requestSeq);
    EXPECT_EQ(response.at("command"), std::string(command));
    EXPECT_EQ(response.at("success"), success);
    EXPECT_TRUE(response.contains("seq"));
}

// Returns the text content of `path`; fails the test if the file cannot be opened.
std::string ReadFileText(const std::filesystem::path &path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open())
    {
        ADD_FAILURE() << "Failed to open file " << path.u8string();
        return {};
    }
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// Returns the request sequence numbers of the responses written to the protocol log text `logText`, in log order.
// Every `<- (R) ` line must contain a complete JSON response object, otherwise the test fails.
std::vector<int32_t> ReadLoggedResponseSeqs(const std::string &logText)
{
    const std::string responsePrefix(DAP::LOG_RESPONSE);
    std::vector<int32_t> responseSeqs;
    size_t prefixPos = logText.find(responsePrefix);
    while (prefixPos != std::string::npos)
    {
        const size_t responseStart = prefixPos + responsePrefix.size();
        const size_t responseEnd = logText.find('\n', responseStart);
        if (responseEnd == std::string::npos)
        {
            ADD_FAILURE() << "Unterminated logged response: " << logText.substr(prefixPos);
            break;
        }

        const json response = json::parse(logText.substr(responseStart, responseEnd - responseStart));
        responseSeqs.push_back(response.at("request_seq").get<int32_t>());
        prefixPos = logText.find(responsePrefix, responseEnd);
    }
    return responseSeqs;
}

// Waits until `pBlocker` reports that CancelEvalRunning() was called, then releases the blocked debugger call.
// Returns false when the command loop did not reach the cancel queue handling within the test timeout.
bool WaitForCancelHandling(const std::shared_ptr<DebuggerCallBlocker> &pBlocker)
{
    std::unique_lock lock(pBlocker->mutex);
    const bool signaled =
        pBlocker->condition.wait_for(lock, testTimeout, [&pBlocker] { return pBlocker->cancelEvalRunningCalled; });
    pBlocker->blockSetSourceBreakpoints = false;
    lock.unlock();
    pBlocker->condition.notify_all();
    return signaled;
}

// Base fixture of the DAP protocol loop tests. The protocol loop uses process-wide state (the configuration,
// the session state gates, the test double and the standard streams), so every test starts from the state of a
// freshly started debugger.
class DapTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        ResetSessionGates();

        ConfigureDap();
        Config::SetServerMode(false);
        Config::SetRunningViaVsDbgUI(false);
        Config::SetLinesStartAt1(true);
        Config::SetColumnsStartAt1(true);

        Stub() = DebuggerStub{};
        m_capture.Start();
    }

    void TearDown() override
    {
        static_cast<void>(m_capture.Stop());
        static_cast<void>(DNCDbg::RemoteServer::Instance().Close());

        // Closes the protocol log if a test left it open, and restores the global state for the next test.
        DAP::CloseProtocolLog();
        Config::SetServerMode(false);
        Config::SetRunningViaVsDbgUI(false);
        Config::SetLinesStartAt1(true);
        Config::SetColumnsStartAt1(true);
        Config::Initialize({});
        ResetSessionGates();
        Stub() = DebuggerStub{};
    }

    // Resets the gates of the initialization sequence (see protocol/internal_helpers.h), which are process-wide.
    static void ResetSessionGates()
    {
        DAP::GetInitialized() = false;
        DAP::GetConfigurationDone() = false;
        DAP::GetProcessSetupComplete() = false;
    }

    // Applies the DAP settings that the command loop reads, overriding the process environment.
    static void ConfigureDap(uint32_t timeoutMs = defaultDapRequestTimeoutMs,
                             uint32_t bodyLimit = defaultDapRequestBodyLimit)
    {
        Config::Initialize({
            {"DNCDBG_DAP_REQUEST_TIMEOUT", std::to_string(timeoutMs)},
            {"DNCDBG_DAP_REQUEST_BODY_LIMIT", std::to_string(bodyLimit)},
        });
    }

    // Returns the text that the protocol layer wrote to the protocol stream since the previous call. The capture
    // is restarted for the next messages.
    [[nodiscard]] std::string TakeStreamText()
    {
        const std::string text = m_capture.Stop();
        m_capture.Start();
        return text;
    }

    // Returns the messages that the protocol layer wrote to the protocol stream since the previous call.
    [[nodiscard]] std::vector<ProtocolMessage> TakeMessages()
    {
        return ParseMessages(TakeStreamText());
    }

    // Runs the command loop on the `input` stream text and returns the messages emitted during the run.
    [[nodiscard]] std::vector<ProtocolMessage> RunCommandLoop(const std::string &input)
    {
        const StdinRedirect redirect(input);
        DAP::CommandLoop();
        return TakeMessages();
    }

    // Runs the command loop with a terminating synchronous `configurationDone` request, so all requests in
    // `requests` are completed before the input ends. The response to the terminating request is removed from
    // the result.
    [[nodiscard]] std::vector<ProtocolMessage> RunRequests(const std::string &requests)
    {
        std::vector<ProtocolMessage> messages =
            RunCommandLoop(requests + SendRequest(terminatingRequestSeq, "configurationDone"));
        EXPECT_FALSE(messages.empty());
        if (!messages.empty())
        {
            EXPECT_EQ(messages.back().message.at("request_seq"), terminatingRequestSeq);
            messages.pop_back();
        }
        return messages;
    }

    // Creates a call blocker that keeps SetSourceBreakpoints() blocked until the test releases it. The tests
    // that keep a debugger call in flight need it.
    static std::shared_ptr<DebuggerCallBlocker> MakeCallBlocker()
    {
        auto pBlocker = std::make_shared<DebuggerCallBlocker>();
        pBlocker->blockSetSourceBreakpoints = true;
        return pBlocker;
    }

    // Runs the command loop on the `input` stream text while the SetSourceBreakpoints() test double blocks.
    // The blocked call is released after the command loop reaches the cancel queue handling that the test
    // expects to observe.
    static void RunBlockedCommandLoop(const std::string &input, const std::shared_ptr<DebuggerCallBlocker> &pBlocker)
    {
        Stub().blocker = pBlocker;
        const StdinRedirect redirect(input);
        std::thread commandLoopThread([] { DAP::CommandLoop(); });

        const bool signaled = WaitForCancelHandling(pBlocker);
        commandLoopThread.join();

        EXPECT_TRUE(signaled) << "The command loop did not reach the cancel queue handling";
    }

    // Waits until the captured protocol stream contains `text`.
    [[nodiscard]] bool WaitForCapturedText(std::string_view text)
    {
        return m_capture.WaitForText(text, testTimeout);
    }

  private:

    StdoutCapture m_capture;
};

// -----------------------------------------------------------------------------
// Request processing and responses
// -----------------------------------------------------------------------------

TEST_F(DapTest, ProcessesRequestAndEmitsSuccessResponse)
{
    Stub().threads.emplace_back(ThreadId{testThreadId}, "main");

    const std::vector<ProtocolMessage> messages = RunRequests(SendRequest(1, "threads"));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    ExpectResponseFields(response, 1, "threads", true);
    ASSERT_TRUE(response.contains("body"));
    const json &threads = response.at("body").at("threads");
    ASSERT_TRUE(threads.is_array());
    ASSERT_EQ(threads.size(), 1U);
    EXPECT_EQ(threads.at(0).at("id"), testThreadId);
    EXPECT_EQ(threads.at(0).at("name"), "main");
    EXPECT_EQ(Stub().disconnectActions, (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Default}));
}

TEST_F(DapTest, ResponseMessagesUseSequentialProtocolSequenceNumbers)
{
    const std::vector<ProtocolMessage> messages =
        RunCommandLoop(SendRequest(1, "threads") + SendRequest(2, "configurationDone"));

    ASSERT_EQ(messages.size(), 2U);
    const json &firstResponse = messages.at(0).message;
    const json &secondResponse = messages.at(1).message;
    ExpectResponseFields(firstResponse, 1, "threads", true);
    ExpectResponseFields(secondResponse, 2, "configurationDone", true);
    EXPECT_EQ(secondResponse.at("seq").get<uint64_t>(), firstResponse.at("seq").get<uint64_t>() + 1U);
}

TEST_F(DapTest, ProcessesQueuedRequestsInOrder)
{
    const std::vector<ProtocolMessage> messages =
        RunRequests(SendRequest(1, "threads") + SendRequest(2, "loadedSources") + SendRequest(3, "modules"));

    ASSERT_EQ(messages.size(), 3U);
    ExpectResponseFields(messages.at(0).message, 1, "threads", true);
    ExpectResponseFields(messages.at(1).message, 2, "loadedSources", true);
    ExpectResponseFields(messages.at(2).message, 3, "modules", true);
}

TEST_F(DapTest, OmitsBodyWhenResponseBodyIsEmpty)
{
    const std::vector<ProtocolMessage> messages = RunRequests(SendRequest(1, "next", {{"threadId", testThreadId}}));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    ExpectResponseFields(response, 1, "next", true);
    EXPECT_FALSE(response.contains("body"));
    EXPECT_EQ(Stub().stepThreadId, testThreadId);
    EXPECT_EQ(Stub().stepType, StepType::StepOver);
}

TEST_F(DapTest, ReportsUnknownCommandFailure)
{
    const std::vector<ProtocolMessage> messages = RunRequests(SendRequest(1, "notACommand"));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    ExpectResponseFields(response, 1, "notACommand", false);
    EXPECT_EQ(response.at("message"), "Request 'notACommand' is not supported.");
    EXPECT_FALSE(response.contains("body"));
}

TEST_F(DapTest, ReportsDebuggerFailureWithFormattedErrorCode)
{
    Stub().getThreadsResult = E_FAIL;

    const std::vector<ProtocolMessage> messages = RunRequests(SendRequest(1, "threads"));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    ExpectResponseFields(response, 1, "threads", false);
    EXPECT_EQ(response.at("message"), "Failed command 'threads' : " + DNCDbg::FormatHexErrorCode(E_FAIL));
    EXPECT_FALSE(response.contains("body"));
}

TEST_F(DapTest, ReportsHandlerErrorMessageWithoutFallback)
{
    Stub().gotoResult = E_FAIL;
    Stub().output = "Cannot go to the target";

    const std::vector<ProtocolMessage> messages =
        RunRequests(SendRequest(1, "goto", {{"threadId", testThreadId}, {"targetId", 1}}));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    ExpectResponseFields(response, 1, "goto", false);
    EXPECT_EQ(response.at("message"), "Cannot go to the target");
}

// -----------------------------------------------------------------------------
// Request validation
// -----------------------------------------------------------------------------

TEST_F(DapTest, ReportsParseErrorForMalformedJSON)
{
    const std::vector<ProtocolMessage> messages = RunCommandLoop(FrameMessage("{invalid"));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    EXPECT_EQ(response.at("type"), "response");
    EXPECT_EQ(response.at("success"), false);
    EXPECT_FALSE(response.contains("request_seq"));
    EXPECT_FALSE(response.contains("command"));
    ExpectMessageStartsWith(response, "can't parse: ");
}

TEST_F(DapTest, ReportsParseErrorForMissingSequenceNumber)
{
    const std::vector<ProtocolMessage> messages =
        RunCommandLoop(FrameMessage(R"({"type":"request","command":"threads"})"));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    EXPECT_EQ(response.at("type"), "response");
    EXPECT_EQ(response.at("success"), false);
    EXPECT_FALSE(response.contains("request_seq"));
    EXPECT_FALSE(response.contains("command"));
    ExpectMessageStartsWith(response, "can't parse: ");
}

TEST_F(DapTest, ReportsParseErrorForMissingCommand)
{
    const std::vector<ProtocolMessage> messages = RunCommandLoop(FrameMessage(R"({"seq":1,"type":"request"})"));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    EXPECT_EQ(response.at("type"), "response");
    EXPECT_EQ(response.at("request_seq"), 1);
    EXPECT_EQ(response.at("success"), false);
    EXPECT_FALSE(response.contains("command"));
    ExpectMessageStartsWith(response, "can't parse: ");
}

TEST_F(DapTest, ReportsParseErrorForWrongRequestType)
{
    const std::vector<ProtocolMessage> messages =
        RunCommandLoop(FrameMessage(R"({"seq":2,"type":"event","command":"threads"})"));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    ExpectResponseFields(response, 2, "threads", false);
    EXPECT_EQ(response.at("message"), "can't parse: wrong request type!");
}

TEST_F(DapTest, ReportsParseErrorForNonStringRequestType)
{
    const std::vector<ProtocolMessage> messages =
        RunCommandLoop(FrameMessage(R"({"seq":3,"type":42,"command":"threads"})"));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    ExpectResponseFields(response, 3, "threads", false);
    EXPECT_EQ(response.at("message"), "can't parse: wrong request type!");
}

TEST_F(DapTest, ReportsParseErrorForNonStringCommand)
{
    const std::vector<ProtocolMessage> messages =
        RunCommandLoop(FrameMessage(R"({"seq":4,"type":"request","command":42})"));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    EXPECT_EQ(response.at("type"), "response");
    EXPECT_EQ(response.at("request_seq"), 4);
    EXPECT_EQ(response.at("success"), false);
    EXPECT_FALSE(response.contains("command"));
    ExpectMessageStartsWith(response, "can't parse: ");
}

TEST_F(DapTest, ReportsHandlerExceptionAsFailedResponse)
{
    // The `initialize` handler reads the request options with json::value(), which requires an object. The
    // capabilities event is emitted by the command loop before the handler runs, while InitializedEvent must
    // only follow a successful response.
    const std::vector<ProtocolMessage> messages = RunRequests(SendRequest(5, "initialize", 42));

    ASSERT_EQ(messages.size(), 2U);
    const json &event = messages.at(0).message;
    EXPECT_EQ(event.at("type"), "event");
    EXPECT_EQ(event.at("event"), "capabilities");
    const json &response = messages.at(1).message;
    ExpectResponseFields(response, responseSequenceNumber, "initialize", false);
    ExpectMessageStartsWith(response, "can't parse: ");
    EXPECT_FALSE(DAP::GetInitialized());
}

TEST_F(DapTest, ReportsParseErrorForEmptyBody)
{
    const std::vector<ProtocolMessage> messages = RunCommandLoop(FrameMessage(""));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    EXPECT_EQ(response.at("type"), "response");
    EXPECT_EQ(response.at("success"), false);
    EXPECT_FALSE(response.contains("request_seq"));
    EXPECT_FALSE(response.contains("command"));
    ExpectMessageStartsWith(response, "can't parse: ");
    EXPECT_EQ(Stub().disconnectActions, (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Default}));
}

TEST_F(DapTest, ReportsParseErrorForMissingType)
{
    const std::vector<ProtocolMessage> messages = RunCommandLoop(FrameMessage(R"({"seq":6,"command":"threads"})"));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    EXPECT_EQ(response.at("type"), "response");
    EXPECT_EQ(response.at("request_seq"), 6);
    EXPECT_EQ(response.at("command"), "threads");
    EXPECT_EQ(response.at("success"), false);
    ExpectMessageStartsWith(response, "can't parse: ");
}

TEST_F(DapTest, RequestWithoutArgumentsDefaultsToEmptyObject)
{
    const std::vector<ProtocolMessage> messages =
        RunRequests(FrameMessage(R"({"seq":1,"type":"request","command":"threads"})"));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    ExpectResponseFields(response, 1, "threads", true);
    ASSERT_TRUE(response.contains("body"));
    EXPECT_TRUE(response.at("body").at("threads").is_array());
}

TEST_F(DapTest, ContinuesAfterMalformedRequest)
{
    const std::vector<ProtocolMessage> messages = RunRequests(FrameMessage("{invalid") + SendRequest(2, "threads"));

    ASSERT_EQ(messages.size(), 2U);
    EXPECT_EQ(messages.at(0).message.at("success"), false);
    ExpectResponseFields(messages.at(1).message, 2, "threads", true);
}

// -----------------------------------------------------------------------------
// Protocol framing and limits
// -----------------------------------------------------------------------------

TEST_F(DapTest, AcceptsMaximumSizeHeader)
{
    const std::string body = MakeRequest(1, "threads").dump();
    const std::string lengthText = std::to_string(body.size());
    ASSERT_LE(lengthText.size(), maxContentLengthDigits);
    const std::string input = "Content-Length: " +
                              std::string(maxContentLengthDigits - lengthText.size(), '0') +
                              lengthText +
                              "\r\n\r\n" +
                              body;

    const std::vector<ProtocolMessage> messages = RunRequests(input);

    ASSERT_EQ(messages.size(), 1U);
    ExpectResponseFields(messages.front().message, 1, "threads", true);
}

TEST_F(DapTest, AcceptsLineFeedOnlyHeaderDelimiter)
{
    const std::string body = MakeRequest(1, "threads").dump();
    const std::string input = "Content-Length: " + std::to_string(body.size()) + "\n\n" + body;

    const std::vector<ProtocolMessage> messages = RunRequests(input);

    ASSERT_EQ(messages.size(), 1U);
    ExpectResponseFields(messages.front().message, 1, "threads", true);
}

TEST_F(DapTest, IgnoresUnknownHeaderFields)
{
    const std::string body = MakeRequest(1, "threads").dump();
    const std::string input = "A: b\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;

    const std::vector<ProtocolMessage> messages = RunRequests(input);

    ASSERT_EQ(messages.size(), 1U);
    ExpectResponseFields(messages.front().message, 1, "threads", true);
}

TEST_F(DapTest, AcceptsWhitespaceAroundContentLength)
{
    const std::string body = MakeRequest(1, "threads").dump();
    const std::string input = "Content-Length:   " + std::to_string(body.size()) + " \r\n\r\n" + body;

    const std::vector<ProtocolMessage> messages = RunRequests(input);

    ASSERT_EQ(messages.size(), 1U);
    ExpectResponseFields(messages.front().message, 1, "threads", true);
}

TEST_F(DapTest, RejectsOversizedHeaderWithLimitError)
{
    const std::string input = std::string(40, 'A') + "\r\n\r\n";
    const size_t maxHeaderSize = DAP::CONTENT_LENGTH.size() + maxContentLengthDigits + DAP::TWO_CRLF.size();
    const std::string expectedOutput =
        "Protocol error: DAP header exceeds the maximum size of " + std::to_string(maxHeaderSize) + " bytes.\n";

    const std::vector<ProtocolMessage> messages = RunCommandLoop(input);

    ASSERT_EQ(messages.size(), 1U);
    const json &event = messages.front().message;
    EXPECT_EQ(event.at("type"), "event");
    EXPECT_EQ(event.at("event"), "output");
    EXPECT_EQ(event.at("body").at("category"), "stderr");
    EXPECT_EQ(event.at("body").at("output"), expectedOutput);
    EXPECT_EQ(Stub().disconnectActions, (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Default}));
}

TEST_F(DapTest, RejectsMissingContentLength)
{
    const std::vector<ProtocolMessage> messages = RunCommandLoop("A: b\r\n\r\n");

    EXPECT_TRUE(messages.empty());
    EXPECT_EQ(Stub().disconnectActions, (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Default}));
}

TEST_F(DapTest, RejectsInvalidContentLengthHeaders)
{
    constexpr std::array<std::string_view, 4> cases{
        "Content-Length: abc\r\n\r\n",
        "Content-Length: -1\r\n\r\n",
        "Content-Length: 12x\r\n\r\n",
        "Content-Length: 12 34\r\n\r\n",
    };

    for (const std::string_view input : cases)
    {
        SCOPED_TRACE(input);
        Stub().disconnectActions.clear();

        const std::vector<ProtocolMessage> messages = RunCommandLoop(std::string(input));

        EXPECT_TRUE(messages.empty());
        EXPECT_EQ(Stub().disconnectActions,
                  (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Default}));
    }
}

TEST_F(DapTest, RejectsTruncatedBody)
{
    const std::vector<ProtocolMessage> messages = RunCommandLoop("Content-Length: 100\r\n\r\nabc");

    EXPECT_TRUE(messages.empty());
    EXPECT_EQ(Stub().disconnectActions, (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Default}));
}

TEST_F(DapTest, RejectsOversizedBodyWithLimitError)
{
    constexpr uint32_t bodyLimit = 32;
    ConfigureDap(defaultDapRequestTimeoutMs, bodyLimit);

    const std::vector<ProtocolMessage> messages = RunCommandLoop("Content-Length: 33\r\n\r\n");

    ASSERT_EQ(messages.size(), 1U);
    const json &event = messages.front().message;
    EXPECT_EQ(event.at("type"), "event");
    EXPECT_EQ(event.at("event"), "output");
    EXPECT_EQ(event.at("body").at("category"), "stderr");
    EXPECT_EQ(event.at("body").at("output"),
              "Protocol error: DAP request body exceeds the maximum size of 32 bytes.\n");
    EXPECT_EQ(Stub().disconnectActions, (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Default}));
}

TEST_F(DapTest, AcceptsBodyAtConfiguredLimit)
{
    const std::string body = MakeRequest(1, "configurationDone").dump();
    ConfigureDap(defaultDapRequestTimeoutMs, static_cast<uint32_t>(body.size()));

    const std::vector<ProtocolMessage> messages = RunCommandLoop(FrameMessage(body));

    ASSERT_EQ(messages.size(), 1U);
    ExpectResponseFields(messages.front().message, 1, "configurationDone", true);
}

TEST_F(DapTest, ZeroBodyLimitDisablesTheLimit)
{
    ConfigureDap(defaultDapRequestTimeoutMs, 0);

    const std::vector<ProtocolMessage> messages = RunRequests(SendRequest(1, "threads"));

    ASSERT_EQ(messages.size(), 1U);
    ExpectResponseFields(messages.front().message, 1, "threads", true);
}

TEST_F(DapTest, ReadsLargeRequestBodyInChunks)
{
    json arguments = json::object();
    arguments.emplace("padding", std::string(largeBodyPaddingSize, 'x'));

    const std::vector<ProtocolMessage> messages = RunRequests(SendRequest(1, "threads", arguments));

    ASSERT_EQ(messages.size(), 1U);
    ExpectResponseFields(messages.front().message, 1, "threads", true);
}

TEST_F(DapTest, EndOfInputTriggersForcedDisconnect)
{
    const std::vector<ProtocolMessage> messages = RunCommandLoop(std::string());

    EXPECT_TRUE(messages.empty());
    EXPECT_EQ(Stub().disconnectActions, (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Default}));
}

// -----------------------------------------------------------------------------
// Loop termination
// -----------------------------------------------------------------------------

TEST_F(DapTest, DisconnectCommandStopsCommandLoopAndIgnoresTrailingRequests)
{
    const std::vector<ProtocolMessage> messages =
        RunCommandLoop(SendRequest(1, "disconnect") + SendRequest(2, "threads"));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    ExpectResponseFields(response, 1, "disconnect", true);
    EXPECT_FALSE(response.contains("body"));
    EXPECT_EQ(Stub().disconnectActions, (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Default}));
}

TEST_F(DapTest, DisconnectFailureStillStopsCommandLoop)
{
    Stub().disconnectResult = E_FAIL;

    const std::vector<ProtocolMessage> messages =
        RunCommandLoop(SendRequest(1, "disconnect") + SendRequest(2, "threads"));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    ExpectResponseFields(response, 1, "disconnect", false);
    EXPECT_EQ(response.at("message"), "Failed command 'disconnect' : " + DNCDbg::FormatHexErrorCode(E_FAIL));
    EXPECT_EQ(Stub().disconnectActions, (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Default}));
}

// -----------------------------------------------------------------------------
// Post-command events
// -----------------------------------------------------------------------------

TEST_F(DapTest, InitializeEmitsCapabilitiesBeforeResponseAndInitializedAfter)
{
    BlockingStdin input;
    std::thread commandLoopThread([] { DAP::CommandLoop(); });

    input.Send(SendRequest(1, "initialize"));
    const bool initialized = WaitForCapturedText(R"("event":"initialized")");
    input.Close();
    commandLoopThread.join();

    ASSERT_TRUE(initialized);
    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 3U);
    const json &capabilitiesEvent = messages.at(0).message;
    EXPECT_EQ(capabilitiesEvent.at("type"), "event");
    EXPECT_EQ(capabilitiesEvent.at("event"), "capabilities");

    const json &response = messages.at(1).message;
    ExpectResponseFields(response, 1, "initialize", true);
    ASSERT_TRUE(response.contains("body"));
    EXPECT_EQ(response.at("body").at("supportsCancelRequest"), true);

    const json &initializedEvent = messages.at(2).message;
    EXPECT_EQ(initializedEvent.at("type"), "event");
    EXPECT_EQ(initializedEvent.at("event"), "initialized");
    EXPECT_EQ(Stub().initializeSessionCount, 1);
    EXPECT_TRUE(DAP::GetInitialized());
    EXPECT_FALSE(DAP::GetConfigurationDone());
    EXPECT_FALSE(DAP::GetProcessSetupComplete());
}

TEST_F(DapTest, FailedInitializeEmitsCapabilitiesButNotInitializedEvent)
{
    Stub().haveProcess = true;

    const std::vector<ProtocolMessage> messages = RunRequests(SendRequest(1, "initialize"));

    ASSERT_EQ(messages.size(), 2U);
    const json &capabilitiesEvent = messages.at(0).message;
    EXPECT_EQ(capabilitiesEvent.at("type"), "event");
    EXPECT_EQ(capabilitiesEvent.at("event"), "capabilities");

    const json &response = messages.at(1).message;
    ExpectResponseFields(response, 1, "initialize", false);
    EXPECT_EQ(response.at("message"), "Can't start a new debug session while another debug session is active.");
    EXPECT_FALSE(DAP::GetInitialized());
}

TEST_F(DapTest, GotoEmitsStoppedEventAfterResponse)
{
    Stub().lastStoppedThreadId = ThreadId{stoppedThreadId};

    const std::vector<ProtocolMessage> messages =
        RunRequests(SendRequest(1, "goto", {{"threadId", testThreadId}, {"targetId", 1}}));

    ASSERT_EQ(messages.size(), 2U);
    const json &response = messages.at(0).message;
    ExpectResponseFields(response, 1, "goto", true);
    EXPECT_FALSE(response.contains("body"));

    const json &stoppedEvent = messages.at(1).message;
    EXPECT_EQ(stoppedEvent.at("type"), "event");
    EXPECT_EQ(stoppedEvent.at("event"), "stopped");
    EXPECT_EQ(stoppedEvent.at("body").at("reason"), "goto");
    EXPECT_EQ(stoppedEvent.at("body").at("threadId"), stoppedThreadId);
    EXPECT_EQ(Stub().gotoThreadId, testThreadId);
    EXPECT_EQ(Stub().gotoId, 1U);
}

TEST_F(DapTest, PauseEmitsStoppedEventAfterResponse)
{
    Stub().lastStoppedThreadId = ThreadId{stoppedThreadId};

    const std::vector<ProtocolMessage> messages = RunRequests(SendRequest(1, "pause", {{"threadId", testThreadId}}));

    ASSERT_EQ(messages.size(), 2U);
    const json &response = messages.at(0).message;
    ExpectResponseFields(response, 1, "pause", true);
    EXPECT_FALSE(response.contains("body"));

    const json &stoppedEvent = messages.at(1).message;
    EXPECT_EQ(stoppedEvent.at("type"), "event");
    EXPECT_EQ(stoppedEvent.at("event"), "stopped");
    EXPECT_EQ(stoppedEvent.at("body").at("reason"), "pause");
    EXPECT_EQ(stoppedEvent.at("body").at("threadId"), stoppedThreadId);
    EXPECT_EQ(Stub().pauseThreadId, testThreadId);
}

TEST_F(DapTest, PauseFailureEmitsNoStoppedEvent)
{
    Stub().pauseResult = E_FAIL;

    const std::vector<ProtocolMessage> messages = RunRequests(SendRequest(1, "pause", {{"threadId", testThreadId}}));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    ExpectResponseFields(response, 1, "pause", false);
    EXPECT_EQ(response.at("message"), "Failed command 'pause' : " + DNCDbg::FormatHexErrorCode(E_FAIL));
}

// -----------------------------------------------------------------------------
// Initialization sequence and pending launch/attach requests
// -----------------------------------------------------------------------------

TEST_F(DapTest, LaunchBeforeConfigurationDoneIsProcessedAfterConfigurationDone)
{
    BlockingStdin input;
    std::thread commandLoopThread([] { DAP::CommandLoop(); });

    // The client sends the launch request after the initialize response and the initialized event.
    input.Send(SendRequest(1, "initialize"));
    const bool initialized = WaitForCapturedText(R"("event":"initialized")");
    if (initialized)
    {
        input.Send(SendRequest(2, "launch", {{"program", "/app/app"}}));
        input.Send(SendRequest(3, "configurationDone"));
    }
    const bool launchResponded = initialized && WaitForCapturedText("\"request_seq\":2");
    input.Close();
    commandLoopThread.join();

    ASSERT_TRUE(initialized);
    ASSERT_TRUE(launchResponded);
    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 5U);
    EXPECT_EQ(messages.at(0).message.at("event"), "capabilities");
    ExpectResponseFields(messages.at(1).message, 1, "initialize", true);
    EXPECT_EQ(messages.at(2).message.at("event"), "initialized");
    ExpectResponseFields(messages.at(3).message, 3, "configurationDone", true);
    ExpectResponseFields(messages.at(4).message, 2, "launch", true);
    EXPECT_EQ(Stub().initializeSessionCount, 1);
    EXPECT_EQ(Stub().launchCount, 1);
    EXPECT_EQ(Stub().launchFileExec, "/app/app");
    EXPECT_EQ(Stub().startSessionCount, 1);
    EXPECT_TRUE(DAP::GetProcessSetupComplete());
    EXPECT_FALSE(DAP::GetInitialized());
    EXPECT_TRUE(DAP::GetConfigurationDone());
    EXPECT_EQ(Stub().disconnectActions, (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Default}));
}

TEST_F(DapTest, AttachBeforeConfigurationDoneIsProcessedAfterConfigurationDone)
{
    BlockingStdin input;
    std::thread commandLoopThread([] { DAP::CommandLoop(); });

    // The client sends the attach request after the initialize response and the initialized event.
    input.Send(SendRequest(1, "initialize"));
    const bool initialized = WaitForCapturedText(R"("event":"initialized")");
    if (initialized)
    {
        input.Send(SendRequest(2, "attach", {{"processId", testProcessId}}));
        input.Send(SendRequest(3, "configurationDone"));
    }
    const bool attachResponded = initialized && WaitForCapturedText("\"request_seq\":2");
    input.Close();
    commandLoopThread.join();

    ASSERT_TRUE(initialized);
    ASSERT_TRUE(attachResponded);
    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 5U);
    EXPECT_EQ(messages.at(0).message.at("event"), "capabilities");
    ExpectResponseFields(messages.at(1).message, 1, "initialize", true);
    EXPECT_EQ(messages.at(2).message.at("event"), "initialized");
    ExpectResponseFields(messages.at(3).message, 3, "configurationDone", true);
    ExpectResponseFields(messages.at(4).message, 2, "attach", true);
    EXPECT_EQ(Stub().attachCount, 1);
    EXPECT_EQ(Stub().attachedPid, 4321U);
    EXPECT_EQ(Stub().startSessionCount, 1);
    EXPECT_TRUE(DAP::GetProcessSetupComplete());
    EXPECT_FALSE(DAP::GetInitialized());
    EXPECT_TRUE(DAP::GetConfigurationDone());
}

TEST_F(DapTest, LaunchBeforeInitializeIsRejected)
{
    const std::vector<ProtocolMessage> messages = RunCommandLoop(SendRequest(1, "launch", {{"program", "/app/app"}}));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    ExpectResponseFields(response, 1, "launch", false);
    EXPECT_EQ(response.at("message"), "The 'initialize' request must be sent first.");
    EXPECT_EQ(Stub().launchCount, 0);
    EXPECT_FALSE(DAP::GetInitialized());
}

TEST_F(DapTest, PendingLaunchIsDiscardedOnDisconnect)
{
    BlockingStdin input;
    std::thread commandLoopThread([] { DAP::CommandLoop(); });

    input.Send(SendRequest(1, "initialize"));
    const bool initialized = WaitForCapturedText(R"("event":"initialized")");
    if (initialized)
    {
        input.Send(SendRequest(2, "launch", {{"program", "/app/app"}}));
        input.Send(SendRequest(3, "disconnect"));
    }
    input.Close();
    commandLoopThread.join();

    ASSERT_TRUE(initialized);
    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 4U);
    EXPECT_EQ(messages.at(0).message.at("event"), "capabilities");
    ExpectResponseFields(messages.at(1).message, 1, "initialize", true);
    EXPECT_EQ(messages.at(2).message.at("event"), "initialized");
    ExpectResponseFields(messages.at(3).message, 3, "disconnect", true);
    EXPECT_EQ(Stub().launchCount, 0);
    EXPECT_EQ(Stub().disconnectActions, (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Default}));

    // The pending queue must be empty, so a new session does not flush the discarded launch request.
    Stub() = DebuggerStub{};
    ResetSessionGates();
    const std::vector<ProtocolMessage> nextSessionMessages = RunCommandLoop(SendRequest(4, "configurationDone"));
    ASSERT_EQ(nextSessionMessages.size(), 1U);
    ExpectResponseFields(nextSessionMessages.front().message, 4, "configurationDone", true);
    EXPECT_EQ(Stub().launchCount, 0);
}

TEST_F(DapTest, PendingLaunchIsDiscardedOnEndOfInput)
{
    BlockingStdin input;
    std::thread commandLoopThread([] { DAP::CommandLoop(); });

    input.Send(SendRequest(1, "initialize"));
    const bool initialized = WaitForCapturedText(R"("event":"initialized")");
    if (initialized)
    {
        input.Send(SendRequest(2, "launch", {{"program", "/app/app"}}));
    }
    input.Close();
    commandLoopThread.join();

    ASSERT_TRUE(initialized);
    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 3U);
    EXPECT_EQ(messages.at(0).message.at("event"), "capabilities");
    ExpectResponseFields(messages.at(1).message, 1, "initialize", true);
    EXPECT_EQ(messages.at(2).message.at("event"), "initialized");
    EXPECT_EQ(Stub().launchCount, 0);
    EXPECT_EQ(Stub().disconnectActions, (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Default}));
}

// -----------------------------------------------------------------------------
// Request cancellation and timeouts
// -----------------------------------------------------------------------------

TEST_F(DapTest, CancelWithoutRequestIdReportsFailure)
{
    const std::vector<ProtocolMessage> messages = RunCommandLoop(SendRequest(1, "cancel"));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    ExpectResponseFields(response, 1, "cancel", false);
    EXPECT_EQ(response.at("message"), "CancelRequest don't have requestId.");
    EXPECT_FALSE(response.contains("body"));
}

TEST_F(DapTest, CancelUnknownRequestIdReportsFailure)
{
    const std::vector<ProtocolMessage> messages = RunCommandLoop(SendRequest(1, "cancel", {{"requestId", 99}}));

    ASSERT_EQ(messages.size(), 1U);
    const json &response = messages.front().message;
    ExpectResponseFields(response, 1, "cancel", false);
    EXPECT_EQ(response.at("message"), "CancelRequest is not supported for requestId.");
}

TEST_F(DapTest, CancelQueuedCommandCancelsIt)
{
    const auto pBlocker = MakeCallBlocker();
    const std::string input = SendRequest(1, "setBreakpoints", MakeSourceBreakpointsArguments()) +
                              SendRequest(2, "variables", {{"variablesReference", 5}}) +
                              SendRequest(3, "cancel", {{"requestId", 2}}) +
                              SendRequest(4, "next", {{"threadId", testThreadId}}) +
                              SendRequest(5, "configurationDone");

    RunBlockedCommandLoop(input, pBlocker);

    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 5U);
    const json &canceledResponse = messages.at(0).message;
    ExpectResponseFields(canceledResponse, 2, "variables", false);
    EXPECT_EQ(canceledResponse.at("message"), "Error processing 'variables' request. The operation was canceled.");
    const json &cancelResponse = messages.at(1).message;
    ExpectResponseFields(cancelResponse, 3, "cancel", true);
    EXPECT_FALSE(cancelResponse.contains("body"));
    ExpectResponseFields(messages.at(2).message, 1, "setBreakpoints", true);
    ExpectResponseFields(messages.at(3).message, 4, "next", true);
    ExpectResponseFields(messages.at(4).message, responseSequenceNumber, "configurationDone", true);
    EXPECT_EQ(Stub().variablesReference, 0U);
    EXPECT_EQ(Stub().sourceBreakpoints.size(), 1U);
    EXPECT_EQ(Stub().stepThreadId, testThreadId);
    EXPECT_EQ(Stub().cancelEvalRunningCount, 1);
    EXPECT_EQ(Stub().disconnectActions, (std::vector<Debugger::DisconnectAction>{Debugger::DisconnectAction::Default}));
}

TEST_F(DapTest, CancelCannotCancelDebuggerSetupCommand)
{
    const auto pBlocker = MakeCallBlocker();
    const std::string input = SendRequest(1, "setBreakpoints", MakeSourceBreakpointsArguments()) +
                              SendRequest(2, "setFunctionBreakpoints", MakeFunctionBreakpointsArguments()) +
                              SendRequest(3, "cancel", {{"requestId", 2}}) +
                              SendRequest(4, "next", {{"threadId", testThreadId}}) +
                              SendRequest(5, "configurationDone");

    RunBlockedCommandLoop(input, pBlocker);

    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 5U);
    const json &cancelResponse = messages.at(0).message;
    ExpectResponseFields(cancelResponse, 3, "cancel", false);
    EXPECT_EQ(cancelResponse.at("message"), "CancelRequest is not supported for requestId.");
    ExpectResponseFields(messages.at(1).message, 1, "setBreakpoints", true);
    ExpectResponseFields(messages.at(2).message, 2, "setFunctionBreakpoints", true);
    ExpectResponseFields(messages.at(3).message, 4, "next", true);
    ExpectResponseFields(messages.at(4).message, responseSequenceNumber, "configurationDone", true);
    EXPECT_EQ(Stub().sourceBreakpoints.size(), 1U);
    EXPECT_EQ(Stub().functionBreakpoints.size(), 1U);
    EXPECT_EQ(Stub().stepThreadId, testThreadId);
    EXPECT_EQ(Stub().cancelEvalRunningCount, 1);
}

TEST_F(DapTest, CommandInCancelSetCancelsQueuedCommands)
{
    const auto pBlocker = MakeCallBlocker();
    const std::string input = SendRequest(1, "setBreakpoints", MakeSourceBreakpointsArguments()) +
                              SendRequest(2, "variables", {{"variablesReference", 5}}) +
                              SendRequest(3, "next", {{"threadId", testThreadId}}) +
                              SendRequest(4, "configurationDone");

    RunBlockedCommandLoop(input, pBlocker);

    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 4U);
    const json *pCanceledResponse = FindResponse(messages, 2);
    ASSERT_NE(pCanceledResponse, nullptr);
    ExpectResponseFields(*pCanceledResponse, 2, "variables", false);
    EXPECT_EQ(pCanceledResponse->at("message"), "Error processing 'variables' request. The operation was canceled.");
    const json *pSetBreakpointsResponse = FindResponse(messages, 1);
    ASSERT_NE(pSetBreakpointsResponse, nullptr);
    ExpectResponseFields(*pSetBreakpointsResponse, 1, "setBreakpoints", true);
    const json *pNextResponse = FindResponse(messages, 3);
    ASSERT_NE(pNextResponse, nullptr);
    ExpectResponseFields(*pNextResponse, 3, "next", true);
    const json *pConfigurationDoneResponse = FindResponse(messages, 4);
    ASSERT_NE(pConfigurationDoneResponse, nullptr);
    ExpectResponseFields(*pConfigurationDoneResponse, 4, "configurationDone", true);
    EXPECT_EQ(Stub().variablesReference, 0U);
    EXPECT_EQ(Stub().sourceBreakpoints.size(), 1U);
    EXPECT_EQ(Stub().stepThreadId, testThreadId);
    EXPECT_EQ(Stub().cancelEvalRunningCount, 1);
}

TEST_F(DapTest, CommandExecutionTimeoutReportsFailure)
{
    constexpr uint32_t requestTimeoutMs = 250;
    ConfigureDap(requestTimeoutMs);
    const auto pBlocker = MakeCallBlocker();
    Stub().blocker = pBlocker;
    const StdinRedirect redirect(SendRequest(1, "setBreakpoints", MakeSourceBreakpointsArguments()) +
                                 SendRequest(2, "configurationDone"));
    std::thread commandLoopThread([] { DAP::CommandLoop(); });

    const bool timedOut = WaitForCapturedText("Command execution timed out.");
    {
        const std::scoped_lock lock(pBlocker->mutex);
        pBlocker->blockSetSourceBreakpoints = false;
    }
    pBlocker->condition.notify_all();
    commandLoopThread.join();

    ASSERT_TRUE(timedOut);
    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 2U);
    const json &timeoutResponse = messages.at(0).message;
    ExpectResponseFields(timeoutResponse, 1, "setBreakpoints", false);
    EXPECT_EQ(timeoutResponse.at("message"), "Command execution timed out.");
    EXPECT_FALSE(timeoutResponse.contains("body"));
    ExpectResponseFields(messages.at(1).message, 2, "configurationDone", true);
    EXPECT_EQ(Stub().sourceBreakpoints.size(), 1U);
    EXPECT_EQ(Stub().cancelEvalRunningCount, 0);
}

// -----------------------------------------------------------------------------
// Server mode
// -----------------------------------------------------------------------------

TEST_F(DapTest, ServerModeServesProtocolOverTcp)
{
    Config::SetServerMode(true);
    DNCDbg::RemoteServer &server = DNCDbg::RemoteServer::Instance();
    const uint16_t port = RemoteServerTestUtil::FindFreePort();
    ASSERT_TRUE(server.Initialize(port));

    std::future<void> loopDone = std::async(std::launch::async, [] { DAP::CommandLoop(); });

    RemoteServerTestUtil::TestClient client(port);
    client.Send(SendRequest(1, "disconnect"));

    if (loopDone.wait_for(testTimeout) != std::future_status::ready)
    {
        // Closing the server ends the protocol input stream and unblocks a command loop that is still reading.
        static_cast<void>(server.Close());
        client.Disconnect();
        ADD_FAILURE() << "CommandLoop() did not return after the disconnect request";
        loopDone.wait();
        return;
    }
    loopDone.get();
    ASSERT_TRUE(server.Close());

    // Closing the server ends the client stream, so the client receives the flushed response and then EOF.
    const std::string streamText = client.Receive(serverReceiveBufferSize);
    const std::vector<ProtocolMessage> messages = ParseMessages(streamText);
    ASSERT_EQ(messages.size(), 1U);
    ExpectResponseFields(messages.front().message, 1, "disconnect", true);
    EXPECT_TRUE(TakeStreamText().empty());
}

// -----------------------------------------------------------------------------
// Protocol logging
// -----------------------------------------------------------------------------

TEST_F(DapTest, OpenProtocolLogWritesProtocolMessages)
{
    const FileSystemTestUtil::TestDirectory logDirectory;
    const std::filesystem::path logPath = logDirectory.Path() / "protocol.log";
    DAP::OpenProtocolLog(logPath.string());

    const std::string requestText = MakeRequest(1, "threads").dump();
    const std::vector<ProtocolMessage> messages = RunRequests(FrameMessage(requestText));
    ASSERT_EQ(messages.size(), 1U);
    ExpectResponseFields(messages.front().message, 1, "threads", true);

    // Close the log before reading it, so the content is complete on every platform.
    DAP::CloseProtocolLog();
    const std::string logText = ReadFileText(logPath);
    const std::string commandPrefix(DAP::LOG_COMMAND);
    EXPECT_NE(logText.find(commandPrefix + requestText), std::string::npos) << logText;
    const std::string responsePrefix(DAP::LOG_RESPONSE);
    const size_t responsePos = logText.find(responsePrefix);
    ASSERT_NE(responsePos, std::string::npos) << logText;
    const size_t responseStart = responsePos + responsePrefix.size();
    const size_t responseEnd = logText.find('\n', responseStart);
    ASSERT_NE(responseEnd, std::string::npos) << logText;
    const json loggedResponse = json::parse(logText.substr(responseStart, responseEnd - responseStart));
    ExpectResponseFields(loggedResponse, 1, "threads", true);

    // Once the log is closed, further protocol messages are not written to the file.
    const std::vector<ProtocolMessage> nextMessages = RunRequests(SendRequest(2, "threads"));
    ASSERT_EQ(nextMessages.size(), 1U);
    ExpectResponseFields(nextMessages.front().message, 2, "threads", true);
    EXPECT_EQ(ReadFileText(logPath), logText);
}

TEST_F(DapTest, OpenProtocolLogIgnoresUnopenablePath)
{
    const FileSystemTestUtil::TestDirectory logDirectory;
    const std::filesystem::path logPath = logDirectory.Path() / "missing" / "protocol.log";
    DAP::OpenProtocolLog(logPath.string());

    const std::vector<ProtocolMessage> messages = RunRequests(SendRequest(1, "threads"));

    ASSERT_EQ(messages.size(), 1U);
    ExpectResponseFields(messages.front().message, 1, "threads", true);
    EXPECT_FALSE(std::filesystem::exists(logPath));
}

TEST_F(DapTest, OpenProtocolLogIgnoresEmptyPath)
{
    const FileSystemTestUtil::TestDirectory logDirectory;
    const std::filesystem::path logPath = logDirectory.Path() / "protocol.log";

    // An empty path does nothing when no log is open, so protocol messages keep being emitted as usual.
    DAP::OpenProtocolLog(std::string());
    const std::vector<ProtocolMessage> firstMessages = RunRequests(SendRequest(1, "threads"));
    ASSERT_EQ(firstMessages.size(), 1U);
    ExpectResponseFields(firstMessages.front().message, 1, "threads", true);

    // An empty path must not close an already opened log.
    DAP::OpenProtocolLog(logPath.string());
    const std::vector<ProtocolMessage> secondMessages = RunRequests(SendRequest(2, "threads"));
    ASSERT_EQ(secondMessages.size(), 1U);
    ExpectResponseFields(secondMessages.front().message, 2, "threads", true);
    DAP::OpenProtocolLog(std::string());
    const std::vector<ProtocolMessage> thirdMessages = RunRequests(SendRequest(3, "threads"));
    ASSERT_EQ(thirdMessages.size(), 1U);
    ExpectResponseFields(thirdMessages.front().message, 3, "threads", true);

    DAP::CloseProtocolLog();
    const std::string logText = ReadFileText(logPath);
    EXPECT_EQ(ReadLoggedResponseSeqs(logText),
              std::vector<int32_t>({2, terminatingRequestSeq, 3, terminatingRequestSeq}))
        << logText;
}

TEST_F(DapTest, OpenProtocolLogReplacesPreviousLog)
{
    const FileSystemTestUtil::TestDirectory logDirectory;
    const std::filesystem::path firstLogPath = logDirectory.Path() / "first.log";
    const std::filesystem::path secondLogPath = logDirectory.Path() / "second.log";

    DAP::OpenProtocolLog(firstLogPath.string());
    const std::vector<ProtocolMessage> firstMessages = RunRequests(SendRequest(1, "threads"));
    ASSERT_EQ(firstMessages.size(), 1U);
    ExpectResponseFields(firstMessages.front().message, 1, "threads", true);

    // Opening another log closes the previous one without an explicit CloseProtocolLog() call.
    DAP::OpenProtocolLog(secondLogPath.string());
    const std::vector<ProtocolMessage> secondMessages = RunRequests(SendRequest(2, "threads"));
    ASSERT_EQ(secondMessages.size(), 1U);
    ExpectResponseFields(secondMessages.front().message, 2, "threads", true);

    DAP::CloseProtocolLog();
    const std::string firstLogText = ReadFileText(firstLogPath);
    EXPECT_EQ(ReadLoggedResponseSeqs(firstLogText), std::vector<int32_t>({1, terminatingRequestSeq})) << firstLogText;
    const std::string secondLogText = ReadFileText(secondLogPath);
    EXPECT_EQ(ReadLoggedResponseSeqs(secondLogText), std::vector<int32_t>({2, terminatingRequestSeq})) << secondLogText;
}

TEST_F(DapTest, OpenProtocolLogTruncatesExistingFile)
{
    const FileSystemTestUtil::TestDirectory logDirectory;
    const std::filesystem::path logPath = logDirectory.Path() / "protocol.log";

    DAP::OpenProtocolLog(logPath.string());
    const std::vector<ProtocolMessage> firstMessages = RunRequests(SendRequest(1, "threads"));
    ASSERT_EQ(firstMessages.size(), 1U);
    ExpectResponseFields(firstMessages.front().message, 1, "threads", true);
    DAP::CloseProtocolLog();
    EXPECT_FALSE(ReadFileText(logPath).empty());

    // Reopening the same path replaces the file content instead of appending to it.
    DAP::OpenProtocolLog(logPath.string());
    const std::vector<ProtocolMessage> secondMessages = RunRequests(SendRequest(2, "threads"));
    ASSERT_EQ(secondMessages.size(), 1U);
    ExpectResponseFields(secondMessages.front().message, 2, "threads", true);
    DAP::CloseProtocolLog();

    const std::string logText = ReadFileText(logPath);
    EXPECT_EQ(ReadLoggedResponseSeqs(logText), std::vector<int32_t>({2, terminatingRequestSeq})) << logText;
}

TEST_F(DapTest, OpenProtocolLogAfterFailedOpen)
{
    const FileSystemTestUtil::TestDirectory logDirectory;
    const std::filesystem::path unopenablePath = logDirectory.Path() / "missing" / "protocol.log";
    const std::filesystem::path logPath = logDirectory.Path() / "protocol.log";

    // A failed open leaves the protocol log stream in a failed state, which must not prevent a later open.
    DAP::OpenProtocolLog(unopenablePath.string());
    const std::vector<ProtocolMessage> firstMessages = RunRequests(SendRequest(1, "threads"));
    ASSERT_EQ(firstMessages.size(), 1U);
    ExpectResponseFields(firstMessages.front().message, 1, "threads", true);
    EXPECT_FALSE(std::filesystem::exists(unopenablePath));

    DAP::OpenProtocolLog(logPath.string());
    const std::vector<ProtocolMessage> secondMessages = RunRequests(SendRequest(2, "threads"));
    ASSERT_EQ(secondMessages.size(), 1U);
    ExpectResponseFields(secondMessages.front().message, 2, "threads", true);
    DAP::CloseProtocolLog();

    const std::string logText = ReadFileText(logPath);
    EXPECT_EQ(ReadLoggedResponseSeqs(logText), std::vector<int32_t>({2, terminatingRequestSeq})) << logText;
}

TEST_F(DapTest, OpenProtocolLogWithUnopenablePathClosesPreviousLog)
{
    const FileSystemTestUtil::TestDirectory logDirectory;
    const std::filesystem::path logPath = logDirectory.Path() / "protocol.log";
    const std::filesystem::path unopenablePath = logDirectory.Path() / "missing" / "protocol.log";

    DAP::OpenProtocolLog(logPath.string());
    const std::vector<ProtocolMessage> firstMessages = RunRequests(SendRequest(1, "threads"));
    ASSERT_EQ(firstMessages.size(), 1U);
    ExpectResponseFields(firstMessages.front().message, 1, "threads", true);

    // The replacement log cannot be opened, so protocol logging is turned off and the previous file is left as is.
    DAP::OpenProtocolLog(unopenablePath.string());
    const std::vector<ProtocolMessage> secondMessages = RunRequests(SendRequest(2, "threads"));
    ASSERT_EQ(secondMessages.size(), 1U);
    ExpectResponseFields(secondMessages.front().message, 2, "threads", true);
    DAP::CloseProtocolLog();

    EXPECT_FALSE(std::filesystem::exists(unopenablePath));
    const std::string logText = ReadFileText(logPath);
    EXPECT_EQ(ReadLoggedResponseSeqs(logText), std::vector<int32_t>({1, terminatingRequestSeq})) << logText;
}

TEST_F(DapTest, CloseProtocolLogIsIdempotent)
{
    const FileSystemTestUtil::TestDirectory logDirectory;
    const std::filesystem::path logPath = logDirectory.Path() / "protocol.log";

    // Closing without an open log is harmless.
    DAP::CloseProtocolLog();
    DAP::OpenProtocolLog(logPath.string());
    const std::vector<ProtocolMessage> firstMessages = RunRequests(SendRequest(1, "threads"));
    ASSERT_EQ(firstMessages.size(), 1U);
    ExpectResponseFields(firstMessages.front().message, 1, "threads", true);

    DAP::CloseProtocolLog();
    DAP::CloseProtocolLog();
    const std::string logText = ReadFileText(logPath);
    EXPECT_EQ(ReadLoggedResponseSeqs(logText), std::vector<int32_t>({1, terminatingRequestSeq})) << logText;

    // Protocol messages emitted after the close are not written to the file.
    const std::vector<ProtocolMessage> secondMessages = RunRequests(SendRequest(2, "threads"));
    ASSERT_EQ(secondMessages.size(), 1U);
    ExpectResponseFields(secondMessages.front().message, 2, "threads", true);
    EXPECT_EQ(ReadFileText(logPath), logText);
}

} // unnamed namespace
