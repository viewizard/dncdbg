// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Signature reader helpers of the metadata layer (src/metadata/corhelpers.h).
//
// The helpers read the signature data that the metadata layer walks: compressed unsigned integers, compressed
// signed integers, element types, type tokens and calling convention bytes. Every reader takes the current
// position in the signature and the end of the buffer, reports META_E_BAD_SIGNATURE instead of reading past the
// end, and advances the position past the bytes it has read.
//
// The signature buffers of the tests are assembled from the ECMA-335 encodings (II.23.2), so the bytes that
// the readers see, and the values that those bytes stand for, are visible in the tests themselves.

#include "metadata/corhelpers.h"
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <vector>

namespace
{

using DNCDbg::CheckBounds;
using DNCDbg::CorSigUncompressCallingConv_EndPtr;
using DNCDbg::CorSigUncompressData_EndPtr;
using DNCDbg::CorSigUncompressElementType_EndPtr;
using DNCDbg::CorSigUncompressSignedInt_EndPtr;
using DNCDbg::CorSigUncompressSkipOneByte_EndPtr;
using DNCDbg::CorSigUncompressToken_EndPtr;

// -----------------------------------------------------------------------------
// Signature buffers of the tests
// -----------------------------------------------------------------------------

// Returns the end of the signature buffer `sig`: the position of the byte that follows its last byte.
PCCOR_SIGNATURE SigEnd(const std::vector<uint8_t> &sig)
{
    return sig.data() + sig.size();
}

// Sentinels of the output variables of the reader calls. A reader that rejects the signature on the bounds check
// leaves its output alone, and a reader that decodes a value replaces it. The compressed data and token readers
// clear the output when they reject the encoding as well, so comparing the output with the sentinel tells an
// untouched output from a cleared or a written one.
constexpr ULONG sentinelUlong = 0xDEADBEEFU;
constexpr int sentinelInt = 0x12345678;
constexpr mdToken sentinelToken = TokenFromRid(0xFFFFFFU, mdtTypeDef);

// -----------------------------------------------------------------------------
// CheckBounds()
// -----------------------------------------------------------------------------

TEST(CheckBoundsTest, SucceedsWhileSignatureBytesRemain)
{
    const std::vector<uint8_t> sig{0x00, 0x00};
    const PCCOR_SIGNATURE pSigEnd = SigEnd(sig);

    EXPECT_EQ(CheckBounds(sig.data(), pSigEnd), S_OK);
    EXPECT_EQ(CheckBounds(sig.data() + 1, pSigEnd), S_OK);
}

TEST(CheckBoundsTest, FailsAtEndOfSignature)
{
    const std::vector<uint8_t> sig{0x00, 0x00};

    EXPECT_EQ(CheckBounds(SigEnd(sig), SigEnd(sig)), META_E_BAD_SIGNATURE);

    // An empty signature has no byte to read from its start either.
    const std::vector<uint8_t> emptySig;
    EXPECT_EQ(CheckBounds(emptySig.data(), SigEnd(emptySig)), META_E_BAD_SIGNATURE);
}

TEST(CheckBoundsTest, FailsPastEndOfSignature)
{
    const std::vector<uint8_t> sig{0x00, 0x00};

    // The reader position is compared with an end position that lies before it. Both pointers are inside the
    // buffer or one past its end, so the comparison itself is well defined.
    EXPECT_EQ(CheckBounds(SigEnd(sig), sig.data() + 1), META_E_BAD_SIGNATURE);
}

// -----------------------------------------------------------------------------
// CorSigUncompressSkipOneByte_EndPtr()
// -----------------------------------------------------------------------------

TEST(CorSigUncompressSkipOneByteTest, SkipsSingleByteWithoutInterpretingIt)
{
    // The skipped byte is not decoded: 0xC0 starts a four-byte compressed integer elsewhere, and here it is
    // skipped as a single byte.
    const std::vector<uint8_t> sig{0xC0, 0x00, 0x40, 0x00};
    PCCOR_SIGNATURE pSig = sig.data();

    ASSERT_EQ(CorSigUncompressSkipOneByte_EndPtr(pSig, SigEnd(sig)), S_OK);
    EXPECT_EQ(pSig, sig.data() + 1);
}

TEST(CorSigUncompressSkipOneByteTest, SkipsBytesUntilEndOfBuffer)
{
    const std::vector<uint8_t> sig{0x11, 0x22};
    PCCOR_SIGNATURE pSig = sig.data();

    ASSERT_EQ(CorSigUncompressSkipOneByte_EndPtr(pSig, SigEnd(sig)), S_OK);
    ASSERT_EQ(CorSigUncompressSkipOneByte_EndPtr(pSig, SigEnd(sig)), S_OK);
    EXPECT_EQ(pSig, SigEnd(sig));

    // There is no byte left to skip.
    EXPECT_EQ(CorSigUncompressSkipOneByte_EndPtr(pSig, SigEnd(sig)), META_E_BAD_SIGNATURE);
    EXPECT_EQ(pSig, SigEnd(sig));
}

TEST(CorSigUncompressSkipOneByteTest, FailsOnEmptyBuffer)
{
    const std::vector<uint8_t> sig;
    PCCOR_SIGNATURE pSig = sig.data();

    EXPECT_EQ(CorSigUncompressSkipOneByte_EndPtr(pSig, SigEnd(sig)), META_E_BAD_SIGNATURE);
    EXPECT_EQ(pSig, sig.data());
}

// -----------------------------------------------------------------------------
// CorSigUncompressCallingConv_EndPtr()
// -----------------------------------------------------------------------------

TEST(CorSigUncompressCallingConvTest, ReadsCallingConventionOfMethodSignature)
{
    // A method signature with the default calling convention and the `this` parameter, followed by the
    // compressed parameter count 0, which the reader leaves unread.
    const std::vector<uint8_t> sig{IMAGE_CEE_CS_CALLCONV_DEFAULT_HASTHIS, 0x00};
    PCCOR_SIGNATURE pSig = sig.data();

    ULONG convFlags = sentinelUlong;
    ASSERT_EQ(CorSigUncompressCallingConv_EndPtr(pSig, SigEnd(sig), convFlags), S_OK);
    EXPECT_EQ(convFlags, IMAGE_CEE_CS_CALLCONV_DEFAULT_HASTHIS);
    EXPECT_EQ(pSig, sig.data() + 1);
}

TEST(CorSigUncompressCallingConvTest, ReadsCallingConventionOfFieldSignature)
{
    // A field signature: the calling convention byte followed by the element type of the field, which the reader
    // leaves unread.
    const std::vector<uint8_t> sig{IMAGE_CEE_CS_CALLCONV_FIELD, ELEMENT_TYPE_I4};
    PCCOR_SIGNATURE pSig = sig.data();

    ULONG convFlags = sentinelUlong;
    ASSERT_EQ(CorSigUncompressCallingConv_EndPtr(pSig, SigEnd(sig), convFlags), S_OK);
    EXPECT_EQ(convFlags, IMAGE_CEE_CS_CALLCONV_FIELD);
    EXPECT_EQ(pSig, sig.data() + 1);
}

TEST(CorSigUncompressCallingConvTest, ReadsWholeByteAboveOneByteValueLimit)
{
    // A calling convention is not a compressed integer: the bits that a compressed value would take for a
    // two-byte or four-byte prefix belong to the calling convention.
    const std::vector<uint8_t> sig{0xFF};
    PCCOR_SIGNATURE pSig = sig.data();

    ULONG convFlags = sentinelUlong;
    ASSERT_EQ(CorSigUncompressCallingConv_EndPtr(pSig, SigEnd(sig), convFlags), S_OK);
    EXPECT_EQ(convFlags, 0xFFU);
    EXPECT_EQ(pSig, SigEnd(sig));
}

TEST(CorSigUncompressCallingConvTest, FailsOnEmptyBuffer)
{
    const std::vector<uint8_t> sig;
    PCCOR_SIGNATURE pSig = sig.data();

    ULONG convFlags = sentinelUlong;
    EXPECT_EQ(CorSigUncompressCallingConv_EndPtr(pSig, SigEnd(sig), convFlags), META_E_BAD_SIGNATURE);
    EXPECT_EQ(convFlags, sentinelUlong);
    EXPECT_EQ(pSig, sig.data());
}

// -----------------------------------------------------------------------------
// CorSigUncompressData_EndPtr()
// -----------------------------------------------------------------------------

// Checks a successful read of a compressed unsigned integer: the value and the number of bytes that the
// reader consumed.
void ExpectCompressedUint(const std::vector<uint8_t> &sig, DWORD expectedValue, size_t expectedConsumed)
{
    PCCOR_SIGNATURE pSig = sig.data();
    DWORD value = sentinelUlong;
    ASSERT_EQ(CorSigUncompressData_EndPtr(pSig, SigEnd(sig), value), S_OK);
    EXPECT_EQ(value, expectedValue);
    EXPECT_EQ(pSig, sig.data() + expectedConsumed);
}

TEST(CorSigUncompressDataTest, ReadsOneByteValues)
{
    // One-byte encoding: 0xxxxxxx. 0x7F is the largest one-byte value and the boundary of the one-byte fast
    // path of the reader.
    const std::vector<uint8_t> zeroSig{0x00};
    const std::vector<uint8_t> oneSig{0x01};
    const std::vector<uint8_t> largestSig{0x7F};
    constexpr DWORD largestValue = 0x7FU;
    ExpectCompressedUint(zeroSig, 0x00U, 1);
    ExpectCompressedUint(oneSig, 0x01U, 1);
    ExpectCompressedUint(largestSig, largestValue, 1);
}

TEST(CorSigUncompressDataTest, ReadsTwoByteValues)
{
    // Two-byte encoding: 10xxxxxx xxxxxxxx. 0x80 is the smallest value that needs two bytes (0x80 0x80), 0x8E 0x47
    // is a value inside the two-byte range and 0x3FFF is the largest one (0xBF 0xFF).
    const std::vector<uint8_t> smallestSig{0x80, 0x80};
    const std::vector<uint8_t> middleSig{0x8E, 0x47};
    const std::vector<uint8_t> largestSig{0xBF, 0xFF};
    constexpr DWORD smallestValue = 0x80U;
    constexpr DWORD middleValue = 0x0E47U;
    constexpr DWORD largestValue = 0x3FFFU;
    ExpectCompressedUint(smallestSig, smallestValue, 2);
    ExpectCompressedUint(middleSig, middleValue, 2);
    ExpectCompressedUint(largestSig, largestValue, 2);
}

TEST(CorSigUncompressDataTest, ReadsFourByteValues)
{
    // Four-byte encoding: 110xxxxx xxxxxxxx xxxxxxxx xxxxxxxx. 0x4000 is the smallest value that needs four
    // bytes (0xC0 0x00 0x40 0x00), 0xC1 0x23 0x45 0x67 is 0x01234567 and 0x1FFFFFFF is the largest one
    // (0xDF 0xFF 0xFF 0xFF).
    const std::vector<uint8_t> smallestSig{0xC0, 0x00, 0x40, 0x00};
    const std::vector<uint8_t> middleSig{0xC1, 0x23, 0x45, 0x67};
    const std::vector<uint8_t> largestSig{0xDF, 0xFF, 0xFF, 0xFF};
    constexpr DWORD smallestValue = 0x4000U;
    constexpr DWORD middleValue = 0x01234567U;
    constexpr DWORD largestValue = 0x1FFFFFFFU;
    ExpectCompressedUint(smallestSig, smallestValue, 4);
    ExpectCompressedUint(middleSig, middleValue, 4);
    ExpectCompressedUint(largestSig, largestValue, 4);
}

TEST(CorSigUncompressDataTest, ReadsConsecutiveValues)
{
    // Three values of a signature, read one after another: a parameter count that fits a single byte, a value
    // that needs two bytes and a value that needs four bytes.
    const std::vector<uint8_t> sig{0x02, 0x8E, 0x47, 0xC1, 0x23, 0x45, 0x67};
    PCCOR_SIGNATURE pSig = sig.data();

    DWORD value = sentinelUlong;
    ASSERT_EQ(CorSigUncompressData_EndPtr(pSig, SigEnd(sig), value), S_OK);
    EXPECT_EQ(value, 0x02U);
    ASSERT_EQ(CorSigUncompressData_EndPtr(pSig, SigEnd(sig), value), S_OK);
    EXPECT_EQ(value, 0x0E47U);
    ASSERT_EQ(CorSigUncompressData_EndPtr(pSig, SigEnd(sig), value), S_OK);
    EXPECT_EQ(value, 0x01234567U);
    EXPECT_EQ(pSig, SigEnd(sig));
}

TEST(CorSigUncompressDataTest, LeavesBytesAfterValueUnread)
{
    const std::vector<uint8_t> sig{0x8E, 0x47, 0x02};
    PCCOR_SIGNATURE pSig = sig.data();

    DWORD value = sentinelUlong;
    ASSERT_EQ(CorSigUncompressData_EndPtr(pSig, SigEnd(sig), value), S_OK);
    EXPECT_EQ(value, 0x0E47U);
    EXPECT_EQ(pSig, sig.data() + 2);
}

TEST(CorSigUncompressDataTest, FailsOnEmptyBuffer)
{
    const std::vector<uint8_t> sig;
    PCCOR_SIGNATURE pSig = sig.data();

    DWORD value = sentinelUlong;
    EXPECT_EQ(CorSigUncompressData_EndPtr(pSig, SigEnd(sig), value), META_E_BAD_SIGNATURE);
    EXPECT_EQ(value, sentinelUlong);
    EXPECT_EQ(pSig, sig.data());
}

TEST(CorSigUncompressDataTest, FailsOnTruncatedTwoByteValue)
{
    // The buffer holds the two-byte prefix without the second byte of the value.
    const std::vector<uint8_t> sig{0x80};
    PCCOR_SIGNATURE pSig = sig.data();

    // A rejected encoding clears the output.
    DWORD value = sentinelUlong;
    EXPECT_EQ(CorSigUncompressData_EndPtr(pSig, SigEnd(sig), value), META_E_BAD_SIGNATURE);
    EXPECT_EQ(value, 0U);
    EXPECT_EQ(pSig, sig.data());
}

TEST(CorSigUncompressDataTest, FailsOnTruncatedFourByteValue)
{
    // The buffer holds the four-byte prefix and two of the three bytes that follow it.
    const std::vector<uint8_t> sig{0xC0, 0x00, 0x40};
    PCCOR_SIGNATURE pSig = sig.data();

    DWORD value = sentinelUlong;
    EXPECT_EQ(CorSigUncompressData_EndPtr(pSig, SigEnd(sig), value), META_E_BAD_SIGNATURE);
    EXPECT_EQ(value, 0U);
    EXPECT_EQ(pSig, sig.data());
}

TEST(CorSigUncompressDataTest, FailsOnInvalidEncoding)
{
    // 111xxxxx is not a compressed integer encoding, even though the buffer has the four bytes that a
    // four-byte value would occupy.
    const std::vector<uint8_t> sig{0xE0, 0x00, 0x40, 0x00};
    PCCOR_SIGNATURE pSig = sig.data();

    DWORD value = sentinelUlong;
    EXPECT_EQ(CorSigUncompressData_EndPtr(pSig, SigEnd(sig), value), META_E_BAD_SIGNATURE);
    EXPECT_EQ(value, 0U);
    EXPECT_EQ(pSig, sig.data());
}

TEST(CorSigUncompressDataTest, FailsWhenEndOfBufferCutsValue)
{
    // The end of the signature cuts the four-byte value, although the buffer itself has all four bytes of it.
    const std::vector<uint8_t> sig{0xC1, 0x23, 0x45, 0x67};
    PCCOR_SIGNATURE pSig = sig.data();

    DWORD value = sentinelUlong;
    EXPECT_EQ(CorSigUncompressData_EndPtr(pSig, sig.data() + 2, value), META_E_BAD_SIGNATURE);
    EXPECT_EQ(value, 0U);
    EXPECT_EQ(pSig, sig.data());
}

// -----------------------------------------------------------------------------
// CorSigUncompressElementType_EndPtr()
// -----------------------------------------------------------------------------

TEST(CorSigUncompressElementTypeTest, ReadsElementTypeByte)
{
    // An element type is a single byte: the int32 type, a value type whose token follows, and the generic
    // instantiation that the signature of `Nullable<int>` starts with.
    const std::vector<uint8_t> sig{ELEMENT_TYPE_I4, ELEMENT_TYPE_VALUETYPE, ELEMENT_TYPE_GENERICINST};
    PCCOR_SIGNATURE pSig = sig.data();

    CorElementType elemType = ELEMENT_TYPE_MAX;
    ASSERT_EQ(CorSigUncompressElementType_EndPtr(pSig, SigEnd(sig), elemType), S_OK);
    EXPECT_EQ(elemType, ELEMENT_TYPE_I4);
    ASSERT_EQ(CorSigUncompressElementType_EndPtr(pSig, SigEnd(sig), elemType), S_OK);
    EXPECT_EQ(elemType, ELEMENT_TYPE_VALUETYPE);
    ASSERT_EQ(CorSigUncompressElementType_EndPtr(pSig, SigEnd(sig), elemType), S_OK);
    EXPECT_EQ(elemType, ELEMENT_TYPE_GENERICINST);
    EXPECT_EQ(pSig, SigEnd(sig));
}

TEST(CorSigUncompressElementTypeTest, ReadsElementTypeOfModifier)
{
    // The element types that wrap another type: a pinned by-reference to a single-dimensional array.
    const std::vector<uint8_t> sig{ELEMENT_TYPE_PINNED, ELEMENT_TYPE_BYREF, ELEMENT_TYPE_SZARRAY};
    PCCOR_SIGNATURE pSig = sig.data();

    CorElementType elemType = ELEMENT_TYPE_MAX;
    ASSERT_EQ(CorSigUncompressElementType_EndPtr(pSig, SigEnd(sig), elemType), S_OK);
    EXPECT_EQ(elemType, ELEMENT_TYPE_PINNED);
    ASSERT_EQ(CorSigUncompressElementType_EndPtr(pSig, SigEnd(sig), elemType), S_OK);
    EXPECT_EQ(elemType, ELEMENT_TYPE_BYREF);
    ASSERT_EQ(CorSigUncompressElementType_EndPtr(pSig, SigEnd(sig), elemType), S_OK);
    EXPECT_EQ(elemType, ELEMENT_TYPE_SZARRAY);
    EXPECT_EQ(pSig, SigEnd(sig));
}

TEST(CorSigUncompressElementTypeTest, FailsOnEmptyBuffer)
{
    const std::vector<uint8_t> sig;
    PCCOR_SIGNATURE pSig = sig.data();

    CorElementType elemType = ELEMENT_TYPE_MAX;
    EXPECT_EQ(CorSigUncompressElementType_EndPtr(pSig, SigEnd(sig), elemType), META_E_BAD_SIGNATURE);
    EXPECT_EQ(elemType, ELEMENT_TYPE_MAX);
    EXPECT_EQ(pSig, sig.data());
}

// -----------------------------------------------------------------------------
// CorSigUncompressToken_EndPtr()
// -----------------------------------------------------------------------------

// Checks a successful read of a compressed token: the token and the number of bytes that the reader consumed.
void ExpectToken(const std::vector<uint8_t> &sig, mdToken expectedToken, size_t expectedConsumed)
{
    PCCOR_SIGNATURE pSig = sig.data();
    mdToken token = sentinelToken;
    ASSERT_EQ(CorSigUncompressToken_EndPtr(pSig, SigEnd(sig), token), S_OK);
    EXPECT_EQ(token, expectedToken);
    EXPECT_EQ(pSig, sig.data() + expectedConsumed);
}

TEST(CorSigUncompressTokenTest, ReadsTokenOfEachTable)
{
    // A compressed token holds the row number of the token shifted left by two bits and the table code in the
    // lowest two bits: 0 for TypeDef, 1 for TypeRef, 2 for TypeSpec and 3 for the base type.
    const std::vector<uint8_t> typeDefSig{0x04};
    const std::vector<uint8_t> typeRefSig{0x05};
    const std::vector<uint8_t> typeSpecSig{0x06};
    const std::vector<uint8_t> baseTypeSig{0x07};
    ExpectToken(typeDefSig, TokenFromRid(1U, mdtTypeDef), 1);
    ExpectToken(typeRefSig, TokenFromRid(1U, mdtTypeRef), 1);
    ExpectToken(typeSpecSig, TokenFromRid(1U, mdtTypeSpec), 1);
    ExpectToken(baseTypeSig, TokenFromRid(1U, mdtBaseType), 1);
}

TEST(CorSigUncompressTokenTest, ReadsTwoByteToken)
{
    // A token whose compressed value needs two bytes: (0x20 << 2) | 0 is 0x80, stored as 0x80 0x80 for a type
    // definition and 0x80 0x81 for a type reference.
    const std::vector<uint8_t> typeDefSig{0x80, 0x80};
    const std::vector<uint8_t> typeRefSig{0x80, 0x81};
    constexpr mdToken typeDefToken = TokenFromRid(0x20U, mdtTypeDef);
    constexpr mdToken typeRefToken = TokenFromRid(0x20U, mdtTypeRef);
    ExpectToken(typeDefSig, typeDefToken, 2);
    ExpectToken(typeRefSig, typeRefToken, 2);
}

TEST(CorSigUncompressTokenTest, ReadsFourByteToken)
{
    // A token whose compressed value needs four bytes: (0x1000 << 2) | 0 is 0x4000, stored as 0xC0 0x00 0x40 0x00
    // for a type definition and 0xC0 0x00 0x40 0x02 for a type specification.
    const std::vector<uint8_t> typeDefSig{0xC0, 0x00, 0x40, 0x00};
    const std::vector<uint8_t> typeSpecSig{0xC0, 0x00, 0x40, 0x02};
    constexpr mdToken typeDefToken = TokenFromRid(0x1000U, mdtTypeDef);
    constexpr mdToken typeSpecToken = TokenFromRid(0x1000U, mdtTypeSpec);
    ExpectToken(typeDefSig, typeDefToken, 4);
    ExpectToken(typeSpecSig, typeSpecToken, 4);
}

TEST(CorSigUncompressTokenTest, LeavesBytesAfterTokenUnread)
{
    const std::vector<uint8_t> sig{0x80, 0x80, 0x04};
    PCCOR_SIGNATURE pSig = sig.data();

    mdToken token = sentinelToken;
    ASSERT_EQ(CorSigUncompressToken_EndPtr(pSig, SigEnd(sig), token), S_OK);
    EXPECT_EQ(token, TokenFromRid(0x20U, mdtTypeDef));
    EXPECT_EQ(pSig, sig.data() + 2);
}

TEST(CorSigUncompressTokenTest, FailsOnEmptyBuffer)
{
    const std::vector<uint8_t> sig;
    PCCOR_SIGNATURE pSig = sig.data();

    mdToken token = sentinelToken;
    EXPECT_EQ(CorSigUncompressToken_EndPtr(pSig, SigEnd(sig), token), META_E_BAD_SIGNATURE);
    EXPECT_EQ(token, sentinelToken);
    EXPECT_EQ(pSig, sig.data());
}

TEST(CorSigUncompressTokenTest, FailsOnTruncatedTwoByteToken)
{
    // The buffer holds the two-byte prefix without the second byte of the token.
    const std::vector<uint8_t> sig{0x80};
    PCCOR_SIGNATURE pSig = sig.data();

    // A rejected encoding clears the token.
    mdToken token = sentinelToken;
    EXPECT_EQ(CorSigUncompressToken_EndPtr(pSig, SigEnd(sig), token), META_E_BAD_SIGNATURE);
    EXPECT_EQ(token, mdTokenNil);
    EXPECT_EQ(pSig, sig.data());
}

TEST(CorSigUncompressTokenTest, FailsOnTruncatedFourByteToken)
{
    // The buffer holds the four-byte prefix and two of the three bytes that follow it.
    const std::vector<uint8_t> sig{0xC0, 0x00, 0x40};
    PCCOR_SIGNATURE pSig = sig.data();

    mdToken token = sentinelToken;
    EXPECT_EQ(CorSigUncompressToken_EndPtr(pSig, SigEnd(sig), token), META_E_BAD_SIGNATURE);
    EXPECT_EQ(token, mdTokenNil);
    EXPECT_EQ(pSig, sig.data());
}

TEST(CorSigUncompressTokenTest, FailsOnInvalidEncoding)
{
    // 111xxxxx is not a compressed integer encoding, so it cannot start a token.
    const std::vector<uint8_t> sig{0xE0, 0x00, 0x40, 0x00};
    PCCOR_SIGNATURE pSig = sig.data();

    mdToken token = sentinelToken;
    EXPECT_EQ(CorSigUncompressToken_EndPtr(pSig, SigEnd(sig), token), META_E_BAD_SIGNATURE);
    EXPECT_EQ(token, mdTokenNil);
    EXPECT_EQ(pSig, sig.data());
}

TEST(CorSigUncompressTokenTest, FailsWhenEndOfBufferCutsToken)
{
    // The end of the signature cuts the four-byte token, although the buffer itself has all four bytes of it.
    const std::vector<uint8_t> sig{0xC0, 0x00, 0x40, 0x00};
    PCCOR_SIGNATURE pSig = sig.data();

    mdToken token = sentinelToken;
    EXPECT_EQ(CorSigUncompressToken_EndPtr(pSig, sig.data() + 2, token), META_E_BAD_SIGNATURE);
    EXPECT_EQ(token, mdTokenNil);
    EXPECT_EQ(pSig, sig.data());
}

// -----------------------------------------------------------------------------
// CorSigUncompressSignedInt_EndPtr()
// -----------------------------------------------------------------------------

// Checks a successful read of a compressed signed integer: the value and the number of bytes that the reader
// consumed.
void ExpectCompressedSignedInt(const std::vector<uint8_t> &sig, int expectedValue, size_t expectedConsumed)
{
    PCCOR_SIGNATURE pSig = sig.data();
    int value = sentinelInt;
    ASSERT_EQ(CorSigUncompressSignedInt_EndPtr(pSig, SigEnd(sig), value), S_OK);
    EXPECT_EQ(value, expectedValue);
    EXPECT_EQ(pSig, sig.data() + expectedConsumed);
}

TEST(CorSigUncompressSignedIntTest, ReadsOneByteValues)
{
    // One-byte encoding: the lowest bit is the sign and the value is stored in the bits above it, so 0x00 is
    // 0, 0x02 is 1 and 0x7E is 63. A negative value is sign-extended through the sign mask of the encoding
    // size, so 0x7F is -1, 0x7D is -2 and 0x01 is the smallest one-byte value, -64.
    const std::vector<uint8_t> zeroSig{0x00};
    const std::vector<uint8_t> oneSig{0x02};
    const std::vector<uint8_t> largestSig{0x7E};
    const std::vector<uint8_t> minusOneSig{0x7F};
    const std::vector<uint8_t> minusTwoSig{0x7D};
    const std::vector<uint8_t> smallestSig{0x01};
    constexpr int largestValue = 63;
    constexpr int smallestValue = -64;
    ExpectCompressedSignedInt(zeroSig, 0, 1);
    ExpectCompressedSignedInt(oneSig, 1, 1);
    ExpectCompressedSignedInt(largestSig, largestValue, 1);
    ExpectCompressedSignedInt(minusOneSig, -1, 1);
    ExpectCompressedSignedInt(minusTwoSig, -2, 1);
    ExpectCompressedSignedInt(smallestSig, smallestValue, 1);
}

TEST(CorSigUncompressSignedIntTest, ReadsTwoByteValues)
{
    // Two-byte encoding: 0x80 0x80 is 64, 0xBF 0xFE is the largest two-byte value, 8191, 0xBF 0xFF is -1,
    // 0xBF 0x81 is -64 and 0x80 0x01 is the smallest two-byte value, -8192.
    const std::vector<uint8_t> sixtyFourSig{0x80, 0x80};
    const std::vector<uint8_t> largestSig{0xBF, 0xFE};
    const std::vector<uint8_t> minusOneSig{0xBF, 0xFF};
    const std::vector<uint8_t> minusSixtyFourSig{0xBF, 0x81};
    const std::vector<uint8_t> smallestSig{0x80, 0x01};
    constexpr int sixtyFourValue = 64;
    constexpr int largestValue = 8191;
    constexpr int minusSixtyFourValue = -64;
    constexpr int smallestValue = -8192;
    ExpectCompressedSignedInt(sixtyFourSig, sixtyFourValue, 2);
    ExpectCompressedSignedInt(largestSig, largestValue, 2);
    ExpectCompressedSignedInt(minusOneSig, -1, 2);
    ExpectCompressedSignedInt(minusSixtyFourSig, minusSixtyFourValue, 2);
    ExpectCompressedSignedInt(smallestSig, smallestValue, 2);
}

TEST(CorSigUncompressSignedIntTest, ReadsFourByteValues)
{
    // Four-byte encoding: 0xC0 0x00 0x40 0x00 is 8192, 0xDF 0xFF 0xFF 0xFE is the largest four-byte value,
    // 268435455, 0xDF 0xFF 0xFF 0xFF is -1, 0xDF 0xFF 0xC0 0x01 is -8192 and 0xC0 0x00 0x00 0x01 is the
    // smallest four-byte value, -268435456.
    const std::vector<uint8_t> eightThousandSig{0xC0, 0x00, 0x40, 0x00};
    const std::vector<uint8_t> largestSig{0xDF, 0xFF, 0xFF, 0xFE};
    const std::vector<uint8_t> minusOneSig{0xDF, 0xFF, 0xFF, 0xFF};
    const std::vector<uint8_t> minusEightThousandSig{0xDF, 0xFF, 0xC0, 0x01};
    const std::vector<uint8_t> smallestSig{0xC0, 0x00, 0x00, 0x01};
    constexpr int eightThousandValue = 8192;
    constexpr int largestValue = 268435455;
    constexpr int minusEightThousandValue = -8192;
    constexpr int smallestValue = -268435456;
    ExpectCompressedSignedInt(eightThousandSig, eightThousandValue, 4);
    ExpectCompressedSignedInt(largestSig, largestValue, 4);
    ExpectCompressedSignedInt(minusOneSig, -1, 4);
    ExpectCompressedSignedInt(minusEightThousandSig, minusEightThousandValue, 4);
    ExpectCompressedSignedInt(smallestSig, smallestValue, 4);
}

TEST(CorSigUncompressSignedIntTest, ReadsLowerBoundsOfArrayShape)
{
    // The lower bounds part of the array shape of ELEMENT_TYPE_ARRAY: the count of the lower bounds followed by
    // the bounds themselves, here the count 2 and the bounds -1 and 5.
    const std::vector<uint8_t> sig{0x02, 0x7F, 0x0A};
    PCCOR_SIGNATURE pSig = sig.data();

    DWORD lowerBoundCount = 0;
    ASSERT_EQ(CorSigUncompressData_EndPtr(pSig, SigEnd(sig), lowerBoundCount), S_OK);
    EXPECT_EQ(lowerBoundCount, 2U);

    int lowerBound = sentinelInt;
    ASSERT_EQ(CorSigUncompressSignedInt_EndPtr(pSig, SigEnd(sig), lowerBound), S_OK);
    EXPECT_EQ(lowerBound, -1);
    ASSERT_EQ(CorSigUncompressSignedInt_EndPtr(pSig, SigEnd(sig), lowerBound), S_OK);
    EXPECT_EQ(lowerBound, 5);
    EXPECT_EQ(pSig, SigEnd(sig));
}

TEST(CorSigUncompressSignedIntTest, LeavesBytesAfterValueUnread)
{
    const std::vector<uint8_t> sig{0xBF, 0xFE, 0x00};
    PCCOR_SIGNATURE pSig = sig.data();

    int value = sentinelInt;
    ASSERT_EQ(CorSigUncompressSignedInt_EndPtr(pSig, SigEnd(sig), value), S_OK);
    EXPECT_EQ(value, 8191);
    EXPECT_EQ(pSig, sig.data() + 2);
}

TEST(CorSigUncompressSignedIntTest, FailsOnEmptyBuffer)
{
    const std::vector<uint8_t> sig;
    PCCOR_SIGNATURE pSig = sig.data();

    int value = sentinelInt;
    EXPECT_EQ(CorSigUncompressSignedInt_EndPtr(pSig, SigEnd(sig), value), META_E_BAD_SIGNATURE);
    EXPECT_EQ(value, sentinelInt);
    EXPECT_EQ(pSig, sig.data());
}

TEST(CorSigUncompressSignedIntTest, FailsOnTruncatedTwoByteValue)
{
    // The buffer holds the two-byte prefix without the second byte of the value.
    const std::vector<uint8_t> sig{0x80};
    PCCOR_SIGNATURE pSig = sig.data();

    int value = sentinelInt;
    EXPECT_EQ(CorSigUncompressSignedInt_EndPtr(pSig, SigEnd(sig), value), META_E_BAD_SIGNATURE);
    EXPECT_EQ(value, sentinelInt);
    EXPECT_EQ(pSig, sig.data());
}

TEST(CorSigUncompressSignedIntTest, FailsOnTruncatedFourByteValue)
{
    // The buffer holds the four-byte prefix and two of the three bytes that follow it.
    const std::vector<uint8_t> sig{0xC0, 0x00, 0x40};
    PCCOR_SIGNATURE pSig = sig.data();

    int value = sentinelInt;
    EXPECT_EQ(CorSigUncompressSignedInt_EndPtr(pSig, SigEnd(sig), value), META_E_BAD_SIGNATURE);
    EXPECT_EQ(value, sentinelInt);
    EXPECT_EQ(pSig, sig.data());
}

TEST(CorSigUncompressSignedIntTest, FailsOnInvalidEncoding)
{
    // 111xxxxx is not a compressed integer encoding, even though the buffer has the four bytes that a
    // four-byte value would occupy.
    const std::vector<uint8_t> sig{0xE0, 0x00, 0x40, 0x00};
    PCCOR_SIGNATURE pSig = sig.data();

    int value = sentinelInt;
    EXPECT_EQ(CorSigUncompressSignedInt_EndPtr(pSig, SigEnd(sig), value), META_E_BAD_SIGNATURE);
    EXPECT_EQ(value, sentinelInt);
    EXPECT_EQ(pSig, sig.data());
}

TEST(CorSigUncompressSignedIntTest, FailsWhenEndOfBufferCutsValue)
{
    // The end of the signature cuts the four-byte value, although the buffer itself has all four bytes of it.
    const std::vector<uint8_t> sig{0xDF, 0xFF, 0xC0, 0x01};
    PCCOR_SIGNATURE pSig = sig.data();

    int value = sentinelInt;
    EXPECT_EQ(CorSigUncompressSignedInt_EndPtr(pSig, sig.data() + 3, value), META_E_BAD_SIGNATURE);
    EXPECT_EQ(value, sentinelInt);
    EXPECT_EQ(pSig, sig.data());
}

} // unnamed namespace
