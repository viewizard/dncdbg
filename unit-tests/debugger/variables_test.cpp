// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Scopes, variables and members of the debuggee (src/debugger/variables.cpp): the scopes of a frame, the variables of
// a scope, the members of a value, and the evaluation and the assignment of the values of the debuggee.
//
// The variables layer resolves the thread of the process and the current exception of the thread through the managed
// debugging API, which the doubles of variables_test_util.h serve, and walks, evaluates, prints and builds the display
// text through the walkers, the format specifier parser, the expression evaluation, the evaluation helpers, the
// display text builder and the value printer, which are the doubles of variables_test_stub.cpp. The type names of the
// values are resolved through the real metadata layer, which is driven by the doubles of unit-tests/metadata/.
//
// The variables layer keeps its references in process-wide variables, so the fixture clears the references and the
// known frames of the types layer before and after every test, and every test starts and ends with the doubles set to
// their default results. The variables layer is compiled under the VariablesTest namespace (see
// unit-tests/CMakeLists.txt), so the tests share the test executable with the tests of the other debugger layers, which
// double the variables layer.

#include "config/config.h"
#include "debugger/variables.h"
#include "unit-tests/debugger/variables_test_util.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <algorithm>
#include <cstdint>
#include <deque>
#include <gtest/gtest.h>
#include <string>
#include <string_view>
#include <vector>

namespace
{

namespace Config = DNCDbg::Config;
namespace Variables = DNCDbg::Variables;

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameId;
using DNCDbg::FrameLevel;
using DNCDbg::Scope;
using DNCDbg::ThreadId;
using DNCDbg::Variable;
using DNCDbg::WSTRING;

using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeFunction;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeType;

using VariablesTestUtil::FakeHandleValue;
using VariablesTestUtil::FakeProcess;
using VariablesTestUtil::FakeThread;
using VariablesTestUtil::FakeValue;
using VariablesTestUtil::GetStub;
using VariablesTestUtil::VariablesStub;

// The thread and the frame level of the frame under test. The thread ID 0 is the invalid value of a thread ID, so the
// thread of the tests has a positive ID.
constexpr int threadId = 5;
constexpr int frameLevel = 2;

// The names of the variables and of the members of the values of the tests.
constexpr const char *pCountName = "count";
constexpr const char *pMessageName = "message";
constexpr const char *pWidgetName = "widget";
constexpr const char *pExceptionName = "$exception";
constexpr const char *pFirstMemberName = "first";
constexpr const char *pSecondMemberName = "second";
constexpr const char *pThirdMemberName = "third";
constexpr const char *pFourthMemberName = "fourth";

// The metadata type names of the values of the tests.
constexpr const char *pWidgetTypeName = "Ns.Widget";
constexpr const char *pBaseTypeName = "Ns.Base";
constexpr const char *pDerivedTypeName = "Ns.Derived";
constexpr const char *pExceptionTypeName = "System.InvalidOperationException";

// The addresses of the values of the tests, and the memory references that the debugger reports for them: the "0x"
// prefix followed by the address zero-padded to 16 hexadecimal digits.
constexpr CORDB_ADDRESS referenceAddress = 0x1234U;
constexpr CORDB_ADDRESS valueAddress = 0x5678U;
constexpr const char *pReferenceMemoryReference = "0x0000000000001234";
constexpr const char *pValueMemoryReference = "0x0000000000005678";

// The size in bytes of a value that is larger than the inline buffer that the variables layer uses to zero the
// storage of the `value` field of System.Nullable<T>, which makes the variables layer allocate a heap buffer.
constexpr uint32_t largeValueSize = 40U;

// The metadata name of System.Nullable<T>, which the variables layer matches as a whole.
constexpr const char *pNullableMetaDataName = "System.Nullable`1";

// The names and the types of the variables and the members that the variables layer creates by itself.
constexpr const char *pLocalsScopeName = "Locals";
constexpr const char *pStaticMembersName = "Static members";
constexpr const char *pMoreName = "[More]";
// The type that the variables layer reports for a variable whose type the walk did not provide, and the type that the
// metadata layer reports for a value without an exact type.
constexpr const char *pUnknownTypeName = "unknown";
constexpr const char *pUnknownDisplayTypeName = "<unknown>";
// The value that the variables layer reports for a member whose value the walk did not provide, and the text that
// reports a variable that the compiler optimized away.
constexpr const char *pErrorValueText = "<error>";
constexpr const char *pUnavailableValueText =
    "Cannot obtain value of the local variable or argument because it is not available at this instruction pointer, "
    "possibly because it has been optimized away.";
// The text that reports a variable that the scope does not have.
constexpr const char *pNotFoundText = "Variable name not found.";

// -----------------------------------------------------------------------------
// Helpers
// -----------------------------------------------------------------------------

// The fixture of the variables tests. The variables layer keeps the variables references in process-wide variables,
// which the debugger uses across the DAP requests and across the break sessions, so the fixture clears the references
// and the known frames before and after every test. The configuration is global state as well, so the fixture resets
// it to the default values, and every test starts and ends with the doubles set to their default results.
class VariablesLayerTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = VariablesStub{};
        Variables::Cleanup();
        FrameId::Cleanup();
        Config::Initialize({});
        Config::SetSupportsMemoryReferences(false);

        m_module.pMetaDataImport = &m_metadataImport;
        m_process.pThread = &m_thread;
        m_frameId = FrameId{ThreadId{threadId}, FrameLevel{frameLevel}};
    }

    void TearDown() override
    {
        Variables::Cleanup();
        FrameId::Cleanup();
        Config::Initialize({});
        Config::SetSupportsMemoryReferences(false);
        GetStub() = VariablesStub{};
    }

  public:

    // Returns the scopes that the variables layer reports for the frame of the fixture. The call must succeed.
    [[nodiscard]] std::vector<Scope> GetScopes()
    {
        std::vector<Scope> scopes;
        EXPECT_EQ(Variables::GetScopes(&m_process, m_frameId, scopes), S_OK);
        return scopes;
    }

    // Returns the variables that the variables layer reports for the variables reference `variablesReference`. The
    // call must succeed.
    [[nodiscard]] std::vector<Variable> GetVariables(uint32_t variablesReference)
    {
        std::vector<Variable> variables;
        EXPECT_EQ(Variables::GetVariables(&m_process, variablesReference, variables), S_OK);
        return variables;
    }

    // Returns the variables reference of the "Locals" scope of the frame of the fixture. The call must succeed.
    [[nodiscard]] uint32_t GetLocalsReference()
    {
        const std::vector<Scope> scopes = GetScopes();
        EXPECT_EQ(scopes.size(), 1U);
        return scopes.empty() ? 0U : scopes.front().variablesReference;
    }

    // Returns the variables of the "Locals" scope of the frame of the fixture. The call must succeed.
    [[nodiscard]] std::vector<Variable> GetLocals()
    {
        const uint32_t reference = GetLocalsReference();
        return reference != 0U ? GetVariables(reference) : std::vector<Variable>{};
    }

    // Returns the variables reference of the local variable `name` of the frame of the fixture, i.e. the reference
    // that the debugger uses to read the members of the value of the variable. The local variable must have children.
    [[nodiscard]] uint32_t GetLocalReference(const std::string &name)
    {
        const std::vector<Variable> locals = GetLocals();
        const auto findVariable = std::find_if(locals.cbegin(), locals.cend(),
                                               [&name](const Variable &variable) { return variable.name == name; });
        EXPECT_NE(findVariable, locals.cend()) << name;
        if (findVariable == locals.cend() || findVariable->variablesReference == 0U)
        {
            ADD_FAILURE() << "The local variable has no children: " << name;
            return 0U;
        }

        return findVariable->variablesReference;
    }

    // Resolves the variables reference of the local variable `name` and forgets the requests that the scope of the
    // frame made while it reported the local variables, so that a test checks the requests of the call it makes next.
    [[nodiscard]] uint32_t ResolveLocalReference(const std::string &name)
    {
        const uint32_t reference = GetLocalReference(name);
        GetStub().walkStackVarsCalls.clear();
        GetStub().printValueCalls.clear();
        return reference;
    }

    // Returns the children of the value of the local variable `name`, i.e. the members of the value as the debugger
    // reports them when the user expands the variable. The local variable must have children.
    [[nodiscard]] std::vector<Variable> GetChildrenOf(const std::string &name)
    {
        const uint32_t reference = GetLocalReference(name);
        return reference != 0U ? GetVariables(reference) : std::vector<Variable>{};
    }

    // Returns the member walk that lists the members of the value `pValue` in the frame of the fixture, i.e. the walk
    // that the debugger uses to read the members of a variables reference, and not the walk that checks whether a
    // value has children. The walk must have been made.
    [[nodiscard]] const VariablesStub::WalkMembersCall *FindMembersWalk(ICorDebugValue *pValue) const
    {
        const std::vector<VariablesStub::WalkMembersCall> &walks = GetStub().walkMembersCalls;
        const auto findWalk =
            std::find_if(walks.cbegin(), walks.cend(), [pValue](const VariablesStub::WalkMembersCall &walk)
        { return walk.pInputValue == pValue && walk.frameLevel == FrameLevel{frameLevel}; });
        EXPECT_NE(findWalk, walks.cend());
        return findWalk != walks.cend() ? &*findWalk : nullptr;
    }

    // Adds a local variable of the frame with the given name and value to the stack walk, and returns the variable.
    VariablesStub::StackVariable &AddLocal(const std::string &name, ICorDebugValue *pVariableValue)
    {
        VariablesStub::StackVariable &variable = GetStub().stackVariables.emplace_back();
        variable.name = name;
        variable.pValue = pVariableValue;
        return variable;
    }

    // Adds a member to the member list of the value `pValue` of the member walk, and returns the member, so a test
    // sets up the members of a value one by one.
    VariablesStub::Member &AddMember(ICorDebugValue *pValue, const std::string &name, ICorDebugValue *pMemberValue)
    {
        VariablesStub::Member &member = MembersOf(pValue).emplace_back();
        member.name = name;
        member.pValue = pMemberValue;
        return member;
    }

    // Makes `value` a value of the built-in type `elemType` and returns the exact type of the value, so the variables
    // layer resolves the display type name of the value to the name of the built-in type.
    FakeType &SetUpBuiltInTypeOfValue(FakeValue &value, CorElementType elemType)
    {
        m_elementTypes.emplace_back();
        FakeType &type = m_elementTypes.back();
        type.elemType = elemType;
        value.elemType = elemType;
        value.pExactType = &type;
        return type;
    }

    // Adds the class or the structure type named `metadataName` to the metadata of the debuggee and returns its exact
    // type, so the metadata layer resolves the display type name of the type.
    FakeType &AddType(const WSTRING &metadataName, CorElementType elemType = ELEMENT_TYPE_CLASS)
    {
        m_types.emplace_back();
        TypeGraph &graph = m_types.back();
        graph.typeDef = m_metadataImport.AddTypeDef(metadataName);
        graph.type.elemType = elemType;
        graph.type.pClass = &graph.typeClass;
        graph.typeClass.token = graph.typeDef;
        graph.typeClass.pModule = &m_module;
        return graph.type;
    }

    // Makes `value` a value of the class or the structure type named `metadataName`, which is added to the metadata of
    // the debuggee, and returns the exact type of the value.
    FakeType &SetUpTypeOfValue(FakeValue &value, const WSTRING &metadataName,
                               CorElementType elemType = ELEMENT_TYPE_CLASS)
    {
        FakeType &type = AddType(metadataName, elemType);
        value.elemType = elemType;
        value.pExactType = &type;
        return type;
    }

    // Returns the metadata name of a type of the debuggee, i.e. the wide text of the name.
    [[nodiscard]] static WSTRING MetadataName(std::string_view name)
    {
        return DNCDbg::ToUtf16(name);
    }

    // Returns the process, the thread and the frame of the debuggee.
    [[nodiscard]] FakeProcess &GetProcess()
    {
        return m_process;
    }

    [[nodiscard]] FakeThread &GetThread()
    {
        return m_thread;
    }

    [[nodiscard]] FrameId GetFrameId() const
    {
        return m_frameId;
    }

    // Adds a value of the fake debuggee and returns it, so a test wires the value to the types and the members it
    // needs. The fixture owns the values, so a value stays alive while the teardown of the test releases the
    // variables references that point to it (see Variables::Cleanup()).
    FakeValue &AddValue()
    {
        return m_values.emplace_back();
    }

    // Adds a pinned handle of a value of the fake debuggee and returns it. The fixture owns the handles for the same
    // lifetime reason as the values above.
    FakeHandleValue &AddHandle()
    {
        return m_handles.emplace_back();
    }

  private:

    // Returns the member list that the member walk reports for the value `pValue`, and creates the list on first use.
    std::vector<VariablesStub::Member> &MembersOf(ICorDebugValue *pValue)
    {
        for (VariablesStub::MemberList &list : GetStub().memberLists)
        {
            if (list.pValue == pValue)
            {
                return list.members;
            }
        }

        GetStub().memberLists.emplace_back();
        GetStub().memberLists.back().pValue = pValue;
        return GetStub().memberLists.back().members;
    }

    // A type of the metadata of the debuggee: the type definition of the metadata import that the type resolves to
    // and the class that declares the type definition.
    struct TypeGraph
    {
        mdTypeDef typeDef{mdTypeDefNil};
        FakeType type;
        FakeClass typeClass;
    };

    // The metadata of the module of the debuggee, the thread and the process of the debuggee, and the frame of the
    // thread that the tests report the variables of.
    FakeMetaDataImport m_metadataImport;
    FakeModule m_module;
    FakeThread m_thread;
    FakeProcess m_process;
    FrameId m_frameId;

    // The types that the tests wire the values to. The containers are std::deque, because the tests keep pointers to
    // the types while they create more types.
    std::deque<TypeGraph> m_types;
    std::deque<FakeType> m_elementTypes;

    // The values and the pinned handles of the values that the tests create. The containers are std::deque, because
    // the tests keep pointers to the values while they create more values (see the comment of AddValue()).
    std::deque<FakeValue> m_values;
    std::deque<FakeHandleValue> m_handles;
};

