// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Identifier resolution of the expression evaluation (src/debugger/evaluation/evalhelpers/evalresolver.cpp): the
// stack variables, the forced value of "this" and its members, the pseudo-variables ($exception, $pid, $tid), the
// static members of the nested classes of the current class, the static members of the types that the metadata layer
// resolves, and the type of a type-only expression.
//
// The resolver sits between the expression evaluation and the managed debugging API: it walks the stack variables
// and the members of the values through the walkers, takes the frame of the thread through the frames layer, collects
// the imports and the aliases through the eval debug info helpers, asks the evaluation metadata helpers for the
// display type name of the frame, the modules and the types, and splits the display type names through the metadata
// helpers. The managed debugging API is served by the fake debuggee of evalresolver_test_util.h, and the layers below
// the resolver are replaced by the doubles of evalresolver_test_stub.cpp, so the tests check which layers the resolver
// called, with which arguments and in which order, and which value or type it reported. The values of the $pid and
// $tid pseudo-variables are checked against the raw bytes that the resolver wrote into the value through
// ICorDebugGenericValue::SetValue(), so the tests cover the value kind and the layout of the created value as well.
//
// The resolver is compiled under the renamed namespaces of the layers that it calls (see unit-tests/CMakeLists.txt),
// so the tests share the test executable with the tests of the other debugger layers, which double these layers.

#include "debugger/evaluation/evalhelpers/evalresolver.h"
#include "unit-tests/debugger/evaluation/evalhelpers/evalresolver_test_util.h"
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{

namespace EvalResolver = DNCDbg::EvalResolver;
namespace PDB = DNCDbg::PDB;
namespace Walkers = DNCDbg::Walkers;

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::ToRelease;

using EvalResolverTestUtil::EvalResolverStub;
using EvalResolverTestUtil::FakeEval;
using EvalResolverTestUtil::FakeFrame;
using EvalResolverTestUtil::FakeFunction;
using EvalResolverTestUtil::FakeModule;
using EvalResolverTestUtil::FakeProcess;
using EvalResolverTestUtil::FakeThread;
using EvalResolverTestUtil::FakeType;
using EvalResolverTestUtil::FakeValue;
using EvalResolverTestUtil::GetStub;

// Creates a variable that the stack walk offers to the callback.
[[nodiscard]] EvalResolverStub::StackVariable MakeStackVariable(const std::string &name, ICorDebugValue *pValue)
{
    EvalResolverStub::StackVariable variable;
    variable.name = name;
    variable.pValue = pValue;
    return variable;
}

// Creates a member that the member walk or the static member walk offers to the callback.
[[nodiscard]] EvalResolverStub::Member MakeMember(const std::string &name, ICorDebugValue *pValue)
{
    EvalResolverStub::Member member;
    member.name = name;
    member.pValue = pValue;
    return member;
}

// Creates the member list that the member walk offers for a value.
[[nodiscard]] EvalResolverStub::MemberList MakeMemberList(ICorDebugValue *pValue,
                                                          std::vector<EvalResolverStub::Member> members)
{
    EvalResolverStub::MemberList list;
    list.pValue = pValue;
    list.members = std::move(members);
    return list;
}

// Creates the static member list that the static member walk offers for a type.
[[nodiscard]] EvalResolverStub::StaticMemberList MakeStaticMemberList(ICorDebugType *pType,
                                                                      std::vector<EvalResolverStub::Member> members)
{
    EvalResolverStub::StaticMemberList list;
    list.pType = pType;
    list.members = std::move(members);
    return list;
}

// Creates a response of FindType() for an identifier path.
[[nodiscard]] EvalResolverStub::FindTypeResponse MakeFindTypeResponse(int consumedIdentifiers, ICorDebugType *pType)
{
    return EvalResolverStub::FindTypeResponse{consumedIdentifiers, pType};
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

// Checks that the resolver did not call the frames layer, the imports helper and the type lookups.
void ExpectNoLookupCalls(const EvalResolverStub &stub)
{
    EXPECT_TRUE(stub.getFrameAtRequests.empty());
    EXPECT_TRUE(stub.realCodeTypeNameRequests.empty());
    EXPECT_TRUE(stub.importsRequests.empty());
    EXPECT_TRUE(stub.splitTypeNameRequests.empty());
    EXPECT_TRUE(stub.findTypeModuleRequests.empty());
    EXPECT_TRUE(stub.findTypeRequests.empty());
}

// Checks that the resolver did not call any of the layers below it.
void ExpectNoLayerCalls(const EvalResolverStub &stub)
{
    ExpectNoLookupCalls(stub);
    EXPECT_TRUE(stub.walkStackVarsCalls.empty());
    EXPECT_TRUE(stub.walkMembersCalls.empty());
    EXPECT_TRUE(stub.walkStaticMembersCalls.empty());
}

// The fixture of the eval resolver tests. The fixture builds the debuggee of the stopped thread: the thread with its
// process, its eval object and its current exception, the process with its ID, the eval object with the created value,
// the value with the raw bytes of the pseudo-variables, the setter function and the module. The fixture configures the
// doubles below the resolver with the frame, the module and the display type name of the current class that the type
// lookups of the resolver start from: the current class of the tests is Ns.Current.
class EvalResolverTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = EvalResolverStub{};

        m_thread.pProcess = &m_process;
        m_thread.pEval = &m_eval;
        m_thread.pException = m_exceptionValue.AsValue();
        // The value that the eval creates for the $pid and $tid pseudo-variables is a 4-byte unsigned integer.
        m_value.valueSize = sizeof(uint32_t);
        m_eval.pCreatedValue = m_value.AsValue();

        EvalResolverStub &stub = GetStub();
        stub.pFoundFrame = &m_frame;
        stub.pModule = &m_module;
        stub.realCodeTypeName = "Ns.Current";
        stub.classIdentifiers = {"Ns", "Current"};
    }

    void TearDown() override
    {
        GetStub() = EvalResolverStub{};
    }

  public:

    FakeThread m_thread;
    FakeProcess m_process;
    FakeEval m_eval;
    FakeValue m_value;
    FakeValue m_exceptionValue;
    FakeValue m_thisValue;
    FakeValue m_localValue;
    FakeValue m_memberValue;
    FakeValue m_nestedValue;
    FakeValue m_staticValue;
    FakeValue m_objectValue;
    FakeType m_currentType;
    FakeType m_nestedType;
    FakeType m_globalType;
    FakeFunction m_setterFunction;
    FakeModule m_module;
    FakeFrame m_frame;
};

// -----------------------------------------------------------------------------
// Forced value of "this"
// -----------------------------------------------------------------------------

// An empty identifier list with a forced value of "this" reports the value itself without reaching the layers below
// the resolver.
TEST_F(EvalResolverTest, ForcedThisValueReturnedForEmptyIdentifiers)
{
    std::vector<std::string> identifiers;
    ToRelease<ICorDebugValue> trResultValue;
    std::string realDisplayTypeName = "type";
    std::unique_ptr<Walkers::SetterData> pResultSetterData;
    ToRelease<ICorDebugType> trResultType;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, m_thisValue.AsValue(), nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, &realDisplayTypeName,
                                               &pResultSetterData, &trResultType),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_thisValue.AsValue());
    EXPECT_EQ(realDisplayTypeName, "type");
    EXPECT_EQ(pResultSetterData, nullptr);
    EXPECT_EQ(trResultType.GetPtr(), nullptr);
    ExpectNoLayerCalls(GetStub());
}

// The forced value of "this" copies the input setter data to the result, so the caller can assign the property that
// produced the value.
TEST_F(EvalResolverTest, ForcedThisValueCopiesInputSetterData)
{
    Walkers::SetterData inputSetterData(m_thisValue.AsValue(), &m_currentType, &m_setterFunction);
    std::vector<std::string> identifiers;
    ToRelease<ICorDebugValue> trResultValue;
    std::unique_ptr<Walkers::SetterData> pResultSetterData;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, m_thisValue.AsValue(), &inputSetterData,
                                               identifiers, FormatSpecifier::None, &trResultValue, nullptr,
                                               &pResultSetterData, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_thisValue.AsValue());
    ASSERT_NE(pResultSetterData, nullptr);
    EXPECT_EQ(pResultSetterData->trThisValue.GetPtr(), m_thisValue.AsValue());
    EXPECT_EQ(pResultSetterData->trPropertyType.GetPtr(), &m_currentType);
    EXPECT_EQ(pResultSetterData->trSetterFunction.GetPtr(), &m_setterFunction);
    ExpectNoLayerCalls(GetStub());
}

// A forced value of "this" without input setter data reports no setter data, so the result is not assignable.
TEST_F(EvalResolverTest, ForcedThisValueSkipsSetterDataWithoutInput)
{
    std::vector<std::string> identifiers;
    ToRelease<ICorDebugValue> trResultValue;
    std::unique_ptr<Walkers::SetterData> pResultSetterData;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, m_thisValue.AsValue(), nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, &pResultSetterData,
                                               nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_thisValue.AsValue());
    EXPECT_EQ(pResultSetterData, nullptr);
    ExpectNoLayerCalls(GetStub());
}

// A forced value of "this" ignores the input setter data when the caller does not ask for the setter data of the
// result.
TEST_F(EvalResolverTest, ForcedThisValueIgnoresSetterDataWithoutOutput)
{
    Walkers::SetterData inputSetterData(m_thisValue.AsValue(), &m_currentType, &m_setterFunction);
    std::vector<std::string> identifiers;
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, m_thisValue.AsValue(), &inputSetterData,
                                               identifiers, FormatSpecifier::None, &trResultValue, nullptr, nullptr,
                                               nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_thisValue.AsValue());
    ExpectNoLayerCalls(GetStub());
}

