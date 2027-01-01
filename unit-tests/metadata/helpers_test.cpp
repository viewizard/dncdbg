// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Metadata helpers of the metadata layer (src/metadata/helpers.h and src/metadata/helpers.cpp).
//
// The helpers convert metadata tokens and managed debugging API types into "metadata" and "display" type names,
// resolve generic arguments of types and frames, map IL offsets to native addresses, parse compiler-generated
// names and read the metadata of async state machines. The tests cover the pure name conversion helpers, the
// helpers backed by the metadata import API (served by MetadataTestUtil::FakeMetaDataImport and
// MetadataTestUtil::FakeMetaDataImport2) and the helpers backed by the managed debugging API (served by the test
// doubles of helpers_test_util.h).

#include "metadata/helpers.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>

namespace
{

using DNCDbg::SigElementType;
using DNCDbg::WSTRING;
using DNCDbg::MetadataHelpers::AddrToString;
using DNCDbg::MetadataHelpers::ConvertDisplayToMetadataName;
using DNCDbg::MetadataHelpers::ConvertMetadataToDisplayName;
using DNCDbg::MetadataHelpers::GeneratedCodeKind;
using DNCDbg::MetadataHelpers::GeneratedNameKind;
using DNCDbg::MetadataHelpers::GetBuiltInTypeName;
using DNCDbg::MetadataHelpers::GetDisplayTypeAndMethodName;
using DNCDbg::MetadataHelpers::GetFQDisplayNameForToken;
using DNCDbg::MetadataHelpers::GetFQDisplayNameForTypeDef;
using DNCDbg::MetadataHelpers::GetFQDisplayTypeName;
using DNCDbg::MetadataHelpers::GetFQMDTypeNameByICorType;
using DNCDbg::MetadataHelpers::GetFQMDTypeNameByICorValue;
using DNCDbg::MetadataHelpers::GetFQMDTypeNameByToken;
using DNCDbg::MetadataHelpers::GetGeneratedCodeKind;
using DNCDbg::MetadataHelpers::GetGenericArgs;
using DNCDbg::MetadataHelpers::GetGenericParamNames;
using DNCDbg::MetadataHelpers::GetGenericTypeParameters;
using DNCDbg::MetadataHelpers::GetLocalOrFieldNameKind;
using DNCDbg::MetadataHelpers::GetNativeAddress;
using DNCDbg::MetadataHelpers::GetStateMachineKickoffMethod;
using DNCDbg::MetadataHelpers::IsSynthesizedLocalName;
using DNCDbg::MetadataHelpers::ParseTotalGenericArity;
using DNCDbg::MetadataHelpers::SplitFQDisplayTypeName;
using DNCDbg::MetadataHelpers::StringToAddr;
using DNCDbg::MetadataHelpers::TryParseGeneratedName;
using DNCDbg::MetadataHelpers::TryParseSlotIndex;
using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeCode;
using MetadataTestUtil::FakeFrame;
using MetadataTestUtil::FakeFunction;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeMetaDataImport2;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeType;
using MetadataTestUtil::FakeValue;

// -----------------------------------------------------------------------------
// Test helpers
// -----------------------------------------------------------------------------

// Custom attribute blob prolog (ECMA-335 II.23.3).
constexpr uint8_t blobPrologLowByte = 0x01;
constexpr uint8_t blobPrologHighByte = 0x00;

// Limits and prefix markers of the compressed unsigned integer encoding (ECMA-335 II.23.2): 0xxxxxxx for one byte,
// 10xxxxxx xxxxxxxx for two bytes and 110xxxxx xxxxxxxx xxxxxxxx xxxxxxxx for four bytes.
constexpr uint32_t compressedUint1ByteMax = 0x7FU;
constexpr uint32_t compressedUint2ByteMax = 0x3FFFU;
constexpr uint32_t compressedUint2BytePrefix = 0x80U;
constexpr uint32_t compressedUint4BytePrefix = 0xC0U;

// Number of bits in a byte and the mask that selects one byte of a value.
constexpr uint32_t bitsPerByte = 8;
constexpr uint32_t byteMask = 0xFFU;

// Tags of the TypeDefOrRefEncoded token encoding (ECMA-335 II.23.2.8).
constexpr uint32_t typeDefTokenTag = 0;
constexpr uint32_t typeRefTokenTag = 1;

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

// Builds the blob of a custom attribute whose constructor takes a single string argument, as read by
// HasAttribute(). The test strings are short, so the string length fits into one compressed integer byte.
std::vector<uint8_t> MakeStringAttributeBlob(std::string_view text)
{
    std::vector<uint8_t> blob;
    blob.push_back(blobPrologLowByte);
    blob.push_back(blobPrologHighByte);
    blob.push_back(static_cast<uint8_t>(text.size()));
    blob.insert(blob.end(), text.cbegin(), text.cend());
    return blob;
}

// Makes an IL-to-native mapping entry with the given IL offset and native start offset.
COR_DEBUG_IL_TO_NATIVE_MAP MakeMapping(uint32_t ilOffset, uint32_t nativeStartOffset)
{
    COR_DEBUG_IL_TO_NATIVE_MAP entry{};
    entry.ilOffset = ilOffset;
    entry.nativeStartOffset = nativeStartOffset;
    return entry;
}

// Wires a class or value type to its fake class: `typeClass` reports the type definition `typeDef` from
// `metadataImport` and the module `module` that declares it.
void SetUpTypeClass(FakeType &type, FakeClass &typeClass, mdTypeDef typeDef, FakeModule &module,
                    IMetaDataImport &metadataImport, CorElementType elemType = ELEMENT_TYPE_CLASS)
{
    type.elemType = elemType;
    type.pClass = &typeClass;
    typeClass.token = typeDef;
    typeClass.pModule = &module;
    module.pMetaDataImport = &metadataImport;
}

// Wires a stack frame to the metadata import through the function of the module.
void SetUpFrame(FakeFrame &frame, FakeFunction &function, FakeModule &module, IMetaDataImport &metadataImport)
{
    module.pMetaDataImport = &metadataImport;
    function.pModule = &module;
    frame.pFunction = &function;
}

// -----------------------------------------------------------------------------
// GetBuiltInTypeName()
// -----------------------------------------------------------------------------

TEST(GetBuiltInTypeNameTest, ReturnsNamesOfBuiltInTypes)
{
    struct BuiltInTypeNameCase
    {
        CorElementType elemType;
        const char *pExpectedName;
    };

    constexpr std::array<BuiltInTypeNameCase, 17> cases{{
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
        {ELEMENT_TYPE_U, "nuint"},
        {ELEMENT_TYPE_I, "nint"},
        {ELEMENT_TYPE_STRING, "string"},
        {ELEMENT_TYPE_OBJECT, "object"},
    }};

    for (const BuiltInTypeNameCase &testCase : cases)
    {
        std::string typeName;
        EXPECT_EQ(GetBuiltInTypeName(testCase.elemType, typeName), S_OK)
            << "element type " << static_cast<uint32_t>(testCase.elemType);
        EXPECT_EQ(typeName, testCase.pExpectedName);
    }
}

TEST(GetBuiltInTypeNameTest, FailsForNonBuiltInTypes)
{
    constexpr std::array<CorElementType, 10> unsupportedTypes{
        ELEMENT_TYPE_END,     ELEMENT_TYPE_VALUETYPE, ELEMENT_TYPE_CLASS, ELEMENT_TYPE_VAR,        ELEMENT_TYPE_ARRAY,
        ELEMENT_TYPE_SZARRAY, ELEMENT_TYPE_MVAR,      ELEMENT_TYPE_FNPTR, ELEMENT_TYPE_TYPEDBYREF, ELEMENT_TYPE_MAX,
    };

    for (const CorElementType elemType : unsupportedTypes)
    {
        std::string typeName = "unchanged";
        EXPECT_EQ(GetBuiltInTypeName(elemType, typeName), E_FAIL) << "element type " << static_cast<uint32_t>(elemType);
        EXPECT_EQ(typeName, "unchanged");
    }
}

// -----------------------------------------------------------------------------
// AddrToString() and StringToAddr()
// -----------------------------------------------------------------------------

TEST(AddrToStringTest, FormatsAddressWithHexPrefixAndFullWidth)
{
    EXPECT_EQ(AddrToString(0), "0x0000000000000000");
    EXPECT_EQ(AddrToString(static_cast<CORDB_ADDRESS>(0x1234)), "0x0000000000001234");
    EXPECT_EQ(AddrToString(static_cast<CORDB_ADDRESS>(0xDEADBEEFCAFEBABEULL)), "0xdeadbeefcafebabe");
    EXPECT_EQ(AddrToString(~static_cast<CORDB_ADDRESS>(0)), "0xffffffffffffffff");
}

TEST(StringToAddrTest, ParsesHexadecimalAddressesWithPrefix)
{
    CORDB_ADDRESS address = 0;

    ASSERT_EQ(StringToAddr("0x0", address), S_OK);
    EXPECT_EQ(address, static_cast<CORDB_ADDRESS>(0));

    ASSERT_EQ(StringToAddr("0x1234abcd", address), S_OK);
    EXPECT_EQ(address, static_cast<CORDB_ADDRESS>(0x1234abcdU));

    ASSERT_EQ(StringToAddr("0XDEADBEEF", address), S_OK);
    EXPECT_EQ(address, static_cast<CORDB_ADDRESS>(0xdeadbeefU));

    ASSERT_EQ(StringToAddr("0x000000000000002a", address), S_OK);
    EXPECT_EQ(address, static_cast<CORDB_ADDRESS>(0x2aU));

    ASSERT_EQ(StringToAddr("0xffffffffffffffff", address), S_OK);
    EXPECT_EQ(address, ~static_cast<CORDB_ADDRESS>(0));
}

TEST(StringToAddrTest, ParsesDecimalAddresses)
{
    CORDB_ADDRESS address = 0;

    ASSERT_EQ(StringToAddr("0", address), S_OK);
    EXPECT_EQ(address, static_cast<CORDB_ADDRESS>(0));

    ASSERT_EQ(StringToAddr("123456789", address), S_OK);
    EXPECT_EQ(address, static_cast<CORDB_ADDRESS>(123456789U));

    // A decimal value is not interpreted as octal, so the leading zero changes nothing.
    ASSERT_EQ(StringToAddr("010", address), S_OK);
    EXPECT_EQ(address, static_cast<CORDB_ADDRESS>(10U));

    ASSERT_EQ(StringToAddr("18446744073709551615", address), S_OK);
    EXPECT_EQ(address, ~static_cast<CORDB_ADDRESS>(0));
}

TEST(StringToAddrTest, RejectsInvalidAddressesAndLeavesOutputUntouched)
{
    constexpr CORDB_ADDRESS sentinelAddress = 0x1122334455667788ULL;
    constexpr std::array<std::string_view, 16> invalidInputs{
        "",
        "0x",
        "0X",
        "0x1g",
        "0x12z",
        "12x",
        "0x12 ",
        " 12",
        "0x 12",
        "-1",
        "+1",
        "0x-1",
        "0x+1",
        "foo",
        "0x10000000000000000",
        "18446744073709551616",
    };

    for (const std::string_view input : invalidInputs)
    {
        CORDB_ADDRESS address = sentinelAddress;
        EXPECT_EQ(StringToAddr(input, address), E_INVALIDARG) << "input: '" << input << '\'';
        EXPECT_EQ(address, sentinelAddress);
    }
}

TEST(StringToAddrTest, RoundTripsAddrToString)
{
    constexpr std::array<CORDB_ADDRESS, 4> addresses{
        0,
        static_cast<CORDB_ADDRESS>(0x1234),
        static_cast<CORDB_ADDRESS>(0xDEADBEEFCAFEBABEULL),
        ~static_cast<CORDB_ADDRESS>(0),
    };

    for (const CORDB_ADDRESS address : addresses)
    {
        CORDB_ADDRESS parsedAddress = 0;
        ASSERT_EQ(StringToAddr(AddrToString(address), parsedAddress), S_OK);
        EXPECT_EQ(parsedAddress, address);
    }
}

// -----------------------------------------------------------------------------
// ConvertDisplayToMetadataName()
// -----------------------------------------------------------------------------

TEST(ConvertDisplayToMetadataNameTest, KeepsPlainNameWithoutGenericArguments)
{
    std::string metadataName;

    const std::vector<std::string> args = ConvertDisplayToMetadataName("Ns.MyType", metadataName);
    EXPECT_EQ(metadataName, "Ns.MyType");
    EXPECT_TRUE(args.empty());
}

TEST(ConvertDisplayToMetadataNameTest, ParsesGenericArguments)
{
    std::string metadataName;

    const std::vector<std::string> singleArg = ConvertDisplayToMetadataName("Ns.List<int>", metadataName);
    EXPECT_EQ(metadataName, "Ns.List`1");
    const std::vector<std::string> expectedSingleArg{"int"};
    EXPECT_EQ(singleArg, expectedSingleArg);

    const std::vector<std::string> twoArgs = ConvertDisplayToMetadataName("Dictionary<int, string>", metadataName);
    EXPECT_EQ(metadataName, "Dictionary`2");
    const std::vector<std::string> expectedTwoArgs{"int", "string"};
    EXPECT_EQ(twoArgs, expectedTwoArgs);

    const std::vector<std::string> trimmedArgs = ConvertDisplayToMetadataName("Ns.Dict< int ,  string>", metadataName);
    EXPECT_EQ(metadataName, "Ns.Dict`2");
    EXPECT_EQ(trimmedArgs, expectedTwoArgs);
}

TEST(ConvertDisplayToMetadataNameTest, KeepsNestedGenericArgumentsAsSingleArguments)
{
    std::string metadataName;

    const std::vector<std::string> args = ConvertDisplayToMetadataName("List<Dictionary<int, string>>", metadataName);
    EXPECT_EQ(metadataName, "List`1");
    const std::vector<std::string> expected{"Dictionary<int, string>"};
    EXPECT_EQ(args, expected);
}

TEST(ConvertDisplayToMetadataNameTest, DoesNotSplitCommasInsideArrayRanks)
{
    std::string metadataName;

    const std::vector<std::string> args = ConvertDisplayToMetadataName("Dictionary<int[], int[,]>", metadataName);
    EXPECT_EQ(metadataName, "Dictionary`2");
    const std::vector<std::string> expected{"int[]", "int[,]"};
    EXPECT_EQ(args, expected);
}

TEST(ConvertDisplayToMetadataNameTest, ParsesEmptyGenericArgumentPlaceholders)
{
    std::string metadataName;

    const std::vector<std::string> args = ConvertDisplayToMetadataName("Dictionary<,>", metadataName);
    EXPECT_EQ(metadataName, "Dictionary`2");
    const std::vector<std::string> expectedTwoEmpty{"", ""};
    EXPECT_EQ(args, expectedTwoEmpty);

    const std::vector<std::string> singleEmptyArg = ConvertDisplayToMetadataName("List<>", metadataName);
    EXPECT_EQ(metadataName, "List`1");
    const std::vector<std::string> expectedOneEmpty{""};
    EXPECT_EQ(singleEmptyArg, expectedOneEmpty);

    const std::vector<std::string> arrayPlaceholders = ConvertDisplayToMetadataName("Dictionary<,>[]", metadataName);
    EXPECT_EQ(metadataName, "Dictionary`2[]");
    EXPECT_EQ(arrayPlaceholders, expectedTwoEmpty);
}

TEST(ConvertDisplayToMetadataNameTest, KeepsArraySuffixInMetadataName)
{
    std::string metadataName;
    const std::vector<std::string> expected{"int"};

    const std::vector<std::string> oneDimensional = ConvertDisplayToMetadataName("List<int>[]", metadataName);
    EXPECT_EQ(metadataName, "List`1[]");
    EXPECT_EQ(oneDimensional, expected);

    const std::vector<std::string> twoDimensional = ConvertDisplayToMetadataName("List<int>[,]", metadataName);
    EXPECT_EQ(metadataName, "List`1[,]");
    EXPECT_EQ(twoDimensional, expected);

    const std::vector<std::string> jagged = ConvertDisplayToMetadataName("List<int>[][]", metadataName);
    EXPECT_EQ(metadataName, "List`1[][]");
    EXPECT_EQ(jagged, expected);
}

TEST(ConvertDisplayToMetadataNameTest, FallsBackWhenClosingBracketIsMissing)
{
    std::string metadataName;

    std::vector<std::string> args = ConvertDisplayToMetadataName("List<int", metadataName);
    EXPECT_EQ(metadataName, "List`1");
    const std::vector<std::string> expectedArg{"int"};
    EXPECT_EQ(args, expectedArg);

    args = ConvertDisplayToMetadataName("List<", metadataName);
    EXPECT_EQ(metadataName, "List`1");
    const std::vector<std::string> expectedEmpty{""};
    EXPECT_EQ(args, expectedEmpty);
}

TEST(ConvertDisplayToMetadataNameTest, IgnoresClosingBracketBeforeOpeningBracket)
{
    std::string metadataName;

    // The '>' before the '<' is not the closing bracket of the generic argument list, so the generic argument is
    // still parsed and the stray character stays in the metadata name.
    const std::vector<std::string> args = ConvertDisplayToMetadataName("Foo>Bar<int", metadataName);
    EXPECT_EQ(metadataName, "Foo>Bar`1");
    const std::vector<std::string> expected{"int"};
    EXPECT_EQ(args, expected);
}

// -----------------------------------------------------------------------------
// ConvertMetadataToDisplayName()
// -----------------------------------------------------------------------------

TEST(ConvertMetadataToDisplayNameTest, ReturnsNameWithoutGenericsUnchanged)
{
    EXPECT_EQ(ConvertMetadataToDisplayName("Ns.MyType", nullptr), "Ns.MyType");
    EXPECT_EQ(ConvertMetadataToDisplayName("Ns.MyType[]", nullptr), "Ns.MyType[]");
}

TEST(ConvertMetadataToDisplayNameTest, FillsGenericArgumentsAndConsumesThem)
{
    std::vector<std::string> argStorage{"int", "string", "bool"};
    gsl::span<std::string> args(argStorage);

    EXPECT_EQ(ConvertMetadataToDisplayName("System.Collections.Generic.List`1", &args),
              "System.Collections.Generic.List<int>");
    ASSERT_EQ(args.size(), 2U);
    EXPECT_EQ(args.front(), "string");

    EXPECT_EQ(ConvertMetadataToDisplayName("Dictionary`2", &args), "Dictionary<string, bool>");
    EXPECT_TRUE(args.empty());
}

TEST(ConvertMetadataToDisplayNameTest, EmitsEmptyPlaceholdersWithoutArguments)
{
    EXPECT_EQ(ConvertMetadataToDisplayName("System.Collections.Generic.List`1", nullptr),
              "System.Collections.Generic.List<>");
    EXPECT_EQ(ConvertMetadataToDisplayName("Dictionary`2", nullptr), "Dictionary<,>");
    EXPECT_EQ(ConvertMetadataToDisplayName("Dictionary`2[]", nullptr), "Dictionary<,>[]");
}

TEST(ConvertMetadataToDisplayNameTest, ConvertsNestedTypesInTheArgumentOrder)
{
    std::vector<std::string> argStorage{"int", "string", "bool", "extra"};
    gsl::span<std::string> args(argStorage);

    EXPECT_EQ(ConvertMetadataToDisplayName("Ns.Outer`1+Inner`2", &args), "Ns.Outer<int>.Inner<string, bool>");
    ASSERT_EQ(args.size(), 1U);
    EXPECT_EQ(args.front(), "extra");
}

TEST(ConvertMetadataToDisplayNameTest, EmitsNestedEmptyPlaceholdersWithoutArguments)
{
    EXPECT_EQ(ConvertMetadataToDisplayName("Ns.Outer`1+Inner`2", nullptr), "Ns.Outer<>.Inner<,>");
}

TEST(ConvertMetadataToDisplayNameTest, KeepsNameUnchangedWhenArgumentsAreInsufficient)
{
    std::vector<std::string> argStorage{"int"};
    gsl::span<std::string> args(argStorage);

    EXPECT_EQ(ConvertMetadataToDisplayName("Dictionary`2", &args), "Dictionary`2");
    ASSERT_EQ(args.size(), 1U);
    EXPECT_EQ(args.front(), "int");
}

TEST(ConvertMetadataToDisplayNameTest, KeepsInvalidArityUnchanged)
{
    EXPECT_EQ(ConvertMetadataToDisplayName("Foo`", nullptr), "Foo`");
    EXPECT_EQ(ConvertMetadataToDisplayName("Foo`0", nullptr), "Foo`0");
    EXPECT_EQ(ConvertMetadataToDisplayName("Foo`x", nullptr), "Foo`x");
    EXPECT_EQ(ConvertMetadataToDisplayName("Foo`65536", nullptr), "Foo`65536");
    EXPECT_EQ(ConvertMetadataToDisplayName("Foo`2", nullptr), "Foo<,>");
}

TEST(ConvertMetadataToDisplayNameTest, PreservesArraySuffixAfterGenericArguments)
{
    std::vector<std::string> argStorage{"int"};
    gsl::span<std::string> args(argStorage);
    EXPECT_EQ(ConvertMetadataToDisplayName("System.Collections.Generic.List`1[]", &args),
              "System.Collections.Generic.List<int>[]");

    argStorage = {"int", "string"};
    args = gsl::span<std::string>(argStorage);
    EXPECT_EQ(ConvertMetadataToDisplayName("Ns.Outer`1+Inner`1[,]", &args), "Ns.Outer<int>.Inner<string>[,]");
}

// -----------------------------------------------------------------------------
// SplitFQDisplayTypeName()
// -----------------------------------------------------------------------------

TEST(SplitFQDisplayTypeNameTest, SplitsDotSeparatedComponentsAndSkipsWhitespace)
{
    std::vector<int> ranks;
    const std::vector<std::string> expected{"System", "Collections", "Generic", "Dictionary<int,string>"};
    EXPECT_EQ(SplitFQDisplayTypeName("System.Collections.Generic.Dictionary<int, string>"), expected);
    EXPECT_EQ(SplitFQDisplayTypeName(" System . Collections . Generic . Dictionary<int, string> ", &ranks), expected);
    EXPECT_TRUE(ranks.empty());
}

TEST(SplitFQDisplayTypeNameTest, RenamesSingleKeywordToSystemName)
{
    const std::vector<std::string> expectedInt32{"System.Int32"};
    EXPECT_EQ(SplitFQDisplayTypeName("int"), expectedInt32);
    const std::vector<std::string> expectedString{"System.String"};
    EXPECT_EQ(SplitFQDisplayTypeName("string"), expectedString);
    const std::vector<std::string> expectedDecimal{"System.Decimal"};
    EXPECT_EQ(SplitFQDisplayTypeName("decimal"), expectedDecimal);
    const std::vector<std::string> expectedIntPtr{"System.IntPtr"};
    EXPECT_EQ(SplitFQDisplayTypeName("nint"), expectedIntPtr);
    const std::vector<std::string> expectedCustom{"MyType"};
    EXPECT_EQ(SplitFQDisplayTypeName("MyType"), expectedCustom);
}

TEST(SplitFQDisplayTypeNameTest, KeepsComponentsWithTwoOrMoreIdentifiersWithoutRenaming)
{
    const std::vector<std::string> expected{"System", "Int32"};
    EXPECT_EQ(SplitFQDisplayTypeName("System.Int32"), expected);
    const std::vector<std::string> expectedNestedKeyword{"Ns", "int"};
    EXPECT_EQ(SplitFQDisplayTypeName("Ns.int"), expectedNestedKeyword);
}

TEST(SplitFQDisplayTypeNameTest, RecordsArrayRanks)
{
    std::vector<int> ranks;

    const std::vector<std::string> expectedInt32{"System.Int32"};
    EXPECT_EQ(SplitFQDisplayTypeName("int[,,]", &ranks), expectedInt32);
    const std::vector<int> expectedRanks3{3};
    EXPECT_EQ(ranks, expectedRanks3);

    ranks.clear();
    EXPECT_EQ(SplitFQDisplayTypeName("int[][]", &ranks), expectedInt32);
    const std::vector<int> expectedRanks1x2{1, 1};
    EXPECT_EQ(ranks, expectedRanks1x2);

    ranks.clear();
    EXPECT_EQ(SplitFQDisplayTypeName("int[,][,,]", &ranks), expectedInt32);
    const std::vector<int> expectedRanks2x3{2, 3};
    EXPECT_EQ(ranks, expectedRanks2x3);

    ranks.clear();
    const std::vector<std::string> expectedNullable{"System", "Nullable<int>"};
    EXPECT_EQ(SplitFQDisplayTypeName("System.Nullable<int>[]", &ranks), expectedNullable);
    const std::vector<int> expectedRank1{1};
    EXPECT_EQ(ranks, expectedRank1);

    ranks.clear();
    const std::vector<std::string> expectedGenericArgArray{"List<int[]>"};
    EXPECT_EQ(SplitFQDisplayTypeName("List<int[]>[]", &ranks), expectedGenericArgArray);
    EXPECT_EQ(ranks, expectedRank1);

    ranks.clear();
    const std::vector<std::string> expectedDottedGenericArg{"Ns", "Outer<Ns2.Inner>"};
    EXPECT_EQ(SplitFQDisplayTypeName("Ns.Outer<Ns2.Inner>[]", &ranks), expectedDottedGenericArg);
    EXPECT_EQ(ranks, expectedRank1);
}

TEST(SplitFQDisplayTypeNameTest, DropsArrayBracketsWithoutRanksCollector)
{
    const std::vector<std::string> expectedSystemArray{"System", "Int32"};
    EXPECT_EQ(SplitFQDisplayTypeName("System.Int32[]"), expectedSystemArray);

    const std::vector<std::string> expectedKeywordArray{"System.Int32"};
    EXPECT_EQ(SplitFQDisplayTypeName("int[,]"), expectedKeywordArray);

    const std::vector<std::string> expectedGenericArray{"System", "Nullable<int>"};
    EXPECT_EQ(SplitFQDisplayTypeName("System.Nullable<int>[]"), expectedGenericArray);

    const std::vector<std::string> expectedGenericArgArray{"List<int[]>"};
    EXPECT_EQ(SplitFQDisplayTypeName("List<int[]>[]"), expectedGenericArgArray);
}

TEST(SplitFQDisplayTypeNameTest, KeepsSingleEmptyIdentifierForEmptyName)
{
    const std::vector<std::string> expected{""};
    EXPECT_EQ(SplitFQDisplayTypeName(""), expected);
}

// -----------------------------------------------------------------------------
// ParseTotalGenericArity()
// -----------------------------------------------------------------------------

TEST(ParseTotalGenericArityTest, ReturnsZeroWithoutBacktick)
{
    EXPECT_EQ(ParseTotalGenericArity(""), 0U);
    EXPECT_EQ(ParseTotalGenericArity("Ns.MyType"), 0U);
    EXPECT_EQ(ParseTotalGenericArity("Ns.MyType[]"), 0U);
}

TEST(ParseTotalGenericArityTest, SumsAritiesOfNestedTypes)
{
    EXPECT_EQ(ParseTotalGenericArity("List`1"), 1U);
    EXPECT_EQ(ParseTotalGenericArity("Dictionary`2"), 2U);
    EXPECT_EQ(ParseTotalGenericArity("Ns.Outer`2+Inner`1"), 3U);
    EXPECT_EQ(ParseTotalGenericArity("Ns.Outer`2+Inner"), 2U);
    EXPECT_EQ(ParseTotalGenericArity("A`1+B`2+C`3"), 6U);
}

TEST(ParseTotalGenericArityTest, IgnoresArraySuffixes)
{
    EXPECT_EQ(ParseTotalGenericArity("List`1[]"), 1U);
    EXPECT_EQ(ParseTotalGenericArity("List`1[,]"), 1U);
    EXPECT_EQ(ParseTotalGenericArity("List`1[][]"), 1U);
    EXPECT_EQ(ParseTotalGenericArity("List`1[,,][]"), 1U);
    EXPECT_EQ(ParseTotalGenericArity("Ns.Outer`2+Inner`1[]"), 3U);
    EXPECT_EQ(ParseTotalGenericArity("List`1[abc]"), 1U);
    EXPECT_EQ(ParseTotalGenericArity("List`1]"), 0U);
}

TEST(ParseTotalGenericArityTest, IgnoresInvalidArities)
{
    EXPECT_EQ(ParseTotalGenericArity("MyClass`"), 0U);
    EXPECT_EQ(ParseTotalGenericArity("MyClass`x"), 0U);
    EXPECT_EQ(ParseTotalGenericArity("MyClass`2x"), 0U);
    EXPECT_EQ(ParseTotalGenericArity("MyClass`0"), 0U);
    EXPECT_EQ(ParseTotalGenericArity("Ns.Outer`+Inner`2"), 2U);
    EXPECT_EQ(ParseTotalGenericArity("Ns.Outer`1+Inner`"), 1U);
    EXPECT_EQ(ParseTotalGenericArity("MyClass`4294967296"), 0U);
    EXPECT_EQ(ParseTotalGenericArity("A`4294967295"), 4294967295U);
    EXPECT_EQ(ParseTotalGenericArity("A`4294967295+B`1"), 0U);
}

// -----------------------------------------------------------------------------
// IsSynthesizedLocalName()
// -----------------------------------------------------------------------------

TEST(IsSynthesizedLocalNameTest, DetectsCompilerGeneratedPrefixes)
{
    EXPECT_FALSE(IsSynthesizedLocalName(W("")));
    EXPECT_FALSE(IsSynthesizedLocalName(W("field")));
    EXPECT_FALSE(IsSynthesizedLocalName(W("CS$")));
    EXPECT_FALSE(IsSynthesizedLocalName(W("CS$x")));
    EXPECT_TRUE(IsSynthesizedLocalName(W("<")));
    EXPECT_TRUE(IsSynthesizedLocalName(W("<x>5__1")));
    EXPECT_TRUE(IsSynthesizedLocalName(W("CS$<")));
    EXPECT_TRUE(IsSynthesizedLocalName(W("CS$<>8__locals1")));
}

// -----------------------------------------------------------------------------
// TryParseSlotIndex()
// -----------------------------------------------------------------------------

TEST(TryParseSlotIndexTest, ParsesSlotIndexFromSlotSeparator)
{
    int32_t index = -1;

    ASSERT_EQ(TryParseSlotIndex(W("<x>5__1"), index), S_OK);
    EXPECT_EQ(index, 0);
    ASSERT_EQ(TryParseSlotIndex(W("<x>5__2"), index), S_OK);
    EXPECT_EQ(index, 1);
    ASSERT_EQ(TryParseSlotIndex(W("<>5__10"), index), S_OK);
    EXPECT_EQ(index, 9);
    ASSERT_EQ(TryParseSlotIndex(W("<x>5__01"), index), S_OK);
    EXPECT_EQ(index, 0);
    ASSERT_EQ(TryParseSlotIndex(W("<a__b>5__2"), index), S_OK);
    EXPECT_EQ(index, 1);
    ASSERT_EQ(TryParseSlotIndex(W("a___1"), index), S_OK);
    EXPECT_EQ(index, 0);
    ASSERT_EQ(TryParseSlotIndex(W("<x>5__0000000001"), index), S_OK);
    EXPECT_EQ(index, 0);
    ASSERT_EQ(TryParseSlotIndex(W("<x>5__2147483647"), index), S_OK);
    EXPECT_EQ(index, 2147483646);
}

TEST(TryParseSlotIndexTest, RejectsNamesWithoutValidSlotIndexAndLeavesOutputUntouched)
{
    constexpr int32_t sentinelIndex = -12345;
    const std::array<WSTRING, 12> invalidNames{
        W("field"),    W("<x>5_1"),   W("<x>5__"),    W("<x>5__0"),          W("<x>5__1x"),          W("<x>5__-1"),
        W("<x>5__+1"), W("<x>5__ 1"), W("<x>5__1_2"), W("<x>5__2147483648"), W("<x>5__00000000001"), W("__"),
    };

    for (const WSTRING &name : invalidNames)
    {
        int32_t index = sentinelIndex;
        EXPECT_EQ(TryParseSlotIndex(name, index), E_FAIL);
        EXPECT_EQ(index, sentinelIndex);
    }
}

// -----------------------------------------------------------------------------
// TryParseGeneratedName()
// -----------------------------------------------------------------------------

TEST(TryParseGeneratedNameTest, ExtractsNameBetweenBrackets)
{
    WSTRING generatedName;

    ASSERT_EQ(TryParseGeneratedName(W("<x>5__1"), generatedName), S_OK);
    EXPECT_EQ(generatedName, W("x"));

    ASSERT_EQ(TryParseGeneratedName(W("CS$<value>8__locals1"), generatedName), S_OK);
    EXPECT_EQ(generatedName, W("value"));

    ASSERT_EQ(TryParseGeneratedName(W("<>5__1"), generatedName), S_OK);
    EXPECT_TRUE(generatedName.empty());
}

TEST(TryParseGeneratedNameTest, RejectsMalformedNamesAndLeavesOutputUntouched)
{
    const std::array<WSTRING, 9> invalidNames{
        W(""), W("<>"), W("<a>"), W("abc"), W("<x"), W(">x<"), W("x<y"), W("abcdef"), W("<x5__1"),
    };

    for (const WSTRING &name : invalidNames)
    {
        WSTRING generatedName = W("unchanged");
        EXPECT_EQ(TryParseGeneratedName(name, generatedName), E_FAIL);
        EXPECT_EQ(generatedName, W("unchanged"));
    }
}

// -----------------------------------------------------------------------------
// GetLocalOrFieldNameKind()
// -----------------------------------------------------------------------------

TEST(GetLocalOrFieldNameKindTest, DetectsGeneratedNameKinds)
{
    EXPECT_EQ(GetLocalOrFieldNameKind(W("")), GeneratedNameKind::None);
    EXPECT_EQ(GetLocalOrFieldNameKind(W("field")), GeneratedNameKind::None);
    // Names of at most three characters are too short to be a generated name.
    EXPECT_EQ(GetLocalOrFieldNameKind(W("<>4")), GeneratedNameKind::None);
    EXPECT_EQ(GetLocalOrFieldNameKind(W("<>4__this")), GeneratedNameKind::ThisProxyField);
    EXPECT_EQ(GetLocalOrFieldNameKind(W("<x>5__1")), GeneratedNameKind::HoistedLocalField);
    EXPECT_EQ(GetLocalOrFieldNameKind(W("CS$<>8__locals1")), GeneratedNameKind::DisplayClassLocalOrField);
    EXPECT_EQ(GetLocalOrFieldNameKind(W("<x>P")), GeneratedNameKind::PrimaryConstructorParameterField);
    EXPECT_EQ(GetLocalOrFieldNameKind(W("<P>P__field")), GeneratedNameKind::PrimaryConstructorParameterField);
}

TEST(GetLocalOrFieldNameKindTest, PrefersTheEarlierGeneratedNameKind)
{
    EXPECT_EQ(GetLocalOrFieldNameKind(W("<x>4__this5__1")), GeneratedNameKind::ThisProxyField);
    EXPECT_EQ(GetLocalOrFieldNameKind(W("<x>5__1>8")), GeneratedNameKind::HoistedLocalField);
    EXPECT_EQ(GetLocalOrFieldNameKind(W("<x>8__1>P")), GeneratedNameKind::DisplayClassLocalOrField);
}

// -----------------------------------------------------------------------------
// GetGeneratedCodeKind()
// -----------------------------------------------------------------------------

TEST(GetGeneratedCodeKindTest, DetectsAsyncStateMachineMoveNext)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef stateMachineType = metadataImport.AddTypeDef(W("<Foo>d__1"));

