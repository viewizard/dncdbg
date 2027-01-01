// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The stack machine (src/debugger/evaluation/stackmachine/stackmachine.cpp): the evaluation of an expression and the
// setting of a value of the debuggee from an expression.
//
// The stack machine evaluates an expression with the stack machine run, which leaves the entry of the result on the
// evaluation stack, and resolves the value of the front stack entry with the stack machine helper. The evaluation
// reports the value of the result, its real display type name and, when the caller asks for it, the editable state of
// the result and the setter data of a property: a property with a setter is editable, while a property without a
// setter is not, and the setter data is requested from the helper only when the caller asks for the editable state or
// for the setter data itself.
//
// Setting a value evaluates the expression the same way and converts the value of the expression to the type of the
// destination value: a value of the type of the destination value is copied, a class or a string is copied by its
// reference, a value of another type is converted with the conversion operator of the source type or of the
// destination type, and two primitive values of different types are converted by the primitive types layer, which
// converts an integer literal with the constant expression conversion rules of ECMA-334.
//
// The run, the stack machine helper, the conversion operator call and the primitive types layer are replaced by the
// doubles of stackmachine_test_stub.cpp (see stackmachine_test_util.h), and the thread, the types and the functions
// of the debuggee are served by the doubles of unit-tests/metadata/helpers_test_util.h. The metadata helpers
// (MetadataHelpers) are the real ones, so the tests check the names that the stack machine compares. The tests check
// what the stack machine passed to every layer, what it reported and what it left in the output and in the values of
// the debuggee, and that every reference that the stack machine took is released.

#include "debugger/evaluation/stackmachine/stackmachine.h"
#include "unit-tests/debugger/evaluation/stackmachine/stackmachine_test_util.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace
{

namespace EvalStackMachine = DNCDbg::EvalStackMachine;

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::ToRelease;
using DNCDbg::WSTRING;
using DNCDbg::Walkers::SetterData;

using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeFunction;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeThread;
using MetadataTestUtil::FakeType;

using StackMachineTestUtil::FakeValue;
using StackMachineTestUtil::GetStub;
using StackMachineTestUtil::StackMachineStub;

// The expression that the tests evaluate, the output that an evaluation without a message keeps, and the messages
// that the run and the stack machine helper write into the output of a failed evaluation.
constexpr std::string_view expressionText = "a + b";
constexpr std::string_view initialOutput = "sentinel";
constexpr std::string_view runMessage = "Invalid syntax kind.";
constexpr std::string_view helperMessage = "error: The name 'a' does not exist in the current context";

// The real display type name of the value of a stack entry and the addresses of the references of the cast tests.
constexpr std::string_view realDisplayTypeNameText = "int[]";
constexpr CORDB_ADDRESS sourceAddress = 0x1000U;
constexpr CORDB_ADDRESS destinationAddress = 0x2000U;
constexpr CORDB_ADDRESS convertedAddress = 0x3000U;

// The bytes of the source value and of the destination value of a copy: the two values differ in every byte, so a
// test checks that the copy wrote the whole source value. A value type that fits the copy buffer of the stack machine
// is copied through the buffer on the stack, while the larger value type does not fit the buffer; the size of a
// primitive value is the size of its element type in bytes.
constexpr uint8_t sourceByte = 0x5AU;
constexpr uint8_t destinationByte = 0xA5U;
constexpr size_t primitiveValueSize = sizeof(int32_t);
constexpr size_t copyBufferSize = 16U;
constexpr size_t largeValueSize = 24U;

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

// Declares a value type with the metadata name `metadataName` in the metadata of the fake module and wires the type to
// its fake class, so the real metadata helpers resolve the metadata name of the type the way they resolve the name of
// a value type of a real module.
void DeclareValueType(FakeType &type, FakeClass &typeClass, const WSTRING &metadataName, FakeModule &module,
                      FakeMetaDataImport &metadataImport)
{
    SetUpValueType(type, typeClass, metadataImport.AddTypeDef(metadataName), module, metadataImport);
}

// Declares a class with the metadata name `metadataName` in the metadata of the fake module and wires the class type
// to its fake class the same way as DeclareValueType() declares a value type.
void DeclareClassType(FakeType &type, FakeClass &typeClass, const WSTRING &metadataName, FakeModule &module,
                      FakeMetaDataImport &metadataImport)
{
    SetUpClassType(type, typeClass, metadataImport.AddTypeDef(metadataName), module, metadataImport);
}

// Checks that the destination value of a copy holds `size` bytes of the source value, i.e. that the copy wrote the
// whole source value to the destination value.
void ExpectCopiedBytes(const FakeValue &value, size_t size)
{
    EXPECT_EQ(value.bytes, std::vector<uint8_t>(size, sourceByte));
}

// The format specifier of an evaluation and the format specifier that the run receives: the evaluation adds the
// WalkContainerMembers flag to every specifier, since the member access of an expression walks the members of the
// containers.
struct SpecifierCase
{
    FormatSpecifier specifier;
    FormatSpecifier expectedSpecifier;
};

constexpr std::array specifierCases{
    SpecifierCase{FormatSpecifier::None, FormatSpecifier::WalkContainerMembers},
    SpecifierCase{FormatSpecifier::HexadecimalInteger,
                  FormatSpecifier::HexadecimalInteger | FormatSpecifier::WalkContainerMembers},
    SpecifierCase{FormatSpecifier::Dynamic | FormatSpecifier::DecimalInteger,
                  FormatSpecifier::Dynamic | FormatSpecifier::DecimalInteger | FormatSpecifier::WalkContainerMembers},
    SpecifierCase{FormatSpecifier::WalkContainerMembers, FormatSpecifier::WalkContainerMembers}};

// A literal and the element types of the source and of the destination of the primitive types conversion: a literal
// of an integer element type follows the constant expression conversion rules of ECMA-334, while a literal of another
// element type and a value that is not a literal follow the regular implicit numeric conversion.
struct LiteralConversionCase
{
    bool isLiteral;
    CorElementType sourceElemType;
    CorElementType destinationElemType;
    bool expectLiteralConversion;
};

constexpr std::array literalConversionCases{LiteralConversionCase{true, ELEMENT_TYPE_I4, ELEMENT_TYPE_U1, true},
                                            LiteralConversionCase{true, ELEMENT_TYPE_I8, ELEMENT_TYPE_I4, true},
                                            LiteralConversionCase{true, ELEMENT_TYPE_R8, ELEMENT_TYPE_I4, false},
                                            LiteralConversionCase{false, ELEMENT_TYPE_I4, ELEMENT_TYPE_I8, false}};

// The element types of the source value and of the destination value of a cast that the stack machine cannot
// convert, and the result that the cast reports.
struct UnsupportedCastCase
{
    CorElementType sourceElemType;
    CorElementType destinationElemType;
    HRESULT expectedResult;
};

constexpr std::array unsupportedCastCases{UnsupportedCastCase{ELEMENT_TYPE_I4, ELEMENT_TYPE_SZARRAY, E_INVALIDARG},
                                          UnsupportedCastCase{ELEMENT_TYPE_SZARRAY, ELEMENT_TYPE_I4, E_INVALIDARG},
                                          UnsupportedCastCase{ELEMENT_TYPE_SZARRAY, ELEMENT_TYPE_SZARRAY, E_NOTIMPL},
                                          UnsupportedCastCase{ELEMENT_TYPE_ARRAY, ELEMENT_TYPE_ARRAY, E_NOTIMPL}};

// The failure of the copy of a value through the generic value interface: the value that does not report the generic
// value interface or the step of the copy that fails.
enum class ValueCopyFailure : uint8_t
{
    SourceInterface,
    DestinationInterface,
    ReadSize,
    ReadData,
    WriteData
};

// The failure of a copy through the generic value interface and the result that the copy reports.
struct ValueCopyFailureCase
{
    ValueCopyFailure failure;
    HRESULT expectedResult;
};

constexpr std::array valueCopyFailureCases{ValueCopyFailureCase{ValueCopyFailure::SourceInterface, E_NOINTERFACE},
                                           ValueCopyFailureCase{ValueCopyFailure::DestinationInterface, E_NOINTERFACE},
                                           ValueCopyFailureCase{ValueCopyFailure::ReadSize, E_FAIL},
                                           ValueCopyFailureCase{ValueCopyFailure::ReadData, E_FAIL},
                                           ValueCopyFailureCase{ValueCopyFailure::WriteData, E_FAIL}};

// The failure of the copy of a reference: the reference that does not report the reference value interface or the
// address of the reference that cannot be read or written.
enum class ReferenceCopyFailure : uint8_t
{
    SourceInterface,
    DestinationInterface,
    ReadAddress,
    WriteAddress
};

// The failure of a copy of a reference and the result that the copy reports.
struct ReferenceCopyFailureCase
{
    ReferenceCopyFailure failure;
    HRESULT expectedResult;
};

constexpr std::array referenceCopyFailureCases{
    ReferenceCopyFailureCase{ReferenceCopyFailure::SourceInterface, E_NOINTERFACE},
    ReferenceCopyFailureCase{ReferenceCopyFailure::DestinationInterface, E_NOINTERFACE},
    ReferenceCopyFailureCase{ReferenceCopyFailure::ReadAddress, E_FAIL},
    ReferenceCopyFailureCase{ReferenceCopyFailure::WriteAddress, E_FAIL}};

// The failure of the metadata name lookup of a value: whether the value reports the value type interface, the number
// of the exact type requests that the value receives and the result that the cast reports.
struct MetadataFailureCase
{
    bool supportValue2;
    size_t expectedGetExactTypeCalls;
    HRESULT expectedResult;
};

constexpr std::array metadataFailureCases{MetadataFailureCase{false, 0U, E_NOINTERFACE},
                                          MetadataFailureCase{true, 1U, E_FAIL}};

// The fixture of the stack machine tests. The fixture wires the thread, the forced `this` value, the real display type
// name and the output of the evaluation into the calls and keeps the results of the calls.
class StackMachineTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = StackMachineStub{};
    }

    void TearDown() override
    {
        GetStub() = StackMachineStub{};
    }

    // Evaluates the expression with the fixture thread, frame level, forced `this` value and output, and keeps the
    // real display type name of the evaluation in the fixture. The result value is reported to the caller, which owns
    // its reference, or, when the caller passes none, released by the fixture before it returns to the test.
    [[nodiscard]] HRESULT Evaluate(const std::string &expression, FormatSpecifier specifier = FormatSpecifier::None,
                                   bool *pEditable = nullptr, std::unique_ptr<SetterData> *pResultSetterData = nullptr,
                                   ICorDebugValue **ppResultValue = nullptr)
    {
        ToRelease<ICorDebugValue> trResultValue;
        return EvalStackMachine::EvaluateExpression(&m_thread, FrameLevel(2), expression, specifier,
                                                    m_forcedThisValue.AsValue(),
                                                    ppResultValue != nullptr ? ppResultValue : &trResultValue,
                                                    &m_realDisplayTypeName, m_output, pEditable, pResultSetterData);
    }

    // Sets the destination value from the expression with the fixture thread, frame level and output.
    [[nodiscard]] HRESULT SetValue(const std::string &expression, ICorDebugValue *pValue)
    {
        return EvalStackMachine::SetValueByExpression(&m_thread, FrameLevel(2), pValue, expression, m_output);
    }

    // Configures the run to leave a single stack entry on the evaluation stack, whose value the value helper reports
    // as the given value, so the evaluation of the expression succeeds with one stack entry.
    static void SetUpFrontValue(ICorDebugValue *pValue)
    {
        GetStub().runEntries = {StackMachineStub::StackEntry{}};
        GetStub().pFrontValue = pValue;
    }

    // Configures the real value and the element type that the cast reads for the value, or the result that the read
    // fails with.
    static void SetRealValue(ICorDebugValue *pValue, ICorDebugValue *pRealValue, CorElementType elemType,
                             HRESULT hr = S_OK)
    {
        GetStub().realValues[pValue] = StackMachineStub::RealValue{pRealValue, elemType, hr};
    }

  public:

    // The thread and the forced `this` value of the debuggee, the real display type name of the evaluation and the
    // output of the evaluation.
    FakeThread m_thread;
    FakeValue m_forcedThisValue;
    std::string m_realDisplayTypeName;
    std::string m_output;
};

