// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Primitive types unary operators (src/debugger/evaluation/primitivetypes/unaryoperators.cpp): the evaluation of the
// unary plus, unary minus, bitwise complement and logical negation operators on the primitive values of the debuggee.
//
// The expression evaluation evaluates the code of the debuggee, so it runs the unary operators of the debuggee on the
// primitive values: the layer reads the operand through the managed debugging API, promotes the operand to the type
// of the operator the way C# does it, evaluates the operator on the promoted value, reports the error of an operator
// that cannot be applied to the operand, and creates the value of the result through the eval object of the thread.
// The primitive values of the debuggee are served by the doubles of unaryoperators_test_util.h, while the conversions
// and the managed type names of the primitive values are the real ones, since the types layer
// (src/debugger/evaluation/primitivetypes/types.cpp) is compiled into the test executable together with the layer
// under test.
//
// The tests cover every operator with the operand types that the C# specification promotes to the result type of the
// operator, with the operand types that the operator rejects, and with the values on the boundaries of the type
// ranges, so they check the promotion of the small integer types to int by the unary plus, the unary minus and the
// bitwise complement, the promotion of the unsigned int type to long by the unary minus, the wrap-around negation of
// the minimum values of the signed integer types, the bitwise complement of the unsigned types and the floating point
// special values. The tests check the operator name of the error message as well, since every operator reports its own
// name in the error message of the operand that it rejects.

#include "debugger/evaluation/primitivetypes/types.h"
#include "unit-tests/debugger/evaluation/primitivetypes/unaryoperators_test_util.h"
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

using UnaryOperatorsTestUtil::FakeEval;
using UnaryOperatorsTestUtil::FakeThread;
using UnaryOperatorsTestUtil::FakeValue;

using PrimitiveTypes::PrimitiveValue;

// A case of an operator that produces a value: the operand and the value that the evaluation of the operator must
// produce.
struct ValueCase
{
    PrimitiveValue operandValue;
    PrimitiveValue expectedValue;
};

// A unary operator of the tests together with the operand and the value that the evaluation must produce.
struct OperatorValueCase
{
    Parser::SyntaxKind kind;
    PrimitiveValue operandValue;
    PrimitiveValue expectedValue;
};

// A case of an operator that reports an error: the operator, the operand and the text of the error message.
struct OperatorErrorCase
{
    Parser::SyntaxKind kind;
    PrimitiveValue operandValue;
    const char *pExpectedOutput;
};

// A primitive type of the tests: a value of the type and the managed type name that the error messages of the
// operators report for the type.
struct PrimitiveTypeCase
{
    PrimitiveValue value;
    const char *pTypeName;
};

// The primitive types of the debuggee except the bool type, in the order of the alternatives of PrimitiveValue. The
// logical negation rejects every type of the table. The values of the types are neither zero nor one, so a test tells
// an operand of the table from the value that an operator produces.
constexpr std::array nonBoolTypeCases{
    PrimitiveTypeCase{PrimitiveValue{uint8_t{35}}, "byte"},
    PrimitiveTypeCase{PrimitiveValue{int8_t{-42}}, "sbyte"},
    PrimitiveTypeCase{PrimitiveValue{uint16_t{5277}}, "ushort"},
    PrimitiveTypeCase{PrimitiveValue{int16_t{-3155}}, "short"},
    PrimitiveTypeCase{PrimitiveValue{uint32_t{34256U}}, "uint"},
    PrimitiveTypeCase{PrimitiveValue{int32_t{-3549}}, "int"},
    PrimitiveTypeCase{PrimitiveValue{uint64_t{45265345ULL}}, "ulong"},
    PrimitiveTypeCase{PrimitiveValue{int64_t{-2942426}}, "long"},
    PrimitiveTypeCase{PrimitiveValue{float{2.5F}}, "float"},
    PrimitiveTypeCase{PrimitiveValue{double{2.5}}, "double"},
    PrimitiveTypeCase{PrimitiveValue{WCHAR{'G'}}, "char"},
};

// The floating point types of the debuggee, which have no bitwise complement operator.
constexpr std::array floatingTypeCases{
    PrimitiveTypeCase{PrimitiveValue{float{2.5F}}, "float"},
    PrimitiveTypeCase{PrimitiveValue{double{2.5}}, "double"},
};

// The int operand of the tests that check the requests and the failures of the layer. The value is neither zero nor
// one, so the tests tell the operand from the count of the requests.
constexpr int32_t int32Operand = 7;

// The ulong operand of the tests that check the operand type that the unary minus rejects. The value is neither zero
// nor one, so a test tells the operand from the count of the requests.
constexpr uint64_t uint64Operand = 7ULL;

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

