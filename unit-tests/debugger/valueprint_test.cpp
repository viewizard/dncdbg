// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Values of the debuggee (src/debugger/valueprint.cpp): the display text that the debugger shows for the variables,
// the fields and the results of the expression evaluation.
//
// The value printer reads a value through the managed debugging API, which the doubles of valueprint_test_util.h
// serve, and verifies and displays the value through the evaluation helpers, the expression evaluation and the
// display text builder, which are the doubles of valueprint_test_stub.cpp. The metadata type names, the custom
// attributes and the constants of the enumeration fields are read through the real metadata layer, which is driven
// by the doubles of unit-tests/metadata/.
//
// The value printer is compiled into the test executable with PrintStringValue() renamed (see
// unit-tests/CMakeLists.txt), because the threads tests double that function. The renames are transparent to this
// file, so the tests call the value printer functions by their real names.

#include "debugger/valueprint.h"
#include "unit-tests/debugger/valueprint_test_util.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <gtest/gtest.h>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

using DNCDbg::FormatSpecifier;
using DNCDbg::WSTRING;

using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeThread;
using MetadataTestUtil::FakeType;

using ValuePrintTestUtil::FakeMetaDataAssemblyImport;
using ValuePrintTestUtil::FakeValue;
using ValuePrintTestUtil::GetStub;
using ValuePrintTestUtil::ValuePrintStub;

// -----------------------------------------------------------------------------
// Values of the tests
// -----------------------------------------------------------------------------

// The 32-bit integer that the tests print as the value of a boxed integer and as the value of the `value` field of
// System.Nullable<T>.
constexpr int32_t int32Value = 42;

// The code point of a character that is not a basic Latin character (U+4E2D).
constexpr WCHAR nonAsciiCodePoint = 0x4E2D;

// The size in bytes of a structure value, which the value printer reads but does not interpret.
constexpr uint32_t structureSize = 8U;

// The size in bytes of a structure value that is larger than the inline buffer of the value printer, which makes the
// value printer read the bytes of the value into a heap buffer.
constexpr uint32_t largeStructureSize = 32U;

// The size in bytes of a value whose bytes the value printer reads but does not interpret: a class value, an object
// value or a value of an element type that the value printer does not handle.
constexpr uint32_t opaqueValueSize = 1U;

// The size in bytes of a System.Guid value of an unexpected size, i.e. a size that is not the size of the GUID
// structure.
constexpr size_t unexpectedGuidSize = 8U;

// The size in bytes of a System.Nullable<T> value and of an item of the debug view of a dictionary, which the value
// printer reads through the evaluation helpers.
constexpr uint32_t nullableSize = 8U;
constexpr uint32_t dictionaryItemSize = 8U;

// The address of the function pointer values of the tests.
constexpr CORDB_ADDRESS functionPointerAddress = 0x1234U;

// The scale of a System.Decimal value is stored in bits 16-23 of its flags, and its sign in bit 31. The largest
// scale of the value is 28 fractional digits.
constexpr uint32_t decimalScaleShift = 16U;
constexpr uint32_t decimalSignMask = 1U << 31U;
constexpr uint32_t decimalMaxScale = 28U;

// The 32-bit words of the 96-bit magnitude of the System.Decimal values of the tests.
constexpr uint32_t decimalMaxWord = 0xFFFFFFFFU;
constexpr uint32_t decimalScaledMagnitude = 123456789U;
constexpr uint32_t decimalNegativeMagnitude = 15U;

// Returns the flags of a System.Decimal value with the given scale and sign.
constexpr uint32_t DecimalFlags(uint32_t scale, bool isNegative = false)
{
    return (scale << decimalScaleShift) | (isNegative ? decimalSignMask : 0U);
}

// The values of the enumeration constants of the tests and of the values that have no constant.
constexpr int32_t accessExecuteValue = 4;
constexpr int32_t accessReadExecuteValue = 5;
constexpr int32_t accessReadUnknownBitsValue = 9;
constexpr int32_t colorUnknownValue = 7;
constexpr uint8_t levelHighValue = 200;
constexpr uint16_t ushortHighValue = 60000;
constexpr uint32_t uintHighValue = 3000000000U;
constexpr uint64_t ulongHighValue = 10000000000000000000ULL;
constexpr int64_t bigEnumValue = 4294967296;

// -----------------------------------------------------------------------------
// Custom attribute blobs (ECMA-335 II.23.3)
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

// The name of the type that an assembly level DebuggerDisplayAttribute targets.
constexpr std::string_view targetTypeNameArgument = "TargetTypeName";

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

// Appends a SerString (a compressed length followed by the UTF-8 text) to `blob`.
void AppendSerString(std::vector<uint8_t> &blob, std::string_view text)
{
    AppendCompressedUint(blob, static_cast<uint32_t>(text.size()));
    blob.insert(blob.end(), text.cbegin(), text.cend());
}

// Builds the blob of a DebuggerDisplayAttribute whose constructor takes the display text and that has no named
// arguments.
std::vector<uint8_t> MakeDisplayAttributeBlob(std::string_view text)
{
    std::vector<uint8_t> blob;
    AppendBlobProlog(blob);
    AppendSerString(blob, text);
    AppendUint16LE(blob, 0); // Named arguments count.

    return blob;
}

// Builds the blob of an assembly level DebuggerDisplayAttribute whose constructor takes the display text and that
// targets the type `typeName` through the `TargetTypeName` named argument.
std::vector<uint8_t> MakeAssemblyDisplayAttributeBlob(std::string_view text, std::string_view typeName)
{
    std::vector<uint8_t> blob;
    AppendBlobProlog(blob);
    AppendSerString(blob, text);
    AppendUint16LE(blob, 1); // Named arguments count.
    blob.push_back(static_cast<uint8_t>(SERIALIZATION_TYPE_FIELD));
    blob.push_back(static_cast<uint8_t>(SERIALIZATION_TYPE_STRING));
    AppendSerString(blob, targetTypeNameArgument);
    AppendSerString(blob, typeName);

    return blob;
}

// Adds a DebuggerDisplayAttribute with the given display text to the metadata object with token `objectToken` of
// `metadataImport`.
void AddDisplayAttribute(FakeMetaDataImport &metadataImport, mdToken objectToken, std::string_view text)
{
    const mdTypeRef attributeType = metadataImport.AddTypeRef(W("System.Diagnostics.DebuggerDisplayAttribute"));
    const mdMemberRef attributeCtor = metadataImport.AddMemberRef(attributeType, W(".ctor"));
    metadataImport.AddCustomAttribute(objectToken, attributeCtor, MakeDisplayAttributeBlob(text));
}

// The memory layout of System.Decimal, as the managed debugging API returns it through the generic value interface:
// the flags (the scale in bits 16-23 and the sign in bit 31), the high, the low and the middle 32-bit words of the
// 96-bit magnitude.
struct DecimalValue
{
    uint32_t flags{0};
    uint32_t hi{0};
    uint32_t lo{0};
    uint32_t mid{0};
};

// Returns the bytes of a value, as the managed debugging API returns them through the generic value interface.
template <typename T>
std::vector<uint8_t> ToBytes(const T &value)
{
    std::vector<uint8_t> bytes(sizeof(T));
    std::memcpy(bytes.data(), &value, sizeof(T));
    return bytes;
}

// Adds an assembly level DebuggerDisplayAttribute with the given display text for the type named `typeName` to the
// metadata of the assembly.
void AddAssemblyDisplayAttribute(FakeMetaDataImport &metadataImport, FakeMetaDataAssemblyImport &assemblyImport,
                                 std::string_view text, std::string_view typeName)
{
    const mdTypeRef attributeType = metadataImport.AddTypeRef(W("System.Diagnostics.DebuggerDisplayAttribute"));
    const mdMemberRef attributeCtor = metadataImport.AddMemberRef(attributeType, W(".ctor"));
    metadataImport.AddCustomAttribute(assemblyImport.assemblyToken, attributeCtor,
                                      MakeAssemblyDisplayAttributeBlob(text, typeName));
}

// -----------------------------------------------------------------------------
// Helpers
// -----------------------------------------------------------------------------