// The input setter data of a forced value of "this" is ignored when the identifiers follow the members, so a field
// of the value reports no setter data.
TEST_F(EvalResolverTest, ForcedThisValueSkipsInputSetterDataWithIdentifiers)
{
    EvalResolverStub &stub = GetStub();
    stub.memberLists.push_back(MakeMemberList(m_thisValue.AsValue(), {MakeMember("field", m_memberValue.AsValue())}));
    Walkers::SetterData inputSetterData(m_thisValue.AsValue(), &m_currentType, &m_setterFunction);

    std::vector<std::string> identifiers{"field"};
    ToRelease<ICorDebugValue> trResultValue;
    std::unique_ptr<Walkers::SetterData> pResultSetterData;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, m_thisValue.AsValue(), &inputSetterData,
                                               identifiers, FormatSpecifier::None, &trResultValue, nullptr,
                                               &pResultSetterData, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_memberValue.AsValue());
    EXPECT_EQ(pResultSetterData, nullptr);
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_TRUE(stub.walkMembersCalls.at(0).provideSetterData);
    ExpectNoLookupCalls(stub);
}

// The identifiers of a forced value of "this" follow the members of the value through the member walk.
TEST_F(EvalResolverTest, ForcedThisValueWalksMembers)
{
    EvalResolverStub &stub = GetStub();
    EvalResolverStub::Member field = MakeMember("field", m_memberValue.AsValue());
    field.fallbackTypeName = "Ns.FieldType";
    stub.memberLists.push_back(MakeMemberList(m_thisValue.AsValue(), {field}));

    std::vector<std::string> identifiers{"field"};
    ToRelease<ICorDebugValue> trResultValue;
    std::string realDisplayTypeName;
    std::unique_ptr<Walkers::SetterData> pResultSetterData;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{2}, m_thisValue.AsValue(), nullptr, identifiers,
                                               FormatSpecifier::HexadecimalInteger, &trResultValue,
                                               &realDisplayTypeName, &pResultSetterData, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_memberValue.AsValue());
    EXPECT_EQ(realDisplayTypeName, "Ns.FieldType");
    EXPECT_EQ(pResultSetterData, nullptr);

    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    const EvalResolverStub::WalkMembersCall &walkCall = stub.walkMembersCalls.at(0);
    EXPECT_EQ(walkCall.pInputValue, m_thisValue.AsValue());
    EXPECT_EQ(walkCall.pThread, &m_thread);
    EXPECT_EQ(walkCall.frameLevel, FrameLevel{2});
    EXPECT_TRUE(walkCall.provideSetterData);
    EXPECT_EQ(walkCall.specifier, FormatSpecifier::HexadecimalInteger);
    EXPECT_EQ(walkCall.offeredNames, std::vector<std::string>({"field"}));
    EXPECT_EQ(walkCall.getValueCalls, 1U);
    EXPECT_TRUE(stub.walkStackVarsCalls.empty());
    EXPECT_TRUE(stub.walkStaticMembersCalls.empty());
    ExpectNoLookupCalls(stub);
}

// The identifiers of a forced value of "this" walk the members of the member values too.
TEST_F(EvalResolverTest, ForcedThisValueWalksNestedMembers)
{
    EvalResolverStub &stub = GetStub();
    stub.memberLists.push_back(MakeMemberList(m_thisValue.AsValue(), {MakeMember("outer", m_memberValue.AsValue())}));
    stub.memberLists.push_back(MakeMemberList(m_memberValue.AsValue(), {MakeMember("inner", m_nestedValue.AsValue())}));

    std::vector<std::string> identifiers{"outer", "inner"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, m_thisValue.AsValue(), nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_nestedValue.AsValue());

    ASSERT_EQ(stub.walkMembersCalls.size(), 2U);
    EXPECT_EQ(stub.walkMembersCalls.at(0).pInputValue, m_thisValue.AsValue());
    EXPECT_EQ(stub.walkMembersCalls.at(0).offeredNames, std::vector<std::string>({"outer"}));
    EXPECT_FALSE(stub.walkMembersCalls.at(0).provideSetterData);
    EXPECT_EQ(stub.walkMembersCalls.at(1).pInputValue, m_memberValue.AsValue());
    EXPECT_EQ(stub.walkMembersCalls.at(1).offeredNames, std::vector<std::string>({"inner"}));
    EXPECT_FALSE(stub.walkMembersCalls.at(1).provideSetterData);
    ExpectNoLookupCalls(stub);
}

// A forced value of "this" without a member that matches the identifier fails the resolution without reaching the
// type lookups.
TEST_F(EvalResolverTest, ForcedThisValueFailsWithoutMember)
{
    EvalResolverStub &stub = GetStub();
    stub.memberLists.push_back(MakeMemberList(m_thisValue.AsValue(), {MakeMember("other", m_memberValue.AsValue())}));

    std::vector<std::string> identifiers{"missing"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, m_thisValue.AsValue(), nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkMembersCalls.at(0).offeredNames, std::vector<std::string>({"other"}));
    EXPECT_EQ(stub.walkMembersCalls.at(0).getValueCalls, 0U);
    EXPECT_TRUE(stub.walkStackVarsCalls.empty());
    EXPECT_TRUE(stub.walkStaticMembersCalls.empty());
    ExpectNoLookupCalls(stub);
}

// A failed member walk fails the resolution of the identifiers of the forced value of "this".
TEST_F(EvalResolverTest, ForcedThisValuePropagatesWalkFailure)
{
    GetStub().walkMembersResult = E_FAIL;

    std::vector<std::string> identifiers{"field"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, m_thisValue.AsValue(), nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);
    ExpectNoLookupCalls(GetStub());
}

// An empty identifier fails the resolution of a forced value of "this" before the member walk.
TEST_F(EvalResolverTest, ForcedThisValueRejectsEmptyIdentifier)
{
    std::vector<std::string> identifiers{""};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, m_thisValue.AsValue(), nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    ExpectNoLayerCalls(GetStub());
}

// An empty identifier fails the resolution after the members of the leading identifiers are walked.
TEST_F(EvalResolverTest, ForcedThisValueRejectsEmptyNestedIdentifier)
{
    EvalResolverStub &stub = GetStub();
    stub.memberLists.push_back(MakeMemberList(m_thisValue.AsValue(), {MakeMember("outer", m_memberValue.AsValue())}));

    std::vector<std::string> identifiers{"outer", ""};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, m_thisValue.AsValue(), nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkMembersCalls.at(0).pInputValue, m_thisValue.AsValue());
    ExpectNoLookupCalls(stub);
}

// The member walk offers the static members of a value to the callback as well, and the resolution skips them.
TEST_F(EvalResolverTest, ForcedThisValueSkipsStaticMember)
{
    EvalResolverStub &stub = GetStub();
    EvalResolverStub::Member staticField = MakeMember("field", m_staticValue.AsValue());
    staticField.isStatic = true;
    stub.memberLists.push_back(
        MakeMemberList(m_thisValue.AsValue(), {staticField, MakeMember("field", m_memberValue.AsValue())}));

    std::vector<std::string> identifiers{"field"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, m_thisValue.AsValue(), nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_memberValue.AsValue());
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkMembersCalls.at(0).offeredNames, std::vector<std::string>({"field", "field"}));
    EXPECT_EQ(stub.walkMembersCalls.at(0).getValueCalls, 1U);
}

// A member whose value cannot be obtained fails the resolution, and the fallback display type name of the failed
// value is cleared.
TEST_F(EvalResolverTest, ForcedThisValuePropagatesMemberValueFailure)
{
    EvalResolverStub &stub = GetStub();
    EvalResolverStub::Member field = MakeMember("field", m_memberValue.AsValue());
    field.getValueResult = CORDBG_E_IL_VAR_NOT_AVAILABLE;
    field.fallbackTypeName = "Ns.FieldType";
    stub.memberLists.push_back(MakeMemberList(m_thisValue.AsValue(), {field}));

    std::vector<std::string> identifiers{"field"};
    ToRelease<ICorDebugValue> trResultValue;
    std::string realDisplayTypeName = "type";

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, m_thisValue.AsValue(), nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, &realDisplayTypeName, nullptr,
                                               nullptr),
              CORDBG_E_IL_VAR_NOT_AVAILABLE);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_TRUE(realDisplayTypeName.empty());
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkMembersCalls.at(0).offeredNames, std::vector<std::string>({"field"}));
    EXPECT_EQ(stub.walkMembersCalls.at(0).getValueCalls, 1U);
    ExpectNoLookupCalls(stub);
}

// A property member reports its setter data, so the caller can assign the property of the parent value.
TEST_F(EvalResolverTest, ForcedThisValueCopiesMemberSetterData)
{
    EvalResolverStub &stub = GetStub();
    EvalResolverStub::Member property = MakeMember("property", m_memberValue.AsValue());
    property.isProperty = true;
    property.pThisValue = m_thisValue.AsValue();
    property.pPropertyType = &m_currentType;
    property.pSetterFunction = &m_setterFunction;
    stub.memberLists.push_back(MakeMemberList(m_thisValue.AsValue(), {property}));

    std::vector<std::string> identifiers{"property"};
    ToRelease<ICorDebugValue> trResultValue;
    std::unique_ptr<Walkers::SetterData> pResultSetterData;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, m_thisValue.AsValue(), nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, &pResultSetterData,
                                               nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_memberValue.AsValue());
    ASSERT_NE(pResultSetterData, nullptr);
    EXPECT_EQ(pResultSetterData->trThisValue.GetPtr(), m_thisValue.AsValue());
    EXPECT_EQ(pResultSetterData->trPropertyType.GetPtr(), &m_currentType);
    EXPECT_EQ(pResultSetterData->trSetterFunction.GetPtr(), &m_setterFunction);
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_TRUE(stub.walkMembersCalls.at(0).provideSetterData);
    ExpectNoLookupCalls(stub);
}

// A forced value of "this" without output setter data does not ask the member walk for the setter data.
TEST_F(EvalResolverTest, ForcedThisValueSkipsMemberSetterDataWithoutOutput)
{
    EvalResolverStub &stub = GetStub();
    EvalResolverStub::Member property = MakeMember("property", m_memberValue.AsValue());
    property.isProperty = true;
    property.pThisValue = m_thisValue.AsValue();
    property.pPropertyType = &m_currentType;
    property.pSetterFunction = &m_setterFunction;
    stub.memberLists.push_back(MakeMemberList(m_thisValue.AsValue(), {property}));

    std::vector<std::string> identifiers{"property"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, m_thisValue.AsValue(), nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_memberValue.AsValue());
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_FALSE(stub.walkMembersCalls.at(0).provideSetterData);
    ExpectNoLookupCalls(stub);
}

