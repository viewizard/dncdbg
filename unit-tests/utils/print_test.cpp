// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// utils/print.cpp contains no OS-specific code: GUID and HRESULT come from <pal_mstypes.h>
// (Linux, macOS) or <wtypes.h> (Windows), and both types have the same size and layout on
// every platform, so this single file is built and run on every platform.

#include "utils/print.h"
#include <cstdint>
#include <cstdlib>
#include <gtest/gtest.h>
#include <limits>
#include <vector>

namespace
{

using DNCDbg::FormatHexErrorCode;
using DNCDbg::PrintDouble;
using DNCDbg::PrintFloat;
using DNCDbg::PrintGUID;

// FormatHexErrorCode() prints all 32 bits of an HRESULT, so the tests below assume its size.
static_assert(sizeof(HRESULT) == sizeof(uint32_t), "HRESULT must be 32 bits wide");

// HRESULT is a signed 32-bit LONG, so values with the top bit set (e.g. E_FAIL) are negative.
// The conversion from uint32_t wraps modulo 2^32 on all supported compilers: this is the
// standard rule since C++20 and implementation-defined before it.
HRESULT MakeHResult(uint32_t bits)
{
    return static_cast<HRESULT>(bits);
}

// ---------------------------------------------------------------------------
// PrintGUID
// ---------------------------------------------------------------------------

// A GUID is printed the same way as Guid.ToString() in .NET: Data1 (8 digits), Data2 and Data3
// (4 digits each), then the Data4 bytes as two groups (4 and 12 digits), all in lowercase hex
// and separated by dashes.
constexpr GUID zeroGuid{0x00000000, 0x0000, 0x0000, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}};

// The namespace GUID for DNS names from RFC 4122.
constexpr GUID dnsNamespaceGuid{0x6ba7b810, 0x9dad, 0x11d1, {0x80, 0xb4, 0x00, 0xc0, 0x4f, 0xd4, 0x30, 0xc8}};

// Every bit is set, so every hexadecimal digit is 'f'.
constexpr GUID allBitsSetGuid{0xFFFFFFFF, 0xFFFF, 0xFFFF, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}};

TEST(PrintGUIDTest, ZeroGuidIsAllZeros)
{
    EXPECT_EQ(PrintGUID(zeroGuid), "00000000-0000-0000-0000-000000000000");
}

TEST(PrintGUIDTest, WellKnownGuidIsFormattedInCanonicalForm)
{
    EXPECT_EQ(PrintGUID(dnsNamespaceGuid), "6ba7b810-9dad-11d1-80b4-00c04fd430c8");
}

TEST(PrintGUIDTest, AllBitsSetIsFormattedAsLowercaseHex)
{
    EXPECT_EQ(PrintGUID(allBitsSetGuid), "ffffffff-ffff-ffff-ffff-ffffffffffff");
}

TEST(PrintGUIDTest, HexLettersAreLowercase)
{
    const GUID guid{0xABCDEF01, 0xABCD, 0xEF01, {0xAB, 0xCD, 0xEF, 0x01, 0x23, 0x45, 0x67, 0x89}};
    EXPECT_EQ(PrintGUID(guid), "abcdef01-abcd-ef01-abcd-ef0123456789");
}

TEST(PrintGUIDTest, LeadingZerosArePreservedInEveryGroup)
{
    const GUID guid{0x00000001, 0x0002, 0x0003, {0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b}};
    EXPECT_EQ(PrintGUID(guid), "00000001-0002-0003-0405-060708090a0b");
}

TEST(PrintGUIDTest, SingleDigitByteValuesArePaddedToTwoDigits)
{
    const GUID guid{0x10000000, 0x0100, 0x0010, {0x00, 0x01, 0x0f, 0x10, 0x09, 0x90, 0x0e, 0xe0}};
    EXPECT_EQ(PrintGUID(guid), "10000000-0100-0010-0001-0f1009900ee0");
}