// The fixture of the value printer tests. The metadata of the module of the debuggee is served by the doubles of the
// fixture, and every test starts and ends with the doubles of the layers that the value printer calls set to their
// default results.
class ValuePrintTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = ValuePrintStub{};
        m_module.pMetaDataImport = &m_metadataImport;
        m_module.pMetaDataAssemblyImport = &m_assemblyImport;
    }

    void TearDown() override
    {
        GetStub() = ValuePrintStub{};
    }

  public:

    // Prints the value with the given format specifier and returns the display text. The call must succeed.
    [[nodiscard]] std::string Print(ICorDebugValue *pValue, FormatSpecifier specifier = FormatSpecifier::None)
    {
        std::string output;
        EXPECT_EQ(DNCDbg::PrintValue(&m_thread, pValue, specifier, output), S_OK);
        return output;
    }

    // Prints the value of a scalar type with the given format specifier and returns the display text. The call must
    // succeed.
    template <typename T>
    [[nodiscard]] std::string PrintScalar(CorElementType elemType, const T &value,
                                          FormatSpecifier specifier = FormatSpecifier::None)
    {
        FakeValue scalar;
        scalar.SetScalar(value, elemType);
        return Print(scalar.AsValue(), specifier);
    }

    // Returns the exact type of the value of the type definition `typeDef`, and creates it on first use. The class of
    // the type belongs to the type definition and the module of the fixture, whose metadata import serves the name
    // and the custom attributes of the type.
    FakeType &GetType(mdTypeDef typeDef, CorElementType elemType = ELEMENT_TYPE_CLASS)
    {
        for (TypeGraph &graph : m_types)
        {
            if (graph.typeDef == typeDef)
            {
                return graph.type;
            }
        }

        m_types.emplace_back();
        TypeGraph &graph = m_types.back();
        graph.typeDef = typeDef;
        graph.type.elemType = elemType;
        graph.type.pClass = &graph.typeClass;
        graph.typeClass.token = typeDef;
        graph.typeClass.pModule = &m_module;
        return graph.type;
    }

    // Makes `value` a value of the class or the structure type named `metadataName`, which is added to the metadata
    // of the fixture, and returns the exact type of the value.
    FakeType &SetUpTypeOfValue(FakeValue &value, const WSTRING &metadataName,
                               CorElementType elemType = ELEMENT_TYPE_CLASS)
    {
        return SetUpTypeOfValue(value, m_metadataImport.AddTypeDef(metadataName), elemType);
    }

    // Makes `value` a value of the class or the structure type declared by `typeDef`, and returns the exact type of
    // the value.
    FakeType &SetUpTypeOfValue(FakeValue &value, mdTypeDef typeDef, CorElementType elemType = ELEMENT_TYPE_CLASS)
    {
        FakeType &type = GetType(typeDef, elemType);
        value.pExactType = &type;
        return type;
    }

    // Makes `value` a structure value of the type named `metadataName` with the given raw bytes, and returns the
    // value.
    FakeValue &SetUpStructureOfValue(FakeValue &value, const WSTRING &metadataName, const std::vector<uint8_t> &bytes)
    {
        SetUpTypeOfValue(value, metadataName, ELEMENT_TYPE_VALUETYPE);
        value.elemType = ELEMENT_TYPE_VALUETYPE;
        value.size = static_cast<uint32_t>(bytes.size());
        value.data = bytes;
        return value;
    }

    // Adds an enumeration type named `metadataName` to the metadata of the fixture and returns its type definition.
    // The enumeration has the instance field `value__` of the underlying type `underlyingType` and the constants
    // `constants`, which hold the name and the bytes of the value of each constant.
    mdTypeDef AddEnumeration(const WSTRING &metadataName, CorElementType underlyingType,
                             const std::vector<std::pair<WSTRING, std::vector<uint8_t>>> &constants)
    {
        const mdTypeDef typeDef = m_metadataImport.AddTypeDef(metadataName);

        // The signature of a field starts with the FIELD calling convention (ECMA-335 II.23.2.4), followed by the
        // element type of the field, so the signature of `value__` reports the underlying type of the enumeration.
        constexpr uint8_t fieldCallingConv = 0x06;
        m_metadataImport.AddFieldDef(typeDef, W("value__"), fdPublic,
                                     {fieldCallingConv, static_cast<uint8_t>(underlyingType)});

        // An enumeration constant is a public static literal field with a value in the Constant table.
        constexpr DWORD constantAttributes = fdPublic | fdStatic | fdLiteral | fdHasDefault;
        for (const auto &constant : constants)
        {
            m_metadataImport.AddFieldDef(typeDef, constant.first, constantAttributes, {}, constant.second);
        }

        return typeDef;
    }

    // Adds the System.FlagsAttribute to the type definition `typeDef`, which makes the enumeration a set of flags.
    void AddFlagsAttribute(mdTypeDef typeDef)
    {
        const mdTypeRef attributeType = m_metadataImport.AddTypeRef(W("System.FlagsAttribute"));
        const mdMemberRef attributeCtor = m_metadataImport.AddMemberRef(attributeType, W(".ctor"));
        m_metadataImport.AddCustomAttribute(typeDef, attributeCtor, {});
    }

    // Makes `value` a value of the enumeration declared by `typeDef` with the given raw bytes, and returns the value.
    // The evaluation helpers report the value as an enumeration, which makes the value printer print the name of the
    // enumeration constant instead of the raw value.
    FakeValue &SetUpEnumerationOfValue(FakeValue &value, mdTypeDef typeDef, const std::vector<uint8_t> &rawBytes)
    {
        SetUpTypeOfValue(value, typeDef, ELEMENT_TYPE_VALUETYPE);
        value.elemType = ELEMENT_TYPE_VALUETYPE;
        value.size = static_cast<uint32_t>(rawBytes.size());
        value.data = rawBytes;
        GetStub().isEnumeration = true;
        return value;
    }

    // Makes `value` an array value with the dimensions `dims` whose element type is the given type, and returns the
    // value. The type of the array has the element type as its first type parameter, the same way as the managed
    // debugging API reports the element type of an array.
    FakeValue &SetUpArrayOfValue(FakeValue &value, FakeType *pElementType, std::vector<uint32_t> dims,
                                 CorElementType arrayElemType = ELEMENT_TYPE_SZARRAY)
    {
        m_arrayTypes.emplace_back();
        FakeType &arrayType = m_arrayTypes.back();
        arrayType.elemType = arrayElemType;
        arrayType.pFirstTypeParameter = pElementType;

        value.elemType = arrayElemType;
        value.pExactType = &arrayType;
        value.SetDimensions(std::move(dims));
        return value;
    }

    // Makes `value` an array value with the dimensions `dims` of the built-in element type `elemType`, and returns
    // the value.
    FakeValue &SetUpArrayOfValue(FakeValue &value, CorElementType elemType, std::vector<uint32_t> dims,
                                 CorElementType arrayElemType = ELEMENT_TYPE_SZARRAY)
    {
        m_elementTypes.emplace_back();
        FakeType &elementType = m_elementTypes.back();
        elementType.elemType = elemType;
        return SetUpArrayOfValue(value, &elementType, std::move(dims), arrayElemType);
    }

    // Makes `value` an array value whose element type is an array of the built-in element type `elemType`, i.e. the
    // element type of a jagged array, and returns the value.
    FakeValue &SetUpJaggedArrayOfValue(FakeValue &value, CorElementType elemType, std::vector<uint32_t> dims)
    {
        m_elementTypes.emplace_back();
        FakeType &innerElementType = m_elementTypes.back();
        innerElementType.elemType = elemType;

        m_arrayTypes.emplace_back();
        FakeType &innerArrayType = m_arrayTypes.back();
        innerArrayType.elemType = ELEMENT_TYPE_SZARRAY;
        innerArrayType.pFirstTypeParameter = &innerElementType;

        return SetUpArrayOfValue(value, &innerArrayType, std::move(dims));
    }

    // Returns the metadata import of the module of the debuggee.
    [[nodiscard]] FakeMetaDataImport &GetMetaDataImport()
    {
        return m_metadataImport;
    }

    // Returns the assembly metadata import of the module of the debuggee.
    [[nodiscard]] FakeMetaDataAssemblyImport &GetAssemblyImport()
    {
        return m_assemblyImport;
    }

    // Returns the module of the debuggee.
    [[nodiscard]] FakeModule &GetModule()
    {
        return m_module;
    }

    // Returns the thread that the value printer prints the values of.
    [[nodiscard]] ICorDebugThread *GetThread()
    {
        return &m_thread;
    }

  private:

    // A type of the metadata of the debuggee: the type definition of the metadata import that the type resolves to
    // and the class that declares the type definition.
    struct TypeGraph
    {
        mdTypeDef typeDef{mdTypeDefNil};
        FakeType type;
        FakeClass typeClass;
    };

    // The metadata of the module of the debuggee: the metadata import, the assembly metadata import and the module
    // that serves them.
    FakeMetaDataImport m_metadataImport;
    FakeMetaDataAssemblyImport m_assemblyImport;
    FakeModule m_module;

    // The thread that the value printer prints the values of. The value printer passes the thread to the evaluation
    // helpers, which do not inspect it in the tests.
    FakeThread m_thread;

    // The types that the tests wire the values to. The containers are std::deque, because the tests keep pointers to
    // the types while they create more types.
    std::deque<TypeGraph> m_types;
    std::deque<FakeType> m_elementTypes;
    std::deque<FakeType> m_arrayTypes;
};

// -----------------------------------------------------------------------------
// PrintStringValue()
// -----------------------------------------------------------------------------

// The text of a string value is the text that the managed debugging API reports for the value.
TEST_F(ValuePrintTest, PrintStringValueReturnsValueText)
{
    FakeValue value;
    value.SetString(W("Hello, world!"));

    std::string output;
    EXPECT_EQ(DNCDbg::PrintStringValue(value.AsValue(), output), S_OK);
    EXPECT_EQ(output, "Hello, world!");
    EXPECT_EQ(value.getLengthCalls, 1U);
    EXPECT_EQ(value.getStringCalls, 1U);
}

// The value printer requests a buffer with the length of the string together with the null terminator.
TEST_F(ValuePrintTest, PrintStringValueRequestsBufferWithNullTerminator)
{
    FakeValue value;
    value.SetString(W("abc"));

    std::string output;
    EXPECT_EQ(DNCDbg::PrintStringValue(value.AsValue(), output), S_OK);
    EXPECT_EQ(value.requestedStringCapacity, 4U);
}

// An empty string value is printed as an empty text.
TEST_F(ValuePrintTest, PrintStringValueReturnsEmptyTextForEmptyValue)
{
    FakeValue value;
    value.SetString(W(""));

    std::string output = "stale";
    EXPECT_EQ(DNCDbg::PrintStringValue(value.AsValue(), output), S_OK);
    EXPECT_TRUE(output.empty());
}

// The text of a string value is converted from the UTF-16 representation of the managed string to UTF-8.
TEST_F(ValuePrintTest, PrintStringValueConvertsTextToUtf8)
{
    FakeValue value;
    value.SetString(W("привет αβγ 日本語"));

    std::string output;
    EXPECT_EQ(DNCDbg::PrintStringValue(value.AsValue(), output), S_OK);
    EXPECT_EQ(output, "привет αβγ 日本語");
}

// A managed string is a text with a length, so a null character of the string value is kept in the text.
TEST_F(ValuePrintTest, PrintStringValueKeepsNullCharacter)
{
    FakeValue value;
    value.SetString(WSTRING(W("a\0b"), 3));

    std::string output;
    EXPECT_EQ(DNCDbg::PrintStringValue(value.AsValue(), output), S_OK);
    EXPECT_EQ(output, std::string("a\0b", 3));
}

// A value that is not a string value fails the request, and the output of the caller stays unchanged.
TEST_F(ValuePrintTest, PrintStringValueFailsForNonStringValue)
{
    FakeValue value;
    value.SetScalar(int32_t{0}, ELEMENT_TYPE_I4);
    value.supportStringValue = false;

    std::string output = "stale";
    EXPECT_EQ(DNCDbg::PrintStringValue(value.AsValue(), output), E_NOINTERFACE);
    EXPECT_EQ(output, "stale");
}

// The length of the string value is read through the string value interface, so a failed request stops the print.
TEST_F(ValuePrintTest, PrintStringValuePropagatesLengthFailure)
{
    FakeValue value;
    value.SetString(W("Hello"));
    value.getLengthResult = E_FAIL;

    std::string output = "stale";
    EXPECT_EQ(DNCDbg::PrintStringValue(value.AsValue(), output), E_FAIL);
    EXPECT_EQ(output, "stale");
    EXPECT_EQ(value.getStringCalls, 0U);
}

// A failed request for the text of the string value stops the print, and the output of the caller stays unchanged.
TEST_F(ValuePrintTest, PrintStringValuePropagatesTextFailure)
{
    FakeValue value;
    value.SetString(W("Hello"));
    value.getStringResult = E_OUTOFMEMORY;

    std::string output = "stale";
    EXPECT_EQ(DNCDbg::PrintStringValue(value.AsValue(), output), E_OUTOFMEMORY);
    EXPECT_EQ(output, "stale");
}

