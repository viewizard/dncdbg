// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Custom attribute readers of the metadata layer (src/metadata/attributes.cpp and src/metadata/attributes.h).
//
// HasAttribute() answers whether a metadata token has a custom attribute with the given name, and the overload
// with the `attrText` output reads the text argument of the attribute. GetDebuggerBrowsableAttributeState()
// reads the state of DebuggerBrowsableAttribute. HasDebuggerAttribute() reads the text argument of
// DebuggerTypeProxyAttribute or DebuggerDisplayAttribute applied to a type or a member, and
// HasAssemblyDebuggerAttribute() reads the text argument of an attribute that targets a type through a named
// argument.
//
// The custom attribute blobs are assembled in the tests from the ECMA-335 definitions (II.23.3), so the tests do
// not depend on precompiled fixtures. The metadata is served by MetadataTestUtil::FakeMetaDataImport.

#include "metadata/attributes.h"
#include "unittests/metadata/metadata_test_util.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

using DNCDbg::DebuggerAttribute;
using DNCDbg::DebuggerBrowsableState;
using DNCDbg::WSTRING;
using MetadataTestUtil::FakeMetaDataImport;

// -----------------------------------------------------------------------------
// Custom attribute blob format (ECMA-335 II.23.3)
// -----------------------------------------------------------------------------

// A custom attribute blob starts with the 2-byte prolog 0x0001, followed by the fixed arguments of the
// constructor and the number of named arguments.
constexpr uint8_t blobPrologLowByte = 0x01;
constexpr uint8_t blobPrologHighByte = 0x00;

// Limits and prefix markers of the compressed unsigned integer encoding (ECMA-335 II.23.2): 0xxxxxxx for one
// byte, 10xxxxxx xxxxxxxx for two bytes and 110xxxxx xxxxxxxx xxxxxxxx xxxxxxxx for four bytes.
constexpr uint32_t compressedUintMax1Byte = 0x7F;
constexpr uint32_t compressedUintMax2Byte = 0x3FFF;
constexpr uint8_t compressedUint2BytePrefix = 0x80;
constexpr uint8_t compressedUint4BytePrefix = 0xC0;

// Number of bits in a byte, and the mask that selects one byte of a value.
constexpr uint8_t bitsPerByte = 8;
constexpr uint32_t byteMask = 0xFF;

// The byte that encodes a null string in place of the length and the text of a SerString.
constexpr uint8_t nullStringSentinel = 0xFF;

// -----------------------------------------------------------------------------
// Custom attribute blob builders
// -----------------------------------------------------------------------------

// Appends the prolog of a custom attribute blob to `blob`.
void AppendBlobProlog(std::vector<uint8_t> &blob)
{
    blob.push_back(blobPrologLowByte);
    blob.push_back(blobPrologHighByte);
}

// Appends a compressed unsigned integer to `blob`.
void AppendCompressedUint(std::vector<uint8_t> &blob, uint32_t value)
{
    if (value <= compressedUintMax1Byte)
    {
        blob.push_back(static_cast<uint8_t>(value));
        return;
    }

    if (value <= compressedUintMax2Byte)
    {
        blob.push_back(static_cast<uint8_t>((value >> bitsPerByte) | compressedUint2BytePrefix));
        blob.push_back(static_cast<uint8_t>(value & byteMask));
        return;
    }

    blob.push_back(static_cast<uint8_t>((value >> (3 * bitsPerByte)) | compressedUint4BytePrefix));
    blob.push_back(static_cast<uint8_t>((value >> (2 * bitsPerByte)) & byteMask));
    blob.push_back(static_cast<uint8_t>((value >> bitsPerByte) & byteMask));
    blob.push_back(static_cast<uint8_t>(value & byteMask));
}

// Appends a 2-byte little-endian value to `blob`.
void AppendUint16LE(std::vector<uint8_t> &blob, uint16_t value)
{
    blob.push_back(static_cast<uint8_t>(value & byteMask));
    blob.push_back(static_cast<uint8_t>((value >> bitsPerByte) & byteMask));
}

// Appends a 4-byte little-endian value to `blob`.
void AppendUint32LE(std::vector<uint8_t> &blob, uint32_t value)
{
    blob.push_back(static_cast<uint8_t>(value & byteMask));
    blob.push_back(static_cast<uint8_t>((value >> bitsPerByte) & byteMask));
    blob.push_back(static_cast<uint8_t>((value >> (2 * bitsPerByte)) & byteMask));
    blob.push_back(static_cast<uint8_t>((value >> (3 * bitsPerByte)) & byteMask));
}

// Appends a SerString (a compressed length followed by the UTF-8 text) to `blob`.
void AppendSerString(std::vector<uint8_t> &blob, std::string_view text)
{
    AppendCompressedUint(blob, static_cast<uint32_t>(text.size()));
    blob.insert(blob.end(), text.begin(), text.end());
}

// Builds the blob of an attribute whose constructor takes a single string argument and that has no named
// arguments, for example DebuggerTypeProxyAttribute or DebuggerDisplayAttribute.
std::vector<uint8_t> MakeStringAttributeBlob(std::string_view text)
{
    std::vector<uint8_t> blob;
    AppendBlobProlog(blob);
    AppendSerString(blob, text);
    AppendUint16LE(blob, 0); // Named arguments count.

    return blob;
}

// Builds the blob of DebuggerBrowsableAttribute. The state is a C# enum with the default int underlying type, so the
// blob holds the prolog, the 4-byte state value and the named arguments count.
std::vector<uint8_t> MakeBrowsableAttributeBlob(uint32_t state)
{
    std::vector<uint8_t> blob;
    AppendBlobProlog(blob);
    AppendUint32LE(blob, state);
    AppendUint16LE(blob, 0); // Named arguments count.

    return blob;
}

