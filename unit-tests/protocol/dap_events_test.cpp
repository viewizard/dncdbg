// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// DAP events (src/protocol/dap_events.cpp). The Emit*Event() functions fill the event body and pass the message
// to EmitEvent() (protocol/internal_helpers.cpp), which writes a Content-Length framed JSON message to the
// standard output stream. The tests capture that stream and check the event message and its body.
//
// The JSON serializers (protocol/to_json.cpp) and the capabilities table (protocol/internal_helpers.cpp) are
// compiled into the test binary as is, so the tests check the complete content that the DAP client receives.

#include "config/config.h"
#include "protocol/dap_events.h"
#include "unit-tests/protocol/protocol_test_util.h"
#include <array>
#include <climits>
#include <cstdint>
#include <gtest/gtest.h>
#include <json/json.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

using nlohmann::json;

namespace Config = DNCDbg::Config;
namespace DAP = DNCDbg::DAP;

using DNCDbg::Breakpoint;
using DNCDbg::BreakpointEvent;
using DNCDbg::BreakpointEventReason;
using DNCDbg::ExitedEvent;
using DNCDbg::LoadedSourceEvent;
using DNCDbg::LoadedSourceEventReason;
using DNCDbg::Module;
using DNCDbg::ModuleEvent;
using DNCDbg::ModuleEventReason;
using DNCDbg::OutputCategory;
using DNCDbg::OutputEvent;
using DNCDbg::Source;
using DNCDbg::StartMethod;
using DNCDbg::StoppedEvent;
using DNCDbg::StoppedEventReason;
using DNCDbg::SymbolStatus;
using DNCDbg::ThreadEvent;
using DNCDbg::ThreadEventReason;
using DNCDbg::ThreadId;

using ProtocolTestUtil::ParseMessages;
using ProtocolTestUtil::ProtocolMessage;
using ProtocolTestUtil::StdoutCapture;

// The identifiers and locations that the events report. The values are not meaningful for the event emission
// code; they only keep the checks apart from the zero values of the message fields.
constexpr DWORD processId = 4321;
constexpr int32_t threadIdValue = 7;
constexpr uint32_t breakpointId = 5;
constexpr int32_t sourceReference = 42;
constexpr int32_t sourceLine = 10;
constexpr int32_t sourceColumn = 5;
constexpr int32_t breakpointOffset = 8;

// A DAP event emission test. The messages are written to std::cout in the normal (non-server) mode, so the
// fixture captures that stream and parses the emitted messages after every Emit*Event() call.
class DapEventsTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        // The protocol stream capture requires the normal (non-server) mode. The numbering options and the
        // debugger UI mode change the event bodies, so every test starts from the documented defaults.
        Config::Initialize({});
        Config::SetServerMode(false);
        Config::SetRunningViaVsDbgUI(false);
        Config::SetLinesStartAt1(true);
        Config::SetColumnsStartAt1(true);

        // The capture is started after Config::Initialize(), because the rejected environment variable values
        // are reported with output events, which must not mix with the messages emitted by the test.
        m_capture.Start();
    }

    void TearDown() override
    {
        // Restores the debugger options, so a test that changed them does not affect the other tests.
        Config::SetRunningViaVsDbgUI(false);
        Config::SetLinesStartAt1(true);
        Config::SetColumnsStartAt1(true);
        static_cast<void>(m_capture.Stop());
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

    // Returns the body of the only message written since the previous call. The test fails if the message is
    // not an event message with the `event` name.
    [[nodiscard]] json TakeEventBody(const std::string &event)
    {
        const std::vector<ProtocolMessage> messages = TakeMessages();
        EXPECT_EQ(messages.size(), 1U) << event;
        if (messages.size() != 1U)
        {
            return json::object();
        }

        const json &message = messages.front().message;
        EXPECT_EQ(message.value("type", std::string()), "event") << event;
        EXPECT_EQ(message.value("event", std::string()), event);
        EXPECT_TRUE(message.contains("body")) << event;
        return message.value("body", json::object());
    }

  private:

    StdoutCapture m_capture;
};

// -----------------------------------------------------------------------------
// Protocol stream
// -----------------------------------------------------------------------------

