// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// utils/int_to_string.h is header-only and uses only the standard library (std::to_chars), without any
// OS-specific code, so this file is built and run on every platform (Windows, macOS, Linux).

#include "utils/int_to_string.h"
#include <cstdint>
#include <gtest/gtest.h>
#include <random>
#include <thread>
#include <vector>

namespace
{

using DNCDbg::AppendInteger;
using DNCDbg::IntegerToString;

// The hardcoded expectations below assume that the plain types are as wide as the fixed-width types they are
// compared with, which is the case on every platform the debugger supports.
static_assert(sizeof(int) == sizeof(int32_t), "int must be 32 bits wide");
static_assert(sizeof(unsigned int) == sizeof(uint32_t), "unsigned int must be 32 bits wide");
static_assert(sizeof(long long) == sizeof(int64_t), "long long must be 64 bits wide");
static_assert(sizeof(unsigned long long) == sizeof(uint64_t), "unsigned long long must be 64 bits wide");

// Base of the decimal number system.
constexpr int32_t decimalBase = 10;

// Upper bound (in absolute value) of the small value range that is checked against the reference.
constexpr int32_t smallRangeLimit = 1000;

// Number of values next to the minimum or maximum of a type that are checked against the reference.
constexpr int32_t valuesNearLimitCount = 100;

// Value appended by the tests that check the handling of the output string rather than the conversion itself:
// it has two digits and no leading zero, so a wrong length or offset is visible in the result.
constexpr int32_t appendedValue = 42;

// Reference conversion built on std::to_string(), an independent implementation, so the expected values
// do not depend on the code under test.
template <typename T>
[[nodiscard]] std::string ReferenceToString(T value)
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

// The upper bound of the small value range: smallRangeLimit, or the maximum of the type for the types that
// cannot represent smallRangeLimit.
template <typename T>
[[nodiscard]] constexpr T SmallRangeMax() noexcept
{
    const T max = std::numeric_limits<T>::max();
    // The maximum of any integer type is non-negative and fits into uint64_t, so the comparison is made in
    // uint64_t: the signed and the unsigned types, as well as the types narrower than int, are handled the
    // same way.
    if (static_cast<uint64_t>(max) < static_cast<uint64_t>(smallRangeLimit))
    {
        return max;
    }
    return static_cast<T>(smallRangeLimit);
}

// The lower bound of the small value range: -smallRangeLimit, or the minimum of the type for the types that
// cannot represent -smallRangeLimit. Used with the signed types only (SignedIntegerTypes), as the unsigned types
// have no negative values.
template <typename T>
[[nodiscard]] constexpr T SmallRangeMin() noexcept
{
    const T min = std::numeric_limits<T>::min();
    // The minimum of any signed integer type fits into int64_t, so the comparison is made in int64_t, which
    // handles the types narrower and wider than int the same way.
    if (static_cast<int64_t>(min) > -static_cast<int64_t>(smallRangeLimit))
    {
        return min;
    }
    return static_cast<T>(-smallRangeLimit);
}

// ---------------------------------------------------------------------------
// Types under test
// ---------------------------------------------------------------------------

// Every integral type both functions accept, except bool: the standard integer types as well as the character
// types. Whether char and wchar_t are signed depends on the platform, so the tests that check negative values are
// instantiated for the signed types only (see SignedIntegerTypes).
using IntegerTypes =
    ::testing::Types<signed char, short, int, long, long long, unsigned char, unsigned short, unsigned int,
                     unsigned long, unsigned long long, char, wchar_t, char16_t, char32_t>;

// Concatenates the gtest type lists passed as arguments into a single type list.
template <typename... Lists>
struct ConcatTypeLists;

template <typename... Ts>
struct ConcatTypeLists<::testing::Types<Ts...>>
{
    using type = ::testing::Types<Ts...>;
};

template <typename... Ts, typename... Us, typename... Rest>
struct ConcatTypeLists<::testing::Types<Ts...>, ::testing::Types<Us...>, Rest...>
{
    using type = typename ConcatTypeLists<::testing::Types<Ts..., Us...>, Rest...>::type;
};

// The type list with `T` for a type that is signed on the current platform, and an empty type list otherwise.
template <typename T>
using SignedTypeList = std::conditional_t<std::is_signed_v<T>, ::testing::Types<T>, ::testing::Types<>>;

// The integral types that are signed on the current platform: the standard signed integer types and, depending on
// the platform, char and wchar_t. The tests that check negative values are instantiated for these types only: an
// unsigned type has no negative value, so such a test would have nothing to check and would end up skipped.
using SignedIntegerTypes = typename ConcatTypeLists<::testing::Types<signed char, short, int, long, long long>,
                                                    SignedTypeList<char>, SignedTypeList<wchar_t>>::type;

// ---------------------------------------------------------------------------
// IntegerToString()
// ---------------------------------------------------------------------------

template <typename T>
class IntegerToStringTypedTest : public ::testing::Test
{
};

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
    // For a signed type the minimum value is the longest text the type can produce: it needs the sign and
    // every digit, so this case also checks that the internal buffer is large enough.
    EXPECT_EQ(IntegerToString(min), ReferenceToString(min));
}