// -----------------------------------------------------------------------------
// The evaluation of an expression
// -----------------------------------------------------------------------------

// The evaluation passes the expression and the evaluation data of the caller to the run: the thread, the frame level,
// the format specifier with the added WalkContainerMembers flag, with which the member access of the expression walks
// the members of the containers, and the forced `this` value. The run receives an empty evaluation stack and the
// output of the caller.
TEST_F(StackMachineTest, PassesTheExpressionAndEvaluationDataToRun)
{
    FakeValue value;

    for (const SpecifierCase &specifierCase : specifierCases)
    {
        SCOPED_TRACE(static_cast<uint16_t>(specifierCase.specifier));
        GetStub() = StackMachineStub{};
        m_output = std::string(initialOutput);
        SetUpFrontValue(value.AsValue());

        ASSERT_EQ(Evaluate(std::string(expressionText), specifierCase.specifier), S_OK);
        EXPECT_EQ(m_output, initialOutput);

        const StackMachineStub &stub = GetStub();
        ASSERT_EQ(stub.runRequests.size(), 1U);
        const StackMachineStub::RunRequest &request = stub.runRequests.at(0);
        EXPECT_EQ(request.ed.pThread, &m_thread);
        EXPECT_EQ(request.ed.frameLevel, FrameLevel(2));
        EXPECT_EQ(request.ed.specifier, specifierCase.expectedSpecifier);
        EXPECT_EQ(request.ed.pForcedThisValue, m_forcedThisValue.AsValue());
        EXPECT_EQ(request.expression, expressionText);
        EXPECT_EQ(request.stackSize, 0U);
        EXPECT_EQ(request.outputBefore, initialOutput);

        // The evaluation keeps no reference to the result value, so only the reference of the caller is left.
        EXPECT_EQ(value.m_refCount, 1U);
    }
}

// The evaluation reports the value of the front stack entry and moves the real display type name of the entry out of
// the stack. The reference of the result value belongs to the caller.
TEST_F(StackMachineTest, ReturnsTheResultValueAndTheRealDisplayTypeName)
{
    FakeValue value;
    ToRelease<ICorDebugValue> trResultValue;
    StackMachineStub &stub = GetStub();
    SetUpFrontValue(value.AsValue());
    stub.runEntries.at(0).realDisplayTypeName = std::string(realDisplayTypeNameText);

    ASSERT_EQ(Evaluate(std::string(expressionText), FormatSpecifier::None, nullptr, nullptr, &trResultValue), S_OK);
    EXPECT_TRUE(m_output.empty());
    EXPECT_EQ(trResultValue.GetPtr(), value.AsValue());
    EXPECT_EQ(m_realDisplayTypeName, realDisplayTypeNameText);
    EXPECT_EQ(value.getReferenceValueCalls, 0U);
    EXPECT_EQ(value.getValueCalls, 0U);
    EXPECT_EQ(value.m_refCount, 2U);
    trResultValue.Free();
    EXPECT_EQ(value.m_refCount, 1U);
}

// The run leaves the entry that holds a value on the evaluation stack, and the evaluation releases the entry before it
// returns, so the entry keeps no reference to the value once the evaluation reports the result.
TEST_F(StackMachineTest, ReleasesTheValueOfTheStackEntry)
{
    FakeValue value;
    ToRelease<ICorDebugValue> trResultValue;
    SetUpFrontValue(value.AsValue());
    GetStub().runEntries.at(0).pValue = value.AsValue();

    ASSERT_EQ(Evaluate(std::string(expressionText), FormatSpecifier::None, nullptr, nullptr, &trResultValue), S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), value.AsValue());
    // Only the reference of the test and the reference of the result are left.
    EXPECT_EQ(value.m_refCount, 2U);

    trResultValue.Free();
    EXPECT_EQ(value.m_refCount, 1U);
}

// The value helper receives the evaluation data of the run, the evaluation stack with the entry that the run left on
// it and the output of the evaluation. The evaluation does not ask the helper for the setter data of the entry when
// the caller asks neither for the editable state nor for the setter data, and leaves the output of the evaluation
// unchanged when the helper writes no message.
TEST_F(StackMachineTest, PassesTheEvaluationDataToTheValueHelper)
{
    FakeValue value;
    SetUpFrontValue(value.AsValue());
    m_output = std::string(initialOutput);

    ASSERT_EQ(Evaluate(std::string(expressionText), FormatSpecifier::Dynamic), S_OK);
    EXPECT_EQ(m_output, initialOutput);

    const StackMachineStub &stub = GetStub();
    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    const StackMachineStub::FrontValueRequest &request = stub.frontValueRequests.at(0);
    EXPECT_EQ(request.ed.pThread, &m_thread);
    EXPECT_EQ(request.ed.frameLevel, FrameLevel(2));
    EXPECT_EQ(request.ed.specifier, FormatSpecifier::Dynamic | FormatSpecifier::WalkContainerMembers);
    EXPECT_EQ(request.ed.pForcedThisValue, m_forcedThisValue.AsValue());
    EXPECT_EQ(request.stackSize, 1U);
    EXPECT_FALSE(request.receivesSetterData);
    EXPECT_EQ(request.outputBefore, initialOutput);
}