    GeneratedCodeKind kind = GeneratedCodeKind::Normal;
    EXPECT_EQ(GetGeneratedCodeKind(&metadataImport, W("MoveNext"), stateMachineType, kind), S_OK);
    EXPECT_EQ(kind, GeneratedCodeKind::Async);
}

TEST(GetGeneratedCodeKindTest, DetectsLambdaMethodInDisplayClass)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef displayClassType = metadataImport.AddTypeDef(W("<>c__DisplayClass0_0"));

    GeneratedCodeKind kind = GeneratedCodeKind::Normal;
    EXPECT_EQ(GetGeneratedCodeKind(&metadataImport, W("<Foo>b__0_0"), displayClassType, kind), S_OK);
    EXPECT_EQ(kind, GeneratedCodeKind::Lambda);
}

TEST(GetGeneratedCodeKindTest, RequiresBothMethodAndTypeMarkers)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef stateMachineType = metadataImport.AddTypeDef(W("<Foo>d__1"));
    const mdTypeDef displayClassType = metadataImport.AddTypeDef(W("<>c__DisplayClass0_0"));
    const mdTypeDef normalType = metadataImport.AddTypeDef(W("Ns.C"));

    GeneratedCodeKind kind = GeneratedCodeKind::Lambda;
    EXPECT_EQ(GetGeneratedCodeKind(&metadataImport, W("SetStateMachine"), stateMachineType, kind), S_OK);
    EXPECT_EQ(kind, GeneratedCodeKind::Normal);

    kind = GeneratedCodeKind::Async;
    EXPECT_EQ(GetGeneratedCodeKind(&metadataImport, W("Run"), displayClassType, kind), S_OK);
    EXPECT_EQ(kind, GeneratedCodeKind::Normal);

    kind = GeneratedCodeKind::Async;
    EXPECT_EQ(GetGeneratedCodeKind(&metadataImport, W("<Foo>b__0"), normalType, kind), S_OK);
    EXPECT_EQ(kind, GeneratedCodeKind::Normal);

    kind = GeneratedCodeKind::Async;
    EXPECT_EQ(GetGeneratedCodeKind(&metadataImport, W("MoveNext"), normalType, kind), S_OK);
    EXPECT_EQ(kind, GeneratedCodeKind::Normal);
}