// Appends a named argument to `blob`: the kind of the argument, its serialization type, its name and its value.
void AppendNamedArgument(std::vector<uint8_t> &blob, CorSerializationType namedArgumentKind,
                         CorSerializationType serializationType, std::string_view argumentName,
                         std::string_view argumentValue)
{
    blob.push_back(static_cast<uint8_t>(namedArgumentKind));
    blob.push_back(static_cast<uint8_t>(serializationType));
    AppendSerString(blob, argumentName);
    AppendSerString(blob, argumentValue);
}

// Builds the blob of an assembly level debugger attribute: the constructor string argument `text` and one named
// argument of the given kind and serialization type.
std::vector<uint8_t> MakeAssemblyAttributeBlob(std::string_view text, CorSerializationType namedArgumentKind,
                                               CorSerializationType serializationType, std::string_view argumentName,
                                               std::string_view argumentValue)
{
    std::vector<uint8_t> blob;
    AppendBlobProlog(blob);
    AppendSerString(blob, text);
    AppendUint16LE(blob, 1); // One named argument.
    AppendNamedArgument(blob, namedArgumentKind, serializationType, argumentName, argumentValue);

    return blob;
}

// -----------------------------------------------------------------------------
// Metadata helpers
// -----------------------------------------------------------------------------

// Full names of the custom attributes that the tests apply to the objects. The names are returned by functions
// instead of being global constants, so the initialization is deferred until the first use.
const WSTRING &HiddenAttributeName()
{
    static const WSTRING name = W("System.Diagnostics.DebuggerHiddenAttribute");
    return name;
}

const WSTRING &NonUserCodeAttributeName()
{
    static const WSTRING name = W("System.Diagnostics.DebuggerNonUserCodeAttribute");
    return name;
}

const WSTRING &BrowsableAttributeName()
{
    static const WSTRING name = W("System.Diagnostics.DebuggerBrowsableAttribute");
    return name;
}

const WSTRING &TypeProxyAttributeName()
{
    static const WSTRING name = W("System.Diagnostics.DebuggerTypeProxyAttribute");
    return name;
}

const WSTRING &DisplayAttributeName()
{
    static const WSTRING name = W("System.Diagnostics.DebuggerDisplayAttribute");
    return name;
}

const WSTRING &AsyncStateMachineAttributeName()
{
    static const WSTRING name = W("System.Runtime.CompilerServices.AsyncStateMachineAttribute");
    return name;
}

// The token of the object that the tests attach custom attributes to, and the token of another object.
constexpr mdToken objectToken = TokenFromRid(1U, mdtTypeDef);
constexpr mdToken otherObjectToken = TokenFromRid(2U, mdtTypeDef);

// Number of the custom attributes that the metadata layer requests per enumeration call.
constexpr size_t customAttributeBatchSize = 8;

// Adds a type reference with the given name and a member reference for its ".ctor" constructor to the metadata
// import, and returns the token of the constructor. The token of the constructor is the attribute type token that
// a custom attribute stores, and its display name is the attribute type name followed by "..ctor", because the
// name of the member is appended after the type name.
mdMemberRef AddAttributeCtor(FakeMetaDataImport &metadataImport, const WSTRING &attributeTypeName)
{
    const mdTypeRef attrTypeToken = metadataImport.AddTypeRef(attributeTypeName);
    return metadataImport.AddMemberRef(attrTypeToken, W(".ctor"));
}

// Adds an attribute with the given type name and blob to the object `objectToken` of `metadataImport`.
void AddAttribute(FakeMetaDataImport &metadataImport, const WSTRING &attributeTypeName, std::vector<uint8_t> blob)
{
    const mdMemberRef ctorToken = AddAttributeCtor(metadataImport, attributeTypeName);
    metadataImport.AddCustomAttribute(objectToken, ctorToken, std::move(blob));
}

// -----------------------------------------------------------------------------
// DebuggerAttribute names and enum values
// -----------------------------------------------------------------------------

TEST(DebuggerAttributeTest, SimpleAttributesUseFullTypeNames)
{
    EXPECT_EQ(DebuggerAttribute::GetNonUserCode(), W("System.Diagnostics.DebuggerNonUserCodeAttribute"));
    EXPECT_EQ(DebuggerAttribute::GetStepThrough(), W("System.Diagnostics.DebuggerStepThroughAttribute"));
    EXPECT_EQ(DebuggerAttribute::GetHidden(), W("System.Diagnostics.DebuggerHiddenAttribute"));
    EXPECT_EQ(DebuggerAttribute::GetDebuggerBrowsable(), W("System.Diagnostics.DebuggerBrowsableAttribute"));
    EXPECT_EQ(DebuggerAttribute::GetStackTraceHidden(), W("System.Diagnostics.StackTraceHiddenAttribute"));
    EXPECT_EQ(DebuggerAttribute::GetAsyncStateMachine(),
              W("System.Runtime.CompilerServices.AsyncStateMachineAttribute"));
}

TEST(DebuggerAttributeTest, DisplayAttributesUseConstructorNames)
{
    // The display attributes are compared with the full name of the attribute constructor, so the reader matches
    // the attributes of a token regardless of the metadata table that declares the attribute type.
    EXPECT_EQ(DebuggerAttribute::TypeProxy, "System.Diagnostics.DebuggerTypeProxyAttribute..ctor");
    EXPECT_EQ(DebuggerAttribute::Display, "System.Diagnostics.DebuggerDisplayAttribute..ctor");
}

TEST(DebuggerAttributeTest, BrowsableStateValuesMatchDotNet)
{
    // The values are the members of System.Diagnostics.DebuggerBrowsableState.
    EXPECT_EQ(static_cast<uint32_t>(DebuggerBrowsableState::Never), 0U);
    EXPECT_EQ(static_cast<uint32_t>(DebuggerBrowsableState::Expanded), 1U);
    EXPECT_EQ(static_cast<uint32_t>(DebuggerBrowsableState::Collapsed), 2U);
    EXPECT_EQ(static_cast<uint32_t>(DebuggerBrowsableState::RootHidden), 3U);
}