// The evaluation reports the value of the expression without the real display type name, the editable state and the
// setter data when the caller does not ask for them, and passes the missing forced `this` value to the run.
TEST_F(StackMachineTest, EvaluatesWithoutTheOptionalResults)
{
    FakeValue value;
    SetUpFrontValue(value.AsValue());
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalStackMachine::EvaluateExpression(&m_thread, FrameLevel(2), std::string(expressionText),
                                                   FormatSpecifier::None, nullptr, &trResultValue, nullptr, m_output),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), value.AsValue());
    EXPECT_TRUE(m_realDisplayTypeName.empty());

    const StackMachineStub &stub = GetStub();
    ASSERT_EQ(stub.runRequests.size(), 1U);
    EXPECT_EQ(stub.runRequests.at(0).ed.pForcedThisValue, nullptr);
    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    EXPECT_FALSE(stub.frontValueRequests.at(0).receivesSetterData);
}

// -----------------------------------------------------------------------------
// The editable state and the setter data of the evaluation
// -----------------------------------------------------------------------------

// The evaluation asks the value helper for the setter data of the front stack entry when the caller asks for the
// editable state of the result, and reports the state of an entry that is not editable.
TEST_F(StackMachineTest, RequestsSetterDataForTheEditableState)
{
    FakeValue value;
    SetUpFrontValue(value.AsValue());
    bool editable = true;

    ASSERT_EQ(Evaluate(std::string(expressionText), FormatSpecifier::None, &editable), S_OK);

    const StackMachineStub &stub = GetStub();
    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    EXPECT_TRUE(stub.frontValueRequests.at(0).receivesSetterData);
    EXPECT_FALSE(editable);
}

// The evaluation asks the value helper for the setter data of the front stack entry when the caller asks for the
// setter data of a property, and reports the setter data of the entry to the caller.
TEST_F(StackMachineTest, RequestsSetterDataForTheSetterData)
{
    FakeFunction setterFunction;
    FakeValue value;
    SetUpFrontValue(value.AsValue());
    GetStub().runEntries.at(0).editable = true;
    GetStub().frontSetterData.create = true;
    GetStub().frontSetterData.pSetterFunction = &setterFunction;
    std::unique_ptr<SetterData> setterData;

    ASSERT_EQ(Evaluate(std::string(expressionText), FormatSpecifier::None, nullptr, &setterData), S_OK);

    const StackMachineStub &stub = GetStub();
    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    EXPECT_TRUE(stub.frontValueRequests.at(0).receivesSetterData);
    ASSERT_NE(setterData, nullptr);
    EXPECT_EQ(setterData->trSetterFunction.GetPtr(), &setterFunction);
}

// An editable entry is editable, whether the helper reports the setter data of a property or not: the entry of a
// variable reports none, while the entry of a property reports the setter data of the property.
TEST_F(StackMachineTest, ReportsTheEditableStateOfAnEditableEntry)
{
    FakeFunction setterFunction;

    for (const bool createSetterData : {false, true})
    {
        SCOPED_TRACE(createSetterData);
        GetStub() = StackMachineStub{};
        FakeValue value;
        SetUpFrontValue(value.AsValue());
        GetStub().runEntries.at(0).editable = true;
        GetStub().frontSetterData.create = createSetterData;
        GetStub().frontSetterData.pSetterFunction = createSetterData ? &setterFunction : nullptr;
        bool editable = false;

        ASSERT_EQ(Evaluate(std::string(expressionText), FormatSpecifier::None, &editable), S_OK);
        EXPECT_TRUE(editable);
        EXPECT_EQ(value.m_refCount, 1U);
    }
}

// The setter data that the caller does not ask for is released before the evaluation returns, so an evaluation that
// reports the editable state of a property alone keeps no reference to the property, to its type or to its setter.
TEST_F(StackMachineTest, ReleasesTheSetterDataOfAnEditableProperty)
{
    FakeValue thisValue;
    FakeType propertyType;
    FakeFunction setterFunction;
    FakeValue value;
    SetUpFrontValue(value.AsValue());
    GetStub().runEntries.at(0).editable = true;
    GetStub().frontSetterData.create = true;
    GetStub().frontSetterData.pThisValue = thisValue.AsValue();
    GetStub().frontSetterData.pPropertyType = &propertyType;
    GetStub().frontSetterData.pSetterFunction = &setterFunction;
    bool editable = false;

    ASSERT_EQ(Evaluate(std::string(expressionText), FormatSpecifier::None, &editable), S_OK);
    EXPECT_TRUE(editable);
    EXPECT_EQ(thisValue.m_refCount, 1U);
    EXPECT_EQ(propertyType.m_refCount, 1U);
    EXPECT_EQ(setterFunction.m_refCount, 1U);
    EXPECT_EQ(value.m_refCount, 1U);
}

// A property without a setter is not editable, since the value of the property cannot be assigned.
TEST_F(StackMachineTest, ReportsNotEditableForAPropertyWithoutSetter)
{
    FakeValue thisValue;
    FakeValue value;
    SetUpFrontValue(value.AsValue());
    GetStub().runEntries.at(0).editable = true;
    GetStub().frontSetterData.create = true;
    GetStub().frontSetterData.pThisValue = thisValue.AsValue();
    bool editable = true;
    std::unique_ptr<SetterData> setterData;

    ASSERT_EQ(Evaluate(std::string(expressionText), FormatSpecifier::None, &editable, &setterData), S_OK);
    EXPECT_FALSE(editable);
    ASSERT_NE(setterData, nullptr);
    EXPECT_EQ(setterData->trSetterFunction.GetPtr(), nullptr);
}

// The evaluation reports the setter data of an editable property to the caller, which owns the setter data. The setter
// data holds the references to the property, which are released together with the setter data.
TEST_F(StackMachineTest, ReturnsTheSetterDataOfAProperty)
{
    FakeValue thisValue;
    FakeType propertyType;
    FakeFunction setterFunction;
    FakeValue value;
    SetUpFrontValue(value.AsValue());
    GetStub().runEntries.at(0).editable = true;
    GetStub().frontSetterData.create = true;
    GetStub().frontSetterData.pThisValue = thisValue.AsValue();
    GetStub().frontSetterData.pPropertyType = &propertyType;
    GetStub().frontSetterData.pSetterFunction = &setterFunction;
    bool editable = false;
    std::unique_ptr<SetterData> setterData;

    ASSERT_EQ(Evaluate(std::string(expressionText), FormatSpecifier::None, &editable, &setterData), S_OK);
    EXPECT_TRUE(editable);
    ASSERT_NE(setterData, nullptr);
    EXPECT_EQ(setterData->trThisValue.GetPtr(), thisValue.AsValue());
    EXPECT_EQ(setterData->trPropertyType.GetPtr(), &propertyType);
    EXPECT_EQ(setterData->trSetterFunction.GetPtr(), &setterFunction);
    EXPECT_EQ(thisValue.m_refCount, 2U);
    EXPECT_EQ(propertyType.m_refCount, 2U);
    EXPECT_EQ(setterFunction.m_refCount, 2U);

    setterData.reset();
    EXPECT_EQ(thisValue.m_refCount, 1U);
    EXPECT_EQ(propertyType.m_refCount, 1U);
    EXPECT_EQ(setterFunction.m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// The failures of the evaluation
// -----------------------------------------------------------------------------

// A failed run fails the evaluation: the evaluation reports the result of the run, keeps the message that the run
// wrote into the output, does not resolve the front stack entry and leaves the results of the caller untouched.
TEST_F(StackMachineTest, FailsWhenTheRunFails)
{
    ToRelease<ICorDebugValue> trResultValue;
    StackMachineStub &stub = GetStub();
    stub.runResult = E_INVALIDARG;
    stub.runMessage = std::string(runMessage);
    m_output = std::string(initialOutput);
    m_realDisplayTypeName = std::string(realDisplayTypeNameText);
    bool editable = true;
    std::unique_ptr<SetterData> setterData;

    ASSERT_EQ(Evaluate(std::string(expressionText), FormatSpecifier::None, &editable, &setterData, &trResultValue),
              E_INVALIDARG);
    EXPECT_EQ(m_output, runMessage);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_EQ(m_realDisplayTypeName, realDisplayTypeNameText);
    EXPECT_TRUE(editable);
    EXPECT_EQ(setterData, nullptr);
    EXPECT_TRUE(stub.frontValueRequests.empty());
}

// A failed value helper fails the evaluation: the evaluation reports the result of the helper, keeps the message that
// the helper wrote into the output, does not report the real display type name, the editable state or the setter data
// of the front stack entry and releases the value that the entry of the run holds.
TEST_F(StackMachineTest, FailsWhenTheValueHelperFails)
{
    FakeValue value;
    ToRelease<ICorDebugValue> trResultValue;
    StackMachineStub &stub = GetStub();
    SetUpFrontValue(value.AsValue());
    stub.runEntries.at(0).pValue = value.AsValue();
    stub.runEntries.at(0).realDisplayTypeName = std::string(realDisplayTypeNameText);
    stub.runEntries.at(0).editable = true;
    stub.frontValueResult = E_FAIL;
    stub.frontValueMessage = std::string(helperMessage);
    m_output = std::string(initialOutput);
    bool editable = true;
    std::unique_ptr<SetterData> setterData;

    ASSERT_EQ(Evaluate(std::string(expressionText), FormatSpecifier::None, &editable, &setterData, &trResultValue),
              E_FAIL);
    EXPECT_EQ(m_output, helperMessage);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_TRUE(m_realDisplayTypeName.empty());
    EXPECT_TRUE(editable);
    EXPECT_EQ(setterData, nullptr);
    EXPECT_EQ(value.m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// Setting a value from an expression
// -----------------------------------------------------------------------------

// Setting a value evaluates the expression with the run and resolves the value of the expression with the value
// helper: the run receives the thread, the frame level, the format specifier of the caller as is, without the
// WalkContainerMembers flag, no forced `this` value, an empty evaluation stack and the output of the caller.
TEST_F(StackMachineTest, SetValuePassesTheExpressionAndEvaluationDataToRun)
{
    FakeValue source;
    FakeValue sourceRealValue;
    FakeValue destination;
    FakeValue destinationRealValue;
    SetUpFrontValue(source.AsValue());
    SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_I4);
    SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_I4);
    sourceRealValue.bytes.assign(primitiveValueSize, sourceByte);
    destinationRealValue.bytes.assign(primitiveValueSize, destinationByte);
    m_output = std::string(initialOutput);

    ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), S_OK);
    EXPECT_EQ(m_output, initialOutput);
    ExpectCopiedBytes(destinationRealValue, primitiveValueSize);

    const StackMachineStub &stub = GetStub();
    ASSERT_EQ(stub.runRequests.size(), 1U);
    const StackMachineStub::RunRequest &request = stub.runRequests.at(0);
    EXPECT_EQ(request.ed.pThread, &m_thread);
    EXPECT_EQ(request.ed.frameLevel, FrameLevel(2));
    EXPECT_EQ(request.ed.specifier, FormatSpecifier::None);
    EXPECT_EQ(request.ed.pForcedThisValue, nullptr);
    EXPECT_EQ(request.expression, expressionText);
    EXPECT_EQ(request.stackSize, 0U);
    EXPECT_EQ(request.outputBefore, initialOutput);

    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    EXPECT_EQ(stub.frontValueRequests.at(0).ed.specifier, FormatSpecifier::None);
    EXPECT_EQ(stub.frontValueRequests.at(0).stackSize, 1U);
    EXPECT_FALSE(stub.frontValueRequests.at(0).receivesSetterData);
}

