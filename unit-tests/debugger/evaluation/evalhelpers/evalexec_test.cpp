// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Function evaluations and value creation of the expression evaluation
// (src/debugger/evaluation/evalhelpers/evalexec.cpp): the function, constructor and static constructor calls, the
// arrays, the strings, the boolean values, the null references, the default values of the static fields and the
// literal values of the fields and the local constants, the text of an overridden ToString() method, and the
// cleanup of the cached System.GC.SuppressFinalize() method.
//
// The helpers sit between the expression evaluation and the managed debugging API: they run the evaluations through
// the eval waiter, build the values through the eval object of the stopped thread, and resolve the types, the type
// parameters, the display names and the system classes through the layers below them. The managed debugging API is
// served by the fake debuggee of evalexec_test_util.h, and the layers below the helpers are replaced by the doubles
// of evalexec_test_stub.cpp, so the tests check which layers the helpers called, with which arguments and in which
// order, and which value the eval object received. The literal values are checked against the raw bytes that the
// helpers wrote into the value through ICorDebugGenericValue::SetValue(), so the tests cover the layout of the
// System.Decimal constant, the native-sized integer constants and the raw value blobs of the fields.

#include "config/config.h"
#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "unit-tests/debugger/evaluation/evalhelpers/evalexec_test_util.h"
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace
{

namespace Config = DNCDbg::Config;
namespace EvalExec = DNCDbg::EvalExec;

using DNCDbg::FormatSpecifier;
using DNCDbg::SigConstant;
using DNCDbg::SigElementType;
using DNCDbg::ToRelease;
using DNCDbg::WSTRING;

using EvalExecTestUtil::EvalExecStub;
using EvalExecTestUtil::FakeClass;
using EvalExecTestUtil::FakeEval;
using EvalExecTestUtil::FakeFrame;
using EvalExecTestUtil::FakeFunction;
using EvalExecTestUtil::FakeMetaDataImport;
using EvalExecTestUtil::FakeModule;
using EvalExecTestUtil::FakeThread;
using EvalExecTestUtil::FakeType;
using EvalExecTestUtil::FakeValue;
using EvalExecTestUtil::GetStub;

// The type token of the type definition under test.
constexpr mdTypeDef testTypeDefToken = static_cast<mdTypeDef>(TokenFromRid(1, mdtTypeDef));

// The type specification token that the metadata of the modules does not declare as a type definition.
constexpr mdTypeSpec testTypeSpecToken = static_cast<mdTypeSpec>(TokenFromRid(1, mdtTypeSpec));

// The size of the in-memory System.Decimal value: the flags, the hi, the lo and the mid uint32 values.
constexpr uint32_t decimalValueSize = 4 * sizeof(uint32_t);

// Creates a signature element type of the given element type.
[[nodiscard]] SigElementType MakeElementType(CorElementType elemType)
{
    SigElementType sigElementType;
    sigElementType.elemType = elemType;
    return sigElementType;
}

// Creates a signature element type of a class or a value type with the given metadata type name and type token.
[[nodiscard]] SigElementType MakeNamedElementType(CorElementType elemType, const std::string &metadataTypeName,
                                                  mdToken typeToken)
{
    SigElementType sigElementType;
    sigElementType.elemType = elemType;
    sigElementType.metadataTypeName = metadataTypeName;
    sigElementType.typeToken = typeToken;
    return sigElementType;
}

// Creates a local constant of the given signature element type. The raw value stays owned by the caller, whose
// buffer must outlive the constant.
[[nodiscard]] SigConstant MakeLocalConstant(const SigElementType &sigElementType, const std::vector<uint8_t> &rawValue)
{
    SigConstant sigConstant;
    sigConstant.elementType = sigElementType;
    sigConstant.pRawValue = rawValue.data();
    sigConstant.rawValueLength = static_cast<ULONG>(rawValue.size());
    return sigConstant;
}

// Returns the bytes of the given value as the native-endian byte sequence of the debugger, the same layout that the
// managed debugging API copies into a value.
template <typename T>
[[nodiscard]] std::vector<uint8_t> GetValueBytes(const T &value)
{
    std::vector<uint8_t> bytes(sizeof(T));
    std::memcpy(bytes.data(), &value, sizeof(value));
    return bytes;
}

// The fixture of the eval exec helper tests. The fixture builds the debuggee of the stopped thread: the thread with
// the eval object and the active frame, the frame with its function, the function with its module, the module with
// its metadata import and its class, and the class with its module. The eval object reports the value that the
// helpers create, and the metadata import of the module serves the type references of the tests.
//
// The layers below the helpers are replaced by the doubles of evalexec_test_stub.cpp: the eval waiter runs the eval
// setup callback against the eval object of the fixture and reports the value of the fixture, so the helpers build
// their values and run their calls against the same eval object. The dereference double reports the dereferenced
// value of the fixture, which is separate from the value of the eval, so a test checks both values.
class EvalExecTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        // The cached System.GC.SuppressFinalize() method persists across the tests, so the fixture releases it and
        // restores the eval flags of the test run.
        EvalExec::Cleanup();
        GetStub() = EvalExecStub{};

        m_savedEvalFlags = Config::GetEvalFlags();
        Config::SetEvalFlags(Config::evalDefaults);

        m_thread.pEval = &m_eval;
        m_thread.pActiveFrame = &m_frame;
        m_frame.pFunction = &m_function;
        m_function.pModule = &m_module;
        m_module.pMetaDataImport = &m_metaDataImport;
        m_module.pClass = &m_class;
        m_class.pModule = &m_module;
        m_referenceModule.pMetaDataImport = &m_referenceMetaDataImport;
        m_referenceModule.pClass = &m_referenceClass;
        m_referenceClass.pModule = &m_referenceModule;
        m_arrayClass.pParameterizedType = &m_type;
        m_type.pClass = &m_class;
        m_value.pExactType = &m_type;
        m_eval.pCreatedValue = &m_value;

        EvalExecStub &stub = GetStub();
        stub.pEval = &m_eval;
        stub.pEvalResult = &m_value;
        stub.pDereferencedValue = &m_dereferencedValue;
        stub.pFoundType = &m_type;
        stub.pFoundFunction = &m_suppressFinalizeFunction;
        stub.pStringClass = &m_stringClass;
        stub.pArrayClass = &m_arrayClass;
        stub.pPrimitiveValue = &m_value;
    }

    void TearDown() override
    {
        Config::SetEvalFlags(m_savedEvalFlags);
        EvalExec::Cleanup();
        GetStub() = EvalExecStub{};
    }

    // Adds a type reference of the type name to the metadata of the module of the frame and a type definition of the
    // same name to the metadata of the reference module, and makes the module walk visit the module of the frame
    // first and the reference module second. Returns the token of the type reference and stores the token of the
    // type definition in `typeDefToken`.
    mdTypeRef AddTypeReference(const WSTRING &typeName, mdTypeDef &typeDefToken)
    {
        const mdTypeRef typeRefToken = m_metaDataImport.AddTypeRef(typeName);
        typeDefToken = m_referenceMetaDataImport.AddNamedTypeDef(typeName);
        GetStub().modules = {&m_module, &m_referenceModule};
        return typeRefToken;
    }

  public:

    uint32_t m_savedEvalFlags{Config::evalDefaults};
    FakeThread m_thread;
    FakeFrame m_frame;
    FakeFunction m_function;
    FakeFunction m_toStringFunction;
    FakeFunction m_suppressFinalizeFunction;
    FakeModule m_module;
    FakeModule m_referenceModule;
    FakeClass m_class;
    FakeClass m_referenceClass;
    FakeClass m_stringClass;
    FakeClass m_arrayClass;
    FakeType m_type;
    FakeType m_parameterType;
    FakeEval m_eval;
    FakeValue m_value;
    FakeValue m_dereferencedValue;
    FakeMetaDataImport m_metaDataImport;
    FakeMetaDataImport m_referenceMetaDataImport;
};

// -----------------------------------------------------------------------------
// Function calls
// -----------------------------------------------------------------------------

// Function evaluation disabled by the eval flags fails the call without running an eval.
TEST_F(EvalExecTest, CallFunctionRejectsDisabledEval)
{
    Config::SetEvalFlags(Config::evalNoFuncEval);

    ICorDebugValue *pResult = nullptr;
    EXPECT_EQ(
        EvalExec::CallFunction(&m_thread, &m_function, nullptr, nullptr, nullptr, 0, FormatSpecifier::None, &pResult),
        CORDBG_E_DEBUGGING_DISABLED);
    EXPECT_EQ(pResult, nullptr);
    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
    EXPECT_TRUE(GetStub().enumerateTypeParametersRequests.empty());
    EXPECT_TRUE(m_eval.callParameterizedFunctionRequests.empty());
}

// The eval flags that disable the function evaluation do not stop a call that forces the evaluation.
TEST_F(EvalExecTest, CallFunctionHonorsForceEvaluation)
{
    Config::SetEvalFlags(Config::evalNoFuncEval);

    ICorDebugValue *pArgument = m_value.AsValue();
    ICorDebugValue *pResult = nullptr;
    ASSERT_EQ(EvalExec::CallFunction(&m_thread, &m_function, nullptr, nullptr, &pArgument, 1,
                                     FormatSpecifier::ForceEvaluation, &pResult),
              S_OK);

    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    const EvalExecStub::WaitEvalRequest &waitRequest = GetStub().waitEvalRequests.at(0);
    EXPECT_EQ(waitRequest.pThread, &m_thread);
    EXPECT_TRUE(waitRequest.receivesResult);
    EXPECT_EQ(waitRequest.setupResult, S_OK);

    ASSERT_EQ(m_eval.callParameterizedFunctionRequests.size(), 1U);
    const FakeEval::CallParameterizedFunctionRequest &callRequest = m_eval.callParameterizedFunctionRequests.at(0);
    EXPECT_EQ(callRequest.pFunction, &m_function);
    EXPECT_TRUE(callRequest.typeArgs.empty());
    ASSERT_EQ(callRequest.args.size(), 1U);
    EXPECT_EQ(callRequest.args.at(0), pArgument);
    EXPECT_EQ(pResult, &m_value);
}

// The type parameters of the argument type are the generic type arguments that the call passes to the eval.
TEST_F(EvalExecTest, CallFunctionPassesTypeParametersOfArgumentType)
{
    GetStub().typeParameters = {&m_parameterType, &m_type};

    ICorDebugValue *pResult = nullptr;
    ASSERT_EQ(
        EvalExec::CallFunction(&m_thread, &m_function, &m_type, nullptr, nullptr, 0, FormatSpecifier::None, &pResult),
        S_OK);

    ASSERT_EQ(GetStub().enumerateTypeParametersRequests.size(), 1U);
    EXPECT_EQ(GetStub().enumerateTypeParametersRequests.at(0), &m_type);
    ASSERT_EQ(m_eval.callParameterizedFunctionRequests.size(), 1U);
    const FakeEval::CallParameterizedFunctionRequest &callRequest = m_eval.callParameterizedFunctionRequests.at(0);
    EXPECT_TRUE(callRequest.hasTypeArgsPointer);
    EXPECT_EQ(callRequest.typeArgs, std::vector<ICorDebugType *>({&m_parameterType, &m_type}));
    EXPECT_TRUE(callRequest.args.empty());
}

// The generic type arguments of a generic method follow the type parameters of the argument type, and the caller does
// not keep the method generic types after the call.
TEST_F(EvalExecTest, CallFunctionAppendsMethodGenericTypesToTypeParameters)
{
    GetStub().typeParameters = {&m_parameterType};
    std::vector<ToRelease<ICorDebugType>> trMethodGenericTypes;
    m_type.AddRef();
    trMethodGenericTypes.emplace_back(&m_type);

    ICorDebugValue *pResult = nullptr;
    ASSERT_EQ(EvalExec::CallFunction(&m_thread, &m_function, &m_type, &trMethodGenericTypes, nullptr, 0,
                                     FormatSpecifier::None, &pResult),
              S_OK);

    EXPECT_TRUE(trMethodGenericTypes.empty());
    ASSERT_EQ(m_eval.callParameterizedFunctionRequests.size(), 1U);
    const FakeEval::CallParameterizedFunctionRequest &callRequest = m_eval.callParameterizedFunctionRequests.at(0);
    EXPECT_EQ(callRequest.typeArgs, std::vector<ICorDebugType *>({&m_parameterType, &m_type}));
}

// The method generic types are the only generic type arguments of a call without an argument type.
TEST_F(EvalExecTest, CallFunctionTakesOverMethodGenericTypes)
{
    std::vector<ToRelease<ICorDebugType>> trMethodGenericTypes;
    m_parameterType.AddRef();
    trMethodGenericTypes.emplace_back(&m_parameterType);

    ICorDebugValue *pResult = nullptr;
    ASSERT_EQ(EvalExec::CallFunction(&m_thread, &m_function, nullptr, &trMethodGenericTypes, nullptr, 0,
                                     FormatSpecifier::None, &pResult),
              S_OK);

    EXPECT_TRUE(trMethodGenericTypes.empty());
    EXPECT_TRUE(GetStub().enumerateTypeParametersRequests.empty());
    ASSERT_EQ(m_eval.callParameterizedFunctionRequests.size(), 1U);
    EXPECT_EQ(m_eval.callParameterizedFunctionRequests.at(0).typeArgs,
              std::vector<ICorDebugType *>({&m_parameterType}));
}

