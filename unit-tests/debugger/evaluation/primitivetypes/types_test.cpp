// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Primitive types (src/debugger/evaluation/primitivetypes/types.cpp): the primitive values of the debuggee.
//
// The primitive types layer bridges the primitive values of the debuggee and the primitive values of the expression
// evaluation. The evaluation keeps a primitive value in PrimitiveValue, a std::variant that holds the value with the
// type that the evaluation uses for it, so the layer identifies a primitive value (GetCorElementType() reports the
// element type of the debuggee and GetManagedTypeName() the managed type name of the value), reports the text of a
// value (ToString()), reads a value of the debuggee into the variant (GetPrimitiveData()) and creates a value of the
// debuggee either from a value of the variant or from the raw bytes of a value (CreateICorValue()).
//
// The primitive values of the debuggee are served by the doubles of types_test_util.h, which model a value, the eval
// object of a thread and the thread itself. The text of a character value is produced by the real UTF-16 to UTF-8
// conversion (src/utils/utf.cpp), which is compiled into the test executable together with the layer under test.
//
// The tests cover every primitive type of the debuggee, the values on the boundaries of the type ranges, the special
// floating point values, the requests and the failures of the managed debugging API calls, and the handling of the
// values that the evaluation left uninitialized: the assertion checks, or the errors that the layer reports for them
// in the builds without assertions.

#include "debugger/evaluation/primitivetypes/types.h"
#include "unit-tests/debugger/evaluation/primitivetypes/types_test_util.h"
#include <array>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <limits>
#include <type_traits>
#include <variant>
#include <vector>

