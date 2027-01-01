// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Internal helpers of the DAP protocol layer (src/protocol/internal_helpers.cpp): the framing constants, the
// exception filter table with its sorted name lookup, the capabilities advertised in the `initialize` response,
// the line and column numbering conversion, the protocol log and the session state gates.
//
// The tests that emit protocol messages capture the standard output stream, which the protocol layer uses in the
// normal (non-server) mode. The tests that check the protocol log write the log file into a temporary directory.

#include "config/config.h"
#include "protocol/internal_helpers.h"
#include "unit-tests/protocol/protocol_test_util.h"
#include "unit-tests/utils/filesystem_test_util.h"
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <limits>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{

using nlohmann::json;

namespace Config = DNCDbg::Config;
namespace DAP = DNCDbg::DAP;

using DNCDbg::ExceptionBreakpointFilter;

using FileSystemTestUtil::TestDirectory;
using ProtocolTestUtil::ParseMessages;
using ProtocolTestUtil::ProtocolMessage;
using ProtocolTestUtil::StdoutCapture;

// Returns the text content of `path`; fails the test if the file cannot be opened.
std::string ReadFileText(const std::filesystem::path &path)
{
    // The text mode matches the protocol log writer, so line endings are read the same way they were written.
    std::ifstream file(path);
    if (!file.is_open())
    {
        ADD_FAILURE() << "Failed to open file " << path.u8string();
        return {};
    }
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// Sequence number of a response and thread id of an event that the tests store in the protocol messages. The values
// are not meaningful for the protocol layer; they only keep the fields apart from the zero values.
constexpr int testSequenceNumber = 7;
constexpr int testEventThreadId = 7;

// A name-sorted lookup table with the same shape as the command tables of the protocol loop (see protocol/dap.cpp).
constexpr std::array filterNames{
    std::string_view{"all"},
    std::string_view{"unhandled"},
    std::string_view{"user-unhandled"},
};

// Name getter for the `std::string_view` tables used by the IsSortedByName() tests.
std::string_view NameOf(std::string_view name)
{
    return name;
}

// Base fixture of the internal helpers tests. The protocol layer uses process-wide state (the configuration, the
// session state gates and the standard output stream), so every test starts from the state of a freshly started
// debugger.
class InternalHelpersTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        ResetSessionGates();

        Config::Initialize({});
        Config::SetServerMode(false);
        Config::SetRunningViaVsDbgUI(false);
        Config::SetLinesStartAt1(true);
        Config::SetColumnsStartAt1(true);

        // The capture is started after Config::Initialize(), because a rejected environment variable value is
        // reported with an output event, which must not mix with the messages emitted by the test.
        m_capture.Start();
    }

    void TearDown() override
    {
        static_cast<void>(m_capture.Stop());
        DAP::CloseProtocolLogInternal();

        Config::SetServerMode(false);
        Config::SetRunningViaVsDbgUI(false);
        Config::SetLinesStartAt1(true);
        Config::SetColumnsStartAt1(true);
        Config::Initialize({});
        ResetSessionGates();
    }

    // Resets the gates of the initialization sequence (see protocol/internal_helpers.h), which are process-wide.
    static void ResetSessionGates()
    {
        DAP::GetInitialized() = false;
        DAP::GetConfigurationDone() = false;
        DAP::GetProcessSetupComplete() = false;
    }

    // Returns the text that the protocol layer wrote to the standard output stream since the previous call. The
    // capture is restarted for the next messages.
    [[nodiscard]] std::string TakeStreamText()
    {
        const std::string text = m_capture.Stop();
        m_capture.Start();
        return text;
    }

    // Returns the messages that the protocol layer wrote to the standard output stream since the previous call.
    [[nodiscard]] std::vector<ProtocolMessage> TakeMessages()
    {
        return ParseMessages(TakeStreamText());
    }

  private:

    StdoutCapture m_capture;
};

// -----------------------------------------------------------------------------
// Protocol framing constants
// -----------------------------------------------------------------------------

TEST_F(InternalHelpersTest, ProtocolConstantsHaveTheDapWireFormat)
{
    EXPECT_EQ(DAP::CONTENT_LENGTH, std::string_view("Content-Length: "));
    EXPECT_EQ(DAP::TWO_CRLF, std::string_view("\r\n\r\n"));
    EXPECT_EQ(DAP::LOG_COMMAND, std::string_view("-> (C) "));
    EXPECT_EQ(DAP::LOG_RESPONSE, std::string_view("<- (R) "));
    EXPECT_EQ(DAP::LOG_EVENT, std::string_view("<- (E) "));
}

// -----------------------------------------------------------------------------
// Exception filter table
// -----------------------------------------------------------------------------

TEST_F(InternalHelpersTest, ExceptionFiltersMapEveryNameToAFilter)
{
    // The order of the table also defines the order of the `exceptionBreakpointFilters` capabilities array.
    struct ExpectedFilter
    {
        std::string_view name;
        ExceptionBreakpointFilter filter;
    };
    constexpr std::array expectedFilters{
        ExpectedFilter{"all", ExceptionBreakpointFilter::Throw},
        ExpectedFilter{"unhandled", ExceptionBreakpointFilter::Unhandled},
        ExpectedFilter{"user-unhandled", ExceptionBreakpointFilter::UserUnhandled},
    };

    ASSERT_EQ(DAP::exceptionFilters.size(), expectedFilters.size());
    for (size_t index = 0; index < expectedFilters.size(); ++index)
    {
        const DAP::ExceptionFilterEntry &entry = DAP::exceptionFilters.at(index);
        const ExpectedFilter &expected = expectedFilters.at(index);
        EXPECT_EQ(entry.name, expected.name) << "index=" << index;
        EXPECT_EQ(entry.filter, expected.filter) << "index=" << index;
    }
}