// Returns the description of the operand of a case for the failure messages of the tests: the managed type name and
// the text of the value, for example "int -3549".
[[nodiscard]] std::string DescribeOperand(const PrimitiveValue &operandValue)
{
    return std::string(PrimitiveTypes::GetManagedTypeName(operandValue)) + " " + PrimitiveTypes::ToString(operandValue);
}

// The result of a unary operator evaluation of the tests: the result of the call, the primitive value that the call
// produced and the text of the error message.
struct UnaryResult
{
    HRESULT hr{E_FAIL};
    PrimitiveValue value;
    std::string output;
};

// The fixture of the primitive types unary operator tests. The fixture wires the thread and the eval object of the
// debuggee, so the layer creates the value of the result of an operator through them, and keeps the value of the
// operand and the value of the result.
class PrimitiveTypesUnaryOperatorsTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        m_thread.pEval = &m_eval;
        m_eval.pCreatedValue = &m_resultValue;
    }

    // Evaluates the operator on the operand as the test configured it and reports the result of the call. The result
    // value of the fixture starts without an element type and without content, and the layer fills it through the
    // managed debugging API of the fixture.
    [[nodiscard]] UnaryResult EvaluateConfiguredOperand(Parser::SyntaxKind kind)
    {
        m_resultValue.elemType = ELEMENT_TYPE_MAX;
        m_resultValue.bytes.clear();

        UnaryResult result;
        ToRelease<ICorDebugValue> trResultValue;
        result.hr =
            PrimitiveTypes::CalculateUnary(kind, &m_thread, m_operandValue.AsValue(), &trResultValue, result.output);
        if (result.hr == S_OK)
        {
            // The layer reports the value that the eval object created, so the test reads the result from the value
            // of the fixture.
            EXPECT_EQ(trResultValue.GetPtr(), m_resultValue.AsValue());
            result.value = ReadPrimitiveValue(m_resultValue);
        }

        return result;
    }

    // Sets the operand from the primitive value and evaluates the operator on it.
    [[nodiscard]] UnaryResult Evaluate(Parser::SyntaxKind kind, const PrimitiveValue &operandValue)
    {
        SetPrimitiveValue(m_operandValue, operandValue);
        return EvaluateConfiguredOperand(kind);
    }

    // Checks that the operator produces the expected value of the expected type without an error message for every
    // case of the table.
    template <size_t count>
    void ExpectOperatorValues(Parser::SyntaxKind kind, const std::array<ValueCase, count> &cases)
    {
        for (const ValueCase &testCase : cases)
        {
            const std::string description = DescribeOperand(testCase.operandValue);
            const UnaryResult result = Evaluate(kind, testCase.operandValue);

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
            const std::string description = DescribeOperand(testCase.operandValue);
            const UnaryResult result = Evaluate(testCase.kind, testCase.operandValue);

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
            const std::string description = DescribeOperand(testCase.operandValue);
            const UnaryResult result = Evaluate(testCase.kind, testCase.operandValue);

            EXPECT_EQ(result.hr, E_INVALIDARG) << description;
            EXPECT_EQ(result.output, testCase.pExpectedOutput) << description;
        }
    }

    // Checks that the operator reports an invalid argument and the expected error message.
    void ExpectOperatorError(Parser::SyntaxKind kind, const PrimitiveValue &operandValue,
                             const std::string &expectedOutput)
    {
        const std::string description = DescribeOperand(operandValue);
        const UnaryResult result = Evaluate(kind, operandValue);

        EXPECT_EQ(result.hr, E_INVALIDARG) << description;
        EXPECT_EQ(result.output, expectedOutput) << description;
    }

    // Checks that the operator produces the floating point value of the type that the predicate of the caller
    // accepts, since a not-a-number value is not equal to itself and a test compares the special values by the
    // predicate.
    template <typename T, typename Predicate>
    void ExpectFloatingPointValue(Parser::SyntaxKind kind, const PrimitiveValue &operandValue, Predicate predicate,
                                  const std::string &description)
    {
        const UnaryResult result = Evaluate(kind, operandValue);
        ASSERT_EQ(result.hr, S_OK) << description;
        EXPECT_TRUE(result.output.empty()) << description;

        const T *pValue = std::get_if<T>(&result.value);
        ASSERT_NE(pValue, nullptr) << description;
        EXPECT_TRUE(predicate(*pValue)) << description;
    }

  public:

    // The thread and the eval object of the debuggee, and the values of the operand and of the result.
    FakeThread m_thread;
    FakeEval m_eval;
    FakeValue m_operandValue;
    FakeValue m_resultValue;
};

// -----------------------------------------------------------------------------
// Operators and operands
// -----------------------------------------------------------------------------

