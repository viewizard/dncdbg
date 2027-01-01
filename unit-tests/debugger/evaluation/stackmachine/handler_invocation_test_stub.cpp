// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the method invocation and object creation handler tests
// (src/debugger/evaluation/stackmachine/handler_invocation.cpp).
//
// The invocation handler takes the argument values and the entry that the call is bound to from the evaluation stack
// through the stack machine helpers, dereferences and unboxes the arguments through the evaluation value helpers,
// reads the argument data of the arguments and the element type or the exact type of the values through the metadata
// and the evaluation metadata helpers, collects the imports and the aliases of the current frame through the
// evaluation debug info helpers, resolves the identifiers of the call target through the eval resolver, boxes a
// value of a built-in value type through the system types layer and the evaluation exec helpers, walks the methods of
// the target type and of the extension methods through the walkers, and calls the found method or constructor
// through the evaluation exec helpers.
//
// The doubles below replace those layers: they record the calls of the handler in InvocationStub (see
// handler_invocation_test_util.h) and return the results stored there, so a test configures the values and the types
// of the stack entries, the resolution results of the identifier lists, the methods that the walks offer and the
// results of the calls, and checks which layers the handler called, with which arguments and in which order. The
// values and the exact types of the debuggee are served by the doubles of handler_invocation_test_util.h and the
// types, the functions and the threads by the doubles of unit-tests/metadata/helpers_test_util.h.
//
// The layers that are doubled below are doubled by the other test suites as well, so the invocation handler and the
// doubles below are compiled with the names renamed for the invocation handler tests (see unit-tests/CMakeLists.txt),
// which lets the real handler and these doubles be linked into the test executable together with the doubles of the
// other test suites. The walkers are not renamed: the stack entries that the handler and the tests share hold the
// setter data of the walkers, so the setter data type must stay the same in every translation unit of these tests,
// the same way as in the element access handler tests. The metadata helpers (MetadataHelpers) are not renamed
// either: the name helpers that the handler calls are the real ones.

#include "debugger/evaluation/evalhelpers/debuginfo.h"
#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/evalresolver.h"
#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/stackmachine/internal_helpers.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "unit-tests/debugger/evaluation/stackmachine/handler_invocation_test_util.h"
#include "utils/hresult.h"
#include <cstdint>
#include <list>
#include <string>
#include <utility>
#include <vector>

