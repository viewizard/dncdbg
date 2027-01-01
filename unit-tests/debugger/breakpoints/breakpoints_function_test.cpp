// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Function breakpoints (src/debugger/breakpoints/breakpoints_function.cpp): the registry of the function
// breakpoints provided by the protocol, the resolution of the methods that the breakpoints name in the loaded
// modules, the report of a hit of a resolved breakpoint and the reset of the resolved breakpoints of a session.
//
// The function breakpoints layer keeps the protocol-provided breakpoints in a process-wide state, so the fixture
// resets the layer before and after every test, and the doubles of the layers that the layer under test calls start
// in their default state (see breakpoints_function_test_stub.cpp). A test describes the compiled module through the
// metadata doubles (see metadata_test_util.h), and the layer under test reads the requests that it made to the
// doubles (see breakpoints_function_test_util.h). The DAP events that the layer emits are written to the protocol
// stream by the real protocol layer, which the tests capture.

#include "debugger/breakpoints/breakpoints_function.h"
#include "unit-tests/debugger/breakpoints/breakpoints_function_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include "unit-tests/protocol/protocol_test_util.h"
#include "utils/hresult.h"
#include "utils/utf.h"
#include <algorithm>
#include <cstdint>
#include <deque>
#include <gtest/gtest.h>
#include <initializer_list>
#include <json/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace
{

namespace FunctionBreakpoints = DNCDbg::FunctionBreakpoints;

using BreakpointsFunctionTestUtil::FakeFrame;
using BreakpointsFunctionTestUtil::FakeFunction;
using BreakpointsFunctionTestUtil::FakeFunctionBreakpoint;
using BreakpointsFunctionTestUtil::FakeModule;
using BreakpointsFunctionTestUtil::FakeThread;
using BreakpointsFunctionTestUtil::FakeValue;
using BreakpointsFunctionTestUtil::FakeValueEnum;
using BreakpointsFunctionTestUtil::FunctionBreakpointsStub;
using BreakpointsFunctionTestUtil::GetStub;
using DNCDbg::Breakpoint;
using DNCDbg::FunctionBreakpoint;
using DNCDbg::HitCondition;
using DNCDbg::HitConditionOp;
using DNCDbg::S_SKIP;
using DNCDbg::ToUtf16;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeMetaDataImport2;
using nlohmann::json;
using ProtocolTestUtil::ParseMessages;
using ProtocolTestUtil::ProtocolMessage;
using ProtocolTestUtil::StdoutCapture;

// The addresses of the modules of the tests and the native addresses of the code points of the tests.
constexpr CORDB_ADDRESS testModuleAddress = 0x10000000;
constexpr CORDB_ADDRESS otherModuleAddress = 0x20000000;
constexpr CORDB_ADDRESS testNativeAddress = 0x7FF000001000;
constexpr CORDB_ADDRESS otherNativeAddress = 0x7FF000002000;

// The IL offsets of the code points of the tests: the first user code IL offset of a method and the IL offset of
// another code point of the same method.
constexpr uint32_t firstUserCodeIlOffset = 5;
constexpr uint32_t otherIlOffset = 9;

// The method name, the names of the types that declare the methods of the tests and the display name of a nested
// type of the tests.
constexpr const char *pMethodName = "MethodA";
constexpr const char *pOtherMethodName = "MethodB";
constexpr const char *pTypeName = "Program.ClassA";
constexpr const char *pOtherTypeName = "Program.ClassB";
constexpr const char *pNestedTypeName = "InnerClass";
constexpr const char *pNestedTypeDisplayName = "Program.ClassA.InnerClass";

// Provides the breakpoint IDs of the tests, the way the breakpoints facade hands its ID counter to the layer.
struct BreakpointIdSource
{
    // The ID of the next breakpoint that the layer creates.
    mutable uint32_t nextId{1};

    uint32_t operator()() const noexcept
    {
        return nextId++;
    }
};

// The fixture of the function breakpoints tests. The layer under test, the metadata of the fake modules and the
// doubles are shared by the tests, so every test starts and ends with that state reset.
class FunctionBreakpointsTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = FunctionBreakpointsStub{};
        // The layer keeps the protocol-provided breakpoints in a process-wide state, so the fixture resets the layer
        // between the tests.
        FunctionBreakpoints::Initialize();

        m_module.baseAddress = testModuleAddress;
        m_module.pMetaDataImport = &m_metaDataImport;
        m_otherModule.baseAddress = otherModuleAddress;
        m_otherModule.pMetaDataImport = &m_otherMetaDataImport;

        // The capture is started last, so the output of the initialization of the layer does not mix with the
        // messages emitted by the test.
        m_capture.Start();
    }

    void TearDown() override
    {
        static_cast<void>(m_capture.Stop());
        FunctionBreakpoints::Initialize();
        GetStub() = FunctionBreakpointsStub{};
    }

  public:

    // -------------------------------------------------------------------------
    // Compiled module of the tests
    // -------------------------------------------------------------------------

    // Adds the type definition `typeName` to the metadata of the module of the tests and reports `displayName` as
    // its display name. Returns the token of the type definition.
    [[nodiscard]] mdTypeDef AddType(const std::string &typeName, const std::string &displayName)
    {
        const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(ToUtf16(typeName));
        GetStub().displayNames[{&m_metaDataImport, typeDef}] = displayName;
        return typeDef;
    }

    // Adds the type definition `typeName` to the metadata of the module of the tests, whose display name is the same
    // as the metadata name. Returns the token of the type definition.
    [[nodiscard]] mdTypeDef AddType(const std::string &typeName)
    {
        return AddType(typeName, typeName);
    }

    // Adds the method `methodName` to the type definition `typeDef` of the module of the tests and returns the token
    // of the method.
    mdMethodDef AddMethod(mdTypeDef typeDef, const std::string &methodName)
    {
        return m_metaDataImport.AddMethodDef(typeDef, ToUtf16(methodName));
    }

    // Adds the generic parameter `paramName` to the type definition or the method with token `owner` of the module
    // of the tests and returns the token of the generic parameter.
    mdGenericParam AddGenericParam(mdToken owner, const std::string &paramName)
    {
        return m_metaDataImport.AddGenericParam(owner, ToUtf16(paramName));
    }

    // Reports the first user code IL offset of the method `methodDef` of the module of the tests, the way the debug
    // info layer reports the first sequence point of the method of a loaded PDB.
    void SetUserCode(mdMethodDef methodDef, uint32_t ilOffset, HRESULT result = S_OK)
    {
        GetStub().userCode[{&m_module, methodDef}] = FunctionBreakpointsStub::MethodUserCode{result, ilOffset};
    }

    // Adds the type definition `typeName` with the method `methodName` to the module of the tests and reports the
    // first user code IL offset of the method. Returns the token of the method.
    mdMethodDef AddMethodWithUserCode(const std::string &typeName, const std::string &methodName,
                                      uint32_t ilOffset = firstUserCodeIlOffset)
    {
        const mdTypeDef typeDef = AddType(typeName);
        const mdMethodDef methodDef = AddMethod(typeDef, methodName);
        SetUserCode(methodDef, ilOffset);
        return methodDef;
    }

    // Loads the symbols of the module of the tests, the way the debug info layer does it for a module whose PDB is
    // loaded.
    void LoadModuleSymbols()
    {
        GetStub().modulesWithSymbols.push_back(&m_module);
    }

    // -------------------------------------------------------------------------
    // Requests of the layer under test
    // -------------------------------------------------------------------------

    // Sets the function breakpoints of the tests and returns the result of the layer. The breakpoints that the layer
    // reports for the request are appended to `breakpoints`.
    [[nodiscard]] HRESULT SetFunctionBreakpoints(bool haveProcess,
                                                 const std::vector<FunctionBreakpoint> &functionBreakpoints,
                                                 std::vector<Breakpoint> &breakpoints)
    {
        return FunctionBreakpoints::SetFunctionBreakpoints(haveProcess, functionBreakpoints, breakpoints, m_idSource);
    }

    // Sets the single function breakpoint of `functionBreakpoint` and returns the breakpoint that the layer reports
    // for the request.
    Breakpoint SetFunctionBreakpoint(bool haveProcess, const FunctionBreakpoint &functionBreakpoint)
    {
        std::vector<Breakpoint> breakpoints;
        EXPECT_EQ(SetFunctionBreakpoints(haveProcess, {functionBreakpoint}, breakpoints), S_OK);
        EXPECT_EQ(breakpoints.size(), 1U) << breakpoints.size() << " breakpoint(s) reported";
        return breakpoints.empty() ? Breakpoint{} : breakpoints.front();
    }

    // Reports a hit of the code point of the method `methodDef` of the module `pModule` at `ilOffset` and returns
    // the result of the layer. The IDs of the hit breakpoints are appended to `hitBreakpointIds`.
    [[nodiscard]] HRESULT CheckBreakpointHit(FakeModule *pModule, mdMethodDef methodDef, uint32_t ilOffset,
                                             std::vector<uint32_t> &hitBreakpointIds)
    {
        m_hitFunction.pModule = pModule;
        m_hitFunction.methodDef = methodDef;
        m_hitBreakpoint.pFunction = &m_hitFunction;
        m_hitBreakpoint.ilOffset = ilOffset;
        return FunctionBreakpoints::CheckBreakpointHit(&m_thread, &m_hitBreakpoint, hitBreakpointIds);
    }

    // Reports the arguments whose display type names are `displayTypeNames`, in order, as the arguments of the
    // active frame of the thread of the tests. An empty display type name marks an argument whose type cannot be
    // resolved.
    void SetFrameArguments(const std::vector<std::string> &displayTypeNames)
    {
        m_arguments.values.clear();
        m_arguments.nextIndex = 0;
        for (const std::string &displayTypeName : displayTypeNames)
        {
            m_argumentValues.emplace_back();
            FakeValue &value = m_argumentValues.back();
            value.AddRef();
            if (!displayTypeName.empty())
            {
                GetStub().displayTypeNames[&value] = displayTypeName;
            }
            m_arguments.values.push_back(&value);
        }

        m_frame.pArgumentEnum = &m_arguments;
        m_thread.pActiveFrame = &m_frame;
    }

    // Reports `nativeAddress` as the native address of the code point of the hit method at `ilOffset`.
    void SetHitNativeAddress(uint32_t ilOffset, CORDB_ADDRESS nativeAddress)
    {
        GetStub().nativeAddresses[{&m_hitFunction, ilOffset}] =
            FunctionBreakpointsStub::NativeAddress{S_OK, nativeAddress};
    }

    // -------------------------------------------------------------------------
    // Protocol stream of the test
    // -------------------------------------------------------------------------

    // Returns the text that the debugger wrote to the protocol stream since the previous call. The capture is
    // restarted for the next messages.
    [[nodiscard]] std::string TakeStreamText()
    {
        const std::string text = m_capture.Stop();
        m_capture.Start();
        return text;
    }

    // Returns the messages that the debugger wrote to the protocol stream since the previous call.
    [[nodiscard]] std::vector<ProtocolMessage> TakeMessages()
    {
        return ParseMessages(TakeStreamText());
    }

    // Checks that the debugger wrote no message to the protocol stream since the previous call.
    void ExpectNoMessages()
    {
        const std::vector<ProtocolMessage> messages = TakeMessages();
        EXPECT_TRUE(messages.empty()) << messages.size() << " message(s) written";
    }

    // Checks that the debugger wrote exactly the given events to the protocol stream since the previous call and
    // returns the bodies of the events, in the order the events were written.
    [[nodiscard]] std::vector<json> TakeEventBodies(std::initializer_list<std::string_view> eventNames)
    {
        const std::vector<ProtocolMessage> messages = TakeMessages();
        EXPECT_EQ(messages.size(), eventNames.size()) << messages.size() << " event(s) written";
        std::vector<json> bodies;
        if (messages.size() != eventNames.size())
        {
            return bodies;
        }

        size_t eventIndex = 0;
        for (const std::string_view eventName : eventNames)
        {
            const json &message = messages.at(eventIndex).message;
            EXPECT_EQ(message.value("type", std::string()), "event");
            EXPECT_EQ(message.value("event", std::string()), eventName);
            bodies.push_back(message.value("body", json::object()));
            ++eventIndex;
        }

        return bodies;
    }

    // Checks that the debugger wrote exactly one event with the name `eventName` to the protocol stream since the
    // previous call and returns the body of the event.
    [[nodiscard]] json TakeEventBody(std::string_view eventName)
    {
        const std::vector<json> bodies = TakeEventBodies({eventName});
        return bodies.empty() ? json::object() : bodies.front();
    }

    // -------------------------------------------------------------------------
    // Fake debuggee and doubles
    // -------------------------------------------------------------------------

    // The metadata and the module of the tests, and the metadata and the module of another module of the debuggee,
    // which the tests that resolve a breakpoint in several modules load as well.
    FakeMetaDataImport2 m_metaDataImport;
    FakeModule m_module;
    FakeMetaDataImport2 m_otherMetaDataImport;
    FakeModule m_otherModule;

    // The function and the breakpoint of the hit code point of the tests, and the thread that reports the hit.
    FakeFunction m_hitFunction;
    FakeFunctionBreakpoint m_hitBreakpoint;
    FakeThread m_thread;

    // The active frame of the thread of the tests, the arguments of the frame and the values of the arguments.
    FakeFrame m_frame;
    FakeValueEnum m_arguments;
    std::deque<FakeValue> m_argumentValues;

    // The source of the breakpoint IDs of the tests.
    BreakpointIdSource m_idSource;

    // The capture of the protocol stream, so the tests check the events that the debugger emitted.
    StdoutCapture m_capture;
};