namespace
{

namespace PrimitiveTypes = DNCDbg::PrimitiveTypes;

using TypesTestUtil::FakeEval;
using TypesTestUtil::FakeThread;
using TypesTestUtil::FakeValue;

using PrimitiveTypes::PrimitiveValue;

// The int value that the tests read from the debuggee or create in the debuggee. The value is neither zero nor one,
// so a test tells the value from the zero bytes of a value that holds no content.
constexpr int32_t sampleInt32Value = 42;

// A primitive type of the tests: a value of the type, the element type of the debuggee and the managed type name that
// the layer reports for the type.
struct PrimitiveTypeCase
{
    PrimitiveValue value;
    CorElementType elemType;
    const char *pManagedTypeName;
};

// A case of a text representation: the primitive value and the text that ToString() must report for it.
struct TextCase
{
    PrimitiveValue value;
    const char *pExpectedText;
};

// A case of a bool value of the debuggee: the byte that the managed debugging API reports for the value and the value
// that the layer must read from it.
struct BooleanByteCase
{
    uint8_t byte;
    bool expectedValue;
};

// The primitive types of the debuggee, in the order of the alternatives of PrimitiveValue. None of the values is
// zero, so a test tells the value that the layer read or created from the zero bytes of a value without content.
constexpr std::array primitiveTypeCases{
    PrimitiveTypeCase{PrimitiveValue{true}, ELEMENT_TYPE_BOOLEAN, "bool"},
    PrimitiveTypeCase{PrimitiveValue{uint8_t{7}}, ELEMENT_TYPE_U1, "byte"},
    PrimitiveTypeCase{PrimitiveValue{int8_t{-7}}, ELEMENT_TYPE_I1, "sbyte"},
    PrimitiveTypeCase{PrimitiveValue{uint16_t{7}}, ELEMENT_TYPE_U2, "ushort"},
    PrimitiveTypeCase{PrimitiveValue{int16_t{-7}}, ELEMENT_TYPE_I2, "short"},
    PrimitiveTypeCase{PrimitiveValue{uint32_t{7U}}, ELEMENT_TYPE_U4, "uint"},
    PrimitiveTypeCase{PrimitiveValue{int32_t{-7}}, ELEMENT_TYPE_I4, "int"},
    PrimitiveTypeCase{PrimitiveValue{uint64_t{7ULL}}, ELEMENT_TYPE_U8, "ulong"},
    PrimitiveTypeCase{PrimitiveValue{int64_t{-7}}, ELEMENT_TYPE_I8, "long"},
    PrimitiveTypeCase{PrimitiveValue{float{2.5F}}, ELEMENT_TYPE_R4, "float"},
    PrimitiveTypeCase{PrimitiveValue{double{2.5}}, ELEMENT_TYPE_R8, "double"},
    PrimitiveTypeCase{PrimitiveValue{WCHAR{'A'}}, ELEMENT_TYPE_CHAR, "char"},
};

// Returns the bytes of the object representation of the value, so a test sets the raw bytes of a fake value from a
// primitive value.
template <typename T>
[[nodiscard]] std::vector<uint8_t> GetValueBytes(T value)
{
    std::vector<uint8_t> bytes(sizeof(T));
    std::memcpy(bytes.data(), &value, sizeof(T));
    return bytes;
}

// Returns the bytes of the value of the debuggee that the primitive value stands for, so a test checks the content of
// the value that the layer created. A bool value is a single byte with the value 0 or 1.
[[nodiscard]] std::vector<uint8_t> GetPrimitiveValueBytes(const PrimitiveValue &primValue)
{
    return std::visit([](const auto &arg) -> std::vector<uint8_t>
    {
        using T = std::decay_t<decltype(arg)>;

        if constexpr (std::is_same_v<T, std::monostate>)
        {
            return {};
        }
        else if constexpr (std::is_same_v<T, bool>)
        {
            return {arg ? uint8_t{1} : uint8_t{0}};
        }
        else
        {
            return GetValueBytes(arg);
        }
    }, primValue);
}

// Sets the element type and the bytes of the fake value from the primitive value, so the layer reads the primitive
// value as a value of the debuggee.
void SetPrimitiveValue(FakeValue &value, const PrimitiveValue &primValue)
{
    value.elemType = PrimitiveTypes::GetCorElementType(primValue);
    value.bytes = GetPrimitiveValueBytes(primValue);
}

// The fixture of the primitive types tests. The fixture keeps the thread, the eval object and the values of the
// debuggee, and wires the objects together, so a test reads or creates a value of the debuggee with a single call.
class PrimitiveTypesTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        m_thread.pEval = &m_eval;
        m_eval.pCreatedValue = &m_createdValue;
    }

    // Checks the value creation request of the test against the element type and the class of the request. The
    // primitive types of the debuggee have no class, so the class of the request is null.
    void ExpectCreateValueRequest(CorElementType elemType)
    {
        ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
        const FakeEval::CreateValueRequest &request = m_eval.createValueRequests.at(0);
        EXPECT_EQ(request.elemType, elemType);
        EXPECT_EQ(request.pElementClass, nullptr);
        EXPECT_EQ(m_createdValue.elemType, elemType);
    }

    // Releases the created value and clears the recorded requests, the bytes of the created value and the number of
    // the writes, so the next case of a test starts from a clean debuggee.
    void ReleaseCreatedValue(ICorDebugValue *pValue)
    {
        ASSERT_NE(pValue, nullptr);
        pValue->Release();
        EXPECT_EQ(m_createdValue.m_refCount, 1U);
        m_createdValue.bytes.clear();
        m_createdValue.setValueCalls = 0;
        m_eval.createValueRequests.clear();
    }

    // Creates the value of the element type from the raw data of the type, and checks the request, the element type
    // and the bytes of the value that the layer created.
    template <typename T>
    void ExpectRawValueCreated(CorElementType elemType, T data)
    {
        ICorDebugValue *pValue = nullptr;
        const HRESULT hr = PrimitiveTypes::CreateICorValue(&m_thread, elemType, &data, &pValue);

        ASSERT_EQ(hr, S_OK);
        EXPECT_EQ(pValue, m_createdValue.AsValue());
        ExpectCreateValueRequest(elemType);
        EXPECT_EQ(m_createdValue.setValueCalls, 1U);
        EXPECT_EQ(m_createdValue.bytes, GetValueBytes(data));

        ReleaseCreatedValue(pValue);
    }

  public:

    // The thread and the eval object of the debuggee, the value that the layer creates and the value that the layer
    // reads.
    FakeThread m_thread;
    FakeEval m_eval;
    FakeValue m_createdValue;
    FakeValue m_value;
};

// -----------------------------------------------------------------------------
// Primitive element types
// -----------------------------------------------------------------------------

// The layer accepts every primitive type of the debuggee: the twelve element types of the primitive values.
TEST(PrimitiveTypesValueTest, IsPrimitiveTypeAcceptsPrimitiveElementTypes)
{
    for (const PrimitiveTypeCase &testCase : primitiveTypeCases)
    {
        EXPECT_TRUE(PrimitiveTypes::IsPrimitiveType(testCase.elemType)) << testCase.pManagedTypeName;
    }
}