// -----------------------------------------------------------------------------
// GetScopes()
// -----------------------------------------------------------------------------

// A frame without local variables and without a thrown exception has no variables, so the "Locals" scope of the frame
// has no variables reference and the debugger reports no children for the scope.
TEST_F(VariablesLayerTest, GetScopesReportsScopeWithoutVariables)
{
    const std::vector<Scope> scopes = GetScopes();

    ASSERT_EQ(scopes.size(), 1U);
    EXPECT_EQ(scopes.front().name, pLocalsScopeName);
    EXPECT_EQ(scopes.front().variablesReference, 0U);

    // The frame has no exception, so the variables layer checks the stack variables of the frame for the scope.
    ASSERT_EQ(GetStub().walkStackVarsCalls.size(), 1U);
    const VariablesStub::WalkStackVarsCall &walk = GetStub().walkStackVarsCalls.back();
    EXPECT_EQ(walk.pThread, static_cast<ICorDebugThread *>(&GetThread()));
    EXPECT_EQ(walk.frameLevel.GetScalarValue(), frameLevel);
    EXPECT_EQ(GetProcess().getThreadRequests, (std::vector<DWORD>{static_cast<DWORD>(threadId)}));
}

// A frame with local variables reports the variables reference of the "Locals" scope, which the debugger uses to
// read the variables of the scope.
TEST_F(VariablesLayerTest, GetScopesReportsReferenceOfLocalVariables)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    AddLocal(pCountName, count.AsValue());

    const std::vector<Scope> scopes = GetScopes();

    ASSERT_EQ(scopes.size(), 1U);
    EXPECT_EQ(scopes.front().name, pLocalsScopeName);
    EXPECT_EQ(scopes.front().variablesReference, 1U);
}

// A thrown exception is reported as a variable of the scope, so a frame that has only an exception reports a
// variables reference without walking the variables of the frame.
TEST_F(VariablesLayerTest, GetScopesCountsExceptionAsVariable)
{
    FakeValue &exception = AddValue();
    SetUpTypeOfValue(exception, MetadataName(pExceptionTypeName));
    GetThread().pException = exception.AsValue();

    const std::vector<Scope> scopes = GetScopes();

    ASSERT_EQ(scopes.size(), 1U);
    EXPECT_EQ(scopes.front().variablesReference, 1U);
    EXPECT_EQ(GetStub().walkStackVarsCalls.size(), 0U);
    EXPECT_EQ(GetThread().getCurrentExceptionCalls, 1U);
}

// A thread without a thrown exception reports a null exception value, which the variables layer does not count as a
// variable of the scope.
TEST_F(VariablesLayerTest, GetScopesIgnoresNullException)
{
    GetThread().pException = nullptr;

    const std::vector<Scope> scopes = GetScopes();

    ASSERT_EQ(scopes.size(), 1U);
    EXPECT_EQ(scopes.front().variablesReference, 0U);
    EXPECT_EQ(GetStub().walkStackVarsCalls.size(), 1U);
}

// A thread whose exception cannot be read has no exception variable, so the scope reports the variables of the frame.
TEST_F(VariablesLayerTest, GetScopesReportsVariablesWhenExceptionRequestFails)
{
    GetThread().getCurrentExceptionResult = E_FAIL;

    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    AddLocal(pCountName, count.AsValue());

    const std::vector<Scope> scopes = GetScopes();

    ASSERT_EQ(scopes.size(), 1U);
    EXPECT_EQ(scopes.front().variablesReference, 1U);
}

// A scope that reports no variables does not consume a variables reference, so the references of the scopes and of
// the variables are numbered sequentially.
TEST_F(VariablesLayerTest, GetScopesNumbersReferencesSequentially)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    AddLocal(pCountName, count.AsValue());

    const std::vector<Scope> firstScopes = GetScopes();
    const std::vector<Scope> secondScopes = GetScopes();

    ASSERT_EQ(firstScopes.size(), 1U);
    ASSERT_EQ(secondScopes.size(), 1U);
    EXPECT_EQ(firstScopes.front().variablesReference, 1U);
    EXPECT_EQ(secondScopes.front().variablesReference, 2U);
}

// A frame that the debugger does not know (the debuggee was continued after the frame was reported) has no scopes.
TEST_F(VariablesLayerTest, GetScopesFailsForUnknownFrame)
{
    FrameId::Cleanup();

    std::vector<Scope> scopes;
    EXPECT_EQ(Variables::GetScopes(&GetProcess(), GetFrameId(), scopes), E_FAIL);
    EXPECT_TRUE(scopes.empty());
    EXPECT_TRUE(GetProcess().getThreadRequests.empty());
}

// A process in which the thread of the frame does not exist fails the request, and the scopes of the caller stay
// empty.
TEST_F(VariablesLayerTest, GetScopesPropagatesThreadFailure)
{
    GetProcess().getThreadResult = E_FAIL;

    std::vector<Scope> scopes;
    EXPECT_EQ(Variables::GetScopes(&GetProcess(), GetFrameId(), scopes), E_FAIL);
    EXPECT_TRUE(scopes.empty());
}

// A failure of the variable walk of the frame fails the request.
TEST_F(VariablesLayerTest, GetScopesPropagatesVariableWalkFailure)
{
    GetStub().walkStackVarsResult = E_FAIL;

    std::vector<Scope> scopes;
    EXPECT_EQ(Variables::GetScopes(&GetProcess(), GetFrameId(), scopes), E_FAIL);
    EXPECT_TRUE(scopes.empty());
}

// -----------------------------------------------------------------------------
// GetVariables(): the variables of a scope
// -----------------------------------------------------------------------------

// A local variable of a built-in type reports its name, the value that the value printer reports, the display type
// name of its type and the evaluate name that the debugger uses to evaluate the variable, and no variables reference,
// since a built-in type has no members.
TEST_F(VariablesLayerTest, GetVariablesReportsLocalVariable)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    AddLocal(pCountName, count.AsValue());
    GetStub().valueText = "42";

    const std::vector<Variable> locals = GetLocals();

    ASSERT_EQ(locals.size(), 1U);
    EXPECT_EQ(locals.front().name, pCountName);
    EXPECT_EQ(locals.front().evaluateName, pCountName);
    EXPECT_EQ(locals.front().value, "42");
    EXPECT_EQ(locals.front().type, "int");
    EXPECT_EQ(locals.front().variablesReference, 0U);
    EXPECT_TRUE(locals.front().memoryReference.empty());
    EXPECT_EQ(GetStub().walkMembersCalls.size(), 0U);

    ASSERT_EQ(GetStub().printValueCalls.size(), 1U);
    const VariablesStub::PrintValueCall &print = GetStub().printValueCalls.front();
    EXPECT_EQ(print.pThread, static_cast<ICorDebugThread *>(&GetThread()));
    EXPECT_EQ(print.pValue, count.AsValue());
    EXPECT_EQ(print.specifier, FormatSpecifier::None);
}

// The local variables of the scope are reported in the order the stack walk offers them.
TEST_F(VariablesLayerTest, GetVariablesReportsLocalsInWalkOrder)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    FakeValue &message = AddValue();
    SetUpTypeOfValue(message, MetadataName("System.String"), ELEMENT_TYPE_STRING);
    AddLocal(pCountName, count.AsValue());
    AddLocal(pMessageName, message.AsValue());

    const std::vector<Variable> locals = GetLocals();

    ASSERT_EQ(locals.size(), 2U);
    EXPECT_EQ(locals.at(0).name, pCountName);
    EXPECT_EQ(locals.at(1).name, pMessageName);
    EXPECT_EQ(locals.at(1).type, "string");
    EXPECT_EQ(GetStub().walkStackVarsCalls.back().offeredNames, (std::vector<std::string>{pCountName, pMessageName}));
}

// A thrown exception is reported before the local variables of the scope, as the variable `$exception`.
TEST_F(VariablesLayerTest, GetVariablesReportsExceptionBeforeLocals)
{
    FakeValue &exception = AddValue();
    SetUpTypeOfValue(exception, MetadataName(pExceptionTypeName));
    GetThread().pException = exception.AsValue();

    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    AddLocal(pCountName, count.AsValue());

    const std::vector<Variable> locals = GetLocals();

    ASSERT_EQ(locals.size(), 2U);
    EXPECT_EQ(locals.at(0).name, pExceptionName);
    EXPECT_EQ(locals.at(0).evaluateName, pExceptionName);
    EXPECT_EQ(locals.at(0).type, pExceptionTypeName);
    EXPECT_EQ(locals.at(0).variablesReference, 0U);
    EXPECT_EQ(locals.at(1).name, pCountName);
}

// A variable that the compiler optimized away is reported with the fallback type name that the walk provides and the
// text that explains why the value is not available.
TEST_F(VariablesLayerTest, GetVariablesReportsUnavailableVariable)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    VariablesStub::StackVariable &variable = AddLocal(pCountName, count.AsValue());
    variable.getValueResult = CORDBG_E_IL_VAR_NOT_AVAILABLE;
    variable.fallbackTypeName = "int";

    const std::vector<Variable> locals = GetLocals();

    ASSERT_EQ(locals.size(), 1U);
    EXPECT_EQ(locals.front().name, pCountName);
    EXPECT_EQ(locals.front().type, "int");
    EXPECT_EQ(locals.front().value, pUnavailableValueText);
    EXPECT_EQ(locals.front().variablesReference, 0U);
    EXPECT_EQ(GetStub().printValueCalls.size(), 0U);
}

// A variable that the compiler optimized away and whose type the walk does not provide is reported with the unknown
// type instead of the display type name of the metadata layer.
TEST_F(VariablesLayerTest, GetVariablesReportsUnknownTypeOfUnavailableVariable)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    VariablesStub::StackVariable &variable = AddLocal(pCountName, count.AsValue());
    variable.getValueResult = CORDBG_E_IL_VAR_NOT_AVAILABLE;

    const std::vector<Variable> locals = GetLocals();

    ASSERT_EQ(locals.size(), 1U);
    EXPECT_EQ(locals.front().type, pUnknownTypeName);
    EXPECT_EQ(locals.front().value, pUnavailableValueText);
}

// A variable whose value cannot be read is skipped, and the remaining variables of the scope are still reported.
TEST_F(VariablesLayerTest, GetVariablesSkipsVariableWithoutValue)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    VariablesStub::StackVariable &failed = AddLocal(pMessageName, count.AsValue());
    failed.getValueResult = E_FAIL;
    AddLocal(pCountName, count.AsValue());

    const std::vector<Variable> locals = GetLocals();

    ASSERT_EQ(locals.size(), 1U);
    EXPECT_EQ(locals.front().name, pCountName);
}

// A variable whose value cannot be printed is skipped as well, so a value that the value printer cannot handle does
// not prevent the debugger from reporting the other variables of the scope.
TEST_F(VariablesLayerTest, GetVariablesSkipsVariableWhosePrintFails)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    AddLocal(pCountName, count.AsValue());
    GetStub().printValueResult = E_FAIL;

    const std::vector<Variable> locals = GetLocals();

    EXPECT_TRUE(locals.empty());
}

// The fallback type name that the walk provides replaces the display type name that the metadata layer resolves for
// the value of the variable.
TEST_F(VariablesLayerTest, GetVariablesUsesFallbackTypeName)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    VariablesStub::StackVariable &variable = AddLocal(pCountName, count.AsValue());
    variable.fallbackTypeName = "MyLiteral";

    const std::vector<Variable> locals = GetLocals();

    ASSERT_EQ(locals.size(), 1U);
    EXPECT_EQ(locals.front().type, "MyLiteral");
}

// A value without an exact type has no display type name, which the metadata layer reports as the unknown type.
TEST_F(VariablesLayerTest, GetVariablesReportsUnknownDisplayTypeName)
{
    FakeValue &count = AddValue();
    count.elemType = ELEMENT_TYPE_I4;
    AddLocal(pCountName, count.AsValue());

    const std::vector<Variable> locals = GetLocals();

    ASSERT_EQ(locals.size(), 1U);
    EXPECT_EQ(locals.front().type, pUnknownDisplayTypeName);
}

