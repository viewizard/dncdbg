// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Stack machine helpers (src/debugger/evaluation/stackmachine/internal_helpers.cpp): the reset of an evaluation stack
// entry, the resolution of the front stack entry into a value or into a type, the argument data of a value, the real
// value of a value, the call of a conversion operator and the replacement and restoration of the internal names.
//
// The stack machine evaluates an expression by keeping the operands on the evaluation stack and letting the handler of
// every syntax kind consume them. The helpers that the handlers share resolve the front stack entry: the value is
// looked up through the eval resolver and, when the current frame imports the type of the name, the identifiers are
// tried with the display names of the imported types, while the type is looked up through the resolver only. A
// resolution that fails leaves the entry untouched and reports the name in the output of the evaluation. The reset of
// an entry clears its state and releases the references that the entry holds, and it clears the flag of a literal
// entry unless the reset is asked to keep the flag. The argument data helper reads the element type and the metadata
// name of a value, the real value helper dereferences and unboxes a value, keeping the reference of a class or of a
// string, and the conversion operator helper walks the methods of a value, picks the static conversion operator with
// the matching signature and calls it. The internal names of the expression are replaced with temporary names before
// the C# syntax analysis and restored afterwards.
//
// The eval resolver, the evaluation debug info helpers, the evaluation exec helpers, the evaluation value helpers and
// the walkers that the helpers call are replaced by the doubles of internal_helpers_test_stub.cpp (see
// internal_helpers_test_util.h), and the types, the functions and the threads of the debuggee are served by the
// doubles of unit-tests/metadata/helpers_test_util.h. The metadata helpers and the internal name replacement are the
// real ones, so the tests check the real metadata names and the real text of the expressions. The tests check which
// layers the helpers called, with which arguments and in which order, what the helpers reported, and which references
// to the values and to the types of the debuggee they released.

#include "debugger/evaluation/stackmachine/internal_helpers.h"
#include "debuginfo/pdb.h"
#include "unit-tests/debugger/evaluation/stackmachine/internal_helpers_test_util.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include <array>
#include <gtest/gtest.h>
#include <list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

namespace EvalStackMachine = DNCDbg::EvalStackMachine;
namespace PDB = DNCDbg::PDB;

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::SigElementType;
using DNCDbg::ToRelease;
using DNCDbg::EvalStackMachine::EvalData;
using DNCDbg::EvalStackMachine::EvalStackEntry;

using StackMachineHelpersTestUtil::FakeValue;
using StackMachineHelpersTestUtil::GetStub;
using StackMachineHelpersTestUtil::StackMachineHelpersStub;

using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeFunction;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeThread;
using MetadataTestUtil::FakeType;

// Wires a class or a value type to the fake class, module and metadata import that declare it: the type reports the
// class, the class reports the type definition token `typeDef` and the declaring module `module`, and the module
// reports the metadata import that declares the type, so the metadata helpers resolve the metadata name of the type.
void SetUpTypeClass(FakeType &type, FakeClass &typeClass, mdTypeDef typeDef, FakeModule &module,
                    IMetaDataImport &metadataImport)
{
    type.pClass = &typeClass;
    typeClass.token = typeDef;
    typeClass.pModule = &module;
    module.pMetaDataImport = &metadataImport;
}

// The fixture of the stack machine helper tests. The fixture wires the thread and the evaluation data into the helper
// calls, keeps the output of the evaluation, and prepares the values, the types and the functions that the helpers
// read.
class StackMachineHelpersTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = StackMachineHelpersStub{};
        m_ed.pThread = &m_thread;
        m_ed.frameLevel = FrameLevel(2);
        m_ed.specifier = FormatSpecifier::HexadecimalInteger;
    }

    void TearDown() override
    {
        GetStub() = StackMachineHelpersStub{};
    }

    // Pushes an entry that holds the identifiers, the way the name handlers fill the entries of an expression. The
    // entry of a variable is editable, since the value of the variable can be changed, while the entry of a value (a
    // literal or the result of an expression) is not.
    static EvalStackEntry &PushIdentifier(std::list<EvalStackEntry> &evalStack, std::vector<std::string> identifiers,
                                          bool editable = true)
    {
        EvalStackEntry &entry = evalStack.emplace_front();
        entry.identifiers = std::move(identifiers);
        entry.editable = editable;
        return entry;
    }

    // Pushes an entry that holds the value of an operand, the way the literal handlers push the value of a literal.
    // The entry takes its own reference to the value.
    static EvalStackEntry &PushValue(std::list<EvalStackEntry> &evalStack, ICorDebugValue *pValue)
    {
        EvalStackEntry &entry = evalStack.emplace_front();
        pValue->AddRef();
        entry.trValue = pValue;
        return entry;
    }

    // Adds a resolution that reports the value and the metadata name to the results of the resolver, in call order.
    void ResolveValue(ICorDebugValue *pValue, const std::string &realDisplayTypeName = std::string(),
                      ICorDebugFunction *pSetterFunction = nullptr)
    {
        StackMachineHelpersStub::Resolution resolution;
        resolution.pValue = pValue;
        resolution.realDisplayTypeName = realDisplayTypeName;
        resolution.pSetterFunction = pSetterFunction;
        GetStub().resolutions.push_back(std::move(resolution));
    }

    // Adds a resolution that reports the type to the results of the resolver, in call order. The optional value
    // models a name that the resolver resolved into a value along with the type.
    void ResolveType(ICorDebugType *pType, ICorDebugValue *pValue = nullptr)
    {
        StackMachineHelpersStub::Resolution resolution;
        resolution.pType = pType;
        resolution.pValue = pValue;
        GetStub().resolutions.push_back(std::move(resolution));
    }

    // Adds a resolution that fails with the given result to the results of the resolver, in call order.
    void FailResolve(HRESULT hr)
    {
        StackMachineHelpersStub::Resolution resolution;
        resolution.hr = hr;
        GetStub().resolutions.push_back(resolution);
    }

    // Adds the method that the walk of methods offers to the callback.
    void AddMethod(bool isStatic, std::string methodName, SigElementType returnElementType,
                   std::vector<SigElementType> methodArgs, ICorDebugFunction *pFunction)
    {
        StackMachineHelpersStub::Method method;
        method.isStatic = isStatic;
        method.methodName = std::move(methodName);
        method.returnElementType = std::move(returnElementType);
        method.methodArgs = std::move(methodArgs);
        method.pFunction = pFunction;
        GetStub().methods.push_back(std::move(method));
    }

    // Configures the value that DereferenceAndUnboxValue() reports for the value, or the result that the request
    // fails with.
    void SetDereference(ICorDebugValue *pValue, ICorDebugValue *pRealValue, HRESULT hr = S_OK)
    {
        GetStub().dereferences[pValue] = StackMachineHelpersStub::Dereference{pRealValue, hr};
    }

    // Wires the argument value of a conversion operator call to the metadata of the class Ns.Source, so the argument
    // data of the value names the class.
    void SetUpConversionArgument()
    {
        m_classType.elemType = ELEMENT_TYPE_CLASS;
        SetUpTypeClass(m_classType, m_typeClass, m_metadataImport.AddTypeDef(W("Ns.Source")), m_module,
                       m_metadataImport);
        m_argumentValue.elemType = ELEMENT_TYPE_CLASS;
        m_argumentValue.pExactType = &m_classType;
    }

    // Calls GetFrontStackEntryValue() for the front stack entry of the evaluation stack.
    [[nodiscard]] HRESULT FrontValue(std::list<EvalStackEntry> &evalStack, ICorDebugValue **ppResultValue,
                                     std::unique_ptr<DNCDbg::Walkers::SetterData> *pResultSetterData = nullptr)
    {
        return EvalStackMachine::GetFrontStackEntryValue(evalStack, m_ed, ppResultValue, pResultSetterData, m_output);
    }

    // Calls GetFrontStackEntryType() for the front stack entry of the evaluation stack.
    [[nodiscard]] HRESULT FrontType(std::list<EvalStackEntry> &evalStack, ICorDebugType **ppResultType)
    {
        return EvalStackMachine::GetFrontStackEntryType(evalStack, m_ed, ppResultType, m_output);
    }

    // Calls GetArgData() for the value.
    [[nodiscard]] static HRESULT ArgData(ICorDebugValue *pValue, std::string &metadataTypeName,
                                         CorElementType &elemType)
    {
        return EvalStackMachine::GetArgData(pValue, metadataTypeName, elemType);
    }

    // Calls GetRealValueWithType() for the value.
    [[nodiscard]] HRESULT RealValue(ICorDebugValue *pValue, ICorDebugValue **ppResultValue,
                                    CorElementType *pElemType = nullptr)
    {
        return EvalStackMachine::GetRealValueWithType(pValue, ppResultValue, pElemType);
    }

    // Calls the overload of CallCastOperator() that takes the element type and the metadata name of the target type.
    [[nodiscard]] HRESULT CallCast(std::string_view opName, ICorDebugValue *pValue, CorElementType elemRetType,
                                   std::string_view typeRetName, ICorDebugValue *pTypeValue,
                                   ICorDebugValue **ppResultValue)
    {
        return EvalStackMachine::CallCastOperator(opName, pValue, elemRetType, typeRetName, pTypeValue, ppResultValue,
                                                  m_ed);
    }

    // Calls the overload of CallCastOperator() that takes the value of the target type.
    [[nodiscard]] HRESULT CallCast(std::string_view opName, ICorDebugValue *pValue, ICorDebugValue *pTypeRetValue,
                                   ICorDebugValue *pTypeValue, ICorDebugValue **ppResultValue)
    {
        return EvalStackMachine::CallCastOperator(opName, pValue, pTypeRetValue, pTypeValue, ppResultValue, m_ed);
    }

  public:

    // The thread and the evaluation data of the helper calls, and the output of the evaluation.
    FakeThread m_thread;
    EvalData m_ed;
    std::string m_output;

    // The values that the helper calls read: the value of a stack entry, the value of the evaluation that is used as
    // `this`, the value that a resolution reports, the real value of a dereferenced value and the value of a
    // conversion argument.
    FakeValue m_value;
    FakeValue m_forcedThisValue;
    FakeValue m_resolvedValue;
    FakeValue m_realValue;
    FakeValue m_argumentValue;

    // The types that the helper calls read: the element type of an array, the class type of a value, the array type of
    // a value and the type that a resolution reports.
    FakeType m_intType;
    FakeType m_classType;
    FakeType m_arrayType;
    FakeType m_resolvedType;

    // The function that a walk of methods offers and the setter function of the setter data of a resolution.
    FakeFunction m_function;
    FakeFunction m_setterFunction;

    // The metadata of the class that the conversion operator tests convert: the class of the argument value.
    FakeMetaDataImport m_metadataImport;
    FakeModule m_module;
    FakeClass m_typeClass;
};

