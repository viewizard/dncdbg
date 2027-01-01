// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Operator handlers (src/debugger/evaluation/stackmachine/handler_operators.cpp): the binary operators, the unary
// operators, the coalesce operator and the `sizeof` operator of the expression evaluation.
//
// The stack machine evaluates an expression by keeping the operands on the evaluation stack and letting the handler of
// every syntax kind consume them. The operator handlers take the values of the operands from the stack entries, read
// the real value and the element type of every operand, and store the result in the stack entry of the left operand.
// The binary operator handler looks for the user-defined operator of a class or of a structure first, then for an
// implicit conversion of an operand into a primitive type or into a string and, when no user-defined operator
// applies, concatenates or compares the string operands or computes the result of the primitive operands through the
// primitive types layer. The unary operator handler calls the user-defined operator of a class or of a structure and
// computes the result of the primitive operand through the primitive types layer. The coalesce operator handler
// checks the left operand for null and replaces the left stack entry with the right operand when the left operand is
// a null string or a null reference of the same class type. The `sizeof` operator handler reports the size of the
// value of a predefined type, of the object that a class reference points to, or of a value of a structure type.
//
// The layers that the handlers call are replaced by the doubles of handler_operators_test_stub.cpp (see
// handler_operators_test_util.h), so the tests check which layers the handlers called, with which arguments and in
// which order, and what the stack entries hold after the call. The metadata helpers are the real ones, so the error
// messages are checked with the real display and metadata names of the types. The tests cover every binary and unary
// operator syntax kind, the primitive, string, class and structure operands, the implicit conversions of the operands
// of a user-defined operator, the null reference replacement of the coalesce operator and the sizes of the values and
// of the structure types, as well as the failures of every layer that the handlers call.

#include "debugger/evaluation/stackmachine/handler_operators.h"
#include "unit-tests/debugger/evaluation/stackmachine/handler_operators_test_util.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include <array>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace
{

namespace EvalStackMachine = DNCDbg::EvalStackMachine;
namespace Parser = DNCDbg::Parser;

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::SigElementType;
using DNCDbg::EvalStackMachine::EvalData;
using DNCDbg::EvalStackMachine::EvalStackEntry;

using OperatorsTestUtil::FakeValue;
using OperatorsTestUtil::GetStub;
using OperatorsTestUtil::OperatorsStub;
using OperatorsTestUtil::PrimitiveValue;

using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeFunction;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeThread;
using MetadataTestUtil::FakeType;

// The binary operators that the handlers evaluate, with the metadata name of the operator method and with the symbol
// of the operator in the error messages. Every case is an operator that a type can declare.
struct BinaryOperatorCase
{
    Parser::SyntaxKind kind;
    std::string_view methodName;
    std::string_view symbol;
};

constexpr std::array binaryOperatorCases{
    BinaryOperatorCase{Parser::SyntaxKind::AddExpression, "op_Addition", "+"},
    BinaryOperatorCase{Parser::SyntaxKind::SubtractExpression, "op_Subtraction", "-"},
    BinaryOperatorCase{Parser::SyntaxKind::MultiplyExpression, "op_Multiply", "*"},
    BinaryOperatorCase{Parser::SyntaxKind::DivideExpression, "op_Division", "/"},
    BinaryOperatorCase{Parser::SyntaxKind::ModuloExpression, "op_Modulus", "%"},
    BinaryOperatorCase{Parser::SyntaxKind::RightShiftExpression, "op_RightShift", ">>"},
    BinaryOperatorCase{Parser::SyntaxKind::UnsignedRightShiftExpression, "op_UnsignedRightShift", ">>>"},
    BinaryOperatorCase{Parser::SyntaxKind::LeftShiftExpression, "op_LeftShift", "<<"},
    BinaryOperatorCase{Parser::SyntaxKind::LogicalAndExpression, "op_LogicalAnd", "&&"},
    BinaryOperatorCase{Parser::SyntaxKind::LogicalOrExpression, "op_LogicalOr", "||"},
    BinaryOperatorCase{Parser::SyntaxKind::ExclusiveOrExpression, "op_ExclusiveOr", "^"},
    BinaryOperatorCase{Parser::SyntaxKind::BitwiseAndExpression, "op_BitwiseAnd", "&"},
    BinaryOperatorCase{Parser::SyntaxKind::BitwiseOrExpression, "op_BitwiseOr", "|"},
    BinaryOperatorCase{Parser::SyntaxKind::EqualsExpression, "op_Equality", "=="},
    BinaryOperatorCase{Parser::SyntaxKind::NotEqualsExpression, "op_Inequality", "!="},
    BinaryOperatorCase{Parser::SyntaxKind::LessThanExpression, "op_LessThan", "<"},
    BinaryOperatorCase{Parser::SyntaxKind::GreaterThanExpression, "op_GreaterThan", ">"},
    BinaryOperatorCase{Parser::SyntaxKind::LessThanOrEqualExpression, "op_LessThanOrEqual", "<="},
    BinaryOperatorCase{Parser::SyntaxKind::GreaterThanOrEqualExpression, "op_GreaterThanOrEqual", ">="},
};

// The unary operators that the handlers evaluate, with the metadata name of the operator method and with the symbol
// of the operator in the error messages.
struct UnaryOperatorCase
{
    Parser::SyntaxKind kind;
    std::string_view methodName;
    std::string_view symbol;
};

constexpr std::array unaryOperatorCases{
    UnaryOperatorCase{Parser::SyntaxKind::LogicalNotExpression, "op_LogicalNot", "!"},
    UnaryOperatorCase{Parser::SyntaxKind::BitwiseNotExpression, "op_OnesComplement", "~"},
    UnaryOperatorCase{Parser::SyntaxKind::UnaryPlusExpression, "op_UnaryPlus", "+"},
    UnaryOperatorCase{Parser::SyntaxKind::UnaryMinusExpression, "op_UnaryNegation", "-"},
};

// The integer operand that the string concatenation tests print.
constexpr int32_t printedIntegerValue = 5;

// The sizes in bytes of the values that the `sizeof` operator tests measure.
constexpr uint32_t intSize = 4;
constexpr uint32_t referenceSize = 8;
constexpr uint32_t structureSize = 16;
constexpr uint32_t objectSize = 24;

// Wires a class type to its fake class: the class reports the type definition token `typeDef` and the declaring module
// `module`, and the module reports the metadata import `metadataImport` that declares the type.
void SetUpClassType(FakeType &type, FakeClass &typeClass, mdTypeDef typeDef, FakeModule &module,
                    IMetaDataImport &metadataImport)
{
    type.elemType = ELEMENT_TYPE_CLASS;
    type.pClass = &typeClass;
    typeClass.token = typeDef;
    typeClass.pModule = &module;
    module.pMetaDataImport = &metadataImport;
}

// Wires a value type to its fake class the same way as SetUpClassType() wires a class type.
void SetUpValueType(FakeType &type, FakeClass &typeClass, mdTypeDef typeDef, FakeModule &module,
                    IMetaDataImport &metadataImport)
{
    SetUpClassType(type, typeClass, typeDef, module, metadataImport);
    type.elemType = ELEMENT_TYPE_VALUETYPE;
}

// Declares the structure that the tests of the user-defined operators use (`Ns.MyStruct`) in the metadata of the fake
// module, wires the value type to the fake class of the structure and returns the metadata name of the structure, the
// same name that the real metadata helpers report for the type.
std::string_view DeclareStructureType(FakeType &type, FakeClass &typeClass, FakeModule &module,
                                      FakeMetaDataImport &metadataImport)
{
    SetUpValueType(type, typeClass, metadataImport.AddTypeDef(W("Ns.MyStruct")), module, metadataImport);
    return "Ns.MyStruct";
}

// Declares the class that the coalesce operator tests use (`Ns.MyClass`) in the metadata of the fake module, wires the
// class type to the fake class of the class and returns the metadata name of the class, the same name that the real
// metadata helpers report for the type.
std::string_view DeclareClassType(FakeType &type, FakeClass &typeClass, FakeModule &module,
                                  FakeMetaDataImport &metadataImport)
{
    SetUpClassType(type, typeClass, metadataImport.AddTypeDef(W("Ns.MyClass")), module, metadataImport);
    return "Ns.MyClass";
}

// The fixture of the operator handler tests. The fixture wires the thread and the evaluation data into the handlers,
// keeps the output of the evaluation, and prepares the evaluation stack the way the stack machine keeps the operands
// of an expression.
class OperatorsHandlerTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = OperatorsStub{};
        m_ed.pThread = &m_thread;
        m_ed.frameLevel = FrameLevel(1);
        m_ed.specifier = FormatSpecifier::HexadecimalInteger;

        // The exact types of the built-in values make the real metadata helpers report the C# names of the types.
        m_intType.elemType = ELEMENT_TYPE_I4;
        m_intValue.pExactType = &m_intType;
        m_intValue2.pExactType = &m_intType;
        m_stringType.elemType = ELEMENT_TYPE_STRING;
        m_stringValue.pExactType = &m_stringType;
        m_stringValue2.pExactType = &m_stringType;
        m_boolType.elemType = ELEMENT_TYPE_BOOLEAN;
        m_boolValue.pExactType = &m_boolType;
    }

    void TearDown() override
    {
        GetStub() = OperatorsStub{};
    }

    // Pushes an entry that holds no identifier and reports the given value, the way the literal handlers push the
    // value of an operand. The entry takes its own reference to the value.
    static EvalStackEntry &PushValue(std::list<EvalStackEntry> &evalStack, ICorDebugValue *pValue)
    {
        EvalStackEntry &entry = evalStack.emplace_front();
        pValue->AddRef();
        entry.trValue = pValue;
        return entry;
    }

    // Pushes an entry that holds the identifier, the way the identifier name handler pushes it. The stack machine
    // pushes the operands of an expression in the source order, so the front stack entry holds the last operand.
    static EvalStackEntry &PushIdentifier(std::list<EvalStackEntry> &evalStack, const std::string &identifier)
    {
        EvalStackEntry &entry = evalStack.emplace_front();
        entry.identifiers.emplace_back(identifier);
        entry.editable = true;
        return entry;
    }

    // Adds the given type to the generic type cache of the entry, with the reference that the cache holds.
    static void AddCachedType(EvalStackEntry &entry, ICorDebugType *pType)
    {
        pType->AddRef();
        entry.trGenericTypeCache.emplace_back(pType);
    }

    // Pushes an operand of the given element type, the way the literals and the resolved names of an expression push
    // it: the entry holds no identifier, and the real value of the operand is the operand value itself, so the error
    // messages name the exact type of the value.
    void PushOperand(std::list<EvalStackEntry> &evalStack, ICorDebugValue *pValue, CorElementType elemType)
    {
        PushValue(evalStack, pValue);
        SetRealValue(pValue, pValue, elemType);
    }

    // Configures the value that the stack entry with the given identifier reports, or the result that the request of
    // the value fails with.
    void SetEntryValue(const std::string &identifier, ICorDebugValue *pValue, HRESULT hr = S_OK)
    {
        GetStub().frontValues[identifier] = OperatorsStub::FrontValue{pValue, hr};
    }

    // Configures the type that the stack entry with the given identifier reports, or the result that the request of
    // the type fails with.
    void SetEntryType(const std::string &identifier, ICorDebugType *pType, HRESULT hr = S_OK)
    {
        GetStub().frontTypes[identifier] = OperatorsStub::FrontType{pType, hr};
    }

    // Configures the real value and the element type that GetRealValueWithType() reports for the value, or the result
    // that the request fails with.
    void SetRealValue(ICorDebugValue *pValue, ICorDebugValue *pRealValue, CorElementType elemType, HRESULT hr = S_OK)
    {
        GetStub().realValues[pValue] = OperatorsStub::RealValue{pRealValue, elemType, hr};
    }

    // Configures the argument data that GetArgData() reports for the value, or the result that the request fails with.
    void SetArgData(ICorDebugValue *pValue, std::string metadataTypeName, CorElementType elemType, HRESULT hr = S_OK)
    {
        GetStub().argData[pValue] = OperatorsStub::ArgData{std::move(metadataTypeName), elemType, hr};
    }

    // Configures the value that DereferenceAndUnboxValue() reports for the value, the null reference flag of the
    // dereference and the result that the request fails with.
    void SetDereference(ICorDebugValue *pValue, ICorDebugValue *pDereferenceValue, BOOL isNull = FALSE,
                        HRESULT hr = S_OK)
    {
        GetStub().dereferences[pValue] = OperatorsStub::Dereference{pDereferenceValue, isNull, hr};
    }

    // Configures the text that PrintStringValue() reports for the value, or the result that the request fails with.
    void SetStringPrint(ICorDebugValue *pValue, std::string text, HRESULT hr = S_OK)
    {
        GetStub().stringPrints[pValue] = OperatorsStub::StringPrint{std::move(text), hr};
    }

    // Configures the result that CallCastOperator() reports for the conversion that the value `pDeclaringValue`
    // declares: the conversion takes the value `pConvertedValue` and returns a value of the type with the element type
    // `elemRetType` and the metadata name `typeRetName`.
    void SetCast(ICorDebugValue *pDeclaringValue, CorElementType elemRetType, std::string typeRetName,
                 ICorDebugValue *pConvertedValue, ICorDebugValue *pResult, HRESULT hr = S_OK)
    {
        const OperatorsStub::CastKey key{pDeclaringValue, elemRetType, std::move(typeRetName), pConvertedValue};
        GetStub().casts[key] = OperatorsStub::Cast{pResult, hr};
    }

    // Adds a method that WalkMethods() offers to the handler, with the given static flag, name and arguments. A method
    // declared by the value `pDeclaringValue` is offered only to the walk of that value, while a method without a
    // declaring value is offered to every walk.
    void AddMethod(bool isStatic, std::string methodName, std::vector<SigElementType> methodArgs,
                   ICorDebugFunction *pFunction, ICorDebugValue *pDeclaringValue = nullptr)
    {
        OperatorsStub::Method method;
        method.isStatic = isStatic;
        method.methodName = std::move(methodName);
        method.methodArgs = std::move(methodArgs);
        method.pFunction = pFunction;
        method.pDeclaringValue = pDeclaringValue;
        GetStub().methods.push_back(std::move(method));
    }

    // Adds a static method that WalkMethods() offers to the handler.
    void AddStaticMethod(std::string methodName, std::vector<SigElementType> methodArgs, ICorDebugFunction *pFunction,
                         ICorDebugValue *pDeclaringValue = nullptr)
    {
        AddMethod(true, std::move(methodName), std::move(methodArgs), pFunction, pDeclaringValue);
    }

    // Calls BinaryOperator() for a binary operator of the expression.
    [[nodiscard]] HRESULT Binary(Parser::SyntaxKind kind, std::list<EvalStackEntry> &evalStack)
    {
        return EvalStackMachine::BinaryOperator(Parser::Opcode(kind), evalStack, m_output, m_ed);
    }

    // Calls UnaryOperator() for a unary operator of the expression.
    [[nodiscard]] HRESULT Unary(Parser::SyntaxKind kind, std::list<EvalStackEntry> &evalStack)
    {
        return EvalStackMachine::UnaryOperator(Parser::Opcode(kind), evalStack, m_output, m_ed);
    }

    // Calls CoalesceExpression() for the coalesce operator of the expression.
    [[nodiscard]] HRESULT Coalesce(std::list<EvalStackEntry> &evalStack)
    {
        return EvalStackMachine::CoalesceExpression(Parser::Opcode(Parser::SyntaxKind::CoalesceExpression), evalStack,
                                                    m_output, m_ed);
    }

    // Calls SizeOfExpression() for the `sizeof` operator of the expression.
    [[nodiscard]] HRESULT SizeOf(std::list<EvalStackEntry> &evalStack)
    {
        return EvalStackMachine::SizeOfExpression(Parser::Opcode(Parser::SyntaxKind::SizeOfExpression), evalStack,
                                                  m_output, m_ed);
    }

  public:

    // The thread and the evaluation data of the handler calls, and the output of the evaluation.
    FakeThread m_thread;
    EvalData m_ed;
    std::string m_output;

    // The operands of the expressions and the values that the layers report as created results.
    FakeValue m_intValue;
    FakeValue m_intValue2;
    FakeValue m_stringValue;
    FakeValue m_stringValue2;
    FakeValue m_boolValue;
    FakeValue m_resultValue;

    // The exact types of the built-in values.
    FakeType m_intType;
    FakeType m_stringType;
    FakeType m_boolType;

    // The operator method of a user-defined operator.
    FakeFunction m_operatorFunction;
};

// -----------------------------------------------------------------------------
// Binary operators on the primitive operands
// -----------------------------------------------------------------------------

