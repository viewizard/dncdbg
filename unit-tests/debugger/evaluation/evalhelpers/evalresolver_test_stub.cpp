// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the eval resolver tests (src/debugger/evaluation/evalhelpers/evalresolver.cpp).
//
// The eval resolver resolves the identifiers of an expression against the frame of the stopped thread: it walks the
// stack variables and the members of the values through the walkers, takes the frame through the frames layer,
// collects the imports and the aliases through the eval debug info helpers, asks the evaluation metadata helpers for
// the display type name of the frame, the modules and the types, and splits the display type names through the
// metadata helpers. The doubles below replace those layers: they record the calls of the resolver in
// EvalResolverStub (see evalresolver_test_util.h) and return the results stored there, so a test configures the
// results it needs and checks which layers the resolver called, with which arguments and in which order. The managed
// debugging API of the debuggee is served by the doubles of evalresolver_test_util.h.
//
// The layers that are doubled below are doubled by the other test suites as well, so the eval resolver and the
// doubles below are compiled with the names renamed for the eval resolver tests (see unit-tests/CMakeLists.txt),
// which lets the real eval resolver and these doubles be linked into the test executable together with the doubles
// of the other test suites.

#include "debugger/evaluation/evalhelpers/debuginfo.h"
#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/frames.h"
#include "metadata/helpers.h"
#include "unit-tests/debugger/evaluation/evalhelpers/evalresolver_test_util.h"
#include "utils/hresult.h"
#include <cassert>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace EvalResolverTestUtil
{

EvalResolverStub &GetStub()
{
    static EvalResolverStub stub;
    return stub;
}

} // namespace EvalResolverTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the frames layer
// -----------------------------------------------------------------------------