// -----------------------------------------------------------------------------
// The reset of a stack entry
// -----------------------------------------------------------------------------

// The reset of an entry clears every field of the entry and releases the references that the entry holds to the value,
// to the generic type and to the setter data, which releases the value that the setter data holds.
TEST_F(StackMachineHelpersTest, ResetEntryClearsTheEntry)
{
    EvalStackEntry entry;
    entry.identifiers = {"a", "b"};
    m_resolvedValue.AddRef();
    entry.trValue = m_resolvedValue.AsValue();
    entry.realDisplayTypeName = "Ns.Type";
    m_resolvedType.AddRef();
    entry.trGenericTypeCache.emplace_back(&m_resolvedType);
    entry.preventBinding = true;
    entry.literal = true;
    entry.editable = true;
    entry.setterData = std::make_unique<DNCDbg::Walkers::SetterData>(m_value.AsValue(), nullptr, &m_setterFunction);

    entry.ResetEntry();

    EXPECT_TRUE(entry.identifiers.empty());
    EXPECT_EQ(entry.trValue.GetPtr(), nullptr);
    EXPECT_TRUE(entry.realDisplayTypeName.empty());
    EXPECT_TRUE(entry.trGenericTypeCache.empty());
    EXPECT_FALSE(entry.preventBinding);
    EXPECT_FALSE(entry.literal);
    EXPECT_FALSE(entry.editable);
    EXPECT_EQ(entry.setterData, nullptr);

    // The entry released the references that it held: the test keeps its own references to the value and to the type,
    // and the released setter data released the value that it held.
    EXPECT_EQ(m_resolvedValue.m_refCount, 1U);
    EXPECT_EQ(m_resolvedType.m_refCount, 1U);
    EXPECT_EQ(m_value.m_refCount, 1U);
}

// A reset that keeps the literal flag clears every other field of the entry: the handlers reuse the entry of a literal
// operand, whose literal flag must survive the reset.
TEST_F(StackMachineHelpersTest, ResetEntryKeepsTheLiteralFlag)
{
    EvalStackEntry entry;
    entry.identifiers = {"a"};
    m_resolvedValue.AddRef();
    entry.trValue = m_resolvedValue.AsValue();
    entry.realDisplayTypeName = "Ns.Type";
    entry.preventBinding = true;
    entry.literal = true;
    entry.editable = true;

    entry.ResetEntry(EvalStackEntry::ResetLiteralStatus::No);

    EXPECT_TRUE(entry.identifiers.empty());
    EXPECT_EQ(entry.trValue.GetPtr(), nullptr);
    EXPECT_TRUE(entry.realDisplayTypeName.empty());
    EXPECT_FALSE(entry.preventBinding);
    EXPECT_TRUE(entry.literal);
    EXPECT_FALSE(entry.editable);

    // The entry released the reference to the value that it held, and the test keeps its own.
    EXPECT_EQ(m_resolvedValue.m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// The value of the front stack entry
// -----------------------------------------------------------------------------

// The identifiers of the front stack entry are resolved into a value: the helper reports the value of the resolution,
// stores the real display type name in the entry and leaves the output of the evaluation untouched.
TEST_F(StackMachineHelpersTest, FrontValueResolvesTheIdentifiers)
{
    // a.b
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, {"a", "b"});
    ResolveValue(m_resolvedValue.AsValue(), "Ns.Type");
    m_output = "sentinel";

    ToRelease<ICorDebugValue> trValue;
    ASSERT_EQ(FrontValue(evalStack, &trValue), S_OK);
    EXPECT_EQ(trValue.GetPtr(), m_resolvedValue.AsValue());
    EXPECT_EQ(m_output, "sentinel");

    const EvalStackEntry &entry = evalStack.front();
    EXPECT_EQ(entry.realDisplayTypeName, "Ns.Type");
    EXPECT_EQ(entry.identifiers, std::vector<std::string>({"a", "b"}));
    EXPECT_TRUE(entry.editable);
    EXPECT_FALSE(entry.literal);

    const StackMachineHelpersStub &stub = GetStub();
    ASSERT_EQ(stub.resolveRequests.size(), 1U);
    const StackMachineHelpersStub::ResolveRequest &request = stub.resolveRequests.at(0);
    EXPECT_EQ(request.pThread, static_cast<ICorDebugThread *>(&m_thread));
    EXPECT_EQ(request.frameLevel, m_ed.frameLevel);
    EXPECT_EQ(request.specifier, FormatSpecifier::HexadecimalInteger);
    EXPECT_EQ(request.pForcedThisValue, nullptr);
    EXPECT_EQ(request.pInputSetterData, nullptr);
    EXPECT_EQ(request.identifiers, std::vector<std::string>({"a", "b"}));
    EXPECT_TRUE(request.receivesValue);
    EXPECT_TRUE(request.receivesRealDisplayTypeName);
    EXPECT_FALSE(request.receivesSetterData);
    EXPECT_FALSE(request.receivesType);
    EXPECT_TRUE(stub.importsRequests.empty());

    // The helper returns the reference that the resolution reported, and the test keeps its own.
    EXPECT_EQ(m_resolvedValue.m_refCount, 2U);
    trValue.Free();
    EXPECT_EQ(m_resolvedValue.m_refCount, 1U);
}

// An entry that holds the value of an operand (a literal or the result of an expression) is resolved without any
// identifier: the resolution reports the value of the entry itself.
TEST_F(StackMachineHelpersTest, FrontValueResolvesTheValueOfTheEntry)
{
    std::list<EvalStackEntry> evalStack;
    PushValue(evalStack, m_value.AsValue());
    ResolveValue(m_resolvedValue.AsValue());

    ToRelease<ICorDebugValue> trValue;
    ASSERT_EQ(FrontValue(evalStack, &trValue), S_OK);
    EXPECT_EQ(trValue.GetPtr(), m_resolvedValue.AsValue());

    const StackMachineHelpersStub &stub = GetStub();
    ASSERT_EQ(stub.resolveRequests.size(), 1U);
    EXPECT_EQ(stub.resolveRequests.at(0).pForcedThisValue, m_value.AsValue());
    EXPECT_TRUE(stub.resolveRequests.at(0).identifiers.empty());
    EXPECT_TRUE(stub.importsRequests.empty());
}

// The identifiers of an entry that holds a value belong to that value, so the resolution starts from the value of
// the entry even when the evaluation provides a `this` value of its own.
TEST_F(StackMachineHelpersTest, FrontValueUsesTheValueOfTheEntryAsTheForcedThisValue)
{
    m_ed.pForcedThisValue = m_forcedThisValue.AsValue();
    std::list<EvalStackEntry> evalStack;
    PushValue(evalStack, m_value.AsValue());
    evalStack.front().identifiers = {"a"};
    ResolveValue(m_resolvedValue.AsValue());

    ToRelease<ICorDebugValue> trValue;
    ASSERT_EQ(FrontValue(evalStack, &trValue), S_OK);

    ASSERT_EQ(GetStub().resolveRequests.size(), 1U);
    EXPECT_EQ(GetStub().resolveRequests.at(0).pForcedThisValue, m_value.AsValue());
    EXPECT_EQ(GetStub().resolveRequests.at(0).identifiers, std::vector<std::string>({"a"}));
}

// An entry without a value is resolved against the `this` value of the evaluation, which the stack machine passes
// for the expressions that are evaluated in the context of an object.
TEST_F(StackMachineHelpersTest, FrontValueUsesTheForcedThisValueOfTheEvaluation)
{
    m_ed.pForcedThisValue = m_forcedThisValue.AsValue();
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, {"a"});
    ResolveValue(m_resolvedValue.AsValue());

    ToRelease<ICorDebugValue> trValue;
    ASSERT_EQ(FrontValue(evalStack, &trValue), S_OK);

    ASSERT_EQ(GetStub().resolveRequests.size(), 1U);
    EXPECT_EQ(GetStub().resolveRequests.at(0).pForcedThisValue, m_forcedThisValue.AsValue());
}