// A failed eval setup fails the call, and the eval waiter reports the failure of the setup to the caller.
TEST_F(EvalExecTest, CallFunctionReportsEvalSetupFailure)
{
    m_eval.callParameterizedFunctionResult = E_FAIL;

    ICorDebugValue *pResult = nullptr;
    EXPECT_EQ(
        EvalExec::CallFunction(&m_thread, &m_function, nullptr, nullptr, nullptr, 0, FormatSpecifier::None, &pResult),
        E_FAIL);
    EXPECT_EQ(pResult, nullptr);
    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    EXPECT_EQ(GetStub().waitEvalRequests.at(0).setupResult, E_FAIL);
}

// An eval that fails while waiting for its result fails the call, and the output of the caller stays unset.
TEST_F(EvalExecTest, CallFunctionPropagatesEvalWaitFailure)
{
    GetStub().waitEvalResult = E_FAIL;

    ICorDebugValue *pResult = nullptr;
    EXPECT_EQ(
        EvalExec::CallFunction(&m_thread, &m_function, nullptr, nullptr, nullptr, 0, FormatSpecifier::None, &pResult),
        E_FAIL);
    EXPECT_EQ(pResult, nullptr);
    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    EXPECT_EQ(GetStub().waitEvalRequests.at(0).setupResult, S_OK);
    ASSERT_EQ(m_eval.callParameterizedFunctionRequests.size(), 1U);
}

// -----------------------------------------------------------------------------
// Overridden ToString() calls
// -----------------------------------------------------------------------------

// The eval flags that disable the ToString() calls stop the call before the value is read.
TEST_F(EvalExecTest, OverriddenToStringRejectsDisabledEval)
{
    Config::SetEvalFlags(Config::evalNoToString);

    std::string output = "output";
    EXPECT_EQ(EvalExec::CallOverriddenToString(&m_thread, m_value.AsValue(), FormatSpecifier::None, output),
              CORDBG_E_DEBUGGING_DISABLED);
    EXPECT_EQ(output, "output");
    EXPECT_EQ(m_value.getExactTypeCalls, 0U);
    EXPECT_TRUE(GetStub().walkMethodsRequests.empty());
    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
}

// The eval flags that disable the function evaluation stop the overridden ToString() call after the method is found
// and before the eval runs.
TEST_F(EvalExecTest, OverriddenToStringRejectsDisabledFuncEval)
{
    Config::SetEvalFlags(Config::evalNoFuncEval);
    GetStub().walkMethods = {EvalExecStub::WalkMethod{false, "ToString", 0, 0, &m_function}};

    std::string output = "output";
    EXPECT_EQ(EvalExec::CallOverriddenToString(&m_thread, m_value.AsValue(), FormatSpecifier::None, output),
              CORDBG_E_DEBUGGING_DISABLED);
    EXPECT_EQ(output, "output");
    ASSERT_EQ(GetStub().walkMethodsRequests.size(), 1U);
    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
    EXPECT_TRUE(GetStub().printStringRequests.empty());
}

// A value without an exact type cannot be walked for the overridden ToString() method, so the call fails before the
// type is walked.
TEST_F(EvalExecTest, OverriddenToStringFailsWithoutExactType)
{
    m_value.pExactType = nullptr;

    std::string output;
    EXPECT_EQ(EvalExec::CallOverriddenToString(&m_thread, m_value.AsValue(), FormatSpecifier::None, output), E_FAIL);
    EXPECT_EQ(m_value.getExactTypeCalls, 1U);
    EXPECT_TRUE(GetStub().walkMethodsRequests.empty());
}

// A value that does not support the exact type interface cannot be walked for the overridden ToString() method, so
// the call fails before the type is walked.
TEST_F(EvalExecTest, OverriddenToStringFailsWithoutValue2Interface)
{
    m_value.supportValue2 = false;

    std::string output;
    EXPECT_EQ(EvalExec::CallOverriddenToString(&m_thread, m_value.AsValue(), FormatSpecifier::None, output),
              E_NOINTERFACE);
    EXPECT_EQ(m_value.getExactTypeCalls, 0U);
    EXPECT_TRUE(GetStub().walkMethodsRequests.empty());
}

// The walk stops at the first non-static ToString() method without parameters, and the text of the returned string
// value replaces the text of the value.
TEST_F(EvalExecTest, OverriddenToStringCallsMethodAndPrintsString)
{
    EvalExecStub &stub = GetStub();
    stub.walkMethods = {
        EvalExecStub::WalkMethod{true, "ToString", 0, 0, &m_function},
        EvalExecStub::WalkMethod{false, "ToString", 1, 0, &m_function},
        EvalExecStub::WalkMethod{false, "GetHashCode", 0, 0, &m_function},
        EvalExecStub::WalkMethod{false, "ToString", 0, 0, &m_toStringFunction},
        EvalExecStub::WalkMethod{false, "ToString", 0, 0, &m_function},
    };
    stub.printedString = "text";

    std::string output;
    ASSERT_EQ(EvalExec::CallOverriddenToString(&m_thread, m_value.AsValue(), FormatSpecifier::None, output), S_OK);
    EXPECT_EQ(output, "text");

    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    const EvalExecStub::WalkMethodsRequest &walkRequest = stub.walkMethodsRequests.at(0);
    EXPECT_EQ(walkRequest.pInputType, &m_type);
    EXPECT_FALSE(walkRequest.walkBaseType);
    EXPECT_FALSE(walkRequest.receivesResultType);
    EXPECT_EQ(walkRequest.offeredMethods, 4U);

    ASSERT_EQ(m_eval.callParameterizedFunctionRequests.size(), 1U);
    const FakeEval::CallParameterizedFunctionRequest &callRequest = m_eval.callParameterizedFunctionRequests.at(0);
    EXPECT_EQ(callRequest.pFunction, &m_toStringFunction);
    ASSERT_EQ(callRequest.args.size(), 1U);
    EXPECT_EQ(callRequest.args.at(0), m_value.AsValue());
    EXPECT_TRUE(callRequest.typeArgs.empty());

    ASSERT_EQ(stub.dereferenceRequests.size(), 1U);
    EXPECT_EQ(stub.dereferenceRequests.at(0).pValue, &m_value);
    EXPECT_FALSE(stub.dereferenceRequests.at(0).receivesIsNull);
    ASSERT_EQ(stub.printStringRequests.size(), 1U);
    EXPECT_EQ(stub.printStringRequests.at(0), m_dereferencedValue.AsValue());
}

// A value whose type declares no non-static ToString() method without parameters cannot be printed with the method,
// so the call fails without running an eval.
TEST_F(EvalExecTest, OverriddenToStringFailsWithoutOverriddenMethod)
{
    EvalExecStub &stub = GetStub();
    stub.walkMethods = {
        EvalExecStub::WalkMethod{true, "ToString", 0, 0, &m_function},
        EvalExecStub::WalkMethod{false, "ToString", 2, 0, &m_function},
        EvalExecStub::WalkMethod{false, "Equals", 1, 0, &m_function},
    };

    std::string output = "output";
    EXPECT_EQ(EvalExec::CallOverriddenToString(&m_thread, m_value.AsValue(), FormatSpecifier::None, output),
              E_INVALIDARG);
    EXPECT_EQ(output, "output");
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).offeredMethods, 3U);
    EXPECT_TRUE(stub.waitEvalRequests.empty());
    EXPECT_TRUE(stub.printStringRequests.empty());
}

// A failed method walk fails the call without running an eval.
TEST_F(EvalExecTest, OverriddenToStringPropagatesWalkFailure)
{
    GetStub().walkMethodsResult = E_FAIL;

    std::string output;
    EXPECT_EQ(EvalExec::CallOverriddenToString(&m_thread, m_value.AsValue(), FormatSpecifier::None, output), E_FAIL);
    ASSERT_EQ(GetStub().walkMethodsRequests.size(), 1U);
    EXPECT_EQ(GetStub().walkMethodsRequests.at(0).offeredMethods, 0U);
    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
    EXPECT_TRUE(GetStub().printStringRequests.empty());
}

// An overridden ToString() method whose function cannot be resolved stops the walk, so the call fails without
// running an eval.
TEST_F(EvalExecTest, OverriddenToStringPropagatesFunctionResolutionFailure)
{
    GetStub().walkMethods = {EvalExecStub::WalkMethod{false, "ToString", 0, 0, nullptr}};

    std::string output;
    EXPECT_EQ(EvalExec::CallOverriddenToString(&m_thread, m_value.AsValue(), FormatSpecifier::None, output), E_FAIL);
    ASSERT_EQ(GetStub().walkMethodsRequests.size(), 1U);
    EXPECT_EQ(GetStub().walkMethodsRequests.at(0).offeredMethods, 1U);
    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
    EXPECT_TRUE(GetStub().printStringRequests.empty());
}

// A returned string value that cannot be dereferenced fails the call before the text of the value is read.
TEST_F(EvalExecTest, OverriddenToStringPropagatesDereferenceFailure)
{
    GetStub().walkMethods = {EvalExecStub::WalkMethod{false, "ToString", 0, 0, &m_function}};
    GetStub().dereferenceResult = E_FAIL;

    std::string output = "output";
    EXPECT_EQ(EvalExec::CallOverriddenToString(&m_thread, m_value.AsValue(), FormatSpecifier::None, output), E_FAIL);
    EXPECT_EQ(output, "output");
    ASSERT_EQ(GetStub().dereferenceRequests.size(), 1U);
    EXPECT_EQ(GetStub().dereferenceRequests.at(0).pValue, &m_value);
    EXPECT_TRUE(GetStub().printStringRequests.empty());
}

// An eval that reports no string value fails the call before the value is dereferenced.
TEST_F(EvalExecTest, OverriddenToStringFailsWithoutEvalValue)
{
    GetStub().walkMethods = {EvalExecStub::WalkMethod{false, "ToString", 0, 0, &m_function}};
    GetStub().pEvalResult = nullptr;

    std::string output = "output";
    EXPECT_EQ(EvalExec::CallOverriddenToString(&m_thread, m_value.AsValue(), FormatSpecifier::None, output), E_FAIL);
    EXPECT_EQ(output, "output");
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    EXPECT_TRUE(GetStub().printStringRequests.empty());
}

// An eval that fails while waiting for its result fails the call before the value is dereferenced.
TEST_F(EvalExecTest, OverriddenToStringPropagatesEvalWaitFailure)
{
    GetStub().walkMethods = {EvalExecStub::WalkMethod{false, "ToString", 0, 0, &m_function}};
    GetStub().waitEvalResult = E_FAIL;

    std::string output = "output";
    EXPECT_EQ(EvalExec::CallOverriddenToString(&m_thread, m_value.AsValue(), FormatSpecifier::None, output), E_FAIL);
    EXPECT_EQ(output, "output");
    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    EXPECT_EQ(GetStub().waitEvalRequests.at(0).setupResult, S_OK);
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    EXPECT_TRUE(GetStub().printStringRequests.empty());
}

// A string value that cannot be printed fails the call and leaves the text of the caller unchanged.
TEST_F(EvalExecTest, OverriddenToStringPropagatesPrintFailure)
{
    GetStub().walkMethods = {EvalExecStub::WalkMethod{false, "ToString", 0, 0, &m_function}};
    GetStub().printedString = "text";
    GetStub().printStringResult = E_FAIL;

    std::string output = "output";
    EXPECT_EQ(EvalExec::CallOverriddenToString(&m_thread, m_value.AsValue(), FormatSpecifier::None, output), E_FAIL);
    EXPECT_EQ(output, "output");
}

// -----------------------------------------------------------------------------
// Constructor calls
// -----------------------------------------------------------------------------

// The constructor call passes the type parameters of the constructor type and the arguments of the call to the
// eval, and reports the value that the eval created.
TEST_F(EvalExecTest, CallConstructorPassesTypeParametersAndArguments)
{
    std::vector<ToRelease<ICorDebugType>> trTypeParams;
    m_parameterType.AddRef();
    trTypeParams.emplace_back(&m_parameterType);

    ICorDebugValue *pArgument = m_value.AsValue();
    ICorDebugValue *pResult = nullptr;
    ASSERT_EQ(EvalExec::CallConstructor(&m_thread, &m_function, trTypeParams, &pArgument, 1, &pResult), S_OK);

    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    EXPECT_EQ(GetStub().waitEvalRequests.at(0).pThread, &m_thread);
    ASSERT_EQ(m_eval.newParameterizedObjectRequests.size(), 1U);
    const FakeEval::NewParameterizedObjectRequest &request = m_eval.newParameterizedObjectRequests.at(0);
    EXPECT_EQ(request.pConstructor, &m_function);
    EXPECT_TRUE(request.hasTypeArgsPointer);
    EXPECT_EQ(request.typeArgs, std::vector<ICorDebugType *>({&m_parameterType}));
    EXPECT_TRUE(request.hasArgsPointer);
    EXPECT_EQ(request.args, std::vector<ICorDebugValue *>({pArgument}));
    EXPECT_EQ(pResult, &m_value);
}

// The constructor of a type without type parameters and without arguments is called with a non-null argument array,
// since the managed debugging API rejects a null argument array even for zero arguments.
TEST_F(EvalExecTest, CallConstructorPassesArgumentArrayForNoArguments)
{
    std::vector<ToRelease<ICorDebugType>> trTypeParams;

    ICorDebugValue *pResult = nullptr;
    ASSERT_EQ(EvalExec::CallConstructor(&m_thread, &m_function, trTypeParams, nullptr, 0, &pResult), S_OK);

    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    ASSERT_EQ(m_eval.newParameterizedObjectRequests.size(), 1U);
    const FakeEval::NewParameterizedObjectRequest &request = m_eval.newParameterizedObjectRequests.at(0);
    EXPECT_EQ(request.pConstructor, &m_function);
    EXPECT_TRUE(request.typeArgs.empty());
    EXPECT_TRUE(request.hasArgsPointer);
    EXPECT_TRUE(request.args.empty());
    EXPECT_EQ(pResult, &m_value);
}