// The binary operator of two primitive operands is computed by the primitive types layer. The result replaces the left
// operand, so the entry of the left operand holds the result value, and the entry state of a consumed operand is
// cleared, since the result of an expression is neither a variable nor a literal.
TEST_F(OperatorsHandlerTest, BinaryOperatorCalculatesPrimitiveOperands)
{
    // a + b
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &leftEntry = PushIdentifier(evalStack, "a");
    leftEntry.literal = true;
    PushIdentifier(evalStack, "b");
    SetEntryValue("a", m_intValue.AsValue());
    SetEntryValue("b", m_intValue2.AsValue());
    SetRealValue(m_intValue.AsValue(), m_intValue.AsValue(), ELEMENT_TYPE_I4);
    SetRealValue(m_intValue2.AsValue(), m_intValue2.AsValue(), ELEMENT_TYPE_I4);
    GetStub().pBinaryResult = m_resultValue.AsValue();
    m_output = "sentinel";

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(&entry, &leftEntry);
    EXPECT_EQ(entry.trValue.GetPtr(), m_resultValue.AsValue());
    EXPECT_TRUE(entry.identifiers.empty());
    EXPECT_FALSE(entry.literal);
    EXPECT_FALSE(entry.editable);
    EXPECT_FALSE(entry.preventBinding);
    EXPECT_TRUE(entry.realDisplayTypeName.empty());
    EXPECT_TRUE(entry.trGenericTypeCache.empty());
    EXPECT_EQ(entry.setterData, nullptr);

    // The right entry is removed from the stack with its value, and the handler keeps no reference to the operands.
    EXPECT_EQ(m_intValue.m_refCount, 1U);
    EXPECT_EQ(m_intValue2.m_refCount, 1U);
    EXPECT_EQ(m_resultValue.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(m_resultValue.m_refCount, 1U);
}

// The state of the entry that holds the result of the operator is cleared: the identifier, the display type name, the
// generic types, the setter data and the flags of the left operand are dropped together with its value.
TEST_F(OperatorsHandlerTest, BinaryOperatorClearsTheStateOfTheLeftEntry)
{
    // a + b, where the left entry holds the state of a resolved variable.
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &leftEntry = PushValue(evalStack, m_intValue.AsValue());
    leftEntry.identifiers.emplace_back("a");
    leftEntry.realDisplayTypeName = "Ns.OldType";
    leftEntry.literal = true;
    leftEntry.editable = true;
    leftEntry.preventBinding = true;
    AddCachedType(leftEntry, &m_intType);
    leftEntry.setterData =
        std::make_unique<DNCDbg::Walkers::SetterData>(m_intValue.AsValue(), nullptr, &m_operatorFunction);
    PushValue(evalStack, m_intValue2.AsValue());
    SetRealValue(m_intValue.AsValue(), m_intValue.AsValue(), ELEMENT_TYPE_I4);
    SetRealValue(m_intValue2.AsValue(), m_intValue2.AsValue(), ELEMENT_TYPE_I4);
    GetStub().pBinaryResult = m_resultValue.AsValue();

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(&entry, &leftEntry);
    EXPECT_EQ(entry.trValue.GetPtr(), m_resultValue.AsValue());
    EXPECT_TRUE(entry.identifiers.empty());
    EXPECT_TRUE(entry.realDisplayTypeName.empty());
    EXPECT_TRUE(entry.trGenericTypeCache.empty());
    EXPECT_EQ(entry.setterData, nullptr);
    EXPECT_FALSE(entry.literal);
    EXPECT_FALSE(entry.editable);
    EXPECT_FALSE(entry.preventBinding);

    // The generic type and the setter data of the left entry are released with the state of the entry.
    EXPECT_EQ(m_intType.m_refCount, 1U);
    EXPECT_EQ(m_operatorFunction.m_refCount, 1U);
    EXPECT_EQ(m_intValue.m_refCount, 1U);
}

// The operands are resolved back to front, since the front stack entry holds the last operand, and the real value and
// the element type of every operand are read before the operator is computed.
TEST_F(OperatorsHandlerTest, BinaryOperatorResolvesOperandsBackToFront)
{
    // a + b
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "a");
    PushIdentifier(evalStack, "b");
    SetEntryValue("a", m_intValue.AsValue());
    SetEntryValue("b", m_intValue2.AsValue());
    SetRealValue(m_intValue.AsValue(), m_intValue.AsValue(), ELEMENT_TYPE_I4);
    SetRealValue(m_intValue2.AsValue(), m_intValue2.AsValue(), ELEMENT_TYPE_I4);

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.frontValueRequests.size(), 2U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "b");
    EXPECT_EQ(stub.frontValueRequests.at(0).stackSize, 2U);
    EXPECT_FALSE(stub.frontValueRequests.at(0).receivesSetterData);
    EXPECT_EQ(stub.frontValueRequests.at(1).identifier, "a");
    EXPECT_EQ(stub.frontValueRequests.at(1).stackSize, 1U);
    EXPECT_FALSE(stub.frontValueRequests.at(1).receivesSetterData);

    ASSERT_EQ(stub.realValueRequests.size(), 2U);
    EXPECT_EQ(stub.realValueRequests.at(0).pValue, m_intValue2.AsValue());
    EXPECT_TRUE(stub.realValueRequests.at(0).receivesElemType);
    EXPECT_EQ(stub.realValueRequests.at(1).pValue, m_intValue.AsValue());
    EXPECT_TRUE(stub.realValueRequests.at(1).receivesElemType);

    ASSERT_EQ(stub.binaryCalculationRequests.size(), 1U);
    EXPECT_EQ(stub.binaryCalculationRequests.at(0).kind, Parser::SyntaxKind::AddExpression);
    EXPECT_EQ(stub.binaryCalculationRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.binaryCalculationRequests.at(0).pInputValue1, m_intValue.AsValue());
    EXPECT_EQ(stub.binaryCalculationRequests.at(0).pInputValue2, m_intValue2.AsValue());
}

// The error message of a failed primitive calculation is reported to the caller, and the result entry stays empty.
TEST_F(OperatorsHandlerTest, BinaryOperatorPropagatesPrimitiveCalculationFailure)
{
    // a / b, where the division reports an error
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    PushOperand(evalStack, m_intValue2.AsValue(), ELEMENT_TYPE_I4);
    GetStub().calculateBinaryResult = E_INVALIDARG;
    GetStub().calculateBinaryMessage = "error: Division by zero";
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::DivideExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Division by zero");
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_TRUE(evalStack.front().identifiers.empty());
}

// A binary operator syntax kind that the stack program never routes to the handler has no operator method and no
// operator symbol, so the handler rejects the opcode without computing anything.
TEST_F(OperatorsHandlerTest, BinaryOperatorFailsForSyntaxKindWithoutOperator)
{
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    PushOperand(evalStack, m_intValue2.AsValue(), ELEMENT_TYPE_I4);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::IdentifierName, evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_TRUE(GetStub().binaryCalculationRequests.empty());

    // The operands are already consumed when the operator is rejected.
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// A binary operator fails when the value of the right operand cannot be resolved; the operands stay on the stack and
// the message of the resolution is reported to the caller.
TEST_F(OperatorsHandlerTest, BinaryOperatorFailsWhenRightOperandIsNotResolved)
{
    // a + missing
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "a");
    PushIdentifier(evalStack, "missing");
    SetEntryValue("a", m_intValue.AsValue());
    GetStub().frontValueMessage = "error: The name 'missing' does not exist in the current context";
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_FAIL);
    EXPECT_EQ(m_output, "error: The name 'missing' does not exist in the current context");
    ASSERT_EQ(evalStack.size(), 2U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"missing"}));
    EXPECT_EQ(evalStack.back().identifiers, std::vector<std::string>({"a"}));
    EXPECT_TRUE(GetStub().realValueRequests.empty());
    EXPECT_TRUE(GetStub().binaryCalculationRequests.empty());
}

// A binary operator fails when the value of the left operand cannot be resolved; the right operand is already
// consumed, and the left entry keeps the identifiers that the resolution failed on.
TEST_F(OperatorsHandlerTest, BinaryOperatorFailsWhenLeftOperandIsNotResolved)
{
    // missing + b
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "missing");
    PushIdentifier(evalStack, "b");
    SetEntryValue("b", m_intValue2.AsValue());
    SetRealValue(m_intValue2.AsValue(), m_intValue2.AsValue(), ELEMENT_TYPE_I4);
    GetStub().frontValueMessage = "error: The name 'missing' does not exist in the current context";
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_FAIL);
    EXPECT_EQ(m_output, "error: The name 'missing' does not exist in the current context");
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"missing"}));

    // The real value of the right operand is read before the left operand is resolved.
    ASSERT_EQ(GetStub().realValueRequests.size(), 1U);
    EXPECT_EQ(GetStub().realValueRequests.at(0).pValue, m_intValue2.AsValue());
    EXPECT_TRUE(GetStub().binaryCalculationRequests.empty());
}

// A binary operator fails when the real value of the right operand cannot be read; the right operand is already
// consumed and the left operand stays on the stack.
TEST_F(OperatorsHandlerTest, BinaryOperatorFailsWhenRightRealValueIsNotResolved)
{
    // a + b, where the real value of `b` cannot be read
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "a");
    PushIdentifier(evalStack, "b");
    SetEntryValue("a", m_intValue.AsValue());
    SetEntryValue("b", m_intValue2.AsValue());
    SetRealValue(m_intValue2.AsValue(), nullptr, ELEMENT_TYPE_I4, E_FAIL);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"a"}));
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_EQ(GetStub().realValueRequests.size(), 1U);
    EXPECT_TRUE(GetStub().binaryCalculationRequests.empty());
}

// A binary operator fails when the real value of the left operand cannot be read; the entry of the left operand is
// already cleared for the result and stays empty.
TEST_F(OperatorsHandlerTest, BinaryOperatorFailsWhenLeftRealValueIsNotResolved)
{
    // a + b, where the real value of `a` cannot be read
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "a");
    PushIdentifier(evalStack, "b");
    SetEntryValue("a", m_intValue.AsValue());
    SetEntryValue("b", m_intValue2.AsValue());
    SetRealValue(m_intValue2.AsValue(), m_intValue2.AsValue(), ELEMENT_TYPE_I4);
    SetRealValue(m_intValue.AsValue(), nullptr, ELEMENT_TYPE_I4, E_INVALIDARG);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "sentinel");
    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_TRUE(entry.identifiers.empty());
    EXPECT_FALSE(entry.editable);
    EXPECT_EQ(entry.trValue.GetPtr(), nullptr);

    ASSERT_EQ(GetStub().realValueRequests.size(), 2U);
    EXPECT_EQ(GetStub().realValueRequests.at(1).pValue, m_intValue.AsValue());
    EXPECT_TRUE(GetStub().binaryCalculationRequests.empty());
}

// -----------------------------------------------------------------------------
// Binary operators on the string operands
// -----------------------------------------------------------------------------

// The operands of the string concatenation are read from the debuggee through the dereference of the string
// references and the value printer, and the concatenated text is created by the evaluation exec helpers.
TEST_F(OperatorsHandlerTest, BinaryOperatorConcatenatesStrings)
{
    // s1 + s2
    FakeValue stringObject1;
    FakeValue stringObject2;
    FakeValue createdString;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    PushOperand(evalStack, m_stringValue2.AsValue(), ELEMENT_TYPE_STRING);
    SetDereference(m_stringValue.AsValue(), stringObject1.AsValue());
    SetStringPrint(stringObject1.AsValue(), "abc");
    SetDereference(m_stringValue2.AsValue(), stringObject2.AsValue());
    SetStringPrint(stringObject2.AsValue(), "def");
    GetStub().pStringValue = createdString.AsValue();
    m_output = "sentinel";

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    const OperatorsStub &stub = GetStub();
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
    ASSERT_EQ(stub.dereferenceRequests.size(), 2U);
    EXPECT_EQ(stub.dereferenceRequests.at(0), m_stringValue.AsValue());
    EXPECT_EQ(stub.dereferenceRequests.at(1), m_stringValue2.AsValue());
    ASSERT_EQ(stub.printStringValueRequests.size(), 2U);
    EXPECT_EQ(stub.printStringValueRequests.at(0), stringObject1.AsValue());
    EXPECT_EQ(stub.printStringValueRequests.at(1), stringObject2.AsValue());
    ASSERT_EQ(stub.createStringRequests.size(), 1U);
    EXPECT_EQ(stub.createStringRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.createStringRequests.at(0).value, "abcdef");

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), createdString.AsValue());
    EXPECT_EQ(createdString.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(createdString.m_refCount, 1U);
}

// The concatenation of a string and a primitive operand reads the text of the primitive operand through the primitive
// types layer, and the text of both operands is concatenated in the source order.
TEST_F(OperatorsHandlerTest, BinaryOperatorConcatenatesStringAndPrimitive)
{
    // s + n
    FakeValue stringObject;
    FakeValue createdString;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    SetDereference(m_stringValue.AsValue(), stringObject.AsValue());
    SetStringPrint(stringObject.AsValue(), "n=");
    GetStub().primitiveValues[m_intValue.AsValue()] = PrimitiveValue{printedIntegerValue};
    GetStub().primitiveTexts[PrimitiveValue{printedIntegerValue}] = "5";
    GetStub().pStringValue = createdString.AsValue();

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.primitiveDataRequests.size(), 1U);
    EXPECT_EQ(stub.primitiveDataRequests.at(0).pValue, m_intValue.AsValue());
    ASSERT_EQ(stub.toStringRequests.size(), 1U);
    EXPECT_EQ(stub.toStringRequests.at(0), PrimitiveValue{printedIntegerValue});
    ASSERT_EQ(stub.dereferenceRequests.size(), 1U);
    EXPECT_EQ(stub.dereferenceRequests.at(0), m_stringValue.AsValue());
    ASSERT_EQ(stub.createStringRequests.size(), 1U);
    EXPECT_EQ(stub.createStringRequests.at(0).value, "n=5");
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), createdString.AsValue());
}

// The concatenation of a primitive operand and a string operand reads the text of the primitive operand through the
// primitive types layer as well, and the text of both operands is concatenated in the source order.
TEST_F(OperatorsHandlerTest, BinaryOperatorConcatenatesPrimitiveAndString)
{
    // n + s
    FakeValue stringObject;
    FakeValue createdString;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    GetStub().primitiveValues[m_intValue.AsValue()] = PrimitiveValue{printedIntegerValue};
    GetStub().primitiveTexts[PrimitiveValue{printedIntegerValue}] = "5";
    SetDereference(m_stringValue.AsValue(), stringObject.AsValue());
    SetStringPrint(stringObject.AsValue(), "n");
    GetStub().pStringValue = createdString.AsValue();

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.primitiveDataRequests.size(), 1U);
    EXPECT_EQ(stub.primitiveDataRequests.at(0).pValue, m_intValue.AsValue());
    ASSERT_EQ(stub.createStringRequests.size(), 1U);
    EXPECT_EQ(stub.createStringRequests.at(0).value, "5n");
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), createdString.AsValue());
}

// A null string operand contributes an empty text to the concatenation and is not printed, so only the other operand is
// read from the debuggee. Two null string operands concatenate into an empty string.
TEST_F(OperatorsHandlerTest, BinaryOperatorTreatsNullStringAsEmpty)
{
    // nullString + s
    FakeValue stringObject;
    FakeValue createdString;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    PushOperand(evalStack, m_stringValue2.AsValue(), ELEMENT_TYPE_STRING);
    SetDereference(m_stringValue.AsValue(), nullptr, TRUE);
    SetDereference(m_stringValue2.AsValue(), stringObject.AsValue());
    SetStringPrint(stringObject.AsValue(), "abc");
    GetStub().pStringValue = createdString.AsValue();

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.printStringValueRequests.size(), 1U);
    EXPECT_EQ(stub.printStringValueRequests.at(0), stringObject.AsValue());
    ASSERT_EQ(stub.createStringRequests.size(), 1U);
    EXPECT_EQ(stub.createStringRequests.at(0).value, "abc");

    // nullString + nullString
    GetStub() = OperatorsStub{};
    evalStack.clear();
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    PushOperand(evalStack, m_stringValue2.AsValue(), ELEMENT_TYPE_STRING);
    SetDereference(m_stringValue.AsValue(), nullptr, TRUE);
    SetDereference(m_stringValue2.AsValue(), nullptr, TRUE);
    GetStub().pStringValue = createdString.AsValue();

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);
    EXPECT_TRUE(GetStub().printStringValueRequests.empty());
    ASSERT_EQ(GetStub().createStringRequests.size(), 1U);
    EXPECT_EQ(GetStub().createStringRequests.at(0).value, "");
}

// The equality and inequality operators compare the contents of two strings and create the boolean result through the
// primitive types layer, without creating a string.
TEST_F(OperatorsHandlerTest, BinaryOperatorComparesStrings)
{
    struct CompareCase
    {
        std::string_view leftText;
        std::string_view rightText;
        Parser::SyntaxKind kind;
        bool expected;
    };

    constexpr std::array compareCases{
        CompareCase{"abc", "abc", Parser::SyntaxKind::EqualsExpression, true},
        CompareCase{"abc", "def", Parser::SyntaxKind::EqualsExpression, false},
        CompareCase{"abc", "abc", Parser::SyntaxKind::NotEqualsExpression, false},
        CompareCase{"abc", "def", Parser::SyntaxKind::NotEqualsExpression, true},
    };

    for (const CompareCase &compareCase : compareCases)
    {
        GetStub() = OperatorsStub{};
        FakeValue stringObject1;
        FakeValue stringObject2;
        std::list<EvalStackEntry> evalStack;
        PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
        PushOperand(evalStack, m_stringValue2.AsValue(), ELEMENT_TYPE_STRING);
        SetDereference(m_stringValue.AsValue(), stringObject1.AsValue());
        SetStringPrint(stringObject1.AsValue(), std::string(compareCase.leftText));
        SetDereference(m_stringValue2.AsValue(), stringObject2.AsValue());
        SetStringPrint(stringObject2.AsValue(), std::string(compareCase.rightText));
        GetStub().pPrimitiveValue = m_boolValue.AsValue();

        ASSERT_EQ(Binary(compareCase.kind, evalStack), S_OK)
            << compareCase.leftText << " and " << compareCase.rightText;

        const OperatorsStub &stub = GetStub();
        EXPECT_TRUE(stub.createStringRequests.empty());
        EXPECT_TRUE(stub.binaryCalculationRequests.empty());
        ASSERT_EQ(stub.primitiveValueCreationRequests.size(), 1U);
        EXPECT_EQ(stub.primitiveValueCreationRequests.at(0).pThread, &m_thread);
        ASSERT_TRUE(std::holds_alternative<bool>(stub.primitiveValueCreationRequests.at(0).value));
        EXPECT_EQ(std::get<bool>(stub.primitiveValueCreationRequests.at(0).value), compareCase.expected);

        ASSERT_EQ(evalStack.size(), 1U);
        EXPECT_EQ(evalStack.front().trValue.GetPtr(), m_boolValue.AsValue());
    }
}