// The setter data of an editable entry is passed to the resolution, which reports the setter data of the property it
// resolved, and the setter data of the entry stays intact.
TEST_F(StackMachineHelpersTest, FrontValuePassesTheSetterDataOfAnEditableEntry)
{
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &entry = PushIdentifier(evalStack, {"Prop"});
    entry.setterData = std::make_unique<DNCDbg::Walkers::SetterData>(m_value.AsValue(), nullptr, &m_setterFunction);
    ResolveValue(m_resolvedValue.AsValue(), "Ns.Type", &m_function);

    std::unique_ptr<DNCDbg::Walkers::SetterData> setterData;
    ToRelease<ICorDebugValue> trValue;
    ASSERT_EQ(FrontValue(evalStack, &trValue, &setterData), S_OK);
    EXPECT_EQ(trValue.GetPtr(), m_resolvedValue.AsValue());

    const StackMachineHelpersStub &stub = GetStub();
    ASSERT_EQ(stub.resolveRequests.size(), 1U);
    EXPECT_EQ(stub.resolveRequests.at(0).pInputSetterData, entry.setterData.get());
    EXPECT_TRUE(stub.resolveRequests.at(0).receivesSetterData);

    ASSERT_NE(setterData, nullptr);
    EXPECT_EQ(setterData->trThisValue.GetPtr(), m_resolvedValue.AsValue());
    EXPECT_EQ(setterData->trSetterFunction.GetPtr(), &m_function);
    ASSERT_NE(entry.setterData, nullptr);
    EXPECT_EQ(entry.setterData->trSetterFunction.GetPtr(), &m_setterFunction);
}

// A non-editable entry is not a variable, so the helper neither passes its setter data to the resolution nor reports
// setter data back, even though the entry holds the setter data of an operand.
TEST_F(StackMachineHelpersTest, FrontValueDropsTheSetterDataOfANonEditableEntry)
{
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &entry = PushIdentifier(evalStack, {"Prop"}, false);
    entry.setterData = std::make_unique<DNCDbg::Walkers::SetterData>(m_value.AsValue(), nullptr, &m_setterFunction);
    ResolveValue(m_resolvedValue.AsValue(), "Ns.Type", &m_function);

    std::unique_ptr<DNCDbg::Walkers::SetterData> setterData;
    ToRelease<ICorDebugValue> trValue;
    ASSERT_EQ(FrontValue(evalStack, &trValue, &setterData), S_OK);
    EXPECT_EQ(trValue.GetPtr(), m_resolvedValue.AsValue());
    EXPECT_EQ(setterData, nullptr);

    const StackMachineHelpersStub &stub = GetStub();
    ASSERT_EQ(stub.resolveRequests.size(), 1U);
    EXPECT_EQ(stub.resolveRequests.at(0).pInputSetterData, nullptr);
    EXPECT_FALSE(stub.resolveRequests.at(0).receivesSetterData);
}

// A resolution that fails reports the name in the output of the evaluation and returns the result of the resolution,
// leaving the entry untouched.
TEST_F(StackMachineHelpersTest, FrontValueWritesTheUnknownNameMessage)
{
    struct NameCase
    {
        std::vector<std::string> identifiers;
        std::string message;
    };
    const std::vector<NameCase> nameCases{
        {{"a"}, "error: The name 'a' does not exist in the current context"},
        {{"a", "b"}, "error: The name 'a.b' does not exist in the current context"},
        {{"a", "b", "c"}, "error: The name 'a.b.c' does not exist in the current context"},
    };

    for (const NameCase &nameCase : nameCases)
    {
        GetStub() = StackMachineHelpersStub{};
        std::list<EvalStackEntry> evalStack;
        PushIdentifier(evalStack, nameCase.identifiers);
        FailResolve(E_UNEXPECTED);
        m_output = "sentinel";

        ToRelease<ICorDebugValue> trValue;
        EXPECT_EQ(FrontValue(evalStack, &trValue), E_UNEXPECTED) << nameCase.message;
        EXPECT_EQ(m_output, nameCase.message);
        EXPECT_EQ(trValue.GetPtr(), nullptr);
        EXPECT_EQ(evalStack.front().identifiers, nameCase.identifiers);
        EXPECT_TRUE(evalStack.front().realDisplayTypeName.empty());
        // The helper asks for the imports of the frame before it reports the name as unknown, and the frame imports no
        // type that could resolve the name.
        EXPECT_EQ(GetStub().importsRequests.size(), 1U);
    }
}

// The resolver fails an empty identifier list without a value to resolve, so the helper reports the failure without a
// message and without asking for the imports and aliases of the frame.
TEST_F(StackMachineHelpersTest, FrontValueWithoutIdentifiersAndValueFails)
{
    std::list<EvalStackEntry> evalStack;
    evalStack.emplace_front();
    FailResolve(E_INVALIDARG);
    m_output = "sentinel";

    ToRelease<ICorDebugValue> trValue;
    EXPECT_EQ(FrontValue(evalStack, &trValue), E_INVALIDARG);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(trValue.GetPtr(), nullptr);
    ASSERT_EQ(GetStub().resolveRequests.size(), 1U);
    EXPECT_TRUE(GetStub().resolveRequests.at(0).identifiers.empty());
    EXPECT_TRUE(GetStub().importsRequests.empty());
}

// A name that the resolver cannot resolve is resolved as a member of the types that the current frame imports: the
// helper retries the resolution with the identifiers of the display name of every imported type.
TEST_F(StackMachineHelpersTest, FrontValueExpandsTheImportedTypes)
{
    // Nested, where the frame imports the type Ns.MyType.
    PDB::Imports importEntry;
    importEntry.displayName = "Ns.MyType";
    GetStub().imports[PDB::ImportsKind::ImportType].push_back(importEntry);
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, {"Nested"});
    FailResolve(E_FAIL);
    ResolveValue(m_resolvedValue.AsValue(), "Ns.MyType.Nested");
    m_output = "sentinel";

    ToRelease<ICorDebugValue> trValue;
    ASSERT_EQ(FrontValue(evalStack, &trValue), S_OK);
    EXPECT_EQ(trValue.GetPtr(), m_resolvedValue.AsValue());
    EXPECT_EQ(m_output, "sentinel");
    // The identifiers of the entry are not changed by the lookup, which starts from its own copy.
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"Nested"}));
    EXPECT_EQ(evalStack.front().realDisplayTypeName, "Ns.MyType.Nested");

    const StackMachineHelpersStub &stub = GetStub();
    ASSERT_EQ(stub.importsRequests.size(), 1U);
    EXPECT_EQ(stub.importsRequests.at(0).pThread, static_cast<ICorDebugThread *>(&m_thread));
    EXPECT_EQ(stub.importsRequests.at(0).frameLevel, m_ed.frameLevel);
    ASSERT_EQ(stub.resolveRequests.size(), 2U);
    EXPECT_EQ(stub.resolveRequests.at(0).identifiers, std::vector<std::string>({"Nested"}));
    EXPECT_EQ(stub.resolveRequests.at(1).identifiers, std::vector<std::string>({"Ns", "MyType", "Nested"}));
    EXPECT_EQ(stub.resolveRequests.at(0).pForcedThisValue, nullptr);
    EXPECT_EQ(stub.resolveRequests.at(1).pForcedThisValue, nullptr);
}

// The imported types are tried in order until a resolution succeeds, and the helper reports the value of the
// resolution that succeeded.
TEST_F(StackMachineHelpersTest, FrontValueTriesEveryImportedType)
{
    // Nested, where the frame imports the types Ns.First and Ns.Second.
    PDB::Imports firstImport;
    firstImport.displayName = "Ns.First";
    PDB::Imports secondImport;
    secondImport.displayName = "Ns.Second";
    GetStub().imports[PDB::ImportsKind::ImportType].push_back(firstImport);
    GetStub().imports[PDB::ImportsKind::ImportType].push_back(secondImport);
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, {"Nested"});
    FailResolve(E_FAIL);
    FailResolve(E_FAIL);
    ResolveValue(m_resolvedValue.AsValue(), "Ns.Second.Nested");

    ToRelease<ICorDebugValue> trValue;
    ASSERT_EQ(FrontValue(evalStack, &trValue), S_OK);
    EXPECT_EQ(trValue.GetPtr(), m_resolvedValue.AsValue());

    const StackMachineHelpersStub &stub = GetStub();
    ASSERT_EQ(stub.resolveRequests.size(), 3U);
    EXPECT_EQ(stub.resolveRequests.at(0).identifiers, std::vector<std::string>({"Nested"}));
    EXPECT_EQ(stub.resolveRequests.at(1).identifiers, std::vector<std::string>({"Ns", "First", "Nested"}));
    EXPECT_EQ(stub.resolveRequests.at(2).identifiers, std::vector<std::string>({"Ns", "Second", "Nested"}));
}

// A namespace import does not name a type, so its display name is not tried.
TEST_F(StackMachineHelpersTest, FrontValueSkipsTheImportsOfOtherKinds)
{
    PDB::Imports importEntry;
    importEntry.displayName = "Ns";
    GetStub().imports[PDB::ImportsKind::ImportNamespace].push_back(importEntry);
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, {"Nested"});
    FailResolve(E_UNEXPECTED);

    ToRelease<ICorDebugValue> trValue;
    EXPECT_EQ(FrontValue(evalStack, &trValue), E_UNEXPECTED);
    EXPECT_EQ(m_output, "error: The name 'Nested' does not exist in the current context");
    EXPECT_EQ(GetStub().importsRequests.size(), 1U);
    EXPECT_EQ(GetStub().resolveRequests.size(), 1U);
}

