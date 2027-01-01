// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Name handlers (src/debugger/evaluation/stackmachine/handler_names.cpp): the identifier and the generic name, the
// qualified name, the simple member access, the member binding and `this` of the expression evaluation.
//
// The stack machine evaluates an expression by keeping the operands on the evaluation stack and letting the handler of
// every syntax kind consume them. The identifier name handler restores the internal names that the stack machine
// replaces before the C# syntax analysis, and the generic name handler collects the type arguments of a generic name,
// builds the identifier with their display names and caches the argument types for the method call. The handlers of
// the qualified name and of the simple member access append the identifier of the member name to the entry of the
// left operand, while the member binding resolves the object value, checks its reference for null and either binds
// the member or prevents the binding. The handler of `this` pushes the entry of the current instance.
//
// The stack machine helpers that the handlers call are replaced by the doubles of handler_names_test_stub.cpp (see
// handler_names_test_util.h), and the types, the functions and the threads of the debuggee are served by the doubles
// of unit-tests/metadata/helpers_test_util.h. The display type names of the metadata helpers are the real ones, while
// the real internal name replacement is covered by the literal handler tests. The tests check which helpers the
// handlers called, with which arguments and in which order, what the stack entries hold after the call, and which
// references to the values and to the types of the debuggee the handlers released.
//
// The tests cover the identifier name and the internal name restoration request of the handler for a plain identifier
// and for the temporary replacements of the internal names, the generic name with the value arguments, the type
// arguments, the mixed value and type arguments and the class type argument from the metadata, the qualified name and
// the simple member access with and without the generics of the member, the member binding of an object, of an
// object that already holds its value, of a null object and of an already prevented binding, the `this` entry, the
// stack entries below the pushed entries, and the failures of every layer that the handlers call.

#include "debugger/evaluation/stackmachine/handler_names.h"
#include "unit-tests/debugger/evaluation/stackmachine/handler_names_test_util.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include <array>
#include <gtest/gtest.h>
#include <list>
#include <string>
#include <string_view>
#include <vector>

namespace
{

namespace EvalStackMachine = DNCDbg::EvalStackMachine;
namespace Parser = DNCDbg::Parser;

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::EvalStackMachine::EvalData;
using DNCDbg::EvalStackMachine::EvalStackEntry;

using NamesTestUtil::FakeValue;
using NamesTestUtil::GetStub;
using NamesTestUtil::NamesStub;

using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeFunction;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeThread;
using MetadataTestUtil::FakeType;

// The identifier texts that the identifier name tests use: a plain identifier, the temporary replacements of the
// internal names and texts that only look like them.
constexpr std::array<std::string_view, 9> identifierTexts{
    "",
    "a",
    "$unknown",
    "__INTERNAL_DNCDBG_OTHER",
    "__INTERNAL_DNCDBG_EXCEPTION_VARIABLE",
    "__INTERNAL_DNCDBG_PID_VARIABLE",
    "__INTERNAL_DNCDBG_TID_VARIABLE",
    "a__INTERNAL_DNCDBG_PID_VARIABLE",
    "__INTERNAL_DNCDBG_PID_VARIABLE__INTERNAL_DNCDBG_TID_VARIABLE",
};

// Wires a class type to its fake class: the class reports the type definition token `typeDef` and the declaring
// module `module`, and the module reports the metadata import `metadataImport` that declares the type.
void SetUpTypeClass(FakeType &type, FakeClass &typeClass, mdTypeDef typeDef, FakeModule &module,
                    IMetaDataImport &metadataImport)
{
    type.elemType = ELEMENT_TYPE_CLASS;
    type.pClass = &typeClass;
    typeClass.token = typeDef;
    typeClass.pModule = &module;
    module.pMetaDataImport = &metadataImport;
}

// The fixture of the name handler tests. The fixture wires the thread and the evaluation data into the handlers,
// keeps the output of the evaluation, and prepares the evaluation stack the way the stack machine keeps the operands
// of an expression.
class NamesHandlerTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = NamesStub{};
        m_ed.pThread = &m_thread;
        m_ed.frameLevel = FrameLevel(1);
        m_ed.specifier = FormatSpecifier::HexadecimalInteger;
    }

    void TearDown() override
    {
        GetStub() = NamesStub{};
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

    // Pushes an entry that holds no identifier and reports the given value, the way the literal handlers and the
    // predefined type handler push the value of an operand. The entry takes its own reference to the value.
    static EvalStackEntry &PushValue(std::list<EvalStackEntry> &evalStack, ICorDebugValue *pValue)
    {
        EvalStackEntry &entry = evalStack.emplace_front();
        pValue->AddRef();
        entry.trValue = pValue;
        return entry;
    }

    // Adds the given type to the generic type cache of the entry, with the reference that the cache holds.
    static void AddCachedType(EvalStackEntry &entry, ICorDebugType *pType)
    {
        pType->AddRef();
        entry.trGenericTypeCache.emplace_back(pType);
    }

    // Configures the value and the setter function that the stack entry with the given identifier reports, or the
    // result that the request of the value fails with.
    void SetEntryValue(const std::string &identifier, ICorDebugValue *pValue,
                       ICorDebugFunction *pSetterFunction = nullptr, HRESULT hr = S_OK)
    {
        GetStub().frontValues[identifier] = NamesStub::FrontValue{pValue, pSetterFunction, hr};
    }

    // Configures the type that the stack entry with the given identifier reports, or the result that the request of
    // the type fails with.
    void SetEntryType(const std::string &identifier, ICorDebugType *pType, HRESULT hr = S_OK)
    {
        GetStub().frontTypes[identifier] = NamesStub::FrontType{pType, hr};
    }

    // Calls IdentifierName() for an identifier of the expression.
    [[nodiscard]] HRESULT Identifier(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return EvalStackMachine::IdentifierName(opcode, evalStack, m_output, m_ed);
    }

    // Calls GenericName() for a generic name of the expression.
    [[nodiscard]] HRESULT GenericName(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return EvalStackMachine::GenericName(opcode, evalStack, m_output, m_ed);
    }

    // Calls MemberBindingExpression() for the member binding of a conditional access.
    [[nodiscard]] HRESULT MemberBinding(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return EvalStackMachine::MemberBindingExpression(opcode, evalStack, m_output, m_ed);
    }

    // Calls SimpleMemberAccessExpression() for the simple member access of the expression.
    [[nodiscard]] HRESULT MemberAccess(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return EvalStackMachine::SimpleMemberAccessExpression(opcode, evalStack, m_output, m_ed);
    }

    // Calls QualifiedName() for the qualified name of the expression.
    [[nodiscard]] HRESULT QualifiedName(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return EvalStackMachine::QualifiedName(opcode, evalStack, m_output, m_ed);
    }

    // Calls ThisExpression() for the `this` of the expression.
    [[nodiscard]] HRESULT ThisExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return EvalStackMachine::ThisExpression(opcode, evalStack, m_output, m_ed);
    }

  public:

    // The thread and the evaluation data of the handler calls, and the output of the evaluation.
    FakeThread m_thread;
    EvalData m_ed;
    std::string m_output;

    // The values of the generic type arguments and the object of a member binding, and their exact types.
    FakeValue m_intValue;
    FakeValue m_stringValue;
    FakeValue m_objectValue;
    FakeType m_intType;
    FakeType m_stringType;

    // The type of a generic type argument that a stack entry reports directly and the type that is cached for the
    // left operand of a member access, so a test tells the cached types apart.
    FakeType m_argumentType;
    FakeType m_leftType;

    // The setter function of the setter data of a member binding.
    FakeFunction m_setterFunction;
};