namespace InvocationTestUtil
{

InvocationStub &GetStub()
{
    static InvocationStub stub;
    return stub;
}

// Joins the identifiers with '.', which is the key that the tests use to configure the results of the resolver for an
// identifier list, and the key that the doubles below look the configured values and types of the stack entries up
// with.
std::string JoinIdentifiers(const std::vector<std::string> &identifiers)
{
    std::string key;
    for (const std::string &identifier : identifiers)
    {
        if (!key.empty())
        {
            key.push_back('.');
        }
        key += identifier;
    }

    return key;
}

} // namespace InvocationTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the stack machine helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalStackMachine
{

using InvocationTestUtil::GetStub;
using InvocationTestUtil::InvocationStub;
using InvocationTestUtil::JoinIdentifiers;

// Records the request and reports the value of the front stack entry. The value is looked up by the identifiers of
// the entry, joined with '.', and a stack entry that holds no identifier (a literal or the result of an expression)
// reports the value of the entry itself. A request without a configured value fails, the same way as the resolver
// fails a name that the debuggee does not declare, and a failed request writes the configured message into the
// output.
HRESULT GetFrontStackEntryValue(std::list<EvalStackEntry> &evalStack, const EvalData & /*ed*/,
                                ICorDebugValue **ppResultValue,
                                // NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
                                std::unique_ptr<Walkers::SetterData> *pResultSetterData, std::string &output)
{
    InvocationStub &stub = GetStub();
    const EvalStackEntry &entry = evalStack.front();
    const std::string identifier = JoinIdentifiers(entry.identifiers);

    InvocationStub::FrontValueRequest request;
    request.identifier = identifier;
    request.stackSize = evalStack.size();
    request.receivesSetterData = pResultSetterData != nullptr;
    stub.frontValueRequests.push_back(std::move(request));

    if (ppResultValue != nullptr)
    {
        *ppResultValue = nullptr;
    }

    const auto findIt = stub.frontValues.find(identifier);
    if (findIt == stub.frontValues.cend())
    {
        // The entry of a literal or of the result of an expression holds its value, so the value is reported without
        // any identifier lookup.
        if (entry.trValue != nullptr)
        {
            if (ppResultValue != nullptr)
            {
                entry.trValue->AddRef();
                *ppResultValue = entry.trValue.GetPtr();
            }

            return S_OK;
        }

        if (!stub.frontValueMessage.empty())
        {
            output = stub.frontValueMessage;
        }

        return E_FAIL;
    }

    const InvocationStub::FrontValue &frontValue = findIt->second;
    if (FAILED(frontValue.hr))
    {
        if (!stub.frontValueMessage.empty())
        {
            output = stub.frontValueMessage;
        }

        return frontValue.hr;
    }

    if (ppResultValue != nullptr && frontValue.pValue != nullptr)
    {
        frontValue.pValue->AddRef();
        *ppResultValue = frontValue.pValue;
    }

    return S_OK;
}

// Records the request and reports the type of the front stack entry. The type is looked up by the identifiers of the
// entry, joined with '.'. A request without a configured type fails, the same way as the resolver fails to resolve a
// name that the debuggee does not declare, and a failed request writes the configured message into the output.
HRESULT GetFrontStackEntryType(std::list<EvalStackEntry> &evalStack, const EvalData & /*ed*/,
                               ICorDebugType **ppResultType, std::string &output)
{
    InvocationStub &stub = GetStub();
    const std::string identifier = JoinIdentifiers(evalStack.front().identifiers);

    InvocationStub::FrontTypeRequest request;
    request.identifier = identifier;
    request.stackSize = evalStack.size();
    stub.frontTypeRequests.push_back(std::move(request));

    if (ppResultType == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppResultType = nullptr;

    const auto findIt = stub.frontTypes.find(identifier);
    if (findIt == stub.frontTypes.cend())
    {
        if (!stub.frontTypeMessage.empty())
        {
            output = stub.frontTypeMessage;
        }

        return E_FAIL;
    }

    const InvocationStub::FrontType &frontType = findIt->second;
    if (FAILED(frontType.hr))
    {
        if (!stub.frontTypeMessage.empty())
        {
            output = stub.frontTypeMessage;
        }

        return frontType.hr;
    }

    if (frontType.pType != nullptr)
    {
        frontType.pType->AddRef();
        *ppResultType = frontType.pType;
    }

    return S_OK;
}

// Records the request and reports the configured argument data of the value. A call for a value without configured
// argument data fails, the same way as the metadata lookup of a type without a name fails.
HRESULT GetArgData(ICorDebugValue *pTypeValue, std::string &metadataTypeName, CorElementType &elemType)
{
    InvocationStub &stub = GetStub();
    stub.argDataRequests.push_back(pTypeValue);

    const auto findIt = stub.argData.find(pTypeValue);
    if (findIt == stub.argData.cend())
    {
        return E_FAIL;
    }

    const InvocationStub::ArgData &argData = findIt->second;
    if (FAILED(argData.hr))
    {
        return argData.hr;
    }

    metadataTypeName = argData.metadataTypeName;
    elemType = argData.elemType;
    return S_OK;
}

} // namespace DNCDbg::EvalStackMachine

// -----------------------------------------------------------------------------
// Test doubles of the evaluation value helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalValueHelpers
{

using InvocationTestUtil::GetStub;
using InvocationTestUtil::InvocationStub;

// Records the request, resets the outputs and reports the configured value of the dereferenced value. A call for a
// value without a configured dereference fails, the same way as the walk of a value that the debuggee cannot read
// fails.
HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull)
{
    InvocationStub &stub = GetStub();
    stub.dereferenceRequests.push_back(pValue);

    if (ppOutputValue != nullptr)
    {
        *ppOutputValue = nullptr;
    }

    if (pIsNull != nullptr)
    {
        *pIsNull = FALSE;
    }

    const auto findIt = stub.dereferences.find(pValue);
    if (findIt == stub.dereferences.cend())
    {
        return E_FAIL;
    }

    const InvocationStub::Dereference &dereference = findIt->second;
    if (FAILED(dereference.hr))
    {
        return dereference.hr;
    }

    if (ppOutputValue != nullptr && dereference.pValue != nullptr)
    {
        dereference.pValue->AddRef();
        *ppOutputValue = dereference.pValue;
    }

    return S_OK;
}

} // namespace DNCDbg::EvalValueHelpers