// -----------------------------------------------------------------------------
// HasAttribute() with a single attribute name
// -----------------------------------------------------------------------------

TEST(HasAttributeTest, ReturnsTrueWhenAttributeExists)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, HiddenAttributeName(), {});

    EXPECT_TRUE(DNCDbg::HasAttribute(&metadataImport, objectToken, HiddenAttributeName()));
}

TEST(HasAttributeTest, ReturnsFalseWhenAttributeDoesNotExist)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, HiddenAttributeName(), {});

    EXPECT_FALSE(DNCDbg::HasAttribute(&metadataImport, objectToken, NonUserCodeAttributeName()));
}

TEST(HasAttributeTest, ReturnsFalseWhenObjectHasNoAttributes)
{
    FakeMetaDataImport metadataImport;

    EXPECT_FALSE(DNCDbg::HasAttribute(&metadataImport, objectToken, HiddenAttributeName()));
}

TEST(HasAttributeTest, ChecksAttributesOfTheGivenTokenOnly)
{
    FakeMetaDataImport metadataImport;
    const mdMemberRef hiddenCtor = AddAttributeCtor(metadataImport, HiddenAttributeName());
    metadataImport.AddCustomAttribute(otherObjectToken, hiddenCtor, {});

    EXPECT_FALSE(DNCDbg::HasAttribute(&metadataImport, objectToken, HiddenAttributeName()));
    EXPECT_TRUE(DNCDbg::HasAttribute(&metadataImport, otherObjectToken, HiddenAttributeName()));
}

TEST(HasAttributeTest, FindsAttributeAmongSeveral)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, NonUserCodeAttributeName(), {});
    AddAttribute(metadataImport, HiddenAttributeName(), {});
    AddAttribute(metadataImport, DisplayAttributeName(), {});

    EXPECT_TRUE(DNCDbg::HasAttribute(&metadataImport, objectToken, HiddenAttributeName()));
    EXPECT_FALSE(DNCDbg::HasAttribute(&metadataImport, objectToken, BrowsableAttributeName()));
}

// -----------------------------------------------------------------------------
// HasAttribute() with a list of attribute names
// -----------------------------------------------------------------------------

TEST(HasAnyAttributeTest, ReturnsFalseForEmptyNameList)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, HiddenAttributeName(), {});

    const std::vector<WSTRING> attrNames;
    EXPECT_FALSE(DNCDbg::HasAttribute(&metadataImport, objectToken, attrNames));
    EXPECT_TRUE(metadataImport.requestedAttributeNames.empty());
}

TEST(HasAnyAttributeTest, ReturnsTrueOnFirstMatchingName)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, HiddenAttributeName(), {});

    const std::vector<WSTRING> attrNames{HiddenAttributeName(), NonUserCodeAttributeName()};
    EXPECT_TRUE(DNCDbg::HasAttribute(&metadataImport, objectToken, attrNames));

    // The lookup stops at the first matching name, so the rest of the list is not requested.
    const std::vector<WSTRING> expectedRequests{HiddenAttributeName()};
    EXPECT_EQ(metadataImport.requestedAttributeNames, expectedRequests);
}

TEST(HasAnyAttributeTest, ReturnsTrueOnLastMatchingName)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, HiddenAttributeName(), {});

    const std::vector<WSTRING> attrNames{NonUserCodeAttributeName(), HiddenAttributeName()};
    EXPECT_TRUE(DNCDbg::HasAttribute(&metadataImport, objectToken, attrNames));
    EXPECT_EQ(metadataImport.requestedAttributeNames, attrNames);
}

TEST(HasAnyAttributeTest, ReturnsFalseWhenNoNameMatches)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, HiddenAttributeName(), {});

    const std::vector<WSTRING> attrNames{NonUserCodeAttributeName(), BrowsableAttributeName()};
    EXPECT_FALSE(DNCDbg::HasAttribute(&metadataImport, objectToken, attrNames));

    // Every name of the list was requested before the call returned false.
    EXPECT_EQ(metadataImport.requestedAttributeNames, attrNames);
}

// -----------------------------------------------------------------------------
// HasAttribute() that reads the string argument of the attribute
// -----------------------------------------------------------------------------

TEST(HasAttributeTextTest, ReadsStringArgument)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, AsyncStateMachineAttributeName(),
                 MakeStringAttributeBlob("Ns.Program+<RunAsync>d__1"));

    std::string attrText = "previous";
    EXPECT_TRUE(DNCDbg::HasAttribute(&metadataImport, objectToken, AsyncStateMachineAttributeName(), attrText));
    EXPECT_EQ(attrText, "Ns.Program+<RunAsync>d__1");
}

TEST(HasAttributeTextTest, ReadsStringsOfAnyEncodedLength)
{
    // String lengths at the boundaries of the compressed unsigned integer encodings: the empty string, the
    // longest one-byte and two-byte strings, and the shortest strings that need more bytes.
    const std::vector<size_t> lengths = {
        0, 1, compressedUintMax1Byte, compressedUintMax1Byte + 1, compressedUintMax2Byte, compressedUintMax2Byte + 1,
    };

    for (const size_t length : lengths)
    {
        const std::string text(length, 'a');
        FakeMetaDataImport metadataImport;
        AddAttribute(metadataImport, AsyncStateMachineAttributeName(), MakeStringAttributeBlob(text));

        std::string attrText;
        ASSERT_TRUE(DNCDbg::HasAttribute(&metadataImport, objectToken, AsyncStateMachineAttributeName(), attrText))
            << "length: " << length;
        EXPECT_EQ(attrText.size(), length);
        EXPECT_EQ(attrText, text);
    }
}