TEST_F(InternalHelpersTest, ExceptionFiltersAreStrictlySortedByName)
{
    const auto nameOfFilter = [](const DAP::ExceptionFilterEntry &entry)
    {
        return entry.name;
    };
    EXPECT_TRUE(DAP::IsSortedByName(DAP::exceptionFilters, nameOfFilter));

    // Reordering the entries breaks the binary search ordering that the filter lookup relies on.
    constexpr std::array unsortedFilters{
        DAP::ExceptionFilterEntry{"unhandled", ExceptionBreakpointFilter::Unhandled},
        DAP::ExceptionFilterEntry{"user-unhandled", ExceptionBreakpointFilter::UserUnhandled},
        DAP::ExceptionFilterEntry{"all", ExceptionBreakpointFilter::Throw},
    };
    EXPECT_FALSE(DAP::IsSortedByName(unsortedFilters, nameOfFilter));
}

// -----------------------------------------------------------------------------
// Sorted name lookup
// -----------------------------------------------------------------------------

TEST_F(InternalHelpersTest, ContainsSortedNameFindsEveryExistingName)
{
    for (const std::string_view name : filterNames)
    {
        EXPECT_TRUE(DAP::ContainsSortedName(filterNames, name)) << name;
    }
}

TEST_F(InternalHelpersTest, ContainsSortedNameRejectsMissingNames)
{
    // The lookup compares the whole name: a prefix, a longer name and a name between two entries are rejected.
    for (const std::string_view name :
         {std::string_view{"a"}, std::string_view{"alll"}, std::string_view{"usa"}, std::string_view{"user"},
          std::string_view{"user-unhandle"}, std::string_view{"user-unhandled2"}, std::string_view{"z"}})
    {
        EXPECT_FALSE(DAP::ContainsSortedName(filterNames, name)) << name;
    }
}

TEST_F(InternalHelpersTest, ContainsSortedNameIsCaseSensitive)
{
    for (const std::string_view name : {std::string_view{"ALL"}, std::string_view{"All"}, std::string_view{"Unhandled"},
                                        std::string_view{"USER-UNHANDLED"}})
    {
        EXPECT_FALSE(DAP::ContainsSortedName(filterNames, name)) << name;
    }
}

TEST_F(InternalHelpersTest, ContainsSortedNameRejectsEmptyName)
{
    EXPECT_FALSE(DAP::ContainsSortedName(filterNames, std::string_view()));
    // A name with a trailing zero byte is longer than the same text without the byte, so it is a different name.
    EXPECT_FALSE(DAP::ContainsSortedName(filterNames, std::string_view("all\0", 4)));
}

TEST_F(InternalHelpersTest, ContainsSortedNameHandlesEmptyAndSingleEntryTables)
{
    constexpr std::array<std::string_view, 0> emptyNames{};
    EXPECT_FALSE(DAP::ContainsSortedName(emptyNames, std::string_view()));
    EXPECT_FALSE(DAP::ContainsSortedName(emptyNames, std::string_view{"all"}));

    constexpr std::array singleName{std::string_view{"only"}};
    EXPECT_TRUE(DAP::ContainsSortedName(singleName, std::string_view{"only"}));
    EXPECT_FALSE(DAP::ContainsSortedName(singleName, std::string_view{"onl"}));
    EXPECT_FALSE(DAP::ContainsSortedName(singleName, std::string_view{"onlyy"}));
    EXPECT_FALSE(DAP::ContainsSortedName(singleName, std::string_view{"a"}));
    EXPECT_FALSE(DAP::ContainsSortedName(singleName, std::string_view{"z"}));
}

TEST_F(InternalHelpersTest, IsSortedByNameAcceptsStrictlyAscendingNames)
{
    constexpr std::array<std::string_view, 0> emptyNames{};
    EXPECT_TRUE(DAP::IsSortedByName(emptyNames, NameOf));

    constexpr std::array singleName{std::string_view{"a"}};
    EXPECT_TRUE(DAP::IsSortedByName(singleName, NameOf));

    constexpr std::array ascendingNames{std::string_view{"a"}, std::string_view{"b"}, std::string_view{"c"}};
    EXPECT_TRUE(DAP::IsSortedByName(ascendingNames, NameOf));

    // A prefix sorts before a longer name, and upper case ASCII letters sort before lower case ones.
    constexpr std::array prefixNames{std::string_view{"a"}, std::string_view{"ab"}, std::string_view{"abc"}};
    EXPECT_TRUE(DAP::IsSortedByName(prefixNames, NameOf));
    constexpr std::array caseNames{std::string_view{"Z"}, std::string_view{"a"}};
    EXPECT_TRUE(DAP::IsSortedByName(caseNames, NameOf));
}

