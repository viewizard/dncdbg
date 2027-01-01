// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Method invocation and object creation handler
// (src/debugger/evaluation/stackmachine/handler_invocation.cpp): the method invocation (`a.Calc(1)`) and the object
// creation (`new Point(1, 2)`) of the expression evaluation.
//
// The stack machine evaluates an expression by keeping the operands on the evaluation stack and letting the handler of
// every syntax kind consume them. The invocation handler takes the argument values and the entry that the call is
// bound to from the stack, pops the method name off the identifiers of that entry, resolves the remaining identifiers
// into a value (an instance lookup) or into a type (a static lookup), walks the methods of the resolved type for the
// method whose name, generic arity and arguments match the call, walks the extension methods if the type declares no
// matching method, and calls the found method. A value of a built-in value type is boxed first, since the methods of
// such a value can be walked only on its boxed copy, and an array value is walked through a proper System.Array type.
// The object creation handler resolves the type entry, walks its constructors and calls the constructor whose
// arguments match the arguments of the creation.
//
// The layers that the handler calls are replaced by the doubles of handler_invocation_test_stub.cpp (see
// handler_invocation_test_util.h), and the types, the functions and the threads of the debuggee are served by the
// doubles of unit-tests/metadata/helpers_test_util.h. The string helpers of the metadata helpers are the real ones.
// The tests check which layers the handler called, with which arguments and in which order, what the entry holds
// after the call, and which references to the values of the debuggee the handler released.
//
// The tests cover the instance and the static method call, the static method of the receiver type that an instance
// lookup skips, the call target that the stack entry already resolved, the forced `this` value of the evaluation, the
// resolution of empty identifiers through the enclosing type and through the imported types, the generic method call
// with its generic arguments, the extension method call with and without generic arguments, the type that the walk
// reports for the matched method, the array, the string and the boxed value lookups, the result that carries no
// value, a prevented invocation, and the failures of every layer that the handler calls. The object creation tests
// cover the constructor call with and without arguments and type arguments, the missing constructor of a class and of
// a struct, the rejection of a type that is not a class or a struct, and the failures of the layers that the handler
// calls.

#include "debugger/evaluation/stackmachine/handler_invocation.h"
#include "unit-tests/debugger/evaluation/stackmachine/handler_invocation_test_util.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include <array>
#include <cstdint>
#include <gtest/gtest.h>
#include <list>
#include <string>
#include <utility>
#include <vector>

namespace
{

namespace Parser = DNCDbg::Parser;

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::SigElementType;
using DNCDbg::EvalStackMachine::EvalData;
using DNCDbg::EvalStackMachine::EvalStackEntry;
using DNCDbg::PDB::Imports;
using DNCDbg::PDB::ImportsKind;
using DNCDbg::SystemTypes::SystemType;

using InvocationTestUtil::FakeValue;
using InvocationTestUtil::GetStub;
using InvocationTestUtil::InvocationStub;

using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeFunction;
using MetadataTestUtil::FakeThread;
using MetadataTestUtil::FakeType;

// The bytes of an int value of the debuggee that the boxing tests read through the generic value interface. The
// bytes model the value 0x12345678 in the little-endian byte order of the debuggee.
constexpr std::array intValueBytes{uint8_t{0x78}, uint8_t{0x56}, uint8_t{0x34}, uint8_t{0x12}};

// The fixture of the method invocation and object creation handler tests. The fixture wires the values of the
// debuggee and the evaluation data into the handler, keeps the output of the evaluation, and prepares the evaluation
// stack the way the stack machine keeps the operands of an expression.
class InvocationHandlerTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = InvocationStub{};
        m_ed.pThread = &m_thread;
        m_ed.frameLevel = FrameLevel(1);
        m_ed.specifier = FormatSpecifier::HexadecimalInteger;
    }

    void TearDown() override
    {
        GetStub() = InvocationStub{};
    }

    // Pushes the entry that a call is bound to. The identifiers are the ones that the stack machine collects for the
    // call target, with the method name last (for example `a.Calc` for `a.Calc()`), so the target entry stays on the
    // stack while the arguments are pushed on top of it.
    static EvalStackEntry &PushTarget(std::list<EvalStackEntry> &evalStack, const std::vector<std::string> &identifiers)
    {
        EvalStackEntry &entry = evalStack.emplace_front();
        entry.identifiers = identifiers;
        return entry;
    }

    // Pushes an argument entry the way the identifier name handler does. The stack machine pushes the operands of an
    // expression in the source order, so the front stack entry holds the last argument.
    static EvalStackEntry &PushArgument(std::list<EvalStackEntry> &evalStack, const std::string &identifier)
    {
        EvalStackEntry &entry = evalStack.emplace_front();
        entry.identifiers.emplace_back(identifier);
        entry.editable = true;
        return entry;
    }

    // Calls InvocationExpression() for the method invocation of the expression.
    [[nodiscard]] HRESULT Invoke(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return DNCDbg::EvalStackMachine::InvocationExpression(opcode, evalStack, m_output, m_ed);
    }

    // Calls ObjectCreationExpression() for the object creation of the expression.
    [[nodiscard]] HRESULT Create(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return DNCDbg::EvalStackMachine::ObjectCreationExpression(opcode, evalStack, m_output, m_ed);
    }

    // Configures the value that the stack entry with the given identifier reports.
    void SetEntryValue(const std::string &identifier, ICorDebugValue *pValue)
    {
        GetStub().frontValues[identifier] = InvocationStub::FrontValue{pValue, S_OK};
    }

    // Configures the argument of a call: the stack entry reports the value, the value is dereferenced and unboxed to
    // the real value, and the argument data of the real value is the given element type and the given managed type
    // name. The arguments of the built-in element types have no managed type name.
    void SetArgument(const std::string &identifier, FakeValue &value, FakeValue &realValue, CorElementType elemType,
                     const std::string &metadataTypeName = std::string())
    {
        InvocationStub &stub = GetStub();
        SetEntryValue(identifier, value.AsValue());
        stub.dereferences[value.AsValue()] = InvocationStub::Dereference{realValue.AsValue(), S_OK};
        stub.argData[realValue.AsValue()] = InvocationStub::ArgData{metadataTypeName, elemType, S_OK};
    }

    // Builds the signature argument of a method parameter that is the generic parameter of the method with the given
    // ordinal, the same way as the signature parser reports it.
    static SigElementType MakeGenericMethodArg(ULONG varNum)
    {
        SigElementType arg(ELEMENT_TYPE_MVAR, std::string());
        arg.genericElemType = ELEMENT_TYPE_MVAR;
        arg.varNum = varNum;
        return arg;
    }

    // Builds a method that a walk offers to the handler: the static flag, the metadata name, the arguments of the
    // signature, the number of the generic parameters of the method and the function that the walk reports for it.
    static InvocationStub::Method MakeMethod(bool isStatic, const std::string &methodName,
                                             std::vector<SigElementType> methodArgs, uint32_t genericParamCount,
                                             ICorDebugFunction *pFunction)
    {
        InvocationStub::Method method;
        method.isStatic = isStatic;
        method.methodName = methodName;
        method.methodArgs = std::move(methodArgs);
        method.genericParamCount = genericParamCount;
        method.pFunction = pFunction;
        return method;
    }

  public:

    // The thread and the evaluation data of the handler calls, and the output of the evaluation.
    FakeThread m_thread;
    EvalData m_ed;
    std::string m_output;

    // The value of the receiver of an instance call and its exact type.
    FakeValue m_receiverValue;
    FakeType m_receiverType;

    // The values of the argument stack entries and the real (dereferenced and unboxed) values of the arguments.
    FakeValue m_argValue1;
    FakeValue m_argValue2;
    FakeValue m_argRealValue1;
    FakeValue m_argRealValue2;

    // The values that the handler reports: the result of the method call, the created value and the boxed copy of a
    // value of a built-in value type.
    FakeValue m_callResult;
    FakeValue m_createdValue;
    FakeValue m_boxedValue;

    // The types that the resolver and the walks report: the type that the identifiers resolve to, the type that the
    // walk reports for the matched method, the exact type of the boxed value, the generic type arguments of the call
    // and the System.Array type of an array value.
    FakeType m_targetType;
    FakeType m_walkResultType;
    FakeType m_boxedType;
    FakeType m_genericType1;
    FakeType m_genericType2;
    FakeType m_arrayType;

    // The classes that the system types layer reports: the class of System.Array, the class of System.Void and the
    // class of a built-in value type.
    FakeClass m_arrayClass;
    FakeClass m_voidClass;
    FakeClass m_builtinValueTypeClass;

    // The functions that the walks offer: the matched method, a method that the handler skips and the matched
    // constructor.
    FakeFunction m_methodFunction;
    FakeFunction m_otherFunction;
    FakeFunction m_constructorFunction;
};

// -----------------------------------------------------------------------------
// Method invocation of an instance
// -----------------------------------------------------------------------------