// The address of a reference value is the memory reference of the variable, which the debugger reports when the
// client supports memory references.
TEST_F(VariablesLayerTest, GetVariablesReportsMemoryReferenceOfReferenceValue)
{
    Config::SetSupportsMemoryReferences(true);

    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    count.referenceValue = referenceAddress;
    AddLocal(pCountName, count.AsValue());

    const std::vector<Variable> locals = GetLocals();

    ASSERT_EQ(locals.size(), 1U);
    EXPECT_EQ(locals.front().memoryReference, pReferenceMemoryReference);
    EXPECT_EQ(count.getReferenceValueCalls, 1U);
    EXPECT_EQ(count.getAddressCalls, 0U);
}

// The address of a value that is not a reference value is the memory reference of the variable.
TEST_F(VariablesLayerTest, GetVariablesReportsMemoryReferenceOfValue)
{
    Config::SetSupportsMemoryReferences(true);

    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    count.supportReferenceValue = false;
    count.address = valueAddress;
    AddLocal(pCountName, count.AsValue());

    const std::vector<Variable> locals = GetLocals();

    ASSERT_EQ(locals.size(), 1U);
    EXPECT_EQ(locals.front().memoryReference, pValueMemoryReference);
    EXPECT_EQ(count.getReferenceValueCalls, 0U);
    EXPECT_EQ(count.getAddressCalls, 1U);
}

// A client that does not support memory references gets no memory reference, and the addresses of the values are not
// read.
TEST_F(VariablesLayerTest, GetVariablesSkipsMemoryReferenceWithoutSupport)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    count.referenceValue = referenceAddress;
    AddLocal(pCountName, count.AsValue());

    const std::vector<Variable> locals = GetLocals();

    ASSERT_EQ(locals.size(), 1U);
    EXPECT_TRUE(locals.front().memoryReference.empty());
    EXPECT_EQ(count.getReferenceValueCalls, 0U);
    EXPECT_EQ(count.getAddressCalls, 0U);
}

// A variable whose memory reference cannot be read is skipped, and the remaining variables of the scope are still
// reported.
TEST_F(VariablesLayerTest, GetVariablesSkipsVariableWithoutMemoryReference)
{
    Config::SetSupportsMemoryReferences(true);

    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    count.supportReferenceValue = false;
    count.getAddressResult = E_FAIL;
    AddLocal(pCountName, count.AsValue());

    const std::vector<Variable> locals = GetLocals();

    EXPECT_TRUE(locals.empty());
}

// A value of a reference type is pinned when the client supports memory references, so the value of the variables
// reference is the pinned handle, which survives the continue-break cycles of the debuggee.
TEST_F(VariablesLayerTest, GetVariablesPinsValueOfReferenceType)
{
    Config::SetSupportsMemoryReferences(true);

    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeHandleValue &handle = AddHandle();
    widget.pHandleValue = &handle;
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    // Like the managed debugging API, the pinned handle is the value that it pins, so the member walk reports the
    // members of the value for the handle as well.
    AddMember(handle.AsValue(), pFirstMemberName, first.AsValue());
    AddLocal(pWidgetName, widget.AsValue());

    const uint32_t reference = GetLocalReference(pWidgetName);
    ASSERT_NE(reference, 0U);

    EXPECT_EQ(widget.createHandleCalls, 1U);
    EXPECT_EQ(widget.createdHandleTypes, (std::vector<CorDebugHandleType>{CorDebugHandleType::HANDLE_PINNED}));
    EXPECT_EQ(handle.handleType, CorDebugHandleType::HANDLE_PINNED);
    EXPECT_EQ(handle.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(handle.pExactType, widget.pExactType);

    // The members of the value are read through the pinned handle, which keeps the value alive.
    const std::vector<Variable> children = GetVariables(reference);

    ASSERT_EQ(children.size(), 1U);
    EXPECT_EQ(children.front().name, pFirstMemberName);
    const VariablesStub::WalkMembersCall *pWalk = FindMembersWalk(handle.AsValue());
    ASSERT_NE(pWalk, nullptr);
    EXPECT_EQ(pWalk->offeredNames, (std::vector<std::string>{pFirstMemberName}));
}

// A null reference is not pinned, so the value of the variables reference is the reference value itself.
TEST_F(VariablesLayerTest, GetVariablesDoesNotPinNullReference)
{
    Config::SetSupportsMemoryReferences(true);

    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeHandleValue &handle = AddHandle();
    widget.pHandleValue = &handle;
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddLocal(pWidgetName, widget.AsValue());
    GetStub().dereferencedValueIsNull = TRUE;

    const uint32_t reference = GetLocalReference(pWidgetName);
    ASSERT_NE(reference, 0U);

    EXPECT_EQ(widget.createHandleCalls, 0U);
    const std::vector<Variable> children = GetVariables(reference);

    ASSERT_EQ(children.size(), 1U);
    const VariablesStub::WalkMembersCall *pWalk = FindMembersWalk(widget.AsValue());
    ASSERT_NE(pWalk, nullptr);
}

// A variable of a type that has members reports a variables reference, which the debugger uses to read the members of
// the value of the variable.
TEST_F(VariablesLayerTest, GetVariablesReportsReferenceOfVariableWithMembers)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> locals = GetLocals();

    ASSERT_EQ(locals.size(), 1U);
    EXPECT_EQ(locals.front().name, pWidgetName);
    EXPECT_EQ(locals.front().type, pWidgetTypeName);
    // The scope of the local variables is the reference 1, so the members of the value of the variable are the
    // reference 2.
    EXPECT_EQ(locals.front().variablesReference, 2U);
    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);
    EXPECT_EQ(GetStub().walkMembersCalls.back().pInputValue, widget.AsValue());
}

// A value without members reports no variables reference, so the debugger reports no children for the variable.
TEST_F(VariablesLayerTest, GetVariablesReportsNoReferenceForVariableWithoutMembers)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> locals = GetLocals();

    ASSERT_EQ(locals.size(), 1U);
    EXPECT_EQ(locals.front().variablesReference, 0U);
    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);
    EXPECT_TRUE(GetStub().walkMembersCalls.back().offeredNames.empty());
}

// Every variable with members consumes a variables reference of its own, so the debugger resolves the value of each
// variable separately.
TEST_F(VariablesLayerTest, GetVariablesNumbersReferencesOfVariables)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddLocal(pWidgetName, widget.AsValue());
    AddLocal(pMessageName, widget.AsValue());

    const std::vector<Variable> locals = GetLocals();

    ASSERT_EQ(locals.size(), 2U);
    EXPECT_EQ(locals.at(0).variablesReference, 2U);
    EXPECT_EQ(locals.at(1).variablesReference, 3U);
}

// A variables reference that the debugger did not create has no variables.
TEST_F(VariablesLayerTest, GetVariablesFailsForUnknownReference)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    AddLocal(pCountName, count.AsValue());
    ASSERT_EQ(GetLocals().size(), 1U);

    // The references are numbered starting from 1, so the reference 0 and the references beyond the reference of the
    // scope of the local variables have no variables.
    std::vector<Variable> variables;
    EXPECT_EQ(Variables::GetVariables(&GetProcess(), 0U, variables), E_FAIL);
    EXPECT_EQ(Variables::GetVariables(&GetProcess(), 2U, variables), E_FAIL);
    EXPECT_TRUE(variables.empty());
}

// The variables references do not survive the continue of the debuggee, which cleans up the state of the variables
// layer.
TEST_F(VariablesLayerTest, CleanupForgetsReferences)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    AddLocal(pCountName, count.AsValue());
    ASSERT_EQ(GetLocals().size(), 1U);

    Variables::Cleanup();

    std::vector<Variable> variables;
    EXPECT_EQ(Variables::GetVariables(&GetProcess(), 1U, variables), E_FAIL);
    EXPECT_TRUE(variables.empty());
}

// A process in which the thread of the frame does not exist fails the request, and the variables of the caller stay
// empty.
TEST_F(VariablesLayerTest, GetVariablesPropagatesThreadFailure)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    AddLocal(pCountName, count.AsValue());
    const std::vector<Scope> scopes = GetScopes();
    ASSERT_EQ(scopes.size(), 1U);

    GetProcess().getThreadResult = E_FAIL;

    std::vector<Variable> variables;
    EXPECT_EQ(Variables::GetVariables(&GetProcess(), scopes.front().variablesReference, variables), E_FAIL);
    EXPECT_TRUE(variables.empty());
}

// A failure of the variable walk of the frame fails the request.
TEST_F(VariablesLayerTest, GetVariablesPropagatesVariableWalkFailure)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    AddLocal(pCountName, count.AsValue());
    const std::vector<Scope> scopes = GetScopes();
    ASSERT_EQ(scopes.size(), 1U);

    GetStub().walkStackVarsResult = E_FAIL;

    std::vector<Variable> variables;
    EXPECT_EQ(Variables::GetVariables(&GetProcess(), scopes.front().variablesReference, variables), E_FAIL);
    EXPECT_TRUE(variables.empty());
}

// -----------------------------------------------------------------------------
// GetVariables(): the members of a value
// -----------------------------------------------------------------------------

// The members of a value report their names, the values that the value printer reports and the display type names of
// their types, and the evaluate names that the debugger uses to evaluate the members of the value.
TEST_F(VariablesLayerTest, GetChildrenReportsMembers)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    FakeValue &second = AddValue();
    SetUpTypeOfValue(second, MetadataName("Ns.Child"));
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddMember(widget.AsValue(), pSecondMemberName, second.AsValue());
    AddLocal(pWidgetName, widget.AsValue());
    GetStub().valueText = "42";

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    ASSERT_EQ(children.size(), 2U);
    EXPECT_EQ(children.at(0).name, pFirstMemberName);
    EXPECT_EQ(children.at(0).evaluateName, std::string(pWidgetName) + "." + pFirstMemberName);
    EXPECT_EQ(children.at(0).value, "42");
    EXPECT_EQ(children.at(0).type, "int");
    EXPECT_TRUE(children.at(0).memoryReference.empty());

    EXPECT_EQ(children.at(1).name, pSecondMemberName);
    EXPECT_EQ(children.at(1).evaluateName, std::string(pWidgetName) + "." + pSecondMemberName);
    EXPECT_EQ(children.at(1).type, "Ns.Child");

    // The members of the value are visited in the frame of the reference and with the specifier of the reference, and
    // the walk reports no setter data, since the listing of the members does not assign them.
    const VariablesStub::WalkMembersCall *pWalk = FindMembersWalk(widget.AsValue());
    ASSERT_NE(pWalk, nullptr);
    EXPECT_EQ(pWalk->specifier, FormatSpecifier::None);
    EXPECT_FALSE(pWalk->provideSetterData);
    EXPECT_EQ(pWalk->offeredNames, (std::vector<std::string>{pFirstMemberName, pSecondMemberName}));
}

// An indexer of a value is a member whose name is enclosed in brackets, so the evaluate name of the member does not
// separate the name from the name of the value with a dot.
TEST_F(VariablesLayerTest, GetChildrenReportsIndexerWithoutDot)
{
    FakeValue &list = AddValue();
    SetUpTypeOfValue(list, MetadataName(pWidgetTypeName));
    FakeValue &element = AddValue();
    SetUpBuiltInTypeOfValue(element, ELEMENT_TYPE_I4);
    AddMember(list.AsValue(), "[0]", element.AsValue());
    AddLocal(pWidgetName, list.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    ASSERT_EQ(children.size(), 1U);
    EXPECT_EQ(children.front().name, "[0]");
    EXPECT_EQ(children.front().evaluateName, std::string(pWidgetName) + "[0]");
}

// The members that hide the members of a base type get the display name of the type that declares them, and their
// evaluate name is empty, since the expression evaluator does not support the cast that resolves a hidden member. The
// walk reports the members of the derived type first, so the member of the base type is the one that is renamed.
TEST_F(VariablesLayerTest, GetChildrenRenamesInheritedMembers)
{
    FakeValue &derived = AddValue();
    SetUpTypeOfValue(derived, MetadataName(pDerivedTypeName));
    FakeType &baseType = AddType(MetadataName(pBaseTypeName));

    FakeValue &derivedFirst = AddValue();
    SetUpBuiltInTypeOfValue(derivedFirst, ELEMENT_TYPE_I4);
    FakeValue &baseFirst = AddValue();
    SetUpBuiltInTypeOfValue(baseFirst, ELEMENT_TYPE_I4);

    AddMember(derived.AsValue(), pFirstMemberName, derivedFirst.AsValue());
    VariablesStub::Member &baseMember = AddMember(derived.AsValue(), pFirstMemberName, baseFirst.AsValue());
    baseMember.pOwnerType = &baseType;
    AddLocal(pWidgetName, derived.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    ASSERT_EQ(children.size(), 2U);
    EXPECT_EQ(children.at(0).name, pFirstMemberName);
    EXPECT_EQ(children.at(0).evaluateName, std::string(pWidgetName) + "." + pFirstMemberName);
    EXPECT_EQ(children.at(1).name, std::string(pFirstMemberName) + " (" + pBaseTypeName + ")");
    EXPECT_TRUE(children.at(1).evaluateName.empty());
}

// A member whose value the walk does not provide reports the error value and no variables reference, and the type
// that the walk reports for the member.
TEST_F(VariablesLayerTest, GetChildrenReportsErrorValueForMemberWithoutValue)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    VariablesStub::Member &failed = AddMember(widget.AsValue(), pFirstMemberName, nullptr);
    failed.getValueResult = E_FAIL;
    failed.realDisplayTypeName = "int";
    AddMember(widget.AsValue(), pSecondMemberName, nullptr);
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    ASSERT_EQ(children.size(), 2U);
    EXPECT_EQ(children.at(0).name, pFirstMemberName);
    EXPECT_EQ(children.at(0).value, pErrorValueText);
    EXPECT_EQ(children.at(0).type, "int");
    EXPECT_EQ(children.at(0).variablesReference, 0U);
    EXPECT_EQ(children.at(1).name, pSecondMemberName);
    EXPECT_EQ(children.at(1).value, pErrorValueText);
    EXPECT_TRUE(children.at(1).type.empty());
}

// A member whose value the value printer cannot print reports the error value, and the remaining members of the value
// are still reported.
TEST_F(VariablesLayerTest, GetChildrenReportsErrorValueWhenPrintFails)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddLocal(pWidgetName, widget.AsValue());

    // The value of the local variable itself is printed when the scope reports the local variables, so the failure is
    // set up after the reference of the variable is resolved.
    const uint32_t reference = ResolveLocalReference(pWidgetName);
    ASSERT_NE(reference, 0U);
    GetStub().printValueResult = E_FAIL;

    const std::vector<Variable> children = GetVariables(reference);

    ASSERT_EQ(children.size(), 1U);
    EXPECT_EQ(children.front().value, pErrorValueText);
    EXPECT_EQ(children.front().type, "int");
}