// Every unary operator of the expression parser is evaluated by its own operator evaluation, so the table covers
// every operator that the layer evaluates once.
TEST_F(PrimitiveTypesUnaryOperatorsTest, EveryOperatorIsDispatchedToItsEvaluation)
{
    constexpr std::array dispatchedCases{
        OperatorValueCase{Parser::SyntaxKind::UnaryPlusExpression, PrimitiveValue{int32_t{7}},
                          PrimitiveValue{int32_t{7}}},
        OperatorValueCase{Parser::SyntaxKind::UnaryMinusExpression, PrimitiveValue{int32_t{7}},
                          PrimitiveValue{int32_t{-7}}},
        OperatorValueCase{Parser::SyntaxKind::BitwiseNotExpression, PrimitiveValue{int32_t{7}},
                          PrimitiveValue{int32_t{-8}}},
        OperatorValueCase{Parser::SyntaxKind::LogicalNotExpression, PrimitiveValue{true}, PrimitiveValue{false}},
    };

    ExpectOperatorValues(dispatchedCases);

    // Every evaluated operator reads the value of the operand and writes the value of the result once.
    EXPECT_EQ(m_operandValue.getTypeCalls, dispatchedCases.size());
    EXPECT_EQ(m_operandValue.getSizeCalls, 0U);
    EXPECT_EQ(m_operandValue.getValueCalls, dispatchedCases.size());
    EXPECT_EQ(m_thread.createEvalCalls, dispatchedCases.size());
    EXPECT_EQ(m_eval.createValueRequests.size(), dispatchedCases.size());
    EXPECT_EQ(m_resultValue.setValueCalls, dispatchedCases.size());
}

// A syntax kind that is not a unary operator is reported as an unknown operator, and the layer creates no value.
TEST_F(PrimitiveTypesUnaryOperatorsTest, UnknownOperatorIsRejected)
{
    const UnaryResult result = Evaluate(Parser::SyntaxKind::AddExpression, PrimitiveValue{int32Operand});

    EXPECT_EQ(result.hr, E_INVALIDARG);
    EXPECT_EQ(result.output, "Unknown unary operator.");
    EXPECT_EQ(m_operandValue.getValueCalls, 1U);
    EXPECT_EQ(m_thread.createEvalCalls, 0U);
    EXPECT_EQ(m_eval.createValueRequests.size(), 0U);
}

// A value that is not a primitive value is not an operand of a unary operator, so the layer reports an invalid
// argument before it reads the value, and no value is created.
TEST_F(PrimitiveTypesUnaryOperatorsTest, NonPrimitiveOperandIsRejected)
{
    SetPrimitiveValue(m_operandValue, PrimitiveValue{int32Operand});
    m_operandValue.elemType = ELEMENT_TYPE_CLASS;

    UnaryResult result = EvaluateConfiguredOperand(Parser::SyntaxKind::UnaryMinusExpression);
    EXPECT_EQ(result.hr, E_INVALIDARG);
    EXPECT_TRUE(result.output.empty());
    EXPECT_EQ(m_operandValue.getValueCalls, 0U);
    EXPECT_EQ(m_thread.createEvalCalls, 0U);

    SetPrimitiveValue(m_operandValue, PrimitiveValue{int32Operand});
    m_operandValue.elemType = ELEMENT_TYPE_STRING;

    result = EvaluateConfiguredOperand(Parser::SyntaxKind::LogicalNotExpression);
    EXPECT_EQ(result.hr, E_INVALIDARG);
    EXPECT_TRUE(result.output.empty());
    EXPECT_EQ(m_operandValue.getValueCalls, 0U);
    EXPECT_EQ(m_thread.createEvalCalls, 0U);
}

// A failed read of the element type of the operand is reported to the caller, and no value is created.
TEST_F(PrimitiveTypesUnaryOperatorsTest, FailedOperandTypeReadIsReported)
{
    SetPrimitiveValue(m_operandValue, PrimitiveValue{int32Operand});
    m_operandValue.getTypeResult = E_FAIL;

    const UnaryResult result = EvaluateConfiguredOperand(Parser::SyntaxKind::UnaryMinusExpression);
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_TRUE(result.output.empty());
    EXPECT_EQ(m_operandValue.getValueCalls, 0U);
    EXPECT_EQ(m_thread.createEvalCalls, 0U);
}

// A failed read of the value of the operand is reported to the caller, and no value is created.
TEST_F(PrimitiveTypesUnaryOperatorsTest, FailedOperandValueReadIsReported)
{
    SetPrimitiveValue(m_operandValue, PrimitiveValue{int32Operand});
    m_operandValue.getValueResult = E_FAIL;

    const UnaryResult result = EvaluateConfiguredOperand(Parser::SyntaxKind::UnaryMinusExpression);
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_TRUE(result.output.empty());
    EXPECT_EQ(m_thread.createEvalCalls, 0U);
    EXPECT_EQ(m_eval.createValueRequests.size(), 0U);
}