// A failed eval setup fails the constructor call, and the eval waiter reports the failure of the setup to the
// caller.
TEST_F(EvalExecTest, CallConstructorReportsEvalSetupFailure)
{
    m_eval.newParameterizedObjectResult = E_FAIL;

    std::vector<ToRelease<ICorDebugType>> trTypeParams;
    ICorDebugValue *pResult = nullptr;
    EXPECT_EQ(EvalExec::CallConstructor(&m_thread, &m_function, trTypeParams, nullptr, 0, &pResult), E_FAIL);
    EXPECT_EQ(pResult, nullptr);
    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    EXPECT_EQ(GetStub().waitEvalRequests.at(0).setupResult, E_FAIL);
}

// An eval that fails while waiting for its result fails the constructor call, and the output of the caller stays
// unset.
TEST_F(EvalExecTest, CallConstructorPropagatesEvalWaitFailure)
{
    GetStub().waitEvalResult = E_FAIL;

    std::vector<ToRelease<ICorDebugType>> trTypeParams;
    ICorDebugValue *pResult = nullptr;
    EXPECT_EQ(EvalExec::CallConstructor(&m_thread, &m_function, trTypeParams, nullptr, 0, &pResult), E_FAIL);
    EXPECT_EQ(pResult, nullptr);
    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    EXPECT_EQ(GetStub().waitEvalRequests.at(0).setupResult, S_OK);
    ASSERT_EQ(m_eval.newParameterizedObjectRequests.size(), 1U);
}

// -----------------------------------------------------------------------------
// Static constructor calls
// -----------------------------------------------------------------------------

// Static constructor evaluation disabled by the eval flags fails the call before the type is read.
TEST_F(EvalExecTest, StaticConstructorRejectsDisabledEval)
{
    Config::SetEvalFlags(Config::evalNoFuncEval);
    m_type.elemType = ELEMENT_TYPE_CLASS;

    EXPECT_EQ(EvalExec::CallStaticConstructor(&m_thread, &m_type, FormatSpecifier::None), CORDBG_E_DEBUGGING_DISABLED);
    EXPECT_EQ(m_type.getTypeCalls, 0U);
    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
}

// A failed type read fails the static constructor call without running an eval.
TEST_F(EvalExecTest, StaticConstructorPropagatesTypeReadFailure)
{
    m_type.getTypeResult = E_FAIL;

    EXPECT_EQ(EvalExec::CallStaticConstructor(&m_thread, &m_type, FormatSpecifier::None), E_FAIL);
    EXPECT_EQ(m_type.getTypeCalls, 1U);
    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
}

// A type whose class cannot be read fails the static constructor call without running an eval.
TEST_F(EvalExecTest, StaticConstructorPropagatesClassFailure)
{
    m_type.elemType = ELEMENT_TYPE_CLASS;
    m_type.pClass = nullptr;

    EXPECT_EQ(EvalExec::CallStaticConstructor(&m_thread, &m_type, FormatSpecifier::None), E_FAIL);
    EXPECT_EQ(m_type.getTypeCalls, 1U);
    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
    EXPECT_TRUE(GetStub().findFunctionRequests.empty());
}

// The object of a value type triggers the class initialization by its allocation, so the call allocates the object
// with the type parameters of the type and does not suppress the finalizer of the class.
TEST_F(EvalExecTest, StaticConstructorOfValueTypeAllocatesObject)
{
    m_type.elemType = ELEMENT_TYPE_VALUETYPE;

    ASSERT_EQ(EvalExec::CallStaticConstructor(&m_thread, &m_type, FormatSpecifier::None), S_OK);

    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    const EvalExecStub::WaitEvalRequest &waitRequest = GetStub().waitEvalRequests.at(0);
    EXPECT_EQ(waitRequest.pThread, &m_thread);
    EXPECT_TRUE(waitRequest.receivesResult);
    ASSERT_EQ(m_eval.newParameterizedObjectNoConstructorRequests.size(), 1U);
    const FakeEval::NewParameterizedObjectNoConstructorRequest &request =
        m_eval.newParameterizedObjectNoConstructorRequests.at(0);
    EXPECT_EQ(request.pClass, &m_class);
    EXPECT_TRUE(request.typeArgs.empty());
    EXPECT_TRUE(GetStub().findFunctionRequests.empty());
    EXPECT_TRUE(m_eval.callParameterizedFunctionRequests.empty());
}

// The object of a class is passed to System.GC.SuppressFinalize(), which the call resolves in the core library
// module on the first use.
TEST_F(EvalExecTest, StaticConstructorOfClassSuppressesFinalize)
{
    m_type.elemType = ELEMENT_TYPE_CLASS;

    ASSERT_EQ(EvalExec::CallStaticConstructor(&m_thread, &m_type, FormatSpecifier::None), S_OK);

    ASSERT_EQ(GetStub().findFunctionRequests.size(), 1U);
    const EvalExecStub::FindFunctionRequest &findRequest = GetStub().findFunctionRequests.at(0);
    EXPECT_EQ(findRequest.pThread, &m_thread);
    EXPECT_EQ(findRequest.moduleFileName, "System.Private.CoreLib.dll");
    EXPECT_EQ(findRequest.typeName, WSTRING(W("System.GC")));
    EXPECT_EQ(findRequest.methodName, WSTRING(W("SuppressFinalize")));

    ASSERT_EQ(GetStub().waitEvalRequests.size(), 2U);
    EXPECT_TRUE(GetStub().waitEvalRequests.at(0).receivesResult);
    EXPECT_FALSE(GetStub().waitEvalRequests.at(1).receivesResult);
    ASSERT_EQ(m_eval.callParameterizedFunctionRequests.size(), 1U);
    const FakeEval::CallParameterizedFunctionRequest &callRequest = m_eval.callParameterizedFunctionRequests.at(0);
    EXPECT_EQ(callRequest.pFunction, &m_suppressFinalizeFunction);
    ASSERT_EQ(callRequest.args.size(), 1U);
    EXPECT_EQ(callRequest.args.at(0), &m_value);
}

// A class without System.GC.SuppressFinalize() in the modules fails the static constructor call before the
// suppression of the finalizer is called.
TEST_F(EvalExecTest, StaticConstructorFailsWithoutSuppressFinalize)
{
    m_type.elemType = ELEMENT_TYPE_CLASS;
    GetStub().pFoundFunction = nullptr;

    EXPECT_EQ(EvalExec::CallStaticConstructor(&m_thread, &m_type, FormatSpecifier::None), E_FAIL);
    EXPECT_EQ(GetStub().findFunctionRequests.size(), 1U);
    ASSERT_EQ(m_eval.newParameterizedObjectNoConstructorRequests.size(), 1U);
    EXPECT_TRUE(m_eval.callParameterizedFunctionRequests.empty());
}

// A failed System.GC.SuppressFinalize() call fails the static constructor call after the object of the class is
// allocated.
TEST_F(EvalExecTest, StaticConstructorPropagatesSuppressFinalizeFailure)
{
    m_type.elemType = ELEMENT_TYPE_CLASS;
    m_eval.callParameterizedFunctionResult = E_FAIL;

    EXPECT_EQ(EvalExec::CallStaticConstructor(&m_thread, &m_type, FormatSpecifier::None), E_FAIL);
    ASSERT_EQ(m_eval.newParameterizedObjectNoConstructorRequests.size(), 1U);
    ASSERT_EQ(m_eval.callParameterizedFunctionRequests.size(), 1U);
    ASSERT_EQ(GetStub().waitEvalRequests.size(), 2U);
    EXPECT_EQ(GetStub().waitEvalRequests.at(1).setupResult, E_FAIL);
}

// The System.GC.SuppressFinalize() method is resolved once, so the next call reuses the cached method.
TEST_F(EvalExecTest, StaticConstructorReusesSuppressFinalize)
{
    m_type.elemType = ELEMENT_TYPE_CLASS;

    ASSERT_EQ(EvalExec::CallStaticConstructor(&m_thread, &m_type, FormatSpecifier::None), S_OK);
    ASSERT_EQ(EvalExec::CallStaticConstructor(&m_thread, &m_type, FormatSpecifier::None), S_OK);

    EXPECT_EQ(GetStub().findFunctionRequests.size(), 1U);
    EXPECT_EQ(m_eval.callParameterizedFunctionRequests.size(), 2U);
}

// The cleanup releases the cached System.GC.SuppressFinalize() method, so the next call resolves it again.
TEST_F(EvalExecTest, CleanupReleasesSuppressFinalize)
{
    m_type.elemType = ELEMENT_TYPE_CLASS;

    ASSERT_EQ(EvalExec::CallStaticConstructor(&m_thread, &m_type, FormatSpecifier::None), S_OK);
    EvalExec::Cleanup();
    ASSERT_EQ(EvalExec::CallStaticConstructor(&m_thread, &m_type, FormatSpecifier::None), S_OK);

    EXPECT_EQ(GetStub().findFunctionRequests.size(), 2U);
    EXPECT_EQ(m_eval.callParameterizedFunctionRequests.size(), 2U);
}

// The type parameters of a generic type are the generic type arguments of the allocated type object.
TEST_F(EvalExecTest, StaticConstructorAllocatesGenericTypeObject)
{
    m_type.elemType = ELEMENT_TYPE_CLASS;
    GetStub().typeParameters = {&m_parameterType};

    ASSERT_EQ(EvalExec::CallStaticConstructor(&m_thread, &m_type, FormatSpecifier::None), S_OK);

    ASSERT_EQ(m_eval.newParameterizedObjectNoConstructorRequests.size(), 1U);
    const FakeEval::NewParameterizedObjectNoConstructorRequest &request =
        m_eval.newParameterizedObjectNoConstructorRequests.at(0);
    EXPECT_EQ(request.pClass, &m_class);
    EXPECT_EQ(request.typeArgs, std::vector<ICorDebugType *>({&m_parameterType}));
}

// -----------------------------------------------------------------------------
// Array, boolean and null value creation
// -----------------------------------------------------------------------------

// An array without dimensions has no rank to pass to the eval, so the creation fails without running an eval.
TEST_F(EvalExecTest, CreateArrayRejectsEmptyDimensions)
{
    std::vector<uint32_t> dimensions;

    ICorDebugValue *pResult = nullptr;
    EXPECT_EQ(EvalExec::CreateArray(&m_thread, &m_type, dimensions, &pResult), E_INVALIDARG);
    EXPECT_EQ(pResult, nullptr);
    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
    EXPECT_TRUE(m_eval.newParameterizedArrayRequests.empty());
}

// The array of the eval is created for the element type and the dimensions of the caller, without lower bounds.
TEST_F(EvalExecTest, CreateArrayPassesDimensions)
{
    std::vector<uint32_t> dimensions{2, 3};

    ICorDebugValue *pResult = nullptr;
    ASSERT_EQ(EvalExec::CreateArray(&m_thread, &m_type, dimensions, &pResult), S_OK);

    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    EXPECT_EQ(GetStub().waitEvalRequests.at(0).pThread, &m_thread);
    ASSERT_EQ(m_eval.newParameterizedArrayRequests.size(), 1U);
    const FakeEval::NewParameterizedArrayRequest &request = m_eval.newParameterizedArrayRequests.at(0);
    EXPECT_EQ(request.pElementType, &m_type);
    EXPECT_EQ(request.dimensions, std::vector<uint32_t>({2, 3}));
    EXPECT_FALSE(request.hasLowBoundsPointer);
    EXPECT_EQ(pResult, &m_value);
}

// A failed array creation in the eval fails the array creation of the caller.
TEST_F(EvalExecTest, CreateArrayPropagatesEvalFailure)
{
    m_eval.newParameterizedArrayResult = E_FAIL;
    std::vector<uint32_t> dimensions{2, 3};

    ICorDebugValue *pResult = nullptr;
    EXPECT_EQ(EvalExec::CreateArray(&m_thread, &m_type, dimensions, &pResult), E_FAIL);
    EXPECT_EQ(pResult, nullptr);
    ASSERT_EQ(m_eval.newParameterizedArrayRequests.size(), 1U);
    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    EXPECT_EQ(GetStub().waitEvalRequests.at(0).setupResult, E_FAIL);
}

// A boolean value that is not set to true keeps the false value that the eval created, so the helpers do not write
// the value.
TEST_F(EvalExecTest, CreateBooleanFalseDoesNotSetValue)
{
    ICorDebugValue *pValue = nullptr;
    ASSERT_EQ(EvalExec::CreateBooleanValue(&m_thread, &pValue, false), S_OK);

    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_BOOLEAN);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pClass, nullptr);
    EXPECT_EQ(m_value.setValueCalls, 0U);
    EXPECT_EQ(pValue, &m_value);
}

// The true boolean value is a one-byte value that the helpers write into the created value.
TEST_F(EvalExecTest, CreateBooleanTrueSetsValue)
{
    m_value.valueSize = 1;

    ICorDebugValue *pValue = nullptr;
    ASSERT_EQ(EvalExec::CreateBooleanValue(&m_thread, &pValue, true), S_OK);

    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_BOOLEAN);
    EXPECT_EQ(m_value.setValueCalls, 1U);
    EXPECT_EQ(m_value.setValueData, std::vector<uint8_t>({1}));
    EXPECT_EQ(pValue, &m_value);
}