TEST(HasAttributeTextTest, ReadsMultiByteUtf8Text)
{
    // The text of the attribute is stored as UTF-8 and the reader returns it without conversion.
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, AsyncStateMachineAttributeName(), MakeStringAttributeBlob("Состояние"));

    std::string attrText;
    ASSERT_TRUE(DNCDbg::HasAttribute(&metadataImport, objectToken, AsyncStateMachineAttributeName(), attrText));
    EXPECT_EQ(attrText, "Состояние");
}

TEST(HasAttributeTextTest, ReadsTextWithoutNamedArgumentsCount)
{
    // The reader does not need the named arguments count, so a blob that ends right after the string is accepted
    // as well.
    std::vector<uint8_t> blob;
    AppendBlobProlog(blob);
    AppendSerString(blob, "Ns.StateMachine");

    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, AsyncStateMachineAttributeName(), blob);

    std::string attrText;
    EXPECT_TRUE(DNCDbg::HasAttribute(&metadataImport, objectToken, AsyncStateMachineAttributeName(), attrText));
    EXPECT_EQ(attrText, "Ns.StateMachine");
}

TEST(HasAttributeTextTest, ClearsTextWhenAttributeDoesNotExist)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, HiddenAttributeName(), MakeStringAttributeBlob("Text"));

    std::string attrText = "previous";
    EXPECT_FALSE(DNCDbg::HasAttribute(&metadataImport, objectToken, AsyncStateMachineAttributeName(), attrText));
    EXPECT_TRUE(attrText.empty());
}

TEST(HasAttributeTextTest, RejectsTruncatedBlobs)
{
    // Every blob that ends before the text is complete is rejected, and the text output is cleared.
    std::vector<uint8_t> validBlob;
    AppendBlobProlog(validBlob);
    AppendSerString(validBlob, "Ns.StateMachine");

    for (size_t blobSize = 0; blobSize < validBlob.size(); ++blobSize)
    {
        const std::vector<uint8_t> blob(validBlob.cbegin(), validBlob.cbegin() + static_cast<std::ptrdiff_t>(blobSize));
        FakeMetaDataImport metadataImport;
        AddAttribute(metadataImport, AsyncStateMachineAttributeName(), blob);

        std::string attrText = "previous";
        EXPECT_FALSE(DNCDbg::HasAttribute(&metadataImport, objectToken, AsyncStateMachineAttributeName(), attrText))
            << "blob size: " << blobSize;
        EXPECT_TRUE(attrText.empty()) << "blob size: " << blobSize;
    }
}

TEST(HasAttributeTextTest, RejectsMalformedBlobs)
{
    // Each blob is malformed in the way that the trailing comment describes.
    const std::vector<std::vector<uint8_t>> malformedBlobs = {
        {0x00, 0x00},                         // Wrong prolog.
        {0x02, 0x00},                         // Wrong prolog.
        {0x01, 0x01},                         // Wrong prolog.
        {0x01, 0x00, 0x80},                   // Truncated two-byte string length.
        {0x01, 0x00, 0xC0, 0x00, 0x40},       // Truncated four-byte string length.
        {0x01, 0x00, 0xE0, 0x01},             // Invalid string length prefix, truncated.
        {0x01, 0x00, 0xE0, 0x01, 0x02, 0x03}, // Invalid string length prefix.
        {0x01, 0x00, 0x05, 'a', 'b'},         // The declared string length exceeds the rest of the blob.
        {0x01, 0x00, 0xC0, 0x00, 0x40, 0x00}, // A four-byte length likewise declares a string that does not fit.
        {0x01, 0x00, 0xFF},                   // Null string sentinel, the text is not available.
    };

    for (const std::vector<uint8_t> &blob : malformedBlobs)
    {
        FakeMetaDataImport metadataImport;
        AddAttribute(metadataImport, AsyncStateMachineAttributeName(), blob);

        std::string attrText = "previous";
        EXPECT_FALSE(DNCDbg::HasAttribute(&metadataImport, objectToken, AsyncStateMachineAttributeName(), attrText))
            << "blob: " << ::testing::PrintToString(blob);
        EXPECT_TRUE(attrText.empty()) << "blob: " << ::testing::PrintToString(blob);
    }
}

// -----------------------------------------------------------------------------
// GetDebuggerBrowsableAttributeState()
// -----------------------------------------------------------------------------

TEST(GetDebuggerBrowsableAttributeStateTest, ReturnsCollapsedWhenAttributeDoesNotExist)
{
    FakeMetaDataImport metadataImport;

    EXPECT_EQ(DNCDbg::GetDebuggerBrowsableAttributeState(&metadataImport, objectToken),
              DebuggerBrowsableState::Collapsed);
}

TEST(GetDebuggerBrowsableAttributeStateTest, ReadsStateOfBrowsableAttribute)
{
    const std::vector<DebuggerBrowsableState> states = {
        DebuggerBrowsableState::Never,
        DebuggerBrowsableState::Expanded,
        DebuggerBrowsableState::Collapsed,
        DebuggerBrowsableState::RootHidden,
    };

    for (const DebuggerBrowsableState state : states)
    {
        FakeMetaDataImport metadataImport;
        AddAttribute(metadataImport, BrowsableAttributeName(),
                     MakeBrowsableAttributeBlob(static_cast<uint32_t>(state)));

        EXPECT_EQ(DNCDbg::GetDebuggerBrowsableAttributeState(&metadataImport, objectToken), state)
            << "state: " << static_cast<uint32_t>(state);
    }
}

TEST(GetDebuggerBrowsableAttributeStateTest, ReturnsUnknownStateValueUnchanged)
{
    // The reader casts the stored value to DebuggerBrowsableState without validating it, so a value that is not
    // a member of the enum is returned unchanged.
    constexpr uint32_t unknownState = 4;
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, BrowsableAttributeName(), MakeBrowsableAttributeBlob(unknownState));

    const uint32_t state =
        static_cast<uint32_t>(DNCDbg::GetDebuggerBrowsableAttributeState(&metadataImport, objectToken));
    EXPECT_EQ(state, unknownState);
}