// An instance method call walks the methods of the exact type of the resolved value and calls the method whose name,
// generic arity and arguments match the call. The value is passed as `this` followed by the arguments in the argument
// order, and the result of the call replaces the whole state of the entry that the call is bound to.
TEST_F(InvocationHandlerTest, InstanceMethodIsCalled)
{
    // a.Calc(i)
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &targetEntry = PushTarget(evalStack, {"a", "Calc"});
    PushArgument(evalStack, "i");
    m_output = "sentinel";

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    SetArgument("i", m_argValue1, m_argRealValue1, ELEMENT_TYPE_I4);
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    stub.methods = {MakeMethod(false, "Calc", {SigElementType(ELEMENT_TYPE_I4, "")}, 0U, &m_methodFunction)};
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 1U), evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    // The result replaces the state of the target entry, and the argument entry is popped from the stack.
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(&evalStack.front(), &targetEntry);
    EXPECT_EQ(targetEntry.trValue.GetPtr(), m_callResult.AsValue());
    EXPECT_TRUE(targetEntry.identifiers.empty());
    EXPECT_TRUE(targetEntry.realDisplayTypeName.empty());
    EXPECT_FALSE(targetEntry.preventBinding);
    EXPECT_FALSE(targetEntry.literal);
    EXPECT_FALSE(targetEntry.editable);
    EXPECT_EQ(targetEntry.setterData, nullptr);

    // The argument value is requested before the target entry is looked up, and the call arguments are not editable
    // values, so no setter data is requested for them.
    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "i");
    EXPECT_EQ(stub.frontValueRequests.at(0).stackSize, 2U);
    EXPECT_FALSE(stub.frontValueRequests.at(0).receivesSetterData);
    EXPECT_EQ(stub.dereferenceRequests, std::vector<ICorDebugValue *>({m_argValue1.AsValue()}));
    EXPECT_EQ(stub.argDataRequests, std::vector<ICorDebugValue *>({m_argRealValue1.AsValue()}));

    // The identifiers of the target entry are resolved without the method name, which the handler consumed.
    ASSERT_EQ(stub.resolveRequests.size(), 1U);
    EXPECT_EQ(stub.resolveRequests.at(0).identifiers, std::vector<std::string>({"a"}));
    EXPECT_EQ(stub.resolveRequests.at(0).pForcedThisValue, nullptr);
    EXPECT_EQ(stub.resolveRequests.at(0).specifier, m_ed.specifier);
    EXPECT_TRUE(stub.resolveRequests.at(0).receivesValue);
    EXPECT_TRUE(stub.resolveRequests.at(0).receivesType);

    // The element type of the value is read once, the system types layer is asked for the class of a non-string
    // element type and rejects it, and the exact type of the value is walked.
    EXPECT_EQ(m_receiverValue.getTypeCalls, 1U);
    EXPECT_EQ(stub.elementClassRequests, std::vector<CorElementType>({ELEMENT_TYPE_CLASS}));
    EXPECT_EQ(m_receiverValue.getExactTypeCalls, 1U);
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).pInputType, static_cast<ICorDebugType *>(&m_receiverType));
    EXPECT_TRUE(stub.walkMethodsRequests.at(0).walkBaseType);
    EXPECT_TRUE(stub.walkMethodsRequests.at(0).receivesResultType);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);

    // The matched method is called with the value as `this` and the argument in the argument order, with the format
    // specifier of the evaluation and without method generic types.
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const InvocationStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pThread, static_cast<ICorDebugThread *>(&m_thread));
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
    EXPECT_EQ(call.pArgType, static_cast<ICorDebugType *>(&m_receiverType));
    EXPECT_FALSE(call.hasMethodGenericTypes);
    EXPECT_EQ(call.argsValueCount, 2U);
    EXPECT_EQ(call.argValues, std::vector<ICorDebugValue *>({m_receiverValue.AsValue(), m_argValue1.AsValue()}));
    EXPECT_EQ(call.specifier, m_ed.specifier);

    // The layers that the handler does not need are not called: the walk does not reach the extension methods, the
    // imports and the aliases are not collected, and no generic method parameter is resolved.
    EXPECT_TRUE(stub.walkExtensionMethodsRequests.empty());
    EXPECT_TRUE(stub.importsRequests.empty());
    EXPECT_TRUE(stub.sigElementTypeRequests.empty());
    EXPECT_TRUE(stub.enclosingTypeRequests.empty());
    EXPECT_TRUE(stub.callConstructorRequests.empty());

    // The result of the call is held by the entry, and the values and the function are released once the evaluation
    // is done with them.
    EXPECT_EQ(m_callResult.m_refCount, 2U);
    EXPECT_EQ(m_methodFunction.m_refCount, 1U);
    EXPECT_EQ(m_receiverValue.m_refCount, 1U);
    EXPECT_EQ(m_argValue1.m_refCount, 1U);
    evalStack.clear();
    EXPECT_EQ(m_callResult.m_refCount, 1U);
}

// The type that the walk reports as the type of the matched method is the type of the call, not the walked type: the
// methods of a base type are walked with the base type reported, and the call needs the type that declares the method.
TEST_F(InvocationHandlerTest, MethodFoundInABaseTypeIsCalledOnTheReportedType)
{
    // a.ToString(), where ToString() is declared by a base type of `a`
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"a", "ToString"});

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    stub.methods = {MakeMethod(false, "ToString", {}, 0U, &m_methodFunction)};
    stub.pWalkResultType = &m_walkResultType;
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), S_OK);

    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).pInputType, static_cast<ICorDebugType *>(&m_receiverType));
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pArgType, static_cast<ICorDebugType *>(&m_walkResultType));
}

// A method call whose identifiers resolve into a type is a static lookup: the type is taken from the resolution
// instead of the value, only the static methods are offered to the match, and the call passes the arguments without
// an object.
TEST_F(InvocationHandlerTest, StaticMethodOnResolvedTypeIsCalled)
{
    // Ns.Math.Max(i, j)
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"Ns", "Math", "Max"});
    PushArgument(evalStack, "i");
    PushArgument(evalStack, "j");

    InvocationStub &stub = GetStub();
    SetArgument("i", m_argValue1, m_argRealValue1, ELEMENT_TYPE_I4);
    SetArgument("j", m_argValue2, m_argRealValue2, ELEMENT_TYPE_I4);
    stub.resolutions["Ns.Math"] = InvocationStub::Resolution{nullptr, &m_targetType, S_OK};
    m_targetType.elemType = ELEMENT_TYPE_CLASS;
    // The instance method with the same signature, which a static lookup skips.
    stub.methods.emplace_back(MakeMethod(false, "Max",
                                         {SigElementType(ELEMENT_TYPE_I4, ""), SigElementType(ELEMENT_TYPE_I4, "")}, 0U,
                                         &m_otherFunction));
    // The static method with the arguments of the call.
    stub.methods.emplace_back(MakeMethod(true, "Max",
                                         {SigElementType(ELEMENT_TYPE_I4, ""), SigElementType(ELEMENT_TYPE_I4, "")}, 0U,
                                         &m_methodFunction));
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 2U), evalStack), S_OK);

    // The front stack entry holds the last argument, so the argument entries are popped and resolved back to front,
    // while the call itself receives the arguments in the argument order.
    ASSERT_EQ(stub.frontValueRequests.size(), 2U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "j");
    EXPECT_EQ(stub.frontValueRequests.at(0).stackSize, 3U);
    EXPECT_EQ(stub.frontValueRequests.at(1).identifier, "i");
    EXPECT_EQ(stub.frontValueRequests.at(1).stackSize, 2U);

    ASSERT_EQ(stub.resolveRequests.size(), 1U);
    EXPECT_EQ(stub.resolveRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Math"}));

    // The resolved type is walked directly: no value of the debuggee is read and the system types layer is not
    // touched.
    EXPECT_TRUE(stub.elementClassRequests.empty());
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).pInputType, static_cast<ICorDebugType *>(&m_targetType));
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 2U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);
    EXPECT_EQ(m_otherFunction.m_refCount, 1U);

    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const InvocationStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
    EXPECT_EQ(call.argsValueCount, 2U);
    EXPECT_EQ(call.argValues, std::vector<ICorDebugValue *>({m_argValue1.AsValue(), m_argValue2.AsValue()}));

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), m_callResult.AsValue());
    EXPECT_TRUE(evalStack.front().identifiers.empty());
}

// A static method of the type of the receiver is skipped by an instance lookup: the identifiers of the call name an
// object, so only the instance methods are offered to the match, and the instance method with the same name and the
// same arguments is called.
TEST_F(InvocationHandlerTest, StaticMethodOfTheReceiverTypeIsSkipped)
{
    // a.Calc(i), where Calc is static on the type of `a`
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"a", "Calc"});
    PushArgument(evalStack, "i");

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    SetArgument("i", m_argValue1, m_argRealValue1, ELEMENT_TYPE_I4);
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    // The static method with the arguments of the call, which an instance lookup skips.
    stub.methods.emplace_back(MakeMethod(true, "Calc", {SigElementType(ELEMENT_TYPE_I4, "")}, 0U, &m_otherFunction));
    // The instance method with the arguments of the call.
    stub.methods.emplace_back(MakeMethod(false, "Calc", {SigElementType(ELEMENT_TYPE_I4, "")}, 0U, &m_methodFunction));
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 1U), evalStack), S_OK);

    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 2U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);
    EXPECT_EQ(m_otherFunction.m_refCount, 1U);

    // The call passes the value as `this` followed by the argument.
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const InvocationStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
    EXPECT_EQ(call.pArgType, static_cast<ICorDebugType *>(&m_receiverType));
    EXPECT_EQ(call.argsValueCount, 2U);
    EXPECT_EQ(call.argValues, std::vector<ICorDebugValue *>({m_receiverValue.AsValue(), m_argValue1.AsValue()}));
}

// A call without identifiers of its own is bound to the type that encloses the code of the current frame: an instance
// method of that type is called on `this`, which the handler resolves from the enclosing type.
TEST_F(InvocationHandlerTest, EmptyIdentifiersUseTheEnclosingInstance)
{
    // Calc() inside an instance method of Ns.MyClass
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"Calc"});

    InvocationStub &stub = GetStub();
    stub.enclosingDisplayTypeName = "Ns.MyClass";
    stub.enclosingHaveThis = true;
    stub.resolutions["this"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    stub.methods = {MakeMethod(false, "Calc", {}, 0U, &m_methodFunction)};
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), S_OK);

    // The type of the enclosing code is requested once, and the instance is resolved as `this`.
    ASSERT_EQ(stub.enclosingTypeRequests.size(), 1U);
    EXPECT_EQ(stub.enclosingTypeRequests.at(0).pThread, static_cast<ICorDebugThread *>(&m_thread));
    EXPECT_EQ(stub.enclosingTypeRequests.at(0).frameLevel, m_ed.frameLevel);
    ASSERT_EQ(stub.resolveRequests.size(), 1U);
    EXPECT_EQ(stub.resolveRequests.at(0).identifiers, std::vector<std::string>({"this"}));

    // The call has no arguments, so the instance is the only argument value.
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const InvocationStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
    EXPECT_EQ(call.argsValueCount, 1U);
    EXPECT_EQ(call.argValues, std::vector<ICorDebugValue *>({m_receiverValue.AsValue()}));
    EXPECT_TRUE(stub.importsRequests.empty());
}

