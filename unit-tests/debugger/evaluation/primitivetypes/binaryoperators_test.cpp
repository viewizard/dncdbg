// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Primitive types binary operators (src/debugger/evaluation/primitivetypes/binaryoperators.cpp): the evaluation of the
// arithmetic, shift, bitwise, logical, equality and comparison operators on the primitive values of the debuggee.
//
// The expression evaluation evaluates the code of the debuggee, so it runs the binary operators of the debuggee on
// the primitive values: the layer reads the operands through the managed debugging API, promotes the operands to the
// type of the operator the way C# does it, evaluates the operator on the promoted values, reports the error of an
// operator that cannot be applied to the operands, and creates the value of the result through the eval object of the
// thread. The primitive values of the debuggee are served by the doubles of binaryoperators_test_util.h, while the
// conversions and the managed type names of the primitive values are the real ones, since the types layer
// (src/debugger/evaluation/primitivetypes/types.cpp) is compiled into the test executable together with the layer
// under test.
//
// The tests cover every operator with the operands that the C# specification promotes to the result type of the
// operator, with the operands that the operator rejects, and with the values on the boundaries of the type ranges, so
// they check the wrap-around arithmetic of the integer operators, the division by zero and the overflow of the
// integer division and remainder, the masking of the shift counts, the sign extension of the right shifts and the
// floating point special values. The tests check the operator name of the error message as well, since every operator
// reports its own name in the error message of the operands that it rejects.

#include "debugger/evaluation/primitivetypes/types.h"
#include "unit-tests/debugger/evaluation/primitivetypes/binaryoperators_test_util.h"
#include "utils/torelease.h"
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <limits>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

namespace
{

namespace Parser = DNCDbg::Parser;
namespace PrimitiveTypes = DNCDbg::PrimitiveTypes;

using DNCDbg::ToRelease;

using BinaryOperatorsTestUtil::FakeEval;
using BinaryOperatorsTestUtil::FakeThread;
using BinaryOperatorsTestUtil::FakeValue;

using PrimitiveTypes::PrimitiveValue;

// A case of an operator that produces a value: the left and the right operands and the value that the evaluation of
// the operator must produce.
struct ValueCase
{
    PrimitiveValue leftValue;
    PrimitiveValue rightValue;
    PrimitiveValue expectedValue;
};

// A case of an operator that reports an error: the operator, the left and the right operands and the text of the
// error message.
struct OperatorErrorCase
{
    Parser::SyntaxKind kind;
    PrimitiveValue leftValue;
    PrimitiveValue rightValue;
    const char *pExpectedOutput;
};

// A primitive type of the tests: a value of the type and the managed type name that the error messages of the
// operators report for the type.
struct PrimitiveTypeCase
{
    PrimitiveValue value;
    const char *pTypeName;
};

// A binary operator of the tests: the operator and the name that the error messages of the operator report.
struct OperatorNameCase
{
    Parser::SyntaxKind kind;
    const char *pOpName;
};

// A binary operator of the tests together with the operands and the value that the evaluation must produce.
struct OperatorValueCase
{
    Parser::SyntaxKind kind;
    PrimitiveValue leftValue;
    PrimitiveValue rightValue;
    PrimitiveValue expectedValue;
};

// The arithmetic operators of the tests.
constexpr std::array arithmeticOperatorCases{
    OperatorNameCase{Parser::SyntaxKind::AddExpression, "+"},
    OperatorNameCase{Parser::SyntaxKind::SubtractExpression, "-"},
    OperatorNameCase{Parser::SyntaxKind::MultiplyExpression, "*"},
    OperatorNameCase{Parser::SyntaxKind::DivideExpression, "/"},
    OperatorNameCase{Parser::SyntaxKind::ModuloExpression, "%"},
};

// The shift operators of the tests.
constexpr std::array shiftOperatorCases{
    OperatorNameCase{Parser::SyntaxKind::LeftShiftExpression, "<<"},
    OperatorNameCase{Parser::SyntaxKind::RightShiftExpression, ">>"},
    OperatorNameCase{Parser::SyntaxKind::UnsignedRightShiftExpression, ">>>"},
};

// The bitwise operators of the tests.
constexpr std::array bitwiseOperatorCases{
    OperatorNameCase{Parser::SyntaxKind::BitwiseAndExpression, "&"},
    OperatorNameCase{Parser::SyntaxKind::BitwiseOrExpression, "|"},
    OperatorNameCase{Parser::SyntaxKind::ExclusiveOrExpression, "^"},
};

// The logical operators of the tests.
constexpr std::array logicalOperatorCases{
    OperatorNameCase{Parser::SyntaxKind::LogicalAndExpression, "&&"},
    OperatorNameCase{Parser::SyntaxKind::LogicalOrExpression, "||"},
};

// The equality operators of the tests.
constexpr std::array equalityOperatorCases{
    OperatorNameCase{Parser::SyntaxKind::EqualsExpression, "=="},
    OperatorNameCase{Parser::SyntaxKind::NotEqualsExpression, "!="},
};

// The comparison operators of the tests.
constexpr std::array comparisonOperatorCases{
    OperatorNameCase{Parser::SyntaxKind::LessThanExpression, "<"},
    OperatorNameCase{Parser::SyntaxKind::GreaterThanExpression, ">"},
    OperatorNameCase{Parser::SyntaxKind::LessThanOrEqualExpression, "<="},
    OperatorNameCase{Parser::SyntaxKind::GreaterThanOrEqualExpression, ">="},
};

// The primitive types of the debuggee except the bool type, in the order of the alternatives of PrimitiveValue. The
// values of the types are neither zero nor one, so a test tells an operand of the table from the value that an
// operator produces.
constexpr std::array nonBoolTypeCases{
    PrimitiveTypeCase{PrimitiveValue{uint8_t{2}}, "byte"},
    PrimitiveTypeCase{PrimitiveValue{int8_t{-2}}, "sbyte"},
    PrimitiveTypeCase{PrimitiveValue{uint16_t{2}}, "ushort"},
    PrimitiveTypeCase{PrimitiveValue{int16_t{-2}}, "short"},
    PrimitiveTypeCase{PrimitiveValue{uint32_t{2U}}, "uint"},
    PrimitiveTypeCase{PrimitiveValue{int32_t{-2}}, "int"},
    PrimitiveTypeCase{PrimitiveValue{uint64_t{2ULL}}, "ulong"},
    PrimitiveTypeCase{PrimitiveValue{int64_t{-2}}, "long"},
    PrimitiveTypeCase{PrimitiveValue{float{2.5F}}, "float"},
    PrimitiveTypeCase{PrimitiveValue{double{2.5}}, "double"},
    PrimitiveTypeCase{PrimitiveValue{WCHAR{'A'}}, "char"},
};

// The signed integer types that the operators reject together with the unsigned long type of the debuggee, since C#
// has no implicit conversion between the signed types and the unsigned long type. The table follows the ascending order
// of the signed integer types.
constexpr std::array signedTypeCases{
    PrimitiveTypeCase{PrimitiveValue{int8_t{-2}}, "sbyte"},
    PrimitiveTypeCase{PrimitiveValue{int16_t{-2}}, "short"},
    PrimitiveTypeCase{PrimitiveValue{int32_t{-2}}, "int"},
    PrimitiveTypeCase{PrimitiveValue{int64_t{-2}}, "long"},
};

// The int operands of the tests that check the requests and the failures of the layer. The values are neither zero
// nor one, so the tests tell an operand from the count of the requests.
constexpr int32_t firstInt32Operand = 7;
constexpr int32_t secondInt32Operand = 3;

// The factors that push the largest value of the floating point type out of its range in the overflow tests.
constexpr float floatOverflowFactor = 2.0F;
constexpr double doubleOverflowFactor = 2.0;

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
// value as the operand of an operator.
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

// Returns the description of the operands of a case for the failure messages of the tests: the managed type names and
// the text of the values, for example "int 7 and int 3".
[[nodiscard]] std::string DescribeOperands(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue)
{
    return std::string(PrimitiveTypes::GetManagedTypeName(leftValue)) +
           " " +
           PrimitiveTypes::ToString(leftValue) +
           " and " +
           std::string(PrimitiveTypes::GetManagedTypeName(rightValue)) +
           " " +
           PrimitiveTypes::ToString(rightValue);
}

// The result of a binary operator evaluation of the tests: the result of the call, the primitive value that the call
// produced and the text of the error message.
struct BinaryResult
{
    HRESULT hr{E_FAIL};
    PrimitiveValue value;
    std::string output;
};

// The fixture of the primitive types binary operator tests. The fixture wires the thread and the eval object of the
// debuggee, so the layer creates the value of the result of an operator through them, and keeps the values of the
// operands and of the result.
class PrimitiveTypesBinaryOperatorsTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        m_thread.pEval = &m_eval;
        m_eval.pCreatedValue = &m_resultValue;
    }

    // Evaluates the operator on the operands as the test configured them and reports the result of the call. The
    // result value of the fixture starts without an element type and without content, and the layer fills it through
    // the managed debugging API of the fixture.
    [[nodiscard]] BinaryResult EvaluateConfiguredOperands(Parser::SyntaxKind kind)
    {
        m_resultValue.elemType = ELEMENT_TYPE_MAX;
        m_resultValue.bytes.clear();

        BinaryResult result;
        ToRelease<ICorDebugValue> trResultValue;
        result.hr = PrimitiveTypes::CalculateBinary(kind, &m_thread, m_leftValue.AsValue(), m_rightValue.AsValue(),
                                                    &trResultValue, result.output);
        if (result.hr == S_OK)
        {
            // The layer reports the value that the eval object created, so the test reads the result from the value
            // of the fixture.
            EXPECT_EQ(trResultValue.GetPtr(), m_resultValue.AsValue());
            result.value = ReadPrimitiveValue(m_resultValue);
        }

        return result;
    }

    // Sets the values of the operands from the primitive values and evaluates the operator on them.
    [[nodiscard]] BinaryResult Evaluate(Parser::SyntaxKind kind, const PrimitiveValue &leftValue,
                                        const PrimitiveValue &rightValue)
    {
        SetPrimitiveValue(m_leftValue, leftValue);
        SetPrimitiveValue(m_rightValue, rightValue);
        return EvaluateConfiguredOperands(kind);
    }

    // Checks that the operator produces the expected value of the expected type without an error message for every
    // case of the table.
    template <size_t count>
    void ExpectOperatorValues(Parser::SyntaxKind kind, const std::array<ValueCase, count> &cases)
    {
        for (const ValueCase &testCase : cases)
        {
            const std::string description = DescribeOperands(testCase.leftValue, testCase.rightValue);
            const BinaryResult result = Evaluate(kind, testCase.leftValue, testCase.rightValue);

            ASSERT_EQ(result.hr, S_OK) << description;
            EXPECT_EQ(result.value, testCase.expectedValue) << description;
            EXPECT_TRUE(result.output.empty()) << description;
        }
    }

    // Checks that the operator produces the expected value of the expected type without an error message for every
    // case of the table, where every case names the operator itself.
    template <size_t count>
    void ExpectOperatorValues(const std::array<OperatorValueCase, count> &cases)
    {
        for (const OperatorValueCase &testCase : cases)
        {
            const std::string description = DescribeOperands(testCase.leftValue, testCase.rightValue);
            const BinaryResult result = Evaluate(testCase.kind, testCase.leftValue, testCase.rightValue);

            ASSERT_EQ(result.hr, S_OK) << description;
            EXPECT_EQ(result.value, testCase.expectedValue) << description;
            EXPECT_TRUE(result.output.empty()) << description;
        }
    }

    // Checks that the operator reports an invalid argument and the expected error message for every case of the table.
    template <size_t count>
    void ExpectOperatorErrors(const std::array<OperatorErrorCase, count> &cases)
    {
        for (const OperatorErrorCase &testCase : cases)
        {
            const std::string description = DescribeOperands(testCase.leftValue, testCase.rightValue);
            const BinaryResult result = Evaluate(testCase.kind, testCase.leftValue, testCase.rightValue);

            EXPECT_EQ(result.hr, E_INVALIDARG) << description;
            EXPECT_EQ(result.output, testCase.pExpectedOutput) << description;
        }
    }

    // Checks that the operator reports an invalid argument and the expected error message.
    void ExpectOperatorError(Parser::SyntaxKind kind, const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                             const std::string &expectedOutput)
    {
        const std::string description = DescribeOperands(leftValue, rightValue);
        const BinaryResult result = Evaluate(kind, leftValue, rightValue);

        EXPECT_EQ(result.hr, E_INVALIDARG) << description;
        EXPECT_EQ(result.output, expectedOutput) << description;
    }

    // Checks that the operator produces the floating point value of the type that the predicate of the caller
    // accepts, since a NaN value is not equal to itself and a test compares it by the predicate.
    template <typename T, typename Predicate>
    void ExpectFloatingPointValue(Parser::SyntaxKind kind, const PrimitiveValue &leftValue,
                                  const PrimitiveValue &rightValue, Predicate predicate, const std::string &description)
    {
        const BinaryResult result = Evaluate(kind, leftValue, rightValue);
        ASSERT_EQ(result.hr, S_OK) << description;
        EXPECT_TRUE(result.output.empty()) << description;

        const T *pValue = std::get_if<T>(&result.value);
        ASSERT_NE(pValue, nullptr) << description;
        EXPECT_TRUE(predicate(*pValue)) << description;
    }

  public:

    // The thread and the eval object of the debuggee, and the values of the operands and of the result.
    FakeThread m_thread;
    FakeEval m_eval;
    FakeValue m_leftValue;
    FakeValue m_rightValue;
    FakeValue m_resultValue;
};