// The identifiers of an entry that holds a value belong to that value, so the imports of the frame are not tried for
// them.
TEST_F(StackMachineHelpersTest, FrontValueDoesNotExpandTheImportsForAValueOfTheEntry)
{
    PDB::Imports importEntry;
    importEntry.displayName = "Ns.MyType";
    GetStub().imports[PDB::ImportsKind::ImportType].push_back(importEntry);
    std::list<EvalStackEntry> evalStack;
    PushValue(evalStack, m_value.AsValue());
    evalStack.front().identifiers = {"Nested"};
    FailResolve(E_UNEXPECTED);

    ToRelease<ICorDebugValue> trValue;
    EXPECT_EQ(FrontValue(evalStack, &trValue), E_UNEXPECTED);
    EXPECT_EQ(m_output, "error: The name 'Nested' does not exist in the current context");
    EXPECT_TRUE(GetStub().importsRequests.empty());
    EXPECT_EQ(GetStub().resolveRequests.size(), 1U);
}

// The identifiers of an entry without a value are resolved against the `this` value of the evaluation, so the imports
// of the frame are not tried for them either.
TEST_F(StackMachineHelpersTest, FrontValueDoesNotExpandTheImportsForTheForcedThisValue)
{
    m_ed.pForcedThisValue = m_forcedThisValue.AsValue();
    PDB::Imports importEntry;
    importEntry.displayName = "Ns.MyType";
    GetStub().imports[PDB::ImportsKind::ImportType].push_back(importEntry);
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, {"Nested"});
    FailResolve(E_UNEXPECTED);

    ToRelease<ICorDebugValue> trValue;
    EXPECT_EQ(FrontValue(evalStack, &trValue), E_UNEXPECTED);
    EXPECT_EQ(m_output, "error: The name 'Nested' does not exist in the current context");
    EXPECT_TRUE(GetStub().importsRequests.empty());
    EXPECT_EQ(GetStub().resolveRequests.size(), 1U);
}

// A failed resolution of an imported type does not replace the result of the resolution that started the lookup, which
// the helper reports.
TEST_F(StackMachineHelpersTest, FrontValueReportsTheResultOfTheFirstResolution)
{
    PDB::Imports importEntry;
    importEntry.displayName = "Ns.MyType";
    GetStub().imports[PDB::ImportsKind::ImportType].push_back(importEntry);
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, {"Nested"});
    FailResolve(E_UNEXPECTED);
    FailResolve(E_INVALIDARG);

    ToRelease<ICorDebugValue> trValue;
    EXPECT_EQ(FrontValue(evalStack, &trValue), E_UNEXPECTED);
    EXPECT_EQ(m_output, "error: The name 'Nested' does not exist in the current context");
    EXPECT_EQ(GetStub().resolveRequests.size(), 2U);
}

// -----------------------------------------------------------------------------
// The type of the front stack entry
// -----------------------------------------------------------------------------

// The identifiers of the front stack entry are resolved into a type: the helper reports the type of the resolution and
// leaves the output of the evaluation untouched.
TEST_F(StackMachineHelpersTest, FrontTypeResolvesTheIdentifiers)
{
    // Ns.MyType
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, {"Ns", "MyType"});
    ResolveType(&m_resolvedType);
    m_output = "sentinel";

    ToRelease<ICorDebugType> trType;
    ASSERT_EQ(FrontType(evalStack, &trType), S_OK);
    EXPECT_EQ(trType.GetPtr(), &m_resolvedType);
    EXPECT_EQ(m_output, "sentinel");

    const StackMachineHelpersStub &stub = GetStub();
    ASSERT_EQ(stub.resolveRequests.size(), 1U);
    const StackMachineHelpersStub::ResolveRequest &request = stub.resolveRequests.at(0);
    EXPECT_EQ(request.pThread, static_cast<ICorDebugThread *>(&m_thread));
    EXPECT_EQ(request.frameLevel, m_ed.frameLevel);
    EXPECT_EQ(request.specifier, FormatSpecifier::HexadecimalInteger);
    EXPECT_EQ(request.pForcedThisValue, nullptr);
    EXPECT_EQ(request.pInputSetterData, nullptr);
    EXPECT_EQ(request.identifiers, std::vector<std::string>({"Ns", "MyType"}));
    // The helper asks the resolution for the value and for the type: the type is the result, while the value tells a
    // name that resolved into a variable apart from a name that was not found.
    EXPECT_TRUE(request.receivesValue);
    EXPECT_FALSE(request.receivesRealDisplayTypeName);
    EXPECT_FALSE(request.receivesSetterData);
    EXPECT_TRUE(request.receivesType);
    EXPECT_TRUE(stub.importsRequests.empty());

    EXPECT_EQ(m_resolvedType.m_refCount, 2U);
    trType.Free();
    EXPECT_EQ(m_resolvedType.m_refCount, 1U);
}

// A resolution that reports both the value and the type of the name succeeds: the helper reports the type and releases
// the reference to the value that the resolution reported along with it.
TEST_F(StackMachineHelpersTest, FrontTypeResolvesTheValueAndTheType)
{
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, {"Ns", "MyType"});
    ResolveType(&m_resolvedType, m_resolvedValue.AsValue());

    ToRelease<ICorDebugType> trType;
    ASSERT_EQ(FrontType(evalStack, &trType), S_OK);
    EXPECT_EQ(trType.GetPtr(), &m_resolvedType);

    // The helper releases the reference to the value that the resolution reported, and the test keeps its own.
    EXPECT_EQ(m_resolvedValue.m_refCount, 1U);

    EXPECT_EQ(m_resolvedType.m_refCount, 2U);
    trType.Free();
    EXPECT_EQ(m_resolvedType.m_refCount, 1U);
}

// The type lookup resolves the identifiers against the value of the entry and, when the entry holds no value, against
// the `this` value of the evaluation.
TEST_F(StackMachineHelpersTest, FrontTypePassesTheForcedThisValue)
{
    m_ed.pForcedThisValue = m_forcedThisValue.AsValue();
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, {"MyType"});
    ResolveType(&m_resolvedType);

    ToRelease<ICorDebugType> trType;
    ASSERT_EQ(FrontType(evalStack, &trType), S_OK);
    EXPECT_EQ(trType.GetPtr(), &m_resolvedType);

    m_ed.pForcedThisValue = nullptr;
    trType.Free();
    std::list<EvalStackEntry> entryValueStack;
    PushValue(entryValueStack, m_value.AsValue());
    entryValueStack.front().identifiers = {"MyType"};
    ResolveType(&m_resolvedType);

    ASSERT_EQ(FrontType(entryValueStack, &trType), S_OK);
    EXPECT_EQ(trType.GetPtr(), &m_resolvedType);

    const StackMachineHelpersStub &stub = GetStub();
    ASSERT_EQ(stub.resolveRequests.size(), 2U);
    EXPECT_EQ(stub.resolveRequests.at(0).pForcedThisValue, m_forcedThisValue.AsValue());
    EXPECT_EQ(stub.resolveRequests.at(1).pForcedThisValue, m_value.AsValue());
}

// A resolution that fails reports the name in the output of the evaluation and returns the result of the resolution.
TEST_F(StackMachineHelpersTest, FrontTypeWritesTheUnknownTypeMessage)
{
    struct NameCase
    {
        std::vector<std::string> identifiers;
        std::string message;
    };
    const std::vector<NameCase> nameCases{
        {{"a"}, "error: The type or namespace name 'a' couldn't be found"},
        {{"Ns", "a"}, "error: The type or namespace name 'Ns.a' couldn't be found"},
        {{"Ns", "Sub", "a"}, "error: The type or namespace name 'Ns.Sub.a' couldn't be found"},
    };

    for (const NameCase &nameCase : nameCases)
    {
        GetStub() = StackMachineHelpersStub{};
        std::list<EvalStackEntry> evalStack;
        PushIdentifier(evalStack, nameCase.identifiers);
        FailResolve(E_UNEXPECTED);
        m_output = "sentinel";

        ToRelease<ICorDebugType> trType;
        EXPECT_EQ(FrontType(evalStack, &trType), E_UNEXPECTED) << nameCase.message;
        EXPECT_EQ(m_output, nameCase.message);
        EXPECT_EQ(trType.GetPtr(), nullptr);
        EXPECT_EQ(GetStub().resolveRequests.size(), 1U);
    }
}

// A resolution that reports neither a value nor a type leaves the type null, which the helper treats as a failure
// with the message of a type that was not found.
TEST_F(StackMachineHelpersTest, FrontTypeReportsAResolutionWithoutTypeAsFailure)
{
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, {"Ns", "MyType"});
    ResolveValue(nullptr);
    m_output = "sentinel";

    ToRelease<ICorDebugType> trType;
    EXPECT_EQ(FrontType(evalStack, &trType), E_FAIL);
    EXPECT_EQ(m_output, "error: The type or namespace name 'Ns.MyType' couldn't be found");
    EXPECT_EQ(trType.GetPtr(), nullptr);
}