TEST_F(InternalHelpersTest, IsSortedByNameRejectsUnsortedAndDuplicateNames)
{
    constexpr std::array duplicateNames{std::string_view{"a"}, std::string_view{"a"}};
    EXPECT_FALSE(DAP::IsSortedByName(duplicateNames, NameOf));

    constexpr std::array descendingNames{std::string_view{"b"}, std::string_view{"a"}};
    EXPECT_FALSE(DAP::IsSortedByName(descendingNames, NameOf));

    constexpr std::array swappedNames{std::string_view{"a"}, std::string_view{"c"}, std::string_view{"b"}};
    EXPECT_FALSE(DAP::IsSortedByName(swappedNames, NameOf));

    constexpr std::array reversedCaseNames{std::string_view{"a"}, std::string_view{"Z"}};
    EXPECT_FALSE(DAP::IsSortedByName(reversedCaseNames, NameOf));
}

TEST_F(InternalHelpersTest, IsSortedByNameRejectsEmptyNames)
{
    // Starting from an empty previous name also rejects an empty first name.
    constexpr std::array firstEmpty{std::string_view(), std::string_view{"a"}};
    EXPECT_FALSE(DAP::IsSortedByName(firstEmpty, NameOf));

    constexpr std::array middleEmpty{std::string_view{"a"}, std::string_view(), std::string_view{"b"}};
    EXPECT_FALSE(DAP::IsSortedByName(middleEmpty, NameOf));

    constexpr std::array lastEmpty{std::string_view{"a"}, std::string_view()};
    EXPECT_FALSE(DAP::IsSortedByName(lastEmpty, NameOf));
}

// -----------------------------------------------------------------------------
// Blank characters
// -----------------------------------------------------------------------------

TEST_F(InternalHelpersTest, IsBlankAcceptsEveryAsciiWhitespaceCharacter)
{
    static_assert(DAP::IsBlank(' '));
    static_assert(DAP::IsBlank('\t'));
    static_assert(DAP::IsBlank('\n'));
    static_assert(DAP::IsBlank('\v'));
    static_assert(DAP::IsBlank('\f'));
    static_assert(DAP::IsBlank('\r'));
    static_assert(!DAP::IsBlank('a'));
    static_assert(!DAP::IsBlank('\0'));

    // The same characters as std::isspace() accepts in the "C" locale.
    constexpr std::string_view asciiBlank = " \t\n\v\f\r";
    for (const char ch : asciiBlank)
    {
        EXPECT_TRUE(DAP::IsBlank(ch)) << "ch=" << static_cast<int32_t>(ch);
    }
}

TEST_F(InternalHelpersTest, IsBlankRejectsEveryNonBlankByteValue)
{
    constexpr int32_t byteValueCount = 256;
    constexpr std::string_view asciiBlank = " \t\n\v\f\r";

    // Every byte value is checked, including the control characters and the non-ASCII bytes that are
    // whitespace in other locales, for example the non-breaking space.
    for (int32_t value = 0; value < byteValueCount; ++value)
    {
        const char ch = static_cast<char>(static_cast<uint8_t>(value));
        const bool expected = asciiBlank.find(ch) != std::string_view::npos;
        EXPECT_EQ(DAP::IsBlank(ch), expected) << "value=" << value;
    }
}

// -----------------------------------------------------------------------------
// Capabilities
// -----------------------------------------------------------------------------

// The capabilities advertised in the `initialize` response, sorted by name (ASCII), which is the order in which the
// `json` object keeps its members. The restart capability is advertised only outside of the VS Code IDE.
constexpr std::array expectedCapabilityNames{
    std::string_view{"exceptionBreakpointFilters"},
    std::string_view{"supportTerminateDebuggee"},
    std::string_view{"supportsBreakpointLocationsRequest"},
    std::string_view{"supportsCancelRequest"},
    std::string_view{"supportsConditionalBreakpoints"},
    std::string_view{"supportsConfigurationDoneRequest"},
    std::string_view{"supportsExceptionFilterOptions"},
    std::string_view{"supportsExceptionInfoRequest"},
    std::string_view{"supportsExceptionOptions"},
    std::string_view{"supportsFunctionBreakpoints"},
    std::string_view{"supportsGotoTargetsRequest"},
    std::string_view{"supportsHitConditionalBreakpoints"},
    std::string_view{"supportsLoadedSourcesRequest"},
    std::string_view{"supportsLogPoints"},
    std::string_view{"supportsModulesRequest"},
    std::string_view{"supportsReadMemoryRequest"},
    std::string_view{"supportsRestartRequest"},
    std::string_view{"supportsSetExpression"},
    std::string_view{"supportsSetVariable"},
    std::string_view{"supportsSingleThreadExecutionRequests"},
    std::string_view{"supportsTerminateRequest"},
    std::string_view{"supportsWriteMemoryRequest"},
};