// -----------------------------------------------------------------------------
// PrintValue(): null references and value unwrapping
// -----------------------------------------------------------------------------

// A null reference is printed as "null", without reading the value itself.
TEST_F(ValuePrintTest, PrintValuePrintsNullForNullReference)
{
    FakeValue value;
    value.SetScalar(int32_t{0}, ELEMENT_TYPE_I4);
    GetStub().dereferencedValueIsNull = TRUE;

    std::string output = "stale";
    EXPECT_EQ(DNCDbg::PrintValue(GetThread(), value.AsValue(), FormatSpecifier::None, output), S_OK);
    EXPECT_EQ(output, "null");
    EXPECT_EQ(value.getTypeCalls, 0U);
}

// The value printer prints the value that the evaluation helpers report as dereferenced and unboxed, so a boxed value
// is printed as the value that it boxes.
TEST_F(ValuePrintTest, PrintValuePrintsDereferencedValue)
{
    FakeValue boxed;
    boxed.SetScalar(int32_t{1}, ELEMENT_TYPE_OBJECT);
    FakeValue unboxed;
    unboxed.SetScalar(int32Value, ELEMENT_TYPE_I4);
    GetStub().pDereferencedValue = unboxed.AsValue();

    EXPECT_EQ(Print(boxed.AsValue()), "42");
    EXPECT_EQ(boxed.getTypeCalls, 0U);
    EXPECT_EQ(unboxed.getTypeCalls, 1U);
    ASSERT_EQ(GetStub().dereferenceAndUnboxValueRequests.size(), 1U);
    EXPECT_EQ(GetStub().dereferenceAndUnboxValueRequests.front(), boxed.AsValue());
}

// A value that the evaluation helpers cannot dereference fails the print, and the output of the caller stays
// unchanged.
TEST_F(ValuePrintTest, PrintValuePropagatesDereferenceFailure)
{
    FakeValue value;
    value.SetScalar(int32_t{0}, ELEMENT_TYPE_I4);
    GetStub().dereferenceAndUnboxValueResult = E_FAIL;

    std::string output = "stale";
    EXPECT_EQ(DNCDbg::PrintValue(GetThread(), value.AsValue(), FormatSpecifier::None, output), E_FAIL);
    EXPECT_EQ(output, "stale");
}

// The element type of the value is read through the value interface, so a failed request stops the print.
TEST_F(ValuePrintTest, PrintValuePropagatesElementTypeFailure)
{
    FakeValue value;
    value.SetScalar(int32_t{0}, ELEMENT_TYPE_I4);
    value.getTypeResult = E_FAIL;

    std::string output = "stale";
    EXPECT_EQ(DNCDbg::PrintValue(GetThread(), value.AsValue(), FormatSpecifier::None, output), E_FAIL);
    EXPECT_EQ(output, "stale");
}

// -----------------------------------------------------------------------------
// PrintValue(): strings
// -----------------------------------------------------------------------------

// The text of a string value is printed surrounded by quotes, the same way as the MSVS C# debugger prints it.
TEST_F(ValuePrintTest, PrintValuePrintsQuotedString)
{
    FakeValue value;
    value.SetString(W("Hello"));

    EXPECT_EQ(Print(value.AsValue()), "\"Hello\"");
}

// A string value is printed without quotes for the StringWithNoQuotes format specifier.
TEST_F(ValuePrintTest, PrintValuePrintsStringWithoutQuotes)
{
    FakeValue value;
    value.SetString(W("Hello"));

    EXPECT_EQ(Print(value.AsValue(), FormatSpecifier::StringWithNoQuotes), "Hello");
}

// An empty string value is printed as an empty quoted string.
TEST_F(ValuePrintTest, PrintValuePrintsEmptyString)
{
    FakeValue value;
    value.SetString(W(""));

    EXPECT_EQ(Print(value.AsValue()), "\"\"");
    EXPECT_EQ(Print(value.AsValue(), FormatSpecifier::StringWithNoQuotes), "");
}

// The special characters of a string value are escaped, so the text fits a single line of the debugger.
TEST_F(ValuePrintTest, PrintValueEscapesSpecialCharactersOfString)
{
    FakeValue value;
    value.SetString(W("a\nb\tc\rd\ve\ff\bg\ah"));

    EXPECT_EQ(Print(value.AsValue()), "\"a\\nb\\tc\\rd\\ve\\ff\\bg\\ah\"");
}

// The backslash and the double quote of a string value are escaped, and the single quote is not escaped. The escaping
// does not depend on the quotes around the text, so the double quote stays escaped for a string that is printed
// without quotes.
TEST_F(ValuePrintTest, PrintValueEscapesBackslashAndDoubleQuote)
{
    FakeValue value;
    value.SetString(W("a\\b\"c'd"));

    EXPECT_EQ(Print(value.AsValue()), "\"a\\\\b\\\"c'd\"");
    EXPECT_EQ(Print(value.AsValue(), FormatSpecifier::StringWithNoQuotes), "a\\\\b\\\"c'd");
}

// A null character of a string value is escaped as well, so the text after it is not lost.
TEST_F(ValuePrintTest, PrintValueEscapesNullCharacterOfStringValue)
{
    FakeValue value;
    value.SetString(WSTRING(W("a\0b"), 3));

    EXPECT_EQ(Print(value.AsValue()), "\"a\\0b\"");
}

// A failed request for the text of a string value stops the print, and the output of the caller stays unchanged.
TEST_F(ValuePrintTest, PrintValuePropagatesStringValueFailure)
{
    FakeValue value;
    value.SetString(W("Hello"));
    value.getLengthResult = E_FAIL;

    std::string output = "stale";
    EXPECT_EQ(DNCDbg::PrintValue(GetThread(), value.AsValue(), FormatSpecifier::None, output), E_FAIL);
    EXPECT_EQ(output, "stale");
}

// A value of the string element type that does not serve the string value interface fails the print.
TEST_F(ValuePrintTest, PrintValueFailsForStringValueWithoutStringInterface)
{
    FakeValue value;
    value.SetString(W("Hello"));
    value.supportStringValue = false;

    std::string output;
    EXPECT_EQ(DNCDbg::PrintValue(GetThread(), value.AsValue(), FormatSpecifier::None, output), E_NOINTERFACE);
    EXPECT_TRUE(output.empty());
}

// -----------------------------------------------------------------------------
// PrintValue(): arrays
// -----------------------------------------------------------------------------

// An array value is printed with the display name of its element type and the size of its only dimension.
TEST_F(ValuePrintTest, PrintValuePrintsSingleDimensionArray)
{
    FakeValue value;
    SetUpArrayOfValue(value, ELEMENT_TYPE_I4, {3U});

    EXPECT_EQ(Print(value.AsValue()), "{int[3]}");
}

// A multidimensional array value is printed with the sizes of all its dimensions, separated by a comma and a space.
TEST_F(ValuePrintTest, PrintValuePrintsMultidimensionalArray)
{
    FakeValue value;
    SetUpArrayOfValue(value, ELEMENT_TYPE_R8, {2U, 3U}, ELEMENT_TYPE_ARRAY);

    EXPECT_EQ(Print(value.AsValue()), "{double[2, 3]}");
}

// An array value with base indices is printed with the first and the last index of every dimension.
TEST_F(ValuePrintTest, PrintValuePrintsArrayWithBaseIndices)
{
    FakeValue value;
    SetUpArrayOfValue(value, ELEMENT_TYPE_I4, {3U, 4U}, ELEMENT_TYPE_ARRAY);
    value.SetBaseIndices({1U, 2U});

    EXPECT_EQ(Print(value.AsValue()), "{int[1..3, 2..5]}");
}

// An array value that reports base indices of zero is printed like an array without base indices.
TEST_F(ValuePrintTest, PrintValuePrintsArrayWithZeroBaseIndices)
{
    FakeValue value;
    SetUpArrayOfValue(value, ELEMENT_TYPE_I4, {3U});
    value.SetBaseIndices({0U});

    EXPECT_EQ(Print(value.AsValue()), "{int[3]}");
}

// An array value whose base indices cannot be read fails the print.
TEST_F(ValuePrintTest, PrintValuePropagatesArrayBaseIndicesFailure)
{
    FakeValue value;
    SetUpArrayOfValue(value, ELEMENT_TYPE_I4, {3U});
    value.SetBaseIndices({1U});
    value.getBaseIndiciesResult = E_FAIL;

    std::string output;
    EXPECT_EQ(DNCDbg::PrintValue(GetThread(), value.AsValue(), FormatSpecifier::None, output), E_FAIL);
    EXPECT_TRUE(output.empty());
}

// An array value that cannot report whether it has base indices is printed without them.
TEST_F(ValuePrintTest, PrintValuePrintsArrayWithoutBaseIndicesWhenRequestFails)
{
    FakeValue value;
    SetUpArrayOfValue(value, ELEMENT_TYPE_I4, {3U});
    value.hasBaseIndiciesResult = E_FAIL;

    EXPECT_EQ(Print(value.AsValue()), "{int[3]}");
}

// The display name of the element type of an array value is resolved through the metadata of the element type, so a
// structure type is printed with its full name.
TEST_F(ValuePrintTest, PrintValuePrintsArrayOfStructure)
{
    const mdTypeDef typeDef = GetMetaDataImport().AddTypeDef(W("Ns.MyStruct"));
    FakeType *pElementType = &GetType(typeDef, ELEMENT_TYPE_VALUETYPE);

    FakeValue value;
    SetUpArrayOfValue(value, pElementType, {2U});

    EXPECT_EQ(Print(value.AsValue()), "{Ns.MyStruct[2]}");
}

// The element type of a jagged array is an array as well, so the suffix of the element type is printed after the
// dimensions of the outer array.
TEST_F(ValuePrintTest, PrintValuePrintsJaggedArray)
{
    FakeValue value;
    SetUpJaggedArrayOfValue(value, ELEMENT_TYPE_I4, {3U});

    EXPECT_EQ(Print(value.AsValue()), "{int[3][]}");
}

// An array value whose element type cannot be resolved is printed with the error marker instead of the name of the
// element type.
TEST_F(ValuePrintTest, PrintValuePrintsArrayWithUnknownElementType)
{
    FakeValue value;
    value.elemType = ELEMENT_TYPE_SZARRAY;
    value.SetDimensions({3U});

    EXPECT_EQ(Print(value.AsValue()), "{<error>[3]}");
}

