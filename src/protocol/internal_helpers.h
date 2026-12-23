// Copyright (c) 2018-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef PROTOCOL_INTERNAL_HELPERS_H
#define PROTOCOL_INTERNAL_HELPERS_H

#include "types/protocol.h"
#include "utils/hresult.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <json/json.hpp>
#include <string>
#include <string_view>

namespace DNCDbg::DAP
{

inline constexpr std::string_view TWO_CRLF("\r\n\r\n");
inline constexpr std::string_view CONTENT_LENGTH("Content-Length: ");
inline constexpr std::string_view LOG_COMMAND("-> (C) ");
inline constexpr std::string_view LOG_RESPONSE("<- (R) ");
inline constexpr std::string_view LOG_EVENT("<- (E) ");

// An exception filter accepted by the `setExceptionBreakpoints` request.
struct ExceptionFilterEntry
{
    std::string_view name;
    ExceptionBreakpointFilter filter;
};

// Exception filters supported by the debugger. Sorted by name (ASCII) for binary-search
// lookup; the array order also defines the order of the `exceptionBreakpointFilters`
// array in the capabilities advertised to the client.
inline constexpr std::array exceptionFilters{
    ExceptionFilterEntry{"all", ExceptionBreakpointFilter::Throw},
    ExceptionFilterEntry{"unhandled", ExceptionBreakpointFilter::Unhandled},
    ExceptionFilterEntry{"user-unhandled", ExceptionBreakpointFilter::UserUnhandled}};

// Binary search in a name-sorted array of `std::string_view` entries (ASCII order).
template <size_t Size>
[[nodiscard]] bool ContainsSortedName(const std::array<std::string_view, Size> &sortedNames, std::string_view name)
{
    const auto entryIt = std::lower_bound(sortedNames.cbegin(), sortedNames.cend(), name);
    return entryIt != sortedNames.cend() && *entryIt == name;
}

// Checks that the entries are strictly ascending by name (ASCII order), as the binary search lookups require.
// `getName` returns the name of an entry as `std::string_view`. Starting from an empty `previous`
// also rejects an empty name.
template <typename T, size_t Size, typename NameGetter>
constexpr bool IsSortedByName(const std::array<T, Size> &entries, NameGetter getName)
{
    std::string_view previous;
    for (const T &entry : entries)
    {
        const std::string_view name = getName(entry);
        if (name <= previous)
        {
            return false;
        }

        previous = name;
    }

    return true;
}

static_assert(IsSortedByName(exceptionFilters,
                             [](const ExceptionFilterEntry &entry)
{
    return entry.name;
}),
              "The exception filter table must be strictly sorted by name.");

// ASCII whitespace test. It accepts the same characters as std::isspace() in the "C" locale, but it
// does not depend on the locale of the debugger process.
constexpr bool IsBlank(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\v' || ch == '\f' || ch == '\r';
}

// Adds the debugger capabilities to `capabilities`, used by the `initialize` response and `capabilities` event.
void AddCapabilitiesTo(nlohmann::json &capabilities);

// Opens the protocol log file at `path`, replacing a previously opened log. An existing file is truncated; a file
// that cannot be opened leaves protocol logging off. An empty path is ignored, so it never closes a log that is
// already open.
void OpenProtocolLogInternal(const std::string &path);

// Closes the protocol log file, flushing the buffered messages. Calling it when no log is open is harmless.
void CloseProtocolLogInternal();

// Emits a DAP event with the given name and body. The body is moved into the message.
void EmitEvent(std::string_view name, nlohmann::json &&body);

// Assigns the next sequence number to `message`, writes it to the protocol stream, and logs it with `messagePrefix`.
void EmitMessageWithLog(std::string_view messagePrefix, nlohmann::json &message);

// Writes a line consisting of `prefix` and `text` to the protocol log. Does nothing when no protocol log is open.
void Log(std::string_view prefix, const std::string &text);

// Rebase internal line/column numbers (the internal numbering is always 1-based) into the
// numbering base the client requested in the `initialize` request. A non-positive value means
// an unknown location and is returned unchanged.
int32_t ToClientLine(int32_t line);
int32_t ToClientColumn(int32_t column);

// Inverse of ToClientLine(): convert a line provided by the client into the internal 1-based
// numbering. For a 0-based client the value shifts by one.
int32_t ToInternalLine(int32_t line);

// DAP session state gates shared by the command loop (dap.cpp) and the request handlers
// (dap_commands.cpp). The flags are read and written from both the CommandLoop() thread and
// the command handler threads, so they are std::atomic to avoid data races.
std::atomic<bool> &GetInitialized();
std::atomic<bool> &GetConfigurationDone();
std::atomic<bool> &GetProcessSetupComplete();

} // namespace DNCDbg::DAP

#endif // PROTOCOL_INTERNAL_HELPERS_H