TEST_F(InternalHelpersTest, AddCapabilitiesReportsEverySupportedFeature)
{
    json capabilities = json::object();
    DAP::AddCapabilitiesTo(capabilities);

    EXPECT_EQ(capabilities.at("supportsConfigurationDoneRequest"), true);
    EXPECT_EQ(capabilities.at("supportsFunctionBreakpoints"), true);
    EXPECT_EQ(capabilities.at("supportsConditionalBreakpoints"), true);
    EXPECT_EQ(capabilities.at("supportTerminateDebuggee"), true);
    EXPECT_EQ(capabilities.at("supportsSetVariable"), true);
    EXPECT_EQ(capabilities.at("supportsSetExpression"), true);
    EXPECT_EQ(capabilities.at("supportsTerminateRequest"), true);
    EXPECT_EQ(capabilities.at("supportsCancelRequest"), true);
    EXPECT_EQ(capabilities.at("supportsExceptionInfoRequest"), true);
    EXPECT_EQ(capabilities.at("supportsExceptionFilterOptions"), true);
    EXPECT_EQ(capabilities.at("supportsHitConditionalBreakpoints"), true);
    EXPECT_EQ(capabilities.at("supportsModulesRequest"), true);
    EXPECT_EQ(capabilities.at("supportsLogPoints"), true);
    EXPECT_EQ(capabilities.at("supportsGotoTargetsRequest"), true);
    EXPECT_EQ(capabilities.at("supportsSingleThreadExecutionRequests"), true);
    EXPECT_EQ(capabilities.at("supportsLoadedSourcesRequest"), true);
    EXPECT_EQ(capabilities.at("supportsBreakpointLocationsRequest"), true);
    EXPECT_EQ(capabilities.at("supportsRestartRequest"), true);
    EXPECT_EQ(capabilities.at("supportsReadMemoryRequest"), true);
    EXPECT_EQ(capabilities.at("supportsWriteMemoryRequest"), true);
    // Exception options are not implemented yet, so the capability is reported as not supported.
    EXPECT_EQ(capabilities.at("supportsExceptionOptions"), false);
}

TEST_F(InternalHelpersTest, AddCapabilitiesSetsTheDocumentedCapabilitySet)
{
    json capabilities = json::object();
    DAP::AddCapabilitiesTo(capabilities);

    const auto &members = capabilities.get_ref<const json::object_t &>();
    ASSERT_EQ(members.size(), expectedCapabilityNames.size());
    size_t index = 0;
    for (const auto &member : members)
    {
        EXPECT_EQ(member.first, expectedCapabilityNames.at(index)) << "index=" << index;
        ++index;
    }
    EXPECT_EQ(index, expectedCapabilityNames.size());
}

TEST_F(InternalHelpersTest, AddCapabilitiesOmitsRestartRequestUnderVsDbgUi)
{
    // The VS Code IDE doesn't support restarting a debug session, so the capability is advertised only outside of it.
    Config::SetRunningViaVsDbgUI(true);
    json capabilities = json::object();
    DAP::AddCapabilitiesTo(capabilities);

    EXPECT_FALSE(capabilities.contains("supportsRestartRequest"));
    EXPECT_EQ(capabilities.size(), expectedCapabilityNames.size() - 1U);
    EXPECT_EQ(capabilities.at("supportsConfigurationDoneRequest"), true);
    EXPECT_EQ(capabilities.at("supportsWriteMemoryRequest"), true);
}

TEST_F(InternalHelpersTest, AddCapabilitiesKeepsUnrelatedFields)
{
    // The capabilities are added to the response body, which may already contain other fields.
    json capabilities = json::object();
    capabilities.emplace("type", "response");
    capabilities.emplace("seq", testSequenceNumber);
    capabilities.emplace("request_seq", 3);

    DAP::AddCapabilitiesTo(capabilities);

    EXPECT_EQ(capabilities.at("type"), "response");
    EXPECT_EQ(capabilities.at("seq"), 7);
    EXPECT_EQ(capabilities.at("request_seq"), 3);
    EXPECT_EQ(capabilities.at("supportsExceptionInfoRequest"), true);
}

TEST_F(InternalHelpersTest, AddCapabilitiesAdvertisesTheExceptionFilterTable)
{
    json capabilities = json::object();
    DAP::AddCapabilitiesTo(capabilities);

    const json &filters = capabilities.at("exceptionBreakpointFilters");
    ASSERT_TRUE(filters.is_array());
    ASSERT_EQ(filters.size(), DAP::exceptionFilters.size());

    size_t index = 0;
    for (const json &filterJson : filters)
    {
        const DAP::ExceptionFilterEntry &entry = DAP::exceptionFilters.at(index);
        EXPECT_EQ(filterJson.size(), 2U) << "index=" << index;
        EXPECT_EQ(filterJson.at("filter").get<std::string>(), entry.name) << "index=" << index;
        EXPECT_EQ(filterJson.at("label").get<std::string>(), entry.name) << "index=" << index;
        ++index;
    }
    EXPECT_EQ(index, DAP::exceptionFilters.size());
}

// -----------------------------------------------------------------------------
// Line and column numbering
// -----------------------------------------------------------------------------

TEST_F(InternalHelpersTest, ToClientLineKeepsOneBasedNumbering)
{
    Config::SetLinesStartAt1(true);

    EXPECT_EQ(DAP::ToClientLine(1), 1);
    EXPECT_EQ(DAP::ToClientLine(42), 42);
    EXPECT_EQ(DAP::ToClientLine(std::numeric_limits<int32_t>::max()), std::numeric_limits<int32_t>::max());
}