// The display type name that the walk reports for a member replaces the display type name that the metadata layer
// resolves for the value of the member, so the metadata of the value is not read.
TEST_F(VariablesLayerTest, GetChildrenUsesRealDisplayTypeName)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    VariablesStub::Member &member = AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    member.realDisplayTypeName = "MyLiteral";
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    ASSERT_EQ(children.size(), 1U);
    EXPECT_EQ(children.front().type, "MyLiteral");
    EXPECT_EQ(first.getExactTypeCalls, 0U);
}

// The value of a member without an exact type has no display type name, which the metadata layer reports as the
// unknown type.
TEST_F(VariablesLayerTest, GetChildrenReportsUnknownDisplayTypeName)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    first.elemType = ELEMENT_TYPE_I4;
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    ASSERT_EQ(children.size(), 1U);
    EXPECT_EQ(children.front().type, pUnknownDisplayTypeName);
}

// A member of a class type reports a variables reference of its own, and the members of its value are the members of
// that value instead of the members of the value that holds it.
TEST_F(VariablesLayerTest, GetChildrenReportsMembersOfNestedValue)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &child = AddValue();
    SetUpTypeOfValue(child, MetadataName("Ns.Child"));
    FakeValue &childField = AddValue();
    SetUpBuiltInTypeOfValue(childField, ELEMENT_TYPE_I4);
    AddMember(child.AsValue(), pSecondMemberName, childField.AsValue());
    AddMember(widget.AsValue(), pFirstMemberName, child.AsValue());
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    ASSERT_EQ(children.size(), 1U);
    EXPECT_EQ(children.front().type, "Ns.Child");
    // The scope of the local variables is the reference 1, the members of the value of the local variable are the
    // reference 2, so the members of the value of the member are the reference 3.
    EXPECT_EQ(children.front().variablesReference, 3U);

    const std::vector<Variable> grandchildren = GetVariables(children.front().variablesReference);

    ASSERT_EQ(grandchildren.size(), 1U);
    EXPECT_EQ(grandchildren.front().name, pSecondMemberName);
    EXPECT_EQ(grandchildren.front().evaluateName,
              std::string(pWidgetName) + "." + pFirstMemberName + "." + pSecondMemberName);
}

// The display text of the DebuggerDisplayAttribute of a member is built from the attribute text, which takes
// precedence over the value printer.
TEST_F(VariablesLayerTest, GetChildrenReportsDebuggerDisplayText)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    VariablesStub::Member &member = AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    member.customDisplayTextWithEval = "first = {first}";
    AddLocal(pWidgetName, widget.AsValue());
    GetStub().debuggerDisplayText = "first = 42";
    GetStub().valueText = "42";

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    ASSERT_EQ(children.size(), 1U);
    EXPECT_EQ(children.front().value, "first = 42");
    EXPECT_EQ(children.front().type, "int");
    EXPECT_EQ(GetStub().createTextWithEvalPartsRequests, (std::vector<std::string>{"first = {first}"}));
    ASSERT_EQ(GetStub().buildTextWithEvalCalls.size(), 1U);
    const VariablesStub::BuildTextWithEvalCall &build = GetStub().buildTextWithEvalCalls.front();
    EXPECT_EQ(build.pThread, static_cast<ICorDebugThread *>(&GetThread()));
    EXPECT_EQ(build.pForcedThisValue, first.AsValue());

    // The value printer printed the value of the local variable only, since the attribute text replaced the value of
    // the member.
    ASSERT_EQ(GetStub().printValueCalls.size(), 1U);
    EXPECT_EQ(GetStub().printValueCalls.back().pValue, widget.AsValue());
}

// A value with static members reports the "Static members" entry after its instance members, and the entry resolves
// only the static members of the value.
TEST_F(VariablesLayerTest, GetChildrenReportsStaticMembersEntry)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    FakeValue &second = AddValue();
    SetUpBuiltInTypeOfValue(second, ELEMENT_TYPE_I4);
    VariablesStub::Member &staticMember = AddMember(widget.AsValue(), pSecondMemberName, second.AsValue());
    staticMember.isStatic = true;
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    ASSERT_EQ(children.size(), 2U);
    EXPECT_EQ(children.at(0).name, pFirstMemberName);

    const Variable &staticMembers = children.at(1);
    EXPECT_EQ(staticMembers.name, pStaticMembersName);
    // The entry is a fake variable that reports the display type name of the value as its evaluate name and no type.
    EXPECT_EQ(staticMembers.evaluateName, pWidgetTypeName);
    EXPECT_TRUE(staticMembers.type.empty());
    EXPECT_TRUE(staticMembers.value.empty());
    EXPECT_EQ(staticMembers.variablesReference, 3U);

    const std::vector<Variable> staticChildren = GetVariables(staticMembers.variablesReference);

    ASSERT_EQ(staticChildren.size(), 1U);
    EXPECT_EQ(staticChildren.front().name, pSecondMemberName);
    EXPECT_EQ(staticChildren.front().evaluateName, pWidgetTypeName + std::string(".") + pSecondMemberName);
}

// A value without static members reports no "Static members" entry.
TEST_F(VariablesLayerTest, GetChildrenReportsNoStaticMembersEntryWithoutStaticMembers)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    ASSERT_EQ(children.size(), 1U);
    EXPECT_EQ(children.front().name, pFirstMemberName);
}