// A name that the resolution resolved into a value is a variable that is used like a type, which the helper reports in
// the output of the evaluation.
TEST_F(StackMachineHelpersTest, FrontTypeReportsAValueUsedAsAType)
{
    std::list<EvalStackEntry> evalStack;
    PushIdentifier(evalStack, {"a", "b"});
    // The resolution reports the value of the name and no type.
    ResolveValue(m_resolvedValue.AsValue());
    m_output = "sentinel";

    ToRelease<ICorDebugType> trType;
    EXPECT_EQ(FrontType(evalStack, &trType), E_FAIL);
    EXPECT_EQ(m_output, "error: 'a.b' is a variable but is used like a type");
    EXPECT_EQ(trType.GetPtr(), nullptr);
    EXPECT_TRUE(GetStub().importsRequests.empty());
}

// A value of an entry without identifiers (a literal or the result of an expression) is not a type either: the
// resolution reports the value of the entry and no type, so the helper reports the failure without a message, since
// the entry holds no name that the message could report.
TEST_F(StackMachineHelpersTest, FrontTypeReportsAValueOfAnEntryWithoutIdentifiersAsFailure)
{
    std::list<EvalStackEntry> evalStack;
    PushValue(evalStack, m_value.AsValue());
    ResolveValue(m_value.AsValue());
    m_output = "sentinel";

    ToRelease<ICorDebugType> trType;
    EXPECT_EQ(FrontType(evalStack, &trType), E_FAIL);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(trType.GetPtr(), nullptr);
    EXPECT_EQ(GetStub().resolveRequests.size(), 1U);

    // The helper releases the reference to the value that the resolution reported, so only the test and the entry
    // keep their own.
    EXPECT_EQ(m_value.m_refCount, 2U);
    EXPECT_TRUE(GetStub().importsRequests.empty());
}

// The resolver fails an empty identifier list without a value to resolve, so the helper reports the failure without a
// message.
TEST_F(StackMachineHelpersTest, FrontTypeWithoutIdentifiersFails)
{
    std::list<EvalStackEntry> evalStack;
    evalStack.emplace_front();
    FailResolve(E_INVALIDARG);
    m_output = "sentinel";

    ToRelease<ICorDebugType> trType;
    EXPECT_EQ(FrontType(evalStack, &trType), E_INVALIDARG);
    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(trType.GetPtr(), nullptr);
}

// -----------------------------------------------------------------------------
// The argument data of a value
// -----------------------------------------------------------------------------

// A class value is named through the metadata of its exact type: the helper reports the element type of the value and
// the fully-qualified metadata name of the class.
TEST_F(StackMachineHelpersTest, ArgDataOfAClassReportsTheMetadataName)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    m_classType.elemType = ELEMENT_TYPE_CLASS;
    SetUpTypeClass(m_classType, typeClass, metadataImport.AddTypeDef(W("Ns.MyType")), module, metadataImport);
    m_value.elemType = ELEMENT_TYPE_CLASS;
    m_value.pExactType = &m_classType;

    std::string metadataTypeName;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    ASSERT_EQ(ArgData(m_value.AsValue(), metadataTypeName, elemType), S_OK);
    EXPECT_EQ(elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(metadataTypeName, "Ns.MyType");
    EXPECT_EQ(m_value.getTypeCalls, 1U);
    EXPECT_EQ(m_value.getExactTypeCalls, 1U);
}

// A structure value is named the same way as a class value, since both have a metadata name.
TEST_F(StackMachineHelpersTest, ArgDataOfAValueTypeReportsTheMetadataName)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    m_classType.elemType = ELEMENT_TYPE_VALUETYPE;
    SetUpTypeClass(m_classType, typeClass, metadataImport.AddTypeDef(W("Ns.MyStruct")), module, metadataImport);
    m_value.elemType = ELEMENT_TYPE_VALUETYPE;
    m_value.pExactType = &m_classType;

    std::string metadataTypeName;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    ASSERT_EQ(ArgData(m_value.AsValue(), metadataTypeName, elemType), S_OK);
    EXPECT_EQ(elemType, ELEMENT_TYPE_VALUETYPE);
    EXPECT_EQ(metadataTypeName, "Ns.MyStruct");
    EXPECT_EQ(m_value.getExactTypeCalls, 1U);
}

// An array value is named through the metadata of its exact type: the metadata helpers append the array ranks to the
// metadata name of the element type.
TEST_F(StackMachineHelpersTest, ArgDataOfAnArrayReportsTheMetadataName)
{
    m_intType.elemType = ELEMENT_TYPE_I4;
    m_arrayType.pFirstTypeParameter = &m_intType;
    m_value.pExactType = &m_arrayType;

    // int[]
    m_arrayType.elemType = ELEMENT_TYPE_SZARRAY;
    m_value.elemType = ELEMENT_TYPE_SZARRAY;
    std::string metadataTypeName;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    ASSERT_EQ(ArgData(m_value.AsValue(), metadataTypeName, elemType), S_OK);
    EXPECT_EQ(elemType, ELEMENT_TYPE_SZARRAY);
    EXPECT_EQ(metadataTypeName, "int[]");

    // int[,]
    m_arrayType.elemType = ELEMENT_TYPE_ARRAY;
    m_arrayType.rank = 2U;
    m_value.elemType = ELEMENT_TYPE_ARRAY;
    metadataTypeName.clear();
    ASSERT_EQ(ArgData(m_value.AsValue(), metadataTypeName, elemType), S_OK);
    EXPECT_EQ(elemType, ELEMENT_TYPE_ARRAY);
    EXPECT_EQ(metadataTypeName, "int[,]");
    EXPECT_EQ(m_value.getTypeCalls, 2U);
    EXPECT_EQ(m_value.getExactTypeCalls, 2U);
}

// A value of a built-in element type has no metadata name of its own, so the helper reports the element type and
// leaves the metadata name untouched without asking for the exact type of the value.
TEST_F(StackMachineHelpersTest, ArgDataOfABuiltInTypeReportsNoMetadataName)
{
    constexpr std::array builtInElemTypes{ELEMENT_TYPE_BOOLEAN, ELEMENT_TYPE_I4, ELEMENT_TYPE_R8, ELEMENT_TYPE_STRING,
                                          ELEMENT_TYPE_OBJECT};

    for (const CorElementType builtInElemType : builtInElemTypes)
    {
        FakeValue value;
        value.elemType = builtInElemType;
        std::string metadataTypeName = "sentinel";
        CorElementType elemType = ELEMENT_TYPE_MAX;

        EXPECT_EQ(ArgData(value.AsValue(), metadataTypeName, elemType), S_OK);
        EXPECT_EQ(elemType, builtInElemType);
        EXPECT_EQ(metadataTypeName, "sentinel");
        EXPECT_EQ(value.getTypeCalls, 1U);
        EXPECT_EQ(value.getExactTypeCalls, 0U);
    }
}

// The helper reports the failure of the element type of the value and does not ask for the exact type.
TEST_F(StackMachineHelpersTest, ArgDataPropagatesTheTypeFailure)
{
    m_value.getTypeResult = E_UNEXPECTED;
    std::string metadataTypeName = "sentinel";
    CorElementType elemType = ELEMENT_TYPE_MAX;

    EXPECT_EQ(ArgData(m_value.AsValue(), metadataTypeName, elemType), E_UNEXPECTED);
    EXPECT_EQ(elemType, ELEMENT_TYPE_MAX);
    EXPECT_EQ(metadataTypeName, "sentinel");
    EXPECT_EQ(m_value.getExactTypeCalls, 0U);
}

