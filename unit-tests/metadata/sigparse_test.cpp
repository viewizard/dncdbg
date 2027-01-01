// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Signature parsing of the metadata layer (src/metadata/sigparse.cpp).
//
// The parser reads the signature blobs of the metadata tables (ECMA-335 II.23.2): the element types a signature
// is built from, the generic arguments of generic instantiations, the modifiers of method parameters and the
// field and local constant signatures. The tests assemble the signature buffers from the ECMA-335 encodings, so
// the bytes that the parser sees are visible in the tests themselves, and check the parsed element types, the
// generated type names and the position of the signature pointer after the parse. The metadata (type names by
// token and the flags of the method parameters) is served by MetadataTestUtil::FakeMetaDataImport.

#include "metadata/sigparse.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace
{

using DNCDbg::ApplyGenericMethodParameters;
using DNCDbg::ApplyGenericTypeParameters;
using DNCDbg::GetMethodArgCount;
using DNCDbg::ParseElementType;
using DNCDbg::ParseFieldSig;
using DNCDbg::ParseLiteralFieldSig;
using DNCDbg::ParseLiteralLocalSig;
using DNCDbg::ParseMethodSig;
using DNCDbg::SigConstant;
using DNCDbg::SigElementType;
using MetadataTestUtil::FakeMetaDataImport;

// -----------------------------------------------------------------------------
// Signature buffers of the tests
// -----------------------------------------------------------------------------

// Calling convention kinds in the low nibble of the calling convention byte (ECMA-335 II.23.2.1) and the GENERIC
// and HASTHIS flags of the same byte.
constexpr uint8_t callingConvDefault = 0x00;
constexpr uint8_t callingConvVararg = 0x05;
constexpr uint8_t callingConvField = 0x06;
constexpr uint8_t callingConvGeneric = 0x10;
constexpr uint8_t callingConvHasThis = 0x20;

// Tags of the TypeDefOrRefEncoded token encoding (ECMA-335 II.23.2.8).
constexpr uint32_t typeDefTokenTag = 0;
constexpr uint32_t typeRefTokenTag = 1;

// Limits and prefix markers of the compressed unsigned integer encoding (ECMA-335 II.23.2): 0xxxxxxx for one byte,
// 10xxxxxx xxxxxxxx for two bytes and 110xxxxx xxxxxxxx xxxxxxxx xxxxxxxx for four bytes.
constexpr uint32_t compressedUint1ByteMax = 0x7FU;
constexpr uint32_t compressedUint2ByteMax = 0x3FFFU;
constexpr uint32_t compressedUint2BytePrefix = 0x80U;
constexpr uint32_t compressedUint4BytePrefix = 0xC0U;
constexpr uint32_t bitsPerByte = 8;
constexpr uint32_t byteMask = 0xFFU;

// The largest value of the compressed unsigned integer encoding (29 bits), and the encoding of the signed value -1.
constexpr uint32_t maxCompressedUint = 0x1FFFFFFFU;
constexpr uint32_t compressedSignedMinusOne = 0x7FU;

// Non-zero values that the tests store in an output before a call, to check that the call resets the output: a
// count reported by the signature parsing and the raw value length of a parsed constant.
constexpr uint32_t staleCount = 5;
constexpr ULONG staleRawValueLength = 5;

// The rank limit that the parser clamps the rank of a multi-dimensional array to, and a rank above the limit used
// to check the clamping.
constexpr uint32_t maxArrayRank = 32;
constexpr uint32_t oversizedArrayRank = maxArrayRank + 1;

// The byte that follows the expected end of a signature and must not be consumed by the parser.
constexpr uint8_t trailingSentinelByte = 0xAAU;

// The marker byte that encodes a null string constant.
constexpr uint8_t nullStringMarker = 0xFFU;

// An element type byte that the CorElementType enumeration cannot hold, which no signature may contain.
constexpr uint8_t outOfRangeElementTypeByte = 0xFFU;

// Array sizes of the array shape tests.
constexpr uint32_t firstArraySize = 5;
constexpr uint32_t secondArraySize = 7;

// Returns the end of the signature buffer `sig`: the position of the byte that follows its last byte.
PCCOR_SIGNATURE SigEnd(const std::vector<uint8_t> &sig)
{
    return sig.data() + sig.size();
}

// Appends the element type byte of `elemType` to `sig`.
void AppendElementType(std::vector<uint8_t> &sig, CorElementType elemType)
{
    sig.push_back(static_cast<uint8_t>(elemType));
}

// Appends a compressed unsigned integer (ECMA-335 II.23.2) to `sig`.
void AppendCompressedUint(std::vector<uint8_t> &sig, uint32_t value)
{
    if (value <= compressedUint1ByteMax)
    {
        sig.push_back(static_cast<uint8_t>(value));
        return;
    }

    if (value <= compressedUint2ByteMax)
    {
        sig.push_back(static_cast<uint8_t>((value >> bitsPerByte) | compressedUint2BytePrefix));
        sig.push_back(static_cast<uint8_t>(value & byteMask));
        return;
    }

    sig.push_back(static_cast<uint8_t>((value >> (3 * bitsPerByte)) | compressedUint4BytePrefix));
    sig.push_back(static_cast<uint8_t>((value >> (2 * bitsPerByte)) & byteMask));
    sig.push_back(static_cast<uint8_t>((value >> bitsPerByte) & byteMask));
    sig.push_back(static_cast<uint8_t>(value & byteMask));
}

// Appends a TypeDefOrRefEncoded token (ECMA-335 II.23.2.8) to `sig`.
void AppendTypeToken(std::vector<uint8_t> &sig, mdToken token, uint32_t tag)
{
    AppendCompressedUint(sig, (RidFromToken(token) << 2) | tag);
}

// Appends a generic instantiation (ECMA-335 II.23.2.12) of the class or value type `token` with `argCount` generic
// arguments to `sig`. The bytes of the generic arguments must follow.
void AppendGenericInstPrefix(std::vector<uint8_t> &sig, CorElementType innerElemType, mdToken token, uint32_t tag,
                             uint32_t argCount)
{
    AppendElementType(sig, ELEMENT_TYPE_GENERICINST);
    AppendElementType(sig, innerElemType);
    AppendTypeToken(sig, token, tag);
    AppendCompressedUint(sig, argCount);
}

// Appends an array shape (ECMA-335 II.23.2.13) with the given rank and no sizes or lower bounds to `sig`. A rank
// of 0 ends the shape, so no further bytes are appended for it.
void AppendArrayShape(std::vector<uint8_t> &sig, uint32_t rank)
{
    AppendCompressedUint(sig, rank);
    if (rank != 0)
    {
        AppendCompressedUint(sig, 0); // Number of sizes.
        AppendCompressedUint(sig, 0); // Number of lower bounds.
    }
}

// A primitive element type and the System.* type it is an alias of.
struct TypeAliasCase
{
    CorElementType elemType;
    CorElementType aliasElemType;
    const char *pAliasName;
};

// The built-in primitive element types and their System.* aliases.
constexpr std::array<TypeAliasCase, 16> typeAliasCases{{
    {ELEMENT_TYPE_BOOLEAN, ELEMENT_TYPE_VALUETYPE, "System.Boolean"},
    {ELEMENT_TYPE_CHAR, ELEMENT_TYPE_VALUETYPE, "System.Char"},
    {ELEMENT_TYPE_I1, ELEMENT_TYPE_VALUETYPE, "System.SByte"},
    {ELEMENT_TYPE_U1, ELEMENT_TYPE_VALUETYPE, "System.Byte"},
    {ELEMENT_TYPE_I2, ELEMENT_TYPE_VALUETYPE, "System.Int16"},
    {ELEMENT_TYPE_U2, ELEMENT_TYPE_VALUETYPE, "System.UInt16"},
    {ELEMENT_TYPE_I4, ELEMENT_TYPE_VALUETYPE, "System.Int32"},
    {ELEMENT_TYPE_U4, ELEMENT_TYPE_VALUETYPE, "System.UInt32"},
    {ELEMENT_TYPE_I8, ELEMENT_TYPE_VALUETYPE, "System.Int64"},
    {ELEMENT_TYPE_U8, ELEMENT_TYPE_VALUETYPE, "System.UInt64"},
    {ELEMENT_TYPE_R4, ELEMENT_TYPE_VALUETYPE, "System.Single"},
    {ELEMENT_TYPE_R8, ELEMENT_TYPE_VALUETYPE, "System.Double"},
    {ELEMENT_TYPE_I, ELEMENT_TYPE_VALUETYPE, "System.IntPtr"},
    {ELEMENT_TYPE_U, ELEMENT_TYPE_VALUETYPE, "System.UIntPtr"},
    {ELEMENT_TYPE_OBJECT, ELEMENT_TYPE_CLASS, "System.Object"},
    {ELEMENT_TYPE_STRING, ELEMENT_TYPE_CLASS, "System.String"},
}};

// -----------------------------------------------------------------------------
// SigElementType
// -----------------------------------------------------------------------------

TEST(SigElementTypeTest, DefaultConstructedElementHasDefaultFields)
{
    const SigElementType elementType;

    EXPECT_EQ(elementType.elemType, ELEMENT_TYPE_MAX);
    EXPECT_TRUE(elementType.metadataTypeName.empty());
    EXPECT_EQ(elementType.typeToken, mdTokenNil);
    EXPECT_TRUE(elementType.parameterModifier.empty());
    EXPECT_EQ(elementType.genericElemType, ELEMENT_TYPE_END);
    EXPECT_EQ(elementType.varNum, 0U);
}

TEST(SigElementTypeTest, ConstructorSetsElementTypeAndMetadataName)
{
    const SigElementType elementType(ELEMENT_TYPE_VALUETYPE, "System.Int32");

    EXPECT_EQ(elementType.elemType, ELEMENT_TYPE_VALUETYPE);
    EXPECT_EQ(elementType.metadataTypeName, "System.Int32");
    EXPECT_EQ(elementType.typeToken, mdTokenNil);
    EXPECT_TRUE(elementType.parameterModifier.empty());
    EXPECT_EQ(elementType.genericElemType, ELEMENT_TYPE_END);
    EXPECT_EQ(elementType.varNum, 0U);
}

TEST(SigElementTypeTest, ClearResetsAllFields)
{
    SigElementType elementType(ELEMENT_TYPE_CLASS, "Ns.Type");
    elementType.typeToken = TokenFromRid(1, mdtTypeDef);
    elementType.parameterModifier = "ref";
    elementType.genericElemType = ELEMENT_TYPE_VAR;
    elementType.varNum = 3;

    elementType.Clear();

    EXPECT_EQ(elementType.elemType, ELEMENT_TYPE_MAX);
    EXPECT_TRUE(elementType.metadataTypeName.empty());
    EXPECT_EQ(elementType.typeToken, mdTokenNil);
    EXPECT_TRUE(elementType.parameterModifier.empty());
    EXPECT_EQ(elementType.genericElemType, ELEMENT_TYPE_END);
    EXPECT_EQ(elementType.varNum, 0U);
}

TEST(SigElementTypeTest, RecognizesPrimitiveTypeAliases)
{
    for (const TypeAliasCase &aliasCase : typeAliasCases)
    {
        EXPECT_TRUE(SigElementType::isAlias(aliasCase.elemType, aliasCase.aliasElemType, aliasCase.pAliasName))
            << "element type " << static_cast<uint32_t>(aliasCase.elemType);
    }
}

TEST(SigElementTypeTest, RejectsNonAliasCombinations)
{
    struct NonAliasCase
    {
        CorElementType elemType1;
        CorElementType elemType2;
        const char *pName2;
    };

    constexpr std::array<NonAliasCase, 12> nonAliasCases{{
        // The alias must be described by the matching element type.
        {ELEMENT_TYPE_BOOLEAN, ELEMENT_TYPE_CLASS, "System.Boolean"},
        {ELEMENT_TYPE_I4, ELEMENT_TYPE_CLASS, "System.Int32"},
        {ELEMENT_TYPE_OBJECT, ELEMENT_TYPE_VALUETYPE, "System.Object"},
        {ELEMENT_TYPE_STRING, ELEMENT_TYPE_VALUETYPE, "System.String"},
        // The alias name must match the element type.
        {ELEMENT_TYPE_I4, ELEMENT_TYPE_VALUETYPE, "System.Int64"},
        {ELEMENT_TYPE_I4, ELEMENT_TYPE_VALUETYPE, "system.int32"},
        {ELEMENT_TYPE_I4, ELEMENT_TYPE_VALUETYPE, ""},
        // Element types without an alias.
        {ELEMENT_TYPE_VOID, ELEMENT_TYPE_VALUETYPE, "System.Void"},
        {ELEMENT_TYPE_VAR, ELEMENT_TYPE_VALUETYPE, "System.Int32"},
        {ELEMENT_TYPE_VALUETYPE, ELEMENT_TYPE_VALUETYPE, "System.Int32"},
        {ELEMENT_TYPE_END, ELEMENT_TYPE_VALUETYPE, "System.Int32"},
        {ELEMENT_TYPE_MAX, ELEMENT_TYPE_VALUETYPE, "System.Int32"},
    }};

    for (const NonAliasCase &nonAliasCase : nonAliasCases)
    {
        EXPECT_FALSE(SigElementType::isAlias(nonAliasCase.elemType1, nonAliasCase.elemType2, nonAliasCase.pName2))
            << "element type " << static_cast<uint32_t>(nonAliasCase.elemType1) << ", alias element type "
            << static_cast<uint32_t>(nonAliasCase.elemType2) << ", name '" << nonAliasCase.pName2 << '\'';
    }
}

TEST(SigElementTypeTest, ComparesEqualElementTypesAndNames)
{
    const SigElementType elementType(ELEMENT_TYPE_I4, "int");

    EXPECT_TRUE(elementType == SigElementType(ELEMENT_TYPE_I4, "int"));
    EXPECT_FALSE(elementType != SigElementType(ELEMENT_TYPE_I4, "int"));
    EXPECT_FALSE(elementType == SigElementType(ELEMENT_TYPE_I4, "uint"));
    EXPECT_FALSE(elementType == SigElementType(ELEMENT_TYPE_U4, "int"));
    EXPECT_TRUE(elementType != SigElementType(ELEMENT_TYPE_U4, "int"));
}

TEST(SigElementTypeTest, ComparesAliasedElementTypesAsEqual)
{
    for (const TypeAliasCase &aliasCase : typeAliasCases)
    {
        const SigElementType primitiveType(aliasCase.elemType, "primitive");
        const SigElementType aliasedType(aliasCase.aliasElemType, aliasCase.pAliasName);

        EXPECT_TRUE(primitiveType == aliasedType) << "element type " << static_cast<uint32_t>(aliasCase.elemType);
        EXPECT_TRUE(aliasedType == primitiveType) << "element type " << static_cast<uint32_t>(aliasCase.elemType);
        EXPECT_FALSE(primitiveType != aliasedType) << "element type " << static_cast<uint32_t>(aliasCase.elemType);
    }
}

TEST(SigElementTypeTest, DoesNotCompareUnresolvedGenericElements)
{
    SigElementType varElement(ELEMENT_TYPE_VAR, "");
    varElement.genericElemType = ELEMENT_TYPE_VAR;
    SigElementType sameVarElement(ELEMENT_TYPE_VAR, "");
    sameVarElement.genericElemType = ELEMENT_TYPE_VAR;

    // A generic element type must be replaced with the real type before the comparison, so unresolved generic
    // elements are never equal, even to an identical element.
    EXPECT_FALSE(varElement == sameVarElement);

    SigElementType appliedVarElement(ELEMENT_TYPE_I4, "int");
    appliedVarElement.genericElemType = ELEMENT_TYPE_VAR;
    EXPECT_FALSE(appliedVarElement == SigElementType(ELEMENT_TYPE_I4, "int"));
    EXPECT_FALSE(SigElementType(ELEMENT_TYPE_I4, "int") == appliedVarElement);

    SigElementType appliedMVarElement(ELEMENT_TYPE_I4, "int");
    appliedMVarElement.genericElemType = ELEMENT_TYPE_MVAR;
    EXPECT_FALSE(appliedMVarElement == SigElementType(ELEMENT_TYPE_I4, "int"));

    SigElementType leftElement(ELEMENT_TYPE_I4, "int");
    leftElement.genericElemType = ELEMENT_TYPE_VAR;
    SigElementType rightElement(ELEMENT_TYPE_I4, "int");
    rightElement.genericElemType = ELEMENT_TYPE_MVAR;
    EXPECT_FALSE(leftElement == rightElement);
}

TEST(SigElementTypeTest, IgnoresNonTypeFieldsInComparison)
{
    constexpr ULONG ignoredVarNum = 5;

    SigElementType elementType(ELEMENT_TYPE_I4, "int");
    elementType.parameterModifier = "ref";
    elementType.typeToken = TokenFromRid(2, mdtTypeDef);

    SigElementType otherElement(ELEMENT_TYPE_I4, "int");
    otherElement.varNum = ignoredVarNum;

    EXPECT_TRUE(elementType == otherElement);
}

// -----------------------------------------------------------------------------
// SigConstant
// -----------------------------------------------------------------------------

TEST(SigConstantTest, DefaultConstructedConstantIsEmpty)
{
    const SigConstant sigConstant;

    EXPECT_EQ(sigConstant.elementType.elemType, ELEMENT_TYPE_MAX);
    EXPECT_TRUE(sigConstant.elementType.metadataTypeName.empty());
    EXPECT_TRUE(sigConstant.args.empty());
    EXPECT_EQ(sigConstant.pRawValue, nullptr);
    EXPECT_EQ(sigConstant.rawValueLength, 0U);
}

TEST(SigConstantTest, ClearResetsAllFields)
{
    const std::vector<uint8_t> value{0x2A};
    SigConstant sigConstant;
    sigConstant.elementType.elemType = ELEMENT_TYPE_I4;
    sigConstant.elementType.metadataTypeName = "int";
    sigConstant.elementType.typeToken = TokenFromRid(1, mdtTypeDef);
    sigConstant.elementType.parameterModifier = "ref";
    sigConstant.elementType.genericElemType = ELEMENT_TYPE_VAR;
    sigConstant.elementType.varNum = 2;
    sigConstant.args.emplace_back("int");
    sigConstant.pRawValue = value.data();
    sigConstant.rawValueLength = 1;

    sigConstant.Clear();

    EXPECT_EQ(sigConstant.elementType.elemType, ELEMENT_TYPE_MAX);
    EXPECT_TRUE(sigConstant.elementType.metadataTypeName.empty());
    EXPECT_EQ(sigConstant.elementType.typeToken, mdTokenNil);
    EXPECT_TRUE(sigConstant.elementType.parameterModifier.empty());
    EXPECT_EQ(sigConstant.elementType.genericElemType, ELEMENT_TYPE_END);
    EXPECT_EQ(sigConstant.elementType.varNum, 0U);
    EXPECT_TRUE(sigConstant.args.empty());
    EXPECT_EQ(sigConstant.pRawValue, nullptr);
    EXPECT_EQ(sigConstant.rawValueLength, 0U);
}

// -----------------------------------------------------------------------------
// ParseElementType()
// -----------------------------------------------------------------------------

TEST(ParseElementTypeTest, ParsesBuiltInTypes)
{
    struct BuiltInTypeCase
    {
        CorElementType elemType;
        const char *pMetadataName;
    };

    constexpr std::array<BuiltInTypeCase, 17> builtInTypes{{
        {ELEMENT_TYPE_VOID, "void"},
        {ELEMENT_TYPE_BOOLEAN, "bool"},
        {ELEMENT_TYPE_CHAR, "char"},
        {ELEMENT_TYPE_I1, "sbyte"},
        {ELEMENT_TYPE_U1, "byte"},
        {ELEMENT_TYPE_I2, "short"},
        {ELEMENT_TYPE_U2, "ushort"},
        {ELEMENT_TYPE_I4, "int"},
        {ELEMENT_TYPE_U4, "uint"},
        {ELEMENT_TYPE_I8, "long"},
        {ELEMENT_TYPE_U8, "ulong"},
        {ELEMENT_TYPE_R4, "float"},
        {ELEMENT_TYPE_R8, "double"},
        {ELEMENT_TYPE_I, "nint"},
        {ELEMENT_TYPE_U, "nuint"},
        {ELEMENT_TYPE_STRING, "string"},
        {ELEMENT_TYPE_OBJECT, "object"},
    }};

    for (const BuiltInTypeCase &builtInType : builtInTypes)
    {
        std::vector<uint8_t> sig;
        AppendElementType(sig, builtInType.elemType);
        PCCOR_SIGNATURE pSig = sig.data();
        const PCCOR_SIGNATURE pSigEnd = SigEnd(sig);

        SigElementType elementType;
        ASSERT_EQ(ParseElementType(nullptr, pSig, pSigEnd, 0, elementType, nullptr, true), S_OK)
            << "element type " << static_cast<uint32_t>(builtInType.elemType);
        EXPECT_EQ(pSig, pSigEnd);
        EXPECT_EQ(elementType.elemType, builtInType.elemType);
        EXPECT_EQ(elementType.metadataTypeName, builtInType.pMetadataName);
        EXPECT_EQ(elementType.typeToken, mdTokenNil);
        EXPECT_TRUE(elementType.parameterModifier.empty());
        EXPECT_EQ(elementType.genericElemType, ELEMENT_TYPE_END);
        EXPECT_EQ(elementType.varNum, 0U);
    }
}

TEST(ParseElementTypeTest, LeavesNameEmptyWithoutNameRequest)
{
    std::vector<uint8_t> sig;
    AppendElementType(sig, ELEMENT_TYPE_I4);
    PCCOR_SIGNATURE pSig = sig.data();
    const PCCOR_SIGNATURE pSigEnd = SigEnd(sig);

    SigElementType elementType;
    ASSERT_EQ(ParseElementType(nullptr, pSig, pSigEnd, 0, elementType, nullptr, false), S_OK);
    EXPECT_EQ(pSig, pSigEnd);
    EXPECT_EQ(elementType.elemType, ELEMENT_TYPE_I4);
    EXPECT_TRUE(elementType.metadataTypeName.empty());
}

TEST(ParseElementTypeTest, ParsesClassAndValueTypeTokens)
{
    FakeMetaDataImport metadataImport;
    const mdTypeRef classRef = metadataImport.AddTypeRef(W("Ns.Class"));
    const mdTypeDef valueTypeDef = metadataImport.AddTypeDef(W("Ns.Struct"));
    const mdTypeDef outerType = metadataImport.AddTypeDef(W("Ns.Outer"));
    const mdTypeDef nestedType = metadataImport.AddNestedTypeDef(W("Inner"), outerType);

    struct TokenCase
    {
        CorElementType elemType;
        mdToken token;
        uint32_t tag;
        const char *pExpectedMetadataName;
    };

    const std::array<TokenCase, 3> tokenCases{{
        {ELEMENT_TYPE_CLASS, classRef, typeRefTokenTag, "Ns.Class"},
        {ELEMENT_TYPE_VALUETYPE, valueTypeDef, typeDefTokenTag, "Ns.Struct"},
        {ELEMENT_TYPE_CLASS, nestedType, typeDefTokenTag, "Ns.Outer+Inner"},
    }};

    for (const TokenCase &tokenCase : tokenCases)
    {
        std::vector<uint8_t> sig;
        AppendElementType(sig, tokenCase.elemType);
        AppendTypeToken(sig, tokenCase.token, tokenCase.tag);
        sig.push_back(trailingSentinelByte); // A sentinel byte that must not be consumed.

        PCCOR_SIGNATURE pSig = sig.data();
        const PCCOR_SIGNATURE pSigEnd = SigEnd(sig);
        SigElementType elementType;
        ASSERT_EQ(ParseElementType(&metadataImport, pSig, pSigEnd, 0, elementType, nullptr, true), S_OK);
        EXPECT_EQ(pSig, sig.data() + sig.size() - 1);
        EXPECT_EQ(*pSig, trailingSentinelByte);
        EXPECT_EQ(elementType.elemType, tokenCase.elemType);
        EXPECT_EQ(elementType.metadataTypeName, tokenCase.pExpectedMetadataName);
        EXPECT_EQ(elementType.typeToken, tokenCase.token);
    }
}

TEST(ParseElementTypeTest, ResolvesTypeTokenNameWithoutNameRequest)
{
    FakeMetaDataImport metadataImport;
    const mdTypeRef classRef = metadataImport.AddTypeRef(W("Ns.Class"));

    std::vector<uint8_t> sig;
    AppendElementType(sig, ELEMENT_TYPE_CLASS);
    AppendTypeToken(sig, classRef, typeRefTokenTag);
    PCCOR_SIGNATURE pSig = sig.data();
    const PCCOR_SIGNATURE pSigEnd = SigEnd(sig);

    SigElementType elementType;
    ASSERT_EQ(ParseElementType(&metadataImport, pSig, pSigEnd, 0, elementType, nullptr, false), S_OK);
    EXPECT_EQ(pSig, pSigEnd);
    EXPECT_EQ(elementType.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(elementType.metadataTypeName, "Ns.Class");
    EXPECT_EQ(elementType.typeToken, classRef);
}

TEST(ParseElementTypeTest, ParsesGenericParameterReferences)
{
    std::vector<uint8_t> varSig;
    AppendElementType(varSig, ELEMENT_TYPE_VAR);
    AppendCompressedUint(varSig, 3);
    PCCOR_SIGNATURE pVarSig = varSig.data();
    const PCCOR_SIGNATURE pVarSigEnd = SigEnd(varSig);

    SigElementType varElement;
    ASSERT_EQ(ParseElementType(nullptr, pVarSig, pVarSigEnd, 0, varElement, nullptr, true), S_OK);
    EXPECT_EQ(pVarSig, pVarSigEnd);
    EXPECT_EQ(varElement.elemType, ELEMENT_TYPE_VAR);
    EXPECT_TRUE(varElement.metadataTypeName.empty());
    EXPECT_EQ(varElement.typeToken, mdTokenNil);
    EXPECT_EQ(varElement.genericElemType, ELEMENT_TYPE_VAR);
    EXPECT_EQ(varElement.varNum, 3U);

    std::vector<uint8_t> mVarSig;
    AppendElementType(mVarSig, ELEMENT_TYPE_MVAR);
    AppendCompressedUint(mVarSig, 4);
    PCCOR_SIGNATURE pMVarSig = mVarSig.data();
    const PCCOR_SIGNATURE pMVarSigEnd = SigEnd(mVarSig);

    SigElementType mVarElement;
    ASSERT_EQ(ParseElementType(nullptr, pMVarSig, pMVarSigEnd, 0, mVarElement, nullptr, true), S_OK);
    EXPECT_EQ(pMVarSig, pMVarSigEnd);
    EXPECT_EQ(mVarElement.elemType, ELEMENT_TYPE_MVAR);
    EXPECT_TRUE(mVarElement.metadataTypeName.empty());
    EXPECT_EQ(mVarElement.typeToken, mdTokenNil);
    EXPECT_EQ(mVarElement.genericElemType, ELEMENT_TYPE_MVAR);
    EXPECT_EQ(mVarElement.varNum, 4U);
}

TEST(ParseElementTypeTest, SkipsCustomModifiers)
{
    FakeMetaDataImport metadataImport;
    const mdTypeRef modifierRef = metadataImport.AddTypeRef(W("System.Runtime.CompilerServices.IsVolatile"));
    const mdTypeRef classRef = metadataImport.AddTypeRef(W("Ns.Class"));

    std::vector<uint8_t> sig;
    AppendElementType(sig, ELEMENT_TYPE_CMOD_REQD);
    AppendTypeToken(sig, modifierRef, typeRefTokenTag);
    AppendElementType(sig, ELEMENT_TYPE_CMOD_OPT);
    AppendTypeToken(sig, modifierRef, typeRefTokenTag);
    AppendElementType(sig, ELEMENT_TYPE_I4);
    PCCOR_SIGNATURE pSig = sig.data();
    const PCCOR_SIGNATURE pSigEnd = SigEnd(sig);

    SigElementType elementType;
    ASSERT_EQ(ParseElementType(&metadataImport, pSig, pSigEnd, 0, elementType, nullptr, true), S_OK);
    EXPECT_EQ(pSig, pSigEnd);
    EXPECT_EQ(elementType.elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(elementType.metadataTypeName, "int");
    EXPECT_EQ(elementType.typeToken, mdTokenNil);

    std::vector<uint8_t> classSig;
    AppendElementType(classSig, ELEMENT_TYPE_CMOD_OPT);
    AppendTypeToken(classSig, modifierRef, typeRefTokenTag);
    AppendElementType(classSig, ELEMENT_TYPE_CLASS);
    AppendTypeToken(classSig, classRef, typeRefTokenTag);
    PCCOR_SIGNATURE pClassSig = classSig.data();
    const PCCOR_SIGNATURE pClassSigEnd = SigEnd(classSig);

    SigElementType classElement;
    ASSERT_EQ(ParseElementType(&metadataImport, pClassSig, pClassSigEnd, 0, classElement, nullptr, true), S_OK);
    EXPECT_EQ(pClassSig, pClassSigEnd);
    EXPECT_EQ(classElement.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(classElement.metadataTypeName, "Ns.Class");
    EXPECT_EQ(classElement.typeToken, classRef);
}

TEST(ParseElementTypeTest, ParsesArrayWrappers)
{
    std::vector<uint8_t> szArraySig;
    AppendElementType(szArraySig, ELEMENT_TYPE_SZARRAY);
    AppendElementType(szArraySig, ELEMENT_TYPE_STRING);
    PCCOR_SIGNATURE pSzArraySig = szArraySig.data();
    const PCCOR_SIGNATURE pSzArraySigEnd = SigEnd(szArraySig);

    SigElementType szArrayElement;
    ASSERT_EQ(ParseElementType(nullptr, pSzArraySig, pSzArraySigEnd, 0, szArrayElement, nullptr, true), S_OK);
    EXPECT_EQ(pSzArraySig, pSzArraySigEnd);
    EXPECT_EQ(szArrayElement.elemType, ELEMENT_TYPE_SZARRAY);
    EXPECT_EQ(szArrayElement.metadataTypeName, "string[]");
    EXPECT_EQ(szArrayElement.typeToken, mdTokenNil);

    std::vector<uint8_t> multiDimSig;
    AppendElementType(multiDimSig, ELEMENT_TYPE_ARRAY);
    AppendElementType(multiDimSig, ELEMENT_TYPE_I4);
    AppendArrayShape(multiDimSig, 2);
    PCCOR_SIGNATURE pMultiDimSig = multiDimSig.data();
    const PCCOR_SIGNATURE pMultiDimSigEnd = SigEnd(multiDimSig);

    SigElementType multiDimElement;
    ASSERT_EQ(ParseElementType(nullptr, pMultiDimSig, pMultiDimSigEnd, 0, multiDimElement, nullptr, true), S_OK);
    EXPECT_EQ(pMultiDimSig, pMultiDimSigEnd);
    EXPECT_EQ(multiDimElement.elemType, ELEMENT_TYPE_ARRAY);
    EXPECT_EQ(multiDimElement.metadataTypeName, "int[,]");
    EXPECT_EQ(multiDimElement.typeToken, mdTokenNil);
}

TEST(ParseElementTypeTest, ParsesNestedArrays)
{
    std::vector<uint8_t> jaggedSig;
    AppendElementType(jaggedSig, ELEMENT_TYPE_SZARRAY);
    AppendElementType(jaggedSig, ELEMENT_TYPE_SZARRAY);
    AppendElementType(jaggedSig, ELEMENT_TYPE_STRING);
    PCCOR_SIGNATURE pJaggedSig = jaggedSig.data();
    const PCCOR_SIGNATURE pJaggedSigEnd = SigEnd(jaggedSig);

    SigElementType jaggedElement;
    ASSERT_EQ(ParseElementType(nullptr, pJaggedSig, pJaggedSigEnd, 0, jaggedElement, nullptr, true), S_OK);
    EXPECT_EQ(pJaggedSig, pJaggedSigEnd);
    EXPECT_EQ(jaggedElement.elemType, ELEMENT_TYPE_SZARRAY);
    EXPECT_EQ(jaggedElement.metadataTypeName, "string[][]");
}

TEST(ParseElementTypeTest, AppendsArraySuffixesOutermostFirst)
{
    // A single-dimensional array of two-dimensional arrays: SZARRAY ARRAY I4 shape(rank 2).
    std::vector<uint8_t> szArrayOfArraySig;
    AppendElementType(szArrayOfArraySig, ELEMENT_TYPE_SZARRAY);
    AppendElementType(szArrayOfArraySig, ELEMENT_TYPE_ARRAY);
    AppendElementType(szArrayOfArraySig, ELEMENT_TYPE_I4);
    AppendArrayShape(szArrayOfArraySig, 2);
    PCCOR_SIGNATURE pSzArrayOfArraySig = szArrayOfArraySig.data();
    const PCCOR_SIGNATURE pSzArrayOfArraySigEnd = SigEnd(szArrayOfArraySig);

    SigElementType szArrayOfArrayElement;
    ASSERT_EQ(
        ParseElementType(nullptr, pSzArrayOfArraySig, pSzArrayOfArraySigEnd, 0, szArrayOfArrayElement, nullptr, true),
        S_OK);
    EXPECT_EQ(pSzArrayOfArraySig, pSzArrayOfArraySigEnd);
    EXPECT_EQ(szArrayOfArrayElement.elemType, ELEMENT_TYPE_SZARRAY);
    EXPECT_EQ(szArrayOfArrayElement.metadataTypeName, "int[][,]");

    // A two-dimensional array of single-dimensional arrays: ARRAY SZARRAY I4 shape(rank 2).
    std::vector<uint8_t> arrayOfSzArraySig;
    AppendElementType(arrayOfSzArraySig, ELEMENT_TYPE_ARRAY);
    AppendElementType(arrayOfSzArraySig, ELEMENT_TYPE_SZARRAY);
    AppendElementType(arrayOfSzArraySig, ELEMENT_TYPE_I4);
    AppendArrayShape(arrayOfSzArraySig, 2);
    PCCOR_SIGNATURE pArrayOfSzArraySig = arrayOfSzArraySig.data();
    const PCCOR_SIGNATURE pArrayOfSzArraySigEnd = SigEnd(arrayOfSzArraySig);

    SigElementType arrayOfSzArrayElement;
    ASSERT_EQ(
        ParseElementType(nullptr, pArrayOfSzArraySig, pArrayOfSzArraySigEnd, 0, arrayOfSzArrayElement, nullptr, true),
        S_OK);
    EXPECT_EQ(pArrayOfSzArraySig, pArrayOfSzArraySigEnd);
    EXPECT_EQ(arrayOfSzArrayElement.elemType, ELEMENT_TYPE_ARRAY);
    EXPECT_EQ(arrayOfSzArrayElement.metadataTypeName, "int[,][]");

    // A two-dimensional array of three-dimensional arrays: ARRAY ARRAY I4 shape(rank 3) shape(rank 2).
    std::vector<uint8_t> arrayOfArraySig;
    AppendElementType(arrayOfArraySig, ELEMENT_TYPE_ARRAY);
    AppendElementType(arrayOfArraySig, ELEMENT_TYPE_ARRAY);
    AppendElementType(arrayOfArraySig, ELEMENT_TYPE_I4);
    AppendArrayShape(arrayOfArraySig, 3);
    AppendArrayShape(arrayOfArraySig, 2);
    PCCOR_SIGNATURE pArrayOfArraySig = arrayOfArraySig.data();
    const PCCOR_SIGNATURE pArrayOfArraySigEnd = SigEnd(arrayOfArraySig);

    SigElementType arrayOfArrayElement;
    ASSERT_EQ(ParseElementType(nullptr, pArrayOfArraySig, pArrayOfArraySigEnd, 0, arrayOfArrayElement, nullptr, true),
              S_OK);
    EXPECT_EQ(pArrayOfArraySig, pArrayOfArraySigEnd);
    EXPECT_EQ(arrayOfArrayElement.elemType, ELEMENT_TYPE_ARRAY);
    EXPECT_EQ(arrayOfArrayElement.metadataTypeName, "int[,][,,]");
}

TEST(ParseElementTypeTest, ConsumesArrayShapeData)
{
    std::vector<uint8_t> sig;
    AppendElementType(sig, ELEMENT_TYPE_ARRAY);
    AppendElementType(sig, ELEMENT_TYPE_I4);
    AppendCompressedUint(sig, 2); // Rank.
    AppendCompressedUint(sig, 2); // Number of sizes.
    AppendCompressedUint(sig, firstArraySize);
    AppendCompressedUint(sig, secondArraySize);
    AppendCompressedUint(sig, 2);                        // Number of lower bounds.
    AppendCompressedUint(sig, 0x00);                     // Compressed signed lower bound 0.
    AppendCompressedUint(sig, compressedSignedMinusOne); // Compressed signed lower bound -1.
    sig.push_back(trailingSentinelByte);                 // A sentinel byte that must not be consumed.

    PCCOR_SIGNATURE pSig = sig.data();
    const PCCOR_SIGNATURE pSigEnd = SigEnd(sig);
    SigElementType elementType;
    ASSERT_EQ(ParseElementType(nullptr, pSig, pSigEnd, 0, elementType, nullptr, true), S_OK);
    EXPECT_EQ(pSig, sig.data() + sig.size() - 1);
    EXPECT_EQ(*pSig, trailingSentinelByte);
    EXPECT_EQ(elementType.elemType, ELEMENT_TYPE_ARRAY);
    EXPECT_EQ(elementType.metadataTypeName, "int[,]");
}

TEST(ParseElementTypeTest, ClampsOversizedArrayRank)
{
    std::vector<uint8_t> sig;
    AppendElementType(sig, ELEMENT_TYPE_ARRAY);
    AppendElementType(sig, ELEMENT_TYPE_I4);
    AppendArrayShape(sig, oversizedArrayRank);
    PCCOR_SIGNATURE pSig = sig.data();
    const PCCOR_SIGNATURE pSigEnd = SigEnd(sig);

    SigElementType elementType;
    ASSERT_EQ(ParseElementType(nullptr, pSig, pSigEnd, 0, elementType, nullptr, true), S_OK);
    EXPECT_EQ(pSig, pSigEnd);
    EXPECT_EQ(elementType.elemType, ELEMENT_TYPE_ARRAY);
    // The rank is clamped to `maxArrayRank` dimensions.
    const std::string expectedName = std::string("int[") + std::string(maxArrayRank - 1, ',') + "]";
    EXPECT_EQ(elementType.metadataTypeName, expectedName);
}

TEST(ParseElementTypeTest, IgnoresZeroArrayRank)
{
    // A rank of 0 ends the array shape without further data and adds no array suffix.
    std::vector<uint8_t> sig;
    AppendElementType(sig, ELEMENT_TYPE_ARRAY);
    AppendElementType(sig, ELEMENT_TYPE_STRING);
    AppendArrayShape(sig, 0);
    PCCOR_SIGNATURE pSig = sig.data();
    const PCCOR_SIGNATURE pSigEnd = SigEnd(sig);

    SigElementType elementType;
    ASSERT_EQ(ParseElementType(nullptr, pSig, pSigEnd, 0, elementType, nullptr, true), S_OK);
    EXPECT_EQ(pSig, pSigEnd);
    EXPECT_EQ(elementType.elemType, ELEMENT_TYPE_ARRAY);
    EXPECT_EQ(elementType.metadataTypeName, "string");
}

TEST(ParseElementTypeTest, ParsesParameterModifiers)
{
    struct ModifierCase
    {
        DWORD flags;
        const char *pExpectedModifier;
    };

    constexpr std::array<ModifierCase, 4> modifierCases{{
        {0, "ref"},
        {pdIn, "in"},
        {pdOut, "out"},
        {pdIn | pdOut, "ref"},
    }};

    for (const ModifierCase &modifierCase : modifierCases)
    {
        std::vector<uint8_t> sig;
        AppendElementType(sig, ELEMENT_TYPE_BYREF);
        AppendElementType(sig, ELEMENT_TYPE_I4);
        PCCOR_SIGNATURE pSig = sig.data();
        const PCCOR_SIGNATURE pSigEnd = SigEnd(sig);

        SigElementType elementType;
        ASSERT_EQ(ParseElementType(nullptr, pSig, pSigEnd, modifierCase.flags, elementType, nullptr, true), S_OK)
            << "flags " << modifierCase.flags;
        EXPECT_EQ(pSig, pSigEnd);
        EXPECT_EQ(elementType.elemType, ELEMENT_TYPE_I4);
        EXPECT_EQ(elementType.metadataTypeName, "int");
        EXPECT_EQ(elementType.parameterModifier, modifierCase.pExpectedModifier);
    }
}

TEST(ParseElementTypeTest, ParsesByRefWrappedTypes)
{
    std::vector<uint8_t> arraySig;
    AppendElementType(arraySig, ELEMENT_TYPE_BYREF);
    AppendElementType(arraySig, ELEMENT_TYPE_SZARRAY);
    AppendElementType(arraySig, ELEMENT_TYPE_STRING);
    PCCOR_SIGNATURE pArraySig = arraySig.data();
    const PCCOR_SIGNATURE pArraySigEnd = SigEnd(arraySig);

    SigElementType arrayElement;
    ASSERT_EQ(ParseElementType(nullptr, pArraySig, pArraySigEnd, pdOut, arrayElement, nullptr, true), S_OK);
    EXPECT_EQ(pArraySig, pArraySigEnd);
    EXPECT_EQ(arrayElement.elemType, ELEMENT_TYPE_SZARRAY);
    EXPECT_EQ(arrayElement.metadataTypeName, "string[]");
    EXPECT_EQ(arrayElement.parameterModifier, "out");

    std::vector<uint8_t> genericSig;
    AppendElementType(genericSig, ELEMENT_TYPE_BYREF);
    AppendElementType(genericSig, ELEMENT_TYPE_VAR);
    AppendCompressedUint(genericSig, 2);
    PCCOR_SIGNATURE pGenericSig = genericSig.data();
    const PCCOR_SIGNATURE pGenericSigEnd = SigEnd(genericSig);

    SigElementType genericElement;
    ASSERT_EQ(ParseElementType(nullptr, pGenericSig, pGenericSigEnd, 0, genericElement, nullptr, true), S_OK);
    EXPECT_EQ(pGenericSig, pGenericSigEnd);
    EXPECT_EQ(genericElement.elemType, ELEMENT_TYPE_VAR);
    EXPECT_TRUE(genericElement.metadataTypeName.empty());
    EXPECT_EQ(genericElement.parameterModifier, "ref");
    EXPECT_EQ(genericElement.genericElemType, ELEMENT_TYPE_VAR);
    EXPECT_EQ(genericElement.varNum, 2U);
}

TEST(ParseElementTypeTest, RejectsUnsupportedElementTypes)
{
    const auto parseSingleByte = [](uint8_t elemTypeByte) -> HRESULT
    {
        const std::vector<uint8_t> sig{elemTypeByte};
        PCCOR_SIGNATURE pSig = sig.data();
        SigElementType elementType;
        return ParseElementType(nullptr, pSig, SigEnd(sig), 0, elementType, nullptr, true);
    };

    EXPECT_EQ(parseSingleByte(static_cast<uint8_t>(ELEMENT_TYPE_TYPEDBYREF)), E_NOTIMPL);
    EXPECT_EQ(parseSingleByte(static_cast<uint8_t>(ELEMENT_TYPE_PTR)), E_NOTIMPL);
    EXPECT_EQ(parseSingleByte(static_cast<uint8_t>(ELEMENT_TYPE_FNPTR)), E_INVALIDARG);
    EXPECT_EQ(parseSingleByte(static_cast<uint8_t>(ELEMENT_TYPE_PINNED)), E_INVALIDARG);
    EXPECT_EQ(parseSingleByte(static_cast<uint8_t>(ELEMENT_TYPE_SENTINEL)), E_INVALIDARG);
    EXPECT_EQ(parseSingleByte(static_cast<uint8_t>(ELEMENT_TYPE_MAX)), E_INVALIDARG);
    // A byte outside the values of the CorElementType enumeration is not an element type at all.
    EXPECT_EQ(parseSingleByte(outOfRangeElementTypeByte), E_INVALIDARG);

    // A generic instantiation must be based on a class or a value type.
    std::vector<uint8_t> genericSig;
    AppendElementType(genericSig, ELEMENT_TYPE_GENERICINST);
    AppendElementType(genericSig, ELEMENT_TYPE_VAR);
    PCCOR_SIGNATURE pGenericSig = genericSig.data();
    SigElementType genericElement;
    EXPECT_EQ(ParseElementType(nullptr, pGenericSig, SigEnd(genericSig), 0, genericElement, nullptr, true), E_NOTIMPL);
}

TEST(ParseElementTypeTest, FailsOnTruncatedSignature)
{
    // Each entry is a signature that ends before the element type is complete.
    const std::array<std::vector<uint8_t>, 15> truncatedSigs{{
        {},                                                                                // Empty signature.
        {static_cast<uint8_t>(ELEMENT_TYPE_CLASS)},                                        // Type token is missing.
        {static_cast<uint8_t>(ELEMENT_TYPE_VALUETYPE), 0x80},                              // Type token is truncated.
        {static_cast<uint8_t>(ELEMENT_TYPE_SZARRAY)},                                      // Inner type is missing.
        {static_cast<uint8_t>(ELEMENT_TYPE_ARRAY), static_cast<uint8_t>(ELEMENT_TYPE_I4)}, // Rank is missing.
        {static_cast<uint8_t>(ELEMENT_TYPE_ARRAY), static_cast<uint8_t>(ELEMENT_TYPE_I4),
         2}, // Number of sizes is missing.
        {static_cast<uint8_t>(ELEMENT_TYPE_ARRAY), static_cast<uint8_t>(ELEMENT_TYPE_I4), 2, 1}, // Size is missing.
        {static_cast<uint8_t>(ELEMENT_TYPE_ARRAY), static_cast<uint8_t>(ELEMENT_TYPE_I4), 2,
         0}, // Number of lower bounds is missing.
        {static_cast<uint8_t>(ELEMENT_TYPE_ARRAY), static_cast<uint8_t>(ELEMENT_TYPE_I4), 2, 0,
         1},                                              // Lower bound is missing.
        {static_cast<uint8_t>(ELEMENT_TYPE_CMOD_OPT)},    // Modifier token is missing.
        {static_cast<uint8_t>(ELEMENT_TYPE_VAR)},         // Parameter number is missing.
        {static_cast<uint8_t>(ELEMENT_TYPE_MVAR)},        // Parameter number is missing.
        {static_cast<uint8_t>(ELEMENT_TYPE_BYREF)},       // Modified type is missing.
        {static_cast<uint8_t>(ELEMENT_TYPE_GENERICINST)}, // Generic type is missing.
        {static_cast<uint8_t>(ELEMENT_TYPE_GENERICINST),
         static_cast<uint8_t>(ELEMENT_TYPE_CLASS)}, // Generic type token is missing.
    }};

    for (size_t i = 0; i < truncatedSigs.size(); ++i)
    {
        const std::vector<uint8_t> &truncatedSig = truncatedSigs.at(i);
        PCCOR_SIGNATURE pSig = truncatedSig.data();
        const PCCOR_SIGNATURE pSigEnd = SigEnd(truncatedSig);
        SigElementType elementType;

        EXPECT_EQ(ParseElementType(nullptr, pSig, pSigEnd, 0, elementType, nullptr, true), META_E_BAD_SIGNATURE)
            << "signature " << i;
    }
}

TEST(ParseElementTypeTest, FailsOnTruncatedGenericInstantiation)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));
    const mdTypeDef dictType = metadataImport.AddTypeDef(W("Ns.Dict`2"));

    // The generic argument count is missing.
    std::vector<uint8_t> noCountSig;
    AppendElementType(noCountSig, ELEMENT_TYPE_GENERICINST);
    AppendElementType(noCountSig, ELEMENT_TYPE_CLASS);
    AppendTypeToken(noCountSig, listType, typeDefTokenTag);
    PCCOR_SIGNATURE pNoCountSig = noCountSig.data();
    SigElementType elementType;
    EXPECT_EQ(ParseElementType(&metadataImport, pNoCountSig, SigEnd(noCountSig), 0, elementType, nullptr, true),
              META_E_BAD_SIGNATURE);

    // The bytes of the generic argument are missing: the argument is either skipped or gets its display name.
    std::vector<uint8_t> missingArgSig;
    AppendGenericInstPrefix(missingArgSig, ELEMENT_TYPE_CLASS, listType, typeDefTokenTag, 1);
    PCCOR_SIGNATURE pMissingArgSig = missingArgSig.data();
    EXPECT_EQ(ParseElementType(&metadataImport, pMissingArgSig, SigEnd(missingArgSig), 0, elementType, nullptr, true),
              META_E_BAD_SIGNATURE);

    std::vector<std::string> args;
    PCCOR_SIGNATURE pDisplaySig = missingArgSig.data();
    EXPECT_EQ(ParseElementType(&metadataImport, pDisplaySig, SigEnd(missingArgSig), 0, elementType, &args, true),
              META_E_BAD_SIGNATURE);
    EXPECT_TRUE(args.empty());

    // The generic argument count exceeds the remaining signature bytes, which is checked before allocating the
    // generic argument list of the nested generic instantiation.
    std::vector<uint8_t> hugeCountSig;
    AppendGenericInstPrefix(hugeCountSig, ELEMENT_TYPE_CLASS, listType, typeDefTokenTag, 1);
    AppendGenericInstPrefix(hugeCountSig, ELEMENT_TYPE_CLASS, dictType, typeDefTokenTag, maxCompressedUint);

    PCCOR_SIGNATURE pDisplayHugeSig = hugeCountSig.data();
    EXPECT_EQ(ParseElementType(&metadataImport, pDisplayHugeSig, SigEnd(hugeCountSig), 0, elementType, &args, true),
              META_E_BAD_SIGNATURE);
    EXPECT_TRUE(args.empty());

    PCCOR_SIGNATURE pSkipHugeSig = hugeCountSig.data();
    EXPECT_EQ(ParseElementType(&metadataImport, pSkipHugeSig, SigEnd(hugeCountSig), 0, elementType, nullptr, true),
              META_E_BAD_SIGNATURE);
}

// -----------------------------------------------------------------------------
// Generic instantiations
// -----------------------------------------------------------------------------

TEST(ParseElementTypeTest, CollectsGenericArgumentDisplayNames)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));
    const mdTypeDef dictType = metadataImport.AddTypeDef(W("Ns.Dict`2"));
    const mdTypeRef nullableRef = metadataImport.AddTypeRef(W("System.Nullable`1"));

    // List<int>
    std::vector<uint8_t> listSig;
    AppendGenericInstPrefix(listSig, ELEMENT_TYPE_CLASS, listType, typeDefTokenTag, 1);
    AppendElementType(listSig, ELEMENT_TYPE_I4);
    PCCOR_SIGNATURE pListSig = listSig.data();
    SigElementType listElement;
    std::vector<std::string> listArgs;
    ASSERT_EQ(ParseElementType(&metadataImport, pListSig, SigEnd(listSig), 0, listElement, &listArgs, true), S_OK);
    EXPECT_EQ(pListSig, SigEnd(listSig));
    EXPECT_EQ(listElement.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(listElement.metadataTypeName, "Ns.List`1");
    EXPECT_EQ(listElement.typeToken, listType);
    const std::vector<std::string> expectedListArgs{"int"};
    EXPECT_EQ(listArgs, expectedListArgs);

    // Dictionary<string, List<int>>
    std::vector<uint8_t> dictSig;
    AppendGenericInstPrefix(dictSig, ELEMENT_TYPE_CLASS, dictType, typeDefTokenTag, 2);
    AppendElementType(dictSig, ELEMENT_TYPE_STRING);
    AppendGenericInstPrefix(dictSig, ELEMENT_TYPE_CLASS, listType, typeDefTokenTag, 1);
    AppendElementType(dictSig, ELEMENT_TYPE_I4);
    PCCOR_SIGNATURE pDictSig = dictSig.data();
    SigElementType dictElement;
    std::vector<std::string> dictArgs;
    ASSERT_EQ(ParseElementType(&metadataImport, pDictSig, SigEnd(dictSig), 0, dictElement, &dictArgs, true), S_OK);
    EXPECT_EQ(pDictSig, SigEnd(dictSig));
    EXPECT_EQ(dictElement.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(dictElement.metadataTypeName, "Ns.Dict`2");
    EXPECT_EQ(dictElement.typeToken, dictType);
    const std::vector<std::string> expectedDictArgs{"string", "Ns.List<int>"};
    EXPECT_EQ(dictArgs, expectedDictArgs);

    // Nullable<int>
    std::vector<uint8_t> nullableSig;
    AppendGenericInstPrefix(nullableSig, ELEMENT_TYPE_VALUETYPE, nullableRef, typeRefTokenTag, 1);
    AppendElementType(nullableSig, ELEMENT_TYPE_I4);
    PCCOR_SIGNATURE pNullableSig = nullableSig.data();
    SigElementType nullableElement;
    std::vector<std::string> nullableArgs;
    ASSERT_EQ(
        ParseElementType(&metadataImport, pNullableSig, SigEnd(nullableSig), 0, nullableElement, &nullableArgs, true),
        S_OK);
    EXPECT_EQ(pNullableSig, SigEnd(nullableSig));
    EXPECT_EQ(nullableElement.elemType, ELEMENT_TYPE_VALUETYPE);
    EXPECT_EQ(nullableElement.metadataTypeName, "System.Nullable`1");
    EXPECT_EQ(nullableElement.typeToken, nullableRef);
    const std::vector<std::string> expectedNullableArgs{"int"};
    EXPECT_EQ(nullableArgs, expectedNullableArgs);
}

TEST(ParseElementTypeTest, BuildsNestedGenericArgumentDisplayNames)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));
    const mdTypeDef dictType = metadataImport.AddTypeDef(W("Ns.Dict`2"));
    const mdTypeRef nestedRef = metadataImport.AddTypeRef(W("Ns.Outer`1+Inner`1"));

    // The nested generic argument List<List<int>> of an outer List, so the complete type is List<List<List<int>>>.
    std::vector<uint8_t> nestedSig;
    AppendGenericInstPrefix(nestedSig, ELEMENT_TYPE_CLASS, listType, typeDefTokenTag, 1);
    AppendGenericInstPrefix(nestedSig, ELEMENT_TYPE_CLASS, listType, typeDefTokenTag, 1);
    AppendGenericInstPrefix(nestedSig, ELEMENT_TYPE_CLASS, listType, typeDefTokenTag, 1);
    AppendElementType(nestedSig, ELEMENT_TYPE_I4);
    PCCOR_SIGNATURE pNestedSig = nestedSig.data();
    SigElementType nestedElement;
    std::vector<std::string> nestedArgs;
    ASSERT_EQ(ParseElementType(&metadataImport, pNestedSig, SigEnd(nestedSig), 0, nestedElement, &nestedArgs, true),
              S_OK);
    EXPECT_EQ(pNestedSig, SigEnd(nestedSig));
    EXPECT_EQ(nestedElement.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(nestedElement.metadataTypeName, "Ns.List`1");
    const std::vector<std::string> expectedNestedArgs{"Ns.List<Ns.List<int>>"};
    EXPECT_EQ(nestedArgs, expectedNestedArgs);

    // Dictionary<Ns.Outer<int>.Inner<string>>, the nested type delimiter '+' becomes '.' in the display name.
    std::vector<uint8_t> nestedTypeSig;
    AppendGenericInstPrefix(nestedTypeSig, ELEMENT_TYPE_CLASS, dictType, typeDefTokenTag, 1);
    AppendGenericInstPrefix(nestedTypeSig, ELEMENT_TYPE_CLASS, nestedRef, typeRefTokenTag, 2);
    AppendElementType(nestedTypeSig, ELEMENT_TYPE_I4);
    AppendElementType(nestedTypeSig, ELEMENT_TYPE_STRING);
    PCCOR_SIGNATURE pNestedTypeSig = nestedTypeSig.data();
    SigElementType nestedTypeElement;
    std::vector<std::string> nestedTypeArgs;
    ASSERT_EQ(ParseElementType(&metadataImport, pNestedTypeSig, SigEnd(nestedTypeSig), 0, nestedTypeElement,
                               &nestedTypeArgs, true),
              S_OK);
    EXPECT_EQ(pNestedTypeSig, SigEnd(nestedTypeSig));
    EXPECT_EQ(nestedTypeElement.metadataTypeName, "Ns.Dict`2");
    const std::vector<std::string> expectedNestedTypeArgs{"Ns.Outer<int>.Inner<string>"};
    EXPECT_EQ(nestedTypeArgs, expectedNestedTypeArgs);
}

