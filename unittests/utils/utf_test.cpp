// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "utils/utf.h"
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace
{

using dncdbg::WSTRING;

// Copies UTF-16 code units into WSTRING (std::u16string on Unix, std::wstring on Windows).
// Surrogate code units are passed as char16_t values, because a universal character name
// cannot designate a surrogate.
WSTRING ToWSTRING(std::u16string_view units)
{
    WSTRING result;
    result.reserve(units.size());
    for (const char16_t unit : units)
    {
        result.push_back(static_cast<WSTRING::value_type>(unit));
    }
    return result;
}

// Reference encoders. They are written independently of the code under test,
// so the expected values do not depend on dncdbg::ToUtf8 / dncdbg::ToUtf16.
void AppendUtf8(std::string &out, char32_t cp)
{
    if (cp < 0x80)
    {
        out.push_back(static_cast<char>(cp));
    }
    else if (cp < 0x800)
    {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    else if (cp < 0x10000)
    {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    else
    {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

void AppendUtf16(std::u16string &out, char32_t cp)
{
    if (cp < 0x10000)
    {
        out.push_back(static_cast<char16_t>(cp));
    }
    else
    {
        cp -= 0x10000;
        out.push_back(static_cast<char16_t>(0xD800 + (cp >> 10)));
        out.push_back(static_cast<char16_t>(0xDC00 + (cp & 0x3FF)));
    }
}

struct Sample
{
    std::string utf8;
    std::u16string utf16;
};

// Builds text that mixes 1-, 2-, 3- and 4-byte UTF-8 sequences (and surrogate pairs in UTF-16).
Sample BuildMixedSample(size_t repeats)
{
    static constexpr char32_t codePoints[] = {U'a', 0x0431, 0x4E2D, 0x1F600, 0x10FFFF};

    Sample sample;
    for (size_t i = 0; i < repeats; ++i)
    {
        for (const char32_t cp : codePoints)
        {
            AppendUtf8(sample.utf8, cp);
            AppendUtf16(sample.utf16, cp);
        }
    }
    return sample;
}

struct CodePointCase
{
    char32_t codePoint;
    std::string_view utf8;
};

// UTF-8 length boundaries and the edges of the surrogate range.
constexpr CodePointCase codePointCases[] = {
    {0x0001, "\x01"},
    {0x007F, "\x7F"},
    {0x0080, "\xC2\x80"},
    {0x07FF, "\xDF\xBF"},
    {0x0800, "\xE0\xA0\x80"},
    {0x0FFF, "\xE0\xBF\xBF"},
    {0x1000, "\xE1\x80\x80"},
    {0xD7FF, "\xED\x9F\xBF"},
    {0xE000, "\xEE\x80\x80"},
    {0xFFFD, "\xEF\xBF\xBD"},
    {0xFFFF, "\xEF\xBF\xBF"},
    {0x10000, "\xF0\x90\x80\x80"},
    {0x1F600, "\xF0\x9F\x98\x80"},
    {0x10FFFF, "\xF4\x8F\xBF\xBF"},
};

// ---------------------------------------------------------------------------
// ToUtf8
// ---------------------------------------------------------------------------

TEST(ToUtf8Test, NullptrReturnsEmptyString)
{
    EXPECT_TRUE(dncdbg::ToUtf8(nullptr).empty());
}

TEST(ToUtf8Test, EmptyStringReturnsEmptyString)
{
    EXPECT_TRUE(dncdbg::ToUtf8(W("")).empty());
}

TEST(ToUtf8Test, AsciiIsConverted)
{
    EXPECT_EQ(dncdbg::ToUtf8(W("Hello, World! 0123 ~")), "Hello, World! 0123 ~");
}

TEST(ToUtf8Test, ConversionStopsAtFirstNull)
{
    // The input is null-terminated, so the embedded U+0000 ends the string.
    const WSTRING input = ToWSTRING(std::u16string_view{u"a\0b", 3});
    EXPECT_EQ(dncdbg::ToUtf8(input.c_str()), "a");
}

TEST(ToUtf8Test, CodePointBoundariesAreEncoded)
{
    for (const CodePointCase &test : codePointCases)
    {
        std::u16string units;
        AppendUtf16(units, test.codePoint);
        const WSTRING input = ToWSTRING(units);

        EXPECT_EQ(dncdbg::ToUtf8(input.c_str()), std::string(test.utf8))
            << "code point " << static_cast<std::uint32_t>(test.codePoint);
    }
}

TEST(ToUtf8Test, SurrogatePairIsDecodedToSupplementaryCodePoint)
{
    EXPECT_EQ(dncdbg::ToUtf8(ToWSTRING(u"\xD800\xDC00").c_str()), "\xF0\x90\x80\x80"); // U+10000
    EXPECT_EQ(dncdbg::ToUtf8(ToWSTRING(u"\xD83D\xDE00").c_str()), "\xF0\x9F\x98\x80"); // U+1F600
    EXPECT_EQ(dncdbg::ToUtf8(ToWSTRING(u"\xDBFF\xDFFF").c_str()), "\xF4\x8F\xBF\xBF"); // U+10FFFF
}

TEST(ToUtf8Test, MixedScriptsAreConverted)
{
    EXPECT_EQ(dncdbg::ToUtf8(W("привет")), "привет");
    EXPECT_EQ(dncdbg::ToUtf8(W("αβγ")), "αβγ");
    EXPECT_EQ(dncdbg::ToUtf8(W("日本語")), "日本語");
    EXPECT_EQ(dncdbg::ToUtf8(W("a\u00E9\u20AC")), "a\xC3\xA9\xE2\x82\xAC");
}

// ---------------------------------------------------------------------------
// ToUtf16
// ---------------------------------------------------------------------------

TEST(ToUtf16Test, EmptyStringReturnsEmptyString)
{
    EXPECT_TRUE(dncdbg::ToUtf16("").empty());
}

TEST(ToUtf16Test, EmptyViewWithValidDataReturnsEmptyString)
{
    // The length of the view is zero, even though the data pointer is valid.
    EXPECT_TRUE(dncdbg::ToUtf16(std::string_view{"abc", 0}).empty());
}

TEST(ToUtf16Test, AsciiIsConverted)
{
    EXPECT_EQ(dncdbg::ToUtf16("Hello, World! 0123 ~"), W("Hello, World! 0123 ~"));
}

TEST(ToUtf16Test, CodePointBoundariesAreEncoded)
{
    for (const CodePointCase &test : codePointCases)
    {
        std::u16string units;
        AppendUtf16(units, test.codePoint);

        EXPECT_EQ(dncdbg::ToUtf16(test.utf8), ToWSTRING(units))
            << "code point " << static_cast<std::uint32_t>(test.codePoint);
    }
}

TEST(ToUtf16Test, SupplementaryCodePointIsEncodedAsSurrogatePair)
{
    EXPECT_EQ(dncdbg::ToUtf16("\xF0\x90\x80\x80"), ToWSTRING(u"\xD800\xDC00"));
    EXPECT_EQ(dncdbg::ToUtf16("\xF0\x9F\x98\x80"), ToWSTRING(u"\xD83D\xDE00"));
    EXPECT_EQ(dncdbg::ToUtf16("\xF4\x8F\xBF\xBF"), ToWSTRING(u"\xDBFF\xDFFF"));
}

TEST(ToUtf16Test, MixedScriptsAreConverted)
{
    EXPECT_EQ(dncdbg::ToUtf16("привет"), W("привет"));
    EXPECT_EQ(dncdbg::ToUtf16("αβγ"), W("αβγ"));
    EXPECT_EQ(dncdbg::ToUtf16("日本語"), W("日本語"));
    EXPECT_EQ(dncdbg::ToUtf16("a\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80"), ToWSTRING(u"a\u00E9\u20AC\xD83D\xDE00"));
}

TEST(ToUtf16Test, EmbeddedNullIsPreserved)
{
    // The length comes from the string_view, so a NUL byte is not a terminator.
    const std::string_view input{"a\0b", 3};
    EXPECT_EQ(dncdbg::ToUtf16(input), ToWSTRING(std::u16string_view{u"a\0b", 3}));
}

TEST(ToUtf16Test, ByteOrderMarkIsPreserved)
{
    EXPECT_EQ(dncdbg::ToUtf16("\xEF\xBB\xBF"), W("\uFEFF"));
}

TEST(ToUtf16Test, ViewIsLimitedToItsLength)
{
    // Only the first 4 bytes ("пр") are part of the view, so the rest is not converted.
    const std::string_view full = "привет";
    EXPECT_EQ(dncdbg::ToUtf16(full.substr(0, 4)), W("пр"));
    EXPECT_TRUE(dncdbg::ToUtf16(full.substr(0, 0)).empty());
    EXPECT_EQ(dncdbg::ToUtf16(std::string_view{"hello world"}.substr(0, 5)), W("hello"));
}

// ---------------------------------------------------------------------------
// Round trips and large inputs
// ---------------------------------------------------------------------------

TEST(UtfRoundTripTest, AllUnicodeScalarValuesRoundTrip)
{
    // U+0000 is excluded because ToUtf8 treats its input as null-terminated.
    // Surrogates are not scalar values and are excluded as well.
    std::string utf8;
    std::u16string utf16;
    for (char32_t cp = 1; cp <= 0x10FFFF; ++cp)
    {
        if (cp >= 0xD800 && cp <= 0xDFFF)
        {
            continue;
        }
        AppendUtf8(utf8, cp);
        AppendUtf16(utf16, cp);
    }

    const WSTRING expectedUtf16 = ToWSTRING(utf16);
    // EXPECT_TRUE is used instead of EXPECT_EQ to avoid printing megabytes on failure.
    EXPECT_TRUE(dncdbg::ToUtf16(utf8) == expectedUtf16);
    EXPECT_TRUE(dncdbg::ToUtf8(expectedUtf16.c_str()) == utf8);
}

TEST(UtfRoundTripTest, LargeAsciiInputIsConverted)
{
    const std::string input(1000000, 'x');
    const WSTRING utf16 = dncdbg::ToUtf16(input);
    ASSERT_EQ(utf16.size(), input.size());
    EXPECT_TRUE(dncdbg::ToUtf8(utf16.c_str()) == input);
}

TEST(UtfRoundTripTest, LargeMixedInputIsConverted)
{
    const Sample sample = BuildMixedSample(20000);
    const WSTRING utf16 = ToWSTRING(sample.utf16);

    EXPECT_TRUE(dncdbg::ToUtf16(sample.utf8) == utf16);
    EXPECT_TRUE(dncdbg::ToUtf8(utf16.c_str()) == sample.utf8);
}

TEST(UtfRoundTripTest, LargeCyrillicInputIsConverted)
{
    // Each code unit gives 2 bytes of UTF-8, so the first output buffer (one byte per unit) is too small.
    std::u16string units;
    std::string expected;
    for (size_t i = 0; i < 100000; ++i)
    {
        AppendUtf16(units, 0x0416); // Ж
        AppendUtf8(expected, 0x0416);
    }

    const WSTRING input = ToWSTRING(units);
    EXPECT_TRUE(dncdbg::ToUtf8(input.c_str()) == expected);
    EXPECT_TRUE(dncdbg::ToUtf16(expected) == input);
}

TEST(UtfRoundTripTest, ConcurrentConversionsAreThreadSafe)
{
    // Each thread has its own conversion descriptor, so the threads must not interfere.
    // The constants are static constexpr, so the lambda below does not capture them (MSVC C3493, Clang
    // -Wunused-lambda-capture).
    static constexpr size_t countThreads = 8;
    static constexpr size_t iterations = 200;

    std::vector<int> results(countThreads, 0);
    std::vector<std::thread> threads;
    threads.reserve(countThreads);

    for (size_t t = 0; t < countThreads; ++t)
    {
        threads.emplace_back(
            [t, &results]()
            {
                bool ok = true;
                for (size_t i = 0; i < iterations && ok; ++i)
                {
                    const Sample sample = BuildMixedSample(t + 1);
                    const WSTRING utf16 = ToWSTRING(sample.utf16);
                    ok = dncdbg::ToUtf16(sample.utf8) == utf16 && dncdbg::ToUtf8(utf16.c_str()) == sample.utf8;
                }
                results[t] = ok ? 1 : 0;
            });
    }

    for (std::thread &thread : threads)
    {
        thread.join();
    }

    for (size_t t = 0; t < countThreads; ++t)
    {
        EXPECT_EQ(results[t], 1) << "thread " << t;
    }
}

// ---------------------------------------------------------------------------
// Invalid input
// ---------------------------------------------------------------------------

#ifndef _WIN32
// On Windows, the Win32 conversion APIs replace invalid input with U+FFFD instead of failing,
// so the failure behavior below is specific to the iconv implementation.

TEST(UtfInvalidInputTest, MalformedUtf8ReturnsEmptyString)
{
    const std::string_view invalid[] = {
        "\x80",                 // lone continuation byte
        "\xFF",                 // byte that never appears in UTF-8
        "\xC0\x80",             // overlong encoding of U+0000
        "\xE0\x80\x80",         // overlong encoding of U+0000 (3 bytes)
        "\xED\xA0\x80",         // encoded surrogate U+D800
        "\xF8\x80\x80\x80\x80", // 5-byte sequence, not valid in UTF-8
        "\xE2\x82",             // truncated 3-byte sequence
        "\xF0\x9F\x98",         // truncated 4-byte sequence
        "abc\xFF"
        "def", // invalid byte in the middle of valid ASCII
    };

    for (size_t i = 0; i < std::size(invalid); ++i)
    {
        EXPECT_TRUE(dncdbg::ToUtf16(invalid[i]).empty()) << "case " << i;
    }
}

TEST(UtfInvalidInputTest, UnpairedSurrogatesReturnEmptyString)
{
    const WSTRING invalid[] = {
        ToWSTRING(u"\xD83D"), // high surrogate at the end
        ToWSTRING(u"\xDE00"), // low surrogate without a high surrogate
        ToWSTRING(u"a\xD83D"
                  u"b"),            // high surrogate followed by a non-surrogate
        ToWSTRING(u"\xDE00\xD83D"), // reversed pair
        ToWSTRING(u"\xD800\xD800"), // two high surrogates
    };

    for (size_t i = 0; i < std::size(invalid); ++i)
    {
        EXPECT_TRUE(dncdbg::ToUtf8(invalid[i].c_str()).empty()) << "case " << i;
    }
}

TEST(UtfInvalidInputTest, ConversionSucceedsAfterFailure)
{
    // A failed conversion must not leave the cached per-thread descriptor in a broken state.
    EXPECT_TRUE(dncdbg::ToUtf16("\xE2\x82").empty());
    EXPECT_EQ(dncdbg::ToUtf16("ok"), W("ok"));

    EXPECT_TRUE(dncdbg::ToUtf8(ToWSTRING(u"\xD83D").c_str()).empty());
    EXPECT_EQ(dncdbg::ToUtf8(W("ok")), "ok");
}

#endif // _WIN32

} // unnamed namespace