// A type that is not one of the primitive types of the debuggee is rejected, whatever kind of type it is: the end
// marker and the void type, the reference and the value types, the native sized integers, the composite and the generic
// types, the modifiers and the invalid element type of the managed debugging API.
TEST(PrimitiveTypesValueTest, IsPrimitiveTypeRejectsNonPrimitiveElementTypes)
{
    constexpr std::array nonPrimitiveTypes{
        ELEMENT_TYPE_END,   ELEMENT_TYPE_VOID,        ELEMENT_TYPE_STRING,     ELEMENT_TYPE_PTR,
        ELEMENT_TYPE_BYREF, ELEMENT_TYPE_VALUETYPE,   ELEMENT_TYPE_CLASS,      ELEMENT_TYPE_VAR,
        ELEMENT_TYPE_ARRAY, ELEMENT_TYPE_GENERICINST, ELEMENT_TYPE_TYPEDBYREF, ELEMENT_TYPE_I,
        ELEMENT_TYPE_U,     ELEMENT_TYPE_FNPTR,       ELEMENT_TYPE_OBJECT,     ELEMENT_TYPE_SZARRAY,
        ELEMENT_TYPE_MVAR,  ELEMENT_TYPE_CMOD_REQD,   ELEMENT_TYPE_CMOD_OPT,   ELEMENT_TYPE_INTERNAL,
        ELEMENT_TYPE_MAX,   ELEMENT_TYPE_MODIFIER,    ELEMENT_TYPE_SENTINEL,   ELEMENT_TYPE_PINNED,
    };

    for (const CorElementType elemType : nonPrimitiveTypes)
    {
        EXPECT_FALSE(PrimitiveTypes::IsPrimitiveType(elemType)) << "element type " << static_cast<uint32_t>(elemType);
    }
}

// -----------------------------------------------------------------------------
// Element type and managed type name of a primitive value
// -----------------------------------------------------------------------------

// The layer reports the element type of the debuggee for every alternative of PrimitiveValue, so the evaluation tells
// the type of the value that it holds, and reports no element type for the value that is not initialized.
TEST(PrimitiveTypesValueTest, GetCorElementTypeReportsElementTypeOfValue)
{
    for (const PrimitiveTypeCase &testCase : primitiveTypeCases)
    {
        EXPECT_EQ(PrimitiveTypes::GetCorElementType(testCase.value), testCase.elemType) << testCase.pManagedTypeName;
    }

    EXPECT_EQ(PrimitiveTypes::GetCorElementType(PrimitiveValue{}), ELEMENT_TYPE_MAX);
}

// The layer reports the C# keyword of the type for every alternative of PrimitiveValue, since the error messages of
// the evaluation name the types of the operands the way the code of the debuggee does, and reports the placeholder text
// for the value that is not initialized.
TEST(PrimitiveTypesValueTest, GetManagedTypeNameReportsManagedNameOfValue)
{
    for (const PrimitiveTypeCase &testCase : primitiveTypeCases)
    {
        EXPECT_EQ(PrimitiveTypes::GetManagedTypeName(testCase.value), testCase.pManagedTypeName);
    }

    EXPECT_EQ(PrimitiveTypes::GetManagedTypeName(PrimitiveValue{}), "Unknown Type");
}

// -----------------------------------------------------------------------------
// Text representation
// -----------------------------------------------------------------------------

// A bool value is reported the way System.Boolean.ToString() reports it, with the capitalized text.
TEST(PrimitiveTypesValueTest, ToStringFormatsBooleanAsCSharpText)
{
    constexpr std::array cases{
        TextCase{PrimitiveValue{true}, "True"},
        TextCase{PrimitiveValue{false}, "False"},
    };

    for (const TextCase &testCase : cases)
    {
        EXPECT_EQ(PrimitiveTypes::ToString(testCase.value), testCase.pExpectedText);
    }
}

// A char value is reported as the text of the single character that it holds, so a character outside the ASCII range
// is converted to its UTF-8 sequence, while the null character ends the text of the value.
TEST(PrimitiveTypesValueTest, ToStringConvertsCharacterToUtf8)
{
    constexpr std::array cases{
        TextCase{PrimitiveValue{WCHAR{'A'}}, "A"},
        TextCase{PrimitiveValue{WCHAR{0x00E9}}, "\xC3\xA9"},     // U+00E9, two UTF-8 bytes
        TextCase{PrimitiveValue{WCHAR{0x4E2D}}, "\xE4\xB8\xAD"}, // U+4E2D, three UTF-8 bytes
        TextCase{PrimitiveValue{WCHAR{0x0000}}, ""},
    };

    for (const TextCase &testCase : cases)
    {
        EXPECT_EQ(PrimitiveTypes::ToString(testCase.value), testCase.pExpectedText);
    }
}