TYPED_TEST(IntegerToStringTypedTest, ExtremeValueTextLengthMatchesTheInternalBuffer)
{
    using T = TypeParam;
    // AppendInteger() sizes its buffer as digits10 + 2 characters, and the minimum of a signed type and the
    // maximum of an unsigned type are the longest texts the type can produce: the sign plus digits10 + 1 digits,
    // or digits10 + 1 digits. The text of a signed minimum fills the buffer exactly, so a dropped digit or a
    // dropped sign, which shortens the text, is reported by the exact length checked below.
    constexpr bool isSigned = std::is_signed_v<T>;
    constexpr size_t bufferLength = static_cast<size_t>(std::numeric_limits<T>::digits10) + 2;
    constexpr size_t longestTextLength = bufferLength - (isSigned ? 0U : 1U);

    const T longestValue = isSigned ? std::numeric_limits<T>::min() : std::numeric_limits<T>::max();
    EXPECT_EQ(IntegerToString(longestValue).size(), longestTextLength) << "value=" << ReferenceToString(longestValue);

    // The other extreme is shorter for every type, so its text fits into the buffer with room to spare.
    const T otherExtreme = isSigned ? std::numeric_limits<T>::max() : std::numeric_limits<T>::min();
    EXPECT_LE(IntegerToString(otherExtreme).size(), bufferLength) << "value=" << ReferenceToString(otherExtreme);
}

TYPED_TEST(IntegerToStringTypedTest, ValuesAroundPowersOfTenMatchReference)
{
    using T = TypeParam;
    const T max = std::numeric_limits<T>::max();
    T power = 1;
    while (true)
    {
        // The power of ten itself and the values just below and just above it: the cases where the number
        // of digits changes and where the value just below consists of nines only (999).
        EXPECT_EQ(IntegerToString(power), ReferenceToString(power));
        EXPECT_EQ(IntegerToString(static_cast<T>(power - 1)), ReferenceToString(static_cast<T>(power - 1)));
        if (power < max)
        {
            EXPECT_EQ(IntegerToString(static_cast<T>(power + 1)), ReferenceToString(static_cast<T>(power + 1)));
        }
        if (power > max / decimalBase)
        {
            break;
        }
        power = static_cast<T>(power * decimalBase);
    }
}

TYPED_TEST(IntegerToStringTypedTest, EverySmallValueMatchesReference)
{
    using T = TypeParam;
    const T limit = SmallRangeMax<T>();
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
    // The offset is counted in int32_t, so the loop cannot overflow for the narrower types. The static assertion
    // guarantees that the type can represent the largest offset, so max - offset never wraps around.
    static_assert(std::numeric_limits<T>::max() >= static_cast<T>(valuesNearLimitCount),
                  "the type cannot represent the offset count");
    const T max = std::numeric_limits<T>::max();
    for (int32_t offset = 0; offset < valuesNearLimitCount; ++offset)
    {
        const T value = static_cast<T>(max - static_cast<T>(offset));
        EXPECT_EQ(IntegerToString(value), ReferenceToString(value)) << "value=" << ReferenceToString(value);
    }
}