// A primitive value of the element type of the destination value is copied through the generic value interface: the
// cast reads the size and the data of the real source value and writes the data of the real destination value,
// without a metadata name lookup and without a call of the primitive types layer or of a conversion operator.
TEST_F(StackMachineTest, SetValueCopiesAPrimitiveValueOfTheSameType)
{
    FakeValue source;
    FakeValue sourceRealValue;
    FakeValue destination;
    FakeValue destinationRealValue;
    SetUpFrontValue(source.AsValue());
    SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_I4);
    SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_I4);
    sourceRealValue.bytes.assign(primitiveValueSize, sourceByte);
    destinationRealValue.bytes.assign(primitiveValueSize, destinationByte);

    ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), S_OK);

    ExpectCopiedBytes(destinationRealValue, primitiveValueSize);
    EXPECT_EQ(sourceRealValue.getSizeCalls, 1U);
    EXPECT_EQ(sourceRealValue.getValueCalls, 1U);
    EXPECT_EQ(sourceRealValue.getExactTypeCalls, 0U);
    EXPECT_EQ(destinationRealValue.setValueCalls, 1U);
    EXPECT_EQ(destinationRealValue.getValueCalls, 0U);
    EXPECT_EQ(destinationRealValue.getExactTypeCalls, 0U);

    const StackMachineStub &stub = GetStub();
    ASSERT_EQ(stub.realValueRequests.size(), 2U);
    EXPECT_EQ(stub.realValueRequests.at(0).pValue, source.AsValue());
    EXPECT_TRUE(stub.realValueRequests.at(0).receivesElemType);
    EXPECT_EQ(stub.realValueRequests.at(1).pValue, destination.AsValue());
    EXPECT_TRUE(stub.implicitCastRequests.empty());
    EXPECT_TRUE(stub.implicitCastLiteralRequests.empty());
    EXPECT_TRUE(stub.castOperatorRequests.empty());

    EXPECT_EQ(source.m_refCount, 1U);
    EXPECT_EQ(sourceRealValue.m_refCount, 1U);
    EXPECT_EQ(destinationRealValue.m_refCount, 1U);
}

// Value type values of the same metadata type are copied through the generic value interface, after the stack machine
// checks that both values report the same metadata type name. A value that fits the copy buffer of the stack machine
// is copied through the buffer on the stack, while a larger value is copied through a buffer on the heap.
TEST_F(StackMachineTest, SetValueCopiesAValueTypeOfTheSameType)
{
    for (const size_t valueSize : {copyBufferSize, largeValueSize})
    {
        SCOPED_TRACE(valueSize);
        GetStub() = StackMachineStub{};
        FakeMetaDataImport metadataImport;
        FakeModule module;
        FakeClass sourceClass;
        FakeClass destinationClass;
        FakeType sourceType;
        FakeType destinationType;
        FakeValue source;
        FakeValue sourceRealValue;
        FakeValue destination;
        FakeValue destinationRealValue;
        DeclareValueType(sourceType, sourceClass, W("Ns.MyStruct"), module, metadataImport);
        DeclareValueType(destinationType, destinationClass, W("Ns.MyStruct"), module, metadataImport);
        sourceRealValue.pExactType = &sourceType;
        destinationRealValue.pExactType = &destinationType;
        sourceRealValue.bytes.assign(valueSize, sourceByte);
        destinationRealValue.bytes.assign(valueSize, destinationByte);
        SetUpFrontValue(source.AsValue());
        SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
        SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_VALUETYPE);

        ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), S_OK);

        ExpectCopiedBytes(destinationRealValue, valueSize);
        EXPECT_EQ(sourceRealValue.getExactTypeCalls, 1U);
        EXPECT_EQ(destinationRealValue.getExactTypeCalls, 1U);
        EXPECT_EQ(sourceRealValue.getValueCalls, 1U);
        EXPECT_EQ(destinationRealValue.setValueCalls, 1U);
        EXPECT_TRUE(GetStub().castOperatorRequests.empty());
        EXPECT_TRUE(GetStub().implicitCastRequests.empty());
        EXPECT_EQ(sourceRealValue.m_refCount, 1U);
        EXPECT_EQ(destinationRealValue.m_refCount, 1U);
    }
}

// Class values of the same metadata type are copied by their reference: the cast sets the address of the real
// destination reference to the address of the real source reference, without reading the data of the values.
TEST_F(StackMachineTest, SetValueCopiesTheReferenceOfAClassValue)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass sourceClass;
    FakeClass destinationClass;
    FakeType sourceType;
    FakeType destinationType;
    FakeValue source;
    FakeValue sourceRealValue;
    FakeValue destination;
    FakeValue destinationRealValue;
    DeclareClassType(sourceType, sourceClass, W("Ns.MyClass"), module, metadataImport);
    DeclareClassType(destinationType, destinationClass, W("Ns.MyClass"), module, metadataImport);
    sourceRealValue.pExactType = &sourceType;
    destinationRealValue.pExactType = &destinationType;
    sourceRealValue.address = sourceAddress;
    destinationRealValue.address = destinationAddress;
    SetUpFrontValue(source.AsValue());
    SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_CLASS);
    SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_CLASS);

    ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), S_OK);

    EXPECT_EQ(destinationRealValue.address, sourceAddress);
    EXPECT_EQ(sourceRealValue.getReferenceValueCalls, 1U);
    EXPECT_EQ(destinationRealValue.setReferenceValueCalls, 1U);
    EXPECT_EQ(sourceRealValue.getExactTypeCalls, 1U);
    EXPECT_EQ(destinationRealValue.getExactTypeCalls, 1U);
    EXPECT_EQ(sourceRealValue.getSizeCalls, 0U);
    EXPECT_EQ(sourceRealValue.getValueCalls, 0U);
    EXPECT_EQ(destinationRealValue.setValueCalls, 0U);
    EXPECT_TRUE(GetStub().castOperatorRequests.empty());
    EXPECT_EQ(sourceRealValue.m_refCount, 1U);
    EXPECT_EQ(destinationRealValue.m_refCount, 1U);
}