// Every integer type of the debuggee is reported as its decimal text, including the values on the boundaries of the
// type ranges, the negative values and the values of the narrow unsigned types, which are not reported as characters.
TEST(PrimitiveTypesValueTest, ToStringFormatsIntegerValuesAsDecimal)
{
    constexpr std::array cases{
        TextCase{PrimitiveValue{int8_t{0}}, "0"},
        TextCase{PrimitiveValue{std::numeric_limits<int8_t>::min()}, "-128"},
        TextCase{PrimitiveValue{std::numeric_limits<int8_t>::max()}, "127"},
        TextCase{PrimitiveValue{uint8_t{0}}, "0"},
        TextCase{PrimitiveValue{std::numeric_limits<uint8_t>::max()}, "255"},
        TextCase{PrimitiveValue{int16_t{-42}}, "-42"},
        TextCase{PrimitiveValue{std::numeric_limits<int16_t>::min()}, "-32768"},
        TextCase{PrimitiveValue{std::numeric_limits<int16_t>::max()}, "32767"},
        TextCase{PrimitiveValue{uint16_t{42}}, "42"},
        TextCase{PrimitiveValue{std::numeric_limits<uint16_t>::max()}, "65535"},
        TextCase{PrimitiveValue{int32_t{-42}}, "-42"},
        TextCase{PrimitiveValue{std::numeric_limits<int32_t>::min()}, "-2147483648"},
        TextCase{PrimitiveValue{std::numeric_limits<int32_t>::max()}, "2147483647"},
        TextCase{PrimitiveValue{uint32_t{42U}}, "42"},
        TextCase{PrimitiveValue{std::numeric_limits<uint32_t>::max()}, "4294967295"},
        TextCase{PrimitiveValue{int64_t{-42}}, "-42"},
        TextCase{PrimitiveValue{std::numeric_limits<int64_t>::min()}, "-9223372036854775808"},
        TextCase{PrimitiveValue{std::numeric_limits<int64_t>::max()}, "9223372036854775807"},
        TextCase{PrimitiveValue{uint64_t{42ULL}}, "42"},
        TextCase{PrimitiveValue{std::numeric_limits<uint64_t>::max()}, "18446744073709551615"},
    };

    for (const TextCase &testCase : cases)
    {
        EXPECT_EQ(PrimitiveTypes::ToString(testCase.value), testCase.pExpectedText);
    }
}

// A floating point value is reported with the shortest text that reads back as the same value, including the zero
// values, the values on the boundaries of the type ranges and the special values.
TEST(PrimitiveTypesValueTest, ToStringFormatsFloatingPointValues)
{
    constexpr std::array cases{
        TextCase{PrimitiveValue{float{0.0F}}, "0"},
        TextCase{PrimitiveValue{float{-0.0F}}, "-0"},
        TextCase{PrimitiveValue{float{1.5F}}, "1.5"},
        TextCase{PrimitiveValue{float{-2.25F}}, "-2.25"},
        TextCase{PrimitiveValue{float{0.1F}}, "0.1"},
        TextCase{PrimitiveValue{float{1.0e20F}}, "1e+20"},
        TextCase{PrimitiveValue{std::numeric_limits<float>::max()}, "3.4028235e+38"},
        TextCase{PrimitiveValue{std::numeric_limits<float>::lowest()}, "-3.4028235e+38"},
        TextCase{PrimitiveValue{std::numeric_limits<float>::denorm_min()}, "1e-45"},
        TextCase{PrimitiveValue{std::numeric_limits<float>::infinity()}, "inf"},
        TextCase{PrimitiveValue{-std::numeric_limits<float>::infinity()}, "-inf"},
        TextCase{PrimitiveValue{std::numeric_limits<float>::quiet_NaN()}, "nan"},
        TextCase{PrimitiveValue{double{0.0}}, "0"},
        TextCase{PrimitiveValue{double{-0.0}}, "-0"},
        TextCase{PrimitiveValue{double{1.5}}, "1.5"},
        TextCase{PrimitiveValue{double{0.1}}, "0.1"},
        TextCase{PrimitiveValue{1.0 / 3.0}, "0.3333333333333333"},
        TextCase{PrimitiveValue{double{1.0e300}}, "1e+300"},
        TextCase{PrimitiveValue{std::numeric_limits<double>::max()}, "1.7976931348623157e+308"},
        TextCase{PrimitiveValue{std::numeric_limits<double>::lowest()}, "-1.7976931348623157e+308"},
        TextCase{PrimitiveValue{std::numeric_limits<double>::denorm_min()}, "5e-324"},
        TextCase{PrimitiveValue{std::numeric_limits<double>::infinity()}, "inf"},
        TextCase{PrimitiveValue{-std::numeric_limits<double>::infinity()}, "-inf"},
        TextCase{PrimitiveValue{std::numeric_limits<double>::quiet_NaN()}, "nan"},
    };

    for (const TextCase &testCase : cases)
    {
        EXPECT_EQ(PrimitiveTypes::ToString(testCase.value), testCase.pExpectedText);
    }
}

// -----------------------------------------------------------------------------
// Reading a primitive value of the debuggee
// -----------------------------------------------------------------------------