// A value that does not provide the value type interface has no exact type that the helper could read.
TEST_F(StackMachineHelpersTest, ArgDataFailsWithoutTheValueTypeInterface)
{
    m_value.elemType = ELEMENT_TYPE_CLASS;
    m_value.pExactType = &m_classType;
    m_value.supportValue2 = false;
    std::string metadataTypeName = "sentinel";
    CorElementType elemType = ELEMENT_TYPE_MAX;

    EXPECT_EQ(ArgData(m_value.AsValue(), metadataTypeName, elemType), E_NOINTERFACE);
    EXPECT_EQ(elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(metadataTypeName, "sentinel");
    EXPECT_EQ(m_value.getExactTypeCalls, 0U);
}

// The helper reports the failure of the exact type of the value.
TEST_F(StackMachineHelpersTest, ArgDataPropagatesTheExactTypeFailure)
{
    m_value.elemType = ELEMENT_TYPE_CLASS;
    m_value.getExactTypeResult = E_UNEXPECTED;
    std::string metadataTypeName = "sentinel";
    CorElementType elemType = ELEMENT_TYPE_MAX;

    EXPECT_EQ(ArgData(m_value.AsValue(), metadataTypeName, elemType), E_UNEXPECTED);
    EXPECT_EQ(metadataTypeName, "sentinel");
    EXPECT_EQ(m_value.getExactTypeCalls, 1U);
}

// A class type without a class has no metadata name, so the helper reports the failure of the metadata lookup.
TEST_F(StackMachineHelpersTest, ArgDataPropagatesTheMetadataLookupFailure)
{
    m_classType.elemType = ELEMENT_TYPE_CLASS;
    m_value.elemType = ELEMENT_TYPE_CLASS;
    m_value.pExactType = &m_classType;
    std::string metadataTypeName = "sentinel";
    CorElementType elemType = ELEMENT_TYPE_MAX;

    EXPECT_EQ(ArgData(m_value.AsValue(), metadataTypeName, elemType), E_FAIL);
    EXPECT_EQ(elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(metadataTypeName, "sentinel");
    EXPECT_EQ(m_value.getExactTypeCalls, 1U);
}

// -----------------------------------------------------------------------------
// The real value of a value
// -----------------------------------------------------------------------------

// A value of a primitive type is dereferenced and unboxed: the helper reports the real value and its element type,
// leaving the reference of the value itself to the caller of the helper.
TEST_F(StackMachineHelpersTest, RealValueOfAPrimitiveIsTheUnboxedValue)
{
    m_realValue.elemType = ELEMENT_TYPE_I4;
    SetDereference(m_value.AsValue(), m_realValue.AsValue());

    ToRelease<ICorDebugValue> trRealValue;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    ASSERT_EQ(RealValue(m_value.AsValue(), &trRealValue, &elemType), S_OK);
    EXPECT_EQ(trRealValue.GetPtr(), m_realValue.AsValue());
    EXPECT_EQ(elemType, ELEMENT_TYPE_I4);

    const StackMachineHelpersStub &stub = GetStub();
    ASSERT_EQ(stub.dereferenceRequests.size(), 1U);
    EXPECT_EQ(stub.dereferenceRequests.at(0).pValue, m_value.AsValue());
    EXPECT_FALSE(stub.dereferenceRequests.at(0).receivesIsNull);

    // The helper returns the reference of the real value and releases the one of the value that it dereferenced.
    EXPECT_EQ(m_value.m_refCount, 1U);
    EXPECT_EQ(m_realValue.m_refCount, 2U);
    trRealValue.Free();
    EXPECT_EQ(m_realValue.m_refCount, 1U);
}

// A structure value is unboxed the same way as a primitive value.
TEST_F(StackMachineHelpersTest, RealValueOfAValueTypeIsTheUnboxedValue)
{
    m_realValue.elemType = ELEMENT_TYPE_VALUETYPE;
    SetDereference(m_value.AsValue(), m_realValue.AsValue());

    ToRelease<ICorDebugValue> trRealValue;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    ASSERT_EQ(RealValue(m_value.AsValue(), &trRealValue, &elemType), S_OK);
    EXPECT_EQ(trRealValue.GetPtr(), m_realValue.AsValue());
    EXPECT_EQ(elemType, ELEMENT_TYPE_VALUETYPE);
}

// An array value is unboxed as well: the object value of an array is the value that the callers of the helper read.
TEST_F(StackMachineHelpersTest, RealValueOfAnArrayIsTheUnboxedValue)
{
    m_realValue.elemType = ELEMENT_TYPE_SZARRAY;
    SetDereference(m_value.AsValue(), m_realValue.AsValue());

    ToRelease<ICorDebugValue> trRealValue;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    ASSERT_EQ(RealValue(m_value.AsValue(), &trRealValue, &elemType), S_OK);
    EXPECT_EQ(trRealValue.GetPtr(), m_realValue.AsValue());
    EXPECT_EQ(elemType, ELEMENT_TYPE_SZARRAY);
}

// A string value is a class: the helper keeps the reference of the value, since the callers read the string through
// the reference, and releases the object value that it dereferenced.
TEST_F(StackMachineHelpersTest, RealValueOfAStringIsTheReference)
{
    m_realValue.elemType = ELEMENT_TYPE_STRING;
    SetDereference(m_value.AsValue(), m_realValue.AsValue());

    ToRelease<ICorDebugValue> trRealValue;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    ASSERT_EQ(RealValue(m_value.AsValue(), &trRealValue, &elemType), S_OK);
    EXPECT_EQ(trRealValue.GetPtr(), m_value.AsValue());
    EXPECT_EQ(elemType, ELEMENT_TYPE_STRING);

    EXPECT_EQ(m_value.m_refCount, 2U);
    EXPECT_EQ(m_realValue.m_refCount, 1U);
    trRealValue.Free();
    EXPECT_EQ(m_value.m_refCount, 1U);
}

// A class value keeps its reference for the same reason as a string value.
TEST_F(StackMachineHelpersTest, RealValueOfAClassIsTheReference)
{
    m_realValue.elemType = ELEMENT_TYPE_CLASS;
    SetDereference(m_value.AsValue(), m_realValue.AsValue());

    ToRelease<ICorDebugValue> trRealValue;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    ASSERT_EQ(RealValue(m_value.AsValue(), &trRealValue, &elemType), S_OK);
    EXPECT_EQ(trRealValue.GetPtr(), m_value.AsValue());
    EXPECT_EQ(elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(m_realValue.m_refCount, 1U);
}

// A caller that does not need the element type of the real value gets the real value without the element type.
TEST_F(StackMachineHelpersTest, RealValueWithoutTheElementTypeOutput)
{
    m_realValue.elemType = ELEMENT_TYPE_I4;
    SetDereference(m_value.AsValue(), m_realValue.AsValue());

    ToRelease<ICorDebugValue> trRealValue;
    ASSERT_EQ(RealValue(m_value.AsValue(), &trRealValue), S_OK);
    EXPECT_EQ(trRealValue.GetPtr(), m_realValue.AsValue());
}

// The helper reports the failure of the dereference and does not read the type of the real value.
TEST_F(StackMachineHelpersTest, RealValuePropagatesTheDereferenceFailure)
{
    SetDereference(m_value.AsValue(), nullptr, E_UNEXPECTED);

    ToRelease<ICorDebugValue> trRealValue;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    EXPECT_EQ(RealValue(m_value.AsValue(), &trRealValue, &elemType), E_UNEXPECTED);
    EXPECT_EQ(trRealValue.GetPtr(), nullptr);
    EXPECT_EQ(elemType, ELEMENT_TYPE_MAX);
    EXPECT_EQ(m_realValue.getTypeCalls, 0U);
}

// The helper reports the failure of the element type of the real value.
TEST_F(StackMachineHelpersTest, RealValuePropagatesTheTypeFailure)
{
    m_realValue.getTypeResult = E_UNEXPECTED;
    SetDereference(m_value.AsValue(), m_realValue.AsValue());

    ToRelease<ICorDebugValue> trRealValue;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    EXPECT_EQ(RealValue(m_value.AsValue(), &trRealValue, &elemType), E_UNEXPECTED);
    EXPECT_EQ(trRealValue.GetPtr(), nullptr);
    EXPECT_EQ(elemType, ELEMENT_TYPE_MAX);
    EXPECT_EQ(m_realValue.getTypeCalls, 1U);
    // The helper releases the real value that it dereferenced.
    EXPECT_EQ(m_realValue.m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// The call of a conversion operator
// -----------------------------------------------------------------------------

// A static conversion operator that matches the name of the operator and the signature of the conversion is called
// with the converted value: the helper walks the methods of the value, takes the function of the operator and calls it
// with the format specifier of the evaluation.
TEST_F(StackMachineHelpersTest, CastOperatorCallsTheMatchingConversion)
{
    // static implicit operator Ns.Target(Ns.Source)
    SetUpConversionArgument();
    AddMethod(true, "op_Implicit", {ELEMENT_TYPE_CLASS, "Ns.Target"}, {{ELEMENT_TYPE_CLASS, "Ns.Source"}}, &m_function);
    GetStub().pCallResult = m_resolvedValue.AsValue();

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(CallCast("op_Implicit", m_value.AsValue(), ELEMENT_TYPE_CLASS, "Ns.Target", m_argumentValue.AsValue(),
                       &trResult),
              S_OK);
    EXPECT_EQ(trResult.GetPtr(), m_resolvedValue.AsValue());

    const StackMachineHelpersStub &stub = GetStub();
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    const StackMachineHelpersStub::WalkMethodsRequest &walkRequest = stub.walkMethodsRequests.at(0);
    EXPECT_EQ(walkRequest.pInputValue, m_value.AsValue());
    EXPECT_TRUE(walkRequest.walkBaseType);
    EXPECT_EQ(walkRequest.callbackCalls, 1U);
    EXPECT_EQ(walkRequest.getFunctionCalls, 1U);

    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const StackMachineHelpersStub::CallFunctionRequest &callRequest = stub.callFunctionRequests.at(0);
    EXPECT_EQ(callRequest.pThread, static_cast<ICorDebugThread *>(&m_thread));
    EXPECT_EQ(callRequest.pFunction, &m_function);
    EXPECT_EQ(callRequest.pArgType, nullptr);
    EXPECT_FALSE(callRequest.hasMethodGenericTypes);
    EXPECT_EQ(callRequest.argValues, std::vector<ICorDebugValue *>({m_argumentValue.AsValue()}));
    EXPECT_EQ(callRequest.argsValueCount, 1U);
    EXPECT_EQ(callRequest.specifier, FormatSpecifier::HexadecimalInteger);

    // The helper releases the function of the operator that the walk reported.
    EXPECT_EQ(m_function.m_refCount, 1U);
    EXPECT_EQ(m_resolvedValue.m_refCount, 2U);
}

// The walk of methods stops at the matching method: the methods that the walk would offer after the match are not
// compared, and the walk does not continue into the base types of the value.
TEST_F(StackMachineHelpersTest, CastOperatorStopsTheWalkAtTheMatchingMethod)
{
    SetUpConversionArgument();
    AddMethod(true, "op_Implicit", {ELEMENT_TYPE_CLASS, "Ns.Target"}, {{ELEMENT_TYPE_CLASS, "Ns.Source"}}, &m_function);
    AddMethod(true, "op_Implicit", {ELEMENT_TYPE_I4, ""}, {{ELEMENT_TYPE_CLASS, "Ns.Source"}}, &m_function);
    GetStub().pCallResult = m_resolvedValue.AsValue();

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(CallCast("op_Implicit", m_value.AsValue(), ELEMENT_TYPE_CLASS, "Ns.Target", m_argumentValue.AsValue(),
                       &trResult),
              S_OK);
    EXPECT_EQ(trResult.GetPtr(), m_resolvedValue.AsValue());

    const StackMachineHelpersStub &stub = GetStub();
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pFunction, &m_function);
}

// The walk of methods visits every method of the value, so the helper skips the methods that differ from the operator
// in the static flag, in the name or in any part of the signature, and calls the first method that matches.
TEST_F(StackMachineHelpersTest, CastOperatorSkipsTheMethodsOfOtherSignatures)
{
    SetUpConversionArgument();
    const SigElementType targetType{ELEMENT_TYPE_CLASS, "Ns.Target"};
    const SigElementType sourceType{ELEMENT_TYPE_CLASS, "Ns.Source"};

    AddMethod(false, "op_Implicit", targetType, {sourceType}, &m_function);
    AddMethod(true, "op_Implicit", targetType, {}, &m_function);
    AddMethod(true, "op_Implicit", targetType, {sourceType, sourceType}, &m_function);
    AddMethod(true, "op_Implicit", {ELEMENT_TYPE_I4, ""}, {sourceType}, &m_function);
    AddMethod(true, "op_Implicit", targetType, {{ELEMENT_TYPE_I4, ""}}, &m_function);
    AddMethod(true, "op_Explicit", targetType, {sourceType}, &m_function);
    AddMethod(true, "op_Implicit", {ELEMENT_TYPE_CLASS, "Ns.Other"}, {sourceType}, &m_function);
    AddMethod(true, "op_Implicit", targetType, {{ELEMENT_TYPE_CLASS, "Ns.Other"}}, &m_function);
    AddMethod(true, "op_Implicit", targetType, {sourceType}, &m_function);
    GetStub().pCallResult = m_resolvedValue.AsValue();

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(CallCast("op_Implicit", m_value.AsValue(), ELEMENT_TYPE_CLASS, "Ns.Target", m_argumentValue.AsValue(),
                       &trResult),
              S_OK);

    const StackMachineHelpersStub &stub = GetStub();
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 9U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pFunction, &m_function);
}

// A walk that offers no matching method fails without a call.
TEST_F(StackMachineHelpersTest, CastOperatorFailsWithoutAMatchingMethod)
{
    SetUpConversionArgument();
    AddMethod(true, "op_Explicit", {ELEMENT_TYPE_CLASS, "Ns.Target"}, {{ELEMENT_TYPE_CLASS, "Ns.Source"}}, &m_function);

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(CallCast("op_Implicit", m_value.AsValue(), ELEMENT_TYPE_CLASS, "Ns.Target", m_argumentValue.AsValue(),
                       &trResult),
              E_FAIL);
    EXPECT_EQ(trResult.GetPtr(), nullptr);

    const StackMachineHelpersStub &stub = GetStub();
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 0U);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
}

// A value without methods fails the walk without offering any method to the helper.
TEST_F(StackMachineHelpersTest, CastOperatorFailsWithoutMethods)
{
    SetUpConversionArgument();

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(CallCast("op_Implicit", m_value.AsValue(), ELEMENT_TYPE_CLASS, "Ns.Target", m_argumentValue.AsValue(),
                       &trResult),
              E_FAIL);
    ASSERT_EQ(GetStub().walkMethodsRequests.size(), 1U);
    EXPECT_EQ(GetStub().walkMethodsRequests.at(0).callbackCalls, 0U);
    EXPECT_TRUE(GetStub().callFunctionRequests.empty());
}

// The helper reports the failure of the walk of methods without a call.
TEST_F(StackMachineHelpersTest, CastOperatorPropagatesTheWalkFailure)
{
    SetUpConversionArgument();
    AddMethod(true, "op_Implicit", {ELEMENT_TYPE_CLASS, "Ns.Target"}, {{ELEMENT_TYPE_CLASS, "Ns.Source"}}, &m_function);
    GetStub().walkMethodsResult = E_UNEXPECTED;

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(CallCast("op_Implicit", m_value.AsValue(), ELEMENT_TYPE_CLASS, "Ns.Target", m_argumentValue.AsValue(),
                       &trResult),
              E_UNEXPECTED);
    EXPECT_EQ(trResult.GetPtr(), nullptr);
    ASSERT_EQ(GetStub().walkMethodsRequests.size(), 1U);
    EXPECT_EQ(GetStub().walkMethodsRequests.at(0).callbackCalls, 0U);
    EXPECT_TRUE(GetStub().callFunctionRequests.empty());
}

// A matching method whose function the walk cannot report fails the walk without a call.
TEST_F(StackMachineHelpersTest, CastOperatorPropagatesTheFunctionFailure)
{
    SetUpConversionArgument();
    AddMethod(true, "op_Implicit", {ELEMENT_TYPE_CLASS, "Ns.Target"}, {{ELEMENT_TYPE_CLASS, "Ns.Source"}}, nullptr);

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(CallCast("op_Implicit", m_value.AsValue(), ELEMENT_TYPE_CLASS, "Ns.Target", m_argumentValue.AsValue(),
                       &trResult),
              E_FAIL);
    EXPECT_EQ(trResult.GetPtr(), nullptr);

    const StackMachineHelpersStub &stub = GetStub();
    ASSERT_EQ(stub.walkMethodsRequests.size(), 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).callbackCalls, 1U);
    EXPECT_EQ(stub.walkMethodsRequests.at(0).getFunctionCalls, 1U);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
}

// The helper reports the failure of the argument data of the converted value without walking the methods.
TEST_F(StackMachineHelpersTest, CastOperatorPropagatesTheArgumentDataFailure)
{
    SetUpConversionArgument();
    m_argumentValue.supportValue2 = false;
    AddMethod(true, "op_Implicit", {ELEMENT_TYPE_CLASS, "Ns.Target"}, {{ELEMENT_TYPE_CLASS, "Ns.Source"}}, &m_function);

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(CallCast("op_Implicit", m_value.AsValue(), ELEMENT_TYPE_CLASS, "Ns.Target", m_argumentValue.AsValue(),
                       &trResult),
              E_NOINTERFACE);
    EXPECT_EQ(trResult.GetPtr(), nullptr);
    EXPECT_TRUE(GetStub().walkMethodsRequests.empty());
    EXPECT_TRUE(GetStub().callFunctionRequests.empty());
}

// The helper reports the failure of the call of the conversion operator.
TEST_F(StackMachineHelpersTest, CastOperatorPropagatesTheCallFailure)
{
    SetUpConversionArgument();
    AddMethod(true, "op_Implicit", {ELEMENT_TYPE_CLASS, "Ns.Target"}, {{ELEMENT_TYPE_CLASS, "Ns.Source"}}, &m_function);
    GetStub().callFunctionResult = E_UNEXPECTED;

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(CallCast("op_Implicit", m_value.AsValue(), ELEMENT_TYPE_CLASS, "Ns.Target", m_argumentValue.AsValue(),
                       &trResult),
              E_UNEXPECTED);
    EXPECT_EQ(trResult.GetPtr(), nullptr);
    EXPECT_EQ(GetStub().callFunctionRequests.size(), 1U);
}

// The overload that takes the value of the target type reads the element type and the metadata name of the target
// value and calls the same conversion operator.
TEST_F(StackMachineHelpersTest, CastOperatorOfTheTargetTypeValue)
{
    // static implicit operator Ns.Target(Ns.Source)
    SetUpConversionArgument();
    FakeMetaDataImport metadataImport;
    FakeModule module;
    FakeClass typeClass;
    FakeType targetType;
    targetType.elemType = ELEMENT_TYPE_CLASS;
    SetUpTypeClass(targetType, typeClass, metadataImport.AddTypeDef(W("Ns.Target")), module, metadataImport);
    FakeValue targetValue;
    targetValue.elemType = ELEMENT_TYPE_CLASS;
    targetValue.pExactType = &targetType;

    AddMethod(true, "op_Implicit", {ELEMENT_TYPE_CLASS, "Ns.Target"}, {{ELEMENT_TYPE_CLASS, "Ns.Source"}}, &m_function);
    GetStub().pCallResult = m_resolvedValue.AsValue();

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(CallCast("op_Implicit", m_value.AsValue(), targetValue.AsValue(), m_argumentValue.AsValue(), &trResult),
              S_OK);
    EXPECT_EQ(trResult.GetPtr(), m_resolvedValue.AsValue());
    EXPECT_EQ(targetValue.getTypeCalls, 1U);
    EXPECT_EQ(targetValue.getExactTypeCalls, 1U);
    EXPECT_EQ(m_argumentValue.getTypeCalls, 1U);
    EXPECT_EQ(m_argumentValue.getExactTypeCalls, 1U);
    ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U);
    EXPECT_EQ(GetStub().callFunctionRequests.at(0).pFunction, &m_function);
}