// A call without identifiers of its own inside code that has no instance is bound to the type of the enclosing code,
// which is resolved from the display type name and looked up as a static method.
TEST_F(InvocationHandlerTest, EmptyIdentifiersUseTheEnclosingType)
{
    // Calc() inside a static method of Ns.MyClass
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"Calc"});

    InvocationStub &stub = GetStub();
    stub.enclosingDisplayTypeName = "Ns.MyClass";
    stub.enclosingHaveThis = false;
    stub.resolutions["Ns.MyClass"] = InvocationStub::Resolution{nullptr, &m_targetType, S_OK};
    m_targetType.elemType = ELEMENT_TYPE_CLASS;
    stub.methods = {MakeMethod(true, "Calc", {}, 0U, &m_methodFunction)};
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), S_OK);

    // The display type name of the enclosing code is split into the identifiers that the resolver is asked for.
    ASSERT_EQ(stub.resolveRequests.size(), 1U);
    EXPECT_EQ(stub.resolveRequests.at(0).identifiers, std::vector<std::string>({"Ns", "MyClass"}));

    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).pInputType, static_cast<ICorDebugType *>(&m_targetType));

    // The static method has no object, so the call has no argument values at all.
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const InvocationStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
    EXPECT_EQ(call.argsValueCount, 0U);
    EXPECT_TRUE(call.argValues.empty());
    EXPECT_TRUE(stub.importsRequests.empty());
}

// A call without identifiers of its own and without an instance is bound to the types imported by the current file
// when the type of the enclosing code does not resolve.
TEST_F(InvocationHandlerTest, EmptyIdentifiersUseTheImportedType)
{
    // Calc() inside a static method of Ns.MyClass, which does not resolve
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"Calc"});

    InvocationStub &stub = GetStub();
    stub.enclosingDisplayTypeName = "Ns.MyClass";
    stub.enclosingHaveThis = false;
    // The first imported type has no display name, which the handler skips.
    Imports unknownImport;
    Imports helperImport;
    helperImport.displayName = "Ns.Helper";
    stub.imports[ImportsKind::ImportType] = {unknownImport, helperImport};
    stub.resolutions["Ns.Helper"] = InvocationStub::Resolution{nullptr, &m_targetType, S_OK};
    m_targetType.elemType = ELEMENT_TYPE_CLASS;
    stub.methods = {MakeMethod(true, "Calc", {}, 0U, &m_methodFunction)};
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), S_OK);

    // The identifiers of the enclosing type are resolved first. When that lookup fails, the identifiers of every
    // imported type are tried together with them, and the identifiers of the imported type alone are tried only after
    // both lookups fail.
    ASSERT_EQ(stub.resolveRequests.size(), 3U);
    EXPECT_EQ(stub.resolveRequests.at(0).identifiers, std::vector<std::string>({"Ns", "MyClass"}));
    EXPECT_EQ(stub.resolveRequests.at(1).identifiers, std::vector<std::string>({"Ns", "Helper", "Ns", "MyClass"}));
    EXPECT_EQ(stub.resolveRequests.at(2).identifiers, std::vector<std::string>({"Ns", "Helper"}));

    // The imports are collected once, for the frame of the evaluation.
    ASSERT_EQ(stub.importsRequests.size(), 1U);
    EXPECT_EQ(stub.importsRequests.at(0), m_ed.frameLevel);

    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
}

// A call without identifiers of its own fails when the type of the enclosing code cannot be determined: the invocation
// reports the failure of the lookup of the enclosing type and resolves no identifier.
TEST_F(InvocationHandlerTest, EmptyIdentifiersFailWhenTheEnclosingTypeFails)
{
    // Calc() inside a method whose enclosing type cannot be read
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"Calc"});

    InvocationStub &stub = GetStub();
    stub.getFQDisplayTypeNameResult = E_FAIL;

    EXPECT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), E_FAIL);

    ASSERT_EQ(stub.enclosingTypeRequests.size(), 1U);
    EXPECT_TRUE(stub.resolveRequests.empty());
    EXPECT_TRUE(stub.importsRequests.empty());
    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());

    // The method name was consumed by the invocation, so the entry is left without identifiers and without a value.
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_TRUE(evalStack.front().identifiers.empty());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// A call without identifiers of its own inside code that has an instance fails when the instance cannot be resolved:
// the call belongs to the instance, so the imported types are tried together with the instance only, and the
// identifiers of the imported type alone are never tried as a static call target.
TEST_F(InvocationHandlerTest, EmptyIdentifiersFailWhenTheInstanceDoesNotResolve)
{
    // Calc() inside an instance method of Ns.MyClass, where `this` does not resolve
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"Calc"});

    InvocationStub &stub = GetStub();
    stub.enclosingDisplayTypeName = "Ns.MyClass";
    stub.enclosingHaveThis = true;
    // The first imported type has no display name, which the handler skips.
    Imports unknownImport;
    Imports helperImport;
    helperImport.displayName = "Ns.Helper";
    stub.imports[ImportsKind::ImportType] = {unknownImport, helperImport};

    EXPECT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), E_INVALIDARG);

    ASSERT_EQ(stub.enclosingTypeRequests.size(), 1U);
    // The lookup of the instance is retried with the identifiers of every imported type in front of `this`.
    ASSERT_EQ(stub.resolveRequests.size(), 2U);
    EXPECT_EQ(stub.resolveRequests.at(0).identifiers, std::vector<std::string>({"this"}));
    EXPECT_EQ(stub.resolveRequests.at(1).identifiers, std::vector<std::string>({"Ns", "Helper", "this"}));
    EXPECT_EQ(stub.importsRequests.size(), 1U);
    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_TRUE(evalStack.front().identifiers.empty());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// The identifiers of the call target are tried together with the identifiers of every imported type when the
// identifiers do not resolve as they are, since the receiver of the call may name a static member of an imported type.
// An imported type whose display name could not be resolved is skipped by the fallback.
TEST_F(InvocationHandlerTest, UnresolvedReceiverFallsBackToTheImportedType)
{
    // Helper.Calc(i), where `Helper` is a type imported by the current file
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"Helper", "Calc"});
    PushArgument(evalStack, "i");

    InvocationStub &stub = GetStub();
    SetArgument("i", m_argValue1, m_argRealValue1, ELEMENT_TYPE_I4);
    // The first imported type has no display name, which the handler skips.
    Imports unknownImport;
    Imports helperImport;
    helperImport.displayName = "Ns.Helper";
    stub.imports[ImportsKind::ImportType] = {unknownImport, helperImport};
    // The identifiers of the imported type come first, followed by the identifiers that the handler resolves.
    stub.resolutions["Ns.Helper.Helper"] = InvocationStub::Resolution{nullptr, &m_targetType, S_OK};
    m_targetType.elemType = ELEMENT_TYPE_CLASS;
    stub.methods = {MakeMethod(true, "Calc", {SigElementType(ELEMENT_TYPE_I4, "")}, 0U, &m_methodFunction)};
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 1U), evalStack), S_OK);

    ASSERT_EQ(stub.resolveRequests.size(), 2U);
    EXPECT_EQ(stub.resolveRequests.at(0).identifiers, std::vector<std::string>({"Helper"}));
    EXPECT_EQ(stub.resolveRequests.at(1).identifiers, std::vector<std::string>({"Ns", "Helper", "Helper"}));
    ASSERT_EQ(stub.importsRequests.size(), 1U);

    // The call is a static method call of the type that the imported identifiers resolve to.
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const InvocationStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
    EXPECT_EQ(call.argsValueCount, 1U);
    EXPECT_EQ(call.argValues, std::vector<ICorDebugValue *>({m_argValue1.AsValue()}));
}

// A method call that the type of the value does not declare is looked up among the extension methods. The extension
// method provides `this` as its first signature argument, so the arguments of the call are matched against the
// arguments that follow it, and the call itself passes the value as `this` followed by the arguments.
TEST_F(InvocationHandlerTest, ExtensionMethodIsCalled)
{
    // a.Ext(i)
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"a", "Ext"});
    PushArgument(evalStack, "i");

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    SetArgument("i", m_argValue1, m_argRealValue1, ELEMENT_TYPE_I4);
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    stub.methods = {MakeMethod(false, "Calc", {SigElementType(ELEMENT_TYPE_I4, "")}, 0U, &m_otherFunction)};
    stub.extensionMethods = {MakeMethod(
        false, "Ext", {SigElementType(ELEMENT_TYPE_CLASS, "Ns.MyClass"), SigElementType(ELEMENT_TYPE_I4, "")}, 0U,
        &m_methodFunction)};
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 1U), evalStack), S_OK);

    // The methods of the type are walked first, and the extension methods are walked on the same type only after the
    // type declares no matching method.
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkExtensionMethodsRequests.size(), 1U);
    const InvocationStub::WalkExtensionMethodsRequest &extensionWalk = stub.walkExtensionMethodsRequests.at(0);
    EXPECT_EQ(extensionWalk.pInputType, static_cast<ICorDebugType *>(&m_receiverType));
    EXPECT_EQ(extensionWalk.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(extensionWalk.callbackCalls, 1U);
    EXPECT_EQ(extensionWalk.getFunctionCalls, 1U);

    // The extension method is invoked as an instance method. The walked type is dropped, since the type of its `this`
    // parameter has no generic parameters that would have to reach the call.
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const InvocationStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
    EXPECT_EQ(call.pArgType, nullptr);
    EXPECT_EQ(call.argsValueCount, 2U);
    EXPECT_EQ(call.argValues, std::vector<ICorDebugValue *>({m_receiverValue.AsValue(), m_argValue1.AsValue()}));
    EXPECT_EQ(m_otherFunction.m_refCount, 1U);

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), m_callResult.AsValue());
}