TEST_F(DapEventsTest, EventMessageStartsWithContentLengthHeader)
{
    DAP::EmitTerminatedEvent();

    constexpr std::string_view headerDelimiter = "\r\n\r\n";
    const std::string streamText = TakeStreamText();
    const size_t delimiterPos = streamText.find(headerDelimiter);
    ASSERT_NE(delimiterPos, std::string::npos);

    const std::string jsonText = streamText.substr(delimiterPos + headerDelimiter.size());
    EXPECT_EQ(streamText.substr(0, delimiterPos), "Content-Length: " + std::to_string(jsonText.size()));

    const json message = json::parse(jsonText);
    EXPECT_EQ(message.at("type"), "event");
    EXPECT_EQ(message.at("event"), "terminated");
}

TEST_F(DapEventsTest, MessageContentLengthMatchesTheMessageSize)
{
    DAP::EmitTerminatedEvent();
    DAP::EmitCapabilitiesEvent();

    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 2U);
    for (const ProtocolMessage &protocolMessage : messages)
    {
        EXPECT_EQ(protocolMessage.contentLength, protocolMessage.message.dump().size());
    }
}

TEST_F(DapEventsTest, EveryEventIncrementsTheSequenceNumber)
{
    DAP::EmitTerminatedEvent();
    DAP::EmitInitializedEvent();

    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 2U);
    const json &firstMessage = messages.at(0).message;
    const json &secondMessage = messages.at(1).message;
    EXPECT_EQ(firstMessage.at("event"), "terminated");
    EXPECT_EQ(secondMessage.at("event"), "initialized");
    // The sequence number starts with 1 for the first message of the process and is incremented for every
    // message written to the protocol stream, so other tests may change its current value.
    EXPECT_EQ(secondMessage.at("seq").get<uint64_t>(), firstMessage.at("seq").get<uint64_t>() + 1U);
}

// -----------------------------------------------------------------------------
// process
// -----------------------------------------------------------------------------

TEST_F(DapEventsTest, ProcessEventReportsEveryStartMethod)
{
    struct StartMethodCase
    {
        StartMethod startMethod;
        const char *pName;
    };
    constexpr std::array cases{
        StartMethodCase{StartMethod::Launch, "launch"},
        StartMethodCase{StartMethod::Attach, "attach"},
    };

    for (const StartMethodCase &testCase : cases)
    {
        SCOPED_TRACE(testCase.pName);

        DAP::EmitProcessEvent(processId, "dotnet", testCase.startMethod);

        const json body = TakeEventBody("process");
        EXPECT_EQ(body.at("startMethod"), testCase.pName);
    }
}

TEST_F(DapEventsTest, ProcessEventReportsProcessDetails)
{
    DAP::EmitProcessEvent(processId, "dotnet", StartMethod::Launch);

    const json body = TakeEventBody("process");
    ASSERT_EQ(body.size(), 5U);
    EXPECT_EQ(body.at("name"), "dotnet");
    EXPECT_EQ(body.at("systemProcessId"), processId);
    EXPECT_EQ(body.at("isLocalProcess"), true);
    // The protocol defines the pointer size in bits.
    EXPECT_EQ(body.at("pointerSize"), sizeof(void *) * CHAR_BIT);
}

// -----------------------------------------------------------------------------
// stopped
// -----------------------------------------------------------------------------

TEST_F(DapEventsTest, StoppedEventReportsEveryReason)
{
    struct ReasonCase
    {
        StoppedEventReason reason;
        const char *pName;
    };
    constexpr std::array cases{
        ReasonCase{StoppedEventReason::Step, "step"},
        ReasonCase{StoppedEventReason::Breakpoint, "breakpoint"},
        ReasonCase{StoppedEventReason::Exception, "exception"},
        ReasonCase{StoppedEventReason::Pause, "pause"},
        ReasonCase{StoppedEventReason::Entry, "entry"},
        ReasonCase{StoppedEventReason::Goto, "goto"},
    };

    for (const ReasonCase &testCase : cases)
    {
        SCOPED_TRACE(testCase.pName);

        DAP::EmitStoppedEvent(StoppedEvent(testCase.reason, ThreadId(threadIdValue)));

        const json body = TakeEventBody("stopped");
        EXPECT_EQ(body.at("reason"), testCase.pName);
    }
}

TEST_F(DapEventsTest, StoppedEventStopsAllThreadsByDefault)
{
    DAP::EmitStoppedEvent(StoppedEvent(StoppedEventReason::Pause, ThreadId(threadIdValue)));

    const json body = TakeEventBody("stopped");
    ASSERT_EQ(body.size(), 3U);
    EXPECT_EQ(body.at("threadId"), threadIdValue);
    EXPECT_EQ(body.at("allThreadsStopped"), true);
}