// The overload that takes the value of the target type reports the failure of the target type without walking the
// methods.
TEST_F(StackMachineHelpersTest, CastOperatorOfTheTargetTypeValueFailsWithoutTheValueTypeInterface)
{
    SetUpConversionArgument();
    FakeValue targetValue;
    targetValue.elemType = ELEMENT_TYPE_CLASS;
    targetValue.supportValue2 = false;
    AddMethod(true, "op_Implicit", {ELEMENT_TYPE_CLASS, "Ns.Target"}, {{ELEMENT_TYPE_CLASS, "Ns.Source"}}, &m_function);

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(CallCast("op_Implicit", m_value.AsValue(), targetValue.AsValue(), m_argumentValue.AsValue(), &trResult),
              E_NOINTERFACE);
    EXPECT_EQ(trResult.GetPtr(), nullptr);
    EXPECT_TRUE(GetStub().walkMethodsRequests.empty());
    EXPECT_TRUE(GetStub().callFunctionRequests.empty());
}

// The overload that takes the value of the target type reads the data of the target value first, so the failure of the
// argument data of the converted value is reported without walking the methods.
TEST_F(StackMachineHelpersTest, CastOperatorOfTheTargetTypeValuePropagatesTheArgumentDataFailure)
{
    SetUpConversionArgument();
    FakeValue targetValue;
    targetValue.elemType = ELEMENT_TYPE_I4;
    m_argumentValue.supportValue2 = false;
    AddMethod(true, "op_Implicit", {ELEMENT_TYPE_I4, ""}, {{ELEMENT_TYPE_CLASS, "Ns.Source"}}, &m_function);

    ToRelease<ICorDebugValue> trResult;
    EXPECT_EQ(CallCast("op_Implicit", m_value.AsValue(), targetValue.AsValue(), m_argumentValue.AsValue(), &trResult),
              E_NOINTERFACE);
    EXPECT_EQ(trResult.GetPtr(), nullptr);
    EXPECT_EQ(targetValue.getTypeCalls, 1U);
    EXPECT_EQ(targetValue.getExactTypeCalls, 0U);
    EXPECT_TRUE(GetStub().walkMethodsRequests.empty());
    EXPECT_TRUE(GetStub().callFunctionRequests.empty());
}