// A created value whose size is not the size of a bool fails the boolean value creation without writing the TRUE
// value, since the managed debugging API copies the whole value.
TEST_F(EvalExecTest, CreateBooleanTrueSizeMismatchFails)
{
    m_value.valueSize = sizeof(uint16_t);

    ICorDebugValue *pValue = nullptr;
    EXPECT_EQ(EvalExec::CreateBooleanValue(&m_thread, &pValue, true), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_value.getSizeCalls, 1U);
    EXPECT_EQ(m_value.setValueCalls, 0U);
    EXPECT_EQ(m_value.m_refCount, 1U);
}

// A failed value creation fails the boolean value creation before the value is set.
TEST_F(EvalExecTest, CreateBooleanPropagatesValueCreationFailure)
{
    m_eval.pCreatedValue = nullptr;

    ICorDebugValue *pValue = nullptr;
    EXPECT_EQ(EvalExec::CreateBooleanValue(&m_thread, &pValue, true), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_EQ(m_value.setValueCalls, 0U);
}

// A failed eval creation fails the boolean value creation before the value is created.
TEST_F(EvalExecTest, CreateBooleanPropagatesEvalCreationFailure)
{
    m_thread.createEvalResult = E_FAIL;

    ICorDebugValue *pValue = nullptr;
    EXPECT_EQ(EvalExec::CreateBooleanValue(&m_thread, &pValue, true), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(m_eval.createValueRequests.empty());
    EXPECT_EQ(m_value.setValueCalls, 0U);
}

// The null reference is a value of the class element type without a class.
TEST_F(EvalExecTest, CreateNullValueCreatesNullReference)
{
    ICorDebugValue *pValue = nullptr;
    ASSERT_EQ(EvalExec::CreateNullValue(&m_thread, &pValue), S_OK);

    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pClass, nullptr);
    EXPECT_EQ(pValue, &m_value);
}

// A failed value creation fails the null reference creation.
TEST_F(EvalExecTest, CreateNullValuePropagatesValueCreationFailure)
{
    m_eval.pCreatedValue = nullptr;

    ICorDebugValue *pValue = nullptr;
    EXPECT_EQ(EvalExec::CreateNullValue(&m_thread, &pValue), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
}

// -----------------------------------------------------------------------------
// String and value type creation
// -----------------------------------------------------------------------------

// The text of the string is converted to UTF-16 and passed to the eval, so the string can hold characters outside of
// the ASCII range.
TEST_F(EvalExecTest, CreateStringPassesUtf16Text)
{
    // "ab" followed by U+00E9, which is two bytes in UTF-8.
    const std::string value("ab\xC3\xA9");
    WSTRING expectedValue(W("ab"));
    constexpr WCHAR accentedChar = 0x00E9;
    expectedValue.push_back(accentedChar);

    ICorDebugValue *pValue = nullptr;
    ASSERT_EQ(EvalExec::CreateString(&m_thread, value, &pValue), S_OK);

    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    EXPECT_EQ(GetStub().waitEvalRequests.at(0).pThread, &m_thread);
    ASSERT_EQ(m_eval.newStringRequests.size(), 1U);
    EXPECT_FALSE(m_eval.newStringRequests.at(0).hasLength);
    EXPECT_EQ(m_eval.newStringRequests.at(0).value, expectedValue);
    EXPECT_EQ(pValue, &m_value);
}

// An eval that fails while waiting for its result fails the string creation, and the output of the caller stays
// unset.
TEST_F(EvalExecTest, CreateStringPropagatesEvalWaitFailure)
{
    GetStub().waitEvalResult = E_FAIL;

    ICorDebugValue *pValue = nullptr;
    EXPECT_EQ(EvalExec::CreateString(&m_thread, "text", &pValue), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    EXPECT_EQ(GetStub().waitEvalRequests.at(0).setupResult, S_OK);
    ASSERT_EQ(m_eval.newStringRequests.size(), 1U);
}

// The value type object is allocated without a constructor, and the raw value of the caller is written into the
// unboxed value.
TEST_F(EvalExecTest, CreateValueTypeSetsRawValue)
{
    constexpr uint32_t rawValueInt = 42;
    std::vector<uint8_t> rawValue = GetValueBytes(rawValueInt);
    m_dereferencedValue.valueSize = static_cast<uint32_t>(rawValue.size());

    ICorDebugValue *pValue = nullptr;
    ASSERT_EQ(EvalExec::CreateValueType(&m_thread, &m_class, rawValue.data(), &pValue), S_OK);

    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    ASSERT_EQ(m_eval.newParameterizedObjectNoConstructorRequests.size(), 1U);
    EXPECT_EQ(m_eval.newParameterizedObjectNoConstructorRequests.at(0).pClass, &m_class);
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.at(0).typeArgs.empty());
    ASSERT_EQ(GetStub().dereferenceRequests.size(), 1U);
    EXPECT_EQ(GetStub().dereferenceRequests.at(0).pValue, &m_value);
    EXPECT_FALSE(GetStub().dereferenceRequests.at(0).receivesIsNull);
    EXPECT_EQ(m_dereferencedValue.setValueCalls, 1U);
    EXPECT_EQ(m_dereferencedValue.setValueData, rawValue);
    EXPECT_EQ(pValue, &m_value);
}

// The value type object without a raw value is the zero-initialized value that the eval created, so the value is not
// dereferenced and written.
TEST_F(EvalExecTest, CreateValueTypeWithoutRawValueKeepsValue)
{
    ICorDebugValue *pValue = nullptr;
    ASSERT_EQ(EvalExec::CreateValueType(&m_thread, &m_class, nullptr, &pValue), S_OK);

    ASSERT_EQ(m_eval.newParameterizedObjectNoConstructorRequests.size(), 1U);
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    EXPECT_EQ(m_dereferencedValue.setValueCalls, 0U);
    EXPECT_EQ(pValue, &m_value);
}

// A value type object that the eval could not create fails the raw value write.
TEST_F(EvalExecTest, CreateValueTypeFailsWithoutEvalValue)
{
    constexpr uint32_t rawValueInt = 42;
    std::vector<uint8_t> rawValue = GetValueBytes(rawValueInt);
    GetStub().pEvalResult = nullptr;

    ICorDebugValue *pValue = nullptr;
    EXPECT_EQ(EvalExec::CreateValueType(&m_thread, &m_class, rawValue.data(), &pValue), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
}

// An eval that fails while waiting for its result fails the value type creation before the raw value is written.
TEST_F(EvalExecTest, CreateValueTypePropagatesEvalWaitFailure)
{
    constexpr uint32_t rawValueInt = 42;
    std::vector<uint8_t> rawValue = GetValueBytes(rawValueInt);
    GetStub().waitEvalResult = E_FAIL;

    ICorDebugValue *pValue = nullptr;
    EXPECT_EQ(EvalExec::CreateValueType(&m_thread, &m_class, rawValue.data(), &pValue), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
}

// A value type object that cannot be dereferenced fails the raw value write, and the created value stays reported.
TEST_F(EvalExecTest, CreateValueTypePropagatesDereferenceFailure)
{
    constexpr uint32_t rawValueInt = 42;
    std::vector<uint8_t> rawValue = GetValueBytes(rawValueInt);
    GetStub().dereferenceResult = E_FAIL;

    ICorDebugValue *pValue = nullptr;
    EXPECT_EQ(EvalExec::CreateValueType(&m_thread, &m_class, rawValue.data(), &pValue), E_FAIL);
    EXPECT_EQ(pValue, &m_value);
    ASSERT_EQ(GetStub().dereferenceRequests.size(), 1U);
    EXPECT_EQ(m_dereferencedValue.setValueCalls, 0U);
}

// -----------------------------------------------------------------------------
// Literal values of the fields
// -----------------------------------------------------------------------------

// A literal field value without a raw value, a thread or an output value is invalid, and no layer is called.
TEST_F(EvalExecTest, LiteralFieldValueRejectsNullArguments)
{
    SigConstant sigConstant;
    sigConstant.elementType.elemType = ELEMENT_TYPE_I4;
    const std::vector<uint8_t> rawValue{0x2A, 0x00, 0x00, 0x00};
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralFieldValue(&m_thread, sigConstant, nullptr, 0, &pValue, realDisplayTypeName),
              E_INVALIDARG);
    EXPECT_EQ(EvalExec::CreateLiteralFieldValue(nullptr, sigConstant, rawValue.data(), 0, &pValue, realDisplayTypeName),
              E_INVALIDARG);
    EXPECT_EQ(
        EvalExec::CreateLiteralFieldValue(&m_thread, sigConstant, rawValue.data(), 0, nullptr, realDisplayTypeName),
        E_INVALIDARG);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
    EXPECT_TRUE(m_eval.createValueRequests.empty());
    EXPECT_EQ(m_value.setValueCalls + m_dereferencedValue.setValueCalls, 0U);
}

// The metadata API reports the length of a string constant in wide characters, so the helpers convert the length to
// bytes and the eval receives the text of the string with the length in wide characters.
TEST_F(EvalExecTest, LiteralFieldStringValueLengthIsInWideChars)
{
    const WSTRING text(W("abc"));
    SigConstant sigConstant;
    sigConstant.elementType.elemType = ELEMENT_TYPE_STRING;
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    ASSERT_EQ(EvalExec::CreateLiteralFieldValue(&m_thread, sigConstant, text.data(), static_cast<ULONG>(text.size()),
                                                &pValue, realDisplayTypeName),
              S_OK);

    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    EXPECT_EQ(GetStub().waitEvalRequests.at(0).pThread, &m_thread);
    ASSERT_EQ(m_eval.newStringRequests.size(), 1U);
    EXPECT_TRUE(m_eval.newStringRequests.at(0).hasLength);
    EXPECT_EQ(m_eval.newStringRequests.at(0).value, text);
    EXPECT_TRUE(realDisplayTypeName.empty());
    EXPECT_EQ(pValue, &m_value);
}

// A string literal field without text is a null reference of the string class.
TEST_F(EvalExecTest, LiteralFieldStringValueWithoutTextIsNull)
{
    const WCHAR terminator = 0;
    SigConstant sigConstant;
    sigConstant.elementType.elemType = ELEMENT_TYPE_STRING;
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    ASSERT_EQ(EvalExec::CreateLiteralFieldValue(&m_thread, sigConstant, &terminator, 0, &pValue, realDisplayTypeName),
              S_OK);

    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pClass, &m_stringClass);
    EXPECT_EQ(pValue, &m_value);
}

// The raw value of a primitive literal field is the value of the field, which the helpers write into the created
// value.
TEST_F(EvalExecTest, LiteralFieldPrimitiveValueCopiesRawValue)
{
    const std::vector<uint8_t> rawValue{0x78, 0x56, 0x34, 0x12};
    SigConstant sigConstant;
    sigConstant.elementType.elemType = ELEMENT_TYPE_I4;
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;
    m_value.valueSize = static_cast<uint32_t>(rawValue.size());

    ASSERT_EQ(
        EvalExec::CreateLiteralFieldValue(&m_thread, sigConstant, rawValue.data(), 0, &pValue, realDisplayTypeName),
        S_OK);

    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pClass, nullptr);
    EXPECT_EQ(m_value.setValueCalls, 1U);
    EXPECT_EQ(m_value.setValueData, rawValue);
    EXPECT_EQ(pValue, &m_value);
}

// A primitive literal field whose value the eval cannot create fails the creation before the value is set.
TEST_F(EvalExecTest, LiteralFieldPrimitiveValuePropagatesValueCreationFailure)
{
    m_eval.pCreatedValue = nullptr;
    const std::vector<uint8_t> rawValue{0x2A, 0x00, 0x00, 0x00};
    SigConstant sigConstant;
    sigConstant.elementType.elemType = ELEMENT_TYPE_I4;
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(
        EvalExec::CreateLiteralFieldValue(&m_thread, sigConstant, rawValue.data(), 0, &pValue, realDisplayTypeName),
        E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(m_value.setValueCalls, 0U);
}

// A literal field of an element type without a constant representation is invalid, and the display type name of the
// caller is cleared.
TEST_F(EvalExecTest, LiteralFieldValueRejectsUnsupportedElementType)
{
    SigConstant sigConstant;
    sigConstant.elementType.elemType = ELEMENT_TYPE_VOID;
    const std::vector<uint8_t> rawValue{0};
    std::string realDisplayTypeName = "stale";
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(
        EvalExec::CreateLiteralFieldValue(&m_thread, sigConstant, rawValue.data(), 0, &pValue, realDisplayTypeName),
        E_INVALIDARG);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(realDisplayTypeName.empty());
    EXPECT_TRUE(m_eval.createValueRequests.empty());
}

// The raw value of a native-sized integer field points into the metadata heap right after the compressed length
// prefix of the blob, so the helpers read the prefix to widen the truncated value of the field to the native size.
TEST_F(EvalExecTest, LiteralFieldNativeIntReadsBlobSizePrefix)
{
    const int32_t truncatedValue = -10;
    std::vector<uint8_t> blob(1 + sizeof(truncatedValue));
    blob.at(0) = static_cast<uint8_t>(sizeof(truncatedValue));
    std::memcpy(blob.data() + 1, &truncatedValue, sizeof(truncatedValue));

    SigConstant sigConstant;
    sigConstant.elementType.elemType = ELEMENT_TYPE_I;
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;
    m_value.valueSize = sizeof(intptr_t);

    ASSERT_EQ(
        EvalExec::CreateLiteralFieldValue(&m_thread, sigConstant, blob.data() + 1, 0, &pValue, realDisplayTypeName),
        S_OK);

    EXPECT_EQ(realDisplayTypeName, "nint");
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, sizeof(intptr_t) == 4 ? ELEMENT_TYPE_I4 : ELEMENT_TYPE_I8);
    const intptr_t expectedValue = truncatedValue;
    EXPECT_EQ(m_value.setValueData, GetValueBytes(expectedValue));
    EXPECT_EQ(pValue, &m_value);
}

// The prefix of a full-width native-sized unsigned integer field blob holds the size of the whole value of the field.
TEST_F(EvalExecTest, LiteralFieldNativeUIntReadsFullWidthBlob)
{
    const uintptr_t fullValue = 42;
    std::vector<uint8_t> blob(1 + sizeof(fullValue));
    blob.at(0) = static_cast<uint8_t>(sizeof(fullValue));
    std::memcpy(blob.data() + 1, &fullValue, sizeof(fullValue));

    SigConstant sigConstant;
    sigConstant.elementType.elemType = ELEMENT_TYPE_U;
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;
    m_value.valueSize = sizeof(uintptr_t);

    ASSERT_EQ(
        EvalExec::CreateLiteralFieldValue(&m_thread, sigConstant, blob.data() + 1, 0, &pValue, realDisplayTypeName),
        S_OK);

    EXPECT_EQ(realDisplayTypeName, "nuint");
    EXPECT_EQ(m_value.setValueData, GetValueBytes(fullValue));
}

// A blob whose prefix does not look like the size of a numeric constant is not read, so the field keeps a
// zero-initialized value instead of reading memory past the blob.
TEST_F(EvalExecTest, LiteralFieldNativeUIntIgnoresUnknownBlobSize)
{
    const std::vector<uint8_t> blob{2, 0x2A, 0x00};

    SigConstant sigConstant;
    sigConstant.elementType.elemType = ELEMENT_TYPE_U;
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;
    m_value.valueSize = sizeof(uintptr_t);

    ASSERT_EQ(
        EvalExec::CreateLiteralFieldValue(&m_thread, sigConstant, blob.data() + 1, 0, &pValue, realDisplayTypeName),
        S_OK);

    EXPECT_EQ(realDisplayTypeName, "nuint");
    EXPECT_EQ(m_value.setValueData, std::vector<uint8_t>(sizeof(uintptr_t), 0));
}

// A decimal literal field holds the in-memory value of the field, which the helpers write into the created value
// without converting it, unlike the decimal value of a local constant.
TEST_F(EvalExecTest, LiteralFieldDecimalValueIsPassedAsIs)
{
    const std::vector<uint8_t> rawValue{0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
                                        0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00};
    SigConstant sigConstant;
    sigConstant.elementType = MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "System.Decimal", testTypeDefToken);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;
    m_dereferencedValue.valueSize = static_cast<uint32_t>(rawValue.size());

    ASSERT_EQ(
        EvalExec::CreateLiteralFieldValue(&m_thread, sigConstant, rawValue.data(), 0, &pValue, realDisplayTypeName),
        S_OK);

    EXPECT_EQ(m_dereferencedValue.setValueCalls, 1U);
    EXPECT_EQ(m_dereferencedValue.setValueData, rawValue);
    EXPECT_TRUE(realDisplayTypeName.empty());
    EXPECT_EQ(pValue, &m_dereferencedValue);
}

