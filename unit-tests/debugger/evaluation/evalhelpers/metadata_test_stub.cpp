// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the eval metadata helper tests
// (src/debugger/evaluation/evalhelpers/metadata.cpp).
//
// The eval metadata helpers resolve the types, the display names and the methods of the evaluated code: they resolve
// the frame of a thread through the frames layer, walk the modules of the application domain through the modules
// layer, read the generated class fields through the walkers, dereference the values through the evaluation value
// helpers and look up the kickoff methods of the async state machines through the debug info layer. The doubles
// below replace those layers: they record the calls of the helpers in EvalMetadataHelpersStub (see
// metadata_test_util.h) and return the results stored there, so a test configures the results it needs and checks
// which layers the helpers called, with which arguments and in which order. The metadata and the managed debugging
// API of the debuggee are served by the doubles of metadata_test_util.h.
//
// The layers that are doubled below are doubled by the other test suites as well, so the eval metadata helpers and
// the doubles below are compiled with the names renamed for the eval metadata helper tests (see
// unit-tests/CMakeLists.txt), which lets the real eval metadata helpers and these doubles be linked into the test
// executable together with the doubles of the other test suites.

#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/frames.h" // NOLINT(misc-include-cleaner)
#include "debuginfo/debuginfo.h"
#include "metadata/modules.h"
#include "unit-tests/debugger/evaluation/evalhelpers/metadata_test_util.h"
#include "utils/hresult.h"
#include "utils/utf.h"
#include <string>
#include <unordered_set>

namespace EvalMetadataHelpersTestUtil
{

EvalMetadataHelpersStub &GetStub()
{
    static EvalMetadataHelpersStub stub;
    return stub;
}

} // namespace EvalMetadataHelpersTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the frames layer
// -----------------------------------------------------------------------------