TEST(ParseElementTypeTest, BuildsArrayGenericArgumentDisplayNames)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));
    const mdTypeDef dictType = metadataImport.AddTypeDef(W("Ns.Dict`2"));

    // Dictionary<int[][,], List<int>>
    std::vector<uint8_t> arrayArgSig;
    AppendGenericInstPrefix(arrayArgSig, ELEMENT_TYPE_CLASS, dictType, typeDefTokenTag, 2);
    AppendElementType(arrayArgSig, ELEMENT_TYPE_SZARRAY);
    AppendElementType(arrayArgSig, ELEMENT_TYPE_ARRAY);
    AppendElementType(arrayArgSig, ELEMENT_TYPE_I4);
    AppendArrayShape(arrayArgSig, 2);
    AppendGenericInstPrefix(arrayArgSig, ELEMENT_TYPE_CLASS, listType, typeDefTokenTag, 1);
    AppendElementType(arrayArgSig, ELEMENT_TYPE_I4);
    PCCOR_SIGNATURE pArrayArgSig = arrayArgSig.data();
    SigElementType arrayArgElement;
    std::vector<std::string> arrayArgArgs;
    ASSERT_EQ(
        ParseElementType(&metadataImport, pArrayArgSig, SigEnd(arrayArgSig), 0, arrayArgElement, &arrayArgArgs, true),
        S_OK);
    EXPECT_EQ(pArrayArgSig, SigEnd(arrayArgSig));
    EXPECT_EQ(arrayArgElement.metadataTypeName, "Ns.Dict`2");
    const std::vector<std::string> expectedArrayArgs{"int[][,]", "Ns.List<int>"};
    EXPECT_EQ(arrayArgArgs, expectedArrayArgs);

    // Dictionary<List<int>[], int[]>
    std::vector<uint8_t> wrappedGenericSig;
    AppendGenericInstPrefix(wrappedGenericSig, ELEMENT_TYPE_CLASS, dictType, typeDefTokenTag, 2);
    AppendElementType(wrappedGenericSig, ELEMENT_TYPE_SZARRAY);
    AppendGenericInstPrefix(wrappedGenericSig, ELEMENT_TYPE_CLASS, listType, typeDefTokenTag, 1);
    AppendElementType(wrappedGenericSig, ELEMENT_TYPE_I4);
    AppendElementType(wrappedGenericSig, ELEMENT_TYPE_SZARRAY);
    AppendElementType(wrappedGenericSig, ELEMENT_TYPE_I4);
    PCCOR_SIGNATURE pWrappedGenericSig = wrappedGenericSig.data();
    SigElementType wrappedGenericElement;
    std::vector<std::string> wrappedGenericArgs;
    ASSERT_EQ(ParseElementType(&metadataImport, pWrappedGenericSig, SigEnd(wrappedGenericSig), 0, wrappedGenericElement,
                               &wrappedGenericArgs, true),
              S_OK);
    EXPECT_EQ(pWrappedGenericSig, SigEnd(wrappedGenericSig));
    const std::vector<std::string> expectedWrappedGenericArgs{"Ns.List<int>[]", "int[]"};
    EXPECT_EQ(wrappedGenericArgs, expectedWrappedGenericArgs);
}

