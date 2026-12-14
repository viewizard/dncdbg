// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// utils/print.cpp contains no OS-specific code. GUID and HRESULT come from pal_mstypes.h
// (Linux, macOS) or wtypes.h (Windows), and both have the same size and layout there,
// so this single file is built and run on every platform.

#include "utils/print.h"
#include <cstdint>
#include <cstdlib>
#include <gtest/gtest.h>
#include <limits>
#include <string>
#include <vector>

namespace
{

// HRESULT is a signed 32-bit LONG, so values with the top bit set (e.g. E_FAIL) are negative.
// The conversion from uint32_t wraps modulo 2^32 on all supported compilers (C++20 makes this
// the standard rule); it is only implementation-defined before C++20.
HRESULT MakeHResult(uint32_t bits)
{
    return static_cast<HRESULT>(bits);
}

// ---------------------------------------------------------------------------
// PrintGUID
// ---------------------------------------------------------------------------

TEST(PrintGUIDTest, ZeroGuidIsAllZeros)
{
    const GUID guid{0x00000000, 0x0000, 0x0000, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}};
    EXPECT_EQ(dncdbg::PrintGUID(guid), "00000000-0000-0000-0000-000000000000");
}

TEST(PrintGUIDTest, WellKnownGuidIsFormattedInCanonicalForm)
{
    // The namespace GUID for DNS names from RFC 4122.
    const GUID guid{0x6ba7b810, 0x9dad, 0x11d1, {0x80, 0xb4, 0x00, 0xc0, 0x4f, 0xd4, 0x30, 0xc8}};
    EXPECT_EQ(dncdbg::PrintGUID(guid), "6ba7b810-9dad-11d1-80b4-00c04fd430c8");
}

TEST(PrintGUIDTest, AllBitsSetIsFormattedAsLowercaseHex)
{
    const GUID guid{0xFFFFFFFF, 0xFFFF, 0xFFFF, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}};
    EXPECT_EQ(dncdbg::PrintGUID(guid), "ffffffff-ffff-ffff-ffff-ffffffffffff");
}

TEST(PrintGUIDTest, HexLettersAreLowercase)
{
    const GUID guid{0xABCDEF01, 0xABCD, 0xEF01, {0xAB, 0xCD, 0xEF, 0x01, 0x23, 0x45, 0x67, 0x89}};
    EXPECT_EQ(dncdbg::PrintGUID(guid), "abcdef01-abcd-ef01-abcd-ef0123456789");
}

TEST(PrintGUIDTest, LeadingZerosArePreservedInEveryGroup)
{
    const GUID guid{0x00000001, 0x0002, 0x0003, {0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b}};
    EXPECT_EQ(dncdbg::PrintGUID(guid), "00000001-0002-0003-0405-060708090a0b");
}

TEST(PrintGUIDTest, SingleDigitByteValuesArePaddedToTwoDigits)
{
    const GUID guid{0x10000000, 0x0100, 0x0010, {0x00, 0x01, 0x0f, 0x10, 0x09, 0x90, 0x0e, 0xe0}};
    EXPECT_EQ(dncdbg::PrintGUID(guid), "10000000-0100-0010-0001-0f1009900ee0");
}

TEST(PrintGUIDTest, OutputIsAlways36Characters)
{
    const GUID guid{0x00000000, 0x0000, 0x0000, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}};
    EXPECT_EQ(dncdbg::PrintGUID(guid).size(), 36U);
}

// ---------------------------------------------------------------------------
// PrintFloat / PrintDouble
// ---------------------------------------------------------------------------

template <typename T>
struct FloatingCase
{
    const char *name;
    T value;
    const char *expected;
};

using FloatCase = FloatingCase<float>;
using DoubleCase = FloatingCase<double>;

class PrintFloatTest : public ::testing::TestWithParam<FloatCase>
{
};

TEST_P(PrintFloatTest, FormatsValueLikeCSharp)
{
    const FloatCase &testCase = GetParam();
    EXPECT_EQ(dncdbg::PrintFloat(testCase.value), testCase.expected);
}