// -----------------------------------------------------------------------------
// Operators and operands
// -----------------------------------------------------------------------------

// Every binary operator of the expression parser is evaluated by its own operator evaluation, so the table covers
// every operator that the layer evaluates once.
TEST_F(PrimitiveTypesBinaryOperatorsTest, EveryOperatorIsDispatchedToItsEvaluation)
{
    constexpr std::array dispatchedCases{
        OperatorValueCase{Parser::SyntaxKind::AddExpression, PrimitiveValue{int32_t{7}}, PrimitiveValue{int32_t{3}},
                          PrimitiveValue{int32_t{10}}},
        OperatorValueCase{Parser::SyntaxKind::SubtractExpression, PrimitiveValue{int32_t{7}},
                          PrimitiveValue{int32_t{3}}, PrimitiveValue{int32_t{4}}},
        OperatorValueCase{Parser::SyntaxKind::MultiplyExpression, PrimitiveValue{int32_t{7}},
                          PrimitiveValue{int32_t{3}}, PrimitiveValue{int32_t{21}}},
        OperatorValueCase{Parser::SyntaxKind::DivideExpression, PrimitiveValue{int32_t{7}}, PrimitiveValue{int32_t{3}},
                          PrimitiveValue{int32_t{2}}},
        OperatorValueCase{Parser::SyntaxKind::ModuloExpression, PrimitiveValue{int32_t{7}}, PrimitiveValue{int32_t{3}},
                          PrimitiveValue{int32_t{1}}},
        OperatorValueCase{Parser::SyntaxKind::LeftShiftExpression, PrimitiveValue{int32_t{3}},
                          PrimitiveValue{int32_t{2}}, PrimitiveValue{int32_t{12}}},
        OperatorValueCase{Parser::SyntaxKind::RightShiftExpression, PrimitiveValue{int32_t{-8}},
                          PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{-4}}},
        OperatorValueCase{Parser::SyntaxKind::UnsignedRightShiftExpression, PrimitiveValue{int32_t{-8}},
                          PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{2147483644}}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseAndExpression, PrimitiveValue{int32_t{7}},
                          PrimitiveValue{int32_t{3}}, PrimitiveValue{int32_t{3}}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseOrExpression, PrimitiveValue{int32_t{4}},
                          PrimitiveValue{int32_t{3}}, PrimitiveValue{int32_t{7}}},
        OperatorValueCase{Parser::SyntaxKind::ExclusiveOrExpression, PrimitiveValue{int32_t{7}},
                          PrimitiveValue{int32_t{3}}, PrimitiveValue{int32_t{4}}},
        OperatorValueCase{Parser::SyntaxKind::LogicalAndExpression, PrimitiveValue{true}, PrimitiveValue{true},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::LogicalOrExpression, PrimitiveValue{false}, PrimitiveValue{true},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{int32_t{3}}, PrimitiveValue{int32_t{3}},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::NotEqualsExpression, PrimitiveValue{int32_t{7}},
                          PrimitiveValue{int32_t{3}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::LessThanExpression, PrimitiveValue{int32_t{3}},
                          PrimitiveValue{int32_t{7}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::GreaterThanExpression, PrimitiveValue{int32_t{7}},
                          PrimitiveValue{int32_t{3}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::LessThanOrEqualExpression, PrimitiveValue{int32_t{3}},
                          PrimitiveValue{int32_t{3}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::GreaterThanOrEqualExpression, PrimitiveValue{int32_t{3}},
                          PrimitiveValue{int32_t{7}}, PrimitiveValue{false}},
    };

    ExpectOperatorValues(dispatchedCases);

    // Every evaluated operator reads the values of both operands and writes the value of the result once.
    EXPECT_EQ(m_leftValue.getValueCalls, dispatchedCases.size());
    EXPECT_EQ(m_rightValue.getValueCalls, dispatchedCases.size());
    EXPECT_EQ(m_thread.createEvalCalls, dispatchedCases.size());
    EXPECT_EQ(m_eval.createValueRequests.size(), dispatchedCases.size());
    EXPECT_EQ(m_resultValue.setValueCalls, dispatchedCases.size());
}

// A syntax kind that is not a binary operator is reported as an unknown operator, and the layer creates no value.
TEST_F(PrimitiveTypesBinaryOperatorsTest, UnknownOperatorIsRejected)
{
    const BinaryResult result = Evaluate(Parser::SyntaxKind::UnaryPlusExpression, PrimitiveValue{firstInt32Operand},
                                         PrimitiveValue{secondInt32Operand});

    EXPECT_EQ(result.hr, E_INVALIDARG);
    EXPECT_EQ(result.output, "Unknown binary operator.");
    EXPECT_EQ(m_thread.createEvalCalls, 0U);
}

// A value that is not a primitive value is not an operand of a binary operator, so the layer reports an invalid
// argument before it reads the value. The left operand is read first, so a right operand that is not a primitive
// value is reported only when the left operand is a primitive value.
TEST_F(PrimitiveTypesBinaryOperatorsTest, NonPrimitiveOperandIsRejected)
{
    SetPrimitiveValue(m_leftValue, PrimitiveValue{firstInt32Operand});
    SetPrimitiveValue(m_rightValue, PrimitiveValue{secondInt32Operand});
    m_leftValue.elemType = ELEMENT_TYPE_CLASS;

    BinaryResult result = EvaluateConfiguredOperands(Parser::SyntaxKind::AddExpression);
    EXPECT_EQ(result.hr, E_INVALIDARG);
    EXPECT_TRUE(result.output.empty());
    EXPECT_EQ(m_leftValue.getValueCalls, 0U);
    EXPECT_EQ(m_rightValue.getTypeCalls, 0U);
    EXPECT_EQ(m_thread.createEvalCalls, 0U);

    SetPrimitiveValue(m_leftValue, PrimitiveValue{firstInt32Operand});
    m_rightValue.elemType = ELEMENT_TYPE_STRING;

    result = EvaluateConfiguredOperands(Parser::SyntaxKind::AddExpression);
    EXPECT_EQ(result.hr, E_INVALIDARG);
    EXPECT_TRUE(result.output.empty());
    EXPECT_EQ(m_thread.createEvalCalls, 0U);
}

// A failed read of the element type of an operand is reported to the caller, for the left and for the right operand,
// and no value is created.
TEST_F(PrimitiveTypesBinaryOperatorsTest, FailedOperandTypeReadIsReported)
{
    SetPrimitiveValue(m_leftValue, PrimitiveValue{firstInt32Operand});
    SetPrimitiveValue(m_rightValue, PrimitiveValue{secondInt32Operand});
    m_leftValue.getTypeResult = E_FAIL;

    BinaryResult result = EvaluateConfiguredOperands(Parser::SyntaxKind::AddExpression);
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_TRUE(result.output.empty());
    EXPECT_EQ(m_rightValue.getTypeCalls, 0U);

    m_leftValue.getTypeResult = S_OK;
    m_rightValue.getTypeResult = E_FAIL;

    result = EvaluateConfiguredOperands(Parser::SyntaxKind::AddExpression);
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_TRUE(result.output.empty());
    EXPECT_EQ(m_thread.createEvalCalls, 0U);
}

// A failed read of the value of an operand is reported to the caller, for the left and for the right operand, and no
// value is created.
TEST_F(PrimitiveTypesBinaryOperatorsTest, FailedOperandValueReadIsReported)
{
    SetPrimitiveValue(m_leftValue, PrimitiveValue{firstInt32Operand});
    SetPrimitiveValue(m_rightValue, PrimitiveValue{secondInt32Operand});
    m_leftValue.getValueResult = E_FAIL;

    BinaryResult result = EvaluateConfiguredOperands(Parser::SyntaxKind::AddExpression);
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_TRUE(result.output.empty());
    EXPECT_EQ(m_rightValue.getTypeCalls, 0U);

    m_leftValue.getValueResult = S_OK;
    m_rightValue.getValueResult = E_FAIL;

    result = EvaluateConfiguredOperands(Parser::SyntaxKind::AddExpression);
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_TRUE(result.output.empty());
    EXPECT_EQ(m_thread.createEvalCalls, 0U);
}

// A failed creation of the eval object, a failed creation of the value of the result and a failed write of the result
// are reported to the caller, after the operator is evaluated.
TEST_F(PrimitiveTypesBinaryOperatorsTest, FailedResultValueCreationIsReported)
{
    m_thread.createEvalResult = E_FAIL;

    BinaryResult result = Evaluate(Parser::SyntaxKind::AddExpression, PrimitiveValue{firstInt32Operand},
                                   PrimitiveValue{secondInt32Operand});
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_TRUE(result.output.empty());

    m_thread.createEvalResult = S_OK;
    m_eval.createValueResult = E_FAIL;

    result = Evaluate(Parser::SyntaxKind::AddExpression, PrimitiveValue{firstInt32Operand},
                      PrimitiveValue{secondInt32Operand});
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_TRUE(result.output.empty());
    EXPECT_EQ(m_eval.createValueRequests.size(), 1U);

    m_eval.createValueResult = S_OK;
    m_resultValue.setValueResult = E_FAIL;

    result = Evaluate(Parser::SyntaxKind::AddExpression, PrimitiveValue{firstInt32Operand},
                      PrimitiveValue{secondInt32Operand});
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_TRUE(result.output.empty());
    EXPECT_EQ(m_resultValue.setValueCalls, 1U);
}

// The value of the result is created with the element type of the result and without a class, since the result of a
// binary operator is always a primitive value.
TEST_F(PrimitiveTypesBinaryOperatorsTest, ResultValueIsCreatedWithElementTypeOfResult)
{
    const BinaryResult result =
        Evaluate(Parser::SyntaxKind::AddExpression, PrimitiveValue{int32_t{1}}, PrimitiveValue{double{0.5}});

    ASSERT_EQ(result.hr, S_OK);
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_R8);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pElementClass, nullptr);
    EXPECT_EQ(m_thread.createEvalCalls, 1U);
    EXPECT_EQ(m_resultValue.setValueCalls, 1U);
}

