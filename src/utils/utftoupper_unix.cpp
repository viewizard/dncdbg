// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#if defined(FEATURE_PAL) && !defined(__APPLE__)

#include "utils/logger.h"
#include "utils/utftoupper.h"
#include <algorithm>
#include <array>
#include <climits> // MB_LEN_MAX NOLINT(misc-include-cleaner)
#include <cwchar>
#include <cwctype>

namespace dncdbg
{

std::string ToUppercase(std::string_view input)
{
    if (input.empty())
    {
        return {};
    }

    // Locate the first non-ASCII byte in a single pass. The leading ASCII
    // prefix (the common case for source file paths) is uppercased directly,
    // without invoking the locale-dependent multibyte conversion functions.
    static constexpr unsigned char asciiLimit = 0x80;
    const auto firstNonAscii = std::find_if(input.cbegin(), input.cend(),
                                            [](char ch)
                                            {
                                                return static_cast<unsigned char>(ch) >= asciiLimit;
                                            });
    const auto asciiLength = static_cast<size_t>(firstNonAscii - input.cbegin());

    std::string output;
    output.reserve(input.size());

    for (const char ch : input.substr(0, asciiLength))
    {
        output.push_back(static_cast<char>(ch >= 'a' && ch <= 'z' ? ch - ('a' - 'A') : ch));
    }

    if (asciiLength == input.size())
    {
        return output;
    }

    static constexpr auto retError = static_cast<size_t>(-1);
    static constexpr auto retIncomplete = static_cast<size_t>(-2);

    // Convert one multibyte character at a time, so no intermediate
    // wide-character buffer is needed. Using explicit std::mbstate_t objects
    // keeps the function reentrant, unlike mbstowcs() and wcstombs(), which
    // rely on shared internal conversion state.
    std::mbstate_t inState{};
    std::mbstate_t outState{};

    const char *src = input.data() + asciiLength;
    const char *const srcEnd = input.data() + input.size();

    wchar_t wc = L'\0';
    std::array<char, MB_LEN_MAX> mb{};

    while (src < srcEnd)
    {
        const auto ch = static_cast<unsigned char>(*src);

        // An ASCII byte is a complete single-byte character when both conversion
        // states are initial, so it can be uppercased and appended directly,
        // without the wide-character round trip.
        if (ch < asciiLimit && std::mbsinit(&inState) != 0 && std::mbsinit(&outState) != 0)
        {
            output.push_back(static_cast<char>(ch >= 'a' && ch <= 'z' ? ch - ('a' - 'A') : ch));
            ++src;
            continue;
        }

        const size_t len = std::mbrtowc(&wc, src, static_cast<size_t>(srcEnd - src), &inState);

        if (len == retError || len == retIncomplete)
        {
            LOGE(log << "std::mbrtowc");
            return std::string{input};
        }

        // A return value of 0 means that a null wide character was stored and
        // one input byte (the null byte) was consumed.
        src += (len == 0) ? 1 : len;

        wc = static_cast<wchar_t>(std::towupper(static_cast<std::wint_t>(wc)));

        const size_t outLen = std::wcrtomb(mb.data(), wc, &outState);

        if (outLen == retError)
        {
            LOGE(log << "std::wcrtomb");
            return std::string{input};
        }

        output.append(mb.data(), outLen);
    }

    return output;
}

} // namespace dncdbg

#endif // defined(FEATURE_PAL) && !defined(__APPLE__)