// -----------------------------------------------------------------------------
// Identifier lists without a forced value
// -----------------------------------------------------------------------------

// An empty identifier list without a forced value of "this" is rejected without reaching the stack walk.
TEST_F(EvalResolverTest, EmptyIdentifiersWithoutForcedValueFail)
{
    std::vector<std::string> identifiers;
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_INVALIDARG);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    ExpectNoLayerCalls(GetStub());
}

// -----------------------------------------------------------------------------
// Pseudo-variables
// -----------------------------------------------------------------------------

// $exception reports the current exception of the thread without reaching the layers below the resolver.
TEST_F(EvalResolverTest, ExceptionPseudoVariableReturnsCurrentException)
{
    std::vector<std::string> identifiers{"$exception"};
    ToRelease<ICorDebugValue> trResultValue;
    std::string realDisplayTypeName;
    std::unique_ptr<Walkers::SetterData> pResultSetterData;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, &realDisplayTypeName,
                                               &pResultSetterData, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_exceptionValue.AsValue());
    EXPECT_TRUE(realDisplayTypeName.empty());
    EXPECT_EQ(pResultSetterData, nullptr);
    EXPECT_EQ(m_thread.getCurrentExceptionCalls, 1U);
    EXPECT_EQ(m_thread.getIdCalls, 0U);
    EXPECT_EQ(m_thread.createEvalCalls, 0U);
    ExpectNoLayerCalls(GetStub());
}

// A failed lookup of the current exception fails the resolution of $exception.
TEST_F(EvalResolverTest, ExceptionPseudoVariablePropagatesLookupFailure)
{
    m_thread.getCurrentExceptionResult = E_FAIL;

    std::vector<std::string> identifiers{"$exception"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_EQ(m_thread.getCurrentExceptionCalls, 1U);
    ExpectNoLayerCalls(GetStub());
}

// $exception fails when the thread has no thrown exception.
TEST_F(EvalResolverTest, ExceptionPseudoVariableFailsWithoutException)
{
    m_thread.pException = nullptr;

    std::vector<std::string> identifiers{"$exception"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_EQ(m_thread.getCurrentExceptionCalls, 1U);
    ExpectNoLayerCalls(GetStub());
}

// The identifiers after $exception follow the members of the exception value.
TEST_F(EvalResolverTest, ExceptionPseudoVariableWalksMembers)
{
    EvalResolverStub &stub = GetStub();
    stub.memberLists.push_back(
        MakeMemberList(m_exceptionValue.AsValue(), {MakeMember("Message", m_memberValue.AsValue())}));

    std::vector<std::string> identifiers{"$exception", "Message"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_memberValue.AsValue());
    EXPECT_EQ(m_thread.getCurrentExceptionCalls, 1U);
    EXPECT_TRUE(stub.walkStackVarsCalls.empty());
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkMembersCalls.at(0).pInputValue, m_exceptionValue.AsValue());
    EXPECT_EQ(stub.walkMembersCalls.at(0).offeredNames, std::vector<std::string>({"Message"}));
    ExpectNoLookupCalls(stub);
}

// A member of the exception value that does not exist fails the resolution of $exception without reaching the type
// lookups.
TEST_F(EvalResolverTest, ExceptionPseudoVariablePropagatesMemberFailure)
{
    EvalResolverStub &stub = GetStub();

    std::vector<std::string> identifiers{"$exception", "Missing"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_TRUE(stub.walkMembersCalls.at(0).offeredNames.empty());
    ExpectNoLookupCalls(stub);
}

// $pid creates a 4-byte unsigned integer value of the process ID of the thread.
TEST_F(EvalResolverTest, ProcessIdPseudoVariableCreatesValue)
{
    constexpr uint32_t processId = 0x1234;
    m_process.processId = processId;

    std::vector<std::string> identifiers{"$pid"};
    ToRelease<ICorDebugValue> trResultValue;
    std::string realDisplayTypeName;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, &realDisplayTypeName, nullptr,
                                               nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_value.AsValue());
    EXPECT_TRUE(realDisplayTypeName.empty());
    EXPECT_EQ(m_thread.getProcessCalls, 1U);
    EXPECT_EQ(m_process.getIdCalls, 1U);
    EXPECT_EQ(m_thread.createEvalCalls, 1U);
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_U4);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pClass, nullptr);
    EXPECT_EQ(m_value.setValueCalls, 1U);
    EXPECT_EQ(m_value.setValueData, GetValueBytes(processId));
    ExpectNoLayerCalls(GetStub());
}