TEST_F(DapEventsTest, StoppedEventOmitsOptionalFieldsByDefault)
{
    DAP::EmitStoppedEvent(StoppedEvent(StoppedEventReason::Step, ThreadId(threadIdValue)));

    const json body = TakeEventBody("stopped");
    EXPECT_FALSE(body.contains("description"));
    EXPECT_FALSE(body.contains("text"));
    EXPECT_FALSE(body.contains("hitBreakpointIds"));
}

TEST_F(DapEventsTest, StoppedEventReportsSingleThreadStop)
{
    StoppedEvent event(StoppedEventReason::Breakpoint, ThreadId(threadIdValue));
    event.allThreadsStopped = false;
    DAP::EmitStoppedEvent(event);

    const json body = TakeEventBody("stopped");
    EXPECT_EQ(body.at("allThreadsStopped"), false);
}

TEST_F(DapEventsTest, StoppedEventIncludesTextWhenSet)
{
    StoppedEvent event(StoppedEventReason::Exception, ThreadId(threadIdValue));
    event.text = "Unhandled exception";
    DAP::EmitStoppedEvent(event);

    const json body = TakeEventBody("stopped");
    EXPECT_EQ(body.at("text"), "Unhandled exception");
}

TEST_F(DapEventsTest, StoppedEventIncludesHitBreakpointIds)
{
    DAP::EmitStoppedEvent(
        StoppedEvent(StoppedEventReason::Breakpoint, std::vector<uint32_t>{1U, 3U}, ThreadId(threadIdValue)));

    const json body = TakeEventBody("stopped");
    EXPECT_EQ(body.at("hitBreakpointIds"), json::array({1U, 3U}));
}

// -----------------------------------------------------------------------------
// exited and terminated
// -----------------------------------------------------------------------------

TEST_F(DapEventsTest, ExitedEventReportsExitCode)
{
    for (const int exitCode : {0, 1, 42, -1})
    {
        SCOPED_TRACE(exitCode);

        DAP::EmitExitedEvent(ExitedEvent(exitCode));

        const json body = TakeEventBody("exited");
        ASSERT_EQ(body.size(), 1U);
        EXPECT_EQ(body.at("exitCode"), exitCode);
    }
}

TEST_F(DapEventsTest, TerminatedEventHasEmptyBody)
{
    DAP::EmitTerminatedEvent();

    const json body = TakeEventBody("terminated");
    EXPECT_TRUE(body.is_object());
    EXPECT_TRUE(body.empty());
}

// -----------------------------------------------------------------------------
// continued
// -----------------------------------------------------------------------------

TEST_F(DapEventsTest, ContinuedEventReportsThreadAndAllThreadsContinued)
{
    for (const bool allThreadsContinued : {true, false})
    {
        SCOPED_TRACE(allThreadsContinued);

        DAP::EmitContinuedEvent(ThreadId(threadIdValue), allThreadsContinued);

        const json body = TakeEventBody("continued");
        ASSERT_EQ(body.size(), 2U);
        EXPECT_EQ(body.at("threadId"), threadIdValue);
        EXPECT_EQ(body.at("allThreadsContinued"), allThreadsContinued);
    }
}

TEST_F(DapEventsTest, ContinuedEventOmitsInvalidThreadId)
{
    DAP::EmitContinuedEvent(ThreadId::Invalid, true);

    const json body = TakeEventBody("continued");
    ASSERT_EQ(body.size(), 1U);
    EXPECT_FALSE(body.contains("threadId"));
    EXPECT_EQ(body.at("allThreadsContinued"), true);
}

TEST_F(DapEventsTest, ContinuedEventReportsAllThreadsMarker)
{
    DAP::EmitContinuedEvent(ThreadId::AllThreads, true);

    const json body = TakeEventBody("continued");
    EXPECT_EQ(body.at("threadId"), -1);
}

// -----------------------------------------------------------------------------
// thread
// -----------------------------------------------------------------------------

