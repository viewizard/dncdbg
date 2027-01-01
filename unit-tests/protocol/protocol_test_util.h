// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_PROTOCOL_PROTOCOL_TEST_UTIL_H
#define UNIT_TESTS_PROTOCOL_PROTOCOL_TEST_UTIL_H

#include <charconv>
#include <cstddef>
#include <gtest/gtest.h>
#include <iostream>
#include <json/json.hpp>
#include <sstream>
#include <streambuf>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

// Helpers shared by the unit tests that check the DAP messages written to the protocol stream
// (protocol/internal_helpers.cpp).
namespace ProtocolTestUtil
{

// One DAP message read from the protocol stream: the value of the Content-Length header and the message itself.
struct ProtocolMessage
{
    size_t contentLength{0};
    nlohmann::json message;
};

// Redirects the standard output stream into an internal buffer, so a test can check the messages that the
// protocol layer writes to std::cout in the normal (non-server) mode. The capture is started by Start() and
// finished by Stop(); the destructor restores the stream if Stop() was not called.
class StdoutCapture
{
  public:

    StdoutCapture() = default;

    ~StdoutCapture()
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
        // A capture that is still active is finished first, so std::cout is not left bound to the internal buffer.
        static_cast<void>(Stop());
        m_stream.str(std::string());
        m_stream.clear();
        m_pSavedBuffer = std::cout.rdbuf(m_stream.rdbuf());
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
        return m_stream.str();
    }

  private:

    std::ostringstream m_stream;
    std::streambuf *m_pSavedBuffer = nullptr;
};

// Splits the protocol stream `text` into messages. Each message must be the Content-Length header followed by
// the JSON text of the declared size. The test fails if the stream is malformed.
inline std::vector<ProtocolMessage> ParseMessages(std::string_view text)
{
    constexpr std::string_view contentLengthPrefix = "Content-Length: ";
    constexpr std::string_view headerDelimiter = "\r\n\r\n";

    std::vector<ProtocolMessage> messages;
    size_t offset = 0;
    while (offset < text.size())
    {
        const size_t delimiterPos = text.find(headerDelimiter, offset);
        if (delimiterPos == std::string_view::npos)
        {
            ADD_FAILURE() << "Protocol message header is not terminated at offset " << offset << ": "
                          << text.substr(offset);
            break;
        }

        const std::string_view header = text.substr(offset, delimiterPos - offset);
        if (header.size() < contentLengthPrefix.size() ||
            header.substr(0, contentLengthPrefix.size()) != contentLengthPrefix)
        {
            ADD_FAILURE() << "Unexpected protocol message header: " << header;
            break;
        }

        const std::string_view lengthText = header.substr(contentLengthPrefix.size());
        size_t contentLength = 0;
        const auto lengthResult =
            std::from_chars(lengthText.data(), lengthText.data() + lengthText.size(), contentLength);
        if (lengthResult.ec != std::errc() || lengthResult.ptr != lengthText.data() + lengthText.size())
        {
            ADD_FAILURE() << "Invalid Content-Length value: " << lengthText;
            break;
        }

        const size_t bodyOffset = delimiterPos + headerDelimiter.size();
        if (text.size() - bodyOffset < contentLength)
        {
            ADD_FAILURE() << "Truncated protocol message body: Content-Length " << contentLength << ", available "
                          << text.size() - bodyOffset;
            break;
        }

        ProtocolMessage protocolMessage;
        protocolMessage.contentLength = contentLength;
        try
        {
            protocolMessage.message = nlohmann::json::parse(text.substr(bodyOffset, contentLength));
        }
        catch (const nlohmann::json::exception &exception)
        {
            ADD_FAILURE() << "Invalid protocol message body: " << exception.what();
            break;
        }

        messages.push_back(std::move(protocolMessage));
        offset = bodyOffset + contentLength;
    }
    return messages;
}

} // namespace ProtocolTestUtil

#endif // UNIT_TESTS_PROTOCOL_PROTOCOL_TEST_UTIL_H