// -----------------------------------------------------------------------------
// Identifier names
// -----------------------------------------------------------------------------

// An identifier is pushed onto the stack as an editable entry, since the identifier may be a variable of the debuggee
// whose value can be changed. The handler resolves nothing, so the stack machine helpers that read values and types
// are not called, and the identifier text is passed to the internal name restoration.
TEST_F(NamesHandlerTest, IdentifierNameIsPushed)
{
    // a
    std::list<EvalStackEntry> evalStack;
    m_output = "sentinel";

    ASSERT_EQ(Identifier(Parser::Opcode(Parser::SyntaxKind::IdentifierName, "a"), evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"a"}));
    EXPECT_TRUE(entry.editable);
    EXPECT_FALSE(entry.literal);
    EXPECT_FALSE(entry.preventBinding);
    EXPECT_EQ(entry.trValue.GetPtr(), nullptr);
    EXPECT_TRUE(entry.realDisplayTypeName.empty());
    EXPECT_TRUE(entry.trGenericTypeCache.empty());
    EXPECT_EQ(entry.setterData, nullptr);

    const NamesStub &stub = GetStub();
    EXPECT_TRUE(stub.frontValueRequests.empty());
    EXPECT_TRUE(stub.frontTypeRequests.empty());
    ASSERT_EQ(stub.replaceInternalNamesRequests.size(), 1U);
    EXPECT_EQ(stub.replaceInternalNamesRequests.at(0).text, "a");
    EXPECT_TRUE(stub.replaceInternalNamesRequests.at(0).restore);
}

// The identifier name handler restores the internal names that the stack machine replaces with the temporary
// replacements before the C# syntax analysis, so it passes a copy of the opcode text to the internal name helper with
// the restoration request, and the entry of the identifier holds the text that the helper returned. The double of
// the helper records the request and leaves the text unchanged, since the real restoration is covered by the literal
// handler tests; the text of the opcode itself stays unchanged as well.
TEST_F(NamesHandlerTest, IdentifierNameRequestsInternalNameRestoration)
{
    for (const std::string_view text : identifierTexts)
    {
        GetStub() = NamesStub{};
        std::list<EvalStackEntry> evalStack;
        const Parser::Opcode opcode(Parser::SyntaxKind::IdentifierName, std::string(text));

        ASSERT_EQ(Identifier(opcode, evalStack), S_OK) << text;

        const NamesStub &stub = GetStub();
        ASSERT_EQ(stub.replaceInternalNamesRequests.size(), 1U) << text;
        EXPECT_EQ(stub.replaceInternalNamesRequests.at(0).text, std::string(text)) << text;
        EXPECT_TRUE(stub.replaceInternalNamesRequests.at(0).restore) << text;

        ASSERT_EQ(evalStack.size(), 1U) << text;
        EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({std::string(text)})) << text;
        EXPECT_TRUE(evalStack.front().editable) << text;
        EXPECT_EQ(opcode.str, std::string(text)) << text;
    }
}

// The identifier name handler pushes the entry onto the front of the evaluation stack, above the operands of the
// expression that are already there, and leaves those operands unchanged.
TEST_F(NamesHandlerTest, IdentifierNameIsPushedOnTopOfTheStack)
{
    // a = b
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &operandEntry = PushIdentifier(evalStack, "a");

    ASSERT_EQ(Identifier(Parser::Opcode(Parser::SyntaxKind::IdentifierName, "b"), evalStack), S_OK);

    ASSERT_EQ(evalStack.size(), 2U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"b"}));
    EXPECT_TRUE(entry.editable);
    EXPECT_EQ(entry.trValue.GetPtr(), nullptr);

    EXPECT_EQ(&evalStack.back(), &operandEntry);
    EXPECT_EQ(operandEntry.identifiers, std::vector<std::string>({"a"}));
    EXPECT_TRUE(operandEntry.editable);
    EXPECT_EQ(operandEntry.trValue.GetPtr(), nullptr);
}

// -----------------------------------------------------------------------------
// The `this` expression
// -----------------------------------------------------------------------------

// The `this` handler pushes an entry that holds the `this` identifier as an editable entry, since `this` is the
// current instance of the debuggee. The handler resolves nothing, so the stack machine helpers are not called.
TEST_F(NamesHandlerTest, ThisExpressionIsPushed)
{
    std::list<EvalStackEntry> evalStack;
    m_output = "sentinel";

    ASSERT_EQ(ThisExpression(Parser::Opcode(Parser::SyntaxKind::ThisExpression), evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"this"}));
    EXPECT_TRUE(entry.editable);
    EXPECT_FALSE(entry.literal);
    EXPECT_FALSE(entry.preventBinding);
    EXPECT_EQ(entry.trValue.GetPtr(), nullptr);
    EXPECT_TRUE(entry.realDisplayTypeName.empty());
    EXPECT_TRUE(entry.trGenericTypeCache.empty());
    EXPECT_EQ(entry.setterData, nullptr);

    const NamesStub &stub = GetStub();
    EXPECT_TRUE(stub.frontValueRequests.empty());
    EXPECT_TRUE(stub.frontTypeRequests.empty());
    EXPECT_TRUE(stub.replaceInternalNamesRequests.empty());
}