TEST(ParseElementTypeTest, BuildsWrappedGenericTypeNames)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));
    const mdTypeDef dictType = metadataImport.AddTypeDef(W("Ns.Dict`2"));

    // List<int>[]: an array of a generic instantiation.
    std::vector<uint8_t> arrayOfGenericSig;
    AppendElementType(arrayOfGenericSig, ELEMENT_TYPE_SZARRAY);
    AppendGenericInstPrefix(arrayOfGenericSig, ELEMENT_TYPE_CLASS, listType, typeDefTokenTag, 1);
    AppendElementType(arrayOfGenericSig, ELEMENT_TYPE_I4);
    PCCOR_SIGNATURE pArrayOfGenericSig = arrayOfGenericSig.data();
    SigElementType arrayOfGenericElement;
    std::vector<std::string> arrayOfGenericArgs;
    ASSERT_EQ(ParseElementType(&metadataImport, pArrayOfGenericSig, SigEnd(arrayOfGenericSig), 0, arrayOfGenericElement,
                               &arrayOfGenericArgs, true),
              S_OK);
    EXPECT_EQ(pArrayOfGenericSig, SigEnd(arrayOfGenericSig));
    EXPECT_EQ(arrayOfGenericElement.elemType, ELEMENT_TYPE_SZARRAY);
    EXPECT_EQ(arrayOfGenericElement.metadataTypeName, "Ns.List`1[]");
    const std::vector<std::string> expectedArrayOfGenericArgs{"int"};
    EXPECT_EQ(arrayOfGenericArgs, expectedArrayOfGenericArgs);

    // Dictionary<int, string>[,]: a multi-dimensional array of a generic instantiation.
    std::vector<uint8_t> multiDimGenericSig;
    AppendElementType(multiDimGenericSig, ELEMENT_TYPE_ARRAY);
    AppendGenericInstPrefix(multiDimGenericSig, ELEMENT_TYPE_CLASS, dictType, typeDefTokenTag, 2);
    AppendElementType(multiDimGenericSig, ELEMENT_TYPE_I4);
    AppendElementType(multiDimGenericSig, ELEMENT_TYPE_STRING);
    AppendArrayShape(multiDimGenericSig, 2);
    PCCOR_SIGNATURE pMultiDimGenericSig = multiDimGenericSig.data();
    SigElementType multiDimGenericElement;
    std::vector<std::string> multiDimGenericArgs;
    ASSERT_EQ(ParseElementType(&metadataImport, pMultiDimGenericSig, SigEnd(multiDimGenericSig), 0,
                               multiDimGenericElement, &multiDimGenericArgs, true),
              S_OK);
    EXPECT_EQ(pMultiDimGenericSig, SigEnd(multiDimGenericSig));
    EXPECT_EQ(multiDimGenericElement.elemType, ELEMENT_TYPE_ARRAY);
    EXPECT_EQ(multiDimGenericElement.metadataTypeName, "Ns.Dict`2[,]");
    const std::vector<std::string> expectedMultiDimGenericArgs{"int", "string"};
    EXPECT_EQ(multiDimGenericArgs, expectedMultiDimGenericArgs);
}

