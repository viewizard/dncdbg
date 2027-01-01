// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Primitive types cast (src/debugger/evaluation/primitivetypes/cast.cpp): the forced conversion of a value to an
// array index, the implicit constant expression conversions of integer literals and the implicit numeric conversions
// of the primitive values of the debuggee.
//
// The evaluation of the debuggee expression converts the primitive values in three ways. ForceCastToUint() reads the
// array index that the expression evaluation passes to the element access of an array: it follows the references,
// unboxes the value, rejects the values that cannot be an array index and converts the integer value to the index.
// ImplicitCastLiteral() converts the constant expression of an integer literal (an int or a long value) to the
// destination type of the assignment the way the C# compiler does, with the range checks of the implicit constant
// expression conversions (ECMA-334). ImplicitCast() converts the primitive value of any expression to the
// destination type by the implicit numeric conversions of C#: the conversion is selected at compile time by the
// source and the destination types, so an unsupported pair is rejected without a write of the destination value.
//
// The test doubles of cast_test_util.h serve the primitive values of the debuggee, and the reference and boxed value
// doubles of value_test_util.h serve the values that the cast layer dereferences and unboxes. The cast layer is
// compiled with the evaluation value helpers renamed for the evaluation value helper tests (see
// unit-tests/CMakeLists.txt), so the tests run it against the real evaluation value helpers
// (src/debugger/evaluation/evalhelpers/value.cpp), which dereference and unbox the values, and against the real
// primitive value layer (src/debugger/evaluation/primitivetypes/types.cpp); both are compiled into the test
// executable.
//
// The tests cover every primitive type of the debuggee, the values on the boundaries of the type ranges, the
// conversions that C# allows and the conversions that it rejects, and the failures of the reads and the writes
// through the managed debugging API.

#include "debugger/evaluation/primitivetypes/types.h"
#include "unit-tests/debugger/evaluation/evalhelpers/value_test_util.h"
#include "unit-tests/debugger/evaluation/primitivetypes/cast_test_util.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

namespace
{

namespace PrimitiveTypes = DNCDbg::PrimitiveTypes;

using CastTestUtil::FakeValue;
using ValueTestUtil::FakeBoxValue;
using ValueTestUtil::FakeReferenceValue;

using PrimitiveTypes::PrimitiveValue;

// The sentinel number that the tests store in the output of an index conversion before the call, so a test checks
// that a failed call leaves the number unchanged.
constexpr uint32_t sentinelNumber = 0xDEADBEEFU;

// The int value of the tests that check the requests and the failures of the layer, and the value that the reference
// chain test converts to an array index. The value is neither zero nor one, so a test tells the value from the count
// of the requests.
constexpr int32_t sampleInt32Value = 42;

// The unsigned int value that the boxed value test unboxes and converts to an array index. The value is neither zero
// nor one, so the test tells the value from the count of the requests.
constexpr uint32_t sampleUint32Value = 7U;

// The long value that the long literal read test converts. Like sampleInt32Value, the value is neither zero nor one,
// so the test tells the value from the count of the requests.
constexpr int64_t sampleInt64Value = 42;

// A case of an array index conversion: the primitive value of the debuggee and the number that
// ForceCastToUint() must report for the value.
struct IndexCase
{
    PrimitiveValue value;
    uint32_t expectedNumber;
};

// A case of a cast that produces a value: the source primitive value, the element type of the destination value and
// the primitive value that the destination value must hold after the cast.
struct CastCase
{
    PrimitiveValue sourceValue;
    CorElementType dstType;
    PrimitiveValue expectedValue;
};

// A case of a cast that reports an error: the source primitive value and the element type of the destination value.
struct CastErrorCase
{
    PrimitiveValue sourceValue;
    CorElementType dstType;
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

// Reads the value of the type from the bytes of a fake value, which hold the whole value of the element type.
template <typename T>
[[nodiscard]] T ReadValueBytes(const FakeValue &value)
{
    T readValue{};
    std::memcpy(&readValue, value.bytes.data(), sizeof(T));
    return readValue;
}

// Sets the element type and the bytes of the fake value from the primitive value, so the layer reads the primitive
// value as the source value of a cast.
void SetPrimitiveValue(FakeValue &value, const PrimitiveValue &primValue)
{
    value.elemType = PrimitiveTypes::GetCorElementType(primValue);
    value.bytes = std::visit([](const auto &arg) -> std::vector<uint8_t>
    {
        using T = std::decay_t<decltype(arg)>;

        if constexpr (std::is_same_v<T, std::monostate>)
        {
            return {};
        }
        else if constexpr (std::is_same_v<T, bool>)
        {
            return std::vector<uint8_t>{arg ? uint8_t{1} : uint8_t{0}};
        }
        else
        {
            return GetValueBytes(arg);
        }
    }, primValue);
}

// Reads the primitive value of the fake value from the element type and the bytes of the value.
[[nodiscard]] PrimitiveValue ReadPrimitiveValue(const FakeValue &value)
{
    switch (value.elemType)
    {
        case ELEMENT_TYPE_BOOLEAN:
            return value.bytes.at(0) != 0;
        case ELEMENT_TYPE_CHAR:
            return ReadValueBytes<WCHAR>(value);
        case ELEMENT_TYPE_I1:
            return ReadValueBytes<int8_t>(value);
        case ELEMENT_TYPE_U1:
            return ReadValueBytes<uint8_t>(value);
        case ELEMENT_TYPE_I2:
            return ReadValueBytes<int16_t>(value);
        case ELEMENT_TYPE_U2:
            return ReadValueBytes<uint16_t>(value);
        case ELEMENT_TYPE_I4:
            return ReadValueBytes<int32_t>(value);
        case ELEMENT_TYPE_U4:
            return ReadValueBytes<uint32_t>(value);
        case ELEMENT_TYPE_I8:
            return ReadValueBytes<int64_t>(value);
        case ELEMENT_TYPE_U8:
            return ReadValueBytes<uint64_t>(value);
        case ELEMENT_TYPE_R4:
            return ReadValueBytes<float>(value);
        case ELEMENT_TYPE_R8:
            return ReadValueBytes<double>(value);
        default:
            return {};
    }
}

// Returns the managed type name of the element type of the debuggee, for the failure messages of the tests.
[[nodiscard]] std::string_view GetElementTypeName(CorElementType elemType) noexcept
{
    switch (elemType)
    {
        case ELEMENT_TYPE_BOOLEAN:
            return "bool";
        case ELEMENT_TYPE_CHAR:
            return "char";
        case ELEMENT_TYPE_I1:
            return "sbyte";
        case ELEMENT_TYPE_U1:
            return "byte";
        case ELEMENT_TYPE_I2:
            return "short";
        case ELEMENT_TYPE_U2:
            return "ushort";
        case ELEMENT_TYPE_I4:
            return "int";
        case ELEMENT_TYPE_U4:
            return "uint";
        case ELEMENT_TYPE_I8:
            return "long";
        case ELEMENT_TYPE_U8:
            return "ulong";
        case ELEMENT_TYPE_R4:
            return "float";
        case ELEMENT_TYPE_R8:
            return "double";
        case ELEMENT_TYPE_I:
            return "nint";
        case ELEMENT_TYPE_U:
            return "nuint";
        default:
            return "not a primitive type";
    }
}

// Returns the description of a primitive value for the failure messages of the tests, for example "int 42".
[[nodiscard]] std::string DescribeValue(const PrimitiveValue &value)
{
    return std::string(PrimitiveTypes::GetManagedTypeName(value)) + " " + PrimitiveTypes::ToString(value);
}

// Returns the description of a cast for the failure messages of the tests, for example "int 42 to byte".
[[nodiscard]] std::string DescribeCastCase(const PrimitiveValue &sourceValue, CorElementType dstType)
{
    return DescribeValue(sourceValue) + " to " + std::string(GetElementTypeName(dstType));
}

// The fixture of the primitive types cast tests. The fixture keeps the source value and the destination value of the
// casts and wires the casts of the tests to them.
class PrimitiveTypesCastTest : public ::testing::Test
{
  protected:

    // Calls ForceCastToUint() with the primitive value as the source value. The number starts with the sentinel, so
    // a test can tell that a failed call left the number unchanged.
    [[nodiscard]] HRESULT ForceCastToIndex(const PrimitiveValue &primValue, uint32_t &number)
    {
        SetPrimitiveValue(m_srcValue, primValue);
        number = sentinelNumber;
        return PrimitiveTypes::ForceCastToUint(m_srcValue.AsValue(), number);
    }