// The `this` handler pushes the entry onto the front of the evaluation stack, above the operands of the expression
// that are already there, and leaves those operands unchanged.
TEST_F(NamesHandlerTest, ThisExpressionIsPushedOnTopOfTheStack)
{
    // this = a
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &operandEntry = PushIdentifier(evalStack, "a");

    ASSERT_EQ(ThisExpression(Parser::Opcode(Parser::SyntaxKind::ThisExpression), evalStack), S_OK);

    ASSERT_EQ(evalStack.size(), 2U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"this"}));
    EXPECT_TRUE(entry.editable);
    EXPECT_EQ(entry.trValue.GetPtr(), nullptr);

    EXPECT_EQ(&evalStack.back(), &operandEntry);
    EXPECT_EQ(operandEntry.identifiers, std::vector<std::string>({"a"}));
    EXPECT_TRUE(operandEntry.editable);
    EXPECT_EQ(operandEntry.trValue.GetPtr(), nullptr);
}

// -----------------------------------------------------------------------------
// Generic names
// -----------------------------------------------------------------------------

// A generic name with a value argument is pushed as an editable entry whose identifier holds the name of the generic
// name with the display name of the argument type. The exact type of the argument value is read through the value
// type interface of the value and is cached in the entry, so the call of the generic method takes its type arguments.
TEST_F(NamesHandlerTest, GenericNameWithValueArgumentIsPushed)
{
    // List<int>
    std::list<EvalStackEntry> evalStack;
    m_intType.elemType = ELEMENT_TYPE_I4;
    m_intValue.pExactType = &m_intType;
    PushValue(evalStack, m_intValue.AsValue());
    m_output = "sentinel";

    NamesStub &stub = GetStub();

    ASSERT_EQ(GenericName(Parser::Opcode(Parser::SyntaxKind::GenericName, "List", 1U), evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    // The value of the argument is requested from the stack entry, and the type is resolved through the value type
    // interface of the value, since the argument is a value.
    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "");
    EXPECT_EQ(stub.frontValueRequests.at(0).stackSize, 1U);
    EXPECT_FALSE(stub.frontValueRequests.at(0).receivesSetterData);
    EXPECT_TRUE(stub.frontTypeRequests.empty());
    EXPECT_EQ(m_intValue.getExactTypeCalls, 1U);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"List<int>"}));
    ASSERT_EQ(entry.trGenericTypeCache.size(), 1U);
    EXPECT_EQ(entry.trGenericTypeCache.at(0).GetPtr(), static_cast<ICorDebugType *>(&m_intType));
    EXPECT_TRUE(entry.editable);
    EXPECT_FALSE(entry.literal);
    EXPECT_FALSE(entry.preventBinding);
    EXPECT_EQ(entry.trValue.GetPtr(), nullptr);
    EXPECT_TRUE(entry.realDisplayTypeName.empty());
    EXPECT_EQ(entry.setterData, nullptr);

    // The entry of the argument is popped and its value is released, while the entry of the generic name keeps the
    // type of the argument until the entry is removed from the stack.
    EXPECT_EQ(m_intValue.m_refCount, 1U);
    EXPECT_EQ(m_intType.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(m_intType.m_refCount, 1U);
}

// The generic type arguments are collected back to front, since the front stack entry holds the last argument. The
// identifier holds the type names in the source order, while the cached types stay back to front, since the method
// call reverses them to the source order.
TEST_F(NamesHandlerTest, GenericNameWithTwoValueArgumentsKeepsSourceOrder)
{
    // Dictionary<int, string>
    std::list<EvalStackEntry> evalStack;
    m_intType.elemType = ELEMENT_TYPE_I4;
    m_stringType.elemType = ELEMENT_TYPE_STRING;
    m_intValue.pExactType = &m_intType;
    m_stringValue.pExactType = &m_stringType;
    PushValue(evalStack, m_intValue.AsValue());
    PushValue(evalStack, m_stringValue.AsValue());

    NamesStub &stub = GetStub();

    ASSERT_EQ(GenericName(Parser::Opcode(Parser::SyntaxKind::GenericName, "Dictionary", 2U), evalStack), S_OK);

    // The arguments are requested one by one, and the stack shrinks after every collected argument.
    ASSERT_EQ(stub.frontValueRequests.size(), 2U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "");
    EXPECT_EQ(stub.frontValueRequests.at(0).stackSize, 2U);
    EXPECT_EQ(stub.frontValueRequests.at(1).identifier, "");
    EXPECT_EQ(stub.frontValueRequests.at(1).stackSize, 1U);
    EXPECT_EQ(m_intValue.getExactTypeCalls, 1U);
    EXPECT_EQ(m_stringValue.getExactTypeCalls, 1U);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"Dictionary<int,string>"}));
    ASSERT_EQ(entry.trGenericTypeCache.size(), 2U);
    EXPECT_EQ(entry.trGenericTypeCache.at(0).GetPtr(), static_cast<ICorDebugType *>(&m_stringType));
    EXPECT_EQ(entry.trGenericTypeCache.at(1).GetPtr(), static_cast<ICorDebugType *>(&m_intType));
    EXPECT_TRUE(entry.editable);

    EXPECT_EQ(m_intValue.m_refCount, 1U);
    EXPECT_EQ(m_stringValue.m_refCount, 1U);
    evalStack.clear();
    EXPECT_EQ(m_intType.m_refCount, 1U);
    EXPECT_EQ(m_stringType.m_refCount, 1U);
}

// A generic type argument that is a type name is resolved through the type lookup of the stack machine helper, since
// the stack entry of a type holds no value.
TEST_F(NamesHandlerTest, GenericNameWithTypeArgumentIsPushed)
{
    // List<T>, where the stack entry of `T` holds only the identifier.
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "T");
    m_argumentType.elemType = ELEMENT_TYPE_R8;
    SetEntryType("T", &m_argumentType);
    m_output = "sentinel";

    NamesStub &stub = GetStub();

    ASSERT_EQ(GenericName(Parser::Opcode(Parser::SyntaxKind::GenericName, "List", 1U), evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    // The value lookup fails, since the argument is a type rather than a value, so the type lookup is used instead.
    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "T");
    EXPECT_EQ(stub.frontValueRequests.at(0).stackSize, 1U);
    ASSERT_EQ(stub.frontTypeRequests.size(), 1U);
    EXPECT_EQ(stub.frontTypeRequests.at(0).identifier, "T");
    EXPECT_EQ(stub.frontTypeRequests.at(0).stackSize, 1U);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"List<double>"}));
    ASSERT_EQ(entry.trGenericTypeCache.size(), 1U);
    EXPECT_EQ(entry.trGenericTypeCache.at(0).GetPtr(), static_cast<ICorDebugType *>(&m_argumentType));
    EXPECT_TRUE(entry.editable);

    EXPECT_EQ(m_argumentType.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(m_argumentType.m_refCount, 1U);
}