TEST(GetDebuggerBrowsableAttributeStateTest, ChecksAttributeOfTheGivenTokenOnly)
{
    FakeMetaDataImport metadataImport;
    const mdMemberRef browsableCtor = AddAttributeCtor(metadataImport, BrowsableAttributeName());
    metadataImport.AddCustomAttribute(
        otherObjectToken, browsableCtor,
        MakeBrowsableAttributeBlob(static_cast<uint32_t>(DebuggerBrowsableState::RootHidden)));

    EXPECT_EQ(DNCDbg::GetDebuggerBrowsableAttributeState(&metadataImport, objectToken),
              DebuggerBrowsableState::Collapsed);
    EXPECT_EQ(DNCDbg::GetDebuggerBrowsableAttributeState(&metadataImport, otherObjectToken),
              DebuggerBrowsableState::RootHidden);
}

TEST(GetDebuggerBrowsableAttributeStateTest, ReturnsCollapsedForBlobOfWrongSize)
{
    // The blob of DebuggerBrowsableAttribute has a fixed size (the prolog, the 4-byte state value and the named
    // arguments count), so every other blob size is rejected.
    const std::vector<uint8_t> validBlob =
        MakeBrowsableAttributeBlob(static_cast<uint32_t>(DebuggerBrowsableState::RootHidden));

    for (size_t blobSize = 0; blobSize <= 2 * validBlob.size(); ++blobSize)
    {
        if (blobSize == validBlob.size())
        {
            continue; // A blob of the valid size is checked by the state value tests.
        }

        // The blob is cut or padded with zero bytes to the tested size.
        std::vector<uint8_t> blob(blobSize, 0);
        std::copy_n(validBlob.cbegin(), std::min(blobSize, validBlob.size()), blob.begin());

        FakeMetaDataImport metadataImport;
        AddAttribute(metadataImport, BrowsableAttributeName(), blob);

        EXPECT_EQ(DNCDbg::GetDebuggerBrowsableAttributeState(&metadataImport, objectToken),
                  DebuggerBrowsableState::Collapsed)
            << "blob size: " << blobSize;
    }
}

TEST(GetDebuggerBrowsableAttributeStateTest, ReturnsCollapsedForBlobWithWrongProlog)
{
    constexpr uint8_t wrongPrologByte = 0x02;
    const std::vector<uint8_t> validBlob =
        MakeBrowsableAttributeBlob(static_cast<uint32_t>(DebuggerBrowsableState::RootHidden));

    for (const size_t prologByteIndex : {size_t{0}, size_t{1}})
    {
        std::vector<uint8_t> blob = validBlob;
        blob.at(prologByteIndex) = wrongPrologByte;

        FakeMetaDataImport metadataImport;
        AddAttribute(metadataImport, BrowsableAttributeName(), blob);

        EXPECT_EQ(DNCDbg::GetDebuggerBrowsableAttributeState(&metadataImport, objectToken),
                  DebuggerBrowsableState::Collapsed)
            << "prolog byte: " << prologByteIndex;
    }
}

// -----------------------------------------------------------------------------
// HasDebuggerAttribute()
// -----------------------------------------------------------------------------

TEST(HasDebuggerAttributeTest, ReadsTypeProxyText)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, TypeProxyAttributeName(), MakeStringAttributeBlob("Ns.MyTypeProxy"));

    std::string output = "previous";
    EXPECT_TRUE(DNCDbg::HasDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::TypeProxy, output));
    EXPECT_EQ(output, "Ns.MyTypeProxy");
}

TEST(HasDebuggerAttributeTest, ReadsDisplayText)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, DisplayAttributeName(), MakeStringAttributeBlob("Count = {Count}"));

    std::string output = "previous";
    EXPECT_TRUE(DNCDbg::HasDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::Display, output));
    EXPECT_EQ(output, "Count = {Count}");
}

TEST(HasDebuggerAttributeTest, ReadsEmptyText)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, DisplayAttributeName(), MakeStringAttributeBlob(""));

    std::string output = "previous";
    EXPECT_TRUE(DNCDbg::HasDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::Display, output));
    EXPECT_TRUE(output.empty());
}

TEST(HasDebuggerAttributeTest, SkipsAttributeOfAnotherType)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, DisplayAttributeName(), MakeStringAttributeBlob("Display text"));
    AddAttribute(metadataImport, TypeProxyAttributeName(), MakeStringAttributeBlob("Proxy text"));

    std::string output;
    EXPECT_TRUE(DNCDbg::HasDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::TypeProxy, output));
    EXPECT_EQ(output, "Proxy text");
    EXPECT_EQ(metadataImport.requestedCustomAttributes.size(), 2U);
}

TEST(HasDebuggerAttributeTest, SkipsAttributeWithNamedArguments)
{
    // A debugger attribute with named arguments is not used: the reader accepts only the attributes that have
    // no named arguments.
    std::vector<uint8_t> blob;
    AppendBlobProlog(blob);
    AppendSerString(blob, "Count = {Count}");
    AppendUint16LE(blob, 1); // One named argument.

    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, DisplayAttributeName(), blob);

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::HasDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::Display, output));
    EXPECT_TRUE(output.empty());
}

TEST(HasDebuggerAttributeTest, SkipsAttributeWithMalformedBlob)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, TypeProxyAttributeName(), {0x01}); // Truncated prolog.
    AddAttribute(metadataImport, TypeProxyAttributeName(), MakeStringAttributeBlob("Proxy text"));

    std::string output;
    EXPECT_TRUE(DNCDbg::HasDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::TypeProxy, output));
    EXPECT_EQ(output, "Proxy text");
    EXPECT_EQ(metadataImport.requestedCustomAttributes.size(), 2U);
}

