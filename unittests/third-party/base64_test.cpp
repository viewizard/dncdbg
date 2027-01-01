// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The tests cover the base64::to_base64(), base64::from_base64(), base64::encode_into() and
// base64::decode_into() entry points. The library is header-only and depends only on the standard library.

#include <base64/base64.hpp>
#include <cstddef>
#include <gtest/gtest.h>
#include <vector>

namespace
{

// Number of distinct values a single byte can hold, used to iterate over the whole byte range.
constexpr size_t byteValueCount = 256;

// ---------------------------------------------------------------------------
// Empty input
// ---------------------------------------------------------------------------

TEST(Base64Test, EmptyInputEncodesAndDecodesToEmptyString)
{
    EXPECT_EQ(base64::to_base64(""), std::string{});
    EXPECT_EQ(base64::from_base64(""), std::string{});
    EXPECT_EQ(base64::encode_into<std::string>(std::string_view{}), std::string{});
    EXPECT_EQ(base64::decode_into<std::string>(std::string_view{}), std::string{});
}

TEST(Base64Test, EmptyIteratorRangeEncodesAndDecodesToEmptyBuffer)
{
    const std::vector<uint8_t> empty;
    EXPECT_EQ(base64::encode_into<std::string>(empty.cbegin(), empty.cend()), std::string{});
    EXPECT_EQ(base64::decode_into<std::vector<uint8_t>>(empty.cbegin(), empty.cend()), std::vector<uint8_t>{});
}

// ---------------------------------------------------------------------------
// RFC 4648, section 10 test vectors
// ---------------------------------------------------------------------------

TEST(Base64Test, Rfc4648VectorsAreEncoded)
{
    EXPECT_EQ(base64::to_base64("f"), "Zg==");
    EXPECT_EQ(base64::to_base64("fo"), "Zm8=");
    EXPECT_EQ(base64::to_base64("foo"), "Zm9v");
    EXPECT_EQ(base64::to_base64("foob"), "Zm9vYg==");
    EXPECT_EQ(base64::to_base64("fooba"), "Zm9vYmE=");
    EXPECT_EQ(base64::to_base64("foobar"), "Zm9vYmFy");
}

TEST(Base64Test, Rfc4648VectorsAreDecoded)
{
    EXPECT_EQ(base64::from_base64("Zg=="), "f");
    EXPECT_EQ(base64::from_base64("Zm8="), "fo");
    EXPECT_EQ(base64::from_base64("Zm9v"), "foo");
    EXPECT_EQ(base64::from_base64("Zm9vYg=="), "foob");
    EXPECT_EQ(base64::from_base64("Zm9vYmE="), "fooba");
    EXPECT_EQ(base64::from_base64("Zm9vYmFy"), "foobar");
}

// ---------------------------------------------------------------------------
// Round trips
// ---------------------------------------------------------------------------

TEST(Base64Test, TextWithSpacesAndPunctuationRoundTrips)
{
    const std::string text = "Hello, World!";
    EXPECT_EQ(base64::to_base64(text), "SGVsbG8sIFdvcmxkIQ==");
    EXPECT_EQ(base64::from_base64(base64::to_base64(text)), text);
}

TEST(Base64Test, NonAsciiUtf8RoundTrips)
{
    const std::string text = "привет, мир";
    EXPECT_EQ(base64::from_base64(base64::to_base64(text)), text);
}

TEST(Base64Test, EmbeddedNullBytesAreEncodedAndDecoded)
{
    const std::string binary("a\0b", 3);
    const std::string encoded = base64::to_base64(binary);
    EXPECT_EQ(encoded, "YQBi");
    EXPECT_EQ(base64::from_base64(encoded), binary);
}

TEST(Base64Test, AllByteValuesRoundTrip)
{
    std::string binary;
    for (size_t i = 0; i < byteValueCount; ++i)
    {
        binary.push_back(static_cast<char>(i));
    }

    const std::string encoded = base64::to_base64(binary);
    // 256 bytes are 85 complete 3-byte groups and one trailing byte, which encode into 86 groups
    // of 4 characters.
    EXPECT_EQ(encoded.size(), 344U);
    EXPECT_EQ(base64::from_base64(encoded), binary);
}

TEST(Base64Test, EveryInputLengthRoundTrips)
{
    // Covers all three values of the input length modulo 3 and the padding each one produces.
    constexpr size_t maxLength = 16;
    for (size_t length = 0; length <= maxLength; ++length)
    {
        std::string binary;
        for (size_t i = 0; i < length; ++i)
        {
            binary.push_back(static_cast<char>('a' + i));
        }

        const std::string encoded = base64::to_base64(binary);
        EXPECT_EQ(encoded.size(), ((length + 2) / 3) * 4) << "length=" << length;
        EXPECT_EQ(base64::from_base64(encoded), binary) << "length=" << length;
    }
}

// ---------------------------------------------------------------------------
// Binary data and the supported character types
// ---------------------------------------------------------------------------

// The little-endian layout of -34532535, kept as a byte vector to keep the test platform independent.
TEST(Base64Test, BinaryBytesAreEncodedAndDecoded)
{
    const std::vector<uint8_t> bytes{0x49, 0x13, 0xf1, 0xfd};
    const auto encoded = base64::encode_into<std::string>(bytes.cbegin(), bytes.cend());
    EXPECT_EQ(encoded, "SRPx/Q==");
    EXPECT_EQ(base64::decode_into<std::vector<uint8_t>>(encoded), bytes);
}

TEST(Base64Test, AlphabetPunctuationCharactersAreEncodedAndDecoded)
{
    // "+" and "/" are the last two characters of the alphabet, with the values 62 and 63.
    const std::vector<uint8_t> plus{0xfb, 0xef, 0xbe};
    EXPECT_EQ(base64::encode_into<std::string>(plus.cbegin(), plus.cend()), "++++");
    EXPECT_EQ(base64::decode_into<std::vector<uint8_t>>("++++"), plus);

    const std::vector<uint8_t> slash{0xff, 0xff, 0xff};
    EXPECT_EQ(base64::encode_into<std::string>(slash.cbegin(), slash.cend()), "////");
    EXPECT_EQ(base64::decode_into<std::vector<uint8_t>>("////"), slash);
}

// The byte order of the value depends on the platform, so the test checks the round trip and not
// the encoded text.
TEST(Base64Test, Int32BytesRoundTripThroughVector)
{
    constexpr int32_t value = -34532535;
    const int32_t source = value;

    const auto *pBytes = reinterpret_cast<const char *>(&source);
    const std::string encoded = base64::to_base64({pBytes, sizeof(source)});

    const auto decVector = base64::decode_into<std::vector<uint8_t>>(encoded);
    ASSERT_EQ(decVector.size(), sizeof(int32_t));

    int32_t result = 0;
    std::memcpy(&result, decVector.data(), sizeof(int32_t));
    EXPECT_EQ(result, value);
}

TEST(Base64Test, StdByteBuffersAreAccepted)
{
    const std::vector<std::byte> plain{std::byte{'f'}, std::byte{'o'}, std::byte{'o'}};
    EXPECT_EQ(base64::encode_into<std::string>(plain.cbegin(), plain.cend()), "Zm9v");

    const std::vector<std::byte> encoded{std::byte{'Z'}, std::byte{'m'}, std::byte{'9'}, std::byte{'v'}};
    EXPECT_EQ(base64::decode_into<std::string>(encoded.cbegin(), encoded.cend()), "foo");
}

// ---------------------------------------------------------------------------
// Overloads
// ---------------------------------------------------------------------------

TEST(Base64Test, DecodeIntoVectorFromIteratorRange)
{
    const std::string encoded = "Zm9vYmFy";
    const std::vector<char> input(encoded.cbegin(), encoded.cend());

    const auto decoded = base64::decode_into<std::vector<uint8_t>>(input.cbegin(), input.cend());
    const std::vector<uint8_t> expected{'f', 'o', 'o', 'b', 'a', 'r'};
    EXPECT_EQ(decoded, expected);
}

TEST(Base64Test, DecodeIntoStringFromStringView)
{
    const std::string encoded = "Zm9vYmFy";
    EXPECT_EQ(base64::decode_into<std::string>(std::string_view{encoded}), "foobar");
}

TEST(Base64Test, EncodeFromIteratorRangeMatchesStringView)
{
    const std::string text = "foobar";
    const std::vector<uint8_t> bytes(text.cbegin(), text.cend());

    EXPECT_EQ(base64::encode_into<std::string>(bytes.cbegin(), bytes.cend()), base64::to_base64(text));
}

TEST(Base64Test, EncodeIntoByteVectorFromStringView)
{
    const std::string text = "foobar";
    const std::vector<uint8_t> expected{'Z', 'm', '9', 'v', 'Y', 'm', 'F', 'y'};
    EXPECT_EQ(base64::encode_into<std::vector<uint8_t>>(text), expected);
}

// ---------------------------------------------------------------------------
// Invalid input
// ---------------------------------------------------------------------------

TEST(Base64Test, InvalidCharacterThrows)
{
    EXPECT_THROW(base64::from_base64("SGVs!G8="), std::runtime_error);
    // Line breaks are not skipped by the library.
    EXPECT_THROW(base64::from_base64("Zm9v\nG8="), std::runtime_error);
    // Only the standard alphabet is supported, not the URL and filename safe alphabet.
    EXPECT_THROW(base64::from_base64("Zm9-"), std::runtime_error);
    EXPECT_THROW(base64::from_base64("Zm9_"), std::runtime_error);
    // Invalid characters are also rejected in a final group that ends with padding.
    EXPECT_THROW(base64::from_base64("!A=="), std::runtime_error);
}

TEST(Base64Test, SizeNotDivisibleByFourThrows)
{
    EXPECT_THROW(base64::from_base64("A"), std::runtime_error);
    EXPECT_THROW(base64::from_base64("AB"), std::runtime_error);
    EXPECT_THROW(base64::from_base64("ABC"), std::runtime_error);
    EXPECT_THROW(base64::from_base64("SGVsbG8"), std::runtime_error);
    EXPECT_THROW(base64::from_base64("Zm9vY"), std::runtime_error);
}

TEST(Base64Test, MoreThanTwoPaddingSignsThrows)
{
    EXPECT_THROW(base64::from_base64("A==="), std::runtime_error);
    EXPECT_THROW(base64::from_base64("===="), std::runtime_error);
    EXPECT_THROW(base64::from_base64("AAAA===="), std::runtime_error);
}

TEST(Base64Test, PaddingOutsideOfTheLastGroupThrows)
{
    EXPECT_THROW(base64::from_base64("Zg==Zg=="), std::runtime_error);
    EXPECT_THROW(base64::from_base64("AB==AAAA"), std::runtime_error);
    EXPECT_THROW(base64::from_base64("AB=C"), std::runtime_error);
    EXPECT_THROW(base64::from_base64("A=BC"), std::runtime_error);
}

} // unnamed namespace