// A generic name with a value argument and a type argument: the value of the first argument is read through the value
// type interface of the value, while the type of the second argument is resolved through the stack machine helper,
// since the stack entry of a type holds no value.
TEST_F(NamesHandlerTest, GenericNameWithValueAndTypeArgumentsIsPushed)
{
    // Dictionary<int, Ns.MyType>
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType classType;
    SetUpTypeClass(classType, typeClass, metadataImport.AddTypeDef(W("Ns.MyType")), module, metadataImport);

    std::list<EvalStackEntry> evalStack;
    m_intType.elemType = ELEMENT_TYPE_I4;
    m_intValue.pExactType = &m_intType;
    PushValue(evalStack, m_intValue.AsValue());
    PushIdentifier(evalStack, "T");
    SetEntryType("T", &classType);

    NamesStub &stub = GetStub();

    ASSERT_EQ(GenericName(Parser::Opcode(Parser::SyntaxKind::GenericName, "Dictionary", 2U), evalStack), S_OK);

    // The arguments are collected back to front, so the type argument is requested first and the value argument after
    // the entry of the type argument is popped.
    ASSERT_EQ(stub.frontValueRequests.size(), 2U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "T");
    EXPECT_EQ(stub.frontValueRequests.at(0).stackSize, 2U);
    EXPECT_EQ(stub.frontValueRequests.at(1).identifier, "");
    EXPECT_EQ(stub.frontValueRequests.at(1).stackSize, 1U);
    ASSERT_EQ(stub.frontTypeRequests.size(), 1U);
    EXPECT_EQ(stub.frontTypeRequests.at(0).identifier, "T");
    EXPECT_EQ(stub.frontTypeRequests.at(0).stackSize, 2U);
    EXPECT_EQ(m_intValue.getExactTypeCalls, 1U);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"Dictionary<int,Ns.MyType>"}));
    ASSERT_EQ(entry.trGenericTypeCache.size(), 2U);
    EXPECT_EQ(entry.trGenericTypeCache.at(0).GetPtr(), static_cast<ICorDebugType *>(&classType));
    EXPECT_EQ(entry.trGenericTypeCache.at(1).GetPtr(), static_cast<ICorDebugType *>(&m_intType));

    evalStack.clear();
    EXPECT_EQ(classType.m_refCount, 1U);
    EXPECT_EQ(m_intType.m_refCount, 1U);
}

// A generic type argument that is a class type is named through the real metadata helpers: the display type name of
// the argument comes from the metadata of the module that declares the class.
TEST_F(NamesHandlerTest, GenericNameWithClassTypeArgumentIsPushed)
{
    // List<Ns.MyType>
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType classType;
    SetUpTypeClass(classType, typeClass, metadataImport.AddTypeDef(W("Ns.MyType")), module, metadataImport);

    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "T");
    SetEntryType("T", &classType);
    m_output = "sentinel";

    ASSERT_EQ(GenericName(Parser::Opcode(Parser::SyntaxKind::GenericName, "List", 1U), evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"List<Ns.MyType>"}));
    ASSERT_EQ(entry.trGenericTypeCache.size(), 1U);
    EXPECT_EQ(entry.trGenericTypeCache.at(0).GetPtr(), static_cast<ICorDebugType *>(&classType));

    EXPECT_EQ(classType.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(classType.m_refCount, 1U);
}

// The generic name handler pushes the entry onto the front of the evaluation stack, above the operands of the
// expression that are already there, and leaves those operands unchanged.
TEST_F(NamesHandlerTest, GenericNameIsPushedOnTopOfTheStack)
{
    // a + List<int>
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &operandEntry = PushIdentifier(evalStack, "a");
    m_intType.elemType = ELEMENT_TYPE_I4;
    m_intValue.pExactType = &m_intType;
    PushValue(evalStack, m_intValue.AsValue());

    ASSERT_EQ(GenericName(Parser::Opcode(Parser::SyntaxKind::GenericName, "List", 1U), evalStack), S_OK);

    ASSERT_EQ(evalStack.size(), 2U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"List<int>"}));
    ASSERT_EQ(entry.trGenericTypeCache.size(), 1U);
    EXPECT_EQ(entry.trGenericTypeCache.at(0).GetPtr(), static_cast<ICorDebugType *>(&m_intType));

    EXPECT_EQ(&evalStack.back(), &operandEntry);
    EXPECT_EQ(operandEntry.identifiers, std::vector<std::string>({"a"}));
    EXPECT_TRUE(operandEntry.editable);
    EXPECT_EQ(operandEntry.trValue.GetPtr(), nullptr);
    EXPECT_TRUE(operandEntry.trGenericTypeCache.empty());
}

// A generic name fails when the value of an argument has no value type interface, since the exact type of the
// argument cannot be read. The argument entry is not popped and no entry is pushed, since the name is not built.
TEST_F(NamesHandlerTest, GenericNameValueTypeInterfaceFailureFails)
{
    // List<int>, where the value of the argument has no value type interface
    std::list<EvalStackEntry> evalStack;
    m_intValue.supportValue2 = false;
    PushValue(evalStack, m_intValue.AsValue());

    NamesStub &stub = GetStub();

    EXPECT_EQ(GenericName(Parser::Opcode(Parser::SyntaxKind::GenericName, "List", 1U), evalStack), E_NOINTERFACE);

    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    EXPECT_TRUE(stub.frontTypeRequests.empty());
    EXPECT_EQ(m_intValue.getExactTypeCalls, 0U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), m_intValue.AsValue());
    EXPECT_TRUE(evalStack.front().trGenericTypeCache.empty());

    EXPECT_EQ(m_intValue.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(m_intValue.m_refCount, 1U);
}