// -----------------------------------------------------------------------------
// Function breakpoint registry
// -----------------------------------------------------------------------------

// A function breakpoint of the protocol is reported with an ID and the state of the resolution. Without a process,
// the breakpoint cannot be resolved in a loaded module, so it is reported as not verified and the layer asks neither
// the debug info layer nor the breakpoint helpers for anything.
TEST_F(FunctionBreakpointsTest, ReportsUnverifiedBreakpointWithoutProcess)
{
    const Breakpoint breakpoint = SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));

    EXPECT_EQ(breakpoint.id, 1U);
    EXPECT_FALSE(breakpoint.verified);
    EXPECT_TRUE(breakpoint.message.empty());
    EXPECT_TRUE(GetStub().skipRequests.empty());
    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// Without function breakpoints, a module load neither reads the metadata of the module nor reports an event to the
// client.
TEST_F(FunctionBreakpointsTest, DoesNotResolveWithoutBreakpoints)
{
    AddMethodWithUserCode(pTypeName, pMethodName);

    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 0U);
    EXPECT_TRUE(GetStub().skipRequests.empty());
    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// A function breakpoint resolves the method that its name points at in the module of a loaded PDB, and it is
// reported as verified. The resolved breakpoint is activated at the first user code IL offset of the method, and the
// response of the request reports the state, so the layer emits no breakpoint event.
TEST_F(FunctionBreakpointsTest, ReportsVerifiedBreakpointWithProcess)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    GetStub().resolvedNativeAddress = testNativeAddress;

    const Breakpoint breakpoint = SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));

    EXPECT_EQ(breakpoint.id, 1U);
    EXPECT_TRUE(breakpoint.verified);
    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    const FunctionBreakpointsStub::ActivationRequest &request = GetStub().activateRequests.at(0);
    EXPECT_EQ(request.modAddress, testModuleAddress);
    EXPECT_EQ(request.methodToken, static_cast<uint32_t>(methodDef));
    EXPECT_EQ(request.ilOffset, firstUserCodeIlOffset);
    EXPECT_EQ(request.pModule, &m_module);
    ExpectNoMessages();
}

// The protocol sends the whole set of function breakpoints at once, so a breakpoint that the request repeats
// unchanged keeps the ID that the client already knows and the locations that the layer resolved for it.
TEST_F(FunctionBreakpointsTest, KeepsIdAndLocationOfUnchangedBreakpoint)
{
    AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();

    const Breakpoint first = SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    ExpectNoMessages();
    const Breakpoint second = SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));

    EXPECT_EQ(second.id, first.id);
    EXPECT_TRUE(second.verified);
    EXPECT_EQ(GetStub().activateRequests.size(), 1U);
    ExpectNoMessages();
}

// A function breakpoint whose condition changed is reported to the client with a breakpoint event, so the client
// shows the new condition. The response of the request carries the breakpoint without the message of the event.
TEST_F(FunctionBreakpointsTest, ReportsChangedCondition)
{
    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, "", "a == 1"));
    ExpectNoMessages();

    const Breakpoint breakpoint = SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, "", "a == 2"));

    EXPECT_EQ(breakpoint.id, 1U);
    EXPECT_TRUE(breakpoint.message.empty());
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_EQ(breakpointBody.value("message", std::string()), "Breakpoint condition changed.");
}

// A function breakpoint whose hit condition changed is reported to the client with a breakpoint event, so the client
// shows the new hit condition.
TEST_F(FunctionBreakpointsTest, ReportsChangedHitCondition)
{
    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, "", "", HitCondition{HitConditionOp::Equal, 2}));
    ExpectNoMessages();

    const Breakpoint breakpoint =
        SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, "", "", HitCondition{HitConditionOp::Equal, 3}));

    EXPECT_EQ(breakpoint.id, 1U);
    EXPECT_TRUE(breakpoint.message.empty());
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_EQ(breakpointBody.value("message", std::string()), "Breakpoint hitCondition changed.");
}

// A function breakpoint whose condition and hit condition changed reports both of the changed properties in the
// message of the breakpoint event, the same way as a source breakpoint does.
TEST_F(FunctionBreakpointsTest, ReportsChangedConditionAndHitCondition)
{
    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, "", "a == 1", HitCondition{HitConditionOp::Equal, 2}));
    ExpectNoMessages();

    const Breakpoint breakpoint = SetFunctionBreakpoint(
        false, FunctionBreakpoint(pMethodName, "", "a == 2", HitCondition{HitConditionOp::Equal, 3}));

    EXPECT_EQ(breakpoint.id, 1U);
    EXPECT_TRUE(breakpoint.message.empty());
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_EQ(breakpointBody.value("message", std::string()), "Breakpoint condition, hitCondition changed.");
}