// A null string operand of the equality operators contributes an empty text as well, so the comparison reports the
// equality of the other operand with an empty string, and two null string operands are equal.
TEST_F(OperatorsHandlerTest, BinaryOperatorComparesNullStrings)
{
    struct CompareCase
    {
        bool leftNull;
        bool rightNull;
        Parser::SyntaxKind kind;
        bool expected;
    };

    constexpr std::array compareCases{
        CompareCase{true, false, Parser::SyntaxKind::EqualsExpression, false},
        CompareCase{false, true, Parser::SyntaxKind::NotEqualsExpression, true},
        CompareCase{true, true, Parser::SyntaxKind::EqualsExpression, true},
    };

    for (const CompareCase &compareCase : compareCases)
    {
        GetStub() = OperatorsStub{};
        FakeValue stringObject;
        std::list<EvalStackEntry> evalStack;
        PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
        PushOperand(evalStack, m_stringValue2.AsValue(), ELEMENT_TYPE_STRING);
        SetDereference(m_stringValue.AsValue(), compareCase.leftNull ? nullptr : stringObject.AsValue(),
                       compareCase.leftNull ? TRUE : FALSE);
        SetDereference(m_stringValue2.AsValue(), compareCase.rightNull ? nullptr : stringObject.AsValue(),
                       compareCase.rightNull ? TRUE : FALSE);
        SetStringPrint(stringObject.AsValue(), "abc");
        GetStub().pPrimitiveValue = m_boolValue.AsValue();

        ASSERT_EQ(Binary(compareCase.kind, evalStack), S_OK);

        const OperatorsStub &stub = GetStub();
        EXPECT_TRUE(stub.createStringRequests.empty());
        EXPECT_TRUE(stub.binaryCalculationRequests.empty());
        // A null operand is not printed, so only the non-null operands are read from the debuggee.
        ASSERT_EQ(stub.printStringValueRequests.size(),
                  (compareCase.leftNull ? 0U : 1U) + (compareCase.rightNull ? 0U : 1U));
        ASSERT_EQ(stub.primitiveValueCreationRequests.size(), 1U);
        ASSERT_TRUE(std::holds_alternative<bool>(stub.primitiveValueCreationRequests.at(0).value));
        EXPECT_EQ(std::get<bool>(stub.primitiveValueCreationRequests.at(0).value), compareCase.expected);

        ASSERT_EQ(evalStack.size(), 1U);
        EXPECT_EQ(evalStack.front().trValue.GetPtr(), m_boolValue.AsValue());
    }
}

// A relational operator of two strings is not valid, so the handler reports the operator as not applicable to the
// operands without reading the string contents, and the result entry stays empty.
TEST_F(OperatorsHandlerTest, BinaryOperatorRejectsRelationalOperatorOnStrings)
{
    // s1 < s2
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    PushOperand(evalStack, m_stringValue2.AsValue(), ELEMENT_TYPE_STRING);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::LessThanExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '<' cannot be applied to operands of type 'string' and 'string'");
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    EXPECT_TRUE(GetStub().createStringRequests.empty());
    EXPECT_TRUE(GetStub().primitiveValueCreationRequests.empty());
    EXPECT_TRUE(GetStub().binaryCalculationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// An arithmetic operator of a primitive operand and a string operand is not valid either, so the handler reports the
// operator as not applicable to the operands, naming both types in the source order.
TEST_F(OperatorsHandlerTest, BinaryOperatorRejectsArithmeticOperatorOnPrimitiveAndString)
{
    // n - s
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::SubtractExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '-' cannot be applied to operands of type 'int' and 'string'");
    EXPECT_TRUE(GetStub().primitiveDataRequests.empty());
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    EXPECT_TRUE(GetStub().binaryCalculationRequests.empty());
}

// An equality operator of a string operand and a primitive operand is not valid either, so the handler reports the
// operator as not applicable to the operands without reading the string contents.
TEST_F(OperatorsHandlerTest, BinaryOperatorRejectsEqualityOperatorOnStringAndPrimitive)
{
    // s == n
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::EqualsExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '==' cannot be applied to operands of type 'string' and 'int'");
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    EXPECT_TRUE(GetStub().primitiveDataRequests.empty());
    EXPECT_TRUE(GetStub().primitiveValueCreationRequests.empty());
    EXPECT_TRUE(GetStub().binaryCalculationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// A string operand of a logical operator is not convertible to bool, so the handler reports the conversion error for
// the left operand, the same way as the primitive types layer reports it for a primitive left operand.
TEST_F(OperatorsHandlerTest, BinaryOperatorReportsConversionErrorForLogicalOperatorOnString)
{
    constexpr std::array logicalKinds{Parser::SyntaxKind::LogicalAndExpression,
                                      Parser::SyntaxKind::LogicalOrExpression};

    for (const Parser::SyntaxKind kind : logicalKinds)
    {
        GetStub() = OperatorsStub{};
        // s && b or s || b
        std::list<EvalStackEntry> evalStack;
        PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
        PushOperand(evalStack, m_boolValue.AsValue(), ELEMENT_TYPE_BOOLEAN);
        m_output = "sentinel";

        EXPECT_EQ(Binary(kind, evalStack), E_INVALIDARG);
        EXPECT_EQ(m_output, "error: Cannot implicitly convert type 'string' to 'bool'");
        EXPECT_TRUE(GetStub().dereferenceRequests.empty());
        EXPECT_TRUE(GetStub().primitiveDataRequests.empty());
        EXPECT_TRUE(GetStub().binaryCalculationRequests.empty());
    }
}

// A primitive left operand of a logical operator with a string right operand is not convertible to bool either, so the
// handler reports the conversion error for the left operand.
TEST_F(OperatorsHandlerTest, BinaryOperatorReportsConversionErrorForLogicalOperatorOnPrimitiveAndString)
{
    // n && s
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::LogicalAndExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Cannot implicitly convert type 'int' to 'bool'");
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    EXPECT_TRUE(GetStub().primitiveDataRequests.empty());
    EXPECT_TRUE(GetStub().binaryCalculationRequests.empty());
}

// A boolean left operand of a logical operator with a string right operand is already a bool, so the operand cannot be
// converted and the handler reports the operator as not applicable to the operands.
TEST_F(OperatorsHandlerTest, BinaryOperatorReportsOperatorErrorForLogicalOperatorOnBooleanAndString)
{
    // b && s
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_boolValue.AsValue(), ELEMENT_TYPE_BOOLEAN);
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::LogicalAndExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '&&' cannot be applied to operands of type 'bool' and 'string'");
    EXPECT_TRUE(GetStub().binaryCalculationRequests.empty());
}

// The concatenation fails when a string operand cannot be dereferenced, and the other operand is not read after the
// failure.
TEST_F(OperatorsHandlerTest, BinaryOperatorFailsWhenStringCannotBeDereferenced)
{
    // s1 + s2, where the first string cannot be dereferenced
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    PushOperand(evalStack, m_stringValue2.AsValue(), ELEMENT_TYPE_STRING);
    SetDereference(m_stringValue.AsValue(), nullptr, FALSE, E_ACCESSDENIED);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_ACCESSDENIED);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(GetStub().dereferenceRequests.size(), 1U);
    EXPECT_TRUE(GetStub().printStringValueRequests.empty());
    EXPECT_TRUE(GetStub().createStringRequests.empty());
}

// The concatenation fails when the text of a string operand cannot be printed, and the result string is not created.
TEST_F(OperatorsHandlerTest, BinaryOperatorFailsWhenStringCannotBePrinted)
{
    // s1 + s2, where the text of the second string cannot be printed
    FakeValue stringObject1;
    FakeValue stringObject2;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    PushOperand(evalStack, m_stringValue2.AsValue(), ELEMENT_TYPE_STRING);
    SetDereference(m_stringValue.AsValue(), stringObject1.AsValue());
    SetStringPrint(stringObject1.AsValue(), "abc");
    SetDereference(m_stringValue2.AsValue(), stringObject2.AsValue());
    SetStringPrint(stringObject2.AsValue(), std::string(), E_FAIL);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(GetStub().printStringValueRequests.size(), 2U);
    EXPECT_TRUE(GetStub().createStringRequests.empty());
}

// The concatenation fails when the result string cannot be created, and the result entry stays empty.
TEST_F(OperatorsHandlerTest, BinaryOperatorFailsWhenStringCreationFails)
{
    // s1 + s2, where the creation of the result string fails
    FakeValue stringObject1;
    FakeValue stringObject2;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    PushOperand(evalStack, m_stringValue2.AsValue(), ELEMENT_TYPE_STRING);
    SetDereference(m_stringValue.AsValue(), stringObject1.AsValue());
    SetStringPrint(stringObject1.AsValue(), "abc");
    SetDereference(m_stringValue2.AsValue(), stringObject2.AsValue());
    SetStringPrint(stringObject2.AsValue(), "def");
    GetStub().createStringResult = E_OUTOFMEMORY;

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_OUTOFMEMORY);
    ASSERT_EQ(GetStub().createStringRequests.size(), 1U);
    EXPECT_EQ(GetStub().createStringRequests.at(0).value, "abcdef");
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// The string comparison fails when the boolean result cannot be created, and the result entry stays empty.
TEST_F(OperatorsHandlerTest, BinaryOperatorFailsWhenComparisonResultCreationFails)
{
    // s1 == s2, where the creation of the boolean result fails
    FakeValue stringObject1;
    FakeValue stringObject2;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    PushOperand(evalStack, m_stringValue2.AsValue(), ELEMENT_TYPE_STRING);
    SetDereference(m_stringValue.AsValue(), stringObject1.AsValue());
    SetStringPrint(stringObject1.AsValue(), "abc");
    SetDereference(m_stringValue2.AsValue(), stringObject2.AsValue());
    SetStringPrint(stringObject2.AsValue(), "abc");
    GetStub().createICorValueResult = E_OUTOFMEMORY;

    EXPECT_EQ(Binary(Parser::SyntaxKind::EqualsExpression, evalStack), E_OUTOFMEMORY);
    ASSERT_EQ(GetStub().primitiveValueCreationRequests.size(), 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// The concatenation fails when the primitive data of a primitive operand cannot be read, and the other operand is not
// read after the failure.
TEST_F(OperatorsHandlerTest, BinaryOperatorFailsWhenPrimitiveDataCannotBeRead)
{
    // s + n, where the primitive data of `n` cannot be read
    FakeValue stringObject;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    SetDereference(m_stringValue.AsValue(), stringObject.AsValue());
    SetStringPrint(stringObject.AsValue(), "n=");

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_FAIL);
    EXPECT_EQ(GetStub().primitiveDataRequests.size(), 1U);
    EXPECT_TRUE(GetStub().toStringRequests.empty());
    EXPECT_TRUE(GetStub().createStringRequests.empty());
}

// -----------------------------------------------------------------------------
// Binary operators on the class and structure operands
// -----------------------------------------------------------------------------

// A binary operator of two operands of the same structure type is the user-defined operator of the structure: the
// handler reads the argument data of both operands, walks the methods of the left operand for the static operator
// method with the matching name and arguments, and calls the method with the operands in the source order.
TEST_F(OperatorsHandlerTest, BinaryOperatorCallsUserDefinedOperator)
{
    // s + s, where `s` is a structure that declares the `op_Addition` operator
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};

    FakeValue structureValue;
    FakeValue structureValue2;
    FakeValue resultValue;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, structureValue2.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue2.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    AddStaticMethod("op_Addition", {structureArg, structureArg}, &m_operatorFunction);
    GetStub().pCallResult = resultValue.AsValue();
    m_output = "sentinel";

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.argDataRequests.size(), 2U);
    EXPECT_EQ(stub.argDataRequests.at(0), structureValue.AsValue());
    EXPECT_EQ(stub.argDataRequests.at(1), structureValue2.AsValue());
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).pInputValue, structureValue.AsValue());
    EXPECT_TRUE(stub.walkMethodsRequests.at(0).walkBaseType);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);

    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_operatorFunction));
    EXPECT_EQ(stub.callFunctionRequests.at(0).argsValueCount, 2U);
    ASSERT_EQ(stub.callFunctionRequests.at(0).argValues.size(), 2U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(0), structureValue.AsValue());
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(1), structureValue2.AsValue());
    EXPECT_EQ(stub.callFunctionRequests.at(0).specifier, FormatSpecifier::HexadecimalInteger);
    EXPECT_TRUE(stub.castRequests.empty());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), resultValue.AsValue());
    EXPECT_EQ(m_operatorFunction.m_refCount, 1U);
}

// The user-defined operator of a primitive operand and a structure operand is the operator of the structure, which
// the handler walks as the base of the operator call.
TEST_F(OperatorsHandlerTest, BinaryOperatorCallsUserDefinedOperatorOfTheStructureOperand)
{
    // n + s, where the operator is declared by the structure
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType intArg{ELEMENT_TYPE_I4, std::string()};
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};

    FakeValue structureValue;
    FakeValue resultValue;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(m_intValue.AsValue(), std::string(), ELEMENT_TYPE_I4);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    AddStaticMethod("op_Addition", {intArg, structureArg}, &m_operatorFunction);
    GetStub().pCallResult = resultValue.AsValue();

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.argDataRequests.size(), 2U);
    EXPECT_EQ(stub.argDataRequests.at(0), m_intValue.AsValue());
    EXPECT_EQ(stub.argDataRequests.at(1), structureValue.AsValue());

    // The operator is looked for in the structure, since the first operand is a primitive type.
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).pInputValue, structureValue.AsValue());
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);

    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_operatorFunction));
    ASSERT_EQ(stub.callFunctionRequests.at(0).argValues.size(), 2U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(0), m_intValue.AsValue());
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(1), structureValue.AsValue());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), resultValue.AsValue());
}

// A binary operator of two operands of different types is the user-defined operator of the operand that declares it:
// the methods of the first operand are walked first and, since the first operand declares no operator, the methods of
// the second operand are walked and its operator is called with the operands in the source order.
TEST_F(OperatorsHandlerTest, BinaryOperatorCallsUserDefinedOperatorOfTheSecondOperand)
{
    // s + c, where `s` is a structure without an operator and `c` is a reference of the class `Ns.MyClass` that
    // declares the `op_Addition` operator
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass structureTypeClass;
    FakeType structureType;
    const std::string structureTypeName(
        DeclareStructureType(structureType, structureTypeClass, module, metadataImport));
    FakeClass classTypeClass;
    FakeType classType;
    const std::string classTypeName(DeclareClassType(classType, classTypeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, structureTypeName};
    const SigElementType classArg{ELEMENT_TYPE_CLASS, classTypeName};

    FakeValue structureValue;
    FakeValue classValue;
    FakeValue resultValue;
    structureValue.pExactType = &structureType;
    classValue.pExactType = &classType;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, classValue.AsValue(), ELEMENT_TYPE_CLASS);
    SetArgData(structureValue.AsValue(), structureTypeName, ELEMENT_TYPE_VALUETYPE);
    SetArgData(classValue.AsValue(), classTypeName, ELEMENT_TYPE_CLASS);
    AddStaticMethod("op_Addition", {structureArg, classArg}, &m_operatorFunction, classValue.AsValue());
    GetStub().pCallResult = resultValue.AsValue();
    m_output = "sentinel";

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    const OperatorsStub &stub = GetStub();
    // The methods of the structure are walked for every attempt of its operator lookup, and the methods of the class
    // are walked for the operator lookup of the class, which finds the operator.
    ASSERT_EQ(stub.walkMethodsRequests.size(), 4U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).pInputValue, structureValue.AsValue());
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 0U);
    EXPECT_EQ(stub.walkMethodsRequests.at(1).pInputValue, structureValue.AsValue());
    EXPECT_EQ(stub.walkMethodsRequests.at(1).callbackCalls, 0U);
    EXPECT_EQ(stub.walkMethodsRequests.at(2).pInputValue, structureValue.AsValue());
    EXPECT_EQ(stub.walkMethodsRequests.at(2).callbackCalls, 0U);
    EXPECT_EQ(stub.walkMethodsRequests.at(3).pInputValue, classValue.AsValue());
    EXPECT_EQ(stub.walkMethodsRequests.at(3).callbackCalls, 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(3).getFunctionCalls, 1U);
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_operatorFunction));
    ASSERT_EQ(stub.callFunctionRequests.at(0).argValues.size(), 2U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(0), structureValue.AsValue());
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(1), classValue.AsValue());
    EXPECT_TRUE(stub.castRequests.empty());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), resultValue.AsValue());
}

// A binary operator of two operands of the same class type is the user-defined operator of the class: the handler
// reads the argument data of both operands, walks the methods of the left operand and calls the operator method with
// the operands in the source order.
TEST_F(OperatorsHandlerTest, BinaryOperatorCallsUserDefinedOperatorOfClassOperand)
{
    // a == b, where `a` and `b` are references of the class `Ns.MyClass` that declares the `op_Equality` operator
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareClassType(type, typeClass, module, metadataImport));
    const SigElementType classArg{ELEMENT_TYPE_CLASS, metadataTypeName};

    FakeValue classValue;
    FakeValue classValue2;
    FakeValue resultValue;
    classValue.pExactType = &type;
    classValue2.pExactType = &type;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, classValue.AsValue(), ELEMENT_TYPE_CLASS);
    PushOperand(evalStack, classValue2.AsValue(), ELEMENT_TYPE_CLASS);
    SetArgData(classValue.AsValue(), metadataTypeName, ELEMENT_TYPE_CLASS);
    SetArgData(classValue2.AsValue(), metadataTypeName, ELEMENT_TYPE_CLASS);
    AddStaticMethod("op_Equality", {classArg, classArg}, &m_operatorFunction);
    GetStub().pCallResult = resultValue.AsValue();
    m_output = "sentinel";

    ASSERT_EQ(Binary(Parser::SyntaxKind::EqualsExpression, evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).pInputValue, classValue.AsValue());
    EXPECT_TRUE(stub.walkMethodsRequests.at(0).walkBaseType);
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_operatorFunction));
    ASSERT_EQ(stub.callFunctionRequests.at(0).argValues.size(), 2U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(0), classValue.AsValue());
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(1), classValue2.AsValue());
    EXPECT_TRUE(stub.castRequests.empty());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), resultValue.AsValue());
}