// The generic parameters of the type of the `this` parameter of an extension method are filled with the generic
// parameters of the receiver, so the walked type is kept for the call, and the generic arity of the method is not
// compared with the generic arguments of the call.
TEST_F(InvocationHandlerTest, ExtensionMethodWithGenericThisTypeKeepsTheWalkedType)
{
    // a.Cast(i), where the extension method is declared for System.Collections.Generic.IEnumerable`1
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"a", "Cast"});
    PushArgument(evalStack, "i");

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    SetArgument("i", m_argValue1, m_argRealValue1, ELEMENT_TYPE_I4);
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    stub.extensionMethods = {MakeMethod(false, "Cast",
                                        {SigElementType(ELEMENT_TYPE_CLASS, "System.Collections.Generic.IEnumerable`1"),
                                         SigElementType(ELEMENT_TYPE_I4, "")},
                                        1U, &m_methodFunction)};
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 1U), evalStack), S_OK);

    // The type of the receiver reaches the call, since it carries the generic parameters of the `this` parameter.
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const InvocationStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
    EXPECT_EQ(call.pArgType, static_cast<ICorDebugType *>(&m_receiverType));
    EXPECT_EQ(call.argValues, std::vector<ICorDebugValue *>({m_receiverValue.AsValue(), m_argValue1.AsValue()}));
}

// An extension method whose generic arity does not match the generic arguments of the call is skipped when the type of
// its `this` parameter has no generic parameters: the walk goes on, and the method with the generic arity of the call
// is called.
TEST_F(InvocationHandlerTest, ExtensionMethodWithOtherGenericArityIsSkipped)
{
    // a.Ext(), where the extension method with a generic parameter is skipped
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"a", "Ext"});

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    // The extension method with a generic parameter, which the call without generic arguments skips.
    stub.extensionMethods.emplace_back(
        MakeMethod(false, "Ext", {SigElementType(ELEMENT_TYPE_CLASS, "Ns.MyClass")}, 1U, &m_otherFunction));
    // The extension method without generic parameters, which the call matches.
    stub.extensionMethods.emplace_back(
        MakeMethod(false, "Ext", {SigElementType(ELEMENT_TYPE_CLASS, "Ns.MyClass")}, 0U, &m_methodFunction));
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), S_OK);

    ASSERT_EQ(stub.walkExtensionMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkExtensionMethodsRequests.at(0).callbackCalls, 2U);
    EXPECT_EQ(stub.walkExtensionMethodsRequests.at(0).getFunctionCalls, 1U);
    EXPECT_EQ(m_otherFunction.m_refCount, 1U);

    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
}

// The generic parameter of an extension method signature is replaced with the generic argument of the call before the
// arguments are compared, and the generic argument reaches the call in the source order.
TEST_F(InvocationHandlerTest, ExtensionGenericMethodIsCalledWithItsGenericArguments)
{
    // a.Ext<int>(i)
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &targetEntry = PushTarget(evalStack, {"a", "Ext<int>"});
    m_genericType1.AddRef();
    targetEntry.trGenericTypeCache.emplace_back(&m_genericType1);
    PushArgument(evalStack, "i");

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    SetArgument("i", m_argValue1, m_argRealValue1, ELEMENT_TYPE_I4);
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    stub.sigElementTypes["int"] = SigElementType(ELEMENT_TYPE_I4, "");
    stub.extensionMethods = {MakeMethod(
        false, "Ext",
        {SigElementType(ELEMENT_TYPE_CLASS, "System.Collections.Generic.IEnumerable`1"), MakeGenericMethodArg(0)}, 1U,
        &m_methodFunction)};
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 1U), evalStack), S_OK);

    // The display type name of the generic argument of the call is resolved once, when the arguments of the extension
    // method are matched.
    EXPECT_EQ(stub.sigElementTypeRequests, std::vector<std::string>({"int"}));
    ASSERT_EQ(stub.walkExtensionMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkExtensionMethodsRequests.at(0).callbackCalls, 1U);
    EXPECT_EQ(stub.walkExtensionMethodsRequests.at(0).getFunctionCalls, 1U);

    // The generic argument of the call reaches the call, and the walked type is kept for the call, since the type of
    // the `this` parameter carries a generic parameter.
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const InvocationStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
    EXPECT_EQ(call.pArgType, static_cast<ICorDebugType *>(&m_receiverType));
    EXPECT_TRUE(call.hasMethodGenericTypes);
    EXPECT_EQ(call.methodGenericTypes, std::vector<ICorDebugType *>({&m_genericType1}));
    EXPECT_EQ(call.argValues, std::vector<ICorDebugValue *>({m_receiverValue.AsValue(), m_argValue1.AsValue()}));
    EXPECT_EQ(m_genericType1.m_refCount, 1U);
}

// The generic arguments of the call are converted from the display type names into the generic parameters of the
// method signature, so the arguments of the generic parameters are matched against the arguments of the call. The
// method generic types reach the call in the source order, and the display type names of the generic parameters are
// resolved once, when the first candidate with a matching arity is examined.
TEST_F(InvocationHandlerTest, GenericMethodIsCalledWithItsGenericArguments)
{
    // a.Calc<int, string>(i, s)
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &targetEntry = PushTarget(evalStack, {"a", "Calc<int,string>"});
    // The generic type cache is collected back to front, since the front stack entry holds the last generic argument.
    m_genericType2.AddRef();
    targetEntry.trGenericTypeCache.emplace_back(&m_genericType2);
    m_genericType1.AddRef();
    targetEntry.trGenericTypeCache.emplace_back(&m_genericType1);
    PushArgument(evalStack, "i");
    PushArgument(evalStack, "s");

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    SetArgument("i", m_argValue1, m_argRealValue1, ELEMENT_TYPE_I4);
    SetArgument("s", m_argValue2, m_argRealValue2, ELEMENT_TYPE_STRING);
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    stub.sigElementTypes["int"] = SigElementType(ELEMENT_TYPE_I4, "");
    stub.sigElementTypes["string"] = SigElementType(ELEMENT_TYPE_STRING, "");
    stub.methods = {
        MakeMethod(false, "Calc", {MakeGenericMethodArg(0), MakeGenericMethodArg(1)}, 2U, &m_methodFunction)};
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 2U), evalStack), S_OK);

    // The display type names of the generic arguments of the method are resolved once each, in the source order, and
    // the lookup requires the imports and the aliases of the frame.
    EXPECT_EQ(stub.sigElementTypeRequests, std::vector<std::string>({"int", "string"}));
    ASSERT_EQ(stub.importsRequests.size(), 1U);
    EXPECT_EQ(stub.importsRequests.at(0), m_ed.frameLevel);

    // The walk matches the method by its metadata name, without the generic arity suffix.
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);

    // The method generic types are passed in the source order, and the generic type arguments of the call are
    // released once the call is done.
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const InvocationStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
    EXPECT_TRUE(call.hasMethodGenericTypes);
    EXPECT_EQ(call.methodGenericTypes, std::vector<ICorDebugType *>({&m_genericType1, &m_genericType2}));
    EXPECT_EQ(call.argValues,
              std::vector<ICorDebugValue *>({m_receiverValue.AsValue(), m_argValue1.AsValue(), m_argValue2.AsValue()}));
    EXPECT_EQ(m_genericType1.m_refCount, 1U);
    EXPECT_EQ(m_genericType2.m_refCount, 1U);
}

// A method whose generic arity does not match the generic arity of the call is skipped before its arguments are
// examined, so neither the display type names of the generic arguments nor the method generic parameters are resolved
// for it.
TEST_F(InvocationHandlerTest, MethodWithOtherGenericArityIsSkipped)
{
    // a.Calc<int>(i)
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &targetEntry = PushTarget(evalStack, {"a", "Calc<int>"});
    m_genericType1.AddRef();
    targetEntry.trGenericTypeCache.emplace_back(&m_genericType1);
    PushArgument(evalStack, "i");

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    SetArgument("i", m_argValue1, m_argRealValue1, ELEMENT_TYPE_I4);
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    stub.sigElementTypes["int"] = SigElementType(ELEMENT_TYPE_I4, "");
    // The method with another generic arity.
    stub.methods.emplace_back(MakeMethod(false, "Calc", {MakeGenericMethodArg(0)}, 2U, &m_otherFunction));
    // The method with the generic arity of the call, whose generic parameter is the argument of the call.
    stub.methods.emplace_back(MakeMethod(false, "Calc", {MakeGenericMethodArg(0)}, 1U, &m_methodFunction));
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 1U), evalStack), S_OK);

    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 2U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);
    EXPECT_EQ(m_otherFunction.m_refCount, 1U);

    // The generic arity is compared before the arguments, so the display type name of the generic argument of the
    // call is resolved for the matching method only, which needs the imports and the aliases of the frame.
    EXPECT_EQ(stub.sigElementTypeRequests, std::vector<std::string>({"int"}));
    ASSERT_EQ(stub.importsRequests.size(), 1U);

    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const InvocationStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
    EXPECT_EQ(call.methodGenericTypes, std::vector<ICorDebugType *>({&m_genericType1}));
}

