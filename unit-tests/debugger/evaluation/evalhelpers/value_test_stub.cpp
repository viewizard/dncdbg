// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the evaluation value helper tests (src/debugger/evaluation/evalhelpers/value.cpp).
//
// The evaluation value helpers read the class of System.Enum through the system types layer and walk the members of
// a dictionary item through the walkers to find its `Value` property. The doubles below replace those layers: they
// record the calls of the helpers in ValueStub (see value_test_util.h) and return the results stored there, so a
// test configures the class of System.Enum and the members of the value and checks which layers the helpers called,
// with which arguments and in which order. The values and the type graph of the debuggee are served by the doubles
// of value_test_util.h, unit-tests/metadata/helpers_test_util.h and unit-tests/metadata/metadata_test_util.h.
//
// The layers that are doubled below are doubled by the other test suites as well, so the evaluation value helpers
// and the doubles below are compiled with the names renamed for the evaluation value helper tests (see
// unit-tests/CMakeLists.txt), which lets the real evaluation value helpers and these doubles be linked into the test
// executable together with the doubles of the other test suites.

#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "unit-tests/debugger/evaluation/evalhelpers/value_test_util.h"
#include "utils/hresult.h"
#include <string>

namespace ValueTestUtil
{

ValueStub &GetStub()
{
    static ValueStub stub;
    return stub;
}

} // namespace ValueTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the system types layer
// -----------------------------------------------------------------------------

namespace DNCDbg::SystemTypes
{

using ValueTestUtil::GetStub;
using ValueTestUtil::ValueStub;

// Records the system type of the request and reports the configured class. The evaluation value helpers request the
// class of System.Enum only, to compare it with the base type of the type under test. A call without a configured
// class fails, the same way as a class that the module of System.Private.CoreLib does not provide.
HRESULT GetClass(SystemType systemType, ICorDebugClass **ppClass)
{
    ValueStub &stub = GetStub();
    stub.getClassRequests.push_back(systemType);

    if (ppClass == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppClass = nullptr;
    if (FAILED(stub.getClassResult))
    {
        return stub.getClassResult;
    }

    if (stub.pClass == nullptr)
    {
        return E_FAIL;
    }

    stub.pClass->AddRef();
    *ppClass = stub.pClass;
    return S_OK;
}

} // namespace DNCDbg::SystemTypes

// -----------------------------------------------------------------------------
// Test doubles of the walkers
// -----------------------------------------------------------------------------

namespace DNCDbg::Walkers
{

using ValueTestUtil::GetStub;
using ValueTestUtil::ValueStub;

// Records the arguments of the walk and offers the configured members to the callback one by one. The double stops
// the walk when the callback returns S_CAN_EXIT and reports S_CAN_EXIT in that case, the same way as the real walker
// reports the fast exit of its loop. Only a failed callback fails the walk, and a failed result of the stub fails the
// walk before the first member is offered.
HRESULT WalkMembers(ICorDebugValue *pInputValue, ICorDebugThread *pThread, FrameLevel frameLevel,
                    bool provideSetterData, FormatSpecifier specifier, const WalkMembersCallback &cb)
{
    ValueStub &stub = GetStub();

    ValueStub::WalkMembersCall call;
    call.pInputValue = pInputValue;
    call.pThread = pThread;
    call.frameLevel = frameLevel;
    call.provideSetterData = provideSetterData;
    call.specifier = specifier;

    if (FAILED(stub.walkMembersResult))
    {
        stub.walkMembersCalls.push_back(call);
        return stub.walkMembersResult;
    }

    for (const ValueStub::FakeMember &member : stub.members)
    {
        ++call.callbackCalls;

        const auto getValue = [&member, &call](ICorDebugValue **ppResultValue, std::string *) -> HRESULT
        {
            ++call.getValueCalls;

            if (ppResultValue == nullptr)
            {
                return E_INVALIDARG;
            }

            *ppResultValue = nullptr;
            if (FAILED(member.getValueResult))
            {
                return member.getValueResult;
            }

            if (member.pValue != nullptr)
            {
                member.pValue->AddRef();
                *ppResultValue = member.pValue;
            }

            return S_OK;
        };

        const HRESULT hrCallback = cb(member.pDeclaringType, member.isStatic, member.name, getValue, nullptr, nullptr);
        if (FAILED(hrCallback))
        {
            stub.walkMembersCalls.push_back(call);
            return hrCallback;
        }

        if (hrCallback == S_CAN_EXIT)
        {
            stub.walkMembersCalls.push_back(call);
            return S_CAN_EXIT; // Fast exit from the loop.
        }
    }

    stub.walkMembersCalls.push_back(call);
    return S_OK;
}

} // namespace DNCDbg::Walkers