// Every primitive type of the debuggee is read into the variant with the alternative of the type, and the layer reads
// the element type and the value of the debuggee once per read.
TEST_F(PrimitiveTypesTest, GetPrimitiveDataReadsEveryPrimitiveType)
{
    for (const PrimitiveTypeCase &testCase : primitiveTypeCases)
    {
        SetPrimitiveValue(m_value, testCase.value);

        PrimitiveValue primValue;
        const HRESULT hr = PrimitiveTypes::GetPrimitiveData(m_value.AsValue(), primValue);

        ASSERT_EQ(hr, S_OK) << testCase.pManagedTypeName;
        EXPECT_EQ(primValue, testCase.value) << testCase.pManagedTypeName;
    }

    EXPECT_EQ(m_value.getTypeCalls, primitiveTypeCases.size());
    EXPECT_EQ(m_value.getValueCalls, primitiveTypeCases.size());
    EXPECT_EQ(m_value.getSizeCalls, 0U);
    EXPECT_EQ(m_value.setValueCalls, 0U);
}

// The values on the boundaries of the integer and floating point ranges are read as they are, since the layer copies
// the whole value of the element type.
TEST_F(PrimitiveTypesTest, GetPrimitiveDataReadsBoundaryValues)
{
    constexpr std::array cases{
        PrimitiveValue{std::numeric_limits<int8_t>::min()},
        PrimitiveValue{std::numeric_limits<int8_t>::max()},
        PrimitiveValue{std::numeric_limits<uint8_t>::max()},
        PrimitiveValue{std::numeric_limits<int16_t>::min()},
        PrimitiveValue{std::numeric_limits<int16_t>::max()},
        PrimitiveValue{std::numeric_limits<uint16_t>::max()},
        PrimitiveValue{std::numeric_limits<int32_t>::min()},
        PrimitiveValue{std::numeric_limits<int32_t>::max()},
        PrimitiveValue{std::numeric_limits<uint32_t>::max()},
        PrimitiveValue{std::numeric_limits<int64_t>::min()},
        PrimitiveValue{std::numeric_limits<int64_t>::max()},
        PrimitiveValue{std::numeric_limits<uint64_t>::max()},
        PrimitiveValue{WCHAR{0xFFFF}},
        PrimitiveValue{std::numeric_limits<float>::max()},
        PrimitiveValue{std::numeric_limits<float>::lowest()},
        PrimitiveValue{std::numeric_limits<float>::denorm_min()},
        PrimitiveValue{std::numeric_limits<float>::infinity()},
        PrimitiveValue{std::numeric_limits<double>::max()},
        PrimitiveValue{std::numeric_limits<double>::lowest()},
        PrimitiveValue{std::numeric_limits<double>::denorm_min()},
        PrimitiveValue{std::numeric_limits<double>::infinity()},
    };

    for (const PrimitiveValue &value : cases)
    {
        SetPrimitiveValue(m_value, value);

        PrimitiveValue primValue;
        const HRESULT hr = PrimitiveTypes::GetPrimitiveData(m_value.AsValue(), primValue);

        ASSERT_EQ(hr, S_OK);
        EXPECT_EQ(primValue, value);
    }
}

// The managed debugging API reports a bool value as a single byte, and the layer treats every non-zero byte as true
// and the zero byte as false, so a bool value that the debuggee stores in a non-canonical form keeps its meaning.
TEST_F(PrimitiveTypesTest, GetPrimitiveDataTreatsNonZeroBooleanByteAsTrue)
{
    constexpr std::array cases{
        BooleanByteCase{uint8_t{0x00}, false}, BooleanByteCase{uint8_t{0x01}, true},
        BooleanByteCase{uint8_t{0x02}, true},  BooleanByteCase{uint8_t{0x80}, true},
        BooleanByteCase{uint8_t{0xFF}, true},
    };

    for (const BooleanByteCase &testCase : cases)
    {
        m_value.elemType = ELEMENT_TYPE_BOOLEAN;
        m_value.bytes = {testCase.byte};

        PrimitiveValue primValue;
        const HRESULT hr = PrimitiveTypes::GetPrimitiveData(m_value.AsValue(), primValue);

        ASSERT_EQ(hr, S_OK);
        EXPECT_EQ(primValue, PrimitiveValue{testCase.expectedValue})
            << "boolean byte " << static_cast<uint32_t>(testCase.byte);
    }
}

