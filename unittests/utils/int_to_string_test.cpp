// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// utils/int_to_string.h is header-only and uses only the standard library (std::to_chars), without any
// OS-specific code, so this file is built and run on every platform (Windows, macOS, Linux).

#include "utils/int_to_string.h"
#include <gtest/gtest.h>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <type_traits>

namespace
{

using dncdbg::AppendInteger;
using dncdbg::IntegerToString;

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

using IntegerTypes = ::testing::Types<signed char,
                                      short,
                                      int,
                                      long,
                                      long long,
                                      unsigned char,
                                      unsigned short,
                                      unsigned int,
                                      unsigned long,
                                      unsigned long long>;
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
        if (power > max / 10)
        {
            break;
        }
        power = static_cast<T>(power * 10);
    }
}

TYPED_TEST(IntegerToStringTypedTest, SmallRangeMatchesReference)
{
    using T = TypeParam;
    const T max = std::numeric_limits<T>::max();
    // Every value from 0 up to 1000 (or up to max if the type is smaller than that).
    const T limit = (max < 1000) ? max : static_cast<T>(1000);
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
    for (T offset = 0; offset < 100; ++offset)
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
    // The minimum value needs the extra character for the sign; the buffer must fit it.
    EXPECT_EQ(IntegerToString(std::numeric_limits<T>::min()).front(), '-');
}

TYPED_TEST(SignedIntegerToStringTypedTest, NegativePowersOfTenMatchReference)
{
    using T = TypeParam;
    const T min = std::numeric_limits<T>::min();
    T power = -1;
    while (true)
    {
        EXPECT_EQ(IntegerToString(power), ReferenceToString(power));
        if (power < min / 10)
        {
            break;
        }
        power = static_cast<T>(power * 10);
    }
}

TYPED_TEST(SignedIntegerToStringTypedTest, ValuesNearMinMatchReference)
{
    using T = TypeParam;
    const T min = std::numeric_limits<T>::min();
    for (T offset = 0; offset < 100; ++offset)
    {
        const T value = static_cast<T>(min + offset);
        EXPECT_EQ(IntegerToString(value), ReferenceToString(value)) << "value=" << ReferenceToString(value);
    }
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

TEST(IntegerToStringTest, FixedWidthTypesBoundaries)
{
    EXPECT_EQ(IntegerToString(std::int8_t{-128}), "-128");
    EXPECT_EQ(IntegerToString(std::int8_t{127}), "127");
    EXPECT_EQ(IntegerToString(std::int16_t{-32768}), "-32768");
    EXPECT_EQ(IntegerToString(std::int16_t{32767}), "32767");
    EXPECT_EQ(IntegerToString(std::int32_t{-2147483647 - 1}), "-2147483648");
    EXPECT_EQ(IntegerToString(std::int64_t{-9223372036854775807LL - 1}), "-9223372036854775808");
    EXPECT_EQ(IntegerToString(std::uint8_t{255}), "255");
    EXPECT_EQ(IntegerToString(std::uint16_t{65535}), "65535");
    EXPECT_EQ(IntegerToString(std::uint32_t{4294967295U}), "4294967295");
    EXPECT_EQ(IntegerToString(std::uint64_t{18446744073709551615ULL}), "18446744073709551615");
}

TEST(IntegerToStringTest, CharTypesArePrintedAsNumbers)
{
    // Character types are integral here: they are printed as numbers, not as characters.
    EXPECT_EQ(IntegerToString(static_cast<unsigned char>('A')), "65");
    EXPECT_EQ(IntegerToString(static_cast<signed char>('A')), "65");
    EXPECT_EQ(IntegerToString(static_cast<char>('A')), "65");
}

TEST(IntegerToStringTest, SizeTypeValues)
{
    EXPECT_EQ(IntegerToString(std::size_t{0}), "0");
    EXPECT_EQ(IntegerToString(std::size_t{1024}), "1024");
    EXPECT_EQ(IntegerToString(std::numeric_limits<std::size_t>::max()),
              ReferenceToString(std::numeric_limits<std::size_t>::max()));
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
    std::string out;
    AppendInteger(out, 123);
    EXPECT_EQ(out, "123");
}

TEST(AppendIntegerTest, KeepsExistingContent)
{
    std::string out = "pid=";
    AppendInteger(out, -7);
    EXPECT_EQ(out, "pid=-7");
}

TEST(AppendIntegerTest, AppendsSeveralValuesInOrder)
{
    std::string out;
    AppendInteger(out, 1);
    out += ',';
    AppendInteger(out, 22);
    out += ',';
    AppendInteger(out, 333);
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
    AppendInteger(out, std::numeric_limits<std::int8_t>::min());
    out += '|';
    AppendInteger(out, std::numeric_limits<std::uint8_t>::max());
    out += '|';
    AppendInteger(out, std::numeric_limits<std::int64_t>::min());
    out += '|';
    AppendInteger(out, std::numeric_limits<std::uint64_t>::max());
    EXPECT_EQ(out, "-128|255|-9223372036854775808|18446744073709551615");
}

TEST(AppendIntegerTest, AppendAndIntegerToStringAgree)
{
    for (int value = -500; value <= 500; ++value)
    {
        std::string out = "v";
        AppendInteger(out, value);
        EXPECT_EQ(out, "v" + IntegerToString(value)) << "value=" << value;
    }
}

} // unnamed namespace