// A failed creation of the eval object, a failed creation of the value of the result and a failed write of the result
// are reported to the caller, after the operator is evaluated.
TEST_F(PrimitiveTypesUnaryOperatorsTest, FailedResultValueCreationIsReported)
{
    m_thread.createEvalResult = E_FAIL;

    UnaryResult result = Evaluate(Parser::SyntaxKind::UnaryMinusExpression, PrimitiveValue{int32Operand});
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_TRUE(result.output.empty());

    m_thread.createEvalResult = S_OK;
    m_eval.createValueResult = E_FAIL;

    result = Evaluate(Parser::SyntaxKind::UnaryMinusExpression, PrimitiveValue{int32Operand});
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_TRUE(result.output.empty());
    EXPECT_EQ(m_eval.createValueRequests.size(), 1U);

    m_eval.createValueResult = S_OK;
    m_resultValue.setValueResult = E_FAIL;

    result = Evaluate(Parser::SyntaxKind::UnaryMinusExpression, PrimitiveValue{int32Operand});
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_TRUE(result.output.empty());
    EXPECT_EQ(m_resultValue.setValueCalls, 1U);
}

// The value of the result is created with the element type of the result and without a class, since the result of a
// unary operator is always a primitive value. The unary minus of a uint operand produces the long result type, and the
// bitwise complement of a byte operand produces the int result type.
TEST_F(PrimitiveTypesUnaryOperatorsTest, ResultValueIsCreatedWithElementTypeOfResult)
{
    const UnaryResult longResult = Evaluate(Parser::SyntaxKind::UnaryMinusExpression, PrimitiveValue{uint32_t{1U}});

    ASSERT_EQ(longResult.hr, S_OK);
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_I8);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pElementClass, nullptr);
    EXPECT_EQ(m_thread.createEvalCalls, 1U);
    EXPECT_EQ(m_resultValue.setValueCalls, 1U);

    const UnaryResult intResult = Evaluate(Parser::SyntaxKind::BitwiseNotExpression, PrimitiveValue{uint8_t{1}});

    ASSERT_EQ(intResult.hr, S_OK);
    ASSERT_EQ(m_eval.createValueRequests.size(), 2U);
    EXPECT_EQ(m_eval.createValueRequests.at(1).elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(m_eval.createValueRequests.at(1).pElementClass, nullptr);
    EXPECT_EQ(m_thread.createEvalCalls, 2U);
    EXPECT_EQ(m_resultValue.setValueCalls, 2U);
}

// An operator that cannot be applied to the operand reports the error without creating the value of the result.
TEST_F(PrimitiveTypesUnaryOperatorsTest, RejectedOperandCreatesNoValue)
{
    const UnaryResult result = Evaluate(Parser::SyntaxKind::UnaryMinusExpression, PrimitiveValue{uint64Operand});

    EXPECT_EQ(result.hr, E_INVALIDARG);
    EXPECT_EQ(result.output, "error: Operator '-' cannot be applied to operand of type 'ulong'");
    EXPECT_EQ(m_operandValue.getValueCalls, 1U);
    EXPECT_EQ(m_thread.createEvalCalls, 0U);
    EXPECT_EQ(m_eval.createValueRequests.size(), 0U);
    EXPECT_EQ(m_resultValue.setValueCalls, 0U);
}

// -----------------------------------------------------------------------------
// Unary plus operator
// -----------------------------------------------------------------------------

// The unary plus promotes the small integer types to int the way C# does it: the signed and the unsigned types that
// are narrower than the int type, together with the char type, promote to the int type without a change of the value.
TEST_F(PrimitiveTypesUnaryOperatorsTest, UnaryPlusPromotesSmallIntegerTypesToInt)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{int8_t{-128}}, PrimitiveValue{int32_t{-128}}},
        ValueCase{PrimitiveValue{int8_t{127}}, PrimitiveValue{int32_t{127}}},
        ValueCase{PrimitiveValue{uint8_t{255}}, PrimitiveValue{int32_t{255}}},
        ValueCase{PrimitiveValue{int16_t{-32768}}, PrimitiveValue{int32_t{-32768}}},
        ValueCase{PrimitiveValue{uint16_t{65535}}, PrimitiveValue{int32_t{65535}}},
        ValueCase{PrimitiveValue{WCHAR{'G'}}, PrimitiveValue{int32_t{71}}},
        ValueCase{PrimitiveValue{WCHAR{0xFFFF}}, PrimitiveValue{int32_t{65535}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::UnaryPlusExpression, cases);
}