// A read replaces the value that the variant held before, so the value of another type is not kept when the layer
// reads a value of the debuggee.
TEST_F(PrimitiveTypesTest, GetPrimitiveDataReplacesPreviousValue)
{
    SetPrimitiveValue(m_value, PrimitiveValue{sampleInt32Value});

    PrimitiveValue primValue{sampleInt32Value};
    ASSERT_EQ(PrimitiveTypes::GetPrimitiveData(m_value.AsValue(), primValue), S_OK);
    EXPECT_EQ(primValue, PrimitiveValue{sampleInt32Value});

    SetPrimitiveValue(m_value, PrimitiveValue{WCHAR{'A'}});
    ASSERT_EQ(PrimitiveTypes::GetPrimitiveData(m_value.AsValue(), primValue), S_OK);
    EXPECT_EQ(primValue, PrimitiveValue{WCHAR{'A'}});

    SetPrimitiveValue(m_value, PrimitiveValue{true});
    ASSERT_EQ(PrimitiveTypes::GetPrimitiveData(m_value.AsValue(), primValue), S_OK);
    EXPECT_EQ(primValue, PrimitiveValue{true});
}

// A value that is not a primitive type of the debuggee has no primitive value, so the layer reports an invalid
// argument without reading the value, and the variant keeps the value that it held before the read.
TEST_F(PrimitiveTypesTest, GetPrimitiveDataRejectsNonPrimitiveElementTypes)
{
    constexpr std::array elemTypes{
        ELEMENT_TYPE_END,   ELEMENT_TYPE_VOID,      ELEMENT_TYPE_STRING, ELEMENT_TYPE_PTR,
        ELEMENT_TYPE_BYREF, ELEMENT_TYPE_VALUETYPE, ELEMENT_TYPE_CLASS,  ELEMENT_TYPE_ARRAY,
        ELEMENT_TYPE_I,     ELEMENT_TYPE_U,         ELEMENT_TYPE_OBJECT, ELEMENT_TYPE_MAX,
    };

    for (const CorElementType elemType : elemTypes)
    {
        m_value.elemType = elemType;
        m_value.bytes = GetValueBytes(sampleInt32Value);

        PrimitiveValue primValue{WCHAR{'A'}};
        const HRESULT hr = PrimitiveTypes::GetPrimitiveData(m_value.AsValue(), primValue);

        EXPECT_EQ(hr, E_INVALIDARG) << "element type " << static_cast<uint32_t>(elemType);
        EXPECT_EQ(primValue, PrimitiveValue{WCHAR{'A'}});
    }

    EXPECT_EQ(m_value.getTypeCalls, elemTypes.size());
    EXPECT_EQ(m_value.getValueCalls, 0U);
}

// A failed read of the element type of the value, a value without the generic value interface and a failed read of
// the value are reported to the caller, and the variant keeps the value that it held before the read.
TEST_F(PrimitiveTypesTest, GetPrimitiveDataReportsFailedReads)
{
    SetPrimitiveValue(m_value, PrimitiveValue{sampleInt32Value});

    PrimitiveValue primValue{WCHAR{'A'}};

    m_value.getTypeResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::GetPrimitiveData(m_value.AsValue(), primValue), E_FAIL);
    EXPECT_EQ(primValue, PrimitiveValue{WCHAR{'A'}});
    EXPECT_EQ(m_value.getValueCalls, 0U);

    m_value.getTypeResult = S_OK;
    m_value.supportGenericValue = false;
    EXPECT_EQ(PrimitiveTypes::GetPrimitiveData(m_value.AsValue(), primValue), E_NOINTERFACE);
    EXPECT_EQ(primValue, PrimitiveValue{WCHAR{'A'}});
    EXPECT_EQ(m_value.getValueCalls, 0U);

    m_value.supportGenericValue = true;
    m_value.getValueResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::GetPrimitiveData(m_value.AsValue(), primValue), E_FAIL);
    EXPECT_EQ(primValue, PrimitiveValue{WCHAR{'A'}});
    EXPECT_EQ(m_value.getValueCalls, 1U);
}

// A failed read of a bool value is reported to the caller as well, and the variant keeps the value that it held before
// the read.
TEST_F(PrimitiveTypesTest, GetPrimitiveDataReportsFailedBooleanRead)
{
    m_value.elemType = ELEMENT_TYPE_BOOLEAN;
    m_value.bytes = {uint8_t{1}};
    m_value.getValueResult = E_FAIL;

    PrimitiveValue primValue{WCHAR{'A'}};
    EXPECT_EQ(PrimitiveTypes::GetPrimitiveData(m_value.AsValue(), primValue), E_FAIL);
    EXPECT_EQ(primValue, PrimitiveValue{WCHAR{'A'}});
    EXPECT_EQ(m_value.getValueCalls, 1U);
}

// -----------------------------------------------------------------------------
// Creating a value of the debuggee
// -----------------------------------------------------------------------------