// The element type of an array value is the first type parameter of the array type, so an array value without the
// type parameter is printed with the error marker instead of the name of the element type.
TEST_F(ValuePrintTest, PrintValuePrintsArrayWithoutElementTypeParameter)
{
    FakeValue value;
    SetUpArrayOfValue(value, ELEMENT_TYPE_I4, {3U});
    value.pExactType->pFirstTypeParameter = nullptr;

    EXPECT_EQ(Print(value.AsValue()), "{<error>[3]}");
}

// The rank of an array value is read through the array value interface, so a failed request stops the print.
TEST_F(ValuePrintTest, PrintValuePropagatesArrayRankFailure)
{
    FakeValue value;
    SetUpArrayOfValue(value, ELEMENT_TYPE_I4, {3U});
    value.getRankResult = E_FAIL;

    std::string output;
    EXPECT_EQ(DNCDbg::PrintValue(GetThread(), value.AsValue(), FormatSpecifier::None, output), E_FAIL);
    EXPECT_TRUE(output.empty());
}

// An array value without dimensions has no array dimensions to print, which the value printer reports as an
// unexpected value.
TEST_F(ValuePrintTest, PrintValueFailsForArrayWithoutRank)
{
    FakeValue value;
    SetUpArrayOfValue(value, ELEMENT_TYPE_I4, {});

    std::string output = "stale";
    EXPECT_EQ(DNCDbg::PrintValue(GetThread(), value.AsValue(), FormatSpecifier::None, output), E_UNEXPECTED);
    EXPECT_EQ(output, "stale");
}

// The sizes of the dimensions of an array value are read through the array value interface, so a failed request
// stops the print.
TEST_F(ValuePrintTest, PrintValuePropagatesArrayDimensionsFailure)
{
    FakeValue value;
    SetUpArrayOfValue(value, ELEMENT_TYPE_I4, {3U});
    value.getDimensionsResult = E_FAIL;

    std::string output;
    EXPECT_EQ(DNCDbg::PrintValue(GetThread(), value.AsValue(), FormatSpecifier::None, output), E_FAIL);
    EXPECT_TRUE(output.empty());
}

// A value of the array element type that does not serve the array value interface fails the print.
TEST_F(ValuePrintTest, PrintValueFailsForArrayValueWithoutArrayInterface)
{
    FakeValue value;
    SetUpArrayOfValue(value, ELEMENT_TYPE_I4, {3U});
    value.supportArrayValue = false;

    std::string output;
    EXPECT_EQ(DNCDbg::PrintValue(GetThread(), value.AsValue(), FormatSpecifier::None, output), E_NOINTERFACE);
    EXPECT_TRUE(output.empty());
}

// -----------------------------------------------------------------------------
// PrintValue(): primitive values
// -----------------------------------------------------------------------------

// The signed integer values are printed in decimal, and a negative value keeps its sign.
TEST_F(ValuePrintTest, PrintValuePrintsSignedIntegersInDecimal)
{
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_I1, int8_t{-128}), "-128");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_I1, int8_t{127}), "127");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_I2, int16_t{-32768}), "-32768");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_I2, int16_t{32767}), "32767");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_I4, std::numeric_limits<int32_t>::min()), "-2147483648");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_I4, int32_t{0}), "0");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_I8, std::numeric_limits<int64_t>::min()), "-9223372036854775808");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_I, static_cast<intptr_t>(-1)), "-1");
}

// The unsigned integer values are printed in decimal.
TEST_F(ValuePrintTest, PrintValuePrintsUnsignedIntegersInDecimal)
{
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_U1, uint8_t{255}), "255");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_U2, uint16_t{65535}), "65535");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_U4, std::numeric_limits<uint32_t>::max()), "4294967295");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_U8, std::numeric_limits<uint64_t>::max()), "18446744073709551615");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_U, static_cast<uintptr_t>(123)), "123");
}

// The hexadecimal format specifier prints an integer value with the "0x" prefix, zero-padded to the number of digits
// of the element type, and the bit pattern of a negative value is printed as it is stored.
TEST_F(ValuePrintTest, PrintValuePrintsIntegersInHexadecimal)
{
    constexpr FormatSpecifier hex = FormatSpecifier::HexadecimalInteger;

    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_I1, int8_t{-1}, hex), "0xff");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_I1, int8_t{127}, hex), "0x7f");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_U1, uint8_t{15}, hex), "0x0f");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_I2, int16_t{-2}, hex), "0xfffe");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_U2, uint16_t{0x1234}, hex), "0x1234");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_I4, int32_t{-1}, hex), "0xffffffff");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_U4, uint32_t{0xDEADBEEF}, hex), "0xdeadbeef");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_I8, int64_t{-1}, hex), "0xffffffffffffffff");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_U8, uint64_t{1}, hex), "0x0000000000000001");
}

// The hexadecimal format specifier prints the native integer types zero-padded to the size of a pointer.
TEST_F(ValuePrintTest, PrintValuePrintsNativeIntegersInHexadecimal)
{
    constexpr FormatSpecifier hex = FormatSpecifier::HexadecimalInteger;

    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_I, static_cast<intptr_t>(-1), hex),
              "0x" + std::string(sizeof(intptr_t) * 2, 'f'));
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_U, static_cast<uintptr_t>(1), hex),
              "0x" + std::string((sizeof(uintptr_t) * 2) - 1, '0') + "1");
}

// The hexadecimal format specifier applies to the integer values only, so a Boolean value, a floating-point value, a
// string value and an array value are printed in the same way as without the specifier.
TEST_F(ValuePrintTest, PrintValueIgnoresHexadecimalSpecifierForNonIntegerValues)
{
    constexpr FormatSpecifier hex = FormatSpecifier::HexadecimalInteger;

    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_BOOLEAN, uint8_t{1}, hex), "true");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_R4, 1.5F, hex), "1.5");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_R8, -2.25, hex), "-2.25");

    FakeValue stringValue;
    stringValue.SetString(W("text"));
    EXPECT_EQ(Print(stringValue.AsValue(), hex), "\"text\"");

    FakeValue arrayValue;
    SetUpArrayOfValue(arrayValue, ELEMENT_TYPE_I4, {3U});
    EXPECT_EQ(Print(arrayValue.AsValue(), hex), "{int[3]}");
}

// The Boolean values are printed as "true" and "false", and any non-zero byte is a true value.
TEST_F(ValuePrintTest, PrintValuePrintsBoolean)
{
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_BOOLEAN, uint8_t{0}), "false");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_BOOLEAN, uint8_t{1}), "true");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_BOOLEAN, uint8_t{2}), "true");
}

// A character value is printed as its code point and the character itself, the same way as the MSVS C# debugger
// prints it.
TEST_F(ValuePrintTest, PrintValuePrintsChar)
{
    FakeValue value;
    value.SetScalar(static_cast<WCHAR>('A'), ELEMENT_TYPE_CHAR);

    EXPECT_EQ(Print(value.AsValue()), "65 'A'");
}

// The hexadecimal format specifier prints the code point of a character value with the "0x" prefix, zero-padded to
// the size of the character type.
TEST_F(ValuePrintTest, PrintValuePrintsCharInHexadecimal)
{
    FakeValue value;
    value.SetScalar(static_cast<WCHAR>('A'), ELEMENT_TYPE_CHAR);

    EXPECT_EQ(Print(value.AsValue(), FormatSpecifier::HexadecimalInteger), "0x0041 'A'");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_CHAR, nonAsciiCodePoint, FormatSpecifier::HexadecimalInteger), "0x4e2d '中'");
}

// A character value that is not a basic Latin character is printed with its code point and the character itself.
TEST_F(ValuePrintTest, PrintValuePrintsNonAsciiChar)
{
    FakeValue value;
    value.SetScalar(nonAsciiCodePoint, ELEMENT_TYPE_CHAR);

    EXPECT_EQ(Print(value.AsValue()), "20013 '中'");
}

// The decimal format specifier prints the code point of a character value in decimal, the same way as the default
// format.
TEST_F(ValuePrintTest, PrintValuePrintsCharWithDecimalSpecifier)
{
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_CHAR, nonAsciiCodePoint, FormatSpecifier::DecimalInteger), "20013 '中'");
}

// The character of a character value is escaped the same way as a string value, so a control character, the
// backslash and the single quote are printed as escape sequences, while the double quote is printed as it is.
TEST_F(ValuePrintTest, PrintValueEscapesChar)
{
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_CHAR, static_cast<WCHAR>('\n')), "10 '\\n'");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_CHAR, static_cast<WCHAR>('\\')), "92 '\\\\'");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_CHAR, static_cast<WCHAR>('\'')), "39 '\\''");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_CHAR, static_cast<WCHAR>('"')), "34 '\"'");
}

// The floating-point values are printed in the shortest representation that round-trips the value, the same way as
// the C# floating-point conversion prints them.
TEST_F(ValuePrintTest, PrintValuePrintsFloatingPointValues)
{
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_R4, 1.5F), "1.5");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_R4, 0.1F), "0.1");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_R4, std::numeric_limits<float>::quiet_NaN()), "NaN");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_R4, std::numeric_limits<float>::infinity()), "Infinity");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_R8, -2.25), "-2.25");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_R8, std::numeric_limits<double>::infinity()), "Infinity");
    EXPECT_EQ(PrintScalar(ELEMENT_TYPE_R8, -std::numeric_limits<double>::infinity()), "-Infinity");
}

// A value of the object element type is printed as the object type name.
TEST_F(ValuePrintTest, PrintValuePrintsObjectElementType)
{
    FakeValue value;
    value.elemType = ELEMENT_TYPE_OBJECT;
    value.size = opaqueValueSize;

    EXPECT_EQ(Print(value.AsValue()), "object");
}

// The size of the value is read through the value interface, so a failed request stops the print.
TEST_F(ValuePrintTest, PrintValuePropagatesSizeFailure)
{
    FakeValue value;
    value.SetScalar(int32_t{0}, ELEMENT_TYPE_I4);
    value.getSizeResult = E_FAIL;

    std::string output = "stale";
    EXPECT_EQ(DNCDbg::PrintValue(GetThread(), value.AsValue(), FormatSpecifier::None, output), E_FAIL);
    EXPECT_EQ(output, "stale");
}

// A value without bytes has no value to print, which the value printer reports as an invalid argument.
TEST_F(ValuePrintTest, PrintValueFailsForValueWithoutSize)
{
    FakeValue value;
    value.elemType = ELEMENT_TYPE_I4;
    value.size = 0;

    std::string output = "stale";
    EXPECT_EQ(DNCDbg::PrintValue(GetThread(), value.AsValue(), FormatSpecifier::None, output), E_INVALIDARG);
    EXPECT_EQ(output, "stale");
}