    // Converts the source primitive value to the destination element type with ImplicitCastLiteral().
    [[nodiscard]] HRESULT CastLiteral(const PrimitiveValue &sourceValue, CorElementType dstType)
    {
        SetPrimitiveValue(m_srcValue, sourceValue);
        ConfigureDestination(dstType);
        return PrimitiveTypes::ImplicitCastLiteral(m_srcValue.AsValue(), m_dstValue.AsValue());
    }

    // Converts the source primitive value to the destination element type with ImplicitCast().
    [[nodiscard]] HRESULT CastImplicit(const PrimitiveValue &sourceValue, CorElementType dstType)
    {
        SetPrimitiveValue(m_srcValue, sourceValue);
        ConfigureDestination(dstType);
        return PrimitiveTypes::ImplicitCast(m_srcValue.AsValue(), m_dstValue.AsValue());
    }

    // Sets the element type of the destination value and removes the bytes that a previous cast stored, so a test
    // checks that a rejected cast writes no value.
    void ConfigureDestination(CorElementType elemType)
    {
        m_dstValue.elemType = elemType;
        m_dstValue.bytes.clear();
    }

  public:

    // The source value and the destination value of the casts.
    FakeValue m_srcValue;
    FakeValue m_dstValue;
};

// -----------------------------------------------------------------------------
// Array index conversion
// -----------------------------------------------------------------------------

// Every integer type of the debuggee converts to an array index, including the long and the unsigned long values
// that hold the largest value of the unsigned int type, and the layer reads the primitive value once per conversion.
TEST_F(PrimitiveTypesCastTest, ForceCastToUintAcceptsIntegerValues)
{
    constexpr std::array cases{
        IndexCase{PrimitiveValue{uint8_t{0}}, 0U},
        IndexCase{PrimitiveValue{uint8_t{200}}, 200U},
        IndexCase{PrimitiveValue{uint8_t{255}}, 255U},
        IndexCase{PrimitiveValue{int8_t{127}}, 127U},
        IndexCase{PrimitiveValue{uint16_t{65535}}, 65535U},
        IndexCase{PrimitiveValue{int16_t{32767}}, 32767U},
        IndexCase{PrimitiveValue{WCHAR{'A'}}, 65U},
        IndexCase{PrimitiveValue{WCHAR{static_cast<WCHAR>(0xFFFF)}}, 65535U},
        IndexCase{PrimitiveValue{uint32_t{4294967295U}}, 4294967295U},
        IndexCase{PrimitiveValue{int32_t{2147483647}}, 2147483647U},
        IndexCase{PrimitiveValue{int32_t{0}}, 0U},
        IndexCase{PrimitiveValue{uint64_t{4294967295ULL}}, 4294967295U},
        IndexCase{PrimitiveValue{int64_t{4294967295LL}}, 4294967295U},
        IndexCase{PrimitiveValue{int64_t{0}}, 0U},
    };

    for (const IndexCase &testCase : cases)
    {
        const std::string description = DescribeValue(testCase.value);
        uint32_t number = 0;
        const HRESULT hr = ForceCastToIndex(testCase.value, number);

        ASSERT_EQ(hr, S_OK) << description;
        EXPECT_EQ(number, testCase.expectedNumber) << description;
    }

    EXPECT_EQ(m_srcValue.getTypeCalls, cases.size());
    EXPECT_EQ(m_srcValue.getValueCalls, cases.size());
    EXPECT_EQ(m_srcValue.getSizeCalls, 0U);
    EXPECT_EQ(m_srcValue.setValueCalls, 0U);
}

// A bool value and a floating point value are not array indexes, whatever the value is, so the layer reports an
// invalid argument and leaves the number unchanged.
TEST_F(PrimitiveTypesCastTest, ForceCastToUintRejectsBoolAndFloatingPointValues)
{
    constexpr std::array cases{
        PrimitiveValue{true},
        PrimitiveValue{false},
        PrimitiveValue{float{0.0F}},
        PrimitiveValue{float{1.5F}},
        PrimitiveValue{float{-1.5F}},
        PrimitiveValue{std::numeric_limits<float>::quiet_NaN()},
        PrimitiveValue{std::numeric_limits<float>::infinity()},
        PrimitiveValue{double{0.0}},
        PrimitiveValue{double{1.5}},
        PrimitiveValue{double{-1.5}},
        PrimitiveValue{std::numeric_limits<double>::quiet_NaN()},
        PrimitiveValue{std::numeric_limits<double>::infinity()},
    };

    for (const PrimitiveValue &value : cases)
    {
        const std::string description = DescribeValue(value);
        uint32_t number = 0;
        const HRESULT hr = ForceCastToIndex(value, number);

        EXPECT_EQ(hr, E_INVALIDARG) << description;
        EXPECT_EQ(number, sentinelNumber) << description;
    }

    EXPECT_EQ(m_srcValue.getValueCalls, cases.size());
    EXPECT_EQ(m_srcValue.setValueCalls, 0U);
}

// A negative signed value is not an array index, so the layer reports an invalid argument for every signed integer
// type and leaves the number unchanged.
TEST_F(PrimitiveTypesCastTest, ForceCastToUintRejectsNegativeValues)
{
    constexpr std::array cases{
        PrimitiveValue{int8_t{-1}},  PrimitiveValue{int8_t{-128}},
        PrimitiveValue{int16_t{-1}}, PrimitiveValue{int16_t{-32768}},
        PrimitiveValue{int32_t{-1}}, PrimitiveValue{std::numeric_limits<int32_t>::min()},
        PrimitiveValue{int64_t{-1}}, PrimitiveValue{std::numeric_limits<int64_t>::min()},
    };

    for (const PrimitiveValue &value : cases)
    {
        const std::string description = DescribeValue(value);
        uint32_t number = 0;
        const HRESULT hr = ForceCastToIndex(value, number);

        EXPECT_EQ(hr, E_INVALIDARG) << description;
        EXPECT_EQ(number, sentinelNumber) << description;
    }

    EXPECT_EQ(m_srcValue.getValueCalls, cases.size());
    EXPECT_EQ(m_srcValue.setValueCalls, 0U);
}

// A value that does not fit into the unsigned int type is not an array index, so the layer reports an invalid
// argument for every long and unsigned long value above the type range and leaves the number unchanged.
TEST_F(PrimitiveTypesCastTest, ForceCastToUintRejectsValuesOutOfUintRange)
{
    constexpr std::array cases{
        PrimitiveValue{int64_t{4294967296LL}},
        PrimitiveValue{std::numeric_limits<int64_t>::max()},
        PrimitiveValue{uint64_t{4294967296ULL}},
        PrimitiveValue{uint64_t{9223372036854775808ULL}},
        PrimitiveValue{std::numeric_limits<uint64_t>::max()},
    };

    for (const PrimitiveValue &value : cases)
    {
        const std::string description = DescribeValue(value);
        uint32_t number = 0;
        const HRESULT hr = ForceCastToIndex(value, number);

        EXPECT_EQ(hr, E_INVALIDARG) << description;
        EXPECT_EQ(number, sentinelNumber) << description;
    }

    EXPECT_EQ(m_srcValue.getValueCalls, cases.size());
    EXPECT_EQ(m_srcValue.setValueCalls, 0U);
}

// A value that is not a primitive value is not an array index, so the layer reports an invalid argument without
// reading the value and leaves the number unchanged.
TEST_F(PrimitiveTypesCastTest, ForceCastToUintRejectsNonPrimitiveValues)
{
    constexpr std::array elemTypes{
        ELEMENT_TYPE_STRING, ELEMENT_TYPE_CLASS, ELEMENT_TYPE_VALUETYPE, ELEMENT_TYPE_ARRAY,
        ELEMENT_TYPE_OBJECT, ELEMENT_TYPE_I,     ELEMENT_TYPE_U,         ELEMENT_TYPE_MAX,
    };

    for (const CorElementType elemType : elemTypes)
    {
        const std::string description(GetElementTypeName(elemType));
        m_srcValue.elemType = elemType;
        m_srcValue.bytes = GetValueBytes(sampleInt32Value);

        uint32_t number = sentinelNumber;
        const HRESULT hr = PrimitiveTypes::ForceCastToUint(m_srcValue.AsValue(), number);

        EXPECT_EQ(hr, E_INVALIDARG) << description;
        EXPECT_EQ(number, sentinelNumber) << description;
    }

    EXPECT_EQ(m_srcValue.getTypeCalls, elemTypes.size());
    EXPECT_EQ(m_srcValue.getValueCalls, 0U);
    EXPECT_EQ(m_srcValue.setValueCalls, 0U);
}

// A failed read of the element type of the value, a failed read of the value and a value without the generic value
// interface are reported to the caller, and the number stays unchanged.
TEST_F(PrimitiveTypesCastTest, ForceCastToUintReportsFailedPrimitiveReads)
{
    SetPrimitiveValue(m_srcValue, PrimitiveValue{sampleInt32Value});

    uint32_t number = sentinelNumber;

    m_srcValue.getTypeResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::ForceCastToUint(m_srcValue.AsValue(), number), E_FAIL);
    EXPECT_EQ(number, sentinelNumber);
    EXPECT_EQ(m_srcValue.getValueCalls, 0U);