TEST(PrintGUIDTest, OutputIsAlways36CharactersWithDashesAtCanonicalPositions)
{
    const std::vector<GUID> guids{zeroGuid, dnsNamespaceGuid, allBitsSetGuid};
    for (const GUID &guid : guids)
    {
        const std::string text = PrintGUID(guid);
        ASSERT_EQ(text.size(), 36U) << text;
        // The dashes follow the 8th, 12th, 16th and 20th hexadecimal digit.
        EXPECT_EQ(text.at(8), '-') << text;
        EXPECT_EQ(text.at(13), '-') << text;
        EXPECT_EQ(text.at(18), '-') << text;
        EXPECT_EQ(text.at(23), '-') << text;
    }
}

// ---------------------------------------------------------------------------
// PrintFloat / PrintDouble
// ---------------------------------------------------------------------------

template <typename T>
struct FloatingCase
{
    const char *pName;
    T value;
    const char *pExpected;
};

using FloatCase = FloatingCase<float>;
using DoubleCase = FloatingCase<double>;

// The values of the float test cases. The values are named, because the literal of a case is the value that the
// formatting must reproduce in the text of the case.
constexpr float negativeFractionFloat = -2.5F;
constexpr float oneTenthFloat = 0.1F;
constexpr float mixedIntegerAndFractionFloat = 9.9F;
constexpr float multipleFractionDigitsFloat = 123.456F;
constexpr float fractionBelowOneFloat = 0.5F;
constexpr float negativeSmallFixedPointFloat = -0.0001F;
constexpr float roundsToTenFloat = 9.9999999F;
constexpr float roundsToNearestIntegerFloat = 10000000.9F;
constexpr float largeIntegerPartWithFractionFloat = 1000000.9F;
constexpr float largestFixedPointFloat = 1e8F;
constexpr float largestFixedPointWithFractionFloat = 1.5e8F;
constexpr float smallestScientificFloat = 1e9F;
constexpr float smallestScientificWithFractionFloat = 1.5e9F;
constexpr float smallFixedPointFloat = 0.0001F;
constexpr float smallScientificFloat = 0.00001F;
constexpr float smallScientificTwoDigitsFloat = 0.00009F;
constexpr float smallScientificWithFractionFloat = 1.5e-5F;
constexpr float scientificTrailingZerosFloat = 1234560000.0F;

// The values of the double test cases.
constexpr double negativeFractionDouble = -2.5;
constexpr double oneTenthDouble = 0.1;
constexpr double fractionBelowOneDouble = 0.5;
constexpr double negativeSmallFixedPointDouble = -0.0001;
constexpr double repeatingFractionDouble = 1.0 / 3.0;
constexpr double largeIntegerFixedPointDouble = 1.5e10;
constexpr double largestFixedPointDouble = 1e16;
constexpr double largestFixedPointWithFractionDouble = 1.5e16;
constexpr double smallestScientificDouble = 1e17;
constexpr double smallestScientificWithFractionDouble = 1.5e17;
constexpr double smallFixedPointDouble = 0.0001;
constexpr double smallScientificDouble = 0.00001;
constexpr double smallScientificTwoDigitsDouble = 0.00009;
constexpr double smallScientificWithFractionDouble = 1.5e-5;
constexpr double smallFixedPointMultipleFractionDigitsDouble = 0.00012345;
constexpr double scientificTrailingZerosDouble = 123456789012345600.0;

class PrintFloatTest : public ::testing::TestWithParam<FloatCase>
{
};

TEST_P(PrintFloatTest, FormatsValueLikeCSharp)
{
    const FloatCase &testCase = GetParam();
    EXPECT_EQ(PrintFloat(testCase.value), testCase.pExpected);
}