// The methods of an array value are walked on a proper System.Array type. The type is created from the class of
// System.Array through the parameterized type interface, and the extension methods are walked on the exact type of
// the value again, since the System.Array type carries none of the generic parameters of the array.
TEST_F(InvocationHandlerTest, ArrayValueIsWalkedThroughTheSystemArrayType)
{
    // a.Count()
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"a", "Count"});

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_SZARRAY;
    m_receiverValue.pExactType = &m_receiverType;
    m_arrayClass.class2.pParameterizedType = &m_arrayType;
    stub.systemClasses[SystemType::Array] = &m_arrayClass;
    // The System.Array type declares no method of the call, so the extension methods are walked as well.
    stub.methods = {MakeMethod(false, "GetLength", {SigElementType(ELEMENT_TYPE_I4, "")}, 0U, &m_otherFunction)};
    stub.extensionMethods = {
        MakeMethod(false, "Count", {SigElementType(ELEMENT_TYPE_CLASS, "Ns.MyClass")}, 0U, &m_methodFunction)};
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), S_OK);

    // The class of System.Array is requested and turned into a parameterized type without generic arguments.
    EXPECT_EQ(stub.systemClassRequests, std::vector<SystemType>({SystemType::Array}));
    ASSERT_EQ(m_arrayClass.class2.getParameterizedTypeRequests.size(), 1U);
    EXPECT_EQ(m_arrayClass.class2.getParameterizedTypeRequests.at(0).elementType, ELEMENT_TYPE_CLASS);
    EXPECT_TRUE(m_arrayClass.class2.getParameterizedTypeRequests.at(0).typeArgs.empty());

    // The methods of the array are walked on the System.Array type, and the extension methods are walked on the exact
    // type of the value.
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).pInputType, static_cast<ICorDebugType *>(&m_arrayType));
    ASSERT_EQ(stub.walkExtensionMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkExtensionMethodsRequests.at(0).pInputType, static_cast<ICorDebugType *>(&m_receiverType));
    EXPECT_EQ(stub.walkExtensionMethodsRequests.at(0).elemType, ELEMENT_TYPE_SZARRAY);

    // The exact type of the value is requested once, when the System.Array type is given up for the walk of the
    // extension methods.
    EXPECT_EQ(m_receiverValue.getExactTypeCalls, 1U);

    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const InvocationStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
    EXPECT_EQ(call.pArgType, nullptr);
    EXPECT_EQ(call.argValues, std::vector<ICorDebugValue *>({m_receiverValue.AsValue()}));
    EXPECT_EQ(m_otherFunction.m_refCount, 1U);
}

// A string value is a reference type, so its methods are walked on its exact type without a boxed copy: the system
// types layer is not asked for the class of the element type at all.
TEST_F(InvocationHandlerTest, StringValueIsWalkedWithoutBoxing)
{
    // s.Trim(), where `s` is a string
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"s", "Trim"});

    InvocationStub &stub = GetStub();
    SetEntryValue("s", m_receiverValue.AsValue());
    stub.resolutions["s"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_STRING;
    m_receiverValue.pExactType = &m_receiverType;
    stub.methods = {MakeMethod(false, "Trim", {}, 0U, &m_methodFunction)};
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), S_OK);

    // The string is not boxed, so neither its size is read nor the class of its element type is requested.
    EXPECT_TRUE(stub.elementClassRequests.empty());
    EXPECT_EQ(m_receiverValue.getSizeCalls, 0U);
    EXPECT_EQ(m_receiverValue.genericValue.getValueCalls, 0U);
    EXPECT_EQ(m_receiverValue.getExactTypeCalls, 1U);

    // The methods are walked on the exact type of the string, and the matched method is called on the string itself.
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).pInputType, static_cast<ICorDebugType *>(&m_receiverType));
    EXPECT_TRUE(stub.walkExtensionMethodsRequests.empty());

    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const InvocationStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
    EXPECT_EQ(call.argValues, std::vector<ICorDebugValue *>({m_receiverValue.AsValue()}));
}

// A value of a built-in value type is boxed before its methods are walked: the bytes of the value are read through the
// generic value interface, the boxed copy is created from the class of the element type through the evaluation exec
// helpers, and the boxed copy replaces the value of the call, which is passed as `this`.
TEST_F(InvocationHandlerTest, BoxedValueIsUsedForTheMethodLookup)
{
    // i.ToString(), where `i` is an int with the value 0x12345678
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"i", "ToString"});

    InvocationStub &stub = GetStub();
    SetEntryValue("i", m_receiverValue.AsValue());
    stub.resolutions["i"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_I4;
    m_receiverValue.valueBytes.assign(intValueBytes.cbegin(), intValueBytes.cend());
    m_receiverValue.supportGenericValue = true;
    m_receiverValue.pExactType = &m_receiverType;
    stub.elementClasses[ELEMENT_TYPE_I4] = &m_builtinValueTypeClass;
    stub.pCreatedValue = &m_boxedValue;
    stub.valueDataSize = m_receiverValue.valueBytes.size();
    m_boxedValue.elemType = ELEMENT_TYPE_VALUETYPE;
    m_boxedValue.pExactType = &m_boxedType;
    stub.methods = {MakeMethod(false, "ToString", {}, 0U, &m_methodFunction)};
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), S_OK);

    // The boxed copy of the value is created from the class of the element type and the bytes of the value.
    EXPECT_EQ(stub.elementClassRequests, std::vector<CorElementType>({ELEMENT_TYPE_I4}));
    ASSERT_EQ(stub.createValueTypeRequests.size(), 1U);
    const InvocationStub::CreateValueTypeRequest &createRequest = stub.createValueTypeRequests.at(0);
    EXPECT_EQ(createRequest.pThread, static_cast<ICorDebugThread *>(&m_thread));
    EXPECT_EQ(createRequest.pClass, static_cast<ICorDebugClass *>(&m_builtinValueTypeClass));
    EXPECT_TRUE(createRequest.hasValueData);
    EXPECT_EQ(createRequest.valueData, std::vector<uint8_t>(intValueBytes.cbegin(), intValueBytes.cend()));
    EXPECT_EQ(m_receiverValue.getSizeCalls, 1U);
    EXPECT_EQ(m_receiverValue.genericValue.getValueCalls, 1U);

    // The methods are walked on the exact type of the boxed copy, since the value of the debuggee is replaced by it
    // before the exact type is requested.
    EXPECT_EQ(m_receiverValue.getExactTypeCalls, 0U);
    EXPECT_EQ(m_boxedValue.getExactTypeCalls, 1U);
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).pInputType, static_cast<ICorDebugType *>(&m_boxedType));

    // The boxed copy is passed as `this` of the call, and the value of the debuggee is released when it is replaced.
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const InvocationStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
    EXPECT_EQ(call.argValues, std::vector<ICorDebugValue *>({m_boxedValue.AsValue()}));
    EXPECT_EQ(m_receiverValue.m_refCount, 1U);
    EXPECT_EQ(m_boxedValue.m_refCount, 1U);
}

// A value of a built-in value type that is larger than the stack buffer of the handler is still boxed: the handler
// allocates the buffer of the value on the heap and reads all bytes of the value into it. The test models such a value
// with 16 bytes of the System.Int64 element type, since a built-in value type of the debuggee cannot exceed 8 bytes.
TEST_F(InvocationHandlerTest, BoxedValueLargerThanTheStackBufferIsCopied)
{
    // i.ToString(), where the bytes of `i` do not fit into the stack buffer of the boxed value
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"i", "ToString"});

    InvocationStub &stub = GetStub();
    SetEntryValue("i", m_receiverValue.AsValue());
    stub.resolutions["i"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_I8;
    // The bytes of the value, which do not fit into the stack buffer of the boxed value.
    constexpr std::array largeValueBytes{uint8_t{0},  uint8_t{1},  uint8_t{2},  uint8_t{3}, uint8_t{4},  uint8_t{5},
                                         uint8_t{6},  uint8_t{7},  uint8_t{8},  uint8_t{9}, uint8_t{10}, uint8_t{11},
                                         uint8_t{12}, uint8_t{13}, uint8_t{14}, uint8_t{15}};
    m_receiverValue.valueBytes.assign(largeValueBytes.cbegin(), largeValueBytes.cend());
    m_receiverValue.supportGenericValue = true;
    stub.elementClasses[ELEMENT_TYPE_I8] = &m_builtinValueTypeClass;
    stub.pCreatedValue = &m_boxedValue;
    stub.valueDataSize = m_receiverValue.valueBytes.size();
    m_boxedValue.elemType = ELEMENT_TYPE_VALUETYPE;
    m_boxedValue.pExactType = &m_boxedType;
    stub.methods = {MakeMethod(false, "ToString", {}, 0U, &m_methodFunction)};
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), S_OK);

    ASSERT_EQ(stub.createValueTypeRequests.size(), 1U);
    EXPECT_EQ(stub.createValueTypeRequests.at(0).valueData,
              std::vector<uint8_t>(largeValueBytes.cbegin(), largeValueBytes.cend()));
    EXPECT_EQ(m_receiverValue.getSizeCalls, 1U);
    EXPECT_EQ(m_receiverValue.genericValue.getValueCalls, 1U);
}

// A method whose result carries no value replaces the value of the call with a System.Void value, since the element
// type of the void type cannot be created. The invocation succeeds, so the evaluation of the expression goes on with
// the void value in the entry.
TEST_F(InvocationHandlerTest, MethodWithoutResultValueCreatesTheSystemVoidValue)
{
    // a.Clear()
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &targetEntry = PushTarget(evalStack, {"a", "Clear"});

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    stub.methods = {MakeMethod(false, "Clear", {}, 0U, &m_methodFunction)};
    stub.callFunctionResult = CORDBG_S_FUNC_EVAL_HAS_NO_RESULT;
    stub.systemClasses[SystemType::Void] = &m_voidClass;
    stub.pCreatedValue = &m_createdValue;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), S_OK);

    // The result of the call carries no value, so the value of the call is created from the class of System.Void
    // without any value data.
    ASSERT_EQ(stub.createValueTypeRequests.size(), 1U);
    const InvocationStub::CreateValueTypeRequest &createRequest = stub.createValueTypeRequests.at(0);
    EXPECT_EQ(createRequest.pThread, static_cast<ICorDebugThread *>(&m_thread));
    EXPECT_EQ(createRequest.pClass, static_cast<ICorDebugClass *>(&m_voidClass));
    EXPECT_FALSE(createRequest.hasValueData);

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(&evalStack.front(), &targetEntry);
    EXPECT_EQ(targetEntry.trValue.GetPtr(), m_createdValue.AsValue());
    EXPECT_TRUE(targetEntry.identifiers.empty());
    EXPECT_EQ(m_createdValue.m_refCount, 2U);
    EXPECT_EQ(stub.callFunctionRequests.size(), 1U);
}

