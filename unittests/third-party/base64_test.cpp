// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include <base64/base64.hpp>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{

TEST(Base64Test, EmptyInputEncodesAndDecodesToEmptyString)
{
    EXPECT_EQ(base64::to_base64(""), std::string{});
    EXPECT_EQ(base64::from_base64(""), std::string{});
}

TEST(Base64Test, EmptyIteratorRangeEncodesAndDecodesToEmptyBuffer)
{
    const std::vector<uint8_t> empty;
    EXPECT_EQ(base64::encode_into<std::string>(empty.begin(), empty.end()), std::string{});
    EXPECT_EQ(base64::decode_into<std::vector<uint8_t>>(empty.begin(), empty.end()), std::vector<uint8_t>{});
}

// RFC 4648, section 10 test vectors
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

    const std::string decoded = base64::from_base64(encoded);
    ASSERT_EQ(decoded.size(), binary.size());
    EXPECT_EQ(decoded, binary);
}

TEST(Base64Test, AllByteValuesRoundTrip)
{
    std::string binary;
    for (int i = 0; i < 256; ++i)
    {
        binary.push_back(static_cast<char>(i));
    }

    const std::string encoded = base64::to_base64(binary);
    EXPECT_EQ(encoded.size(), 344u);

    const std::string decoded = base64::from_base64(encoded);
    ASSERT_EQ(decoded.size(), binary.size());
    EXPECT_EQ(decoded, binary);
}

TEST(Base64Test, Int32BytesRoundTripThroughVector)
{
    constexpr int32_t value = -34532535;
    int32_t source = value;

    const std::string encoded = base64::to_base64({reinterpret_cast<char *>(&source), sizeof(source)});
#if !defined(__BIG_ENDIAN__)
    EXPECT_EQ(encoded, "SRPx/Q==");
#endif

    const auto decVector = base64::decode_into<std::vector<uint8_t>>(encoded);
    ASSERT_EQ(decVector.size(), sizeof(int32_t));

    int32_t result = 0;
    std::memcpy(&result, decVector.data(), sizeof(int32_t));
    EXPECT_EQ(result, value);
}

TEST(Base64Test, DecodeIntoVectorFromIteratorRange)
{
    const std::string encoded = "Zm9vYmFy";
    const std::vector<char> input(encoded.begin(), encoded.end());

    const auto decoded = base64::decode_into<std::vector<uint8_t>>(input.begin(), input.end());
    const std::vector<uint8_t> expected{'f', 'o', 'o', 'b', 'a', 'r'};
    EXPECT_EQ(decoded, expected);
}

TEST(Base64Test, EncodeFromIteratorRangeMatchesStringView)
{
    const std::string text = "foobar";
    const std::vector<uint8_t> bytes(text.begin(), text.end());

    EXPECT_EQ(base64::encode_into<std::string>(bytes.begin(), bytes.end()), base64::to_base64(text));
}

TEST(Base64Test, InvalidCharacterThrows)
{
    EXPECT_THROW(base64::from_base64("SGVs!G8="), std::runtime_error);
    EXPECT_THROW(base64::from_base64("Zm9v\n"), std::runtime_error);
}

TEST(Base64Test, SizeNotDivisibleByFourThrows)
{
    EXPECT_THROW(base64::from_base64("SGVsbG8"), std::runtime_error);
    EXPECT_THROW(base64::from_base64("Zm9vY"), std::runtime_error);
}

TEST(Base64Test, MoreThanTwoPaddingSignsThrows)
{
    EXPECT_THROW(base64::from_base64("A==="), std::runtime_error);
}

} // unnamed namespace