// The layer creates the value of the requested element type through the eval object of the thread, without the class
// of the type, since the primitive types of the debuggee have no class, and leaves the value without content when the
// caller passes no data.
TEST_F(PrimitiveTypesTest, CreateICorValueCreatesValueOfRequestedElementType)
{
    for (const PrimitiveTypeCase &testCase : primitiveTypeCases)
    {
        ICorDebugValue *pValue = nullptr;
        const HRESULT hr = PrimitiveTypes::CreateICorValue(&m_thread, testCase.elemType, nullptr, &pValue);

        ASSERT_EQ(hr, S_OK) << testCase.pManagedTypeName;
        EXPECT_EQ(pValue, m_createdValue.AsValue()) << testCase.pManagedTypeName;
        ExpectCreateValueRequest(testCase.elemType);
        EXPECT_EQ(m_createdValue.setValueCalls, 0U) << testCase.pManagedTypeName;
        EXPECT_TRUE(m_createdValue.bytes.empty()) << testCase.pManagedTypeName;

        ReleaseCreatedValue(pValue);
    }

    EXPECT_EQ(m_thread.createEvalCalls, primitiveTypeCases.size());
}

// The layer writes the raw data of the value into the created value, whatever the size of the element type is, so the
// created value holds the value that the caller passed.
TEST_F(PrimitiveTypesTest, CreateICorValueWritesRawValueData)
{
    ExpectRawValueCreated(ELEMENT_TYPE_BOOLEAN, uint8_t{1});
    ExpectRawValueCreated(ELEMENT_TYPE_CHAR, WCHAR{'A'});
    ExpectRawValueCreated(ELEMENT_TYPE_I1, std::numeric_limits<int8_t>::min());
    ExpectRawValueCreated(ELEMENT_TYPE_U1, std::numeric_limits<uint8_t>::max());
    ExpectRawValueCreated(ELEMENT_TYPE_I2, std::numeric_limits<int16_t>::min());
    ExpectRawValueCreated(ELEMENT_TYPE_U2, std::numeric_limits<uint16_t>::max());
    ExpectRawValueCreated(ELEMENT_TYPE_I4, std::numeric_limits<int32_t>::min());
    ExpectRawValueCreated(ELEMENT_TYPE_U4, std::numeric_limits<uint32_t>::max());
    ExpectRawValueCreated(ELEMENT_TYPE_I8, std::numeric_limits<int64_t>::min());
    ExpectRawValueCreated(ELEMENT_TYPE_U8, std::numeric_limits<uint64_t>::max());
    ExpectRawValueCreated(ELEMENT_TYPE_R4, std::numeric_limits<float>::max());
    ExpectRawValueCreated(ELEMENT_TYPE_R8, std::numeric_limits<double>::lowest());
}

// The layer creates the value of the element type of the primitive value from the value of the variant, so a value of
// the evaluation becomes a value of the debuggee, and writes the bytes of the value of the type.
TEST_F(PrimitiveTypesTest, CreateICorValueFromPrimitiveValueCreatesValueOfEveryType)
{
    for (const PrimitiveTypeCase &testCase : primitiveTypeCases)
    {
        PrimitiveValue primValue = testCase.value;
        ICorDebugValue *pValue = nullptr;
        const HRESULT hr = PrimitiveTypes::CreateICorValue(&m_thread, primValue, &pValue);

        ASSERT_EQ(hr, S_OK) << testCase.pManagedTypeName;
        EXPECT_EQ(pValue, m_createdValue.AsValue()) << testCase.pManagedTypeName;
        ExpectCreateValueRequest(testCase.elemType);
        EXPECT_EQ(m_createdValue.setValueCalls, 1U) << testCase.pManagedTypeName;
        EXPECT_EQ(m_createdValue.bytes, GetPrimitiveValueBytes(testCase.value)) << testCase.pManagedTypeName;

        ReleaseCreatedValue(pValue);
    }
}

// A false bool value is created as a single zero byte, the way the managed debugging API stores a bool value.
TEST_F(PrimitiveTypesTest, CreateICorValueFromPrimitiveValueCreatesFalseBoolean)
{
    PrimitiveValue primValue{false};
    ICorDebugValue *pValue = nullptr;

    ASSERT_EQ(PrimitiveTypes::CreateICorValue(&m_thread, primValue, &pValue), S_OK);
    ExpectCreateValueRequest(ELEMENT_TYPE_BOOLEAN);
    EXPECT_EQ(m_createdValue.bytes, GetValueBytes(uint8_t{0}));

    ReleaseCreatedValue(pValue);
}