// The walk of the operator methods skips the methods that do not match the operator: an instance method, another
// operator, a method with another argument count and a method with another argument type are all passed over, and
// only the matching operator is called.
TEST_F(OperatorsHandlerTest, BinaryOperatorWalksPastMethodsThatDoNotMatch)
{
    // s + s, where the matching operator is the last method of the structure
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};
    const SigElementType intArg{ELEMENT_TYPE_I4, std::string()};

    FakeValue structureValue;
    FakeValue structureValue2;
    FakeValue resultValue;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, structureValue2.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue2.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    AddMethod(false, "op_Addition", {structureArg, structureArg}, &m_operatorFunction);
    AddStaticMethod("op_Subtraction", {structureArg, structureArg}, &m_operatorFunction);
    AddStaticMethod("op_Addition", {structureArg}, &m_operatorFunction);
    AddStaticMethod("op_Addition", {structureArg, intArg}, &m_operatorFunction);
    AddStaticMethod("op_Addition", {structureArg, structureArg}, &m_operatorFunction);
    GetStub().pCallResult = resultValue.AsValue();

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 5U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_operatorFunction));
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), resultValue.AsValue());
}

// The walk of the operator methods matches the metadata name of the operand types as well: an operator whose
// arguments have the same element type but another metadata type name is not the operator of the operands, so the
// handler passes over it and reports the operator as not applicable to the operands.
TEST_F(OperatorsHandlerTest, BinaryOperatorSkipsOperatorOfAnotherType)
{
    // s + s, where the structure declares the operator of another structure type
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType otherStructureArg{ELEMENT_TYPE_VALUETYPE, "Ns.OtherStruct"};

    FakeValue structureValue;
    FakeValue structureValue2;
    structureValue.pExactType = &type;
    structureValue2.pExactType = &type;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, structureValue2.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue2.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    AddStaticMethod("op_Addition", {otherStructureArg, otherStructureArg}, &m_operatorFunction);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '+' cannot be applied to operands of type 'Ns.MyStruct' and 'Ns.MyStruct'");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.argDataRequests.size(), 4U);
    // The operator is looked for in both operands and in every attempt of its lookup, and the matching method of the
    // other structure type is passed over by each of them.
    ASSERT_EQ(stub.walkMethodsRequests.size(), 6U);
    for (const OperatorsStub::WalkMethodsRequest &walkRequest : stub.walkMethodsRequests)
    {
        EXPECT_EQ(walkRequest.callbackCalls, 1U);
        EXPECT_EQ(walkRequest.getFunctionCalls, 0U);
    }
    EXPECT_TRUE(stub.castRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// The operator of a structure with an operand of another type converts the operand: the conversion declared by the
// structure is tried first, and the converted value is passed as the second argument of the operator, while the
// operands of the stack stay unchanged.
TEST_F(OperatorsHandlerTest, BinaryOperatorConvertsSecondOperandWithBaseTypeConversion)
{
    // s + n, where the structure converts an integer to itself
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};

    FakeValue structureValue;
    FakeValue convertedValue;
    FakeValue resultValue;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetArgData(m_intValue.AsValue(), std::string(), ELEMENT_TYPE_I4);
    AddStaticMethod("op_Addition", {structureArg, structureArg}, &m_operatorFunction);
    SetCast(structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE, metadataTypeName, m_intValue.AsValue(),
            convertedValue.AsValue());
    SetRealValue(convertedValue.AsValue(), convertedValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    GetStub().pCallResult = resultValue.AsValue();

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.castRequests.size(), 1U);
    EXPECT_EQ(stub.castRequests.at(0).opName, "op_Implicit");
    EXPECT_EQ(stub.castRequests.at(0).pValue, structureValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(0).elemRetType, ELEMENT_TYPE_VALUETYPE);
    EXPECT_EQ(stub.castRequests.at(0).typeRetName, metadataTypeName);
    EXPECT_EQ(stub.castRequests.at(0).pTypeValue, m_intValue.AsValue());

    // The converted value replaces the second operand of the call, and its element type is not read.
    ASSERT_EQ(stub.realValueRequests.size(), 3U);
    EXPECT_EQ(stub.realValueRequests.at(2).pValue, convertedValue.AsValue());
    EXPECT_FALSE(stub.realValueRequests.at(2).receivesElemType);
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    ASSERT_EQ(stub.callFunctionRequests.at(0).argValues.size(), 2U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(0), structureValue.AsValue());
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(1), convertedValue.AsValue());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), resultValue.AsValue());
}

// A structure that declares no conversion of the second operand falls back to the conversion declared by the type of
// the operand: the first conversion fails, and the second one converts the operand.
TEST_F(OperatorsHandlerTest, BinaryOperatorConvertsSecondOperandWithOperandTypeConversion)
{
    // s + n, where the integer operand declares the conversion to the structure
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};

    FakeValue structureValue;
    FakeValue convertedValue;
    FakeValue resultValue;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetArgData(m_intValue.AsValue(), std::string(), ELEMENT_TYPE_I4);
    AddStaticMethod("op_Addition", {structureArg, structureArg}, &m_operatorFunction);
    SetCast(m_intValue.AsValue(), ELEMENT_TYPE_VALUETYPE, metadataTypeName, m_intValue.AsValue(),
            convertedValue.AsValue());
    SetRealValue(convertedValue.AsValue(), convertedValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    GetStub().pCallResult = resultValue.AsValue();

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.castRequests.size(), 2U);
    EXPECT_EQ(stub.castRequests.at(0).pValue, structureValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(1).pValue, m_intValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(1).pTypeValue, m_intValue.AsValue());
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(0), structureValue.AsValue());
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(1), convertedValue.AsValue());
}

// The operator of a structure with a primitive first operand converts the first operand: the conversion declared by
// the type of the operand is tried first, and the converted value is passed as the first argument of the operator.
TEST_F(OperatorsHandlerTest, BinaryOperatorConvertsFirstOperandWithOperandTypeConversion)
{
    // n + s, where the integer operand declares the conversion to the structure
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};

    FakeValue structureValue;
    FakeValue convertedValue;
    FakeValue resultValue;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(m_intValue.AsValue(), std::string(), ELEMENT_TYPE_I4);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    AddStaticMethod("op_Addition", {structureArg, structureArg}, &m_operatorFunction);
    SetCast(m_intValue.AsValue(), ELEMENT_TYPE_VALUETYPE, metadataTypeName, m_intValue.AsValue(),
            convertedValue.AsValue());
    SetRealValue(convertedValue.AsValue(), convertedValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    GetStub().pCallResult = resultValue.AsValue();

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.castRequests.size(), 1U);
    EXPECT_EQ(stub.castRequests.at(0).pValue, m_intValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(0).elemRetType, ELEMENT_TYPE_VALUETYPE);
    EXPECT_EQ(stub.castRequests.at(0).typeRetName, metadataTypeName);
    EXPECT_EQ(stub.castRequests.at(0).pTypeValue, m_intValue.AsValue());
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    ASSERT_EQ(stub.callFunctionRequests.at(0).argValues.size(), 2U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(0), convertedValue.AsValue());
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(1), structureValue.AsValue());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), resultValue.AsValue());
}

// The operator of a structure with a primitive first operand converts the first operand with the conversion declared
// by the structure when the type of the operand declares no conversion of its own: the first conversion fails, and
// the second one converts the operand, which is passed as the first argument of the operator.
TEST_F(OperatorsHandlerTest, BinaryOperatorConvertsFirstOperandWithBaseTypeConversion)
{
    // n + s, where the structure declares the conversion of the integer to the structure
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};

    FakeValue structureValue;
    FakeValue convertedValue;
    FakeValue resultValue;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(m_intValue.AsValue(), std::string(), ELEMENT_TYPE_I4);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    AddStaticMethod("op_Addition", {structureArg, structureArg}, &m_operatorFunction);
    SetCast(structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE, metadataTypeName, m_intValue.AsValue(),
            convertedValue.AsValue());
    SetRealValue(convertedValue.AsValue(), convertedValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    GetStub().pCallResult = resultValue.AsValue();

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.castRequests.size(), 2U);
    EXPECT_EQ(stub.castRequests.at(0).pValue, m_intValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(1).pValue, structureValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(1).pTypeValue, m_intValue.AsValue());
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    ASSERT_EQ(stub.callFunctionRequests.at(0).argValues.size(), 2U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(0), convertedValue.AsValue());
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(1), structureValue.AsValue());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), resultValue.AsValue());
}

// A binary operator whose converted operand cannot be read as a real value is not applicable: the handler passes over
// the operator method of the converted operand, tries the remaining operands and reports the operator as not
// applicable to the operands.
TEST_F(OperatorsHandlerTest, BinaryOperatorReportsOperatorErrorWhenConversionResultIsNotResolved)
{
    // s + n, where the structure converts the integer operand to itself, but the converted value cannot be read
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};

    FakeValue structureValue;
    structureValue.pExactType = &type;
    FakeValue convertedValue;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetArgData(m_intValue.AsValue(), std::string(), ELEMENT_TYPE_I4);
    AddStaticMethod("op_Addition", {structureArg, structureArg}, &m_operatorFunction);
    SetCast(structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE, metadataTypeName, m_intValue.AsValue(),
            convertedValue.AsValue());
    SetRealValue(convertedValue.AsValue(), nullptr, ELEMENT_TYPE_VALUETYPE, E_FAIL);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '+' cannot be applied to operands of type 'Ns.MyStruct' and 'int'");

    const OperatorsStub &stub = GetStub();
    // The operator is looked for in the operands of the exact types and in every converted operand.
    ASSERT_EQ(stub.walkMethodsRequests.size(), 3U);
    ASSERT_EQ(stub.castRequests.size(), 2U);
    EXPECT_EQ(stub.castRequests.at(0).pValue, structureValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(0).elemRetType, ELEMENT_TYPE_VALUETYPE);
    EXPECT_EQ(stub.castRequests.at(0).pTypeValue, m_intValue.AsValue());
    // The structure is converted to the primitive type of the other operand after the operator lookup fails.
    EXPECT_EQ(stub.castRequests.at(1).pValue, structureValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(1).elemRetType, ELEMENT_TYPE_I4);
    ASSERT_EQ(stub.realValueRequests.size(), 3U);
    EXPECT_EQ(stub.realValueRequests.at(2).pValue, convertedValue.AsValue());
    EXPECT_FALSE(stub.realValueRequests.at(2).receivesElemType);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// A binary operator of two operands of the same structure type that declares no such operator is not applicable: the
// handler walks the methods of both operands, tries no conversion of a structure operand and reports the operator as
// not applicable to the operands.
TEST_F(OperatorsHandlerTest, BinaryOperatorReportsOperatorErrorWhenNoUserDefinedOperatorIsFound)
{
    // s + s, where the structure declares no operator
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));

    FakeValue structureValue;
    FakeValue structureValue2;
    structureValue.pExactType = &type;
    structureValue2.pExactType = &type;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, structureValue2.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue2.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '+' cannot be applied to operands of type 'Ns.MyStruct' and 'Ns.MyStruct'");

    const OperatorsStub &stub = GetStub();
    // The argument data of the operands is read once for every base of the operator, and the methods of both operands
    // are walked for every attempt: once for the operands of the exact types and once for every converted operand.
    ASSERT_EQ(stub.argDataRequests.size(), 4U);
    ASSERT_EQ(stub.walkMethodsRequests.size(), 6U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).pInputValue, structureValue.AsValue());
    EXPECT_EQ(stub.walkMethodsRequests.at(3).pInputValue, structureValue2.AsValue());
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 0U);
    EXPECT_TRUE(stub.castRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// The operator of a structure with an operand of a type that neither the structure nor the operand converts is not
// applicable: the conversions of both types are tried for the operator arguments, then the structure is tried as a
// conversion to the primitive operand, and the handler reports the operator as not applicable to the operands.
TEST_F(OperatorsHandlerTest, BinaryOperatorReportsOperatorErrorWhenNoImplicitConversionIsFound)
{
    // s + n, where neither the structure nor the integer declares a conversion
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};

    FakeValue structureValue;
    structureValue.pExactType = &type;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetArgData(m_intValue.AsValue(), std::string(), ELEMENT_TYPE_I4);
    AddStaticMethod("op_Addition", {structureArg, structureArg}, &m_operatorFunction);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '+' cannot be applied to operands of type 'Ns.MyStruct' and 'int'");

    const OperatorsStub &stub = GetStub();
    // The operator arguments are converted by the structure and by the integer type, and the structure is converted
    // to the primitive type of the other operand before the operator is rejected.
    ASSERT_EQ(stub.castRequests.size(), 3U);
    EXPECT_EQ(stub.castRequests.at(0).pValue, structureValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(0).elemRetType, ELEMENT_TYPE_VALUETYPE);
    EXPECT_EQ(stub.castRequests.at(1).pValue, m_intValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(2).pValue, structureValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(2).elemRetType, ELEMENT_TYPE_I4);
    EXPECT_EQ(stub.castRequests.at(2).typeRetName, std::string());
    ASSERT_EQ(stub.argDataRequests.size(), 3U);
    // The operator is looked for in the operands of the exact types and in every converted operand.
    ASSERT_EQ(stub.walkMethodsRequests.size(), 3U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 0U);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
}

// A user-defined operator whose method reports no function fails the operator lookup: the handler passes over the
// method, tries the second operand as the base of the operator and reports the operator as not applicable to the
// operands.
TEST_F(OperatorsHandlerTest, BinaryOperatorReportsOperatorErrorWhenOperatorFunctionIsMissing)
{
    // s + s, where the matching operator method reports no function
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};

    FakeValue structureValue;
    FakeValue structureValue2;
    structureValue.pExactType = &type;
    structureValue2.pExactType = &type;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, structureValue2.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue2.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    AddStaticMethod("op_Addition", {structureArg, structureArg}, nullptr);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '+' cannot be applied to operands of type 'Ns.MyStruct' and 'Ns.MyStruct'");

    const OperatorsStub &stub = GetStub();
    // The operator is looked for in both operands, and the matching method is rejected for both of them.
    ASSERT_EQ(stub.walkMethodsRequests.size(), 6U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(3).pInputValue, structureValue2.AsValue());
    EXPECT_EQ(stub.walkMethodsRequests.at(3).getFunctionCalls, 1U);
    ASSERT_EQ(stub.castRequests.size(), 8U);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// A failed walk of the operator methods fails the operator lookup: the handler tries the conversion of the structure
// afterwards and reports the operator as not applicable to the operands.
TEST_F(OperatorsHandlerTest, BinaryOperatorPropagatesWalkFailure)
{
    // s + n, where the walk of the methods of the structure fails
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));

    FakeValue structureValue;
    structureValue.pExactType = &type;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetArgData(m_intValue.AsValue(), std::string(), ELEMENT_TYPE_I4);
    GetStub().walkMethodsResult = E_FAIL;
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '+' cannot be applied to operands of type 'Ns.MyStruct' and 'int'");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.walkMethodsRequests.size(), 3U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 0U);
    ASSERT_EQ(stub.castRequests.size(), 1U);
    EXPECT_EQ(stub.castRequests.at(0).elemRetType, ELEMENT_TYPE_I4);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
}

// A binary operator whose operand argument data cannot be read is not applicable: the handler cannot match the
// operands against the user-defined operator, so it walks no methods, tries no conversion and reports the operator as
// not applicable to the operands.
TEST_F(OperatorsHandlerTest, BinaryOperatorFailsWhenArgumentDataCannotBeRead)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));

    FakeValue structureValue;
    FakeValue structureValue2;
    structureValue.pExactType = &type;
    structureValue2.pExactType = &type;

    // s + s, where the argument data of the right operand cannot be read
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, structureValue2.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '+' cannot be applied to operands of type 'Ns.MyStruct' and 'Ns.MyStruct'");
    // The argument data of both operands is requested for both bases of the operator.
    EXPECT_EQ(GetStub().argDataRequests.size(), 4U);
    EXPECT_TRUE(GetStub().walkMethodsRequests.empty());
    EXPECT_TRUE(GetStub().castRequests.empty());
    EXPECT_TRUE(GetStub().binaryCalculationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);

    // s + s, where the argument data of the left operand cannot be read
    GetStub() = OperatorsStub{};
    evalStack.clear();
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, structureValue2.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue2.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '+' cannot be applied to operands of type 'Ns.MyStruct' and 'Ns.MyStruct'");
    // The argument data of the right operand is not requested, since the left operand fails first.
    EXPECT_EQ(GetStub().argDataRequests.size(), 2U);
    EXPECT_TRUE(GetStub().walkMethodsRequests.empty());
    EXPECT_TRUE(GetStub().castRequests.empty());

    // s + n, where the argument data of the integer operand cannot be read
    GetStub() = OperatorsStub{};
    evalStack.clear();
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '+' cannot be applied to operands of type 'Ns.MyStruct' and 'int'");
    // The argument data of the integer operand is read for the operator lookup and for the type of the implicit
    // conversion of the structure, which the handler tries afterwards.
    EXPECT_EQ(GetStub().argDataRequests.size(), 3U);
    EXPECT_TRUE(GetStub().walkMethodsRequests.empty());
    EXPECT_TRUE(GetStub().castRequests.empty());
}