INSTANTIATE_TEST_SUITE_P(
    FloatCases, PrintFloatTest,
    ::testing::Values(
        FloatCase{"Zero", 0.0F, "0"}, FloatCase{"NegativeZero", -0.0F, "-0"}, FloatCase{"One", 1.0F, "1"},
        FloatCase{"NegativeFraction", negativeFractionFloat, "-2.5"},
        FloatCase{"TenthIsShortest", oneTenthFloat, "0.1"}, FloatCase{"IntegerWithTrailingZeros", 100.0F, "100"},
        FloatCase{"MixedIntegerAndFraction", mixedIntegerAndFractionFloat, "9.9"},
        FloatCase{"MultipleFractionDigits", multipleFractionDigitsFloat, "123.456"},
        FloatCase{"FractionBelowOne", fractionBelowOneFloat, "0.5"},
        FloatCase{"NegativeSmallFixedPoint", negativeSmallFixedPointFloat, "-0.0001"},
        // The literals are not representable as a float, so they are printed as the
        // nearest float value.
        FloatCase{"RoundsToTen", roundsToTenFloat, "10"},
        FloatCase{"RoundsToNearestInteger", roundsToNearestIntegerFloat, "10000001"},
        FloatCase{"LargeIntegerPartWithFraction", largeIntegerPartWithFractionFloat, "1000000.9"},
        // Largest fixed-point value: max_digits10 - 1 = 8 is the last fixed exponent.
        FloatCase{"LargestFixedPointValue", largestFixedPointFloat, "100000000"},
        FloatCase{"LargestFixedPointValueWithFraction", largestFixedPointWithFractionFloat, "150000000"},
        // The first values that switch to scientific notation.
        FloatCase{"SmallestScientificPositive", smallestScientificFloat, "1E+09"},
        FloatCase{"SmallestScientificNegative", -smallestScientificFloat, "-1E+09"},
        FloatCase{"SmallestScientificPositiveWithFraction", smallestScientificWithFractionFloat, "1.5E+09"},
        // The smallest fixed-point exponent is -4.
        FloatCase{"SmallFixedPoint", smallFixedPointFloat, "0.0001"},
        FloatCase{"SmallScientific", smallScientificFloat, "1E-05"},
        FloatCase{"SmallScientificTwoDigits", smallScientificTwoDigitsFloat, "9E-05"},
        FloatCase{"SmallScientificWithFraction", smallScientificWithFractionFloat, "1.5E-05"},
        // std::to_chars() renders this value in fixed-point notation with trailing zeros, which
        // must not end up in the mantissa of the scientific notation.
        FloatCase{"TrailingZerosAreDroppedInScientificNotation", scientificTrailingZerosFloat, "1.23456E+09"},
        FloatCase{"MaxFloat", std::numeric_limits<float>::max(), "3.4028235E+38"},
        FloatCase{"LowestFloat", std::numeric_limits<float>::lowest(), "-3.4028235E+38"},
        FloatCase{"SmallestNormal", std::numeric_limits<float>::min(), "1.1754944E-38"},
        FloatCase{"SmallestDenormal", std::numeric_limits<float>::denorm_min(), "1E-45"},
        FloatCase{"QuietNaN", std::numeric_limits<float>::quiet_NaN(), "NaN"},
        FloatCase{"NegativeNaNPrintsAsNaN", -std::numeric_limits<float>::quiet_NaN(), "NaN"},
        FloatCase{"PositiveInfinity", std::numeric_limits<float>::infinity(), "Infinity"},
        FloatCase{"NegativeInfinity", -std::numeric_limits<float>::infinity(), "-Infinity"}),
    [](const ::testing::TestParamInfo<FloatCase> &info) { return info.param.pName; });

class PrintDoubleTest : public ::testing::TestWithParam<DoubleCase>
{
};

TEST_P(PrintDoubleTest, FormatsValueLikeCSharp)
{
    const DoubleCase &testCase = GetParam();
    EXPECT_EQ(PrintDouble(testCase.value), testCase.pExpected);
}