// A generic name fails when an argument after a collected one cannot be resolved: the entry of the collected argument
// is already popped from the stack and its type is released, while the entries of the remaining arguments stay on the
// stack.
TEST_F(NamesHandlerTest, GenericNameLaterArgumentFailureFails)
{
    // Dictionary<T, int>, where the value of `int` has no value type interface
    std::list<EvalStackEntry> evalStack;
    m_intType.elemType = ELEMENT_TYPE_I4;
    m_intValue.pExactType = &m_intType;
    m_intValue.supportValue2 = false;
    PushValue(evalStack, m_intValue.AsValue());
    PushIdentifier(evalStack, "T");
    m_argumentType.elemType = ELEMENT_TYPE_R8;
    SetEntryType("T", &m_argumentType);

    NamesStub &stub = GetStub();

    EXPECT_EQ(GenericName(Parser::Opcode(Parser::SyntaxKind::GenericName, "Dictionary", 2U), evalStack), E_NOINTERFACE);

    // The type argument is collected first, then the value argument fails its value type interface request.
    ASSERT_EQ(stub.frontValueRequests.size(), 2U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "T");
    EXPECT_EQ(stub.frontValueRequests.at(0).stackSize, 2U);
    EXPECT_EQ(stub.frontValueRequests.at(1).identifier, "");
    EXPECT_EQ(stub.frontValueRequests.at(1).stackSize, 1U);
    ASSERT_EQ(stub.frontTypeRequests.size(), 1U);
    EXPECT_EQ(stub.frontTypeRequests.at(0).identifier, "T");
    EXPECT_EQ(stub.frontTypeRequests.at(0).stackSize, 2U);

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), m_intValue.AsValue());

    // The type of the collected argument is released with the failure.
    EXPECT_EQ(m_argumentType.m_refCount, 1U);
    EXPECT_EQ(m_intValue.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(m_intValue.m_refCount, 1U);
}

// A generic name fails when the exact type of an argument value cannot be read, and the argument entry is not popped.
TEST_F(NamesHandlerTest, GenericNameExactTypeFailureFails)
{
    // List<int>, where the exact type of the value cannot be read
    std::list<EvalStackEntry> evalStack;
    m_intType.elemType = ELEMENT_TYPE_I4;
    m_intValue.pExactType = &m_intType;
    m_intValue.getExactTypeResult = E_UNEXPECTED;
    PushValue(evalStack, m_intValue.AsValue());

    NamesStub &stub = GetStub();

    EXPECT_EQ(GenericName(Parser::Opcode(Parser::SyntaxKind::GenericName, "List", 1U), evalStack), E_UNEXPECTED);

    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    EXPECT_TRUE(stub.frontTypeRequests.empty());
    EXPECT_EQ(m_intValue.getExactTypeCalls, 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), m_intValue.AsValue());
    EXPECT_EQ(m_intType.m_refCount, 1U);
}

// A generic name fails when the type of a type argument cannot be resolved, and the message of the type lookup is
// reported to the caller. The argument entry is not popped and no entry is pushed.
TEST_F(NamesHandlerTest, GenericNameArgumentTypeFailureFails)
{
    // List<T>, where the type of `T` cannot be resolved
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "T");
    m_output = "sentinel";

    NamesStub &stub = GetStub();
    stub.frontValueMessage = "error: The name 'T' does not exist in the current context";
    stub.frontTypeMessage = "error: The type or namespace name 'T' couldn't be found";

    EXPECT_EQ(GenericName(Parser::Opcode(Parser::SyntaxKind::GenericName, "List", 1U), evalStack), E_FAIL);
    EXPECT_EQ(m_output, stub.frontTypeMessage);

    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    ASSERT_EQ(stub.frontTypeRequests.size(), 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"T"}));
    EXPECT_TRUE(evalStack.front().trGenericTypeCache.empty());
}

// A generic name fails when the lookup of a type argument fails, and the result of the lookup is reported to the
// caller unchanged, so the handler does not replace the failure code with a generic one. The argument entry is not
// popped and no entry is pushed.
TEST_F(NamesHandlerTest, GenericNameArgumentTypeLookupFailureIsPropagated)
{
    // List<T>, where the lookup of the type of `T` fails
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "T");
    SetEntryType("T", nullptr, E_INVALIDARG);
    m_output = "sentinel";

    NamesStub &stub = GetStub();
    stub.frontTypeMessage = "error: The type or namespace name 'T' couldn't be found";

    EXPECT_EQ(GenericName(Parser::Opcode(Parser::SyntaxKind::GenericName, "List", 1U), evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, stub.frontTypeMessage);

    ASSERT_EQ(stub.frontTypeRequests.size(), 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"T"}));
    EXPECT_TRUE(evalStack.front().trGenericTypeCache.empty());
}

// A generic name fails when the display name of an argument type cannot be read. The collected arguments are already
// popped from the stack and their types are released, while the entry of the generic name is not pushed, since the
// identifier cannot be built.
TEST_F(NamesHandlerTest, GenericNameDisplayTypeNameFailureFails)
{
    // List<T>, where the element type of the type of `T` cannot be read
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "T");
    m_argumentType.elemType = ELEMENT_TYPE_I4;
    m_argumentType.getTypeResult = E_FAIL;
    SetEntryType("T", &m_argumentType);
    m_output = "sentinel";

    EXPECT_EQ(GenericName(Parser::Opcode(Parser::SyntaxKind::GenericName, "List", 1U), evalStack), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");

    EXPECT_TRUE(evalStack.empty());
    EXPECT_EQ(m_argumentType.m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// Member binding
// -----------------------------------------------------------------------------

// A member binding resolves the object value and checks it for a null reference. For a non-null object, the entry of
// the object holds the resolved value and the identifier of the member, with the setter data of the entry, while the
// entry of the member name is removed from the stack.
TEST_F(NamesHandlerTest, MemberBindingResolvesTheObject)
{
    // a?.b
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &objectEntry = PushIdentifier(evalStack, "a");
    objectEntry.realDisplayTypeName = "Ns.OldType";
    PushIdentifier(evalStack, "b");
    m_output = "sentinel";

    NamesStub &stub = GetStub();
    SetEntryValue("a", m_objectValue.AsValue(), &m_setterFunction);

    ASSERT_EQ(MemberBinding(Parser::Opcode(Parser::SyntaxKind::MemberBindingExpression), evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    // The object value is requested through the stack machine helper, with the setter data of the entry, after the
    // entry of the member name is removed from the stack.
    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "a");
    EXPECT_EQ(stub.frontValueRequests.at(0).stackSize, 1U);
    EXPECT_TRUE(stub.frontValueRequests.at(0).receivesSetterData);
    EXPECT_TRUE(stub.frontTypeRequests.empty());
    EXPECT_EQ(m_objectValue.isNullCalls, 1U);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(&entry, &objectEntry);
    EXPECT_EQ(entry.trValue.GetPtr(), m_objectValue.AsValue());
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"b"}));
    EXPECT_TRUE(entry.realDisplayTypeName.empty());
    EXPECT_FALSE(entry.preventBinding);
    EXPECT_TRUE(entry.editable);
    EXPECT_FALSE(entry.literal);
    ASSERT_NE(entry.setterData, nullptr);
    EXPECT_EQ(entry.setterData->trThisValue.GetPtr(), m_objectValue.AsValue());
    EXPECT_EQ(entry.setterData->trSetterFunction.GetPtr(), static_cast<ICorDebugFunction *>(&m_setterFunction));

    // The entry keeps the value and the setter data, so the references are released with the stack entry.
    EXPECT_EQ(m_objectValue.m_refCount, 3U);
    EXPECT_EQ(m_setterFunction.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(m_objectValue.m_refCount, 1U);
    EXPECT_EQ(m_setterFunction.m_refCount, 1U);
}

// The object of a member binding may already hold the resolved value of the operand (for example the result of a
// method call), so the value of the entry itself is resolved, and the identifier of the member is bound to it.
TEST_F(NamesHandlerTest, MemberBindingOnResolvedObjectReusesTheValue)
{
    // GetObject()?.b
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &objectEntry = PushValue(evalStack, m_objectValue.AsValue());
    PushIdentifier(evalStack, "b");
    m_output = "sentinel";

    NamesStub &stub = GetStub();

    ASSERT_EQ(MemberBinding(Parser::Opcode(Parser::SyntaxKind::MemberBindingExpression), evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    // The value is requested from the stack entry itself, since the entry of the object holds no identifier.
    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "");
    EXPECT_EQ(stub.frontValueRequests.at(0).stackSize, 1U);
    EXPECT_TRUE(stub.frontValueRequests.at(0).receivesSetterData);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(&entry, &objectEntry);
    EXPECT_EQ(entry.trValue.GetPtr(), m_objectValue.AsValue());
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"b"}));
    EXPECT_FALSE(entry.editable);
    EXPECT_FALSE(entry.preventBinding);
    EXPECT_EQ(entry.setterData, nullptr);

    // The previously held value is released before the resolved value is stored, so no reference leaks.
    EXPECT_EQ(m_objectValue.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(m_objectValue.m_refCount, 1U);
}