// -----------------------------------------------------------------------------
// Arithmetic operators
// -----------------------------------------------------------------------------

// The addition promotes the operands to the result type of the C# addition: the small integer types promote to int,
// the unsigned int type promotes to long when it meets a signed type, and a floating point operand promotes the
// operands to float or to double.
TEST_F(PrimitiveTypesBinaryOperatorsTest, AdditionPromotesOperands)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{int8_t{-5}}, PrimitiveValue{uint8_t{10}}, PrimitiveValue{int32_t{5}}},
        ValueCase{PrimitiveValue{uint8_t{200}}, PrimitiveValue{uint8_t{100}}, PrimitiveValue{int32_t{300}}},
        ValueCase{PrimitiveValue{int16_t{-1000}}, PrimitiveValue{uint16_t{500}}, PrimitiveValue{int32_t{-500}}},
        ValueCase{PrimitiveValue{WCHAR{'A'}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{66}}},
        ValueCase{PrimitiveValue{uint16_t{40000}}, PrimitiveValue{uint16_t{40000}}, PrimitiveValue{int32_t{80000}}},
        ValueCase{PrimitiveValue{uint32_t{4000000000U}}, PrimitiveValue{uint32_t{1U}},
                  PrimitiveValue{uint32_t{4000000001U}}},
        ValueCase{PrimitiveValue{uint32_t{1U}}, PrimitiveValue{int32_t{-2}}, PrimitiveValue{int64_t{-1}}},
        ValueCase{PrimitiveValue{int32_t{-2}}, PrimitiveValue{uint32_t{1U}}, PrimitiveValue{int64_t{-1}}},
        ValueCase{PrimitiveValue{uint32_t{1U}}, PrimitiveValue{int8_t{-2}}, PrimitiveValue{int64_t{-1}}},
        ValueCase{PrimitiveValue{int16_t{-2}}, PrimitiveValue{uint32_t{1U}}, PrimitiveValue{int64_t{-1}}},
        ValueCase{PrimitiveValue{int64_t{1}}, PrimitiveValue{int32_t{2}}, PrimitiveValue{int64_t{3}}},
        ValueCase{PrimitiveValue{uint64_t{1ULL}}, PrimitiveValue{uint32_t{2U}}, PrimitiveValue{uint64_t{3ULL}}},
        ValueCase{PrimitiveValue{uint8_t{2}}, PrimitiveValue{uint64_t{1ULL}}, PrimitiveValue{uint64_t{3ULL}}},
        ValueCase{PrimitiveValue{float{1.5F}}, PrimitiveValue{int32_t{2}}, PrimitiveValue{float{3.5F}}},
        ValueCase{PrimitiveValue{float{1.5F}}, PrimitiveValue{double{0.25}}, PrimitiveValue{double{1.75}}},
        ValueCase{PrimitiveValue{double{0.5}}, PrimitiveValue{uint64_t{1ULL}}, PrimitiveValue{double{1.5}}},
        ValueCase{PrimitiveValue{uint32_t{2U}}, PrimitiveValue{float{0.5F}}, PrimitiveValue{float{2.5F}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::AddExpression, cases);
}

// The integer addition wraps around on overflow, the same way as the unchecked addition of C#, while the small
// integer types do not overflow, since they promote to int.
TEST_F(PrimitiveTypesBinaryOperatorsTest, AdditionWrapsOnOverflow)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{int8_t{127}}, PrimitiveValue{int8_t{1}}, PrimitiveValue{int32_t{128}}},
        ValueCase{PrimitiveValue{uint8_t{255}}, PrimitiveValue{uint8_t{255}}, PrimitiveValue{int32_t{510}}},
        ValueCase{PrimitiveValue{std::numeric_limits<int32_t>::max()}, PrimitiveValue{int32_t{1}},
                  PrimitiveValue{std::numeric_limits<int32_t>::min()}},
        ValueCase{PrimitiveValue{std::numeric_limits<int32_t>::min()}, PrimitiveValue{int32_t{-1}},
                  PrimitiveValue{std::numeric_limits<int32_t>::max()}},
        ValueCase{PrimitiveValue{std::numeric_limits<uint32_t>::max()}, PrimitiveValue{uint32_t{1U}},
                  PrimitiveValue{uint32_t{0U}}},
        ValueCase{PrimitiveValue{std::numeric_limits<int64_t>::max()}, PrimitiveValue{int64_t{1}},
                  PrimitiveValue{std::numeric_limits<int64_t>::min()}},
        ValueCase{PrimitiveValue{std::numeric_limits<int64_t>::max()},
                  PrimitiveValue{std::numeric_limits<int64_t>::max()}, PrimitiveValue{int64_t{-2}}},
        ValueCase{PrimitiveValue{std::numeric_limits<uint64_t>::max()}, PrimitiveValue{uint64_t{1ULL}},
                  PrimitiveValue{uint64_t{0ULL}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::AddExpression, cases);
}

// Every arithmetic operator rejects a bool operand, whatever the other operand is, and reports its own name and the
// types of both operands in the error message.
TEST_F(PrimitiveTypesBinaryOperatorsTest, ArithmeticOperatorsRejectBoolOperands)
{
    for (const OperatorNameCase &testCase : arithmeticOperatorCases)
    {
        const std::string opName = testCase.pOpName;

        ExpectOperatorError(testCase.kind, PrimitiveValue{true}, PrimitiveValue{true},
                            "error: Operator '" + opName + "' cannot be applied to operands of type 'bool' and 'bool'");

        for (const PrimitiveTypeCase &typeCase : nonBoolTypeCases)
        {
            ExpectOperatorError(testCase.kind, PrimitiveValue{true}, typeCase.value,
                                "error: Operator '" +
                                    opName +
                                    "' cannot be applied to operands of type 'bool' and '" +
                                    typeCase.pTypeName +
                                    "'");
            ExpectOperatorError(testCase.kind, typeCase.value, PrimitiveValue{true},
                                "error: Operator '" +
                                    opName +
                                    "' cannot be applied to operands of type '" +
                                    typeCase.pTypeName +
                                    "' and 'bool'");
        }
    }
}

// Every arithmetic operator rejects the unsigned long type together with a signed integer type in both operand orders,
// since C# has no implicit conversion between the signed types and the unsigned long type.
TEST_F(PrimitiveTypesBinaryOperatorsTest, ArithmeticOperatorsRejectUnsignedLongWithSignedOperand)
{
    for (const OperatorNameCase &testCase : arithmeticOperatorCases)
    {
        const std::string opName = testCase.pOpName;

        for (const PrimitiveTypeCase &signedCase : signedTypeCases)
        {
            ExpectOperatorError(testCase.kind, PrimitiveValue{uint64_t{1ULL}}, signedCase.value,
                                "error: Operator '" +
                                    opName +
                                    "' cannot be applied to operands of type 'ulong' and '" +
                                    signedCase.pTypeName +
                                    "'");
            ExpectOperatorError(testCase.kind, signedCase.value, PrimitiveValue{uint64_t{1ULL}},
                                "error: Operator '" +
                                    opName +
                                    "' cannot be applied to operands of type '" +
                                    signedCase.pTypeName +
                                    "' and 'ulong'");
        }
    }
}