// A function breakpoint that the request no longer lists is removed from the layer, and the client is told about it
// with a breakpoint event of the removed reason. The response of the request reports no breakpoints, since the
// request contains none.
TEST_F(FunctionBreakpointsTest, ReportsRemovedBreakpoint)
{
    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));
    ExpectNoMessages();

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetFunctionBreakpoints(false, {}, breakpoints), S_OK);

    EXPECT_TRUE(breakpoints.empty());
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "removed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_FALSE(breakpointBody.value("verified", true));
}

// The whole set of function breakpoints that the request no longer lists is removed, and the client is told about
// every removed breakpoint.
TEST_F(FunctionBreakpointsTest, ReportsEveryRemovedBreakpoint)
{
    AddMethodWithUserCode(pTypeName, pMethodName);
    AddMethodWithUserCode(pTypeName, pOtherMethodName, otherIlOffset);
    LoadModuleSymbols();

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetFunctionBreakpoints(
                  true, {FunctionBreakpoint(pMethodName, ""), FunctionBreakpoint(pOtherMethodName, "")}, breakpoints),
              S_OK);
    ASSERT_EQ(breakpoints.size(), 2U);
    ExpectNoMessages();

    ASSERT_EQ(SetFunctionBreakpoints(false, {}, breakpoints), S_OK);

    const std::vector<json> bodies = TakeEventBodies({"breakpoint", "breakpoint"});
    ASSERT_EQ(bodies.size(), 2U);
    EXPECT_EQ(GetStub().deactivateRequests.size(), 2U);
    // The layer keeps the breakpoints in a hash map, so the order of the removed breakpoints is not defined.
    std::vector<uint32_t> removedIds{bodies.at(0).at("breakpoint").value("id", 0U),
                                     bodies.at(1).at("breakpoint").value("id", 0U)};
    std::sort(removedIds.begin(), removedIds.end());
    EXPECT_EQ(removedIds, (std::vector<uint32_t>{1U, 2U}));
}

// A function breakpoint that is added again after it was removed is a new breakpoint for the client, so it reports
// a new ID and is resolved again.
TEST_F(FunctionBreakpointsTest, DoesNotReuseIdOfRemovedBreakpoint)
{
    AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetFunctionBreakpoints(true, {FunctionBreakpoint(pMethodName, "")}, breakpoints), S_OK);
    ASSERT_EQ(breakpoints.size(), 1U);
    ASSERT_EQ(SetFunctionBreakpoints(false, {}, breakpoints), S_OK);
    static_cast<void>(TakeEventBody("breakpoint")); // The removed breakpoint is reported to the client.
    EXPECT_EQ(GetStub().deactivateRequests.size(), 1U);

    const Breakpoint addedAgain = SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));

    EXPECT_EQ(addedAgain.id, 2U);
    EXPECT_TRUE(addedAgain.verified);
    EXPECT_EQ(GetStub().activateRequests.size(), 2U);
    ExpectNoMessages();
}

// The parameter list is a part of the identity of a function breakpoint, so the breakpoints of the same method with
// different parameter lists are kept apart and report their own IDs, in the order of the request.
TEST_F(FunctionBreakpointsTest, KeepsBreakpointsWithDifferentParameterLists)
{
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetFunctionBreakpoints(
                  false, {FunctionBreakpoint(pMethodName, ""), FunctionBreakpoint(pMethodName, "(int)")}, breakpoints),
              S_OK);

    ASSERT_EQ(breakpoints.size(), 2U);
    EXPECT_EQ(breakpoints.at(0).id, 1U);
    EXPECT_EQ(breakpoints.at(1).id, 2U);
}

// Changing the parameter list of a function breakpoint changes its identity, so the request removes the breakpoint
// of the old parameter list and adds a breakpoint of the new one, which the client sees as a new breakpoint with a
// new ID.
TEST_F(FunctionBreakpointsTest, ReportsRemovedAndAddedBreakpointWhenParameterListChanges)
{
    AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();

    const Breakpoint original = SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "(int)"));
    ExpectNoMessages();

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetFunctionBreakpoints(true, {FunctionBreakpoint(pMethodName, "(string)")}, breakpoints), S_OK);

    ASSERT_EQ(breakpoints.size(), 1U);
    EXPECT_NE(breakpoints.at(0).id, original.id);
    EXPECT_TRUE(breakpoints.at(0).verified);
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "removed");
    EXPECT_EQ(body.at("breakpoint").value("id", 0U), original.id);
    EXPECT_EQ(GetStub().deactivateRequests.size(), 1U);
}

// A function breakpoint that the request adds is resolved in the loaded modules, while the breakpoints that the
// request repeats unchanged keep their resolved locations.
TEST_F(FunctionBreakpointsTest, ResolvesOnlyAddedBreakpoint)
{
    AddMethodWithUserCode(pTypeName, pMethodName);
    AddMethodWithUserCode(pTypeName, pOtherMethodName, otherIlOffset);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    ExpectNoMessages();

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetFunctionBreakpoints(
                  true, {FunctionBreakpoint(pMethodName, ""), FunctionBreakpoint(pOtherMethodName, "")}, breakpoints),
              S_OK);

    ASSERT_EQ(breakpoints.size(), 2U);
    EXPECT_TRUE(breakpoints.at(0).verified);
    EXPECT_TRUE(breakpoints.at(1).verified);
    ASSERT_EQ(GetStub().activateRequests.size(), 2U);
    EXPECT_EQ(GetStub().activateRequests.at(1).ilOffset, otherIlOffset);
    ExpectNoMessages();
}

// A function breakpoint that names no method of the loaded modules stays unverified, and the layer emits no
// breakpoint event, since nothing changed for the client.
TEST_F(FunctionBreakpointsTest, ReportsUnverifiedBreakpointWhenNoMethodMatches)
{
    AddMethodWithUserCode(pTypeName, pOtherMethodName);
    LoadModuleSymbols();

    const Breakpoint breakpoint = SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));

    EXPECT_EQ(breakpoint.id, 1U);
    EXPECT_FALSE(breakpoint.verified);
    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// The resolution walks every loaded PDB, so a function breakpoint resolves the method of the module whose symbols
// are loaded, and a module whose metadata cannot be read does not prevent the resolution in the other modules.
TEST_F(FunctionBreakpointsTest, ResolvesMethodInLoadedModuleOfSeveral)
{
    m_otherModule.pMetaDataImport = nullptr;
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    GetStub().modulesWithSymbols = {&m_otherModule, &m_module};

    const Breakpoint breakpoint = SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));

    EXPECT_TRUE(breakpoint.verified);
    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    const FunctionBreakpointsStub::ActivationRequest &request = GetStub().activateRequests.at(0);
    EXPECT_EQ(request.modAddress, testModuleAddress);
    EXPECT_EQ(request.methodToken, static_cast<uint32_t>(methodDef));
    EXPECT_EQ(request.pModule, &m_module);
}

// -----------------------------------------------------------------------------
// Method resolution
// -----------------------------------------------------------------------------

// A function breakpoint that names the method by its own name resolves every method with that name, whatever the
// types that declare the methods are, and the layer reports the resolved breakpoint to the client with a breakpoint
// event.
TEST_F(FunctionBreakpointsTest, ResolvesMethodOfEveryTypeWithTheName)
{
    const mdMethodDef firstMethodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    const mdMethodDef secondMethodDef = AddMethodWithUserCode(pOtherTypeName, pMethodName, otherIlOffset);
    const Breakpoint breakpoint = SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));

    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    ASSERT_EQ(GetStub().activateRequests.size(), 2U);
    EXPECT_EQ(GetStub().activateRequests.at(0).methodToken, static_cast<uint32_t>(firstMethodDef));
    EXPECT_EQ(GetStub().activateRequests.at(0).ilOffset, firstUserCodeIlOffset);
    EXPECT_EQ(GetStub().activateRequests.at(1).methodToken, static_cast<uint32_t>(secondMethodDef));
    EXPECT_EQ(GetStub().activateRequests.at(1).ilOffset, otherIlOffset);
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), breakpoint.id);
    EXPECT_TRUE(breakpointBody.value("verified", false));
}

// A function breakpoint that names the method by the type and the method name resolves the method of that type
// only, so the method of another type with the same name is left alone.
TEST_F(FunctionBreakpointsTest, ResolvesMethodByQualifiedName)
{
    const mdTypeDef typeDef = AddType(pTypeName);
    const mdMethodDef methodDef = AddMethod(typeDef, pMethodName);
    SetUserCode(methodDef, firstUserCodeIlOffset);
    const mdTypeDef otherTypeDef = AddType(pOtherTypeName);
    const mdMethodDef otherMethodDef = AddMethod(otherTypeDef, pMethodName);
    SetUserCode(otherMethodDef, otherIlOffset);

    SetFunctionBreakpoint(false, FunctionBreakpoint("ClassA.MethodA", ""));
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    EXPECT_EQ(GetStub().activateRequests.at(0).methodToken, static_cast<uint32_t>(methodDef));
}