TEST(GetGeneratedCodeKindTest, PropagatesTypeNameReadFailureAndLeavesOutputUntouched)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef unknownType = TokenFromRid(99, mdtTypeDef);

    GeneratedCodeKind kind = GeneratedCodeKind::Lambda;
    EXPECT_EQ(GetGeneratedCodeKind(&metadataImport, W("MoveNext"), unknownType, kind), E_INVALIDARG);
    EXPECT_EQ(kind, GeneratedCodeKind::Lambda);
}

// -----------------------------------------------------------------------------
// GetGenericParamNames()
// -----------------------------------------------------------------------------

TEST(GetGenericParamNamesTest, ReturnsEmptyForTokenWithoutGenericParameters)
{
    FakeMetaDataImport2 metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));

    EXPECT_TRUE(GetGenericParamNames(&metadataImport, typeDef).empty());
    EXPECT_TRUE(GetGenericParamNames(&metadataImport, TokenFromRid(9, mdtTypeRef)).empty());
}

TEST(GetGenericParamNamesTest, ReturnsTypeGenericParameterNames)
{
    FakeMetaDataImport2 metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Dict`2"));
    metadataImport.AddGenericParam(typeDef, W("TKey"));
    metadataImport.AddGenericParam(typeDef, W("TValue"));

    const std::vector<std::string> expected{"TKey", "TValue"};
    EXPECT_EQ(GetGenericParamNames(&metadataImport, typeDef), expected);
}

TEST(GetGenericParamNamesTest, ReturnsMethodGenericParameterNames)
{
    FakeMetaDataImport2 metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Util"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Convert"));
    metadataImport.AddGenericParam(typeDef, W("T"));
    metadataImport.AddGenericParam(methodDef, W("TInput"));
    metadataImport.AddGenericParam(methodDef, W("TOutput"));

    const std::vector<std::string> expected{"TInput", "TOutput"};
    EXPECT_EQ(GetGenericParamNames(&metadataImport, methodDef), expected);
}

TEST(GetGenericParamNamesTest, ReturnsLongGenericParameterName)
{
    FakeMetaDataImport2 metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    // The name is longer than the stack buffer of MetadataName::ReadName(), so the name is read into a heap buffer.
    constexpr size_t longNameLength = 200;
    WSTRING longName = W("T");
    longName.append(longNameLength, W('x'));
    metadataImport.AddGenericParam(typeDef, longName);

    const std::vector<std::string> names = GetGenericParamNames(&metadataImport, typeDef);
    ASSERT_EQ(names.size(), 1U);
    const std::string expectedName = "T" + std::string(longNameLength, 'x');
    EXPECT_EQ(names.front(), expectedName);
}

TEST(GetGenericParamNamesTest, ReturnsEmptyWhenGenericParametersCannotBeRead)
{
    FakeMetaDataImport2 metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    metadataImport.AddGenericParam(typeDef, W("T"));

    // A generic parameter whose name cannot be read contributes no name to the result.
    metadataImport.getGenericParamPropsResult = E_FAIL;
    EXPECT_TRUE(GetGenericParamNames(&metadataImport, typeDef).empty());

    // A generic parameter enumeration that fails yields no names either.
    metadataImport.getGenericParamPropsResult = S_OK;
    metadataImport.enumGenericParamsResult = E_FAIL;
    EXPECT_TRUE(GetGenericParamNames(&metadataImport, typeDef).empty());
}

// -----------------------------------------------------------------------------
// GetFQMDTypeNameByToken()
// -----------------------------------------------------------------------------

TEST(GetFQMDTypeNameByTokenTest, ResolvesTypeDefToken)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.MyType"));

    std::string metadataName;
    EXPECT_EQ(GetFQMDTypeNameByToken(typeDef, &metadataImport, metadataName), S_OK);
    EXPECT_EQ(metadataName, "Ns.MyType");
}

TEST(GetFQMDTypeNameByTokenTest, ResolvesNestedTypeDefToken)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef outerType = metadataImport.AddTypeDef(W("Ns.Outer`1"));
    const mdTypeDef middleType = metadataImport.AddNestedTypeDef(W("Middle"), outerType);
    const mdTypeDef innerType = metadataImport.AddNestedTypeDef(W("Inner`2"), middleType);

    std::string metadataName;
    EXPECT_EQ(GetFQMDTypeNameByToken(innerType, &metadataImport, metadataName), S_OK);
    EXPECT_EQ(metadataName, "Ns.Outer`1+Middle+Inner`2");
}

TEST(GetFQMDTypeNameByTokenTest, ResolvesTypeRefToken)
{
    FakeMetaDataImport metadataImport;
    const mdTypeRef typeRef = metadataImport.AddTypeRef(W("System.String"));

    std::string metadataName;
    EXPECT_EQ(GetFQMDTypeNameByToken(typeRef, &metadataImport, metadataName), S_OK);
    EXPECT_EQ(metadataName, "System.String");
}

TEST(GetFQMDTypeNameByTokenTest, ResolvesTypeSpecToken)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));
    const mdTypeRef fooType = metadataImport.AddTypeRef(W("Ns.Foo"));

    // A generic instantiation of List`1: GENERICINST CLASS List`1 1 I4.
    std::vector<uint8_t> genericInstSig;
    genericInstSig.push_back(static_cast<uint8_t>(ELEMENT_TYPE_GENERICINST));
    genericInstSig.push_back(static_cast<uint8_t>(ELEMENT_TYPE_CLASS));
    AppendTypeToken(genericInstSig, listType, typeDefTokenTag);
    AppendCompressedUint(genericInstSig, 1);
    genericInstSig.push_back(static_cast<uint8_t>(ELEMENT_TYPE_I4));
    const mdTypeSpec genericInstSpec = metadataImport.AddTypeSpec(genericInstSig);

    std::string metadataName;
    EXPECT_EQ(GetFQMDTypeNameByToken(genericInstSpec, &metadataImport, metadataName), S_OK);
    EXPECT_EQ(metadataName, "Ns.List`1");

    // An array of the type reference: SZARRAY CLASS Foo.
    std::vector<uint8_t> arraySig;
    arraySig.push_back(static_cast<uint8_t>(ELEMENT_TYPE_SZARRAY));
    arraySig.push_back(static_cast<uint8_t>(ELEMENT_TYPE_CLASS));
    AppendTypeToken(arraySig, fooType, typeRefTokenTag);
    const mdTypeSpec arraySpec = metadataImport.AddTypeSpec(arraySig);

    EXPECT_EQ(GetFQMDTypeNameByToken(arraySpec, &metadataImport, metadataName), S_OK);
    EXPECT_EQ(metadataName, "Ns.Foo[]");

    // A two-dimensional array of a built-in type: ARRAY I4 rank=2 sizes=0 lower bounds=0.
    std::vector<uint8_t> twoDimensionalSig;
    twoDimensionalSig.push_back(static_cast<uint8_t>(ELEMENT_TYPE_ARRAY));
    twoDimensionalSig.push_back(static_cast<uint8_t>(ELEMENT_TYPE_I4));
    AppendCompressedUint(twoDimensionalSig, 2);
    AppendCompressedUint(twoDimensionalSig, 0);
    AppendCompressedUint(twoDimensionalSig, 0);
    const mdTypeSpec twoDimensionalSpec = metadataImport.AddTypeSpec(twoDimensionalSig);

    EXPECT_EQ(GetFQMDTypeNameByToken(twoDimensionalSpec, &metadataImport, metadataName), S_OK);
    EXPECT_EQ(metadataName, "int[,]");
}

TEST(GetFQMDTypeNameByTokenTest, RejectsUnsupportedTokenTypeAndClearsOutput)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Method"));

    std::string metadataName = "unchanged";
    EXPECT_EQ(GetFQMDTypeNameByToken(methodDef, &metadataImport, metadataName), CORDBG_E_UNSUPPORTED);
    EXPECT_TRUE(metadataName.empty());
}

TEST(GetFQMDTypeNameByTokenTest, PropagatesTypeNameReadFailuresAndClearsOutput)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdTypeRef typeRef = metadataImport.AddTypeRef(W("Ns.Other"));

    std::string metadataName = "unchanged";
    metadataImport.getTypeDefPropsResult = E_FAIL;
    EXPECT_EQ(GetFQMDTypeNameByToken(typeDef, &metadataImport, metadataName), E_FAIL);
    EXPECT_TRUE(metadataName.empty());
    metadataImport.getTypeDefPropsResult = S_OK;

    metadataName = "unchanged";
    metadataImport.getTypeRefPropsResult = E_FAIL;
    EXPECT_EQ(GetFQMDTypeNameByToken(typeRef, &metadataImport, metadataName), E_FAIL);
    EXPECT_TRUE(metadataName.empty());
    metadataImport.getTypeRefPropsResult = S_OK;

    metadataName = "unchanged";
    EXPECT_EQ(GetFQMDTypeNameByToken(TokenFromRid(99, mdtTypeDef), &metadataImport, metadataName), E_INVALIDARG);
    EXPECT_TRUE(metadataName.empty());
}