// The identifiers of the object chain are resolved into the value of the object, so the identifier of the member
// replaces the whole identifier list of the object entry.
TEST_F(NamesHandlerTest, MemberBindingReplacesResolvedIdentifiers)
{
    // a.b?.c
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &objectEntry = PushIdentifier(evalStack, "a");
    objectEntry.identifiers.emplace_back("b");
    PushIdentifier(evalStack, "c");

    NamesStub &stub = GetStub();
    SetEntryValue("a.b", m_objectValue.AsValue());

    ASSERT_EQ(MemberBinding(Parser::Opcode(Parser::SyntaxKind::MemberBindingExpression), evalStack), S_OK);

    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "a.b");
    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(&entry, &objectEntry);
    EXPECT_EQ(entry.trValue.GetPtr(), m_objectValue.AsValue());
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"c"}));
    EXPECT_FALSE(entry.preventBinding);
}

// The generic types of the member name are moved to the entry of the object together with the identifier, so the call
// of the generic method through a conditional access keeps its type arguments.
TEST_F(NamesHandlerTest, MemberBindingKeepsGenericTypeCache)
{
    // a?.M<int>
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &objectEntry = PushIdentifier(evalStack, "a");
    AddCachedType(objectEntry, &m_leftType);
    EvalStackEntry &memberEntry = PushIdentifier(evalStack, "M<int>");
    AddCachedType(memberEntry, &m_intType);

    NamesStub &stub = GetStub();
    SetEntryValue("a", m_objectValue.AsValue());

    ASSERT_EQ(MemberBinding(Parser::Opcode(Parser::SyntaxKind::MemberBindingExpression), evalStack), S_OK);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(&entry, &objectEntry);
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"M<int>"}));
    ASSERT_EQ(entry.trGenericTypeCache.size(), 1U);
    EXPECT_EQ(entry.trGenericTypeCache.at(0).GetPtr(), static_cast<ICorDebugType *>(&m_intType));

    // Move-assignment replaces the generics that were cached for the object.
    EXPECT_EQ(m_leftType.m_refCount, 1U);
    EXPECT_EQ(m_intType.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(m_intType.m_refCount, 1U);
    EXPECT_EQ(m_objectValue.m_refCount, 1U);
}

// The generic name and the member binding of a conditional access are evaluated in the order of the stack machine:
// the generic name pushes the entry of the member name with the argument type, and the member binding moves the
// identifier and the argument type to the entry of the object.
TEST_F(NamesHandlerTest, ConditionalAccessGenericMethodKeepsTypeArguments)
{
    // a?.M<int>()
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "a");
    m_intType.elemType = ELEMENT_TYPE_I4;
    m_intValue.pExactType = &m_intType;
    PushValue(evalStack, m_intValue.AsValue());

    SetEntryValue("a", m_objectValue.AsValue());

    ASSERT_EQ(GenericName(Parser::Opcode(Parser::SyntaxKind::GenericName, "M", 1U), evalStack), S_OK);
    ASSERT_EQ(MemberBinding(Parser::Opcode(Parser::SyntaxKind::MemberBindingExpression), evalStack), S_OK);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.trValue.GetPtr(), m_objectValue.AsValue());
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"M<int>"}));
    ASSERT_EQ(entry.trGenericTypeCache.size(), 1U);
    EXPECT_EQ(entry.trGenericTypeCache.at(0).GetPtr(), static_cast<ICorDebugType *>(&m_intType));
}