// A failed lookup of the process of the thread fails the resolution of $pid before the eval is created.
TEST_F(EvalResolverTest, ProcessIdPseudoVariablePropagatesProcessFailure)
{
    m_thread.getProcessResult = E_FAIL;

    std::vector<std::string> identifiers{"$pid"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_EQ(m_thread.getProcessCalls, 1U);
    EXPECT_EQ(m_thread.createEvalCalls, 0U);
    ExpectNoLayerCalls(GetStub());
}

// A failed lookup of the process ID fails the resolution of $pid before the eval is created.
TEST_F(EvalResolverTest, ProcessIdPseudoVariablePropagatesProcessIdFailure)
{
    m_process.getIdResult = E_FAIL;

    std::vector<std::string> identifiers{"$pid"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_EQ(m_process.getIdCalls, 1U);
    EXPECT_EQ(m_thread.createEvalCalls, 0U);
    ExpectNoLayerCalls(GetStub());
}

// A failed eval creation fails the resolution of $pid before the value is created.
TEST_F(EvalResolverTest, ProcessIdPseudoVariablePropagatesEvalCreationFailure)
{
    m_thread.createEvalResult = E_FAIL;

    std::vector<std::string> identifiers{"$pid"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_EQ(m_thread.createEvalCalls, 1U);
    EXPECT_TRUE(m_eval.createValueRequests.empty());
    ExpectNoLayerCalls(GetStub());
}

// A failed value creation fails the resolution of $pid before the value is filled.
TEST_F(EvalResolverTest, ProcessIdPseudoVariablePropagatesValueCreationFailure)
{
    m_eval.pCreatedValue = nullptr;

    std::vector<std::string> identifiers{"$pid"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_value.setValueCalls, 0U);
    ExpectNoLayerCalls(GetStub());
}

// A created value without the generic value interface fails the resolution of $pid, since the value cannot be filled.
TEST_F(EvalResolverTest, ProcessIdPseudoVariablePropagatesGenericValueFailure)
{
    m_value.supportGenericValue = false;

    std::vector<std::string> identifiers{"$pid"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_NOINTERFACE);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_value.setValueCalls, 0U);
    ExpectNoLayerCalls(GetStub());
}

// A value that cannot be filled fails the resolution of $pid.
TEST_F(EvalResolverTest, ProcessIdPseudoVariablePropagatesSetValueFailure)
{
    m_value.setValueResult = E_FAIL;

    std::vector<std::string> identifiers{"$pid"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_EQ(m_value.setValueCalls, 1U);
    ExpectNoLayerCalls(GetStub());
}

// A created value whose size is not the size of the process ID fails the resolution of $pid without filling the
// value, since the managed debugging API copies the whole value.
TEST_F(EvalResolverTest, ProcessIdPseudoVariableValueSizeMismatchFails)
{
    m_value.valueSize = sizeof(uint16_t);

    std::vector<std::string> identifiers{"$pid"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_EQ(m_thread.createEvalCalls, 1U);
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_value.getSizeCalls, 1U);
    EXPECT_EQ(m_value.setValueCalls, 0U);
    EXPECT_EQ(m_value.m_refCount, 1U);
    ExpectNoLayerCalls(GetStub());
}

// The identifiers after $pid follow the members of the created value.
TEST_F(EvalResolverTest, ProcessIdPseudoVariableWalksMembers)
{
    EvalResolverStub &stub = GetStub();
    stub.memberLists.push_back(MakeMemberList(m_value.AsValue(), {MakeMember("Property", m_memberValue.AsValue())}));

    std::vector<std::string> identifiers{"$pid", "Property"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_memberValue.AsValue());
    EXPECT_EQ(m_value.setValueCalls, 1U);
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkMembersCalls.at(0).pInputValue, m_value.AsValue());
    EXPECT_EQ(stub.walkMembersCalls.at(0).offeredNames, std::vector<std::string>({"Property"}));
    ExpectNoLookupCalls(stub);
}

// $tid creates a 4-byte unsigned integer value with the thread ID, without reading the process of the thread.
TEST_F(EvalResolverTest, ThreadIdPseudoVariableCreatesValue)
{
    constexpr uint32_t threadId = 0x42D;
    m_thread.threadId = threadId;

    std::vector<std::string> identifiers{"$tid"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_value.AsValue());
    EXPECT_EQ(m_thread.getProcessCalls, 0U);
    EXPECT_EQ(m_thread.getIdCalls, 1U);
    EXPECT_EQ(m_thread.createEvalCalls, 1U);
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_eval.createValueRequests.at(0).elemType, ELEMENT_TYPE_U4);
    EXPECT_EQ(m_eval.createValueRequests.at(0).pClass, nullptr);
    EXPECT_EQ(m_value.setValueCalls, 1U);
    EXPECT_EQ(m_value.setValueData, GetValueBytes(threadId));
    ExpectNoLayerCalls(GetStub());
}

// A failed lookup of the thread ID fails the resolution of $tid before the eval is created.
TEST_F(EvalResolverTest, ThreadIdPseudoVariablePropagatesThreadIdFailure)
{
    m_thread.getIdResult = E_FAIL;

    std::vector<std::string> identifiers{"$tid"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_EQ(m_thread.getIdCalls, 1U);
    EXPECT_EQ(m_thread.createEvalCalls, 0U);
    ExpectNoLayerCalls(GetStub());
}

// A failed eval creation fails the resolution of $tid before the value is created.
TEST_F(EvalResolverTest, ThreadIdPseudoVariablePropagatesEvalCreationFailure)
{
    m_thread.createEvalResult = E_FAIL;

    std::vector<std::string> identifiers{"$tid"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_EQ(m_thread.createEvalCalls, 1U);
    EXPECT_TRUE(m_eval.createValueRequests.empty());
    ExpectNoLayerCalls(GetStub());
}

// A failed value creation fails the resolution of $tid before the value is filled.
TEST_F(EvalResolverTest, ThreadIdPseudoVariablePropagatesValueCreationFailure)
{
    m_eval.pCreatedValue = nullptr;

    std::vector<std::string> identifiers{"$tid"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_value.setValueCalls, 0U);
    ExpectNoLayerCalls(GetStub());
}

// A created value without the generic value interface fails the resolution of $tid, since the value cannot be filled.
TEST_F(EvalResolverTest, ThreadIdPseudoVariablePropagatesGenericValueFailure)
{
    m_value.supportGenericValue = false;

    std::vector<std::string> identifiers{"$tid"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_NOINTERFACE);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_value.setValueCalls, 0U);
    ExpectNoLayerCalls(GetStub());
}

// A value that cannot be filled fails the resolution of $tid.
TEST_F(EvalResolverTest, ThreadIdPseudoVariablePropagatesSetValueFailure)
{
    m_value.setValueResult = E_FAIL;

    std::vector<std::string> identifiers{"$tid"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_EQ(m_value.setValueCalls, 1U);
    ExpectNoLayerCalls(GetStub());
}

// A created value whose size is not the size of the thread ID fails the resolution of $tid without filling the
// value, since the managed debugging API copies the whole value.
TEST_F(EvalResolverTest, ThreadIdPseudoVariableValueSizeMismatchFails)
{
    m_value.valueSize = sizeof(uint16_t);

    std::vector<std::string> identifiers{"$tid"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_EQ(m_thread.createEvalCalls, 1U);
    ASSERT_EQ(m_eval.createValueRequests.size(), 1U);
    EXPECT_EQ(m_value.getSizeCalls, 1U);
    EXPECT_EQ(m_value.setValueCalls, 0U);
    EXPECT_EQ(m_value.m_refCount, 1U);
    ExpectNoLayerCalls(GetStub());
}

// -----------------------------------------------------------------------------
// Stack variables
// -----------------------------------------------------------------------------

// A stack variable that matches the identifier is the result, and the member walk and the type lookups are not
// reached.
TEST_F(EvalResolverTest, StackVariableReturnsValue)
{
    EvalResolverStub &stub = GetStub();
    EvalResolverStub::StackVariable variable = MakeStackVariable("local", m_localValue.AsValue());
    variable.fallbackTypeName = "Ns.LocalType";
    stub.stackVariables.push_back(variable);

    std::vector<std::string> identifiers{"local"};
    ToRelease<ICorDebugValue> trResultValue;
    std::string realDisplayTypeName;
    ToRelease<ICorDebugType> trResultType;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{2}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, &realDisplayTypeName, nullptr,
                                               &trResultType),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_localValue.AsValue());
    EXPECT_EQ(realDisplayTypeName, "Ns.LocalType");
    EXPECT_EQ(trResultType.GetPtr(), nullptr);

    ASSERT_EQ(stub.walkStackVarsCalls.size(), 1U);
    const EvalResolverStub::WalkStackVarsCall &walkCall = stub.walkStackVarsCalls.at(0);
    EXPECT_EQ(walkCall.pThread, &m_thread);
    EXPECT_EQ(walkCall.frameLevel, FrameLevel{2});
    EXPECT_EQ(walkCall.offeredNames, std::vector<std::string>({"local"}));
    EXPECT_EQ(walkCall.getValueCalls, 1U);
    EXPECT_TRUE(stub.walkMembersCalls.empty());
    EXPECT_TRUE(stub.walkStaticMembersCalls.empty());
    ExpectNoLookupCalls(stub);
}

// The identifiers after a stack variable follow the members of the variable value.
TEST_F(EvalResolverTest, StackVariableResolvesMembers)
{
    EvalResolverStub &stub = GetStub();
    stub.stackVariables.push_back(MakeStackVariable("local", m_localValue.AsValue()));
    stub.memberLists.push_back(MakeMemberList(m_localValue.AsValue(), {MakeMember("field", m_memberValue.AsValue())}));

    std::vector<std::string> identifiers{"local", "field"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{1}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::DecimalInteger, &trResultValue, nullptr, nullptr,
                                               nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_memberValue.AsValue());

    ASSERT_EQ(stub.walkStackVarsCalls.size(), 1U);
    EXPECT_EQ(stub.walkStackVarsCalls.at(0).frameLevel, FrameLevel{1});
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    const EvalResolverStub::WalkMembersCall &walkCall = stub.walkMembersCalls.at(0);
    EXPECT_EQ(walkCall.pInputValue, m_localValue.AsValue());
    EXPECT_EQ(walkCall.pThread, &m_thread);
    EXPECT_EQ(walkCall.frameLevel, FrameLevel{1});
    EXPECT_EQ(walkCall.specifier, FormatSpecifier::DecimalInteger);
    EXPECT_EQ(walkCall.offeredNames, std::vector<std::string>({"field"}));
    EXPECT_TRUE(stub.walkStaticMembersCalls.empty());
    ExpectNoLookupCalls(stub);
}

// A failed stack walk fails the resolution before the type lookups.
TEST_F(EvalResolverTest, StackVariablePropagatesWalkFailure)
{
    GetStub().walkStackVarsResult = E_FAIL;

    std::vector<std::string> identifiers{"local"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    ASSERT_EQ(GetStub().walkStackVarsCalls.size(), 1U);
    EXPECT_TRUE(GetStub().walkMembersCalls.empty());
    ExpectNoLookupCalls(GetStub());
}

// A member of a stack variable that does not exist fails the resolution without reaching the type lookups.
TEST_F(EvalResolverTest, StackVariablePropagatesMemberFailure)
{
    EvalResolverStub &stub = GetStub();
    stub.stackVariables.push_back(MakeStackVariable("local", m_localValue.AsValue()));

    std::vector<std::string> identifiers{"local", "missing"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkMembersCalls.at(0).pInputValue, m_localValue.AsValue());
    EXPECT_TRUE(stub.walkMembersCalls.at(0).offeredNames.empty());
    ExpectNoLookupCalls(stub);
}

// A stack variable whose value is not available clears the fallback display type name and falls back to the type
// lookups, which receive the imports of the frame and the frame of the thread.
TEST_F(EvalResolverTest, StackVariableFallsBackToTypeLookupWhenValueUnavailable)
{
    EvalResolverStub &stub = GetStub();
    stub.imports[PDB::ImportsKind::ImportNamespace].push_back(PDB::Imports{"", "System", 0, ""});
    EvalResolverStub::StackVariable variable = MakeStackVariable("local", m_localValue.AsValue());
    variable.getValueResult = CORDBG_E_IL_VAR_NOT_AVAILABLE;
    variable.fallbackTypeName = "Ns.LocalType";
    stub.stackVariables.push_back(variable);

    std::vector<std::string> identifiers{"local"};
    ToRelease<ICorDebugValue> trResultValue;
    std::string realDisplayTypeName = "type";

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{2}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, &realDisplayTypeName, nullptr,
                                               nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_TRUE(realDisplayTypeName.empty());

    ASSERT_EQ(stub.walkStackVarsCalls.size(), 1U);
    EXPECT_EQ(stub.walkStackVarsCalls.at(0).getValueCalls, 1U);
    EXPECT_TRUE(stub.walkMembersCalls.empty());

    ASSERT_EQ(stub.importsRequests.size(), 1U);
    EXPECT_EQ(stub.importsRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.importsRequests.at(0).frameLevel, FrameLevel{2});
    ASSERT_EQ(stub.getFrameAtRequests.size(), 1U);
    EXPECT_EQ(stub.getFrameAtRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.getFrameAtRequests.at(0).frameLevel, FrameLevel{2});
    ASSERT_EQ(stub.realCodeTypeNameRequests.size(), 1U);
    EXPECT_EQ(stub.realCodeTypeNameRequests.at(0), &m_frame);
    ASSERT_EQ(stub.splitTypeNameRequests.size(), 1U);
    EXPECT_EQ(stub.splitTypeNameRequests.at(0).displayTypeName, "Ns.Current");
    EXPECT_FALSE(stub.splitTypeNameRequests.at(0).receivesRanks);

    // The nested lookup tries the current class with the identifier as its static member, and the global lookup
    // searches the whole identifier list in the modules of the process.
    ASSERT_EQ(stub.findTypeModuleRequests.size(), 1U);
    EXPECT_EQ(stub.findTypeModuleRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Current"}));
    EXPECT_FALSE(stub.findTypeModuleRequests.at(0).importsEmpty);
    ASSERT_EQ(stub.findTypeRequests.size(), 2U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Current"}));
    EXPECT_EQ(stub.findTypeRequests.at(0).pModule, &m_module);
    EXPECT_FALSE(stub.findTypeRequests.at(0).importsEmpty);
    EXPECT_EQ(stub.findTypeRequests.at(1).identifiers, std::vector<std::string>({"local"}));
    EXPECT_EQ(stub.findTypeRequests.at(1).pModule, nullptr);
    EXPECT_EQ(stub.findTypeRequests.at(1).nextIdentifier, 0);
    EXPECT_FALSE(stub.findTypeRequests.at(1).importsEmpty);
}

// A stack variable whose value is null clears the fallback display type name and falls back to the type lookups.
TEST_F(EvalResolverTest, StackVariableFallsBackToTypeLookupWhenValueIsNull)
{
    EvalResolverStub &stub = GetStub();
    stub.stackVariables.push_back(MakeStackVariable("local", nullptr));

    std::vector<std::string> identifiers{"local"};
    ToRelease<ICorDebugValue> trResultValue;
    std::string realDisplayTypeName = "type";

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, &realDisplayTypeName, nullptr,
                                               nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_TRUE(realDisplayTypeName.empty());

    ASSERT_EQ(stub.walkStackVarsCalls.size(), 1U);
    EXPECT_EQ(stub.walkStackVarsCalls.at(0).offeredNames, std::vector<std::string>({"local"}));
    EXPECT_EQ(stub.walkStackVarsCalls.at(0).getValueCalls, 1U);
    EXPECT_TRUE(stub.walkMembersCalls.empty());

    ASSERT_EQ(stub.findTypeRequests.size(), 2U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Current"}));
    EXPECT_EQ(stub.findTypeRequests.at(1).identifiers, std::vector<std::string>({"local"}));
}

// A stack variable takes precedence over the members of "this" when both match the identifier.
TEST_F(EvalResolverTest, StackVariableTakesPrecedenceOverThis)
{
    EvalResolverStub &stub = GetStub();
    stub.stackVariables.push_back(MakeStackVariable("this", m_thisValue.AsValue()));
    stub.stackVariables.push_back(MakeStackVariable("field", m_localValue.AsValue()));
    stub.memberLists.push_back(MakeMemberList(m_thisValue.AsValue(), {MakeMember("field", m_memberValue.AsValue())}));

    std::vector<std::string> identifiers{"field"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_localValue.AsValue());
    ASSERT_EQ(stub.walkStackVarsCalls.size(), 1U);
    EXPECT_EQ(stub.walkStackVarsCalls.at(0).offeredNames, std::vector<std::string>({"this", "field"}));
    EXPECT_EQ(stub.walkStackVarsCalls.at(0).getValueCalls, 2U);
    EXPECT_TRUE(stub.walkMembersCalls.empty());
    ExpectNoLookupCalls(stub);
}

// -----------------------------------------------------------------------------
// "this"
// -----------------------------------------------------------------------------

// The "this" identifier reports the value of "this" without walking the members of the value.
TEST_F(EvalResolverTest, ThisValueReturnedForThisIdentifier)
{
    EvalResolverStub &stub = GetStub();
    stub.stackVariables.push_back(MakeStackVariable("this", m_thisValue.AsValue()));

    std::vector<std::string> identifiers{"this"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_thisValue.AsValue());
    ASSERT_EQ(stub.walkStackVarsCalls.size(), 1U);
    EXPECT_EQ(stub.walkStackVarsCalls.at(0).offeredNames, std::vector<std::string>({"this"}));
    EXPECT_EQ(stub.walkStackVarsCalls.at(0).getValueCalls, 1U);
    EXPECT_TRUE(stub.walkMembersCalls.empty());
    ExpectNoLookupCalls(stub);
}

// An identifier other than "this" follows the members of the value of "this".
TEST_F(EvalResolverTest, ThisMemberResolvedForIdentifier)
{
    EvalResolverStub &stub = GetStub();
    stub.stackVariables.push_back(MakeStackVariable("this", m_thisValue.AsValue()));
    stub.memberLists.push_back(MakeMemberList(m_thisValue.AsValue(), {MakeMember("field", m_memberValue.AsValue())}));

    std::vector<std::string> identifiers{"field"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_memberValue.AsValue());
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkMembersCalls.at(0).pInputValue, m_thisValue.AsValue());
    EXPECT_EQ(stub.walkMembersCalls.at(0).offeredNames, std::vector<std::string>({"field"}));
    EXPECT_TRUE(stub.walkStaticMembersCalls.empty());
    ExpectNoLookupCalls(stub);
}

// The identifiers after "this" follow the members of the value of "this".
TEST_F(EvalResolverTest, ThisMemberResolvedForThisExpression)
{
    EvalResolverStub &stub = GetStub();
    stub.stackVariables.push_back(MakeStackVariable("this", m_thisValue.AsValue()));
    stub.memberLists.push_back(MakeMemberList(m_thisValue.AsValue(), {MakeMember("field", m_memberValue.AsValue())}));

    std::vector<std::string> identifiers{"this", "field"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_memberValue.AsValue());
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkMembersCalls.at(0).pInputValue, m_thisValue.AsValue());
    EXPECT_EQ(stub.walkMembersCalls.at(0).offeredNames, std::vector<std::string>({"field"}));
    ExpectNoLookupCalls(stub);
}

// A stack variable whose value is unavailable falls back to the member of "this" that matches the identifier.
TEST_F(EvalResolverTest, ThisMemberResolvedForUnavailableStackVariable)
{
    EvalResolverStub &stub = GetStub();
    stub.stackVariables.push_back(MakeStackVariable("this", m_thisValue.AsValue()));
    EvalResolverStub::StackVariable local = MakeStackVariable("field", m_localValue.AsValue());
    local.getValueResult = CORDBG_E_IL_VAR_NOT_AVAILABLE;
    local.fallbackTypeName = "Ns.LocalType";
    stub.stackVariables.push_back(local);
    EvalResolverStub::Member field = MakeMember("field", m_memberValue.AsValue());
    field.fallbackTypeName = "Ns.FieldType";
    stub.memberLists.push_back(MakeMemberList(m_thisValue.AsValue(), {field}));

    std::vector<std::string> identifiers{"field"};
    ToRelease<ICorDebugValue> trResultValue;
    std::string realDisplayTypeName = "type";

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, &realDisplayTypeName, nullptr,
                                               nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_memberValue.AsValue());
    EXPECT_EQ(realDisplayTypeName, "Ns.FieldType");

    ASSERT_EQ(stub.walkStackVarsCalls.size(), 1U);
    EXPECT_EQ(stub.walkStackVarsCalls.at(0).offeredNames, std::vector<std::string>({"this", "field"}));
    EXPECT_EQ(stub.walkStackVarsCalls.at(0).getValueCalls, 2U);
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkMembersCalls.at(0).pInputValue, m_thisValue.AsValue());
    EXPECT_EQ(stub.walkMembersCalls.at(0).offeredNames, std::vector<std::string>({"field"}));
    EXPECT_EQ(stub.walkMembersCalls.at(0).getValueCalls, 1U);
    ExpectNoLookupCalls(stub);
}

// A member of "this" that does not exist fails the member walk, and the type lookups below receive the whole
// identifier list, since the expressions that start with "this" are not types.
TEST_F(EvalResolverTest, ThisMemberFailureFallsBackToTypeLookup)
{
    EvalResolverStub &stub = GetStub();
    stub.stackVariables.push_back(MakeStackVariable("this", m_thisValue.AsValue()));

    std::vector<std::string> identifiers{"this", "missing"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);

    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkMembersCalls.at(0).pInputValue, m_thisValue.AsValue());
    EXPECT_TRUE(stub.walkMembersCalls.at(0).offeredNames.empty());

    ASSERT_EQ(stub.findTypeRequests.size(), 2U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Current", "this"}));
    EXPECT_EQ(stub.findTypeRequests.at(0).nextIdentifier, 0);
    EXPECT_EQ(stub.findTypeRequests.at(1).identifiers, std::vector<std::string>({"this", "missing"}));
    EXPECT_EQ(stub.findTypeRequests.at(1).nextIdentifier, 0);
    EXPECT_EQ(stub.findTypeRequests.at(1).pModule, nullptr);
    EXPECT_EQ(stub.importsRequests.size(), 1U);
    EXPECT_EQ(stub.getFrameAtRequests.size(), 1U);
}

// A value of "this" that is not available clears the fallback display type name and falls back to the type lookups.
TEST_F(EvalResolverTest, ThisIdentifierWithUnavailableValueFallsBackToTypeLookup)
{
    EvalResolverStub &stub = GetStub();
    EvalResolverStub::StackVariable variable = MakeStackVariable("this", m_thisValue.AsValue());
    variable.getValueResult = CORDBG_E_IL_VAR_NOT_AVAILABLE;
    variable.fallbackTypeName = "Ns.Type";
    stub.stackVariables.push_back(variable);

    std::vector<std::string> identifiers{"this"};
    ToRelease<ICorDebugValue> trResultValue;
    std::string realDisplayTypeName = "type";

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, &realDisplayTypeName, nullptr,
                                               nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_TRUE(realDisplayTypeName.empty());

    ASSERT_EQ(stub.walkStackVarsCalls.size(), 1U);
    EXPECT_EQ(stub.walkStackVarsCalls.at(0).getValueCalls, 1U);
    EXPECT_TRUE(stub.walkMembersCalls.empty());
    ASSERT_EQ(stub.findTypeRequests.size(), 2U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Current"}));
    EXPECT_EQ(stub.findTypeRequests.at(1).identifiers, std::vector<std::string>({"this"}));
}

// A value of "this" that is null clears the fallback display type name and falls back to the type lookups.
TEST_F(EvalResolverTest, ThisIdentifierWithNullValueFallsBackToTypeLookup)
{
    EvalResolverStub &stub = GetStub();
    stub.stackVariables.push_back(MakeStackVariable("this", nullptr));

    std::vector<std::string> identifiers{"this"};
    ToRelease<ICorDebugValue> trResultValue;
    std::string realDisplayTypeName = "type";

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, &realDisplayTypeName, nullptr,
                                               nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_TRUE(realDisplayTypeName.empty());

    ASSERT_EQ(stub.walkStackVarsCalls.size(), 1U);
    EXPECT_EQ(stub.walkStackVarsCalls.at(0).getValueCalls, 1U);
    EXPECT_TRUE(stub.walkMembersCalls.empty());

    ASSERT_EQ(stub.findTypeRequests.size(), 2U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Current"}));
    EXPECT_EQ(stub.findTypeRequests.at(1).identifiers, std::vector<std::string>({"this"}));
}

// A member of "this" whose value cannot be obtained clears the fallback display type name and falls back to the type
// lookups.
TEST_F(EvalResolverTest, ThisMemberValueFailureFallsBackToTypeLookup)
{
    EvalResolverStub &stub = GetStub();
    stub.stackVariables.push_back(MakeStackVariable("this", m_thisValue.AsValue()));
    EvalResolverStub::Member field = MakeMember("field", m_memberValue.AsValue());
    field.getValueResult = CORDBG_E_IL_VAR_NOT_AVAILABLE;
    field.fallbackTypeName = "Ns.FieldType";
    stub.memberLists.push_back(MakeMemberList(m_thisValue.AsValue(), {field}));

    std::vector<std::string> identifiers{"this", "field"};
    ToRelease<ICorDebugValue> trResultValue;
    std::string realDisplayTypeName = "type";

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, &realDisplayTypeName, nullptr,
                                               nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_TRUE(realDisplayTypeName.empty());

    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkMembersCalls.at(0).pInputValue, m_thisValue.AsValue());
    EXPECT_EQ(stub.walkMembersCalls.at(0).offeredNames, std::vector<std::string>({"field"}));
    EXPECT_EQ(stub.walkMembersCalls.at(0).getValueCalls, 1U);
    EXPECT_EQ(stub.importsRequests.size(), 1U);
    EXPECT_EQ(stub.findTypeRequests.size(), 2U);
}

// -----------------------------------------------------------------------------
// Static members of the types
// -----------------------------------------------------------------------------

// A nested class of the current class resolves the static member that follows the type identifiers, and the
// resolution asks the walk for the setter data and passes the specifier of the request.
TEST_F(EvalResolverTest, NestedTypeStaticMemberResolved)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypes[{"Ns", "Current", "Inner"}] = MakeFindTypeResponse(3, &m_nestedType);
    EvalResolverStub::Member staticField = MakeMember("StaticField", m_staticValue.AsValue());
    staticField.fallbackTypeName = "Ns.StaticFieldType";
    stub.staticMemberLists.push_back(MakeStaticMemberList(&m_nestedType, {staticField}));

    std::vector<std::string> identifiers{"Inner", "StaticField"};
    ToRelease<ICorDebugValue> trResultValue;
    std::string realDisplayTypeName;
    std::unique_ptr<Walkers::SetterData> pResultSetterData;
    ToRelease<ICorDebugType> trResultType;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{2}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::DisplaysInRawMode, &trResultValue, &realDisplayTypeName,
                                               &pResultSetterData, &trResultType),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_staticValue.AsValue());
    EXPECT_EQ(realDisplayTypeName, "Ns.StaticFieldType");
    EXPECT_EQ(pResultSetterData, nullptr);
    EXPECT_EQ(trResultType.GetPtr(), nullptr);

    ASSERT_EQ(stub.findTypeModuleRequests.size(), 1U);
    EXPECT_EQ(stub.findTypeModuleRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Current"}));
    EXPECT_EQ(stub.findTypeModuleRequests.at(0).pThread, &m_thread);
    EXPECT_TRUE(stub.findTypeModuleRequests.at(0).importsEmpty);

    ASSERT_EQ(stub.findTypeRequests.size(), 1U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Current", "Inner"}));
    EXPECT_EQ(stub.findTypeRequests.at(0).nextIdentifier, 0);
    EXPECT_EQ(stub.findTypeRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.findTypeRequests.at(0).pModule, &m_module);

    ASSERT_EQ(stub.walkStaticMembersCalls.size(), 1U);
    const EvalResolverStub::WalkStaticMembersCall &walkCall = stub.walkStaticMembersCalls.at(0);
    EXPECT_EQ(walkCall.pInputType, &m_nestedType);
    EXPECT_EQ(walkCall.pThread, &m_thread);
    EXPECT_EQ(walkCall.frameLevel, FrameLevel{2});
    EXPECT_TRUE(walkCall.provideSetterData);
    EXPECT_EQ(walkCall.specifier, FormatSpecifier::DisplaysInRawMode);
    EXPECT_EQ(walkCall.offeredNames, std::vector<std::string>({"StaticField"}));
    EXPECT_EQ(walkCall.getValueCalls, 1U);
    EXPECT_TRUE(stub.walkMembersCalls.empty());
}

// The identifier that the type lookup leaves after the resolved type is a static member of the type, and the
// identifiers that follow the member are the members of the member value.
TEST_F(EvalResolverTest, NestedStaticMemberResolvesMemberOfStaticObject)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypes[{"Ns", "Current", "Inner", "StaticObject"}] = MakeFindTypeResponse(3, &m_nestedType);
    stub.staticMemberLists.push_back(
        MakeStaticMemberList(&m_nestedType, {MakeMember("StaticObject", m_objectValue.AsValue())}));
    stub.memberLists.push_back(MakeMemberList(m_objectValue.AsValue(), {MakeMember("Field", m_memberValue.AsValue())}));

    std::vector<std::string> identifiers{"Inner", "StaticObject", "Field"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_memberValue.AsValue());

    ASSERT_EQ(stub.findTypeRequests.size(), 1U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers,
              std::vector<std::string>({"Ns", "Current", "Inner", "StaticObject"}));
    ASSERT_EQ(stub.walkStaticMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).pInputType, &m_nestedType);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).offeredNames, std::vector<std::string>({"StaticObject"}));
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkMembersCalls.at(0).pInputValue, m_objectValue.AsValue());
    EXPECT_EQ(stub.walkMembersCalls.at(0).offeredNames, std::vector<std::string>({"Field"}));
}