// -----------------------------------------------------------------------------
// Literal values of the local constants
// -----------------------------------------------------------------------------

// A local constant without a thread, an inline value or an output value is invalid, and no layer is called.
TEST_F(EvalExecTest, LiteralLocalValueRejectsNullArguments)
{
    const std::vector<uint8_t> rawValue{0x2A};
    SigConstant sigConstant = MakeLocalConstant(MakeElementType(ELEMENT_TYPE_I4), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(nullptr, sigConstant, &pValue, realDisplayTypeName), E_INVALIDARG);
    SigConstant constantWithoutValue = sigConstant;
    constantWithoutValue.pRawValue = nullptr;
    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, constantWithoutValue, &pValue, realDisplayTypeName),
              E_INVALIDARG);
    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, nullptr, realDisplayTypeName), E_INVALIDARG);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(m_eval.createValueRequests.empty());
    EXPECT_EQ(m_value.setValueCalls, 0U);
}

// The inline value of a native-sized signed integer local constant may be shorter than the native size, so the
// helpers sign-extend the truncated value to the native size and name the display type of the value `nint`.
TEST_F(EvalExecTest, LiteralLocalNativeIntSignExtendsTruncatedValue)
{
    const int32_t truncatedValue = -10;
    const std::vector<uint8_t> rawValue = GetValueBytes(truncatedValue);
    SigConstant sigConstant = MakeLocalConstant(MakeElementType(ELEMENT_TYPE_I), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;
    m_value.valueSize = sizeof(intptr_t);

    ASSERT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), S_OK);

    EXPECT_EQ(realDisplayTypeName, "nint");
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, sizeof(intptr_t) == 4 ? ELEMENT_TYPE_I4 : ELEMENT_TYPE_I8);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pClass, nullptr);
    const intptr_t expectedValue = truncatedValue;
    EXPECT_EQ(m_value.setValueData, GetValueBytes(expectedValue));
    EXPECT_EQ(pValue, &m_value);
}

// The inline value of a native-sized unsigned integer local constant is zero-extended to the native size, since the
// signature holds only the truncated bytes of the value, and the display type of the value is `nuint`.
TEST_F(EvalExecTest, LiteralLocalNativeUIntZeroExtendsTruncatedValue)
{
    const int32_t truncatedValue = -10;
    const std::vector<uint8_t> rawValue = GetValueBytes(truncatedValue);
    SigConstant sigConstant = MakeLocalConstant(MakeElementType(ELEMENT_TYPE_U), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;
    m_value.valueSize = sizeof(uintptr_t);

    ASSERT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), S_OK);

    EXPECT_EQ(realDisplayTypeName, "nuint");
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, sizeof(uintptr_t) == 4 ? ELEMENT_TYPE_U4 : ELEMENT_TYPE_U8);
    const uintptr_t expectedValue = static_cast<uint32_t>(truncatedValue);
    EXPECT_EQ(m_value.setValueData, GetValueBytes(expectedValue));
}

// A native-sized unsigned integer local constant whose inline value holds the whole native value is passed to the
// created value as is.
TEST_F(EvalExecTest, LiteralLocalNativeUIntPassesFullWidthValue)
{
    const uintptr_t fullValue = 42;
    const std::vector<uint8_t> rawValue = GetValueBytes(fullValue);
    SigConstant sigConstant = MakeLocalConstant(MakeElementType(ELEMENT_TYPE_U), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;
    m_value.valueSize = sizeof(uintptr_t);

    ASSERT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), S_OK);

    EXPECT_EQ(realDisplayTypeName, "nuint");
    EXPECT_EQ(m_value.setValueData, rawValue);
}

// The inline value of a decimal local constant is serialized by Roslyn in the local constant signature format, so
// the helpers convert it to the in-memory layout of System.Decimal: flags, hi, lo, mid.
TEST_F(EvalExecTest, LiteralLocalDecimalConstantIsConverted)
{
    // The 13-byte signature value: the scale byte 0x82 (a negative value with scale 2), then lo, mid and hi.
    const std::vector<uint8_t> rawValue{0x82, 0x44, 0x33, 0x22, 0x11, 0x88, 0x77, 0x66, 0x55, 0xCC, 0xBB, 0xAA, 0x99};
    SigConstant sigConstant;
    sigConstant.elementType = MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "System.Decimal", testTypeDefToken);
    sigConstant.pRawValue = rawValue.data();
    sigConstant.rawValueLength = static_cast<ULONG>(rawValue.size());
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;
    m_dereferencedValue.valueSize = decimalValueSize;

    ASSERT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), S_OK);

    // The in-memory value: flags (scale 2 in bits 16-23, sign in bit 31), hi, lo, mid.
    const std::vector<uint8_t> expectedValueData{0x00, 0x00, 0x02, 0x80, 0xCC, 0xBB, 0xAA, 0x99,
                                                 0x44, 0x33, 0x22, 0x11, 0x88, 0x77, 0x66, 0x55};
    EXPECT_EQ(m_dereferencedValue.setValueCalls, 1U);
    EXPECT_EQ(m_dereferencedValue.setValueData, expectedValueData);
    EXPECT_TRUE(realDisplayTypeName.empty());
    EXPECT_EQ(pValue, &m_dereferencedValue);
}

// A positive decimal local constant keeps the sign bit of the flags cleared.
TEST_F(EvalExecTest, LiteralLocalPositiveDecimalConstantIsConverted)
{
    // The 13-byte signature value: the scale byte 1, then the lo value 7 and zero mid and hi values.
    const std::vector<uint8_t> rawValue{0x01, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    SigConstant sigConstant;
    sigConstant.elementType = MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "System.Decimal", testTypeDefToken);
    sigConstant.pRawValue = rawValue.data();
    sigConstant.rawValueLength = static_cast<ULONG>(rawValue.size());
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;
    m_dereferencedValue.valueSize = decimalValueSize;

    ASSERT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), S_OK);

    const std::vector<uint8_t> expectedValueData{0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    EXPECT_EQ(m_dereferencedValue.setValueData, expectedValueData);
}

// The inline value of a decimal local constant must hold the whole 13-byte signature format, so the creation fails
// for a shorter value before the type and the value are created in the debuggee.
TEST_F(EvalExecTest, LiteralLocalDecimalConstantRejectsTruncatedValue)
{
    // The 12-byte signature value: the scale byte 0x82, the lo and mid values, and the hi value without its last
    // byte.
    const std::vector<uint8_t> rawValue{0x82, 0x44, 0x33, 0x22, 0x11, 0x88, 0x77, 0x66, 0x55, 0xCC, 0xBB, 0xAA};
    SigConstant sigConstant;
    sigConstant.elementType = MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "System.Decimal", testTypeDefToken);
    sigConstant.pRawValue = rawValue.data();
    sigConstant.rawValueLength = static_cast<ULONG>(rawValue.size());
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_INVALIDARG);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(m_module.classFromTokenRequests.empty());
    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    EXPECT_EQ(m_dereferencedValue.setValueCalls, 0U);
    EXPECT_TRUE(realDisplayTypeName.empty());
}

// The text of a string local constant is encoded in wide characters in the signature, so the eval receives a string
// of the same text.
TEST_F(EvalExecTest, LiteralLocalStringConstantCreatesString)
{
    const WSTRING text(W("local"));
    std::vector<uint8_t> rawValue(text.size() * sizeof(WCHAR));
    std::memcpy(rawValue.data(), text.data(), rawValue.size());
    SigConstant sigConstant = MakeLocalConstant(MakeElementType(ELEMENT_TYPE_STRING), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    ASSERT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), S_OK);

    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    ASSERT_EQ(m_eval.newStringRequests.size(), 1U);
    EXPECT_TRUE(m_eval.newStringRequests.at(0).hasLength);
    EXPECT_EQ(m_eval.newStringRequests.at(0).value, text);
    EXPECT_EQ(pValue, &m_value);
}

// An eval that fails while waiting for its result fails the string local constant creation, and the output of the
// caller stays unset.
TEST_F(EvalExecTest, LiteralLocalStringConstantPropagatesEvalWaitFailure)
{
    const WSTRING text(W("local"));
    std::vector<uint8_t> rawValue(text.size() * sizeof(WCHAR));
    std::memcpy(rawValue.data(), text.data(), rawValue.size());
    SigConstant sigConstant = MakeLocalConstant(MakeElementType(ELEMENT_TYPE_STRING), rawValue);
    GetStub().waitEvalResult = E_FAIL;
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    EXPECT_EQ(GetStub().waitEvalRequests.at(0).setupResult, S_OK);
    ASSERT_EQ(m_eval.newStringRequests.size(), 1U);
}

// A string local constant without text is a null reference of the string class.
TEST_F(EvalExecTest, LiteralLocalStringConstantWithoutTextIsNull)
{
    const std::vector<uint8_t> rawValue{0xFF};
    SigConstant sigConstant = MakeLocalConstant(MakeElementType(ELEMENT_TYPE_STRING), rawValue);
    sigConstant.rawValueLength = 0;
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    ASSERT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), S_OK);

    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pClass, &m_stringClass);
    EXPECT_EQ(pValue, &m_value);
}

// The boxed object of a value type local constant is created without a constructor, and the inline value of the
// constant is written into the unboxed value.
TEST_F(EvalExecTest, LiteralLocalValueTypeIsBoxedAndWritten)
{
    const std::vector<uint8_t> rawValue{0x01, 0x02, 0x03, 0x04};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", testTypeDefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;
    m_dereferencedValue.valueSize = static_cast<uint32_t>(rawValue.size());

    ASSERT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), S_OK);

    EXPECT_EQ(m_thread.getActiveFrameCalls, 1U);
    EXPECT_EQ(m_function.getModuleCalls, 1U);
    EXPECT_EQ(m_module.classFromTokenRequests, std::vector<mdTypeDef>({testTypeDefToken}));
    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    EXPECT_EQ(GetStub().waitEvalRequests.at(0).pThread, &m_thread);
    ASSERT_EQ(m_eval.newParameterizedObjectNoConstructorRequests.size(), 1U);
    const FakeEval::NewParameterizedObjectNoConstructorRequest &boxRequest =
        m_eval.newParameterizedObjectNoConstructorRequests.at(0);
    EXPECT_EQ(boxRequest.pClass, &m_class);
    EXPECT_TRUE(boxRequest.typeArgs.empty());
    ASSERT_EQ(GetStub().dereferenceRequests.size(), 1U);
    EXPECT_EQ(GetStub().dereferenceRequests.at(0).pValue, &m_value);
    EXPECT_FALSE(GetStub().dereferenceRequests.at(0).receivesIsNull);
    EXPECT_EQ(m_dereferencedValue.setValueCalls, 1U);
    EXPECT_EQ(m_dereferencedValue.setValueData, rawValue);
    EXPECT_TRUE(realDisplayTypeName.empty());
    EXPECT_EQ(pValue, &m_dereferencedValue);
}