// The member of a null object is not bound, so the entry of the object is marked to prevent the rest of the
// expression from binding. The identifier and the generics of the member name are dropped with its entry.
TEST_F(NamesHandlerTest, MemberBindingOfNullObjectPreventsBinding)
{
    // a?.M<int>, where the object is a null reference
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &objectEntry = PushIdentifier(evalStack, "a");
    EvalStackEntry &memberEntry = PushIdentifier(evalStack, "M<int>");
    AddCachedType(memberEntry, &m_intType);

    m_objectValue.isNull = true;
    SetEntryValue("a", m_objectValue.AsValue());

    ASSERT_EQ(MemberBinding(Parser::Opcode(Parser::SyntaxKind::MemberBindingExpression), evalStack), S_OK);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(&entry, &objectEntry);
    EXPECT_EQ(entry.trValue.GetPtr(), m_objectValue.AsValue());
    EXPECT_TRUE(entry.identifiers.empty());
    EXPECT_TRUE(entry.preventBinding);
    EXPECT_TRUE(entry.trGenericTypeCache.empty());
    EXPECT_EQ(entry.setterData, nullptr);

    EXPECT_EQ(m_intType.m_refCount, 1U);
    EXPECT_EQ(m_objectValue.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(m_objectValue.m_refCount, 1U);
}

// A member binding of an object whose binding was already prevented resolves nothing, drops the identifier of the
// member name and keeps the state of the object entry.
TEST_F(NamesHandlerTest, MemberBindingOnShortCircuitedObjectKeepsState)
{
    // a?.b?.c, where the binding of `a?.b` was prevented by a null object
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &objectEntry = PushIdentifier(evalStack, "a");
    objectEntry.preventBinding = true;
    AddCachedType(objectEntry, &m_leftType);
    EvalStackEntry &memberEntry = PushIdentifier(evalStack, "c");
    AddCachedType(memberEntry, &m_intType);

    NamesStub &stub = GetStub();

    ASSERT_EQ(MemberBinding(Parser::Opcode(Parser::SyntaxKind::MemberBindingExpression), evalStack), S_OK);

    EXPECT_TRUE(stub.frontValueRequests.empty());
    EXPECT_TRUE(stub.frontTypeRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(&entry, &objectEntry);
    EXPECT_EQ(entry.trValue.GetPtr(), nullptr);
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"a"}));
    EXPECT_TRUE(entry.preventBinding);
    ASSERT_EQ(entry.trGenericTypeCache.size(), 1U);
    EXPECT_EQ(entry.trGenericTypeCache.at(0).GetPtr(), static_cast<ICorDebugType *>(&m_leftType));

    // The generics of the dropped member name are released.
    EXPECT_EQ(m_intType.m_refCount, 1U);
    evalStack.clear();
    EXPECT_EQ(m_leftType.m_refCount, 1U);
}

// A member binding fails when the object value cannot be resolved. The result of the stack machine helper is reported
// to the caller unchanged, so the handler does not replace the failure code with a generic one, and the message of
// the helper is reported to the caller as well. The entry of the member name is removed from the stack, while the
// entry of the object is not changed, since the object value is not resolved.
TEST_F(NamesHandlerTest, MemberBindingObjectResolutionFailureFails)
{
    // a?.b, where the value of `a` cannot be resolved
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &objectEntry = PushIdentifier(evalStack, "a");
    objectEntry.realDisplayTypeName = "sentinel";
    EvalStackEntry &memberEntry = PushIdentifier(evalStack, "b");
    AddCachedType(memberEntry, &m_intType);
    m_output = "sentinel";

    NamesStub &stub = GetStub();
    SetEntryValue("a", nullptr, nullptr, E_INVALIDARG);
    stub.frontValueMessage = "error: The name 'a' does not exist in the current context";

    EXPECT_EQ(MemberBinding(Parser::Opcode(Parser::SyntaxKind::MemberBindingExpression), evalStack), E_INVALIDARG);
    EXPECT_EQ(m_output, stub.frontValueMessage);

    ASSERT_EQ(stub.frontValueRequests.size(), 1U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "a");
    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(&entry, &objectEntry);
    EXPECT_EQ(entry.trValue.GetPtr(), nullptr);
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"a"}));
    EXPECT_EQ(entry.realDisplayTypeName, "sentinel");
    EXPECT_FALSE(entry.preventBinding);
    EXPECT_EQ(entry.setterData, nullptr);

    // The generics of the dropped member name are released.
    EXPECT_EQ(m_intType.m_refCount, 1U);
}

// A member binding fails when the object value is not a reference value, since the null reference check cannot be
// done. The value and the setter data of the entry are already stored, while the member identifier is dropped.
TEST_F(NamesHandlerTest, MemberBindingReferenceInterfaceFailureFails)
{
    // a?.b, where the value of the object has no reference value interface
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "a");
    PushIdentifier(evalStack, "b");

    m_objectValue.supportReferenceValue = false;
    SetEntryValue("a", m_objectValue.AsValue(), &m_setterFunction);

    EXPECT_EQ(MemberBinding(Parser::Opcode(Parser::SyntaxKind::MemberBindingExpression), evalStack), E_NOINTERFACE);

    EXPECT_EQ(m_objectValue.isNullCalls, 0U);
    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.trValue.GetPtr(), m_objectValue.AsValue());
    EXPECT_TRUE(entry.identifiers.empty());
    EXPECT_FALSE(entry.preventBinding);
    ASSERT_NE(entry.setterData, nullptr);

    EXPECT_EQ(m_objectValue.m_refCount, 3U);
    EXPECT_EQ(m_setterFunction.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(m_objectValue.m_refCount, 1U);
    EXPECT_EQ(m_setterFunction.m_refCount, 1U);
}

// A member binding fails when the null reference check fails. The value of the entry is already stored, while the
// member identifier is dropped, since the null reference of the object is unknown.
TEST_F(NamesHandlerTest, MemberBindingNullCheckFailureFails)
{
    // a?.b, where the null reference check of the object fails
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, "a");
    PushIdentifier(evalStack, "b");

    m_objectValue.isNullResult = E_UNEXPECTED;
    SetEntryValue("a", m_objectValue.AsValue());

    EXPECT_EQ(MemberBinding(Parser::Opcode(Parser::SyntaxKind::MemberBindingExpression), evalStack), E_UNEXPECTED);

    EXPECT_EQ(m_objectValue.isNullCalls, 1U);
    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.trValue.GetPtr(), m_objectValue.AsValue());
    EXPECT_TRUE(entry.identifiers.empty());
    EXPECT_FALSE(entry.preventBinding);
    EXPECT_EQ(entry.setterData, nullptr);

    EXPECT_EQ(m_objectValue.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(m_objectValue.m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// Simple member access
// -----------------------------------------------------------------------------

// The identifier of the member name is appended to the identifiers of the left operand, and the entry of the member
// name is removed from the stack. The handler resolves nothing, so the stack machine helpers are not called.
TEST_F(NamesHandlerTest, MemberAccessAppendsTheMember)
{
    // a.b
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &objectEntry = PushIdentifier(evalStack, "a");
    AddCachedType(objectEntry, &m_leftType);
    PushIdentifier(evalStack, "b");
    m_output = "sentinel";

    NamesStub &stub = GetStub();

    ASSERT_EQ(MemberAccess(Parser::Opcode(Parser::SyntaxKind::SimpleMemberAccessExpression), evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    EXPECT_TRUE(stub.frontValueRequests.empty());
    EXPECT_TRUE(stub.frontTypeRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(&entry, &objectEntry);
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"a", "b"}));
    EXPECT_TRUE(entry.editable);
    EXPECT_FALSE(entry.literal);
    EXPECT_FALSE(entry.preventBinding);
    EXPECT_EQ(entry.trValue.GetPtr(), nullptr);
    EXPECT_EQ(entry.setterData, nullptr);

    // Move-assignment replaces the generics that were cached for the left operand, since the member name has none.
    EXPECT_TRUE(entry.trGenericTypeCache.empty());
    EXPECT_EQ(m_leftType.m_refCount, 1U);
}

// The generic types of the member name are moved to the entry of the left operand together with the identifier, so
// the call of the generic method takes its type arguments.
TEST_F(NamesHandlerTest, MemberAccessMovesGenericTypeCache)
{
    // a.M<int>
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &objectEntry = PushIdentifier(evalStack, "a");
    AddCachedType(objectEntry, &m_leftType);
    EvalStackEntry &memberEntry = PushIdentifier(evalStack, "M<int>");
    AddCachedType(memberEntry, &m_intType);

    ASSERT_EQ(MemberAccess(Parser::Opcode(Parser::SyntaxKind::SimpleMemberAccessExpression), evalStack), S_OK);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(&entry, &objectEntry);
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"a", "M<int>"}));
    ASSERT_EQ(entry.trGenericTypeCache.size(), 1U);
    EXPECT_EQ(entry.trGenericTypeCache.at(0).GetPtr(), static_cast<ICorDebugType *>(&m_intType));

    // Move-assignment replaces the generics that were cached for the left operand.
    EXPECT_EQ(m_leftType.m_refCount, 1U);
    EXPECT_EQ(m_intType.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(m_intType.m_refCount, 1U);
}