// The members of a value are reported in pages: a member that does not fit the page of the members is replaced by the
// "[More]" entry, which resolves the remaining members of the value.
TEST_F(VariablesLayerTest, GetChildrenPagesMembers)
{
    Config::Initialize({{"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "2"}});

    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    FakeValue &second = AddValue();
    SetUpBuiltInTypeOfValue(second, ELEMENT_TYPE_I4);
    FakeValue &third = AddValue();
    SetUpBuiltInTypeOfValue(third, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddMember(widget.AsValue(), pSecondMemberName, second.AsValue());
    AddMember(widget.AsValue(), pThirdMemberName, third.AsValue());
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    ASSERT_EQ(children.size(), 3U);
    EXPECT_EQ(children.at(0).name, pFirstMemberName);
    EXPECT_EQ(children.at(1).name, pSecondMemberName);

    const Variable &more = children.at(2);
    EXPECT_EQ(more.name, pMoreName);
    // The entry is a fake variable that reports the evaluate name of the value and no value and no type of its own.
    EXPECT_EQ(more.evaluateName, pWidgetName);
    EXPECT_TRUE(more.type.empty());
    EXPECT_TRUE(more.value.empty());
    // The scope of the local variables is the reference 1, the members of the value of the local variable are the
    // reference 2, so the remaining members of the value are the reference 3.
    EXPECT_EQ(more.variablesReference, 3U);

    const VariablesStub::WalkMembersCall *pFirstPage = FindMembersWalk(widget.AsValue());
    ASSERT_NE(pFirstPage, nullptr);
    EXPECT_EQ(pFirstPage->offeredNames,
              (std::vector<std::string>{pFirstMemberName, pSecondMemberName, pThirdMemberName}));

    const std::vector<Variable> rest = GetVariables(more.variablesReference);

    ASSERT_EQ(rest.size(), 1U);
    EXPECT_EQ(rest.front().name, pThirdMemberName);
    EXPECT_EQ(rest.front().evaluateName, std::string(pWidgetName) + "." + pThirdMemberName);
}

// A value whose members fit the page of the members reports no "[More]" entry.
TEST_F(VariablesLayerTest, GetChildrenReportsNoMoreEntryWhenAllMembersFitThePage)
{
    Config::Initialize({{"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "2"}});

    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    FakeValue &second = AddValue();
    SetUpBuiltInTypeOfValue(second, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddMember(widget.AsValue(), pSecondMemberName, second.AsValue());
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    ASSERT_EQ(children.size(), 2U);
    EXPECT_EQ(children.at(0).name, pFirstMemberName);
    EXPECT_EQ(children.at(1).name, pSecondMemberName);
}

// A member page that is followed by another page reports the "[More]" entry as well, so the debugger reads the
// members of the value page by page.
TEST_F(VariablesLayerTest, GetChildrenPagesMembersOverSeveralPages)
{
    Config::Initialize({{"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "1"}});

    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    FakeValue &second = AddValue();
    SetUpBuiltInTypeOfValue(second, ELEMENT_TYPE_I4);
    FakeValue &third = AddValue();
    SetUpBuiltInTypeOfValue(third, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddMember(widget.AsValue(), pSecondMemberName, second.AsValue());
    AddMember(widget.AsValue(), pThirdMemberName, third.AsValue());
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> firstPage = GetChildrenOf(pWidgetName);

    ASSERT_EQ(firstPage.size(), 2U);
    EXPECT_EQ(firstPage.at(0).name, pFirstMemberName);
    EXPECT_EQ(firstPage.at(1).name, pMoreName);
    // The scope of the local variables is the reference 1 and the members of the value of the local variable are the
    // reference 2, so the remaining members of the value are the reference 3.
    EXPECT_EQ(firstPage.at(1).variablesReference, 3U);

    const std::vector<Variable> secondPage = GetVariables(firstPage.at(1).variablesReference);

    ASSERT_EQ(secondPage.size(), 2U);
    EXPECT_EQ(secondPage.at(0).name, pSecondMemberName);
    EXPECT_EQ(secondPage.at(1).name, pMoreName);
    EXPECT_EQ(secondPage.at(1).variablesReference, 4U);

    const std::vector<Variable> thirdPage = GetVariables(secondPage.at(1).variablesReference);

    ASSERT_EQ(thirdPage.size(), 1U);
    EXPECT_EQ(thirdPage.front().name, pThirdMemberName);
    EXPECT_EQ(thirdPage.front().variablesReference, 0U);
}

// A value of an array type reports the elements of the array only, so the walk of the array stops at the page of the
// members instead of looking for the static members after it, and the value reports no "Static members" entry.
TEST_F(VariablesLayerTest, GetChildrenStopsArrayWalkAtPage)
{
    Config::Initialize({{"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "1"}});

    FakeValue &array = AddValue();
    SetUpTypeOfValue(array, MetadataName("System.Int32[]"), ELEMENT_TYPE_SZARRAY);
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    FakeValue &second = AddValue();
    SetUpBuiltInTypeOfValue(second, ELEMENT_TYPE_I4);
    FakeValue &third = AddValue();
    SetUpBuiltInTypeOfValue(third, ELEMENT_TYPE_I4);
    AddMember(array.AsValue(), "[0]", first.AsValue());
    AddMember(array.AsValue(), "[1]", second.AsValue());
    VariablesStub::Member &staticMember = AddMember(array.AsValue(), pThirdMemberName, third.AsValue());
    staticMember.isStatic = true;
    AddLocal(pWidgetName, array.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    ASSERT_EQ(children.size(), 2U);
    EXPECT_EQ(children.at(0).name, "[0]");
    EXPECT_EQ(children.at(0).evaluateName, std::string(pWidgetName) + "[0]");
    EXPECT_EQ(children.at(1).name, pMoreName);

    const VariablesStub::WalkMembersCall *pWalk = FindMembersWalk(array.AsValue());
    ASSERT_NE(pWalk, nullptr);
    EXPECT_EQ(pWalk->offeredNames, (std::vector<std::string>{"[0]", "[1]"}));
}

// The "Static members" entry is reported even when the static members are placed after the page of the members, since
// the walk continues past the page until it finds a static member.
TEST_F(VariablesLayerTest, GetChildrenReportsStaticMembersEntryAfterPage)
{
    Config::Initialize({{"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "1"}});

    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    FakeValue &second = AddValue();
    SetUpBuiltInTypeOfValue(second, ELEMENT_TYPE_I4);
    FakeValue &third = AddValue();
    SetUpBuiltInTypeOfValue(third, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddMember(widget.AsValue(), pSecondMemberName, second.AsValue());
    VariablesStub::Member &staticMember = AddMember(widget.AsValue(), pThirdMemberName, third.AsValue());
    staticMember.isStatic = true;
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    // The first page holds the first instance member, the "[More]" entry and the "Static members" entry, even though
    // the static member is visited after the page.
    ASSERT_EQ(children.size(), 3U);
    EXPECT_EQ(children.at(0).name, pFirstMemberName);
    EXPECT_EQ(children.at(1).name, pMoreName);
    EXPECT_EQ(children.at(2).name, pStaticMembersName);
    EXPECT_EQ(children.at(1).variablesReference, 3U);
    EXPECT_EQ(children.at(2).variablesReference, 4U);

    // The walk visited the static member after the page of the members.
    const VariablesStub::WalkMembersCall *pWalk = FindMembersWalk(widget.AsValue());
    ASSERT_NE(pWalk, nullptr);
    EXPECT_EQ(pWalk->offeredNames, (std::vector<std::string>{pFirstMemberName, pSecondMemberName, pThirdMemberName}));

    // The next page reports the remaining instance member only, since the static member belongs to the "Static
    // members" entry.
    const std::vector<Variable> rest = GetVariables(children.at(1).variablesReference);

    ASSERT_EQ(rest.size(), 1U);
    EXPECT_EQ(rest.front().name, pSecondMemberName);

    // The "Static members" entry reports the static members of the value.
    const std::vector<Variable> staticChildren = GetVariables(children.at(2).variablesReference);

    ASSERT_EQ(staticChildren.size(), 1U);
    EXPECT_EQ(staticChildren.front().name, pThirdMemberName);
    EXPECT_EQ(staticChildren.front().evaluateName, std::string(pWidgetTypeName) + "." + pThirdMemberName);
}

// The "Static members" entry is reported without the "[More]" entry when the instance members fit the page and the
// static members are placed after the page, since the static members are not counted in the page.
TEST_F(VariablesLayerTest, GetChildrenReportsStaticMembersEntryAfterFullPage)
{
    Config::Initialize({{"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "2"}});

    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    FakeValue &second = AddValue();
    SetUpBuiltInTypeOfValue(second, ELEMENT_TYPE_I4);
    FakeValue &third = AddValue();
    SetUpBuiltInTypeOfValue(third, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddMember(widget.AsValue(), pSecondMemberName, second.AsValue());
    VariablesStub::Member &staticMember = AddMember(widget.AsValue(), pThirdMemberName, third.AsValue());
    staticMember.isStatic = true;
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    ASSERT_EQ(children.size(), 3U);
    EXPECT_EQ(children.at(0).name, pFirstMemberName);
    EXPECT_EQ(children.at(1).name, pSecondMemberName);
    EXPECT_EQ(children.at(2).name, pStaticMembersName);

    // The walk visited the static member that follows the page of the instance members.
    const VariablesStub::WalkMembersCall *pWalk = FindMembersWalk(widget.AsValue());
    ASSERT_NE(pWalk, nullptr);
    EXPECT_EQ(pWalk->offeredNames, (std::vector<std::string>{pFirstMemberName, pSecondMemberName, pThirdMemberName}));
}

// A value whose element type cannot be read is not known to be an array, so the walk still continues past the page
// for the static members of the value.
TEST_F(VariablesLayerTest, GetChildrenReportsStaticMembersEntryWhenElementTypeFails)
{
    Config::Initialize({{"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "1"}});

    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    widget.getTypeResult = E_FAIL;
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    FakeValue &second = AddValue();
    SetUpBuiltInTypeOfValue(second, ELEMENT_TYPE_I4);
    FakeValue &third = AddValue();
    SetUpBuiltInTypeOfValue(third, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddMember(widget.AsValue(), pSecondMemberName, second.AsValue());
    VariablesStub::Member &staticMember = AddMember(widget.AsValue(), pThirdMemberName, third.AsValue());
    staticMember.isStatic = true;
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    ASSERT_EQ(children.size(), 3U);
    EXPECT_EQ(children.at(0).name, pFirstMemberName);
    EXPECT_EQ(children.at(1).name, pMoreName);
    EXPECT_EQ(children.at(2).name, pStaticMembersName);
}

// The walk stops at the page when the static members are found before the page, so the members that follow the page
// are not visited in vain.
TEST_F(VariablesLayerTest, GetChildrenStopsWalkWhenStaticMembersFoundBeforePage)
{
    Config::Initialize({{"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "1"}});

    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    FakeValue &second = AddValue();
    SetUpBuiltInTypeOfValue(second, ELEMENT_TYPE_I4);
    FakeValue &third = AddValue();
    SetUpBuiltInTypeOfValue(third, ELEMENT_TYPE_I4);
    FakeValue &fourth = AddValue();
    SetUpBuiltInTypeOfValue(fourth, ELEMENT_TYPE_I4);
    VariablesStub::Member &staticMember = AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    staticMember.isStatic = true;
    AddMember(widget.AsValue(), pSecondMemberName, second.AsValue());
    AddMember(widget.AsValue(), pThirdMemberName, third.AsValue());
    AddMember(widget.AsValue(), pFourthMemberName, fourth.AsValue());
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    // The static member is found before the page, so the walk stops at the first member that follows the page.
    ASSERT_EQ(children.size(), 3U);
    EXPECT_EQ(children.at(0).name, pSecondMemberName);
    EXPECT_EQ(children.at(1).name, pMoreName);
    EXPECT_EQ(children.at(2).name, pStaticMembersName);

    const VariablesStub::WalkMembersCall *pWalk = FindMembersWalk(widget.AsValue());
    ASSERT_NE(pWalk, nullptr);
    EXPECT_EQ(pWalk->offeredNames, (std::vector<std::string>{pFirstMemberName, pSecondMemberName, pThirdMemberName}));

    // The "Static members" entry reports the static member of the value.
    const std::vector<Variable> staticChildren = GetVariables(children.at(2).variablesReference);

    ASSERT_EQ(staticChildren.size(), 1U);
    EXPECT_EQ(staticChildren.front().name, pFirstMemberName);

    // The next page reports the remaining instance member and the entry that continues the paging.
    const std::vector<Variable> rest = GetVariables(children.at(1).variablesReference);

    ASSERT_EQ(rest.size(), 2U);
    EXPECT_EQ(rest.at(0).name, pThirdMemberName);
    EXPECT_EQ(rest.at(1).name, pMoreName);
}

// The members of the "Static members" entry are paged the same way as the instance members, so a static member that
// does not fit the page of the entry is replaced by the "[More]" entry.
TEST_F(VariablesLayerTest, GetChildrenPagesStaticMembers)
{
    Config::Initialize({{"DNCDBG_MEMBERS_PER_PAGE_LIMIT", "1"}});

    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    FakeValue &second = AddValue();
    SetUpBuiltInTypeOfValue(second, ELEMENT_TYPE_I4);
    VariablesStub::Member &firstStaticMember = AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    firstStaticMember.isStatic = true;
    VariablesStub::Member &secondStaticMember = AddMember(widget.AsValue(), pSecondMemberName, second.AsValue());
    secondStaticMember.isStatic = true;
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    // The value has no instance members, so the "Static members" entry is the only child of the value.
    ASSERT_EQ(children.size(), 1U);
    EXPECT_EQ(children.front().name, pStaticMembersName);
    EXPECT_EQ(children.front().variablesReference, 3U);

    const std::vector<Variable> staticChildren = GetVariables(children.front().variablesReference);

    ASSERT_EQ(staticChildren.size(), 2U);
    EXPECT_EQ(staticChildren.at(0).name, pFirstMemberName);
    EXPECT_EQ(staticChildren.at(1).name, pMoreName);
    // The scope of the local variables is the reference 1, the value is the reference 2 and the "Static members"
    // entry is the reference 3, so the remaining static members are the reference 4.
    EXPECT_EQ(staticChildren.at(1).variablesReference, 4U);

    const std::vector<Variable> rest = GetVariables(staticChildren.at(1).variablesReference);

    ASSERT_EQ(rest.size(), 1U);
    EXPECT_EQ(rest.front().name, pSecondMemberName);
}

// A member value that the debugger cancels while walking the members stops the walk, and the request fails instead of
// reporting the members of the value.
TEST_F(VariablesLayerTest, GetChildrenStopsWalkOnCanceledValue)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    VariablesStub::Member &member = AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    member.getValueResult = COR_E_OPERATIONCANCELED;
    AddLocal(pWidgetName, widget.AsValue());

    const uint32_t reference = ResolveLocalReference(pWidgetName);
    ASSERT_NE(reference, 0U);

    std::vector<Variable> children;
    EXPECT_EQ(Variables::GetVariables(&GetProcess(), reference, children), COR_E_OPERATIONCANCELED);
    EXPECT_TRUE(children.empty());
}

// A failure of the member walk of the value fails the request.
TEST_F(VariablesLayerTest, GetChildrenPropagatesMemberWalkFailure)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddLocal(pWidgetName, widget.AsValue());

    // The walk of the scope checks whether the value of the local variable has children, so the failure is set up
    // after the reference of the variable is resolved.
    const uint32_t reference = ResolveLocalReference(pWidgetName);
    ASSERT_NE(reference, 0U);
    GetStub().walkMembersResult = E_FAIL;

    std::vector<Variable> children;
    EXPECT_EQ(Variables::GetVariables(&GetProcess(), reference, children), E_FAIL);
    EXPECT_TRUE(children.empty());
}

// The address of a member value is the memory reference of the member, which the debugger reports when the client
// supports memory references.
TEST_F(VariablesLayerTest, GetChildrenReportsMemoryReferenceOfMember)
{
    Config::SetSupportsMemoryReferences(true);

    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    first.supportReferenceValue = false;
    first.address = valueAddress;
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddLocal(pWidgetName, widget.AsValue());

    const std::vector<Variable> children = GetChildrenOf(pWidgetName);

    ASSERT_EQ(children.size(), 1U);
    EXPECT_EQ(children.front().memoryReference, pValueMemoryReference);
    EXPECT_EQ(first.getReferenceValueCalls, 0U);
    EXPECT_EQ(first.getAddressCalls, 1U);
}

// A failure of the memory reference of a member fails the request, so the debugger does not report a member with a
// memory reference that points to an unrelated address.
TEST_F(VariablesLayerTest, GetChildrenPropagatesMemberMemoryReferenceFailure)
{
    Config::SetSupportsMemoryReferences(true);

    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    first.supportReferenceValue = false;
    first.getAddressResult = E_FAIL;
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddLocal(pWidgetName, widget.AsValue());

    const uint32_t reference = ResolveLocalReference(pWidgetName);
    ASSERT_NE(reference, 0U);

    std::vector<Variable> children;
    EXPECT_EQ(Variables::GetVariables(&GetProcess(), reference, children), E_FAIL);
    EXPECT_TRUE(children.empty());
}

// -----------------------------------------------------------------------------
// Evaluate()
// -----------------------------------------------------------------------------

// The result of an expression reports the expression as the evaluate name, the value that the value printer reports
// and the display type name that the evaluation reports for the value.
TEST_F(VariablesLayerTest, EvaluateReportsExpressionResult)
{
    FakeValue &result = AddValue();
    SetUpBuiltInTypeOfValue(result, ELEMENT_TYPE_I4);
    GetStub().pEvaluateResultValue = result.AsValue();
    GetStub().evaluateRealDisplayTypeName = "MyType";
    GetStub().valueText = "7";

    Variable variable;
    std::string output;
    EXPECT_EQ(Variables::Evaluate(&GetProcess(), GetFrameId(), "count + 1", variable, output), S_OK);

    EXPECT_EQ(variable.evaluateName, "count + 1");
    EXPECT_EQ(variable.value, "7");
    EXPECT_EQ(variable.type, "MyType");
    EXPECT_EQ(variable.variablesReference, 0U);
    EXPECT_TRUE(variable.memoryReference.empty());
    EXPECT_TRUE(output.empty());

    // The expression is evaluated in the frame of the fixture, and the evaluation is not asked for the editable flag
    // or for the setter data, since the debugger evaluates the expression without assigning the result.
    ASSERT_EQ(GetStub().evaluateExpressionCalls.size(), 1U);
    const VariablesStub::EvaluateExpressionCall &call = GetStub().evaluateExpressionCalls.front();
    EXPECT_EQ(call.pThread, static_cast<ICorDebugThread *>(&GetThread()));
    EXPECT_EQ(call.frameLevel.GetScalarValue(), frameLevel);
    EXPECT_EQ(call.expression, "count + 1");
    EXPECT_EQ(call.specifier, FormatSpecifier::None);
    EXPECT_TRUE(call.hasRealDisplayTypeName);
    EXPECT_FALSE(call.hasEditableFlag);
    EXPECT_FALSE(call.hasSetterData);

    ASSERT_EQ(GetStub().printValueCalls.size(), 1U);
    EXPECT_EQ(GetStub().printValueCalls.front().pValue, result.AsValue());
    EXPECT_EQ(GetStub().printValueCalls.front().specifier, FormatSpecifier::None);
}

// The type of a result that the evaluation does not report a display type name for is the display type name that the
// metadata layer resolves for the value of the result.
TEST_F(VariablesLayerTest, EvaluateReportsDisplayTypeNameOfResult)
{
    FakeValue &result = AddValue();
    SetUpBuiltInTypeOfValue(result, ELEMENT_TYPE_I4);
    GetStub().pEvaluateResultValue = result.AsValue();

    Variable variable;
    std::string output;
    EXPECT_EQ(Variables::Evaluate(&GetProcess(), GetFrameId(), "count", variable, output), S_OK);

    EXPECT_EQ(variable.type, "int");
}

// The format specifier of the expression is parsed before the evaluation, so the evaluation, the value printer and
// the members of the result use the expression without the format specifier and the flags that the parser reports.
TEST_F(VariablesLayerTest, EvaluateUsesFormatSpecifier)
{
    GetStub().parsedExpression = "widget";
    GetStub().parsedSpecifier = FormatSpecifier::HexadecimalInteger;

    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    GetStub().pEvaluateResultValue = widget.AsValue();

    Variable variable;
    std::string output;
    EXPECT_EQ(Variables::Evaluate(&GetProcess(), GetFrameId(), "widget,h", variable, output), S_OK);

    EXPECT_EQ(GetStub().parseFormatSpecifierRequests, (std::vector<std::string>{"widget,h"}));
    ASSERT_EQ(GetStub().evaluateExpressionCalls.size(), 1U);
    EXPECT_EQ(GetStub().evaluateExpressionCalls.front().expression, "widget");
    EXPECT_EQ(GetStub().evaluateExpressionCalls.front().specifier, FormatSpecifier::HexadecimalInteger);
    EXPECT_EQ(variable.evaluateName, "widget");
    EXPECT_EQ(variable.variablesReference, 1U);

    // The members of the result are reported with the format specifier of the expression.
    const std::vector<Variable> children = GetVariables(variable.variablesReference);
    ASSERT_EQ(children.size(), 1U);
    ASSERT_EQ(GetStub().printValueCalls.size(), 2U);
    EXPECT_EQ(GetStub().printValueCalls.back().specifier, FormatSpecifier::HexadecimalInteger);

    const VariablesStub::WalkMembersCall *pWalk = FindMembersWalk(widget.AsValue());
    ASSERT_NE(pWalk, nullptr);
    EXPECT_EQ(pWalk->specifier, FormatSpecifier::HexadecimalInteger);
}

// A result of a type that has members reports a variables reference, which the debugger uses to read the members of
// the value of the result.
TEST_F(VariablesLayerTest, EvaluateReportsReferenceOfResultWithMembers)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    GetStub().pEvaluateResultValue = widget.AsValue();

    Variable variable;
    std::string output;
    EXPECT_EQ(Variables::Evaluate(&GetProcess(), GetFrameId(), "widget", variable, output), S_OK);

    EXPECT_EQ(variable.type, pWidgetTypeName);
    EXPECT_EQ(variable.variablesReference, 1U);

    const std::vector<Variable> children = GetVariables(variable.variablesReference);

    ASSERT_EQ(children.size(), 1U);
    EXPECT_EQ(children.front().name, pFirstMemberName);
    EXPECT_EQ(children.front().evaluateName, std::string("widget") + "." + pFirstMemberName);
}

// The address of the result is the memory reference of the result, which the debugger reports when the client
// supports memory references.
TEST_F(VariablesLayerTest, EvaluateReportsMemoryReferenceOfResult)
{
    Config::SetSupportsMemoryReferences(true);

    FakeValue &result = AddValue();
    SetUpBuiltInTypeOfValue(result, ELEMENT_TYPE_I4);
    result.supportReferenceValue = false;
    result.address = valueAddress;
    GetStub().pEvaluateResultValue = result.AsValue();

    Variable variable;
    std::string output;
    EXPECT_EQ(Variables::Evaluate(&GetProcess(), GetFrameId(), "count", variable, output), S_OK);

    EXPECT_EQ(variable.memoryReference, pValueMemoryReference);
}

// An expression that the debugger cannot evaluate in an unknown frame fails the request, and the variable of the
// caller stays unchanged.
TEST_F(VariablesLayerTest, EvaluateFailsForUnknownFrame)
{
    Variable variable;
    variable.evaluateName = "stale";
    std::string output;
    EXPECT_EQ(Variables::Evaluate(&GetProcess(), FrameId{}, "count", variable, output), E_FAIL);
    EXPECT_EQ(variable.evaluateName, "stale");
    EXPECT_TRUE(GetStub().evaluateExpressionCalls.empty());
}

// A process in which the thread of the frame does not exist fails the request, and the expression is not evaluated.
TEST_F(VariablesLayerTest, EvaluatePropagatesThreadFailure)
{
    GetProcess().getThreadResult = E_FAIL;

    Variable variable;
    std::string output;
    EXPECT_EQ(Variables::Evaluate(&GetProcess(), GetFrameId(), "count", variable, output), E_FAIL);
    EXPECT_TRUE(GetStub().evaluateExpressionCalls.empty());
}

// An expression that the debugger cannot evaluate fails the request, and the result is not printed.
TEST_F(VariablesLayerTest, EvaluatePropagatesEvaluationFailure)
{
    GetStub().evaluateExpressionResult = E_FAIL;

    Variable variable;
    std::string output;
    EXPECT_EQ(Variables::Evaluate(&GetProcess(), GetFrameId(), "missing", variable, output), E_FAIL);
    EXPECT_TRUE(variable.evaluateName.empty());
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// A result that the value printer cannot print fails the request, and no variables reference is created for the
// result.
TEST_F(VariablesLayerTest, EvaluatePropagatesPrintFailure)
{
    FakeValue &result = AddValue();
    SetUpBuiltInTypeOfValue(result, ELEMENT_TYPE_I4);
    GetStub().pEvaluateResultValue = result.AsValue();
    GetStub().printValueResult = E_FAIL;

    Variable variable;
    std::string output;
    EXPECT_EQ(Variables::Evaluate(&GetProcess(), GetFrameId(), "count", variable, output), E_FAIL);
    EXPECT_EQ(variable.variablesReference, 0U);
}

// A result whose memory reference cannot be read fails the request.
TEST_F(VariablesLayerTest, EvaluatePropagatesMemoryReferenceFailure)
{
    Config::SetSupportsMemoryReferences(true);

    FakeValue &result = AddValue();
    SetUpBuiltInTypeOfValue(result, ELEMENT_TYPE_I4);
    result.supportReferenceValue = false;
    result.getAddressResult = E_FAIL;
    GetStub().pEvaluateResultValue = result.AsValue();

    Variable variable;
    std::string output;
    EXPECT_EQ(Variables::Evaluate(&GetProcess(), GetFrameId(), "count", variable, output), E_FAIL);
}

// -----------------------------------------------------------------------------
// SetVariable(): the variables of a scope
// -----------------------------------------------------------------------------

// A variables reference that the debugger did not create has no variable to assign.
TEST_F(VariablesLayerTest, SetVariableFailsForUnknownReference)
{
    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pCountName, "42", 0U, output), E_FAIL);
    EXPECT_TRUE(output.empty());
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());
}

// The value of a local variable is assigned by the expression that the client passes, and the updated value is
// reported as the output of the assignment.
TEST_F(VariablesLayerTest, SetVariableSetsLocalVariable)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    FakeValue &message = AddValue();
    SetUpBuiltInTypeOfValue(message, ELEMENT_TYPE_I4);
    AddLocal(pCountName, count.AsValue());
    AddLocal(pMessageName, message.AsValue());
    const uint32_t reference = GetLocalsReference();
    ASSERT_NE(reference, 0U);
    GetStub().valueText = "42";

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pMessageName, "42", reference, output), S_OK);

    EXPECT_EQ(output, "42");
    ASSERT_EQ(GetStub().setValueByExpressionCalls.size(), 1U);
    const VariablesStub::SetValueByExpressionCall &call = GetStub().setValueByExpressionCalls.front();
    EXPECT_EQ(call.pThread, static_cast<ICorDebugThread *>(&GetThread()));
    EXPECT_EQ(call.frameLevel.GetScalarValue(), frameLevel);
    EXPECT_EQ(call.pValue, message.AsValue());
    EXPECT_EQ(call.expression, "42");

    // The assignment prints the updated value of the variable, and the walk stops at the variable that is assigned.
    ASSERT_EQ(GetStub().printValueCalls.size(), 1U);
    EXPECT_EQ(GetStub().printValueCalls.front().pValue, message.AsValue());
    EXPECT_EQ(GetStub().printValueCalls.front().specifier, FormatSpecifier::None);
    EXPECT_EQ(GetStub().walkStackVarsCalls.back().offeredNames, (std::vector<std::string>{pCountName, pMessageName}));
}

// A variable that the scope does not have cannot be assigned, and the output reports the missing variable.
TEST_F(VariablesLayerTest, SetVariableReportsNotFoundLocalVariable)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    AddLocal(pCountName, count.AsValue());
    const uint32_t reference = GetLocalsReference();
    ASSERT_NE(reference, 0U);

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pMessageName, "42", reference, output), E_FAIL);
    EXPECT_EQ(output, pNotFoundText);
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());
}

// A variable whose value the walk does not provide cannot be assigned, so the assignment fails.
TEST_F(VariablesLayerTest, SetVariableFailsForLocalVariableWithoutValue)
{
    AddLocal(pCountName, nullptr);
    const uint32_t reference = GetLocalsReference();
    EXPECT_EQ(reference, 1U);

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pCountName, "42", reference, output), E_FAIL);
    EXPECT_TRUE(output.empty());
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// A failure of the expression that assigns the value fails the request, and the value of the variable is not printed.
TEST_F(VariablesLayerTest, SetVariablePropagatesValueExpressionFailure)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    AddLocal(pCountName, count.AsValue());
    const uint32_t reference = GetLocalsReference();
    ASSERT_NE(reference, 0U);
    GetStub().setValueByExpressionResult = E_FAIL;

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pCountName, "missing", reference, output), E_FAIL);
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// A failure of the value printer fails the request after the value of the variable is assigned.
TEST_F(VariablesLayerTest, SetVariablePropagatesPrintFailure)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    AddLocal(pCountName, count.AsValue());
    const uint32_t reference = GetLocalsReference();
    ASSERT_NE(reference, 0U);
    GetStub().printValueResult = E_FAIL;

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pCountName, "42", reference, output), E_FAIL);
    ASSERT_EQ(GetStub().setValueByExpressionCalls.size(), 1U);
}

// A failure of the variable walk of the frame fails the request.
TEST_F(VariablesLayerTest, SetVariablePropagatesVariableWalkFailure)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    AddLocal(pCountName, count.AsValue());
    const uint32_t reference = GetLocalsReference();
    ASSERT_NE(reference, 0U);
    GetStub().walkStackVarsResult = E_FAIL;

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pCountName, "42", reference, output), E_FAIL);
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());
}

// A process in which the thread of the frame does not exist fails the request.
TEST_F(VariablesLayerTest, SetVariablePropagatesThreadFailure)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    AddLocal(pCountName, count.AsValue());
    const uint32_t reference = GetLocalsReference();
    ASSERT_NE(reference, 0U);
    GetProcess().getThreadResult = E_FAIL;

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pCountName, "42", reference, output), E_FAIL);
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());
}

// A reference value is set to null directly, instead of evaluating the expression of the assignment, and the updated
// value is printed.
TEST_F(VariablesLayerTest, SetVariableSetsReferenceValueToNull)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    widget.referenceValue = referenceAddress;
    AddLocal(pWidgetName, widget.AsValue());
    const uint32_t reference = GetLocalsReference();
    ASSERT_NE(reference, 0U);
    GetStub().valueText = "null";

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pWidgetName, "null", reference, output), S_OK);

    EXPECT_EQ(output, "null");
    EXPECT_EQ(widget.setReferenceValueCalls, 1U);
    EXPECT_EQ(widget.setReferenceValueArg, 0U);
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());
    ASSERT_EQ(GetStub().printValueCalls.size(), 1U);
}

// The value of a System.Nullable<T> variable that is assigned null is reset to the default value of T, and the
// `hasValue` field of the value is set to false.
TEST_F(VariablesLayerTest, SetVariableClearsNullableValue)
{
    FakeValue &nullable = AddValue();
    SetUpTypeOfValue(nullable, MetadataName(pNullableMetaDataName), ELEMENT_TYPE_VALUETYPE);
    AddLocal(pWidgetName, nullable.AsValue());

    FakeValue &valueField = AddValue();
    valueField.supportReferenceValue = false;
    valueField.size = static_cast<uint32_t>(sizeof(int32_t));
    FakeValue &hasValueField = AddValue();
    hasValueField.elemType = ELEMENT_TYPE_BOOLEAN;
    GetStub().pNullableValue = valueField.AsValue();
    GetStub().pNullableHasValue = hasValueField.AsValue();
    const uint32_t reference = GetLocalsReference();
    ASSERT_NE(reference, 0U);
    GetStub().valueText = "null";

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pWidgetName, "null", reference, output), S_OK);

    // The storage of the `value` field is zeroed, since a value type cannot hold null.
    EXPECT_EQ(valueField.writtenBytes, (std::vector<uint8_t>{0U, 0U, 0U, 0U}));
    ASSERT_EQ(GetStub().setValueByExpressionCalls.size(), 1U);
    EXPECT_EQ(GetStub().setValueByExpressionCalls.front().pValue, hasValueField.AsValue());
    EXPECT_EQ(GetStub().setValueByExpressionCalls.front().expression, "false");

    // The value of the variable is read again after the assignment, so the output reports the updated state.
    EXPECT_EQ(output, "null");
    ASSERT_EQ(GetStub().printValueCalls.size(), 1U);
    EXPECT_EQ(GetStub().printValueCalls.front().pValue, nullable.AsValue());
}