// A value type local constant of a generic type is not supported, so the creation fails before the active frame is
// read.
TEST_F(EvalExecTest, LiteralLocalGenericValueTypeIsNotSupported)
{
    GetStub().genericArities["Namespace.Box`1"] = 1;
    const std::vector<uint8_t> rawValue{0x01, 0x02};
    SigConstant sigConstant =
        MakeLocalConstant(MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Box`1", testTypeDefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_NOTIMPL);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(GetStub().parseTotalGenericArityRequests.size(), 1U);
    EXPECT_EQ(GetStub().parseTotalGenericArityRequests.at(0), "Namespace.Box`1");
    EXPECT_EQ(m_thread.getActiveFrameCalls, 0U);
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
}

// A value type local constant that the type specification describes is not supported, so the creation fails before
// the class of the type is resolved.
TEST_F(EvalExecTest, LiteralLocalTypeSpecValueTypeIsNotSupported)
{
    const std::vector<uint8_t> rawValue{0x01, 0x02};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", testTypeSpecToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_NOTIMPL);
    EXPECT_EQ(m_thread.getActiveFrameCalls, 1U);
    EXPECT_EQ(m_function.getModuleCalls, 1U);
    EXPECT_TRUE(m_module.classFromTokenRequests.empty());
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
}

// A value type local constant with a type token that is neither a type definition, a type reference nor a type
// specification is invalid.
TEST_F(EvalExecTest, LiteralLocalValueTypeRejectsUnknownTypeToken)
{
    const auto unknownToken = static_cast<mdToken>(TokenFromRid(1, mdtMethodDef));
    const std::vector<uint8_t> rawValue{0x01, 0x02};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", unknownToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_INVALIDARG);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_EQ(m_thread.getActiveFrameCalls, 1U);
    EXPECT_TRUE(m_module.classFromTokenRequests.empty());
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
}

// A value type local constant needs the active frame to resolve the module of its type token, so a thread without an
// active frame fails the creation.
TEST_F(EvalExecTest, LiteralLocalValueTypeFailsWithoutActiveFrame)
{
    m_thread.pActiveFrame = nullptr;
    const std::vector<uint8_t> rawValue{0x01, 0x02};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", testTypeDefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(m_thread.getActiveFrameCalls, 1U);
    EXPECT_EQ(m_function.getModuleCalls, 0U);
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
}

// A failed active frame lookup fails the value type local constant creation before the function is read.
TEST_F(EvalExecTest, LiteralLocalValueTypePropagatesActiveFrameFailure)
{
    m_thread.getActiveFrameResult = E_FAIL;
    const std::vector<uint8_t> rawValue{0x01, 0x02};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", testTypeDefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(m_function.getModuleCalls, 0U);
}

// A value type local constant whose active frame has no function fails the creation before the module is read.
TEST_F(EvalExecTest, LiteralLocalValueTypePropagatesFunctionFailure)
{
    m_frame.pFunction = nullptr;
    const std::vector<uint8_t> rawValue{0x01, 0x02};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", testTypeDefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_EQ(m_function.getModuleCalls, 0U);
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
}

// A value type local constant whose function cannot report its module fails the creation before the class of the
// type is read.
TEST_F(EvalExecTest, LiteralLocalValueTypePropagatesModuleFailure)
{
    m_function.getModuleResult = E_FAIL;
    const std::vector<uint8_t> rawValue{0x01, 0x02};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", testTypeDefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_EQ(m_function.getModuleCalls, 1U);
    EXPECT_TRUE(m_module.classFromTokenRequests.empty());
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
}

// A value type local constant whose eval reported no boxed value fails before the value is written.
TEST_F(EvalExecTest, LiteralLocalValueTypeFailsWithoutBoxedValue)
{
    GetStub().pEvalResult = nullptr;
    const std::vector<uint8_t> rawValue{0x01, 0x02};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", testTypeDefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    EXPECT_EQ(m_dereferencedValue.setValueCalls, 0U);
}

// A boxed value type local constant that cannot be dereferenced fails the creation before the value is written.
TEST_F(EvalExecTest, LiteralLocalValueTypePropagatesDereferenceFailure)
{
    GetStub().dereferenceResult = E_FAIL;
    const std::vector<uint8_t> rawValue{0x01, 0x02};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", testTypeDefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(GetStub().dereferenceRequests.size(), 1U);
    EXPECT_EQ(GetStub().dereferenceRequests.at(0).pValue, &m_value);
    EXPECT_EQ(m_dereferencedValue.setValueCalls, 0U);
}

// A value type local constant whose class token cannot be resolved fails the creation before the object is boxed.
TEST_F(EvalExecTest, LiteralLocalValueTypePropagatesClassTokenFailure)
{
    m_module.getClassFromTokenResult = E_FAIL;
    const std::vector<uint8_t> rawValue{0x01, 0x02};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", testTypeDefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_EQ(m_module.classFromTokenRequests, std::vector<mdTypeDef>({testTypeDefToken}));
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
    EXPECT_EQ(m_dereferencedValue.setValueCalls, 0U);
}

// A value type reference of a local constant whose metadata cannot be read fails the creation before the modules
// are walked.
TEST_F(EvalExecTest, LiteralLocalValueTypePropagatesMetadataFailure)
{
    m_module.getMetaDataInterfaceResult = E_FAIL;
    const auto typeRefToken = static_cast<mdTypeRef>(TokenFromRid(1, mdtTypeRef));
    const std::vector<uint8_t> rawValue{0x01, 0x02};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", typeRefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(GetStub().forEachModuleRequests.empty());
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
}

// A value type reference of a local constant whose type reference cannot be read fails the creation before the
// modules are walked.
TEST_F(EvalExecTest, LiteralLocalValueTypePropagatesTypeRefFailure)
{
    m_metaDataImport.getTypeRefPropsResult = E_FAIL;
    const auto typeRefToken = static_cast<mdTypeRef>(TokenFromRid(1, mdtTypeRef));
    const std::vector<uint8_t> rawValue{0x01, 0x02};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", typeRefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(GetStub().forEachModuleRequests.empty());
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
}

// A value type reference of a local constant resolves to the type definition of the module that declares the type,
// so the boxed object is created for the class of that module.
TEST_F(EvalExecTest, LiteralLocalValueTypeReferenceResolvesInModule)
{
    const WSTRING typeName(W("Namespace.Outer+Inner"));
    mdTypeDef typeDefToken = mdTypeDefNil;
    const mdTypeRef typeRefToken = AddTypeReference(typeName, typeDefToken);
    const std::vector<uint8_t> rawValue{0x01, 0x02, 0x03, 0x04};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", typeRefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;
    m_dereferencedValue.valueSize = static_cast<uint32_t>(rawValue.size());

    ASSERT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), S_OK);

    ASSERT_EQ(GetStub().forEachModuleRequests.size(), 1U);
    const EvalExecStub::ForEachModuleRequest &moduleRequest = GetStub().forEachModuleRequests.at(0);
    EXPECT_EQ(moduleRequest.pThread, &m_thread);
    EXPECT_EQ(moduleRequest.callbackCalls, 2U);
    EXPECT_EQ(moduleRequest.callbackResult, S_OK);
    EXPECT_TRUE(m_module.classFromTokenRequests.empty());
    EXPECT_EQ(m_referenceModule.classFromTokenRequests, std::vector<mdTypeDef>({typeDefToken}));
    ASSERT_EQ(m_eval.newParameterizedObjectNoConstructorRequests.size(), 1U);
    EXPECT_EQ(m_eval.newParameterizedObjectNoConstructorRequests.at(0).pClass, &m_referenceClass);
    EXPECT_EQ(m_dereferencedValue.setValueData, rawValue);
    EXPECT_EQ(pValue, &m_dereferencedValue);
}

// A value type reference of a local constant fails the creation when the metadata of a module that the walk visits
// cannot be read, so the type definition of the reference cannot be looked up in that module.
TEST_F(EvalExecTest, LiteralLocalValueTypeReferencePropagatesModuleMetadataFailure)
{
    const mdTypeRef typeRefToken = m_metaDataImport.AddTypeRef(WSTRING(W("Namespace.Outer+Inner")));
    GetStub().modules = {&m_module, &m_referenceModule};
    m_referenceModule.getMetaDataInterfaceResult = E_FAIL;
    const std::vector<uint8_t> rawValue{0x01, 0x02};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", typeRefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(GetStub().forEachModuleRequests.size(), 1U);
    const EvalExecStub::ForEachModuleRequest &moduleRequest = GetStub().forEachModuleRequests.at(0);
    EXPECT_EQ(moduleRequest.callbackCalls, 2U);
    EXPECT_EQ(moduleRequest.callbackResult, E_FAIL);
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
}

// A value type reference of a local constant fails the creation when the module that declares the type cannot
// resolve the type definition to a class, so the object is not boxed.
TEST_F(EvalExecTest, LiteralLocalValueTypeReferencePropagatesClassTokenFailure)
{
    const WSTRING typeName(W("Namespace.Outer+Inner"));
    mdTypeDef typeDefToken = mdTypeDefNil;
    const mdTypeRef typeRefToken = AddTypeReference(typeName, typeDefToken);
    m_referenceModule.getClassFromTokenResult = E_FAIL;
    const std::vector<uint8_t> rawValue{0x01, 0x02};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", typeRefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(GetStub().forEachModuleRequests.size(), 1U);
    const EvalExecStub::ForEachModuleRequest &moduleRequest = GetStub().forEachModuleRequests.at(0);
    EXPECT_EQ(moduleRequest.callbackCalls, 2U);
    EXPECT_EQ(moduleRequest.callbackResult, E_FAIL);
    EXPECT_EQ(m_referenceModule.classFromTokenRequests, std::vector<mdTypeDef>({typeDefToken}));
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
}

// A value type reference of a local constant that no module declares cannot be resolved, so the creation fails
// after the modules are walked.
TEST_F(EvalExecTest, LiteralLocalValueTypeReferenceFailsWithoutType)
{
    const mdTypeRef typeRefToken = m_metaDataImport.AddTypeRef(WSTRING(W("Namespace.Missing")));
    GetStub().modules = {&m_module};
    const std::vector<uint8_t> rawValue{0x01, 0x02};
    SigConstant sigConstant =
        MakeLocalConstant(MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Missing", typeRefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_INVALIDARG);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(GetStub().forEachModuleRequests.size(), 1U);
    EXPECT_EQ(GetStub().forEachModuleRequests.at(0).callbackCalls, 1U);
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
}

// A class local constant is a null reference of the class that the type token of the constant describes.
TEST_F(EvalExecTest, LiteralLocalClassValueIsCreatedFromTypeDef)
{
    const std::vector<uint8_t> rawValue{0x00};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_CLASS, "Namespace.Outer+Inner", testTypeDefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    ASSERT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), S_OK);

    EXPECT_EQ(m_module.classFromTokenRequests, std::vector<mdTypeDef>({testTypeDefToken}));
    EXPECT_TRUE(GetStub().forEachModuleRequests.empty());
    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pClass, &m_class);
    EXPECT_TRUE(realDisplayTypeName.empty());
    EXPECT_EQ(pValue, &m_value);
}

// A class local constant whose type definition the module cannot resolve to a class fails the creation before the
// value is created.
TEST_F(EvalExecTest, LiteralLocalClassValuePropagatesClassTokenFailure)
{
    m_module.getClassFromTokenResult = E_FAIL;
    const std::vector<uint8_t> rawValue{0x00};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_CLASS, "Namespace.Outer+Inner", testTypeDefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_EQ(m_module.classFromTokenRequests, std::vector<mdTypeDef>({testTypeDefToken}));
    EXPECT_TRUE(m_eval.createValueRequests.empty());
}

// A class local constant whose value the eval cannot create fails the creation, and the display type name of the
// caller stays empty.
TEST_F(EvalExecTest, LiteralLocalClassValuePropagatesValueCreationFailure)
{
    m_eval.pCreatedValue = nullptr;
    const std::vector<uint8_t> rawValue{0x00};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_CLASS, "Namespace.Outer+Inner", testTypeDefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pClass, &m_class);
    EXPECT_TRUE(realDisplayTypeName.empty());
}