// A value that does not serve the generic value interface fails the print.
TEST_F(ValuePrintTest, PrintValueFailsForValueWithoutGenericValueInterface)
{
    FakeValue value;
    value.SetScalar(int32_t{0}, ELEMENT_TYPE_I4);
    value.supportGenericValue = false;

    std::string output = "stale";
    EXPECT_EQ(DNCDbg::PrintValue(GetThread(), value.AsValue(), FormatSpecifier::None, output), E_NOINTERFACE);
    EXPECT_EQ(output, "stale");
}

// The bytes of the value are read through the generic value interface, so a failed request stops the print.
TEST_F(ValuePrintTest, PrintValuePropagatesGenericValueFailure)
{
    FakeValue value;
    value.SetScalar(int32_t{0}, ELEMENT_TYPE_I4);
    value.getValueResult = E_FAIL;

    std::string output = "stale";
    EXPECT_EQ(DNCDbg::PrintValue(GetThread(), value.AsValue(), FormatSpecifier::None, output), E_FAIL);
    EXPECT_EQ(output, "stale");
}

// -----------------------------------------------------------------------------
// PrintValue(): System.Decimal
// -----------------------------------------------------------------------------

// The digits of a System.Decimal value are printed without a fractional part when the scale of the value is zero.
TEST_F(ValuePrintTest, PrintValuePrintsDecimalInteger)
{
    FakeValue value;
    SetUpStructureOfValue(value, W("System.Decimal"), ToBytes(DecimalValue{0U, 0U, 1U, 0U}));

    EXPECT_EQ(Print(value.AsValue()), "1");
}

// The scale of a System.Decimal value splits the digits into the integer and the fractional parts.
TEST_F(ValuePrintTest, PrintValuePrintsDecimalWithScale)
{
    FakeValue value;
    SetUpStructureOfValue(value, W("System.Decimal"),
                          ToBytes(DecimalValue{DecimalFlags(4U), 0U, decimalScaledMagnitude, 0U}));

    EXPECT_EQ(Print(value.AsValue()), "12345.6789");
}

// A System.Decimal value with more fractional digits than the digits of its magnitude is printed with a leading zero
// and the missing zeros of the fractional part.
TEST_F(ValuePrintTest, PrintValuePrintsDecimalBetweenZeroAndOne)
{
    FakeValue value;
    SetUpStructureOfValue(value, W("System.Decimal"), ToBytes(DecimalValue{DecimalFlags(2U), 0U, 1U, 0U}));

    EXPECT_EQ(Print(value.AsValue()), "0.01");
}

// The sign flag of a System.Decimal value makes the printed value negative.
TEST_F(ValuePrintTest, PrintValuePrintsNegativeDecimal)
{
    FakeValue value;
    SetUpStructureOfValue(value, W("System.Decimal"),
                          ToBytes(DecimalValue{DecimalFlags(1U, true), 0U, decimalNegativeMagnitude, 0U}));

    EXPECT_EQ(Print(value.AsValue()), "-1.5");
}

// The sign flag of a System.Decimal value with a zero magnitude is kept, so a negative zero is printed with the minus
// sign.
TEST_F(ValuePrintTest, PrintValuePrintsNegativeDecimalZero)
{
    FakeValue value;
    SetUpStructureOfValue(value, W("System.Decimal"), ToBytes(DecimalValue{DecimalFlags(0U, true), 0U, 0U, 0U}));

    EXPECT_EQ(Print(value.AsValue()), "-0");
}

// The largest scale of a System.Decimal value is 28 fractional digits, which is the longest representation of the
// value.
TEST_F(ValuePrintTest, PrintValuePrintsDecimalWithMaxScale)
{
    FakeValue value;
    SetUpStructureOfValue(value, W("System.Decimal"), ToBytes(DecimalValue{DecimalFlags(decimalMaxScale), 0U, 1U, 0U}));

    EXPECT_EQ(Print(value.AsValue()), "0.0000000000000000000000000001");
}

// The magnitude of a System.Decimal value is a 96-bit integer, so the value is printed with all 29 decimal digits.
TEST_F(ValuePrintTest, PrintValuePrintsMaxDecimal)
{
    FakeValue value;
    SetUpStructureOfValue(value, W("System.Decimal"),
                          ToBytes(DecimalValue{0U, decimalMaxWord, decimalMaxWord, decimalMaxWord}));

    EXPECT_EQ(Print(value.AsValue()), "79228162514264337593543950335");
}

// The middle and the high words of the 96-bit magnitude of a System.Decimal value contribute to the printed value.
TEST_F(ValuePrintTest, PrintValuePrintsDecimalWordsOfMagnitude)
{
    FakeValue value;
    SetUpStructureOfValue(value, W("System.Decimal"), ToBytes(DecimalValue{0U, 0U, 0U, 1U}));
    EXPECT_EQ(Print(value.AsValue()), "4294967296");

    FakeValue highWordValue;
    SetUpStructureOfValue(highWordValue, W("System.Decimal"), ToBytes(DecimalValue{0U, 1U, 0U, 0U}));
    EXPECT_EQ(Print(highWordValue.AsValue()), "18446744073709551616");
}

// A System.Decimal value of zero is printed as a single zero.
TEST_F(ValuePrintTest, PrintValuePrintsDecimalZero)
{
    FakeValue value;
    SetUpStructureOfValue(value, W("System.Decimal"), ToBytes(DecimalValue{0U, 0U, 0U, 0U}));

    EXPECT_EQ(Print(value.AsValue()), "0");
}

// The hexadecimal format specifier does not apply to a System.Decimal value, which is printed in decimal.
TEST_F(ValuePrintTest, PrintValuePrintsDecimalWithHexadecimalSpecifier)
{
    FakeValue value;
    SetUpStructureOfValue(value, W("System.Decimal"), ToBytes(DecimalValue{0U, 0U, 3U, 0U}));

    EXPECT_EQ(Print(value.AsValue(), FormatSpecifier::HexadecimalInteger), "3");
}

// -----------------------------------------------------------------------------
// PrintValue(): System.Guid
// -----------------------------------------------------------------------------

// A System.Guid value is printed in the canonical form surrounded by braces.
TEST_F(ValuePrintTest, PrintValuePrintsGuid)
{
    const GUID guid{0x00112233U, 0x4455U, 0x6677U, {0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF}};

    FakeValue value;
    SetUpStructureOfValue(value, W("System.Guid"), ToBytes(guid));

    EXPECT_EQ(Print(value.AsValue()), "{00112233-4455-6677-8899-aabbccddeeff}");
}

// A System.Guid value of an unexpected size is printed as the value of its ToString() method.
TEST_F(ValuePrintTest, PrintValuePrintsGuidFromToString)
{
    FakeValue value;
    SetUpStructureOfValue(value, W("System.Guid"), std::vector<uint8_t>(unexpectedGuidSize, 0));
    GetStub().callOverriddenToStringResult = S_OK;
    GetStub().toStringValue = "custom Guid";

    EXPECT_EQ(Print(value.AsValue()), "{custom Guid}");
    ASSERT_EQ(GetStub().callOverriddenToStringCalls.size(), 1U);
    EXPECT_EQ(GetStub().callOverriddenToStringCalls.front().pValue, value.AsValue());
}

// A System.Guid value of an unexpected size whose ToString() cannot be read is printed as the type name.
TEST_F(ValuePrintTest, PrintValuePrintsGuidTypeNameWhenToStringFails)
{
    FakeValue value;
    SetUpStructureOfValue(value, W("System.Guid"), std::vector<uint8_t>(unexpectedGuidSize, 0));

    EXPECT_EQ(Print(value.AsValue()), "{System.Guid}");
}

// -----------------------------------------------------------------------------
// PrintValue(): System.Nullable<T>, System.Void and the debug view of a dictionary
// -----------------------------------------------------------------------------

// A System.Nullable<T> value that has a value is printed as the value of its `value` field.
TEST_F(ValuePrintTest, PrintValuePrintsNullableWithValue)
{
    FakeValue nullable;
    SetUpStructureOfValue(nullable, W("System.Nullable`1"), std::vector<uint8_t>(nullableSize, 0));

    FakeValue innerValue;
    innerValue.SetScalar(int32Value, ELEMENT_TYPE_I4);
    GetStub().nullableHasValue = true;
    GetStub().pNullableValue = innerValue.AsValue();

    EXPECT_EQ(Print(nullable.AsValue()), "42");
    ASSERT_EQ(GetStub().getNullableValueRequests.size(), 1U);
    EXPECT_EQ(GetStub().getNullableValueRequests.front(), nullable.AsValue());
    // The value of the `value` field is printed the same way as an input value, so the value printer dereferences
    // and unboxes it again.
    ASSERT_EQ(GetStub().dereferenceAndUnboxValueRequests.size(), 2U);
    EXPECT_EQ(GetStub().dereferenceAndUnboxValueRequests.back(), innerValue.AsValue());
}

// A System.Nullable<T> value that has a value is printed with the format specifier of the print, which applies to the
// value of the `value` field.
TEST_F(ValuePrintTest, PrintValuePrintsNullableWithValueWithSpecifier)
{
    FakeValue nullable;
    SetUpStructureOfValue(nullable, W("System.Nullable`1"), std::vector<uint8_t>(nullableSize, 0));

    FakeValue innerValue;
    innerValue.SetScalar(int32Value, ELEMENT_TYPE_I4);
    GetStub().nullableHasValue = true;
    GetStub().pNullableValue = innerValue.AsValue();

    EXPECT_EQ(Print(nullable.AsValue(), FormatSpecifier::HexadecimalInteger), "0x0000002a");
}

// A System.Nullable<T> value without a value is printed as "null".
TEST_F(ValuePrintTest, PrintValuePrintsNullForNullableWithoutValue)
{
    FakeValue nullable;
    SetUpStructureOfValue(nullable, W("System.Nullable`1"), std::vector<uint8_t>(nullableSize, 0));
    GetStub().nullableHasValue = false;

    EXPECT_EQ(Print(nullable.AsValue()), "null");
    ASSERT_EQ(GetStub().getNullableValueRequests.size(), 1U);
}

// The value of System.Nullable<T> is read through the evaluation helpers, so a failed request stops the print.
TEST_F(ValuePrintTest, PrintValuePropagatesNullableValueFailure)
{
    FakeValue nullable;
    SetUpStructureOfValue(nullable, W("System.Nullable`1"), std::vector<uint8_t>(nullableSize, 0));
    GetStub().getNullableValueResult = E_FAIL;

    std::string output;
    EXPECT_EQ(DNCDbg::PrintValue(GetThread(), nullable.AsValue(), FormatSpecifier::None, output), E_FAIL);
    EXPECT_TRUE(output.empty());
}