TEST_F(InternalHelpersTest, ToClientLineShiftsZeroBasedNumbering)
{
    Config::SetLinesStartAt1(false);

    EXPECT_EQ(DAP::ToClientLine(1), 0);
    EXPECT_EQ(DAP::ToClientLine(2), 1);
    EXPECT_EQ(DAP::ToClientLine(42), 41);
    EXPECT_EQ(DAP::ToClientLine(std::numeric_limits<int32_t>::max()), std::numeric_limits<int32_t>::max() - 1);
}

TEST_F(InternalHelpersTest, ToClientLineKeepsUnknownLocationUnchanged)
{
    // A non-positive value means an unknown location and is returned unchanged in both numbering modes.
    for (const bool startsAt1 : {true, false})
    {
        Config::SetLinesStartAt1(startsAt1);

        EXPECT_EQ(DAP::ToClientLine(0), 0) << "startsAt1=" << startsAt1;
        EXPECT_EQ(DAP::ToClientLine(-1), -1) << "startsAt1=" << startsAt1;
        EXPECT_EQ(DAP::ToClientLine(std::numeric_limits<int32_t>::min()), std::numeric_limits<int32_t>::min())
            << "startsAt1=" << startsAt1;
    }
}

TEST_F(InternalHelpersTest, ToClientColumnKeepsOneBasedNumbering)
{
    Config::SetColumnsStartAt1(true);

    EXPECT_EQ(DAP::ToClientColumn(1), 1);
    EXPECT_EQ(DAP::ToClientColumn(42), 42);
    EXPECT_EQ(DAP::ToClientColumn(std::numeric_limits<int32_t>::max()), std::numeric_limits<int32_t>::max());
}

TEST_F(InternalHelpersTest, ToClientColumnShiftsZeroBasedNumbering)
{
    Config::SetColumnsStartAt1(false);

    EXPECT_EQ(DAP::ToClientColumn(1), 0);
    EXPECT_EQ(DAP::ToClientColumn(2), 1);
    EXPECT_EQ(DAP::ToClientColumn(42), 41);
    EXPECT_EQ(DAP::ToClientColumn(std::numeric_limits<int32_t>::max()), std::numeric_limits<int32_t>::max() - 1);
}

TEST_F(InternalHelpersTest, ToClientColumnKeepsUnknownLocationUnchanged)
{
    // A non-positive value means an unknown location and is returned unchanged in both numbering modes.
    for (const bool startsAt1 : {true, false})
    {
        Config::SetColumnsStartAt1(startsAt1);

        EXPECT_EQ(DAP::ToClientColumn(0), 0) << "startsAt1=" << startsAt1;
        EXPECT_EQ(DAP::ToClientColumn(-1), -1) << "startsAt1=" << startsAt1;
        EXPECT_EQ(DAP::ToClientColumn(std::numeric_limits<int32_t>::min()), std::numeric_limits<int32_t>::min())
            << "startsAt1=" << startsAt1;
    }
}

TEST_F(InternalHelpersTest, ToInternalLineKeepsOneBasedNumbering)
{
    Config::SetLinesStartAt1(true);

    EXPECT_EQ(DAP::ToInternalLine(0), 0);
    EXPECT_EQ(DAP::ToInternalLine(1), 1);
    EXPECT_EQ(DAP::ToInternalLine(42), 42);
    EXPECT_EQ(DAP::ToInternalLine(-1), -1);
    EXPECT_EQ(DAP::ToInternalLine(std::numeric_limits<int32_t>::max()), std::numeric_limits<int32_t>::max());
}

TEST_F(InternalHelpersTest, ToInternalLineShiftsZeroBasedNumbering)
{
    Config::SetLinesStartAt1(false);

    // In the 0-based numbering, client line 0 is the first line, which is internal line 1.
    EXPECT_EQ(DAP::ToInternalLine(0), 1);
    EXPECT_EQ(DAP::ToInternalLine(1), 2);
    EXPECT_EQ(DAP::ToInternalLine(41), 42);
    EXPECT_EQ(DAP::ToInternalLine(std::numeric_limits<int32_t>::max() - 1), std::numeric_limits<int32_t>::max());
}

TEST_F(InternalHelpersTest, ToInternalLineIsTheInverseOfToClientLineForKnownLocations)
{
    for (const bool startsAt1 : {true, false})
    {
        Config::SetLinesStartAt1(startsAt1);

        for (const int32_t internalLine : {1, 2, 42, 1000, std::numeric_limits<int32_t>::max() - 1})
        {
            EXPECT_EQ(DAP::ToInternalLine(DAP::ToClientLine(internalLine)), internalLine)
                << "startsAt1=" << startsAt1 << " internalLine=" << internalLine;
        }
    }
}

TEST_F(InternalHelpersTest, LineAndColumnNumberingAreIndependent)
{
    Config::SetLinesStartAt1(true);
    Config::SetColumnsStartAt1(false);

    EXPECT_EQ(DAP::ToClientLine(10), 10);
    EXPECT_EQ(DAP::ToClientColumn(10), 9);

    Config::SetLinesStartAt1(false);
    Config::SetColumnsStartAt1(true);

    EXPECT_EQ(DAP::ToClientLine(10), 9);
    EXPECT_EQ(DAP::ToClientColumn(10), 10);
}

// -----------------------------------------------------------------------------
// Protocol messages
// -----------------------------------------------------------------------------