// A failed call of the user-defined operator fails the operator lookup as well: the handler tries the second operand
// as the base of the operator and reports the operator as not applicable to the operands when that call fails too.
TEST_F(OperatorsHandlerTest, BinaryOperatorReportsOperatorErrorWhenTheOperatorCallFails)
{
    // s + s, where the call of the operator fails
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};

    FakeValue structureValue;
    FakeValue structureValue2;
    structureValue.pExactType = &type;
    structureValue2.pExactType = &type;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, structureValue2.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue2.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    AddStaticMethod("op_Addition", {structureArg, structureArg}, &m_operatorFunction);
    GetStub().callFunctionResult = E_FAIL;
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '+' cannot be applied to operands of type 'Ns.MyStruct' and 'Ns.MyStruct'");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.walkMethodsRequests.size(), 6U);
    ASSERT_EQ(stub.callFunctionRequests.size(), 2U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_operatorFunction));
    // The conversions of both operands are tried by the remaining attempts of every operator lookup.
    EXPECT_EQ(stub.castRequests.size(), 8U);
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// A structure operand of a primitive operator is converted to the type of the other operand: the handler tries the
// user-defined operator of the structure first, then converts the structure to the primitive type of the other operand
// and computes the result through the primitive types layer.
TEST_F(OperatorsHandlerTest, BinaryOperatorCastsStructureToPrimitiveForPrimitiveOperator)
{
    // s + n, where the structure converts to the integer type
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));

    FakeValue structureValue;
    FakeValue convertedValue;
    FakeValue resultValue;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetArgData(m_intValue.AsValue(), std::string(), ELEMENT_TYPE_I4);
    SetCast(structureValue.AsValue(), ELEMENT_TYPE_I4, std::string(), structureValue.AsValue(),
            convertedValue.AsValue());
    SetRealValue(convertedValue.AsValue(), convertedValue.AsValue(), ELEMENT_TYPE_I4);
    GetStub().pBinaryResult = resultValue.AsValue();
    m_output = "sentinel";

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.walkMethodsRequests.size(), 3U);
    ASSERT_EQ(stub.castRequests.size(), 1U);
    EXPECT_EQ(stub.castRequests.at(0).pValue, structureValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(0).elemRetType, ELEMENT_TYPE_I4);
    EXPECT_EQ(stub.castRequests.at(0).typeRetName, std::string());
    EXPECT_EQ(stub.castRequests.at(0).pTypeValue, structureValue.AsValue());

    ASSERT_EQ(stub.realValueRequests.size(), 3U);
    EXPECT_EQ(stub.realValueRequests.at(2).pValue, convertedValue.AsValue());
    EXPECT_TRUE(stub.realValueRequests.at(2).receivesElemType);
    ASSERT_EQ(stub.binaryCalculationRequests.size(), 1U);
    EXPECT_EQ(stub.binaryCalculationRequests.at(0).kind, Parser::SyntaxKind::AddExpression);
    EXPECT_EQ(stub.binaryCalculationRequests.at(0).pInputValue1, convertedValue.AsValue());
    EXPECT_EQ(stub.binaryCalculationRequests.at(0).pInputValue2, m_intValue.AsValue());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), resultValue.AsValue());
}

// A structure that is the second operand of a primitive operator is converted to the type of the first operand, and
// the converted value is passed to the primitive types layer as the second operand.
TEST_F(OperatorsHandlerTest, BinaryOperatorCastsSecondStructureToPrimitiveForPrimitiveOperator)
{
    // n + s, where the structure converts to the integer type
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));

    FakeValue structureValue;
    FakeValue convertedValue;
    FakeValue resultValue;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(m_intValue.AsValue(), std::string(), ELEMENT_TYPE_I4);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetCast(structureValue.AsValue(), ELEMENT_TYPE_I4, std::string(), structureValue.AsValue(),
            convertedValue.AsValue());
    SetRealValue(convertedValue.AsValue(), convertedValue.AsValue(), ELEMENT_TYPE_I4);
    GetStub().pBinaryResult = resultValue.AsValue();

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.argDataRequests.size(), 3U);
    EXPECT_EQ(stub.argDataRequests.at(2), m_intValue.AsValue());
    ASSERT_EQ(stub.castRequests.size(), 1U);
    EXPECT_EQ(stub.castRequests.at(0).pValue, structureValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(0).pTypeValue, structureValue.AsValue());
    ASSERT_EQ(stub.binaryCalculationRequests.size(), 1U);
    EXPECT_EQ(stub.binaryCalculationRequests.at(0).pInputValue1, m_intValue.AsValue());
    EXPECT_EQ(stub.binaryCalculationRequests.at(0).pInputValue2, convertedValue.AsValue());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), resultValue.AsValue());
}

// A class operand of a primitive operator is converted as well: the handler tries the user-defined operator of the
// class first, then converts the class reference to the primitive type of the other operand and computes the result
// through the primitive types layer.
TEST_F(OperatorsHandlerTest, BinaryOperatorCastsClassToPrimitiveForPrimitiveOperator)
{
    // a + n, where the class `Ns.MyClass` converts to the integer type
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareClassType(type, typeClass, module, metadataImport));

    FakeValue classValue;
    classValue.pExactType = &type;
    FakeValue convertedValue;
    FakeValue resultValue;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, classValue.AsValue(), ELEMENT_TYPE_CLASS);
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    SetArgData(classValue.AsValue(), metadataTypeName, ELEMENT_TYPE_CLASS);
    SetArgData(m_intValue.AsValue(), std::string(), ELEMENT_TYPE_I4);
    SetCast(classValue.AsValue(), ELEMENT_TYPE_I4, std::string(), classValue.AsValue(), convertedValue.AsValue());
    SetRealValue(convertedValue.AsValue(), convertedValue.AsValue(), ELEMENT_TYPE_I4);
    GetStub().pBinaryResult = resultValue.AsValue();
    m_output = "sentinel";

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.argDataRequests.size(), 3U);
    ASSERT_EQ(stub.walkMethodsRequests.size(), 3U);
    ASSERT_EQ(stub.castRequests.size(), 1U);
    EXPECT_EQ(stub.castRequests.at(0).pValue, classValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(0).elemRetType, ELEMENT_TYPE_I4);
    EXPECT_EQ(stub.castRequests.at(0).typeRetName, std::string());
    EXPECT_EQ(stub.castRequests.at(0).pTypeValue, classValue.AsValue());
    ASSERT_EQ(stub.realValueRequests.size(), 3U);
    EXPECT_EQ(stub.realValueRequests.at(2).pValue, convertedValue.AsValue());
    EXPECT_TRUE(stub.realValueRequests.at(2).receivesElemType);
    ASSERT_EQ(stub.binaryCalculationRequests.size(), 1U);
    EXPECT_EQ(stub.binaryCalculationRequests.at(0).kind, Parser::SyntaxKind::AddExpression);
    EXPECT_EQ(stub.binaryCalculationRequests.at(0).pInputValue1, convertedValue.AsValue());
    EXPECT_EQ(stub.binaryCalculationRequests.at(0).pInputValue2, m_intValue.AsValue());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), resultValue.AsValue());
}

// A structure that converts to a string is concatenated with a string operand through the string contents of the
// converted value.
TEST_F(OperatorsHandlerTest, BinaryOperatorCastsStructureToStringForConcatenation)
{
    // s + str, where the structure converts to the string type
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));

    FakeValue structureValue;
    FakeValue convertedValue;
    FakeValue stringObject1;
    FakeValue stringObject2;
    FakeValue createdString;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetArgData(m_stringValue.AsValue(), "System.String", ELEMENT_TYPE_STRING);
    SetCast(structureValue.AsValue(), ELEMENT_TYPE_STRING, "System.String", structureValue.AsValue(),
            convertedValue.AsValue());
    SetRealValue(convertedValue.AsValue(), convertedValue.AsValue(), ELEMENT_TYPE_STRING);
    SetDereference(convertedValue.AsValue(), stringObject1.AsValue());
    SetStringPrint(stringObject1.AsValue(), "s=");
    SetDereference(m_stringValue.AsValue(), stringObject2.AsValue());
    SetStringPrint(stringObject2.AsValue(), "5");
    GetStub().pStringValue = createdString.AsValue();

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.castRequests.size(), 1U);
    EXPECT_EQ(stub.castRequests.at(0).elemRetType, ELEMENT_TYPE_STRING);
    EXPECT_EQ(stub.castRequests.at(0).typeRetName, "System.String");
    ASSERT_EQ(stub.createStringRequests.size(), 1U);
    EXPECT_EQ(stub.createStringRequests.at(0).value, "s=5");
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), createdString.AsValue());
}

// A structure operand of a string operator is converted to the string type as well: the converted value is passed as
// the second operand of the concatenation, which reads the text of both operands in the source order.
TEST_F(OperatorsHandlerTest, BinaryOperatorCastsSecondStructureToStringForConcatenation)
{
    // str + s, where the structure converts to the string type
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));

    FakeValue structureValue;
    FakeValue convertedValue;
    FakeValue stringObject1;
    FakeValue stringObject2;
    FakeValue createdString;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(m_stringValue.AsValue(), "System.String", ELEMENT_TYPE_STRING);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetCast(structureValue.AsValue(), ELEMENT_TYPE_STRING, "System.String", structureValue.AsValue(),
            convertedValue.AsValue());
    SetRealValue(convertedValue.AsValue(), convertedValue.AsValue(), ELEMENT_TYPE_STRING);
    SetDereference(m_stringValue.AsValue(), stringObject1.AsValue());
    SetStringPrint(stringObject1.AsValue(), "5");
    SetDereference(convertedValue.AsValue(), stringObject2.AsValue());
    SetStringPrint(stringObject2.AsValue(), "s=");
    GetStub().pStringValue = createdString.AsValue();

    ASSERT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), S_OK);

    const OperatorsStub &stub = GetStub();
    // The operand is the base of the operator, so only the attempts of the exact types and of a converted first operand
    // walk the methods of the structure.
    ASSERT_EQ(stub.walkMethodsRequests.size(), 2U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).pInputValue, structureValue.AsValue());
    ASSERT_EQ(stub.argDataRequests.size(), 3U);
    ASSERT_EQ(stub.castRequests.size(), 1U);
    EXPECT_EQ(stub.castRequests.at(0).pValue, structureValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(0).elemRetType, ELEMENT_TYPE_STRING);
    EXPECT_EQ(stub.castRequests.at(0).typeRetName, "System.String");
    EXPECT_EQ(stub.castRequests.at(0).pTypeValue, structureValue.AsValue());
    ASSERT_EQ(stub.dereferenceRequests.size(), 2U);
    EXPECT_EQ(stub.dereferenceRequests.at(0), m_stringValue.AsValue());
    EXPECT_EQ(stub.dereferenceRequests.at(1), convertedValue.AsValue());
    ASSERT_EQ(stub.createStringRequests.size(), 1U);
    EXPECT_EQ(stub.createStringRequests.at(0).value, "5s=");
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), createdString.AsValue());
}

// A structure that converts to the primitive type of the other operand fails when the real value of the converted
// value cannot be read: the handler propagates the failure without computing the operator.
TEST_F(OperatorsHandlerTest, BinaryOperatorFailsWhenConvertedValueIsNotResolved)
{
    // s + n, where the real value of the converted structure cannot be read
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));

    FakeValue structureValue;
    FakeValue convertedValue;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetArgData(m_intValue.AsValue(), std::string(), ELEMENT_TYPE_I4);
    SetCast(structureValue.AsValue(), ELEMENT_TYPE_I4, std::string(), structureValue.AsValue(),
            convertedValue.AsValue());
    SetRealValue(convertedValue.AsValue(), nullptr, ELEMENT_TYPE_I4, E_FAIL);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.castRequests.size(), 1U);
    EXPECT_EQ(stub.castRequests.at(0).pValue, structureValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(0).elemRetType, ELEMENT_TYPE_I4);
    ASSERT_EQ(stub.realValueRequests.size(), 3U);
    EXPECT_EQ(stub.realValueRequests.at(2).pValue, convertedValue.AsValue());
    EXPECT_TRUE(stub.realValueRequests.at(2).receivesElemType);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
    EXPECT_TRUE(stub.createStringRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// A structure that is the second operand of a primitive operator fails when the real value of the converted value
// cannot be read: the handler propagates the failure without computing the operator.
TEST_F(OperatorsHandlerTest, BinaryOperatorFailsWhenSecondConvertedValueIsNotResolved)
{
    // n + s, where the real value of the converted structure cannot be read
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));

    FakeValue structureValue;
    FakeValue convertedValue;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(m_intValue.AsValue(), std::string(), ELEMENT_TYPE_I4);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    SetCast(structureValue.AsValue(), ELEMENT_TYPE_I4, std::string(), structureValue.AsValue(),
            convertedValue.AsValue());
    SetRealValue(convertedValue.AsValue(), nullptr, ELEMENT_TYPE_I4, E_FAIL);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.castRequests.size(), 1U);
    EXPECT_EQ(stub.castRequests.at(0).pValue, structureValue.AsValue());
    EXPECT_EQ(stub.castRequests.at(0).elemRetType, ELEMENT_TYPE_I4);
    ASSERT_EQ(stub.realValueRequests.size(), 3U);
    EXPECT_EQ(stub.realValueRequests.at(2).pValue, convertedValue.AsValue());
    EXPECT_TRUE(stub.realValueRequests.at(2).receivesElemType);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
    EXPECT_TRUE(stub.createStringRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// Two operands of a non-primitive type that is neither a class nor a structure are not supported by the binary
// operator, so the handler reports the operator as not applicable to the operands without any lookup.
TEST_F(OperatorsHandlerTest, BinaryOperatorReportsOperatorErrorForNonPrimitiveOperands)
{
    // o * o, where `o` is an object value
    FakeType objectType;
    objectType.elemType = ELEMENT_TYPE_OBJECT;
    FakeValue objectValue;
    FakeValue objectValue2;
    objectValue.pExactType = &objectType;
    objectValue2.pExactType = &objectType;

    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, objectValue.AsValue(), ELEMENT_TYPE_OBJECT);
    PushOperand(evalStack, objectValue2.AsValue(), ELEMENT_TYPE_OBJECT);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::MultiplyExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '*' cannot be applied to operands of type 'object' and 'object'");

    const OperatorsStub &stub = GetStub();
    EXPECT_TRUE(stub.argDataRequests.empty());
    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.castRequests.empty());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
}

// A primitive operand with an operand that is neither a primitive type nor a string is not supported by the binary
// operator either, so the handler reports the operator as not applicable to the operands without any lookup.
TEST_F(OperatorsHandlerTest, BinaryOperatorReportsOperatorErrorForPrimitiveAndObjectOperands)
{
    // n + o, where `o` is an object value
    FakeType objectType;
    objectType.elemType = ELEMENT_TYPE_OBJECT;
    FakeValue objectValue;
    objectValue.pExactType = &objectType;

    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    PushOperand(evalStack, objectValue.AsValue(), ELEMENT_TYPE_OBJECT);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::AddExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '+' cannot be applied to operands of type 'int' and 'object'");

    const OperatorsStub &stub = GetStub();
    EXPECT_TRUE(stub.argDataRequests.empty());
    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.castRequests.empty());
    EXPECT_TRUE(stub.binaryCalculationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// An operand whose exact type the debugger cannot read is named as an unknown type in the error message.
TEST_F(OperatorsHandlerTest, BinaryOperatorReportsUnknownTypeNamesWhenExactTypesAreMissing)
{
    FakeValue unknownValue;
    FakeValue unknownValue2;
    unknownValue.supportValue2 = false;
    unknownValue2.supportValue2 = false;

    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, unknownValue.AsValue(), ELEMENT_TYPE_OBJECT);
    PushOperand(evalStack, unknownValue2.AsValue(), ELEMENT_TYPE_OBJECT);
    m_output = "sentinel";

    EXPECT_EQ(Binary(Parser::SyntaxKind::MultiplyExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '*' cannot be applied to operands of type '<unknown>' and '<unknown>'");
}

// Every binary operator syntax kind maps to the operator method with the metadata name of the C# operator: the handler
// finds the method for every kind, and reports the symbol of the kind when the method is missing.
TEST_F(OperatorsHandlerTest, BinaryOperatorFindsUserDefinedOperatorForEveryKind)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};

    FakeValue structureValue;
    FakeValue structureValue2;
    FakeValue resultValue;
    structureValue.pExactType = &type;
    structureValue2.pExactType = &type;

    for (const BinaryOperatorCase &binaryCase : binaryOperatorCases)
    {
        // The operator is declared by the structure.
        GetStub() = OperatorsStub{};
        std::list<EvalStackEntry> evalStack;
        PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
        PushOperand(evalStack, structureValue2.AsValue(), ELEMENT_TYPE_VALUETYPE);
        SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
        SetArgData(structureValue2.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
        AddStaticMethod(std::string(binaryCase.methodName), {structureArg, structureArg}, &m_operatorFunction);
        GetStub().pCallResult = resultValue.AsValue();

        ASSERT_EQ(Binary(binaryCase.kind, evalStack), S_OK) << binaryCase.methodName;
        ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U) << binaryCase.methodName;
        EXPECT_EQ(GetStub().callFunctionRequests.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_operatorFunction))
            << binaryCase.methodName;

        // The structure declares no operator, so the handler reports the symbol of the kind.
        GetStub() = OperatorsStub{};
        evalStack.clear();
        PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
        PushOperand(evalStack, structureValue2.AsValue(), ELEMENT_TYPE_VALUETYPE);
        SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
        SetArgData(structureValue2.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);

        ASSERT_EQ(Binary(binaryCase.kind, evalStack), E_INVALIDARG) << binaryCase.methodName;
        EXPECT_EQ(m_output, "error: Operator '" +
                                std::string(binaryCase.symbol) +
                                "' cannot be applied to operands of type 'Ns.MyStruct' and 'Ns.MyStruct'")
            << binaryCase.methodName;
    }
}

// -----------------------------------------------------------------------------
// Unary operators
// -----------------------------------------------------------------------------