TEST(ParseElementTypeTest, BuildsGenericParameterDisplayPlaceholders)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef dictType = metadataImport.AddTypeDef(W("Ns.Dict`2"));

    std::vector<uint8_t> sig;
    AppendGenericInstPrefix(sig, ELEMENT_TYPE_CLASS, dictType, typeDefTokenTag, 2);
    AppendElementType(sig, ELEMENT_TYPE_VAR);
    AppendCompressedUint(sig, 3);
    AppendElementType(sig, ELEMENT_TYPE_MVAR);
    AppendCompressedUint(sig, 1);
    PCCOR_SIGNATURE pSig = sig.data();
    SigElementType elementType;
    std::vector<std::string> args;
    ASSERT_EQ(ParseElementType(&metadataImport, pSig, SigEnd(sig), 0, elementType, &args, true), S_OK);
    EXPECT_EQ(pSig, SigEnd(sig));
    EXPECT_EQ(elementType.metadataTypeName, "Ns.Dict`2");
    const std::vector<std::string> expectedArgs{"!3", "!!1"};
    EXPECT_EQ(args, expectedArgs);
}

TEST(ParseElementTypeTest, RejectsUnsupportedGenericArgumentTypes)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef dictType = metadataImport.AddTypeDef(W("Ns.Dict`2"));

    std::vector<uint8_t> pointerArgSig;
    AppendGenericInstPrefix(pointerArgSig, ELEMENT_TYPE_CLASS, dictType, typeDefTokenTag, 1);
    AppendElementType(pointerArgSig, ELEMENT_TYPE_PTR);
    AppendElementType(pointerArgSig, ELEMENT_TYPE_I4);
    PCCOR_SIGNATURE pPointerArgSig = pointerArgSig.data();
    SigElementType elementType;
    std::vector<std::string> args;
    EXPECT_EQ(ParseElementType(&metadataImport, pPointerArgSig, SigEnd(pointerArgSig), 0, elementType, &args, true),
              E_INVALIDARG);
    EXPECT_TRUE(args.empty());

    // A nested generic instantiation must be based on a class or a value type.
    std::vector<uint8_t> nestedGenericSig;
    AppendGenericInstPrefix(nestedGenericSig, ELEMENT_TYPE_CLASS, dictType, typeDefTokenTag, 1);
    AppendElementType(nestedGenericSig, ELEMENT_TYPE_GENERICINST);
    AppendElementType(nestedGenericSig, ELEMENT_TYPE_VAR);
    PCCOR_SIGNATURE pNestedGenericSig = nestedGenericSig.data();
    EXPECT_EQ(
        ParseElementType(&metadataImport, pNestedGenericSig, SigEnd(nestedGenericSig), 0, elementType, &args, true),
        E_NOTIMPL);
    EXPECT_TRUE(args.empty());
}