TEST_F(InternalHelpersTest, EmitEventWritesAnEventMessageToTheStandardOutput)
{
    DAP::EmitEvent("output", json{{"category", "stdout"}, {"output", "hello"}});

    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 1U);
    const json &message = messages.front().message;
    EXPECT_EQ(message.at("type"), "event");
    EXPECT_EQ(message.at("event"), "output");
    EXPECT_EQ(message.at("body").at("category"), "stdout");
    EXPECT_EQ(message.at("body").at("output"), "hello");
    EXPECT_TRUE(message.contains("seq"));
}

TEST_F(InternalHelpersTest, EmitEventSendsAnEmptyBodyAsAnEmptyObject)
{
    DAP::EmitEvent("initialized", json::object());

    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 1U);
    const json &message = messages.front().message;
    EXPECT_EQ(message.at("event"), "initialized");
    ASSERT_TRUE(message.at("body").is_object());
    EXPECT_TRUE(message.at("body").empty());
}

TEST_F(InternalHelpersTest, EmitMessageWithLogAddsSequenceNumberAndContentLengthHeader)
{
    json message = json::object();
    message.emplace("type", "response");
    message.emplace("command", "threads");
    message.emplace("success", true);
    DAP::EmitMessageWithLog(DAP::LOG_RESPONSE, message);

    // The caller's message object receives the sequence number that is written to the protocol stream.
    ASSERT_TRUE(message.contains("seq"));
    EXPECT_TRUE(message.at("seq").is_number_unsigned());

    const std::string expectedJson = message.dump();
    const std::string header = "Content-Length: " + std::to_string(expectedJson.size()) + "\r\n\r\n";
    const std::string streamText = TakeStreamText();
    EXPECT_EQ(streamText, header + expectedJson);

    const std::vector<ProtocolMessage> messages = ParseMessages(streamText);
    ASSERT_EQ(messages.size(), 1U);
    EXPECT_EQ(messages.front().contentLength, expectedJson.size());
    EXPECT_EQ(messages.front().message, message);
}

TEST_F(InternalHelpersTest, EmitMessageWithLogIncrementsTheSequenceNumberForEveryMessage)
{
    json firstMessage = json::object();
    json secondMessage = json::object();
    DAP::EmitMessageWithLog(DAP::LOG_RESPONSE, firstMessage);
    DAP::EmitMessageWithLog(DAP::LOG_RESPONSE, secondMessage);

    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 2U);
    const uint64_t firstSeq = messages.at(0).message.at("seq").get<uint64_t>();
    const uint64_t secondSeq = messages.at(1).message.at("seq").get<uint64_t>();
    EXPECT_GE(firstSeq, 1U);
    EXPECT_EQ(secondSeq, firstSeq + 1U);
    EXPECT_EQ(firstMessage.at("seq").get<uint64_t>(), firstSeq);
    EXPECT_EQ(secondMessage.at("seq").get<uint64_t>(), secondSeq);
}

TEST_F(InternalHelpersTest, EmitMessageWithLogKeepsNonAsciiTextAsUtf8)
{
    // "Privet" (a Russian greeting) in UTF-8: the serializer must keep the bytes instead of escaping them.
    const std::string cyrillicText = "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82";
    json message = json::object();
    message.emplace("type", "event");
    message.emplace("event", "output");
    json body = json::object();
    body.emplace("output", cyrillicText);
    message.emplace("body", std::move(body));
    DAP::EmitMessageWithLog(DAP::LOG_EVENT, message);

    const std::string streamText = TakeStreamText();
    EXPECT_NE(streamText.find(cyrillicText), std::string::npos) << streamText;

    const std::vector<ProtocolMessage> messages = ParseMessages(streamText);
    ASSERT_EQ(messages.size(), 1U);
    EXPECT_EQ(messages.front().message.at("body").at("output").get<std::string>(), cyrillicText);
}

TEST_F(InternalHelpersTest, EmitEventHandlesAMessageLargerThanTheRetainedOutputBuffer)
{
    // A 128 KiB payload exceeds the output buffer capacity that is kept between messages (64 KiB), so the
    // buffer is released after the message and the next message starts with a fresh buffer.
    constexpr size_t largePayloadSize = 131072;
    const std::string largeText(largePayloadSize, 'x');
    json body = json::object();
    body.emplace("output", largeText);
    DAP::EmitEvent("output", std::move(body));
    DAP::EmitEvent("terminated", json::object());

    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 2U);
    EXPECT_EQ(messages.at(0).contentLength, messages.at(0).message.dump().size());
    EXPECT_EQ(messages.at(0).message.at("body").at("output").get<std::string>(), largeText);
    EXPECT_EQ(messages.at(1).message.at("event"), "terminated");
}

// -----------------------------------------------------------------------------
// Protocol log
// -----------------------------------------------------------------------------

TEST_F(InternalHelpersTest, LogWritesPrefixedLinesToTheProtocolLog)
{
    const TestDirectory logDirectory;
    const std::filesystem::path logPath = logDirectory.Path() / "protocol.log";
    DAP::OpenProtocolLogInternal(logPath.string());

    DAP::Log(DAP::LOG_COMMAND, "{\"seq\":1}");
    DAP::Log(DAP::LOG_EVENT, "text");
    DAP::CloseProtocolLogInternal();

    // The log receives the text lines only; nothing is written to the protocol stream.
    EXPECT_TRUE(TakeStreamText().empty());
    EXPECT_EQ(ReadFileText(logPath), "-> (C) {\"seq\":1}\n<- (E) text\n");
}