// A function breakpoint that names the method by the type and the method name does not resolve a method of a type
// that matches one of the components only, since every component of the name must match.
TEST_F(FunctionBreakpointsTest, DoesNotResolveMethodOfAnotherQualifiedName)
{
    AddMethodWithUserCode(pTypeName, pMethodName);

    SetFunctionBreakpoint(false, FunctionBreakpoint("ClassB.MethodA", ""));
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// A function breakpoint that names the method by more components than the display name of the type has does not
// resolve the method, since the display name has no such components.
TEST_F(FunctionBreakpointsTest, DoesNotResolveMethodOfShorterDisplayName)
{
    AddMethodWithUserCode("ClassA", pMethodName);

    SetFunctionBreakpoint(false, FunctionBreakpoint("Program.ClassA.MethodA", ""));
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// A function breakpoint resolves a method whose name equals the name of the breakpoint only, not a method whose name
// merely starts with it.
TEST_F(FunctionBreakpointsTest, DoesNotResolveMethodWithLongerName)
{
    AddMethodWithUserCode(pTypeName, "MethodAImpl");
    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));

    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// A function breakpoint whose name starts with the name of a method does not resolve that method, since the names
// are different.
TEST_F(FunctionBreakpointsTest, DoesNotResolveMethodWithShorterName)
{
    AddMethodWithUserCode(pTypeName, pMethodName);
    SetFunctionBreakpoint(false, FunctionBreakpoint("MethodAImpl", ""));

    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// A function breakpoint without a name matches no method, and the resolution of the empty name reads nothing from
// the metadata of the modules.
TEST_F(FunctionBreakpointsTest, DoesNotResolveEmptyFunctionName)
{
    AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();

    const Breakpoint breakpoint = SetFunctionBreakpoint(true, FunctionBreakpoint("", ""));

    EXPECT_FALSE(breakpoint.verified);
    EXPECT_TRUE(GetStub().skipRequests.empty());
    EXPECT_TRUE(GetStub().displayNameRequests.empty());
    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// The metadata name of a generic method carries no parameter list, so a function breakpoint that names the generic
// parameters resolves the method.
TEST_F(FunctionBreakpointsTest, ResolvesGenericMethodByName)
{
    const mdTypeDef typeDef = AddType(pTypeName);
    const mdMethodDef methodDef = AddMethod(typeDef, pMethodName);
    AddGenericParam(methodDef, "T");
    SetUserCode(methodDef, firstUserCodeIlOffset);
    LoadModuleSymbols();

    const Breakpoint breakpoint = SetFunctionBreakpoint(true, FunctionBreakpoint("MethodA<T>", ""));

    EXPECT_TRUE(breakpoint.verified);
    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    EXPECT_EQ(GetStub().activateRequests.at(0).methodToken, static_cast<uint32_t>(methodDef));
}

// A generic method of several generic parameters is named with every parameter of the method, in the order of the
// declaration.
TEST_F(FunctionBreakpointsTest, ResolvesGenericMethodWithSeveralParameters)
{
    const mdTypeDef typeDef = AddType(pTypeName);
    const mdMethodDef methodDef = AddMethod(typeDef, pMethodName);
    AddGenericParam(methodDef, "TKey");
    AddGenericParam(methodDef, "TValue");
    SetUserCode(methodDef, firstUserCodeIlOffset);
    LoadModuleSymbols();

    const Breakpoint breakpoint = SetFunctionBreakpoint(true, FunctionBreakpoint("MethodA<TKey,TValue>", ""));

    EXPECT_TRUE(breakpoint.verified);
    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    EXPECT_EQ(GetStub().activateRequests.at(0).methodToken, static_cast<uint32_t>(methodDef));
}

// A function breakpoint whose generic parameters do not name the generic parameters of the method resolves no
// method, since the names differ.
TEST_F(FunctionBreakpointsTest, DoesNotResolveGenericMethodWithAnotherParameterName)
{
    const mdTypeDef typeDef = AddType(pTypeName);
    const mdMethodDef methodDef = AddMethod(typeDef, pMethodName);
    AddGenericParam(methodDef, "T");
    SetUserCode(methodDef, firstUserCodeIlOffset);
    LoadModuleSymbols();

    const Breakpoint breakpoint = SetFunctionBreakpoint(true, FunctionBreakpoint("MethodA<U>", ""));

    EXPECT_FALSE(breakpoint.verified);
    EXPECT_TRUE(GetStub().activateRequests.empty());
}

// The full name of a generic method carries the generic parameters, so a function breakpoint that names the method
// without them resolves no method.
TEST_F(FunctionBreakpointsTest, DoesNotResolveGenericMethodWithoutParameterList)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    AddGenericParam(methodDef, "T");
    LoadModuleSymbols();

    const Breakpoint breakpoint = SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));

    EXPECT_FALSE(breakpoint.verified);
    EXPECT_TRUE(GetStub().activateRequests.empty());
}

// The display name of a nested type carries the name of the declaring type, so a function breakpoint resolves the
// method of a nested type by the qualified name.
TEST_F(FunctionBreakpointsTest, ResolvesMethodOfNestedType)
{
    const mdTypeDef outerTypeDef = AddType(pTypeName);
    const mdTypeDef innerTypeDef = m_metaDataImport.AddNestedTypeDef(ToUtf16(pNestedTypeName), outerTypeDef);
    GetStub().displayNames[{&m_metaDataImport, innerTypeDef}] = pNestedTypeDisplayName;
    const mdMethodDef methodDef = AddMethod(innerTypeDef, pMethodName);
    SetUserCode(methodDef, firstUserCodeIlOffset);

    SetFunctionBreakpoint(false, FunctionBreakpoint("InnerClass.MethodA", ""));
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    EXPECT_EQ(GetStub().activateRequests.at(0).methodToken, static_cast<uint32_t>(methodDef));
}

// The display name of a type is composed once per type, so a type with several methods that the breakpoint names
// costs one metadata name lookup.
TEST_F(FunctionBreakpointsTest, ReadsDisplayNameOncePerType)
{
    const mdTypeDef typeDef = AddType(pTypeName);
    const mdMethodDef firstMethodDef = AddMethod(typeDef, pMethodName);
    SetUserCode(firstMethodDef, firstUserCodeIlOffset);
    const mdMethodDef secondMethodDef = AddMethod(typeDef, pMethodName);
    SetUserCode(secondMethodDef, otherIlOffset);

    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_EQ(GetStub().displayNameRequests.size(), 1U);
    EXPECT_EQ(GetStub().activateRequests.size(), 2U);
}

// The display name of a type is composed only for the types that declare a method with the name of the breakpoint,
// so a module without the method costs no metadata name lookups.
TEST_F(FunctionBreakpointsTest, DoesNotReadDisplayNameOfTypeWithoutMethod)
{
    AddMethodWithUserCode(pTypeName, pOtherMethodName);
    LoadModuleSymbols();

    const Breakpoint breakpoint = SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));

    EXPECT_FALSE(breakpoint.verified);
    EXPECT_TRUE(GetStub().displayNameRequests.empty());
}

// The display name of a type is a part of the full name of a method, so a type whose display name the metadata
// cannot provide resolves no method.
TEST_F(FunctionBreakpointsTest, DoesNotResolveTypeWithoutDisplayName)
{
    // The type is added to the metadata without a display name, which the metadata helpers double cannot resolve.
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(ToUtf16(pTypeName));
    const mdMethodDef methodDef = AddMethod(typeDef, pMethodName);
    SetUserCode(methodDef, firstUserCodeIlOffset);
    LoadModuleSymbols();

    const Breakpoint breakpoint = SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));

    EXPECT_FALSE(breakpoint.verified);
    EXPECT_TRUE(GetStub().activateRequests.empty());
    EXPECT_EQ(GetStub().displayNameRequests.size(), 1U);
}

// The same name can resolve into several methods, so a method that Just My Code does not stop at does not prevent
// the breakpoints from being set for the other matches.
TEST_F(FunctionBreakpointsTest, SkipsNonUserCodeMethod)
{
    const mdTypeDef typeDef = AddType(pTypeName);
    const mdMethodDef skippedMethodDef = AddMethod(typeDef, pMethodName);
    SetUserCode(skippedMethodDef, firstUserCodeIlOffset);
    const mdMethodDef methodDef = AddMethod(typeDef, pMethodName);
    SetUserCode(methodDef, otherIlOffset);
    GetStub().skipResults[{&m_module, skippedMethodDef}] = S_SKIP;

    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    ASSERT_EQ(GetStub().skipRequests.size(), 2U);
    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    EXPECT_EQ(GetStub().activateRequests.at(0).methodToken, static_cast<uint32_t>(methodDef));
    EXPECT_EQ(GetStub().activateRequests.at(0).ilOffset, otherIlOffset);
}

// A method without user code cannot be stopped at, so the layer skips it and resolves the remaining matches.
TEST_F(FunctionBreakpointsTest, SkipsMethodWithoutUserCode)
{
    const mdTypeDef typeDef = AddType(pTypeName);
    // The first method has no user code, so the layer skips it.
    AddMethod(typeDef, pMethodName);
    const mdMethodDef methodDef = AddMethod(typeDef, pMethodName);
    SetUserCode(methodDef, otherIlOffset);

    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_EQ(GetStub().userCodeRequests.size(), 2U);
    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    EXPECT_EQ(GetStub().activateRequests.at(0).methodToken, static_cast<uint32_t>(methodDef));
}