// The subtraction promotes the operands like the addition does and wraps around on overflow.
TEST_F(PrimitiveTypesBinaryOperatorsTest, SubtractionPromotesAndWrapsOperands)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{uint8_t{0}}, PrimitiveValue{uint8_t{1}}, PrimitiveValue{int32_t{-1}}},
        ValueCase{PrimitiveValue{WCHAR{'B'}}, PrimitiveValue{WCHAR{'A'}}, PrimitiveValue{int32_t{1}}},
        ValueCase{PrimitiveValue{std::numeric_limits<int32_t>::max()}, PrimitiveValue{int32_t{-1}},
                  PrimitiveValue{std::numeric_limits<int32_t>::min()}},
        ValueCase{PrimitiveValue{std::numeric_limits<int32_t>::min()}, PrimitiveValue{int32_t{1}},
                  PrimitiveValue{std::numeric_limits<int32_t>::max()}},
        ValueCase{PrimitiveValue{uint32_t{0U}}, PrimitiveValue{uint32_t{1U}},
                  PrimitiveValue{std::numeric_limits<uint32_t>::max()}},
        ValueCase{PrimitiveValue{std::numeric_limits<int64_t>::min()}, PrimitiveValue{int64_t{1}},
                  PrimitiveValue{std::numeric_limits<int64_t>::max()}},
        ValueCase{PrimitiveValue{uint64_t{0ULL}}, PrimitiveValue{uint64_t{1ULL}},
                  PrimitiveValue{std::numeric_limits<uint64_t>::max()}},
        ValueCase{PrimitiveValue{uint32_t{0U}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{int64_t{-1}}},
        ValueCase{PrimitiveValue{int64_t{1}}, PrimitiveValue{uint32_t{2U}}, PrimitiveValue{int64_t{-1}}},
        ValueCase{PrimitiveValue{float{1.5F}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{float{0.5F}}},
        ValueCase{PrimitiveValue{int32_t{1}}, PrimitiveValue{double{0.25}}, PrimitiveValue{double{0.75}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::SubtractExpression, cases);
}

// The multiplication promotes the operands like the addition does and wraps around on overflow.
TEST_F(PrimitiveTypesBinaryOperatorsTest, MultiplicationPromotesAndWrapsOperands)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{int8_t{-128}}, PrimitiveValue{int8_t{-1}}, PrimitiveValue{int32_t{128}}},
        ValueCase{PrimitiveValue{uint8_t{200}}, PrimitiveValue{uint8_t{200}}, PrimitiveValue{int32_t{40000}}},
        ValueCase{PrimitiveValue{int32_t{65536}}, PrimitiveValue{int32_t{65536}}, PrimitiveValue{int32_t{0}}},
        ValueCase{PrimitiveValue{std::numeric_limits<int32_t>::min()}, PrimitiveValue{int32_t{-1}},
                  PrimitiveValue{std::numeric_limits<int32_t>::min()}},
        ValueCase{PrimitiveValue{std::numeric_limits<uint32_t>::max()}, PrimitiveValue{uint32_t{2U}},
                  PrimitiveValue{std::numeric_limits<uint32_t>::max() - 1U}},
        ValueCase{PrimitiveValue{std::numeric_limits<int64_t>::min()}, PrimitiveValue{int64_t{-1}},
                  PrimitiveValue{std::numeric_limits<int64_t>::min()}},
        ValueCase{PrimitiveValue{std::numeric_limits<uint64_t>::max()}, PrimitiveValue{uint64_t{2ULL}},
                  PrimitiveValue{std::numeric_limits<uint64_t>::max() - uint64_t{1}}},
        ValueCase{PrimitiveValue{uint32_t{3U}}, PrimitiveValue{int32_t{2}}, PrimitiveValue{int64_t{6}}},
        ValueCase{PrimitiveValue{int64_t{-3}}, PrimitiveValue{uint32_t{2U}}, PrimitiveValue{int64_t{-6}}},
        ValueCase{PrimitiveValue{uint64_t{3ULL}}, PrimitiveValue{uint32_t{2U}}, PrimitiveValue{uint64_t{6ULL}}},
        ValueCase{PrimitiveValue{float{3.0F}}, PrimitiveValue{float{0.5F}}, PrimitiveValue{float{1.5F}}},
        ValueCase{PrimitiveValue{int32_t{7}}, PrimitiveValue{double{0.5}}, PrimitiveValue{double{3.5}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::MultiplyExpression, cases);
}

// The integer division promotes the operands like the addition does and truncates the quotient towards zero.
TEST_F(PrimitiveTypesBinaryOperatorsTest, DivisionPromotesOperands)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{int32_t{7}}, PrimitiveValue{int32_t{2}}, PrimitiveValue{int32_t{3}}},
        ValueCase{PrimitiveValue{int32_t{-7}}, PrimitiveValue{int32_t{2}}, PrimitiveValue{int32_t{-3}}},
        ValueCase{PrimitiveValue{int32_t{7}}, PrimitiveValue{int32_t{-2}}, PrimitiveValue{int32_t{-3}}},
        ValueCase{PrimitiveValue{int32_t{-7}}, PrimitiveValue{int32_t{-2}}, PrimitiveValue{int32_t{3}}},
        ValueCase{PrimitiveValue{uint8_t{200}}, PrimitiveValue{uint8_t{3}}, PrimitiveValue{int32_t{66}}},
        ValueCase{PrimitiveValue{int8_t{-128}}, PrimitiveValue{int8_t{-1}}, PrimitiveValue{int32_t{128}}},
        ValueCase{PrimitiveValue{uint32_t{7U}}, PrimitiveValue{uint32_t{2U}}, PrimitiveValue{uint32_t{3U}}},
        ValueCase{PrimitiveValue{uint32_t{7U}}, PrimitiveValue{int32_t{2}}, PrimitiveValue{int64_t{3}}},
        ValueCase{PrimitiveValue{int64_t{7}}, PrimitiveValue{uint32_t{2U}}, PrimitiveValue{int64_t{3}}},
        ValueCase{PrimitiveValue{std::numeric_limits<uint64_t>::max()}, PrimitiveValue{uint64_t{2ULL}},
                  PrimitiveValue{std::numeric_limits<uint64_t>::max() / uint64_t{2}}},
        ValueCase{PrimitiveValue{std::numeric_limits<int64_t>::min()}, PrimitiveValue{int64_t{1}},
                  PrimitiveValue{std::numeric_limits<int64_t>::min()}},
        ValueCase{PrimitiveValue{float{7.0F}}, PrimitiveValue{float{2.0F}}, PrimitiveValue{float{3.5F}}},
        ValueCase{PrimitiveValue{int32_t{1}}, PrimitiveValue{float{2.0F}}, PrimitiveValue{float{0.5F}}},
        ValueCase{PrimitiveValue{int32_t{7}}, PrimitiveValue{double{2.0}}, PrimitiveValue{double{3.5}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::DivideExpression, cases);
}

// The integer division and the integer remainder reject a zero right operand for every integer type, and report the
// same error for every integer type of the result.
TEST_F(PrimitiveTypesBinaryOperatorsTest, IntegerDivisionByZeroIsReported)
{
    constexpr std::array errorCases{
        OperatorErrorCase{Parser::SyntaxKind::DivideExpression, PrimitiveValue{uint8_t{7}}, PrimitiveValue{uint8_t{0}},
                          "error: Attempted to divide by zero."},
        OperatorErrorCase{Parser::SyntaxKind::DivideExpression, PrimitiveValue{int32_t{7}}, PrimitiveValue{int32_t{0}},
                          "error: Attempted to divide by zero."},
        OperatorErrorCase{Parser::SyntaxKind::DivideExpression, PrimitiveValue{uint32_t{7U}},
                          PrimitiveValue{uint32_t{0U}}, "error: Attempted to divide by zero."},
        OperatorErrorCase{Parser::SyntaxKind::DivideExpression, PrimitiveValue{int64_t{7}}, PrimitiveValue{int64_t{0}},
                          "error: Attempted to divide by zero."},
        OperatorErrorCase{Parser::SyntaxKind::DivideExpression, PrimitiveValue{uint64_t{7ULL}},
                          PrimitiveValue{uint64_t{0ULL}}, "error: Attempted to divide by zero."},
        OperatorErrorCase{Parser::SyntaxKind::ModuloExpression, PrimitiveValue{uint8_t{7}}, PrimitiveValue{uint8_t{0}},
                          "error: Attempted to divide by zero."},
        OperatorErrorCase{Parser::SyntaxKind::ModuloExpression, PrimitiveValue{int32_t{7}}, PrimitiveValue{int32_t{0}},
                          "error: Attempted to divide by zero."},
        OperatorErrorCase{Parser::SyntaxKind::ModuloExpression, PrimitiveValue{uint32_t{7U}},
                          PrimitiveValue{uint32_t{0U}}, "error: Attempted to divide by zero."},
        OperatorErrorCase{Parser::SyntaxKind::ModuloExpression, PrimitiveValue{int64_t{7}}, PrimitiveValue{int64_t{0}},
                          "error: Attempted to divide by zero."},
        OperatorErrorCase{Parser::SyntaxKind::ModuloExpression, PrimitiveValue{uint64_t{7ULL}},
                          PrimitiveValue{uint64_t{0ULL}}, "error: Attempted to divide by zero."},
    };

    ExpectOperatorErrors(errorCases);
}