// A System.Void value is printed as the text that tells the user that the expression has no value.
TEST_F(ValuePrintTest, PrintValuePrintsVoid)
{
    FakeValue value;
    SetUpStructureOfValue(value, W("System.Void"), std::vector<uint8_t>(1, 0));

    EXPECT_EQ(Print(value.AsValue()), "Expression has been evaluated and has no value");
}

// An item of the debug view of a dictionary is printed as the value that the evaluation helpers report for the item.
TEST_F(ValuePrintTest, PrintValuePrintsDictionaryItem)
{
    FakeValue item;
    SetUpStructureOfValue(item, W("System.Collections.Generic.DebugViewDictionaryItem`2"),
                          std::vector<uint8_t>(dictionaryItemSize, 0));

    FakeValue keyValue;
    keyValue.SetString(W("value"));
    GetStub().pDictionaryItemValue = keyValue.AsValue();

    EXPECT_EQ(Print(item.AsValue()), "\"value\"");
    ASSERT_EQ(GetStub().getDictionaryItemValueCalls.size(), 1U);
    const ValuePrintStub::ValueCall &call = GetStub().getDictionaryItemValueCalls.front();
    EXPECT_EQ(call.pThread, GetThread());
    EXPECT_EQ(call.pValue, item.AsValue());
    EXPECT_EQ(call.specifier, FormatSpecifier::None);
}

// The value of a dictionary item is printed with the format specifier of the print, which the value printer passes
// to the evaluation helpers together with the thread.
TEST_F(ValuePrintTest, PrintValuePrintsDictionaryItemWithSpecifier)
{
    FakeValue item;
    SetUpStructureOfValue(item, W("System.Collections.Generic.DebugViewDictionaryItem`2"),
                          std::vector<uint8_t>(dictionaryItemSize, 0));

    FakeValue keyValue;
    keyValue.SetString(W("value"));
    GetStub().pDictionaryItemValue = keyValue.AsValue();

    EXPECT_EQ(Print(item.AsValue(), FormatSpecifier::StringWithNoQuotes), "value");
    ASSERT_EQ(GetStub().getDictionaryItemValueCalls.size(), 1U);
    EXPECT_EQ(GetStub().getDictionaryItemValueCalls.front().specifier, FormatSpecifier::StringWithNoQuotes);
}

// A dictionary item whose value cannot be read fails the print.
TEST_F(ValuePrintTest, PrintValuePropagatesDictionaryItemValueFailure)
{
    FakeValue item;
    SetUpStructureOfValue(item, W("System.Collections.Generic.DebugViewDictionaryItem`2"),
                          std::vector<uint8_t>(dictionaryItemSize, 0));
    GetStub().getDictionaryItemValueResult = E_FAIL;

    std::string output;
    EXPECT_EQ(DNCDbg::PrintValue(GetThread(), item.AsValue(), FormatSpecifier::None, output), E_FAIL);
    EXPECT_TRUE(output.empty());
}

// -----------------------------------------------------------------------------
// PrintValue(): enumerations
// -----------------------------------------------------------------------------

// A value of an enumeration type is printed as the name of the enumeration constant that holds the value.
TEST_F(ValuePrintTest, PrintValuePrintsEnumerationConstantName)
{
    const mdTypeDef typeDef = AddEnumeration(
        W("Ns.Color"), ELEMENT_TYPE_I4,
        {{W("Red"), ToBytes(int32_t{0})}, {W("Green"), ToBytes(int32_t{1})}, {W("Blue"), ToBytes(int32_t{2})}});

    FakeValue value;
    SetUpEnumerationOfValue(value, typeDef, ToBytes(int32_t{1}));

    EXPECT_EQ(Print(value.AsValue()), "Green");
    ASSERT_EQ(GetStub().isEnumerationRequests.size(), 1U);
    EXPECT_EQ(GetStub().isEnumerationRequests.front(), value.AsValue());
}

// A value of an enumeration type without a constant of that value is printed as the numeric value.
TEST_F(ValuePrintTest, PrintValuePrintsEnumerationValueWithoutConstant)
{
    const mdTypeDef typeDef = AddEnumeration(W("Ns.Color"), ELEMENT_TYPE_I4,
                                             {{W("Red"), ToBytes(int32_t{0})}, {W("Green"), ToBytes(int32_t{1})}});

    FakeValue value;
    SetUpEnumerationOfValue(value, typeDef, ToBytes(colorUnknownValue));

    EXPECT_EQ(Print(value.AsValue()), "7");
}

// A value of an enumeration type with the Flags attribute is printed as the names of the flag constants of the
// value, joined by a vertical bar and sorted by the value of the constants, no matter how the constants are declared.
TEST_F(ValuePrintTest, PrintValuePrintsEnumerationFlags)
{
    const mdTypeDef typeDef = AddEnumeration(W("Ns.Access"), ELEMENT_TYPE_I4,
                                             {{W("None"), ToBytes(int32_t{0})},
                                              {W("Execute"), ToBytes(accessExecuteValue)},
                                              {W("Read"), ToBytes(int32_t{1})}});
    AddFlagsAttribute(typeDef);

    FakeValue value;
    SetUpEnumerationOfValue(value, typeDef, ToBytes(accessReadExecuteValue));

    EXPECT_EQ(Print(value.AsValue()), "Read | Execute");
}

// A value of an enumeration type with the Flags attribute that matches a constant of its own is printed as the name
// of that constant, even though the value is a combination of other flags.
TEST_F(ValuePrintTest, PrintValuePrintsEnumerationFlagCombinationConstant)
{
    const mdTypeDef typeDef = AddEnumeration(
        W("Ns.Access"), ELEMENT_TYPE_I4,
        {{W("Read"), ToBytes(int32_t{1})}, {W("Write"), ToBytes(int32_t{2})}, {W("ReadWrite"), ToBytes(int32_t{3})}});
    AddFlagsAttribute(typeDef);

    FakeValue value;
    SetUpEnumerationOfValue(value, typeDef, ToBytes(int32_t{3}));

    EXPECT_EQ(Print(value.AsValue()), "ReadWrite");
}

// The zero constant of an enumeration type with the Flags attribute never joins the combination of the flags, so a
// zero value is printed as the name of the zero constant.
TEST_F(ValuePrintTest, PrintValuePrintsEnumerationFlagsZeroValue)
{
    const mdTypeDef typeDef = AddEnumeration(W("Ns.Access"), ELEMENT_TYPE_I4,
                                             {{W("Read"), ToBytes(int32_t{1})}, {W("None"), ToBytes(int32_t{0})}});
    AddFlagsAttribute(typeDef);

    FakeValue value;
    SetUpEnumerationOfValue(value, typeDef, ToBytes(int32_t{0}));

    EXPECT_EQ(Print(value.AsValue()), "None");
}

// A value of an enumeration type with the Flags attribute that holds bits without a flag constant is printed as the
// numeric value, so the bits are not lost.
TEST_F(ValuePrintTest, PrintValuePrintsEnumerationFlagsWithUnknownBits)
{
    const mdTypeDef typeDef = AddEnumeration(W("Ns.Access"), ELEMENT_TYPE_I4,
                                             {{W("Read"), ToBytes(int32_t{1})}, {W("Write"), ToBytes(int32_t{2})}});
    AddFlagsAttribute(typeDef);

    FakeValue value;
    SetUpEnumerationOfValue(value, typeDef, ToBytes(accessReadUnknownBitsValue));

    EXPECT_EQ(Print(value.AsValue()), "9");
}

// The constants of an enumeration type are read with the underlying type of the enumeration, so an enumeration with a
// byte underlying type prints the names of its constants.
TEST_F(ValuePrintTest, PrintValuePrintsEnumerationOfByte)
{
    const mdTypeDef typeDef = AddEnumeration(W("Ns.Level"), ELEMENT_TYPE_U1,
                                             {{W("Low"), ToBytes(uint8_t{1})}, {W("High"), ToBytes(levelHighValue)}});

    FakeValue value;
    SetUpEnumerationOfValue(value, typeDef, ToBytes(levelHighValue));

    EXPECT_EQ(Print(value.AsValue()), "High");
}

// The constants of an enumeration type are read with the underlying type of the enumeration, so an enumeration with a
// 16-bit unsigned underlying type prints the names of its constants.
TEST_F(ValuePrintTest, PrintValuePrintsEnumerationOfUShort)
{
    const mdTypeDef typeDef = AddEnumeration(W("Ns.WideLevel"), ELEMENT_TYPE_U2,
                                             {{W("Low"), ToBytes(uint16_t{1})}, {W("High"), ToBytes(ushortHighValue)}});

    FakeValue value;
    SetUpEnumerationOfValue(value, typeDef, ToBytes(ushortHighValue));

    EXPECT_EQ(Print(value.AsValue()), "High");
}

// An enumeration with a 64-bit underlying type prints the names of its constants, which the value printer reads as
// 64-bit values.
TEST_F(ValuePrintTest, PrintValuePrintsEnumerationOfLong)
{
    const mdTypeDef typeDef = AddEnumeration(W("Ns.Big"), ELEMENT_TYPE_I8,
                                             {{W("Small"), ToBytes(int64_t{1})}, {W("Big"), ToBytes(bigEnumValue)}});

    FakeValue value;
    SetUpEnumerationOfValue(value, typeDef, ToBytes(bigEnumValue));

    EXPECT_EQ(Print(value.AsValue()), "Big");
}

// The constants of an enumeration type are read with the underlying type of the enumeration, so an enumeration with a
// 32-bit unsigned underlying type prints the names of its constants.
TEST_F(ValuePrintTest, PrintValuePrintsEnumerationOfUInt)
{
    const mdTypeDef typeDef = AddEnumeration(W("Ns.Size"), ELEMENT_TYPE_U4,
                                             {{W("Low"), ToBytes(uint32_t{1})}, {W("High"), ToBytes(uintHighValue)}});

    FakeValue value;
    SetUpEnumerationOfValue(value, typeDef, ToBytes(uintHighValue));

    EXPECT_EQ(Print(value.AsValue()), "High");
}

// The constants of an enumeration type are read with the underlying type of the enumeration, so an enumeration with a
// 64-bit unsigned underlying type prints the names of its constants.
TEST_F(ValuePrintTest, PrintValuePrintsEnumerationOfULong)
{
    const mdTypeDef typeDef = AddEnumeration(W("Ns.BigSize"), ELEMENT_TYPE_U8,
                                             {{W("Low"), ToBytes(uint64_t{1})}, {W("High"), ToBytes(ulongHighValue)}});

    FakeValue value;
    SetUpEnumerationOfValue(value, typeDef, ToBytes(ulongHighValue));

    EXPECT_EQ(Print(value.AsValue()), "High");
}