    m_srcValue.getTypeResult = S_OK;
    m_srcValue.getValueResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::ForceCastToUint(m_srcValue.AsValue(), number), E_FAIL);
    EXPECT_EQ(number, sentinelNumber);
    EXPECT_EQ(m_srcValue.getValueCalls, 1U);

    m_srcValue.getValueResult = S_OK;
    m_srcValue.supportGenericValue = false;
    EXPECT_EQ(PrimitiveTypes::ForceCastToUint(m_srcValue.AsValue(), number), E_NOINTERFACE);
    EXPECT_EQ(number, sentinelNumber);
    EXPECT_EQ(m_srcValue.getValueCalls, 1U);
}

// The layer follows the chain of references to the primitive value, so a reference to a reference converts the
// value that the last reference of the chain points to.
TEST_F(PrimitiveTypesCastTest, ForceCastToUintFollowsReferenceChain)
{
    SetPrimitiveValue(m_srcValue, PrimitiveValue{sampleInt32Value});
    FakeReferenceValue innerReference;
    innerReference.pDereferencedValue = m_srcValue.AsValue();
    FakeReferenceValue outerReference;
    outerReference.pDereferencedValue = innerReference.AsValue();

    uint32_t number = 0;
    EXPECT_EQ(PrimitiveTypes::ForceCastToUint(outerReference.AsValue(), number), S_OK);
    EXPECT_EQ(number, static_cast<uint32_t>(sampleInt32Value));
    EXPECT_EQ(outerReference.isNullCalls, 1U);
    EXPECT_EQ(outerReference.dereferenceCalls, 1U);
    EXPECT_EQ(innerReference.isNullCalls, 1U);
    EXPECT_EQ(innerReference.dereferenceCalls, 1U);
    EXPECT_EQ(m_srcValue.getValueCalls, 1U);
}

// A null reference carries no value, so the layer reports an invalid argument without dereferencing the reference
// and leaves the number unchanged.
TEST_F(PrimitiveTypesCastTest, ForceCastToUintRejectsNullReference)
{
    FakeReferenceValue reference;
    reference.isNull = TRUE;

    uint32_t number = sentinelNumber;
    EXPECT_EQ(PrimitiveTypes::ForceCastToUint(reference.AsValue(), number), E_INVALIDARG);
    EXPECT_EQ(number, sentinelNumber);
    EXPECT_EQ(reference.isNullCalls, 1U);
    EXPECT_EQ(reference.dereferenceCalls, 0U);
    EXPECT_EQ(m_srcValue.getTypeCalls, 0U);
}

// A reference chain that ends in a null reference carries no value either, so the layer reports an invalid argument
// after it follows the chain and leaves the number unchanged.
TEST_F(PrimitiveTypesCastTest, ForceCastToUintRejectsNullReferenceInChain)
{
    FakeReferenceValue nullReference;
    nullReference.isNull = TRUE;
    FakeReferenceValue outerReference;
    outerReference.pDereferencedValue = nullReference.AsValue();

    uint32_t number = sentinelNumber;
    EXPECT_EQ(PrimitiveTypes::ForceCastToUint(outerReference.AsValue(), number), E_INVALIDARG);
    EXPECT_EQ(number, sentinelNumber);
    EXPECT_EQ(outerReference.isNullCalls, 1U);
    EXPECT_EQ(outerReference.dereferenceCalls, 1U);
    EXPECT_EQ(nullReference.isNullCalls, 1U);
    EXPECT_EQ(nullReference.dereferenceCalls, 0U);
    EXPECT_EQ(m_srcValue.getTypeCalls, 0U);
}

// The layer unboxes a boxed primitive value, so a reference to a boxed value converts the primitive value that the
// box holds.
TEST_F(PrimitiveTypesCastTest, ForceCastToUintUnboxesBoxedValue)
{
    SetPrimitiveValue(m_srcValue, PrimitiveValue{sampleUint32Value});
    FakeBoxValue box;
    box.pObjectValue = m_srcValue.AsObjectValue();
    FakeReferenceValue reference;
    reference.pDereferencedValue = box.AsValue();

    uint32_t number = 0;
    EXPECT_EQ(PrimitiveTypes::ForceCastToUint(reference.AsValue(), number), S_OK);
    EXPECT_EQ(number, sampleUint32Value);
    EXPECT_EQ(reference.dereferenceCalls, 1U);
    EXPECT_EQ(box.getObjectCalls, 1U);
    EXPECT_EQ(m_srcValue.getValueCalls, 1U);
}

// The layer unboxes a boxed value without a reference in front of it as well, so a boxed value that reaches the layer
// directly converts the primitive value that the box holds.
TEST_F(PrimitiveTypesCastTest, ForceCastToUintUnboxesBoxedValueDirectly)
{
    SetPrimitiveValue(m_srcValue, PrimitiveValue{sampleInt32Value});
    FakeBoxValue box;
    box.pObjectValue = m_srcValue.AsObjectValue();

    uint32_t number = 0;
    EXPECT_EQ(PrimitiveTypes::ForceCastToUint(box.AsValue(), number), S_OK);
    EXPECT_EQ(number, static_cast<uint32_t>(sampleInt32Value));
    EXPECT_EQ(box.getObjectCalls, 1U);
    EXPECT_EQ(m_srcValue.getValueCalls, 1U);
}

// The failures of the reference and of the box are reported to the caller, and the number stays unchanged.
TEST_F(PrimitiveTypesCastTest, ForceCastToUintReportsFailedReferenceAndBoxReads)
{
    SetPrimitiveValue(m_srcValue, PrimitiveValue{sampleInt32Value});
    uint32_t number = sentinelNumber;

    FakeReferenceValue failingNullReference;
    failingNullReference.isNullResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::ForceCastToUint(failingNullReference.AsValue(), number), E_FAIL);
    EXPECT_EQ(number, sentinelNumber);
    EXPECT_EQ(failingNullReference.dereferenceCalls, 0U);

    FakeReferenceValue failingReference;
    failingReference.dereferenceResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::ForceCastToUint(failingReference.AsValue(), number), E_FAIL);
    EXPECT_EQ(number, sentinelNumber);
    EXPECT_EQ(failingReference.dereferenceCalls, 1U);

    // A reference that reports success without a value leaves the walk without a value to read.
    FakeReferenceValue emptyReference;
    EXPECT_EQ(PrimitiveTypes::ForceCastToUint(emptyReference.AsValue(), number), E_FAIL);
    EXPECT_EQ(number, sentinelNumber);

    FakeBoxValue failingBox;
    failingBox.pObjectValue = m_srcValue.AsObjectValue();
    failingBox.getObjectResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::ForceCastToUint(failingBox.AsValue(), number), E_FAIL);
    EXPECT_EQ(number, sentinelNumber);
    EXPECT_EQ(failingBox.getObjectCalls, 1U);
    EXPECT_EQ(m_srcValue.getTypeCalls, 0U);
}

// -----------------------------------------------------------------------------
// Implicit constant expression conversions
// -----------------------------------------------------------------------------