TEST(ParseElementTypeTest, SkipsGenericArgumentsWithoutCollectingNames)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef dictType = metadataImport.AddTypeDef(W("Ns.Dict`2"));
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));
    const mdTypeDef structType = metadataImport.AddTypeDef(W("Ns.Struct"));
    const mdTypeRef classRef = metadataImport.AddTypeRef(W("Ns.Class"));
    const mdTypeRef modifierRef = metadataImport.AddTypeRef(W("Ns.Modifier"));

    constexpr uint32_t argCount = 14;
    std::vector<uint8_t> sig;
    AppendGenericInstPrefix(sig, ELEMENT_TYPE_CLASS, dictType, typeDefTokenTag, argCount);
    AppendElementType(sig, ELEMENT_TYPE_I4);
    AppendElementType(sig, ELEMENT_TYPE_CLASS);
    AppendTypeToken(sig, classRef, typeRefTokenTag);
    AppendElementType(sig, ELEMENT_TYPE_VALUETYPE);
    AppendTypeToken(sig, structType, typeDefTokenTag);
    AppendElementType(sig, ELEMENT_TYPE_VAR);
    AppendCompressedUint(sig, 3);
    AppendElementType(sig, ELEMENT_TYPE_MVAR);
    AppendCompressedUint(sig, 4);
    AppendElementType(sig, ELEMENT_TYPE_SZARRAY);
    AppendElementType(sig, ELEMENT_TYPE_I4);
    AppendElementType(sig, ELEMENT_TYPE_ARRAY);
    AppendElementType(sig, ELEMENT_TYPE_I4);
    AppendCompressedUint(sig, 2); // Rank.
    AppendCompressedUint(sig, 2); // Number of sizes.
    AppendCompressedUint(sig, firstArraySize);
    AppendCompressedUint(sig, secondArraySize);
    AppendCompressedUint(sig, 2);                        // Number of lower bounds.
    AppendCompressedUint(sig, 0x00);                     // Compressed signed lower bound 0.
    AppendCompressedUint(sig, compressedSignedMinusOne); // Compressed signed lower bound -1.
    AppendGenericInstPrefix(sig, ELEMENT_TYPE_CLASS, listType, typeDefTokenTag, 1);
    AppendElementType(sig, ELEMENT_TYPE_I4);
    AppendElementType(sig, ELEMENT_TYPE_CMOD_OPT);
    AppendTypeToken(sig, modifierRef, typeRefTokenTag);
    AppendElementType(sig, ELEMENT_TYPE_I4);
    AppendElementType(sig, ELEMENT_TYPE_CMOD_REQD);
    AppendTypeToken(sig, modifierRef, typeRefTokenTag);
    AppendElementType(sig, ELEMENT_TYPE_CLASS);
    AppendTypeToken(sig, classRef, typeRefTokenTag);
    AppendElementType(sig, ELEMENT_TYPE_PTR);
    AppendElementType(sig, ELEMENT_TYPE_I4);
    AppendElementType(sig, ELEMENT_TYPE_BYREF);
    AppendElementType(sig, ELEMENT_TYPE_I4);
    AppendElementType(sig, ELEMENT_TYPE_PINNED);
    AppendElementType(sig, ELEMENT_TYPE_I4);
    AppendElementType(sig, ELEMENT_TYPE_TYPEDBYREF);
    sig.push_back(trailingSentinelByte); // A sentinel byte that must not be consumed.

    PCCOR_SIGNATURE pSig = sig.data();
    const PCCOR_SIGNATURE pSigEnd = SigEnd(sig);
    SigElementType elementType;
    ASSERT_EQ(ParseElementType(&metadataImport, pSig, pSigEnd, 0, elementType, nullptr, true), S_OK);
    EXPECT_EQ(pSig, sig.data() + sig.size() - 1);
    EXPECT_EQ(*pSig, trailingSentinelByte);
    EXPECT_EQ(elementType.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(elementType.metadataTypeName, "Ns.Dict`2");
    EXPECT_EQ(elementType.typeToken, dictType);
}

// -----------------------------------------------------------------------------
// ParseFieldSig()
// -----------------------------------------------------------------------------