// A System.Void value that cannot be created fails the invocation: the call itself succeeded, but the evaluation
// cannot go on without the value of the result.
TEST_F(InvocationHandlerTest, VoidValueCreationFailureFails)
{
    // a.Clear(), where the class of System.Void cannot be resolved
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"a", "Clear"});

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    stub.methods = {MakeMethod(false, "Clear", {}, 0U, &m_methodFunction)};
    stub.callFunctionResult = CORDBG_S_FUNC_EVAL_HAS_NO_RESULT;

    EXPECT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), E_FAIL);

    // The result of the call carries no value, so the class of System.Void is requested for the value of the result.
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.systemClassRequests, std::vector<SystemType>({SystemType::Void}));
    EXPECT_TRUE(stub.createValueTypeRequests.empty());

    // The entry was reset for the result, so the failed invocation leaves it without a value.
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_TRUE(evalStack.front().identifiers.empty());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// A failed method call fails the invocation: the state of the entry was reset for the result before the call, so the
// entry holds no value after the failed call.
TEST_F(InvocationHandlerTest, MethodCallFailureFails)
{
    // a.Calc(), where the call of the method fails
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"a", "Calc"});

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    stub.methods = {MakeMethod(false, "Calc", {}, 0U, &m_methodFunction)};
    stub.callFunctionResult = E_UNEXPECTED;

    EXPECT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), E_UNEXPECTED);

    // The call carries no result, so no value is created for the result of the call.
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_TRUE(stub.createValueTypeRequests.empty());

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_TRUE(evalStack.front().identifiers.empty());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// The invocation that a conditional access on a null object already short-circuited is skipped: the argument entries
// are resolved and popped, and the entry that the call is bound to is left for the evaluation of the expression.
TEST_F(InvocationHandlerTest, PreventedInvocationDropsTheArgumentEntries)
{
    // a?.Calc(i) on a null `a`
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &targetEntry = PushTarget(evalStack, {"a", "Calc"});
    m_receiverValue.AddRef();
    targetEntry.trValue = m_receiverValue.AsValue();
    targetEntry.preventBinding = true;
    PushArgument(evalStack, "i");
    m_output = "sentinel";

    InvocationStub &stub = GetStub();
    SetArgument("i", m_argValue1, m_argRealValue1, ELEMENT_TYPE_I4);

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 1U), evalStack), S_OK);

    EXPECT_EQ(m_output, "sentinel");
    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "i");
    EXPECT_TRUE(stub.resolveRequests.empty());
    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());

    // The state of the target entry is left as it is, and the argument value is released once the invocation is done.
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(&evalStack.front(), &targetEntry);
    EXPECT_TRUE(targetEntry.preventBinding);
    EXPECT_EQ(targetEntry.identifiers, std::vector<std::string>({"a", "Calc"}));
    EXPECT_EQ(targetEntry.trValue.GetPtr(), m_receiverValue.AsValue());
    EXPECT_EQ(m_receiverValue.m_refCount, 2U);
    EXPECT_EQ(m_argValue1.m_refCount, 1U);
}

// A failed resolution of an argument fails the invocation at once: the argument entry stays on the stack, the error
// message of the resolution is reported, and no layer of the invocation is called.
TEST_F(InvocationHandlerTest, ArgumentResolutionFailureFails)
{
    // a.Calc(i), where `i` does not resolve
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"a", "Calc"});
    PushArgument(evalStack, "i");
    m_output = "sentinel";

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    stub.frontValues["i"] = InvocationStub::FrontValue{nullptr, E_FAIL};
    stub.frontValueMessage = "error: The name 'i' does not exist in the current context";

    EXPECT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 1U), evalStack), E_FAIL);

    EXPECT_EQ(m_output, "error: The name 'i' does not exist in the current context");
    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "i");
    EXPECT_TRUE(stub.resolveRequests.empty());
    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());

    // The unresolved argument entry stays on the stack, and the target entry keeps its identifiers.
    ASSERT_EQ(evalStack.size(), 2U);
    EXPECT_EQ(evalStack.back().identifiers, std::vector<std::string>({"a", "Calc"}));
}

// A target entry that already holds a value is resolved as that value: the value replaces the identifiers of the call
// target, so the lookup of the call asks for no identifier and the type of the enclosing code is not needed.
TEST_F(InvocationHandlerTest, ResolvedTargetValueIsUsedAsTheInstance)
{
    // Get().Calc(), where the value of the inner call is already resolved in the target entry
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &targetEntry = PushTarget(evalStack, {"Calc"});
    m_receiverValue.AddRef();
    targetEntry.trValue = m_receiverValue.AsValue();

    InvocationStub &stub = GetStub();
    // The method name is consumed by the invocation, so the lookup of the value asks for no identifier.
    stub.resolutions[""] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    stub.methods = {MakeMethod(false, "Calc", {}, 0U, &m_methodFunction)};
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), S_OK);

    ASSERT_EQ(stub.resolveRequests.size(), 1U);
    EXPECT_TRUE(stub.resolveRequests.at(0).identifiers.empty());
    EXPECT_EQ(stub.resolveRequests.at(0).pForcedThisValue, m_receiverValue.AsValue());
    EXPECT_TRUE(stub.enclosingTypeRequests.empty());

    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).argValues, std::vector<ICorDebugValue *>({m_receiverValue.AsValue()}));
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), m_callResult.AsValue());
}

// The forced `this` value of the evaluation is used as the instance of a call whose stack entry holds no value of its
// own: the lookup asks for no identifier, the type of the enclosing code is not needed, and the call passes the
// forced value as `this`.
TEST_F(InvocationHandlerTest, ForcedThisValueIsUsedAsTheInstance)
{
    // Calc(), where the evaluation binds `this` to the object of another frame
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"Calc"});
    m_ed.pForcedThisValue = m_receiverValue.AsValue();

    InvocationStub &stub = GetStub();
    // The method name is consumed by the invocation, so the lookup of the value asks for no identifier.
    stub.resolutions[""] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    stub.methods = {MakeMethod(false, "Calc", {}, 0U, &m_methodFunction)};
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), S_OK);

    // The forced value is passed to the resolver, and the type of the enclosing code is not requested.
    ASSERT_EQ(stub.resolveRequests.size(), 1U);
    EXPECT_TRUE(stub.resolveRequests.at(0).identifiers.empty());
    EXPECT_EQ(stub.resolveRequests.at(0).pForcedThisValue, m_receiverValue.AsValue());
    EXPECT_TRUE(stub.enclosingTypeRequests.empty());

    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const InvocationStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
    EXPECT_EQ(call.argsValueCount, 1U);
    EXPECT_EQ(call.argValues, std::vector<ICorDebugValue *>({m_receiverValue.AsValue()}));
}

// A call without identifiers of its own finds a static method of the type of the enclosing code as well, since the
// call has no identifiers that would require an instance, and the call passes no object.
TEST_F(InvocationHandlerTest, StaticMethodOfTheEnclosingTypeIsCalledFromAnInstanceMethod)
{
    // Calc() inside an instance method of Ns.MyClass, where Calc is static
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"Calc"});

    InvocationStub &stub = GetStub();
    stub.enclosingDisplayTypeName = "Ns.MyClass";
    stub.enclosingHaveThis = true;
    stub.resolutions["this"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    stub.methods = {MakeMethod(true, "Calc", {}, 0U, &m_methodFunction)};
    stub.pCallResult = &m_callResult;

    ASSERT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), S_OK);

    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const InvocationStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_methodFunction));
    EXPECT_EQ(call.argsValueCount, 0U);
    EXPECT_TRUE(call.argValues.empty());
}

// A call target that the resolver cannot resolve fails the invocation without walking any method. The identifiers of
// the target entry are consumed by the lookup, and the types imported by the file are tried before the lookup fails.
TEST_F(InvocationHandlerTest, UnresolvedReceiverFailsTheInvocation)
{
    // a.Calc(), where `a` does not resolve
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"a", "Calc"});

    EXPECT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), E_INVALIDARG);

    const InvocationStub &stub = GetStub();
    ASSERT_EQ(stub.resolveRequests.size(), 1U);
    EXPECT_EQ(stub.resolveRequests.at(0).identifiers, std::vector<std::string>({"a"}));
    EXPECT_EQ(stub.importsRequests.size(), 1U);
    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.walkExtensionMethodsRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_TRUE(evalStack.front().identifiers.empty());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// A method that neither the type of the value nor the extension methods declare with the arguments of the call fails
// the invocation: the handler skips the methods with another name, another argument count and another argument type,
// and no method is called.
TEST_F(InvocationHandlerTest, MissingMethodFails)
{
    // a.Calc(i)
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"a", "Calc"});
    PushArgument(evalStack, "i");

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    SetArgument("i", m_argValue1, m_argRealValue1, ELEMENT_TYPE_I4);
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    // The method with another name.
    stub.methods.emplace_back(MakeMethod(false, "Other", {SigElementType(ELEMENT_TYPE_I4, "")}, 0U, &m_otherFunction));
    // The method without arguments.
    stub.methods.emplace_back(MakeMethod(false, "Calc", {}, 0U, &m_otherFunction));
    // The method with an argument of another type.
    stub.methods.emplace_back(
        MakeMethod(false, "Calc", {SigElementType(ELEMENT_TYPE_STRING, "")}, 0U, &m_otherFunction));
    stub.extensionMethods = {MakeMethod(
        false, "Calc", {SigElementType(ELEMENT_TYPE_CLASS, "Ns.MyClass"), SigElementType(ELEMENT_TYPE_STRING, "")}, 0U,
        &m_otherFunction)};

    EXPECT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 1U), evalStack), E_INVALIDARG);

    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 3U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 0U);
    ASSERT_EQ(stub.walkExtensionMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkExtensionMethodsRequests.at(0).callbackCalls, 1U);
    EXPECT_EQ(stub.walkExtensionMethodsRequests.at(0).getFunctionCalls, 0U);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_EQ(m_otherFunction.m_refCount, 1U);

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_TRUE(evalStack.front().identifiers.empty());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// A value of a built-in value type whose bytes cannot be read fails the lookup of the call target: no boxed copy is
// created and no method is walked.
TEST_F(InvocationHandlerTest, BoxedValueWithoutGenericValueFails)
{
    // i.ToString(), where the bytes of `i` cannot be read through the generic value interface
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"i", "ToString"});

    InvocationStub &stub = GetStub();
    SetEntryValue("i", m_receiverValue.AsValue());
    stub.resolutions["i"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_I4;
    m_receiverValue.valueBytes.assign(intValueBytes.cbegin(), intValueBytes.cend());
    m_receiverValue.supportGenericValue = false;
    stub.elementClasses[ELEMENT_TYPE_I4] = &m_builtinValueTypeClass;

    EXPECT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), E_INVALIDARG);

    EXPECT_EQ(m_receiverValue.getSizeCalls, 1U);
    EXPECT_EQ(m_receiverValue.getExactTypeCalls, 0U);
    EXPECT_TRUE(stub.createValueTypeRequests.empty());
    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());
}