// The division and the remainder of the minimum value of a signed integer type by minus one overflow, the same way as
// the C# operations do, while the remainder of any other value by minus one is zero.
TEST_F(PrimitiveTypesBinaryOperatorsTest, DivisionAndRemainderOfMinimumValueByMinusOneOverflow)
{
    constexpr std::array errorCases{
        OperatorErrorCase{Parser::SyntaxKind::DivideExpression, PrimitiveValue{std::numeric_limits<int32_t>::min()},
                          PrimitiveValue{int32_t{-1}}, "error: Arithmetic operation resulted in an overflow."},
        OperatorErrorCase{Parser::SyntaxKind::DivideExpression, PrimitiveValue{std::numeric_limits<int64_t>::min()},
                          PrimitiveValue{int64_t{-1}}, "error: Arithmetic operation resulted in an overflow."},
        OperatorErrorCase{Parser::SyntaxKind::ModuloExpression, PrimitiveValue{std::numeric_limits<int32_t>::min()},
                          PrimitiveValue{int32_t{-1}}, "error: Arithmetic operation resulted in an overflow."},
        OperatorErrorCase{Parser::SyntaxKind::ModuloExpression, PrimitiveValue{std::numeric_limits<int64_t>::min()},
                          PrimitiveValue{int64_t{-1}}, "error: Arithmetic operation resulted in an overflow."},
    };

    ExpectOperatorErrors(errorCases);

    constexpr std::array moduloCases{
        ValueCase{PrimitiveValue{int32_t{5}}, PrimitiveValue{int32_t{-1}}, PrimitiveValue{int32_t{0}}},
        ValueCase{PrimitiveValue{int8_t{-7}}, PrimitiveValue{int8_t{-1}}, PrimitiveValue{int32_t{0}}},
        ValueCase{PrimitiveValue{int64_t{5}}, PrimitiveValue{int64_t{-1}}, PrimitiveValue{int64_t{0}}},
        ValueCase{PrimitiveValue{uint32_t{4294967295U}}, PrimitiveValue{int32_t{-1}}, PrimitiveValue{int64_t{0}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::ModuloExpression, moduloCases);

    // The minimum value of the 32-bit type promotes to the 64-bit type before the division and the remainder, so the
    // operations do not overflow even with the minus one divisor: the quotient is the minimum value negated in the
    // 64-bit type and the remainder is zero.
    constexpr std::array promotedCases{
        OperatorValueCase{Parser::SyntaxKind::DivideExpression, PrimitiveValue{std::numeric_limits<int32_t>::min()},
                          PrimitiveValue{int64_t{-1}}, PrimitiveValue{int64_t{2147483648}}},
        OperatorValueCase{Parser::SyntaxKind::ModuloExpression, PrimitiveValue{std::numeric_limits<int32_t>::min()},
                          PrimitiveValue{int64_t{-1}}, PrimitiveValue{int64_t{0}}},
    };

    ExpectOperatorValues(promotedCases);
}

// The remainder promotes the operands like the addition does and keeps the sign of the dividend.
TEST_F(PrimitiveTypesBinaryOperatorsTest, ModuloPromotesOperands)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{int32_t{7}}, PrimitiveValue{int32_t{3}}, PrimitiveValue{int32_t{1}}},
        ValueCase{PrimitiveValue{int32_t{-7}}, PrimitiveValue{int32_t{3}}, PrimitiveValue{int32_t{-1}}},
        ValueCase{PrimitiveValue{int32_t{7}}, PrimitiveValue{int32_t{-3}}, PrimitiveValue{int32_t{1}}},
        ValueCase{PrimitiveValue{int32_t{-7}}, PrimitiveValue{int32_t{-3}}, PrimitiveValue{int32_t{-1}}},
        ValueCase{PrimitiveValue{uint8_t{7}}, PrimitiveValue{uint8_t{3}}, PrimitiveValue{int32_t{1}}},
        ValueCase{PrimitiveValue{uint32_t{7U}}, PrimitiveValue{uint32_t{3U}}, PrimitiveValue{uint32_t{1U}}},
        ValueCase{PrimitiveValue{uint32_t{7U}}, PrimitiveValue{int32_t{2}}, PrimitiveValue{int64_t{1}}},
        ValueCase{PrimitiveValue{int64_t{7}}, PrimitiveValue{uint32_t{3U}}, PrimitiveValue{int64_t{1}}},
        ValueCase{PrimitiveValue{std::numeric_limits<uint64_t>::max()}, PrimitiveValue{uint64_t{10ULL}},
                  PrimitiveValue{uint64_t{5ULL}}},
        ValueCase{PrimitiveValue{float{5.5F}}, PrimitiveValue{float{2.0F}}, PrimitiveValue{float{1.5F}}},
        ValueCase{PrimitiveValue{double{5.5}}, PrimitiveValue{int32_t{2}}, PrimitiveValue{double{1.5}}},
        ValueCase{PrimitiveValue{double{-5.5}}, PrimitiveValue{double{2.0}}, PrimitiveValue{double{-1.5}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::ModuloExpression, cases);
}

// The floating point division follows the IEEE 754 semantics: a non-zero value divided by zero produces an infinity
// with the matching sign, the zero divided by zero produces a NaN value, and no error is reported for the operands.
TEST_F(PrimitiveTypesBinaryOperatorsTest, FloatingPointDivisionByZeroIsInfinite)
{
    ExpectFloatingPointValue<double>(Parser::SyntaxKind::DivideExpression, PrimitiveValue{double{1.0}},
                                     PrimitiveValue{double{0.0}},
                                     [](double value) { return std::isinf(value) && value > 0.0; }, "1.0 / 0.0");
    ExpectFloatingPointValue<double>(Parser::SyntaxKind::DivideExpression, PrimitiveValue{double{-1.0}},
                                     PrimitiveValue{double{0.0}},
                                     [](double value) { return std::isinf(value) && value < 0.0; }, "-1.0 / 0.0");
    ExpectFloatingPointValue<double>(Parser::SyntaxKind::DivideExpression, PrimitiveValue{double{1.0}},
                                     PrimitiveValue{double{-0.0}},
                                     [](double value) { return std::isinf(value) && value < 0.0; }, "1.0 / -0.0");
    ExpectFloatingPointValue<double>(Parser::SyntaxKind::DivideExpression, PrimitiveValue{double{-1.0}},
                                     PrimitiveValue{double{-0.0}},
                                     [](double value) { return std::isinf(value) && value > 0.0; }, "-1.0 / -0.0");
    ExpectFloatingPointValue<double>(
        Parser::SyntaxKind::DivideExpression, PrimitiveValue{std::numeric_limits<double>::infinity()},
        PrimitiveValue{double{0.0}}, [](double value) { return std::isinf(value) && value > 0.0; }, "inf / 0.0");
    ExpectFloatingPointValue<double>(Parser::SyntaxKind::DivideExpression, PrimitiveValue{double{0.0}},
                                     PrimitiveValue{double{0.0}}, [](double value) { return std::isnan(value); },
                                     "0.0 / 0.0");
    ExpectFloatingPointValue<double>(
        Parser::SyntaxKind::DivideExpression, PrimitiveValue{std::numeric_limits<double>::quiet_NaN()},
        PrimitiveValue{double{0.0}}, [](double value) { return std::isnan(value); }, "NaN / 0.0");
    ExpectFloatingPointValue<float>(Parser::SyntaxKind::DivideExpression, PrimitiveValue{float{1.0F}},
                                    PrimitiveValue{float{0.0F}},
                                    [](float value) { return std::isinf(value) && value > 0.0F; }, "1.0f / 0.0f");
    ExpectFloatingPointValue<float>(Parser::SyntaxKind::DivideExpression, PrimitiveValue{float{-1.0F}},
                                    PrimitiveValue{float{0.0F}},
                                    [](float value) { return std::isinf(value) && value < 0.0F; }, "-1.0f / 0.0f");
    ExpectFloatingPointValue<float>(Parser::SyntaxKind::DivideExpression, PrimitiveValue{int32_t{0}},
                                    PrimitiveValue{float{0.0F}}, [](float value) { return std::isnan(value); },
                                    "0 / 0.0f");
}

// The floating point remainder follows the fmod() semantics: the remainder of a zero divisor is a NaN value, and the
// operands are not an error, since the remainder of the floating point types throws no exception.
TEST_F(PrimitiveTypesBinaryOperatorsTest, FloatingPointRemainderByZeroIsNaN)
{
    ExpectFloatingPointValue<double>(Parser::SyntaxKind::ModuloExpression, PrimitiveValue{double{1.0}},
                                     PrimitiveValue{double{0.0}}, [](double value) { return std::isnan(value); },
                                     "1.0 % 0.0");
    ExpectFloatingPointValue<float>(Parser::SyntaxKind::ModuloExpression, PrimitiveValue{float{1.0F}},
                                    PrimitiveValue{float{0.0F}}, [](float value) { return std::isnan(value); },
                                    "1.0f % 0.0f");
}

// The floating point arithmetic reports no error for a result that leaves the range of the type or for an operand that
// is a special value: the result is an infinity or a not-a-number value, the same way as the IEEE 754 arithmetic of
// C# does.
TEST_F(PrimitiveTypesBinaryOperatorsTest, FloatingPointArithmeticKeepsSpecialValues)
{
    ExpectFloatingPointValue<float>(Parser::SyntaxKind::MultiplyExpression,
                                    PrimitiveValue{std::numeric_limits<float>::max()},
                                    PrimitiveValue{floatOverflowFactor},
                                    [](float value) { return std::isinf(value) && value > 0.0F; }, "float max * 2.0f");
    ExpectFloatingPointValue<double>(Parser::SyntaxKind::MultiplyExpression,
                                     PrimitiveValue{std::numeric_limits<double>::max()},
                                     PrimitiveValue{doubleOverflowFactor},
                                     [](double value) { return std::isinf(value) && value > 0.0; }, "double max * 2.0");
    ExpectFloatingPointValue<double>(
        Parser::SyntaxKind::AddExpression, PrimitiveValue{std::numeric_limits<double>::quiet_NaN()},
        PrimitiveValue{double{1.0}}, [](double value) { return std::isnan(value); }, "NaN + 1.0");
    ExpectFloatingPointValue<float>(Parser::SyntaxKind::SubtractExpression,
                                    PrimitiveValue{std::numeric_limits<float>::infinity()}, PrimitiveValue{float{1.0F}},
                                    [](float value) { return std::isinf(value) && value > 0.0F; }, "float inf - 1.0f");
}

// -----------------------------------------------------------------------------
// Shift operators
// -----------------------------------------------------------------------------

// The left shift promotes the left operand to the result type of the C# shift and masks the shift count to the bit
// width of the result type, so a shift count that reaches the bit width shifts by the remaining bits. The shift count
// may be of every type that C# implicitly converts to int.
TEST_F(PrimitiveTypesBinaryOperatorsTest, LeftShiftPromotesAndMasksShiftCount)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{int8_t{1}}, PrimitiveValue{uint8_t{7}}, PrimitiveValue{int32_t{128}}},
        ValueCase{PrimitiveValue{uint8_t{1}}, PrimitiveValue{int32_t{8}}, PrimitiveValue{int32_t{256}}},
        ValueCase{PrimitiveValue{int32_t{1}}, PrimitiveValue{int8_t{4}}, PrimitiveValue{int32_t{16}}},
        ValueCase{PrimitiveValue{int32_t{1}}, PrimitiveValue{int16_t{3}}, PrimitiveValue{int32_t{8}}},
        ValueCase{PrimitiveValue{int32_t{1}}, PrimitiveValue{uint16_t{3}}, PrimitiveValue{int32_t{8}}},
        ValueCase{PrimitiveValue{int32_t{1}}, PrimitiveValue{WCHAR{2}}, PrimitiveValue{int32_t{4}}},
        ValueCase{PrimitiveValue{int16_t{1}}, PrimitiveValue{int16_t{15}}, PrimitiveValue{int32_t{32768}}},
        ValueCase{PrimitiveValue{uint16_t{1}}, PrimitiveValue{uint16_t{16}}, PrimitiveValue{int32_t{65536}}},
        ValueCase{PrimitiveValue{WCHAR{'A'}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{130}}},
        ValueCase{PrimitiveValue{int8_t{-1}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{-2}}},
        ValueCase{PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{31}},
                  PrimitiveValue{std::numeric_limits<int32_t>::min()}},
        ValueCase{PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{32}}, PrimitiveValue{int32_t{1}}},
        ValueCase{PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{-1}},
                  PrimitiveValue{std::numeric_limits<int32_t>::min()}},
        ValueCase{PrimitiveValue{int32_t{3}}, PrimitiveValue{int32_t{33}}, PrimitiveValue{int32_t{6}}},
        ValueCase{PrimitiveValue{uint32_t{1U}}, PrimitiveValue{int32_t{31}}, PrimitiveValue{uint32_t{0x80000000U}}},
        ValueCase{PrimitiveValue{uint32_t{0x80000000U}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{uint32_t{0U}}},
        ValueCase{PrimitiveValue{uint32_t{1U}}, PrimitiveValue{int32_t{32}}, PrimitiveValue{uint32_t{1U}}},
        ValueCase{PrimitiveValue{int64_t{1}}, PrimitiveValue{int32_t{63}},
                  PrimitiveValue{std::numeric_limits<int64_t>::min()}},
        ValueCase{PrimitiveValue{int64_t{1}}, PrimitiveValue{int32_t{64}}, PrimitiveValue{int64_t{1}}},
        ValueCase{PrimitiveValue{int64_t{1}}, PrimitiveValue{int32_t{-1}},
                  PrimitiveValue{std::numeric_limits<int64_t>::min()}},
        ValueCase{PrimitiveValue{uint64_t{1ULL}}, PrimitiveValue{int32_t{-1}},
                  PrimitiveValue{uint64_t{0x8000000000000000ULL}}},
        ValueCase{PrimitiveValue{uint64_t{1ULL}}, PrimitiveValue{uint8_t{63}},
                  PrimitiveValue{uint64_t{0x8000000000000000ULL}}},
        ValueCase{PrimitiveValue{uint64_t{1ULL}}, PrimitiveValue{int32_t{64}}, PrimitiveValue{uint64_t{1ULL}}},
        ValueCase{PrimitiveValue{uint64_t{1ULL}}, PrimitiveValue{int32_t{65}}, PrimitiveValue{uint64_t{2ULL}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::LeftShiftExpression, cases);
}

// The right shift promotes the left operand to the result type of the C# shift, masks the shift count to the bit
// width of the result type and shifts the sign bit of a negative operand in, the same way as the C# right shift does.
// The shift count may be of every type that C# implicitly converts to int.
TEST_F(PrimitiveTypesBinaryOperatorsTest, RightShiftPromotesSignExtendsAndMasksShiftCount)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{int32_t{7}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{3}}},
        ValueCase{PrimitiveValue{int32_t{-8}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{-4}}},
        ValueCase{PrimitiveValue{int32_t{-8}}, PrimitiveValue{int8_t{1}}, PrimitiveValue{int32_t{-4}}},
        ValueCase{PrimitiveValue{int32_t{-8}}, PrimitiveValue{uint16_t{1}}, PrimitiveValue{int32_t{-4}}},
        ValueCase{PrimitiveValue{int32_t{-8}}, PrimitiveValue{WCHAR{1}}, PrimitiveValue{int32_t{-4}}},
        ValueCase{PrimitiveValue{int32_t{-1}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{-1}}},
        ValueCase{PrimitiveValue{int32_t{-8}}, PrimitiveValue{int32_t{0}}, PrimitiveValue{int32_t{-8}}},
        ValueCase{PrimitiveValue{std::numeric_limits<int32_t>::min()}, PrimitiveValue{int32_t{31}},
                  PrimitiveValue{int32_t{-1}}},
        ValueCase{PrimitiveValue{int32_t{-1}}, PrimitiveValue{int32_t{32}}, PrimitiveValue{int32_t{-1}}},
        ValueCase{PrimitiveValue{int32_t{-8}}, PrimitiveValue{int32_t{33}}, PrimitiveValue{int32_t{-4}}},
        ValueCase{PrimitiveValue{int8_t{-128}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{-64}}},
        ValueCase{PrimitiveValue{int8_t{-1}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{-1}}},
        ValueCase{PrimitiveValue{uint8_t{0x80}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{64}}},
        ValueCase{PrimitiveValue{WCHAR{0x8000}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{0x4000}}},
        ValueCase{PrimitiveValue{uint32_t{0x80000000U}}, PrimitiveValue{int32_t{1}},
                  PrimitiveValue{uint32_t{0x40000000U}}},
        ValueCase{PrimitiveValue{uint32_t{0x80000000U}}, PrimitiveValue{int32_t{31}}, PrimitiveValue{uint32_t{1U}}},
        ValueCase{PrimitiveValue{int64_t{-2}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{int64_t{-1}}},
        ValueCase{PrimitiveValue{std::numeric_limits<int64_t>::min()}, PrimitiveValue{int32_t{63}},
                  PrimitiveValue{int64_t{-1}}},
        ValueCase{PrimitiveValue{uint64_t{0x8000000000000000ULL}}, PrimitiveValue{int32_t{63}},
                  PrimitiveValue{uint64_t{1ULL}}},
        ValueCase{PrimitiveValue{uint64_t{0x8000000000000000ULL}}, PrimitiveValue{int32_t{64}},
                  PrimitiveValue{uint64_t{0x8000000000000000ULL}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::RightShiftExpression, cases);
}

// The unsigned right shift promotes the left operand to the result type of the C# shift, masks the shift count to the
// bit width of the result type and always shifts zero bits in, so the sign bit of a negative operand becomes a value
// bit. The shift count may be of every type that C# implicitly converts to int.
TEST_F(PrimitiveTypesBinaryOperatorsTest, UnsignedRightShiftDoesNotExtendSign)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{int32_t{7}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{3}}},
        ValueCase{PrimitiveValue{int32_t{-8}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{2147483644}}},
        ValueCase{PrimitiveValue{int32_t{-8}}, PrimitiveValue{int16_t{1}}, PrimitiveValue{int32_t{2147483644}}},
        ValueCase{PrimitiveValue{int32_t{-8}}, PrimitiveValue{WCHAR{1}}, PrimitiveValue{int32_t{2147483644}}},
        ValueCase{PrimitiveValue{int32_t{-1}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{2147483647}}},
        ValueCase{PrimitiveValue{int32_t{-1}}, PrimitiveValue{int32_t{31}}, PrimitiveValue{int32_t{1}}},
        ValueCase{PrimitiveValue{int32_t{-1}}, PrimitiveValue{int32_t{32}}, PrimitiveValue{int32_t{-1}}},
        ValueCase{PrimitiveValue{int8_t{-1}}, PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{2147483647}}},
        ValueCase{PrimitiveValue{uint32_t{0x80000000U}}, PrimitiveValue{int32_t{1}},
                  PrimitiveValue{uint32_t{0x40000000U}}},
        ValueCase{PrimitiveValue{int64_t{-1}}, PrimitiveValue{int32_t{1}},
                  PrimitiveValue{std::numeric_limits<int64_t>::max()}},
        ValueCase{PrimitiveValue{int64_t{-1}}, PrimitiveValue{int32_t{63}}, PrimitiveValue{int64_t{1}}},
        ValueCase{PrimitiveValue{int64_t{-1}}, PrimitiveValue{int32_t{64}}, PrimitiveValue{int64_t{-1}}},
        ValueCase{PrimitiveValue{uint64_t{0x8000000000000000ULL}}, PrimitiveValue{int32_t{63}},
                  PrimitiveValue{uint64_t{1ULL}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::UnsignedRightShiftExpression, cases);
}