TEST(HasDebuggerAttributeTest, ClearsOutputWhenAttributeNotFound)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, DisplayAttributeName(), MakeStringAttributeBlob("Display text"));

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::HasDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::TypeProxy, output));
    EXPECT_TRUE(output.empty());
}

TEST(HasDebuggerAttributeTest, ChecksAttributesOfTheGivenTokenOnly)
{
    FakeMetaDataImport metadataImport;
    const mdMemberRef typeProxyCtor = AddAttributeCtor(metadataImport, TypeProxyAttributeName());
    metadataImport.AddCustomAttribute(otherObjectToken, typeProxyCtor, MakeStringAttributeBlob("Proxy text"));

    std::string output;
    EXPECT_FALSE(DNCDbg::HasDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::TypeProxy, output));
    EXPECT_TRUE(DNCDbg::HasDebuggerAttribute(&metadataImport, otherObjectToken, DebuggerAttribute::TypeProxy, output));
    EXPECT_EQ(output, "Proxy text");
}

TEST(HasDebuggerAttributeTest, SkipsAttributeWhoseTypeIsUnknown)
{
    // The type token of the attribute is the nil token, so the display name of the attribute cannot be resolved
    // and the attribute is skipped.
    FakeMetaDataImport metadataImport;
    metadataImport.AddCustomAttribute(objectToken, mdTokenNil, MakeStringAttributeBlob("Unused text"));
    AddAttribute(metadataImport, TypeProxyAttributeName(), MakeStringAttributeBlob("Proxy text"));

    std::string output;
    EXPECT_TRUE(DNCDbg::HasDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::TypeProxy, output));
    EXPECT_EQ(output, "Proxy text");
    EXPECT_EQ(metadataImport.requestedCustomAttributes.size(), 2U);
}

TEST(HasDebuggerAttributeTest, SkipsAttributeWhoseTypeNameCannotBeRead)
{
    // The type token of the attribute constructor is a type reference that the metadata does not declare, so the
    // display name of the attribute cannot be resolved and the attribute is skipped.
    FakeMetaDataImport metadataImport;
    const mdTypeRef unknownTypeToken = TokenFromRid(1U, mdtTypeRef);
    const mdMemberRef ctorToken = metadataImport.AddMemberRef(unknownTypeToken, W(".ctor"));
    metadataImport.AddCustomAttribute(objectToken, ctorToken, MakeStringAttributeBlob("Unused text"));

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::HasDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::TypeProxy, output));
    EXPECT_TRUE(output.empty());
    EXPECT_EQ(metadataImport.requestedCustomAttributes.size(), 1U);
}

TEST(HasDebuggerAttributeTest, FailsWhenCustomAttributePropsCannotBeRead)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, TypeProxyAttributeName(), MakeStringAttributeBlob("Proxy text"));
    metadataImport.getCustomAttributePropsResult = E_FAIL;

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::HasDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::TypeProxy, output));
    EXPECT_TRUE(output.empty());
}

TEST(HasDebuggerAttributeTest, FailsWhenAttributeEnumerationFails)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, TypeProxyAttributeName(), MakeStringAttributeBlob("Proxy text"));
    metadataImport.enumCustomAttributesResult = E_FAIL;

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::HasDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::TypeProxy, output));
    EXPECT_TRUE(output.empty());
}

TEST(HasDebuggerAttributeTest, ReadsAttributeOfLaterEnumerationBatch)
{
    // The metadata layer reads the custom attributes of a token in batches, so the matching attribute may be in a
    // batch after the first one.
    FakeMetaDataImport metadataImport;
    for (size_t i = 0; i < customAttributeBatchSize; ++i)
    {
        AddAttribute(metadataImport, DisplayAttributeName(), MakeStringAttributeBlob("Display text"));
    }
    AddAttribute(metadataImport, TypeProxyAttributeName(), MakeStringAttributeBlob("Proxy text"));

    std::string output;
    EXPECT_TRUE(DNCDbg::HasDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::TypeProxy, output));
    EXPECT_EQ(output, "Proxy text");
    EXPECT_EQ(metadataImport.requestedCustomAttributes.size(), customAttributeBatchSize + 1);
}

TEST(HasDebuggerAttributeTest, StopsEnumerationAtMatchingAttribute)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, TypeProxyAttributeName(), MakeStringAttributeBlob("First proxy"));
    AddAttribute(metadataImport, TypeProxyAttributeName(), MakeStringAttributeBlob("Second proxy"));

    std::string output;
    EXPECT_TRUE(DNCDbg::HasDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::TypeProxy, output));
    EXPECT_EQ(output, "First proxy");

    // The attributes after the matching one are not read.
    EXPECT_EQ(metadataImport.requestedCustomAttributes.size(), 1U);
}

TEST(HasDebuggerAttributeTest, ReadsAttributeDefinedInTheModule)
{
    // The attribute type is a type definition of the module and the attribute type token is its constructor
    // method, so the display name of the attribute is built from the type definition name and the member name.
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(TypeProxyAttributeName());
    const mdMethodDef ctorToken = metadataImport.AddMethodDef(typeDef, W(".ctor"));
    metadataImport.AddCustomAttribute(objectToken, ctorToken, MakeStringAttributeBlob("Proxy text"));

    std::string output;
    EXPECT_TRUE(DNCDbg::HasDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::TypeProxy, output));
    EXPECT_EQ(output, "Proxy text");
}