// The constants of an enumeration type with a native integer underlying type are pointer-sized, so the value printer
// reads them with the size and the sign of the native integer type.
TEST_F(ValuePrintTest, PrintValuePrintsEnumerationOfNativeInt)
{
    const mdTypeDef typeDef =
        AddEnumeration(W("Ns.NativeOffset"), ELEMENT_TYPE_I,
                       {{W("Zero"), ToBytes(intptr_t{0})}, {W("MinusOne"), ToBytes(intptr_t{-1})}});

    FakeValue value;
    SetUpEnumerationOfValue(value, typeDef, ToBytes(intptr_t{-1}));

    EXPECT_EQ(Print(value.AsValue()), "MinusOne");
}

// The constants of an enumeration type with a signed underlying type hold negative values, which the value printer
// reads with the sign of the underlying type.
TEST_F(ValuePrintTest, PrintValuePrintsNegativeEnumerationConstant)
{
    const mdTypeDef typeDef = AddEnumeration(W("Ns.Offset"), ELEMENT_TYPE_I1,
                                             {{W("MinusOne"), ToBytes(int8_t{-1})}, {W("Zero"), ToBytes(int8_t{0})}});

    FakeValue value;
    SetUpEnumerationOfValue(value, typeDef, ToBytes(int8_t{-1}));

    EXPECT_EQ(Print(value.AsValue()), "MinusOne");
}

// A value of an enumeration type that the evaluation helpers do not report as an enumeration is printed as the value
// of its ToString() method, the same way as a structure value.
TEST_F(ValuePrintTest, PrintValuePrintsEnumerationAsStructureWithoutEnumerationHelper)
{
    const mdTypeDef typeDef = AddEnumeration(W("Ns.Color"), ELEMENT_TYPE_I4,
                                             {{W("Red"), ToBytes(int32_t{0})}, {W("Green"), ToBytes(int32_t{1})}});

    FakeValue value;
    SetUpEnumerationOfValue(value, typeDef, ToBytes(int32_t{1}));
    GetStub().isEnumeration = false;
    GetStub().callOverriddenToStringResult = S_OK;
    GetStub().toStringValue = "Ns.Color.Green";

    EXPECT_EQ(Print(value.AsValue()), "{Ns.Color.Green}");
}

// The DebuggerDisplayAttribute of an enumeration type takes precedence over the name of the enumeration constant, so
// the value printer does not resolve the constant of the value.
TEST_F(ValuePrintTest, PrintValuePrintsDebuggerDisplayAttributeOfEnumeration)
{
    const mdTypeDef typeDef = AddEnumeration(W("Ns.Color"), ELEMENT_TYPE_I4,
                                             {{W("Red"), ToBytes(int32_t{0})}, {W("Green"), ToBytes(int32_t{1})}});
    AddDisplayAttribute(GetMetaDataImport(), typeDef, "Color = {X}");
    GetStub().debuggerDisplayText = "Color = Green";

    FakeValue value;
    SetUpEnumerationOfValue(value, typeDef, ToBytes(int32_t{1}));

    EXPECT_EQ(Print(value.AsValue()), "Color = Green");
    EXPECT_TRUE(GetStub().isEnumerationRequests.empty());
}

// -----------------------------------------------------------------------------
// PrintValue(): DebuggerDisplayAttribute
// -----------------------------------------------------------------------------

// A type with a DebuggerDisplayAttribute is printed as the display text of the attribute, which the value printer
// builds through the display text builder. The value itself is not printed, so the debugger attributes of the
// assembly and the enumeration helpers are not used.
TEST_F(ValuePrintTest, PrintValuePrintsDebuggerDisplayAttribute)
{
    const mdTypeDef typeDef = GetMetaDataImport().AddTypeDef(W("Ns.Point"));
    AddDisplayAttribute(GetMetaDataImport(), typeDef, "X = {X}, Y = {Y}");
    GetStub().debuggerDisplayText = "X = 1, Y = 2";

    FakeValue value;
    SetUpTypeOfValue(value, typeDef);
    value.elemType = ELEMENT_TYPE_CLASS;
    value.size = opaqueValueSize;

    EXPECT_EQ(Print(value.AsValue()), "X = 1, Y = 2");
    ASSERT_EQ(GetStub().createTextWithEvalPartsRequests.size(), 1U);
    EXPECT_EQ(GetStub().createTextWithEvalPartsRequests.front(), "X = {X}, Y = {Y}");

    ASSERT_EQ(GetStub().buildTextWithEvalCalls.size(), 1U);
    const ValuePrintStub::BuildTextWithEvalCall &call = GetStub().buildTextWithEvalCalls.front();
    EXPECT_EQ(call.pThread, GetThread());
    EXPECT_EQ(call.pForcedThisValue, value.AsValue());
    ASSERT_EQ(call.textWithEvalParts.size(), 1U);
    EXPECT_EQ(call.textWithEvalParts.front().first, "X = {X}, Y = {Y}");

    EXPECT_TRUE(GetStub().isEnumerationRequests.empty());
    EXPECT_TRUE(GetStub().callOverriddenToStringCalls.empty());
}

// A structure type with a DebuggerDisplayAttribute is printed the same way as a class type with the attribute.
TEST_F(ValuePrintTest, PrintValuePrintsDebuggerDisplayAttributeOfStructure)
{
    const mdTypeDef typeDef = GetMetaDataImport().AddTypeDef(W("Ns.Point"));
    AddDisplayAttribute(GetMetaDataImport(), typeDef, "({X})");
    GetStub().debuggerDisplayText = "(0)";

    FakeValue value;
    SetUpTypeOfValue(value, typeDef, ELEMENT_TYPE_VALUETYPE);
    value.elemType = ELEMENT_TYPE_VALUETYPE;
    value.size = structureSize;

    EXPECT_EQ(Print(value.AsValue()), "(0)");
}

// The DebuggerDisplayAttribute of the type takes precedence over the DebuggerDisplayAttribute of the assembly that
// targets the same type.
TEST_F(ValuePrintTest, PrintValuePrefersDebuggerDisplayAttributeOfType)
{
    const mdTypeDef typeDef = GetMetaDataImport().AddTypeDef(W("Ns.Point"));
    AddDisplayAttribute(GetMetaDataImport(), typeDef, "type text");
    AddAssemblyDisplayAttribute(GetMetaDataImport(), GetAssemblyImport(), "assembly text", "Ns.Point");
    GetStub().debuggerDisplayText = "type text";

    FakeValue value;
    SetUpTypeOfValue(value, typeDef);
    value.elemType = ELEMENT_TYPE_CLASS;
    value.size = opaqueValueSize;

    EXPECT_EQ(Print(value.AsValue()), "type text");
    ASSERT_EQ(GetStub().createTextWithEvalPartsRequests.size(), 1U);
    EXPECT_EQ(GetStub().createTextWithEvalPartsRequests.front(), "type text");
}

// A type without a DebuggerDisplayAttribute of its own is printed as the display text of the DebuggerDisplayAttribute
// of the assembly that targets the type by its metadata name.
TEST_F(ValuePrintTest, PrintValuePrintsAssemblyDebuggerDisplayAttribute)
{
    const mdTypeDef typeDef = GetMetaDataImport().AddTypeDef(W("Ns.Outer+Point"));
    AddAssemblyDisplayAttribute(GetMetaDataImport(), GetAssemblyImport(), "Point at ({X})", "Ns.Outer+Point");
    GetStub().debuggerDisplayText = "Point at (0)";

    FakeValue value;
    SetUpTypeOfValue(value, typeDef);
    value.elemType = ELEMENT_TYPE_CLASS;
    value.size = opaqueValueSize;

    EXPECT_EQ(Print(value.AsValue()), "Point at (0)");
    ASSERT_EQ(GetStub().createTextWithEvalPartsRequests.size(), 1U);
    EXPECT_EQ(GetStub().createTextWithEvalPartsRequests.front(), "Point at ({X})");
}

// A DebuggerDisplayAttribute of the assembly that targets another type is not applied to the value.
TEST_F(ValuePrintTest, PrintValueIgnoresAssemblyDebuggerDisplayAttributeOfAnotherType)
{
    const mdTypeDef typeDef = GetMetaDataImport().AddTypeDef(W("Ns.Point"));
    AddAssemblyDisplayAttribute(GetMetaDataImport(), GetAssemblyImport(), "Other ({X})", "Ns.Other");

    FakeValue value;
    SetUpTypeOfValue(value, typeDef);
    value.elemType = ELEMENT_TYPE_CLASS;
    value.size = opaqueValueSize;

    EXPECT_EQ(Print(value.AsValue()), "{Ns.Point}");
    EXPECT_TRUE(GetStub().createTextWithEvalPartsRequests.empty());
}

// A type without a DebuggerDisplayAttribute of its own is printed as its display name when the module of the type has
// no assembly metadata.
TEST_F(ValuePrintTest, PrintValuePrintsDisplayNameWithoutAssemblyMetadata)
{
    const mdTypeDef typeDef = GetMetaDataImport().AddTypeDef(W("Ns.Point"));
    AddAssemblyDisplayAttribute(GetMetaDataImport(), GetAssemblyImport(), "Point at ({X})", "Ns.Point");
    GetModule().pMetaDataAssemblyImport = nullptr;

    FakeValue value;
    SetUpTypeOfValue(value, typeDef);
    value.elemType = ELEMENT_TYPE_CLASS;
    value.size = opaqueValueSize;

    EXPECT_EQ(Print(value.AsValue()), "{Ns.Point}");
    EXPECT_TRUE(GetStub().createTextWithEvalPartsRequests.empty());
}

// A type without a DebuggerDisplayAttribute of its own is printed as its display name when the assembly of the
// metadata scope cannot be read.
TEST_F(ValuePrintTest, PrintValuePrintsDisplayNameWhenAssemblyScopeFails)
{
    const mdTypeDef typeDef = GetMetaDataImport().AddTypeDef(W("Ns.Point"));
    AddAssemblyDisplayAttribute(GetMetaDataImport(), GetAssemblyImport(), "Point at ({X})", "Ns.Point");
    GetAssemblyImport().getAssemblyFromScopeResult = E_FAIL;

    FakeValue value;
    SetUpTypeOfValue(value, typeDef);
    value.elemType = ELEMENT_TYPE_CLASS;
    value.size = opaqueValueSize;

    EXPECT_EQ(Print(value.AsValue()), "{Ns.Point}");
}