// An int literal converts to the integer types whose range holds its value (sbyte, byte, short, ushort, int, uint,
// long and ulong) and to the floating point types whatever its value is (ECMA-334, implicit constant expression
// conversions and implicit numeric conversions).
TEST_F(PrimitiveTypesCastTest, ImplicitCastLiteralIntAcceptsDestinationTypes)
{
    constexpr std::array cases{
        CastCase{PrimitiveValue{int32_t{0}}, ELEMENT_TYPE_I1, PrimitiveValue{int8_t{0}}},
        CastCase{PrimitiveValue{int32_t{-128}}, ELEMENT_TYPE_I1, PrimitiveValue{int8_t{-128}}},
        CastCase{PrimitiveValue{int32_t{127}}, ELEMENT_TYPE_I1, PrimitiveValue{int8_t{127}}},
        CastCase{PrimitiveValue{int32_t{0}}, ELEMENT_TYPE_U1, PrimitiveValue{uint8_t{0}}},
        CastCase{PrimitiveValue{int32_t{255}}, ELEMENT_TYPE_U1, PrimitiveValue{uint8_t{255}}},
        CastCase{PrimitiveValue{int32_t{-32768}}, ELEMENT_TYPE_I2, PrimitiveValue{int16_t{-32768}}},
        CastCase{PrimitiveValue{int32_t{32767}}, ELEMENT_TYPE_I2, PrimitiveValue{int16_t{32767}}},
        CastCase{PrimitiveValue{int32_t{0}}, ELEMENT_TYPE_U2, PrimitiveValue{uint16_t{0}}},
        CastCase{PrimitiveValue{int32_t{65535}}, ELEMENT_TYPE_U2, PrimitiveValue{uint16_t{65535}}},
        CastCase{PrimitiveValue{int32_t{42}}, ELEMENT_TYPE_I4, PrimitiveValue{int32_t{42}}},
        CastCase{PrimitiveValue{std::numeric_limits<int32_t>::min()}, ELEMENT_TYPE_I4,
                 PrimitiveValue{std::numeric_limits<int32_t>::min()}},
        CastCase{PrimitiveValue{std::numeric_limits<int32_t>::max()}, ELEMENT_TYPE_I4,
                 PrimitiveValue{std::numeric_limits<int32_t>::max()}},
        CastCase{PrimitiveValue{int32_t{0}}, ELEMENT_TYPE_U4, PrimitiveValue{uint32_t{0U}}},
        CastCase{PrimitiveValue{std::numeric_limits<int32_t>::max()}, ELEMENT_TYPE_U4,
                 PrimitiveValue{uint32_t{2147483647U}}},
        CastCase{PrimitiveValue{int32_t{-42}}, ELEMENT_TYPE_I8, PrimitiveValue{int64_t{-42}}},
        CastCase{PrimitiveValue{std::numeric_limits<int32_t>::min()}, ELEMENT_TYPE_I8,
                 PrimitiveValue{int64_t{-2147483648LL}}},
        CastCase{PrimitiveValue{int32_t{42}}, ELEMENT_TYPE_U8, PrimitiveValue{uint64_t{42ULL}}},
        CastCase{PrimitiveValue{std::numeric_limits<int32_t>::max()}, ELEMENT_TYPE_U8,
                 PrimitiveValue{uint64_t{2147483647ULL}}},
        CastCase{PrimitiveValue{int32_t{0}}, ELEMENT_TYPE_R4, PrimitiveValue{float{0.0F}}},
        CastCase{PrimitiveValue{int32_t{-42}}, ELEMENT_TYPE_R4, PrimitiveValue{float{-42.0F}}},
        // The int literal above 2^24 rounds to the nearest float value, the same way as the C# cast does.
        CastCase{PrimitiveValue{int32_t{16777217}}, ELEMENT_TYPE_R4, PrimitiveValue{float{16777216.0F}}},
        CastCase{PrimitiveValue{std::numeric_limits<int32_t>::max()}, ELEMENT_TYPE_R4,
                 PrimitiveValue{static_cast<float>(std::numeric_limits<int32_t>::max())}},
        CastCase{PrimitiveValue{int32_t{0}}, ELEMENT_TYPE_R8, PrimitiveValue{double{0.0}}},
        CastCase{PrimitiveValue{std::numeric_limits<int32_t>::min()}, ELEMENT_TYPE_R8,
                 PrimitiveValue{double{-2147483648.0}}},
        CastCase{PrimitiveValue{std::numeric_limits<int32_t>::max()}, ELEMENT_TYPE_R8,
                 PrimitiveValue{double{2147483647.0}}},
    };

    for (const CastCase &testCase : cases)
    {
        const std::string description = DescribeCastCase(testCase.sourceValue, testCase.dstType);
        const HRESULT hr = CastLiteral(testCase.sourceValue, testCase.dstType);

        ASSERT_EQ(hr, S_OK) << description;
        EXPECT_EQ(ReadPrimitiveValue(m_dstValue), testCase.expectedValue) << description;
    }

    EXPECT_EQ(m_srcValue.getValueCalls, cases.size());
    EXPECT_EQ(m_dstValue.setValueCalls, cases.size());
}

// A long literal converts to the long type, to the unsigned long type when its value is non-negative, and to the
// floating point types whatever its value is (ECMA-334, implicit constant expression conversions and implicit
// numeric conversions).
TEST_F(PrimitiveTypesCastTest, ImplicitCastLiteralLongAcceptsDestinationTypes)
{
    constexpr std::array cases{
        CastCase{PrimitiveValue{int64_t{0}}, ELEMENT_TYPE_I8, PrimitiveValue{int64_t{0}}},
        CastCase{PrimitiveValue{int64_t{-42}}, ELEMENT_TYPE_I8, PrimitiveValue{int64_t{-42}}},
        CastCase{PrimitiveValue{std::numeric_limits<int64_t>::min()}, ELEMENT_TYPE_I8,
                 PrimitiveValue{std::numeric_limits<int64_t>::min()}},
        CastCase{PrimitiveValue{std::numeric_limits<int64_t>::max()}, ELEMENT_TYPE_I8,
                 PrimitiveValue{std::numeric_limits<int64_t>::max()}},
        CastCase{PrimitiveValue{int64_t{0}}, ELEMENT_TYPE_U8, PrimitiveValue{uint64_t{0ULL}}},
        CastCase{PrimitiveValue{int64_t{42}}, ELEMENT_TYPE_U8, PrimitiveValue{uint64_t{42ULL}}},
        CastCase{PrimitiveValue{std::numeric_limits<int64_t>::max()}, ELEMENT_TYPE_U8,
                 PrimitiveValue{uint64_t{9223372036854775807ULL}}},
        CastCase{PrimitiveValue{int64_t{0}}, ELEMENT_TYPE_R4, PrimitiveValue{float{0.0F}}},
        CastCase{PrimitiveValue{int64_t{-42}}, ELEMENT_TYPE_R4, PrimitiveValue{float{-42.0F}}},
        CastCase{PrimitiveValue{std::numeric_limits<int64_t>::min()}, ELEMENT_TYPE_R4,
                 PrimitiveValue{static_cast<float>(std::numeric_limits<int64_t>::min())}},
        CastCase{PrimitiveValue{std::numeric_limits<int64_t>::max()}, ELEMENT_TYPE_R4,
                 PrimitiveValue{static_cast<float>(std::numeric_limits<int64_t>::max())}},
        CastCase{PrimitiveValue{int64_t{0}}, ELEMENT_TYPE_R8, PrimitiveValue{double{0.0}}},
        CastCase{PrimitiveValue{int64_t{42}}, ELEMENT_TYPE_R8, PrimitiveValue{double{42.0}}},
        CastCase{PrimitiveValue{std::numeric_limits<int64_t>::min()}, ELEMENT_TYPE_R8,
                 PrimitiveValue{static_cast<double>(std::numeric_limits<int64_t>::min())}},
        CastCase{PrimitiveValue{std::numeric_limits<int64_t>::max()}, ELEMENT_TYPE_R8,
                 PrimitiveValue{static_cast<double>(std::numeric_limits<int64_t>::max())}},
    };

    for (const CastCase &testCase : cases)
    {
        const std::string description = DescribeCastCase(testCase.sourceValue, testCase.dstType);
        const HRESULT hr = CastLiteral(testCase.sourceValue, testCase.dstType);

        ASSERT_EQ(hr, S_OK) << description;
        EXPECT_EQ(ReadPrimitiveValue(m_dstValue), testCase.expectedValue) << description;
    }

    EXPECT_EQ(m_srcValue.getValueCalls, cases.size());
    EXPECT_EQ(m_dstValue.setValueCalls, cases.size());
}