// String values are copied by their reference as well, without a metadata name lookup, since the stack machine
// compares the metadata names of the value types and of the classes only.
TEST_F(StackMachineTest, SetValueCopiesTheReferenceOfAStringValue)
{
    FakeValue source;
    FakeValue sourceRealValue;
    FakeValue destination;
    FakeValue destinationRealValue;
    sourceRealValue.address = sourceAddress;
    destinationRealValue.address = destinationAddress;
    SetUpFrontValue(source.AsValue());
    SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_STRING);
    SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_STRING);

    ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), S_OK);

    EXPECT_EQ(destinationRealValue.address, sourceAddress);
    EXPECT_EQ(sourceRealValue.getReferenceValueCalls, 1U);
    EXPECT_EQ(destinationRealValue.setReferenceValueCalls, 1U);
    EXPECT_EQ(sourceRealValue.getExactTypeCalls, 0U);
    EXPECT_EQ(destinationRealValue.getExactTypeCalls, 0U);
    EXPECT_TRUE(GetStub().castOperatorRequests.empty());
    EXPECT_EQ(sourceRealValue.m_refCount, 1U);
    EXPECT_EQ(destinationRealValue.m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// The conversion of the value of an expression
// -----------------------------------------------------------------------------

// A value of another type than the destination value is converted with the conversion operator of the source type: the
// stack machine asks for the `op_Implicit` operator of the source type that converts the source value to the type of
// the destination value, reads the real value of the converted value and copies it to the destination value.
TEST_F(StackMachineTest, SetValueConvertsTheValueWithTheSourceCastOperator)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass sourceClass;
    FakeType sourceType;
    FakeValue source;
    FakeValue sourceRealValue;
    FakeValue destination;
    FakeValue destinationRealValue;
    FakeValue converted;
    FakeValue convertedRealValue;
    DeclareValueType(sourceType, sourceClass, W("Ns.MyStruct"), module, metadataImport);
    sourceRealValue.pExactType = &sourceType;
    sourceRealValue.bytes.assign(copyBufferSize, sourceByte);
    destinationRealValue.bytes.assign(primitiveValueSize, destinationByte);
    convertedRealValue.bytes.assign(primitiveValueSize, sourceByte);
    SetUpFrontValue(source.AsValue());
    SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_I4);
    SetRealValue(converted.AsValue(), convertedRealValue.AsValue(), ELEMENT_TYPE_I4);
    GetStub().castOperatorResults = {StackMachineStub::CastOperatorResult{converted.AsValue(), S_OK}};

    ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), S_OK);

    ExpectCopiedBytes(destinationRealValue, primitiveValueSize);

    const StackMachineStub &stub = GetStub();
    ASSERT_EQ(stub.castOperatorRequests.size(), 1U);
    const StackMachineStub::CastOperatorRequest &request = stub.castOperatorRequests.at(0);
    EXPECT_EQ(request.opName, "op_Implicit");
    EXPECT_EQ(request.pValue, sourceRealValue.AsValue());
    EXPECT_EQ(request.pTypeRetValue, destinationRealValue.AsValue());
    EXPECT_EQ(request.pTypeValue, sourceRealValue.AsValue());
    EXPECT_EQ(request.ed.pThread, &m_thread);
    EXPECT_EQ(request.ed.frameLevel, FrameLevel(2));
    EXPECT_EQ(request.ed.specifier, FormatSpecifier::None);
    EXPECT_EQ(request.ed.pForcedThisValue, nullptr);

    ASSERT_EQ(stub.realValueRequests.size(), 3U);
    EXPECT_EQ(stub.realValueRequests.at(0).pValue, source.AsValue());
    EXPECT_EQ(stub.realValueRequests.at(1).pValue, destination.AsValue());
    EXPECT_EQ(stub.realValueRequests.at(2).pValue, converted.AsValue());
    EXPECT_TRUE(stub.implicitCastRequests.empty());

    EXPECT_EQ(source.m_refCount, 1U);
    EXPECT_EQ(sourceRealValue.m_refCount, 1U);
    EXPECT_EQ(converted.m_refCount, 1U);
    EXPECT_EQ(convertedRealValue.m_refCount, 1U);
    EXPECT_EQ(destinationRealValue.m_refCount, 1U);
}

// A class value of another metadata type is converted with the conversion operator of the source type, and the
// converted value is copied by its reference: the stack machine asks for the `op_Implicit` operator of the source
// type that converts the source value to the type of the destination value, and sets the address of the destination
// reference to the address of the converted value, without a metadata name lookup of the converted value.
TEST_F(StackMachineTest, SetValueCopiesTheReferenceOfAConvertedClassValue)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass sourceClass;
    FakeClass destinationClass;
    FakeType sourceType;
    FakeType destinationType;
    FakeValue source;
    FakeValue sourceRealValue;
    FakeValue destination;
    FakeValue destinationRealValue;
    FakeValue converted;
    FakeValue convertedRealValue;
    DeclareClassType(sourceType, sourceClass, W("Ns.MyClass"), module, metadataImport);
    DeclareClassType(destinationType, destinationClass, W("Ns.OtherClass"), module, metadataImport);
    sourceRealValue.pExactType = &sourceType;
    destinationRealValue.pExactType = &destinationType;
    sourceRealValue.address = sourceAddress;
    destinationRealValue.address = destinationAddress;
    convertedRealValue.address = convertedAddress;
    SetUpFrontValue(source.AsValue());
    SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_CLASS);
    SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_CLASS);
    SetRealValue(converted.AsValue(), convertedRealValue.AsValue(), ELEMENT_TYPE_CLASS);
    GetStub().castOperatorResults = {StackMachineStub::CastOperatorResult{converted.AsValue(), S_OK}};

    ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), S_OK);

    EXPECT_EQ(destinationRealValue.address, convertedAddress);
    EXPECT_EQ(convertedRealValue.getReferenceValueCalls, 1U);
    EXPECT_EQ(destinationRealValue.setReferenceValueCalls, 1U);
    EXPECT_EQ(sourceRealValue.getReferenceValueCalls, 0U);
    EXPECT_EQ(sourceRealValue.getExactTypeCalls, 1U);
    EXPECT_EQ(destinationRealValue.getExactTypeCalls, 1U);
    EXPECT_EQ(convertedRealValue.getExactTypeCalls, 0U);
    EXPECT_EQ(sourceRealValue.getSizeCalls, 0U);
    EXPECT_EQ(sourceRealValue.getValueCalls, 0U);
    EXPECT_EQ(destinationRealValue.setValueCalls, 0U);

    const StackMachineStub &stub = GetStub();
    ASSERT_EQ(stub.castOperatorRequests.size(), 1U);
    const StackMachineStub::CastOperatorRequest &request = stub.castOperatorRequests.at(0);
    EXPECT_EQ(request.opName, "op_Implicit");
    EXPECT_EQ(request.pValue, sourceRealValue.AsValue());
    EXPECT_EQ(request.pTypeRetValue, destinationRealValue.AsValue());
    EXPECT_EQ(request.pTypeValue, sourceRealValue.AsValue());

    ASSERT_EQ(stub.realValueRequests.size(), 3U);
    EXPECT_EQ(stub.realValueRequests.at(0).pValue, source.AsValue());
    EXPECT_EQ(stub.realValueRequests.at(1).pValue, destination.AsValue());
    EXPECT_EQ(stub.realValueRequests.at(2).pValue, converted.AsValue());

    EXPECT_EQ(source.m_refCount, 1U);
    EXPECT_EQ(sourceRealValue.m_refCount, 1U);
    EXPECT_EQ(converted.m_refCount, 1U);
    EXPECT_EQ(convertedRealValue.m_refCount, 1U);
    EXPECT_EQ(destinationRealValue.m_refCount, 1U);
}