TEST(ParseFieldSigTest, ParsesFieldSignature)
{
    FakeMetaDataImport metadataImport;
    std::vector<uint8_t> sig;
    sig.push_back(callingConvField);
    AppendElementType(sig, ELEMENT_TYPE_I4);

    SigElementType elementType;
    ASSERT_EQ(ParseFieldSig(&metadataImport, sig.data(), SigEnd(sig), elementType, true), S_OK);
    EXPECT_EQ(elementType.elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(elementType.metadataTypeName, "int");
    EXPECT_EQ(elementType.typeToken, mdTokenNil);
    EXPECT_TRUE(elementType.parameterModifier.empty());
    EXPECT_EQ(elementType.genericElemType, ELEMENT_TYPE_END);
    EXPECT_EQ(elementType.varNum, 0U);

    SigElementType unnamedElement;
    ASSERT_EQ(ParseFieldSig(&metadataImport, sig.data(), SigEnd(sig), unnamedElement, false), S_OK);
    EXPECT_EQ(unnamedElement.elemType, ELEMENT_TYPE_I4);
    EXPECT_TRUE(unnamedElement.metadataTypeName.empty());
}

TEST(ParseFieldSigTest, ParsesClassGenericAndArrayFieldTypes)
{
    FakeMetaDataImport metadataImport;
    const mdTypeRef classRef = metadataImport.AddTypeRef(W("Ns.Foo"));
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));

    std::vector<uint8_t> classSig;
    classSig.push_back(callingConvField);
    AppendElementType(classSig, ELEMENT_TYPE_CLASS);
    AppendTypeToken(classSig, classRef, typeRefTokenTag);
    SigElementType classElement;
    ASSERT_EQ(ParseFieldSig(&metadataImport, classSig.data(), SigEnd(classSig), classElement, true), S_OK);
    EXPECT_EQ(classElement.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(classElement.metadataTypeName, "Ns.Foo");
    EXPECT_EQ(classElement.typeToken, classRef);

    // A generic field type collects the display names of the generic arguments when requested.
    std::vector<uint8_t> genericSig;
    genericSig.push_back(callingConvField);
    AppendGenericInstPrefix(genericSig, ELEMENT_TYPE_CLASS, listType, typeDefTokenTag, 1);
    AppendElementType(genericSig, ELEMENT_TYPE_I4);
    SigElementType genericElement;
    std::vector<std::string> genericArgs;
    ASSERT_EQ(ParseFieldSig(&metadataImport, genericSig.data(), SigEnd(genericSig), genericElement, true, &genericArgs),
              S_OK);
    EXPECT_EQ(genericElement.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(genericElement.metadataTypeName, "Ns.List`1");
    EXPECT_EQ(genericElement.typeToken, listType);
    const std::vector<std::string> expectedGenericArgs{"int"};
    EXPECT_EQ(genericArgs, expectedGenericArgs);

    // Without the argument list, the generic arguments are skipped.
    SigElementType skippedGenericElement;
    ASSERT_EQ(ParseFieldSig(&metadataImport, genericSig.data(), SigEnd(genericSig), skippedGenericElement, true), S_OK);
    EXPECT_EQ(skippedGenericElement.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(skippedGenericElement.metadataTypeName, "Ns.List`1");

    // A field type with a custom modifier and nested array wrappers.
    std::vector<uint8_t> arraySig;
    arraySig.push_back(callingConvField);
    AppendElementType(arraySig, ELEMENT_TYPE_CMOD_OPT);
    AppendTypeToken(arraySig, listType, typeDefTokenTag);
    AppendElementType(arraySig, ELEMENT_TYPE_SZARRAY);
    AppendElementType(arraySig, ELEMENT_TYPE_ARRAY);
    AppendElementType(arraySig, ELEMENT_TYPE_I4);
    AppendArrayShape(arraySig, 2);
    SigElementType arrayElement;
    ASSERT_EQ(ParseFieldSig(&metadataImport, arraySig.data(), SigEnd(arraySig), arrayElement, true), S_OK);
    EXPECT_EQ(arrayElement.elemType, ELEMENT_TYPE_SZARRAY);
    EXPECT_EQ(arrayElement.metadataTypeName, "int[][,]");
}

TEST(ParseFieldSigTest, RejectsNonFieldCallingConventions)
{
    FakeMetaDataImport metadataImport;
    // The field calling convention has no flags, so every other byte is rejected.
    constexpr std::array<uint8_t, 9> nonFieldConventions{0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x07, 0x08, 0x16};

    for (const uint8_t convByte : nonFieldConventions)
    {
        std::vector<uint8_t> sig;
        sig.push_back(convByte);
        AppendElementType(sig, ELEMENT_TYPE_I4);
        SigElementType elementType;

        EXPECT_EQ(ParseFieldSig(&metadataImport, sig.data(), SigEnd(sig), elementType, true), E_INVALIDARG)
            << "calling convention " << static_cast<uint32_t>(convByte);
    }
}

TEST(ParseFieldSigTest, FailsOnTruncatedSignature)
{
    FakeMetaDataImport metadataImport;
    SigElementType elementType;

    const std::vector<uint8_t> emptySig;
    EXPECT_EQ(ParseFieldSig(&metadataImport, emptySig.data(), SigEnd(emptySig), elementType, true),
              META_E_BAD_SIGNATURE);

    const std::vector<uint8_t> noTypeSig{callingConvField};
    EXPECT_EQ(ParseFieldSig(&metadataImport, noTypeSig.data(), SigEnd(noTypeSig), elementType, true),
              META_E_BAD_SIGNATURE);

    std::vector<uint8_t> truncatedTokenSig;
    truncatedTokenSig.push_back(callingConvField);
    AppendElementType(truncatedTokenSig, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(ParseFieldSig(&metadataImport, truncatedTokenSig.data(), SigEnd(truncatedTokenSig), elementType, true),
              META_E_BAD_SIGNATURE);

    std::vector<uint8_t> truncatedShapeSig;
    truncatedShapeSig.push_back(callingConvField);
    AppendElementType(truncatedShapeSig, ELEMENT_TYPE_ARRAY);
    AppendElementType(truncatedShapeSig, ELEMENT_TYPE_I4);
    AppendCompressedUint(truncatedShapeSig, 2);
    AppendCompressedUint(truncatedShapeSig, 1); // A size is declared but missing.
    EXPECT_EQ(ParseFieldSig(&metadataImport, truncatedShapeSig.data(), SigEnd(truncatedShapeSig), elementType, true),
              META_E_BAD_SIGNATURE);
}

// -----------------------------------------------------------------------------
// ParseLiteralFieldSig()
// -----------------------------------------------------------------------------

TEST(ParseLiteralFieldSigTest, RejectsNullArguments)
{
    FakeMetaDataImport metadataImport;
    std::vector<uint8_t> sig;
    sig.push_back(callingConvField);
    AppendElementType(sig, ELEMENT_TYPE_I4);

    SigConstant sigConstant;
    sigConstant.elementType.elemType = ELEMENT_TYPE_STRING;
    sigConstant.elementType.metadataTypeName = "stale";
    sigConstant.args.emplace_back("stale");
    sigConstant.pRawValue = sig.data();
    sigConstant.rawValueLength = staleRawValueLength;

    EXPECT_EQ(ParseLiteralFieldSig(nullptr, sig.data(), SigEnd(sig), sigConstant), E_POINTER);
    EXPECT_EQ(ParseLiteralFieldSig(&metadataImport, nullptr, SigEnd(sig), sigConstant), E_POINTER);
    EXPECT_EQ(ParseLiteralFieldSig(&metadataImport, sig.data(), nullptr, sigConstant), E_POINTER);

    // A rejected call leaves the output untouched.
    EXPECT_EQ(sigConstant.elementType.elemType, ELEMENT_TYPE_STRING);
    EXPECT_EQ(sigConstant.elementType.metadataTypeName, "stale");
    const std::vector<std::string> expectedArgs{"stale"};
    EXPECT_EQ(sigConstant.args, expectedArgs);
    EXPECT_EQ(sigConstant.pRawValue, sig.data());
    EXPECT_EQ(sigConstant.rawValueLength, staleRawValueLength);
}

TEST(ParseLiteralFieldSigTest, ParsesLiteralFieldSignature)
{
    FakeMetaDataImport metadataImport;
    std::vector<uint8_t> sig;
    sig.push_back(callingConvField);
    AppendElementType(sig, ELEMENT_TYPE_I4);

    SigConstant sigConstant;
    sigConstant.elementType.elemType = ELEMENT_TYPE_STRING;
    sigConstant.elementType.metadataTypeName = "stale";
    sigConstant.elementType.typeToken = TokenFromRid(1, mdtTypeDef);
    sigConstant.elementType.parameterModifier = "out";
    sigConstant.elementType.genericElemType = ELEMENT_TYPE_VAR;
    sigConstant.elementType.varNum = 1;
    sigConstant.args.emplace_back("stale");
    sigConstant.pRawValue = sig.data();
    sigConstant.rawValueLength = 3;

    ASSERT_EQ(ParseLiteralFieldSig(&metadataImport, sig.data(), SigEnd(sig), sigConstant), S_OK);
    EXPECT_EQ(sigConstant.elementType.elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(sigConstant.elementType.metadataTypeName, "int");
    EXPECT_EQ(sigConstant.elementType.typeToken, mdTokenNil);
    EXPECT_TRUE(sigConstant.elementType.parameterModifier.empty());
    EXPECT_EQ(sigConstant.elementType.genericElemType, ELEMENT_TYPE_END);
    EXPECT_EQ(sigConstant.elementType.varNum, 0U);
    EXPECT_TRUE(sigConstant.args.empty());
    EXPECT_EQ(sigConstant.pRawValue, nullptr);
    EXPECT_EQ(sigConstant.rawValueLength, 0U);
}

TEST(ParseLiteralFieldSigTest, CollectsGenericFieldArguments)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));
    const mdTypeDef dictType = metadataImport.AddTypeDef(W("Ns.Dict`2"));

    // Dictionary<int[], List<string>>
    std::vector<uint8_t> sig;
    sig.push_back(callingConvField);
    AppendGenericInstPrefix(sig, ELEMENT_TYPE_CLASS, dictType, typeDefTokenTag, 2);
    AppendElementType(sig, ELEMENT_TYPE_SZARRAY);
    AppendElementType(sig, ELEMENT_TYPE_I4);
    AppendGenericInstPrefix(sig, ELEMENT_TYPE_CLASS, listType, typeDefTokenTag, 1);
    AppendElementType(sig, ELEMENT_TYPE_STRING);

    SigConstant sigConstant;
    ASSERT_EQ(ParseLiteralFieldSig(&metadataImport, sig.data(), SigEnd(sig), sigConstant), S_OK);
    EXPECT_EQ(sigConstant.elementType.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(sigConstant.elementType.metadataTypeName, "Ns.Dict`2");
    EXPECT_EQ(sigConstant.elementType.typeToken, dictType);
    const std::vector<std::string> expectedArgs{"int[]", "Ns.List<string>"};
    EXPECT_EQ(sigConstant.args, expectedArgs);
    EXPECT_EQ(sigConstant.pRawValue, nullptr);
    EXPECT_EQ(sigConstant.rawValueLength, 0U);
}

TEST(ParseLiteralFieldSigTest, ClearsConstantOnFailure)
{
    FakeMetaDataImport metadataImport;
    const uint8_t rawValue = 0x2A;
    SigConstant sigConstant;
    sigConstant.elementType.elemType = ELEMENT_TYPE_I4;
    sigConstant.elementType.metadataTypeName = "stale";
    sigConstant.args.emplace_back("stale");
    sigConstant.pRawValue = &rawValue;
    sigConstant.rawValueLength = 1;

    // An empty signature is an empty range, not a null one.
    const uint8_t emptySig = 0;
    EXPECT_EQ(ParseLiteralFieldSig(&metadataImport, &emptySig, &emptySig, sigConstant), META_E_BAD_SIGNATURE);
    EXPECT_EQ(sigConstant.elementType.elemType, ELEMENT_TYPE_MAX);
    EXPECT_TRUE(sigConstant.elementType.metadataTypeName.empty());
    EXPECT_TRUE(sigConstant.args.empty());
    EXPECT_EQ(sigConstant.pRawValue, nullptr);
    EXPECT_EQ(sigConstant.rawValueLength, 0U);

    // A non-field calling convention is rejected as well.
    sigConstant.elementType.elemType = ELEMENT_TYPE_I4;
    sigConstant.args.emplace_back("stale");
    sigConstant.pRawValue = &rawValue;
    sigConstant.rawValueLength = 1;
    const std::vector<uint8_t> nonFieldSig{callingConvDefault};
    EXPECT_EQ(ParseLiteralFieldSig(&metadataImport, nonFieldSig.data(), SigEnd(nonFieldSig), sigConstant),
              E_INVALIDARG);
    EXPECT_EQ(sigConstant.elementType.elemType, ELEMENT_TYPE_MAX);
    EXPECT_TRUE(sigConstant.args.empty());
    EXPECT_EQ(sigConstant.pRawValue, nullptr);
    EXPECT_EQ(sigConstant.rawValueLength, 0U);
}

// -----------------------------------------------------------------------------
// ParseLiteralLocalSig()
// -----------------------------------------------------------------------------

TEST(ParseLiteralLocalSigTest, RejectsNullArguments)
{
    FakeMetaDataImport metadataImport;
    const std::vector<uint8_t> sig{static_cast<uint8_t>(ELEMENT_TYPE_I4)};

    SigConstant sigConstant;
    sigConstant.elementType.elemType = ELEMENT_TYPE_STRING;
    sigConstant.elementType.metadataTypeName = "stale";
    sigConstant.args.emplace_back("stale");
    sigConstant.pRawValue = sig.data();
    sigConstant.rawValueLength = staleRawValueLength;

    EXPECT_EQ(ParseLiteralLocalSig(nullptr, sig.data(), SigEnd(sig), sigConstant), E_POINTER);
    EXPECT_EQ(ParseLiteralLocalSig(&metadataImport, nullptr, SigEnd(sig), sigConstant), E_POINTER);
    EXPECT_EQ(ParseLiteralLocalSig(&metadataImport, sig.data(), nullptr, sigConstant), E_POINTER);

    // A rejected call leaves the output untouched.
    EXPECT_EQ(sigConstant.elementType.elemType, ELEMENT_TYPE_STRING);
    EXPECT_EQ(sigConstant.elementType.metadataTypeName, "stale");
    const std::vector<std::string> expectedArgs{"stale"};
    EXPECT_EQ(sigConstant.args, expectedArgs);
    EXPECT_EQ(sigConstant.pRawValue, sig.data());
    EXPECT_EQ(sigConstant.rawValueLength, staleRawValueLength);
}

TEST(ParseLiteralLocalSigTest, ParsesInlineValue)
{
    FakeMetaDataImport metadataImport;
    const std::vector<uint8_t> value{0x2A, 0x00, 0x00, 0x00};
    std::vector<uint8_t> sig;
    AppendElementType(sig, ELEMENT_TYPE_I4);
    sig.insert(sig.end(), value.cbegin(), value.cend());

    SigConstant sigConstant;
    sigConstant.elementType.elemType = ELEMENT_TYPE_STRING;
    sigConstant.elementType.metadataTypeName = "stale";
    sigConstant.elementType.typeToken = TokenFromRid(1, mdtTypeDef);
    sigConstant.elementType.parameterModifier = "out";
    sigConstant.elementType.genericElemType = ELEMENT_TYPE_VAR;
    sigConstant.elementType.varNum = 1;
    sigConstant.args.emplace_back("stale");

    ASSERT_EQ(ParseLiteralLocalSig(&metadataImport, sig.data(), SigEnd(sig), sigConstant), S_OK);
    EXPECT_EQ(sigConstant.elementType.elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(sigConstant.elementType.metadataTypeName, "int");
    EXPECT_EQ(sigConstant.elementType.typeToken, mdTokenNil);
    EXPECT_TRUE(sigConstant.elementType.parameterModifier.empty());
    EXPECT_EQ(sigConstant.elementType.genericElemType, ELEMENT_TYPE_END);
    EXPECT_EQ(sigConstant.elementType.varNum, 0U);
    EXPECT_TRUE(sigConstant.args.empty());
    EXPECT_EQ(sigConstant.pRawValue, sig.data() + 1);
    EXPECT_EQ(sigConstant.rawValueLength, 4U);
    const std::vector<uint8_t> parsedValue(sigConstant.pRawValue, sigConstant.pRawValue + sigConstant.rawValueLength);
    EXPECT_EQ(parsedValue, value);
}

TEST(ParseLiteralLocalSigTest, HandlesStringConstants)
{
    FakeMetaDataImport metadataImport;

    // A null string constant is encoded as a single 0xFF marker byte and reported as an empty value.
    std::vector<uint8_t> nullStringSig;
    AppendElementType(nullStringSig, ELEMENT_TYPE_STRING);
    nullStringSig.push_back(nullStringMarker);
    SigConstant nullString;
    ASSERT_EQ(ParseLiteralLocalSig(&metadataImport, nullStringSig.data(), SigEnd(nullStringSig), nullString), S_OK);
    EXPECT_EQ(nullString.elementType.elemType, ELEMENT_TYPE_STRING);
    EXPECT_EQ(nullString.elementType.metadataTypeName, "string");
    EXPECT_EQ(nullString.pRawValue, nullStringSig.data() + 1);
    EXPECT_EQ(nullString.rawValueLength, 0U);

    // A non-null string constant keeps the compressed length and the text after the type as its value.
    const std::string text = "abc";
    std::vector<uint8_t> stringSig;
    AppendElementType(stringSig, ELEMENT_TYPE_STRING);
    AppendCompressedUint(stringSig, static_cast<uint32_t>(text.size()));
    stringSig.insert(stringSig.end(), text.cbegin(), text.cend());
    SigConstant stringConstant;
    ASSERT_EQ(ParseLiteralLocalSig(&metadataImport, stringSig.data(), SigEnd(stringSig), stringConstant), S_OK);
    EXPECT_EQ(stringConstant.elementType.elemType, ELEMENT_TYPE_STRING);
    EXPECT_EQ(stringConstant.pRawValue, stringSig.data() + 1);
    EXPECT_EQ(stringConstant.rawValueLength, static_cast<ULONG>(text.size()) + 1U);

    // The null marker is recognized only when it is the whole value.
    std::vector<uint8_t> markerPrefixSig;
    AppendElementType(markerPrefixSig, ELEMENT_TYPE_STRING);
    markerPrefixSig.push_back(nullStringMarker);
    markerPrefixSig.push_back(nullStringMarker);
    SigConstant markerPrefix;
    ASSERT_EQ(ParseLiteralLocalSig(&metadataImport, markerPrefixSig.data(), SigEnd(markerPrefixSig), markerPrefix),
              S_OK);
    EXPECT_EQ(markerPrefix.pRawValue, markerPrefixSig.data() + 1);
    EXPECT_EQ(markerPrefix.rawValueLength, 2U);
}

TEST(ParseLiteralLocalSigTest, KeepsSingleByteValueOfNonStringConstant)
{
    FakeMetaDataImport metadataImport;
    std::vector<uint8_t> sig;
    AppendElementType(sig, ELEMENT_TYPE_I4);
    sig.push_back(nullStringMarker);

    SigConstant sigConstant;
    ASSERT_EQ(ParseLiteralLocalSig(&metadataImport, sig.data(), SigEnd(sig), sigConstant), S_OK);
    EXPECT_EQ(sigConstant.elementType.elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(sigConstant.pRawValue, sig.data() + 1);
    EXPECT_EQ(sigConstant.rawValueLength, 1U);
    EXPECT_EQ(*sigConstant.pRawValue, nullStringMarker);
}

TEST(ParseLiteralLocalSigTest, ReportsEmptyValueAtEndOfSignature)
{
    FakeMetaDataImport metadataImport;
    std::vector<uint8_t> sig;
    AppendElementType(sig, ELEMENT_TYPE_I4);

    SigConstant sigConstant;
    ASSERT_EQ(ParseLiteralLocalSig(&metadataImport, sig.data(), SigEnd(sig), sigConstant), S_OK);
    EXPECT_EQ(sigConstant.elementType.elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(sigConstant.elementType.metadataTypeName, "int");
    EXPECT_EQ(sigConstant.pRawValue, SigEnd(sig));
    EXPECT_EQ(sigConstant.rawValueLength, 0U);
}

TEST(ParseLiteralLocalSigTest, ParsesValueAfterModifierAndGenericType)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));
    const mdTypeRef modifierRef = metadataImport.AddTypeRef(W("Ns.Modifier"));

    // The custom modifier is skipped, so the value follows the modified type.
    const std::vector<uint8_t> modifiedValue{0x2A, 0x00};
    std::vector<uint8_t> modifiedSig;
    AppendElementType(modifiedSig, ELEMENT_TYPE_CMOD_OPT);
    AppendTypeToken(modifiedSig, modifierRef, typeRefTokenTag);
    AppendElementType(modifiedSig, ELEMENT_TYPE_I4);
    modifiedSig.insert(modifiedSig.end(), modifiedValue.cbegin(), modifiedValue.cend());

    SigConstant modifiedConstant;
    ASSERT_EQ(ParseLiteralLocalSig(&metadataImport, modifiedSig.data(), SigEnd(modifiedSig), modifiedConstant), S_OK);
    EXPECT_EQ(modifiedConstant.elementType.elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(modifiedConstant.elementType.metadataTypeName, "int");
    EXPECT_EQ(modifiedConstant.pRawValue, SigEnd(modifiedSig) - 2);
    EXPECT_EQ(modifiedConstant.rawValueLength, 2U);

    // List<int> followed by the encoded value.
    std::vector<uint8_t> genericSig;
    AppendGenericInstPrefix(genericSig, ELEMENT_TYPE_CLASS, listType, typeDefTokenTag, 1);
    AppendElementType(genericSig, ELEMENT_TYPE_I4);
    genericSig.push_back(0x01);
    genericSig.push_back(0x02);

    SigConstant genericConstant;
    ASSERT_EQ(ParseLiteralLocalSig(&metadataImport, genericSig.data(), SigEnd(genericSig), genericConstant), S_OK);
    EXPECT_EQ(genericConstant.elementType.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(genericConstant.elementType.metadataTypeName, "Ns.List`1");
    EXPECT_EQ(genericConstant.elementType.typeToken, listType);
    const std::vector<std::string> expectedArgs{"int"};
    EXPECT_EQ(genericConstant.args, expectedArgs);
    EXPECT_EQ(genericConstant.pRawValue, SigEnd(genericSig) - 2);
    EXPECT_EQ(genericConstant.rawValueLength, 2U);
}

TEST(ParseLiteralLocalSigTest, ClearsConstantOnFailure)
{
    FakeMetaDataImport metadataImport;
    const uint8_t rawValue = 0x2A;
    SigConstant sigConstant;
    sigConstant.elementType.elemType = ELEMENT_TYPE_I4;
    sigConstant.elementType.metadataTypeName = "stale";
    sigConstant.args.emplace_back("stale");
    sigConstant.pRawValue = &rawValue;
    sigConstant.rawValueLength = 1;

    // A truncated type token fails the parse, and the value fields stay cleared.
    const std::vector<uint8_t> truncatedSig{static_cast<uint8_t>(ELEMENT_TYPE_CLASS)};
    EXPECT_EQ(ParseLiteralLocalSig(&metadataImport, truncatedSig.data(), SigEnd(truncatedSig), sigConstant),
              META_E_BAD_SIGNATURE);
    EXPECT_EQ(sigConstant.elementType.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_TRUE(sigConstant.elementType.metadataTypeName.empty());
    EXPECT_TRUE(sigConstant.args.empty());
    EXPECT_EQ(sigConstant.pRawValue, nullptr);
    EXPECT_EQ(sigConstant.rawValueLength, 0U);
}

// -----------------------------------------------------------------------------
// ParseMethodSig()
// -----------------------------------------------------------------------------

TEST(ParseMethodSigTest, ParsesMethodSignature)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Run"));

    std::vector<uint8_t> sig;
    sig.push_back(static_cast<uint8_t>(callingConvDefault | callingConvHasThis));
    AppendCompressedUint(sig, 2); // Parameter count.
    AppendElementType(sig, ELEMENT_TYPE_VOID);
    AppendElementType(sig, ELEMENT_TYPE_I4);
    AppendElementType(sig, ELEMENT_TYPE_STRING);

    SigElementType returnElementType;
    std::vector<SigElementType> argElementTypes;
    ASSERT_EQ(
        ParseMethodSig(&metadataImport, methodDef, sig.data(), SigEnd(sig), returnElementType, argElementTypes, true),
        S_OK);
    EXPECT_EQ(returnElementType.elemType, ELEMENT_TYPE_VOID);
    EXPECT_EQ(returnElementType.metadataTypeName, "void");
    ASSERT_EQ(argElementTypes.size(), 2U);
    EXPECT_EQ(argElementTypes.at(0).elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(argElementTypes.at(0).metadataTypeName, "int");
    EXPECT_EQ(argElementTypes.at(1).elemType, ELEMENT_TYPE_STRING);
    EXPECT_EQ(argElementTypes.at(1).metadataTypeName, "string");
    const std::vector<ULONG> expectedSequences{1, 2};
    EXPECT_EQ(metadataImport.requestedParamSequences, expectedSequences);
    EXPECT_TRUE(metadataImport.requestedParams.empty());
}

TEST(ParseMethodSigTest, ParsesEmptyParameterListAndLeavesNamesEmpty)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Run"));
    const mdTypeRef classRef = metadataImport.AddTypeRef(W("Ns.Class"));

    std::vector<uint8_t> emptySig;
    emptySig.push_back(callingConvDefault);
    AppendCompressedUint(emptySig, 0); // Parameter count.
    AppendElementType(emptySig, ELEMENT_TYPE_I4);
    SigElementType returnElementType;
    std::vector<SigElementType> argElementTypes;
    ASSERT_EQ(ParseMethodSig(&metadataImport, methodDef, emptySig.data(), SigEnd(emptySig), returnElementType,
                             argElementTypes, false),
              S_OK);
    EXPECT_EQ(returnElementType.elemType, ELEMENT_TYPE_I4);
    EXPECT_TRUE(returnElementType.metadataTypeName.empty());
    EXPECT_TRUE(argElementTypes.empty());
    EXPECT_TRUE(metadataImport.requestedParamSequences.empty());

    // The name of a class argument is resolved even when the element type names are not requested.
    std::vector<uint8_t> classSig;
    classSig.push_back(callingConvDefault);
    AppendCompressedUint(classSig, 1); // Parameter count.
    AppendElementType(classSig, ELEMENT_TYPE_VOID);
    AppendElementType(classSig, ELEMENT_TYPE_CLASS);
    AppendTypeToken(classSig, classRef, typeRefTokenTag);
    ASSERT_EQ(ParseMethodSig(&metadataImport, methodDef, classSig.data(), SigEnd(classSig), returnElementType,
                             argElementTypes, false),
              S_OK);
    ASSERT_EQ(argElementTypes.size(), 1U);
    EXPECT_EQ(argElementTypes.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(argElementTypes.at(0).metadataTypeName, "Ns.Class");
    EXPECT_EQ(argElementTypes.at(0).typeToken, classRef);
}

TEST(ParseMethodSigTest, ParsesGenericMethodSignature)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Convert"));

    std::vector<uint8_t> sig;
    sig.push_back(static_cast<uint8_t>(callingConvHasThis | callingConvGeneric));
    AppendCompressedUint(sig, 2); // Generic parameter count.
    AppendCompressedUint(sig, 1); // Parameter count.
    AppendElementType(sig, ELEMENT_TYPE_MVAR);
    AppendCompressedUint(sig, 0);
    AppendElementType(sig, ELEMENT_TYPE_VAR);
    AppendCompressedUint(sig, 1);

    SigElementType returnElementType;
    std::vector<SigElementType> argElementTypes;
    uint32_t methodGenParamCount = 0;
    ASSERT_EQ(ParseMethodSig(&metadataImport, methodDef, sig.data(), SigEnd(sig), returnElementType, argElementTypes,
                             true, &methodGenParamCount),
              S_OK);
    EXPECT_EQ(methodGenParamCount, 2U);
    EXPECT_EQ(returnElementType.elemType, ELEMENT_TYPE_MVAR);
    EXPECT_TRUE(returnElementType.metadataTypeName.empty());
    EXPECT_EQ(returnElementType.genericElemType, ELEMENT_TYPE_MVAR);
    EXPECT_EQ(returnElementType.varNum, 0U);
    ASSERT_EQ(argElementTypes.size(), 1U);
    EXPECT_EQ(argElementTypes.at(0).elemType, ELEMENT_TYPE_VAR);
    EXPECT_TRUE(argElementTypes.at(0).metadataTypeName.empty());
    EXPECT_EQ(argElementTypes.at(0).genericElemType, ELEMENT_TYPE_VAR);
    EXPECT_EQ(argElementTypes.at(0).varNum, 1U);

    // The generic parameter count is not needed by all callers.
    ASSERT_EQ(ParseMethodSig(&metadataImport, methodDef, sig.data(), SigEnd(sig), returnElementType, argElementTypes,
                             true, nullptr),
              S_OK);
    ASSERT_EQ(argElementTypes.size(), 1U);
    EXPECT_EQ(argElementTypes.at(0).varNum, 1U);
}

TEST(ParseMethodSigTest, ResetsGenericParameterCountForNonGenericMethod)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Run"));

    std::vector<uint8_t> sig;
    sig.push_back(callingConvDefault);
    AppendCompressedUint(sig, 0); // Parameter count.
    AppendElementType(sig, ELEMENT_TYPE_VOID);

    SigElementType returnElementType;
    std::vector<SigElementType> argElementTypes;
    uint32_t methodGenParamCount = staleCount;
    ASSERT_EQ(ParseMethodSig(&metadataImport, methodDef, sig.data(), SigEnd(sig), returnElementType, argElementTypes,
                             true, &methodGenParamCount),
              S_OK);
    EXPECT_EQ(methodGenParamCount, 0U);
}

TEST(ParseMethodSigTest, ClearsOutputsBeforeParsing)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Run"));

    const auto prepareOutputs = [](SigElementType &returnElementType, std::vector<SigElementType> &argElementTypes)
    {
        returnElementType = SigElementType(ELEMENT_TYPE_STRING, "stale");
        returnElementType.typeToken = TokenFromRid(1, mdtTypeDef);
        returnElementType.parameterModifier = "out";
        returnElementType.genericElemType = ELEMENT_TYPE_VAR;
        returnElementType.varNum = 2;
        argElementTypes.assign(1, SigElementType(ELEMENT_TYPE_I4, "stale"));
    };

    std::vector<uint8_t> sig;
    sig.push_back(callingConvDefault);
    AppendCompressedUint(sig, 0); // Parameter count.
    AppendElementType(sig, ELEMENT_TYPE_VOID);

    SigElementType returnElementType;
    std::vector<SigElementType> argElementTypes;
    uint32_t methodGenParamCount = staleCount;
    prepareOutputs(returnElementType, argElementTypes);
    ASSERT_EQ(ParseMethodSig(&metadataImport, methodDef, sig.data(), SigEnd(sig), returnElementType, argElementTypes,
                             true, &methodGenParamCount),
              S_OK);
    EXPECT_EQ(returnElementType.elemType, ELEMENT_TYPE_VOID);
    EXPECT_EQ(returnElementType.metadataTypeName, "void");
    EXPECT_EQ(returnElementType.typeToken, mdTokenNil);
    EXPECT_TRUE(returnElementType.parameterModifier.empty());
    EXPECT_EQ(returnElementType.genericElemType, ELEMENT_TYPE_END);
    EXPECT_EQ(returnElementType.varNum, 0U);
    EXPECT_TRUE(argElementTypes.empty());
    EXPECT_EQ(methodGenParamCount, 0U);

    // The outputs are cleared even when the signature cannot be parsed.
    prepareOutputs(returnElementType, argElementTypes);
    methodGenParamCount = staleCount;
    const std::vector<uint8_t> emptySig;
    EXPECT_EQ(ParseMethodSig(&metadataImport, methodDef, emptySig.data(), SigEnd(emptySig), returnElementType,
                             argElementTypes, true, &methodGenParamCount),
              META_E_BAD_SIGNATURE);
    EXPECT_EQ(returnElementType.elemType, ELEMENT_TYPE_MAX);
    EXPECT_TRUE(returnElementType.metadataTypeName.empty());
    EXPECT_EQ(returnElementType.typeToken, mdTokenNil);
    EXPECT_TRUE(returnElementType.parameterModifier.empty());
    EXPECT_EQ(returnElementType.genericElemType, ELEMENT_TYPE_END);
    EXPECT_EQ(returnElementType.varNum, 0U);
    EXPECT_TRUE(argElementTypes.empty());
    EXPECT_EQ(methodGenParamCount, 0U);
}

TEST(ParseMethodSigTest, RejectsVarargCallingConventions)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Run"));

    const std::array<uint8_t, 2> varargConventions{
        callingConvVararg,
        static_cast<uint8_t>(callingConvHasThis | callingConvVararg),
    };

    for (const uint8_t convByte : varargConventions)
    {
        const std::vector<uint8_t> sig{convByte};
        SigElementType returnElementType(ELEMENT_TYPE_STRING, "stale");
        std::vector<SigElementType> argElementTypes{SigElementType(ELEMENT_TYPE_I4, "stale")};
        uint32_t methodGenParamCount = staleCount;

        EXPECT_EQ(ParseMethodSig(&metadataImport, methodDef, sig.data(), SigEnd(sig), returnElementType,
                                 argElementTypes, true, &methodGenParamCount),
                  E_NOTIMPL)
            << "calling convention " << static_cast<uint32_t>(convByte);
        EXPECT_EQ(returnElementType.elemType, ELEMENT_TYPE_MAX);
        EXPECT_TRUE(returnElementType.metadataTypeName.empty());
        EXPECT_TRUE(argElementTypes.empty());
        EXPECT_EQ(methodGenParamCount, 0U);
    }
}

TEST(ParseMethodSigTest, DoesNotTreatOtherCallingConventionsAsVararg)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Run"));

    // The low nibble holds the calling convention kind, so the C and FASTCALL conventions are not vararg.
    const std::array<uint8_t, 2> otherConventions{0x01, 0x04};
    for (const uint8_t convByte : otherConventions)
    {
        std::vector<uint8_t> sig;
        sig.push_back(convByte);
        AppendCompressedUint(sig, 0); // Parameter count.
        AppendElementType(sig, ELEMENT_TYPE_VOID);

        SigElementType returnElementType;
        std::vector<SigElementType> argElementTypes;
        EXPECT_EQ(ParseMethodSig(&metadataImport, methodDef, sig.data(), SigEnd(sig), returnElementType,
                                 argElementTypes, true),
                  S_OK)
            << "calling convention " << static_cast<uint32_t>(convByte);
    }
}