// A value whose value type interface cannot be obtained fails the lookup of the call target: the exact type of the
// value cannot be read, so no method is walked and no method is called.
TEST_F(InvocationHandlerTest, ValueWithoutTheValueTypeInterfaceFails)
{
    // a.Calc(), where the exact type of `a` cannot be read
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"a", "Calc"});

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.supportValue2 = false;

    EXPECT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), E_INVALIDARG);

    // The element type of the value is read, but the exact type is not requested, since the value type interface is
    // not reported to the handler.
    EXPECT_EQ(m_receiverValue.getTypeCalls, 1U);
    EXPECT_EQ(m_receiverValue.getExactTypeCalls, 0U);
    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());
}

// A boxed copy of a value of a built-in value type that cannot be created fails the lookup of the call target: the
// bytes of the value are read, but no method is walked and no method is called.
TEST_F(InvocationHandlerTest, BoxedValueCreationFailureFails)
{
    // i.ToString(), where the boxed copy of `i` cannot be created
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"i", "ToString"});

    InvocationStub &stub = GetStub();
    SetEntryValue("i", m_receiverValue.AsValue());
    stub.resolutions["i"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_I4;
    m_receiverValue.valueBytes.assign(intValueBytes.cbegin(), intValueBytes.cend());
    m_receiverValue.supportGenericValue = true;
    stub.elementClasses[ELEMENT_TYPE_I4] = &m_builtinValueTypeClass;
    stub.valueDataSize = m_receiverValue.valueBytes.size();
    stub.createValueTypeResult = E_FAIL;

    EXPECT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), E_INVALIDARG);

    // The bytes of the value reach the creation of the boxed copy, which fails.
    ASSERT_EQ(stub.createValueTypeRequests.size(), 1U);
    EXPECT_EQ(stub.createValueTypeRequests.at(0).pClass, static_cast<ICorDebugClass *>(&m_builtinValueTypeClass));
    EXPECT_EQ(stub.createValueTypeRequests.at(0).valueData,
              std::vector<uint8_t>(intValueBytes.cbegin(), intValueBytes.cend()));
    EXPECT_EQ(m_receiverValue.genericValue.getValueCalls, 1U);

    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());

    // The value of the debuggee is released when the failed boxing gives it up.
    EXPECT_EQ(m_receiverValue.m_refCount, 1U);
}

// A failed dereference of an argument fails the invocation: the arguments are already popped from the stack and the
// method name is already consumed by the time the arguments are dereferenced, so the call is not looked up at all.
TEST_F(InvocationHandlerTest, ArgumentDereferenceFailureFails)
{
    // a.Calc(i), where the value of `i` cannot be dereferenced
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"a", "Calc"});
    PushArgument(evalStack, "i");

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    SetEntryValue("i", m_argValue1.AsValue());
    stub.dereferences[m_argValue1.AsValue()] = InvocationStub::Dereference{nullptr, E_FAIL};

    EXPECT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 1U), evalStack), E_FAIL);

    EXPECT_EQ(stub.dereferenceRequests, std::vector<ICorDebugValue *>({m_argValue1.AsValue()}));
    EXPECT_TRUE(stub.argDataRequests.empty());
    EXPECT_TRUE(stub.resolveRequests.empty());
    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"a"}));
}

// A failed read of the argument data of an argument fails the invocation before the call target is resolved, since
// the arguments of the call are matched against the arguments of the method signature.
TEST_F(InvocationHandlerTest, ArgumentDataFailureFails)
{
    // a.Calc(i), where the argument data of `i` cannot be read
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"a", "Calc"});
    PushArgument(evalStack, "i");

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    SetEntryValue("i", m_argValue1.AsValue());
    // The value is dereferenced, but no argument data is configured for the real value.
    stub.dereferences[m_argValue1.AsValue()] = InvocationStub::Dereference{&m_argRealValue1, S_OK};

    EXPECT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 1U), evalStack), E_FAIL);

    EXPECT_EQ(stub.argDataRequests, std::vector<ICorDebugValue *>({m_argRealValue1.AsValue()}));
    EXPECT_TRUE(stub.resolveRequests.empty());
    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());
}

// A failed walk of the methods fails the lookup of the call target, which the invocation reports as an unresolved
// call: the extension methods are not walked after the failed walk of the type methods.
TEST_F(InvocationHandlerTest, MethodWalkFailureFailsTheInvocation)
{
    // a.Calc()
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"a", "Calc"});

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    stub.walkMethodsResult = E_FAIL;

    EXPECT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), E_INVALIDARG);

    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 0U);
    EXPECT_TRUE(stub.walkExtensionMethodsRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());
}

// A failed walk of the extension methods fails the lookup of the call target, which the invocation reports as an
// unresolved call: no extension method is offered and no method is called.
TEST_F(InvocationHandlerTest, ExtensionMethodWalkFailureFailsTheInvocation)
{
    // a.Ext(), where the extension methods cannot be walked
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"a", "Ext"});

    InvocationStub &stub = GetStub();
    SetEntryValue("a", m_receiverValue.AsValue());
    stub.resolutions["a"] = InvocationStub::Resolution{&m_receiverValue, nullptr, S_OK};
    m_receiverValue.elemType = ELEMENT_TYPE_CLASS;
    m_receiverValue.pExactType = &m_receiverType;
    // The type declares no method of the call, so the extension methods are walked as well.
    stub.methods = {MakeMethod(false, "Other", {}, 0U, &m_otherFunction)};
    stub.walkExtensionMethodsResult = E_FAIL;

    EXPECT_EQ(Invoke(Parser::Opcode(Parser::SyntaxKind::InvocationExpression, 0U), evalStack), E_INVALIDARG);

    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 1U);
    ASSERT_EQ(stub.walkExtensionMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkExtensionMethodsRequests.at(0).callbackCalls, 0U);
    EXPECT_TRUE(stub.callFunctionRequests.empty());

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_TRUE(evalStack.front().identifiers.empty());
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// -----------------------------------------------------------------------------
// Object creation
// -----------------------------------------------------------------------------

// The object creation resolves the type entry, walks the constructors of the type without the base types, and calls
// the constructor whose arguments match the arguments of the creation. The type arguments of the constructed type
// reach the constructor call, and the created object replaces the state of the type entry.
TEST_F(InvocationHandlerTest, ConstructorIsCalled)
{
    // new Point(i, j)
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &targetEntry = PushTarget(evalStack, {"Point"});
    PushArgument(evalStack, "i");
    PushArgument(evalStack, "j");
    m_output = "sentinel";

    InvocationStub &stub = GetStub();
    SetArgument("i", m_argValue1, m_argRealValue1, ELEMENT_TYPE_I4);
    SetArgument("j", m_argValue2, m_argRealValue2, ELEMENT_TYPE_I4);
    stub.frontTypes["Point"] = InvocationStub::FrontType{&m_targetType, S_OK};
    m_targetType.elemType = ELEMENT_TYPE_VALUETYPE;
    stub.typeParameters = {&m_genericType1};
    // The method that is not a constructor.
    stub.methods.emplace_back(MakeMethod(false, "Calc",
                                         {SigElementType(ELEMENT_TYPE_I4, ""), SigElementType(ELEMENT_TYPE_I4, "")}, 0U,
                                         &m_otherFunction));
    // The static constructor, which a constructor lookup skips.
    stub.methods.emplace_back(MakeMethod(true, ".ctor",
                                         {SigElementType(ELEMENT_TYPE_I4, ""), SigElementType(ELEMENT_TYPE_I4, "")}, 0U,
                                         &m_otherFunction));
    // The constructor with another argument count.
    stub.methods.emplace_back(MakeMethod(false, ".ctor", {SigElementType(ELEMENT_TYPE_I4, "")}, 0U, &m_otherFunction));
    // The constructor with another argument type.
    stub.methods.emplace_back(MakeMethod(false, ".ctor",
                                         {SigElementType(ELEMENT_TYPE_I4, ""), SigElementType(ELEMENT_TYPE_STRING, "")},
                                         0U, &m_otherFunction));
    // The constructor with the arguments of the creation.
    stub.methods.emplace_back(MakeMethod(false, ".ctor",
                                         {SigElementType(ELEMENT_TYPE_I4, ""), SigElementType(ELEMENT_TYPE_I4, "")}, 0U,
                                         &m_constructorFunction));
    stub.pConstructorResult = &m_createdValue;

    ASSERT_EQ(Create(Parser::Opcode(Parser::SyntaxKind::ObjectCreationExpression, 2U), evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    // The arguments are requested back to front, and the type entry is requested after all of them are popped.
    ASSERT_EQ(stub.frontValueRequests.size(), 2U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "j");
    EXPECT_EQ(stub.frontValueRequests.at(0).stackSize, 3U);
    EXPECT_EQ(stub.frontValueRequests.at(1).identifier, "i");
    EXPECT_EQ(stub.frontValueRequests.at(1).stackSize, 2U);
    ASSERT_EQ(stub.frontTypeRequests.size(), 1U);
    EXPECT_EQ(stub.frontTypeRequests.at(0).identifier, "Point");
    EXPECT_EQ(stub.frontTypeRequests.at(0).stackSize, 1U);
    EXPECT_EQ(stub.dereferenceRequests, std::vector<ICorDebugValue *>({m_argValue1.AsValue(), m_argValue2.AsValue()}));

    // The constructors are walked without the base types and without asking for the type of the walk, since the
    // constructors of a class are not inherited in C#.
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).pInputType, static_cast<ICorDebugType *>(&m_targetType));
    EXPECT_FALSE(stub.walkMethodsRequests.at(0).walkBaseType);
    EXPECT_FALSE(stub.walkMethodsRequests.at(0).receivesResultType);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 5U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);
    EXPECT_EQ(m_otherFunction.m_refCount, 1U);

    // The type arguments of the constructed type are enumerated and passed to the constructor call, together with the
    // argument values in the argument order.
    ASSERT_EQ(stub.enumerateTypeParametersRequests.size(), 1U);
    EXPECT_EQ(stub.enumerateTypeParametersRequests.at(0), static_cast<ICorDebugType *>(&m_targetType));
    ASSERT_EQ(stub.callConstructorRequests.size(), 1U);
    const InvocationStub::CallConstructorRequest &call = stub.callConstructorRequests.at(0);
    EXPECT_EQ(call.pThread, static_cast<ICorDebugThread *>(&m_thread));
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_constructorFunction));
    EXPECT_TRUE(call.hasTypeParams);
    EXPECT_EQ(call.typeParams, std::vector<ICorDebugType *>({&m_genericType1}));
    EXPECT_EQ(call.argsValueCount, 2U);
    EXPECT_EQ(call.argValues, std::vector<ICorDebugValue *>({m_argValue1.AsValue(), m_argValue2.AsValue()}));
    EXPECT_TRUE(stub.callFunctionRequests.empty());

    // The created object replaces the state of the type entry, and the type arguments of the call are released.
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(&evalStack.front(), &targetEntry);
    EXPECT_EQ(targetEntry.trValue.GetPtr(), m_createdValue.AsValue());
    EXPECT_TRUE(targetEntry.identifiers.empty());
    EXPECT_FALSE(targetEntry.editable);
    EXPECT_EQ(m_createdValue.m_refCount, 2U);
    EXPECT_EQ(m_genericType1.m_refCount, 1U);
}