// A value type of another metadata type is converted with the conversion operator of the destination type, since the
// conversion operator of the source type is not found: the stack machine asks for the `op_Implicit` operator of the
// destination type that takes the source value and copies the converted value to the destination value.
TEST_F(StackMachineTest, SetValueConvertsTheValueWithTheDestinationCastOperator)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass sourceClass;
    FakeClass destinationClass;
    FakeType sourceType;
    FakeType destinationType;
    FakeValue source;
    FakeValue sourceRealValue;
    FakeValue destination;
    FakeValue destinationRealValue;
    FakeValue converted;
    FakeValue convertedRealValue;
    DeclareValueType(sourceType, sourceClass, W("Ns.MyStruct"), module, metadataImport);
    DeclareValueType(destinationType, destinationClass, W("Ns.OtherStruct"), module, metadataImport);
    sourceRealValue.pExactType = &sourceType;
    destinationRealValue.pExactType = &destinationType;
    sourceRealValue.bytes.assign(copyBufferSize, sourceByte);
    destinationRealValue.bytes.assign(copyBufferSize, destinationByte);
    convertedRealValue.bytes.assign(copyBufferSize, sourceByte);
    SetUpFrontValue(source.AsValue());
    SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetRealValue(converted.AsValue(), convertedRealValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    GetStub().castOperatorResults = {StackMachineStub::CastOperatorResult{nullptr, E_FAIL},
                                     StackMachineStub::CastOperatorResult{converted.AsValue(), S_OK}};

    ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), S_OK);

    ExpectCopiedBytes(destinationRealValue, copyBufferSize);

    const StackMachineStub &stub = GetStub();
    ASSERT_EQ(stub.castOperatorRequests.size(), 2U);
    const StackMachineStub::CastOperatorRequest &sourceRequest = stub.castOperatorRequests.at(0);
    EXPECT_EQ(sourceRequest.opName, "op_Implicit");
    EXPECT_EQ(sourceRequest.pValue, sourceRealValue.AsValue());
    EXPECT_EQ(sourceRequest.pTypeRetValue, destinationRealValue.AsValue());
    EXPECT_EQ(sourceRequest.pTypeValue, sourceRealValue.AsValue());
    const StackMachineStub::CastOperatorRequest &destinationRequest = stub.castOperatorRequests.at(1);
    EXPECT_EQ(destinationRequest.opName, "op_Implicit");
    EXPECT_EQ(destinationRequest.pValue, destinationRealValue.AsValue());
    EXPECT_EQ(destinationRequest.pTypeRetValue, destinationRealValue.AsValue());
    EXPECT_EQ(destinationRequest.pTypeValue, sourceRealValue.AsValue());
    EXPECT_EQ(destinationRequest.ed.pThread, &m_thread);

    ASSERT_EQ(stub.realValueRequests.size(), 3U);
    EXPECT_EQ(stub.realValueRequests.at(2).pValue, converted.AsValue());
    EXPECT_EQ(convertedRealValue.getValueCalls, 1U);
    EXPECT_EQ(converted.m_refCount, 1U);
    EXPECT_EQ(convertedRealValue.m_refCount, 1U);
}

// Two values of different metadata types without a conversion operator fail the cast with the result of the last
// conversion operator call, and leave the destination value unchanged.
TEST_F(StackMachineTest, SetValueFailsWhenNeitherTypeDeclaresTheCastOperator)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass sourceClass;
    FakeClass destinationClass;
    FakeType sourceType;
    FakeType destinationType;
    FakeValue source;
    FakeValue sourceRealValue;
    FakeValue destination;
    FakeValue destinationRealValue;
    DeclareClassType(sourceType, sourceClass, W("Ns.MyClass"), module, metadataImport);
    DeclareClassType(destinationType, destinationClass, W("Ns.OtherClass"), module, metadataImport);
    sourceRealValue.pExactType = &sourceType;
    destinationRealValue.pExactType = &destinationType;
    sourceRealValue.address = sourceAddress;
    destinationRealValue.address = destinationAddress;
    SetUpFrontValue(source.AsValue());
    SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_CLASS);
    SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_CLASS);
    GetStub().castOperatorResults = {StackMachineStub::CastOperatorResult{nullptr, E_FAIL},
                                     StackMachineStub::CastOperatorResult{nullptr, E_NOTIMPL}};

    ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), E_NOTIMPL);

    const StackMachineStub &stub = GetStub();
    EXPECT_EQ(stub.castOperatorRequests.size(), 2U);
    EXPECT_EQ(stub.realValueRequests.size(), 2U);
    EXPECT_EQ(destinationRealValue.address, destinationAddress);
    EXPECT_EQ(destinationRealValue.setReferenceValueCalls, 0U);
    EXPECT_EQ(destinationRealValue.setValueCalls, 0U);
    EXPECT_EQ(sourceRealValue.m_refCount, 1U);
    EXPECT_EQ(destinationRealValue.m_refCount, 1U);
}

// The cast of two value types fails when the metadata name of the source value cannot be read, either because the
// value does not report the value type interface or because the read of its exact type fails: the cast does not
// compare the names, does not call a conversion operator and leaves the destination value unchanged.
TEST_F(StackMachineTest, SetValueFailsWhenTheSourceMetadataNameCannotBeRead)
{
    for (const MetadataFailureCase &failureCase : metadataFailureCases)
    {
        SCOPED_TRACE(failureCase.supportValue2);
        GetStub() = StackMachineStub{};
        FakeMetaDataImport metadataImport;
        FakeModule module;
        FakeClass sourceClass;
        FakeClass destinationClass;
        FakeType sourceType;
        FakeType destinationType;
        FakeValue source;
        FakeValue sourceRealValue;
        FakeValue destination;
        FakeValue destinationRealValue;
        DeclareValueType(sourceType, sourceClass, W("Ns.MyStruct"), module, metadataImport);
        DeclareValueType(destinationType, destinationClass, W("Ns.MyStruct"), module, metadataImport);
        sourceRealValue.pExactType = &sourceType;
        sourceRealValue.supportValue2 = failureCase.supportValue2;
        sourceRealValue.getExactTypeResult = failureCase.expectedResult;
        destinationRealValue.pExactType = &destinationType;
        sourceRealValue.bytes.assign(copyBufferSize, sourceByte);
        destinationRealValue.bytes.assign(copyBufferSize, destinationByte);
        SetUpFrontValue(source.AsValue());
        SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
        SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_VALUETYPE);

        ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), failureCase.expectedResult);

        const StackMachineStub &stub = GetStub();
        EXPECT_EQ(sourceRealValue.getExactTypeCalls, failureCase.expectedGetExactTypeCalls);
        EXPECT_EQ(destinationRealValue.getExactTypeCalls, 0U);
        EXPECT_TRUE(stub.castOperatorRequests.empty());
        EXPECT_EQ(destinationRealValue.setValueCalls, 0U);
        EXPECT_EQ(destinationRealValue.bytes, std::vector<uint8_t>(copyBufferSize, destinationByte));
    }
}

// The cast of two value types fails when the metadata name of the destination value cannot be read: the cast reads
// the name of the source value first, does not compare the names, does not call a conversion operator and leaves the
// destination value unchanged.
TEST_F(StackMachineTest, SetValueFailsWhenTheDestinationMetadataNameCannotBeRead)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass sourceClass;
    FakeClass destinationClass;
    FakeType sourceType;
    FakeType destinationType;
    FakeValue source;
    FakeValue sourceRealValue;
    FakeValue destination;
    FakeValue destinationRealValue;
    DeclareValueType(sourceType, sourceClass, W("Ns.MyStruct"), module, metadataImport);
    DeclareValueType(destinationType, destinationClass, W("Ns.MyStruct"), module, metadataImport);
    sourceRealValue.pExactType = &sourceType;
    destinationRealValue.pExactType = &destinationType;
    sourceRealValue.bytes.assign(copyBufferSize, sourceByte);
    destinationRealValue.bytes.assign(copyBufferSize, destinationByte);
    SetUpFrontValue(source.AsValue());
    SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    destinationRealValue.getExactTypeResult = E_FAIL;

    ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), E_FAIL);

    EXPECT_EQ(sourceRealValue.getExactTypeCalls, 1U);
    EXPECT_EQ(destinationRealValue.getExactTypeCalls, 1U);
    EXPECT_TRUE(GetStub().castOperatorRequests.empty());
    EXPECT_EQ(destinationRealValue.setValueCalls, 0U);
    EXPECT_EQ(destinationRealValue.bytes, std::vector<uint8_t>(copyBufferSize, destinationByte));
}

// A conversion operator that reports a value of another element type than the destination value fails the cast: the
// stack machine copies no data and leaves the destination value unchanged.
TEST_F(StackMachineTest, SetValueFailsWhenTheConvertedValueHasAnotherType)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass sourceClass;
    FakeType sourceType;
    FakeValue source;
    FakeValue sourceRealValue;
    FakeValue destination;
    FakeValue destinationRealValue;
    FakeValue converted;
    FakeValue convertedRealValue;
    DeclareValueType(sourceType, sourceClass, W("Ns.MyStruct"), module, metadataImport);
    sourceRealValue.pExactType = &sourceType;
    sourceRealValue.bytes.assign(copyBufferSize, sourceByte);
    destinationRealValue.bytes.assign(primitiveValueSize, destinationByte);
    convertedRealValue.bytes.assign(primitiveValueSize, sourceByte);
    SetUpFrontValue(source.AsValue());
    SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_I4);
    SetRealValue(converted.AsValue(), convertedRealValue.AsValue(), ELEMENT_TYPE_R8);
    GetStub().castOperatorResults = {StackMachineStub::CastOperatorResult{converted.AsValue(), S_OK}};

    ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), E_INVALIDARG);

    EXPECT_EQ(GetStub().castOperatorRequests.size(), 1U);
    EXPECT_EQ(sourceRealValue.getValueCalls, 0U);
    EXPECT_EQ(convertedRealValue.getValueCalls, 0U);
    EXPECT_EQ(destinationRealValue.setValueCalls, 0U);
    EXPECT_EQ(destinationRealValue.bytes, std::vector<uint8_t>(primitiveValueSize, destinationByte));
}