INSTANTIATE_TEST_SUITE_P(
    FloatCases, PrintFloatTest,
    ::testing::Values(FloatCase{"Zero", 0.0f, "0"}, FloatCase{"NegativeZero", -0.0f, "-0"}, FloatCase{"One", 1.0f, "1"},
                      FloatCase{"NegativeFraction", -2.5f, "-2.5"}, FloatCase{"TenthIsShortest", 0.1f, "0.1"},
                      FloatCase{"IntegerWithTrailingZeros", 100.0f, "100"},
                      FloatCase{"MixedIntegerAndFraction", 9.9f, "9.9"},
                      FloatCase{"MultipleFractionDigits", 123.456f, "123.456"},
                      // Largest fixed-point float: max_digits10 - 1 = 8 is the last fixed exponent.
                      FloatCase{"LargestFixedPointValue", 1e8f, "100000000"},
                      // The first values that switch to scientific notation.
                      FloatCase{"SmallestScientificPositive", 1e9f, "1E+09"},
                      FloatCase{"SmallestScientificNegative", -1e9f, "-1E+09"},
                      // Smallest fixed-point exponent is -4.
                      FloatCase{"SmallFixedPoint", 0.0001f, "0.0001"}, FloatCase{"SmallScientific", 0.00001f, "1E-05"},
                      FloatCase{"SmallScientificTwoDigits", 0.00009f, "9E-05"},
                      FloatCase{"MaxFloat", std::numeric_limits<float>::max(), "3.4028235E+38"},
                      FloatCase{"LowestFloat", std::numeric_limits<float>::lowest(), "-3.4028235E+38"},
                      FloatCase{"SmallestNormal", std::numeric_limits<float>::min(), "1.1754944E-38"},
                      FloatCase{"SmallestDenormal", std::numeric_limits<float>::denorm_min(), "1E-45"},
                      FloatCase{"QuietNaN", std::numeric_limits<float>::quiet_NaN(), "NaN"},
                      FloatCase{"NegativeNaNPrintsAsNaN", -std::numeric_limits<float>::quiet_NaN(), "NaN"},
                      FloatCase{"PositiveInfinity", std::numeric_limits<float>::infinity(), "Infinity"},
                      FloatCase{"NegativeInfinity", -std::numeric_limits<float>::infinity(), "-Infinity"}),
    [](const ::testing::TestParamInfo<FloatCase> &info)
    {
        return info.param.name;
    });

class PrintDoubleTest : public ::testing::TestWithParam<DoubleCase>
{
};

TEST_P(PrintDoubleTest, FormatsValueLikeCSharp)
{
    const DoubleCase &testCase = GetParam();
    EXPECT_EQ(dncdbg::PrintDouble(testCase.value), testCase.expected);
}

INSTANTIATE_TEST_SUITE_P(
    DoubleCases, PrintDoubleTest,
    ::testing::Values(DoubleCase{"Zero", 0.0, "0"}, DoubleCase{"NegativeZero", -0.0, "-0"}, DoubleCase{"One", 1.0, "1"},
                      DoubleCase{"NegativeFraction", -2.5, "-2.5"}, DoubleCase{"TenthIsShortest", 0.1, "0.1"},
                      DoubleCase{"IntegerWithTrailingZeros", 100.0, "100"},
                      // Repeating fraction: the shortest round-trip representation has 16 digits.
                      DoubleCase{"RepeatingFraction", 1.0 / 3.0, "0.3333333333333333"},
                      DoubleCase{"LargeIntegerFixedPoint", 1.5e10, "15000000000"},
                      // Largest fixed-point double: max_digits10 - 1 = 16 is the last fixed exponent.
                      DoubleCase{"LargestFixedPointValue", 1e16, "10000000000000000"},
                      DoubleCase{"SmallestScientificPositive", 1e17, "1E+17"},
                      DoubleCase{"SmallestScientificNegative", -1e17, "-1E+17"},
                      // Smallest fixed-point exponent is -4.
                      DoubleCase{"SmallFixedPoint", 0.0001, "0.0001"}, DoubleCase{"SmallScientific", 0.00001, "1E-05"},
                      DoubleCase{"SmallScientificTwoDigits", 0.00009, "9E-05"},
                      DoubleCase{"MaxDouble", std::numeric_limits<double>::max(), "1.7976931348623157E+308"},
                      DoubleCase{"LowestDouble", std::numeric_limits<double>::lowest(), "-1.7976931348623157E+308"},
                      DoubleCase{"SmallestNormal", std::numeric_limits<double>::min(), "2.2250738585072014E-308"},
                      DoubleCase{"SmallestDenormal", std::numeric_limits<double>::denorm_min(), "5E-324"},
                      DoubleCase{"QuietNaN", std::numeric_limits<double>::quiet_NaN(), "NaN"},
                      DoubleCase{"NegativeNaNPrintsAsNaN", -std::numeric_limits<double>::quiet_NaN(), "NaN"},
                      DoubleCase{"PositiveInfinity", std::numeric_limits<double>::infinity(), "Infinity"},
                      DoubleCase{"NegativeInfinity", -std::numeric_limits<double>::infinity(), "-Infinity"}),
    [](const ::testing::TestParamInfo<DoubleCase> &info)
    {
        return info.param.name;
    });

