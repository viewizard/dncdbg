// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The tests cover UTF-8 uppercasing, which is used for case-insensitive source path comparison.
// The implementations are platform-specific: Windows uses MultiByteToWideChar() and LCMapStringEx(),
// macOS uses CoreFoundation string APIs, and Unix uses the LC_CTYPE locale conversion functions.
// The case mapping described in the tests is the simple (one code point to one code point) mapping
// used by Windows and Unix, while macOS applies the full mapping, so the tests that depend on the
// mapping type are marked as platform-dependent.

#include "utils/utftoupper.h"
#include <array>
#include <cstddef>
#include <gtest/gtest.h>

#if defined(FEATURE_PAL) && !defined(__APPLE__)
#include <clocale>
#endif

namespace
{

// The Unix implementation converts characters using the LC_CTYPE locale. The "C" locale, which is
// the only locale guaranteed to exist, has an ASCII-only character set, so the tests switch to a UTF-8
// locale and restore the previous one afterwards.
class ToUppercaseTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
#if defined(FEATURE_PAL) && !defined(__APPLE__)
        const char *pLocale = std::setlocale(LC_CTYPE, nullptr);
        m_previousLocale = pLocale != nullptr ? pLocale : "C";
        if (std::setlocale(LC_CTYPE, "C.UTF-8") == nullptr)
        {
            GTEST_SKIP() << "C.UTF-8 locale is not available";
        }
#endif
    }

    void TearDown() override
    {
#if defined(FEATURE_PAL) && !defined(__APPLE__)
        static_cast<void>(std::setlocale(LC_CTYPE, m_previousLocale.c_str()));
#endif
    }

#if defined(FEATURE_PAL) && !defined(__APPLE__)
  private:

    std::string m_previousLocale;
#endif
};

// Builds a string that contains `chunk` repeated `count` times.
[[nodiscard]] std::string RepeatChunk(std::string_view chunk, size_t count)
{
    std::string result;
    result.reserve(count * chunk.size());
    for (size_t i = 0; i < count; ++i)
    {
        result += chunk;
    }
    return result;
}

TEST_F(ToUppercaseTest, EmptyInputReturnsEmptyString)
{
    EXPECT_EQ(DNCDbg::ToUppercase(""), std::string{});
}

TEST_F(ToUppercaseTest, DefaultConstructedViewReturnsEmptyString)
{
    // The view has no data at all, so the conversion must not read through the null data pointer.
    const std::string_view empty;
    EXPECT_TRUE(DNCDbg::ToUppercase(empty).empty());
}

TEST_F(ToUppercaseTest, ViewIsLimitedToItsLength)
{
    // Only the first five characters are part of the view, so the rest is not converted.
    constexpr size_t prefixLength = 5;
    const std::string full = "hello world";
    EXPECT_EQ(DNCDbg::ToUppercase(std::string_view(full).substr(0, prefixLength)), "HELLO");

    // The view is built from a pointer and a length, and the literal itself is longer.
    EXPECT_EQ(DNCDbg::ToUppercase(std::string_view("hello world", prefixLength)), "HELLO");
}

TEST_F(ToUppercaseTest, AsciiLettersAreUppercased)
{
    EXPECT_EQ(DNCDbg::ToUppercase("hello"), "HELLO");
    EXPECT_EQ(DNCDbg::ToUppercase("abcdefghijklmnopqrstuvwxyz"), "ABCDEFGHIJKLMNOPQRSTUVWXYZ");
    EXPECT_EQ(DNCDbg::ToUppercase("src/main.cs"), "SRC/MAIN.CS");
    EXPECT_EQ(DNCDbg::ToUppercase("MiXeD CaSe"), "MIXED CASE");
}

TEST_F(ToUppercaseTest, AsciiNonLettersAreUnchanged)
{
    EXPECT_EQ(DNCDbg::ToUppercase("0123456789"), "0123456789");
    EXPECT_EQ(DNCDbg::ToUppercase("!@#$%^&*()_+-=[]{};':\",.<>?/\\|`~"), "!@#$%^&*()_+-=[]{};':\",.<>?/\\|`~");
    EXPECT_EQ(DNCDbg::ToUppercase(" \t\n"), " \t\n");
    // U+007F (DEL) is still an ASCII character, while U+0080 is the first code point that needs
    // multibyte conversion.
    EXPECT_EQ(DNCDbg::ToUppercase("abc\x7F"), "ABC\x7F");
}

TEST_F(ToUppercaseTest, AlreadyUppercaseInputIsUnchanged)
{
    EXPECT_EQ(DNCDbg::ToUppercase("ABC"), "ABC");
    EXPECT_EQ(DNCDbg::ToUppercase("ПРИВЕТ"), "ПРИВЕТ");
    EXPECT_EQ(DNCDbg::ToUppercase("ΑΒΓ"), "ΑΒΓ");
}

TEST_F(ToUppercaseTest, CyrillicLettersAreUppercased)
{
    EXPECT_EQ(DNCDbg::ToUppercase("привет"), "ПРИВЕТ");
    EXPECT_EQ(DNCDbg::ToUppercase("файл_data.cs"), "ФАЙЛ_DATA.CS");
}

TEST_F(ToUppercaseTest, GreekLettersAreUppercased)
{
    EXPECT_EQ(DNCDbg::ToUppercase("αβγ"), "ΑΒΓ");
}

TEST_F(ToUppercaseTest, LatinExtendedLettersAreUppercased)
{
    EXPECT_EQ(DNCDbg::ToUppercase("café"), "CAFÉ");
    EXPECT_EQ(DNCDbg::ToUppercase("àéîõü"), "ÀÉÎÕÜ");
}