// The unary plus keeps the value and the type of the int, uint, long, ulong, float and double operands, including the
// values on the boundaries of the integer type ranges.
TEST_F(PrimitiveTypesUnaryOperatorsTest, UnaryPlusKeepsOperandValueAndType)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{std::numeric_limits<int32_t>::min()},
                  PrimitiveValue{std::numeric_limits<int32_t>::min()}},
        ValueCase{PrimitiveValue{int32_t{-3549}}, PrimitiveValue{int32_t{-3549}}},
        ValueCase{PrimitiveValue{std::numeric_limits<int32_t>::max()},
                  PrimitiveValue{std::numeric_limits<int32_t>::max()}},
        ValueCase{PrimitiveValue{std::numeric_limits<uint32_t>::max()},
                  PrimitiveValue{std::numeric_limits<uint32_t>::max()}},
        ValueCase{PrimitiveValue{std::numeric_limits<int64_t>::min()},
                  PrimitiveValue{std::numeric_limits<int64_t>::min()}},
        ValueCase{PrimitiveValue{std::numeric_limits<int64_t>::max()},
                  PrimitiveValue{std::numeric_limits<int64_t>::max()}},
        ValueCase{PrimitiveValue{std::numeric_limits<uint64_t>::max()},
                  PrimitiveValue{std::numeric_limits<uint64_t>::max()}},
        ValueCase{PrimitiveValue{float{678.0F}}, PrimitiveValue{float{678.0F}}},
        ValueCase{PrimitiveValue{double{-235.432}}, PrimitiveValue{double{-235.432}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::UnaryPlusExpression, cases);
}

// The unary plus keeps the special values of the floating point types: the negative zero keeps its sign, an infinity
// stays an infinity of the same sign and a not-a-number value stays a not-a-number value.
TEST_F(PrimitiveTypesUnaryOperatorsTest, UnaryPlusKeepsFloatingPointSpecialValues)
{
    ExpectFloatingPointValue<double>(Parser::SyntaxKind::UnaryPlusExpression, PrimitiveValue{-0.0},
                                     [](double value) { return std::signbit(value) && value == 0.0; }, "+(-0.0)");
    ExpectFloatingPointValue<float>(Parser::SyntaxKind::UnaryPlusExpression, PrimitiveValue{-0.0F},
                                    [](float value) { return std::signbit(value) && value == 0.0F; }, "+(-0.0f)");
    ExpectFloatingPointValue<double>(Parser::SyntaxKind::UnaryPlusExpression,
                                     PrimitiveValue{std::numeric_limits<double>::infinity()},
                                     [](double value) { return std::isinf(value) && value > 0.0; }, "+(double inf)");
    ExpectFloatingPointValue<float>(Parser::SyntaxKind::UnaryPlusExpression,
                                    PrimitiveValue{std::numeric_limits<float>::infinity()},
                                    [](float value) { return std::isinf(value) && value > 0.0F; }, "+(float inf)");
    ExpectFloatingPointValue<double>(Parser::SyntaxKind::UnaryPlusExpression,
                                     PrimitiveValue{-std::numeric_limits<double>::infinity()},
                                     [](double value) { return std::isinf(value) && value < 0.0; }, "+(double -inf)");
    ExpectFloatingPointValue<float>(Parser::SyntaxKind::UnaryPlusExpression,
                                    PrimitiveValue{-std::numeric_limits<float>::infinity()},
                                    [](float value) { return std::isinf(value) && value < 0.0F; }, "+(float -inf)");
    ExpectFloatingPointValue<double>(Parser::SyntaxKind::UnaryPlusExpression,
                                     PrimitiveValue{std::numeric_limits<double>::quiet_NaN()},
                                     [](double value) { return std::isnan(value); }, "+(double NaN)");
    ExpectFloatingPointValue<float>(Parser::SyntaxKind::UnaryPlusExpression,
                                    PrimitiveValue{std::numeric_limits<float>::quiet_NaN()},
                                    [](float value) { return std::isnan(value); }, "+(float NaN)");
}

// The unary plus has no operator for the bool type, the same way as C# does, and reports the type of the operand in
// the error message.
TEST_F(PrimitiveTypesUnaryOperatorsTest, UnaryPlusRejectsBoolOperand)
{
    ExpectOperatorError(Parser::SyntaxKind::UnaryPlusExpression, PrimitiveValue{true},
                        "error: Operator '+' cannot be applied to operand of type 'bool'");
}

// -----------------------------------------------------------------------------
// Unary minus operator
// -----------------------------------------------------------------------------