// The storage of a System.Nullable<T> value that is larger than the inline buffer of the variables layer is zeroed
// through a buffer allocated for the size of the value.
TEST_F(VariablesLayerTest, SetVariableClearsLargeNullableValue)
{
    FakeValue &nullable = AddValue();
    SetUpTypeOfValue(nullable, MetadataName(pNullableMetaDataName), ELEMENT_TYPE_VALUETYPE);
    AddLocal(pWidgetName, nullable.AsValue());

    FakeValue &valueField = AddValue();
    valueField.supportReferenceValue = false;
    valueField.size = largeValueSize;
    GetStub().pNullableValue = valueField.AsValue();
    const uint32_t reference = GetLocalsReference();
    ASSERT_NE(reference, 0U);

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pWidgetName, "null", reference, output), S_OK);

    EXPECT_EQ(valueField.writtenBytes, std::vector<uint8_t>(largeValueSize, 0U));
    EXPECT_EQ(valueField.setGenericValueCalls, 1U);
}

// The value of a System.Nullable<T> variable that is assigned a value is assigned to the `value` field, and the
// `hasValue` field of the value is set to true.
TEST_F(VariablesLayerTest, SetVariableSetsNullableValue)
{
    FakeValue &nullable = AddValue();
    SetUpTypeOfValue(nullable, MetadataName(pNullableMetaDataName), ELEMENT_TYPE_VALUETYPE);
    AddLocal(pWidgetName, nullable.AsValue());

    FakeValue &valueField = AddValue();
    valueField.supportReferenceValue = false;
    valueField.size = static_cast<uint32_t>(sizeof(int32_t));
    FakeValue &hasValueField = AddValue();
    hasValueField.elemType = ELEMENT_TYPE_BOOLEAN;
    GetStub().pNullableValue = valueField.AsValue();
    GetStub().pNullableHasValue = hasValueField.AsValue();
    const uint32_t reference = GetLocalsReference();
    ASSERT_NE(reference, 0U);
    GetStub().valueText = "42";

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pWidgetName, "42", reference, output), S_OK);

    ASSERT_EQ(GetStub().setValueByExpressionCalls.size(), 2U);
    EXPECT_EQ(GetStub().setValueByExpressionCalls.at(0).pValue, valueField.AsValue());
    EXPECT_EQ(GetStub().setValueByExpressionCalls.at(0).expression, "42");
    EXPECT_EQ(GetStub().setValueByExpressionCalls.at(1).pValue, hasValueField.AsValue());
    EXPECT_EQ(GetStub().setValueByExpressionCalls.at(1).expression, "true");
    EXPECT_EQ(output, "42");
}