// Every shift operator rejects a bool operand, a floating point operand and a shift count that is not implicitly
// convertible to int, and reports its own name and the types of both operands in the error message.
TEST_F(PrimitiveTypesBinaryOperatorsTest, ShiftOperatorsRejectInvalidOperands)
{
    for (const OperatorNameCase &testCase : shiftOperatorCases)
    {
        const std::string opName = testCase.pOpName;

        // Checks that the operator rejects the operands and reports the types of the operands in the error message.
        const auto expectError = [&](const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                                     const char *pLeftTypeName, const char *pRightTypeName)
        {
            ExpectOperatorError(testCase.kind, leftValue, rightValue,
                                "error: Operator '" +
                                    opName +
                                    "' cannot be applied to operands of type '" +
                                    pLeftTypeName +
                                    "' and '" +
                                    pRightTypeName +
                                    "'");
        };

        // A bool operand has no shift operator, whatever the other operand is.
        for (const PrimitiveTypeCase &typeCase : nonBoolTypeCases)
        {
            expectError(PrimitiveValue{true}, typeCase.value, "bool", typeCase.pTypeName);
            expectError(typeCase.value, PrimitiveValue{true}, typeCase.pTypeName, "bool");
        }
        expectError(PrimitiveValue{true}, PrimitiveValue{true}, "bool", "bool");

        // A floating point operand has no shift operator.
        expectError(PrimitiveValue{double{1.0}}, PrimitiveValue{int32_t{1}}, "double", "int");
        expectError(PrimitiveValue{int32_t{1}}, PrimitiveValue{double{1.0}}, "int", "double");
        expectError(PrimitiveValue{float{1.0F}}, PrimitiveValue{int32_t{1}}, "float", "int");
        expectError(PrimitiveValue{int32_t{1}}, PrimitiveValue{float{1.0F}}, "int", "float");

        // The shift count must be implicitly convertible to int, so the uint, long and ulong types are rejected, while
        // the left operand may be of the larger integer type.
        expectError(PrimitiveValue{int32_t{1}}, PrimitiveValue{uint32_t{1U}}, "int", "uint");
        expectError(PrimitiveValue{int32_t{1}}, PrimitiveValue{int64_t{1}}, "int", "long");
        expectError(PrimitiveValue{int32_t{1}}, PrimitiveValue{uint64_t{1ULL}}, "int", "ulong");
        expectError(PrimitiveValue{uint64_t{1ULL}}, PrimitiveValue{int64_t{1}}, "ulong", "long");
    }
}

// -----------------------------------------------------------------------------
// Bitwise operators
// -----------------------------------------------------------------------------

// The bitwise operators accept two bool operands and produce a bool value, so the bitwise AND produces the conjunction
// of the operands, the bitwise OR produces their disjunction and the exclusive OR produces their inequality.
TEST_F(PrimitiveTypesBinaryOperatorsTest, BitwiseOperatorsEvaluateBoolOperands)
{
    constexpr std::array cases{
        OperatorValueCase{Parser::SyntaxKind::BitwiseAndExpression, PrimitiveValue{false}, PrimitiveValue{false},
                          PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseAndExpression, PrimitiveValue{false}, PrimitiveValue{true},
                          PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseAndExpression, PrimitiveValue{true}, PrimitiveValue{false},
                          PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseAndExpression, PrimitiveValue{true}, PrimitiveValue{true},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseOrExpression, PrimitiveValue{false}, PrimitiveValue{false},
                          PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseOrExpression, PrimitiveValue{false}, PrimitiveValue{true},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseOrExpression, PrimitiveValue{true}, PrimitiveValue{false},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseOrExpression, PrimitiveValue{true}, PrimitiveValue{true},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::ExclusiveOrExpression, PrimitiveValue{false}, PrimitiveValue{false},
                          PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::ExclusiveOrExpression, PrimitiveValue{false}, PrimitiveValue{true},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::ExclusiveOrExpression, PrimitiveValue{true}, PrimitiveValue{false},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::ExclusiveOrExpression, PrimitiveValue{true}, PrimitiveValue{true},
                          PrimitiveValue{false}},
    };

    ExpectOperatorValues(cases);
}