// A type that the global lookup resolves provides the static member that follows its identifiers.
TEST_F(EvalResolverTest, GlobalTypeStaticMemberResolved)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypes[{"MyClass", "StaticField"}] = MakeFindTypeResponse(1, &m_globalType);
    EvalResolverStub::Member staticField = MakeMember("StaticField", m_staticValue.AsValue());
    staticField.fallbackTypeName = "Ns.StaticFieldType";
    stub.staticMemberLists.push_back(MakeStaticMemberList(&m_globalType, {staticField}));

    std::vector<std::string> identifiers{"MyClass", "StaticField"};
    ToRelease<ICorDebugValue> trResultValue;
    std::string realDisplayTypeName;
    ToRelease<ICorDebugType> trResultType;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, &realDisplayTypeName, nullptr,
                                               &trResultType),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_staticValue.AsValue());
    EXPECT_EQ(realDisplayTypeName, "Ns.StaticFieldType");
    EXPECT_EQ(trResultType.GetPtr(), nullptr);

    // The value lookup and the type lookup of the current class fail first, so the global lookup searches all
    // modules of the process.
    ASSERT_EQ(stub.findTypeRequests.size(), 3U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Current", "MyClass"}));
    EXPECT_EQ(stub.findTypeRequests.at(0).pModule, &m_module);
    EXPECT_EQ(stub.findTypeRequests.at(1).identifiers,
              std::vector<std::string>({"Ns", "Current", "MyClass", "StaticField"}));
    EXPECT_EQ(stub.findTypeRequests.at(1).pModule, &m_module);
    EXPECT_EQ(stub.findTypeRequests.at(2).identifiers, std::vector<std::string>({"MyClass", "StaticField"}));
    EXPECT_EQ(stub.findTypeRequests.at(2).nextIdentifier, 0);
    EXPECT_EQ(stub.findTypeRequests.at(2).pThread, &m_thread);
    EXPECT_EQ(stub.findTypeRequests.at(2).pModule, nullptr);

    ASSERT_EQ(stub.walkStaticMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).pInputType, &m_globalType);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).offeredNames, std::vector<std::string>({"StaticField"}));
    EXPECT_TRUE(stub.walkMembersCalls.empty());
}