TEST(HasDebuggerAttributeTest, RejectsTruncatedBlobs)
{
    // Every blob that ends before the named arguments count is complete is rejected, and the text output is
    // cleared.
    const std::vector<uint8_t> validBlob = MakeStringAttributeBlob("MyProxy");

    for (size_t blobSize = 0; blobSize < validBlob.size(); ++blobSize)
    {
        const std::vector<uint8_t> blob(validBlob.cbegin(), validBlob.cbegin() + static_cast<std::ptrdiff_t>(blobSize));
        FakeMetaDataImport metadataImport;
        AddAttribute(metadataImport, TypeProxyAttributeName(), blob);

        std::string output = "previous";
        EXPECT_FALSE(DNCDbg::HasDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::TypeProxy, output))
            << "blob size: " << blobSize;
        EXPECT_TRUE(output.empty()) << "blob size: " << blobSize;
    }
}

// -----------------------------------------------------------------------------
// HasAssemblyDebuggerAttribute()
// -----------------------------------------------------------------------------

// The name of the type that the assembly level debugger attributes of the tests target.
constexpr std::string_view targetTypeName = "Ns.TargetType";

TEST(HasAssemblyDebuggerAttributeTest, ReadsNamedArgumentOfFieldOrProperty)
{
    struct NamedArgumentCase
    {
        CorSerializationType kind;
        CorSerializationType type;
        std::string_view name;
    };

    // The named argument that targets a type is either a field or a property, and its name is
    // "TargetTypeName" for a string or "Target" for a type.
    const std::vector<NamedArgumentCase> cases = {
        {SERIALIZATION_TYPE_FIELD, SERIALIZATION_TYPE_STRING, "TargetTypeName"},
        {SERIALIZATION_TYPE_PROPERTY, SERIALIZATION_TYPE_STRING, "TargetTypeName"},
        {SERIALIZATION_TYPE_FIELD, SERIALIZATION_TYPE_TYPE, "Target"},
        {SERIALIZATION_TYPE_PROPERTY, SERIALIZATION_TYPE_TYPE, "Target"},
    };

    for (const NamedArgumentCase &testCase : cases)
    {
        const std::vector<uint8_t> blob =
            MakeAssemblyAttributeBlob("Test class i={i}", testCase.kind, testCase.type, testCase.name, targetTypeName);
        FakeMetaDataImport metadataImport;
        AddAttribute(metadataImport, DisplayAttributeName(), blob);

        std::string output = "previous";
        EXPECT_TRUE(DNCDbg::HasAssemblyDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::Display,
                                                         std::string(targetTypeName), output))
            << testCase.name;
        EXPECT_EQ(output, "Test class i={i}") << testCase.name;
    }
}

TEST(HasAssemblyDebuggerAttributeTest, RejectsTargetOfAnotherType)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, DisplayAttributeName(),
                 MakeAssemblyAttributeBlob("Test class i={i}", SERIALIZATION_TYPE_FIELD, SERIALIZATION_TYPE_STRING,
                                           "TargetTypeName", "Ns.OtherType"));

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::HasAssemblyDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::Display,
                                                      std::string(targetTypeName), output));
    EXPECT_TRUE(output.empty());
}

TEST(HasAssemblyDebuggerAttributeTest, RejectsInvalidNamedArgumentKind)
{
    // The kind of a named argument is either a field or a property, so the tagged object kind is rejected.
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, DisplayAttributeName(),
                 MakeAssemblyAttributeBlob("Test class i={i}", SERIALIZATION_TYPE_TAGGED_OBJECT,
                                           SERIALIZATION_TYPE_STRING, "TargetTypeName", targetTypeName));

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::HasAssemblyDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::Display,
                                                      std::string(targetTypeName), output));
    EXPECT_TRUE(output.empty());
}

TEST(HasAssemblyDebuggerAttributeTest, RejectsUnsupportedSerializationType)
{
    // The target type is named by a string or serialized as a type, so other serialization types are rejected.
    const std::vector<CorSerializationType> types = {
        SERIALIZATION_TYPE_BOOLEAN,
        SERIALIZATION_TYPE_I4,
        SERIALIZATION_TYPE_TAGGED_OBJECT,
    };

    for (const CorSerializationType type : types)
    {
        const std::vector<uint8_t> blob =
            MakeAssemblyAttributeBlob("Test class i={i}", SERIALIZATION_TYPE_FIELD, type, "Target", targetTypeName);
        FakeMetaDataImport metadataImport;
        AddAttribute(metadataImport, DisplayAttributeName(), blob);

        std::string output = "previous";
        EXPECT_FALSE(DNCDbg::HasAssemblyDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::Display,
                                                          std::string(targetTypeName), output))
            << "serialization type: " << static_cast<uint32_t>(type);
        EXPECT_TRUE(output.empty());
    }
}

TEST(HasAssemblyDebuggerAttributeTest, RejectsSerializationTypeThatDoesNotMatchArgumentName)
{
    struct MismatchCase
    {
        CorSerializationType type;
        std::string_view name;
    };

    // "TargetTypeName" holds a string and "Target" holds a type, so a named argument whose name and serialization
    // type disagree is rejected, as is a named argument with an unrelated name.
    const std::vector<MismatchCase> cases = {
        {SERIALIZATION_TYPE_STRING, "Target"},
        {SERIALIZATION_TYPE_TYPE, "TargetTypeName"},
        {SERIALIZATION_TYPE_STRING, "Type"},
        {SERIALIZATION_TYPE_TYPE, "Name"},
    };

    for (const MismatchCase &testCase : cases)
    {
        FakeMetaDataImport metadataImport;
        AddAttribute(metadataImport, DisplayAttributeName(),
                     MakeAssemblyAttributeBlob("Test class i={i}", SERIALIZATION_TYPE_FIELD, testCase.type,
                                               testCase.name, targetTypeName));

        std::string output = "previous";
        EXPECT_FALSE(DNCDbg::HasAssemblyDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::Display,
                                                          std::string(targetTypeName), output))
            << testCase.name;
        EXPECT_TRUE(output.empty());
    }
}