// ---------------------------------------------------------------------------
// IntegerToString() with the signed types
// ---------------------------------------------------------------------------

// The tests of this suite check negative values, so they are instantiated for the signed types only: an unsigned
// type has no negative value to check.
template <typename T>
class IntegerToStringSignedTypedTest : public ::testing::Test
{
    static_assert(std::is_signed_v<T>, "IntegerToStringSignedTypedTest requires a signed type");
};

TYPED_TEST_SUITE(IntegerToStringSignedTypedTest, SignedIntegerTypes);

TYPED_TEST(IntegerToStringSignedTypedTest, MinusOneIsMinusOne)
{
    using T = TypeParam;
    // The shortest text that needs the sign: a single digit must not lose it.
    EXPECT_EQ(IntegerToString(static_cast<T>(-1)), "-1");
}

TYPED_TEST(IntegerToStringSignedTypedTest, MinValueHasLeadingMinus)
{
    using T = TypeParam;
    const T min = std::numeric_limits<T>::min();
    // The minimum value needs an extra character for the sign, so the sign must not be lost when the text fills
    // the internal buffer. MinValueMatchesReference() compares the whole text with the reference, and this test
    // reports a lost sign separately.
    const std::string text = IntegerToString(min);
    ASSERT_FALSE(text.empty());
    EXPECT_EQ(text.front(), '-');
}

TYPED_TEST(IntegerToStringSignedTypedTest, ValuesAroundNegativePowersOfTenMatchReference)
{
    using T = TypeParam;
    const T min = std::numeric_limits<T>::min();
    T power = -1;
    while (true)
    {
        // The power of ten itself and the values just below and just above it: the cases where the number of
        // digits changes and where the value just above consists of nines only (-999).
        EXPECT_EQ(IntegerToString(power), ReferenceToString(power));
        EXPECT_EQ(IntegerToString(static_cast<T>(power + 1)), ReferenceToString(static_cast<T>(power + 1)));
        if (power > min)
        {
            EXPECT_EQ(IntegerToString(static_cast<T>(power - 1)), ReferenceToString(static_cast<T>(power - 1)));
        }
        if (power < min / decimalBase)
        {
            break;
        }
        power = static_cast<T>(power * decimalBase);
    }
}

TYPED_TEST(IntegerToStringSignedTypedTest, EverySmallNegativeValueMatchesReference)
{
    using T = TypeParam;
    const T limit = SmallRangeMin<T>();
    for (T value = -1;; --value)
    {
        EXPECT_EQ(IntegerToString(value), ReferenceToString(value)) << "value=" << ReferenceToString(value);
        if (value == limit)
        {
            break;
        }
    }
}

TYPED_TEST(IntegerToStringSignedTypedTest, ValuesNearMinMatchReference)
{
    using T = TypeParam;
    // The offset is counted in int32_t, so the loop cannot overflow for the narrower types. The static assertion
    // guarantees that the type can represent the largest offset, so min + offset never wraps around.
    static_assert(std::numeric_limits<T>::min() <= static_cast<T>(-valuesNearLimitCount),
                  "the type cannot represent the offset count");
    const T min = std::numeric_limits<T>::min();
    for (int32_t offset = 0; offset < valuesNearLimitCount; ++offset)
    {
        const T value = static_cast<T>(min + static_cast<T>(offset));
        EXPECT_EQ(IntegerToString(value), ReferenceToString(value)) << "value=" << ReferenceToString(value);
    }
}

TEST(IntegerToStringTest, EverySixteenBitValueMatchesReference)
{
    // The two 16-bit fixed-width types have few enough values to check every one of them, so every digit pattern
    // those types can produce is covered. IntegerToString() takes the text from AppendInteger(), so both functions
    // are covered for this range. The 8-bit types need no such test: the whole range of each of them is
    // already inside the small range of the typed tests above. The counter is int32_t, so the loops cannot
    // overflow.
    for (int32_t counter = std::numeric_limits<int16_t>::min(); counter <= std::numeric_limits<int16_t>::max();
         ++counter)
    {
        const auto value = static_cast<int16_t>(counter);
        EXPECT_EQ(IntegerToString(value), ReferenceToString(value)) << "value=" << counter;
    }
    for (int32_t counter = 0; counter <= std::numeric_limits<uint16_t>::max(); ++counter)
    {
        const auto value = static_cast<uint16_t>(counter);
        EXPECT_EQ(IntegerToString(value), ReferenceToString(value)) << "value=" << counter;
    }
}