// An int literal that is outside the range of the destination type is rejected, whatever signed or unsigned integer
// type the destination value has, and the destination value keeps no bytes.
TEST_F(PrimitiveTypesCastTest, ImplicitCastLiteralIntRejectsValuesOutOfDestinationRange)
{
    constexpr std::array cases{
        CastErrorCase{PrimitiveValue{int32_t{-129}}, ELEMENT_TYPE_I1},
        CastErrorCase{PrimitiveValue{int32_t{128}}, ELEMENT_TYPE_I1},
        CastErrorCase{PrimitiveValue{int32_t{-1}}, ELEMENT_TYPE_U1},
        CastErrorCase{PrimitiveValue{int32_t{256}}, ELEMENT_TYPE_U1},
        CastErrorCase{PrimitiveValue{int32_t{-32769}}, ELEMENT_TYPE_I2},
        CastErrorCase{PrimitiveValue{int32_t{32768}}, ELEMENT_TYPE_I2},
        CastErrorCase{PrimitiveValue{int32_t{-1}}, ELEMENT_TYPE_U2},
        CastErrorCase{PrimitiveValue{int32_t{65536}}, ELEMENT_TYPE_U2},
        CastErrorCase{PrimitiveValue{int32_t{-1}}, ELEMENT_TYPE_U4},
        CastErrorCase{PrimitiveValue{std::numeric_limits<int32_t>::min()}, ELEMENT_TYPE_U4},
        CastErrorCase{PrimitiveValue{int32_t{-1}}, ELEMENT_TYPE_U8},
        CastErrorCase{PrimitiveValue{std::numeric_limits<int32_t>::min()}, ELEMENT_TYPE_U8},
    };

    for (const CastErrorCase &testCase : cases)
    {
        const std::string description = DescribeCastCase(testCase.sourceValue, testCase.dstType);
        const HRESULT hr = CastLiteral(testCase.sourceValue, testCase.dstType);

        EXPECT_EQ(hr, E_INVALIDARG) << description;
        EXPECT_TRUE(m_dstValue.bytes.empty()) << description;
    }

    EXPECT_EQ(m_dstValue.setValueCalls, 0U);
}

// A long literal converts only to the long type, to the unsigned long type when its value is non-negative, and to
// the floating point types, so the layer rejects a long literal for the other integer destinations, for a bool
// destination and for the destinations that are not primitive types. An int literal is not implicitly convertible to
// a bool destination or a char destination either.
TEST_F(PrimitiveTypesCastTest, ImplicitCastLiteralRejectsUnsupportedDestinations)
{
    constexpr std::array cases{
        CastErrorCase{PrimitiveValue{int32_t{0}}, ELEMENT_TYPE_BOOLEAN},
        CastErrorCase{PrimitiveValue{int32_t{1}}, ELEMENT_TYPE_BOOLEAN},
        CastErrorCase{PrimitiveValue{int32_t{0}}, ELEMENT_TYPE_CHAR},
        CastErrorCase{PrimitiveValue{int32_t{65}}, ELEMENT_TYPE_CHAR},
        CastErrorCase{PrimitiveValue{int32_t{42}}, ELEMENT_TYPE_STRING},
        CastErrorCase{PrimitiveValue{int32_t{42}}, ELEMENT_TYPE_CLASS},
        CastErrorCase{PrimitiveValue{int32_t{42}}, ELEMENT_TYPE_VALUETYPE},
        CastErrorCase{PrimitiveValue{int32_t{42}}, ELEMENT_TYPE_ARRAY},
        CastErrorCase{PrimitiveValue{int32_t{42}}, ELEMENT_TYPE_OBJECT},
        CastErrorCase{PrimitiveValue{int32_t{42}}, ELEMENT_TYPE_I},
        CastErrorCase{PrimitiveValue{int32_t{42}}, ELEMENT_TYPE_U},
        CastErrorCase{PrimitiveValue{int32_t{42}}, ELEMENT_TYPE_MAX},
        CastErrorCase{PrimitiveValue{int64_t{1}}, ELEMENT_TYPE_I1},
        CastErrorCase{PrimitiveValue{int64_t{1}}, ELEMENT_TYPE_U1},
        CastErrorCase{PrimitiveValue{int64_t{1}}, ELEMENT_TYPE_I2},
        CastErrorCase{PrimitiveValue{int64_t{1}}, ELEMENT_TYPE_U2},
        CastErrorCase{PrimitiveValue{int64_t{1}}, ELEMENT_TYPE_I4},
        CastErrorCase{PrimitiveValue{int64_t{1}}, ELEMENT_TYPE_U4},
        CastErrorCase{PrimitiveValue{int64_t{0}}, ELEMENT_TYPE_BOOLEAN},
        CastErrorCase{PrimitiveValue{int64_t{65}}, ELEMENT_TYPE_CHAR},
        CastErrorCase{PrimitiveValue{int64_t{1}}, ELEMENT_TYPE_STRING},
        CastErrorCase{PrimitiveValue{int64_t{1}}, ELEMENT_TYPE_CLASS},
        CastErrorCase{PrimitiveValue{int64_t{1}}, ELEMENT_TYPE_VALUETYPE},
        CastErrorCase{PrimitiveValue{int64_t{1}}, ELEMENT_TYPE_ARRAY},
        CastErrorCase{PrimitiveValue{int64_t{1}}, ELEMENT_TYPE_OBJECT},
        CastErrorCase{PrimitiveValue{int64_t{1}}, ELEMENT_TYPE_I},
        CastErrorCase{PrimitiveValue{int64_t{1}}, ELEMENT_TYPE_U},
        CastErrorCase{PrimitiveValue{int64_t{1}}, ELEMENT_TYPE_MAX},
        CastErrorCase{PrimitiveValue{int64_t{-1}}, ELEMENT_TYPE_U8},
        CastErrorCase{PrimitiveValue{int64_t{-42}}, ELEMENT_TYPE_U8},
        CastErrorCase{PrimitiveValue{std::numeric_limits<int64_t>::min()}, ELEMENT_TYPE_U8},
    };

    for (const CastErrorCase &testCase : cases)
    {
        const std::string description = DescribeCastCase(testCase.sourceValue, testCase.dstType);
        const HRESULT hr = CastLiteral(testCase.sourceValue, testCase.dstType);

        EXPECT_EQ(hr, E_INVALIDARG) << description;
        EXPECT_TRUE(m_dstValue.bytes.empty()) << description;
    }

    EXPECT_EQ(m_dstValue.setValueCalls, 0U);
}

// A source value that is neither an int nor a long value is not an operand of the implicit constant expression
// conversions, so the layer reports an invalid argument before it reads the destination value.
TEST_F(PrimitiveTypesCastTest, ImplicitCastLiteralRejectsNonLiteralSourceTypes)
{
    constexpr std::array elemTypes{
        ELEMENT_TYPE_BOOLEAN, ELEMENT_TYPE_CHAR,  ELEMENT_TYPE_I1, ELEMENT_TYPE_U1, ELEMENT_TYPE_I2,
        ELEMENT_TYPE_U2,      ELEMENT_TYPE_U4,    ELEMENT_TYPE_U8, ELEMENT_TYPE_R4, ELEMENT_TYPE_R8,
        ELEMENT_TYPE_STRING,  ELEMENT_TYPE_CLASS, ELEMENT_TYPE_I,  ELEMENT_TYPE_U,  ELEMENT_TYPE_MAX,
    };

    for (const CorElementType elemType : elemTypes)
    {
        const std::string description(GetElementTypeName(elemType));
        m_srcValue.elemType = elemType;
        m_srcValue.bytes = GetValueBytes(sampleInt32Value);
        ConfigureDestination(ELEMENT_TYPE_I4);

        const HRESULT hr = PrimitiveTypes::ImplicitCastLiteral(m_srcValue.AsValue(), m_dstValue.AsValue());

        EXPECT_EQ(hr, E_INVALIDARG) << description;
        EXPECT_TRUE(m_dstValue.bytes.empty()) << description;
    }

    EXPECT_EQ(m_srcValue.getValueCalls, 0U);
    EXPECT_EQ(m_dstValue.getTypeCalls, 0U);
    EXPECT_EQ(m_dstValue.setValueCalls, 0U);
}

// A failed read of the source or of the destination value, a value without the generic value interface and a failed
// write of the destination value are reported to the caller, and the destination value keeps no bytes.
TEST_F(PrimitiveTypesCastTest, ImplicitCastLiteralReportsFailedReads)
{
    SetPrimitiveValue(m_srcValue, PrimitiveValue{sampleInt32Value});
    ConfigureDestination(ELEMENT_TYPE_I4);

    m_srcValue.getTypeResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::ImplicitCastLiteral(m_srcValue.AsValue(), m_dstValue.AsValue()), E_FAIL);
    EXPECT_EQ(m_dstValue.getTypeCalls, 0U);

    m_srcValue.getTypeResult = S_OK;
    m_dstValue.getTypeResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::ImplicitCastLiteral(m_srcValue.AsValue(), m_dstValue.AsValue()), E_FAIL);
    EXPECT_EQ(m_srcValue.getValueCalls, 0U);

    m_dstValue.getTypeResult = S_OK;
    m_srcValue.supportGenericValue = false;
    EXPECT_EQ(PrimitiveTypes::ImplicitCastLiteral(m_srcValue.AsValue(), m_dstValue.AsValue()), E_NOINTERFACE);
    EXPECT_EQ(m_srcValue.getValueCalls, 0U);
    EXPECT_EQ(m_dstValue.getValueCalls, 0U);

    m_srcValue.supportGenericValue = true;
    m_dstValue.supportGenericValue = false;
    EXPECT_EQ(PrimitiveTypes::ImplicitCastLiteral(m_srcValue.AsValue(), m_dstValue.AsValue()), E_NOINTERFACE);
    EXPECT_EQ(m_srcValue.getValueCalls, 0U);

    m_dstValue.supportGenericValue = true;
    m_srcValue.getValueResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::ImplicitCastLiteral(m_srcValue.AsValue(), m_dstValue.AsValue()), E_FAIL);
    EXPECT_EQ(m_dstValue.setValueCalls, 0U);

    m_srcValue.getValueResult = S_OK;
    m_dstValue.setValueResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::ImplicitCastLiteral(m_srcValue.AsValue(), m_dstValue.AsValue()), E_FAIL);
    EXPECT_EQ(m_dstValue.setValueCalls, 1U);
    EXPECT_TRUE(m_dstValue.bytes.empty());
}

