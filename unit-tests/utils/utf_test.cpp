// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The tests cover UTF-8 and UTF-16 conversion behavior that must be the same on every platform, so this file
// is built and run on Windows, macOS and Linux. Invalid input is handled by the platform API: the
// iconv-based conversion on Unix fails, while the Win32 conversion APIs on Windows replace invalid
// input with U+FFFD, so those tests are guarded with #ifndef _WIN32.

#include "utils/utf.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <thread>
#include <vector>

namespace
{

using DNCDbg::WSTRING;
using DNCDbg::WSTRING_VIEW;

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
// so the expected values do not depend on DNCDbg::ToUtf8 / DNCDbg::ToUtf16.

// UTF-8 encodes a code point in one to four bytes: the lead byte keeps the highest bits of the
// code point, and every following byte keeps 6 payload bits:
//   0xxxxxxx
//   110xxxxx 10xxxxxx
//   1110xxxx 10xxxxxx 10xxxxxx
//   11110xxx 10xxxxxx 10xxxxxx 10xxxxxx
constexpr char32_t maxOneByteCodePoint = 0x7F;
constexpr char32_t maxTwoByteCodePoint = 0x7FF;
constexpr char32_t maxBmpCodePoint = 0xFFFF; // last code point of the Basic Multilingual Plane
constexpr char32_t utf8PayloadMask = 0x3F;
constexpr char32_t utf8ContinuationFlag = 0x80;
constexpr char32_t utf8TwoByteLead = 0xC0;
constexpr char32_t utf8ThreeByteLead = 0xE0;
constexpr char32_t utf8FourByteLead = 0xF0;
constexpr size_t utf8PayloadBits = 6;

// Returns the continuation byte for the lowest 6 payload bits of `codePoint`.
char Utf8ContinuationByte(char32_t codePoint)
{
    return static_cast<char>(utf8ContinuationFlag | (codePoint & utf8PayloadMask));
}

void AppendUtf8(std::string &out, char32_t codePoint)
{
    if (codePoint <= maxOneByteCodePoint)
    {
        out.push_back(static_cast<char>(codePoint));
    }
    else if (codePoint <= maxTwoByteCodePoint)
    {
        out.push_back(static_cast<char>(utf8TwoByteLead | (codePoint >> utf8PayloadBits)));
        out.push_back(Utf8ContinuationByte(codePoint));
    }
    else if (codePoint <= maxBmpCodePoint)
    {
        out.push_back(static_cast<char>(utf8ThreeByteLead | (codePoint >> (2 * utf8PayloadBits))));
        out.push_back(Utf8ContinuationByte(codePoint >> utf8PayloadBits));
        out.push_back(Utf8ContinuationByte(codePoint));
    }
    else
    {
        out.push_back(static_cast<char>(utf8FourByteLead | (codePoint >> (3 * utf8PayloadBits))));
        out.push_back(Utf8ContinuationByte(codePoint >> (2 * utf8PayloadBits)));
        out.push_back(Utf8ContinuationByte(codePoint >> utf8PayloadBits));
        out.push_back(Utf8ContinuationByte(codePoint));
    }
}

// UTF-16 encodes a supplementary code point as a surrogate pair: the code point value with the
// supplementary base subtracted is split into two 10-bit payloads, which are added to the high
// and low surrogate bases.
constexpr char32_t supplementaryBase = 0x10000;
constexpr char32_t highSurrogateBase = 0xD800;
constexpr char32_t lowSurrogateBase = 0xDC00;
constexpr char32_t surrogatePayloadMask = 0x3FF;
constexpr size_t surrogatePayloadBits = 10;

void AppendUtf16(std::u16string &out, char32_t codePoint)
{
    if (codePoint <= maxBmpCodePoint)
    {
        out.push_back(static_cast<char16_t>(codePoint));
    }
    else
    {
        codePoint -= supplementaryBase;
        out.push_back(static_cast<char16_t>(highSurrogateBase + (codePoint >> surrogatePayloadBits)));
        out.push_back(static_cast<char16_t>(lowSurrogateBase + (codePoint & surrogatePayloadMask)));
    }
}

// U+0416 CYRILLIC CAPITAL LETTER ZHE: one UTF-16 code unit, two bytes in UTF-8.
constexpr char32_t cyrillicZhe = 0x0416;

struct Sample
{
    std::string utf8;
    std::u16string utf16;
};

// Builds text that mixes 1-, 2-, 3- and 4-byte UTF-8 sequences (and surrogate pairs in UTF-16).
Sample BuildMixedSample(size_t repeats)
{
    constexpr std::array<char32_t, 5> codePoints{U'a', cyrillicZhe, 0x4E2D, 0x1F600, 0x10FFFF};

    Sample sample;
    for (size_t i = 0; i < repeats; ++i)
    {
        for (const char32_t codePoint : codePoints)
        {
            AppendUtf8(sample.utf8, codePoint);
            AppendUtf16(sample.utf16, codePoint);
        }
    }
    return sample;
}

struct CodePointCase
{
    char32_t codePoint;
    std::string_view utf8;
};

// The values cover the UTF-8 length boundaries and the edges of the surrogate range.
// U+0000 is not listed, because ToUtf8() stops at a null code unit of its input.
constexpr std::array<CodePointCase, 15> codePointCases{{
    {0x0001, "\x01"},
    {0x007F, "\x7F"},
    {0x0080, "\xC2\x80"},
    {0x07FF, "\xDF\xBF"},
    {0x0800, "\xE0\xA0\x80"},
    {0x0FFF, "\xE0\xBF\xBF"},
    {0x1000, "\xE1\x80\x80"},
    {0xD7FF, "\xED\x9F\xBF"},
    {0xE000, "\xEE\x80\x80"},
    {0xFEFF, "\xEF\xBB\xBF"}, // U+FEFF byte order mark
    {0xFFFD, "\xEF\xBF\xBD"},
    {0xFFFF, "\xEF\xBF\xBF"},
    {0x10000, "\xF0\x90\x80\x80"},
    {0x1F600, "\xF0\x9F\x98\x80"},
    {0x10FFFF, "\xF4\x8F\xBF\xBF"},
}};

// ---------------------------------------------------------------------------
// ToUtf8
// ---------------------------------------------------------------------------

TEST(ToUtf8Test, NullptrReturnsEmptyString)
{
    EXPECT_TRUE(DNCDbg::ToUtf8(nullptr).empty());
}

TEST(ToUtf8Test, EmptyStringReturnsEmptyString)
{
    EXPECT_TRUE(DNCDbg::ToUtf8(W("")).empty());
}

TEST(ToUtf8Test, AsciiIsConverted)
{
    EXPECT_EQ(DNCDbg::ToUtf8(W("Hello, World! 0123 ~")), "Hello, World! 0123 ~");
}

TEST(ToUtf8Test, ConversionStopsAtFirstNull)
{
    // The input is null-terminated, so the embedded U+0000 ends the string.
    const WSTRING input = ToWSTRING(std::u16string_view{u"a\0b", 3});
    EXPECT_EQ(DNCDbg::ToUtf8(input.c_str()), "a");
}

TEST(ToUtf8Test, CodePointBoundariesAreEncoded)
{
    for (const CodePointCase &testCase : codePointCases)
    {
        std::u16string units;
        AppendUtf16(units, testCase.codePoint);
        const WSTRING input = ToWSTRING(units);

        EXPECT_EQ(DNCDbg::ToUtf8(input.c_str()), std::string(testCase.utf8))
            << "code point " << static_cast<uint32_t>(testCase.codePoint);
    }
}

TEST(ToUtf8Test, SurrogatePairIsDecodedToSupplementaryCodePoint)
{
    EXPECT_EQ(DNCDbg::ToUtf8(ToWSTRING(u"\xD800\xDC00").c_str()), "\xF0\x90\x80\x80"); // U+10000
    EXPECT_EQ(DNCDbg::ToUtf8(ToWSTRING(u"\xD83D\xDE00").c_str()), "\xF0\x9F\x98\x80"); // U+1F600
    EXPECT_EQ(DNCDbg::ToUtf8(ToWSTRING(u"\xDBFF\xDFFF").c_str()), "\xF4\x8F\xBF\xBF"); // U+10FFFF
}

TEST(ToUtf8Test, MixedScriptsAreConverted)
{
    EXPECT_EQ(DNCDbg::ToUtf8(W("привет")), "привет");
    EXPECT_EQ(DNCDbg::ToUtf8(W("αβγ")), "αβγ");
    EXPECT_EQ(DNCDbg::ToUtf8(W("日本語")), "日本語");
    EXPECT_EQ(DNCDbg::ToUtf8(W("a\u00E9\u20AC")), "a\xC3\xA9\xE2\x82\xAC");
}

// ---------------------------------------------------------------------------
// AssignUtf8Name
// ---------------------------------------------------------------------------

TEST(AssignUtf8NameTest, AsciiNameIsWrittenIntoExistingStorage)
{
    // The ASCII name is narrowed into the storage the output string already has.
    constexpr size_t initialSize = 32;
    std::string name(initialSize, 'x');
    const size_t capacity = name.capacity();
    const char *const pStorage = name.data();

    DNCDbg::AssignUtf8Name(WSTRING_VIEW(W("Main")), name);

    EXPECT_EQ(name, "Main");
    EXPECT_EQ(name.data(), pStorage);
    EXPECT_EQ(name.capacity(), capacity);
}

TEST(AssignUtf8NameTest, EmptyNameClearsExistingContent)
{
    std::string name = "stale";

    DNCDbg::AssignUtf8Name(WSTRING_VIEW(W("")), name);
    EXPECT_TRUE(name.empty());

    name = "stale";
    DNCDbg::AssignUtf8Name(WSTRING_VIEW{}, name);
    EXPECT_TRUE(name.empty());
}

TEST(AssignUtf8NameTest, NonAsciiNameIsConverted)
{
    std::string name;

    DNCDbg::AssignUtf8Name(WSTRING_VIEW(W("привет")), name);
    EXPECT_EQ(name, "привет");

    // The previous, already converted content is replaced as a whole.
    DNCDbg::AssignUtf8Name(WSTRING_VIEW(W("日本語")), name);
    EXPECT_EQ(name, "日本語");

    // Switching back to ASCII replaces the longer converted content.
    DNCDbg::AssignUtf8Name(WSTRING_VIEW(W("Main")), name);
    EXPECT_EQ(name, "Main");
}

TEST(AssignUtf8NameTest, AsciiPrefixIsReplacedByConvertedName)
{
    // The ASCII characters before the non-ASCII code unit have already been narrowed when the
    // conversion starts, so the whole name must be replaced by the converted text.
    std::string name;

    DNCDbg::AssignUtf8Name(WSTRING_VIEW(W("abc\u0416")), name);

    EXPECT_EQ(name, "abc\xD0\x96"); // abcЖ
}

TEST(AssignUtf8NameTest, AsciiBoundaryCodeUnits)
{
    // U+007F stays on the ASCII path, U+0080 is converted.
    std::string name;

    DNCDbg::AssignUtf8Name(ToWSTRING(u"\u007F"), name);
    EXPECT_EQ(name, "\x7F");

    DNCDbg::AssignUtf8Name(ToWSTRING(u"\u0080"), name);
    EXPECT_EQ(name, "\xC2\x80");
}

TEST(AssignUtf8NameTest, SurrogatePairIsConverted)
{
    const WSTRING input = ToWSTRING(u"\xD83D\xDE00");
    std::string name;

    DNCDbg::AssignUtf8Name(input, name);

    EXPECT_EQ(name, "\xF0\x9F\x98\x80"); // U+1F600
}

TEST(AssignUtf8NameTest, EmbeddedNullIsPreserved)
{
    // The length comes from the string_view, so a NUL code unit is not a terminator.
    const WSTRING input = ToWSTRING(std::u16string_view{u"a\0b", 3});
    std::string name;

    DNCDbg::AssignUtf8Name(input, name);

    EXPECT_EQ(name, std::string("a\0b", 3));
}

TEST(AssignUtf8NameTest, ViewIsLimitedToItsLength)
{
    std::string name;

    // The view ends after the second character, so the rest of the string is not used.
    DNCDbg::AssignUtf8Name(WSTRING_VIEW(W("привет")).substr(0, 2), name);
    EXPECT_EQ(name, "пр");

    // The view is built from a pointer and a length, and the string literal itself is longer.
    constexpr size_t prefixLength = 5;
    DNCDbg::AssignUtf8Name(WSTRING_VIEW(W("hello world"), prefixLength), name);
    EXPECT_EQ(name, "hello");
}

// ---------------------------------------------------------------------------
// ToUtf16
// ---------------------------------------------------------------------------

TEST(ToUtf16Test, EmptyStringReturnsEmptyString)
{
    EXPECT_TRUE(DNCDbg::ToUtf16("").empty());
}

TEST(ToUtf16Test, DefaultConstructedViewReturnsEmptyString)
{
    // The view has no data at all, so the conversion must not read through the null data pointer.
    const std::string_view empty;
    EXPECT_TRUE(DNCDbg::ToUtf16(empty).empty());
}

TEST(ToUtf16Test, EmptyViewWithValidDataReturnsEmptyString)
{
    // The length of the view is zero, even though the data pointer is valid.
    EXPECT_TRUE(DNCDbg::ToUtf16(std::string_view{"abc", 0}).empty());
}

TEST(ToUtf16Test, AsciiIsConverted)
{
    EXPECT_EQ(DNCDbg::ToUtf16("Hello, World! 0123 ~"), W("Hello, World! 0123 ~"));
}

TEST(ToUtf16Test, CodePointBoundariesAreEncoded)
{
    for (const CodePointCase &testCase : codePointCases)
    {
        std::u16string units;
        AppendUtf16(units, testCase.codePoint);

        EXPECT_EQ(DNCDbg::ToUtf16(testCase.utf8), ToWSTRING(units))
            << "code point " << static_cast<uint32_t>(testCase.codePoint);
    }
}

TEST(ToUtf16Test, SupplementaryCodePointIsEncodedAsSurrogatePair)
{
    EXPECT_EQ(DNCDbg::ToUtf16("\xF0\x90\x80\x80"), ToWSTRING(u"\xD800\xDC00")); // U+10000
    EXPECT_EQ(DNCDbg::ToUtf16("\xF0\x9F\x98\x80"), ToWSTRING(u"\xD83D\xDE00")); // U+1F600
    EXPECT_EQ(DNCDbg::ToUtf16("\xF4\x8F\xBF\xBF"), ToWSTRING(u"\xDBFF\xDFFF")); // U+10FFFF
}

TEST(ToUtf16Test, MixedScriptsAreConverted)
{
    EXPECT_EQ(DNCDbg::ToUtf16("привет"), W("привет"));
    EXPECT_EQ(DNCDbg::ToUtf16("αβγ"), W("αβγ"));
    EXPECT_EQ(DNCDbg::ToUtf16("日本語"), W("日本語"));
    EXPECT_EQ(DNCDbg::ToUtf16("a\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80"), ToWSTRING(u"a\u00E9\u20AC\xD83D\xDE00"));
}

TEST(ToUtf16Test, EmbeddedNullIsPreserved)
{
    // The length comes from the string_view, so a NUL byte is not a terminator.
    const std::string_view input{"a\0b", 3};
    EXPECT_EQ(DNCDbg::ToUtf16(input), ToWSTRING(std::u16string_view{u"a\0b", 3}));
}

TEST(ToUtf16Test, ByteOrderMarkIsPreserved)
{
    EXPECT_EQ(DNCDbg::ToUtf16("\xEF\xBB\xBF"), W("\uFEFF"));
}

TEST(ToUtf16Test, ViewIsLimitedToItsLength)
{
    // Only the first 4 bytes ("пр") are part of the view, so the rest is not converted.
    const std::string_view full = "привет";
    EXPECT_EQ(DNCDbg::ToUtf16(full.substr(0, 4)), W("пр"));
    EXPECT_EQ(DNCDbg::ToUtf16(std::string_view{"hello world"}.substr(0, 5)), W("hello"));
}

// ---------------------------------------------------------------------------
// Round trips and large inputs
// ---------------------------------------------------------------------------

TEST(UtfRoundTripTest, AllUnicodeScalarValuesRoundTrip)
{
    // U+0000 is excluded because ToUtf8() treats its input as null-terminated.
    // Surrogates are not scalar values and are excluded as well.
    constexpr char32_t firstSurrogate = 0xD800;
    constexpr char32_t lastSurrogate = 0xDFFF;
    constexpr char32_t lastCodePoint = 0x10FFFF;

    std::string utf8;
    std::u16string utf16;
    for (char32_t codePoint = 1; codePoint <= lastCodePoint; ++codePoint)
    {
        if (codePoint >= firstSurrogate && codePoint <= lastSurrogate)
        {
            continue;
        }
        AppendUtf8(utf8, codePoint);
        AppendUtf16(utf16, codePoint);
    }

    const WSTRING expectedUtf16 = ToWSTRING(utf16);
    // EXPECT_TRUE is used instead of EXPECT_EQ to avoid printing megabytes on failure.
    EXPECT_TRUE(DNCDbg::ToUtf16(utf8) == expectedUtf16);
    EXPECT_TRUE(DNCDbg::ToUtf8(expectedUtf16.c_str()) == utf8);
}

TEST(UtfRoundTripTest, LargeAsciiInputIsConverted)
{
    constexpr size_t inputLength = 1000000;
    const std::string input(inputLength, 'x');

    const WSTRING utf16 = DNCDbg::ToUtf16(input);
    ASSERT_EQ(utf16.size(), input.size());
    EXPECT_TRUE(utf16 == WSTRING(inputLength, static_cast<WSTRING::value_type>('x')));
    EXPECT_TRUE(DNCDbg::ToUtf8(utf16.c_str()) == input);
}

TEST(UtfRoundTripTest, LargeMixedInputIsConverted)
{
    constexpr size_t repeatCount = 20000;
    const Sample sample = BuildMixedSample(repeatCount);
    const WSTRING utf16 = ToWSTRING(sample.utf16);

    EXPECT_TRUE(DNCDbg::ToUtf16(sample.utf8) == utf16);
    EXPECT_TRUE(DNCDbg::ToUtf8(utf16.c_str()) == sample.utf8);
}

TEST(UtfRoundTripTest, LargeCyrillicInputIsConverted)
{
    // Each code unit gives 2 bytes of UTF-8, so the first output buffer (one byte per unit) is too small.
    constexpr size_t inputLength = 100000;
    const std::u16string units(inputLength, static_cast<char16_t>(cyrillicZhe));
    std::string expected;
    expected.reserve(inputLength * 2);
    for (size_t i = 0; i < inputLength; ++i)
    {
        AppendUtf8(expected, cyrillicZhe);
    }

    const WSTRING input = ToWSTRING(units);
    EXPECT_TRUE(DNCDbg::ToUtf8(input.c_str()) == expected);
    EXPECT_TRUE(DNCDbg::ToUtf16(expected) == input);
}

TEST(UtfRoundTripTest, ConcurrentConversionsAreThreadSafe)
{
    // The conversion keeps its state per thread, so concurrent calls must not interfere with each other.
    constexpr size_t threadCount = 8;
    static constexpr size_t iterations = 200; // `static constexpr`, workaround for MSVC error C3493

    std::array<bool, threadCount> results{};
    std::vector<std::thread> threads;
    threads.reserve(threadCount);

    for (size_t t = 0; t < threadCount; ++t)
    {
        threads.emplace_back([t, &results]()
        {
            bool ok = true;
            for (size_t i = 0; i < iterations && ok; ++i)
            {
                const Sample sample = BuildMixedSample(t + 1);
                const WSTRING utf16 = ToWSTRING(sample.utf16);
                ok = DNCDbg::ToUtf16(sample.utf8) == utf16 && DNCDbg::ToUtf8(utf16.c_str()) == sample.utf8;
            }
            results.at(t) = ok;
        });
    }

    for (std::thread &thread : threads)
    {
        thread.join();
    }

    for (size_t t = 0; t < threadCount; ++t)
    {
        EXPECT_TRUE(results.at(t)) << "thread " << t;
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
    constexpr std::array<std::string_view, 11> invalid{
        "\x80",                 // lone continuation byte
        "\xFF",                 // byte that never appears in UTF-8
        "\xC2",                 // truncated 2-byte sequence
        "\xC0\x80",             // overlong 2-byte encoding of U+0000
        "\xE0\x80\x80",         // overlong 3-byte encoding of U+0000
        "\xED\xA0\x80",         // encoded surrogate U+D800
        "\xF4\x90\x80\x80",     // encoded U+110000, above the last code point
        "\xF8\x80\x80\x80\x80", // 5-byte sequence, not valid in UTF-8
        "\xE2\x82",             // truncated 3-byte sequence
        "\xF0\x9F\x98",         // truncated 4-byte sequence
        "abc\xFFxyz",           // invalid byte in the middle of valid ASCII
    };

    for (size_t i = 0; i < invalid.size(); ++i)
    {
        EXPECT_TRUE(DNCDbg::ToUtf16(invalid.at(i)).empty()) << "case " << i;
    }
}

TEST(UtfInvalidInputTest, UnpairedSurrogatesReturnEmptyString)
{
    const std::array<WSTRING, 6> invalid{
        ToWSTRING(u"\xD83D"),       // high surrogate at the end
        ToWSTRING(u"\xDE00"),       // low surrogate without a high surrogate
        ToWSTRING(u"a\xD83Dz"),     // high surrogate followed by a non-surrogate
        ToWSTRING(u"\xDE00\xD83D"), // reversed pair
        ToWSTRING(u"\xD800\xD800"), // two high surrogates
        ToWSTRING(u"\xDC00\xDC00"), // two low surrogates
    };

    for (size_t i = 0; i < invalid.size(); ++i)
    {
        EXPECT_TRUE(DNCDbg::ToUtf8(invalid.at(i).c_str()).empty()) << "case " << i;
    }
}

TEST(UtfInvalidInputTest, ConversionSucceedsAfterFailure)
{
    // A failed conversion must not leave the cached per-thread descriptor in a broken state.
    EXPECT_TRUE(DNCDbg::ToUtf16("\xE2\x82").empty());
    EXPECT_EQ(DNCDbg::ToUtf16("ok"), W("ok"));

    EXPECT_TRUE(DNCDbg::ToUtf8(ToWSTRING(u"\xD83D").c_str()).empty());
    EXPECT_EQ(DNCDbg::ToUtf8(W("ok")), "ok");

    // The same check, but the failure is reached after the output buffer has already grown.
    constexpr size_t cyrillicCount = 1000;
    constexpr char16_t loneHighSurrogate = 0xD83D;
    std::u16string invalidUnits(cyrillicCount, static_cast<char16_t>(cyrillicZhe));
    invalidUnits.push_back(loneHighSurrogate);
    const WSTRING invalidInput = ToWSTRING(invalidUnits);
    EXPECT_TRUE(DNCDbg::ToUtf8(invalidInput.c_str()).empty());
    EXPECT_EQ(DNCDbg::ToUtf8(W("ok")), "ok");
}

#endif // _WIN32

} // unnamed namespace