TEST_F(InternalHelpersTest, LogIsIgnoredWhenNoProtocolLogIsOpen)
{
    DAP::Log(DAP::LOG_COMMAND, "request text");

    EXPECT_TRUE(TakeStreamText().empty());
}

TEST_F(InternalHelpersTest, LogStopsAfterCloseProtocolLogInternal)
{
    const TestDirectory logDirectory;
    const std::filesystem::path logPath = logDirectory.Path() / "protocol.log";
    DAP::OpenProtocolLogInternal(logPath.string());
    DAP::Log(DAP::LOG_COMMAND, "first");
    DAP::CloseProtocolLogInternal();

    DAP::Log(DAP::LOG_COMMAND, "second");

    EXPECT_EQ(ReadFileText(logPath), "-> (C) first\n");
}

TEST_F(InternalHelpersTest, CloseProtocolLogInternalIsHarmlessWithoutAnOpenLog)
{
    DAP::CloseProtocolLogInternal();
    DAP::CloseProtocolLogInternal();

    // A log opened after the calls works as usual.
    const TestDirectory logDirectory;
    const std::filesystem::path logPath = logDirectory.Path() / "protocol.log";
    DAP::OpenProtocolLogInternal(logPath.string());
    DAP::Log(DAP::LOG_COMMAND, "text");
    DAP::CloseProtocolLogInternal();

    EXPECT_EQ(ReadFileText(logPath), "-> (C) text\n");
}

TEST_F(InternalHelpersTest, OpenProtocolLogInternalWithEmptyPathKeepsTheCurrentLog)
{
    const TestDirectory logDirectory;
    const std::filesystem::path logPath = logDirectory.Path() / "protocol.log";

    // An empty path is ignored both without an open log and with an already open one.
    DAP::OpenProtocolLogInternal(std::string());
    DAP::OpenProtocolLogInternal(logPath.string());
    DAP::Log(DAP::LOG_COMMAND, "first");
    DAP::OpenProtocolLogInternal(std::string());
    DAP::Log(DAP::LOG_COMMAND, "second");
    DAP::CloseProtocolLogInternal();

    EXPECT_EQ(ReadFileText(logPath), "-> (C) first\n-> (C) second\n");
}

TEST_F(InternalHelpersTest, OpenProtocolLogInternalTruncatesAnExistingFile)
{
    const TestDirectory logDirectory;
    const std::filesystem::path logPath = logDirectory.Path() / "protocol.log";
    {
        std::ofstream file(logPath, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(file.is_open()) << logPath.u8string();
        file << "stale content\n";
    }

    DAP::OpenProtocolLogInternal(logPath.string());
    DAP::Log(DAP::LOG_RESPONSE, "fresh");
    DAP::CloseProtocolLogInternal();

    EXPECT_EQ(ReadFileText(logPath), "<- (R) fresh\n");
}

TEST_F(InternalHelpersTest, OpenProtocolLogInternalReplacesThePreviousLog)
{
    const TestDirectory logDirectory;
    const std::filesystem::path firstLogPath = logDirectory.Path() / "first.log";
    const std::filesystem::path secondLogPath = logDirectory.Path() / "second.log";

    DAP::OpenProtocolLogInternal(firstLogPath.string());
    DAP::Log(DAP::LOG_COMMAND, "first");
    // Opening another log closes the previous one without an explicit CloseProtocolLogInternal() call.
    DAP::OpenProtocolLogInternal(secondLogPath.string());
    DAP::Log(DAP::LOG_COMMAND, "second");
    DAP::CloseProtocolLogInternal();

    EXPECT_EQ(ReadFileText(firstLogPath), "-> (C) first\n");
    EXPECT_EQ(ReadFileText(secondLogPath), "-> (C) second\n");
}

TEST_F(InternalHelpersTest, OpenProtocolLogInternalWithUnopenablePathLeavesLoggingOff)
{
    const TestDirectory logDirectory;
    const std::filesystem::path unopenablePath = logDirectory.Path() / "missing" / "protocol.log";

    DAP::OpenProtocolLogInternal(unopenablePath.string());
    DAP::Log(DAP::LOG_COMMAND, "request text");
    // The failed open must not affect the protocol stream.
    DAP::EmitEvent("terminated", json::object());
    DAP::CloseProtocolLogInternal();

    EXPECT_FALSE(std::filesystem::exists(unopenablePath));
    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 1U);
    EXPECT_EQ(messages.front().message.at("event"), "terminated");
}

TEST_F(InternalHelpersTest, OpenProtocolLogInternalWithUnopenablePathClosesThePreviousLog)
{
    const TestDirectory logDirectory;
    const std::filesystem::path logPath = logDirectory.Path() / "protocol.log";
    const std::filesystem::path unopenablePath = logDirectory.Path() / "missing" / "protocol.log";

    DAP::OpenProtocolLogInternal(logPath.string());
    DAP::Log(DAP::LOG_COMMAND, "first");
    // The replacement log cannot be opened, so protocol logging is turned off and the previous file stays untouched.
    DAP::OpenProtocolLogInternal(unopenablePath.string());
    DAP::Log(DAP::LOG_COMMAND, "second");
    DAP::CloseProtocolLogInternal();

    EXPECT_FALSE(std::filesystem::exists(unopenablePath));
    EXPECT_EQ(ReadFileText(logPath), "-> (C) first\n");
}