// The conversion of a long literal reads the 8-byte source value, so a failed read is reported to the caller, and
// the destination value keeps no bytes.
TEST_F(PrimitiveTypesCastTest, ImplicitCastLiteralReportsFailedLongRead)
{
    SetPrimitiveValue(m_srcValue, PrimitiveValue{sampleInt64Value});
    ConfigureDestination(ELEMENT_TYPE_I8);
    m_srcValue.getValueResult = E_FAIL;

    EXPECT_EQ(PrimitiveTypes::ImplicitCastLiteral(m_srcValue.AsValue(), m_dstValue.AsValue()), E_FAIL);
    EXPECT_EQ(m_srcValue.getValueCalls, 1U);
    EXPECT_EQ(m_dstValue.setValueCalls, 0U);
    EXPECT_TRUE(m_dstValue.bytes.empty());
}

// -----------------------------------------------------------------------------
// Implicit numeric conversions
// -----------------------------------------------------------------------------

// The implicit numeric conversions of the C# specification: the source primitive value, the element type of the
// destination value and the primitive value that the destination value must hold after the conversion. The identity
// conversions are included, since a value converts to its own type as well.
constexpr std::array implicitCastCases{
    // bool
    CastCase{PrimitiveValue{true}, ELEMENT_TYPE_BOOLEAN, PrimitiveValue{true}},
    CastCase{PrimitiveValue{false}, ELEMENT_TYPE_BOOLEAN, PrimitiveValue{false}},

    // char
    CastCase{PrimitiveValue{WCHAR{'A'}}, ELEMENT_TYPE_CHAR, PrimitiveValue{WCHAR{'A'}}},
    CastCase{PrimitiveValue{WCHAR{'A'}}, ELEMENT_TYPE_U2, PrimitiveValue{uint16_t{65}}},
    CastCase{PrimitiveValue{WCHAR{'A'}}, ELEMENT_TYPE_I4, PrimitiveValue{int32_t{65}}},
    CastCase{PrimitiveValue{WCHAR{'A'}}, ELEMENT_TYPE_U4, PrimitiveValue{uint32_t{65U}}},
    CastCase{PrimitiveValue{WCHAR{'A'}}, ELEMENT_TYPE_I8, PrimitiveValue{int64_t{65}}},
    CastCase{PrimitiveValue{WCHAR{'A'}}, ELEMENT_TYPE_U8, PrimitiveValue{uint64_t{65ULL}}},
    CastCase{PrimitiveValue{WCHAR{'A'}}, ELEMENT_TYPE_R4, PrimitiveValue{float{65.0F}}},
    CastCase{PrimitiveValue{WCHAR{'A'}}, ELEMENT_TYPE_R8, PrimitiveValue{double{65.0}}},
    CastCase{PrimitiveValue{WCHAR{static_cast<WCHAR>(0xFFFF)}}, ELEMENT_TYPE_I4, PrimitiveValue{int32_t{65535}}},
    CastCase{PrimitiveValue{WCHAR{static_cast<WCHAR>(0xFFFF)}}, ELEMENT_TYPE_U2, PrimitiveValue{uint16_t{65535}}},
    CastCase{PrimitiveValue{WCHAR{static_cast<WCHAR>(0xFFFF)}}, ELEMENT_TYPE_U8, PrimitiveValue{uint64_t{65535ULL}}},

    // sbyte
    CastCase{PrimitiveValue{int8_t{-128}}, ELEMENT_TYPE_I1, PrimitiveValue{int8_t{-128}}},
    CastCase{PrimitiveValue{int8_t{-5}}, ELEMENT_TYPE_I2, PrimitiveValue{int16_t{-5}}},
    CastCase{PrimitiveValue{int8_t{-5}}, ELEMENT_TYPE_I4, PrimitiveValue{int32_t{-5}}},
    CastCase{PrimitiveValue{int8_t{-5}}, ELEMENT_TYPE_I8, PrimitiveValue{int64_t{-5}}},
    CastCase{PrimitiveValue{int8_t{-5}}, ELEMENT_TYPE_R4, PrimitiveValue{float{-5.0F}}},
    CastCase{PrimitiveValue{int8_t{-5}}, ELEMENT_TYPE_R8, PrimitiveValue{double{-5.0}}},

    // byte
    CastCase{PrimitiveValue{uint8_t{250}}, ELEMENT_TYPE_U1, PrimitiveValue{uint8_t{250}}},
    CastCase{PrimitiveValue{uint8_t{250}}, ELEMENT_TYPE_I2, PrimitiveValue{int16_t{250}}},
    CastCase{PrimitiveValue{uint8_t{250}}, ELEMENT_TYPE_U2, PrimitiveValue{uint16_t{250}}},
    CastCase{PrimitiveValue{uint8_t{250}}, ELEMENT_TYPE_I4, PrimitiveValue{int32_t{250}}},
    CastCase{PrimitiveValue{uint8_t{250}}, ELEMENT_TYPE_U4, PrimitiveValue{uint32_t{250U}}},
    CastCase{PrimitiveValue{uint8_t{250}}, ELEMENT_TYPE_I8, PrimitiveValue{int64_t{250}}},
    CastCase{PrimitiveValue{uint8_t{250}}, ELEMENT_TYPE_U8, PrimitiveValue{uint64_t{250ULL}}},
    CastCase{PrimitiveValue{uint8_t{250}}, ELEMENT_TYPE_R4, PrimitiveValue{float{250.0F}}},
    CastCase{PrimitiveValue{uint8_t{250}}, ELEMENT_TYPE_R8, PrimitiveValue{double{250.0}}},

    // short
    CastCase{PrimitiveValue{int16_t{-300}}, ELEMENT_TYPE_I2, PrimitiveValue{int16_t{-300}}},
    CastCase{PrimitiveValue{int16_t{-300}}, ELEMENT_TYPE_I4, PrimitiveValue{int32_t{-300}}},
    CastCase{PrimitiveValue{int16_t{-300}}, ELEMENT_TYPE_I8, PrimitiveValue{int64_t{-300}}},
    CastCase{PrimitiveValue{int16_t{-300}}, ELEMENT_TYPE_R4, PrimitiveValue{float{-300.0F}}},
    CastCase{PrimitiveValue{int16_t{-300}}, ELEMENT_TYPE_R8, PrimitiveValue{double{-300.0}}},

    // ushort
    CastCase{PrimitiveValue{uint16_t{65000}}, ELEMENT_TYPE_U2, PrimitiveValue{uint16_t{65000}}},
    CastCase{PrimitiveValue{uint16_t{65000}}, ELEMENT_TYPE_I4, PrimitiveValue{int32_t{65000}}},
    CastCase{PrimitiveValue{uint16_t{65000}}, ELEMENT_TYPE_U4, PrimitiveValue{uint32_t{65000U}}},
    CastCase{PrimitiveValue{uint16_t{65000}}, ELEMENT_TYPE_I8, PrimitiveValue{int64_t{65000}}},
    CastCase{PrimitiveValue{uint16_t{65000}}, ELEMENT_TYPE_U8, PrimitiveValue{uint64_t{65000ULL}}},
    CastCase{PrimitiveValue{uint16_t{65000}}, ELEMENT_TYPE_R4, PrimitiveValue{float{65000.0F}}},
    CastCase{PrimitiveValue{uint16_t{65000}}, ELEMENT_TYPE_R8, PrimitiveValue{double{65000.0}}},

    // int
    CastCase{PrimitiveValue{int32_t{-70000}}, ELEMENT_TYPE_I4, PrimitiveValue{int32_t{-70000}}},
    CastCase{PrimitiveValue{int32_t{-70000}}, ELEMENT_TYPE_I8, PrimitiveValue{int64_t{-70000}}},
    CastCase{PrimitiveValue{int32_t{-70000}}, ELEMENT_TYPE_R4, PrimitiveValue{float{-70000.0F}}},
    CastCase{PrimitiveValue{int32_t{-70000}}, ELEMENT_TYPE_R8, PrimitiveValue{double{-70000.0}}},
    CastCase{PrimitiveValue{std::numeric_limits<int32_t>::max()}, ELEMENT_TYPE_I8,
             PrimitiveValue{int64_t{2147483647LL}}},
    CastCase{PrimitiveValue{std::numeric_limits<int32_t>::max()}, ELEMENT_TYPE_R4,
             PrimitiveValue{static_cast<float>(std::numeric_limits<int32_t>::max())}},
    CastCase{PrimitiveValue{std::numeric_limits<int32_t>::max()}, ELEMENT_TYPE_R8,
             PrimitiveValue{double{2147483647.0}}},

    // uint
    CastCase{PrimitiveValue{uint32_t{4000000000U}}, ELEMENT_TYPE_U4, PrimitiveValue{uint32_t{4000000000U}}},
    CastCase{PrimitiveValue{uint32_t{4000000000U}}, ELEMENT_TYPE_I8, PrimitiveValue{int64_t{4000000000LL}}},
    CastCase{PrimitiveValue{uint32_t{4000000000U}}, ELEMENT_TYPE_U8, PrimitiveValue{uint64_t{4000000000ULL}}},
    CastCase{PrimitiveValue{uint32_t{4000000000U}}, ELEMENT_TYPE_R4, PrimitiveValue{static_cast<float>(4000000000U)}},
    CastCase{PrimitiveValue{uint32_t{4000000000U}}, ELEMENT_TYPE_R8, PrimitiveValue{double{4000000000.0}}},
    CastCase{PrimitiveValue{std::numeric_limits<uint32_t>::max()}, ELEMENT_TYPE_I8,
             PrimitiveValue{int64_t{4294967295LL}}},
    CastCase{PrimitiveValue{std::numeric_limits<uint32_t>::max()}, ELEMENT_TYPE_U8,
             PrimitiveValue{uint64_t{4294967295ULL}}},
    CastCase{PrimitiveValue{std::numeric_limits<uint32_t>::max()}, ELEMENT_TYPE_R4,
             PrimitiveValue{static_cast<float>(std::numeric_limits<uint32_t>::max())}},
    CastCase{PrimitiveValue{std::numeric_limits<uint32_t>::max()}, ELEMENT_TYPE_R8,
             PrimitiveValue{static_cast<double>(std::numeric_limits<uint32_t>::max())}},

    // long
    CastCase{PrimitiveValue{int64_t{-5000000000LL}}, ELEMENT_TYPE_I8, PrimitiveValue{int64_t{-5000000000LL}}},
    CastCase{PrimitiveValue{int64_t{-5000000000LL}}, ELEMENT_TYPE_R4,
             PrimitiveValue{static_cast<float>(int64_t{-5000000000LL})}},
    CastCase{PrimitiveValue{int64_t{-5000000000LL}}, ELEMENT_TYPE_R8, PrimitiveValue{double{-5000000000.0}}},
    CastCase{PrimitiveValue{std::numeric_limits<int64_t>::min()}, ELEMENT_TYPE_R4,
             PrimitiveValue{static_cast<float>(std::numeric_limits<int64_t>::min())}},
    CastCase{PrimitiveValue{std::numeric_limits<int64_t>::max()}, ELEMENT_TYPE_R4,
             PrimitiveValue{static_cast<float>(std::numeric_limits<int64_t>::max())}},
    CastCase{PrimitiveValue{std::numeric_limits<int64_t>::min()}, ELEMENT_TYPE_R8,
             PrimitiveValue{static_cast<double>(std::numeric_limits<int64_t>::min())}},
    CastCase{PrimitiveValue{std::numeric_limits<int64_t>::max()}, ELEMENT_TYPE_R8,
             PrimitiveValue{static_cast<double>(std::numeric_limits<int64_t>::max())}},

    // ulong
    CastCase{PrimitiveValue{uint64_t{18000000000000000000ULL}}, ELEMENT_TYPE_U8,
             PrimitiveValue{uint64_t{18000000000000000000ULL}}},
    CastCase{PrimitiveValue{uint64_t{18000000000000000000ULL}}, ELEMENT_TYPE_R4,
             PrimitiveValue{static_cast<float>(uint64_t{18000000000000000000ULL})}},
    CastCase{PrimitiveValue{uint64_t{18000000000000000000ULL}}, ELEMENT_TYPE_R8,
             PrimitiveValue{static_cast<double>(uint64_t{18000000000000000000ULL})}},
    CastCase{PrimitiveValue{std::numeric_limits<uint64_t>::max()}, ELEMENT_TYPE_U8,
             PrimitiveValue{std::numeric_limits<uint64_t>::max()}},
    CastCase{PrimitiveValue{std::numeric_limits<uint64_t>::max()}, ELEMENT_TYPE_R4,
             PrimitiveValue{static_cast<float>(std::numeric_limits<uint64_t>::max())}},
    CastCase{PrimitiveValue{std::numeric_limits<uint64_t>::max()}, ELEMENT_TYPE_R8,
             PrimitiveValue{static_cast<double>(std::numeric_limits<uint64_t>::max())}},

    // float
    CastCase{PrimitiveValue{float{1.5F}}, ELEMENT_TYPE_R4, PrimitiveValue{float{1.5F}}},
    CastCase{PrimitiveValue{float{1.5F}}, ELEMENT_TYPE_R8, PrimitiveValue{double{1.5}}},

    // double
    CastCase{PrimitiveValue{double{2.25}}, ELEMENT_TYPE_R8, PrimitiveValue{double{2.25}}},
};

