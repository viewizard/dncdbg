// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// utils/int_to_string.h is header-only and uses only the standard library (std::to_chars), without any
// OS-specific code, so this file is built and run on every platform (Windows, macOS, Linux).

#include "utils/int_to_string.h"
#include <cstdint>
#include <gtest/gtest.h>

namespace
{

using DNCDbg::AppendInteger;
using DNCDbg::IntegerToString;

// Base of the decimal number system.
constexpr int32_t decimalBase = 10;

// Upper bound of the small value range (in absolute value) that is checked against the reference.
constexpr int32_t smallRangeLimit = 1000;

// Number of values next to the minimum or maximum of a type that are checked against the reference.
constexpr int32_t valuesNearLimitCount = 100;

// Half-width of the symmetric range around zero where AppendInteger() and IntegerToString() are compared.
constexpr int32_t comparisonRangeHalfWidth = 500;

// Reference conversion built on std::to_string(), an independent implementation, so the expected values
// do not depend on the code under test.
template <typename T>
std::string ReferenceToString(T value)
{
    if constexpr (std::is_signed_v<T>)
    {
        return std::to_string(static_cast<long long>(value));
    }
    else
    {
        return std::to_string(static_cast<unsigned long long>(value));
    }
}

// Signed and unsigned integer types of every standard width.
template <typename T>
class IntegerToStringTypedTest : public ::testing::Test
{
};

using IntegerTypes = ::testing::Types<signed char, short, int, long, long long, unsigned char, unsigned short,
                                      unsigned int, unsigned long, unsigned long long>;
TYPED_TEST_SUITE(IntegerToStringTypedTest, IntegerTypes);

TYPED_TEST(IntegerToStringTypedTest, ZeroIsZero)
{
    using T = TypeParam;
    EXPECT_EQ(IntegerToString(static_cast<T>(0)), "0");
}

TYPED_TEST(IntegerToStringTypedTest, OneIsOne)
{
    using T = TypeParam;
    EXPECT_EQ(IntegerToString(static_cast<T>(1)), "1");
}

TYPED_TEST(IntegerToStringTypedTest, MaxValueMatchesReference)
{
    using T = TypeParam;
    const T max = std::numeric_limits<T>::max();
    EXPECT_EQ(IntegerToString(max), ReferenceToString(max));
}

TYPED_TEST(IntegerToStringTypedTest, MinValueMatchesReference)
{
    using T = TypeParam;
    const T min = std::numeric_limits<T>::min();
    EXPECT_EQ(IntegerToString(min), ReferenceToString(min));
}

TYPED_TEST(IntegerToStringTypedTest, PositivePowersOfTenMatchReference)
{
    using T = TypeParam;
    const T max = std::numeric_limits<T>::max();
    T power = 1;
    while (true)
    {
        EXPECT_EQ(IntegerToString(power), ReferenceToString(power));
        EXPECT_EQ(IntegerToString(static_cast<T>(power - 1)), ReferenceToString(static_cast<T>(power - 1)));
        if (power > max / decimalBase)
        {
            break;
        }
        power = static_cast<T>(power * decimalBase);
    }
}

TYPED_TEST(IntegerToStringTypedTest, SmallRangeMatchesReference)
{
    using T = TypeParam;
    const T max = std::numeric_limits<T>::max();
    // Every value from 0 up to 1000, or up to max for types that cannot represent 1000.
    const T limit = (max < smallRangeLimit) ? max : static_cast<T>(smallRangeLimit);
    for (T value = 0;; ++value)
    {
        EXPECT_EQ(IntegerToString(value), ReferenceToString(value)) << "value=" << ReferenceToString(value);
        if (value == limit)
        {
            break;
        }
    }
}

TYPED_TEST(IntegerToStringTypedTest, ValuesNearMaxMatchReference)
{
    using T = TypeParam;
    const T max = std::numeric_limits<T>::max();
    for (T offset = 0; offset < valuesNearLimitCount; ++offset)
    {
        const T value = static_cast<T>(max - offset);
        EXPECT_EQ(IntegerToString(value), ReferenceToString(value)) << "value=" << ReferenceToString(value);
    }
}

// Signed integer types only: these cases need negative values.
template <typename T>
class SignedIntegerToStringTypedTest : public ::testing::Test
{
};

using SignedIntegerTypes = ::testing::Types<signed char, short, int, long, long long>;
TYPED_TEST_SUITE(SignedIntegerToStringTypedTest, SignedIntegerTypes);

TYPED_TEST(SignedIntegerToStringTypedTest, MinValueHasLeadingMinus)
{
    using T = TypeParam;
    const T min = std::numeric_limits<T>::min();
    // The minimum value needs the extra character for the sign; the buffer must fit it, so nothing
    // may be truncated.
    const std::string text = IntegerToString(min);
    ASSERT_FALSE(text.empty());
    EXPECT_EQ(text.front(), '-');
    EXPECT_EQ(text, ReferenceToString(min));
}

TYPED_TEST(SignedIntegerToStringTypedTest, NegativePowersOfTenMatchReference)
{
    using T = TypeParam;
    const T min = std::numeric_limits<T>::min();
    T power = -1;
    while (true)
    {
        EXPECT_EQ(IntegerToString(power), ReferenceToString(power));
        if (power < min / decimalBase)
        {
            break;
        }
        power = static_cast<T>(power * decimalBase);
    }
}

TYPED_TEST(SignedIntegerToStringTypedTest, SmallNegativeRangeMatchesReference)
{
    using T = TypeParam;
    const T min = std::numeric_limits<T>::min();
    // Every value from -1 down to -1000, or down to min for types that cannot represent -1000.
    const T limit = (min > -smallRangeLimit) ? min : static_cast<T>(-smallRangeLimit);
    for (T value = -1;; --value)
    {
        EXPECT_EQ(IntegerToString(value), ReferenceToString(value)) << "value=" << ReferenceToString(value);
        if (value == limit)
        {
            break;
        }
    }
}

TYPED_TEST(SignedIntegerToStringTypedTest, ValuesNearMinMatchReference)
{
    using T = TypeParam;
    const T min = std::numeric_limits<T>::min();
    for (T offset = 0; offset < valuesNearLimitCount; ++offset)
    {
        const T value = static_cast<T>(min + offset);
        EXPECT_EQ(IntegerToString(value), ReferenceToString(value)) << "value=" << ReferenceToString(value);
    }
}

// AppendInteger() with every integer type: the existing content must be kept and the appended text must
// match the reference.
template <typename T>
class AppendIntegerTypedTest : public ::testing::Test
{
};

TYPED_TEST_SUITE(AppendIntegerTypedTest, IntegerTypes);

TYPED_TEST(AppendIntegerTypedTest, MinAndMaxValuesMatchReference)
{
    using T = TypeParam;

    std::string minText = "min:";
    AppendInteger(minText, std::numeric_limits<T>::min());
    EXPECT_EQ(minText, "min:" + ReferenceToString(std::numeric_limits<T>::min()));

    std::string maxText = "max:";
    AppendInteger(maxText, std::numeric_limits<T>::max());
    EXPECT_EQ(maxText, "max:" + ReferenceToString(std::numeric_limits<T>::max()));
}

TYPED_TEST(AppendIntegerTypedTest, AppendsTwiceInARow)
{
    using T = TypeParam;
    const T max = std::numeric_limits<T>::max();
    std::string out;
    AppendInteger(out, max);
    AppendInteger(out, max);
    EXPECT_EQ(out, ReferenceToString(max) + ReferenceToString(max));
}

TEST(IntegerToStringTest, LiteralsAreDecimal)
{
    EXPECT_EQ(IntegerToString(0), "0");
    EXPECT_EQ(IntegerToString(42), "42");
    EXPECT_EQ(IntegerToString(-42), "-42");
    EXPECT_EQ(IntegerToString(1234567890), "1234567890");
}

TEST(IntegerToStringTest, IntMinAndMax)
{
    EXPECT_EQ(IntegerToString(std::numeric_limits<int>::max()), "2147483647");
    EXPECT_EQ(IntegerToString(std::numeric_limits<int>::min()), "-2147483648");
}

TEST(IntegerToStringTest, UnsignedIntMax)
{
    EXPECT_EQ(IntegerToString(std::numeric_limits<unsigned int>::max()), "4294967295");
}

TEST(IntegerToStringTest, LongLongMinAndMax)
{
    EXPECT_EQ(IntegerToString(std::numeric_limits<long long>::max()), "9223372036854775807");
    EXPECT_EQ(IntegerToString(std::numeric_limits<long long>::min()), "-9223372036854775808");
}

TEST(IntegerToStringTest, UnsignedLongLongMax)
{
    EXPECT_EQ(IntegerToString(std::numeric_limits<unsigned long long>::max()), "18446744073709551615");
}

TEST(IntegerToStringTest, LongValuesPreserveDigitOrder)
{
    // Values with many distinct digits, so any reordered or dropped digit changes the result.
    EXPECT_EQ(IntegerToString(int64_t{1234567890123456789LL}), "1234567890123456789");
    EXPECT_EQ(IntegerToString(int64_t{-1234567890123456789LL}), "-1234567890123456789");
    EXPECT_EQ(IntegerToString(uint64_t{12345678901234567890ULL}), "12345678901234567890");
}

TEST(IntegerToStringTest, FixedWidthTypesBoundaries)
{
    EXPECT_EQ(IntegerToString(int8_t{-128}), "-128");
    EXPECT_EQ(IntegerToString(int8_t{127}), "127");
    EXPECT_EQ(IntegerToString(int16_t{-32768}), "-32768");
    EXPECT_EQ(IntegerToString(int16_t{32767}), "32767");
    EXPECT_EQ(IntegerToString(int32_t{-2147483647 - 1}), "-2147483648");
    EXPECT_EQ(IntegerToString(int32_t{2147483647}), "2147483647");
    EXPECT_EQ(IntegerToString(int64_t{-9223372036854775807LL - 1}), "-9223372036854775808");
    EXPECT_EQ(IntegerToString(int64_t{9223372036854775807LL}), "9223372036854775807");
    EXPECT_EQ(IntegerToString(uint8_t{255}), "255");
    EXPECT_EQ(IntegerToString(uint16_t{65535}), "65535");
    EXPECT_EQ(IntegerToString(uint32_t{4294967295U}), "4294967295");
    EXPECT_EQ(IntegerToString(uint64_t{18446744073709551615ULL}), "18446744073709551615");
}

TEST(IntegerToStringTest, CharTypesArePrintedAsNumbers)
{
    // Character types are integral here: they are printed as numbers, not as characters.
    EXPECT_EQ(IntegerToString(static_cast<char>('A')), "65");
    EXPECT_EQ(IntegerToString(static_cast<signed char>('A')), "65");
    EXPECT_EQ(IntegerToString(static_cast<unsigned char>('A')), "65");
    EXPECT_EQ(IntegerToString(static_cast<wchar_t>('A')), "65");
    EXPECT_EQ(IntegerToString(static_cast<char16_t>('A')), "65");
    EXPECT_EQ(IntegerToString(static_cast<char32_t>('A')), "65");
}

TEST(IntegerToStringTest, SizeTypeValues)
{
    EXPECT_EQ(IntegerToString(size_t{0}), "0");
    EXPECT_EQ(IntegerToString(size_t{1024}), "1024");
    EXPECT_EQ(IntegerToString(std::numeric_limits<size_t>::max()),
              ReferenceToString(std::numeric_limits<size_t>::max()));
}

TEST(IntegerToStringTest, ReturnsStdString)
{
    static_assert(std::is_same_v<decltype(IntegerToString(0)), std::string>);
    EXPECT_EQ(IntegerToString(7), std::string("7"));
}

TEST(IntegerToStringTest, EachCallStartsFromEmptyResult)
{
    // Nothing from a previous conversion may leak into the next result.
    EXPECT_EQ(IntegerToString(std::numeric_limits<long long>::min()), "-9223372036854775808");
    EXPECT_EQ(IntegerToString(5), "5");
    EXPECT_EQ(IntegerToString(0), "0");
}

TEST(AppendIntegerTest, AppendsToEmptyString)
{
    const int32_t value = 123;
    std::string out;
    AppendInteger(out, value);
    EXPECT_EQ(out, "123");
}

TEST(AppendIntegerTest, KeepsExistingContent)
{
    const int32_t value = -7;
    std::string out = "pid=";
    AppendInteger(out, value);
    EXPECT_EQ(out, "pid=-7");
}

TEST(AppendIntegerTest, AppendsSeveralValuesInOrder)
{
    const int32_t first = 1;
    const int32_t second = 22;
    const int32_t third = 333;
    std::string out;
    AppendInteger(out, first);
    out += ',';
    AppendInteger(out, second);
    out += ',';
    AppendInteger(out, third);
    EXPECT_EQ(out, "1,22,333");
}

TEST(AppendIntegerTest, AppendsZeroToNonEmptyString)
{
    std::string out = "x";
    AppendInteger(out, 0);
    EXPECT_EQ(out, "x0");
}

TEST(AppendIntegerTest, AppendsToLongString)
{
    // Long enough to be heap-allocated, so the append goes past the small-string optimization.
    const std::string prefix(1000, 'a');
    std::string out = prefix;
    AppendInteger(out, std::numeric_limits<long long>::min());
    EXPECT_EQ(out, prefix + "-9223372036854775808");
}

TEST(AppendIntegerTest, AppendsEveryFixedWidthLimit)
{
    std::string out;
    AppendInteger(out, std::numeric_limits<int8_t>::min());
    out += '|';
    AppendInteger(out, std::numeric_limits<uint8_t>::max());
    out += '|';
    AppendInteger(out, std::numeric_limits<int64_t>::min());
    out += '|';
    AppendInteger(out, std::numeric_limits<uint64_t>::max());
    EXPECT_EQ(out, "-128|255|-9223372036854775808|18446744073709551615");
}

TEST(AppendIntegerTest, AppendAndIntegerToStringAgree)
{
    for (int32_t value = -comparisonRangeHalfWidth; value <= comparisonRangeHalfWidth; ++value)
    {
        std::string out = "v";
        AppendInteger(out, value);
        EXPECT_EQ(out, "v" + IntegerToString(value)) << "value=" << value;
    }
}

} // unnamed namespace