TEST(ParseMethodSigTest, ReadsParameterModifiers)
{
    constexpr uint32_t paramCount = 5;

    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Run"));
    const mdMethodDef otherMethodDef = metadataImport.AddMethodDef(typeDef, W("Other"));

    // A row of another method with the same sequence number must not be used.
    metadataImport.AddParamDef(otherMethodDef, 1, pdIn);
    const mdParamDef outRow = metadataImport.AddParamDef(methodDef, 1, pdOut);
    const mdParamDef inRow = metadataImport.AddParamDef(methodDef, 2, pdIn);
    const mdParamDef refRow = metadataImport.AddParamDef(methodDef, 3, pdIn | pdOut);
    const mdParamDef plainRow = metadataImport.AddParamDef(methodDef, 4, 0);
    // Sequence 5 has no Param row, so the parameter defaults to plain 'ref'.

    std::vector<uint8_t> sig;
    sig.push_back(callingConvHasThis);
    AppendCompressedUint(sig, paramCount); // Parameter count.
    AppendElementType(sig, ELEMENT_TYPE_VOID);
    for (uint32_t i = 0; i < paramCount; ++i)
    {
        AppendElementType(sig, ELEMENT_TYPE_BYREF);
        AppendElementType(sig, ELEMENT_TYPE_I4);
    }

    SigElementType returnElementType;
    std::vector<SigElementType> argElementTypes;
    ASSERT_EQ(
        ParseMethodSig(&metadataImport, methodDef, sig.data(), SigEnd(sig), returnElementType, argElementTypes, true),
        S_OK);
    ASSERT_EQ(argElementTypes.size(), paramCount);
    constexpr std::array<const char *, paramCount> expectedModifiers{{"out", "in", "ref", "ref", "ref"}};
    for (size_t i = 0; i < argElementTypes.size(); ++i)
    {
        EXPECT_EQ(argElementTypes.at(i).elemType, ELEMENT_TYPE_I4) << "parameter " << i;
        EXPECT_EQ(argElementTypes.at(i).metadataTypeName, "int") << "parameter " << i;
        EXPECT_EQ(argElementTypes.at(i).parameterModifier, expectedModifiers.at(i)) << "parameter " << i;
    }
    const std::vector<mdParamDef> expectedParams{outRow, inRow, refRow, plainRow};
    EXPECT_EQ(metadataImport.requestedParams, expectedParams);
    const std::vector<ULONG> expectedSequences{1, 2, 3, 4, 5};
    EXPECT_EQ(metadataImport.requestedParamSequences, expectedSequences);
}

TEST(ParseMethodSigTest, DefaultsToRefWhenParameterLookupFails)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Run"));
    const mdParamDef row = metadataImport.AddParamDef(methodDef, 1, pdOut);

    std::vector<uint8_t> sig;
    sig.push_back(callingConvDefault);
    AppendCompressedUint(sig, 1); // Parameter count.
    AppendElementType(sig, ELEMENT_TYPE_VOID);
    AppendElementType(sig, ELEMENT_TYPE_BYREF);
    AppendElementType(sig, ELEMENT_TYPE_I4);

    SigElementType returnElementType;
    std::vector<SigElementType> argElementTypes;
    metadataImport.getParamForMethodIndexResult = E_FAIL;
    ASSERT_EQ(
        ParseMethodSig(&metadataImport, methodDef, sig.data(), SigEnd(sig), returnElementType, argElementTypes, true),
        S_OK);
    ASSERT_EQ(argElementTypes.size(), 1U);
    EXPECT_EQ(argElementTypes.at(0).parameterModifier, "ref");
    EXPECT_TRUE(metadataImport.requestedParams.empty());

    // A failing GetParamProps() leaves the flags at 0, so the parameter is a plain 'ref' as well.
    metadataImport.getParamForMethodIndexResult = S_OK;
    metadataImport.getParamPropsResult = E_FAIL;
    ASSERT_EQ(
        ParseMethodSig(&metadataImport, methodDef, sig.data(), SigEnd(sig), returnElementType, argElementTypes, true),
        S_OK);
    ASSERT_EQ(argElementTypes.size(), 1U);
    EXPECT_EQ(argElementTypes.at(0).parameterModifier, "ref");
    const std::vector<mdParamDef> expectedParams{row};
    EXPECT_EQ(metadataImport.requestedParams, expectedParams);
}

TEST(ParseMethodSigTest, ParsesGenericAndArrayArgumentTypes)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Run"));
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));

    std::vector<uint8_t> sig;
    sig.push_back(callingConvHasThis);
    AppendCompressedUint(sig, 2); // Parameter count.
    AppendElementType(sig, ELEMENT_TYPE_VOID);
    AppendGenericInstPrefix(sig, ELEMENT_TYPE_CLASS, listType, typeDefTokenTag, 1);
    AppendElementType(sig, ELEMENT_TYPE_I4);
    AppendElementType(sig, ELEMENT_TYPE_ARRAY);
    AppendElementType(sig, ELEMENT_TYPE_SZARRAY);
    AppendElementType(sig, ELEMENT_TYPE_I4);
    AppendArrayShape(sig, 2);

    SigElementType returnElementType;
    std::vector<SigElementType> argElementTypes;
    ASSERT_EQ(
        ParseMethodSig(&metadataImport, methodDef, sig.data(), SigEnd(sig), returnElementType, argElementTypes, true),
        S_OK);
    ASSERT_EQ(argElementTypes.size(), 2U);

    // The method signature parser skips the generic arguments of a generic instantiation.
    EXPECT_EQ(argElementTypes.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(argElementTypes.at(0).metadataTypeName, "Ns.List`1");
    EXPECT_EQ(argElementTypes.at(0).typeToken, listType);

    EXPECT_EQ(argElementTypes.at(1).elemType, ELEMENT_TYPE_ARRAY);
    EXPECT_EQ(argElementTypes.at(1).metadataTypeName, "int[,][]");
}

TEST(ParseMethodSigTest, RejectsParameterCountLargerThanSignature)
{
    constexpr uint32_t declaredParamCount = 5;

    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Run"));

    SigElementType returnElementType;
    std::vector<SigElementType> argElementTypes;

    // Five parameters are declared, but there is room for one parameter type only.
    std::vector<uint8_t> countSig;
    countSig.push_back(callingConvDefault);
    AppendCompressedUint(countSig, declaredParamCount); // Parameter count.
    AppendElementType(countSig, ELEMENT_TYPE_VOID);
    AppendElementType(countSig, ELEMENT_TYPE_I4);
    EXPECT_EQ(ParseMethodSig(&metadataImport, methodDef, countSig.data(), SigEnd(countSig), returnElementType,
                             argElementTypes, true),
              META_E_BAD_SIGNATURE);
    EXPECT_TRUE(argElementTypes.empty());

    // A huge compressed parameter count that does not fit the remaining signature bytes is rejected before any
    // allocation.
    std::vector<uint8_t> hugeCountSig;
    hugeCountSig.push_back(callingConvDefault);
    AppendCompressedUint(hugeCountSig, maxCompressedUint); // Parameter count.
    AppendElementType(hugeCountSig, ELEMENT_TYPE_VOID);
    EXPECT_EQ(ParseMethodSig(&metadataImport, methodDef, hugeCountSig.data(), SigEnd(hugeCountSig), returnElementType,
                             argElementTypes, true),
              META_E_BAD_SIGNATURE);
    EXPECT_TRUE(argElementTypes.empty());
}

TEST(ParseMethodSigTest, FailsOnTruncatedSignature)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Run"));

    // Each entry is a method signature that is truncated before it is complete.
    const std::array<std::vector<uint8_t>, 7> truncatedSigs{{
        {},                      // Empty signature.
        {callingConvDefault},    // Parameter count is missing.
        {callingConvGeneric},    // Generic count is missing.
        {callingConvDefault, 1}, // Return type is missing.
        {static_cast<uint8_t>(callingConvDefault), 1, static_cast<uint8_t>(ELEMENT_TYPE_VOID)}, // Argument is missing.
        {static_cast<uint8_t>(callingConvDefault), 1, static_cast<uint8_t>(ELEMENT_TYPE_VOID),
         static_cast<uint8_t>(ELEMENT_TYPE_CLASS)}, // Argument token is missing.
        {static_cast<uint8_t>(callingConvDefault), 1, static_cast<uint8_t>(ELEMENT_TYPE_VOID),
         static_cast<uint8_t>(ELEMENT_TYPE_ARRAY), static_cast<uint8_t>(ELEMENT_TYPE_I4)}, // Array shape is missing.
    }};

    for (size_t i = 0; i < truncatedSigs.size(); ++i)
    {
        const std::vector<uint8_t> &truncatedSig = truncatedSigs.at(i);
        SigElementType returnElementType;
        std::vector<SigElementType> argElementTypes;

        EXPECT_EQ(ParseMethodSig(&metadataImport, methodDef, truncatedSig.data(), SigEnd(truncatedSig),
                                 returnElementType, argElementTypes, true),
                  META_E_BAD_SIGNATURE)
            << "signature " << i;
    }
}

// -----------------------------------------------------------------------------
// ApplyGenericTypeParameters() and ApplyGenericMethodParameters()
// -----------------------------------------------------------------------------

