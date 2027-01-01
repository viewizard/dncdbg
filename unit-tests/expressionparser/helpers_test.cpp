// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Numeric literal and predefined type helpers of the expression parser (src/expressionparser/helpers.cpp).
// The helpers use only <cor.h> and the standard library, so this file is built and run on every platform.
//
// DetermineNumericTypeAndData() converts the text of a C# numeric literal into a CorElementType and the raw
// bytes of its value. The integer cases follow the C# rules for the type of an integer literal: the literal
// suffix and the value decide which of int, uint, long and ulong holds the value. The real cases follow the
// C# real literal suffixes: `F` for float, `D` for double, `M` for System.Decimal, and double without a suffix.
// ParsePredefinedType() maps a C# predefined type keyword to its CorElementType.

#include "expressionparser/helpers.h"
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <limits>

namespace
{

using DNCDbg::Parser::DetermineNumericTypeAndData;
using DNCDbg::Parser::ParsePredefinedType;

// The in-memory layout of System.Decimal: the flags word, then the 96-bit mantissa as the high, low
// and middle 32-bit words, in the same order as the System.Decimal fields.
struct DecimalBits
{
    uint32_t flags = 0;
    uint32_t hi = 0;
    uint32_t lo = 0;
    uint32_t mid = 0;
};

// Number of bytes of a System.Decimal value: the flags word and the 96-bit mantissa.
constexpr size_t decimalSize = sizeof(DecimalBits);

// The scale occupies bits 16-23 of the flags word, the sign is bit 31.
constexpr uint32_t decimalScaleShift = 16;
constexpr uint32_t decimalSignBit = 1U << 31;

// Initial content of the value buffer of a failing conversion. A write into the buffer changes these bytes,
// and the test detects it.
constexpr uint8_t sentinelByte = 0xAA;

// Values of the integer literals of the tests. The type of a C# integer literal depends on the boundaries
// of int, uint, long and ulong, so the boundary values are named here.
constexpr int32_t sampleValue = 42;
constexpr int32_t binarySampleValue = 0b1010;
constexpr int32_t millionValue = 1000000;
constexpr uint32_t byteValue = 0xFF;
constexpr uint32_t binaryPattern = 0b10101010;
constexpr uint32_t firstUint32Value = 0x80000000U;           // int32.MaxValue + 1
constexpr int64_t firstInt64Value = 0x100000000LL;           // uint32.MaxValue + 1
constexpr uint64_t firstUint64Value = 0x8000000000000000ULL; // int64.MaxValue + 1

// Number of binary digits of the boundary literals: the zeros after the leading one of 2^31 and 2^63, all
// ones of uint32.MaxValue and uint64.MaxValue, and one digit more than uint64.MaxValue holds.
constexpr size_t firstUint32Digits = 31;
constexpr size_t uint32Digits = 32;
constexpr size_t firstUint64Digits = 63;
constexpr size_t uint64Digits = 64;
constexpr size_t uint64OverflowDigits = 65;

// Maximum scale of System.Decimal: the number of digits after the decimal point.
constexpr uint32_t maxDecimalScale = 28;
constexpr size_t maxDecimalScaleZeros = maxDecimalScale - 1;
constexpr size_t tooLargeDecimalScaleZeros = maxDecimalScale;

// Values of the decimal literals of the tests: the scale of the literal and the words of its 96-bit mantissa.
constexpr uint32_t decimalScaleOne = 1;
constexpr uint32_t decimalScaleTwo = 2;
constexpr uint32_t decimalScaleThree = 3;
constexpr uint32_t mantissaFive = 5;
constexpr uint32_t mantissaFifteen = 15;
constexpr uint32_t mantissaOneHundredFifty = 150;
constexpr uint32_t mantissaWordMax = 0xFFFFFFFFU;
constexpr uint32_t mantissaHi = 0x27E41B32U;
constexpr uint32_t mantissaLo = 0x6E398115U;
constexpr uint32_t mantissaMid = 0x46BEC9B1U;

// Values of the real literals of the tests: the value that the converted literal must hold.
constexpr double oneAndHalf = 1.5;
constexpr double half = 0.5;
constexpr double oneThousand = 1000.0;
constexpr double fifteenThousandths = 0.015;
constexpr double oneHundredFifty = 150.0;
constexpr double tenAndHalf = 10.5;
constexpr double oneAndFiftyFive = 1.55;
constexpr float oneAndHalfFloat = 1.5F;
constexpr float halfFloat = 0.5F;
constexpr float oneThousandFloat = 1000.0F;
constexpr float fifteenThousandthsFloat = 0.015F;
constexpr float oneTenthFloat = 0.1F;
constexpr float tenAndHalfFloat = 10.5F;

// A predefined type keyword and the element type it maps to.
struct PredefinedTypeCase
{
    std::string_view typeName;
    CorElementType elemType;
};

// Result of a DetermineNumericTypeAndData() call: the status, the resolved element type, the raw bytes
// of the value and the diagnostic output.
struct NumericResult
{
    HRESULT hr = E_FAIL;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    std::vector<uint8_t> data;
    std::string output;
};

// Runs DetermineNumericTypeAndData() with the real literal flag of the literal kind under test.
NumericResult Determine(std::string_view text, bool realLiteral)
{
    NumericResult result;
    result.hr = DetermineNumericTypeAndData(text, realLiteral, result.elemType, result.data, result.output);
    return result;
}

// Reads a value of type T from the raw bytes of a successful conversion, and fails the test if the
// byte count does not match the size of T.
template <typename T>
T ReadValue(const NumericResult &result, std::string_view text)
{
    EXPECT_EQ(result.data.size(), sizeof(T)) << "text: " << text;
    T value{};
    if (result.data.size() == sizeof(T))
    {
        std::memcpy(&value, result.data.data(), sizeof(T));
    }
    return value;
}

// Checks a successful integer literal conversion: the status, the element type and the stored value.
template <typename T>
void ExpectInteger(std::string_view text, CorElementType expectedType, T expectedValue)
{
    const NumericResult result = Determine(text, false);
    ASSERT_EQ(result.hr, S_OK) << "text: " << text << ", output: " << result.output;
    EXPECT_EQ(result.elemType, expectedType) << "text: " << text;
    EXPECT_EQ(ReadValue<T>(result, text), expectedValue) << "text: " << text;
    EXPECT_TRUE(result.output.empty()) << "text: " << text;
}

// Checks a successful single-precision literal conversion.
void ExpectSingle(std::string_view text, float expectedValue)
{
    const NumericResult result = Determine(text, true);
    ASSERT_EQ(result.hr, S_OK) << "text: " << text << ", output: " << result.output;
    EXPECT_EQ(result.elemType, ELEMENT_TYPE_R4) << "text: " << text;
    EXPECT_FLOAT_EQ(ReadValue<float>(result, text), expectedValue) << "text: " << text;
    EXPECT_TRUE(result.output.empty()) << "text: " << text;
}

// Checks a successful double-precision literal conversion.
void ExpectDouble(std::string_view text, double expectedValue)
{
    const NumericResult result = Determine(text, true);
    ASSERT_EQ(result.hr, S_OK) << "text: " << text << ", output: " << result.output;
    EXPECT_EQ(result.elemType, ELEMENT_TYPE_R8) << "text: " << text;
    EXPECT_DOUBLE_EQ(ReadValue<double>(result, text), expectedValue) << "text: " << text;
    EXPECT_TRUE(result.output.empty()) << "text: " << text;
}

// Checks a successful System.Decimal literal conversion: the scale and the sign in the flags word,
// and the three 32-bit words of the mantissa.
void ExpectDecimal(std::string_view text, uint32_t expectedScale, bool expectedNegative, uint32_t expectedHi,
                   uint32_t expectedLo, uint32_t expectedMid)
{
    const NumericResult result = Determine(text, true);
    ASSERT_EQ(result.hr, S_OK) << "text: " << text << ", output: " << result.output;
    EXPECT_EQ(result.elemType, ELEMENT_TYPE_VALUETYPE) << "text: " << text;

    ASSERT_EQ(result.data.size(), decimalSize) << "text: " << text;
    DecimalBits bits;
    std::memcpy(&bits, result.data.data(), decimalSize);

    const uint32_t expectedFlags = (expectedScale << decimalScaleShift) | (expectedNegative ? decimalSignBit : 0U);
    EXPECT_EQ(bits.flags, expectedFlags) << "text: " << text;
    EXPECT_EQ(bits.hi, expectedHi) << "text: " << text;
    EXPECT_EQ(bits.lo, expectedLo) << "text: " << text;
    EXPECT_EQ(bits.mid, expectedMid) << "text: " << text;
    EXPECT_TRUE(result.output.empty()) << "text: " << text;
}

// Checks a failed conversion: the status and the diagnostic message. The element type and the value
// bytes must be left untouched, so that a caller cannot mistake a partial result for a valid one.
void ExpectFailure(std::string_view text, bool realLiteral, std::string_view expectedOutput)
{
    CorElementType elemType = ELEMENT_TYPE_MAX;
    std::vector<uint8_t> data(decimalSize, sentinelByte);
    std::string output;

    const HRESULT hr = DetermineNumericTypeAndData(text, realLiteral, elemType, data, output);
    EXPECT_EQ(hr, E_INVALIDARG) << "text: [" << text << "], output: " << output;
    EXPECT_EQ(output, expectedOutput) << "text: [" << text << "]";
    EXPECT_EQ(elemType, ELEMENT_TYPE_MAX) << "text: [" << text << "]";
    EXPECT_EQ(data, std::vector<uint8_t>(decimalSize, sentinelByte)) << "text: [" << text << "]";
}

// Result of a ParsePredefinedType() call: the status, the resolved element type and the diagnostic output.
struct PredefinedTypeResult
{
    HRESULT hr = E_FAIL;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    std::string output;
};

// Runs ParsePredefinedType() with fresh output variables.
PredefinedTypeResult ParsePredefined(std::string_view typeName)
{
    PredefinedTypeResult result;
    result.hr = ParsePredefinedType(typeName, result.elemType, result.output);
    return result;
}

// -----------------------------------------------------------------------------
// Integer literals: the type is the first of int, uint, long, ulong that holds the value
// -----------------------------------------------------------------------------

TEST(NumericLiteralTest, IntegerValueUsesTheFirstTypeThatFits)
{
    ExpectInteger("0", ELEMENT_TYPE_I4, int32_t{0});
    ExpectInteger("42", ELEMENT_TYPE_I4, int32_t{sampleValue});
    ExpectInteger("2147483647", ELEMENT_TYPE_I4, std::numeric_limits<int32_t>::max());
    // The C# rules list uint before long, so an unsuffixed literal above int.MaxValue is uint.
    ExpectInteger("2147483648", ELEMENT_TYPE_U4, uint32_t{firstUint32Value});
    ExpectInteger("4294967295", ELEMENT_TYPE_U4, std::numeric_limits<uint32_t>::max());
    ExpectInteger("4294967296", ELEMENT_TYPE_I8, int64_t{firstInt64Value});
    ExpectInteger("9223372036854775807", ELEMENT_TYPE_I8, std::numeric_limits<int64_t>::max());
    ExpectInteger("9223372036854775808", ELEMENT_TYPE_U8, uint64_t{firstUint64Value});
    ExpectInteger("18446744073709551615", ELEMENT_TYPE_U8, std::numeric_limits<uint64_t>::max());
}

TEST(NumericLiteralTest, IntegerValueAboveUInt64IsRejected)
{
    ExpectFailure("18446744073709551616", false, "Conversion error: value is too large.");
}

TEST(NumericLiteralTest, UnsignedSuffixStartsAtUInt32)
{
    ExpectInteger("0U", ELEMENT_TYPE_U4, uint32_t{0});
    ExpectInteger("42U", ELEMENT_TYPE_U4, uint32_t{sampleValue});
    ExpectInteger("2147483647U", ELEMENT_TYPE_U4, uint32_t{std::numeric_limits<int32_t>::max()});
    ExpectInteger("4294967295U", ELEMENT_TYPE_U4, std::numeric_limits<uint32_t>::max());
    ExpectInteger("4294967296U", ELEMENT_TYPE_U8, uint64_t{firstInt64Value});
    ExpectInteger("18446744073709551615U", ELEMENT_TYPE_U8, std::numeric_limits<uint64_t>::max());
}

TEST(NumericLiteralTest, LongSuffixStartsAtInt64)
{
    ExpectInteger("0L", ELEMENT_TYPE_I8, int64_t{0});
    ExpectInteger("42L", ELEMENT_TYPE_I8, int64_t{sampleValue});
    ExpectInteger("2147483648L", ELEMENT_TYPE_I8, int64_t{firstUint32Value});
    ExpectInteger("9223372036854775807L", ELEMENT_TYPE_I8, std::numeric_limits<int64_t>::max());
    ExpectInteger("9223372036854775808L", ELEMENT_TYPE_U8, uint64_t{firstUint64Value});
    ExpectInteger("18446744073709551615L", ELEMENT_TYPE_U8, std::numeric_limits<uint64_t>::max());
}

TEST(NumericLiteralTest, UnsignedLongSuffixIsAlwaysUInt64)
{
    ExpectInteger("0UL", ELEMENT_TYPE_U8, uint64_t{0});
    ExpectInteger("1UL", ELEMENT_TYPE_U8, uint64_t{1});
    ExpectInteger("42UL", ELEMENT_TYPE_U8, uint64_t{sampleValue});
    ExpectInteger("18446744073709551615UL", ELEMENT_TYPE_U8, std::numeric_limits<uint64_t>::max());
}

TEST(NumericLiteralTest, SuffixLettersAreAcceptedInAnyOrderAndCase)
{
    ExpectInteger("42LU", ELEMENT_TYPE_U8, uint64_t{sampleValue});
    ExpectInteger("42ul", ELEMENT_TYPE_U8, uint64_t{sampleValue});
    ExpectInteger("42lu", ELEMENT_TYPE_U8, uint64_t{sampleValue});
    ExpectInteger("42u", ELEMENT_TYPE_U4, uint32_t{sampleValue});
    ExpectInteger("42l", ELEMENT_TYPE_I8, int64_t{sampleValue});
}

// -----------------------------------------------------------------------------
// Hexadecimal and binary integer literals
// -----------------------------------------------------------------------------

TEST(NumericLiteralTest, HexadecimalLiteralUsesTheFirstTypeThatFits)
{
    ExpectInteger("0x2A", ELEMENT_TYPE_I4, int32_t{sampleValue});
    ExpectInteger("0X2a", ELEMENT_TYPE_I4, int32_t{sampleValue});
    ExpectInteger("0x7FFFFFFF", ELEMENT_TYPE_I4, std::numeric_limits<int32_t>::max());
    ExpectInteger("0x80000000", ELEMENT_TYPE_U4, uint32_t{firstUint32Value});
    ExpectInteger("0xFFFFFFFF", ELEMENT_TYPE_U4, std::numeric_limits<uint32_t>::max());
    ExpectInteger("0x100000000", ELEMENT_TYPE_I8, int64_t{firstInt64Value});
    ExpectInteger("0x7FFFFFFFFFFFFFFF", ELEMENT_TYPE_I8, std::numeric_limits<int64_t>::max());
    ExpectInteger("0x8000000000000000", ELEMENT_TYPE_U8, uint64_t{firstUint64Value});
    ExpectInteger("0xFFFFFFFFFFFFFFFF", ELEMENT_TYPE_U8, std::numeric_limits<uint64_t>::max());
}

TEST(NumericLiteralTest, HexadecimalLiteralWithSuffix)
{
    ExpectInteger("0xFFU", ELEMENT_TYPE_U4, uint32_t{byteValue});
    ExpectInteger("0xFFL", ELEMENT_TYPE_I8, int64_t{byteValue});
    ExpectInteger("0xFFUL", ELEMENT_TYPE_U8, uint64_t{byteValue});
    ExpectInteger("0XFFul", ELEMENT_TYPE_U8, uint64_t{byteValue});
}

TEST(NumericLiteralTest, BinaryLiteralUsesTheFirstTypeThatFits)
{
    ExpectInteger("0b0", ELEMENT_TYPE_I4, int32_t{0});
    ExpectInteger("0b1010", ELEMENT_TYPE_I4, int32_t{binarySampleValue});
    ExpectInteger("0B1010", ELEMENT_TYPE_I4, int32_t{binarySampleValue});

    // 2^31 is above int.MaxValue, so an unsuffixed binary literal of that value is uint.
    ExpectInteger("0b1" + std::string(firstUint32Digits, '0'), ELEMENT_TYPE_U4, uint32_t{firstUint32Value});
    ExpectInteger("0b" + std::string(uint32Digits, '1'), ELEMENT_TYPE_U4, std::numeric_limits<uint32_t>::max());
    ExpectInteger("0b1" + std::string(firstUint64Digits, '0'), ELEMENT_TYPE_U8, uint64_t{firstUint64Value});
    ExpectInteger("0b" + std::string(uint64Digits, '1'), ELEMENT_TYPE_U8, std::numeric_limits<uint64_t>::max());
}

TEST(NumericLiteralTest, BinaryLiteralWithSuffix)
{
    ExpectInteger("0b10U", ELEMENT_TYPE_U4, uint32_t{2});
    ExpectInteger("0b10L", ELEMENT_TYPE_I8, int64_t{2});
    ExpectInteger("0b10UL", ELEMENT_TYPE_U8, uint64_t{2});
}

TEST(NumericLiteralTest, BinaryValueAboveUInt64IsRejected)
{
    ExpectFailure("0b" + std::string(uint64OverflowDigits, '1'), false, "Conversion error: value is too large.");
}

// -----------------------------------------------------------------------------
// Digit separators and invalid integer literals
// -----------------------------------------------------------------------------

TEST(NumericLiteralTest, DigitSeparatorsAreIgnored)
{
    ExpectInteger("1_000_000", ELEMENT_TYPE_I4, int32_t{millionValue});
    ExpectInteger("0x_F_F", ELEMENT_TYPE_I4, int32_t{byteValue});
    ExpectInteger("0b1010_1010", ELEMENT_TYPE_I4, int32_t{binaryPattern});
    ExpectInteger("1_0U", ELEMENT_TYPE_U4, uint32_t{binarySampleValue});
    ExpectInteger("1_0L", ELEMENT_TYPE_I8, int64_t{binarySampleValue});
}

TEST(NumericLiteralTest, InvalidIntegerLiteralIsRejected)
{
    ExpectFailure("", false, "Conversion error: empty numeric literal.");
    // A literal of digit separators only is empty after the separators are dropped.
    ExpectFailure("_", false, "Conversion error: empty numeric literal.");
    ExpectFailure("abc", false, "Conversion error: invalid integer literal.");
    ExpectFailure("12A", false, "Conversion error: invalid integer literal.");
    ExpectFailure("1.5", false, "Conversion error: invalid integer literal.");
    ExpectFailure("1e5", false, "Conversion error: invalid integer literal.");
    ExpectFailure("1,5", false, "Conversion error: invalid integer literal.");
    ExpectFailure("0x", false, "Conversion error: invalid integer literal.");
    ExpectFailure("0x1G", false, "Conversion error: invalid integer literal.");
    ExpectFailure("0x1.0", false, "Conversion error: invalid integer literal.");
    ExpectFailure("0b2", false, "Conversion error: invalid integer literal.");
    ExpectFailure("U", false, "Conversion error: invalid integer literal.");
    ExpectFailure("L", false, "Conversion error: invalid integer literal.");
    ExpectFailure("UL", false, "Conversion error: invalid integer literal.");
    ExpectFailure("1UU", false, "Conversion error: invalid integer literal.");
    ExpectFailure("1LL", false, "Conversion error: invalid integer literal.");
}

TEST(NumericLiteralTest, IntegerLiteralTextHasNoSign)
{
    // In C# the sign belongs to the unary minus operator, so the text of an integer literal never has one.
    ExpectFailure("-1", false, "Conversion error: invalid integer literal.");
    ExpectFailure("+1", false, "Conversion error: invalid integer literal.");
}

// -----------------------------------------------------------------------------
// Real literals: double by default, `F` for float, `D` for double, `M` for System.Decimal
// -----------------------------------------------------------------------------

TEST(NumericLiteralTest, DoubleIsTheDefaultRealLiteralType)
{
    ExpectDouble("0.0", 0.0);
    ExpectDouble("1.5", oneAndHalf);
    ExpectDouble(".5", half);
    ExpectDouble("1e3", oneThousand);
    ExpectDouble("1E3", oneThousand);
    ExpectDouble("1.5e-2", fifteenThousandths);
    ExpectDouble("1.5E+2", oneHundredFifty);
    ExpectDouble("1.5D", oneAndHalf);
    ExpectDouble("1.5d", oneAndHalf);
    ExpectDouble("1D", 1.0);
    ExpectDouble("1e3D", oneThousand);
    ExpectDouble("1_0.5", tenAndHalf);
    ExpectDouble("1.5_5", oneAndFiftyFive);
    ExpectDouble("1.7976931348623157e308", std::numeric_limits<double>::max());
}

TEST(NumericLiteralTest, FloatSuffixGivesSingle)
{
    ExpectSingle("1.5F", oneAndHalfFloat);
    ExpectSingle("1.5f", oneAndHalfFloat);
    ExpectSingle("1F", 1.0F);
    ExpectSingle(".5f", halfFloat);
    ExpectSingle("1e3F", oneThousandFloat);
    ExpectSingle("1.5e-2F", fifteenThousandthsFloat);
    ExpectSingle("0.1F", oneTenthFloat);
    ExpectSingle("1_0.5F", tenAndHalfFloat);
    ExpectSingle("3.4028235e38F", std::numeric_limits<float>::max());
}

TEST(NumericLiteralTest, RealLiteralOutOfRangeIsRejected)
{
    ExpectFailure("1e309", true, "Conversion error: value is out of range for a double.");
    ExpectFailure("1e39F", true, "Conversion error: value is out of range for a float.");
}

TEST(NumericLiteralTest, InvalidRealLiteralIsRejected)
{
    ExpectFailure("", true, "Conversion error: empty numeric literal.");
    ExpectFailure("abc", true, "Conversion error: invalid argument (not a number).");
    ExpectFailure("F", true, "Conversion error: invalid argument (not a number).");
    ExpectFailure("D", true, "Conversion error: invalid argument (not a number).");
    ExpectFailure("1.5e", true, "Conversion error: invalid argument (not a number).");
    ExpectFailure("1.5G", true, "Conversion error: invalid argument (not a number).");
    ExpectFailure("1..5", true, "Conversion error: invalid argument (not a number).");
}

// -----------------------------------------------------------------------------
// System.Decimal literals: the `M` suffix gives a value type with a 96-bit mantissa and a scale
// -----------------------------------------------------------------------------

TEST(NumericLiteralTest, DecimalLiteralKeepsTheScaleAndTheMantissa)
{
    ExpectDecimal("0M", 0U, false, 0U, 0U, 0U);
    ExpectDecimal("1M", 0U, false, 0U, 1U, 0U);
    ExpectDecimal("1.5M", decimalScaleOne, false, 0U, mantissaFifteen, 0U);
    // Trailing fractional zeros are part of the scale, as in the C# literal.
    ExpectDecimal("1.50M", decimalScaleTwo, false, 0U, mantissaOneHundredFifty, 0U);
    ExpectDecimal("0.001M", decimalScaleThree, false, 0U, 1U, 0U);
    ExpectDecimal(".5M", decimalScaleOne, false, 0U, mantissaFive, 0U);
    ExpectDecimal("4294967296M", 0U, false, 0U, 0U, 1U);
    ExpectDecimal("12345678901234567890123456789M", 0U, false, mantissaHi, mantissaLo, mantissaMid);
}

TEST(NumericLiteralTest, DecimalLiteralUsesTheFull96BitMantissa)
{
    // decimal.MaxValue has the mantissa 2^96 - 1 and scale 0.
    ExpectDecimal("79228162514264337593543950335M", 0U, false, mantissaWordMax, mantissaWordMax, mantissaWordMax);
    // The same mantissa with scale 1.
    ExpectDecimal("7922816251426433759354395033.5M", decimalScaleOne, false, mantissaWordMax, mantissaWordMax,
                  mantissaWordMax);
}

TEST(NumericLiteralTest, DecimalScaleIsUpTo28)
{
    // The maximum scale of System.Decimal is 28, that is, 28 digits after the decimal point.
    const std::string maxScaleText = "0." + std::string(maxDecimalScaleZeros, '0') + "1M";
    ExpectDecimal(maxScaleText, maxDecimalScale, false, 0U, 1U, 0U);

    const std::string tooLargeScaleText = "0." + std::string(tooLargeDecimalScaleZeros, '0') + "1M";
    ExpectFailure(tooLargeScaleText, true, "Conversion error: scale cannot exceed 28 in .NET Decimal.");
}

TEST(NumericLiteralTest, DecimalMantissaOverflowIsRejected)
{
    // 2^96 does not fit into the 96-bit mantissa.
    ExpectFailure("79228162514264337593543950336M", true,
                  "Conversion error: value is too large for .NET Decimal (96-bit mantissa overflow).");
    // Appending a fractional zero multiplies the mantissa by 10, so the same digits overflow as well.
    ExpectFailure("79228162514264337593543950335.0M", true,
                  "Conversion error: value is too large for .NET Decimal (96-bit mantissa overflow).");
}

TEST(NumericLiteralTest, DecimalLiteralSignSetsTheSignFlag)
{
    // A sign is not part of a C# literal, but the decimal text format accepts it and uses the sign bit
    // of the flags word, as System.Decimal does.
    ExpectDecimal("-1.5M", decimalScaleOne, true, 0U, mantissaFifteen, 0U);
    ExpectDecimal("+1.5M", decimalScaleOne, false, 0U, mantissaFifteen, 0U);
}

TEST(NumericLiteralTest, InvalidDecimalLiteralIsRejected)
{
    ExpectFailure("M", true, "Conversion error: string contains only literal suffix or is empty.");
    ExpectFailure(".M", true, "Conversion error: no digits found.");
    ExpectFailure("1.2.3M", true, "Conversion error: multiple decimal points.");
    // A comma is not a decimal separator in C#: `1,5` is not a valid literal.
    ExpectFailure("1,5M", true, "Conversion error: invalid character in numeric string.");
    ExpectFailure("1AM", true, "Conversion error: invalid character in numeric string.");
}

// -----------------------------------------------------------------------------
// Predefined types
// -----------------------------------------------------------------------------

TEST(PredefinedTypeTest, KeywordMapsToElementType)
{
    const std::vector<PredefinedTypeCase> cases = {
        {"bool", ELEMENT_TYPE_BOOLEAN},  {"byte", ELEMENT_TYPE_U1},
        {"char", ELEMENT_TYPE_CHAR},     {"decimal", ELEMENT_TYPE_VALUETYPE},
        {"double", ELEMENT_TYPE_R8},     {"float", ELEMENT_TYPE_R4},
        {"int", ELEMENT_TYPE_I4},        {"long", ELEMENT_TYPE_I8},
        {"nint", ELEMENT_TYPE_I},        {"nuint", ELEMENT_TYPE_U},
        {"object", ELEMENT_TYPE_OBJECT}, {"sbyte", ELEMENT_TYPE_I1},
        {"short", ELEMENT_TYPE_I2},      {"string", ELEMENT_TYPE_STRING},
        {"uint", ELEMENT_TYPE_U4},       {"ulong", ELEMENT_TYPE_U8},
        {"ushort", ELEMENT_TYPE_U2},
    };

    for (const PredefinedTypeCase &testCase : cases)
    {
        const PredefinedTypeResult result = ParsePredefined(testCase.typeName);
        ASSERT_EQ(result.hr, S_OK) << testCase.typeName << ": " << result.output;
        EXPECT_EQ(result.elemType, testCase.elemType) << testCase.typeName;
        EXPECT_TRUE(result.output.empty()) << testCase.typeName;
    }
}

TEST(PredefinedTypeTest, UnknownKeywordIsRejected)
{
    const std::vector<std::string_view> unknownNames = {
        // A name that sorts before the first table entry and a name that sorts after the last one.
        "aaa",
        "zzz",
        // C# type names that are not predefined type keywords, and names with a different case or an extra prefix.
        "Int32",
        "Int",
        "BOOL",
        "ints",
        "intx",
        "in",
        "System.Int32",
        "int ",
    };

    for (const std::string_view typeName : unknownNames)
    {
        const PredefinedTypeResult result = ParsePredefined(typeName);
        EXPECT_EQ(result.hr, E_INVALIDARG) << "[" << typeName << "]";
        EXPECT_EQ(result.output, "Unknown predefined type: " + std::string(typeName)) << "[" << typeName << "]";
        EXPECT_EQ(result.elemType, ELEMENT_TYPE_MAX) << "[" << typeName << "]";
    }
}

TEST(PredefinedTypeTest, EmptyKeywordIsRejected)
{
    const PredefinedTypeResult result = ParsePredefined("");
    EXPECT_EQ(result.hr, E_INVALIDARG);
    EXPECT_EQ(result.output, "Unknown predefined type: ");
    EXPECT_EQ(result.elemType, ELEMENT_TYPE_MAX);
}

} // unnamed namespace