// The static member walk of a type that the global lookup resolves starts after the identifiers of the type name.
TEST_F(EvalResolverTest, GlobalTypeStaticMemberSkipsTypeIdentifiers)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypes[{"Ns", "MyClass", "StaticField"}] = MakeFindTypeResponse(2, &m_globalType);
    stub.staticMemberLists.push_back(
        MakeStaticMemberList(&m_globalType, {MakeMember("StaticField", m_staticValue.AsValue())}));

    std::vector<std::string> identifiers{"Ns", "MyClass", "StaticField"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_staticValue.AsValue());

    ASSERT_EQ(stub.findTypeRequests.size(), 2U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Current", "Ns", "MyClass"}));
    EXPECT_EQ(stub.findTypeRequests.at(1).identifiers, std::vector<std::string>({"Ns", "MyClass", "StaticField"}));
    ASSERT_EQ(stub.walkStaticMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).pInputType, &m_globalType);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).offeredNames, std::vector<std::string>({"StaticField"}));
}

// A static member of a global type that is an object value walks the members of the static member value.
TEST_F(EvalResolverTest, GlobalTypeStaticMemberResolvesMembers)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypes[{"MyClass", "StaticObject", "Field"}] = MakeFindTypeResponse(1, &m_globalType);
    stub.staticMemberLists.push_back(
        MakeStaticMemberList(&m_globalType, {MakeMember("StaticObject", m_objectValue.AsValue())}));
    stub.memberLists.push_back(MakeMemberList(m_objectValue.AsValue(), {MakeMember("Field", m_memberValue.AsValue())}));

    std::vector<std::string> identifiers{"MyClass", "StaticObject", "Field"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_memberValue.AsValue());

    ASSERT_EQ(stub.walkStaticMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).pInputType, &m_globalType);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).offeredNames, std::vector<std::string>({"StaticObject"}));
    ASSERT_EQ(stub.walkMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkMembersCalls.at(0).pInputValue, m_objectValue.AsValue());
    EXPECT_EQ(stub.walkMembersCalls.at(0).offeredNames, std::vector<std::string>({"Field"}));
}

// When the nested lookup of the current class resolves only a part of the path, the lookup trims the class
// identifiers and finds the nested type of the enclosing class.
TEST_F(EvalResolverTest, NestedClassIdentifiersTrimmedForNestedType)
{
    EvalResolverStub &stub = GetStub();
    stub.realCodeTypeName = "Ns.Outer.Inner";
    stub.classIdentifiers = {"Ns", "Outer", "Inner"};
    // The first lookup covers the current class and leaves "Nested" to the static member walk, which does not find
    // the member. The second lookup covers the nested type of the enclosing class Ns.Outer.
    stub.findTypes[{"Ns", "Outer", "Inner", "Nested"}] = MakeFindTypeResponse(3, &m_currentType);
    stub.findTypes[{"Ns", "Outer", "Nested"}] = MakeFindTypeResponse(3, &m_nestedType);
    stub.staticMemberLists.push_back(
        MakeStaticMemberList(&m_nestedType, {MakeMember("Field", m_staticValue.AsValue())}));

    std::vector<std::string> identifiers{"Nested", "Field"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_staticValue.AsValue());

    ASSERT_EQ(stub.splitTypeNameRequests.size(), 1U);
    EXPECT_EQ(stub.splitTypeNameRequests.at(0).displayTypeName, "Ns.Outer.Inner");
    ASSERT_EQ(stub.findTypeModuleRequests.size(), 1U);
    EXPECT_EQ(stub.findTypeModuleRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Outer", "Inner"}));
    ASSERT_EQ(stub.findTypeRequests.size(), 2U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Outer", "Inner", "Nested"}));
    EXPECT_EQ(stub.findTypeRequests.at(0).pModule, &m_module);
    EXPECT_EQ(stub.findTypeRequests.at(1).identifiers, std::vector<std::string>({"Ns", "Outer", "Nested"}));
    EXPECT_EQ(stub.findTypeRequests.at(1).pModule, &m_module);

    ASSERT_EQ(stub.walkStaticMembersCalls.size(), 2U);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).pInputType, &m_currentType);
    EXPECT_TRUE(stub.walkStaticMembersCalls.at(0).offeredNames.empty());
    EXPECT_EQ(stub.walkStaticMembersCalls.at(1).pInputType, &m_nestedType);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(1).offeredNames, std::vector<std::string>({"Field"}));
}