TEST(GetFQMDTypeNameByTokenTest, PropagatesNestedClassFailure)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef outerType = metadataImport.AddTypeDef(W("Ns.Outer"));
    const mdTypeDef innerType = metadataImport.AddNestedTypeDef(W("Inner"), outerType);
    metadataImport.getNestedClassPropsResult = E_FAIL;

    std::string metadataName;
    EXPECT_EQ(GetFQMDTypeNameByToken(innerType, &metadataImport, metadataName), E_FAIL);
}

TEST(GetFQMDTypeNameByTokenTest, PropagatesTypeSpecFailuresAndClearsOutput)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));

    // A generic instantiation without the generic argument: the signature ends before the argument type.
    std::vector<uint8_t> signature;
    signature.push_back(static_cast<uint8_t>(ELEMENT_TYPE_GENERICINST));
    signature.push_back(static_cast<uint8_t>(ELEMENT_TYPE_CLASS));
    AppendTypeToken(signature, listType, typeDefTokenTag);
    AppendCompressedUint(signature, 1);
    const mdTypeSpec truncatedSpec = metadataImport.AddTypeSpec(signature);

    std::string metadataName = "unchanged";
    EXPECT_EQ(GetFQMDTypeNameByToken(truncatedSpec, &metadataImport, metadataName), META_E_BAD_SIGNATURE);
    EXPECT_TRUE(metadataName.empty());

    metadataName = "unchanged";
    metadataImport.getTypeSpecFromTokenResult = E_FAIL;
    EXPECT_EQ(GetFQMDTypeNameByToken(truncatedSpec, &metadataImport, metadataName), E_FAIL);
    EXPECT_TRUE(metadataName.empty());
    metadataImport.getTypeSpecFromTokenResult = S_OK;

    metadataName = "unchanged";
    EXPECT_EQ(GetFQMDTypeNameByToken(TokenFromRid(77, mdtTypeSpec), &metadataImport, metadataName), E_INVALIDARG);
    EXPECT_TRUE(metadataName.empty());
}

// -----------------------------------------------------------------------------
// GetFQDisplayNameForTypeDef()
// -----------------------------------------------------------------------------

TEST(GetFQDisplayNameForTypeDefTest, ReturnsFlatTypeName)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.MyType"));

    std::string displayName = "unchanged";
    EXPECT_EQ(GetFQDisplayNameForTypeDef(typeDef, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "Ns.MyType");
}

TEST(GetFQDisplayNameForTypeDefTest, FillsGenericArgumentsAndConsumesThem)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.List`1"));

    std::vector<std::string> argStorage{"int", "extra"};
    gsl::span<std::string> args(argStorage);
    std::string displayName;
    EXPECT_EQ(GetFQDisplayNameForTypeDef(typeDef, &metadataImport, displayName, &args), S_OK);
    EXPECT_EQ(displayName, "Ns.List<int>");
    ASSERT_EQ(args.size(), 1U);
    EXPECT_EQ(args.front(), "extra");

    EXPECT_EQ(GetFQDisplayNameForTypeDef(typeDef, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "Ns.List<>");
}

TEST(GetFQDisplayNameForTypeDefTest, JoinsNestedTypesWithDotsInArgumentOrder)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef outerType = metadataImport.AddTypeDef(W("Ns.Outer`1"));
    const mdTypeDef innerType = metadataImport.AddNestedTypeDef(W("Inner`2"), outerType);

    std::vector<std::string> argStorage{"int", "string", "bool", "extra"};
    gsl::span<std::string> args(argStorage);
    std::string displayName;
    EXPECT_EQ(GetFQDisplayNameForTypeDef(innerType, &metadataImport, displayName, &args), S_OK);
    EXPECT_EQ(displayName, "Ns.Outer<int>.Inner<string, bool>");
    ASSERT_EQ(args.size(), 1U);
    EXPECT_EQ(args.front(), "extra");

    EXPECT_EQ(GetFQDisplayNameForTypeDef(innerType, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "Ns.Outer<>.Inner<,>");

    std::vector<std::string> shortArgStorage{"int"};
    gsl::span<std::string> shortArgs(shortArgStorage);
    EXPECT_EQ(GetFQDisplayNameForTypeDef(innerType, &metadataImport, displayName, &shortArgs), S_OK);
    EXPECT_EQ(displayName, "Ns.Outer<int>.Inner`2");
}

TEST(GetFQDisplayNameForTypeDefTest, PropagatesMetadataFailuresAndLeavesOutputUntouched)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef outerType = metadataImport.AddTypeDef(W("Ns.Outer"));
    const mdTypeDef innerType = metadataImport.AddNestedTypeDef(W("Inner"), outerType);

    std::string displayName = "unchanged";
    EXPECT_EQ(GetFQDisplayNameForTypeDef(TokenFromRid(99, mdtTypeDef), &metadataImport, displayName, nullptr),
              E_INVALIDARG);
    EXPECT_EQ(displayName, "unchanged");

    metadataImport.getNestedClassPropsResult = E_FAIL;
    EXPECT_EQ(GetFQDisplayNameForTypeDef(innerType, &metadataImport, displayName, nullptr), E_FAIL);
    EXPECT_EQ(displayName, "unchanged");
    metadataImport.getNestedClassPropsResult = S_OK;

    metadataImport.getTypeDefPropsResult = E_FAIL;
    EXPECT_EQ(GetFQDisplayNameForTypeDef(outerType, &metadataImport, displayName, nullptr), E_FAIL);
    EXPECT_EQ(displayName, "unchanged");
}

// -----------------------------------------------------------------------------
// GetFQDisplayNameForToken()
// -----------------------------------------------------------------------------

TEST(GetFQDisplayNameForTokenTest, RenamesBuiltInTypeDefToCSharpKeyword)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef intType = metadataImport.AddTypeDef(W("System.Int32"));
    const mdTypeDef booleanType = metadataImport.AddTypeDef(W("System.Boolean"));

    std::string displayName;
    EXPECT_EQ(GetFQDisplayNameForToken(intType, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "int");
    EXPECT_EQ(GetFQDisplayNameForToken(booleanType, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "bool");
}

TEST(GetFQDisplayNameForTokenTest, FillsTypeDefGenericArguments)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.List`1"));

    std::vector<std::string> argStorage{"int", "extra"};
    gsl::span<std::string> args(argStorage);
    std::string displayName;
    EXPECT_EQ(GetFQDisplayNameForToken(typeDef, &metadataImport, displayName, &args), S_OK);
    EXPECT_EQ(displayName, "Ns.List<int>");
    ASSERT_EQ(args.size(), 1U);
    EXPECT_EQ(args.front(), "extra");

    EXPECT_EQ(GetFQDisplayNameForToken(typeDef, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "Ns.List<>");
}

TEST(GetFQDisplayNameForTokenTest, RenamesBuiltInTypeRefToCSharpKeyword)
{
    FakeMetaDataImport metadataImport;
    const mdTypeRef stringType = metadataImport.AddTypeRef(W("System.String"));
    const mdTypeRef voidType = metadataImport.AddTypeRef(W("System.Void"));
    const mdTypeRef intPtrType = metadataImport.AddTypeRef(W("System.IntPtr"));

    std::string displayName;
    EXPECT_EQ(GetFQDisplayNameForToken(stringType, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "string");
    EXPECT_EQ(GetFQDisplayNameForToken(voidType, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "void");
    EXPECT_EQ(GetFQDisplayNameForToken(intPtrType, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "nint");
}

TEST(GetFQDisplayNameForTokenTest, ConvertsGenericTypeRefs)
{
    FakeMetaDataImport metadataImport;
    const mdTypeRef dictType = metadataImport.AddTypeRef(W("Ns.Dict`2"));
    const mdTypeRef nestedType = metadataImport.AddTypeRef(W("Ns.Outer`1+Inner`1"));

    std::vector<std::string> argStorage{"int", "string"};
    gsl::span<std::string> args(argStorage);
    std::string displayName;
    EXPECT_EQ(GetFQDisplayNameForToken(dictType, &metadataImport, displayName, &args), S_OK);
    EXPECT_EQ(displayName, "Ns.Dict<int, string>");

    EXPECT_EQ(GetFQDisplayNameForToken(dictType, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "Ns.Dict<,>");

    argStorage = {"int", "string"};
    args = gsl::span<std::string>(argStorage);
    EXPECT_EQ(GetFQDisplayNameForToken(nestedType, &metadataImport, displayName, &args), S_OK);
    EXPECT_EQ(displayName, "Ns.Outer<int>.Inner<string>");
}

TEST(GetFQDisplayNameForTokenTest, ResolvesTypeSpecToken)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));
    const mdTypeRef fooType = metadataImport.AddTypeRef(W("Ns.Foo"));

    std::vector<uint8_t> genericInstSig;
    genericInstSig.push_back(static_cast<uint8_t>(ELEMENT_TYPE_GENERICINST));
    genericInstSig.push_back(static_cast<uint8_t>(ELEMENT_TYPE_CLASS));
    AppendTypeToken(genericInstSig, listType, typeDefTokenTag);
    AppendCompressedUint(genericInstSig, 1);
    genericInstSig.push_back(static_cast<uint8_t>(ELEMENT_TYPE_I4));
    const mdTypeSpec genericInstSpec = metadataImport.AddTypeSpec(genericInstSig);

    std::string displayName;
    EXPECT_EQ(GetFQDisplayNameForToken(genericInstSpec, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "Ns.List<>");

    std::vector<std::string> argStorage{"int"};
    gsl::span<std::string> args(argStorage);
    EXPECT_EQ(GetFQDisplayNameForToken(genericInstSpec, &metadataImport, displayName, &args), S_OK);
    EXPECT_EQ(displayName, "Ns.List<int>");

    std::vector<uint8_t> arraySig;
    arraySig.push_back(static_cast<uint8_t>(ELEMENT_TYPE_SZARRAY));
    arraySig.push_back(static_cast<uint8_t>(ELEMENT_TYPE_CLASS));
    AppendTypeToken(arraySig, fooType, typeRefTokenTag);
    const mdTypeSpec arraySpec = metadataImport.AddTypeSpec(arraySig);

    EXPECT_EQ(GetFQDisplayNameForToken(arraySpec, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "Ns.Foo[]");
}

TEST(GetFQDisplayNameForTokenTest, BuildsFieldDisplayName)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef outerType = metadataImport.AddTypeDef(W("Ns.Outer"));
    const mdTypeDef innerType = metadataImport.AddNestedTypeDef(W("Inner"), outerType);
    const mdFieldDef fieldDef = metadataImport.AddFieldDef(innerType, W("Field"));

    std::string displayName;
    EXPECT_EQ(GetFQDisplayNameForToken(fieldDef, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "Ns.Outer.Inner.Field");
}

TEST(GetFQDisplayNameForTokenTest, BuildsFieldNameWithoutDeclaringType)
{
    FakeMetaDataImport metadataImport;
    const mdFieldDef fieldDef = metadataImport.AddFieldDef(mdTypeDefNil, W("Field"));

    std::string displayName = "unchanged";
    EXPECT_EQ(GetFQDisplayNameForToken(fieldDef, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "Field");
}

TEST(GetFQDisplayNameForTokenTest, BuildsMethodDisplayName)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.MyType"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Run"));
    const mdMethodDef constructorDef = metadataImport.AddMethodDef(typeDef, W(".ctor"));

    std::string displayName;
    EXPECT_EQ(GetFQDisplayNameForToken(methodDef, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "Ns.MyType.Run");
    EXPECT_EQ(GetFQDisplayNameForToken(constructorDef, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "Ns.MyType..ctor");
}

TEST(GetFQDisplayNameForTokenTest, BuildsMemberRefDisplayNames)
{
    FakeMetaDataImport metadataImport;
    const mdTypeRef attributeType = metadataImport.AddTypeRef(W("System.Diagnostics.DebuggerDisplayAttribute"));
    const mdMemberRef attributeCtor = metadataImport.AddMemberRef(attributeType, W(".ctor"));
    const mdTypeDef customType = metadataImport.AddTypeDef(W("Ns.Attr"));
    const mdMemberRef customCtor = metadataImport.AddMemberRef(customType, W(".ctor"));
    const mdTypeRef genericType = metadataImport.AddTypeRef(W("Ns.Gen`1"));
    const mdMemberRef genericMethod = metadataImport.AddMemberRef(genericType, W("M"));

    std::string displayName;
    EXPECT_EQ(GetFQDisplayNameForToken(attributeCtor, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "System.Diagnostics.DebuggerDisplayAttribute..ctor");
    EXPECT_EQ(GetFQDisplayNameForToken(customCtor, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "Ns.Attr..ctor");

    std::vector<std::string> argStorage{"int"};
    gsl::span<std::string> args(argStorage);
    EXPECT_EQ(GetFQDisplayNameForToken(genericMethod, &metadataImport, displayName, &args), S_OK);
    EXPECT_EQ(displayName, "Ns.Gen<int>.M");

    EXPECT_EQ(GetFQDisplayNameForToken(genericMethod, &metadataImport, displayName, nullptr), S_OK);
    EXPECT_EQ(displayName, "Ns.Gen<>.M");
}

TEST(GetFQDisplayNameForTokenTest, RejectsUnsupportedTokenTypesAndClearsOutput)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("M"));
    const mdMemberRef unsupportedMemberRef = metadataImport.AddMemberRef(methodDef, W("X"));

    std::string displayName = "unchanged";
    EXPECT_EQ(GetFQDisplayNameForToken(TokenFromRid(1, mdtParamDef), &metadataImport, displayName, nullptr),
              CORDBG_E_UNSUPPORTED);
    EXPECT_TRUE(displayName.empty());

    displayName = "unchanged";
    EXPECT_EQ(GetFQDisplayNameForToken(unsupportedMemberRef, &metadataImport, displayName, nullptr),
              CORDBG_E_UNSUPPORTED);
    EXPECT_TRUE(displayName.empty());
}

TEST(GetFQDisplayNameForTokenTest, PropagatesMetadataFailuresAndClearsOutput)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdTypeRef typeRef = metadataImport.AddTypeRef(W("Ns.Other"));
    const mdFieldDef fieldDef = metadataImport.AddFieldDef(typeDef, W("Field"));

    std::string displayName = "unchanged";
    metadataImport.getTypeDefPropsResult = E_FAIL;
    EXPECT_EQ(GetFQDisplayNameForToken(typeDef, &metadataImport, displayName, nullptr), E_FAIL);
    EXPECT_TRUE(displayName.empty());
    metadataImport.getTypeDefPropsResult = S_OK;

    displayName = "unchanged";
    metadataImport.getTypeRefPropsResult = E_FAIL;
    EXPECT_EQ(GetFQDisplayNameForToken(typeRef, &metadataImport, displayName, nullptr), E_FAIL);
    EXPECT_TRUE(displayName.empty());
    metadataImport.getTypeRefPropsResult = S_OK;

    displayName = "unchanged";
    metadataImport.getMemberPropsResult = E_FAIL;
    EXPECT_EQ(GetFQDisplayNameForToken(fieldDef, &metadataImport, displayName, nullptr), E_FAIL);
    EXPECT_TRUE(displayName.empty());
    metadataImport.getMemberPropsResult = S_OK;

    displayName = "unchanged";
    EXPECT_EQ(GetFQDisplayNameForToken(TokenFromRid(99, mdtFieldDef), &metadataImport, displayName, nullptr),
              E_INVALIDARG);
    EXPECT_TRUE(displayName.empty());
}

// -----------------------------------------------------------------------------
// GetDisplayTypeAndMethodName() for a module
// -----------------------------------------------------------------------------

TEST(GetDisplayTypeAndMethodNameModuleTest, BuildsPlainTypeAndMethodName)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.MyType"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Run"));

    std::string displayTypeName = "unchanged";
    std::string displayMethodName = "unchanged";
    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.MyType");
    EXPECT_EQ(displayMethodName, "Run");
}