// The unary operator of a primitive operand is computed by the primitive types layer, and the result replaces the
// operand in its stack entry. The literal flag of the entry is kept, since the result of a unary operator on a literal
// is a literal as well.
TEST_F(OperatorsHandlerTest, UnaryOperatorCalculatesPrimitiveOperand)
{
    // -a
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &entry = PushIdentifier(evalStack, "a");
    entry.literal = true;
    SetEntryValue("a", m_intValue.AsValue());
    SetRealValue(m_intValue.AsValue(), m_intValue.AsValue(), ELEMENT_TYPE_I4);
    GetStub().pUnaryResult = m_resultValue.AsValue();
    m_output = "sentinel";

    ASSERT_EQ(Unary(Parser::SyntaxKind::UnaryMinusExpression, evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "a");
    EXPECT_EQ(stub.frontValueRequests.at(0).stackSize, 1U);
    EXPECT_FALSE(stub.frontValueRequests.at(0).receivesSetterData);
    ASSERT_EQ(stub.realValueRequests.size(), 1U);
    EXPECT_EQ(stub.realValueRequests.at(0).pValue, m_intValue.AsValue());
    EXPECT_TRUE(stub.realValueRequests.at(0).receivesElemType);
    ASSERT_EQ(stub.unaryCalculationRequests.size(), 1U);
    EXPECT_EQ(stub.unaryCalculationRequests.at(0).kind, Parser::SyntaxKind::UnaryMinusExpression);
    EXPECT_EQ(stub.unaryCalculationRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.unaryCalculationRequests.at(0).pInputValue, m_intValue.AsValue());

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &resultEntry = evalStack.front();
    EXPECT_EQ(&resultEntry, &entry);
    EXPECT_EQ(resultEntry.trValue.GetPtr(), m_resultValue.AsValue());
    EXPECT_TRUE(resultEntry.identifiers.empty());
    EXPECT_TRUE(resultEntry.literal);
    EXPECT_FALSE(resultEntry.editable);
    EXPECT_FALSE(resultEntry.preventBinding);
    EXPECT_TRUE(resultEntry.trGenericTypeCache.empty());
    EXPECT_EQ(resultEntry.setterData, nullptr);
}

// The state of the entry that holds the result of a unary operator is cleared together with the operand value: the
// identifier, the display type name, the generic types, the setter data and the flags of the operand are dropped,
// while an entry that is not a literal stays not a literal.
TEST_F(OperatorsHandlerTest, UnaryOperatorClearsTheStateOfTheOperandEntry)
{
    // -a, where the entry holds the state of a resolved variable
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &entry = PushValue(evalStack, m_intValue.AsValue());
    entry.identifiers.emplace_back("a");
    entry.realDisplayTypeName = "Ns.OldType";
    entry.editable = true;
    entry.preventBinding = true;
    AddCachedType(entry, &m_intType);
    entry.setterData =
        std::make_unique<DNCDbg::Walkers::SetterData>(m_intValue.AsValue(), nullptr, &m_operatorFunction);
    SetRealValue(m_intValue.AsValue(), m_intValue.AsValue(), ELEMENT_TYPE_I4);
    GetStub().pUnaryResult = m_resultValue.AsValue();

    ASSERT_EQ(Unary(Parser::SyntaxKind::UnaryMinusExpression, evalStack), S_OK);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &resultEntry = evalStack.front();
    EXPECT_EQ(&resultEntry, &entry);
    EXPECT_EQ(resultEntry.trValue.GetPtr(), m_resultValue.AsValue());
    EXPECT_TRUE(resultEntry.identifiers.empty());
    EXPECT_TRUE(resultEntry.realDisplayTypeName.empty());
    EXPECT_TRUE(resultEntry.trGenericTypeCache.empty());
    EXPECT_EQ(resultEntry.setterData, nullptr);
    EXPECT_FALSE(resultEntry.literal);
    EXPECT_FALSE(resultEntry.editable);
    EXPECT_FALSE(resultEntry.preventBinding);

    // The generic type and the setter data of the operand entry are released with the state of the entry.
    EXPECT_EQ(m_intType.m_refCount, 1U);
    EXPECT_EQ(m_operatorFunction.m_refCount, 1U);
    EXPECT_EQ(m_intValue.m_refCount, 1U);
}

// A unary operator of a structure operand is the user-defined operator of the structure: the handler reads the
// argument data of the operand, walks the methods of the operand for the static operator method with the matching name
// and argument, and calls the method with the operand.
TEST_F(OperatorsHandlerTest, UnaryOperatorCallsUserDefinedOperator)
{
    // -s, where `s` is a structure that declares the `op_UnaryNegation` operator
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};

    FakeValue structureValue;
    FakeValue resultValue;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    AddStaticMethod("op_UnaryNegation", {structureArg}, &m_operatorFunction);
    GetStub().pCallResult = resultValue.AsValue();
    m_output = "sentinel";

    ASSERT_EQ(Unary(Parser::SyntaxKind::UnaryMinusExpression, evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.argDataRequests.size(), 1U);
    EXPECT_EQ(stub.argDataRequests.at(0), structureValue.AsValue());
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).pInputValue, structureValue.AsValue());
    EXPECT_TRUE(stub.walkMethodsRequests.at(0).walkBaseType);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);

    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_operatorFunction));
    EXPECT_EQ(stub.callFunctionRequests.at(0).argsValueCount, 1U);
    ASSERT_EQ(stub.callFunctionRequests.at(0).argValues.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(0), structureValue.AsValue());
    EXPECT_EQ(stub.callFunctionRequests.at(0).specifier, FormatSpecifier::HexadecimalInteger);
    EXPECT_TRUE(stub.unaryCalculationRequests.empty());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), resultValue.AsValue());
}

// A unary operator of a class operand is the user-defined operator of the class as well: the handler walks the methods
// of the reference for the static operator method with the matching name and argument, and calls the method with the
// reference.
TEST_F(OperatorsHandlerTest, UnaryOperatorCallsUserDefinedOperatorOfClassOperand)
{
    // -a, where `a` is a reference of the class `Ns.MyClass` that declares the `op_UnaryNegation` operator
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareClassType(type, typeClass, module, metadataImport));
    const SigElementType classArg{ELEMENT_TYPE_CLASS, metadataTypeName};

    FakeValue classValue;
    FakeValue resultValue;
    classValue.pExactType = &type;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, classValue.AsValue(), ELEMENT_TYPE_CLASS);
    SetArgData(classValue.AsValue(), metadataTypeName, ELEMENT_TYPE_CLASS);
    AddStaticMethod("op_UnaryNegation", {classArg}, &m_operatorFunction);
    GetStub().pCallResult = resultValue.AsValue();
    m_output = "sentinel";

    ASSERT_EQ(Unary(Parser::SyntaxKind::UnaryMinusExpression, evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).pInputValue, classValue.AsValue());
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_operatorFunction));
    ASSERT_EQ(stub.callFunctionRequests.at(0).argValues.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues.at(0), classValue.AsValue());
    EXPECT_TRUE(stub.unaryCalculationRequests.empty());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), resultValue.AsValue());
}

// The walk of the operator methods skips the methods that do not match the operator: an instance method, another
// operator, a method with another argument count and a method with another argument type are all passed over, and
// only the matching operator is called.
TEST_F(OperatorsHandlerTest, UnaryOperatorWalksPastMethodsThatDoNotMatch)
{
    // -s, where the matching operator is the last method of the structure
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};
    const SigElementType intArg{ELEMENT_TYPE_I4, std::string()};

    FakeValue structureValue;
    FakeValue resultValue;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    AddMethod(false, "op_UnaryNegation", {structureArg}, &m_operatorFunction);
    AddStaticMethod("op_UnaryPlus", {structureArg}, &m_operatorFunction);
    AddStaticMethod("op_UnaryNegation", {}, &m_operatorFunction);
    AddStaticMethod("op_UnaryNegation", {structureArg, structureArg}, &m_operatorFunction);
    AddStaticMethod("op_UnaryNegation", {intArg}, &m_operatorFunction);
    AddStaticMethod("op_UnaryNegation", {structureArg}, &m_operatorFunction);
    GetStub().pCallResult = resultValue.AsValue();

    ASSERT_EQ(Unary(Parser::SyntaxKind::UnaryMinusExpression, evalStack), S_OK);

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 6U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_operatorFunction));
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), resultValue.AsValue());
}

// The walk of the operator methods matches the metadata name of the operand type as well: an operator whose argument
// has the same element type but another metadata type name is not the operator of the operand, so the handler passes
// over it and reports the operator as not applicable to the operand.
TEST_F(OperatorsHandlerTest, UnaryOperatorSkipsOperatorOfAnotherType)
{
    // -s, where the structure declares the operator of another structure type
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType otherStructureArg{ELEMENT_TYPE_VALUETYPE, "Ns.OtherStruct"};

    FakeValue structureValue;
    structureValue.pExactType = &type;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    AddStaticMethod("op_UnaryNegation", {otherStructureArg}, &m_operatorFunction);
    m_output = "sentinel";

    EXPECT_EQ(Unary(Parser::SyntaxKind::UnaryMinusExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '-' cannot be applied to operand of type 'Ns.MyStruct'");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 0U);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_TRUE(stub.unaryCalculationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// Every unary operator syntax kind maps to the operator method with the metadata name of the C# operator: the handler
// finds the method for every kind, and reports the symbol of the kind when the method is missing.
TEST_F(OperatorsHandlerTest, UnaryOperatorFindsUserDefinedOperatorForEveryKind)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};

    FakeValue structureValue;
    FakeValue resultValue;
    structureValue.pExactType = &type;

    for (const UnaryOperatorCase &unaryCase : unaryOperatorCases)
    {
        // The operator is declared by the structure.
        GetStub() = OperatorsStub{};
        std::list<EvalStackEntry> evalStack;
        PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
        SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
        AddStaticMethod(std::string(unaryCase.methodName), {structureArg}, &m_operatorFunction);
        GetStub().pCallResult = resultValue.AsValue();

        ASSERT_EQ(Unary(unaryCase.kind, evalStack), S_OK) << unaryCase.methodName;
        ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U) << unaryCase.methodName;

        // The structure declares no operator, so the handler reports the symbol of the kind.
        GetStub() = OperatorsStub{};
        evalStack.clear();
        PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
        SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);

        ASSERT_EQ(Unary(unaryCase.kind, evalStack), E_INVALIDARG) << unaryCase.methodName;
        EXPECT_EQ(m_output, "error: Operator '" +
                                std::string(unaryCase.symbol) +
                                "' cannot be applied to operand of type 'Ns.MyStruct'")
            << unaryCase.methodName;
    }
}