// -----------------------------------------------------------------------------
// Test doubles of the evaluation debug info helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalDebugInfoHelpers
{

using InvocationTestUtil::GetStub;
using InvocationTestUtil::InvocationStub;

// Records the request and fills the collection of the caller with the configured imports and aliases, the same way
// as the real helper clears and fills the collection that it is given.
void GetImportsAndAliases(ICorDebugThread * /*pThread*/, FrameLevel frameLevel, PDB::ImportsAndAliases &pdbImports)
{
    InvocationStub &stub = GetStub();
    stub.importsRequests.push_back(frameLevel);

    pdbImports = stub.imports;
}

} // namespace DNCDbg::EvalDebugInfoHelpers

// -----------------------------------------------------------------------------
// Test doubles of the evaluation metadata helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalMetadataHelpers
{

using InvocationTestUtil::GetStub;
using InvocationTestUtil::InvocationStub;

// Records the request and reports the configured display type name and the "have this" flag of the current frame.
HRESULT GetFQDisplayTypeName(ICorDebugThread *pThread, FrameLevel frameLevel, std::string &displayTypeName,
                             bool &haveThis)
{
    InvocationStub &stub = GetStub();

    InvocationStub::EnclosingTypeRequest request;
    request.pThread = pThread;
    request.frameLevel = frameLevel;
    stub.enclosingTypeRequests.push_back(request);

    if (FAILED(stub.getFQDisplayTypeNameResult))
    {
        return stub.getFQDisplayTypeNameResult;
    }

    displayTypeName = stub.enclosingDisplayTypeName;
    haveThis = stub.enclosingHaveThis;
    return S_OK;
}

// Records the display type name and reports the configured element type of the type. A display type name without a
// configured element type is reported as a class named by the display type name, the same way as the real helper
// keeps the name of a type that it cannot resolve.
SigElementType GetSigElementTypeByDisplayTypeName(ICorDebugThread * /*pThread*/, const std::string &displayTypeName,
                                                  const PDB::ImportsAndAliases & /*pdbImports*/)
{
    InvocationStub &stub = GetStub();
    stub.sigElementTypeRequests.push_back(displayTypeName);

    const auto findIt = stub.sigElementTypes.find(displayTypeName);
    if (findIt == stub.sigElementTypes.cend())
    {
        return {ELEMENT_TYPE_CLASS, displayTypeName};
    }

    return findIt->second;
}

// Records the type and appends the configured type parameters to the list of the caller, the same way as the real
// helper appends the type parameters that it enumerates.
void EnumerateTypeParameters(ICorDebugType *pType, std::vector<ToRelease<ICorDebugType>> &trTypeParams)
{
    InvocationStub &stub = GetStub();
    stub.enumerateTypeParametersRequests.push_back(pType);

    for (ICorDebugType *pTypeParam : stub.typeParameters)
    {
        pTypeParam->AddRef();
        trTypeParams.emplace_back(pTypeParam);
    }
}

} // namespace DNCDbg::EvalMetadataHelpers

