// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef _WIN32

#include "utils/utftoupper.h"
#include "utils/logger.h"
#include <algorithm>
#include <climits> // INT_MAX NOLINT(misc-include-cleaner)
#include <string>
#include <string_view>
#include <windows.h>

namespace dncdbg
{

std::string ToUppercase(std::string_view input)
{
    if (input.empty())
    {
        return {};
    }

    // Fast path: pure-ASCII input (the common case for source file paths) is
    // uppercased directly, without any MultiByteToWideChar()/LCMapStringEx() calls.
    static constexpr unsigned char asciiLimit = 0x80;
    const bool isAscii = std::all_of(input.cbegin(), input.cend(),
        [](char ch)
        {
            return static_cast<unsigned char>(ch) < asciiLimit;
        });

    if (isAscii)
    {
        std::string result(input);
        for (char &ch : result)
        {
            if (ch >= 'a' && ch <= 'z')
            {
                ch = static_cast<char>(ch - ('a' - 'A'));
            }
        }

        return result;
    }

    if (input.size() > static_cast<std::size_t>(INT_MAX))
    {
        LOGE(log << "Input is too long for MultiByteToWideChar");
        return std::string{input};
    }

    const int inputSize = static_cast<int>(input.size());

    // Steps 1-2: Convert UTF-8 to UTF-16 and uppercase it. The source UTF-16
    // buffer is scoped, so it is released before the UTF-8 result is allocated,
    // which lowers peak memory usage.
    std::wstring upperWideStr;
    int upperResult = 0;
    {
        const int wideSize = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), inputSize, nullptr, 0);

        if (wideSize <= 0)
        {
            LOGE(log << "MultiByteToWideChar (size calculation)");
            return std::string{input};
        }

        std::wstring wideStr(static_cast<std::size_t>(wideSize), L'\0');
        const int wideResult = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), inputSize,
                                                   wideStr.data(), wideSize);

        if (wideResult <= 0)
        {
            LOGE(log << "MultiByteToWideChar (conversion)");
            return std::string{input};
        }

        const int upperWideSize = LCMapStringEx(LOCALE_NAME_USER_DEFAULT, LCMAP_UPPERCASE, wideStr.data(), wideResult,
                                                nullptr, 0, nullptr, nullptr, 0);

        if (upperWideSize <= 0)
        {
            LOGE(log << "LCMapStringEx (size calculation)");
            return std::string{input};
        }

        upperWideStr.resize(static_cast<std::size_t>(upperWideSize));
        upperResult = LCMapStringEx(LOCALE_NAME_USER_DEFAULT, LCMAP_UPPERCASE, wideStr.data(), wideResult,
                                    upperWideStr.data(), upperWideSize, nullptr, nullptr, 0);

        if (upperResult <= 0)
        {
            LOGE(log << "LCMapStringEx (conversion)");
            return std::string{input};
        }
    }

    // Step 3: Convert the uppercase wide string back to UTF-8
    const int resultSize = WideCharToMultiByte(CP_UTF8, 0, upperWideStr.data(), upperResult,
                                               nullptr, 0, nullptr, nullptr);

    if (resultSize <= 0)
    {
        LOGE(log << "WideCharToMultiByte (size calculation)");
        return std::string{input};
    }

    std::string result(static_cast<std::size_t>(resultSize), '\0');
    const int finalResult = WideCharToMultiByte(CP_UTF8, 0, upperWideStr.data(), upperResult,
                                                result.data(), resultSize, nullptr, nullptr);

    if (finalResult <= 0)
    {
        LOGE(log << "WideCharToMultiByte (conversion)");
        return std::string{input};
    }

    if (finalResult < resultSize)
    {
        result.resize(static_cast<std::size_t>(finalResult));
    }

    return result;
}

} // namespace dncdbg

#endif // _WIN32