// A System.Nullable<T> value whose fields the evaluation helpers cannot read fails the assignment.
TEST_F(VariablesLayerTest, SetVariablePropagatesNullableFieldsFailure)
{
    FakeValue &nullable = AddValue();
    SetUpTypeOfValue(nullable, MetadataName(pNullableMetaDataName), ELEMENT_TYPE_VALUETYPE);
    AddLocal(pWidgetName, nullable.AsValue());
    const uint32_t reference = GetLocalsReference();
    ASSERT_NE(reference, 0U);
    GetStub().getNullableValueResult = E_FAIL;

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pWidgetName, "42", reference, output), E_FAIL);
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// A System.Nullable<T> value whose `value` field does not provide the raw bytes of a generic value cannot be reset, so
// the assignment fails.
TEST_F(VariablesLayerTest, SetVariableFailsWhenNullableValueCannotBeZeroed)
{
    FakeValue &nullable = AddValue();
    SetUpTypeOfValue(nullable, MetadataName(pNullableMetaDataName), ELEMENT_TYPE_VALUETYPE);
    AddLocal(pWidgetName, nullable.AsValue());

    FakeValue &valueField = AddValue();
    valueField.supportReferenceValue = false;
    valueField.supportGenericValue = false;
    valueField.size = static_cast<uint32_t>(sizeof(int32_t));
    GetStub().pNullableValue = valueField.AsValue();
    const uint32_t reference = GetLocalsReference();
    ASSERT_NE(reference, 0U);

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pWidgetName, "null", reference, output), E_NOINTERFACE);
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());
}

// -----------------------------------------------------------------------------
// SetVariable(): the members of a value
// -----------------------------------------------------------------------------

// A property of a value is assigned through its setter, which is called with the instance of the property and the new
// value of the property.
TEST_F(VariablesLayerTest, SetVariableSetsPropertyValue)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    FakeType &propertyType = SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    FakeFunction setterFunction;
    VariablesStub::Member &member = AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    member.isProperty = true;
    member.pThisValue = widget.AsValue();
    member.pPropertyType = &propertyType;
    member.pSetterFunction = &setterFunction;
    AddLocal(pWidgetName, widget.AsValue());

    const uint32_t reference = ResolveLocalReference(pWidgetName);
    ASSERT_NE(reference, 0U);
    GetStub().valueText = "42";

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pFirstMemberName, "42", reference, output), S_OK);

    EXPECT_EQ(output, "42");
    ASSERT_EQ(GetStub().setValueByExpressionCalls.size(), 1U);
    EXPECT_EQ(GetStub().setValueByExpressionCalls.front().pValue, first.AsValue());
    EXPECT_EQ(GetStub().setValueByExpressionCalls.front().expression, "42");

    ASSERT_EQ(GetStub().callFunctionCalls.size(), 1U);
    const VariablesStub::CallFunctionCall &call = GetStub().callFunctionCalls.front();
    EXPECT_EQ(call.pThread, static_cast<ICorDebugThread *>(&GetThread()));
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&setterFunction));
    EXPECT_EQ(call.pArgType, &propertyType);
    EXPECT_EQ(call.args, (std::vector<ICorDebugValue *>{widget.AsValue(), first.AsValue()}));
    EXPECT_EQ(call.specifier, FormatSpecifier::None);

    // The assignment walks the members of the value with the setter data, since a property is assigned through its
    // setter, and prints the updated value of the member.
    EXPECT_TRUE(GetStub().walkMembersCalls.back().provideSetterData);
    ASSERT_EQ(GetStub().printValueCalls.size(), 1U);
    EXPECT_EQ(GetStub().printValueCalls.front().pValue, first.AsValue());
    EXPECT_EQ(GetStub().printValueCalls.front().specifier, FormatSpecifier::None);
}

// The setter of a static property is called with the new value of the property only, since a static property has no
// instance.
TEST_F(VariablesLayerTest, SetVariableSetsStaticPropertyValue)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    FakeType &propertyType = SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    FakeFunction setterFunction;
    VariablesStub::Member &member = AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    member.isProperty = true;
    member.pPropertyType = &propertyType;
    member.pSetterFunction = &setterFunction;
    AddLocal(pWidgetName, widget.AsValue());

    const uint32_t reference = ResolveLocalReference(pWidgetName);
    ASSERT_NE(reference, 0U);

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pFirstMemberName, "42", reference, output), S_OK);

    ASSERT_EQ(GetStub().callFunctionCalls.size(), 1U);
    EXPECT_EQ(GetStub().callFunctionCalls.front().args, (std::vector<ICorDebugValue *>{first.AsValue()}));
}

// A property without a setter cannot be assigned, and the value of the property is not changed.
TEST_F(VariablesLayerTest, SetVariableFailsForPropertyWithoutSetter)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    FakeType &propertyType = SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    VariablesStub::Member &member = AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    member.isProperty = true;
    member.pThisValue = widget.AsValue();
    member.pPropertyType = &propertyType;
    AddLocal(pWidgetName, widget.AsValue());

    const uint32_t reference = ResolveLocalReference(pWidgetName);
    ASSERT_NE(reference, 0U);

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pFirstMemberName, "42", reference, output), E_FAIL);
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());
    EXPECT_TRUE(GetStub().callFunctionCalls.empty());
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// A member whose value the walk does not provide cannot be assigned, so the assignment fails.
TEST_F(VariablesLayerTest, SetVariableFailsForMemberWithoutValue)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    AddMember(widget.AsValue(), pFirstMemberName, nullptr);
    AddLocal(pWidgetName, widget.AsValue());

    const uint32_t reference = ResolveLocalReference(pWidgetName);
    ASSERT_NE(reference, 0U);

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pFirstMemberName, "42", reference, output), E_FAIL);
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());
    EXPECT_TRUE(GetStub().callFunctionCalls.empty());
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// A member that the debugger does not find among the members of the value cannot be assigned, and the output reports
// the missing member.
TEST_F(VariablesLayerTest, SetVariableReportsNotFoundMember)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    AddLocal(pWidgetName, widget.AsValue());

    const uint32_t reference = ResolveLocalReference(pWidgetName);
    ASSERT_NE(reference, 0U);

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pSecondMemberName, "42", reference, output), E_FAIL);
    EXPECT_EQ(output, pNotFoundText);
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());
}

// A string property is assigned through an expression that the expression evaluation evaluates, since a string value
// cannot be assigned by the stack machine, and the evaluated string is passed to the setter of the property.
TEST_F(VariablesLayerTest, SetVariableSetsStringPropertyValue)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &current = AddValue();
    FakeType &propertyType = SetUpTypeOfValue(current, MetadataName("System.String"), ELEMENT_TYPE_STRING);
    FakeFunction setterFunction;
    VariablesStub::Member &member = AddMember(widget.AsValue(), pFirstMemberName, current.AsValue());
    member.isProperty = true;
    member.pThisValue = widget.AsValue();
    member.pPropertyType = &propertyType;
    member.pSetterFunction = &setterFunction;
    AddLocal(pWidgetName, widget.AsValue());

    FakeValue &newValue = AddValue();
    SetUpTypeOfValue(newValue, MetadataName("System.String"), ELEMENT_TYPE_STRING);
    GetStub().pEvaluateResultValue = newValue.AsValue();
    const uint32_t reference = ResolveLocalReference(pWidgetName);
    ASSERT_NE(reference, 0U);
    GetStub().valueText = "\"new\"";

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pFirstMemberName, "\"new\"", reference, output), S_OK);

    ASSERT_EQ(GetStub().evaluateExpressionCalls.size(), 1U);
    EXPECT_EQ(GetStub().evaluateExpressionCalls.front().expression, "\"new\"");
    EXPECT_EQ(GetStub().evaluateExpressionCalls.front().specifier, FormatSpecifier::None);
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());

    ASSERT_EQ(GetStub().callFunctionCalls.size(), 1U);
    EXPECT_EQ(GetStub().callFunctionCalls.front().args,
              (std::vector<ICorDebugValue *>{widget.AsValue(), newValue.AsValue()}));
    EXPECT_EQ(output, "\"new\"");
}

// An expression that evaluates to a value that is not a string cannot be assigned to a string property, so the setter
// of the property is not called.
TEST_F(VariablesLayerTest, SetVariableFailsForStringPropertyWithNonStringValue)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &current = AddValue();
    FakeType &propertyType = SetUpTypeOfValue(current, MetadataName("System.String"), ELEMENT_TYPE_STRING);
    FakeFunction setterFunction;
    VariablesStub::Member &member = AddMember(widget.AsValue(), pFirstMemberName, current.AsValue());
    member.isProperty = true;
    member.pThisValue = widget.AsValue();
    member.pPropertyType = &propertyType;
    member.pSetterFunction = &setterFunction;
    AddLocal(pWidgetName, widget.AsValue());

    FakeValue &number = AddValue();
    SetUpBuiltInTypeOfValue(number, ELEMENT_TYPE_I4);
    GetStub().pEvaluateResultValue = number.AsValue();
    const uint32_t reference = ResolveLocalReference(pWidgetName);
    ASSERT_NE(reference, 0U);

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pFirstMemberName, "42", reference, output), E_INVALIDARG);
    EXPECT_TRUE(GetStub().callFunctionCalls.empty());
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// A string property whose new value expression evaluates to no value cannot be assigned, so the setter of the
// property is not called.
TEST_F(VariablesLayerTest, SetVariableFailsForStringPropertyWithoutEvaluatedValue)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &current = AddValue();
    FakeType &propertyType = SetUpTypeOfValue(current, MetadataName("System.String"), ELEMENT_TYPE_STRING);
    FakeFunction setterFunction;
    VariablesStub::Member &member = AddMember(widget.AsValue(), pFirstMemberName, current.AsValue());
    member.isProperty = true;
    member.pThisValue = widget.AsValue();
    member.pPropertyType = &propertyType;
    member.pSetterFunction = &setterFunction;
    AddLocal(pWidgetName, widget.AsValue());

    // The expression evaluation reports no value for the new value of the property.
    const uint32_t reference = ResolveLocalReference(pWidgetName);
    ASSERT_NE(reference, 0U);

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pFirstMemberName, "\"new\"", reference, output), E_FAIL);
    ASSERT_EQ(GetStub().evaluateExpressionCalls.size(), 1U);
    EXPECT_EQ(GetStub().evaluateExpressionCalls.front().expression, "\"new\"");
    EXPECT_TRUE(GetStub().callFunctionCalls.empty());
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// A reference-typed property is set to null directly, and the setter of the property is called with the null
// reference.
TEST_F(VariablesLayerTest, SetVariableSetsPropertyValueToNull)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &current = AddValue();
    FakeType &propertyType = SetUpTypeOfValue(current, MetadataName("System.String"), ELEMENT_TYPE_STRING);
    current.referenceValue = referenceAddress;
    FakeFunction setterFunction;
    VariablesStub::Member &member = AddMember(widget.AsValue(), pFirstMemberName, current.AsValue());
    member.isProperty = true;
    member.pThisValue = widget.AsValue();
    member.pPropertyType = &propertyType;
    member.pSetterFunction = &setterFunction;
    AddLocal(pWidgetName, widget.AsValue());

    const uint32_t reference = ResolveLocalReference(pWidgetName);
    ASSERT_NE(reference, 0U);

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pFirstMemberName, "null", reference, output), S_OK);

    EXPECT_EQ(current.setReferenceValueCalls, 1U);
    EXPECT_EQ(current.setReferenceValueArg, 0U);
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());
    EXPECT_TRUE(GetStub().evaluateExpressionCalls.empty());
    ASSERT_EQ(GetStub().callFunctionCalls.size(), 1U);
    EXPECT_EQ(GetStub().callFunctionCalls.front().args,
              (std::vector<ICorDebugValue *>{widget.AsValue(), current.AsValue()}));
}

