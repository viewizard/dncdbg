// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the eval exec helper tests (src/debugger/evaluation/evalhelpers/evalexec.cpp).
//
// The eval exec helpers run the function evaluations of the expression evaluation and build the values that the
// evaluation produces. They call the layers below them: the eval waiter, which runs the eval setup callback and waits
// for the result of the eval; the evaluation metadata helpers, which enumerate the type parameters, find the types
// and find the methods of the modules; the metadata helpers, which build the display names of the metadata type
// names and split the display type names into the identifiers; the modules layer, which walks the modules of the
// application domain; the walkers, which look the ToString() method up; the system types layer, which resolves the
// cached classes of System.String and System.Array; the primitive types layer, which creates the primitive values;
// the evaluation value helpers, which dereference and unbox the values; and the value printer, which reads the text
// of a string value. The doubles below replace those layers: they record the calls of the helpers in EvalExecStub
// (see evalexec_test_util.h) and return the results stored there, so a test configures the results it needs and
// checks which layers the helpers called, with which arguments and in which order. The managed debugging API of the
// debuggee is served by the doubles of evalexec_test_util.h.
//
// The layers that are doubled below are doubled by the other test suites as well, so the eval exec helpers and the
// doubles below are compiled with the names renamed for the eval exec helper tests (see unit-tests/CMakeLists.txt),
// which lets the real eval exec helpers and these doubles be linked into the test executable together with the
// doubles of the other test suites.
//
// Note, the header of the value printer declares only the functions of the layer, none of which the double calls, so
// the tools that check the includes report the header as unused for the renamed double. The header is still
// included, since it lets the compiler check the signature of the double against the declaration of the layer.

#include "debugger/evaluation/evalhelpers/evalwaiter.h"
#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/primitivetypes/types.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/valueprint.h" // NOLINT(misc-include-cleaner)
#include "metadata/helpers.h"
#include "metadata/modules.h"
#include "unit-tests/debugger/evaluation/evalhelpers/evalexec_test_util.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include <gsl/span>
#include <string>
#include <string_view>
#include <utility>

namespace EvalExecTestUtil
{

EvalExecStub &GetStub()
{
    static EvalExecStub stub;
    return stub;
}

} // namespace EvalExecTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the eval waiter
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalWaiter
{

using EvalExecTestUtil::EvalExecStub;
using EvalExecTestUtil::GetStub;

// Runs the eval setup callback against the configured eval and reports the configured result. Like the real waiter,
// a failed eval setup is reported to the caller without completing the eval, and a failed wait leaves the value of
// the caller unchanged.
HRESULT WaitEvalResult(ICorDebugThread *pThread, ICorDebugValue **ppEvalResult,
                       const WaitEvalResultCallback &cbSetupEval)
{
    EvalExecStub &stub = GetStub();

    EvalExecStub::WaitEvalRequest request;
    request.pThread = pThread;
    request.receivesResult = (ppEvalResult != nullptr);

    request.setupResult = cbSetupEval(stub.pEval);
    stub.waitEvalRequests.push_back(request);

    if (FAILED(request.setupResult))
    {
        return request.setupResult;
    }

    if (FAILED(stub.waitEvalResult))
    {
        return stub.waitEvalResult;
    }

    if (ppEvalResult != nullptr)
    {
        *ppEvalResult = stub.pEvalResult;
        if (stub.pEvalResult != nullptr)
        {
            stub.pEvalResult->AddRef();
        }
    }

    return S_OK;
}

} // namespace DNCDbg::EvalWaiter

// -----------------------------------------------------------------------------
// Test doubles of the evaluation value helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalValueHelpers
{

using EvalExecTestUtil::EvalExecStub;
using EvalExecTestUtil::GetStub;

// Records the value and reports the configured dereferenced and unboxed value. Like the real helper, the outputs are
// reset before the value is read, so a failed call reports no value.
HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull)
{
    EvalExecStub &stub = GetStub();
    stub.dereferenceRequests.push_back(EvalExecStub::DereferenceRequest{pValue, pIsNull != nullptr});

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

    *ppOutputValue = stub.pDereferencedValue;
    if (stub.pDereferencedValue != nullptr)
    {
        stub.pDereferencedValue->AddRef();
    }

    return S_OK;
}

} // namespace DNCDbg::EvalValueHelpers