INSTANTIATE_TEST_SUITE_P(
    DoubleCases, PrintDoubleTest,
    ::testing::Values(
        DoubleCase{"Zero", 0.0, "0"}, DoubleCase{"NegativeZero", -0.0, "-0"}, DoubleCase{"One", 1.0, "1"},
        DoubleCase{"NegativeFraction", negativeFractionDouble, "-2.5"},
        DoubleCase{"TenthIsShortest", oneTenthDouble, "0.1"}, DoubleCase{"IntegerWithTrailingZeros", 100.0, "100"},
        DoubleCase{"FractionBelowOne", fractionBelowOneDouble, "0.5"},
        DoubleCase{"NegativeSmallFixedPoint", negativeSmallFixedPointDouble, "-0.0001"},
        // Repeating fraction: the shortest round-trip representation has 16 digits.
        DoubleCase{"RepeatingFraction", repeatingFractionDouble, "0.3333333333333333"},
        DoubleCase{"LargeIntegerFixedPoint", largeIntegerFixedPointDouble, "15000000000"},
        // Largest fixed-point value: max_digits10 - 1 = 16 is the last fixed exponent.
        DoubleCase{"LargestFixedPointValue", largestFixedPointDouble, "10000000000000000"},
        DoubleCase{"LargestFixedPointValueWithFraction", largestFixedPointWithFractionDouble, "15000000000000000"},
        DoubleCase{"SmallestScientificPositive", smallestScientificDouble, "1E+17"},
        DoubleCase{"SmallestScientificNegative", -smallestScientificDouble, "-1E+17"},
        DoubleCase{"SmallestScientificPositiveWithFraction", smallestScientificWithFractionDouble, "1.5E+17"},
        // The smallest fixed-point exponent is -4.
        DoubleCase{"SmallFixedPoint", smallFixedPointDouble, "0.0001"},
        DoubleCase{"SmallScientific", smallScientificDouble, "1E-05"},
        DoubleCase{"SmallScientificTwoDigits", smallScientificTwoDigitsDouble, "9E-05"},
        DoubleCase{"SmallScientificWithFraction", smallScientificWithFractionDouble, "1.5E-05"},
        DoubleCase{"SmallFixedPointMultipleFractionDigits", smallFixedPointMultipleFractionDigitsDouble, "0.00012345"},
        // std::to_chars() renders this value in fixed-point notation with trailing zeros, which
        // must not end up in the mantissa of the scientific notation.
        DoubleCase{"TrailingZerosAreDroppedInScientificNotation", scientificTrailingZerosDouble,
                   "1.234567890123456E+17"},
        DoubleCase{"MaxDouble", std::numeric_limits<double>::max(), "1.7976931348623157E+308"},
        DoubleCase{"LowestDouble", std::numeric_limits<double>::lowest(), "-1.7976931348623157E+308"},
        DoubleCase{"SmallestNormal", std::numeric_limits<double>::min(), "2.2250738585072014E-308"},
        DoubleCase{"SmallestDenormal", std::numeric_limits<double>::denorm_min(), "5E-324"},
        DoubleCase{"QuietNaN", std::numeric_limits<double>::quiet_NaN(), "NaN"},
        DoubleCase{"NegativeNaNPrintsAsNaN", -std::numeric_limits<double>::quiet_NaN(), "NaN"},
        DoubleCase{"PositiveInfinity", std::numeric_limits<double>::infinity(), "Infinity"},
        DoubleCase{"NegativeInfinity", -std::numeric_limits<double>::infinity(), "-Infinity"}),
    [](const ::testing::TestParamInfo<DoubleCase> &info) { return info.param.pName; });