// -----------------------------------------------------------------------------
// Test doubles of the eval resolver
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalResolver
{

using InvocationTestUtil::GetStub;
using InvocationTestUtil::InvocationStub;
using InvocationTestUtil::JoinIdentifiers;

// Records the request, resets the outputs and reports the configured value or type of the identifier list. A list
// without a configured resolution fails, the same way as the resolver fails a name that the debuggee does not
// declare. Unlike the real resolver, the double does not modify the list of the identifiers.
HRESULT ResolveIdentifiers(ICorDebugThread * /*pThread*/, FrameLevel /*frameLevel*/, ICorDebugValue *pForcedThisValue,
                           Walkers::SetterData * /*pInputSetterData*/,
                           // NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
                           std::vector<std::string> &identifiers, FormatSpecifier specifier,
                           ICorDebugValue **ppResultValue, std::string * /*pRealDisplayTypeName*/,
                           std::unique_ptr<Walkers::SetterData> * /*pResultSetterData*/, ICorDebugType **ppResultType)
{
    InvocationStub &stub = GetStub();

    InvocationStub::ResolveRequest request;
    request.identifiers = identifiers;
    request.pForcedThisValue = pForcedThisValue;
    request.specifier = specifier;
    request.receivesValue = (ppResultValue != nullptr);
    request.receivesType = (ppResultType != nullptr);
    stub.resolveRequests.push_back(std::move(request));

    if (ppResultValue != nullptr)
    {
        *ppResultValue = nullptr;
    }

    if (ppResultType != nullptr)
    {
        *ppResultType = nullptr;
    }

    const auto findIt = stub.resolutions.find(JoinIdentifiers(identifiers));
    if (findIt == stub.resolutions.cend())
    {
        return E_FAIL;
    }

    const InvocationStub::Resolution &resolution = findIt->second;
    if (FAILED(resolution.hr))
    {
        return resolution.hr;
    }

    if (ppResultValue != nullptr && resolution.pValue != nullptr)
    {
        resolution.pValue->AddRef();
        *ppResultValue = resolution.pValue;
    }

    if (ppResultType != nullptr && resolution.pType != nullptr)
    {
        resolution.pType->AddRef();
        *ppResultType = resolution.pType;
    }

    return S_OK;
}

} // namespace DNCDbg::EvalResolver

// -----------------------------------------------------------------------------
// Test doubles of the walkers
// -----------------------------------------------------------------------------