// A failed creation of the eval object, a failed creation of the value, a value without the generic value interface
// and a failed write of the value are reported to the caller, and the caller receives no value.
TEST_F(PrimitiveTypesTest, CreateICorValueReportsFailedValueCreation)
{
    int32_t data = sampleInt32Value;
    ICorDebugValue *pValue = nullptr;

    m_thread.createEvalResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::CreateICorValue(&m_thread, ELEMENT_TYPE_I4, &data, &pValue), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(m_eval.createValueRequests.empty());
    EXPECT_EQ(m_createdValue.setValueCalls, 0U);

    m_thread.createEvalResult = S_OK;
    m_eval.createValueResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::CreateICorValue(&m_thread, ELEMENT_TYPE_I4, &data, &pValue), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_createdValue.setValueCalls, 0U);

    m_eval.createValueResult = S_OK;
    m_createdValue.supportGenericValue = false;
    EXPECT_EQ(PrimitiveTypes::CreateICorValue(&m_thread, ELEMENT_TYPE_I4, &data, &pValue), E_NOINTERFACE);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_EQ(m_createdValue.setValueCalls, 0U);

    m_createdValue.supportGenericValue = true;
    m_createdValue.setValueResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::CreateICorValue(&m_thread, ELEMENT_TYPE_I4, &data, &pValue), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_EQ(m_createdValue.setValueCalls, 1U);
    EXPECT_TRUE(m_createdValue.bytes.empty());
}

// An eval object that has no value to report fails the creation of the value as well, and the caller receives no value.
TEST_F(PrimitiveTypesTest, CreateICorValueReportsMissingCreatedValue)
{
    int32_t data = sampleInt32Value;
    ICorDebugValue *pValue = nullptr;
    m_eval.pCreatedValue = nullptr;

    EXPECT_EQ(PrimitiveTypes::CreateICorValue(&m_thread, ELEMENT_TYPE_I4, &data, &pValue), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_createdValue.setValueCalls, 0U);
}

// A failed creation of the value from a primitive value reports the failure of the layer and leaves the caller
// without a value, whatever the type of the primitive value is.
TEST_F(PrimitiveTypesTest, CreateICorValueFromPrimitiveValueReportsFailedValueCreation)
{
    m_eval.createValueResult = E_FAIL;
    ICorDebugValue *pValue = nullptr;

    PrimitiveValue intValue{sampleInt32Value};
    EXPECT_EQ(PrimitiveTypes::CreateICorValue(&m_thread, intValue, &pValue), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_createdValue.setValueCalls, 0U);

    PrimitiveValue boolValue{true};
    EXPECT_EQ(PrimitiveTypes::CreateICorValue(&m_thread, boolValue, &pValue), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_EQ(m_eval.createValueRequests.size(), 2U);
    EXPECT_EQ(m_createdValue.setValueCalls, 0U);
}

// -----------------------------------------------------------------------------
// Assertion checks
// -----------------------------------------------------------------------------

#if !defined(NDEBUG) && !defined(_WIN32)
// The assertion checks are compiled only in the builds with assertions. They are not tested on Windows: the MSVC
// debug CRT shows a modal dialog on assertion failure instead of terminating the process, which would block the test.

// The text of a value that the evaluation did not initialize is an error of the caller, so the layer asserts.
TEST(PrimitiveTypesDeathTest, ToStringOfEmptyValueAsserts)
{
    EXPECT_DEATH(static_cast<void>(PrimitiveTypes::ToString(PrimitiveValue{})), "");
}

// The value of the debuggee cannot be created from a value that the evaluation did not initialize, so the layer
// asserts.
TEST(PrimitiveTypesDeathTest, CreateICorValueOfEmptyValueAsserts)
{
    FakeThread thread;
    PrimitiveValue emptyValue;
    ICorDebugValue *pValue = nullptr;

    EXPECT_DEATH(PrimitiveTypes::CreateICorValue(&thread, emptyValue, &pValue), "");
}

#endif // !defined(NDEBUG) && !defined(_WIN32)

#if defined(NDEBUG)
// In the builds without assertions, the layer reports a value that the evaluation did not initialize as an error of
// the caller instead of the assertion: the text of the value is empty, and the creation of the value of the debuggee
// fails with an invalid argument.

// The text of a value that the evaluation did not initialize is empty.
TEST(PrimitiveTypesValueTest, ToStringOfEmptyValueReportsEmptyText)
{
    EXPECT_EQ(PrimitiveTypes::ToString(PrimitiveValue{}), "");
}

// The value of the debuggee cannot be created from a value that the evaluation did not initialize, so the layer
// reports an invalid argument to the caller.
TEST(PrimitiveTypesValueTest, CreateICorValueOfEmptyValueReportsInvalidArgument)
{
    FakeThread thread;
    PrimitiveValue emptyValue;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(PrimitiveTypes::CreateICorValue(&thread, emptyValue, &pValue), E_INVALIDARG);
    EXPECT_EQ(pValue, nullptr);
}

#endif // defined(NDEBUG)

} // unnamed namespace