// A structure that declares no such unary operator is not applicable: the handler walks the methods of the operand and
// reports the operator as not applicable to the operand.
TEST_F(OperatorsHandlerTest, UnaryOperatorReportsOperatorErrorWhenNoUserDefinedOperatorIsFound)
{
    // -s, where the structure declares no operator
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));

    FakeValue structureValue;
    structureValue.pExactType = &type;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    m_output = "sentinel";

    EXPECT_EQ(Unary(Parser::SyntaxKind::UnaryMinusExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '-' cannot be applied to operand of type 'Ns.MyStruct'");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 0U);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_TRUE(stub.unaryCalculationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// A failed call of the user-defined operator fails the unary operator as well, and the handler reports the operator as
// not applicable to the operand.
TEST_F(OperatorsHandlerTest, UnaryOperatorReportsOperatorErrorWhenTheOperatorCallFails)
{
    // -s, where the call of the operator fails
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};

    FakeValue structureValue;
    structureValue.pExactType = &type;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    AddStaticMethod("op_UnaryNegation", {structureArg}, &m_operatorFunction);
    GetStub().callFunctionResult = E_FAIL;
    m_output = "sentinel";

    EXPECT_EQ(Unary(Parser::SyntaxKind::UnaryMinusExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '-' cannot be applied to operand of type 'Ns.MyStruct'");
    ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// A user-defined unary operator whose method reports no function fails as well, and the handler reports the operator
// as not applicable to the operand.
TEST_F(OperatorsHandlerTest, UnaryOperatorReportsOperatorErrorWhenOperatorFunctionIsMissing)
{
    // -s, where the matching operator method reports no function
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));
    const SigElementType structureArg{ELEMENT_TYPE_VALUETYPE, metadataTypeName};

    FakeValue structureValue;
    structureValue.pExactType = &type;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    AddStaticMethod("op_UnaryNegation", {structureArg}, nullptr);
    m_output = "sentinel";

    EXPECT_EQ(Unary(Parser::SyntaxKind::UnaryMinusExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '-' cannot be applied to operand of type 'Ns.MyStruct'");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_TRUE(stub.unaryCalculationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// A failed walk of the operator methods fails the user-defined operator as well, and the handler reports the operator
// as not applicable to the operand.
TEST_F(OperatorsHandlerTest, UnaryOperatorPropagatesWalkFailure)
{
    // -s, where the walk of the methods of the structure fails
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    const std::string metadataTypeName(DeclareStructureType(type, typeClass, module, metadataImport));

    FakeValue structureValue;
    structureValue.pExactType = &type;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetArgData(structureValue.AsValue(), metadataTypeName, ELEMENT_TYPE_VALUETYPE);
    GetStub().walkMethodsResult = E_FAIL;
    m_output = "sentinel";

    EXPECT_EQ(Unary(Parser::SyntaxKind::UnaryMinusExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '-' cannot be applied to operand of type 'Ns.MyStruct'");
    ASSERT_EQ(GetStub().walkMethodsRequests.size(), 1U);
    EXPECT_EQ(GetStub().walkMethodsRequests.at(0).callbackCalls, 0U);
    EXPECT_TRUE(GetStub().callFunctionRequests.empty());
}

// A unary operator whose operand argument data cannot be read is not applicable: the handler cannot match the operand
// against the user-defined operator, so it walks no methods and reports the operator as not applicable to the operand.
TEST_F(OperatorsHandlerTest, UnaryOperatorReportsOperatorErrorWhenArgumentDataCannotBeRead)
{
    // -s, where the argument data of the structure operand cannot be read
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    DeclareStructureType(type, typeClass, module, metadataImport);

    FakeValue structureValue;
    structureValue.pExactType = &type;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, structureValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    m_output = "sentinel";

    EXPECT_EQ(Unary(Parser::SyntaxKind::UnaryMinusExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '-' cannot be applied to operand of type 'Ns.MyStruct'");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.argDataRequests.size(), 1U);
    EXPECT_EQ(stub.argDataRequests.at(0), structureValue.AsValue());
    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_TRUE(stub.unaryCalculationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// A unary operator of an operand that is neither a primitive type nor a class or a structure is not supported, so the
// handler reports the operator as not applicable to the operand without any lookup.
TEST_F(OperatorsHandlerTest, UnaryOperatorReportsOperatorErrorForNonPrimitiveOperand)
{
    // -o, where `o` is an object value
    FakeType objectType;
    objectType.elemType = ELEMENT_TYPE_OBJECT;
    FakeValue objectValue;
    objectValue.pExactType = &objectType;

    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, objectValue.AsValue(), ELEMENT_TYPE_OBJECT);
    m_output = "sentinel";

    EXPECT_EQ(Unary(Parser::SyntaxKind::UnaryMinusExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '-' cannot be applied to operand of type 'object'");

    const OperatorsStub &stub = GetStub();
    EXPECT_TRUE(stub.argDataRequests.empty());
    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.unaryCalculationRequests.empty());
}

// An operand whose exact type the debugger cannot read is named as an unknown type in the error message.
TEST_F(OperatorsHandlerTest, UnaryOperatorReportsUnknownTypeNameWhenExactTypeIsMissing)
{
    // -o, where the exact type of `o` cannot be read
    FakeValue unknownValue;
    unknownValue.supportValue2 = false;

    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, unknownValue.AsValue(), ELEMENT_TYPE_OBJECT);
    m_output = "sentinel";

    EXPECT_EQ(Unary(Parser::SyntaxKind::UnaryMinusExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '-' cannot be applied to operand of type '<unknown>'");
}

// A unary operator syntax kind that the stack program never routes to the handler has no operator method and no
// operator symbol, so the handler rejects the opcode without computing anything.
TEST_F(OperatorsHandlerTest, UnaryOperatorFailsForSyntaxKindWithoutOperator)
{
    // The operand is resolved before the opcode is rejected.
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    m_output = "sentinel";

    EXPECT_EQ(Unary(Parser::SyntaxKind::SizeOfExpression, evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(GetStub().frontValueRequests.size(), 1U);
    EXPECT_EQ(GetStub().realValueRequests.size(), 1U);
    EXPECT_TRUE(GetStub().unaryCalculationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// The error message of a failed primitive calculation is reported to the caller, and the result entry stays empty.
TEST_F(OperatorsHandlerTest, UnaryOperatorPropagatesPrimitiveCalculationFailure)
{
    // !a, where the primitive types layer reports an error
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    GetStub().calculateUnaryResult = E_INVALIDARG;
    GetStub().calculateUnaryMessage = "error: Operator '!' cannot be applied to operand of type 'int'";
    m_output = "sentinel";

    EXPECT_EQ(Unary(Parser::SyntaxKind::LogicalNotExpression, evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error: Operator '!' cannot be applied to operand of type 'int'");
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// A unary operator fails when the value of the operand cannot be resolved, and the entry of the operand keeps the
// identifiers that the resolution failed on.
TEST_F(OperatorsHandlerTest, UnaryOperatorFailsWhenOperandIsNotResolved)
{
    // -missing
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "missing");
    GetStub().frontValueMessage = "error: The name 'missing' does not exist in the current context";
    m_output = "sentinel";

    EXPECT_EQ(Unary(Parser::SyntaxKind::UnaryMinusExpression, evalStack), E_FAIL);
    EXPECT_EQ(m_output, "error: The name 'missing' does not exist in the current context");
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"missing"}));
    EXPECT_TRUE(GetStub().realValueRequests.empty());
    EXPECT_TRUE(GetStub().unaryCalculationRequests.empty());
}

// A unary operator fails when the real value of the operand cannot be read; the entry of the operand is already
// cleared for the result and keeps only its literal state.
TEST_F(OperatorsHandlerTest, UnaryOperatorFailsWhenRealValueIsNotResolved)
{
    // -a, where the real value of `a` cannot be read
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &entry = PushIdentifier(evalStack, "a");
    entry.literal = true;
    SetEntryValue("a", m_intValue.AsValue());
    SetRealValue(m_intValue.AsValue(), nullptr, ELEMENT_TYPE_I4, E_FAIL);
    m_output = "sentinel";

    EXPECT_EQ(Unary(Parser::SyntaxKind::UnaryMinusExpression, evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");
    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &resultEntry = evalStack.front();
    EXPECT_TRUE(resultEntry.identifiers.empty());
    EXPECT_FALSE(resultEntry.editable);
    EXPECT_TRUE(resultEntry.literal);
    EXPECT_EQ(resultEntry.trValue.GetPtr(), nullptr);
    EXPECT_TRUE(GetStub().unaryCalculationRequests.empty());
}

// -----------------------------------------------------------------------------
// Coalesce operator
// -----------------------------------------------------------------------------

// The coalesce operator of two string operands checks the left operand for a null reference: a null left operand is
// replaced by the right operand, which is moved into the left stack entry together with its state, so the result of
// the operator points to the right operand.
TEST_F(OperatorsHandlerTest, CoalesceReplacesNullStringOperand)
{
    // a ?? b, where `a` is a null string
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &leftEntry = PushValue(evalStack, m_stringValue.AsValue());
    leftEntry.identifiers.emplace_back("a");
    EvalStackEntry &rightEntry = PushValue(evalStack, m_stringValue2.AsValue());
    rightEntry.identifiers.emplace_back("b");
    rightEntry.editable = true;
    rightEntry.realDisplayTypeName = "Ns.OldType";
    rightEntry.setterData =
        std::make_unique<DNCDbg::Walkers::SetterData>(m_stringValue2.AsValue(), nullptr, &m_operatorFunction);
    SetRealValue(m_stringValue.AsValue(), m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    SetRealValue(m_stringValue2.AsValue(), m_stringValue2.AsValue(), ELEMENT_TYPE_STRING);
    m_stringValue.isNull = true;
    m_output = "sentinel";

    ASSERT_EQ(Coalesce(evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.frontValueRequests.size(), 2U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "b");
    EXPECT_EQ(stub.frontValueRequests.at(0).stackSize, 2U);
    EXPECT_FALSE(stub.frontValueRequests.at(0).receivesSetterData);
    EXPECT_EQ(stub.frontValueRequests.at(1).identifier, "a");
    EXPECT_EQ(stub.frontValueRequests.at(1).stackSize, 1U);
    ASSERT_EQ(stub.realValueRequests.size(), 2U);
    EXPECT_EQ(stub.realValueRequests.at(0).pValue, m_stringValue2.AsValue());
    EXPECT_TRUE(stub.realValueRequests.at(0).receivesElemType);
    EXPECT_EQ(stub.realValueRequests.at(1).pValue, m_stringValue.AsValue());
    EXPECT_TRUE(stub.realValueRequests.at(1).receivesElemType);

    // The null reference check is done on the left operand, and the right operand is not checked.
    EXPECT_EQ(m_stringValue.isNullCalls, 1U);
    EXPECT_EQ(m_stringValue2.isNullCalls, 0U);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"b"}));
    EXPECT_TRUE(entry.editable);
    EXPECT_EQ(entry.realDisplayTypeName, "Ns.OldType");
    EXPECT_EQ(entry.trValue.GetPtr(), m_stringValue2.AsValue());
    ASSERT_NE(entry.setterData, nullptr);
    EXPECT_EQ(entry.setterData->trThisValue.GetPtr(), m_stringValue2.AsValue());
    EXPECT_EQ(entry.setterData->trSetterFunction.GetPtr(), static_cast<ICorDebugFunction *>(&m_operatorFunction));

    // The value and the setter data of the replaced left operand are released, while the right operand stays in the
    // entry that now holds the result of the operator.
    EXPECT_EQ(m_stringValue.m_refCount, 1U);
    EXPECT_EQ(m_stringValue2.m_refCount, 3U);
    EXPECT_EQ(m_operatorFunction.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(m_stringValue2.m_refCount, 1U);
    EXPECT_EQ(m_operatorFunction.m_refCount, 1U);
}

// A non-null string left operand is kept by the coalesce operator, and the right operand is dropped together with its
// stack entry.
TEST_F(OperatorsHandlerTest, CoalesceKeepsNonNullStringOperand)
{
    // a ?? b, where `a` is not a null string
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &leftEntry = PushValue(evalStack, m_stringValue.AsValue());
    leftEntry.identifiers.emplace_back("a");
    leftEntry.editable = true;
    EvalStackEntry &rightEntry = PushValue(evalStack, m_stringValue2.AsValue());
    rightEntry.identifiers.emplace_back("b");
    SetRealValue(m_stringValue.AsValue(), m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    SetRealValue(m_stringValue2.AsValue(), m_stringValue2.AsValue(), ELEMENT_TYPE_STRING);
    m_output = "sentinel";

    ASSERT_EQ(Coalesce(evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(m_stringValue.isNullCalls, 1U);

    // The left operand is not replaced, and the right operand is released with its stack entry.
    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"a"}));
    EXPECT_TRUE(entry.editable);
    EXPECT_EQ(entry.trValue.GetPtr(), m_stringValue.AsValue());
    EXPECT_EQ(m_stringValue.m_refCount, 2U);
    EXPECT_EQ(m_stringValue2.m_refCount, 1U);
    evalStack.clear();
    EXPECT_EQ(m_stringValue.m_refCount, 1U);
}

// The coalesce operator of two operands of the same class type checks the left operand for a null reference and
// replaces it with the right operand when the left operand is null. The metadata names of both operands are resolved
// through the metadata of the class type.
TEST_F(OperatorsHandlerTest, CoalesceReplacesNullClassOperand)
{
    // a ?? b, where `a` is a null reference of the class `Ns.MyClass`
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    DeclareClassType(type, typeClass, module, metadataImport);

    FakeValue classValue;
    FakeValue classValue2;
    classValue.pExactType = &type;
    classValue2.pExactType = &type;
    classValue.isNull = true;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, classValue.AsValue(), ELEMENT_TYPE_CLASS);
    PushOperand(evalStack, classValue2.AsValue(), ELEMENT_TYPE_CLASS);
    m_output = "sentinel";

    ASSERT_EQ(Coalesce(evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    EXPECT_EQ(classValue.getExactTypeCalls, 1U);
    EXPECT_EQ(classValue2.getExactTypeCalls, 1U);
    EXPECT_EQ(classValue.isNullCalls, 1U);
    EXPECT_EQ(classValue2.isNullCalls, 0U);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.trValue.GetPtr(), classValue2.AsValue());
    EXPECT_TRUE(entry.identifiers.empty());
    EXPECT_EQ(classValue.m_refCount, 1U);
    EXPECT_EQ(classValue2.m_refCount, 2U);
}

// A non-null class left operand is kept by the coalesce operator, and the right operand is dropped together with its
// stack entry.
TEST_F(OperatorsHandlerTest, CoalesceKeepsNonNullClassOperand)
{
    // a ?? b, where `a` is a non-null reference of the class `Ns.MyClass`
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    DeclareClassType(type, typeClass, module, metadataImport);

    FakeValue classValue;
    FakeValue classValue2;
    classValue.pExactType = &type;
    classValue2.pExactType = &type;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, classValue.AsValue(), ELEMENT_TYPE_CLASS);
    PushOperand(evalStack, classValue2.AsValue(), ELEMENT_TYPE_CLASS);

    ASSERT_EQ(Coalesce(evalStack), S_OK);

    EXPECT_EQ(classValue.isNullCalls, 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.trValue.GetPtr(), classValue.AsValue());
    EXPECT_EQ(classValue.m_refCount, 2U);
    EXPECT_EQ(classValue2.m_refCount, 1U);
}

// The coalesce operator of two operands of different class types is not applicable, so the handler reports the
// operator with the display names of the operands, without checking any of them for null.
TEST_F(OperatorsHandlerTest, CoalesceReportsErrorForDifferentClassTypes)
{
    // a ?? b, where `a` is of the class `Ns.MyClass` and `b` is of the class `Ns.OtherClass`
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    DeclareClassType(type, typeClass, module, metadataImport);
    FakeClass otherTypeClass;
    FakeType otherType;
    SetUpClassType(otherType, otherTypeClass, metadataImport.AddTypeDef(W("Ns.OtherClass")), module, metadataImport);

    FakeValue classValue;
    FakeValue otherClassValue;
    classValue.pExactType = &type;
    otherClassValue.pExactType = &otherType;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, classValue.AsValue(), ELEMENT_TYPE_CLASS);
    PushOperand(evalStack, otherClassValue.AsValue(), ELEMENT_TYPE_CLASS);
    m_output = "sentinel";

    EXPECT_EQ(Coalesce(evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output,
              "error CS0019: Operator ?? cannot be applied to operands of type 'Ns.MyClass' and 'Ns.OtherClass'");
    EXPECT_EQ(classValue.isNullCalls, 0U);
    EXPECT_EQ(otherClassValue.isNullCalls, 0U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), classValue.AsValue());
}

// The coalesce operator of two primitive operands is not supported, so the handler reports the operator with the names
// of the operand types.
TEST_F(OperatorsHandlerTest, CoalesceReportsErrorForPrimitiveOperands)
{
    // n ?? n
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_intValue.AsValue(), ELEMENT_TYPE_I4);
    PushOperand(evalStack, m_intValue2.AsValue(), ELEMENT_TYPE_I4);
    m_output = "sentinel";

    EXPECT_EQ(Coalesce(evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error CS0019: Operator ?? cannot be applied to operands of type 'int' and 'int'");

    // The right operand is already consumed, while the left operand keeps its value.
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), m_intValue.AsValue());
}

// The coalesce operator of a string operand and a class operand is not applicable, so the handler reports the operator
// with the display names of the operand types.
TEST_F(OperatorsHandlerTest, CoalesceReportsErrorForStringAndClassOperands)
{
    // str ?? a, where `a` is a reference of the class `Ns.MyClass`
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    DeclareClassType(type, typeClass, module, metadataImport);

    FakeValue classValue;
    classValue.pExactType = &type;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    PushOperand(evalStack, classValue.AsValue(), ELEMENT_TYPE_CLASS);
    m_output = "sentinel";

    EXPECT_EQ(Coalesce(evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error CS0019: Operator ?? cannot be applied to operands of type 'string' and 'Ns.MyClass'");
    EXPECT_EQ(classValue.isNullCalls, 0U);
}

// Operands whose exact types the debugger cannot read are named as unknown types in the error message.
TEST_F(OperatorsHandlerTest, CoalesceReportsUnknownTypeNamesWhenExactTypesAreMissing)
{
    FakeValue unknownValue;
    FakeValue unknownValue2;
    unknownValue.supportValue2 = false;
    unknownValue2.supportValue2 = false;

    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, unknownValue.AsValue(), ELEMENT_TYPE_I4);
    PushOperand(evalStack, unknownValue2.AsValue(), ELEMENT_TYPE_I4);
    m_output = "sentinel";

    EXPECT_EQ(Coalesce(evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error CS0019: Operator ?? cannot be applied to operands of type '<unknown>' and '<unknown>'");
}

// The coalesce operator cannot compare the class types when the metadata name of a class operand cannot be resolved,
// so the handler reports the operator as not applicable to the operands and names the unresolved type as unknown.
TEST_F(OperatorsHandlerTest, CoalesceReportsUnknownTypeNameWhenClassMetadataIsMissing)
{
    // a ?? b, where `a` is a reference of the class `Ns.MyClass` and the exact type of `b` cannot be read
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    DeclareClassType(type, typeClass, module, metadataImport);

    FakeValue classValue;
    FakeValue classValue2;
    classValue.pExactType = &type;
    classValue2.pExactType = &type;
    classValue2.getExactTypeResult = E_FAIL;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, classValue.AsValue(), ELEMENT_TYPE_CLASS);
    PushOperand(evalStack, classValue2.AsValue(), ELEMENT_TYPE_CLASS);
    m_output = "sentinel";

    EXPECT_EQ(Coalesce(evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error CS0019: Operator ?? cannot be applied to operands of type 'Ns.MyClass' and '<unknown>'");
    EXPECT_EQ(classValue.isNullCalls, 0U);
    EXPECT_EQ(classValue2.isNullCalls, 0U);

    // The right operand is already consumed, while the left operand keeps its value.
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), classValue.AsValue());
}

// The coalesce operator cannot compare the class types when the metadata name of a class operand cannot be resolved;
// the handler reports the operator as not applicable to the operands and names the unresolved type as unknown.
TEST_F(OperatorsHandlerTest, CoalesceReportsUnknownTypeNameWhenLeftClassMetadataIsMissing)
{
    // a ?? b, where `a` is a reference of the class `Ns.MyClass` and the exact type of `a` cannot be read
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    DeclareClassType(type, typeClass, module, metadataImport);

    FakeValue classValue;
    FakeValue classValue2;
    classValue.pExactType = &type;
    classValue2.pExactType = &type;
    classValue.getExactTypeResult = E_FAIL;
    std::list<EvalStackEntry> evalStack;
    PushOperand(evalStack, classValue.AsValue(), ELEMENT_TYPE_CLASS);
    PushOperand(evalStack, classValue2.AsValue(), ELEMENT_TYPE_CLASS);
    m_output = "sentinel";

    EXPECT_EQ(Coalesce(evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "error CS0019: Operator ?? cannot be applied to operands of type '<unknown>' and 'Ns.MyClass'");
    EXPECT_EQ(classValue.isNullCalls, 0U);
    EXPECT_EQ(classValue2.isNullCalls, 0U);

    // The right operand is already consumed, while the left operand keeps its value.
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), classValue.AsValue());
}

// The coalesce operator fails when the left operand value has no reference value interface, since the handler cannot
// check it for a null reference. The right operand is already consumed.
TEST_F(OperatorsHandlerTest, CoalesceFailsWhenReferenceValueIsNotAvailable)
{
    // a ?? b, where the null reference of `a` cannot be read
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "a");
    PushIdentifier(evalStack, "b");
    SetEntryValue("a", m_stringValue.AsValue());
    SetEntryValue("b", m_stringValue2.AsValue());
    SetRealValue(m_stringValue.AsValue(), m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    SetRealValue(m_stringValue2.AsValue(), m_stringValue2.AsValue(), ELEMENT_TYPE_STRING);
    m_stringValue.supportReferenceValue = false;
    m_output = "sentinel";

    EXPECT_EQ(Coalesce(evalStack), E_NOINTERFACE);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(m_stringValue.isNullCalls, 0U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"a"}));
}

// The coalesce operator fails when the null reference check of the left operand fails, and the right operand stays
// consumed.
TEST_F(OperatorsHandlerTest, CoalescePropagatesNullCheckFailure)
{
    // a ?? b, where the null reference check of `a` fails
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "a");
    PushIdentifier(evalStack, "b");
    SetEntryValue("a", m_stringValue.AsValue());
    SetEntryValue("b", m_stringValue2.AsValue());
    SetRealValue(m_stringValue.AsValue(), m_stringValue.AsValue(), ELEMENT_TYPE_STRING);
    SetRealValue(m_stringValue2.AsValue(), m_stringValue2.AsValue(), ELEMENT_TYPE_STRING);
    m_stringValue.isNullResult = E_FAIL;
    m_output = "sentinel";

    EXPECT_EQ(Coalesce(evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(m_stringValue.isNullCalls, 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"a"}));
}

// The coalesce operator fails when the value of the right operand cannot be resolved; both operands stay on the stack.
TEST_F(OperatorsHandlerTest, CoalesceFailsWhenRightOperandIsNotResolved)
{
    // a ?? missing
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "a");
    PushIdentifier(evalStack, "missing");
    SetEntryValue("a", m_stringValue.AsValue());
    GetStub().frontValueMessage = "error: The name 'missing' does not exist in the current context";
    m_output = "sentinel";

    EXPECT_EQ(Coalesce(evalStack), E_FAIL);
    EXPECT_EQ(m_output, "error: The name 'missing' does not exist in the current context");
    ASSERT_EQ(evalStack.size(), 2U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"missing"}));
    EXPECT_TRUE(GetStub().realValueRequests.empty());
}

// The coalesce operator fails when the real value of the right operand cannot be read; the right operand is not
// consumed, since it is dropped from the stack only after its real value is read.
TEST_F(OperatorsHandlerTest, CoalesceFailsWhenRightRealValueIsNotResolved)
{
    // a ?? b, where the real value of `b` cannot be read
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "a");
    PushIdentifier(evalStack, "b");
    SetEntryValue("a", m_stringValue.AsValue());
    SetEntryValue("b", m_stringValue2.AsValue());
    SetRealValue(m_stringValue2.AsValue(), nullptr, ELEMENT_TYPE_STRING, E_FAIL);
    m_output = "sentinel";

    EXPECT_EQ(Coalesce(evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(m_stringValue.isNullCalls, 0U);
    ASSERT_EQ(evalStack.size(), 2U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"b"}));
    EXPECT_EQ(evalStack.back().identifiers, std::vector<std::string>({"a"}));
    ASSERT_EQ(GetStub().realValueRequests.size(), 1U);
    EXPECT_EQ(GetStub().realValueRequests.at(0).pValue, m_stringValue2.AsValue());
}

// The coalesce operator fails when the value of the left operand cannot be resolved; the right operand is already
// consumed.
TEST_F(OperatorsHandlerTest, CoalesceFailsWhenLeftOperandIsNotResolved)
{
    // missing ?? b
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "missing");
    PushIdentifier(evalStack, "b");
    SetEntryValue("b", m_stringValue2.AsValue());
    SetRealValue(m_stringValue2.AsValue(), m_stringValue2.AsValue(), ELEMENT_TYPE_STRING);
    GetStub().frontValueMessage = "error: The name 'missing' does not exist in the current context";
    m_output = "sentinel";

    EXPECT_EQ(Coalesce(evalStack), E_FAIL);
    EXPECT_EQ(m_output, "error: The name 'missing' does not exist in the current context");
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"missing"}));
    ASSERT_EQ(GetStub().realValueRequests.size(), 1U);
    EXPECT_EQ(GetStub().realValueRequests.at(0).pValue, m_stringValue2.AsValue());
}

// The coalesce operator fails when the real value of the left operand cannot be read; the right operand is already
// consumed.
TEST_F(OperatorsHandlerTest, CoalesceFailsWhenLeftRealValueIsNotResolved)
{
    // a ?? b, where the real value of `a` cannot be read
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "a");
    PushIdentifier(evalStack, "b");
    SetEntryValue("a", m_stringValue.AsValue());
    SetEntryValue("b", m_stringValue2.AsValue());
    SetRealValue(m_stringValue2.AsValue(), m_stringValue2.AsValue(), ELEMENT_TYPE_STRING);
    SetRealValue(m_stringValue.AsValue(), nullptr, ELEMENT_TYPE_STRING, E_FAIL);
    m_output = "sentinel";

    EXPECT_EQ(Coalesce(evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(m_stringValue.isNullCalls, 0U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"a"}));
}

// -----------------------------------------------------------------------------
// The `sizeof` operator
// -----------------------------------------------------------------------------

// The `sizeof` operator of a value reports the size of the value through the primitive types layer, and the result
// replaces the operand in its stack entry.
TEST_F(OperatorsHandlerTest, SizeOfReportsSizeOfPredefinedType)
{
    // sizeof(int)
    FakeValue intValue;
    intValue.elemType = ELEMENT_TYPE_I4;
    intValue.size = intSize;
    FakeValue resultValue;
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &entry = PushValue(evalStack, intValue.AsValue());
    entry.identifiers.emplace_back("int");
    entry.literal = true;
    GetStub().pPrimitiveValue = resultValue.AsValue();
    GetStub().valueDataSize = sizeof(uint32_t);
    m_output = "sentinel";

    ASSERT_EQ(SizeOf(evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    EXPECT_EQ(intValue.getTypeCalls, 1U);
    EXPECT_EQ(intValue.getSizeCalls, 1U);
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    EXPECT_TRUE(GetStub().frontTypeRequests.empty());
    ASSERT_EQ(GetStub().valueDataCreationRequests.size(), 1U);
    EXPECT_EQ(GetStub().valueDataCreationRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().valueDataCreationRequests.at(0).elemType, ELEMENT_TYPE_U4);
    EXPECT_TRUE(GetStub().valueDataCreationRequests.at(0).hasValueData);
    ASSERT_EQ(GetStub().valueDataCreationRequests.at(0).valueData.size(), sizeof(uint32_t));
    uint32_t size = 0;
    std::memcpy(&size, GetStub().valueDataCreationRequests.at(0).valueData.data(), sizeof(size));
    EXPECT_EQ(size, intSize);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &resultEntry = evalStack.front();
    EXPECT_EQ(&resultEntry, &entry);
    EXPECT_EQ(resultEntry.trValue.GetPtr(), resultValue.AsValue());
    EXPECT_TRUE(resultEntry.identifiers.empty());
    EXPECT_FALSE(resultEntry.literal);
    EXPECT_FALSE(resultEntry.editable);
    EXPECT_FALSE(resultEntry.preventBinding);
    EXPECT_EQ(resultEntry.setterData, nullptr);
}

// The size of a class value is the size of the object that the reference points to, so the handler dereferences the
// reference value and reads the size of the object instead of the size of the reference.
TEST_F(OperatorsHandlerTest, SizeOfDereferencesClassReference)
{
    // sizeof(a), where `a` is a reference of a class
    FakeValue referenceValue;
    referenceValue.elemType = ELEMENT_TYPE_CLASS;
    referenceValue.size = referenceSize;
    FakeValue objectValue;
    objectValue.elemType = ELEMENT_TYPE_CLASS;
    objectValue.size = objectSize;
    FakeValue resultValue;
    std::list<EvalStackEntry> evalStack;
    PushValue(evalStack, referenceValue.AsValue());
    SetDereference(referenceValue.AsValue(), objectValue.AsValue());
    GetStub().pPrimitiveValue = resultValue.AsValue();
    GetStub().valueDataSize = sizeof(uint32_t);

    ASSERT_EQ(SizeOf(evalStack), S_OK);

    EXPECT_EQ(referenceValue.getTypeCalls, 1U);
    EXPECT_EQ(referenceValue.getSizeCalls, 0U);
    EXPECT_EQ(objectValue.getSizeCalls, 1U);
    ASSERT_EQ(GetStub().dereferenceRequests.size(), 1U);
    EXPECT_EQ(GetStub().dereferenceRequests.at(0), referenceValue.AsValue());
    ASSERT_EQ(GetStub().valueDataCreationRequests.size(), 1U);
    ASSERT_EQ(GetStub().valueDataCreationRequests.at(0).valueData.size(), sizeof(uint32_t));
    uint32_t size = 0;
    std::memcpy(&size, GetStub().valueDataCreationRequests.at(0).valueData.data(), sizeof(size));
    EXPECT_EQ(size, objectSize);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), resultValue.AsValue());
}

// The size of a structure type is the size of a default value of the structure: the handler resolves the type through
// the stack machine helper, creates the default value through the evaluation exec helpers, unboxes it through the
// evaluation value helpers and reads the size of the unboxed value.
TEST_F(OperatorsHandlerTest, SizeOfReportsSizeOfStructureType)
{
    // sizeof(Ns.MyStruct)
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    DeclareStructureType(type, typeClass, module, metadataImport);

    FakeValue createdValue;
    FakeValue unboxedValue;
    unboxedValue.elemType = ELEMENT_TYPE_VALUETYPE;
    unboxedValue.size = structureSize;
    FakeValue resultValue;
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "Ns.MyStruct");
    SetEntryType("Ns.MyStruct", &type);
    SetDereference(createdValue.AsValue(), unboxedValue.AsValue());
    GetStub().pValueTypeValue = createdValue.AsValue();
    GetStub().pPrimitiveValue = resultValue.AsValue();
    GetStub().valueDataSize = sizeof(uint32_t);
    m_output = "sentinel";

    ASSERT_EQ(SizeOf(evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    const OperatorsStub &stub = GetStub();
    ASSERT_EQ(stub.frontTypeRequests.size(), 1U);
    EXPECT_EQ(stub.frontTypeRequests.at(0).identifier, "Ns.MyStruct");
    EXPECT_EQ(stub.frontTypeRequests.at(0).stackSize, 1U);
    ASSERT_EQ(stub.createValueTypeRequests.size(), 1U);
    EXPECT_EQ(stub.createValueTypeRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.createValueTypeRequests.at(0).pClass, static_cast<ICorDebugClass *>(&typeClass));
    EXPECT_FALSE(stub.createValueTypeRequests.at(0).hasValueData);
    ASSERT_EQ(stub.dereferenceRequests.size(), 1U);
    EXPECT_EQ(stub.dereferenceRequests.at(0), createdValue.AsValue());
    EXPECT_EQ(createdValue.getSizeCalls, 0U);
    EXPECT_EQ(unboxedValue.getSizeCalls, 1U);
    ASSERT_EQ(stub.valueDataCreationRequests.size(), 1U);
    ASSERT_EQ(stub.valueDataCreationRequests.at(0).valueData.size(), sizeof(uint32_t));
    uint32_t size = 0;
    std::memcpy(&size, stub.valueDataCreationRequests.at(0).valueData.data(), sizeof(size));
    EXPECT_EQ(size, structureSize);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &resultEntry = evalStack.front();
    EXPECT_EQ(resultEntry.trValue.GetPtr(), resultValue.AsValue());
    EXPECT_TRUE(resultEntry.identifiers.empty());
}

// The `sizeof` operator fails when the element type of the value cannot be read, and the entry of the operand keeps
// its value.
TEST_F(OperatorsHandlerTest, SizeOfFailsWhenElementTypeCannotBeRead)
{
    // sizeof(int), where the element type of the value cannot be read
    FakeValue intValue;
    intValue.elemType = ELEMENT_TYPE_I4;
    intValue.getTypeResult = E_FAIL;
    std::list<EvalStackEntry> evalStack;
    PushValue(evalStack, intValue.AsValue());
    m_output = "sentinel";

    EXPECT_EQ(SizeOf(evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(intValue.getTypeCalls, 1U);
    EXPECT_EQ(intValue.getSizeCalls, 0U);
    EXPECT_TRUE(GetStub().valueDataCreationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), intValue.AsValue());
}

// The `sizeof` operator fails when the size of the value cannot be read, and the entry of the operand keeps its value.
TEST_F(OperatorsHandlerTest, SizeOfFailsWhenSizeCannotBeRead)
{
    // sizeof(int), where the size of the value cannot be read
    FakeValue intValue;
    intValue.elemType = ELEMENT_TYPE_I4;
    intValue.getSizeResult = E_FAIL;
    std::list<EvalStackEntry> evalStack;
    PushValue(evalStack, intValue.AsValue());
    m_output = "sentinel";

    EXPECT_EQ(SizeOf(evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(intValue.getSizeCalls, 1U);
    EXPECT_TRUE(GetStub().valueDataCreationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), intValue.AsValue());
}

// The `sizeof` operator fails when the object of a class reference cannot be dereferenced, and the size of the
// reference is not read.
TEST_F(OperatorsHandlerTest, SizeOfFailsWhenDereferenceFails)
{
    // sizeof(a), where `a` is a reference of a class that cannot be dereferenced
    FakeValue referenceValue;
    referenceValue.elemType = ELEMENT_TYPE_CLASS;
    std::list<EvalStackEntry> evalStack;
    PushValue(evalStack, referenceValue.AsValue());
    SetDereference(referenceValue.AsValue(), nullptr, FALSE, E_ACCESSDENIED);

    EXPECT_EQ(SizeOf(evalStack), E_ACCESSDENIED);
    EXPECT_EQ(referenceValue.getSizeCalls, 0U);
    EXPECT_TRUE(GetStub().valueDataCreationRequests.empty());
}

// The `sizeof` operator fails when the size of the object of a class reference cannot be read, and the size of the
// reference is not read either.
TEST_F(OperatorsHandlerTest, SizeOfFailsWhenObjectSizeCannotBeRead)
{
    // sizeof(a), where `a` is a reference of a class whose object size cannot be read
    FakeValue referenceValue;
    referenceValue.elemType = ELEMENT_TYPE_CLASS;
    referenceValue.size = referenceSize;
    FakeValue objectValue;
    objectValue.elemType = ELEMENT_TYPE_CLASS;
    objectValue.getSizeResult = E_FAIL;
    std::list<EvalStackEntry> evalStack;
    PushValue(evalStack, referenceValue.AsValue());
    SetDereference(referenceValue.AsValue(), objectValue.AsValue());
    m_output = "sentinel";

    EXPECT_EQ(SizeOf(evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(referenceValue.getSizeCalls, 0U);
    EXPECT_EQ(objectValue.getSizeCalls, 1U);
    EXPECT_TRUE(GetStub().valueDataCreationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), referenceValue.AsValue());
}

// The `sizeof` operator fails when the type of the operand cannot be resolved, and the message of the type lookup is
// reported to the caller.
TEST_F(OperatorsHandlerTest, SizeOfFailsWhenTypeIsNotResolved)
{
    // sizeof(Missing)
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "Missing");
    GetStub().frontTypeMessage = "error: The type or namespace name 'Missing' couldn't be found";
    m_output = "sentinel";

    EXPECT_EQ(SizeOf(evalStack), E_FAIL);
    EXPECT_EQ(m_output, "error: The type or namespace name 'Missing' couldn't be found");
    ASSERT_EQ(GetStub().frontTypeRequests.size(), 1U);
    EXPECT_EQ(GetStub().frontTypeRequests.at(0).identifier, "Missing");
    EXPECT_TRUE(GetStub().createValueTypeRequests.empty());
    EXPECT_TRUE(GetStub().valueDataCreationRequests.empty());
}

// A type lookup that succeeds without reporting a type leaves the `sizeof` operator without a type to measure, so the
// handler reports the operator as not implemented yet and keeps the entry of the operand.
TEST_F(OperatorsHandlerTest, SizeOfReportsNotImplementedWhenTypeIsMissing)
{
    // sizeof(Missing), where the type lookup reports no type
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "Missing");
    SetEntryType("Missing", nullptr);
    m_output = "sentinel";

    EXPECT_EQ(SizeOf(evalStack), E_NOTIMPL);
    EXPECT_EQ(m_output, "sentinel");
    ASSERT_EQ(GetStub().frontTypeRequests.size(), 1U);
    EXPECT_TRUE(GetStub().createValueTypeRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"Missing"}));
}

// The `sizeof` operator measures only the structure types, so a type of another kind is rejected.
TEST_F(OperatorsHandlerTest, SizeOfFailsForNonValueTypeType)
{
    // sizeof(Ns.MyClass), where the type is a class
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    DeclareClassType(type, typeClass, module, metadataImport);

    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "Ns.MyClass");
    SetEntryType("Ns.MyClass", &type);
    m_output = "sentinel";

    EXPECT_EQ(SizeOf(evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_TRUE(GetStub().createValueTypeRequests.empty());
    EXPECT_TRUE(GetStub().valueDataCreationRequests.empty());
}

// The `sizeof` operator fails when the class of the structure type cannot be read, and no default value is created.
TEST_F(OperatorsHandlerTest, SizeOfFailsWhenClassCannotBeRead)
{
    // sizeof(Ns.MyStruct), where the class of the type cannot be read
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    DeclareStructureType(type, typeClass, module, metadataImport);
    type.getClassResult = E_FAIL;

    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "Ns.MyStruct");
    SetEntryType("Ns.MyStruct", &type);
    m_output = "sentinel";

    EXPECT_EQ(SizeOf(evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_TRUE(GetStub().createValueTypeRequests.empty());
    EXPECT_TRUE(GetStub().valueDataCreationRequests.empty());
}

// The `sizeof` operator fails when the element type of the structure type cannot be read, and no default value is
// created.
TEST_F(OperatorsHandlerTest, SizeOfFailsWhenTypeElementTypeCannotBeRead)
{
    // sizeof(Ns.MyStruct), where the element type of the type cannot be read
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    DeclareStructureType(type, typeClass, module, metadataImport);
    type.getTypeResult = E_FAIL;

    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "Ns.MyStruct");
    SetEntryType("Ns.MyStruct", &type);
    m_output = "sentinel";

    EXPECT_EQ(SizeOf(evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_TRUE(GetStub().createValueTypeRequests.empty());
    EXPECT_TRUE(GetStub().valueDataCreationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"Ns.MyStruct"}));
}

// The `sizeof` operator fails when the default value of the structure cannot be created, and the entry of the operand
// keeps its identifiers.
TEST_F(OperatorsHandlerTest, SizeOfFailsWhenValueTypeCreationFails)
{
    // sizeof(Ns.MyStruct), where the creation of the default value fails
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    DeclareStructureType(type, typeClass, module, metadataImport);
    GetStub().createValueTypeResult = E_OUTOFMEMORY;

    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "Ns.MyStruct");
    SetEntryType("Ns.MyStruct", &type);
    m_output = "sentinel";

    EXPECT_EQ(SizeOf(evalStack), E_OUTOFMEMORY);
    EXPECT_EQ(m_output, "sentinel");
    ASSERT_EQ(GetStub().createValueTypeRequests.size(), 1U);
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"Ns.MyStruct"}));
}