namespace DNCDbg::Walkers
{

using InvocationTestUtil::GetStub;
using InvocationTestUtil::InvocationStub;

// Offers the configured methods to the callback one by one. The double stops the walk when the callback returns
// S_CAN_EXIT and reports success in that case, the same way as the real walker stops on the fast exit of its loop.
// Only a failed callback fails the walk, and a failed result of the stub fails the walk before the first method is
// offered. The type of the matched method is reported to the caller that asked for the type.
HRESULT WalkMethods(ICorDebugType *pInputType, bool walkBaseType, ICorDebugType **ppResultType,
                    const WalkMethodsCallback &cb)
{
    InvocationStub &stub = GetStub();

    InvocationStub::WalkMethodsRequest request;
    request.pInputType = pInputType;
    request.walkBaseType = walkBaseType;
    request.receivesResultType = (ppResultType != nullptr);

    if (FAILED(stub.walkMethodsResult))
    {
        stub.walkMethodsRequests.push_back(request);
        return stub.walkMethodsResult;
    }

    for (const InvocationStub::Method &method : stub.methods)
    {
        ++request.callbackCalls;

        const auto getFunction = [&method, &request](ICorDebugFunction **ppFunction) -> HRESULT
        {
            ++request.getFunctionCalls;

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

        // The callback takes the arguments of the signature by non-const reference (the handler replaces the generic
        // parameters of the signature with the arguments of the call), so the double passes a copy of the configured
        // arguments, which keeps the configured methods intact for the later calls.
        std::vector<SigElementType> methodArgs = method.methodArgs;
        ReturnElementType returnElementType;
        const HRESULT hrCallback = cb(method.isStatic, method.methodName, returnElementType, methodArgs,
                                      method.genericParamCount, getFunction);
        if (FAILED(hrCallback))
        {
            stub.walkMethodsRequests.push_back(request);
            return hrCallback;
        }

        if (hrCallback == S_CAN_EXIT)
        {
            if (ppResultType != nullptr)
            {
                ICorDebugType *pResultType = stub.pWalkResultType != nullptr ? stub.pWalkResultType : pInputType;
                pResultType->AddRef();
                *ppResultType = pResultType;
            }

            break;
        }
    }

    stub.walkMethodsRequests.push_back(request);
    return S_OK;
}

// Offers the configured extension methods to the callback one by one, the same way as the double of WalkMethods()
// offers the methods of a type.
HRESULT WalkExtensionMethods(ICorDebugType *pInputType, CorElementType elemType, const WalkMethodsCallback &cb)
{
    InvocationStub &stub = GetStub();

    InvocationStub::WalkExtensionMethodsRequest request;
    request.pInputType = pInputType;
    request.elemType = elemType;

    if (FAILED(stub.walkExtensionMethodsResult))
    {
        stub.walkExtensionMethodsRequests.push_back(request);
        return stub.walkExtensionMethodsResult;
    }

    for (const InvocationStub::Method &method : stub.extensionMethods)
    {
        ++request.callbackCalls;

        const auto getFunction = [&method, &request](ICorDebugFunction **ppFunction) -> HRESULT
        {
            ++request.getFunctionCalls;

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

        // See WalkMethods(): the callback receives a copy of the configured arguments, since it modifies them.
        std::vector<SigElementType> methodArgs = method.methodArgs;
        ReturnElementType returnElementType;
        const HRESULT hrCallback = cb(method.isStatic, method.methodName, returnElementType, methodArgs,
                                      method.genericParamCount, getFunction);
        if (FAILED(hrCallback))
        {
            stub.walkExtensionMethodsRequests.push_back(request);
            return hrCallback;
        }

        if (hrCallback == S_CAN_EXIT)
        {
            break;
        }
    }

    stub.walkExtensionMethodsRequests.push_back(request);
    return S_OK;
}

} // namespace DNCDbg::Walkers

// -----------------------------------------------------------------------------
// Test doubles of the system types layer
// -----------------------------------------------------------------------------

namespace DNCDbg::SystemTypes
{

using InvocationTestUtil::GetStub;
using InvocationTestUtil::InvocationStub;

// Records the request and reports the configured class of the system type. A system type without a configured class
// fails the request, the same way as the real layer fails a request for a system type that the debuggee does not
// declare.
HRESULT GetClass(SystemType systemType, ICorDebugClass **ppClass)
{
    InvocationStub &stub = GetStub();
    stub.systemClassRequests.push_back(systemType);

    if (ppClass == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppClass = nullptr;

    const auto findIt = stub.systemClasses.find(systemType);
    if (findIt == stub.systemClasses.cend() || findIt->second == nullptr)
    {
        return E_FAIL;
    }

    findIt->second->AddRef();
    *ppClass = findIt->second;
    return S_OK;
}

// Records the request and reports the configured class of the built-in element type. An element type without a
// configured class fails the request, the same way as the real layer rejects an element type that has no system type
// counterpart.
HRESULT GetClass(CorElementType elemType, ICorDebugClass **ppClass)
{
    InvocationStub &stub = GetStub();
    stub.elementClassRequests.push_back(elemType);

    if (ppClass == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppClass = nullptr;

    const auto findIt = stub.elementClasses.find(elemType);
    if (findIt == stub.elementClasses.cend() || findIt->second == nullptr)
    {
        return E_FAIL;
    }

    findIt->second->AddRef();
    *ppClass = findIt->second;
    return S_OK;
}

} // namespace DNCDbg::SystemTypes

// -----------------------------------------------------------------------------
// Test doubles of the evaluation exec helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalExec
{

using InvocationTestUtil::GetStub;
using InvocationTestUtil::InvocationStub;

// Records the call, resets the output and reports the configured result of the method call. A call without a
// configured result reports no value, the same way as a call of a method without a result value.
HRESULT CallFunction(ICorDebugThread *pThread, ICorDebugFunction *pFunc, ICorDebugType *pArgType,
                     // NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
                     std::vector<ToRelease<ICorDebugType>> *pTrMethodGenericTypes, ICorDebugValue **ppArgsValue,
                     uint32_t argsValueCount, FormatSpecifier specifier, ICorDebugValue **ppEvalResult)
{
    InvocationStub &stub = GetStub();

    InvocationStub::CallFunctionRequest request;
    request.pThread = pThread;
    request.pFunction = pFunc;
    request.pArgType = pArgType;
    request.hasMethodGenericTypes = (pTrMethodGenericTypes != nullptr);
    if (pTrMethodGenericTypes != nullptr)
    {
        for (const ToRelease<ICorDebugType> &trType : *pTrMethodGenericTypes)
        {
            request.methodGenericTypes.push_back(trType.GetPtr());
        }
    }
    request.argsValueCount = argsValueCount;
    request.argValues.reserve(argsValueCount);
    for (uint32_t i = 0; i < argsValueCount; ++i)
    {
        request.argValues.push_back(ppArgsValue != nullptr ? ppArgsValue[i] : nullptr);
    }
    request.specifier = specifier;
    stub.callFunctionRequests.push_back(std::move(request));

    if (ppEvalResult != nullptr)
    {
        *ppEvalResult = nullptr;
    }

    // Any result other than S_OK is reported to the caller without a value: a method without a result value is reported
    // with a success code that is not S_OK (CORDBG_S_FUNC_EVAL_HAS_NO_RESULT), and a failed call with a failure code.
    if (stub.callFunctionResult != S_OK)
    {
        return stub.callFunctionResult;
    }

    if (ppEvalResult != nullptr && stub.pCallResult != nullptr)
    {
        stub.pCallResult->AddRef();
        *ppEvalResult = stub.pCallResult;
    }

    return S_OK;
}

// Records the call, resets the output and reports the configured created value. The value data of the request is
// copied only when the test configures its size (see InvocationStub::valueDataSize).
// NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
HRESULT CreateValueType(ICorDebugThread *pThread, ICorDebugClass *pValueTypeClass, void *pValueData,
                        ICorDebugValue **ppValue)
{
    InvocationStub &stub = GetStub();

    InvocationStub::CreateValueTypeRequest request;
    request.pThread = pThread;
    request.pClass = pValueTypeClass;
    request.hasValueData = (pValueData != nullptr);
    if (pValueData != nullptr && stub.valueDataSize > 0)
    {
        const auto *pData = static_cast<const uint8_t *>(pValueData);
        request.valueData.assign(pData, pData + stub.valueDataSize);
    }
    stub.createValueTypeRequests.push_back(std::move(request));

    if (ppValue != nullptr)
    {
        *ppValue = nullptr;
    }

    if (FAILED(stub.createValueTypeResult))
    {
        return stub.createValueTypeResult;
    }

    if (ppValue != nullptr && stub.pCreatedValue != nullptr)
    {
        stub.pCreatedValue->AddRef();
        *ppValue = stub.pCreatedValue;
    }

    return S_OK;
}

// Records the call, resets the output and reports the configured created object. The type arguments of the
// constructed type are reported as they were passed, since the real helper keeps them for the duration of the call
// and never consumes them.
HRESULT CallConstructor(ICorDebugThread *pThread, ICorDebugFunction *pConstrFunc,
                        // NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
                        std::vector<ToRelease<ICorDebugType>> &trTypeParams, ICorDebugValue **ppArgsValue,
                        uint32_t argsValueCount, ICorDebugValue **ppEvalResult)
{
    InvocationStub &stub = GetStub();

    InvocationStub::CallConstructorRequest request;
    request.pThread = pThread;
    request.pFunction = pConstrFunc;
    request.hasTypeParams = !trTypeParams.empty();
    for (const ToRelease<ICorDebugType> &trType : trTypeParams)
    {
        request.typeParams.push_back(trType.GetPtr());
    }
    request.argsValueCount = argsValueCount;
    request.argValues.reserve(argsValueCount);
    for (uint32_t i = 0; i < argsValueCount; ++i)
    {
        request.argValues.push_back(ppArgsValue != nullptr ? ppArgsValue[i] : nullptr);
    }
    stub.callConstructorRequests.push_back(std::move(request));

    if (ppEvalResult != nullptr)
    {
        *ppEvalResult = nullptr;
    }

    if (FAILED(stub.callConstructorResult))
    {
        return stub.callConstructorResult;
    }

    if (ppEvalResult != nullptr && stub.pConstructorResult != nullptr)
    {
        stub.pConstructorResult->AddRef();
        *ppEvalResult = stub.pConstructorResult;
    }

    return S_OK;
}

} // namespace DNCDbg::EvalExec