TEST(GetDisplayTypeAndMethodNameModuleTest, UsesGenericParameterNames)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));
    metadataImport.AddGenericParam(listType, W("T"));
    const mdMethodDef addMethod = metadataImport.AddMethodDef(listType, W("Add"));

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, addMethod, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.List<T>");
    EXPECT_EQ(displayMethodName, "Add");
}

TEST(GetDisplayTypeAndMethodNameModuleTest, BuildsGenericMethodName)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef utilType = metadataImport.AddTypeDef(W("Ns.Util"));
    const mdMethodDef convertMethod = metadataImport.AddMethodDef(utilType, W("Convert"));
    metadataImport.AddGenericParam(convertMethod, W("T"));
    const mdMethodDef pairMethod = metadataImport.AddMethodDef(utilType, W("Pair"));
    metadataImport.AddGenericParam(pairMethod, W("TKey"));
    metadataImport.AddGenericParam(pairMethod, W("TValue"));

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, convertMethod, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.Util");
    EXPECT_EQ(displayMethodName, "Convert<T>");

    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, pairMethod, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.Util");
    EXPECT_EQ(displayMethodName, "Pair<TKey, TValue>");
}

TEST(GetDisplayTypeAndMethodNameModuleTest, BuildsGenericMethodOfGenericTypeName)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));
    metadataImport.AddGenericParam(listType, W("T"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(listType, W("Foo"));
    metadataImport.AddGenericParam(methodDef, W("U"));

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.List<T>");
    EXPECT_EQ(displayMethodName, "Foo<U>");
}

TEST(GetDisplayTypeAndMethodNameModuleTest, BuildsNestedGenericTypeNameFromWholeTypeChain)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef outerType = metadataImport.AddTypeDef(W("Ns.Outer`1"));
    const mdTypeDef innerType = metadataImport.AddNestedTypeDef(W("Inner`1"), outerType);
    metadataImport.AddGenericParam(outerType, W("TOuter"));
    metadataImport.AddGenericParam(innerType, W("TInner"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(innerType, W("M"));

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.Outer<TOuter>.Inner<TInner>");
    EXPECT_EQ(displayMethodName, "M");
}

TEST(GetDisplayTypeAndMethodNameModuleTest, BuildsNestedNonGenericTypeInGenericOuterTypeName)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef outerType = metadataImport.AddTypeDef(W("Ns.Outer`1"));
    const mdTypeDef innerType = metadataImport.AddNestedTypeDef(W("Inner"), outerType);
    metadataImport.AddGenericParam(outerType, W("T"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(innerType, W("M"));

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.Outer<T>.Inner");
    EXPECT_EQ(displayMethodName, "M");
}

TEST(GetDisplayTypeAndMethodNameModuleTest, UsesTypeNameForConstructors)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.GenericType`1"));
    metadataImport.AddGenericParam(typeDef, W("T"));
    const mdMethodDef instanceCtor = metadataImport.AddMethodDef(typeDef, W(".ctor"));
    const mdMethodDef staticCtor = metadataImport.AddMethodDef(typeDef, W(".cctor"));

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, instanceCtor, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.GenericType<T>");
    EXPECT_EQ(displayMethodName, "GenericType");

    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, staticCtor, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.GenericType<T>");
    EXPECT_EQ(displayMethodName, "GenericType");
}

TEST(GetDisplayTypeAndMethodNameModuleTest, UsesSimpleTypeNameForNestedConstructor)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef outerType = metadataImport.AddTypeDef(W("Ns.Outer`1"));
    const mdTypeDef innerType = metadataImport.AddNestedTypeDef(W("Inner`2"), outerType);
    metadataImport.AddGenericParam(outerType, W("TOuter"));
    metadataImport.AddGenericParam(innerType, W("TInner1"));
    metadataImport.AddGenericParam(innerType, W("TInner2"));
    const mdMethodDef ctor = metadataImport.AddMethodDef(innerType, W(".ctor"));

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, ctor, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.Outer<TOuter>.Inner<TInner1, TInner2>");
    EXPECT_EQ(displayMethodName, "Inner");
}

TEST(GetDisplayTypeAndMethodNameModuleTest, KeepsMetadataConstructorNameWhenTypeNameIsUnusable)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef emptyNameType = metadataImport.AddTypeDef(W(""));
    const mdMethodDef ctor = metadataImport.AddMethodDef(emptyNameType, W(".ctor"));

    std::string displayTypeName = "unchanged";
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, ctor, displayTypeName, displayMethodName), S_OK);
    EXPECT_TRUE(displayTypeName.empty());
    EXPECT_EQ(displayMethodName, ".ctor");
}

TEST(GetDisplayTypeAndMethodNameModuleTest, PropagatesModuleAndMetadataFailures)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("M"));

    std::string displayTypeName = "unchanged";
    std::string displayMethodName = "unchanged";
    module.metaDataInterfaceResult = E_FAIL;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, methodDef, displayTypeName, displayMethodName), E_FAIL);
    EXPECT_EQ(displayTypeName, "unchanged");
    EXPECT_EQ(displayMethodName, "unchanged");
    module.metaDataInterfaceResult = S_OK;

    module.pMetaDataImport = nullptr;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, methodDef, displayTypeName, displayMethodName), E_NOINTERFACE);
    module.pMetaDataImport = &metadataImport;

    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, TokenFromRid(9, mdtMethodDef), displayTypeName, displayMethodName),
              E_INVALIDARG);
}

TEST(GetDisplayTypeAndMethodNameModuleTest, RequiresMetaDataImport2Interface)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("M"));

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, methodDef, displayTypeName, displayMethodName), E_NOINTERFACE);
}

TEST(GetDisplayTypeAndMethodNameModuleTest, KeepsMethodNameWhenTypeDisplayNameFails)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef unknownType = TokenFromRid(99, mdtTypeDef);
    const mdMethodDef methodDef = metadataImport.AddMethodDef(unknownType, W("M"));

    std::string displayTypeName = "unchanged";
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_TRUE(displayTypeName.empty());
    EXPECT_EQ(displayMethodName, "M");
}

TEST(GetDisplayTypeAndMethodNameModuleTest, HandlesMethodWithoutDeclaringType)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdMethodDef methodDef = metadataImport.AddMethodDef(mdTypeDefNil, W("M"));

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_TRUE(displayTypeName.empty());
    EXPECT_EQ(displayMethodName, "M");
}