// A failed request of the breakpoint helpers stops the resolution of the breakpoint in the module, while the other
// breakpoints of the module are still resolved.
TEST_F(FunctionBreakpointsTest, KeepsResolutionOfOtherBreakpointsWhenSkipFails)
{
    const mdTypeDef typeDef = AddType(pTypeName);
    const mdMethodDef methodDef = AddMethod(typeDef, pMethodName);
    SetUserCode(methodDef, firstUserCodeIlOffset);
    const mdMethodDef otherMethodDef = AddMethod(typeDef, pOtherMethodName);
    SetUserCode(otherMethodDef, otherIlOffset);
    GetStub().skipResults[{&m_module, methodDef}] = E_FAIL;

    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetFunctionBreakpoints(
                  false, {FunctionBreakpoint(pMethodName, ""), FunctionBreakpoint(pOtherMethodName, "")}, breakpoints),
              S_OK);
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    EXPECT_EQ(GetStub().activateRequests.at(0).methodToken, static_cast<uint32_t>(otherMethodDef));
    const json body = TakeEventBody("breakpoint");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), breakpoints.at(1).id);
    EXPECT_TRUE(breakpointBody.value("verified", false));
}

// The matches of the same name are resolved one by one, so the locations that were resolved before a failed request
// stay resolved, and the client is told about the breakpoint even though the resolution of the module failed.
TEST_F(FunctionBreakpointsTest, ReportsResolvedLocationsWhenSkipFails)
{
    const mdTypeDef typeDef = AddType(pTypeName);
    const mdMethodDef methodDef = AddMethod(typeDef, pMethodName);
    SetUserCode(methodDef, firstUserCodeIlOffset);
    const mdMethodDef failedMethodDef = AddMethod(typeDef, pMethodName);
    SetUserCode(failedMethodDef, otherIlOffset);
    GetStub().skipResults[{&m_module, failedMethodDef}] = E_FAIL;

    const Breakpoint breakpoint = SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    ASSERT_EQ(GetStub().skipRequests.size(), 2U);
    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    EXPECT_EQ(GetStub().activateRequests.at(0).methodToken, static_cast<uint32_t>(methodDef));
    EXPECT_EQ(GetStub().activateRequests.at(0).ilOffset, firstUserCodeIlOffset);
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), breakpoint.id);
    EXPECT_TRUE(breakpointBody.value("verified", false));
}

// A module whose metadata cannot be enumerated resolves no method, and the module load callback reports no event.
TEST_F(FunctionBreakpointsTest, DoesNotResolveModuleWithoutMetadata)
{
    AddMethodWithUserCode(pTypeName, pMethodName);
    m_module.pMetaDataImport = nullptr;
    const Breakpoint breakpoint = SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));

    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_FALSE(breakpoint.verified);
    EXPECT_TRUE(GetStub().skipRequests.empty());
    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// The layer reads the generic parameters of the methods through IMetaDataImport2, so a module whose metadata import
// implements IMetaDataImport only resolves no method.
TEST_F(FunctionBreakpointsTest, DoesNotResolveModuleWithoutGenericParamInterface)
{
    FakeMetaDataImport metaDataImport;
    const mdTypeDef typeDef = metaDataImport.AddTypeDef(ToUtf16(pTypeName));
    metaDataImport.AddMethodDef(typeDef, ToUtf16(pMethodName));
    m_module.pMetaDataImport = &metaDataImport;

    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_TRUE(GetStub().skipRequests.empty());
    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// The resolved breakpoint of a code point is activated through the breakpoint helpers, so a failed activation is not
// reported as a resolved breakpoint.
TEST_F(FunctionBreakpointsTest, ReportsNoResolvedBreakpointWhenActivationFails)
{
    AddMethodWithUserCode(pTypeName, pMethodName);
    GetStub().activateResult = E_FAIL;
    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));

    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    ASSERT_EQ(GetStub().activateRequests.size(), 1U);
    ExpectNoMessages();
}

// A module whose base address cannot be read does not identify the module of the resolved breakpoint, so the layer
// reports no resolved breakpoint.
TEST_F(FunctionBreakpointsTest, ReportsNoResolvedBreakpointWithoutModuleAddress)
{
    AddMethodWithUserCode(pTypeName, pMethodName);
    m_module.getBaseAddressResult = E_FAIL;
    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));

    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_EQ(GetStub().userCodeRequests.size(), 1U);
    EXPECT_TRUE(GetStub().activateRequests.empty());
    ExpectNoMessages();
}

// A function breakpoint resolves in every module that the debugger loads, so a module that the debugger loads after
// the breakpoint was resolved in another module is resolved as well, and the client is told about the new location.
TEST_F(FunctionBreakpointsTest, ResolvesBreakpointInEveryLoadedModule)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);
    ASSERT_EQ(TakeEventBodies({"breakpoint"}).size(), 1U);

    const mdTypeDef otherTypeDef = m_otherMetaDataImport.AddTypeDef(ToUtf16(pTypeName));
    const mdMethodDef otherMethodDef = m_otherMetaDataImport.AddMethodDef(otherTypeDef, ToUtf16(pMethodName));
    GetStub().displayNames[{&m_otherMetaDataImport, otherTypeDef}] = pTypeName;
    GetStub().userCode[{&m_otherModule, otherMethodDef}] =
        FunctionBreakpointsStub::MethodUserCode{S_OK, firstUserCodeIlOffset};
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_otherModule), S_OK);

    ASSERT_EQ(GetStub().activateRequests.size(), 2U);
    EXPECT_EQ(GetStub().activateRequests.at(0).methodToken, static_cast<uint32_t>(methodDef));
    const FunctionBreakpointsStub::ActivationRequest &request = GetStub().activateRequests.at(1);
    EXPECT_EQ(request.modAddress, otherModuleAddress);
    EXPECT_EQ(request.methodToken, static_cast<uint32_t>(otherMethodDef));
    EXPECT_EQ(request.pModule, &m_otherModule);
    const json body = TakeEventBody("breakpoint");
    EXPECT_TRUE(body.at("breakpoint").value("verified", false));
}

// -----------------------------------------------------------------------------
// Breakpoint hit
// -----------------------------------------------------------------------------

// Without function breakpoints, a stop of the debuggee reports no breakpoint hit and the layer does not inspect the
// breakpoint of the stop.
TEST_F(FunctionBreakpointsTest, DoesNotInspectBreakpointWithoutBreakpoints)
{
    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(FunctionBreakpoints::CheckBreakpointHit(&m_thread, &m_hitBreakpoint, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_EQ(m_hitBreakpoint.getOffsetCalls, 0U);
    EXPECT_EQ(m_thread.getActiveFrameCalls, 0U);
}

// A stop at the code point of a resolved breakpoint reports the ID of the breakpoint and evaluates the hit condition
// with the number of the hit, so the debugger reports the stop to the client.
TEST_F(FunctionBreakpointsTest, ReportsHitOfResolvedLocation)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "", "", HitCondition{HitConditionOp::EveryN, 3}));
    ExpectNoMessages();

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);

    ASSERT_EQ(hitBreakpointIds.size(), 1U);
    EXPECT_EQ(hitBreakpointIds.at(0), 1U);
    ASSERT_EQ(GetStub().hitConditionRequests.size(), 1U);
    EXPECT_EQ(GetStub().hitConditionRequests.at(0).hitCount, 1U);
    EXPECT_EQ(GetStub().hitConditionRequests.at(0).hitCondition, (HitCondition{HitConditionOp::EveryN, 3}));
    ExpectNoMessages();
}

// A stop at another IL offset of the method of a resolved breakpoint reports no breakpoint hit, and the layer does
// not evaluate the condition of the breakpoint.
TEST_F(FunctionBreakpointsTest, DoesNotReportHitOfAnotherCodePoint)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "", "a == 1"));

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, otherIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_TRUE(GetStub().conditionRequests.empty());
}

// The location of a resolved breakpoint carries the token of the method of the code point, so a stop at another
// method with the same IL offset reports no breakpoint hit.
TEST_F(FunctionBreakpointsTest, DoesNotReportHitOfAnotherMethod)
{
    AddMethodWithUserCode(pTypeName, pMethodName);
    const mdMethodDef otherMethodDef = AddMethodWithUserCode(pOtherTypeName, pOtherMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    ExpectNoMessages();

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, otherMethodDef, firstUserCodeIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_TRUE(GetStub().hitConditionRequests.empty());
}

// Several function breakpoints can resolve to the same code point, for example a breakpoint of the method name and
// a breakpoint of the qualified method name, so a stop at the code point reports the ID of every one of them.
TEST_F(FunctionBreakpointsTest, ReportsHitOfEveryBreakpointOfTheLocation)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetFunctionBreakpoints(
                  true, {FunctionBreakpoint(pMethodName, ""), FunctionBreakpoint("ClassA.MethodA", "")}, breakpoints),
              S_OK);
    ASSERT_EQ(breakpoints.size(), 2U);

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);

    // The layer keeps the breakpoints in a hash map, so the order of the reported IDs is not defined.
    std::sort(hitBreakpointIds.begin(), hitBreakpointIds.end());
    const std::vector<uint32_t> expectedIds{breakpoints.at(0).id, breakpoints.at(1).id};
    EXPECT_EQ(hitBreakpointIds, expectedIds);
    EXPECT_EQ(GetStub().hitConditionRequests.size(), 2U);
    // The native address of the hit code point is read once per hit, whatever the number of the matched breakpoints.
    EXPECT_EQ(GetStub().nativeAddressRequests.size(), 1U);
}