// Every implicit numeric conversion of C# converts the source value to the destination value, and the layer reads
// the source value and writes the destination value once per conversion.
TEST_F(PrimitiveTypesCastTest, ImplicitCastAcceptsNumericConversions)
{
    for (const CastCase &testCase : implicitCastCases)
    {
        const std::string description = DescribeCastCase(testCase.sourceValue, testCase.dstType);
        const HRESULT hr = CastImplicit(testCase.sourceValue, testCase.dstType);

        ASSERT_EQ(hr, S_OK) << description;
        EXPECT_EQ(ReadPrimitiveValue(m_dstValue), testCase.expectedValue) << description;
    }

    EXPECT_EQ(m_srcValue.getTypeCalls, implicitCastCases.size());
    EXPECT_EQ(m_srcValue.getValueCalls, implicitCastCases.size());
    EXPECT_EQ(m_dstValue.getTypeCalls, implicitCastCases.size());
    EXPECT_EQ(m_dstValue.setValueCalls, implicitCastCases.size());
}

// Every pair of a primitive source type and a primitive destination type that is not an implicit numeric conversion
// of C# is rejected, and the destination value keeps no bytes. The accepted conversions of implicitCastCases are the
// conversions that C# allows, so the pairs are checked exhaustively.
TEST_F(PrimitiveTypesCastTest, ImplicitCastRejectsNonConvertibleTypes)
{
    constexpr std::array sourceValues{
        PrimitiveValue{true},
        PrimitiveValue{WCHAR{'A'}},
        PrimitiveValue{int8_t{-5}},
        PrimitiveValue{uint8_t{250}},
        PrimitiveValue{int16_t{-300}},
        PrimitiveValue{uint16_t{65000}},
        PrimitiveValue{int32_t{-70000}},
        PrimitiveValue{uint32_t{4000000000U}},
        PrimitiveValue{int64_t{-5000000000LL}},
        PrimitiveValue{uint64_t{18000000000000000000ULL}},
        PrimitiveValue{float{1.5F}},
        PrimitiveValue{double{2.25}},
    };

    constexpr std::array destTypes{
        ELEMENT_TYPE_BOOLEAN, ELEMENT_TYPE_CHAR, ELEMENT_TYPE_I1, ELEMENT_TYPE_U1, ELEMENT_TYPE_I2, ELEMENT_TYPE_U2,
        ELEMENT_TYPE_I4,      ELEMENT_TYPE_U4,   ELEMENT_TYPE_I8, ELEMENT_TYPE_U8, ELEMENT_TYPE_R4, ELEMENT_TYPE_R8,
    };

    const auto isAccepted = [](const PrimitiveValue &sourceValue, CorElementType dstType)
    {
        const CorElementType sourceType = PrimitiveTypes::GetCorElementType(sourceValue);
        return std::any_of(implicitCastCases.cbegin(), implicitCastCases.cend(), [&](const CastCase &testCase) {
            return testCase.dstType == dstType && PrimitiveTypes::GetCorElementType(testCase.sourceValue) == sourceType;
        });
    };

    size_t rejectedCount = 0;
    for (const PrimitiveValue &sourceValue : sourceValues)
    {
        for (const CorElementType dstType : destTypes)
        {
            if (isAccepted(sourceValue, dstType))
            {
                continue;
            }

            const std::string description = DescribeCastCase(sourceValue, dstType);
            const HRESULT hr = CastImplicit(sourceValue, dstType);

            EXPECT_EQ(hr, E_INVALIDARG) << description;
            EXPECT_TRUE(m_dstValue.bytes.empty()) << description;
            ++rejectedCount;
        }
    }

    EXPECT_GT(rejectedCount, 0U);
    EXPECT_EQ(m_dstValue.setValueCalls, 0U);
}