TEST(GetDisplayTypeAndMethodNameModuleTest, FallsBackWhenGenericParameterNamesCannotBeRead)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));
    metadataImport.AddGenericParam(listType, W("T"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(listType, W("Run"));
    metadataImport.AddGenericParam(methodDef, W("U"));
    metadataImport.getGenericParamPropsResult = E_FAIL;

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&module, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.List`1");
    EXPECT_EQ(displayMethodName, "Run");
}

// -----------------------------------------------------------------------------
// GetDisplayTypeAndMethodName() for a stack frame
// -----------------------------------------------------------------------------

TEST(GetDisplayTypeAndMethodNameFrameTest, BuildsPlainTypeAndMethodNameWithoutFetchingGenericArgs)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.MyType"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Run"));

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.MyType");
    EXPECT_EQ(displayMethodName, "Run");
    EXPECT_EQ(frame.ilFrame2.enumerateTypeParametersCalls, 0U);
}

TEST(GetDisplayTypeAndMethodNameFrameTest, UsesFrameArgumentsForGenericType)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    const mdTypeDef dictType = metadataImport.AddTypeDef(W("Ns.Dict`2"));
    metadataImport.AddGenericParam(dictType, W("TKey"));
    metadataImport.AddGenericParam(dictType, W("TValue"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(dictType, W("Add"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType stringType;
    stringType.elemType = ELEMENT_TYPE_STRING;
    frame.ilFrame2.typeParameters = {&intType, &stringType};

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.Dict<int, string>");
    EXPECT_EQ(displayMethodName, "Add");
    EXPECT_EQ(frame.ilFrame2.enumerateTypeParametersCalls, 1U);
}

TEST(GetDisplayTypeAndMethodNameFrameTest, UsesFrameArgumentsForGenericMethod)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    const mdTypeDef utilType = metadataImport.AddTypeDef(W("Ns.Util"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(utilType, W("Convert"));
    metadataImport.AddGenericParam(methodDef, W("T"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    frame.ilFrame2.typeParameters = {&intType};

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.Util");
    EXPECT_EQ(displayMethodName, "Convert<int>");
    EXPECT_EQ(frame.ilFrame2.enumerateTypeParametersCalls, 1U);
}

TEST(GetDisplayTypeAndMethodNameFrameTest, SplitsFrameArgumentsBetweenTypeAndMethod)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));
    metadataImport.AddGenericParam(listType, W("T"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(listType, W("Foo"));
    metadataImport.AddGenericParam(methodDef, W("U"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType stringType;
    stringType.elemType = ELEMENT_TYPE_STRING;
    frame.ilFrame2.typeParameters = {&intType, &stringType};

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.List<int>");
    EXPECT_EQ(displayMethodName, "Foo<string>");
}

TEST(GetDisplayTypeAndMethodNameFrameTest, ResolvesNestedGenericTypeFromFrameArguments)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    const mdTypeDef outerType = metadataImport.AddTypeDef(W("Ns.Outer`1"));
    const mdTypeDef innerType = metadataImport.AddNestedTypeDef(W("Inner`1"), outerType);
    metadataImport.AddGenericParam(outerType, W("TOuter"));
    metadataImport.AddGenericParam(innerType, W("TInner"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(innerType, W("M"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType stringType;
    stringType.elemType = ELEMENT_TYPE_STRING;
    frame.ilFrame2.typeParameters = {&intType, &stringType};

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.Outer<int>.Inner<string>");
    EXPECT_EQ(displayMethodName, "M");
}

TEST(GetDisplayTypeAndMethodNameFrameTest, UsesTypeNameForConstructor)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));
    metadataImport.AddGenericParam(listType, W("T"));
    const mdMethodDef ctor = metadataImport.AddMethodDef(listType, W(".ctor"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    frame.ilFrame2.typeParameters = {&intType};

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, ctor, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.List<int>");
    EXPECT_EQ(displayMethodName, "List");
}

TEST(GetDisplayTypeAndMethodNameFrameTest, FindsGenericsInEnclosingTypeChain)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    const mdTypeDef outerType = metadataImport.AddTypeDef(W("Ns.Outer`1"));
    const mdTypeDef innerType = metadataImport.AddNestedTypeDef(W("Inner"), outerType);
    metadataImport.AddGenericParam(outerType, W("T"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(innerType, W("M"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    frame.ilFrame2.typeParameters = {&intType};

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.Outer<int>.Inner");
    EXPECT_EQ(displayMethodName, "M");
    EXPECT_EQ(frame.ilFrame2.enumerateTypeParametersCalls, 1U);
}

TEST(GetDisplayTypeAndMethodNameFrameTest, SkipsFrameArgumentsWithoutGenericArity)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Util"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Run"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    frame.ilFrame2.typeParameters = {&intType};

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.Util");
    EXPECT_EQ(displayMethodName, "Run");
    EXPECT_EQ(frame.ilFrame2.enumerateTypeParametersCalls, 0U);
}

TEST(GetDisplayTypeAndMethodNameFrameTest, FallsBackWithoutILFrame2Arguments)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    const mdTypeDef listType = metadataImport.AddTypeDef(W("Ns.List`1"));
    metadataImport.AddGenericParam(listType, W("T"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(listType, W("Add"));

    std::string displayTypeName;
    std::string displayMethodName;
    frame.supportILFrame2 = false;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.List`1");
    EXPECT_EQ(displayMethodName, "Add");
    EXPECT_EQ(frame.ilFrame2.enumerateTypeParametersCalls, 0U);

    frame.supportILFrame2 = true;
    frame.ilFrame2.enumerateTypeParametersResult = E_FAIL;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.List`1");
    EXPECT_EQ(displayMethodName, "Add");
    EXPECT_EQ(frame.ilFrame2.enumerateTypeParametersCalls, 1U);
}

TEST(GetDisplayTypeAndMethodNameFrameTest, FallsBackWhenGenericArgumentResolutionFails)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    const mdTypeDef dictType = metadataImport.AddTypeDef(W("Ns.Dict`2"));
    metadataImport.AddGenericParam(dictType, W("TKey"));
    metadataImport.AddGenericParam(dictType, W("TValue"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(dictType, W("Add"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType unresolvableType;
    unresolvableType.elemType = ELEMENT_TYPE_CLASS;
    unresolvableType.getTypeResult = E_FAIL;
    frame.ilFrame2.typeParameters = {&intType, &unresolvableType};

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.Dict`2");
    EXPECT_EQ(displayMethodName, "Add");
}

TEST(GetDisplayTypeAndMethodNameFrameTest, PropagatesFrameAndMetadataFailures)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("M"));

    std::string displayTypeName = "unchanged";
    std::string displayMethodName = "unchanged";
    frame.getFunctionResult = E_FAIL;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, methodDef, displayTypeName, displayMethodName), E_FAIL);
    EXPECT_EQ(displayTypeName, "unchanged");
    EXPECT_EQ(displayMethodName, "unchanged");
    frame.getFunctionResult = S_OK;

    function.getModuleResult = E_FAIL;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, methodDef, displayTypeName, displayMethodName), E_FAIL);
    EXPECT_EQ(displayTypeName, "unchanged");
    EXPECT_EQ(displayMethodName, "unchanged");
    function.getModuleResult = S_OK;

    module.metaDataInterfaceResult = E_FAIL;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, methodDef, displayTypeName, displayMethodName), E_FAIL);
    EXPECT_EQ(displayTypeName, "unchanged");
    EXPECT_EQ(displayMethodName, "unchanged");
    module.metaDataInterfaceResult = S_OK;

    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, TokenFromRid(9, mdtMethodDef), displayTypeName, displayMethodName),
              E_INVALIDARG);
}

TEST(GetDisplayTypeAndMethodNameFrameTest, RequiresMetaDataImport2Interface)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("M"));

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, methodDef, displayTypeName, displayMethodName), E_NOINTERFACE);
}

TEST(GetDisplayTypeAndMethodNameFrameTest, KeepsMethodNameWhenTypeDisplayNameFails)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    const mdTypeDef unknownType = TokenFromRid(99, mdtTypeDef);
    const mdMethodDef methodDef = metadataImport.AddMethodDef(unknownType, W("M"));

    std::string displayTypeName = "unchanged";
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_TRUE(displayTypeName.empty());
    EXPECT_EQ(displayMethodName, "M");
}

TEST(GetDisplayTypeAndMethodNameFrameTest, HandlesMethodWithoutDeclaringType)
{
    FakeMetaDataImport2 metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    const mdMethodDef methodDef = metadataImport.AddMethodDef(mdTypeDefNil, W("M"));

    std::string displayTypeName;
    std::string displayMethodName;
    EXPECT_EQ(GetDisplayTypeAndMethodName(&frame, methodDef, displayTypeName, displayMethodName), S_OK);
    EXPECT_TRUE(displayTypeName.empty());
    EXPECT_EQ(displayMethodName, "M");
}

// -----------------------------------------------------------------------------
// GetFQDisplayTypeName() for an ICorDebugType
// -----------------------------------------------------------------------------

TEST(GetFQDisplayTypeNameTest, ReturnsBuiltInTypeName)
{
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;

    std::string elementTypeName;
    std::string arrayTypeName;
    EXPECT_EQ(GetFQDisplayTypeName(&intType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "int");
    EXPECT_TRUE(arrayTypeName.empty());
}

TEST(GetFQDisplayTypeNameTest, ResolvesClassAndValueTypeNamesThroughMetadata)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.MyType"));

    FakeType classType;
    SetUpTypeClass(classType, typeClass, typeDef, module, metadataImport);
    std::string elementTypeName;
    std::string arrayTypeName;
    EXPECT_EQ(GetFQDisplayTypeName(&classType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "Ns.MyType");
    EXPECT_TRUE(arrayTypeName.empty());

    FakeType valueType;
    SetUpTypeClass(valueType, typeClass, typeDef, module, metadataImport, ELEMENT_TYPE_VALUETYPE);
    EXPECT_EQ(GetFQDisplayTypeName(&valueType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "Ns.MyType");
    EXPECT_TRUE(arrayTypeName.empty());
}

TEST(GetFQDisplayTypeNameTest, FallsBackToClassOrStructKeyword)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.MyType"));

    std::string elementTypeName;
    std::string arrayTypeName;

    FakeType classType;
    classType.elemType = ELEMENT_TYPE_CLASS;
    EXPECT_EQ(GetFQDisplayTypeName(&classType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "class");

    FakeType valueType;
    valueType.elemType = ELEMENT_TYPE_VALUETYPE;
    EXPECT_EQ(GetFQDisplayTypeName(&valueType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "struct");

    // A class whose token cannot be read also falls back to the keyword.
    FakeType noTokenType;
    SetUpTypeClass(noTokenType, typeClass, typeDef, module, metadataImport);
    typeClass.getTokenResult = E_FAIL;
    EXPECT_EQ(GetFQDisplayTypeName(&noTokenType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "class");
    typeClass.getTokenResult = S_OK;

    // The class interface itself may be unavailable.
    FakeType noClassType;
    noClassType.elemType = ELEMENT_TYPE_CLASS;
    noClassType.getClassResult = E_FAIL;
    EXPECT_EQ(GetFQDisplayTypeName(&noClassType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "class");
}

TEST(GetFQDisplayTypeNameTest, AppendsArrayPointerAndByRefSuffixes)
{
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;

    FakeType szArrayType;
    szArrayType.elemType = ELEMENT_TYPE_SZARRAY;
    szArrayType.pFirstTypeParameter = &intType;
    std::string elementTypeName;
    std::string arrayTypeName;
    EXPECT_EQ(GetFQDisplayTypeName(&szArrayType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "int");
    EXPECT_EQ(arrayTypeName, "[]");

    FakeType arrayType;
    arrayType.elemType = ELEMENT_TYPE_ARRAY;
    arrayType.rank = 3;
    arrayType.pFirstTypeParameter = &intType;
    arrayTypeName.clear();
    EXPECT_EQ(GetFQDisplayTypeName(&arrayType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "int");
    EXPECT_EQ(arrayTypeName, "[,,]");

    FakeType pointerType;
    pointerType.elemType = ELEMENT_TYPE_PTR;
    pointerType.pFirstTypeParameter = &intType;
    arrayTypeName.clear();
    EXPECT_EQ(GetFQDisplayTypeName(&pointerType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "int");
    EXPECT_EQ(arrayTypeName, "*");

    FakeType byRefType;
    byRefType.elemType = ELEMENT_TYPE_BYREF;
    byRefType.pFirstTypeParameter = &intType;
    arrayTypeName.clear();
    EXPECT_EQ(GetFQDisplayTypeName(&byRefType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "int");
    EXPECT_TRUE(arrayTypeName.empty());
}

TEST(GetFQDisplayTypeNameTest, KeepsWrapperSuffixesInOutermostToInnermostOrder)
{
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType innerArrayType;
    innerArrayType.elemType = ELEMENT_TYPE_ARRAY;
    innerArrayType.rank = 2;
    innerArrayType.pFirstTypeParameter = &intType;
    FakeType outerArrayType;
    outerArrayType.elemType = ELEMENT_TYPE_SZARRAY;
    outerArrayType.pFirstTypeParameter = &innerArrayType;

    std::string elementTypeName;
    std::string arrayTypeName;
    EXPECT_EQ(GetFQDisplayTypeName(&outerArrayType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "int");
    EXPECT_EQ(arrayTypeName, "[][,]");
}

TEST(GetFQDisplayTypeNameTest, TreatsZeroRankAsSingleDimensionAndCapsTooLargeRank)
{
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType arrayType;
    arrayType.elemType = ELEMENT_TYPE_ARRAY;
    arrayType.pFirstTypeParameter = &intType;
    std::string elementTypeName;
    std::string arrayTypeName;

    arrayType.rank = 0;
    EXPECT_EQ(GetFQDisplayTypeName(&arrayType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(arrayTypeName, "[]");

    arrayTypeName.clear();
    arrayType.rank = 1;
    EXPECT_EQ(GetFQDisplayTypeName(&arrayType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(arrayTypeName, "[]");

    arrayTypeName.clear();
    // A rank above the number of dimensions that the display name prints.
    constexpr uint32_t tooLargeRank = 40;
    arrayType.rank = tooLargeRank;
    EXPECT_EQ(GetFQDisplayTypeName(&arrayType, elementTypeName, arrayTypeName), S_OK);
    const std::string expectedCappedSuffix = "[" + std::string(32, ',') + "]";
    EXPECT_EQ(arrayTypeName, expectedCappedSuffix);

    // An array type whose rank cannot be read keeps the default rank zero, so it is reported as a
    // single-dimensional array.
    FakeType failingRankType;
    failingRankType.elemType = ELEMENT_TYPE_ARRAY;
    failingRankType.pFirstTypeParameter = &intType;
    failingRankType.getRankResult = E_FAIL;
    arrayTypeName.clear();
    EXPECT_EQ(GetFQDisplayTypeName(&failingRankType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(arrayTypeName, "[]");
}

TEST(GetFQDisplayTypeNameTest, HandlesFunctionPointerAndTypedReferenceTypes)
{
    FakeType functionPointerType;
    functionPointerType.elemType = ELEMENT_TYPE_FNPTR;
    std::string elementTypeName;
    std::string arrayTypeName;
    EXPECT_EQ(GetFQDisplayTypeName(&functionPointerType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "*(...)");
    EXPECT_TRUE(arrayTypeName.empty());

    FakeType typedReferenceType;
    typedReferenceType.elemType = ELEMENT_TYPE_TYPEDBYREF;
    EXPECT_EQ(GetFQDisplayTypeName(&typedReferenceType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "typedbyref");
}

TEST(GetFQDisplayTypeNameTest, FormatsUnhandledElementTypes)
{
    FakeType varType;
    varType.elemType = ELEMENT_TYPE_VAR;
    std::string elementTypeName;
    std::string arrayTypeName;
    EXPECT_EQ(GetFQDisplayTypeName(&varType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "(Unhandled CorElementType: 0x13)");

    FakeType cmodReqdType;
    cmodReqdType.elemType = ELEMENT_TYPE_CMOD_REQD;
    EXPECT_EQ(GetFQDisplayTypeName(&cmodReqdType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "(Unhandled CorElementType: 0x1f)");

    FakeType maxType;
    maxType.elemType = ELEMENT_TYPE_MAX;
    EXPECT_EQ(GetFQDisplayTypeName(&maxType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "(Unhandled CorElementType: 0x22)");
}

TEST(GetFQDisplayTypeNameTest, SetsUnknownElementForWrapperWithoutInnerType)
{
    FakeType szArrayType;
    szArrayType.elemType = ELEMENT_TYPE_SZARRAY;

    std::string elementTypeName;
    std::string arrayTypeName;
    EXPECT_EQ(GetFQDisplayTypeName(&szArrayType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "<unknown>");
    EXPECT_EQ(arrayTypeName, "[]");
}

TEST(GetFQDisplayTypeNameTest, PropagatesTypeAndMetadataFailures)
{
    FakeType failingType;
    failingType.elemType = ELEMENT_TYPE_I4;
    failingType.getTypeResult = E_FAIL;
    std::string elementTypeName = "unchanged";
    std::string arrayTypeName = "unchanged";
    EXPECT_EQ(GetFQDisplayTypeName(&failingType, elementTypeName, arrayTypeName), E_FAIL);
    EXPECT_EQ(elementTypeName, "unchanged");
    EXPECT_EQ(arrayTypeName, "unchanged");

    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType classType;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.MyType"));
    SetUpTypeClass(classType, typeClass, typeDef, module, metadataImport);

    elementTypeName.clear();
    arrayTypeName.clear();
    typeClass.getModuleResult = E_FAIL;
    EXPECT_EQ(GetFQDisplayTypeName(&classType, elementTypeName, arrayTypeName), E_FAIL);
    typeClass.getModuleResult = S_OK;

    module.metaDataInterfaceResult = E_FAIL;
    EXPECT_EQ(GetFQDisplayTypeName(&classType, elementTypeName, arrayTypeName), E_FAIL);
    module.metaDataInterfaceResult = S_OK;
}

TEST(GetFQDisplayTypeNameTest, ResolvesGenericTypeArguments)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType stringType;
    stringType.elemType = ELEMENT_TYPE_STRING;

    FakeClass listClass;
    const mdTypeDef listTypeDef = metadataImport.AddTypeDef(W("Ns.List`1"));
    FakeType listType;
    SetUpTypeClass(listType, listClass, listTypeDef, module, metadataImport);
    listType.typeParameters = {&intType};
    std::string elementTypeName;
    std::string arrayTypeName;
    EXPECT_EQ(GetFQDisplayTypeName(&listType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "Ns.List<int>");

    FakeClass dictClass;
    const mdTypeDef dictTypeDef = metadataImport.AddTypeDef(W("Ns.Dict`2"));
    FakeType dictType;
    SetUpTypeClass(dictType, dictClass, dictTypeDef, module, metadataImport);
    dictType.typeParameters = {&intType, &stringType};
    elementTypeName.clear();
    arrayTypeName.clear();
    EXPECT_EQ(GetFQDisplayTypeName(&dictType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "Ns.Dict<int, string>");
}

TEST(GetFQDisplayTypeNameTest, ResolvesNestedGenericType)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType stringType;
    stringType.elemType = ELEMENT_TYPE_STRING;

    const mdTypeDef outerTypeDef = metadataImport.AddTypeDef(W("Ns.Outer`1"));
    const mdTypeDef innerTypeDef = metadataImport.AddNestedTypeDef(W("Inner`1"), outerTypeDef);
    FakeType type;
    SetUpTypeClass(type, typeClass, innerTypeDef, module, metadataImport);
    type.typeParameters = {&intType, &stringType};

    std::string elementTypeName;
    std::string arrayTypeName;
    EXPECT_EQ(GetFQDisplayTypeName(&type, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "Ns.Outer<int>.Inner<string>");
}

TEST(GetFQDisplayTypeNameTest, ResolvesGenericArgumentsRecursively)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass listClass;
    const mdTypeDef listTypeDef = metadataImport.AddTypeDef(W("Ns.List`1"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType stringType;
    stringType.elemType = ELEMENT_TYPE_STRING;

    FakeType innerListType;
    SetUpTypeClass(innerListType, listClass, listTypeDef, module, metadataImport);
    innerListType.typeParameters = {&intType};
    FakeType outerListType;
    outerListType.elemType = ELEMENT_TYPE_CLASS;
    outerListType.pClass = &listClass;
    outerListType.typeParameters = {&innerListType};

    std::string elementTypeName;
    std::string arrayTypeName;
    EXPECT_EQ(GetFQDisplayTypeName(&outerListType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "Ns.List<Ns.List<int>>");

    FakeClass dictClass;
    const mdTypeDef dictTypeDef = metadataImport.AddTypeDef(W("Ns.Dict`2"));
    FakeType dictType;
    SetUpTypeClass(dictType, dictClass, dictTypeDef, module, metadataImport);
    dictType.typeParameters = {&innerListType, &stringType};
    elementTypeName.clear();
    arrayTypeName.clear();
    EXPECT_EQ(GetFQDisplayTypeName(&dictType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "Ns.Dict<Ns.List<int>, string>");
}

TEST(GetFQDisplayTypeNameTest, ReplacesTwoDigitPlaceholderIndices)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Many`12"));
    FakeType manyType;
    SetUpTypeClass(manyType, typeClass, typeDef, module, metadataImport);

    // The number of type parameters of the type: the placeholder of the type name is two digits long.
    constexpr size_t argCount = 12;
    std::array<FakeType, argCount> argTypes;
    std::string expectedName = "Ns.Many<";
    for (size_t i = 0; i < argCount; ++i)
    {
        argTypes.at(i).elemType = ELEMENT_TYPE_I4;
        manyType.typeParameters.push_back(&argTypes.at(i));
        if (i > 0)
        {
            expectedName += ", ";
        }
        expectedName += "int";
    }
    expectedName += '>';

    std::string elementTypeName;
    std::string arrayTypeName;
    EXPECT_EQ(GetFQDisplayTypeName(&manyType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, expectedName);
}

TEST(GetFQDisplayTypeNameTest, CollapsesNullableTypes)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass nullableClass;
    const mdTypeDef nullableTypeDef = metadataImport.AddTypeDef(W("System.Nullable`1"));
    FakeClass listClass;
    const mdTypeDef listTypeDef = metadataImport.AddTypeDef(W("Ns.List`1"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType intArrayType;
    intArrayType.elemType = ELEMENT_TYPE_SZARRAY;
    intArrayType.pFirstTypeParameter = &intType;
    FakeType listType;
    SetUpTypeClass(listType, listClass, listTypeDef, module, metadataImport);
    listType.typeParameters = {&intType};

    std::string elementTypeName;
    std::string arrayTypeName;
    FakeType nullableInt;
    SetUpTypeClass(nullableInt, nullableClass, nullableTypeDef, module, metadataImport, ELEMENT_TYPE_VALUETYPE);
    nullableInt.typeParameters = {&intType};
    EXPECT_EQ(GetFQDisplayTypeName(&nullableInt, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "int?");

    FakeType nullableArray;
    nullableArray.elemType = ELEMENT_TYPE_VALUETYPE;
    nullableArray.pClass = &nullableClass;
    nullableArray.typeParameters = {&intArrayType};
    elementTypeName.clear();
    EXPECT_EQ(GetFQDisplayTypeName(&nullableArray, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "int[]?");

    FakeType nullableList;
    nullableList.elemType = ELEMENT_TYPE_VALUETYPE;
    nullableList.pClass = &nullableClass;
    nullableList.typeParameters = {&listType};
    elementTypeName.clear();
    EXPECT_EQ(GetFQDisplayTypeName(&nullableList, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "Ns.List<int>?");
}

TEST(GetFQDisplayTypeNameTest, ResolvesGenericTypeBehindArrayWrapper)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass listClass;
    const mdTypeDef listTypeDef = metadataImport.AddTypeDef(W("Ns.List`1"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType listType;
    SetUpTypeClass(listType, listClass, listTypeDef, module, metadataImport);
    listType.typeParameters = {&intType};
    FakeType arrayType;
    arrayType.elemType = ELEMENT_TYPE_SZARRAY;
    arrayType.pFirstTypeParameter = &listType;

    std::string elementTypeName;
    std::string arrayTypeName;
    EXPECT_EQ(GetFQDisplayTypeName(&arrayType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "Ns.List<int>");
    EXPECT_EQ(arrayTypeName, "[]");

    std::string displayTypeName;
    EXPECT_EQ(GetFQDisplayTypeName(&arrayType, displayTypeName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.List<int>[]");
}

TEST(GetFQDisplayTypeNameTest, ResolvesArrayGenericArgument)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass listClass;
    const mdTypeDef listTypeDef = metadataImport.AddTypeDef(W("Ns.List`1"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType intArrayType;
    intArrayType.elemType = ELEMENT_TYPE_SZARRAY;
    intArrayType.pFirstTypeParameter = &intType;
    FakeType listType;
    SetUpTypeClass(listType, listClass, listTypeDef, module, metadataImport);
    listType.typeParameters = {&intArrayType};

    std::string elementTypeName;
    std::string arrayTypeName;
    EXPECT_EQ(GetFQDisplayTypeName(&listType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "Ns.List<int[]>");
}

TEST(GetFQDisplayTypeNameTest, FallsBackWhenTypeParametersCannotBeEnumerated)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    const mdTypeDef listTypeDef = metadataImport.AddTypeDef(W("Ns.List`1"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType listType;
    SetUpTypeClass(listType, typeClass, listTypeDef, module, metadataImport);
    listType.typeParameters = {&intType};
    listType.enumerateTypeParametersResult = E_FAIL;

    std::string elementTypeName;
    std::string arrayTypeName;
    EXPECT_EQ(GetFQDisplayTypeName(&listType, elementTypeName, arrayTypeName), S_OK);
    EXPECT_EQ(elementTypeName, "Ns.List`1");
}

TEST(GetFQDisplayTypeNameTest, PropagatesGenericArgumentResolutionFailure)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    const mdTypeDef listTypeDef = metadataImport.AddTypeDef(W("Ns.List`1"));
    FakeType unresolvableType;
    unresolvableType.elemType = ELEMENT_TYPE_I4;
    unresolvableType.getTypeResult = E_FAIL;
    FakeType listType;
    SetUpTypeClass(listType, typeClass, listTypeDef, module, metadataImport);
    listType.typeParameters = {&unresolvableType};

    std::string elementTypeName;
    std::string arrayTypeName;
    EXPECT_EQ(GetFQDisplayTypeName(&listType, elementTypeName, arrayTypeName), E_FAIL);
}

TEST(GetFQDisplayTypeNameTest, CombinesElementAndArraySuffix)
{
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType szArrayType;
    szArrayType.elemType = ELEMENT_TYPE_SZARRAY;
    szArrayType.pFirstTypeParameter = &intType;

    std::string displayTypeName = "unchanged";
    EXPECT_EQ(GetFQDisplayTypeName(&szArrayType, displayTypeName), S_OK);
    EXPECT_EQ(displayTypeName, "int[]");
}

TEST(GetFQDisplayTypeNameTest, RejectsNullType)
{
    std::string elementTypeName = "unchanged";
    std::string arrayTypeName = "unchanged";
    EXPECT_EQ(GetFQDisplayTypeName(static_cast<ICorDebugType *>(nullptr), elementTypeName, arrayTypeName),
              E_INVALIDARG);
    EXPECT_EQ(elementTypeName, "unchanged");
    EXPECT_EQ(arrayTypeName, "unchanged");
}

// -----------------------------------------------------------------------------
// GetFQDisplayTypeName() for an ICorDebugValue
// -----------------------------------------------------------------------------

TEST(GetFQDisplayTypeNameValueTest, ResolvesExactTypeOfValue)
{
    FakeValue value;
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType szArrayType;
    szArrayType.elemType = ELEMENT_TYPE_SZARRAY;
    szArrayType.pFirstTypeParameter = &intType;
    value.value2.pExactType = &szArrayType;

    std::string displayTypeName = "unchanged";
    EXPECT_EQ(GetFQDisplayTypeName(&value, displayTypeName), S_OK);
    EXPECT_EQ(displayTypeName, "int[]");
}

TEST(GetFQDisplayTypeNameValueTest, ReturnsUnknownWhenValue2IsUnavailable)
{
    FakeValue value;
    value.supportValue2 = false;

    std::string displayTypeName = "unchanged";
    EXPECT_EQ(GetFQDisplayTypeName(&value, displayTypeName), S_OK);
    EXPECT_EQ(displayTypeName, "<unknown>");
}

TEST(GetFQDisplayTypeNameValueTest, ReturnsUnknownWhenExactTypeFails)
{
    FakeValue value;

    std::string displayTypeName = "unchanged";
    value.value2.getExactTypeResult = E_FAIL;
    EXPECT_EQ(GetFQDisplayTypeName(&value, displayTypeName), S_OK);
    EXPECT_EQ(displayTypeName, "<unknown>");

    value.value2.getExactTypeResult = S_OK;
    value.value2.pExactType = nullptr;
    displayTypeName = "unchanged";
    EXPECT_EQ(GetFQDisplayTypeName(&value, displayTypeName), S_OK);
    EXPECT_EQ(displayTypeName, "<unknown>");
}

// -----------------------------------------------------------------------------
// GetFQMDTypeNameByICorType() and GetFQMDTypeNameByICorValue()
// -----------------------------------------------------------------------------

TEST(GetFQMDTypeNameByICorTypeTest, ResolvesBuiltInTypeName)
{
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;

    std::string metadataName = "unchanged";
    EXPECT_EQ(GetFQMDTypeNameByICorType(&intType, metadataName), S_OK);
    EXPECT_EQ(metadataName, "int");
}

TEST(GetFQMDTypeNameByICorTypeTest, ResolvesNestedTypeDefName)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    const mdTypeDef outerTypeDef = metadataImport.AddTypeDef(W("Ns.Outer`1"));
    const mdTypeDef innerTypeDef = metadataImport.AddNestedTypeDef(W("Inner`1"), outerTypeDef);
    FakeType type;
    SetUpTypeClass(type, typeClass, innerTypeDef, module, metadataImport);

    std::string metadataName;
    EXPECT_EQ(GetFQMDTypeNameByICorType(&type, metadataName), S_OK);
    EXPECT_EQ(metadataName, "Ns.Outer`1+Inner`1");
}

TEST(GetFQMDTypeNameByICorTypeTest, AppendsArraySuffixes)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Foo"));
    FakeType classType;
    SetUpTypeClass(classType, typeClass, typeDef, module, metadataImport);

    FakeType szArrayType;
    szArrayType.elemType = ELEMENT_TYPE_SZARRAY;
    szArrayType.pFirstTypeParameter = &classType;
    std::string metadataName;
    EXPECT_EQ(GetFQMDTypeNameByICorType(&szArrayType, metadataName), S_OK);
    EXPECT_EQ(metadataName, "Ns.Foo[]");

    FakeType twoDimensionalType;
    twoDimensionalType.elemType = ELEMENT_TYPE_ARRAY;
    twoDimensionalType.rank = 2;
    twoDimensionalType.pFirstTypeParameter = &classType;
    EXPECT_EQ(GetFQMDTypeNameByICorType(&twoDimensionalType, metadataName), S_OK);
    EXPECT_EQ(metadataName, "Ns.Foo[,]");

    FakeType jaggedType;
    jaggedType.elemType = ELEMENT_TYPE_SZARRAY;
    jaggedType.pFirstTypeParameter = &twoDimensionalType;
    EXPECT_EQ(GetFQMDTypeNameByICorType(&jaggedType, metadataName), S_OK);
    EXPECT_EQ(metadataName, "Ns.Foo[][,]");
}

TEST(GetFQMDTypeNameByICorTypeTest, FormatsGenericTypeNameAndUnhandledElementType)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    const mdTypeDef listTypeDef = metadataImport.AddTypeDef(W("Ns.List`1"));
    FakeType listType;
    SetUpTypeClass(listType, typeClass, listTypeDef, module, metadataImport);

    std::string metadataName;
    EXPECT_EQ(GetFQMDTypeNameByICorType(&listType, metadataName), S_OK);
    EXPECT_EQ(metadataName, "Ns.List`1");

    FakeType varType;
    varType.elemType = ELEMENT_TYPE_VAR;
    EXPECT_EQ(GetFQMDTypeNameByICorType(&varType, metadataName), S_OK);
    EXPECT_EQ(metadataName, "(Unhandled CorElementType: 0x13)");
}

TEST(GetFQMDTypeNameByICorTypeTest, SetsUnknownElementForWrapperWithoutInnerType)
{
    FakeType szArrayType;
    szArrayType.elemType = ELEMENT_TYPE_SZARRAY;

    std::string metadataName;
    EXPECT_EQ(GetFQMDTypeNameByICorType(&szArrayType, metadataName), S_OK);
    EXPECT_EQ(metadataName, "<unknown>[]");
}

TEST(GetFQMDTypeNameByICorTypeTest, RejectsNullTypeAndPropagatesFailures)
{
    std::string metadataName = "unchanged";
    EXPECT_EQ(GetFQMDTypeNameByICorType(static_cast<ICorDebugType *>(nullptr), metadataName), E_INVALIDARG);
    EXPECT_EQ(metadataName, "unchanged");

    FakeType failingType;
    failingType.elemType = ELEMENT_TYPE_I4;
    failingType.getTypeResult = E_FAIL;
    EXPECT_EQ(GetFQMDTypeNameByICorType(&failingType, metadataName), E_FAIL);
    EXPECT_EQ(metadataName, "unchanged");

    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType classType;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Foo"));
    SetUpTypeClass(classType, typeClass, typeDef, module, metadataImport);

    typeClass.getTokenResult = E_FAIL;
    EXPECT_EQ(GetFQMDTypeNameByICorType(&classType, metadataName), E_FAIL);
    typeClass.getTokenResult = S_OK;

    typeClass.getModuleResult = E_FAIL;
    EXPECT_EQ(GetFQMDTypeNameByICorType(&classType, metadataName), E_FAIL);
    typeClass.getModuleResult = S_OK;

    module.metaDataInterfaceResult = E_FAIL;
    EXPECT_EQ(GetFQMDTypeNameByICorType(&classType, metadataName), E_FAIL);
    module.metaDataInterfaceResult = S_OK;

    metadataImport.getTypeDefPropsResult = E_FAIL;
    EXPECT_EQ(GetFQMDTypeNameByICorType(&classType, metadataName), E_FAIL);
}

TEST(GetFQMDTypeNameByICorValueTest, ResolvesExactTypeOfValue)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Foo"));
    FakeType classType;
    SetUpTypeClass(classType, typeClass, typeDef, module, metadataImport);
    FakeValue value;
    value.value2.pExactType = &classType;

    std::string metadataName = "unchanged";
    EXPECT_EQ(GetFQMDTypeNameByICorValue(&value, metadataName), S_OK);
    EXPECT_EQ(metadataName, "Ns.Foo");
}

TEST(GetFQMDTypeNameByICorValueTest, PropagatesValue2AndExactTypeFailures)
{
    FakeValue value;
    std::string metadataName = "unchanged";

    value.supportValue2 = false;
    EXPECT_EQ(GetFQMDTypeNameByICorValue(&value, metadataName), E_NOINTERFACE);
    EXPECT_EQ(metadataName, "unchanged");

    value.supportValue2 = true;
    value.value2.getExactTypeResult = E_FAIL;
    EXPECT_EQ(GetFQMDTypeNameByICorValue(&value, metadataName), E_FAIL);
    EXPECT_EQ(metadataName, "unchanged");
}

// -----------------------------------------------------------------------------
// GetGenericTypeParameters()
// -----------------------------------------------------------------------------

TEST(GetGenericTypeParametersTest, ReturnsEmptyWhenTypeParametersCannotBeEnumerated)
{
    FakeType type;
    type.elemType = ELEMENT_TYPE_CLASS;
    type.enumerateTypeParametersResult = E_FAIL;

    std::vector<SigElementType> parameters;
    EXPECT_EQ(GetGenericTypeParameters(&type, parameters), S_OK);
    EXPECT_TRUE(parameters.empty());
}

TEST(GetGenericTypeParametersTest, CollectsPrimitiveAndClassParameters)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Foo"));
    FakeType classParameter;
    SetUpTypeClass(classParameter, typeClass, typeDef, module, metadataImport);
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType arrayType;
    arrayType.elemType = ELEMENT_TYPE_SZARRAY;
    arrayType.pFirstTypeParameter = &classParameter;
    FakeType varType;
    varType.elemType = ELEMENT_TYPE_VAR;

    FakeType containerType;
    containerType.typeParameters = {&intType, &classParameter, &arrayType, &varType};

    std::vector<SigElementType> parameters;
    EXPECT_EQ(GetGenericTypeParameters(&containerType, parameters), S_OK);
    ASSERT_EQ(parameters.size(), 4U);

    EXPECT_EQ(parameters.at(0).elemType, ELEMENT_TYPE_I4);
    EXPECT_TRUE(parameters.at(0).metadataTypeName.empty());
    EXPECT_EQ(parameters.at(0).typeToken, mdTokenNil);

    EXPECT_EQ(parameters.at(1).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(parameters.at(1).metadataTypeName, "Ns.Foo");

    EXPECT_EQ(parameters.at(2).elemType, ELEMENT_TYPE_SZARRAY);
    EXPECT_EQ(parameters.at(2).metadataTypeName, "Ns.Foo[]");

    EXPECT_EQ(parameters.at(3).elemType, ELEMENT_TYPE_VAR);
    EXPECT_TRUE(parameters.at(3).metadataTypeName.empty());
}

TEST(GetGenericTypeParametersTest, AppendsToExistingVector)
{
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType containerType;
    containerType.typeParameters = {&intType};

    std::vector<SigElementType> parameters;
    parameters.emplace_back(ELEMENT_TYPE_BOOLEAN, "bool");
    EXPECT_EQ(GetGenericTypeParameters(&containerType, parameters), S_OK);
    ASSERT_EQ(parameters.size(), 2U);
    EXPECT_EQ(parameters.at(0).elemType, ELEMENT_TYPE_BOOLEAN);
    EXPECT_EQ(parameters.at(0).metadataTypeName, "bool");
    EXPECT_EQ(parameters.at(1).elemType, ELEMENT_TYPE_I4);
}

TEST(GetGenericTypeParametersTest, KeepsElementTypeWhenParameterTypeReadFails)
{
    FakeType failingType;
    failingType.getTypeResult = E_FAIL;
    FakeType containerType;
    containerType.typeParameters = {&failingType};

    std::vector<SigElementType> parameters;
    EXPECT_EQ(GetGenericTypeParameters(&containerType, parameters), S_OK);
    ASSERT_EQ(parameters.size(), 1U);
    EXPECT_EQ(parameters.at(0).elemType, ELEMENT_TYPE_MAX);
    EXPECT_TRUE(parameters.at(0).metadataTypeName.empty());
}

TEST(GetGenericTypeParametersTest, PropagatesClassNameResolutionFailure)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Foo"));
    FakeType classParameter;
    SetUpTypeClass(classParameter, typeClass, typeDef, module, metadataImport);
    typeClass.getTokenResult = E_FAIL;

    FakeType containerType;
    containerType.typeParameters = {&classParameter};

    std::vector<SigElementType> parameters;
    EXPECT_EQ(GetGenericTypeParameters(&containerType, parameters), E_FAIL);
    EXPECT_TRUE(parameters.empty());
}

// -----------------------------------------------------------------------------
// GetGenericArgs()
// -----------------------------------------------------------------------------

TEST(GetGenericArgsTest, CollectsFrameGenericArgumentNames)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    FakeClass fooClass;
    FakeType classType;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Foo"));
    SetUpTypeClass(classType, fooClass, typeDef, module, metadataImport);
    FakeClass listClass;
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    const mdTypeDef listTypeDef = metadataImport.AddTypeDef(W("Ns.List`1"));
    FakeType listType;
    SetUpTypeClass(listType, listClass, listTypeDef, module, metadataImport);
    listType.typeParameters = {&intType};
    FakeType intArrayType;
    intArrayType.elemType = ELEMENT_TYPE_SZARRAY;
    intArrayType.pFirstTypeParameter = &intType;
    FakeType varType;
    varType.elemType = ELEMENT_TYPE_VAR;
    frame.ilFrame2.typeParameters = {&intType, &classType, &listType, &intArrayType, &varType};

    std::vector<std::string> args;
    EXPECT_EQ(GetGenericArgs(&frame, args), S_OK);
    const std::vector<std::string> expected{
        "int", "Ns.Foo", "Ns.List<int>", "int[]", "(Unhandled CorElementType: 0x13)",
    };
    EXPECT_EQ(args, expected);
}

TEST(GetGenericArgsTest, AppendsToExistingVector)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    frame.ilFrame2.typeParameters = {&intType};

    std::vector<std::string> args{"existing"};
    EXPECT_EQ(GetGenericArgs(&frame, args), S_OK);
    const std::vector<std::string> expected{"existing", "int"};
    EXPECT_EQ(args, expected);
}

TEST(GetGenericArgsTest, FailsWithoutILFrame2Interface)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    frame.supportILFrame2 = false;

    std::vector<std::string> args;
    EXPECT_EQ(GetGenericArgs(&frame, args), E_NOINTERFACE);
    EXPECT_TRUE(args.empty());
}

TEST(GetGenericArgsTest, ReturnsSuccessWhenEnumerationFails)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    frame.ilFrame2.typeParameters = {&intType};

    std::vector<std::string> args;
    frame.ilFrame2.enumerateTypeParametersResult = E_FAIL;
    EXPECT_EQ(GetGenericArgs(&frame, args), S_OK);
    EXPECT_TRUE(args.empty());

    frame.ilFrame2.enumerateTypeParametersResult = S_OK;
    frame.ilFrame2.typeEnum.nextResult = E_FAIL;
    EXPECT_EQ(GetGenericArgs(&frame, args), S_OK);
    EXPECT_TRUE(args.empty());
}

TEST(GetGenericArgsTest, PropagatesTypeResolutionFailureWithoutAddingEmptyArgument)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeFrame frame;
    FakeFunction function;
    SetUpFrame(frame, function, module, metadataImport);
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType unresolvableType;
    unresolvableType.elemType = ELEMENT_TYPE_CLASS;
    unresolvableType.getTypeResult = E_FAIL;
    frame.ilFrame2.typeParameters = {&intType, &unresolvableType};

    std::vector<std::string> args;
    EXPECT_EQ(GetGenericArgs(&frame, args), E_FAIL);
    ASSERT_EQ(args.size(), 1U);
    EXPECT_EQ(args.front(), "int");
}

// -----------------------------------------------------------------------------
// GetNativeAddress()
// -----------------------------------------------------------------------------

TEST(GetNativeAddressTest, MapsExactILOffsetToNativeAddress)
{
    constexpr CORDB_ADDRESS baseAddress = 0x1000;
    constexpr uint32_t mappedIlOffset = 5;
    constexpr uint32_t mappedNativeOffset = 0x20;
    constexpr uint32_t laterIlOffset = 10;
    constexpr uint32_t laterNativeOffset = 0x40;
    FakeCode code;
    code.address = baseAddress;
    code.ilToNativeMapping = {
        MakeMapping(0, 0),
        MakeMapping(mappedIlOffset, mappedNativeOffset),
        MakeMapping(laterIlOffset, laterNativeOffset),
    };
    FakeFunction function;
    function.pNativeCode = &code;

    CORDB_ADDRESS nativeAddress = 0;
    EXPECT_EQ(GetNativeAddress(&function, mappedIlOffset, nativeAddress), S_OK);
    EXPECT_EQ(nativeAddress, baseAddress + mappedNativeOffset);
}

TEST(GetNativeAddressTest, MapsToClosestPrecedingILBoundary)
{
    constexpr CORDB_ADDRESS baseAddress = 0x1000;
    constexpr uint32_t firstMappedIlOffset = 10;
    constexpr uint32_t firstNativeOffset = 0x20;
    constexpr uint32_t secondMappedIlOffset = 20;
    constexpr uint32_t secondNativeOffset = 0x40;
    FakeCode code;
    code.address = baseAddress;
    code.ilToNativeMapping = {
        MakeMapping(0, 0),
        MakeMapping(firstMappedIlOffset, firstNativeOffset),
        MakeMapping(secondMappedIlOffset, secondNativeOffset),
    };
    FakeFunction function;
    function.pNativeCode = &code;

    CORDB_ADDRESS nativeAddress = 0;
    EXPECT_EQ(GetNativeAddress(&function, 2, nativeAddress), S_OK);
    EXPECT_EQ(nativeAddress, baseAddress);
    EXPECT_EQ(GetNativeAddress(&function, 17, nativeAddress), S_OK);
    EXPECT_EQ(nativeAddress, baseAddress + firstNativeOffset);
    EXPECT_EQ(GetNativeAddress(&function, 25, nativeAddress), S_OK);
    EXPECT_EQ(nativeAddress, baseAddress + secondNativeOffset);
}

TEST(GetNativeAddressTest, SkipsRuntimeMappingMarkers)
{
    constexpr CORDB_ADDRESS baseAddress = 0x2000;
    constexpr uint32_t noMappingNativeOffset = 0x10;
    constexpr uint32_t prologNativeOffset = 0x20;
    constexpr uint32_t epilogNativeOffset = 0x30;
    constexpr uint32_t firstNativeOffset = 0x40;
    constexpr uint32_t secondIlOffset = 10;
    constexpr uint32_t secondNativeOffset = 0x50;
    FakeCode code;
    code.address = baseAddress;
    code.ilToNativeMapping = {
        MakeMapping(static_cast<uint32_t>(NO_MAPPING), noMappingNativeOffset),
        MakeMapping(static_cast<uint32_t>(PROLOG), prologNativeOffset),
        MakeMapping(static_cast<uint32_t>(EPILOG), epilogNativeOffset),
        MakeMapping(0, firstNativeOffset),
        MakeMapping(secondIlOffset, secondNativeOffset),
    };
    FakeFunction function;
    function.pNativeCode = &code;

    CORDB_ADDRESS nativeAddress = 0;
    EXPECT_EQ(GetNativeAddress(&function, 0, nativeAddress), S_OK);
    EXPECT_EQ(nativeAddress, baseAddress + firstNativeOffset);
    EXPECT_EQ(GetNativeAddress(&function, 5, nativeAddress), S_OK);
    EXPECT_EQ(nativeAddress, baseAddress + firstNativeOffset);
    EXPECT_EQ(GetNativeAddress(&function, secondIlOffset, nativeAddress), S_OK);
    EXPECT_EQ(nativeAddress, baseAddress + secondNativeOffset);
}

TEST(GetNativeAddressTest, FailsWithoutMappingData)
{
    constexpr CORDB_ADDRESS sentinelNativeAddress = 0x1234;
    FakeCode code;
    FakeFunction function;
    function.pNativeCode = &code;

    CORDB_ADDRESS nativeAddress = sentinelNativeAddress;
    EXPECT_EQ(GetNativeAddress(&function, 0, nativeAddress), E_FAIL);
    EXPECT_EQ(nativeAddress, 0U);
}

TEST(GetNativeAddressTest, FailsWithoutPrecedingBoundary)
{
    constexpr uint32_t mappedIlOffset = 10;
    constexpr uint32_t mappedNativeOffset = 0x20;
    constexpr CORDB_ADDRESS sentinelNativeAddress = 0x1234;
    FakeCode code;
    code.ilToNativeMapping = {MakeMapping(mappedIlOffset, mappedNativeOffset)};
    FakeFunction function;
    function.pNativeCode = &code;

    CORDB_ADDRESS nativeAddress = sentinelNativeAddress;
    EXPECT_EQ(GetNativeAddress(&function, 5, nativeAddress), E_FAIL);
    EXPECT_EQ(nativeAddress, 0U);
}

TEST(GetNativeAddressTest, RejectsNullFunctionAndLeavesOutputUntouched)
{
    constexpr CORDB_ADDRESS sentinelNativeAddress = 0x1234;
    CORDB_ADDRESS nativeAddress = sentinelNativeAddress;
    EXPECT_EQ(GetNativeAddress(static_cast<ICorDebugFunction *>(nullptr), 0, nativeAddress), E_INVALIDARG);
    EXPECT_EQ(nativeAddress, sentinelNativeAddress);
}

TEST(GetNativeAddressTest, PropagatesFailuresAndResetsOutput)
{
    constexpr CORDB_ADDRESS sentinelNativeAddress = 0x1234;
    constexpr uint32_t mappedNativeOffset = 0x10;
    FakeCode code;
    FakeFunction function;
    function.pNativeCode = &code;

    CORDB_ADDRESS nativeAddress = sentinelNativeAddress;
    function.getNativeCodeResult = E_FAIL;
    EXPECT_EQ(GetNativeAddress(&function, 0, nativeAddress), E_FAIL);
    EXPECT_EQ(nativeAddress, 0U);
    function.getNativeCodeResult = S_OK;

    nativeAddress = sentinelNativeAddress;
    code.getAddressResult = E_FAIL;
    EXPECT_EQ(GetNativeAddress(&function, 0, nativeAddress), E_FAIL);
    EXPECT_EQ(nativeAddress, 0U);
    code.getAddressResult = S_OK;

    nativeAddress = sentinelNativeAddress;
    code.ilToNativeMappingResult = E_FAIL;
    EXPECT_EQ(GetNativeAddress(&function, 0, nativeAddress), E_FAIL);
    EXPECT_EQ(nativeAddress, 0U);
    code.ilToNativeMappingResult = S_OK;

    code.ilToNativeMapping = {MakeMapping(0, mappedNativeOffset)};
    code.ilToNativeMappingFetchResult = E_FAIL;
    nativeAddress = sentinelNativeAddress;
    EXPECT_EQ(GetNativeAddress(&function, 0, nativeAddress), E_FAIL);
    EXPECT_EQ(nativeAddress, 0U);
}

// -----------------------------------------------------------------------------
// GetStateMachineKickoffMethod()
// -----------------------------------------------------------------------------

TEST(GetStateMachineKickoffMethodTest, FindsKickoffMethodByStateMachineAttribute)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef userType = metadataImport.AddTypeDef(W("Ns.C"));
    const mdTypeDef stateMachineType = metadataImport.AddNestedTypeDef(W("<Foo>d__1"), userType);
    const mdMethodDef moveNextMethod = metadataImport.AddMethodDef(stateMachineType, W("MoveNext"));
    const mdTypeRef attributeType =
        metadataImport.AddTypeRef(W("System.Runtime.CompilerServices.AsyncStateMachineAttribute"));
    const mdMemberRef attributeCtor = metadataImport.AddMemberRef(attributeType, W(".ctor"));
    const mdMethodDef otherMethod = metadataImport.AddMethodDef(userType, W("Other"));
    metadataImport.AddCustomAttribute(otherMethod, attributeCtor, MakeStringAttributeBlob("Ns.C+<Other>d__1"));
    const mdMethodDef kickoffMethod = metadataImport.AddMethodDef(userType, W("Foo"));
    metadataImport.AddCustomAttribute(kickoffMethod, attributeCtor, MakeStringAttributeBlob("Ns.C+<Foo>d__1"));
    metadataImport.AddMethodDef(userType, W("Later"));

    mdMethodDef kickoffToken = TokenFromRid(5, mdtMethodDef);
    EXPECT_EQ(GetStateMachineKickoffMethod(&module, moveNextMethod, kickoffToken), S_OK);
    EXPECT_EQ(kickoffToken, kickoffMethod);

    // The method enumeration stops at the kickoff method, so the methods that follow it are not checked.
    const std::vector<mdToken> expectedCheckedMethods{otherMethod, kickoffMethod};
    EXPECT_EQ(metadataImport.requestedAttributeObjects, expectedCheckedMethods);
}

TEST(GetStateMachineKickoffMethodTest, RejectsMethodNotNamedMoveNext)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef userType = metadataImport.AddTypeDef(W("Ns.C"));
    const mdTypeDef stateMachineType = metadataImport.AddNestedTypeDef(W("<Foo>d__1"), userType);
    const mdMethodDef methodDef = metadataImport.AddMethodDef(stateMachineType, W("Run"));

    mdMethodDef kickoffToken = TokenFromRid(5, mdtMethodDef);
    EXPECT_EQ(GetStateMachineKickoffMethod(&module, methodDef, kickoffToken), E_INVALIDARG);
    EXPECT_EQ(kickoffToken, mdMethodDefNil);
}

TEST(GetStateMachineKickoffMethodTest, FailsWithoutMatchingAsyncStateMachineAttribute)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef userType = metadataImport.AddTypeDef(W("Ns.C"));
    const mdTypeDef stateMachineType = metadataImport.AddNestedTypeDef(W("<Foo>d__1"), userType);
    const mdMethodDef moveNextMethod = metadataImport.AddMethodDef(stateMachineType, W("MoveNext"));
    const mdTypeRef attributeType =
        metadataImport.AddTypeRef(W("System.Runtime.CompilerServices.AsyncStateMachineAttribute"));
    const mdMemberRef attributeCtor = metadataImport.AddMemberRef(attributeType, W(".ctor"));
    const mdMethodDef wrongTextMethod = metadataImport.AddMethodDef(userType, W("Bar"));
    metadataImport.AddCustomAttribute(wrongTextMethod, attributeCtor, MakeStringAttributeBlob("Ns.C+<Bar>d__1"));
    const mdMethodDef malformedBlobMethod = metadataImport.AddMethodDef(userType, W("Baz"));
    metadataImport.AddCustomAttribute(malformedBlobMethod, attributeCtor, std::vector<uint8_t>{0x00});
    metadataImport.AddMethodDef(userType, W("Foo")); // No attribute on the method.

    mdMethodDef kickoffToken = TokenFromRid(5, mdtMethodDef);
    EXPECT_EQ(GetStateMachineKickoffMethod(&module, moveNextMethod, kickoffToken), E_FAIL);
    EXPECT_EQ(kickoffToken, mdMethodDefNil);
}

TEST(GetStateMachineKickoffMethodTest, FailsWhenStateMachineTypeIsNotNested)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef stateMachineType = metadataImport.AddTypeDef(W("<Foo>d__1"));
    const mdMethodDef moveNextMethod = metadataImport.AddMethodDef(stateMachineType, W("MoveNext"));

    mdMethodDef kickoffToken = TokenFromRid(5, mdtMethodDef);
    EXPECT_EQ(GetStateMachineKickoffMethod(&module, moveNextMethod, kickoffToken), E_FAIL);
    EXPECT_EQ(kickoffToken, mdMethodDefNil);
}

TEST(GetStateMachineKickoffMethodTest, PropagatesModuleAndMetadataFailures)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    const mdTypeDef userType = metadataImport.AddTypeDef(W("Ns.C"));
    const mdTypeDef stateMachineType = metadataImport.AddNestedTypeDef(W("<Foo>d__1"), userType);
    const mdMethodDef moveNextMethod = metadataImport.AddMethodDef(stateMachineType, W("MoveNext"));

    module.metaDataInterfaceResult = E_FAIL;
    mdMethodDef kickoffToken = TokenFromRid(5, mdtMethodDef);
    EXPECT_EQ(GetStateMachineKickoffMethod(&module, moveNextMethod, kickoffToken), E_FAIL);
    EXPECT_EQ(kickoffToken, mdMethodDefNil);
    module.metaDataInterfaceResult = S_OK;

    module.pMetaDataImport = nullptr;
    kickoffToken = TokenFromRid(5, mdtMethodDef);
    EXPECT_EQ(GetStateMachineKickoffMethod(&module, moveNextMethod, kickoffToken), E_NOINTERFACE);
    EXPECT_EQ(kickoffToken, mdMethodDefNil);
    module.pMetaDataImport = &metadataImport;

    kickoffToken = TokenFromRid(5, mdtMethodDef);
    EXPECT_EQ(GetStateMachineKickoffMethod(&module, TokenFromRid(9, mdtMethodDef), kickoffToken), E_INVALIDARG);
    EXPECT_EQ(kickoffToken, mdMethodDefNil);

    metadataImport.enumMethodsResult = E_FAIL;
    kickoffToken = TokenFromRid(5, mdtMethodDef);
    EXPECT_EQ(GetStateMachineKickoffMethod(&module, moveNextMethod, kickoffToken), E_FAIL);
    EXPECT_EQ(kickoffToken, mdMethodDefNil);
}

} // unnamed namespace