// The output is the shortest string that round-trips, so parsing it back gives the same value.
TEST(PrintFloatingPointTest, FloatOutputRoundTrips)
{
    const std::vector<float> values{
        0.1f,
        1.0f / 3.0f,
        -9.87e-7f,
        123456.789f,
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::min(),
        std::numeric_limits<float>::denorm_min(),
    };
    for (const float value : values)
    {
        const std::string text = dncdbg::PrintFloat(value);
        EXPECT_EQ(std::strtof(text.c_str(), nullptr), value) << text;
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
        std::numeric_limits<double>::max(),
        std::numeric_limits<double>::min(),
        std::numeric_limits<double>::denorm_min(),
    };
    for (const double value : values)
    {
        const std::string text = dncdbg::PrintDouble(value);
        EXPECT_EQ(std::strtod(text.c_str(), nullptr), value) << text;
    }
}

// ---------------------------------------------------------------------------
// FormatHexErrorCode
// ---------------------------------------------------------------------------

struct HResultCase
{
    const char *name;
    uint32_t bits;
    const char *expected;
};

class FormatHexErrorCodeTest : public ::testing::TestWithParam<HResultCase>
{
};

TEST_P(FormatHexErrorCodeTest, FormatsAsEightDigitLowercaseHex)
{
    const HResultCase &testCase = GetParam();
    EXPECT_EQ(dncdbg::FormatHexErrorCode(MakeHResult(testCase.bits)), testCase.expected);
}

INSTANTIATE_TEST_SUITE_P(HResultCases, FormatHexErrorCodeTest,
                         ::testing::Values(HResultCase{"SOk", 0x00000000, "0x00000000"},
                                           HResultCase{"SmallValueKeepsLeadingZeros", 0x0000000A, "0x0000000a"},
                                           HResultCase{"SCanExitConstant", 0x00777001, "0x00777001"},
                                           HResultCase{"EFail", 0x80004005, "0x80004005"},
                                           HResultCase{"EAccessDenied", 0x80070005, "0x80070005"},
                                           HResultCase{"MinimumNegativeValue", 0x80000000, "0x80000000"},
                                           HResultCase{"MaximumPositiveValue", 0x7FFFFFFF, "0x7fffffff"},
                                           HResultCase{"AllBitsSetIsNegativeOne", 0xFFFFFFFF, "0xffffffff"},
                                           HResultCase{"MixedDigitsAreLowercase", 0xDEADBEEF, "0xdeadbeef"}),
                         [](const ::testing::TestParamInfo<HResultCase> &info)
                         {
                             return info.param.name;
                         });

TEST(FormatHexErrorCodeTest, NegativeHResultMatchesItsBitPattern)
{
    // E_FAIL is -2147467259 as a signed HRESULT; the output shows the raw bits.
    const HRESULT eFail = MakeHResult(0x80004005);
    EXPECT_LT(eFail, 0);
    EXPECT_EQ(dncdbg::FormatHexErrorCode(eFail), "0x80004005");
}

TEST(FormatHexErrorCodeTest, OutputIsAlways10Characters)
{
    EXPECT_EQ(dncdbg::FormatHexErrorCode(MakeHResult(0x00000000)).size(), 10U);
    EXPECT_EQ(dncdbg::FormatHexErrorCode(MakeHResult(0x80004005)).size(), 10U);
}

} // unnamed namespace