TEST_F(DapEventsTest, ThreadEventReportsEveryReason)
{
    struct ReasonCase
    {
        ThreadEventReason reason;
        const char *pName;
    };
    constexpr std::array cases{
        ReasonCase{ThreadEventReason::Started, "started"},
        ReasonCase{ThreadEventReason::Exited, "exited"},
    };

    for (const ReasonCase &testCase : cases)
    {
        SCOPED_TRACE(testCase.pName);

        DAP::EmitThreadEvent(ThreadEvent(testCase.reason, ThreadId(threadIdValue)));

        const json body = TakeEventBody("thread");
        ASSERT_EQ(body.size(), 2U);
        EXPECT_EQ(body.at("reason"), testCase.pName);
        EXPECT_EQ(body.at("threadId"), threadIdValue);
    }
}

// -----------------------------------------------------------------------------
// module
// -----------------------------------------------------------------------------

TEST_F(DapEventsTest, ModuleEventReportsEveryReason)
{
    struct ReasonCase
    {
        ModuleEventReason reason;
        const char *pName;
    };
    constexpr std::array cases{
        ReasonCase{ModuleEventReason::New, "new"},
        ReasonCase{ModuleEventReason::Changed, "changed"},
        ReasonCase{ModuleEventReason::Removed, "removed"},
    };
    const Module module;

    for (const ReasonCase &testCase : cases)
    {
        SCOPED_TRACE(testCase.pName);

        DAP::EmitModuleEvent(ModuleEvent(testCase.reason, module));

        const json body = TakeEventBody("module");
        ASSERT_EQ(body.size(), 2U);
        EXPECT_EQ(body.at("reason"), testCase.pName);
        EXPECT_TRUE(body.at("module").is_object());
    }
}

TEST_F(DapEventsTest, ModuleEventSerializesModule)
{
    Module module;
    module.id = "module-id";
    module.name = "app.dll";
    module.path = "/app/app.dll";
    module.isOptimized = false;
    module.isUserCode = true;
    module.symbolStatus = SymbolStatus::Loaded;
    module.symbolFilePath = "/app/app.pdb";
    module.addressRange = "0x1000-0x2000";

    DAP::EmitModuleEvent(ModuleEvent(ModuleEventReason::New, module));

    const json body = TakeEventBody("module");
    ASSERT_EQ(body.size(), 2U);
    EXPECT_EQ(body.at("reason"), "new");
    const json &moduleBody = body.at("module");
    EXPECT_EQ(moduleBody.at("id"), "module-id");
    EXPECT_EQ(moduleBody.at("name"), "app.dll");
    EXPECT_EQ(moduleBody.at("path"), "/app/app.dll");
    EXPECT_EQ(moduleBody.at("isOptimized"), false);
    EXPECT_EQ(moduleBody.at("isUserCode"), true);
    EXPECT_EQ(moduleBody.at("symbolStatus"), "Symbols loaded.");
    EXPECT_EQ(moduleBody.at("symbolFilePath"), "/app/app.pdb");
    EXPECT_EQ(moduleBody.at("addressRange"), "0x1000-0x2000");
}

// -----------------------------------------------------------------------------
// loadedSource
// -----------------------------------------------------------------------------

TEST_F(DapEventsTest, LoadedSourceEventReportsEveryReason)
{
    struct ReasonCase
    {
        LoadedSourceEventReason reason;
        const char *pName;
    };
    constexpr std::array cases{
        ReasonCase{LoadedSourceEventReason::New, "new"},
        ReasonCase{LoadedSourceEventReason::Changed, "changed"},
        ReasonCase{LoadedSourceEventReason::Removed, "removed"},
    };

    for (const ReasonCase &testCase : cases)
    {
        SCOPED_TRACE(testCase.pName);

        DAP::EmitLoadedSourceEvent(LoadedSourceEvent(testCase.reason, Source("/app/app.cs", sourceReference)));

        const json body = TakeEventBody("loadedSource");
        ASSERT_EQ(body.size(), 2U);
        EXPECT_EQ(body.at("reason"), testCase.pName);
        EXPECT_TRUE(body.at("source").is_object());
    }
}