TEST(IntegerToStringTest, LiteralsAreDecimal)
{
    // Decimal digits only: no radix prefix, no plus sign for positive values, no grouping separator and no
    // leading zeros.
    EXPECT_EQ(IntegerToString(0), "0");
    EXPECT_EQ(IntegerToString(10), "10");
    EXPECT_EQ(IntegerToString(42), "42");
    EXPECT_EQ(IntegerToString(-42), "-42");
    EXPECT_EQ(IntegerToString(101), "101");
    EXPECT_EQ(IntegerToString(-100), "-100");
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

TEST(IntegerToStringTest, LongestTextFitsTheInternalBuffer)
{
    // AppendInteger() sizes its buffer as digits10 + 2 characters, and the longest text a signed type can
    // produce is the text of its minimum value: the sign plus digits10 + 1 digits. A buffer that is one
    // character too small would not hold that text at all, so the exact lengths below guard the buffer size.
    EXPECT_EQ(IntegerToString(std::numeric_limits<int8_t>::min()).size(), 4U);
    EXPECT_EQ(IntegerToString(std::numeric_limits<int16_t>::min()).size(), 6U);
    EXPECT_EQ(IntegerToString(std::numeric_limits<int32_t>::min()).size(), 11U);
    EXPECT_EQ(IntegerToString(std::numeric_limits<int64_t>::min()).size(), 20U);

    // The longest text of an unsigned type is the text of its maximum value, digits10 + 1 digits long.
    EXPECT_EQ(IntegerToString(std::numeric_limits<uint8_t>::max()).size(), 3U);
    EXPECT_EQ(IntegerToString(std::numeric_limits<uint16_t>::max()).size(), 5U);
    EXPECT_EQ(IntegerToString(std::numeric_limits<uint32_t>::max()).size(), 10U);
    EXPECT_EQ(IntegerToString(std::numeric_limits<uint64_t>::max()).size(), 20U);
}

TEST(IntegerToStringTest, PointerSizedTypesMatchReference)
{
    // The pointer-sized types are ordinary integer types here: addresses and offsets are converted the same
    // way as any other value.
    EXPECT_EQ(IntegerToString(intptr_t{0}), "0");
    EXPECT_EQ(IntegerToString(intptr_t{-1}), "-1");
    EXPECT_EQ(IntegerToString(std::numeric_limits<intptr_t>::max()),
              ReferenceToString(std::numeric_limits<intptr_t>::max()));
    EXPECT_EQ(IntegerToString(std::numeric_limits<uintptr_t>::max()),
              ReferenceToString(std::numeric_limits<uintptr_t>::max()));
    EXPECT_EQ(IntegerToString(std::numeric_limits<ptrdiff_t>::min()),
              ReferenceToString(std::numeric_limits<ptrdiff_t>::min()));
    EXPECT_EQ(IntegerToString(std::numeric_limits<ptrdiff_t>::max()),
              ReferenceToString(std::numeric_limits<ptrdiff_t>::max()));
}

TEST(IntegerToStringTest, LongValuesPreserveDigitOrder)
{
    // Values with many distinct digits, so any reordered or dropped digit changes the result.
    EXPECT_EQ(IntegerToString(int64_t{1234567890123456789LL}), "1234567890123456789");
    EXPECT_EQ(IntegerToString(int64_t{-1234567890123456789LL}), "-1234567890123456789");
    EXPECT_EQ(IntegerToString(uint64_t{12345678901234567890ULL}), "12345678901234567890");
}

TEST(IntegerToStringTest, GeneratedValuesMatchReference)
{
    // Values with arbitrary digits, so the digit patterns and the text lengths that the fixed cases of this file
    // do not cover are checked as well. The seed is fixed and std::mt19937_64 produces the same sequence on every
    // platform, so the test checks the same values on every run and a failure is reproducible. A failing
    // expectation prints the value, which can then be added to the fixed cases.
    constexpr uint64_t generatedValuesSeed = 0x9E3779B97F4A7C15ULL;
    constexpr int32_t iterationCount = 1024;
    std::mt19937_64 engine{generatedValuesSeed}; // NOLINT(cert-msc32-c,cert-msc51-cpp)
    for (int32_t i = 0; i < iterationCount; ++i)
    {
        const uint64_t bits = engine();
        EXPECT_EQ(IntegerToString(bits), ReferenceToString(bits)) << "value=" << bits;

        // The same bit pattern is read as the 64-bit signed type and as the 32-bit signed and unsigned types: the
        // conversion to a narrower type wraps modulo the width of the target type, which C++20 requires and every
        // supported compiler does in C++17 as well. The generated values cover the middle of the range of the types
        // wider than 16 bits, which cannot be checked value by value.
        const auto int64Value = static_cast<int64_t>(bits);
        EXPECT_EQ(IntegerToString(int64Value), ReferenceToString(int64Value)) << "value=" << int64Value;
        const auto int32Value = static_cast<int32_t>(bits);
        EXPECT_EQ(IntegerToString(int32Value), ReferenceToString(int32Value)) << "value=" << int32Value;
        const auto uint32Value = static_cast<uint32_t>(bits);
        EXPECT_EQ(IntegerToString(uint32Value), ReferenceToString(uint32Value)) << "value=" << uint32Value;
    }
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

TEST(IntegerToStringTest, UnsignedValuesAboveTheSignedRangeAreNotNegated)
{
    // The first value of each unsigned type that does not fit into the signed type of the same width: an
    // implementation that converts the value through the signed type would print it as a negative number.
    EXPECT_EQ(IntegerToString(uint8_t{128U}), "128");
    EXPECT_EQ(IntegerToString(uint16_t{32768U}), "32768");
    EXPECT_EQ(IntegerToString(uint32_t{2147483648U}), "2147483648");
    EXPECT_EQ(IntegerToString(uint64_t{9223372036854775808ULL}), "9223372036854775808");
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

    // Whether the plain char type is signed depends on the platform, so the expected value comes from
    // the reference conversion.
    EXPECT_EQ(IntegerToString(static_cast<char>(-1)), ReferenceToString(static_cast<char>(-1)));

    // Non-ASCII code points are printed as their numbers as well.
    EXPECT_EQ(IntegerToString(static_cast<wchar_t>(0x4E2D)), "20013");
    EXPECT_EQ(IntegerToString(static_cast<char32_t>(0x1F600)), "128512");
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
    EXPECT_EQ(IntegerToString(7), "7");
}

TEST(IntegerToStringTest, EachCallStartsFromEmptyResult)
{
    // Nothing from a previous conversion may leak into the next result.
    EXPECT_EQ(IntegerToString(std::numeric_limits<long long>::min()), "-9223372036854775808");
    EXPECT_EQ(IntegerToString(5), "5");
    EXPECT_EQ(IntegerToString(0), "0");
}

TEST(IntegerToStringTest, ResultsAreIndependentStrings)
{
    // Every call returns its own string, so a later call does not change an earlier result.
    const std::string first = IntegerToString(int64_t{-1234567890123456789LL});
    const std::string second = IntegerToString(int64_t{1234567890123456789LL});
    EXPECT_EQ(first, "-1234567890123456789");
    EXPECT_EQ(second, "1234567890123456789");
}

// First value converted by the thread with index `threadIndex` in ConcurrentCallsDoNotInterfere(): the ranges of
// the threads start at -smallRangeLimit and are `valuesPerThread` values apart, so they do not overlap and a
// text produced by another thread is never a correct result here.
[[nodiscard]] constexpr int32_t ConcurrentRangeFirstValue(size_t threadIndex, int32_t valuesPerThread) noexcept
{
    return -smallRangeLimit + (static_cast<int32_t>(threadIndex) * valuesPerThread);
}

TEST(IntegerToStringTest, ConcurrentCallsDoNotInterfere)
{
    // The conversion keeps no state outside of the call: the text is written into a buffer and a string that
    // belong to the call itself, so calls made at the same time must not see each other's text. Every thread
    // converts a range of values of its own, so a text produced by another thread is always wrong here.
    constexpr size_t threadCount = 4;
    static constexpr int32_t valuesPerThread = 1000; // `static constexpr`, workaround for MSVC error C3493

    std::vector<std::vector<std::string>> textsPerThread(threadCount);
    std::vector<std::thread> threads;
    threads.reserve(threadCount);
    for (size_t threadIndex = 0; threadIndex < threadCount; ++threadIndex)
    {
        threads.emplace_back([threadIndex, &textsPerThread]()
        {
            std::vector<std::string> &texts = textsPerThread.at(threadIndex);
            texts.reserve(static_cast<size_t>(valuesPerThread));
            const int32_t firstValue = ConcurrentRangeFirstValue(threadIndex, valuesPerThread);
            for (int32_t offset = 0; offset < valuesPerThread; ++offset)
            {
                texts.push_back(IntegerToString(firstValue + offset));
            }
        });
    }
    for (std::thread &thread : threads)
    {
        thread.join();
    }

    for (size_t threadIndex = 0; threadIndex < threadCount; ++threadIndex)
    {
        const std::vector<std::string> &texts = textsPerThread.at(threadIndex);
        ASSERT_EQ(texts.size(), static_cast<size_t>(valuesPerThread));
        const int32_t firstValue = ConcurrentRangeFirstValue(threadIndex, valuesPerThread);
        for (int32_t offset = 0; offset < valuesPerThread; ++offset)
        {
            const int32_t value = firstValue + offset;
            EXPECT_EQ(texts.at(static_cast<size_t>(offset)), ReferenceToString(value))
                << "thread=" << threadIndex << " value=" << value;
        }
    }
}

// ---------------------------------------------------------------------------
// AppendInteger()
// ---------------------------------------------------------------------------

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
    const T min = std::numeric_limits<T>::min();
    const T max = std::numeric_limits<T>::max();

    std::string minText = "min:";
    AppendInteger(minText, min);
    EXPECT_EQ(minText, "min:" + ReferenceToString(min));

    std::string maxText = "max:";
    AppendInteger(maxText, max);
    EXPECT_EQ(maxText, "max:" + ReferenceToString(max));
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

TYPED_TEST(AppendIntegerTypedTest, EverySmallValueMatchesReference)
{
    using T = TypeParam;
    const T limit = SmallRangeMax<T>();
    for (T value = 0;; ++value)
    {
        // The existing content must survive the append.
        std::string out = "v=";
        AppendInteger(out, value);
        EXPECT_EQ(out, "v=" + ReferenceToString(value)) << "value=" << ReferenceToString(value);
        if (value == limit)
        {
            break;
        }
    }
}

// ---------------------------------------------------------------------------
// AppendInteger() with the signed types
// ---------------------------------------------------------------------------

// The tests of this suite check negative values, so they are instantiated for the signed types only: an unsigned
// type has no negative value to check.
template <typename T>
class AppendIntegerSignedTypedTest : public ::testing::Test
{
    static_assert(std::is_signed_v<T>, "AppendIntegerSignedTypedTest requires a signed type");
};

TYPED_TEST_SUITE(AppendIntegerSignedTypedTest, SignedIntegerTypes);

TYPED_TEST(AppendIntegerSignedTypedTest, EverySmallNegativeValueMatchesReference)
{
    using T = TypeParam;
    const T limit = SmallRangeMin<T>();
    for (T value = -1;; --value)
    {
        // The existing content must survive the append.
        std::string out = "v=";
        AppendInteger(out, value);
        EXPECT_EQ(out, "v=" + ReferenceToString(value)) << "value=" << ReferenceToString(value);
        if (value == limit)
        {
            break;
        }
    }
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
    constexpr size_t prefixLength = 1000;
    const std::string prefix(prefixLength, 'a');
    std::string out = prefix;
    AppendInteger(out, std::numeric_limits<long long>::min());
    EXPECT_EQ(out, prefix + "-9223372036854775808");
}

TEST(AppendIntegerTest, AppendsEveryFixedWidthLimit)
{
    // The minimum value of a signed type and the maximum value of an unsigned type need the longest text the
    // type can produce, and the text of a signed minimum fills the internal buffer of AppendInteger() exactly.
    std::string out;
    AppendInteger(out, std::numeric_limits<int8_t>::min());
    out += '|';
    AppendInteger(out, std::numeric_limits<uint8_t>::max());
    out += '|';
    AppendInteger(out, std::numeric_limits<int16_t>::min());
    out += '|';
    AppendInteger(out, std::numeric_limits<uint16_t>::max());
    out += '|';
    AppendInteger(out, std::numeric_limits<int32_t>::min());
    out += '|';
    AppendInteger(out, std::numeric_limits<uint32_t>::max());
    out += '|';
    AppendInteger(out, std::numeric_limits<int64_t>::min());
    out += '|';
    AppendInteger(out, std::numeric_limits<uint64_t>::max());
    EXPECT_EQ(out, "-128|255|-32768|65535|-2147483648|4294967295|-9223372036854775808|18446744073709551615");
}

TEST(AppendIntegerTest, AppendsCharacterTypesAsNumbers)
{
    // Character types are integral here as well: they are appended as numbers, not as characters.
    std::string out;
    AppendInteger(out, static_cast<char>('A'));
    out += '|';
    AppendInteger(out, static_cast<signed char>(-1));
    out += '|';
    AppendInteger(out, std::numeric_limits<unsigned char>::max());
    out += '|';
    AppendInteger(out, static_cast<wchar_t>('A'));
    out += '|';
    AppendInteger(out, static_cast<char16_t>('A'));
    out += '|';
    AppendInteger(out, static_cast<char32_t>('A'));
    EXPECT_EQ(out, "65|-1|255|65|65|65");
}

TEST(AppendIntegerTest, KeepsEmbeddedNullCharacters)
{
    // The append is length-based, so the text after an embedded null character is kept as well.
    std::string out("a\0b", 3);
    AppendInteger(out, appendedValue);
    EXPECT_EQ(out, std::string("a\0b42", 5));
}

TEST(AppendIntegerTest, AppendsToShrunkString)
{
    // resize() to a smaller size may keep the removed characters in the buffer, so the append must start at the
    // current size and not at the end of the buffer.
    std::string out = "123456789";
    out.resize(3);
    AppendInteger(out, -appendedValue);
    EXPECT_EQ(out, "123-42");
}

TEST(AppendIntegerTest, AppendsToClearedString)
{
    // Appending into a reused buffer is the intended usage, so no text of a previous call may survive
    // after the string is cleared.
    const int32_t first = 123456;
    const int32_t second = -1234;
    std::string out;
    AppendInteger(out, first);
    EXPECT_EQ(out, "123456");

    out.clear();
    AppendInteger(out, second);
    EXPECT_EQ(out, "-1234");
}

TEST(AppendIntegerTest, ReturnsVoid)
{
    std::string out;
    static_assert(std::is_void_v<decltype(AppendInteger(out, 0))>);
    AppendInteger(out, 0);
    EXPECT_EQ(out, "0");
}

TEST(AppendIntegerTest, AppendsManyValuesWithoutCorruption)
{
    // The string grows and reallocates while the values are appended: every character of every value must
    // survive.
    std::string out;
    std::string expected;
    for (int32_t value = 0; value < smallRangeLimit; ++value)
    {
        AppendInteger(out, value);
        out += ',';
        expected += ReferenceToString(value);
        expected += ',';
    }
    EXPECT_EQ(out, expected);
}

TEST(AppendIntegerTest, AppendIntegerMatchesIntegerToString)
{
    // AppendInteger() must append exactly the text that IntegerToString() returns, even when the string
    // already holds some text.
    for (int32_t value = -smallRangeLimit; value <= smallRangeLimit; ++value)
    {
        std::string out = "v";
        AppendInteger(out, value);
        EXPECT_EQ(out, "v" + IntegerToString(value)) << "value=" << value;
    }
}

} // unnamed namespace