namespace DNCDbg
{

using EvalMetadataHelpersTestUtil::EvalMetadataHelpersStub;
using EvalMetadataHelpersTestUtil::GetStub;

// Records the thread and the frame level of the request and reports the configured frame. Like the frames layer, a
// request without a configured frame succeeds with a null frame, which the eval metadata helpers treat as a failed
// lookup.
HRESULT GetFrameAt(ICorDebugThread *pThread, FrameLevel level, ICorDebugFrame **ppFrame)
{
    EvalMetadataHelpersStub &stub = GetStub();
    stub.getFrameAtRequests.push_back(EvalMetadataHelpersStub::GetFrameAtRequest{pThread, level});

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
// Test doubles of the modules layer
// -----------------------------------------------------------------------------

namespace DNCDbg::Modules
{

using EvalMetadataHelpersTestUtil::EvalMetadataHelpersStub;
using EvalMetadataHelpersTestUtil::GetStub;

// Offers the configured modules to the callback one by one, the same way as the real layer walks the modules of the
// application domain: the walk stops when the callback fails or reports S_CAN_EXIT, and only a failed callback fails
// the walk. A failed result of the stub fails the walk before the first module is offered.
HRESULT ForEachModule(ICorDebugThread *pThread, ModuleCallback cb)
{
    EvalMetadataHelpersStub &stub = GetStub();

    EvalMetadataHelpersStub::ForEachModuleRequest request;
    request.pThread = pThread;

    if (FAILED(stub.forEachModuleResult))
    {
        stub.forEachModuleRequests.push_back(request);
        return stub.forEachModuleResult;
    }

    for (ICorDebugModule *pModule : stub.modules)
    {
        ++request.callbackCalls;
        const HRESULT hrCallback = cb(pModule);
        if (FAILED(hrCallback))
        {
            stub.forEachModuleRequests.push_back(request);
            return hrCallback;
        }
        if (hrCallback == S_CAN_EXIT)
        {
            break;
        }
    }

    stub.forEachModuleRequests.push_back(request);
    return S_OK;
}

// Records the thread and the module file name of the request and reports the configured module.
HRESULT GetModuleWithName(ICorDebugThread *pThread, const std::string &moduleFileName, ICorDebugModule **ppModule)
{
    EvalMetadataHelpersStub &stub = GetStub();
    stub.getModuleWithNameRequests.push_back(
        EvalMetadataHelpersStub::GetModuleWithNameRequest{pThread, moduleFileName});

    if (ppModule == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppModule = nullptr;
    if (FAILED(stub.getModuleWithNameResult))
    {
        return stub.getModuleWithNameResult;
    }

    if (stub.pModuleWithName == nullptr)
    {
        return E_FAIL;
    }

    stub.pModuleWithName->AddRef();
    *ppModule = stub.pModuleWithName;
    return S_OK;
}

} // namespace DNCDbg::Modules

// -----------------------------------------------------------------------------
// Test doubles of the walkers
// -----------------------------------------------------------------------------

namespace DNCDbg::Walkers
{

using EvalMetadataHelpersTestUtil::EvalMetadataHelpersStub;
using EvalMetadataHelpersTestUtil::GetStub;

// Offers the configured generated class fields to the callback one by one, the same way as the real walker offers
// the fields that it walks: a field whose name is already in the used names is skipped, the name of a field is added
// to the used names after the callback reports success, the walk stops when the callback fails or reports
// S_CAN_EXIT, and only a failed callback fails the walk. The getValue callback of the walk reports the value of the
// field that the walk offers.
HRESULT WalkGeneratedClassFields(IMetaDataImport *pMDImport, ICorDebugValue *pInputValue, uint32_t currentIlOffset,
                                 std::unordered_set<WSTRING> &usedNames, mdMethodDef methodDef,
                                 ICorDebugModule *pModule, const WalkStackVarsCallback &cb)
{
    EvalMetadataHelpersStub &stub = GetStub();

    EvalMetadataHelpersStub::WalkGeneratedClassFieldsRequest request;
    request.pMDImport = pMDImport;
    request.pInputValue = pInputValue;
    request.currentIlOffset = currentIlOffset;
    request.methodDef = methodDef;
    request.pModule = pModule;
    request.usedNamesCount = usedNames.size();

    if (FAILED(stub.walkGeneratedClassFieldsResult))
    {
        stub.walkGeneratedClassFieldsRequests.push_back(request);
        return stub.walkGeneratedClassFieldsResult;
    }

    for (const EvalMetadataHelpersStub::GeneratedClassField &field : stub.generatedClassFields)
    {
        const WSTRING usedName = ToUtf16(field.name);
        if (usedNames.find(usedName) != usedNames.cend())
        {
            continue;
        }

        const auto getValue = [&field](ICorDebugValue **ppValue, std::string * /*pFallbackTypeName*/) -> HRESULT
        {
            if (ppValue == nullptr)
            {
                return E_INVALIDARG;
            }

            *ppValue = nullptr;
            if (field.pValue == nullptr)
            {
                return E_FAIL;
            }

            field.pValue->AddRef();
            *ppValue = field.pValue;
            return S_OK;
        };

        const HRESULT hr = cb(field.name, getValue);
        if (FAILED(hr))
        {
            stub.walkGeneratedClassFieldsRequests.push_back(request);
            return hr;
        }
        if (hr == S_CAN_EXIT)
        {
            break;
        }
        usedNames.insert(usedName);
    }

    stub.walkGeneratedClassFieldsRequests.push_back(request);
    return S_OK;
}

} // namespace DNCDbg::Walkers

// -----------------------------------------------------------------------------
// Test doubles of the evaluation value helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalValueHelpers
{

using EvalMetadataHelpersTestUtil::EvalMetadataHelpersStub;
using EvalMetadataHelpersTestUtil::GetStub;

// Records the value of the request and reports the configured dereferenced value and null reference flag. Like the
// real helper, a value without a configured replacement is reported as is, since the object values dereference to
// themselves, a failed dereference reports no value, and a null reference is reported through the flag instead of a
// value.
HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull)
{
    EvalMetadataHelpersStub &stub = GetStub();
    stub.dereferenceRequests.push_back(EvalMetadataHelpersStub::DereferenceRequest{pValue, pIsNull != nullptr});

    if (ppOutputValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppOutputValue = nullptr;
    if (pIsNull != nullptr)
    {
        *pIsNull = FALSE;
    }

    if (FAILED(stub.dereferenceResult))
    {
        return stub.dereferenceResult;
    }

    if (stub.dereferencedIsNull != FALSE)
    {
        if (pIsNull != nullptr)
        {
            *pIsNull = TRUE;
        }
        return S_OK;
    }

    ICorDebugValue *pOutputValue = (stub.pDereferencedValue != nullptr) ? stub.pDereferencedValue : pValue;
    if (pOutputValue == nullptr)
    {
        return E_FAIL;
    }

    pOutputValue->AddRef();
    *ppOutputValue = pOutputValue;
    return S_OK;
}

} // namespace DNCDbg::EvalValueHelpers

// -----------------------------------------------------------------------------
// Test doubles of the debug info layer
// -----------------------------------------------------------------------------

namespace DNCDbg::DebugInfo
{

using EvalMetadataHelpersTestUtil::EvalMetadataHelpersStub;
using EvalMetadataHelpersTestUtil::GetStub;

// Records the module and the MoveNext method of the request and reports the configured kickoff method. Like the real
// layer, the lookup clears the kickoff method token on entry and fails it when the state machine data of the method
// does not name a kickoff method: the stub without a configured kickoff method token reports that the request cannot
// be resolved.
HRESULT GetStateMachineKickoffMethod(ICorDebugModule *pModule, mdMethodDef moveNextMethodToken,
                                     mdMethodDef &kickoffMethodToken)
{
    EvalMetadataHelpersStub &stub = GetStub();
    stub.kickoffMethodRequests.push_back(EvalMetadataHelpersStub::KickoffMethodRequest{pModule, moveNextMethodToken});

    kickoffMethodToken = mdMethodDefNil;
    if (FAILED(stub.debugInfoKickoffResult))
    {
        return stub.debugInfoKickoffResult;
    }

    if (stub.debugInfoKickoffToken == mdMethodDefNil)
    {
        return E_FAIL;
    }

    kickoffMethodToken = stub.debugInfoKickoffToken;
    return S_OK;
}

} // namespace DNCDbg::DebugInfo