// When the nested type lookup of the current class resolves only a part of the path, the lookup trims the class
// identifiers and reports the nested type of the enclosing class as the result type.
TEST_F(EvalResolverTest, NestedClassIdentifiersTrimmedForResultType)
{
    EvalResolverStub &stub = GetStub();
    stub.realCodeTypeName = "Ns.Outer.Inner";
    stub.classIdentifiers = {"Ns", "Outer", "Inner"};
    // The first lookup covers the current class and leaves "Nested" unresolved, so the lookup trims the class
    // identifiers and resolves the nested type of the enclosing class Ns.Outer.
    stub.findTypes[{"Ns", "Outer", "Inner", "Nested"}] = MakeFindTypeResponse(3, &m_currentType);
    stub.findTypes[{"Ns", "Outer", "Nested"}] = MakeFindTypeResponse(3, &m_nestedType);

    std::vector<std::string> identifiers{"Nested"};
    ToRelease<ICorDebugValue> trResultValue;
    ToRelease<ICorDebugType> trResultType;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, &trResultType),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_EQ(trResultType.GetPtr(), &m_nestedType);

    ASSERT_EQ(stub.splitTypeNameRequests.size(), 2U);
    ASSERT_EQ(stub.findTypeModuleRequests.size(), 2U);
    ASSERT_EQ(stub.findTypeRequests.size(), 3U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Outer", "Inner"}));
    EXPECT_EQ(stub.findTypeRequests.at(1).identifiers, std::vector<std::string>({"Ns", "Outer", "Inner", "Nested"}));
    EXPECT_EQ(stub.findTypeRequests.at(2).identifiers, std::vector<std::string>({"Ns", "Outer", "Nested"}));
    EXPECT_TRUE(stub.walkStaticMembersCalls.empty());
}

// A single identifier is never looked up with an empty identifier path, even when the nested lookups resolve every
// shortened class name.
TEST_F(EvalResolverTest, SingleIdentifierLookupStopsAtEmptyTypePath)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypes[{"Ns", "Current"}] = MakeFindTypeResponse(2, &m_currentType);
    stub.findTypes[{"Ns"}] = MakeFindTypeResponse(1, &m_nestedType);

    std::vector<std::string> identifiers{"Missing"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);

    ASSERT_EQ(stub.findTypeRequests.size(), 3U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Current"}));
    EXPECT_EQ(stub.findTypeRequests.at(1).identifiers, std::vector<std::string>({"Ns"}));
    EXPECT_EQ(stub.findTypeRequests.at(2).identifiers, std::vector<std::string>({"Missing"}));
    EXPECT_EQ(stub.findTypeRequests.at(2).pModule, nullptr);

    // The static member walk visits the current class and the namespace of the shortened class name.
    ASSERT_EQ(stub.walkStaticMembersCalls.size(), 2U);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).pInputType, &m_currentType);
    EXPECT_TRUE(stub.walkStaticMembersCalls.at(0).offeredNames.empty());
    EXPECT_EQ(stub.walkStaticMembersCalls.at(1).pInputType, &m_nestedType);
    EXPECT_TRUE(stub.walkStaticMembersCalls.at(1).offeredNames.empty());
}

// When the metadata helpers split the display type name of the frame into no class identifiers, the module lookup
// of the nested lookups rejects the empty type path, so the global lookup resolves the identifiers.
TEST_F(EvalResolverTest, NestedLookupSkippedWithoutClassIdentifiers)
{
    EvalResolverStub &stub = GetStub();
    stub.classIdentifiers.clear();
    stub.findTypes[{"MyClass", "Field"}] = MakeFindTypeResponse(1, &m_globalType);
    stub.staticMemberLists.push_back(
        MakeStaticMemberList(&m_globalType, {MakeMember("Field", m_staticValue.AsValue())}));

    std::vector<std::string> identifiers{"MyClass", "Field"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_staticValue.AsValue());

    ASSERT_EQ(stub.findTypeModuleRequests.size(), 1U);
    EXPECT_TRUE(stub.findTypeModuleRequests.at(0).identifiers.empty());
    ASSERT_EQ(stub.findTypeRequests.size(), 1U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"MyClass", "Field"}));
    EXPECT_EQ(stub.findTypeRequests.at(0).pModule, nullptr);
    ASSERT_EQ(stub.walkStaticMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).pInputType, &m_globalType);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).offeredNames, std::vector<std::string>({"Field"}));
}

// A failed lookup of the module of the current class skips the nested lookups, so the global lookup resolves the
// identifiers.
TEST_F(EvalResolverTest, NestedLookupFallsBackToGlobalLookupWhenModuleLookupFails)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypeModuleResult = E_FAIL;
    stub.findTypes[{"MyClass", "Field"}] = MakeFindTypeResponse(1, &m_globalType);
    stub.staticMemberLists.push_back(
        MakeStaticMemberList(&m_globalType, {MakeMember("Field", m_staticValue.AsValue())}));

    std::vector<std::string> identifiers{"MyClass", "Field"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_staticValue.AsValue());

    ASSERT_EQ(stub.findTypeModuleRequests.size(), 1U);
    ASSERT_EQ(stub.findTypeRequests.size(), 1U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"MyClass", "Field"}));
    EXPECT_EQ(stub.findTypeRequests.at(0).pModule, nullptr);
    ASSERT_EQ(stub.walkStaticMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).pInputType, &m_globalType);
}

// The identifiers of a nested class that the nested lookup resolves completely provide the type of the expression
// when the caller asks for it, and the static member lookup does not change the result.
TEST_F(EvalResolverTest, NestedTypeProvidedAsResultType)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypes[{"Ns", "Current"}] = MakeFindTypeResponse(2, &m_currentType);
    stub.findTypes[{"Ns", "Current", "Inner"}] = MakeFindTypeResponse(3, &m_nestedType);

    std::vector<std::string> identifiers{"Inner"};
    ToRelease<ICorDebugValue> trResultValue;
    ToRelease<ICorDebugType> trResultType;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, &trResultType),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_EQ(trResultType.GetPtr(), &m_nestedType);

    // The value lookup walks the static members of the current class first, and the type lookup resolves the nested
    // type of the current class next.
    ASSERT_EQ(stub.findTypeModuleRequests.size(), 2U);
    ASSERT_EQ(stub.splitTypeNameRequests.size(), 2U);
    EXPECT_EQ(stub.splitTypeNameRequests.at(0).displayTypeName, "Ns.Current");
    EXPECT_EQ(stub.splitTypeNameRequests.at(1).displayTypeName, "Ns.Current");
    ASSERT_EQ(stub.findTypeRequests.size(), 3U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Current"}));
    EXPECT_EQ(stub.findTypeRequests.at(1).identifiers, std::vector<std::string>({"Ns"}));
    EXPECT_EQ(stub.findTypeRequests.at(2).identifiers, std::vector<std::string>({"Ns", "Current", "Inner"}));
    ASSERT_EQ(stub.walkStaticMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).pInputType, &m_currentType);
    EXPECT_TRUE(stub.walkStaticMembersCalls.at(0).offeredNames.empty());
}

// The identifiers of a type that the global lookup resolves completely provide the type of the expression when the
// caller asks for it.
TEST_F(EvalResolverTest, GlobalTypeProvidedAsResultType)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypeModuleResult = E_FAIL;
    stub.findTypes[{"Ns", "MyClass"}] = MakeFindTypeResponse(2, &m_globalType);

    std::vector<std::string> identifiers{"Ns", "MyClass"};
    ToRelease<ICorDebugValue> trResultValue;
    ToRelease<ICorDebugType> trResultType;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, &trResultType),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_EQ(trResultType.GetPtr(), &m_globalType);

    // Both nested lookups ask for the module of the current class before they fail.
    EXPECT_EQ(stub.splitTypeNameRequests.size(), 2U);
    EXPECT_EQ(stub.findTypeModuleRequests.size(), 2U);
    ASSERT_EQ(stub.findTypeRequests.size(), 1U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"Ns", "MyClass"}));
    EXPECT_EQ(stub.findTypeRequests.at(0).nextIdentifier, 0);
    EXPECT_EQ(stub.findTypeRequests.at(0).pModule, nullptr);
    EXPECT_TRUE(stub.walkStaticMembersCalls.empty());
}

// A type-only expression without a caller that asks for the type is an invalid argument, since there is no value to
// resolve into a member.
TEST_F(EvalResolverTest, TypeOnlyExpressionFailsWithoutResultType)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypes[{"MyClass"}] = MakeFindTypeResponse(1, &m_globalType);

    std::vector<std::string> identifiers{"MyClass"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_INVALIDARG);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);

    ASSERT_EQ(stub.findTypeRequests.size(), 2U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Current"}));
    EXPECT_EQ(stub.findTypeRequests.at(1).identifiers, std::vector<std::string>({"MyClass"}));
    EXPECT_EQ(stub.findTypeRequests.at(1).pModule, nullptr);
    EXPECT_TRUE(stub.walkStaticMembersCalls.empty());
}

// The result of a failed global type lookup is the result of the resolution when the identifiers cannot be resolved.
TEST_F(EvalResolverTest, GlobalFindTypeFailurePropagates)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypeDefaultResult = E_INVALIDARG;

    std::vector<std::string> identifiers{"Missing", "Field"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_INVALIDARG);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);

    ASSERT_EQ(stub.findTypeRequests.size(), 2U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Current", "Missing"}));
    EXPECT_EQ(stub.findTypeRequests.at(1).identifiers, std::vector<std::string>({"Missing", "Field"}));
    EXPECT_EQ(stub.findTypeRequests.at(1).pModule, nullptr);
    EXPECT_TRUE(stub.walkStaticMembersCalls.empty());
}

