// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "utils/utftoupper.h"
#include <gtest/gtest.h>
#include <string>
#include <string_view>

#if defined(FEATURE_PAL) && !defined(__APPLE__)
#include <clocale>
#endif

namespace
{

class ToUppercaseTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
#if defined(FEATURE_PAL) && !defined(__APPLE__)
        // The Unix implementation converts characters using LC_CTYPE, which is
        // ASCII-only in the "C" locale. Switch to a UTF-8 locale for the tests
        // and restore the previous one afterwards.
        const char *current = std::setlocale(LC_CTYPE, nullptr);
        previousLocale = current != nullptr ? current : "C";
        if (std::setlocale(LC_CTYPE, "C.UTF-8") == nullptr)
        {
            GTEST_SKIP() << "C.UTF-8 locale is not available";
        }
#endif
    }

    void TearDown() override
    {
#if defined(FEATURE_PAL) && !defined(__APPLE__)
        std::setlocale(LC_CTYPE, previousLocale.c_str());
#endif
    }

#if defined(FEATURE_PAL) && !defined(__APPLE__)
  private:

    std::string previousLocale;
#endif
};

TEST_F(ToUppercaseTest, EmptyInputReturnsEmptyString)
{
    EXPECT_EQ(dncdbg::ToUppercase(""), std::string{});
    EXPECT_EQ(dncdbg::ToUppercase(std::string_view{}), std::string{});
}

TEST_F(ToUppercaseTest, AsciiLettersAreUppercased)
{
    EXPECT_EQ(dncdbg::ToUppercase("hello"), "HELLO");
    EXPECT_EQ(dncdbg::ToUppercase("src/main.cs"), "SRC/MAIN.CS");
    EXPECT_EQ(dncdbg::ToUppercase("MiXeD CaSe"), "MIXED CASE");
}

TEST_F(ToUppercaseTest, AsciiNonLettersAreUnchanged)
{
    EXPECT_EQ(dncdbg::ToUppercase("0123456789"), "0123456789");
    EXPECT_EQ(dncdbg::ToUppercase("!@#$%^&*()_+-=[]{};':\",.<>?/\\|`~"), "!@#$%^&*()_+-=[]{};':\",.<>?/\\|`~");
    EXPECT_EQ(dncdbg::ToUppercase("ABC"), "ABC");
    EXPECT_EQ(dncdbg::ToUppercase(" \t\n"), " \t\n");
}

TEST_F(ToUppercaseTest, CyrillicLettersAreUppercased)
{
    EXPECT_EQ(dncdbg::ToUppercase("привет"), "ПРИВЕТ");
}

TEST_F(ToUppercaseTest, GreekLettersAreUppercased)
{
    EXPECT_EQ(dncdbg::ToUppercase("αβγ"), "ΑΒΓ");
}

TEST_F(ToUppercaseTest, LatinExtendedLettersAreUppercased)
{
    EXPECT_EQ(dncdbg::ToUppercase("café"), "CAFÉ");
}

TEST_F(ToUppercaseTest, SharpSLetterIsPlatformDependent)
{
    // "ß" has no single-character uppercase form in the simple case mapping
    // used by the Unix and Windows implementations, so it stays "ß" there.
    // The macOS implementation uses the full case mapping (CFStringUppercase),
    // which turns "ß" into "SS".
#if defined(__APPLE__)
    EXPECT_EQ(dncdbg::ToUppercase("grüße"), "GRÜSSE");
#elif defined(_WIN32)
    // Newer Windows versions may map "ß" to "ẞ" (U+1E9E), so accept both.
    const std::string result = dncdbg::ToUppercase("grüße");
    EXPECT_TRUE(result == "GRÜßE" || result == "GRÜẞE") << "actual: " << result;
#else
    EXPECT_EQ(dncdbg::ToUppercase("grüße"), "GRÜßE");
#endif
}

TEST_F(ToUppercaseTest, AlreadyUppercaseNonAsciiIsUnchanged)
{
    EXPECT_EQ(dncdbg::ToUppercase("ПРИВЕТ"), "ПРИВЕТ");
    EXPECT_EQ(dncdbg::ToUppercase("ΑΒΓ"), "ΑΒΓ");
}

TEST_F(ToUppercaseTest, MixedAsciiAndNonAsciiAreUppercased)
{
    EXPECT_EQ(dncdbg::ToUppercase("Hello, привет, World"), "HELLO, ПРИВЕТ, WORLD");
    EXPECT_EQ(dncdbg::ToUppercase("файл_data.cs"), "ФАЙЛ_DATA.CS");
}

TEST_F(ToUppercaseTest, NonAsciiAfterAsciiPrefixIsUppercased)
{
    // The ASCII prefix is handled separately from the multibyte part.
    EXPECT_EQ(dncdbg::ToUppercase("/home/user/проект/src"), "/HOME/USER/ПРОЕКТ/SRC");
}

TEST_F(ToUppercaseTest, InvalidUtf8IsReturnedUnchanged)
{
    // 0xFF can never appear in well-formed UTF-8.
    const std::string input = "abc\xFF" "def";
    EXPECT_EQ(dncdbg::ToUppercase(input), input);
}

TEST_F(ToUppercaseTest, LongInputIsConvertedCompletely)
{
    std::string input;
    std::string expected;
    for (int i = 0; i < 1000; ++i)
    {
        input += "привет, hello ";
        expected += "ПРИВЕТ, HELLO ";
    }

    EXPECT_EQ(dncdbg::ToUppercase(input), expected);
}

} // namespace