// -----------------------------------------------------------------------------
// Test doubles of the evaluation metadata helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalMetadataHelpers
{

using EvalExecTestUtil::EvalExecStub;
using EvalExecTestUtil::GetStub;

// Records the type and appends the configured type parameters to the list of the caller, the same way as the real
// helper appends the type parameters that it enumerates.
void EnumerateTypeParameters(ICorDebugType *pType, std::vector<ToRelease<ICorDebugType>> &trTypeParams)
{
    EvalExecStub &stub = GetStub();
    stub.enumerateTypeParametersRequests.push_back(pType);

    for (ICorDebugType *pTypeParam : stub.typeParameters)
    {
        pTypeParam->AddRef();
        trTypeParams.emplace_back(pTypeParam);
    }
}

// Records the request and reports the configured function of the module.
HRESULT FindFunctionInModule(ICorDebugThread *pThread, const std::string &moduleFileName, const WSTRING &typeName,
                             const WSTRING &methodName, ICorDebugFunction **ppFunction)
{
    EvalExecStub &stub = GetStub();
    stub.findFunctionRequests.push_back(
        EvalExecStub::FindFunctionRequest{pThread, moduleFileName, typeName, methodName});

    if (ppFunction == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppFunction = nullptr;
    if (FAILED(stub.findFunctionResult))
    {
        return stub.findFunctionResult;
    }

    *ppFunction = stub.pFoundFunction;
    if (stub.pFoundFunction != nullptr)
    {
        stub.pFoundFunction->AddRef();
    }

    return S_OK;
}

// Records the request and reports the configured type for the identifiers. Like the real helper, the found type
// advances the next identifier of the caller past the identifiers it resolved.
// NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
HRESULT FindType(std::vector<std::string> &identifiers, int &nextIdentifier, ICorDebugThread *pThread,
                 ICorDebugModule *pModule, const PDB::ImportsAndAliases &pdbImports, ICorDebugType **ppType)
{
    EvalExecStub &stub = GetStub();
    stub.findTypeRequests.push_back(
        EvalExecStub::FindTypeRequest{identifiers, nextIdentifier, pThread, pModule, pdbImports.empty()});

    if (ppType == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppType = nullptr;
    if (FAILED(stub.findTypeResult))
    {
        return stub.findTypeResult;
    }

    nextIdentifier += static_cast<int>(identifiers.size());

    *ppType = stub.pFoundType;
    if (stub.pFoundType != nullptr)
    {
        stub.pFoundType->AddRef();
    }

    return S_OK;
}

} // namespace DNCDbg::EvalMetadataHelpers

// -----------------------------------------------------------------------------
// Test doubles of the metadata helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::MetadataHelpers
{

using EvalExecTestUtil::EvalExecStub;
using EvalExecTestUtil::GetStub;

// Records the metadata type name and the generic type arguments of the caller, and reports the configured display
// name. Like the real helper, the generic type arguments are consumed from the span of the caller.
std::string ConvertMetadataToDisplayName(std::string_view metadataName, gsl::span<std::string> *pArgs)
{
    EvalExecStub &stub = GetStub();

    EvalExecStub::ConvertMetadataNameRequest request;
    request.metadataName = std::string(metadataName);
    request.hasArgs = (pArgs != nullptr);
    if (pArgs != nullptr)
    {
        for (const std::string &arg : *pArgs)
        {
            request.args.push_back(arg);
        }
        *pArgs = gsl::span<std::string>{};
    }
    stub.convertMetadataNameRequests.push_back(std::move(request));

    return stub.convertedDisplayName;
}

// Records the metadata type name and reports the configured total generic arity of the type, or zero for a type
// without generic parameters.
uint32_t ParseTotalGenericArity(std::string_view metadataTypeName)
{
    EvalExecStub &stub = GetStub();
    stub.parseTotalGenericArityRequests.emplace_back(metadataTypeName);

    const auto findIt = stub.genericArities.find(std::string(metadataTypeName));
    if (findIt == stub.genericArities.cend())
    {
        return 0;
    }

    return findIt->second;
}

// Records the display type name and reports the configured identifiers of the name.
// NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
std::vector<std::string> SplitFQDisplayTypeName(std::string_view displayTypeName, std::vector<int> *pRanks)
{
    EvalExecStub &stub = GetStub();
    stub.splitTypeNameRequests.push_back(
        EvalExecStub::SplitTypeNameRequest{std::string(displayTypeName), pRanks != nullptr});

    return stub.splitTypeName;
}

} // namespace DNCDbg::MetadataHelpers

// -----------------------------------------------------------------------------
// Test doubles of the modules layer
// -----------------------------------------------------------------------------

namespace DNCDbg::Modules
{

using EvalExecTestUtil::EvalExecStub;
using EvalExecTestUtil::GetStub;

// Offers the configured modules to the callback one by one, the same way as the real layer walks the modules of the
// application domain: the walk stops when the callback fails or reports S_CAN_EXIT, and only a failed callback fails
// the walk.
HRESULT ForEachModule(ICorDebugThread *pThread, ModuleCallback cb)
{
    EvalExecStub &stub = GetStub();

    EvalExecStub::ForEachModuleRequest request;
    request.pThread = pThread;

    for (ICorDebugModule *pModule : stub.modules)
    {
        ++request.callbackCalls;
        const HRESULT hrCallback = cb(pModule);
        if (FAILED(hrCallback))
        {
            request.callbackResult = hrCallback;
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

} // namespace DNCDbg::Modules

// -----------------------------------------------------------------------------
// Test doubles of the walkers
// -----------------------------------------------------------------------------

namespace DNCDbg::Walkers
{

using EvalExecTestUtil::EvalExecStub;
using EvalExecTestUtil::GetStub;

// Offers the configured methods of the type to the callback one by one, the same way as the real walker offers the
// methods that it walks: the walk stops when the callback fails or reports S_CAN_EXIT, and only a failed callback
// fails the walk. The getFunction callback of the walk reports the function of the method that the walk offers.
HRESULT WalkMethods(ICorDebugType *pInputType, bool walkBaseType, ICorDebugType **ppResultType,
                    const WalkMethodsCallback &cb)
{
    EvalExecStub &stub = GetStub();

    EvalExecStub::WalkMethodsRequest request;
    request.pInputType = pInputType;
    request.walkBaseType = walkBaseType;
    request.receivesResultType = (ppResultType != nullptr);

    if (FAILED(stub.walkMethodsResult))
    {
        stub.walkMethodsRequests.push_back(request);
        return stub.walkMethodsResult;
    }

    for (const EvalExecStub::WalkMethod &method : stub.walkMethods)
    {
        ++request.offeredMethods;

        ReturnElementType returnElementType;
        std::vector<SigElementType> methodArgs(method.argCount);
        const auto getFunction = [&method](ICorDebugFunction **ppFunction) -> HRESULT
        {
            if (ppFunction == nullptr)
            {
                return E_INVALIDARG;
            }

            *ppFunction = nullptr;
            if (method.pFunction == nullptr)
            {
                return E_FAIL;
            }

            method.pFunction->AddRef();
            *ppFunction = method.pFunction;
            return S_OK;
        };

        const HRESULT hr = cb(method.isStatic, method.methodName, returnElementType, methodArgs,
                              method.genericParamCount, getFunction);
        if (FAILED(hr))
        {
            stub.walkMethodsRequests.push_back(request);
            return hr;
        }
        if (hr == S_CAN_EXIT)
        {
            // Like the real walker, the type whose method stopped the walk is reported to the caller that asked for
            // the type.
            if (ppResultType != nullptr)
            {
                pInputType->AddRef();
                *ppResultType = pInputType;
            }
            break;
        }
    }

    stub.walkMethodsRequests.push_back(request);
    return S_OK;
}

} // namespace DNCDbg::Walkers

// -----------------------------------------------------------------------------
// Test doubles of the system types layer
// -----------------------------------------------------------------------------

namespace DNCDbg::SystemTypes
{

using EvalExecTestUtil::EvalExecStub;
using EvalExecTestUtil::GetStub;

// Reports the configured class of System.String or System.Array. The eval exec helpers request only these two system
// types, so the double fails a request for any other system type.
HRESULT GetClass(SystemType systemType, ICorDebugClass **ppClass)
{
    EvalExecStub &stub = GetStub();

    if (ppClass == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppClass = nullptr;

    ICorDebugClass *pClass = nullptr;
    if (systemType == SystemType::String)
    {
        pClass = stub.pStringClass;
    }
    else if (systemType == SystemType::Array)
    {
        pClass = stub.pArrayClass;
    }

    if (pClass == nullptr)
    {
        return E_FAIL;
    }

    pClass->AddRef();
    *ppClass = pClass;
    return S_OK;
}

} // namespace DNCDbg::SystemTypes

// -----------------------------------------------------------------------------
// Test doubles of the primitive types layer
// -----------------------------------------------------------------------------

namespace DNCDbg::PrimitiveTypes
{

using EvalExecTestUtil::EvalExecStub;
using EvalExecTestUtil::GetStub;

// Records the request and reports the configured primitive value.
HRESULT CreateICorValue(ICorDebugThread *pThread, CorElementType elemType, void *pValueData, ICorDebugValue **ppValue)
{
    EvalExecStub &stub = GetStub();
    stub.primitiveRequests.push_back(EvalExecStub::PrimitiveRequest{pThread, elemType, pValueData});

    if (ppValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppValue = nullptr;
    if (FAILED(stub.primitiveResult))
    {
        return stub.primitiveResult;
    }

    *ppValue = stub.pPrimitiveValue;
    if (stub.pPrimitiveValue != nullptr)
    {
        stub.pPrimitiveValue->AddRef();
    }

    return S_OK;
}

} // namespace DNCDbg::PrimitiveTypes

// -----------------------------------------------------------------------------
// Test doubles of the value printer
// -----------------------------------------------------------------------------

namespace DNCDbg
{

using EvalExecTestUtil::EvalExecStub;
using EvalExecTestUtil::GetStub;

// Records the value and reports the configured text of the string value.
HRESULT PrintStringValue(ICorDebugValue *pValue, std::string &output)
{
    EvalExecStub &stub = GetStub();
    stub.printStringRequests.push_back(pValue);

    if (FAILED(stub.printStringResult))
    {
        return stub.printStringResult;
    }

    output = stub.printedString;
    return S_OK;
}

} // namespace DNCDbg