// A function breakpoint that resolves into several methods reports a hit at every location that it resolved, so a
// stop at the code point of the second method reports the breakpoint as well.
TEST_F(FunctionBreakpointsTest, ReportsHitOfEveryResolvedLocation)
{
    const mdMethodDef firstMethodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    const mdMethodDef secondMethodDef = AddMethodWithUserCode(pOtherTypeName, pMethodName, otherIlOffset);
    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);
    ASSERT_EQ(TakeEventBodies({"breakpoint"}).size(), 1U); // The resolved breakpoint.

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, firstMethodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);
    ASSERT_EQ(CheckBreakpointHit(&m_module, secondMethodDef, otherIlOffset, hitBreakpointIds), S_OK);

    EXPECT_EQ(hitBreakpointIds, (std::vector<uint32_t>{1U, 1U}));
    EXPECT_EQ(GetStub().hitConditionRequests.size(), 2U);
}

// A stop reports the breakpoint that the debugger stopped at, and only a function breakpoint carries the function
// and the IL offset of the code point that it stops at, so a breakpoint of another kind is rejected.
TEST_F(FunctionBreakpointsTest, RejectsBreakpointOfAnotherKind)
{
    AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    m_hitBreakpoint.supportFunctionBreakpoint = false;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(FunctionBreakpoints::CheckBreakpointHit(&m_thread, &m_hitBreakpoint, hitBreakpointIds), E_NOINTERFACE);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// A stop whose breakpoint does not report the IL offset of the hit code point fails the request, so the caller
// continues the debuggee without a breakpoint hit.
TEST_F(FunctionBreakpointsTest, ReportsFailureOfHitOffset)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    m_hitBreakpoint.getOffsetResult = E_FAIL;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), E_FAIL);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// A stop whose breakpoint does not report the function of the hit code point fails the request, since the layer
// cannot identify the method that the debugger stopped at.
TEST_F(FunctionBreakpointsTest, ReportsFailureOfHitFunction)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    m_hitBreakpoint.getFunctionResult = E_FAIL;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), E_FAIL);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// A stop whose code point the debugger cannot describe fails the request, so the caller continues the debuggee
// without a breakpoint hit.
TEST_F(FunctionBreakpointsTest, ReportsFailureOfHitCodePoint)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    m_hitFunction.getTokenResult = E_FAIL;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), E_FAIL);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// A stop whose function does not report its module fails the request, since the layer cannot identify the module
// of the hit code point.
TEST_F(FunctionBreakpointsTest, ReportsFailureOfHitFunctionModule)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    m_hitFunction.getModuleResult = E_FAIL;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), E_FAIL);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// A stop whose module does not report its base address fails the request, since the layer cannot match the hit code
// point with the resolved locations.
TEST_F(FunctionBreakpointsTest, ReportsFailureOfHitModuleAddress)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    m_module.getBaseAddressResult = E_FAIL;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), E_FAIL);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// The native address of a code point can change, for example when the runtime compiles the method again. A stop at
// a code point whose native address differs from the address of the resolved breakpoint updates the resolved
// breakpoint and reports the breakpoint to the client with the new instruction reference.
TEST_F(FunctionBreakpointsTest, ReportsChangedNativeAddress)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    GetStub().resolvedNativeAddress = testNativeAddress;
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    SetHitNativeAddress(firstUserCodeIlOffset, otherNativeAddress);

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);

    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_EQ(breakpointBody.value("instructionReference", std::string()), "0x00007ff000002000");
    EXPECT_EQ(hitBreakpointIds, std::vector<uint32_t>{1U});

    // The resolved breakpoint keeps the new address, so a stop of the same code point reports no change again.
    std::vector<uint32_t> secondHitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, secondHitBreakpointIds), S_OK);
    EXPECT_EQ(secondHitBreakpointIds.size(), 1U);
    ExpectNoMessages();
}

// A method that the runtime did not compile when the breakpoint was resolved has no native address yet, so the
// first hit of the code point reports the breakpoint with the instruction reference of the compiled code.
TEST_F(FunctionBreakpointsTest, ReportsNativeAddressAtFirstHit)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    ExpectNoMessages();
    SetHitNativeAddress(firstUserCodeIlOffset, testNativeAddress);

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);

    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_EQ(breakpointBody.value("instructionReference", std::string()), "0x00007ff000001000");
    EXPECT_EQ(hitBreakpointIds, std::vector<uint32_t>{1U});

    // The resolved breakpoint keeps the address, so a stop of the same code point reports no change again.
    std::vector<uint32_t> secondHitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, secondHitBreakpointIds), S_OK);
    EXPECT_EQ(secondHitBreakpointIds.size(), 1U);
    ExpectNoMessages();
}

// A stop at a code point whose native address equals the address of the resolved breakpoint reports the hit only,
// so the client is not told about a change that did not happen.
TEST_F(FunctionBreakpointsTest, DoesNotReportUnchangedNativeAddress)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    GetStub().resolvedNativeAddress = testNativeAddress;
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    SetHitNativeAddress(firstUserCodeIlOffset, testNativeAddress);

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);

    EXPECT_EQ(hitBreakpointIds.size(), 1U);
    ExpectNoMessages();
}

// A code point without a native address keeps the address of the resolved breakpoint, so the client is not told
// about a change that the layer cannot confirm.
TEST_F(FunctionBreakpointsTest, DoesNotReportUnknownNativeAddress)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    GetStub().resolvedNativeAddress = testNativeAddress;
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);

    EXPECT_EQ(hitBreakpointIds.size(), 1U);
    ExpectNoMessages();
}

// A condition that is not met suppresses the hit and is not counted as a hit of the breakpoint, so the next stop that
// meets the condition is the first hit of the breakpoint.
TEST_F(FunctionBreakpointsTest, DoesNotReportHitWhenConditionIsNotMet)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    const std::string condition = "a == 1";
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "", condition));
    GetStub().conditionResults[condition] = FunctionBreakpointsStub::ConditionResult{S_FALSE, ""};

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_FALSE);
    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_TRUE(GetStub().hitConditionRequests.empty());

    GetStub().conditionResults[condition].result = S_OK;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);
    ASSERT_EQ(GetStub().hitConditionRequests.size(), 1U);
    EXPECT_EQ(GetStub().hitConditionRequests.at(0).hitCount, 1U);
}

// A condition that cannot be evaluated suppresses the hit without a report to the client, the same way as a
// condition that is not met, and the stop is not counted as a hit of the breakpoint.
TEST_F(FunctionBreakpointsTest, DoesNotReportHitWhenConditionCannotBeEvaluated)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    const std::string condition = "a == 1";
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "", condition));
    GetStub().conditionResults[condition] = FunctionBreakpointsStub::ConditionResult{E_FAIL, ""};

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_TRUE(GetStub().hitConditionRequests.empty());
    ExpectNoMessages();
}

// A condition whose evaluation fails reports the error to the client with an output event and a breakpoint event,
// stops evaluating the condition, and reports the hit.
TEST_F(FunctionBreakpointsTest, ReportsConditionError)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    const std::string condition = "a == 1";
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "", condition));
    GetStub().conditionResults[condition] = FunctionBreakpointsStub::ConditionResult{S_OK, "boom"};

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);

    const std::string expectedMessage =
        "Breakpoint error: The condition for a breakpoint failed to evaluate. The condition was 'a == 1'. The error "
        "returned was 'boom'. - MethodA()\n";
    const std::vector<json> bodies = TakeEventBodies({"output", "breakpoint"});
    ASSERT_EQ(bodies.size(), 2U);
    EXPECT_EQ(bodies.at(0).value("category", std::string()), "stderr");
    EXPECT_EQ(bodies.at(0).value("output", std::string()), expectedMessage);
    EXPECT_EQ(bodies.at(1).value("reason", std::string()), "changed");
    EXPECT_EQ(bodies.at(1).at("breakpoint").value("message", std::string()), expectedMessage);
    EXPECT_EQ(hitBreakpointIds, std::vector<uint32_t>{1U});

    // The condition is cleared, so the next stop of the code point reports the hit without evaluating the condition
    // again.
    std::vector<uint32_t> secondHitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, secondHitBreakpointIds), S_OK);
    EXPECT_EQ(secondHitBreakpointIds.size(), 1U);
    EXPECT_EQ(GetStub().conditionRequests.size(), 1U);
    ExpectNoMessages();
}

// The condition error of a breakpoint that filters on the parameter list names the function with the parameter list
// that the request carried.
TEST_F(FunctionBreakpointsTest, ReportsConditionErrorWithParameterList)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFrameArguments({"int"});
    const std::string condition = "a == 1";
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "(int)", condition));
    GetStub().conditionResults[condition] = FunctionBreakpointsStub::ConditionResult{S_OK, "boom"};

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);

    const std::vector<json> bodies = TakeEventBodies({"output", "breakpoint"});
    ASSERT_EQ(bodies.size(), 2U);
    EXPECT_EQ(bodies.at(0).value("output", std::string()),
              "Breakpoint error: The condition for a breakpoint failed to evaluate. The condition was 'a == 1'. The "
              "error returned was 'boom'. - MethodA(int)\n");
}