namespace DNCDbg
{

using EvalResolverTestUtil::EvalResolverStub;
using EvalResolverTestUtil::GetStub;

// Records the thread and the frame level of the request and reports the configured frame. Like the frames layer, a
// request without a configured frame succeeds with a null frame, which the eval resolver treats as a failed lookup.
HRESULT GetFrameAt(ICorDebugThread *pThread, FrameLevel level, ICorDebugFrame **ppFrame)
{
    EvalResolverStub &stub = GetStub();
    stub.getFrameAtRequests.push_back(EvalResolverStub::GetFrameAtRequest{pThread, level});

    if (ppFrame == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppFrame = nullptr;
    if (FAILED(stub.getFrameAtResult))
    {
        return stub.getFrameAtResult;
    }

    if (stub.pFoundFrame != nullptr)
    {
        stub.pFoundFrame->AddRef();
        *ppFrame = stub.pFoundFrame;
    }

    return S_OK;
}

} // namespace DNCDbg

// -----------------------------------------------------------------------------
// Test doubles of the eval debug info helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalDebugInfoHelpers
{

using EvalResolverTestUtil::EvalResolverStub;
using EvalResolverTestUtil::GetStub;

// Records the thread and the frame level of the request and reports the configured imports and aliases. Like the
// real helper, the output of the caller is replaced, so a call reports only the imports of the stub.
void GetImportsAndAliases(ICorDebugThread *pThread, FrameLevel frameLevel, PDB::ImportsAndAliases &pdbImports)
{
    EvalResolverStub &stub = GetStub();
    stub.importsRequests.push_back(EvalResolverStub::ImportsRequest{pThread, frameLevel});

    pdbImports = stub.imports;
}

} // namespace DNCDbg::EvalDebugInfoHelpers

// -----------------------------------------------------------------------------
// Test doubles of the evaluation metadata helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalMetadataHelpers
{

using EvalResolverTestUtil::EvalResolverStub;
using EvalResolverTestUtil::GetStub;

// Records the frame and reports the configured display type name of the real code. Like the real helper, the name is
// cleared before the result is checked, so a failed call reports an empty name.
HRESULT GetFQDisplayRealCodeTypeName(ICorDebugFrame *pFrame, std::string &displayTypeName)
{
    EvalResolverStub &stub = GetStub();
    stub.realCodeTypeNameRequests.push_back(pFrame);

    displayTypeName.clear();
    if (FAILED(stub.realCodeTypeNameResult))
    {
        return stub.realCodeTypeNameResult;
    }

    displayTypeName = stub.realCodeTypeName;
    return S_OK;
}

// Records the identifiers, the thread and the imports of the request, and reports the configured module. Like the
// real helper, the lookup rejects an empty identifier list and replaces the identifiers of the caller when the
// aliases of the imports expand them.
HRESULT FindTypeModule(std::vector<std::string> &identifiers, ICorDebugThread *pThread,
                       const PDB::ImportsAndAliases &pdbImports, ICorDebugModule **ppModule)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypeModuleRequests.push_back(
        EvalResolverStub::FindTypeModuleRequest{identifiers, pThread, pdbImports.empty()});

    if (ppModule == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppModule = nullptr;
    if (identifiers.empty())
    {
        return E_INVALIDARG;
    }

    if (FAILED(stub.findTypeModuleResult))
    {
        return stub.findTypeModuleResult;
    }

    if (!stub.findTypeModuleReplacedIdentifiers.empty())
    {
        identifiers = stub.findTypeModuleReplacedIdentifiers;
    }

    if (stub.pModule == nullptr)
    {
        return E_FAIL;
    }

    stub.pModule->AddRef();
    *ppModule = stub.pModule;
    return S_OK;
}

// Records the request and reports the configured type of the identifier path. Like the real helper, the lookup
// rejects an empty identifier list and the paths that the test did not configure, and the response for the path
// reports how many leading identifiers of the path the found type covers.
// NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
HRESULT FindType(std::vector<std::string> &identifiers, int &nextIdentifier, ICorDebugThread *pThread,
                 ICorDebugModule *pModule, const PDB::ImportsAndAliases &pdbImports, ICorDebugType **ppType)
{
    EvalResolverStub &stub = GetStub();
    stub.findTypeRequests.push_back(
        EvalResolverStub::FindTypeRequest{identifiers, nextIdentifier, pThread, pModule, pdbImports.empty()});

    if (ppType == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppType = nullptr;
    if (identifiers.empty())
    {
        return E_INVALIDARG;
    }

    const auto findIt = stub.findTypes.find(identifiers);
    if (findIt == stub.findTypes.cend())
    {
        return stub.findTypeDefaultResult;
    }

    const EvalResolverStub::FindTypeResponse &response = findIt->second;
    assert(response.consumedIdentifiers >= 0 &&
           static_cast<size_t>(response.consumedIdentifiers) <= identifiers.size());
    nextIdentifier = response.consumedIdentifiers;

    if (response.pType != nullptr)
    {
        response.pType->AddRef();
        *ppType = response.pType;
    }

    return S_OK;
}

} // namespace DNCDbg::EvalMetadataHelpers

// -----------------------------------------------------------------------------
// Test doubles of the metadata helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::MetadataHelpers
{

using EvalResolverTestUtil::EvalResolverStub;
using EvalResolverTestUtil::GetStub;

// Records the display type name of the request and reports the configured identifiers of the name.
// NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
std::vector<std::string> SplitFQDisplayTypeName(std::string_view displayTypeName, std::vector<int> *pRanks)
{
    EvalResolverStub &stub = GetStub();
    stub.splitTypeNameRequests.push_back(
        EvalResolverStub::SplitTypeNameRequest{std::string(displayTypeName), pRanks != nullptr});

    return stub.classIdentifiers;
}

} // namespace DNCDbg::MetadataHelpers

// -----------------------------------------------------------------------------
// Test doubles of the walkers
// -----------------------------------------------------------------------------

namespace DNCDbg::Walkers
{

using EvalResolverTestUtil::EvalResolverStub;
using EvalResolverTestUtil::GetStub;

namespace
{

// Reports the value of a stack variable through the getValue callback. Like the real walker, the fallback display
// type name is reported before the value and even when the value cannot be obtained, and the value is reported with
// an added reference.
HRESULT GetStackVariableValue(const EvalResolverStub::StackVariable &variable, size_t &getValueCalls,
                              ICorDebugValue **ppResultValue, std::string *pFallbackTypeName)
{
    ++getValueCalls;

    if (ppResultValue != nullptr)
    {
        *ppResultValue = nullptr;
    }

    if (pFallbackTypeName != nullptr)
    {
        *pFallbackTypeName = variable.fallbackTypeName;
    }

    if (FAILED(variable.getValueResult))
    {
        return variable.getValueResult;
    }

    if (ppResultValue != nullptr && variable.pValue != nullptr)
    {
        variable.pValue->AddRef();
        *ppResultValue = variable.pValue;
    }

    return S_OK;
}

// Reports the value of a member through the getValue callback of the member walk or of the static member walk. Like
// the real walker, the fallback display type name is reported before the value and even when the value cannot be
// obtained, and the value is reported with an added reference.
HRESULT GetMemberValue(const EvalResolverStub::Member &member, size_t &getValueCalls, ICorDebugValue **ppResultValue,
                       std::string *pFallbackTypeName)
{
    ++getValueCalls;

    if (ppResultValue != nullptr)
    {
        *ppResultValue = nullptr;
    }

    if (pFallbackTypeName != nullptr)
    {
        *pFallbackTypeName = member.fallbackTypeName;
    }

    if (FAILED(member.getValueResult))
    {
        return member.getValueResult;
    }

    if (ppResultValue != nullptr && member.pValue != nullptr)
    {
        member.pValue->AddRef();
        *ppResultValue = member.pValue;
    }

    return S_OK;
}

} // unnamed namespace

// Offers the configured variables to the callback one by one, the same way as the real walker offers the variables of
// the frame: the walk stops when the callback reports a failure or S_CAN_EXIT, and only a failed callback fails the
// walk.
HRESULT WalkStackVars(ICorDebugThread *pThread, FrameLevel frameLevel, const WalkStackVarsCallback &cb)
{
    EvalResolverStub &stub = GetStub();

    EvalResolverStub::WalkStackVarsCall request;
    request.pThread = pThread;
    request.frameLevel = frameLevel;

    if (FAILED(stub.walkStackVarsResult))
    {
        stub.walkStackVarsCalls.push_back(std::move(request));
        return stub.walkStackVarsResult;
    }

    for (const EvalResolverStub::StackVariable &variable : stub.stackVariables)
    {
        request.offeredNames.push_back(variable.name);

        const auto getValue = [&variable, &request](ICorDebugValue **ppResultValue,
                                                    std::string *pFallbackTypeName) -> HRESULT
        {
            return GetStackVariableValue(variable, request.getValueCalls, ppResultValue, pFallbackTypeName);
        };

        const HRESULT hr = cb(variable.name, getValue);
        if (FAILED(hr) || hr == S_CAN_EXIT)
        {
            stub.walkStackVarsCalls.push_back(std::move(request));
            return FAILED(hr) ? hr : S_OK;
        }
    }

    stub.walkStackVarsCalls.push_back(std::move(request));
    return S_OK;
}

// Offers the configured members of the value to the callback one by one, the same way as the real walker offers the
// members of the value: the walk stops when the callback reports a failure or S_CAN_EXIT, and only a failed callback
// fails the walk. A value without a member list has no members. The setter data is reported only for the properties
// and only when the caller asks for it. The walk reports an empty display text with `{expression}` parts, since the
// eval resolver ignores the text.
HRESULT WalkMembers(ICorDebugValue *pInputValue, ICorDebugThread *pThread, FrameLevel frameLevel,
                    bool provideSetterData, FormatSpecifier specifier, const WalkMembersCallback &cb)
{
    EvalResolverStub &stub = GetStub();

    EvalResolverStub::WalkMembersCall request;
    request.pInputValue = pInputValue;
    request.pThread = pThread;
    request.frameLevel = frameLevel;
    request.provideSetterData = provideSetterData;
    request.specifier = specifier;

    if (FAILED(stub.walkMembersResult))
    {
        stub.walkMembersCalls.push_back(std::move(request));
        return stub.walkMembersResult;
    }

    for (const EvalResolverStub::MemberList &list : stub.memberLists)
    {
        if (list.pValue != pInputValue)
        {
            continue;
        }

        for (const EvalResolverStub::Member &member : list.members)
        {
            request.offeredNames.push_back(member.name);

            const auto getValue = [&member, &request](ICorDebugValue **ppResultValue,
                                                      std::string *pFallbackTypeName) -> HRESULT
            {
                return GetMemberValue(member, request.getValueCalls, ppResultValue, pFallbackTypeName);
            };

            std::unique_ptr<SetterData> setterData;
            SetterData *pSetterData = nullptr;
            if (provideSetterData && member.isProperty)
            {
                setterData =
                    std::make_unique<SetterData>(member.pThisValue, member.pPropertyType, member.pSetterFunction);
                pSetterData = setterData.get();
            }

            std::string customDisplayTextWithEval;
            const HRESULT hr = cb(member.pDeclaringType, member.isStatic, member.name, getValue, pSetterData,
                                  &customDisplayTextWithEval);
            if (FAILED(hr) || hr == S_CAN_EXIT)
            {
                stub.walkMembersCalls.push_back(std::move(request));
                return FAILED(hr) ? hr : S_OK;
            }
        }
    }

    stub.walkMembersCalls.push_back(std::move(request));
    return S_OK;
}

// Offers the configured static members of the type to the callback one by one, the same way as the real walker offers
// the static members of the type: the walk stops when the callback reports a failure or S_CAN_EXIT, and only a failed
// callback fails the walk. A type without a static member list has no static members. The setter data and the display
// text with `{expression}` parts are reported the same way as the member walk reports them.
HRESULT WalkStaticMembers(ICorDebugType *pInputType, ICorDebugThread *pThread, FrameLevel frameLevel,
                          bool provideSetterData, FormatSpecifier specifier, const WalkStaticMembersCallback &cb)
{
    EvalResolverStub &stub = GetStub();

    EvalResolverStub::WalkStaticMembersCall request;
    request.pInputType = pInputType;
    request.pThread = pThread;
    request.frameLevel = frameLevel;
    request.provideSetterData = provideSetterData;
    request.specifier = specifier;

    if (FAILED(stub.walkStaticMembersResult))
    {
        stub.walkStaticMembersCalls.push_back(std::move(request));
        return stub.walkStaticMembersResult;
    }

    for (const EvalResolverStub::StaticMemberList &list : stub.staticMemberLists)
    {
        if (list.pType != pInputType)
        {
            continue;
        }

        for (const EvalResolverStub::Member &member : list.members)
        {
            request.offeredNames.push_back(member.name);

            const auto getValue = [&member, &request](ICorDebugValue **ppResultValue,
                                                      std::string *pFallbackTypeName) -> HRESULT
            {
                return GetMemberValue(member, request.getValueCalls, ppResultValue, pFallbackTypeName);
            };

            std::unique_ptr<SetterData> setterData;
            SetterData *pSetterData = nullptr;
            if (provideSetterData && member.isProperty)
            {
                setterData =
                    std::make_unique<SetterData>(member.pThisValue, member.pPropertyType, member.pSetterFunction);
                pSetterData = setterData.get();
            }

            std::string customDisplayTextWithEval;
            const HRESULT hr =
                cb(member.pDeclaringType, member.name, getValue, pSetterData, &customDisplayTextWithEval);
            if (FAILED(hr) || hr == S_CAN_EXIT)
            {
                stub.walkStaticMembersCalls.push_back(std::move(request));
                return FAILED(hr) ? hr : S_OK;
            }
        }
    }

    stub.walkStaticMembersCalls.push_back(std::move(request));
    return S_OK;
}

} // namespace DNCDbg::Walkers