// The unary minus negates the int and the long operands and keeps the type of the operand.
TEST_F(PrimitiveTypesUnaryOperatorsTest, UnaryMinusNegatesSignedIntegerOperands)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{int32_t{0}}, PrimitiveValue{int32_t{0}}},
        ValueCase{PrimitiveValue{int32_t{3549}}, PrimitiveValue{int32_t{-3549}}},
        ValueCase{PrimitiveValue{int32_t{-3549}}, PrimitiveValue{int32_t{3549}}},
        ValueCase{PrimitiveValue{int64_t{0}}, PrimitiveValue{int64_t{0}}},
        ValueCase{PrimitiveValue{int64_t{2942426}}, PrimitiveValue{int64_t{-2942426}}},
        ValueCase{PrimitiveValue{int64_t{-2942426}}, PrimitiveValue{int64_t{2942426}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::UnaryMinusExpression, cases);
}

// The unary minus wraps around at the minimum value of the signed integer types, the same way as the C# unchecked
// negation does: the minimum value negates to itself and keeps the type of the operand.
TEST_F(PrimitiveTypesUnaryOperatorsTest, UnaryMinusWrapsMinimumValuesOfSignedIntegerTypes)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{std::numeric_limits<int32_t>::min()},
                  PrimitiveValue{std::numeric_limits<int32_t>::min()}},
        ValueCase{PrimitiveValue{std::numeric_limits<int32_t>::max()},
                  PrimitiveValue{-std::numeric_limits<int32_t>::max()}},
        ValueCase{PrimitiveValue{std::numeric_limits<int64_t>::min()},
                  PrimitiveValue{std::numeric_limits<int64_t>::min()}},
        ValueCase{PrimitiveValue{std::numeric_limits<int64_t>::max()},
                  PrimitiveValue{-std::numeric_limits<int64_t>::max()}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::UnaryMinusExpression, cases);
}

// The unary minus of the uint operand produces a long value, since C# has no unary minus operator for the uint type:
// the operand is promoted to long and negated in the long type, so the largest uint value negates without an overflow.
TEST_F(PrimitiveTypesUnaryOperatorsTest, UnaryMinusPromotesUnsignedIntOperandToLong)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{uint32_t{0U}}, PrimitiveValue{int64_t{0}}},
        ValueCase{PrimitiveValue{uint32_t{34256U}}, PrimitiveValue{int64_t{-34256}}},
        ValueCase{PrimitiveValue{uint32_t{0x80000000U}}, PrimitiveValue{int64_t{-2147483648LL}}},
        ValueCase{PrimitiveValue{std::numeric_limits<uint32_t>::max()}, PrimitiveValue{int64_t{-4294967295LL}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::UnaryMinusExpression, cases);
}

// The unary minus promotes the small integer types to int the way C# does it: the types that are narrower than the int
// type, together with the char type, negate in the int type.
TEST_F(PrimitiveTypesUnaryOperatorsTest, UnaryMinusPromotesSmallIntegerTypesToInt)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{int8_t{-128}}, PrimitiveValue{int32_t{128}}},
        ValueCase{PrimitiveValue{int8_t{127}}, PrimitiveValue{int32_t{-127}}},
        ValueCase{PrimitiveValue{uint8_t{35}}, PrimitiveValue{int32_t{-35}}},
        ValueCase{PrimitiveValue{uint8_t{255}}, PrimitiveValue{int32_t{-255}}},
        ValueCase{PrimitiveValue{int16_t{-3155}}, PrimitiveValue{int32_t{3155}}},
        ValueCase{PrimitiveValue{int16_t{-32768}}, PrimitiveValue{int32_t{32768}}},
        ValueCase{PrimitiveValue{int16_t{32767}}, PrimitiveValue{int32_t{-32767}}},
        ValueCase{PrimitiveValue{uint16_t{5277}}, PrimitiveValue{int32_t{-5277}}},
        ValueCase{PrimitiveValue{uint16_t{65535}}, PrimitiveValue{int32_t{-65535}}},
        ValueCase{PrimitiveValue{WCHAR{'G'}}, PrimitiveValue{int32_t{-71}}},
        ValueCase{PrimitiveValue{WCHAR{0}}, PrimitiveValue{int32_t{0}}},
        ValueCase{PrimitiveValue{WCHAR{0xFFFF}}, PrimitiveValue{int32_t{-65535}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::UnaryMinusExpression, cases);
}

// The unary minus negates the float and the double operands and keeps the type of the operand.
TEST_F(PrimitiveTypesUnaryOperatorsTest, UnaryMinusNegatesFloatingPointOperands)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{float{678.0F}}, PrimitiveValue{float{-678.0F}}},
        ValueCase{PrimitiveValue{float{-678.0F}}, PrimitiveValue{float{678.0F}}},
        ValueCase{PrimitiveValue{double{235.432}}, PrimitiveValue{double{-235.432}}},
        ValueCase{PrimitiveValue{double{-235.432}}, PrimitiveValue{double{235.432}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::UnaryMinusExpression, cases);
}