// A hit condition that is not met suppresses the hit, but the stop is a hit of the breakpoint, so the next stop of
// the code point evaluates the hit condition with the next hit count.
TEST_F(FunctionBreakpointsTest, DoesNotReportHitWhenHitConditionIsNotMet)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "", "", HitCondition{HitConditionOp::EveryN, 2}));
    GetStub().hitConditionEnabled[1] = false;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_FALSE);
    EXPECT_TRUE(hitBreakpointIds.empty());

    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);
    EXPECT_EQ(hitBreakpointIds, std::vector<uint32_t>{1U});
    ASSERT_EQ(GetStub().hitConditionRequests.size(), 2U);
    EXPECT_EQ(GetStub().hitConditionRequests.at(1).hitCount, 2U);
    EXPECT_EQ(GetStub().hitConditionRequests.at(1).hitCondition, (HitCondition{HitConditionOp::EveryN, 2}));
}

// A breakpoint that filters on the parameter list reports a hit only at a code point whose arguments match the
// parameter list.
TEST_F(FunctionBreakpointsTest, ReportsHitOfMatchingParameterList)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFrameArguments({"int"});
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "(int)"));

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);

    EXPECT_EQ(hitBreakpointIds, std::vector<uint32_t>{1U});
    EXPECT_EQ(m_thread.getActiveFrameCalls, 1U);
}

// The arguments of the code point do not match the parameter list of the breakpoint, so the stop reports no hit and
// the layer does not evaluate the hit condition.
TEST_F(FunctionBreakpointsTest, DoesNotReportHitOfAnotherParameterList)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFrameArguments({"string"});
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "(int)"));

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_FALSE);

    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_TRUE(GetStub().hitConditionRequests.empty());
}

// The parameter list filter compares every argument of the code point in the order of the declaration, so a
// breakpoint of a method of several parameters reports a hit only when the arguments match the list.
TEST_F(FunctionBreakpointsTest, MatchesParameterListOfSeveralParameters)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFrameArguments({"int", "string"});
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetFunctionBreakpoints(
                  true,
                  {FunctionBreakpoint(pMethodName, "(int,string)"), FunctionBreakpoint(pMethodName, "(string,int)")},
                  breakpoints),
              S_OK);

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);
    EXPECT_EQ(hitBreakpointIds, std::vector<uint32_t>{breakpoints.at(0).id});
}

// A method without parameters has an empty parameter list, so a breakpoint that filters on the empty list reports a
// hit, and a breakpoint that filters on a parameter does not.
TEST_F(FunctionBreakpointsTest, MatchesEmptyParameterList)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFrameArguments({});
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetFunctionBreakpoints(
                  true, {FunctionBreakpoint(pMethodName, "()"), FunctionBreakpoint(pMethodName, "(int)")}, breakpoints),
              S_OK);

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);
    EXPECT_EQ(hitBreakpointIds, std::vector<uint32_t>{breakpoints.at(0).id});
}

// A breakpoint without the parameter list filter matches any parameter list, so a stop of the code point reports the
// breakpoint without the filter together with the breakpoint whose filter matches the arguments of the code point.
TEST_F(FunctionBreakpointsTest, ReportsHitOfBreakpointsWithAndWithoutParameterListFilter)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFrameArguments({"int"});
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(SetFunctionBreakpoints(
                  true, {FunctionBreakpoint(pMethodName, ""), FunctionBreakpoint(pMethodName, "(int)")}, breakpoints),
              S_OK);
    ASSERT_EQ(breakpoints.size(), 2U);

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);

    // The layer keeps the breakpoints in a hash map, so the order of the reported IDs is not defined.
    std::sort(hitBreakpointIds.begin(), hitBreakpointIds.end());
    const std::vector<uint32_t> expectedIds{breakpoints.at(0).id, breakpoints.at(1).id};
    EXPECT_EQ(hitBreakpointIds, expectedIds);
}

// The arguments of the code point are read only for the breakpoints that filter on the parameter list, so a stop of
// a breakpoint without the filter does not touch the active frame of the thread.
TEST_F(FunctionBreakpointsTest, DoesNotReadArgumentsWithoutParameterListFilter)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);
    EXPECT_EQ(m_thread.getActiveFrameCalls, 0U);
}

// A function breakpoint that the request removes no longer filters on the parameter list, so the stops of the
// remaining breakpoints do not read the active frame of the thread.
TEST_F(FunctionBreakpointsTest, DoesNotReadArgumentsAfterFilterWasRemoved)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    std::vector<Breakpoint> breakpoints;
    ASSERT_EQ(
        SetFunctionBreakpoints(
            true, {FunctionBreakpoint(pMethodName, "(int)"), FunctionBreakpoint("ClassA.MethodA", "")}, breakpoints),
        S_OK);
    breakpoints.clear();
    ASSERT_EQ(SetFunctionBreakpoints(true, {FunctionBreakpoint("ClassA.MethodA", "")}, breakpoints), S_OK);
    static_cast<void>(TakeEventBody("breakpoint")); // The removed breakpoint is reported to the client.

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);
    EXPECT_EQ(m_thread.getActiveFrameCalls, 0U);
}

// A breakpoint that filters on the parameter list needs the active frame of the thread, so a thread without an
// active frame fails the request.
TEST_F(FunctionBreakpointsTest, ReportsFailureWithoutActiveFrame)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "(int)"));

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), E_FAIL);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// A failed request of the active frame of the thread fails the request of the stop.
TEST_F(FunctionBreakpointsTest, ReportsFailureOfActiveFrame)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFrameArguments({"int"});
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "(int)"));
    m_thread.getActiveFrameResult = E_FAIL;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), E_FAIL);
}

// The arguments of the code point can be read from an IL frame only, so a stop in a native frame fails the request.
TEST_F(FunctionBreakpointsTest, ReportsFailureOfNativeFrame)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFrameArguments({"int"});
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "(int)"));
    m_frame.supportsILFrame = false;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), E_NOINTERFACE);
}

// A failed request of the enumerator of the arguments fails the request of the stop.
TEST_F(FunctionBreakpointsTest, ReportsFailureOfArgumentEnumeration)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFrameArguments({"int"});
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "(int)"));
    m_frame.enumerateArgumentsResult = E_FAIL;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), E_FAIL);
}

// A failed request of the number of the arguments fails the request of the stop.
TEST_F(FunctionBreakpointsTest, ReportsFailureOfArgumentCount)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFrameArguments({"int"});
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "(int)"));
    m_arguments.getCountResult = E_FAIL;

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), E_FAIL);
}

// The parameter list of the code point is composed from the display type names of the arguments, so an argument
// whose type cannot be resolved fails the request of the stop.
TEST_F(FunctionBreakpointsTest, ReportsFailureOfArgumentType)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFrameArguments({""});
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "(int)"));

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), E_FAIL);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// -----------------------------------------------------------------------------
// Module unload
// -----------------------------------------------------------------------------

// A module that the debugger unloads removes the breakpoints that were resolved in it, and a function breakpoint
// without a resolved location is reported to the client as reset.
TEST_F(FunctionBreakpointsTest, ResetsBreakpointAtModuleUnload)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    ExpectNoMessages();

    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackUnloadModule(&m_module), S_OK);

    EXPECT_EQ(GetStub().deactivateRequests.size(), 1U);
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_FALSE(breakpointBody.value("verified", true));
    EXPECT_EQ(breakpointBody.value("message", std::string()), "Breakpoint reset at module unload.");

    // The code point of the unloaded module reports no hit.
    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_FALSE);
    EXPECT_TRUE(hitBreakpointIds.empty());
}

// A function breakpoint resolves every method that its name points at, so a module unload removes all the locations
// of the module and reports the breakpoint as reset once.
TEST_F(FunctionBreakpointsTest, ResetsEveryLocationOfModuleAtUnload)
{
    AddMethodWithUserCode(pTypeName, pMethodName);
    AddMethodWithUserCode(pOtherTypeName, pMethodName, otherIlOffset);
    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);
    ASSERT_EQ(TakeEventBodies({"breakpoint"}).size(), 1U); // The resolved breakpoint.
    ASSERT_EQ(GetStub().activateRequests.size(), 2U);

    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackUnloadModule(&m_module), S_OK);

    EXPECT_EQ(GetStub().deactivateRequests.size(), 2U);
    const json body = TakeEventBody("breakpoint");
    EXPECT_EQ(body.value("reason", std::string()), "changed");
    const json &breakpointBody = body.at("breakpoint");
    EXPECT_EQ(breakpointBody.value("id", 0U), 1U);
    EXPECT_FALSE(breakpointBody.value("verified", true));
    EXPECT_EQ(breakpointBody.value("message", std::string()), "Breakpoint reset at module unload.");
}