// A class local constant of a generic type is not supported, so the creation fails before the active frame is read.
TEST_F(EvalExecTest, LiteralLocalGenericClassIsNotSupported)
{
    GetStub().genericArities["Namespace.Box`1"] = 1;
    const std::vector<uint8_t> rawValue{0x00};
    SigConstant sigConstant =
        MakeLocalConstant(MakeNamedElementType(ELEMENT_TYPE_CLASS, "Namespace.Box`1", testTypeDefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_NOTIMPL);
    EXPECT_EQ(m_thread.getActiveFrameCalls, 0U);
    EXPECT_TRUE(m_eval.createValueRequests.empty());
}

// A class local constant needs the active frame to resolve the module of its type token, so a thread without an
// active frame fails the creation.
TEST_F(EvalExecTest, LiteralLocalClassValueFailsWithoutActiveFrame)
{
    m_thread.pActiveFrame = nullptr;
    const std::vector<uint8_t> rawValue{0x00};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_CLASS, "Namespace.Outer+Inner", testTypeDefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(m_thread.getActiveFrameCalls, 1U);
    EXPECT_EQ(m_function.getModuleCalls, 0U);
    EXPECT_TRUE(m_eval.createValueRequests.empty());
}

// A class reference of a local constant that the module of the frame declares resolves in that module, so the walk
// stops before the remaining modules are visited.
TEST_F(EvalExecTest, LiteralLocalClassReferenceResolvesInFirstModule)
{
    const WSTRING typeName(W("Namespace.Outer+Inner"));
    const mdTypeRef typeRefToken = m_metaDataImport.AddTypeRef(typeName);
    const mdTypeDef typeDefToken = m_metaDataImport.AddNamedTypeDef(typeName);
    GetStub().modules = {&m_module, &m_referenceModule};
    const std::vector<uint8_t> rawValue{0x00};
    SigConstant sigConstant =
        MakeLocalConstant(MakeNamedElementType(ELEMENT_TYPE_CLASS, "Namespace.Outer+Inner", typeRefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    ASSERT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), S_OK);

    ASSERT_EQ(GetStub().forEachModuleRequests.size(), 1U);
    const EvalExecStub::ForEachModuleRequest &moduleRequest = GetStub().forEachModuleRequests.at(0);
    EXPECT_EQ(moduleRequest.callbackCalls, 1U);
    EXPECT_EQ(moduleRequest.callbackResult, S_OK);
    EXPECT_EQ(m_module.classFromTokenRequests, std::vector<mdTypeDef>({typeDefToken}));
    EXPECT_TRUE(m_referenceModule.classFromTokenRequests.empty());
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pClass, &m_class);
    EXPECT_TRUE(realDisplayTypeName.empty());
    EXPECT_EQ(pValue, &m_value);
}

// A class reference of a local constant resolves by its fully-qualified name to the type definition of the module
// that declares the type.
TEST_F(EvalExecTest, LiteralLocalClassReferenceResolvesInModule)
{
    const WSTRING typeName(W("Namespace.Outer+Inner"));
    mdTypeDef typeDefToken = mdTypeDefNil;
    const mdTypeRef typeRefToken = AddTypeReference(typeName, typeDefToken);
    const std::vector<uint8_t> rawValue{0x00};
    SigConstant sigConstant =
        MakeLocalConstant(MakeNamedElementType(ELEMENT_TYPE_CLASS, "Namespace.Outer+Inner", typeRefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    ASSERT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), S_OK);

    ASSERT_EQ(GetStub().forEachModuleRequests.size(), 1U);
    EXPECT_EQ(GetStub().forEachModuleRequests.at(0).callbackCalls, 2U);
    EXPECT_TRUE(m_module.classFromTokenRequests.empty());
    EXPECT_EQ(m_referenceModule.classFromTokenRequests, std::vector<mdTypeDef>({typeDefToken}));
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pClass, &m_referenceClass);
    EXPECT_EQ(pValue, &m_value);
}

// A class reference of a local constant fails the creation when the metadata of the module that the walk visits
// cannot be read, so the type definition of the reference cannot be looked up in that module.
TEST_F(EvalExecTest, LiteralLocalClassReferencePropagatesModuleMetadataFailure)
{
    const mdTypeRef typeRefToken = m_metaDataImport.AddTypeRef(WSTRING(W("Namespace.Outer+Inner")));
    GetStub().modules = {&m_module, &m_referenceModule};
    m_referenceModule.getMetaDataInterfaceResult = E_FAIL;
    const std::vector<uint8_t> rawValue{0x00};
    SigConstant sigConstant =
        MakeLocalConstant(MakeNamedElementType(ELEMENT_TYPE_CLASS, "Namespace.Outer+Inner", typeRefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(GetStub().forEachModuleRequests.size(), 1U);
    const EvalExecStub::ForEachModuleRequest &moduleRequest = GetStub().forEachModuleRequests.at(0);
    EXPECT_EQ(moduleRequest.callbackCalls, 2U);
    EXPECT_EQ(moduleRequest.callbackResult, E_FAIL);
    EXPECT_TRUE(m_eval.createValueRequests.empty());
}

// A class reference of a local constant whose type reference cannot be read fails the creation before the modules
// are walked.
TEST_F(EvalExecTest, LiteralLocalClassReferencePropagatesTypeRefFailure)
{
    m_metaDataImport.getTypeRefPropsResult = E_FAIL;
    const auto typeRefToken = static_cast<mdTypeRef>(TokenFromRid(1, mdtTypeRef));
    const std::vector<uint8_t> rawValue{0x00};
    SigConstant sigConstant =
        MakeLocalConstant(MakeNamedElementType(ELEMENT_TYPE_CLASS, "Namespace.Outer+Inner", typeRefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(GetStub().forEachModuleRequests.empty());
    EXPECT_TRUE(m_eval.createValueRequests.empty());
}

// A class reference of a local constant fails the creation when the module that declares the type cannot resolve
// the type definition to a class, so the class of the reference remains unset.
TEST_F(EvalExecTest, LiteralLocalClassReferencePropagatesClassTokenFailure)
{
    const WSTRING typeName(W("Namespace.Outer+Inner"));
    mdTypeDef typeDefToken = mdTypeDefNil;
    const mdTypeRef typeRefToken = AddTypeReference(typeName, typeDefToken);
    m_referenceModule.getClassFromTokenResult = E_FAIL;
    const std::vector<uint8_t> rawValue{0x00};
    SigConstant sigConstant =
        MakeLocalConstant(MakeNamedElementType(ELEMENT_TYPE_CLASS, "Namespace.Outer+Inner", typeRefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(GetStub().forEachModuleRequests.size(), 1U);
    const EvalExecStub::ForEachModuleRequest &moduleRequest = GetStub().forEachModuleRequests.at(0);
    EXPECT_EQ(moduleRequest.callbackCalls, 2U);
    EXPECT_EQ(moduleRequest.callbackResult, E_FAIL);
    EXPECT_EQ(m_referenceModule.classFromTokenRequests, std::vector<mdTypeDef>({typeDefToken}));
    EXPECT_TRUE(m_eval.createValueRequests.empty());
}

// A class reference of a local constant that no module declares cannot be resolved, so the creation fails instead
// of reporting a null value.
TEST_F(EvalExecTest, LiteralLocalClassReferenceFailsWithoutType)
{
    const mdTypeRef typeRefToken = m_metaDataImport.AddTypeRef(WSTRING(W("Namespace.Missing")));
    GetStub().modules = {&m_module};
    const std::vector<uint8_t> rawValue{0x00};
    SigConstant sigConstant =
        MakeLocalConstant(MakeNamedElementType(ELEMENT_TYPE_CLASS, "Namespace.Missing", typeRefToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_INVALIDARG);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(GetStub().forEachModuleRequests.size(), 1U);
    EXPECT_EQ(GetStub().forEachModuleRequests.at(0).callbackCalls, 1U);
    EXPECT_TRUE(m_eval.createValueRequests.empty());
}

// A class local constant that the type specification describes is a null object with the display type name of the
// specification, since the null reference does not keep the class.
TEST_F(EvalExecTest, LiteralLocalTypeSpecClassCreatesNullObject)
{
    const std::vector<uint8_t> rawValue{0x00};
    SigConstant sigConstant = MakeLocalConstant(
        MakeNamedElementType(ELEMENT_TYPE_CLASS, "Namespace.Outer+Inner", testTypeSpecToken), rawValue);
    sigConstant.args = {"int"};
    GetStub().convertedDisplayName = "Namespace.Outer.Inner<int>";
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    ASSERT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), S_OK);

    ASSERT_EQ(GetStub().convertMetadataNameRequests.size(), 1U);
    const EvalExecStub::ConvertMetadataNameRequest &convertRequest = GetStub().convertMetadataNameRequests.at(0);
    EXPECT_EQ(convertRequest.metadataName, "Namespace.Outer+Inner");
    EXPECT_TRUE(convertRequest.hasArgs);
    EXPECT_EQ(convertRequest.args, std::vector<std::string>({"int"}));
    EXPECT_EQ(realDisplayTypeName, "Namespace.Outer.Inner<int>");
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pClass, nullptr);
    EXPECT_EQ(pValue, &m_value);
}

// A class local constant with a type token that is neither a type definition, a type reference nor a type
// specification is invalid.
TEST_F(EvalExecTest, LiteralLocalClassRejectsUnknownTypeToken)
{
    const auto unknownToken = static_cast<mdToken>(TokenFromRid(1, mdtMethodDef));
    const std::vector<uint8_t> rawValue{0x00};
    SigConstant sigConstant =
        MakeLocalConstant(MakeNamedElementType(ELEMENT_TYPE_CLASS, "Namespace.Outer+Inner", unknownToken), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_INVALIDARG);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(m_module.classFromTokenRequests.empty());
    EXPECT_TRUE(m_eval.createValueRequests.empty());
}

// An array local constant is a null reference, and its display type name is the display name of the array type that
// the metadata helpers build from the metadata type name and the generic type arguments of the constant.
TEST_F(EvalExecTest, LiteralLocalArrayConstantCreatesNullObject)
{
    GetStub().convertedDisplayName = "int[]";

    for (const CorElementType elemType : {ELEMENT_TYPE_ARRAY, ELEMENT_TYPE_SZARRAY})
    {
        SigConstant sigConstant;
        sigConstant.elementType.elemType = elemType;
        sigConstant.elementType.metadataTypeName = "System.Int32[]";
        sigConstant.args = {"int"};
        const std::vector<uint8_t> rawValue{0x00};
        sigConstant.pRawValue = rawValue.data();
        sigConstant.rawValueLength = static_cast<ULONG>(rawValue.size());
        std::string realDisplayTypeName;
        ICorDebugValue *pValue = nullptr;

        ASSERT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), S_OK);
        EXPECT_EQ(realDisplayTypeName, "int[]");
        EXPECT_EQ(pValue, &m_value);
    }

    ASSERT_EQ(GetStub().convertMetadataNameRequests.size(), 2U);
    for (const EvalExecStub::ConvertMetadataNameRequest &convertRequest : GetStub().convertMetadataNameRequests)
    {
        EXPECT_EQ(convertRequest.metadataName, "System.Int32[]");
        EXPECT_TRUE(convertRequest.hasArgs);
        EXPECT_EQ(convertRequest.args, std::vector<std::string>({"int"}));
    }

    ASSERT_EQ(m_eval.createValueRequests.size(), 2U);
    for (const FakeEval::CreateValueRequest &createRequest : m_eval.createValueRequests)
    {
        EXPECT_EQ(createRequest.elemType, ELEMENT_TYPE_CLASS);
        EXPECT_EQ(createRequest.pClass, nullptr);
    }
}

// A local constant of the object element type is a null reference without a class.
TEST_F(EvalExecTest, LiteralLocalObjectConstantCreatesNullReference)
{
    const std::vector<uint8_t> rawValue{0x00};
    SigConstant sigConstant = MakeLocalConstant(MakeElementType(ELEMENT_TYPE_OBJECT), rawValue);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    ASSERT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), S_OK);

    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pClass, nullptr);
    EXPECT_TRUE(realDisplayTypeName.empty());
    EXPECT_EQ(pValue, &m_value);
}

// A local constant of an element type without a constant representation is invalid, and the previous display type
// name of the caller is cleared.
TEST_F(EvalExecTest, LiteralLocalValueRejectsUnsupportedElementType)
{
    const std::vector<uint8_t> rawValue{0x00};
    SigConstant sigConstant = MakeLocalConstant(MakeElementType(ELEMENT_TYPE_VOID), rawValue);
    std::string realDisplayTypeName = "stale";
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateLiteralLocalValue(&m_thread, sigConstant, &pValue, realDisplayTypeName), E_INVALIDARG);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(realDisplayTypeName.empty());
    EXPECT_TRUE(m_eval.createValueRequests.empty());
}

// -----------------------------------------------------------------------------
// Default values of the static fields
// -----------------------------------------------------------------------------

// The default value of a primitive static field is the zero-initialized value of the element type, which the
// primitive types layer creates without a raw value.
TEST_F(EvalExecTest, StaticFieldDefaultPrimitiveValue)
{
    const std::vector<CorElementType> primitiveTypes{
        ELEMENT_TYPE_BOOLEAN, ELEMENT_TYPE_CHAR, ELEMENT_TYPE_I1, ELEMENT_TYPE_U1, ELEMENT_TYPE_I2, ELEMENT_TYPE_U2,
        ELEMENT_TYPE_I4,      ELEMENT_TYPE_U4,   ELEMENT_TYPE_I8, ELEMENT_TYPE_U8, ELEMENT_TYPE_R4, ELEMENT_TYPE_R8,
    };

    for (const CorElementType elemType : primitiveTypes)
    {
        GetStub().primitiveRequests.clear();
        SigElementType sigElementType = MakeElementType(elemType);
        std::string realDisplayTypeName = "stale";
        ICorDebugValue *pValue = nullptr;

        ASSERT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, sigElementType, &pValue, realDisplayTypeName),
                  S_OK);
        ASSERT_EQ(GetStub().primitiveRequests.size(), 1U);
        const EvalExecStub::PrimitiveRequest &request = GetStub().primitiveRequests.at(0);
        EXPECT_EQ(request.pThread, &m_thread);
        EXPECT_EQ(request.elemType, elemType);
        EXPECT_EQ(request.pValueData, nullptr);
        EXPECT_TRUE(realDisplayTypeName.empty());
        EXPECT_EQ(pValue, &m_value);
    }
}