// The `sizeof` operator fails when the default value of the structure cannot be unboxed, and the size of the created
// value is not read.
TEST_F(OperatorsHandlerTest, SizeOfFailsWhenValueTypeDereferenceFails)
{
    // sizeof(Ns.MyStruct), where the default value of the structure cannot be unboxed
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    DeclareStructureType(type, typeClass, module, metadataImport);

    FakeValue createdValue;
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "Ns.MyStruct");
    SetEntryType("Ns.MyStruct", &type);
    SetDereference(createdValue.AsValue(), nullptr, FALSE, E_ACCESSDENIED);
    GetStub().pValueTypeValue = createdValue.AsValue();

    EXPECT_EQ(SizeOf(evalStack), E_ACCESSDENIED);
    EXPECT_EQ(createdValue.getSizeCalls, 0U);
    EXPECT_TRUE(GetStub().valueDataCreationRequests.empty());
}

// The `sizeof` operator fails when the size of the unboxed default value of the structure cannot be read, and the
// entry of the operand keeps its identifiers.
TEST_F(OperatorsHandlerTest, SizeOfFailsWhenStructureSizeCannotBeRead)
{
    // sizeof(Ns.MyStruct), where the size of the default value cannot be read
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType type;
    DeclareStructureType(type, typeClass, module, metadataImport);

    FakeValue createdValue;
    FakeValue unboxedValue;
    unboxedValue.elemType = ELEMENT_TYPE_VALUETYPE;
    unboxedValue.getSizeResult = E_FAIL;
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "Ns.MyStruct");
    SetEntryType("Ns.MyStruct", &type);
    SetDereference(createdValue.AsValue(), unboxedValue.AsValue());
    GetStub().pValueTypeValue = createdValue.AsValue();
    m_output = "sentinel";

    EXPECT_EQ(SizeOf(evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(unboxedValue.getSizeCalls, 1U);
    EXPECT_TRUE(GetStub().valueDataCreationRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"Ns.MyStruct"}));
}

// The `sizeof` operator fails when the result value cannot be created, and the entry of the operand is already cleared
// for the result.
TEST_F(OperatorsHandlerTest, SizeOfFailsWhenResultCreationFails)
{
    // sizeof(int), where the creation of the result value fails
    FakeValue intValue;
    intValue.elemType = ELEMENT_TYPE_I4;
    intValue.size = intSize;
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &entry = PushValue(evalStack, intValue.AsValue());
    entry.identifiers.emplace_back("int");
    GetStub().createICorValueResult = E_OUTOFMEMORY;
    m_output = "sentinel";

    EXPECT_EQ(SizeOf(evalStack), E_OUTOFMEMORY);
    EXPECT_EQ(m_output, "sentinel");
    ASSERT_EQ(GetStub().valueDataCreationRequests.size(), 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_TRUE(evalStack.front().identifiers.empty());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

} // unnamed namespace