TEST(ApplyGenericTypeParametersTest, ReplacesTypeParameterWithMatchingArgument)
{
    std::vector<SigElementType> genericParameters;
    genericParameters.emplace_back(ELEMENT_TYPE_CLASS, "System.String");
    genericParameters.emplace_back(ELEMENT_TYPE_VALUETYPE, "Ns.Struct");

    const mdToken originalToken = TokenFromRid(3, mdtTypeDef);
    SigElementType methodArg;
    methodArg.elemType = ELEMENT_TYPE_VAR;
    methodArg.parameterModifier = "ref";
    methodArg.typeToken = originalToken;
    methodArg.genericElemType = ELEMENT_TYPE_VAR;
    methodArg.varNum = 1;

    ASSERT_EQ(ApplyGenericTypeParameters(genericParameters, methodArg), S_OK);
    EXPECT_EQ(methodArg.elemType, ELEMENT_TYPE_VALUETYPE);
    EXPECT_EQ(methodArg.metadataTypeName, "Ns.Struct");
    EXPECT_EQ(methodArg.typeToken, originalToken);
    EXPECT_EQ(methodArg.parameterModifier, "ref");
    EXPECT_EQ(methodArg.genericElemType, ELEMENT_TYPE_END);
    EXPECT_EQ(methodArg.varNum, 0U);

    SigElementType firstArg;
    firstArg.elemType = ELEMENT_TYPE_VAR;
    firstArg.genericElemType = ELEMENT_TYPE_VAR;
    ASSERT_EQ(ApplyGenericTypeParameters(genericParameters, firstArg), S_OK);
    EXPECT_EQ(firstArg.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(firstArg.metadataTypeName, "System.String");
    EXPECT_EQ(firstArg.genericElemType, ELEMENT_TYPE_END);
    EXPECT_EQ(firstArg.varNum, 0U);
}

TEST(ApplyGenericTypeParametersTest, RejectsOutOfRangeTypeParameterIndex)
{
    constexpr ULONG outOfRangeVarNum = 0xFFFFFFFFU;

    std::vector<SigElementType> genericParameters;
    genericParameters.emplace_back(ELEMENT_TYPE_CLASS, "System.String");

    SigElementType methodArg;
    methodArg.elemType = ELEMENT_TYPE_VAR;
    methodArg.genericElemType = ELEMENT_TYPE_VAR;
    methodArg.varNum = 1;

    EXPECT_EQ(ApplyGenericTypeParameters(genericParameters, methodArg), E_INVALIDARG);
    EXPECT_EQ(methodArg.elemType, ELEMENT_TYPE_VAR);
    EXPECT_TRUE(methodArg.metadataTypeName.empty());
    EXPECT_EQ(methodArg.genericElemType, ELEMENT_TYPE_VAR);
    EXPECT_EQ(methodArg.varNum, 1U);

    // An empty generic parameter list cannot resolve any index.
    const std::vector<SigElementType> noParameters;
    SigElementType emptyArg;
    emptyArg.elemType = ELEMENT_TYPE_VAR;
    emptyArg.genericElemType = ELEMENT_TYPE_VAR;
    EXPECT_EQ(ApplyGenericTypeParameters(noParameters, emptyArg), E_INVALIDARG);
    EXPECT_EQ(emptyArg.elemType, ELEMENT_TYPE_VAR);
    EXPECT_EQ(emptyArg.genericElemType, ELEMENT_TYPE_VAR);
    EXPECT_EQ(emptyArg.varNum, 0U);

    methodArg.varNum = outOfRangeVarNum;
    EXPECT_EQ(ApplyGenericTypeParameters(genericParameters, methodArg), E_INVALIDARG);
    EXPECT_EQ(methodArg.elemType, ELEMENT_TYPE_VAR);
    EXPECT_EQ(methodArg.genericElemType, ELEMENT_TYPE_VAR);
    EXPECT_EQ(methodArg.varNum, outOfRangeVarNum);
}

TEST(ApplyGenericTypeParametersTest, LeavesNonMatchingArgumentsUntouched)
{
    std::vector<SigElementType> genericParameters;
    genericParameters.emplace_back(ELEMENT_TYPE_CLASS, "System.String");

    // A method type parameter belongs to the method, so the type parameters do not replace it.
    SigElementType mVarElement;
    mVarElement.elemType = ELEMENT_TYPE_MVAR;
    mVarElement.genericElemType = ELEMENT_TYPE_MVAR;
    mVarElement.varNum = 0;
    EXPECT_EQ(ApplyGenericTypeParameters(genericParameters, mVarElement), S_OK);
    EXPECT_EQ(mVarElement.elemType, ELEMENT_TYPE_MVAR);
    EXPECT_TRUE(mVarElement.metadataTypeName.empty());
    EXPECT_EQ(mVarElement.genericElemType, ELEMENT_TYPE_MVAR);
    EXPECT_EQ(mVarElement.varNum, 0U);

    // An argument that is not a generic parameter is left as is.
    SigElementType plainArg(ELEMENT_TYPE_I4, "int");
    EXPECT_EQ(ApplyGenericTypeParameters(genericParameters, plainArg), S_OK);
    EXPECT_EQ(plainArg.elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(plainArg.metadataTypeName, "int");
    EXPECT_EQ(plainArg.genericElemType, ELEMENT_TYPE_END);
}

TEST(ApplyGenericTypeParametersTest, ReplacesArrayWrappedTypeParameter)
{
    std::vector<SigElementType> genericParameters;
    genericParameters.emplace_back(ELEMENT_TYPE_CLASS, "System.String");

    // T[]: ParseElementType() stores the wrapper type in `elemType` and the suffix chain in the name.
    std::vector<uint8_t> arraySig;
    AppendElementType(arraySig, ELEMENT_TYPE_SZARRAY);
    AppendElementType(arraySig, ELEMENT_TYPE_VAR);
    AppendCompressedUint(arraySig, 0);
    PCCOR_SIGNATURE pArraySig = arraySig.data();
    SigElementType arrayArg;
    ASSERT_EQ(ParseElementType(nullptr, pArraySig, SigEnd(arraySig), 0, arrayArg, nullptr, true), S_OK);
    EXPECT_EQ(arrayArg.elemType, ELEMENT_TYPE_SZARRAY);
    EXPECT_EQ(arrayArg.metadataTypeName, "[]");
    EXPECT_EQ(arrayArg.genericElemType, ELEMENT_TYPE_VAR);

    ASSERT_EQ(ApplyGenericTypeParameters(genericParameters, arrayArg), S_OK);
    EXPECT_EQ(arrayArg.elemType, ELEMENT_TYPE_SZARRAY);
    EXPECT_EQ(arrayArg.metadataTypeName, "System.String[]");
    EXPECT_EQ(arrayArg.genericElemType, ELEMENT_TYPE_END);
    EXPECT_EQ(arrayArg.varNum, 0U);

    // out T[]: the parameter modifier is kept.
    std::vector<uint8_t> refArraySig;
    AppendElementType(refArraySig, ELEMENT_TYPE_BYREF);
    AppendElementType(refArraySig, ELEMENT_TYPE_SZARRAY);
    AppendElementType(refArraySig, ELEMENT_TYPE_VAR);
    AppendCompressedUint(refArraySig, 0);
    PCCOR_SIGNATURE pRefArraySig = refArraySig.data();
    SigElementType refArrayArg;
    ASSERT_EQ(ParseElementType(nullptr, pRefArraySig, SigEnd(refArraySig), pdOut, refArrayArg, nullptr, true), S_OK);
    ASSERT_EQ(ApplyGenericTypeParameters(genericParameters, refArrayArg), S_OK);
    EXPECT_EQ(refArrayArg.elemType, ELEMENT_TYPE_SZARRAY);
    EXPECT_EQ(refArrayArg.metadataTypeName, "System.String[]");
    EXPECT_EQ(refArrayArg.parameterModifier, "out");

    // T[] with T replaced by an array type: string[][].
    std::vector<SigElementType> arrayParameters;
    arrayParameters.emplace_back(ELEMENT_TYPE_SZARRAY, "string[]");
    PCCOR_SIGNATURE pJaggedSig = arraySig.data();
    SigElementType jaggedArg;
    ASSERT_EQ(ParseElementType(nullptr, pJaggedSig, SigEnd(arraySig), 0, jaggedArg, nullptr, true), S_OK);
    ASSERT_EQ(ApplyGenericTypeParameters(arrayParameters, jaggedArg), S_OK);
    EXPECT_EQ(jaggedArg.elemType, ELEMENT_TYPE_SZARRAY);
    EXPECT_EQ(jaggedArg.metadataTypeName, "string[][]");
    EXPECT_EQ(jaggedArg.genericElemType, ELEMENT_TYPE_END);

    // A multi-dimensional array of T[]: the wrapper suffix chain stays before the replacement suffix chain.
    std::vector<uint8_t> nestedArraySig;
    AppendElementType(nestedArraySig, ELEMENT_TYPE_ARRAY);
    AppendElementType(nestedArraySig, ELEMENT_TYPE_SZARRAY);
    AppendElementType(nestedArraySig, ELEMENT_TYPE_VAR);
    AppendCompressedUint(nestedArraySig, 0);
    AppendArrayShape(nestedArraySig, 2);
    PCCOR_SIGNATURE pNestedArraySig = nestedArraySig.data();
    SigElementType nestedArrayArg;
    ASSERT_EQ(ParseElementType(nullptr, pNestedArraySig, SigEnd(nestedArraySig), 0, nestedArrayArg, nullptr, true),
              S_OK);
    EXPECT_EQ(nestedArrayArg.metadataTypeName, "[,][]");
    ASSERT_EQ(ApplyGenericTypeParameters(genericParameters, nestedArrayArg), S_OK);
    EXPECT_EQ(nestedArrayArg.elemType, ELEMENT_TYPE_ARRAY);
    EXPECT_EQ(nestedArrayArg.metadataTypeName, "System.String[,][]");
    EXPECT_EQ(nestedArrayArg.genericElemType, ELEMENT_TYPE_END);

    // The name of a built-in replacement type is the C# keyword.
    std::vector<SigElementType> primitiveParameters;
    primitiveParameters.emplace_back(ELEMENT_TYPE_I4, "");
    PCCOR_SIGNATURE pPrimitiveSig = arraySig.data();
    SigElementType primitiveArg;
    ASSERT_EQ(ParseElementType(nullptr, pPrimitiveSig, SigEnd(arraySig), 0, primitiveArg, nullptr, true), S_OK);
    ASSERT_EQ(ApplyGenericTypeParameters(primitiveParameters, primitiveArg), S_OK);
    EXPECT_EQ(primitiveArg.elemType, ELEMENT_TYPE_SZARRAY);
    EXPECT_EQ(primitiveArg.metadataTypeName, "int[]");
}

TEST(ApplyGenericMethodParametersTest, ReplacesMethodParameterWithMatchingArgument)
{
    std::vector<SigElementType> genericMethodParameters;
    genericMethodParameters.emplace_back(ELEMENT_TYPE_CLASS, "Ns.Type");
    genericMethodParameters.emplace_back(ELEMENT_TYPE_STRING, "");

    SigElementType methodArg;
    methodArg.elemType = ELEMENT_TYPE_MVAR;
    methodArg.parameterModifier = "out";
    methodArg.genericElemType = ELEMENT_TYPE_MVAR;
    methodArg.varNum = 0;

    ASSERT_EQ(ApplyGenericMethodParameters(genericMethodParameters, methodArg), S_OK);
    EXPECT_EQ(methodArg.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(methodArg.metadataTypeName, "Ns.Type");
    EXPECT_EQ(methodArg.parameterModifier, "out");
    EXPECT_EQ(methodArg.genericElemType, ELEMENT_TYPE_END);
    EXPECT_EQ(methodArg.varNum, 0U);

    // A type parameter belongs to the type, so the method parameters do not replace it.
    SigElementType varElement;
    varElement.elemType = ELEMENT_TYPE_VAR;
    varElement.genericElemType = ELEMENT_TYPE_VAR;
    varElement.varNum = 0;
    EXPECT_EQ(ApplyGenericMethodParameters(genericMethodParameters, varElement), S_OK);
    EXPECT_EQ(varElement.elemType, ELEMENT_TYPE_VAR);
    EXPECT_EQ(varElement.genericElemType, ELEMENT_TYPE_VAR);
    EXPECT_EQ(varElement.varNum, 0U);

    // An out-of-range index is rejected and leaves the argument untouched.
    SigElementType outOfRangeArg;
    outOfRangeArg.elemType = ELEMENT_TYPE_MVAR;
    outOfRangeArg.genericElemType = ELEMENT_TYPE_MVAR;
    outOfRangeArg.varNum = 2;
    EXPECT_EQ(ApplyGenericMethodParameters(genericMethodParameters, outOfRangeArg), E_INVALIDARG);
    EXPECT_EQ(outOfRangeArg.elemType, ELEMENT_TYPE_MVAR);
    EXPECT_EQ(outOfRangeArg.genericElemType, ELEMENT_TYPE_MVAR);
    EXPECT_EQ(outOfRangeArg.varNum, 2U);
}

// -----------------------------------------------------------------------------
// GetMethodArgCount()
// -----------------------------------------------------------------------------

TEST(GetMethodArgCountTest, ReturnsParameterCount)
{
    std::vector<uint8_t> sig;
    sig.push_back(callingConvHasThis);
    AppendCompressedUint(sig, 3); // Parameter count.
    uint32_t count = 0;
    EXPECT_EQ(GetMethodArgCount(sig.data(), SigEnd(sig), count), S_OK);
    EXPECT_EQ(count, 3U);

    // The generic parameter count of a generic method is skipped.
    std::vector<uint8_t> genericSig;
    genericSig.push_back(static_cast<uint8_t>(callingConvHasThis | callingConvGeneric));
    AppendCompressedUint(genericSig, 2); // Generic parameter count.
    AppendCompressedUint(genericSig, 4); // Parameter count.
    count = 0;
    EXPECT_EQ(GetMethodArgCount(genericSig.data(), SigEnd(genericSig), count), S_OK);
    EXPECT_EQ(count, 4U);

    std::vector<uint8_t> zeroSig;
    zeroSig.push_back(callingConvDefault);
    AppendCompressedUint(zeroSig, 0); // Parameter count.
    count = staleCount;
    EXPECT_EQ(GetMethodArgCount(zeroSig.data(), SigEnd(zeroSig), count), S_OK);
    EXPECT_EQ(count, 0U);

    // The largest compressed unsigned integer is reported as is.
    std::vector<uint8_t> largeSig;
    largeSig.push_back(callingConvDefault);
    AppendCompressedUint(largeSig, maxCompressedUint); // Parameter count.
    count = 0;
    EXPECT_EQ(GetMethodArgCount(largeSig.data(), SigEnd(largeSig), count), S_OK);
    EXPECT_EQ(count, maxCompressedUint);
}

TEST(GetMethodArgCountTest, RejectsVarargCallingConventions)
{
    const std::array<uint8_t, 2> varargConventions{
        callingConvVararg,
        static_cast<uint8_t>(callingConvHasThis | callingConvVararg),
    };

    for (const uint8_t convByte : varargConventions)
    {
        std::vector<uint8_t> sig;
        sig.push_back(convByte);
        AppendCompressedUint(sig, 3); // Parameter count.
        uint32_t count = staleCount;

        EXPECT_EQ(GetMethodArgCount(sig.data(), SigEnd(sig), count), E_NOTIMPL)
            << "calling convention " << static_cast<uint32_t>(convByte);
        EXPECT_EQ(count, 0U);
    }
}

TEST(GetMethodArgCountTest, FailsOnTruncatedSignature)
{
    uint32_t count = staleCount;

    const std::vector<uint8_t> emptySig;
    EXPECT_EQ(GetMethodArgCount(emptySig.data(), SigEnd(emptySig), count), META_E_BAD_SIGNATURE);
    EXPECT_EQ(count, 0U);

    const std::vector<uint8_t> noCountSig{callingConvDefault};
    count = staleCount;
    EXPECT_EQ(GetMethodArgCount(noCountSig.data(), SigEnd(noCountSig), count), META_E_BAD_SIGNATURE);
    EXPECT_EQ(count, 0U);

    const std::vector<uint8_t> noGenericCountSig{callingConvGeneric};
    count = staleCount;
    EXPECT_EQ(GetMethodArgCount(noGenericCountSig.data(), SigEnd(noGenericCountSig), count), META_E_BAD_SIGNATURE);
    EXPECT_EQ(count, 0U);

    // A two-byte compressed integer that is truncated to one byte.
    const std::vector<uint8_t> truncatedCountSig{callingConvDefault, 0x80};
    count = staleCount;
    EXPECT_EQ(GetMethodArgCount(truncatedCountSig.data(), SigEnd(truncatedCountSig), count), META_E_BAD_SIGNATURE);
    EXPECT_EQ(count, 0U);
}

} // unnamed namespace