// A conversion operator that returns a primitive type is matched by the element type alone, since neither the value of
// the primitive type nor the signature of the operator names a metadata type.
TEST_F(StackMachineHelpersTest, CastOperatorConvertsToAPrimitiveType)
{
    // static implicit operator int(Ns.Source)
    SetUpConversionArgument();
    AddMethod(true, "op_Implicit", {ELEMENT_TYPE_I4, ""}, {{ELEMENT_TYPE_CLASS, "Ns.Source"}}, &m_function);
    GetStub().pCallResult = m_resolvedValue.AsValue();
    FakeValue returnValue;
    returnValue.elemType = ELEMENT_TYPE_I4;

    ToRelease<ICorDebugValue> trResult;
    ASSERT_EQ(CallCast("op_Implicit", m_value.AsValue(), returnValue.AsValue(), m_argumentValue.AsValue(), &trResult),
              S_OK);
    EXPECT_EQ(trResult.GetPtr(), m_resolvedValue.AsValue());
    EXPECT_EQ(returnValue.getExactTypeCalls, 0U);
    ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U);
    EXPECT_EQ(GetStub().callFunctionRequests.at(0).pFunction, &m_function);
}

// -----------------------------------------------------------------------------
// The replacement and the restoration of the internal names
// -----------------------------------------------------------------------------

// Every internal name is replaced with its temporary replacement before the C# syntax analysis and restored back
// afterwards, since the syntax analysis cannot parse the `$` of an internal name.
TEST_F(StackMachineHelpersTest, ReplaceInternalNamesReplacesAndRestoresEveryInternalName)
{
    struct NameCase
    {
        std::string_view internalName;
        std::string_view replacement;
    };
    constexpr std::array<NameCase, 3> nameCases{{
        {"$exception", "__INTERNAL_DNCDBG_EXCEPTION_VARIABLE"},
        {"$pid", "__INTERNAL_DNCDBG_PID_VARIABLE"},
        {"$tid", "__INTERNAL_DNCDBG_TID_VARIABLE"},
    }};

    for (const NameCase &nameCase : nameCases)
    {
        std::string expression(nameCase.internalName);
        EvalStackMachine::ReplaceInternalNames(expression);
        EXPECT_EQ(expression, nameCase.replacement) << nameCase.internalName;

        EvalStackMachine::ReplaceInternalNames(expression, true);
        EXPECT_EQ(expression, nameCase.internalName) << nameCase.internalName;
    }
}

// Every occurrence of an internal name is replaced, including the occurrences of different names in one expression.
TEST_F(StackMachineHelpersTest, ReplaceInternalNamesReplacesEveryOccurrence)
{
    std::string expression = "$pid + $tid + $exception + $pid";
    EvalStackMachine::ReplaceInternalNames(expression);
    EXPECT_EQ(expression, "__INTERNAL_DNCDBG_PID_VARIABLE + __INTERNAL_DNCDBG_TID_VARIABLE + "
                          "__INTERNAL_DNCDBG_EXCEPTION_VARIABLE + __INTERNAL_DNCDBG_PID_VARIABLE");
}

// The restoration replaces every occurrence of a temporary replacement with the internal name that it holds.
TEST_F(StackMachineHelpersTest, ReplaceInternalNamesRestoresEveryOccurrence)
{
    std::string expression =
        "__INTERNAL_DNCDBG_PID_VARIABLE + __INTERNAL_DNCDBG_TID_VARIABLE + __INTERNAL_DNCDBG_PID_VARIABLE";
    EvalStackMachine::ReplaceInternalNames(expression, true);
    EXPECT_EQ(expression, "$pid + $tid + $pid");
}

// A text without an internal name is left unchanged: a marker alone, a name that starts with the marker but is not an
// internal name, and a text that only looks like a temporary replacement hold no internal name.
TEST_F(StackMachineHelpersTest, ReplaceInternalNamesLeavesOtherTextUnchanged)
{
    struct TextCase
    {
        std::string_view text;
        std::string_view expected;
    };
    constexpr std::array<TextCase, 7> textCases{{
        {"", ""},
        {"a.b", "a.b"},
        {"$", "$"},
        {"$unknown", "$unknown"},
        {"$pi", "$pi"},
        // The marker is a part of the internal name, so the marker that precedes the name stays in the text.
        {"$$pid", "$__INTERNAL_DNCDBG_PID_VARIABLE"},
        // The text holds no marker, so it is not searched for the internal names at all.
        {"__INTERNAL_DNCDBG_PID_VARIABLE", "__INTERNAL_DNCDBG_PID_VARIABLE"},
    }};

    for (const TextCase &textCase : textCases)
    {
        std::string expression(textCase.text);
        EvalStackMachine::ReplaceInternalNames(expression);
        EXPECT_EQ(expression, textCase.expected) << textCase.text;
    }
}

// The restoration leaves the text that holds no temporary replacement unchanged, including a text that already holds
// an internal name and a text that only looks like a temporary replacement.
TEST_F(StackMachineHelpersTest, ReplaceInternalNamesLeavesOtherTextUnchangedWhenRestoring)
{
    struct TextCase
    {
        std::string_view text;
        std::string_view expected;
    };
    constexpr std::array<TextCase, 7> textCases{{
        {"", ""},
        {"a.b", "a.b"},
        {"$pid", "$pid"},
        {"$unknown", "$unknown"},
        {"__INTERNAL_DNCDBG_OTHER", "__INTERNAL_DNCDBG_OTHER"},
        {"__INTERNAL_DNCDBG_PID", "__INTERNAL_DNCDBG_PID"},
        {"_INTERNAL_DNCDBG_PID_VARIABLE", "_INTERNAL_DNCDBG_PID_VARIABLE"},
    }};

    for (const TextCase &textCase : textCases)
    {
        std::string expression(textCase.text);
        EvalStackMachine::ReplaceInternalNames(expression, true);
        EXPECT_EQ(expression, textCase.expected) << textCase.text;
    }
}

// The restoration restores only the temporary replacements of an expression that also holds an internal name, which
// the replacement did not touch.
TEST_F(StackMachineHelpersTest, ReplaceInternalNamesRestoresOnlyTheReplacements)
{
    std::string expression = "__INTERNAL_DNCDBG_PID_VARIABLE + $tid";
    EvalStackMachine::ReplaceInternalNames(expression, true);
    EXPECT_EQ(expression, "$pid + $tid");

    EvalStackMachine::ReplaceInternalNames(expression);
    EXPECT_EQ(expression, "__INTERNAL_DNCDBG_PID_VARIABLE + __INTERNAL_DNCDBG_TID_VARIABLE");
}

// The replacement and the restoration return an expression to its original text, and repeating the replacement of the
// replaced text changes nothing, since the replaced text holds no internal name anymore.
TEST_F(StackMachineHelpersTest, ReplaceInternalNamesRoundTrip)
{
    const std::string expression = "$exception ?? ($pid + $tid) + $unknown";

    std::string replaced(expression);
    EvalStackMachine::ReplaceInternalNames(replaced);
    EXPECT_EQ(replaced, "__INTERNAL_DNCDBG_EXCEPTION_VARIABLE ?? (__INTERNAL_DNCDBG_PID_VARIABLE + "
                        "__INTERNAL_DNCDBG_TID_VARIABLE) + $unknown");

    std::string restored(replaced);
    EvalStackMachine::ReplaceInternalNames(restored, true);
    EXPECT_EQ(restored, expression);

    std::string replacedAgain(replaced);
    EvalStackMachine::ReplaceInternalNames(replacedAgain);
    EXPECT_EQ(replacedAgain, replaced);
}

} // unnamed namespace