TEST_F(ToUppercaseTest, CharactersWithoutUppercaseAreUnchanged)
{
    // CJK characters and punctuation have no uppercase form.
    EXPECT_EQ(DNCDbg::ToUppercase("日本語"), "日本語");
    EXPECT_EQ(DNCDbg::ToUppercase("«»—…"), "«»—…");
}

TEST_F(ToUppercaseTest, SharpSLetterIsPlatformDependent)
{
    // "ß" has no uppercase form in the simple (one code point to one code point) case mapping, so
    // the Unix and Windows implementations usually leave it as "ß"; newer Windows versions and
    // Alpine Linux may map it to "ẞ" (U+1E9E). The macOS implementation uses the full case mapping
    // (CFStringUppercase), which turns "ß" into "SS".
#if defined(__APPLE__)
    EXPECT_EQ(DNCDbg::ToUppercase("grüße"), "GRÜSSE");
#else
    const std::string result = DNCDbg::ToUppercase("grüße");
    EXPECT_TRUE(result == "GRÜßE" || result == "GRÜẞE") << "actual: " << result;
#endif
}

TEST_F(ToUppercaseTest, MixedAsciiAndNonAsciiAreUppercased)
{
    EXPECT_EQ(DNCDbg::ToUppercase("Hello, привет, World"), "HELLO, ПРИВЕТ, WORLD");
}

TEST_F(ToUppercaseTest, NonAsciiAfterAsciiPrefixIsUppercased)
{
    // The Unix implementation converts the ASCII prefix separately from the multibyte part, and the
    // ASCII characters that follow the multibyte part must be uppercased as well.
    EXPECT_EQ(DNCDbg::ToUppercase("/home/user/проект/src"), "/HOME/USER/ПРОЕКТ/SRC");
    EXPECT_EQ(DNCDbg::ToUppercase("C:\\Users\\Пользователь\\src\\Program.cs"),
              "C:\\USERS\\ПОЛЬЗОВАТЕЛЬ\\SRC\\PROGRAM.CS");
    EXPECT_EQ(DNCDbg::ToUppercase("привет hello"), "ПРИВЕТ HELLO");
}

TEST_F(ToUppercaseTest, EmbeddedNullIsPreserved)
{
    // The length comes from the string_view, so a NUL byte is not a terminator.
    const std::string_view asciiInput{"a\0b", 3};
    EXPECT_EQ(DNCDbg::ToUppercase(asciiInput), std::string("A\0B", 3));

    // "привет" takes 12 bytes in UTF-8 and "мир" takes 6 bytes, plus the NUL byte.
    constexpr size_t mixedLength = 19;
    const std::string_view mixedInput{"привет\0мир", mixedLength};
    EXPECT_EQ(DNCDbg::ToUppercase(mixedInput), std::string("ПРИВЕТ\0МИР", mixedLength));
}

TEST_F(ToUppercaseTest, InvalidUtf8IsReturnedUnchanged)
{
    // The whole input is returned unchanged on conversion failure; no partially uppercased
    // result is produced.
    constexpr std::array<std::string_view, 12> invalidInputs{
        "\x80",                 // lone continuation byte
        "\xFF",                 // byte that never appears in UTF-8
        "\xD0",                 // truncated 2-byte sequence
        "\xC0\xAF",             // overlong 2-byte encoding of '/'
        "\xE0\x80\x80",         // overlong 3-byte encoding of U+0000
        "\xED\xA0\x80",         // encoded surrogate U+D800
        "\xF4\x90\x80\x80",     // encoded U+110000, above the last code point
        "\xF8\x80\x80\x80\x80", // 5-byte sequence, not valid in UTF-8
        "\xE2\x82",             // truncated 3-byte sequence
        "\xF0\x9F\x98",         // truncated 4-byte sequence
        "abc\xFF xyz",          // invalid byte in the middle of valid ASCII
        "привет\xFF",           // invalid byte after valid non-ASCII text
    };

    for (size_t i = 0; i < invalidInputs.size(); ++i)
    {
        const std::string_view input = invalidInputs.at(i);
        EXPECT_EQ(DNCDbg::ToUppercase(input), std::string(input)) << "case " << i;
    }
}

TEST_F(ToUppercaseTest, UppercasingIsIdempotent)
{
    // Source paths are compared after both sides are uppercased, so uppercasing an already
    // uppercased string must not change it.
    const std::string upper = DNCDbg::ToUppercase("Привет, αβγ, world!");
    EXPECT_EQ(upper, "ПРИВЕТ, ΑΒΓ, WORLD!");
    EXPECT_EQ(DNCDbg::ToUppercase(upper), upper);
}

TEST_F(ToUppercaseTest, LongAsciiInputIsConverted)
{
    // Pure ASCII input takes the fast path of every implementation.
    constexpr size_t repeatCount = 1000;
    const std::string input = RepeatChunk("src/Main.cs;", repeatCount);
    EXPECT_EQ(DNCDbg::ToUppercase(input), RepeatChunk("SRC/MAIN.CS;", repeatCount));
}

TEST_F(ToUppercaseTest, LongMixedInputIsConverted)
{
    // The input alternates ASCII and multibyte text, so both paths are exercised across the whole input.
    constexpr size_t repeatCount = 1000;
    const std::string input = RepeatChunk("привет, hello ", repeatCount);
    EXPECT_EQ(DNCDbg::ToUppercase(input), RepeatChunk("ПРИВЕТ, HELLO ", repeatCount));
}

} // unnamed namespace