// The entry of the left operand may already hold the resolved value of the operand (for example the result of an
// object creation), so the identifier of the member name is appended to an entry without identifiers, and the value
// of the entry is kept.
TEST_F(NamesHandlerTest, MemberAccessKeepsResolvedValue)
{
    // (new Foo()).Bar
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &objectEntry = PushValue(evalStack, m_objectValue.AsValue());
    PushIdentifier(evalStack, "Bar");

    ASSERT_EQ(MemberAccess(Parser::Opcode(Parser::SyntaxKind::SimpleMemberAccessExpression), evalStack), S_OK);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(&entry, &objectEntry);
    EXPECT_EQ(entry.trValue.GetPtr(), m_objectValue.AsValue());
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"Bar"}));
    EXPECT_FALSE(entry.editable);
    EXPECT_FALSE(entry.preventBinding);

    EXPECT_EQ(m_objectValue.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(m_objectValue.m_refCount, 1U);
}

// A member access of an object whose binding was already prevented drops the identifier and the generics of the
// member name and keeps the state of the left operand entry.
TEST_F(NamesHandlerTest, MemberAccessOnShortCircuitedObjectDropsTheMember)
{
    // a?.b.c, where the binding of `a?.b` was prevented by a null object
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &objectEntry = PushIdentifier(evalStack, "a");
    objectEntry.preventBinding = true;
    AddCachedType(objectEntry, &m_leftType);
    EvalStackEntry &memberEntry = PushIdentifier(evalStack, "c");
    AddCachedType(memberEntry, &m_intType);

    NamesStub &stub = GetStub();

    ASSERT_EQ(MemberAccess(Parser::Opcode(Parser::SyntaxKind::SimpleMemberAccessExpression), evalStack), S_OK);

    EXPECT_TRUE(stub.frontValueRequests.empty());
    EXPECT_TRUE(stub.frontTypeRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(&entry, &objectEntry);
    EXPECT_EQ(entry.trValue.GetPtr(), nullptr);
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"a"}));
    EXPECT_TRUE(entry.preventBinding);
    ASSERT_EQ(entry.trGenericTypeCache.size(), 1U);
    EXPECT_EQ(entry.trGenericTypeCache.at(0).GetPtr(), static_cast<ICorDebugType *>(&m_leftType));

    // The generics of the dropped member name are released.
    EXPECT_EQ(m_intType.m_refCount, 1U);
    evalStack.clear();
    EXPECT_EQ(m_leftType.m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// Qualified names
// -----------------------------------------------------------------------------

// The qualified name handler works the same way as the simple member access handler: the identifier of the name is
// appended to the identifiers of the qualifier, and the entry of the name is removed from the stack.
TEST_F(NamesHandlerTest, QualifiedNameAppendsTheName)
{
    // System.Collections
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &qualifierEntry = PushIdentifier(evalStack, "System");
    PushIdentifier(evalStack, "Collections");
    m_output = "sentinel";

    NamesStub &stub = GetStub();

    ASSERT_EQ(QualifiedName(Parser::Opcode(Parser::SyntaxKind::QualifiedName), evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    EXPECT_TRUE(stub.frontValueRequests.empty());
    EXPECT_TRUE(stub.frontTypeRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(&entry, &qualifierEntry);
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"System", "Collections"}));
    EXPECT_TRUE(entry.editable);
    EXPECT_FALSE(entry.literal);
    EXPECT_FALSE(entry.preventBinding);
    EXPECT_EQ(entry.trValue.GetPtr(), nullptr);
}

// The generic types of the name are moved to the entry of the qualifier together with the identifier, the same way as
// for a simple member access.
TEST_F(NamesHandlerTest, QualifiedNameMovesGenericTypeCache)
{
    // Ns.List<int>
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &qualifierEntry = PushIdentifier(evalStack, "Ns");
    AddCachedType(qualifierEntry, &m_leftType);
    EvalStackEntry &nameEntry = PushIdentifier(evalStack, "List<int>");
    AddCachedType(nameEntry, &m_intType);

    ASSERT_EQ(QualifiedName(Parser::Opcode(Parser::SyntaxKind::QualifiedName), evalStack), S_OK);

    ASSERT_EQ(evalStack.size(), 1U);
    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(&entry, &qualifierEntry);
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"Ns", "List<int>"}));
    ASSERT_EQ(entry.trGenericTypeCache.size(), 1U);
    EXPECT_EQ(entry.trGenericTypeCache.at(0).GetPtr(), static_cast<ICorDebugType *>(&m_intType));

    EXPECT_EQ(m_leftType.m_refCount, 1U);
    EXPECT_EQ(m_intType.m_refCount, 2U);
    evalStack.clear();
    EXPECT_EQ(m_intType.m_refCount, 1U);
}

} // unnamed namespace