// A conversion operator that reports a value whose real value cannot be read fails the cast: the stack machine copies
// no data and leaves the destination value unchanged.
TEST_F(StackMachineTest, SetValueFailsWhenTheConvertedValueCannotBeRead)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass sourceClass;
    FakeType sourceType;
    FakeValue source;
    FakeValue sourceRealValue;
    FakeValue destination;
    FakeValue destinationRealValue;
    FakeValue converted;
    DeclareValueType(sourceType, sourceClass, W("Ns.MyStruct"), module, metadataImport);
    sourceRealValue.pExactType = &sourceType;
    sourceRealValue.bytes.assign(copyBufferSize, sourceByte);
    destinationRealValue.bytes.assign(primitiveValueSize, destinationByte);
    SetUpFrontValue(source.AsValue());
    SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_VALUETYPE);
    SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_I4);
    GetStub().castOperatorResults = {StackMachineStub::CastOperatorResult{converted.AsValue(), S_OK}};

    ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), E_FAIL);

    const StackMachineStub &stub = GetStub();
    ASSERT_EQ(stub.castOperatorRequests.size(), 1U);
    ASSERT_EQ(stub.realValueRequests.size(), 3U);
    EXPECT_EQ(stub.realValueRequests.at(2).pValue, converted.AsValue());
    EXPECT_EQ(sourceRealValue.getValueCalls, 0U);
    EXPECT_EQ(destinationRealValue.setValueCalls, 0U);
    EXPECT_EQ(destinationRealValue.bytes, std::vector<uint8_t>(primitiveValueSize, destinationByte));
    EXPECT_EQ(source.m_refCount, 1U);
    EXPECT_EQ(sourceRealValue.m_refCount, 1U);
    EXPECT_EQ(converted.m_refCount, 1U);
    EXPECT_EQ(destinationRealValue.m_refCount, 1U);
}

// Two primitive values of different types are converted by the primitive types layer: an integer literal is converted
// with the constant expression conversion rules, while a literal of another element type and a value that is not a
// literal follow the regular implicit numeric conversion.
TEST_F(StackMachineTest, SetValueConvertsPrimitiveValuesOfDifferentTypes)
{
    for (const LiteralConversionCase &conversionCase : literalConversionCases)
    {
        SCOPED_TRACE(static_cast<uint16_t>(conversionCase.sourceElemType));
        GetStub() = StackMachineStub{};
        FakeValue source;
        FakeValue sourceRealValue;
        FakeValue destination;
        FakeValue destinationRealValue;
        sourceRealValue.bytes.assign(primitiveValueSize, sourceByte);
        destinationRealValue.bytes.assign(primitiveValueSize, destinationByte);
        SetUpFrontValue(source.AsValue());
        GetStub().runEntries.at(0).literal = conversionCase.isLiteral;
        SetRealValue(source.AsValue(), sourceRealValue.AsValue(), conversionCase.sourceElemType);
        SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), conversionCase.destinationElemType);

        ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), S_OK);

        const StackMachineStub &stub = GetStub();
        EXPECT_TRUE(stub.castOperatorRequests.empty());
        if (conversionCase.expectLiteralConversion)
        {
            ASSERT_EQ(stub.implicitCastLiteralRequests.size(), 1U);
            EXPECT_TRUE(stub.implicitCastRequests.empty());
            EXPECT_EQ(stub.implicitCastLiteralRequests.at(0).pSrcValue, sourceRealValue.AsValue());
            EXPECT_EQ(stub.implicitCastLiteralRequests.at(0).pDstValue, destinationRealValue.AsValue());
        }
        else
        {
            ASSERT_EQ(stub.implicitCastRequests.size(), 1U);
            EXPECT_TRUE(stub.implicitCastLiteralRequests.empty());
            EXPECT_EQ(stub.implicitCastRequests.at(0).pSrcValue, sourceRealValue.AsValue());
            EXPECT_EQ(stub.implicitCastRequests.at(0).pDstValue, destinationRealValue.AsValue());
        }

        // The primitive types layer converts the value, so the stack machine copies no data.
        EXPECT_EQ(sourceRealValue.getValueCalls, 0U);
        EXPECT_EQ(destinationRealValue.setValueCalls, 0U);
    }
}

// -----------------------------------------------------------------------------
// The failures of the cast
// -----------------------------------------------------------------------------

// A failed primitive types conversion fails the cast: the cast reports the result of the conversion and leaves the
// destination value unchanged. The conversion of an integer literal follows the constant expression conversion rules
// of ECMA-334, while the conversion of a value that is not a literal follows the regular implicit numeric conversion.
TEST_F(StackMachineTest, SetValueFailsWhenThePrimitiveConversionFails)
{
    for (const bool isLiteral : {false, true})
    {
        SCOPED_TRACE(isLiteral);
        GetStub() = StackMachineStub{};
        FakeValue source;
        FakeValue sourceRealValue;
        FakeValue destination;
        FakeValue destinationRealValue;
        sourceRealValue.bytes.assign(primitiveValueSize, sourceByte);
        destinationRealValue.bytes.assign(primitiveValueSize, destinationByte);
        SetUpFrontValue(source.AsValue());
        GetStub().runEntries.at(0).literal = isLiteral;
        SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_I4);
        SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_I8);

        if (isLiteral)
        {
            GetStub().implicitCastLiteralResults = {E_FAIL};
        }
        else
        {
            GetStub().implicitCastResults = {E_FAIL};
        }

        ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), E_FAIL);

        const StackMachineStub &stub = GetStub();
        const std::vector<StackMachineStub::PrimitiveConversionRequest> &failedRequests =
            isLiteral ? stub.implicitCastLiteralRequests : stub.implicitCastRequests;
        const std::vector<StackMachineStub::PrimitiveConversionRequest> &skippedRequests =
            isLiteral ? stub.implicitCastRequests : stub.implicitCastLiteralRequests;

        ASSERT_EQ(failedRequests.size(), 1U);
        EXPECT_EQ(failedRequests.at(0).pSrcValue, sourceRealValue.AsValue());
        EXPECT_EQ(failedRequests.at(0).pDstValue, destinationRealValue.AsValue());
        EXPECT_TRUE(skippedRequests.empty());
        EXPECT_EQ(destinationRealValue.setValueCalls, 0U);
        EXPECT_EQ(destinationRealValue.bytes, std::vector<uint8_t>(primitiveValueSize, destinationByte));
    }
}

// A cast that the stack machine cannot convert fails: two values of different element types are rejected with
// E_INVALIDARG unless both element types are primitive, while two values of the same element type that the copy does
// not support fail with E_NOTIMPL.
TEST_F(StackMachineTest, SetValueFailsForTheTypesThatTheCastCannotConvert)
{
    for (const UnsupportedCastCase &castCase : unsupportedCastCases)
    {
        SCOPED_TRACE(static_cast<uint16_t>(castCase.sourceElemType));
        GetStub() = StackMachineStub{};
        FakeValue source;
        FakeValue sourceRealValue;
        FakeValue destination;
        FakeValue destinationRealValue;
        sourceRealValue.bytes.assign(primitiveValueSize, sourceByte);
        destinationRealValue.bytes.assign(primitiveValueSize, destinationByte);
        SetUpFrontValue(source.AsValue());
        SetRealValue(source.AsValue(), sourceRealValue.AsValue(), castCase.sourceElemType);
        SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), castCase.destinationElemType);

        ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), castCase.expectedResult);

        const StackMachineStub &stub = GetStub();
        EXPECT_TRUE(stub.castOperatorRequests.empty());
        EXPECT_TRUE(stub.implicitCastRequests.empty());
        EXPECT_TRUE(stub.implicitCastLiteralRequests.empty());
        EXPECT_EQ(destinationRealValue.setValueCalls, 0U);
        EXPECT_EQ(destinationRealValue.setReferenceValueCalls, 0U);
    }
}