// A source value that is not a primitive value is not converted, so the layer reports an invalid argument without
// reading the value and writes no destination value.
TEST_F(PrimitiveTypesCastTest, ImplicitCastRejectsNonPrimitiveSourceValues)
{
    constexpr std::array elemTypes{
        ELEMENT_TYPE_STRING, ELEMENT_TYPE_CLASS, ELEMENT_TYPE_VALUETYPE, ELEMENT_TYPE_ARRAY,
        ELEMENT_TYPE_OBJECT, ELEMENT_TYPE_I,     ELEMENT_TYPE_U,         ELEMENT_TYPE_MAX,
    };

    for (const CorElementType elemType : elemTypes)
    {
        const std::string description(GetElementTypeName(elemType));
        m_srcValue.elemType = elemType;
        m_srcValue.bytes = GetValueBytes(sampleInt32Value);
        ConfigureDestination(ELEMENT_TYPE_I8);

        const HRESULT hr = PrimitiveTypes::ImplicitCast(m_srcValue.AsValue(), m_dstValue.AsValue());

        EXPECT_EQ(hr, E_INVALIDARG) << description;
        EXPECT_TRUE(m_dstValue.bytes.empty()) << description;
    }

    EXPECT_EQ(m_srcValue.getValueCalls, 0U);
    EXPECT_EQ(m_dstValue.getTypeCalls, elemTypes.size());
    EXPECT_EQ(m_dstValue.setValueCalls, 0U);
}

// A destination value whose element type is not a primitive type is not a destination of an implicit numeric
// conversion, so the layer reports an invalid argument after it reads the source value and writes no value.
TEST_F(PrimitiveTypesCastTest, ImplicitCastRejectsUnsupportedDestinationTypes)
{
    constexpr std::array elemTypes{
        ELEMENT_TYPE_STRING, ELEMENT_TYPE_CLASS, ELEMENT_TYPE_VALUETYPE, ELEMENT_TYPE_ARRAY,
        ELEMENT_TYPE_OBJECT, ELEMENT_TYPE_I,     ELEMENT_TYPE_U,         ELEMENT_TYPE_MAX,
    };

    for (const CorElementType elemType : elemTypes)
    {
        const std::string description(GetElementTypeName(elemType));
        const HRESULT hr = CastImplicit(PrimitiveValue{sampleInt32Value}, elemType);

        EXPECT_EQ(hr, E_INVALIDARG) << description;
        EXPECT_TRUE(m_dstValue.bytes.empty()) << description;
    }

    EXPECT_EQ(m_srcValue.getValueCalls, elemTypes.size());
    EXPECT_EQ(m_dstValue.setValueCalls, 0U);
}

// A failed read of the source or of the destination value, a value without the generic value interface and a failed
// write of the destination value are reported to the caller, and the destination value keeps no bytes.
TEST_F(PrimitiveTypesCastTest, ImplicitCastReportsFailedReads)
{
    SetPrimitiveValue(m_srcValue, PrimitiveValue{sampleInt32Value});
    ConfigureDestination(ELEMENT_TYPE_I8);

    m_dstValue.getTypeResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::ImplicitCast(m_srcValue.AsValue(), m_dstValue.AsValue()), E_FAIL);
    EXPECT_EQ(m_srcValue.getTypeCalls, 0U);

    m_dstValue.getTypeResult = S_OK;
    m_srcValue.getTypeResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::ImplicitCast(m_srcValue.AsValue(), m_dstValue.AsValue()), E_FAIL);
    EXPECT_EQ(m_srcValue.getValueCalls, 0U);

    m_srcValue.getTypeResult = S_OK;
    m_srcValue.supportGenericValue = false;
    EXPECT_EQ(PrimitiveTypes::ImplicitCast(m_srcValue.AsValue(), m_dstValue.AsValue()), E_NOINTERFACE);
    EXPECT_EQ(m_srcValue.getValueCalls, 0U);

    m_srcValue.supportGenericValue = true;
    m_srcValue.getValueResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::ImplicitCast(m_srcValue.AsValue(), m_dstValue.AsValue()), E_FAIL);
    EXPECT_EQ(m_dstValue.setValueCalls, 0U);

    m_srcValue.getValueResult = S_OK;
    m_dstValue.supportGenericValue = false;
    EXPECT_EQ(PrimitiveTypes::ImplicitCast(m_srcValue.AsValue(), m_dstValue.AsValue()), E_NOINTERFACE);
    EXPECT_EQ(m_srcValue.getValueCalls, 2U);

    m_dstValue.supportGenericValue = true;
    m_dstValue.setValueResult = E_FAIL;
    EXPECT_EQ(PrimitiveTypes::ImplicitCast(m_srcValue.AsValue(), m_dstValue.AsValue()), E_FAIL);
    EXPECT_EQ(m_dstValue.setValueCalls, 1U);
    EXPECT_TRUE(m_dstValue.bytes.empty());
}

// The implicit conversion of a float value to a double value keeps the special values of IEEE 754, which the test
// compares with the floating point predicates, since a NaN is not equal to itself.
TEST_F(PrimitiveTypesCastTest, ImplicitCastKeepsFloatingPointSpecialValues)
{
    ASSERT_EQ(CastImplicit(PrimitiveValue{std::numeric_limits<float>::quiet_NaN()}, ELEMENT_TYPE_R8), S_OK);
    const PrimitiveValue floatNaNValue = ReadPrimitiveValue(m_dstValue);
    const double *pFloatNaN = std::get_if<double>(&floatNaNValue);
    ASSERT_NE(pFloatNaN, nullptr);
    EXPECT_TRUE(std::isnan(*pFloatNaN));

    ASSERT_EQ(CastImplicit(PrimitiveValue{std::numeric_limits<float>::infinity()}, ELEMENT_TYPE_R8), S_OK);
    const PrimitiveValue infinityValue = ReadPrimitiveValue(m_dstValue);
    const double *pInfinity = std::get_if<double>(&infinityValue);
    ASSERT_NE(pInfinity, nullptr);
    EXPECT_TRUE(std::isinf(*pInfinity));
    EXPECT_GT(*pInfinity, 0.0);

    ASSERT_EQ(CastImplicit(PrimitiveValue{-std::numeric_limits<float>::infinity()}, ELEMENT_TYPE_R8), S_OK);
    const PrimitiveValue negativeInfinityValue = ReadPrimitiveValue(m_dstValue);
    const double *pNegativeInfinity = std::get_if<double>(&negativeInfinityValue);
    ASSERT_NE(pNegativeInfinity, nullptr);
    EXPECT_TRUE(std::isinf(*pNegativeInfinity));
    EXPECT_LT(*pNegativeInfinity, 0.0);

    ASSERT_EQ(CastImplicit(PrimitiveValue{std::numeric_limits<double>::quiet_NaN()}, ELEMENT_TYPE_R8), S_OK);
    const PrimitiveValue doubleNaNValue = ReadPrimitiveValue(m_dstValue);
    const double *pDoubleNaN = std::get_if<double>(&doubleNaNValue);
    ASSERT_NE(pDoubleNaN, nullptr);
    EXPECT_TRUE(std::isnan(*pDoubleNaN));

    ASSERT_EQ(CastImplicit(PrimitiveValue{float{-0.0F}}, ELEMENT_TYPE_R8), S_OK);
    const PrimitiveValue negativeZeroValue = ReadPrimitiveValue(m_dstValue);
    const double *pNegativeZero = std::get_if<double>(&negativeZeroValue);
    ASSERT_NE(pNegativeZero, nullptr);
    EXPECT_EQ(*pNegativeZero, 0.0);
    EXPECT_TRUE(std::signbit(*pNegativeZero));
}

} // unnamed namespace