// A creation without arguments calls the constructor that declares no arguments, and the call has no type arguments,
// since the constructed type declares no generic parameters.
TEST_F(InvocationHandlerTest, ParameterlessConstructorIsCalled)
{
    // new Point()
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"Point"});

    InvocationStub &stub = GetStub();
    stub.frontTypes["Point"] = InvocationStub::FrontType{&m_targetType, S_OK};
    m_targetType.elemType = ELEMENT_TYPE_CLASS;
    stub.methods = {MakeMethod(false, ".ctor", {}, 0U, &m_constructorFunction)};
    stub.pConstructorResult = &m_createdValue;

    ASSERT_EQ(Create(Parser::Opcode(Parser::SyntaxKind::ObjectCreationExpression, 0U), evalStack), S_OK);

    EXPECT_TRUE(stub.frontValueRequests.empty());
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 1U);
    ASSERT_EQ(stub.callConstructorRequests.size(), 1U);
    const InvocationStub::CallConstructorRequest &call = stub.callConstructorRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_constructorFunction));
    EXPECT_FALSE(call.hasTypeParams);
    EXPECT_EQ(call.argsValueCount, 0U);
    EXPECT_TRUE(call.argValues.empty());

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), m_createdValue.AsValue());
}

// A creation of a type without a matching constructor fails, and the error message names the type and the number of
// the arguments of the creation. The display type name of a type without a class falls back to the name of the kind
// of the type, so the test expects that fallback name.
TEST_F(InvocationHandlerTest, MissingConstructorReportsTheTypeName)
{
    struct ConstructorCase
    {
        CorElementType elemType;
        uint32_t argCount;
        const char *pExpectedMessage;
    };

    constexpr std::array constructorCases{
        ConstructorCase{ELEMENT_TYPE_CLASS, 1U, "error: 'class' has no accessible constructor taking 1 argument"},
        ConstructorCase{ELEMENT_TYPE_VALUETYPE, 2U, "error: 'struct' has no accessible constructor taking 2 arguments"},
    };

    for (const ConstructorCase &testCase : constructorCases)
    {
        GetStub() = InvocationStub{};
        m_output.clear();

        // new Point(i, j)
        std::list<EvalStackEntry> evalStack;
        PushTarget(evalStack, {"Point"});
        FakeValue argValue1;
        FakeValue argRealValue1;
        FakeValue argValue2;
        FakeValue argRealValue2;
        SetArgument("i", argValue1, argRealValue1, ELEMENT_TYPE_I4);
        SetArgument("j", argValue2, argRealValue2, ELEMENT_TYPE_I4);
        PushArgument(evalStack, "i");
        if (testCase.argCount > 1U)
        {
            PushArgument(evalStack, "j");
        }

        InvocationStub &stub = GetStub();
        stub.frontTypes["Point"] = InvocationStub::FrontType{&m_targetType, S_OK};
        m_targetType.elemType = testCase.elemType;
        // The constructor with another argument type, which the creation skips.
        stub.methods = {MakeMethod(false, ".ctor", {SigElementType(ELEMENT_TYPE_STRING, "")}, 0U, &m_otherFunction)};

        EXPECT_EQ(Create(Parser::Opcode(Parser::SyntaxKind::ObjectCreationExpression, testCase.argCount), evalStack),
                  E_INVALIDARG)
            << testCase.pExpectedMessage;
        EXPECT_EQ(m_output, testCase.pExpectedMessage);

        EXPECT_TRUE(stub.callConstructorRequests.empty());
        EXPECT_EQ(m_otherFunction.m_refCount, 1U);
        ASSERT_EQ(evalStack.size(), 1U);
        EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"Point"}));
        EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    }
}

// The object creation accepts only the types whose values are created by a constructor: a creation of a type that is
// neither a class nor a struct fails with the error message about the unsupported kind of the type, and no
// constructor is looked up.
TEST_F(InvocationHandlerTest, NewOfNonClassTypeIsRejected)
{
    // new i(), where the type of `i` is neither a class nor a struct
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"i"});
    m_output = "sentinel";

    InvocationStub &stub = GetStub();
    stub.frontTypes["i"] = InvocationStub::FrontType{&m_targetType, S_OK};
    m_targetType.elemType = ELEMENT_TYPE_I4;

    EXPECT_EQ(Create(Parser::Opcode(Parser::SyntaxKind::ObjectCreationExpression, 0U), evalStack), E_NOTIMPL);

    EXPECT_EQ(m_output, "error: 'new' is only supported for class and struct types");
    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.callConstructorRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"i"}));
}

// A failed resolution of the type entry fails the creation after the arguments are resolved and popped, and reports
// the error message of the resolution.
TEST_F(InvocationHandlerTest, TypeResolutionFailureReportsTheMessage)
{
    // new Point(i), where `Point` does not resolve
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"Point"});
    PushArgument(evalStack, "i");
    m_output = "sentinel";

    InvocationStub &stub = GetStub();
    SetArgument("i", m_argValue1, m_argRealValue1, ELEMENT_TYPE_I4);
    stub.frontTypes["Point"] = InvocationStub::FrontType{nullptr, E_FAIL};
    stub.frontTypeMessage = "error: The type or namespace name 'Point' couldn't be found";

    EXPECT_EQ(Create(Parser::Opcode(Parser::SyntaxKind::ObjectCreationExpression, 1U), evalStack), E_FAIL);

    EXPECT_EQ(m_output, "error: The type or namespace name 'Point' couldn't be found");
    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    ASSERT_EQ(stub.frontTypeRequests.size(), 1U);
    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.callConstructorRequests.empty());

    // The argument entry is popped, and the type entry stays on the stack.
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"Point"}));
}

// A failed resolution of a constructor argument fails the creation before the type entry is resolved, and reports the
// error message of the resolution.
TEST_F(InvocationHandlerTest, ConstructorArgumentResolutionFailureFails)
{
    // new Point(i), where `i` does not resolve
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"Point"});
    PushArgument(evalStack, "i");
    m_output = "sentinel";

    InvocationStub &stub = GetStub();
    stub.frontValues["i"] = InvocationStub::FrontValue{nullptr, E_FAIL};
    stub.frontValueMessage = "error: The name 'i' does not exist in the current context";

    EXPECT_EQ(Create(Parser::Opcode(Parser::SyntaxKind::ObjectCreationExpression, 1U), evalStack), E_FAIL);

    EXPECT_EQ(m_output, "error: The name 'i' does not exist in the current context");
    EXPECT_TRUE(stub.frontTypeRequests.empty());
    EXPECT_TRUE(stub.walkMethodsRequests.empty());
    EXPECT_TRUE(stub.callConstructorRequests.empty());
    EXPECT_EQ(evalStack.size(), 2U);
}

// A failed constructor call fails the creation. The state of the type entry is replaced before the constructor is
// called, so the entry holds no value after the failed call.
TEST_F(InvocationHandlerTest, ConstructorCallFailureFails)
{
    // new Point()
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"Point"});

    InvocationStub &stub = GetStub();
    stub.frontTypes["Point"] = InvocationStub::FrontType{&m_targetType, S_OK};
    m_targetType.elemType = ELEMENT_TYPE_CLASS;
    stub.methods = {MakeMethod(false, ".ctor", {}, 0U, &m_constructorFunction)};
    stub.callConstructorResult = E_UNEXPECTED;

    EXPECT_EQ(Create(Parser::Opcode(Parser::SyntaxKind::ObjectCreationExpression, 0U), evalStack), E_UNEXPECTED);

    ASSERT_EQ(stub.callConstructorRequests.size(), 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_TRUE(evalStack.front().identifiers.empty());
}

// A failed walk of the constructors fails the creation with the result of the walk, and no constructor is called.
TEST_F(InvocationHandlerTest, ConstructorWalkFailureFails)
{
    // new Point()
    std::list<EvalStackEntry> evalStack;
    PushTarget(evalStack, {"Point"});

    InvocationStub &stub = GetStub();
    stub.frontTypes["Point"] = InvocationStub::FrontType{&m_targetType, S_OK};
    m_targetType.elemType = ELEMENT_TYPE_CLASS;
    stub.walkMethodsResult = E_FAIL;

    EXPECT_EQ(Create(Parser::Opcode(Parser::SyntaxKind::ObjectCreationExpression, 0U), evalStack), E_FAIL);

    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 0U);
    EXPECT_TRUE(stub.callConstructorRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"Point"}));
}

} // unnamed namespace