TEST_F(DapEventsTest, LoadedSourceEventSerializesSource)
{
    Source source("/app/app.cs", sourceReference);
    source.checksums.emplace_back("SHA256", "checksum-value");

    DAP::EmitLoadedSourceEvent(LoadedSourceEvent(LoadedSourceEventReason::New, std::move(source)));

    const json body = TakeEventBody("loadedSource");
    ASSERT_EQ(body.size(), 2U);
    EXPECT_EQ(body.at("reason"), "new");
    const json &sourceBody = body.at("source");
    EXPECT_EQ(sourceBody.at("name"), "app.cs");
    EXPECT_EQ(sourceBody.at("path"), "/app/app.cs");
    EXPECT_EQ(sourceBody.at("sourceReference"), sourceReference);
    const json &checksums = sourceBody.at("checksums");
    ASSERT_EQ(checksums.size(), 1U);
    EXPECT_EQ(checksums.at(0).at("algorithm"), "SHA256");
    EXPECT_EQ(checksums.at(0).at("checksum"), "checksum-value");
}

// -----------------------------------------------------------------------------
// output
// -----------------------------------------------------------------------------

TEST_F(DapEventsTest, OutputEventReportsEveryCategory)
{
    struct CategoryCase
    {
        OutputCategory category;
        const char *pName;
    };
    constexpr std::array cases{
        CategoryCase{OutputCategory::Console, "console"},
        CategoryCase{OutputCategory::StdOut, "stdout"},
        CategoryCase{OutputCategory::StdErr, "stderr"},
    };

    for (const CategoryCase &testCase : cases)
    {
        SCOPED_TRACE(testCase.pName);

        DAP::EmitOutputEvent(OutputEvent(testCase.category, "text"));

        const json body = TakeEventBody("output");
        ASSERT_EQ(body.size(), 2U);
        EXPECT_EQ(body.at("category"), testCase.pName);
        EXPECT_EQ(body.at("output"), "text");
    }
}

TEST_F(DapEventsTest, OutputEventOmitsLocationWithoutSource)
{
    DAP::EmitOutputEvent(OutputEvent(OutputCategory::StdOut, "program output\n"));

    const json body = TakeEventBody("output");
    ASSERT_EQ(body.size(), 2U);
    EXPECT_EQ(body.at("output"), "program output\n");
    EXPECT_FALSE(body.contains("source"));
    EXPECT_FALSE(body.contains("line"));
    EXPECT_FALSE(body.contains("column"));
}

TEST_F(DapEventsTest, OutputEventReportsSourceLocation)
{
    OutputEvent event(OutputCategory::Console, "log message\n");
    event.source = Source("/app/app.cs", sourceReference);
    event.line = sourceLine;
    event.column = sourceColumn;
    DAP::EmitOutputEvent(event);

    const json body = TakeEventBody("output");
    ASSERT_EQ(body.size(), 5U);
    EXPECT_EQ(body.at("category"), "console");
    EXPECT_EQ(body.at("source").at("name"), "app.cs");
    EXPECT_EQ(body.at("source").at("path"), "/app/app.cs");
    EXPECT_EQ(body.at("source").at("sourceReference"), sourceReference);
    EXPECT_EQ(body.at("line"), sourceLine);
    EXPECT_EQ(body.at("column"), sourceColumn);
}

TEST_F(DapEventsTest, OutputEventConvertsLocationForZeroBasedClient)
{
    Config::SetLinesStartAt1(false);
    Config::SetColumnsStartAt1(false);

    OutputEvent event(OutputCategory::Console, "log message");
    event.source = Source("/app/app.cs", sourceReference);
    event.line = sourceLine;
    event.column = sourceColumn;
    DAP::EmitOutputEvent(event);

    const json body = TakeEventBody("output");
    EXPECT_EQ(body.at("line"), sourceLine - 1);
    EXPECT_EQ(body.at("column"), sourceColumn - 1);
}

TEST_F(DapEventsTest, OutputEventKeepsUnknownLocationForZeroBasedClient)
{
    Config::SetLinesStartAt1(false);
    Config::SetColumnsStartAt1(false);

    // Zero means an unknown location, which must not be shifted by the client numbering conversion.
    OutputEvent event(OutputCategory::Console, "log message");
    event.source = Source("/app/app.cs", sourceReference);
    DAP::EmitOutputEvent(event);

    const json body = TakeEventBody("output");
    EXPECT_EQ(body.at("line"), 0);
    EXPECT_EQ(body.at("column"), 0);
}

// -----------------------------------------------------------------------------
// breakpoint
// -----------------------------------------------------------------------------