// A failure of the setter call fails the assignment after the value of the property is assigned.
TEST_F(VariablesLayerTest, SetVariablePropagatesSetterCallFailure)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &first = AddValue();
    FakeType &propertyType = SetUpBuiltInTypeOfValue(first, ELEMENT_TYPE_I4);
    FakeFunction setterFunction;
    VariablesStub::Member &member = AddMember(widget.AsValue(), pFirstMemberName, first.AsValue());
    member.isProperty = true;
    member.pThisValue = widget.AsValue();
    member.pPropertyType = &propertyType;
    member.pSetterFunction = &setterFunction;
    AddLocal(pWidgetName, widget.AsValue());

    const uint32_t reference = ResolveLocalReference(pWidgetName);
    ASSERT_NE(reference, 0U);
    GetStub().callFunctionResult = E_FAIL;

    std::string output;
    EXPECT_EQ(Variables::SetVariable(&GetProcess(), pFirstMemberName, "42", reference, output), E_FAIL);
    ASSERT_EQ(GetStub().callFunctionCalls.size(), 1U);
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// -----------------------------------------------------------------------------
// SetExpression()
// -----------------------------------------------------------------------------

// The value of an editable expression is assigned by the expression that the client passes, and the updated value is
// reported as the output of the assignment.
TEST_F(VariablesLayerTest, SetExpressionSetsValueOfExpression)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    GetStub().pEvaluateResultValue = count.AsValue();
    GetStub().evaluateResultEditable = true;
    GetStub().valueText = "42";

    std::string output;
    EXPECT_EQ(Variables::SetExpression(&GetProcess(), GetFrameId(), "count", "42", output), S_OK);

    EXPECT_EQ(output, "42");
    ASSERT_EQ(GetStub().evaluateExpressionCalls.size(), 1U);
    const VariablesStub::EvaluateExpressionCall &evaluate = GetStub().evaluateExpressionCalls.front();
    EXPECT_EQ(evaluate.pThread, static_cast<ICorDebugThread *>(&GetThread()));
    EXPECT_EQ(evaluate.frameLevel.GetScalarValue(), frameLevel);
    EXPECT_EQ(evaluate.expression, "count");
    EXPECT_EQ(evaluate.specifier, FormatSpecifier::None);
    // The assignment asks the evaluation for the editable flag and for the setter data of a property.
    EXPECT_TRUE(evaluate.hasEditableFlag);
    EXPECT_TRUE(evaluate.hasSetterData);

    ASSERT_EQ(GetStub().setValueByExpressionCalls.size(), 1U);
    EXPECT_EQ(GetStub().setValueByExpressionCalls.front().pValue, count.AsValue());
    EXPECT_EQ(GetStub().setValueByExpressionCalls.front().expression, "42");
    EXPECT_TRUE(GetStub().callFunctionCalls.empty());

    ASSERT_EQ(GetStub().printValueCalls.size(), 1U);
    EXPECT_EQ(GetStub().printValueCalls.front().pValue, count.AsValue());
    EXPECT_EQ(GetStub().printValueCalls.front().specifier, FormatSpecifier::None);
}

// An expression that the debugger cannot assign to fails the assignment, and the output reports the expression.
TEST_F(VariablesLayerTest, SetExpressionRejectsNotEditableValue)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    GetStub().pEvaluateResultValue = count.AsValue();

    std::string output;
    EXPECT_EQ(Variables::SetExpression(&GetProcess(), GetFrameId(), "1 + 1", "42", output), E_INVALIDARG);
    EXPECT_EQ(output, "'1 + 1' cannot be assigned to");
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// A property without a setter cannot be assigned, and the value of the property is not changed.
TEST_F(VariablesLayerTest, SetExpressionRejectsPropertyWithoutSetter)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    GetStub().pEvaluateResultValue = widget.AsValue();
    GetStub().evaluateResultEditable = true;
    GetStub().evaluateResultIsProperty = true;

    std::string output;
    EXPECT_EQ(Variables::SetExpression(&GetProcess(), GetFrameId(), "widget.first", "42", output), E_INVALIDARG);
    EXPECT_EQ(output, "'widget.first' cannot be assigned to");
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());
    EXPECT_TRUE(GetStub().callFunctionCalls.empty());
}

// A property with a setter is assigned through an expression that the debugger evaluates, and the setter of the
// property is called with the instance of the property and the evaluated value.
TEST_F(VariablesLayerTest, SetExpressionCallsPropertySetter)
{
    FakeValue &widget = AddValue();
    SetUpTypeOfValue(widget, MetadataName(pWidgetTypeName));
    FakeValue &newValue = AddValue();
    FakeType &propertyType = SetUpBuiltInTypeOfValue(newValue, ELEMENT_TYPE_I4);
    FakeFunction setterFunction;
    GetStub().pEvaluateResultValue = newValue.AsValue();
    GetStub().evaluateResultEditable = true;
    GetStub().evaluateResultIsProperty = true;
    GetStub().pEvaluateSetterValue = widget.AsValue();
    GetStub().pEvaluateSetterPropertyType = &propertyType;
    GetStub().pEvaluateSetterFunction = &setterFunction;

    std::string output;
    EXPECT_EQ(Variables::SetExpression(&GetProcess(), GetFrameId(), "widget.first", "42", output), S_OK);

    ASSERT_EQ(GetStub().setValueByExpressionCalls.size(), 1U);
    EXPECT_EQ(GetStub().setValueByExpressionCalls.front().pValue, newValue.AsValue());
    ASSERT_EQ(GetStub().callFunctionCalls.size(), 1U);
    const VariablesStub::CallFunctionCall &call = GetStub().callFunctionCalls.front();
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&setterFunction));
    EXPECT_EQ(call.pArgType, &propertyType);
    EXPECT_EQ(call.args, (std::vector<ICorDebugValue *>{widget.AsValue(), newValue.AsValue()}));
}

// An expression whose result the evaluation does not report cannot be assigned, so the assignment fails.
TEST_F(VariablesLayerTest, SetExpressionFailsWithoutResultValue)
{
    GetStub().evaluateResultEditable = true;

    std::string output;
    EXPECT_EQ(Variables::SetExpression(&GetProcess(), GetFrameId(), "count", "42", output), E_FAIL);
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// The format specifier of the expression is parsed before the evaluation, so the evaluation and the value printer use
// the expression without the format specifier and the flags that the parser reports.
TEST_F(VariablesLayerTest, SetExpressionUsesFormatSpecifier)
{
    GetStub().parsedExpression = "count";
    GetStub().parsedSpecifier = FormatSpecifier::HexadecimalInteger;

    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    GetStub().pEvaluateResultValue = count.AsValue();
    GetStub().evaluateResultEditable = true;
    GetStub().valueText = "42";

    std::string output;
    EXPECT_EQ(Variables::SetExpression(&GetProcess(), GetFrameId(), "count,h", "42", output), S_OK);

    EXPECT_EQ(GetStub().parseFormatSpecifierRequests, (std::vector<std::string>{"count,h"}));
    ASSERT_EQ(GetStub().evaluateExpressionCalls.size(), 1U);
    EXPECT_EQ(GetStub().evaluateExpressionCalls.front().expression, "count");
    EXPECT_EQ(GetStub().evaluateExpressionCalls.front().specifier, FormatSpecifier::HexadecimalInteger);

    ASSERT_EQ(GetStub().setValueByExpressionCalls.size(), 1U);
    EXPECT_EQ(GetStub().setValueByExpressionCalls.front().expression, "42");

    ASSERT_EQ(GetStub().printValueCalls.size(), 1U);
    EXPECT_EQ(GetStub().printValueCalls.front().specifier, FormatSpecifier::HexadecimalInteger);
    EXPECT_EQ(output, "42");
}

// The value of a System.Nullable<T> expression that is assigned a value is assigned to the `value` field, and the
// `hasValue` field of the value is set to true, as for the assignment of a variable of the debuggee.
TEST_F(VariablesLayerTest, SetExpressionSetsNullableValue)
{
    FakeValue &nullable = AddValue();
    SetUpTypeOfValue(nullable, MetadataName(pNullableMetaDataName), ELEMENT_TYPE_VALUETYPE);

    FakeValue &valueField = AddValue();
    valueField.supportReferenceValue = false;
    valueField.size = static_cast<uint32_t>(sizeof(int32_t));
    FakeValue &hasValueField = AddValue();
    hasValueField.elemType = ELEMENT_TYPE_BOOLEAN;
    GetStub().pNullableValue = valueField.AsValue();
    GetStub().pNullableHasValue = hasValueField.AsValue();
    GetStub().pEvaluateResultValue = nullable.AsValue();
    GetStub().evaluateResultEditable = true;
    GetStub().valueText = "42";

    std::string output;
    EXPECT_EQ(Variables::SetExpression(&GetProcess(), GetFrameId(), "maybe", "42", output), S_OK);

    ASSERT_EQ(GetStub().setValueByExpressionCalls.size(), 2U);
    EXPECT_EQ(GetStub().setValueByExpressionCalls.at(0).pValue, valueField.AsValue());
    EXPECT_EQ(GetStub().setValueByExpressionCalls.at(0).expression, "42");
    EXPECT_EQ(GetStub().setValueByExpressionCalls.at(1).pValue, hasValueField.AsValue());
    EXPECT_EQ(GetStub().setValueByExpressionCalls.at(1).expression, "true");
    EXPECT_EQ(output, "42");
}

// An expression that the debugger cannot evaluate in an unknown frame fails the assignment.
TEST_F(VariablesLayerTest, SetExpressionFailsForUnknownFrame)
{
    std::string output;
    EXPECT_EQ(Variables::SetExpression(&GetProcess(), FrameId{}, "count", "42", output), E_FAIL);
    EXPECT_TRUE(GetStub().evaluateExpressionCalls.empty());
}

// A process in which the thread of the frame does not exist fails the assignment.
TEST_F(VariablesLayerTest, SetExpressionPropagatesThreadFailure)
{
    GetProcess().getThreadResult = E_FAIL;

    std::string output;
    EXPECT_EQ(Variables::SetExpression(&GetProcess(), GetFrameId(), "count", "42", output), E_FAIL);
    EXPECT_TRUE(GetStub().evaluateExpressionCalls.empty());
}

// An expression that the debugger cannot evaluate fails the assignment, and the value is not assigned.
TEST_F(VariablesLayerTest, SetExpressionPropagatesEvaluationFailure)
{
    GetStub().evaluateExpressionResult = E_FAIL;

    std::string output;
    EXPECT_EQ(Variables::SetExpression(&GetProcess(), GetFrameId(), "missing", "42", output), E_FAIL);
    EXPECT_TRUE(GetStub().setValueByExpressionCalls.empty());
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// A failure of the expression that assigns the value fails the assignment, and the value of the expression is not
// printed.
TEST_F(VariablesLayerTest, SetExpressionPropagatesValueExpressionFailure)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    GetStub().pEvaluateResultValue = count.AsValue();
    GetStub().evaluateResultEditable = true;
    GetStub().setValueByExpressionResult = E_FAIL;

    std::string output;
    EXPECT_EQ(Variables::SetExpression(&GetProcess(), GetFrameId(), "count", "missing", output), E_FAIL);
    EXPECT_TRUE(GetStub().printValueCalls.empty());
}

// A failure of the value printer fails the assignment after the value of the expression is assigned.
TEST_F(VariablesLayerTest, SetExpressionPropagatesPrintFailure)
{
    FakeValue &count = AddValue();
    SetUpBuiltInTypeOfValue(count, ELEMENT_TYPE_I4);
    GetStub().pEvaluateResultValue = count.AsValue();
    GetStub().evaluateResultEditable = true;
    GetStub().printValueResult = E_FAIL;

    std::string output;
    EXPECT_EQ(Variables::SetExpression(&GetProcess(), GetFrameId(), "count", "42", output), E_FAIL);
    ASSERT_EQ(GetStub().setValueByExpressionCalls.size(), 1U);
}

} // unnamed namespace