// The copy of a value through the generic value interface fails when the interface, the size of the value or the data
// of the value is not available: the copy reports the result of the failed step and leaves the destination value
// unchanged.
TEST_F(StackMachineTest, SetValueFailsWhenTheValueDataCannotBeCopied)
{
    for (const ValueCopyFailureCase &failureCase : valueCopyFailureCases)
    {
        SCOPED_TRACE(static_cast<uint8_t>(failureCase.failure));
        GetStub() = StackMachineStub{};
        FakeValue source;
        FakeValue sourceRealValue;
        FakeValue destination;
        FakeValue destinationRealValue;
        sourceRealValue.bytes.assign(primitiveValueSize, sourceByte);
        destinationRealValue.bytes.assign(primitiveValueSize, destinationByte);
        SetUpFrontValue(source.AsValue());
        SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_I4);
        SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_I4);

        switch (failureCase.failure)
        {
            case ValueCopyFailure::SourceInterface:
                sourceRealValue.supportGenericValue = false;
                break;
            case ValueCopyFailure::DestinationInterface:
                destinationRealValue.supportGenericValue = false;
                break;
            case ValueCopyFailure::ReadSize:
                sourceRealValue.getSizeResult = E_FAIL;
                break;
            case ValueCopyFailure::ReadData:
                sourceRealValue.getValueResult = E_FAIL;
                break;
            case ValueCopyFailure::WriteData:
                destinationRealValue.setValueResult = E_FAIL;
                break;
            default:
                break;
        }

        ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), failureCase.expectedResult);
        EXPECT_EQ(destinationRealValue.bytes, std::vector<uint8_t>(primitiveValueSize, destinationByte));
    }
}

// The copy of a reference fails when the interface or the address of a reference is not available: the copy reports
// the result of the failed step and leaves the destination reference unchanged.
TEST_F(StackMachineTest, SetValueFailsWhenTheReferenceCannotBeCopied)
{
    for (const ReferenceCopyFailureCase &failureCase : referenceCopyFailureCases)
    {
        SCOPED_TRACE(static_cast<uint8_t>(failureCase.failure));
        GetStub() = StackMachineStub{};
        FakeValue source;
        FakeValue sourceRealValue;
        FakeValue destination;
        FakeValue destinationRealValue;
        sourceRealValue.address = sourceAddress;
        destinationRealValue.address = destinationAddress;
        SetUpFrontValue(source.AsValue());
        SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_STRING);
        SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_STRING);

        switch (failureCase.failure)
        {
            case ReferenceCopyFailure::SourceInterface:
                sourceRealValue.supportReferenceValue = false;
                break;
            case ReferenceCopyFailure::DestinationInterface:
                destinationRealValue.supportReferenceValue = false;
                break;
            case ReferenceCopyFailure::ReadAddress:
                sourceRealValue.getReferenceValueResult = E_FAIL;
                break;
            case ReferenceCopyFailure::WriteAddress:
                destinationRealValue.setReferenceValueResult = E_FAIL;
                break;
            default:
                break;
        }

        ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), failureCase.expectedResult);
        EXPECT_EQ(destinationRealValue.address, destinationAddress);
    }
}

// A primitive value is not converted to a string: the stack machine asks the conversion operators of the primitive
// type and of the string type for the conversion, reports the result of the last call and leaves the destination
// reference unchanged.
TEST_F(StackMachineTest, SetValueFailsWhenNoConversionOperatorConvertsToAString)
{
    FakeValue source;
    FakeValue sourceRealValue;
    FakeValue destination;
    FakeValue destinationRealValue;
    sourceRealValue.bytes.assign(primitiveValueSize, sourceByte);
    destinationRealValue.address = destinationAddress;
    SetUpFrontValue(source.AsValue());
    SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_I4);
    SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_STRING);
    GetStub().castOperatorResults = {StackMachineStub::CastOperatorResult{nullptr, E_FAIL},
                                     StackMachineStub::CastOperatorResult{nullptr, E_FAIL}};

    ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), E_FAIL);

    const StackMachineStub &stub = GetStub();
    ASSERT_EQ(stub.castOperatorRequests.size(), 2U);
    EXPECT_EQ(stub.castOperatorRequests.at(0).opName, "op_Implicit");
    EXPECT_EQ(stub.castOperatorRequests.at(0).pValue, sourceRealValue.AsValue());
    EXPECT_EQ(stub.castOperatorRequests.at(0).pTypeRetValue, destinationRealValue.AsValue());
    EXPECT_EQ(stub.castOperatorRequests.at(0).pTypeValue, sourceRealValue.AsValue());
    EXPECT_EQ(stub.castOperatorRequests.at(1).opName, "op_Implicit");
    EXPECT_EQ(stub.castOperatorRequests.at(1).pValue, destinationRealValue.AsValue());
    EXPECT_EQ(stub.castOperatorRequests.at(1).pTypeRetValue, destinationRealValue.AsValue());
    EXPECT_EQ(stub.castOperatorRequests.at(1).pTypeValue, sourceRealValue.AsValue());
    EXPECT_EQ(destinationRealValue.address, destinationAddress);
    EXPECT_EQ(destinationRealValue.setReferenceValueCalls, 0U);
    EXPECT_EQ(sourceRealValue.getValueCalls, 0U);
}

// The cast fails when the real value of the source value cannot be read: the cast does not read the destination value
// and leaves the destination value unchanged.
TEST_F(StackMachineTest, SetValueFailsWhenTheSourceValueCannotBeRead)
{
    FakeValue source;
    FakeValue destination;
    FakeValue destinationRealValue;
    destinationRealValue.bytes.assign(primitiveValueSize, destinationByte);
    SetUpFrontValue(source.AsValue());
    SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_I4);

    ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), E_FAIL);

    const StackMachineStub &stub = GetStub();
    ASSERT_EQ(stub.realValueRequests.size(), 1U);
    EXPECT_EQ(stub.realValueRequests.at(0).pValue, source.AsValue());
    EXPECT_TRUE(stub.implicitCastRequests.empty());
    EXPECT_EQ(destinationRealValue.setValueCalls, 0U);
    EXPECT_EQ(source.m_refCount, 1U);
}

// The cast fails when the real value of the destination value cannot be read: the cast reports the result of the read
// and leaves the destination value unchanged.
TEST_F(StackMachineTest, SetValueFailsWhenTheDestinationValueCannotBeRead)
{
    FakeValue source;
    FakeValue sourceRealValue;
    FakeValue destination;
    FakeValue destinationRealValue;
    sourceRealValue.bytes.assign(primitiveValueSize, sourceByte);
    destinationRealValue.bytes.assign(primitiveValueSize, destinationByte);
    SetUpFrontValue(source.AsValue());
    SetRealValue(source.AsValue(), sourceRealValue.AsValue(), ELEMENT_TYPE_I4);
    SetRealValue(destination.AsValue(), destinationRealValue.AsValue(), ELEMENT_TYPE_I4, E_INVALIDARG);

    ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), E_INVALIDARG);

    const StackMachineStub &stub = GetStub();
    ASSERT_EQ(stub.realValueRequests.size(), 2U);
    EXPECT_EQ(stub.realValueRequests.at(1).pValue, destination.AsValue());
    EXPECT_TRUE(stub.implicitCastRequests.empty());
    EXPECT_EQ(destinationRealValue.setValueCalls, 0U);
    EXPECT_EQ(sourceRealValue.m_refCount, 1U);
    EXPECT_EQ(destinationRealValue.m_refCount, 1U);
    EXPECT_EQ(source.m_refCount, 1U);
}

// Setting a value stops at the failed run: the evaluation reports the result of the run, keeps the message that the run
// wrote into the output and does not resolve the value of the expression.
TEST_F(StackMachineTest, SetValueFailsWhenTheRunFails)
{
    FakeValue destination;
    StackMachineStub &stub = GetStub();
    stub.runResult = E_INVALIDARG;
    stub.runMessage = std::string(runMessage);
    m_output = std::string(initialOutput);

    ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), E_INVALIDARG);
    EXPECT_EQ(m_output, runMessage);
    EXPECT_TRUE(stub.frontValueRequests.empty());
    EXPECT_TRUE(stub.realValueRequests.empty());
    EXPECT_EQ(destination.m_refCount, 1U);
}

// Setting a value stops at the failed value helper: the evaluation reports the result of the helper, keeps the
// message that the helper wrote into the output and does not read the values of the cast.
TEST_F(StackMachineTest, SetValueFailsWhenTheValueHelperFails)
{
    FakeValue destination;
    StackMachineStub &stub = GetStub();
    stub.runEntries = {StackMachineStub::StackEntry{}};
    stub.frontValueResult = E_FAIL;
    stub.frontValueMessage = std::string(helperMessage);
    m_output = std::string(initialOutput);

    ASSERT_EQ(SetValue(std::string(expressionText), destination.AsValue()), E_FAIL);
    EXPECT_EQ(m_output, helperMessage);
    EXPECT_TRUE(stub.realValueRequests.empty());
    EXPECT_TRUE(stub.implicitCastRequests.empty());
    EXPECT_TRUE(stub.castOperatorRequests.empty());
    EXPECT_EQ(destination.m_refCount, 1U);
}

} // unnamed namespace