// The bitwise operators promote the integer operands to the result type of the C# bitwise operator: the small integer
// types promote to int, the unsigned int type promotes to long when it meets a signed type, and the unsigned long type
// rejects the signed types.
TEST_F(PrimitiveTypesBinaryOperatorsTest, BitwiseOperatorsPromoteIntegerOperands)
{
    constexpr std::array cases{
        OperatorValueCase{Parser::SyntaxKind::BitwiseAndExpression, PrimitiveValue{int8_t{0x0F}},
                          PrimitiveValue{int32_t{0x33}}, PrimitiveValue{int32_t{0x03}}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseAndExpression, PrimitiveValue{uint8_t{0xFF}},
                          PrimitiveValue{uint16_t{0x0F0F}}, PrimitiveValue{int32_t{0x0F}}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseAndExpression, PrimitiveValue{uint32_t{0xFFFFFFFFU}},
                          PrimitiveValue{int32_t{-1}}, PrimitiveValue{int64_t{4294967295}}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseAndExpression, PrimitiveValue{uint32_t{0xFFFFFFFFU}},
                          PrimitiveValue{int8_t{-1}}, PrimitiveValue{int64_t{4294967295}}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseAndExpression, PrimitiveValue{uint64_t{0xFFFFFFFFFFFFFF0FULL}},
                          PrimitiveValue{uint8_t{0x0F}}, PrimitiveValue{uint64_t{0x0FULL}}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseAndExpression, PrimitiveValue{uint32_t{0xFF00FF0FU}},
                          PrimitiveValue{uint8_t{0x0F}}, PrimitiveValue{uint32_t{0x0FU}}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseAndExpression, PrimitiveValue{WCHAR{0x00FF}},
                          PrimitiveValue{WCHAR{0x0F0F}}, PrimitiveValue{int32_t{0x0F}}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseOrExpression, PrimitiveValue{int8_t{-128}},
                          PrimitiveValue{int32_t{1}}, PrimitiveValue{int32_t{-127}}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseOrExpression, PrimitiveValue{uint16_t{0x0100}},
                          PrimitiveValue{uint8_t{0x01}}, PrimitiveValue{int32_t{0x0101}}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseOrExpression, PrimitiveValue{int64_t{1}},
                          PrimitiveValue{uint8_t{2}}, PrimitiveValue{int64_t{3}}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseOrExpression, PrimitiveValue{uint32_t{0x80000000U}},
                          PrimitiveValue{uint32_t{0U}}, PrimitiveValue{uint32_t{0x80000000U}}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseOrExpression, PrimitiveValue{uint64_t{0x8000000000000000ULL}},
                          PrimitiveValue{uint32_t{1U}}, PrimitiveValue{uint64_t{0x8000000000000001ULL}}},
        OperatorValueCase{Parser::SyntaxKind::ExclusiveOrExpression, PrimitiveValue{int32_t{0x0F}},
                          PrimitiveValue{int32_t{0x33}}, PrimitiveValue{int32_t{0x3C}}},
        OperatorValueCase{Parser::SyntaxKind::ExclusiveOrExpression, PrimitiveValue{int64_t{0x0F}},
                          PrimitiveValue{uint32_t{0xF0U}}, PrimitiveValue{int64_t{0xFF}}},
        OperatorValueCase{Parser::SyntaxKind::ExclusiveOrExpression, PrimitiveValue{uint8_t{0xF0}},
                          PrimitiveValue{uint8_t{0x0F}}, PrimitiveValue{int32_t{0xFF}}},
        OperatorValueCase{Parser::SyntaxKind::ExclusiveOrExpression, PrimitiveValue{int64_t{-1}},
                          PrimitiveValue{int64_t{0}}, PrimitiveValue{int64_t{-1}}},
        OperatorValueCase{Parser::SyntaxKind::ExclusiveOrExpression, PrimitiveValue{uint32_t{0xFFFFFFFFU}},
                          PrimitiveValue{uint32_t{0xFFFFFFFFU}}, PrimitiveValue{uint32_t{0U}}},
        OperatorValueCase{Parser::SyntaxKind::ExclusiveOrExpression, PrimitiveValue{uint64_t{0xFFFFFFFFFFFFFFFFULL}},
                          PrimitiveValue{uint64_t{1ULL}}, PrimitiveValue{uint64_t{0xFFFFFFFFFFFFFFFEULL}}},
    };

    ExpectOperatorValues(cases);
}

// Every bitwise operator rejects a bool operand together with a non-bool operand, a floating point operand and the
// unsigned long type together with a signed integer type, and reports its own name in the error message.
TEST_F(PrimitiveTypesBinaryOperatorsTest, BitwiseOperatorsRejectInvalidOperands)
{
    for (const OperatorNameCase &testCase : bitwiseOperatorCases)
    {
        const std::string opName = testCase.pOpName;

        // Checks that the operator rejects the operands and reports the types of the operands in the error message.
        const auto expectError = [&](const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                                     const char *pLeftTypeName, const char *pRightTypeName)
        {
            ExpectOperatorError(testCase.kind, leftValue, rightValue,
                                "error: Operator '" +
                                    opName +
                                    "' cannot be applied to operands of type '" +
                                    pLeftTypeName +
                                    "' and '" +
                                    pRightTypeName +
                                    "'");
        };

        // A bool operand is only accepted together with another bool operand.
        for (const PrimitiveTypeCase &typeCase : nonBoolTypeCases)
        {
            expectError(PrimitiveValue{true}, typeCase.value, "bool", typeCase.pTypeName);
            expectError(typeCase.value, PrimitiveValue{true}, typeCase.pTypeName, "bool");
        }

        // A floating point operand has no bitwise operator.
        expectError(PrimitiveValue{double{1.0}}, PrimitiveValue{int32_t{1}}, "double", "int");
        expectError(PrimitiveValue{int32_t{1}}, PrimitiveValue{double{1.0}}, "int", "double");
        expectError(PrimitiveValue{float{1.0F}}, PrimitiveValue{int32_t{1}}, "float", "int");
        expectError(PrimitiveValue{int32_t{1}}, PrimitiveValue{float{1.0F}}, "int", "float");

        // The unsigned long type has no bitwise operator together with a signed integer type.
        for (const PrimitiveTypeCase &signedCase : signedTypeCases)
        {
            expectError(PrimitiveValue{uint64_t{1ULL}}, signedCase.value, "ulong", signedCase.pTypeName);
            expectError(signedCase.value, PrimitiveValue{uint64_t{1ULL}}, signedCase.pTypeName, "ulong");
        }
    }
}

// -----------------------------------------------------------------------------
// Logical operators
// -----------------------------------------------------------------------------

// The logical operators evaluate two bool operands and produce a bool value.
TEST_F(PrimitiveTypesBinaryOperatorsTest, LogicalOperatorsEvaluateBoolOperands)
{
    constexpr std::array cases{
        OperatorValueCase{Parser::SyntaxKind::LogicalAndExpression, PrimitiveValue{false}, PrimitiveValue{false},
                          PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::LogicalAndExpression, PrimitiveValue{false}, PrimitiveValue{true},
                          PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::LogicalAndExpression, PrimitiveValue{true}, PrimitiveValue{false},
                          PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::LogicalAndExpression, PrimitiveValue{true}, PrimitiveValue{true},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::LogicalOrExpression, PrimitiveValue{false}, PrimitiveValue{false},
                          PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::LogicalOrExpression, PrimitiveValue{false}, PrimitiveValue{true},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::LogicalOrExpression, PrimitiveValue{true}, PrimitiveValue{false},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::LogicalOrExpression, PrimitiveValue{true}, PrimitiveValue{true},
                          PrimitiveValue{true}},
    };

    ExpectOperatorValues(cases);
}

// The logical operators reject a non-bool right operand of a bool left operand with the error of the operator for the
// types of both operands, for every primitive type of the debuggee.
TEST_F(PrimitiveTypesBinaryOperatorsTest, LogicalOperatorsRejectNonBoolRightOperand)
{
    for (const OperatorNameCase &testCase : logicalOperatorCases)
    {
        const std::string opName = testCase.pOpName;

        for (const PrimitiveTypeCase &typeCase : nonBoolTypeCases)
        {
            ExpectOperatorError(testCase.kind, PrimitiveValue{true}, typeCase.value,
                                "error: Operator '" +
                                    opName +
                                    "' cannot be applied to operands of type 'bool' and '" +
                                    typeCase.pTypeName +
                                    "'");
        }
    }
}

// The logical operators report the conversion error of a non-bool left operand, whatever the right operand is, since
// the left operand is converted to bool before the operator is evaluated.
TEST_F(PrimitiveTypesBinaryOperatorsTest, LogicalOperatorsReportConversionErrorOfNonBoolLeftOperand)
{
    for (const OperatorNameCase &testCase : logicalOperatorCases)
    {
        for (const PrimitiveTypeCase &typeCase : nonBoolTypeCases)
        {
            const std::string expectedOutput =
                "error: Cannot implicitly convert type '" + std::string(typeCase.pTypeName) + "' to 'bool'";

            ExpectOperatorError(testCase.kind, typeCase.value, PrimitiveValue{true}, expectedOutput);
            ExpectOperatorError(testCase.kind, typeCase.value, PrimitiveValue{int32_t{2}}, expectedOutput);
        }
    }
}

// -----------------------------------------------------------------------------
// Equality operators
// -----------------------------------------------------------------------------

// The equality operators evaluate two bool operands and produce a bool value.
TEST_F(PrimitiveTypesBinaryOperatorsTest, EqualityOperatorsEvaluateBoolOperands)
{
    constexpr std::array cases{
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{false}, PrimitiveValue{false},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{false}, PrimitiveValue{true},
                          PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{true}, PrimitiveValue{false},
                          PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{true}, PrimitiveValue{true},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::NotEqualsExpression, PrimitiveValue{false}, PrimitiveValue{false},
                          PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::NotEqualsExpression, PrimitiveValue{false}, PrimitiveValue{true},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::NotEqualsExpression, PrimitiveValue{true}, PrimitiveValue{false},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::NotEqualsExpression, PrimitiveValue{true}, PrimitiveValue{true},
                          PrimitiveValue{false}},
    };

    ExpectOperatorValues(cases);
}

// The equality operators reject a bool operand together with an operand of any other type, and report the types of
// both operands in the error message.
TEST_F(PrimitiveTypesBinaryOperatorsTest, EqualityOperatorsRejectOneBoolOperand)
{
    for (const OperatorNameCase &testCase : equalityOperatorCases)
    {
        const std::string opName = testCase.pOpName;

        for (const PrimitiveTypeCase &typeCase : nonBoolTypeCases)
        {
            ExpectOperatorError(testCase.kind, PrimitiveValue{true}, typeCase.value,
                                "error: Operator '" +
                                    opName +
                                    "' cannot be applied to operands of type 'bool' and '" +
                                    typeCase.pTypeName +
                                    "'");
            ExpectOperatorError(testCase.kind, typeCase.value, PrimitiveValue{true},
                                "error: Operator '" +
                                    opName +
                                    "' cannot be applied to operands of type '" +
                                    typeCase.pTypeName +
                                    "' and 'bool'");
        }
    }
}