TEST(HasAssemblyDebuggerAttributeTest, RejectsAttributeWithoutNamedArguments)
{
    std::vector<uint8_t> blob;
    AppendBlobProlog(blob);
    AppendSerString(blob, "Test class i={i}");
    AppendUint16LE(blob, 0); // Named arguments count.

    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, DisplayAttributeName(), blob);

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::HasAssemblyDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::Display,
                                                      std::string(targetTypeName), output));
    EXPECT_TRUE(output.empty());
}

TEST(HasAssemblyDebuggerAttributeTest, RejectsAttributeWithMoreThanOneNamedArgument)
{
    // The first named argument targets the type, but the reader accepts only an attribute with a single named
    // argument.
    std::vector<uint8_t> blob;
    AppendBlobProlog(blob);
    AppendSerString(blob, "Test class i={i}");
    AppendUint16LE(blob, 2); // Named arguments count.
    AppendNamedArgument(blob, SERIALIZATION_TYPE_FIELD, SERIALIZATION_TYPE_STRING, "TargetTypeName", targetTypeName);
    AppendNamedArgument(blob, SERIALIZATION_TYPE_FIELD, SERIALIZATION_TYPE_STRING, "TargetTypeName", targetTypeName);

    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, DisplayAttributeName(), blob);

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::HasAssemblyDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::Display,
                                                      std::string(targetTypeName), output));
    EXPECT_TRUE(output.empty());
}

TEST(HasAssemblyDebuggerAttributeTest, RejectsNullTargetTypeName)
{
    // The null string sentinel in place of the target type name makes the attribute unusable.
    std::vector<uint8_t> blob;
    AppendBlobProlog(blob);
    AppendSerString(blob, "Test class i={i}");
    AppendUint16LE(blob, 1); // Named arguments count.
    blob.push_back(static_cast<uint8_t>(SERIALIZATION_TYPE_FIELD));
    blob.push_back(static_cast<uint8_t>(SERIALIZATION_TYPE_STRING));
    AppendSerString(blob, "TargetTypeName");
    blob.push_back(nullStringSentinel);

    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, DisplayAttributeName(), blob);

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::HasAssemblyDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::Display,
                                                      std::string(targetTypeName), output));
    EXPECT_TRUE(output.empty());
}

TEST(HasAssemblyDebuggerAttributeTest, ClearsOutputWhenAttributeNotFound)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, TypeProxyAttributeName(),
                 MakeAssemblyAttributeBlob("Test proxy", SERIALIZATION_TYPE_FIELD, SERIALIZATION_TYPE_STRING,
                                           "TargetTypeName", targetTypeName));

    std::string output = "previous";
    EXPECT_FALSE(DNCDbg::HasAssemblyDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::Display,
                                                      std::string(targetTypeName), output));
    EXPECT_TRUE(output.empty());
}

TEST(HasAssemblyDebuggerAttributeTest, ChecksAttributeOfTheGivenTokenOnly)
{
    FakeMetaDataImport metadataImport;
    const mdMemberRef displayCtor = AddAttributeCtor(metadataImport, DisplayAttributeName());
    metadataImport.AddCustomAttribute(otherObjectToken, displayCtor,
                                      MakeAssemblyAttributeBlob("Test class i={i}", SERIALIZATION_TYPE_FIELD,
                                                                SERIALIZATION_TYPE_STRING, "TargetTypeName",
                                                                targetTypeName));

    std::string output;
    EXPECT_FALSE(DNCDbg::HasAssemblyDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::Display,
                                                      std::string(targetTypeName), output));
    EXPECT_TRUE(DNCDbg::HasAssemblyDebuggerAttribute(&metadataImport, otherObjectToken, DebuggerAttribute::Display,
                                                     std::string(targetTypeName), output));
    EXPECT_EQ(output, "Test class i={i}");
}

TEST(HasAssemblyDebuggerAttributeTest, StopsEnumerationAtMatchingAttribute)
{
    FakeMetaDataImport metadataImport;
    AddAttribute(metadataImport, DisplayAttributeName(),
                 MakeAssemblyAttributeBlob("First display", SERIALIZATION_TYPE_FIELD, SERIALIZATION_TYPE_STRING,
                                           "TargetTypeName", targetTypeName));
    AddAttribute(metadataImport, DisplayAttributeName(),
                 MakeAssemblyAttributeBlob("Second display", SERIALIZATION_TYPE_FIELD, SERIALIZATION_TYPE_STRING,
                                           "TargetTypeName", targetTypeName));

    std::string output;
    EXPECT_TRUE(DNCDbg::HasAssemblyDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::Display,
                                                     std::string(targetTypeName), output));
    EXPECT_EQ(output, "First display");

    // The attributes after the matching one are not read.
    EXPECT_EQ(metadataImport.requestedCustomAttributes.size(), 1U);
}

TEST(HasAssemblyDebuggerAttributeTest, RejectsTruncatedBlobs)
{
    // Every blob that ends before the named argument is complete is rejected, and the text output is cleared.
    const std::vector<uint8_t> validBlob = MakeAssemblyAttributeBlob(
        "Test class i={i}", SERIALIZATION_TYPE_FIELD, SERIALIZATION_TYPE_STRING, "TargetTypeName", targetTypeName);

    for (size_t blobSize = 0; blobSize < validBlob.size(); ++blobSize)
    {
        const std::vector<uint8_t> blob(validBlob.cbegin(), validBlob.cbegin() + static_cast<std::ptrdiff_t>(blobSize));
        FakeMetaDataImport metadataImport;
        AddAttribute(metadataImport, DisplayAttributeName(), blob);

        std::string output = "previous";
        EXPECT_FALSE(DNCDbg::HasAssemblyDebuggerAttribute(&metadataImport, objectToken, DebuggerAttribute::Display,
                                                          std::string(targetTypeName), output))
            << "blob size: " << blobSize;
        EXPECT_TRUE(output.empty()) << "blob size: " << blobSize;
    }
}

} // unnamed namespace