// The unary minus keeps the special values of the floating point types: the negation flips the sign of a zero value
// and of an infinity, and a not-a-number value stays a not-a-number value.
TEST_F(PrimitiveTypesUnaryOperatorsTest, UnaryMinusKeepsFloatingPointSpecialValues)
{
    ExpectFloatingPointValue<double>(Parser::SyntaxKind::UnaryMinusExpression, PrimitiveValue{0.0},
                                     [](double value) { return std::signbit(value) && value == 0.0; }, "-(0.0)");
    ExpectFloatingPointValue<float>(Parser::SyntaxKind::UnaryMinusExpression, PrimitiveValue{0.0F},
                                    [](float value) { return std::signbit(value) && value == 0.0F; }, "-(0.0f)");
    ExpectFloatingPointValue<double>(Parser::SyntaxKind::UnaryMinusExpression, PrimitiveValue{-0.0},
                                     [](double value) { return !std::signbit(value) && value == 0.0; }, "-(-0.0)");
    ExpectFloatingPointValue<float>(Parser::SyntaxKind::UnaryMinusExpression, PrimitiveValue{-0.0F},
                                    [](float value) { return !std::signbit(value) && value == 0.0F; }, "-(-0.0f)");
    ExpectFloatingPointValue<double>(Parser::SyntaxKind::UnaryMinusExpression,
                                     PrimitiveValue{std::numeric_limits<double>::infinity()},
                                     [](double value) { return std::isinf(value) && value < 0.0; }, "-(double inf)");
    ExpectFloatingPointValue<float>(Parser::SyntaxKind::UnaryMinusExpression,
                                    PrimitiveValue{std::numeric_limits<float>::infinity()},
                                    [](float value) { return std::isinf(value) && value < 0.0F; }, "-(float inf)");
    ExpectFloatingPointValue<double>(Parser::SyntaxKind::UnaryMinusExpression,
                                     PrimitiveValue{-std::numeric_limits<double>::infinity()},
                                     [](double value) { return std::isinf(value) && value > 0.0; }, "-(double -inf)");
    ExpectFloatingPointValue<float>(Parser::SyntaxKind::UnaryMinusExpression,
                                    PrimitiveValue{-std::numeric_limits<float>::infinity()},
                                    [](float value) { return std::isinf(value) && value > 0.0F; }, "-(float -inf)");
    ExpectFloatingPointValue<double>(Parser::SyntaxKind::UnaryMinusExpression,
                                     PrimitiveValue{std::numeric_limits<double>::quiet_NaN()},
                                     [](double value) { return std::isnan(value); }, "-(double NaN)");
    ExpectFloatingPointValue<float>(Parser::SyntaxKind::UnaryMinusExpression,
                                    PrimitiveValue{std::numeric_limits<float>::quiet_NaN()},
                                    [](float value) { return std::isnan(value); }, "-(float NaN)");
}

// The unary minus has no operator for the bool and the ulong types, the same way as C# does, and reports the type of
// the operand in the error message.
TEST_F(PrimitiveTypesUnaryOperatorsTest, UnaryMinusRejectsBoolAndUnsignedLongOperands)
{
    constexpr std::array errorCases{
        OperatorErrorCase{Parser::SyntaxKind::UnaryMinusExpression, PrimitiveValue{true},
                          "error: Operator '-' cannot be applied to operand of type 'bool'"},
        OperatorErrorCase{Parser::SyntaxKind::UnaryMinusExpression, PrimitiveValue{uint64Operand},
                          "error: Operator '-' cannot be applied to operand of type 'ulong'"},
    };

    ExpectOperatorErrors(errorCases);
}

// -----------------------------------------------------------------------------
// Bitwise complement operator
// -----------------------------------------------------------------------------

// The bitwise complement promotes the small integer types to int the way C# does it: the complement is computed in the
// int type, so the bits that the promotion adds to the operand are complemented as well.
TEST_F(PrimitiveTypesUnaryOperatorsTest, BitwiseNotPromotesSmallIntegerTypesToInt)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{int8_t{42}}, PrimitiveValue{int32_t{-43}}},
        ValueCase{PrimitiveValue{int8_t{-128}}, PrimitiveValue{int32_t{127}}},
        ValueCase{PrimitiveValue{int8_t{127}}, PrimitiveValue{int32_t{-128}}},
        ValueCase{PrimitiveValue{uint8_t{35}}, PrimitiveValue{int32_t{-36}}},
        ValueCase{PrimitiveValue{uint8_t{255}}, PrimitiveValue{int32_t{-256}}},
        ValueCase{PrimitiveValue{int16_t{-3155}}, PrimitiveValue{int32_t{3154}}},
        ValueCase{PrimitiveValue{int16_t{-32768}}, PrimitiveValue{int32_t{32767}}},
        ValueCase{PrimitiveValue{int16_t{32767}}, PrimitiveValue{int32_t{-32768}}},
        ValueCase{PrimitiveValue{uint16_t{5277}}, PrimitiveValue{int32_t{-5278}}},
        ValueCase{PrimitiveValue{uint16_t{65535}}, PrimitiveValue{int32_t{-65536}}},
        ValueCase{PrimitiveValue{WCHAR{'G'}}, PrimitiveValue{int32_t{-72}}},
        ValueCase{PrimitiveValue{WCHAR{0}}, PrimitiveValue{int32_t{-1}}},
        ValueCase{PrimitiveValue{WCHAR{0xFFFF}}, PrimitiveValue{int32_t{-65536}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::BitwiseNotExpression, cases);
}