// A function breakpoint can be resolved in several modules, so a module that the debugger unloads removes its own
// location only, and the breakpoint of another module keeps reporting hits without an event to the client.
TEST_F(FunctionBreakpointsTest, KeepsBreakpointResolvedInAnotherModule)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    const mdTypeDef otherTypeDef = m_otherMetaDataImport.AddTypeDef(ToUtf16(pTypeName));
    const mdMethodDef otherMethodDef = m_otherMetaDataImport.AddMethodDef(otherTypeDef, ToUtf16(pMethodName));
    GetStub().displayNames[{&m_otherMetaDataImport, otherTypeDef}] = pTypeName;
    GetStub().userCode[{&m_otherModule, otherMethodDef}] = FunctionBreakpointsStub::MethodUserCode{S_OK, otherIlOffset};
    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_otherModule), S_OK);
    ASSERT_EQ(TakeEventBodies({"breakpoint", "breakpoint"}).size(), 2U);

    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackUnloadModule(&m_module), S_OK);

    EXPECT_EQ(GetStub().deactivateRequests.size(), 1U);
    ExpectNoMessages();

    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_FALSE);
    ASSERT_EQ(CheckBreakpointHit(&m_otherModule, otherMethodDef, otherIlOffset, hitBreakpointIds), S_OK);
    EXPECT_EQ(hitBreakpointIds, std::vector<uint32_t>{1U});
}

// The hit count of a function breakpoint counts the hits of the resolved locations, so the count starts from the
// first hit again when the module is loaded again after an unload.
TEST_F(FunctionBreakpointsTest, ResetsHitCountAtModuleUnload)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);

    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackUnloadModule(&m_module), S_OK);
    ASSERT_EQ(TakeEventBodies({"breakpoint"}).size(), 1U); // The reset breakpoint.
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);
    ASSERT_EQ(TakeEventBodies({"breakpoint"}).size(), 1U); // The breakpoint of the loaded module.

    hitBreakpointIds.clear();
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);
    ASSERT_EQ(GetStub().hitConditionRequests.size(), 3U);
    EXPECT_EQ(GetStub().hitConditionRequests.at(2).hitCount, 1U);
}

// A module unload drops every resolved location of the module, so a module load that follows resolves the same
// locations again without keeping a stale location or adding a duplicate one.
TEST_F(FunctionBreakpointsTest, ResolvesEveryLocationAgainAfterModuleUnload)
{
    const mdMethodDef firstMethodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    const mdMethodDef secondMethodDef = AddMethodWithUserCode(pOtherTypeName, pMethodName, otherIlOffset);
    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);
    ASSERT_EQ(TakeEventBodies({"breakpoint"}).size(), 1U); // The resolved breakpoint.
    ASSERT_EQ(GetStub().activateRequests.size(), 2U);

    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackUnloadModule(&m_module), S_OK);
    ASSERT_EQ(TakeEventBodies({"breakpoint"}).size(), 1U); // The reset breakpoint.
    ASSERT_EQ(GetStub().deactivateRequests.size(), 2U);

    // The unloaded module keeps no resolved location, so its code points report no hit.
    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(CheckBreakpointHit(&m_module, firstMethodDef, firstUserCodeIlOffset, hitBreakpointIds), S_FALSE);
    EXPECT_EQ(CheckBreakpointHit(&m_module, secondMethodDef, otherIlOffset, hitBreakpointIds), S_FALSE);
    EXPECT_TRUE(hitBreakpointIds.empty());

    // The module load resolves the same two locations again.
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);
    ASSERT_EQ(TakeEventBodies({"breakpoint"}).size(), 1U); // The breakpoint of the loaded module.
    ASSERT_EQ(GetStub().activateRequests.size(), 4U);

    const std::vector<uint32_t> expectedHitBreakpointIds{1U};
    ASSERT_EQ(CheckBreakpointHit(&m_module, firstMethodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);
    EXPECT_EQ(hitBreakpointIds, expectedHitBreakpointIds);
    hitBreakpointIds.clear();
    ASSERT_EQ(CheckBreakpointHit(&m_module, secondMethodDef, otherIlOffset, hitBreakpointIds), S_OK);
    EXPECT_EQ(hitBreakpointIds, expectedHitBreakpointIds);
    ExpectNoMessages();
}

// A module whose base address cannot be read fails the unload callback, and the resolved breakpoints of the module
// stay in the layer.
TEST_F(FunctionBreakpointsTest, ReportsFailureOfModuleAddressAtUnload)
{
    AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    ExpectNoMessages();
    m_module.getBaseAddressResult = E_FAIL;

    EXPECT_EQ(FunctionBreakpoints::ManagedCallbackUnloadModule(&m_module), E_FAIL);
    EXPECT_TRUE(GetStub().deactivateRequests.empty());
    ExpectNoMessages();
}

// The module that the debugger unloads has no resolved location of the breakpoint, so the layer does not deactivate
// the breakpoint that another module holds, and the breakpoint stays verified for the client.
TEST_F(FunctionBreakpointsTest, DoesNotDeactivateBreakpointsOfAnotherModule)
{
    AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    ExpectNoMessages();

    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackUnloadModule(&m_otherModule), S_OK);

    EXPECT_TRUE(GetStub().deactivateRequests.empty());
    ExpectNoMessages();
}

// A function breakpoint without a resolved location is not verified, so a module unload neither deactivates a
// breakpoint nor reports the breakpoint again.
TEST_F(FunctionBreakpointsTest, DoesNotReportUnverifiedBreakpointAtModuleUnload)
{
    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, ""));
    ExpectNoMessages();

    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackUnloadModule(&m_module), S_OK);

    EXPECT_TRUE(GetStub().deactivateRequests.empty());
    ExpectNoMessages();
}

// -----------------------------------------------------------------------------
// Session state
// -----------------------------------------------------------------------------

// A new debug session drops the function breakpoints of the previous session, and the resolved breakpoints are
// deactivated before the state is released.
TEST_F(FunctionBreakpointsTest, ClearsBreakpointsOfPreviousSession)
{
    AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));
    ExpectNoMessages();

    FunctionBreakpoints::Initialize();
    ExpectNoMessages();

    EXPECT_EQ(GetStub().deactivateRequests.size(), 1U);
    // A stop after the initialization reports no hit and does not inspect the breakpoint of the stop.
    std::vector<uint32_t> hitBreakpointIds;
    EXPECT_EQ(FunctionBreakpoints::CheckBreakpointHit(&m_thread, &m_hitBreakpoint, hitBreakpointIds), S_FALSE);
    EXPECT_TRUE(hitBreakpointIds.empty());
    EXPECT_EQ(m_hitBreakpoint.getOffsetCalls, 0U);
}

// A new debug session drops the breakpoints that filtered on the parameter list together with their filter, so a
// stop of a breakpoint of the new session does not read the active frame of the thread.
TEST_F(FunctionBreakpointsTest, ClearsParameterListFiltersOfPreviousSession)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(false, FunctionBreakpoint(pMethodName, "(int)"));

    FunctionBreakpoints::Initialize();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, ""));

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);
    EXPECT_EQ(m_thread.getActiveFrameCalls, 0U);
}

// The debug session cleanup resets the resolved breakpoints of the breakpoints that the session keeps: the resolved
// breakpoints are deactivated, the hit count starts from the first hit again, and the condition stays.
TEST_F(FunctionBreakpointsTest, CleanupResetsResolvedBreakpoints)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    const std::string condition = "a == 1";
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "", condition));
    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);

    FunctionBreakpoints::Cleanup();

    EXPECT_EQ(GetStub().deactivateRequests.size(), 1U);
    hitBreakpointIds.clear();
    EXPECT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_FALSE);
    // The condition is not evaluated without a resolved breakpoint.
    EXPECT_EQ(GetStub().conditionRequests.size(), 1U);

    // The next session resolves the breakpoint of the module again, with the condition and the first hit count.
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);
    ASSERT_EQ(GetStub().conditionRequests.size(), 2U);
    EXPECT_EQ(GetStub().conditionRequests.at(1).condition, condition);
    ASSERT_EQ(GetStub().hitConditionRequests.size(), 2U);
    EXPECT_EQ(GetStub().hitConditionRequests.at(1).hitCount, 1U);
}

// The debug session cleanup keeps the parameter list filter of the breakpoints, so the stops of the next session
// compare the arguments of the code point again.
TEST_F(FunctionBreakpointsTest, CleanupKeepsParameterListFilter)
{
    const mdMethodDef methodDef = AddMethodWithUserCode(pTypeName, pMethodName);
    LoadModuleSymbols();
    SetFunctionBreakpoint(true, FunctionBreakpoint(pMethodName, "(int)"));

    FunctionBreakpoints::Cleanup();
    ASSERT_EQ(FunctionBreakpoints::ManagedCallbackLoadModule(&m_module), S_OK);
    SetFrameArguments({"int"});

    std::vector<uint32_t> hitBreakpointIds;
    ASSERT_EQ(CheckBreakpointHit(&m_module, methodDef, firstUserCodeIlOffset, hitBreakpointIds), S_OK);
    EXPECT_EQ(m_thread.getActiveFrameCalls, 1U);
    EXPECT_EQ(hitBreakpointIds.size(), 1U);
}

} // unnamed namespace
