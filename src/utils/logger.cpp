// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "utils/logger.h"
#include <array>
#include <charconv>
#include <chrono>
#include <cstring>
#include <limits>

#ifdef _WIN32
#include <windows.h>
#endif

#ifdef FEATURE_PAL
#include <unistd.h>
#endif

#if (defined(__APPLE__) && defined(__MACH__))
#include <pthread.h>
#endif

namespace DNCDbg
{

std::mutex Logger::m_logMutex;
std::atomic<LogLevel> Logger::m_logLevel{LogLevel::INF};

namespace
{

// Returns the identifier of the calling thread.
unsigned GetThreadId()
{
#if (defined(__APPLE__) && defined(__MACH__))
    const auto readThreadId = []() -> unsigned
    {
        uint64_t tid = 0;
        pthread_threadid_np(nullptr, &tid);
        return static_cast<unsigned>(tid);
    };
    static const thread_local unsigned threadId = readThreadId();
#elif defined(__linux__)
    static const thread_local auto threadId = static_cast<unsigned>(::gettid());
#elif defined(_WIN32)
    static const thread_local auto threadId = static_cast<unsigned>(GetCurrentThreadId());
#else
#error "Unsupported platform"
#endif

    return threadId;
}

// Returns the identifier of the current process.
unsigned GetProcessId()
{
#ifdef _WIN32
    static const auto processId = static_cast<unsigned>(GetCurrentProcessId());
#else
    static const auto processId = static_cast<unsigned>(::getpid());
#endif

    return processId;
}

// Converts an uppercase ASCII letter to lowercase. Any other character is returned unchanged.
constexpr char ToLowerAscii(char value)
{
    return value >= 'A' && value <= 'Z' ? static_cast<char>(value - 'A' + 'a') : value;
}

// Compares ASCII strings ignoring the case of letters. Unlike a comparison based on std::tolower(),
// it does not depend on the current C locale and does not allocate a temporary string.
constexpr bool EqualsAsciiCaseInsensitive(std::string_view left, std::string_view right)
{
    if (left.size() != right.size())
    {
        return false;
    }

    for (size_t i = 0; i < left.size(); ++i)
    {
        if (ToLowerAscii(left.at(i)) != ToLowerAscii(right.at(i)))
        {
            return false;
        }
    }

    return true;
}

} // unnamed namespace

void Logger::OpenLogStream(const char *pFileName)
{
    if (pFileName == nullptr)
    {
        return;
    }

    std::ofstream &logStream = GetLogStream();
    const std::scoped_lock lock(m_logMutex);

    // open() fails on a stream that is already open, so close it and reset the stream state first.
    if (logStream.is_open())
    {
        logStream.close();
    }
    logStream.clear();
    logStream.open(pFileName, std::ios::app);
}

void Logger::SetLogLevel(const char *pLevel)
{
    if (pLevel == nullptr)
    {
        return;
    }

    if (std::strcmp(pLevel, "0") == 0)
    {
        m_logLevel.store(LogLevel::DBG, std::memory_order_relaxed);
        return;
    }
    if (std::strcmp(pLevel, "1") == 0)
    {
        m_logLevel.store(LogLevel::INF, std::memory_order_relaxed);
        return;
    }
    if (std::strcmp(pLevel, "2") == 0)
    {
        m_logLevel.store(LogLevel::WRN, std::memory_order_relaxed);
        return;
    }
    if (std::strcmp(pLevel, "3") == 0)
    {
        m_logLevel.store(LogLevel::ERR, std::memory_order_relaxed);
        return;
    }

    if (EqualsAsciiCaseInsensitive(pLevel, "DEBUG"))
    {
        m_logLevel.store(LogLevel::DBG, std::memory_order_relaxed);
    }
    else if (EqualsAsciiCaseInsensitive(pLevel, "INFO"))
    {
        m_logLevel.store(LogLevel::INF, std::memory_order_relaxed);
    }
    else if (EqualsAsciiCaseInsensitive(pLevel, "WARNING"))
    {
        m_logLevel.store(LogLevel::WRN, std::memory_order_relaxed);
    }
    else if (EqualsAsciiCaseInsensitive(pLevel, "ERROR"))
    {
        m_logLevel.store(LogLevel::ERR, std::memory_order_relaxed);
    }
    else
    {
        m_logLevel.store(LogLevel::INF, std::memory_order_relaxed);
        LOGW(log << "Unknown log level '" << pLevel << "', using default INFO level");
    }
}

// The function forms an output line like this (the seconds are masked to 23 bits, so there are at most
// seven digits before the '.'):
//
// 7464752.777 I(P2293, T2293): udev.c:64 uevent_control_cb() > Set udev monitor buffer size 131072
// ^           ^  ^      ^      ^      ^  ^                     ^
// |           |  |      |      |      |  |                     ` user-provided message
// |           |  |      |      |      |  ` function name
// |           |  |      |      |      ` line number
// |           |  |      |      ` file name
// |           |  ` pid  ` tid
// |           ` log level
// `--- time sec.msec
//
void Logger::LogPrint(LogLevel level, const char *pFile, int line, const char *pFunc, const LoggerCallback &cb)
{
    // Timestamp seconds are masked to 23 bits (0x7fffff), which keeps the seconds part of the header
    // within seven decimal digits.
    constexpr uint32_t maxTimestampSeconds = 0x7fffff;

    // Milliseconds are always written with three digits, and process and thread identifiers with at least four
    // digits. Seconds have no minimum width.
    constexpr size_t secondsMinDigits = 1;
    constexpr size_t msecDigits = 3;
    constexpr size_t minIdDigits = 4;

    // Buffer sizes for the decimal representation of a 32-bit unsigned value and of an int (including the sign).
    // `static constexpr`, workaround for MSVC error C3493
    static constexpr size_t maxDecimalDigits = static_cast<size_t>(std::numeric_limits<uint32_t>::digits10) + 1;
    constexpr size_t maxLineNumberDigits = static_cast<size_t>(std::numeric_limits<int>::digits10) + 2;

    // The "<sec>.<msec> <L>(P<pid>, T<tid>): " header prefix consists of four decimal numbers and 11 fixed
    // characters ('.', ' ', the level symbol, '(', 'P', ',', ' ', 'T', ')', ':', ' ').
    constexpr size_t headerPrefixNumberCount = 4;
    constexpr size_t headerPrefixSeparatorCount = 11;
    constexpr size_t maxHeaderPrefixLength = (maxDecimalDigits * headerPrefixNumberCount) + headerPrefixSeparatorCount;

    // Suffix written after the function name and before the user-provided message.
    constexpr std::string_view funcSuffix("() > ");

    // Default precision of a newly opened std::ofstream, restored before each message.
    constexpr std::streamsize defaultPrecision = 6;

    if (!IsEnabled(level))
    {
        return;
    }

    std::ofstream &logStream = GetLogStream();

    // The timestamp is taken before the mutex is acquired, so waiting for other threads does not affect it.
    // std::chrono::steady_clock is monotonic on all supported platforms, so it is used on every platform.
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const auto nowSec = std::chrono::duration_cast<std::chrono::seconds>(now);
    const auto nowMsec = std::chrono::duration_cast<std::chrono::milliseconds>(now - nowSec);

    std::array<char, maxHeaderPrefixLength> header{};
    char *pCursor = header.data();

    // Appends the decimal representation of the value, zero-padded to at least minWidth digits.
    const auto appendNumber = [&pCursor](const uint32_t value, const size_t minWidth)
    {
        std::array<char, maxDecimalDigits> digits{};
        const auto result = std::to_chars(digits.data(), digits.data() + digits.size(), value);
        const auto length = static_cast<size_t>(result.ptr - digits.data());
        const size_t padding = (length < minWidth) ? (minWidth - length) : 0;
        std::memset(pCursor, '0', padding);
        pCursor += padding;
        std::memcpy(pCursor, digits.data(), length);
        pCursor += length;
    };

    const auto sec = static_cast<uint32_t>(nowSec.count()) & maxTimestampSeconds;
    appendNumber(sec, secondsMinDigits);
    *pCursor++ = '.';
    appendNumber(static_cast<uint32_t>(nowMsec.count()), msecDigits);
    *pCursor++ = ' ';

    char levelSymb = 'I';
    constexpr std::string_view levelSymbol("DIWE");
    if (level >= LogLevel::DBG && level <= LogLevel::ERR)
    {
        levelSymb = levelSymbol.at(static_cast<uint8_t>(level));
    }

    *pCursor++ = levelSymb;
    *pCursor++ = '(';
    *pCursor++ = 'P';
    appendNumber(GetProcessId(), minIdDigits);
    *pCursor++ = ',';
    *pCursor++ = ' ';
    *pCursor++ = 'T';
    appendNumber(GetThreadId(), minIdDigits);
    *pCursor++ = ')';
    *pCursor++ = ':';
    *pCursor++ = ' ';

    const std::scoped_lock lock(m_logMutex);

    logStream.write(header.data(), static_cast<std::streamsize>(pCursor - header.data()));
    logStream.write(pFile, static_cast<std::streamsize>(std::strlen(pFile)));
    logStream.put(':');

    std::array<char, maxLineNumberDigits> lineText{};
    const auto lineResult = std::to_chars(lineText.data(), lineText.data() + lineText.size(), line);
    logStream.write(lineText.data(), static_cast<std::streamsize>(lineResult.ptr - lineText.data()));
    logStream.put(' ');

    logStream.write(pFunc, static_cast<std::streamsize>(std::strlen(pFunc)));
    logStream.write(funcSuffix.data(), static_cast<std::streamsize>(funcSuffix.size()));

    logStream.flags(std::ios_base::skipws | std::ios_base::dec);
    logStream.width(0);
    logStream.fill(' ');
    logStream.precision(defaultPrecision);

    cb(logStream);

    if (logStream.fail())
    {
        return;
    }

    logStream.put('\n');
    logStream.flush();
}

} // namespace DNCDbg