// The bitwise complement of the int, uint, long and ulong operands keeps the type of the operand, including the
// operands on the boundaries of the type ranges.
TEST_F(PrimitiveTypesUnaryOperatorsTest, BitwiseNotKeepsIntegerTypes)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{int32_t{0}}, PrimitiveValue{int32_t{-1}}},
        ValueCase{PrimitiveValue{int32_t{3549}}, PrimitiveValue{int32_t{-3550}}},
        ValueCase{PrimitiveValue{int32_t{-1}}, PrimitiveValue{int32_t{0}}},
        ValueCase{PrimitiveValue{std::numeric_limits<int32_t>::min()},
                  PrimitiveValue{std::numeric_limits<int32_t>::max()}},
        ValueCase{PrimitiveValue{std::numeric_limits<int32_t>::max()},
                  PrimitiveValue{std::numeric_limits<int32_t>::min()}},
        ValueCase{PrimitiveValue{uint32_t{0U}}, PrimitiveValue{std::numeric_limits<uint32_t>::max()}},
        ValueCase{PrimitiveValue{uint32_t{34256U}}, PrimitiveValue{uint32_t{4294933039U}}},
        ValueCase{PrimitiveValue{std::numeric_limits<uint32_t>::max()}, PrimitiveValue{uint32_t{0U}}},
        ValueCase{PrimitiveValue{int64_t{2942426}}, PrimitiveValue{int64_t{-2942427}}},
        ValueCase{PrimitiveValue{std::numeric_limits<int64_t>::min()},
                  PrimitiveValue{std::numeric_limits<int64_t>::max()}},
        ValueCase{PrimitiveValue{std::numeric_limits<int64_t>::max()},
                  PrimitiveValue{std::numeric_limits<int64_t>::min()}},
        ValueCase{PrimitiveValue{uint64_t{45265345ULL}}, PrimitiveValue{uint64_t{18446744073664286270ULL}}},
        ValueCase{PrimitiveValue{std::numeric_limits<uint64_t>::max()}, PrimitiveValue{uint64_t{0ULL}}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::BitwiseNotExpression, cases);
}

// The bitwise complement has no operator for the bool and the floating point types, the same way as C# does, and
// reports the type of the operand in the error message.
TEST_F(PrimitiveTypesUnaryOperatorsTest, BitwiseNotRejectsBoolAndFloatingPointOperands)
{
    ExpectOperatorError(Parser::SyntaxKind::BitwiseNotExpression, PrimitiveValue{true},
                        "error: Operator '~' cannot be applied to operand of type 'bool'");

    for (const PrimitiveTypeCase &typeCase : floatingTypeCases)
    {
        ExpectOperatorError(
            Parser::SyntaxKind::BitwiseNotExpression, typeCase.value,
            "error: Operator '~' cannot be applied to operand of type '" + std::string(typeCase.pTypeName) + "'");
    }
}

// -----------------------------------------------------------------------------
// Logical negation operator
// -----------------------------------------------------------------------------

// The logical negation negates the bool operand and produces a bool value.
TEST_F(PrimitiveTypesUnaryOperatorsTest, LogicalNotNegatesBoolOperand)
{
    constexpr std::array cases{
        ValueCase{PrimitiveValue{true}, PrimitiveValue{false}},
        ValueCase{PrimitiveValue{false}, PrimitiveValue{true}},
    };

    ExpectOperatorValues(Parser::SyntaxKind::LogicalNotExpression, cases);
}

// The logical negation has no operator for the non-bool types, the same way as C# does, and reports the type of the
// operand in the error message for every primitive type of the debuggee except the bool type.
TEST_F(PrimitiveTypesUnaryOperatorsTest, LogicalNotRejectsNonBoolOperands)
{
    for (const PrimitiveTypeCase &typeCase : nonBoolTypeCases)
    {
        ExpectOperatorError(
            Parser::SyntaxKind::LogicalNotExpression, typeCase.value,
            "error: Operator '!' cannot be applied to operand of type '" + std::string(typeCase.pTypeName) + "'");
    }
}

} // unnamed namespace
