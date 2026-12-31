// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UTILS_LOGGER_H
#define UTILS_LOGGER_H

#include "utils/function_ref.h"
#include <atomic>
#include <cstdint>
#include <fstream>
#include <mutex>
#include <string_view>

namespace DNCDbg
{

enum class LogLevel : uint8_t
{
    DBG, // DEBUG
    INF, // INFO
    WRN, // WARNING
    ERR  // ERROR
};

class Logger
{
  public:

    using LoggerCallback = FunctionRef<void(std::ostream &log)>;

    // Fast check used by the LOG* macros, so that a disabled log message does not call LogPrint()
    // at all. LogPrint() repeats the check on its own, since it is part of the public interface.
    static bool IsEnabled(LogLevel level) noexcept
    {
        const std::ofstream &logStream = GetLogStream();
        return level >= m_logLevel.load(std::memory_order_relaxed) && logStream.is_open() && logStream.good();
    }

    static void LogPrint(LogLevel level, const char *pFile, int line, const char *pFunc, const LoggerCallback &cb);
    static void OpenLogStream(const char *pFileName);
    static void SetLogLevel(const char *pLevel);

  private:

    static std::mutex m_logMutex;
    // The log level is read by all logging threads, so it is stored atomically.
    static std::atomic<LogLevel> m_logLevel;

    static std::ofstream &GetLogStream()
    {
        static std::ofstream logStream;
        return logStream;
    }
};

// Returns the length of the directory part of the path, including the trailing separator
// (0 if the path has no separator). It is constexpr, so the compiler can evaluate it at
// compile time for a string literal, such as the __FILE__ value passed by the LOG* macros.
constexpr size_t PathLen(std::string_view path)
{
    for (size_t pos = path.size(); pos > 0; --pos)
    {
        const char ch = path.at(pos - 1);
        if (ch == '/' || ch == '\\')
        {
            return pos;
        }
    }

    return 0;
}

} // namespace DNCDbg

// clang-format off
// The following macros should not be used directly; they are intended for internal use.
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage,cppcoreguidelines-pro-bounds-constant-array-index)
#define LOG_(prio, cbLog) do { if (DNCDbg::Logger::IsEnabled(prio)) { DNCDbg::Logger::LogPrint(prio, &__FILE__[DNCDbg::PathLen(__FILE__)], __LINE__, __func__, [&](std::ostream &log){ cbLog; }); } } while (0)
// clang-format on

#ifdef DEBUG
#define LOGD(cbLog) LOG_(DNCDbg::LogLevel::DBG, cbLog) // NOLINT(cppcoreguidelines-macro-usage)
#else
#define LOGD(cbLog)
#endif

#define LOGI(cbLog) LOG_(DNCDbg::LogLevel::INF, cbLog) // NOLINT(cppcoreguidelines-macro-usage)
#define LOGW(cbLog) LOG_(DNCDbg::LogLevel::WRN, cbLog) // NOLINT(cppcoreguidelines-macro-usage)
#define LOGE(cbLog) LOG_(DNCDbg::LogLevel::ERR, cbLog) // NOLINT(cppcoreguidelines-macro-usage)

#endif // UTILS_LOGGER_H