TEST_F(DapEventsTest, BreakpointEventReportsEveryReason)
{
    struct ReasonCase
    {
        BreakpointEventReason reason;
        const char *pName;
    };
    constexpr std::array cases{
        ReasonCase{BreakpointEventReason::New, "new"},
        ReasonCase{BreakpointEventReason::Changed, "changed"},
        ReasonCase{BreakpointEventReason::Removed, "removed"},
    };
    const Breakpoint breakpoint;

    for (const ReasonCase &testCase : cases)
    {
        SCOPED_TRACE(testCase.pName);

        DAP::EmitBreakpointEvent(BreakpointEvent(testCase.reason, breakpoint));

        const json body = TakeEventBody("breakpoint");
        ASSERT_EQ(body.size(), 2U);
        EXPECT_EQ(body.at("reason"), testCase.pName);
        EXPECT_TRUE(body.at("breakpoint").is_object());
    }
}

TEST_F(DapEventsTest, BreakpointEventSerializesBreakpoint)
{
    Breakpoint breakpoint;
    breakpoint.id = breakpointId;
    breakpoint.verified = true;
    breakpoint.message = "Breakpoint resolved.";
    breakpoint.source = Source("/app/app.cs", sourceReference);
    breakpoint.line = sourceLine;
    breakpoint.column = sourceColumn;
    breakpoint.endLine = sourceLine;
    breakpoint.endColumn = sourceColumn + 3;
    breakpoint.instructionReference = "0x1000";
    breakpoint.offset = breakpointOffset;

    DAP::EmitBreakpointEvent(BreakpointEvent(BreakpointEventReason::Changed, breakpoint));

    const json body = TakeEventBody("breakpoint");
    ASSERT_EQ(body.size(), 2U);
    EXPECT_EQ(body.at("reason"), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.at("id"), breakpointId);
    EXPECT_EQ(breakpointBody.at("verified"), true);
    EXPECT_EQ(breakpointBody.at("message"), "Breakpoint resolved.");
    EXPECT_EQ(breakpointBody.at("source").at("path"), "/app/app.cs");
    EXPECT_EQ(breakpointBody.at("line"), sourceLine);
    EXPECT_EQ(breakpointBody.at("column"), sourceColumn);
    EXPECT_EQ(breakpointBody.at("endLine"), sourceLine);
    EXPECT_EQ(breakpointBody.at("endColumn"), sourceColumn + 3);
    EXPECT_EQ(breakpointBody.at("instructionReference"), "0x1000");
    EXPECT_EQ(breakpointBody.at("offset"), breakpointOffset);
}

// -----------------------------------------------------------------------------
// initialized and capabilities
// -----------------------------------------------------------------------------

TEST_F(DapEventsTest, InitializedEventHasEmptyBody)
{
    DAP::EmitInitializedEvent();

    const json body = TakeEventBody("initialized");
    EXPECT_TRUE(body.is_object());
    EXPECT_TRUE(body.empty());
}

TEST_F(DapEventsTest, CapabilitiesEventReportsCapabilities)
{
    DAP::EmitCapabilitiesEvent();

    const json body = TakeEventBody("capabilities");
    ASSERT_EQ(body.size(), 1U);
    const json &capabilities = body.at("capabilities");
    EXPECT_EQ(capabilities.at("supportsConfigurationDoneRequest"), true);
    EXPECT_EQ(capabilities.at("supportsSetVariable"), true);
    EXPECT_EQ(capabilities.at("supportsExceptionOptions"), false);
    EXPECT_EQ(capabilities.at("supportsRestartRequest"), true);

    const json &filters = capabilities.at("exceptionBreakpointFilters");
    ASSERT_EQ(filters.size(), 3U);
    EXPECT_EQ(filters.at(0).at("filter"), "all");
    EXPECT_EQ(filters.at(0).at("label"), "all");
    EXPECT_EQ(filters.at(1).at("filter"), "unhandled");
    EXPECT_EQ(filters.at(1).at("label"), "unhandled");
    EXPECT_EQ(filters.at(2).at("filter"), "user-unhandled");
    EXPECT_EQ(filters.at(2).at("label"), "user-unhandled");
}

TEST_F(DapEventsTest, CapabilitiesEventOmitsRestartRequestUnderVsDbgUi)
{
    Config::SetRunningViaVsDbgUI(true);

    DAP::EmitCapabilitiesEvent();

    const json body = TakeEventBody("capabilities");
    ASSERT_EQ(body.size(), 1U);
    EXPECT_FALSE(body.at("capabilities").contains("supportsRestartRequest"));
}

} // unnamed namespace