// A type whose metadata name cannot be read is printed as the name that the metadata layer reports for the element
// type of the value, and the assembly level attribute cannot match the type.
TEST_F(ValuePrintTest, PrintValuePrintsDisplayNameWhenTypeNameCannotBeRead)
{
    const mdTypeDef typeDef = GetMetaDataImport().AddTypeDef(W("Ns.Point"));
    AddAssemblyDisplayAttribute(GetMetaDataImport(), GetAssemblyImport(), "Point at ({X})", "Ns.Point");
    GetMetaDataImport().getTypeDefPropsResult = E_FAIL;

    FakeValue value;
    SetUpTypeOfValue(value, typeDef);
    value.elemType = ELEMENT_TYPE_CLASS;
    value.size = opaqueValueSize;

    EXPECT_EQ(Print(value.AsValue()), "{class}");
    EXPECT_TRUE(GetStub().createTextWithEvalPartsRequests.empty());
}

// -----------------------------------------------------------------------------
// PrintValue(): classes and structures
// -----------------------------------------------------------------------------

// A value of a type that overrides ToString() is printed as the value of the method, surrounded by braces.
TEST_F(ValuePrintTest, PrintValuePrintsOverriddenToString)
{
    const mdTypeDef typeDef = GetMetaDataImport().AddTypeDef(W("Ns.Point"));
    GetStub().callOverriddenToStringResult = S_OK;
    GetStub().toStringValue = "1, 2";

    FakeValue value;
    SetUpTypeOfValue(value, typeDef);
    value.elemType = ELEMENT_TYPE_CLASS;
    value.size = opaqueValueSize;

    EXPECT_EQ(Print(value.AsValue()), "{1, 2}");
    ASSERT_EQ(GetStub().callOverriddenToStringCalls.size(), 1U);
    const ValuePrintStub::ValueCall &call = GetStub().callOverriddenToStringCalls.front();
    EXPECT_EQ(call.pThread, GetThread());
    EXPECT_EQ(call.pValue, value.AsValue());
    EXPECT_EQ(call.specifier, FormatSpecifier::None);
}

// The value of an overridden ToString() is escaped the same way as a string value, so the text fits a single line of
// the debugger.
TEST_F(ValuePrintTest, PrintValueEscapesOverriddenToString)
{
    const mdTypeDef typeDef = GetMetaDataImport().AddTypeDef(W("Ns.Point"));
    GetStub().callOverriddenToStringResult = S_OK;
    GetStub().toStringValue = "a\"b\nc";

    FakeValue value;
    SetUpTypeOfValue(value, typeDef);
    value.elemType = ELEMENT_TYPE_CLASS;
    value.size = opaqueValueSize;

    EXPECT_EQ(Print(value.AsValue()), "{a\\\"b\\nc}");
}

// The value of an overridden ToString() is a text, not a null-terminated string, so a null character of the text is
// escaped as well.
TEST_F(ValuePrintTest, PrintValueEscapesNullCharacterOfOverriddenToString)
{
    const mdTypeDef typeDef = GetMetaDataImport().AddTypeDef(W("Ns.Point"));
    GetStub().callOverriddenToStringResult = S_OK;
    GetStub().toStringValue = std::string("a\0b", 3);

    FakeValue value;
    SetUpTypeOfValue(value, typeDef);
    value.elemType = ELEMENT_TYPE_CLASS;
    value.size = opaqueValueSize;

    EXPECT_EQ(Print(value.AsValue()), "{a\\0b}");
}

// The value printer passes the format specifier of the print to the evaluation of the overridden ToString().
TEST_F(ValuePrintTest, PrintValuePassesSpecifierToOverriddenToString)
{
    const mdTypeDef typeDef = GetMetaDataImport().AddTypeDef(W("Ns.Point"));
    GetStub().callOverriddenToStringResult = S_OK;
    GetStub().toStringValue = "1, 2";

    FakeValue value;
    SetUpTypeOfValue(value, typeDef);
    value.elemType = ELEMENT_TYPE_CLASS;
    value.size = opaqueValueSize;

    EXPECT_EQ(Print(value.AsValue(), FormatSpecifier::DisplaysInRawMode), "{1, 2}");
    ASSERT_EQ(GetStub().callOverriddenToStringCalls.size(), 1U);
    EXPECT_EQ(GetStub().callOverriddenToStringCalls.front().specifier, FormatSpecifier::DisplaysInRawMode);
}

// A value of a type that does not override ToString() is printed as the display name of its type.
TEST_F(ValuePrintTest, PrintValuePrintsDisplayTypeNameWithoutToString)
{
    const mdTypeDef typeDef = GetMetaDataImport().AddTypeDef(W("Ns.Point"));

    FakeValue value;
    SetUpTypeOfValue(value, typeDef);
    value.elemType = ELEMENT_TYPE_CLASS;
    value.size = opaqueValueSize;

    EXPECT_EQ(Print(value.AsValue()), "{Ns.Point}");
    ASSERT_EQ(GetStub().callOverriddenToStringCalls.size(), 1U);
}

// A value of a structure type that does not override ToString() is printed as the display name of its type.
TEST_F(ValuePrintTest, PrintValuePrintsDisplayTypeNameOfStructure)
{
    const mdTypeDef typeDef = GetMetaDataImport().AddTypeDef(W("Ns.MyStruct"));

    FakeValue value;
    SetUpTypeOfValue(value, typeDef, ELEMENT_TYPE_VALUETYPE);
    value.elemType = ELEMENT_TYPE_VALUETYPE;
    value.size = structureSize;

    EXPECT_EQ(Print(value.AsValue()), "{Ns.MyStruct}");
}

// A structure value that is larger than the inline buffer of the value printer is read into a heap buffer of the
// exact size of the value, so the bytes of the value are read the same way as the bytes of a small structure.
TEST_F(ValuePrintTest, PrintValuePrintsStructureLargerThanInlineBuffer)
{
    FakeValue value;
    SetUpStructureOfValue(value, W("Ns.BigStruct"), std::vector<uint8_t>(largeStructureSize, 0));

    EXPECT_EQ(Print(value.AsValue()), "{Ns.BigStruct}");
    EXPECT_EQ(value.getGenericValueCalls, 1U);
}

// The ToString() method is not read for System.Exception, System.Object and System.ValueType, whose values are
// printed as the display name of the type. The display name of System.Object is the C# keyword of the type.
TEST_F(ValuePrintTest, PrintValueSkipsToStringOfSystemTypes)
{
    const mdTypeDef exceptionType = GetMetaDataImport().AddTypeDef(W("System.Exception"));
    const mdTypeDef objectType = GetMetaDataImport().AddTypeDef(W("System.Object"));
    const mdTypeDef valueType = GetMetaDataImport().AddTypeDef(W("System.ValueType"));
    GetStub().callOverriddenToStringResult = S_OK;
    GetStub().toStringValue = "ToString() text";

    FakeValue exceptionValue;
    SetUpTypeOfValue(exceptionValue, exceptionType);
    exceptionValue.elemType = ELEMENT_TYPE_CLASS;
    exceptionValue.size = opaqueValueSize;
    EXPECT_EQ(Print(exceptionValue.AsValue()), "{System.Exception}");

    FakeValue objectValue;
    SetUpTypeOfValue(objectValue, objectType);
    objectValue.elemType = ELEMENT_TYPE_CLASS;
    objectValue.size = opaqueValueSize;
    EXPECT_EQ(Print(objectValue.AsValue()), "{object}");

    FakeValue valueTypeValue;
    SetUpTypeOfValue(valueTypeValue, valueType, ELEMENT_TYPE_VALUETYPE);
    valueTypeValue.elemType = ELEMENT_TYPE_VALUETYPE;
    valueTypeValue.size = structureSize;
    EXPECT_EQ(Print(valueTypeValue.AsValue()), "{System.ValueType}");

    EXPECT_TRUE(GetStub().callOverriddenToStringCalls.empty());
}

// A value without an exact type is printed as an unknown type name.
TEST_F(ValuePrintTest, PrintValuePrintsUnknownTypeNameWithoutExactType)
{
    FakeValue value;
    value.elemType = ELEMENT_TYPE_CLASS;
    value.size = opaqueValueSize;

    EXPECT_EQ(Print(value.AsValue()), "{<unknown>}");
}

// A value that does not serve the exact type interface is printed as an unknown type name.
TEST_F(ValuePrintTest, PrintValuePrintsUnknownTypeNameWithoutExactTypeInterface)
{
    FakeValue value;
    value.elemType = ELEMENT_TYPE_CLASS;
    value.size = opaqueValueSize;
    value.supportValue2 = false;

    EXPECT_EQ(Print(value.AsValue()), "{<unknown>}");
}

// -----------------------------------------------------------------------------
// PrintValue(): pointers, function pointers and unhandled element types
// -----------------------------------------------------------------------------

// A pointer value is printed as the pointer marker, since the debugger shows the dereferenced value instead of the
// address.
TEST_F(ValuePrintTest, PrintValuePrintsPointer)
{
    FakeValue value;
    value.elemType = ELEMENT_TYPE_PTR;
    value.size = sizeof(CORDB_ADDRESS);

    EXPECT_EQ(Print(value.AsValue()), "<pointer>");
}

// A function pointer value is printed as the address of the function.
TEST_F(ValuePrintTest, PrintValuePrintsFunctionPointer)
{
    FakeValue value;
    value.elemType = ELEMENT_TYPE_FNPTR;
    value.size = sizeof(CORDB_ADDRESS);
    value.referenceValue = functionPointerAddress;

    EXPECT_EQ(Print(value.AsValue()), "<function pointer 0x1234>");
}

// A function pointer value that does not report its address is printed with a zero address.
TEST_F(ValuePrintTest, PrintValuePrintsFunctionPointerWithoutAddress)
{
    FakeValue value;
    value.elemType = ELEMENT_TYPE_FNPTR;
    value.size = sizeof(CORDB_ADDRESS);
    value.supportReferenceValue = false;

    EXPECT_EQ(Print(value.AsValue()), "<function pointer 0x0>");
}

// A value of an element type that the value printer does not handle is printed as the hexadecimal element type.
TEST_F(ValuePrintTest, PrintValuePrintsUnhandledElementType)
{
    FakeValue value;
    value.elemType = ELEMENT_TYPE_GENERICINST;
    value.size = opaqueValueSize;

    EXPECT_EQ(Print(value.AsValue()), "(Unhandled CorElementType: 0x15)");
}

} // unnamed namespace