// A primitive static field whose value the primitive types layer cannot create fails the default value creation.
TEST_F(EvalExecTest, StaticFieldDefaultPrimitiveValuePropagatesCreationFailure)
{
    GetStub().primitiveResult = E_FAIL;
    SigElementType sigElementType = MakeElementType(ELEMENT_TYPE_I4);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, sigElementType, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(GetStub().primitiveRequests.size(), 1U);
}

// The default value of a native-sized integer static field is the zero-initialized pointer-sized integer value, and
// the display type name of the value is the C# name of the native-sized integer.
TEST_F(EvalExecTest, StaticFieldDefaultNativeIntValue)
{
    SigElementType signedType = MakeElementType(ELEMENT_TYPE_I);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    ASSERT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, signedType, &pValue, realDisplayTypeName), S_OK);
    EXPECT_EQ(realDisplayTypeName, "nint");
    ASSERT_EQ(GetStub().primitiveRequests.size(), 1U);
    EXPECT_EQ(GetStub().primitiveRequests.at(0).elemType, sizeof(intptr_t) == 4 ? ELEMENT_TYPE_I4 : ELEMENT_TYPE_I8);
    EXPECT_EQ(GetStub().primitiveRequests.at(0).pValueData, nullptr);

    GetStub().primitiveRequests.clear();
    pValue = nullptr;
    realDisplayTypeName = "stale";
    SigElementType unsignedType = MakeElementType(ELEMENT_TYPE_U);

    ASSERT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, unsignedType, &pValue, realDisplayTypeName), S_OK);
    EXPECT_EQ(realDisplayTypeName, "nuint");
    ASSERT_EQ(GetStub().primitiveRequests.size(), 1U);
    EXPECT_EQ(GetStub().primitiveRequests.at(0).elemType, sizeof(uintptr_t) == 4 ? ELEMENT_TYPE_U4 : ELEMENT_TYPE_U8);
}

// The default value of an object static field is a null reference without a class.
TEST_F(EvalExecTest, StaticFieldDefaultObjectValue)
{
    SigElementType sigElementType = MakeElementType(ELEMENT_TYPE_OBJECT);
    std::string realDisplayTypeName = "stale";
    ICorDebugValue *pValue = nullptr;

    ASSERT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, sigElementType, &pValue, realDisplayTypeName), S_OK);

    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pClass, nullptr);
    EXPECT_TRUE(realDisplayTypeName.empty());
    EXPECT_EQ(pValue, &m_value);
}

// The default value of a string static field is a null reference of the string class.
TEST_F(EvalExecTest, StaticFieldDefaultStringValue)
{
    SigElementType sigElementType = MakeElementType(ELEMENT_TYPE_STRING);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    ASSERT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, sigElementType, &pValue, realDisplayTypeName), S_OK);

    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pClass, &m_stringClass);
    EXPECT_EQ(pValue, &m_value);
}

// A string static field whose string class cannot be resolved fails the default value creation before the value is
// created.
TEST_F(EvalExecTest, StaticFieldDefaultStringValuePropagatesClassLookupFailure)
{
    GetStub().pStringClass = nullptr;
    SigElementType sigElementType = MakeElementType(ELEMENT_TYPE_STRING);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, sigElementType, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(m_eval.createValueRequests.empty());
}

// The default value of an array static field is a null reference of the parameterized array class, and the display
// type name of the value is the metadata type name of the array with the nesting separator replaced.
TEST_F(EvalExecTest, StaticFieldDefaultArrayValue)
{
    SigElementType sigElementType = MakeElementType(ELEMENT_TYPE_SZARRAY);
    sigElementType.metadataTypeName = "Namespace.Outer+Inner[]";
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    ASSERT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, sigElementType, &pValue, realDisplayTypeName), S_OK);

    ASSERT_EQ(m_arrayClass.getParameterizedTypeRequests.size(), 1U);
    const FakeClass::GetParameterizedTypeRequest &typeRequest = m_arrayClass.getParameterizedTypeRequests.at(0);
    EXPECT_EQ(typeRequest.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_TRUE(typeRequest.typeArgs.empty());
    ASSERT_EQ(m_eval.createValueForTypeRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueForTypeRequests.at(0), &m_type);
    EXPECT_EQ(realDisplayTypeName, "Namespace.Outer.Inner[]");
    EXPECT_EQ(pValue, &m_value);
}

// An array static field whose array class does not support the parameterized type interface cannot resolve the array
// type, so the creation fails before the array type is requested.
TEST_F(EvalExecTest, StaticFieldDefaultArrayValueRejectsClass2Interface)
{
    m_arrayClass.supportClass2 = false;
    SigElementType sigElementType = MakeElementType(ELEMENT_TYPE_SZARRAY);
    sigElementType.metadataTypeName = "Namespace.Outer+Inner[]";
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, sigElementType, &pValue, realDisplayTypeName),
              E_NOINTERFACE);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(m_arrayClass.getParameterizedTypeRequests.empty());
    EXPECT_TRUE(m_eval.createValueForTypeRequests.empty());
}

// An array static field whose array type cannot be parameterized fails the creation before the value is created.
TEST_F(EvalExecTest, StaticFieldDefaultArrayValuePropagatesParameterizedTypeFailure)
{
    m_arrayClass.pParameterizedType = nullptr;
    SigElementType sigElementType = MakeElementType(ELEMENT_TYPE_SZARRAY);
    sigElementType.metadataTypeName = "Namespace.Outer+Inner[]";
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, sigElementType, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(m_arrayClass.getParameterizedTypeRequests.size(), 1U);
    EXPECT_TRUE(m_eval.createValueForTypeRequests.empty());
}

// An array static field whose value the eval cannot create fails the creation, and the output of the caller stays
// unset.
TEST_F(EvalExecTest, StaticFieldDefaultArrayValuePropagatesValueCreationFailure)
{
    m_eval.pCreatedValue = nullptr;
    SigElementType sigElementType = MakeElementType(ELEMENT_TYPE_SZARRAY);
    sigElementType.metadataTypeName = "Namespace.Outer+Inner[]";
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, sigElementType, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(m_eval.createValueForTypeRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueForTypeRequests.at(0), &m_type);
}

// An array static field of a generic element type is not supported, so the creation fails before the array type is
// requested.
TEST_F(EvalExecTest, StaticFieldDefaultArrayValueRejectsGenericElementType)
{
    SigElementType genericArray = MakeElementType(ELEMENT_TYPE_SZARRAY);
    genericArray.metadataTypeName = "Namespace.Outer[]";
    genericArray.genericElemType = ELEMENT_TYPE_VAR;
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, genericArray, &pValue, realDisplayTypeName),
              E_NOTIMPL);
    EXPECT_TRUE(GetStub().parseTotalGenericArityRequests.empty());

    GetStub().genericArities["Namespace.Box`1[]"] = 1;
    SigElementType genericArrayByName = MakeElementType(ELEMENT_TYPE_ARRAY);
    genericArrayByName.metadataTypeName = "Namespace.Box`1[]";

    EXPECT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, genericArrayByName, &pValue, realDisplayTypeName),
              E_NOTIMPL);
    ASSERT_EQ(GetStub().parseTotalGenericArityRequests.size(), 1U);
    EXPECT_EQ(GetStub().parseTotalGenericArityRequests.at(0), "Namespace.Box`1[]");
    EXPECT_TRUE(m_arrayClass.getParameterizedTypeRequests.empty());
    EXPECT_TRUE(m_eval.createValueForTypeRequests.empty());
}

// The default value of a value type static field is the zero-initialized object of the type, which the helpers look
// up by the display name of the metadata type name of the field.
TEST_F(EvalExecTest, StaticFieldDefaultValueTypeValue)
{
    SigElementType sigElementType =
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", testTypeDefToken);
    GetStub().splitTypeName = {"Namespace", "Outer.Inner"};
    std::string realDisplayTypeName = "stale";
    ICorDebugValue *pValue = nullptr;

    ASSERT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, sigElementType, &pValue, realDisplayTypeName), S_OK);

    ASSERT_EQ(GetStub().splitTypeNameRequests.size(), 1U);
    EXPECT_EQ(GetStub().splitTypeNameRequests.at(0).displayTypeName, "Namespace.Outer.Inner");
    EXPECT_FALSE(GetStub().splitTypeNameRequests.at(0).receivesRanks);

    ASSERT_EQ(GetStub().findTypeRequests.size(), 1U);
    const EvalExecStub::FindTypeRequest &findRequest = GetStub().findTypeRequests.at(0);
    EXPECT_EQ(findRequest.identifiers, std::vector<std::string>({"Namespace", "Outer.Inner"}));
    EXPECT_EQ(findRequest.nextIdentifier, 0);
    EXPECT_EQ(findRequest.pThread, &m_thread);
    EXPECT_EQ(findRequest.pModule, nullptr);
    EXPECT_TRUE(findRequest.importsEmpty);

    ASSERT_EQ(GetStub().waitEvalRequests.size(), 1U);
    ASSERT_EQ(m_eval.newParameterizedObjectNoConstructorRequests.size(), 1U);
    const FakeEval::NewParameterizedObjectNoConstructorRequest &request =
        m_eval.newParameterizedObjectNoConstructorRequests.at(0);
    EXPECT_EQ(request.pClass, &m_class);
    EXPECT_TRUE(request.typeArgs.empty());
    EXPECT_EQ(m_dereferencedValue.setValueCalls, 0U);
    EXPECT_TRUE(realDisplayTypeName.empty());
    EXPECT_EQ(pValue, &m_value);
}

// A value type static field whose type cannot be resolved to a class fails the default value creation before the
// object is allocated.
TEST_F(EvalExecTest, StaticFieldDefaultValueTypePropagatesClassLookupFailure)
{
    SigElementType sigElementType =
        MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Outer+Inner", testTypeDefToken);
    GetStub().splitTypeName = {"Namespace", "Outer.Inner"};
    m_type.pClass = nullptr;
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, sigElementType, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    ASSERT_EQ(GetStub().findTypeRequests.size(), 1U);
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
}

// A value type static field of a generic type is not supported, so the creation fails before the type is looked up.
TEST_F(EvalExecTest, StaticFieldDefaultGenericValueTypeIsNotSupported)
{
    GetStub().genericArities["Namespace.Box`1"] = 1;
    SigElementType sigElementType = MakeNamedElementType(ELEMENT_TYPE_VALUETYPE, "Namespace.Box`1", testTypeDefToken);
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, sigElementType, &pValue, realDisplayTypeName),
              E_NOTIMPL);
    EXPECT_TRUE(GetStub().findTypeRequests.empty());
    EXPECT_TRUE(m_eval.newParameterizedObjectNoConstructorRequests.empty());
}

// The default value of a class static field is a null reference of the class type that the helpers look up by the
// display name of the metadata type name of the field.
TEST_F(EvalExecTest, StaticFieldDefaultClassValue)
{
    SigElementType sigElementType = MakeNamedElementType(ELEMENT_TYPE_CLASS, "Namespace.Outer+Inner", testTypeDefToken);
    GetStub().splitTypeName = {"Namespace", "Outer.Inner"};
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    ASSERT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, sigElementType, &pValue, realDisplayTypeName), S_OK);

    ASSERT_EQ(GetStub().findTypeRequests.size(), 1U);
    EXPECT_EQ(GetStub().findTypeRequests.at(0).identifiers, std::vector<std::string>({"Namespace", "Outer.Inner"}));
    EXPECT_TRUE(GetStub().waitEvalRequests.empty());
    ASSERT_EQ(m_eval.createValueForTypeRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueForTypeRequests.at(0), &m_type);
    EXPECT_TRUE(realDisplayTypeName.empty());
    EXPECT_EQ(pValue, &m_value);
}

// A class type that cannot be looked up fails the default value creation before the value is created.
TEST_F(EvalExecTest, StaticFieldDefaultClassValuePropagatesTypeLookupFailure)
{
    SigElementType sigElementType = MakeNamedElementType(ELEMENT_TYPE_CLASS, "Namespace.Outer+Inner", testTypeDefToken);
    GetStub().splitTypeName = {"Namespace", "Outer.Inner"};
    GetStub().findTypeResult = E_FAIL;
    std::string realDisplayTypeName;
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, sigElementType, &pValue, realDisplayTypeName), E_FAIL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(m_eval.createValueForTypeRequests.empty());
}

// A static field of an element type without a default value representation is not supported, and the previous
// display type name of the caller is cleared.
TEST_F(EvalExecTest, StaticFieldDefaultValueRejectsUnsupportedElementType)
{
    SigElementType sigElementType = MakeElementType(ELEMENT_TYPE_VOID);
    std::string realDisplayTypeName = "stale";
    ICorDebugValue *pValue = nullptr;

    EXPECT_EQ(EvalExec::CreateStaticFieldDefaultValue(&m_thread, sigElementType, &pValue, realDisplayTypeName),
              E_NOTIMPL);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_TRUE(realDisplayTypeName.empty());
    EXPECT_TRUE(GetStub().primitiveRequests.empty());
    EXPECT_TRUE(m_eval.createValueRequests.empty());
}

} // unnamed namespace