// The printed text is the shortest decimal representation that keeps the value, so parsing the
// whole text back must give the original value.
TEST(PrintFloatingPointTest, FloatOutputRoundTrips)
{
    const std::vector<float> values{
        0.1F,
        1.0F / 3.0F,
        -9.87e-7F,
        123456.789F,
        1234560000.0F,
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::min(),
        std::numeric_limits<float>::denorm_min(),
    };
    for (const float value : values)
    {
        const std::string text = PrintFloat(value);
        char *pEnd = nullptr;
        EXPECT_EQ(std::strtof(text.c_str(), &pEnd), value) << text;
        EXPECT_EQ(pEnd, text.c_str() + text.size()) << text;
    }
}

TEST(PrintFloatingPointTest, DoubleOutputRoundTrips)
{
    const std::vector<double> values{
        0.1,
        1.0 / 3.0,
        -9.87e-7,
        123456.789,
        1e16,
        1e17,
        123456789012345600.0,
        std::numeric_limits<double>::max(),
        std::numeric_limits<double>::min(),
        std::numeric_limits<double>::denorm_min(),
    };
    for (const double value : values)
    {
        const std::string text = PrintDouble(value);
        char *pEnd = nullptr;
        EXPECT_EQ(std::strtod(text.c_str(), &pEnd), value) << text;
        EXPECT_EQ(pEnd, text.c_str() + text.size()) << text;
    }
}

// ---------------------------------------------------------------------------
// FormatHexErrorCode
// ---------------------------------------------------------------------------

struct HResultCase
{
    const char *pName;
    uint32_t bits;
    const char *pExpected;
};

class FormatHexErrorCodeTest : public ::testing::TestWithParam<HResultCase>
{
};

TEST_P(FormatHexErrorCodeTest, FormatsAsEightDigitLowercaseHex)
{
    const HResultCase &testCase = GetParam();
    EXPECT_EQ(FormatHexErrorCode(MakeHResult(testCase.bits)), testCase.pExpected);
}

INSTANTIATE_TEST_SUITE_P(HResultCases, FormatHexErrorCodeTest,
                         ::testing::Values(HResultCase{"SOk", 0x00000000, "0x00000000"},
                                           HResultCase{"LowestBitOnly", 0x00000001, "0x00000001"},
                                           HResultCase{"SmallValueKeepsLeadingZeros", 0x0000000A, "0x0000000a"},
                                           HResultCase{"SCanExitConstant", 0x00777001, "0x00777001"},
                                           HResultCase{"EFail", 0x80004005, "0x80004005"},
                                           HResultCase{"EAccessDenied", 0x80070005, "0x80070005"},
                                           HResultCase{"MinimumNegativeValue", 0x80000000, "0x80000000"},
                                           HResultCase{"MaximumPositiveValue", 0x7FFFFFFF, "0x7fffffff"},
                                           HResultCase{"AllBitsSetIsNegativeOne", 0xFFFFFFFF, "0xffffffff"},
                                           HResultCase{"MixedDigitsAreLowercase", 0xDEADBEEF, "0xdeadbeef"}),
                         [](const ::testing::TestParamInfo<HResultCase> &info) { return info.param.pName; });

TEST(FormatHexErrorCodeTest, NegativeHResultMatchesItsBitPattern)
{
    // E_FAIL is -2147467259 as a signed HRESULT; the output shows the raw bits.
    const HRESULT eFail = MakeHResult(0x80004005);
    EXPECT_LT(eFail, 0);
    EXPECT_EQ(FormatHexErrorCode(eFail), "0x80004005");
}

TEST(FormatHexErrorCodeTest, OutputIsAlways10CharactersWithHexPrefix)
{
    const std::vector<uint32_t> bitsValues{0x00000000U, 0x0000000AU, 0x80004005U, 0xFFFFFFFFU};
    for (const uint32_t bits : bitsValues)
    {
        const std::string text = FormatHexErrorCode(MakeHResult(bits));
        ASSERT_EQ(text.size(), 10U) << text;
        EXPECT_EQ(text.substr(0, 2), "0x") << text;
    }
}

} // unnamed namespace