// The equality operators report the unsigned long type together with a signed integer type as ambiguous operands,
// since C# has no better candidate for the comparison of the two types, and report it for every signed type.
TEST_F(PrimitiveTypesBinaryOperatorsTest, EqualityOperatorsReportAmbiguousUnsignedLongWithSignedOperand)
{
    for (const OperatorNameCase &testCase : equalityOperatorCases)
    {
        const std::string opName = testCase.pOpName;

        for (const PrimitiveTypeCase &signedCase : signedTypeCases)
        {
            ExpectOperatorError(testCase.kind, PrimitiveValue{uint64_t{1ULL}}, signedCase.value,
                                "error: Operator '" +
                                    opName +
                                    "' is ambiguous on operands of type 'ulong' and '" +
                                    signedCase.pTypeName +
                                    "'");
            ExpectOperatorError(testCase.kind, signedCase.value, PrimitiveValue{uint64_t{1ULL}},
                                "error: Operator '" +
                                    opName +
                                    "' is ambiguous on operands of type '" +
                                    signedCase.pTypeName +
                                    "' and 'ulong'");
        }
    }
}

// The equality operators promote the operands to the type of the comparison: the small integer types and the unsigned
// int type are compared as long, the unsigned long type is compared as unsigned long, and a floating point operand
// promotes the operands to float or to double.
TEST_F(PrimitiveTypesBinaryOperatorsTest, EqualityOperatorsPromoteOperands)
{
    constexpr std::array cases{
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{int8_t{1}}, PrimitiveValue{uint8_t{1}},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{int8_t{-1}},
                          PrimitiveValue{uint8_t{255}}, PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{WCHAR{'A'}}, PrimitiveValue{int32_t{65}},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{int32_t{-1}},
                          PrimitiveValue{int64_t{-1}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{uint32_t{4294967295U}},
                          PrimitiveValue{uint32_t{4294967295U}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{uint32_t{4294967295U}},
                          PrimitiveValue{int32_t{-1}}, PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{int8_t{-1}},
                          PrimitiveValue{uint32_t{4294967295U}}, PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{uint32_t{4294967295U}},
                          PrimitiveValue{int64_t{4294967295}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{uint64_t{4294967295ULL}},
                          PrimitiveValue{uint32_t{4294967295U}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{uint64_t{65ULL}},
                          PrimitiveValue{WCHAR{'A'}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::NotEqualsExpression, PrimitiveValue{uint64_t{66ULL}},
                          PrimitiveValue{WCHAR{'A'}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::NotEqualsExpression, PrimitiveValue{uint64_t{1ULL}},
                          PrimitiveValue{uint32_t{1U}}, PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{int32_t{1}}, PrimitiveValue{double{1.0}},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::NotEqualsExpression, PrimitiveValue{int32_t{1}},
                          PrimitiveValue{double{1.0}}, PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{int32_t{1}}, PrimitiveValue{float{1.0F}},
                          PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{float{0.1F}},
                          PrimitiveValue{double{0.1}}, PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{float{1.5F}},
                          PrimitiveValue{double{1.5}}, PrimitiveValue{true}},
    };

    ExpectOperatorValues(cases);
}

// A floating point NaN value is unequal to every value, including itself, and the not-equal operator reports the
// opposite value of the equal operator, the same way as the IEEE 754 comparison does.
TEST_F(PrimitiveTypesBinaryOperatorsTest, FloatingPointEqualityFollowsIeeeSemantics)
{
    const PrimitiveValue nanValue{std::numeric_limits<double>::quiet_NaN()};
    const PrimitiveValue floatNanValue{std::numeric_limits<float>::quiet_NaN()};

    const std::array<OperatorValueCase, 8> cases{
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, nanValue, nanValue, PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::NotEqualsExpression, nanValue, nanValue, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, nanValue, PrimitiveValue{1.0}, PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{1.0}, nanValue, PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, floatNanValue, floatNanValue, PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::NotEqualsExpression, floatNanValue, floatNanValue, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, floatNanValue, PrimitiveValue{1.0},
                          PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::EqualsExpression, PrimitiveValue{-0.0}, PrimitiveValue{0.0},
                          PrimitiveValue{true}},
    };

    ExpectOperatorValues(cases);
}

// -----------------------------------------------------------------------------
// Comparison operators
// -----------------------------------------------------------------------------

// The comparison operators promote the operands like the equality operators do and report the ordered result of the
// comparison.
TEST_F(PrimitiveTypesBinaryOperatorsTest, ComparisonOperatorsPromoteOperands)
{
    constexpr std::array cases{
        OperatorValueCase{Parser::SyntaxKind::LessThanExpression, PrimitiveValue{int32_t{3}},
                          PrimitiveValue{int32_t{7}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::LessThanExpression, PrimitiveValue{int32_t{7}},
                          PrimitiveValue{int32_t{7}}, PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::LessThanExpression, PrimitiveValue{int32_t{7}},
                          PrimitiveValue{int32_t{3}}, PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::GreaterThanExpression, PrimitiveValue{int32_t{7}},
                          PrimitiveValue{int32_t{3}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::GreaterThanExpression, PrimitiveValue{int32_t{7}},
                          PrimitiveValue{int32_t{7}}, PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::LessThanOrEqualExpression, PrimitiveValue{int32_t{7}},
                          PrimitiveValue{int32_t{7}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::LessThanOrEqualExpression, PrimitiveValue{int32_t{3}},
                          PrimitiveValue{int32_t{7}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::LessThanOrEqualExpression, PrimitiveValue{int32_t{7}},
                          PrimitiveValue{int32_t{3}}, PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::GreaterThanOrEqualExpression, PrimitiveValue{int32_t{7}},
                          PrimitiveValue{int32_t{7}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::GreaterThanOrEqualExpression, PrimitiveValue{int32_t{3}},
                          PrimitiveValue{int32_t{7}}, PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::GreaterThanExpression, PrimitiveValue{uint32_t{4000000000U}},
                          PrimitiveValue{int32_t{-1}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::LessThanExpression, PrimitiveValue{uint32_t{1U}},
                          PrimitiveValue{uint32_t{4000000000U}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::LessThanExpression, PrimitiveValue{int8_t{-1}},
                          PrimitiveValue{uint8_t{255}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::LessThanExpression, PrimitiveValue{WCHAR{'A'}},
                          PrimitiveValue{int32_t{66}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::GreaterThanOrEqualExpression,
                          PrimitiveValue{std::numeric_limits<int64_t>::min()}, PrimitiveValue{int32_t{0}},
                          PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::GreaterThanExpression, PrimitiveValue{uint64_t{4294967296ULL}},
                          PrimitiveValue{uint32_t{4294967295U}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::GreaterThanExpression,
                          PrimitiveValue{std::numeric_limits<uint64_t>::max()},
                          PrimitiveValue{uint64_t{0x7FFFFFFFFFFFFFFFULL}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::LessThanExpression, PrimitiveValue{int32_t{1}},
                          PrimitiveValue{double{1.5}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::GreaterThanExpression, PrimitiveValue{uint64_t{1ULL}},
                          PrimitiveValue{double{1.5}}, PrimitiveValue{false}},
        OperatorValueCase{Parser::SyntaxKind::LessThanOrEqualExpression, PrimitiveValue{float{1.5F}},
                          PrimitiveValue{float{1.5F}}, PrimitiveValue{true}},
        OperatorValueCase{Parser::SyntaxKind::GreaterThanOrEqualExpression, PrimitiveValue{int32_t{2}},
                          PrimitiveValue{float{2.5F}}, PrimitiveValue{false}},
    };

    ExpectOperatorValues(cases);
}

// The comparison operators reject a bool operand, whatever the other operand is, and report the types of both operands
// in the error message.
TEST_F(PrimitiveTypesBinaryOperatorsTest, ComparisonOperatorsRejectBoolOperand)
{
    for (const OperatorNameCase &testCase : comparisonOperatorCases)
    {
        const std::string opName = testCase.pOpName;

        ExpectOperatorError(testCase.kind, PrimitiveValue{true}, PrimitiveValue{true},
                            "error: Operator '" + opName + "' cannot be applied to operands of type 'bool' and 'bool'");

        for (const PrimitiveTypeCase &typeCase : nonBoolTypeCases)
        {
            ExpectOperatorError(testCase.kind, PrimitiveValue{true}, typeCase.value,
                                "error: Operator '" +
                                    opName +
                                    "' cannot be applied to operands of type 'bool' and '" +
                                    typeCase.pTypeName +
                                    "'");
            ExpectOperatorError(testCase.kind, typeCase.value, PrimitiveValue{true},
                                "error: Operator '" +
                                    opName +
                                    "' cannot be applied to operands of type '" +
                                    typeCase.pTypeName +
                                    "' and 'bool'");
        }
    }
}

// The comparison operators report the unsigned long type together with a signed integer type as ambiguous operands,
// since C# has no better candidate for the comparison of the two types, and report it for every signed type.
TEST_F(PrimitiveTypesBinaryOperatorsTest, ComparisonOperatorsReportAmbiguousUnsignedLongWithSignedOperand)
{
    for (const OperatorNameCase &testCase : comparisonOperatorCases)
    {
        const std::string opName = testCase.pOpName;

        for (const PrimitiveTypeCase &signedCase : signedTypeCases)
        {
            ExpectOperatorError(testCase.kind, PrimitiveValue{uint64_t{1ULL}}, signedCase.value,
                                "error: Operator '" +
                                    opName +
                                    "' is ambiguous on operands of type 'ulong' and '" +
                                    signedCase.pTypeName +
                                    "'");
            ExpectOperatorError(testCase.kind, signedCase.value, PrimitiveValue{uint64_t{1ULL}},
                                "error: Operator '" +
                                    opName +
                                    "' is ambiguous on operands of type '" +
                                    signedCase.pTypeName +
                                    "' and 'ulong'");
        }
    }
}

// The comparison of a NaN value is false for every comparison operator, whatever the other operand is, the same way as
// the IEEE 754 comparison does.
TEST_F(PrimitiveTypesBinaryOperatorsTest, FloatingPointComparisonWithNaNIsFalse)
{
    const PrimitiveValue nanValue{std::numeric_limits<double>::quiet_NaN()};
    const PrimitiveValue floatNanValue{std::numeric_limits<float>::quiet_NaN()};

    const std::array<ValueCase, 5> cases{
        ValueCase{nanValue, PrimitiveValue{1.0}, PrimitiveValue{false}},
        ValueCase{PrimitiveValue{1.0}, nanValue, PrimitiveValue{false}},
        ValueCase{nanValue, nanValue, PrimitiveValue{false}},
        ValueCase{floatNanValue, PrimitiveValue{1.0}, PrimitiveValue{false}},
        ValueCase{floatNanValue, floatNanValue, PrimitiveValue{false}},
    };

    for (const OperatorNameCase &testCase : comparisonOperatorCases)
    {
        ExpectOperatorValues(testCase.kind, cases);
    }
}

} // unnamed namespace