// A failed static member walk fails the resolution of the static member of a type.
TEST_F(EvalResolverTest, StaticMemberPropagatesWalkFailure)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypes[{"MyClass", "Field"}] = MakeFindTypeResponse(1, &m_globalType);
    stub.walkStaticMembersResult = E_FAIL;

    std::vector<std::string> identifiers{"MyClass", "Field"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    ASSERT_EQ(stub.walkStaticMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).pInputType, &m_globalType);
    EXPECT_TRUE(stub.walkMembersCalls.empty());
}

// A type that the global lookup resolves but that has no static member matching the identifier fails the
// resolution, and the static member walk visits the members of the type only.
TEST_F(EvalResolverTest, StaticMemberFailsWithoutMember)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypes[{"MyClass", "Missing"}] = MakeFindTypeResponse(1, &m_globalType);

    std::vector<std::string> identifiers{"MyClass", "Missing"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    ASSERT_EQ(stub.walkStaticMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).pInputType, &m_globalType);
    EXPECT_TRUE(stub.walkStaticMembersCalls.at(0).offeredNames.empty());
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).getValueCalls, 0U);
    EXPECT_TRUE(stub.walkMembersCalls.empty());
}

// A static member whose value cannot be obtained fails the resolution, and the fallback display type name of the
// failed value is cleared.
TEST_F(EvalResolverTest, StaticMemberPropagatesValueFailure)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypes[{"MyClass", "Field"}] = MakeFindTypeResponse(1, &m_globalType);
    EvalResolverStub::Member staticField = MakeMember("Field", m_staticValue.AsValue());
    staticField.getValueResult = CORDBG_E_IL_VAR_NOT_AVAILABLE;
    staticField.fallbackTypeName = "Ns.FieldType";
    stub.staticMemberLists.push_back(MakeStaticMemberList(&m_globalType, {staticField}));

    std::vector<std::string> identifiers{"MyClass", "Field"};
    ToRelease<ICorDebugValue> trResultValue;
    std::string realDisplayTypeName = "type";

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, &realDisplayTypeName, nullptr,
                                               nullptr),
              CORDBG_E_IL_VAR_NOT_AVAILABLE);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    EXPECT_TRUE(realDisplayTypeName.empty());
    ASSERT_EQ(stub.walkStaticMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).offeredNames, std::vector<std::string>({"Field"}));
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).getValueCalls, 1U);
}

// A static property reports its setter data, which has no instance value, so the caller can assign the property.
TEST_F(EvalResolverTest, StaticMemberCopiesSetterData)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypes[{"MyClass", "Property"}] = MakeFindTypeResponse(1, &m_globalType);
    EvalResolverStub::Member property = MakeMember("Property", m_staticValue.AsValue());
    property.isProperty = true;
    property.pPropertyType = &m_currentType;
    property.pSetterFunction = &m_setterFunction;
    stub.staticMemberLists.push_back(MakeStaticMemberList(&m_globalType, {property}));

    std::vector<std::string> identifiers{"MyClass", "Property"};
    ToRelease<ICorDebugValue> trResultValue;
    std::unique_ptr<Walkers::SetterData> pResultSetterData;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, &pResultSetterData,
                                               nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_staticValue.AsValue());
    ASSERT_NE(pResultSetterData, nullptr);
    EXPECT_EQ(pResultSetterData->trThisValue.GetPtr(), nullptr);
    EXPECT_EQ(pResultSetterData->trPropertyType.GetPtr(), &m_currentType);
    EXPECT_EQ(pResultSetterData->trSetterFunction.GetPtr(), &m_setterFunction);
    ASSERT_EQ(stub.walkStaticMembersCalls.size(), 1U);
    EXPECT_TRUE(stub.walkStaticMembersCalls.at(0).provideSetterData);
}

// A static member without output setter data does not ask the static member walk for the setter data.
TEST_F(EvalResolverTest, StaticMemberSkipsSetterDataWithoutOutput)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypes[{"MyClass", "Property"}] = MakeFindTypeResponse(1, &m_globalType);
    EvalResolverStub::Member property = MakeMember("Property", m_staticValue.AsValue());
    property.isProperty = true;
    property.pPropertyType = &m_currentType;
    property.pSetterFunction = &m_setterFunction;
    stub.staticMemberLists.push_back(MakeStaticMemberList(&m_globalType, {property}));

    std::vector<std::string> identifiers{"MyClass", "Property"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_staticValue.AsValue());
    ASSERT_EQ(stub.walkStaticMembersCalls.size(), 1U);
    EXPECT_FALSE(stub.walkStaticMembersCalls.at(0).provideSetterData);
}

// An empty identifier that follows the type identifiers fails the resolution before the static member walk.
TEST_F(EvalResolverTest, StaticMemberRejectsEmptyIdentifier)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypes[{"MyClass", ""}] = MakeFindTypeResponse(1, &m_globalType);

    std::vector<std::string> identifiers{"MyClass", ""};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    ASSERT_EQ(stub.findTypeRequests.size(), 2U);
    EXPECT_EQ(stub.findTypeRequests.at(1).identifiers, std::vector<std::string>({"MyClass", ""}));
    EXPECT_TRUE(stub.walkStaticMembersCalls.empty());
}

// The identifiers that the module lookup of the current class replaces are used for the nested type path, the same
// way as the real helper expands the aliases of the imports.
TEST_F(EvalResolverTest, FindTypeModuleReplacementUsedForNestedPath)
{
    EvalResolverStub &stub = GetStub();
    stub.classIdentifiers = {"cur"};
    stub.findTypeModuleReplacedIdentifiers = {"Ns", "Current"};
    stub.findTypes[{"Ns", "Current", "Inner"}] = MakeFindTypeResponse(3, &m_nestedType);
    stub.staticMemberLists.push_back(
        MakeStaticMemberList(&m_nestedType, {MakeMember("Field", m_staticValue.AsValue())}));

    std::vector<std::string> identifiers{"Inner", "Field"};
    ToRelease<ICorDebugValue> trResultValue;

    ASSERT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              S_OK);
    EXPECT_EQ(trResultValue.GetPtr(), m_staticValue.AsValue());

    ASSERT_EQ(stub.findTypeModuleRequests.size(), 1U);
    EXPECT_EQ(stub.findTypeModuleRequests.at(0).identifiers, std::vector<std::string>({"cur"}));
    ASSERT_EQ(stub.findTypeRequests.size(), 1U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"Ns", "Current", "Inner"}));
    ASSERT_EQ(stub.walkStaticMembersCalls.size(), 1U);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).pInputType, &m_nestedType);
    EXPECT_EQ(stub.walkStaticMembersCalls.at(0).offeredNames, std::vector<std::string>({"Field"}));
}

// A failed lookup of the frame of the thread fails the resolution after the imports are collected.
TEST_F(EvalResolverTest, FrameLookupFailurePropagates)
{
    EvalResolverStub &stub = GetStub();
    stub.getFrameAtResult = E_FAIL;

    std::vector<std::string> identifiers{"Missing"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{1}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);

    ASSERT_EQ(stub.importsRequests.size(), 1U);
    EXPECT_EQ(stub.importsRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.importsRequests.at(0).frameLevel, FrameLevel{1});
    ASSERT_EQ(stub.getFrameAtRequests.size(), 1U);
    EXPECT_EQ(stub.getFrameAtRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(stub.getFrameAtRequests.at(0).frameLevel, FrameLevel{1});
    EXPECT_TRUE(stub.realCodeTypeNameRequests.empty());
    EXPECT_TRUE(stub.splitTypeNameRequests.empty());
    EXPECT_TRUE(stub.findTypeRequests.empty());
    EXPECT_TRUE(stub.walkMembersCalls.empty());
    EXPECT_TRUE(stub.walkStaticMembersCalls.empty());
}

// A thread without a frame fails the resolution before the display type name of the frame is read.
TEST_F(EvalResolverTest, MissingFrameFailsLookup)
{
    EvalResolverStub &stub = GetStub();
    stub.pFoundFrame = nullptr;

    std::vector<std::string> identifiers{"Missing"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_FAIL);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);
    ASSERT_EQ(stub.getFrameAtRequests.size(), 1U);
    EXPECT_TRUE(stub.realCodeTypeNameRequests.empty());
    EXPECT_TRUE(stub.splitTypeNameRequests.empty());
    EXPECT_TRUE(stub.findTypeRequests.empty());
}

// A failed lookup of the display type name of the frame does not stop the resolution, so the lookups receive an
// empty display type name.
TEST_F(EvalResolverTest, RealCodeTypeNameFailureIgnored)
{
    EvalResolverStub &stub = GetStub();
    stub.realCodeTypeNameResult = E_FAIL;
    stub.classIdentifiers.clear();
    stub.findTypes[{"MyClass"}] = MakeFindTypeResponse(1, &m_globalType);

    std::vector<std::string> identifiers{"MyClass"};
    ToRelease<ICorDebugValue> trResultValue;

    EXPECT_EQ(EvalResolver::ResolveIdentifiers(&m_thread, FrameLevel{0}, nullptr, nullptr, identifiers,
                                               FormatSpecifier::None, &trResultValue, nullptr, nullptr, nullptr),
              E_INVALIDARG);
    EXPECT_EQ(trResultValue.GetPtr(), nullptr);

    ASSERT_EQ(stub.splitTypeNameRequests.size(), 1U);
    EXPECT_TRUE(stub.splitTypeNameRequests.at(0).displayTypeName.empty());
    ASSERT_EQ(stub.findTypeModuleRequests.size(), 1U);
    EXPECT_TRUE(stub.findTypeModuleRequests.at(0).identifiers.empty());
    ASSERT_EQ(stub.findTypeRequests.size(), 1U);
    EXPECT_EQ(stub.findTypeRequests.at(0).identifiers, std::vector<std::string>({"MyClass"}));
}

} // unnamed namespace