TEST_F(InternalHelpersTest, EmitEventLogsTheSameMessageThatIsEmitted)
{
    const TestDirectory logDirectory;
    const std::filesystem::path logPath = logDirectory.Path() / "protocol.log";
    DAP::OpenProtocolLogInternal(logPath.string());

    json body = json::object();
    body.emplace("reason", "pause");
    body.emplace("threadId", testEventThreadId);
    DAP::EmitEvent("stopped", std::move(body));
    DAP::CloseProtocolLogInternal();

    const std::vector<ProtocolMessage> messages = TakeMessages();
    ASSERT_EQ(messages.size(), 1U);

    // The log line is the event prefix followed by the JSON text of the emitted message, without the framing header.
    const std::string eventPrefix(DAP::LOG_EVENT);
    const std::string logText = ReadFileText(logPath);
    ASSERT_GT(logText.size(), eventPrefix.size()) << logText;
    EXPECT_EQ(logText.substr(0, eventPrefix.size()), eventPrefix) << logText;
    ASSERT_EQ(logText.back(), '\n') << logText;
    const std::string loggedLine = logText.substr(0, logText.size() - 1U);
    EXPECT_EQ(loggedLine, eventPrefix + messages.front().message.dump());
    EXPECT_EQ(json::parse(loggedLine.substr(eventPrefix.size())), messages.front().message);
}

TEST_F(InternalHelpersTest, EmitMessageWithLogWritesTheMessageWithTheGivenPrefix)
{
    const TestDirectory logDirectory;
    const std::filesystem::path logPath = logDirectory.Path() / "protocol.log";
    DAP::OpenProtocolLogInternal(logPath.string());

    json response = json::object();
    response.emplace("type", "response");
    response.emplace("command", "threads");
    response.emplace("success", true);
    DAP::EmitMessageWithLog(DAP::LOG_RESPONSE, response);
    json event = json::object();
    event.emplace("type", "event");
    event.emplace("event", "output");
    DAP::EmitMessageWithLog("custom: ", event);
    DAP::CloseProtocolLogInternal();

    const std::string responsePrefix(DAP::LOG_RESPONSE);
    const std::string expectedLogText = responsePrefix + response.dump() + "\n" + "custom: " + event.dump() + "\n";
    EXPECT_EQ(ReadFileText(logPath), expectedLogText);
    EXPECT_EQ(TakeMessages().size(), 2U);
}

// -----------------------------------------------------------------------------
// Session state gates
// -----------------------------------------------------------------------------

TEST_F(InternalHelpersTest, SessionGatesReturnAtomicFlags)
{
    static_assert(std::is_same_v<decltype(DAP::GetInitialized()), std::atomic<bool> &>);
    static_assert(std::is_same_v<decltype(DAP::GetConfigurationDone()), std::atomic<bool> &>);
    static_assert(std::is_same_v<decltype(DAP::GetProcessSetupComplete()), std::atomic<bool> &>);

    // The gates are process-wide and shared by the command loop and the request handlers, so every call returns
    // the same object.
    EXPECT_EQ(&DAP::GetInitialized(), &DAP::GetInitialized());
    EXPECT_EQ(&DAP::GetConfigurationDone(), &DAP::GetConfigurationDone());
    EXPECT_EQ(&DAP::GetProcessSetupComplete(), &DAP::GetProcessSetupComplete());
    EXPECT_NE(&DAP::GetInitialized(), &DAP::GetConfigurationDone());
    EXPECT_NE(&DAP::GetInitialized(), &DAP::GetProcessSetupComplete());
    EXPECT_NE(&DAP::GetConfigurationDone(), &DAP::GetProcessSetupComplete());
}

TEST_F(InternalHelpersTest, SessionGatesAreIndependentFlags)
{
    EXPECT_FALSE(DAP::GetInitialized());
    EXPECT_FALSE(DAP::GetConfigurationDone());
    EXPECT_FALSE(DAP::GetProcessSetupComplete());

    DAP::GetInitialized() = true;
    EXPECT_TRUE(DAP::GetInitialized());
    EXPECT_FALSE(DAP::GetConfigurationDone());
    EXPECT_FALSE(DAP::GetProcessSetupComplete());

    DAP::GetConfigurationDone() = true;
    EXPECT_TRUE(DAP::GetInitialized());
    EXPECT_TRUE(DAP::GetConfigurationDone());
    EXPECT_FALSE(DAP::GetProcessSetupComplete());

    DAP::GetProcessSetupComplete() = true;
    EXPECT_TRUE(DAP::GetInitialized());
    EXPECT_TRUE(DAP::GetConfigurationDone());
    EXPECT_TRUE(DAP::GetProcessSetupComplete());

    DAP::GetProcessSetupComplete() = false;
    EXPECT_TRUE(DAP::GetInitialized());
    EXPECT_TRUE(DAP::GetConfigurationDone());
    EXPECT_FALSE(DAP::GetProcessSetupComplete());
}

} // unnamed namespace
