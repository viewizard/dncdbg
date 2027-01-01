// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the member walker tests (src/debugger/evaluation/walkers/walker_members.cpp).
//
// The member walkers read the members of the debuggee from the metadata of the types, read the values of the
// members through the managed debugging API and the evaluation value helpers, create the values of literal and
// default fields through the eval exec helpers, ask the type proxy helpers for the proxy value of a type, take the
// frame of the stopped thread through the frames layer, resolve the class of System.Array through the system types
// layer and recreate primitive values through the primitive types layer. The doubles below replace those helpers:
// they record the calls of the walkers in WalkerMembersStub (see walker_members_test_util.h) and return the results
// stored there, so a test configures the results it needs and checks which helpers the walkers called, with which
// arguments and in which order. The metadata and the managed debugging API of the debuggee are served by the
// doubles that the member walker test uses directly.
//
// The helpers that are doubled below are doubled by the other test suites as well, so the member walker and the
// doubles below are compiled with the names renamed for the member walker tests (see unit-tests/CMakeLists.txt),
// which lets the real member walker and these doubles be linked into the test executable together with the doubles
// of the other test suites.

#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "debugger/evaluation/evalhelpers/typeproxy.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/primitivetypes/types.h"
#include "debugger/frames.h" // NOLINT(misc-include-cleaner)
#include "unit-tests/debugger/evaluation/walkers/walker_members_test_util.h"
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>
#include <utility>

namespace WalkerMembersTestUtil
{

WalkerMembersStub &GetStub()
{
    static WalkerMembersStub stub;
    return stub;
}

} // namespace WalkerMembersTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the frames layer
// -----------------------------------------------------------------------------

namespace DNCDbg
{

using WalkerMembersTestUtil::GetStub;
using WalkerMembersTestUtil::WalkerMembersStub;

// Records the thread and the frame level of the request and reports the configured frame. Like the frames layer, a
// request without a configured frame succeeds with a null frame, which the walkers treat as a failed lookup.
HRESULT GetFrameAt(ICorDebugThread *pThread, FrameLevel level, ICorDebugFrame **ppFrame)
{
    WalkerMembersStub &stub = GetStub();
    stub.getFrameAtRequests.push_back(WalkerMembersStub::GetFrameAtRequest{pThread, level});

    if (ppFrame == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppFrame = nullptr;
    if (FAILED(stub.getFrameAtResult))
    {
        return stub.getFrameAtResult;
    }

    if (stub.pFrame != nullptr)
    {
        stub.pFrame->AddRef();
        *ppFrame = stub.pFrame;
    }

    return S_OK;
}

} // namespace DNCDbg

// -----------------------------------------------------------------------------
// Test doubles of the evaluation value helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalValueHelpers
{

using WalkerMembersTestUtil::GetStub;
using WalkerMembersTestUtil::WalkerMembersStub;

// Records the value of the request and reports the configured result. Like the real helper, a value without a
// configured replacement is reported as its own dereferenced and unboxed value, and a value that the test marks as
// a null reference is reported with the null reference flag set and the reference value itself, the same way as the
// real helper reports a null reference.
HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull)
{
    WalkerMembersStub &stub = GetStub();
    stub.dereferenceRequests.push_back(pValue);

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

    const auto findIt = stub.dereferenceResults.find(pValue);
    if (findIt != stub.dereferenceResults.cend())
    {
        if (FAILED(findIt->second.result))
        {
            return findIt->second.result;
        }

        if (pIsNull != nullptr && findIt->second.isNull)
        {
            *pIsNull = TRUE;
        }

        if (findIt->second.pValue != nullptr)
        {
            findIt->second.pValue->AddRef();
            *ppOutputValue = findIt->second.pValue;
            return S_OK;
        }
    }

    if (pValue == nullptr)
    {
        return E_FAIL;
    }

    pValue->AddRef();
    *ppOutputValue = pValue;
    return S_OK;
}

// Records the value of the request and reports the configured value and the configured state of the `hasValue`
// field of System.Nullable<T>.
HRESULT GetNullableValue(ICorDebugValue *pValue, ICorDebugValue **ppValueValue, bool &hasValue)
{
    WalkerMembersStub &stub = GetStub();
    stub.getNullableValueRequests.push_back(pValue);

    hasValue = false;
    if (ppValueValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppValueValue = nullptr;
    if (FAILED(stub.getNullableValueResult))
    {
        return stub.getNullableValueResult;
    }

    hasValue = stub.nullableHasValue;
    if (stub.pNullableValue != nullptr)
    {
        stub.pNullableValue->AddRef();
        *ppValueValue = stub.pNullableValue;
    }

    return S_OK;
}

// Records the value of the request and reports whether the test marks the value as an enumeration.
bool IsEnumeration(ICorDebugValue *pInputValue)
{
    WalkerMembersStub &stub = GetStub();
    stub.isEnumerationValueRequests.push_back(pInputValue);
    return stub.isEnumerationValue;
}

// Records the type of the request and reports whether the test marks the type as an enumeration.
bool IsEnumeration(ICorDebugType *pInputType)
{
    WalkerMembersStub &stub = GetStub();
    stub.isEnumerationTypeRequests.push_back(pInputType);
    return stub.isEnumerationType;
}

} // namespace DNCDbg::EvalValueHelpers

// -----------------------------------------------------------------------------
// Test doubles of the eval exec helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalExec
{

using WalkerMembersTestUtil::GetStub;
using WalkerMembersTestUtil::WalkerMembersStub;

// Records the thread, the type and the format specifier of the request and reports the configured result.
HRESULT CallStaticConstructor(ICorDebugThread *pThread, ICorDebugType *pType, FormatSpecifier specifier)
{
    WalkerMembersStub &stub = GetStub();
    const WalkerMembersStub::CallStaticConstructorRequest request{pThread, pType, specifier};
    stub.callStaticConstructorRequests.push_back(request);
    return stub.callStaticConstructorResult;
}

// Records the call and reports the configured value of the call. A call without a configured value fails, the same
// way as a call that the debuggee cannot complete fails.
HRESULT CallFunction(ICorDebugThread *pThread, ICorDebugFunction *pFunc, ICorDebugType *pArgType,
                     std::vector<ToRelease<ICorDebugType>> * /*pTrMethodGenericTypes*/, ICorDebugValue **ppArgsValue,
                     uint32_t argsValueCount, FormatSpecifier specifier, ICorDebugValue **ppEvalResult)
{
    WalkerMembersStub &stub = GetStub();

    WalkerMembersStub::CallFunctionRequest request;
    request.pThread = pThread;
    request.pFunction = pFunc;
    request.pArgType = pArgType;
    if (ppArgsValue != nullptr && argsValueCount > 0)
    {
        std::copy_n(ppArgsValue, argsValueCount, std::back_inserter(request.argValues));
    }
    request.specifier = specifier;
    stub.callFunctionRequests.push_back(std::move(request));

    if (ppEvalResult == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppEvalResult = nullptr;
    if (FAILED(stub.callFunctionResult))
    {
        return stub.callFunctionResult;
    }

    if (stub.pCallFunctionValue == nullptr)
    {
        return E_FAIL;
    }

    stub.pCallFunctionValue->AddRef();
    *ppEvalResult = stub.pCallFunctionValue;
    return S_OK;
}

// Records the type and the raw value of the literal field and reports the configured value and display type name.
HRESULT CreateLiteralFieldValue(ICorDebugThread *pThread, const SigConstant &sigConstant, UVCP_CONSTANT pRawValue,
                                ULONG rawValueLength, ICorDebugValue **ppLiteralValue, std::string &realDisplayTypeName)
{
    WalkerMembersStub &stub = GetStub();

    WalkerMembersStub::LiteralFieldRequest request;
    request.pThread = pThread;
    request.elemType = sigConstant.elementType.elemType;
    request.metadataTypeName = sigConstant.elementType.metadataTypeName;
    request.pRawValue = pRawValue;
    request.rawValueLength = rawValueLength;
    stub.literalFieldRequests.push_back(std::move(request));

    if (ppLiteralValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppLiteralValue = nullptr;
    if (FAILED(stub.literalFieldResult))
    {
        return stub.literalFieldResult;
    }

    if (stub.pLiteralFieldValue == nullptr)
    {
        return E_FAIL;
    }

    stub.pLiteralFieldValue->AddRef();
    *ppLiteralValue = stub.pLiteralFieldValue;
    realDisplayTypeName = stub.literalDisplayTypeName;
    return S_OK;
}

// Records the type of the field and reports the configured value and display type name.
HRESULT CreateStaticFieldDefaultValue(ICorDebugThread *pThread, const SigElementType &sigElementType,
                                      ICorDebugValue **ppResultValue, std::string &realDisplayTypeName)
{
    WalkerMembersStub &stub = GetStub();

    WalkerMembersStub::StaticFieldDefaultRequest request;
    request.pThread = pThread;
    request.elemType = sigElementType.elemType;
    request.metadataTypeName = sigElementType.metadataTypeName;
    stub.staticFieldDefaultRequests.push_back(std::move(request));

    if (ppResultValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppResultValue = nullptr;
    if (FAILED(stub.staticFieldDefaultResult))
    {
        return stub.staticFieldDefaultResult;
    }

    if (stub.pStaticFieldDefaultValue == nullptr)
    {
        return E_FAIL;
    }

    stub.pStaticFieldDefaultValue->AddRef();
    *ppResultValue = stub.pStaticFieldDefaultValue;
    realDisplayTypeName = stub.staticFieldDefaultDisplayTypeName;
    return S_OK;
}

} // namespace DNCDbg::EvalExec

// -----------------------------------------------------------------------------
// Test doubles of the system types layer
// -----------------------------------------------------------------------------

namespace DNCDbg::SystemTypes
{

using WalkerMembersTestUtil::GetStub;
using WalkerMembersTestUtil::WalkerMembersStub;

// Records the system type of the request and reports the configured class.
HRESULT GetClass(SystemType systemType, ICorDebugClass **ppClass)
{
    WalkerMembersStub &stub = GetStub();
    stub.getSystemClassRequests.push_back(systemType);

    if (ppClass == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppClass = nullptr;
    if (FAILED(stub.getSystemClassResult))
    {
        return stub.getSystemClassResult;
    }

    if (stub.pSystemClass == nullptr)
    {
        return E_FAIL;
    }

    stub.pSystemClass->AddRef();
    *ppClass = stub.pSystemClass;
    return S_OK;
}

} // namespace DNCDbg::SystemTypes

// -----------------------------------------------------------------------------
// Test doubles of the type proxy helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::TypeProxy
{

using WalkerMembersTestUtil::GetStub;
using WalkerMembersTestUtil::WalkerMembersStub;

// Records the request and reports the configured proxy value. A type without a configured proxy value fails the
// request by default, the same way as a type without a DebuggerTypeProxyAttribute has no proxy.
HRESULT GetDebuggerTypeProxyValue(ICorDebugThread *pThread, ICorDebugModule *pModule, ICorDebugValue *pFrontValue,
                                  ICorDebugType *pType, mdTypeDef currentTypeDef, ICorDebugValue **ppTypeProxyValue)
{
    WalkerMembersStub &stub = GetStub();

    WalkerMembersStub::TypeProxyRequest request;
    request.pThread = pThread;
    request.pModule = pModule;
    request.pFrontValue = pFrontValue;
    request.pType = pType;
    request.currentTypeDef = currentTypeDef;
    stub.typeProxyRequests.push_back(request);

    if (ppTypeProxyValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppTypeProxyValue = nullptr;
    if (FAILED(stub.getTypeProxyResult))
    {
        return stub.getTypeProxyResult;
    }

    if (stub.pTypeProxyValue == nullptr)
    {
        return E_FAIL;
    }

    stub.pTypeProxyValue->AddRef();
    *ppTypeProxyValue = stub.pTypeProxyValue;
    return S_OK;
}

} // namespace DNCDbg::TypeProxy

// -----------------------------------------------------------------------------
// Test doubles of the primitive types layer
// -----------------------------------------------------------------------------

namespace DNCDbg::PrimitiveTypes
{

using WalkerMembersTestUtil::GetStub;
using WalkerMembersTestUtil::WalkerMembersStub;

// Records the element type and the raw bytes of the value and reports the configured primitive value.
HRESULT CreateICorValue(ICorDebugThread *pThread, CorElementType elemType, void *pValueData, ICorDebugValue **ppValue)
{
    WalkerMembersStub &stub = GetStub();

    WalkerMembersStub::PrimitiveValueRequest request;
    request.pThread = pThread;
    request.elemType = elemType;
    if (pValueData != nullptr)
    {
        // The walkers pass the bytes of a single primitive value, which is at most 64 bits wide.
        std::copy_n(static_cast<uint8_t *>(pValueData), sizeof(request.data),
                    reinterpret_cast<uint8_t *>(&request.data));
    }
    stub.primitiveValueRequests.push_back(request);

    if (ppValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppValue = nullptr;
    if (FAILED(stub.createPrimitiveValueResult))
    {
        return stub.createPrimitiveValueResult;
    }

    if (stub.pPrimitiveValue == nullptr)
    {
        return E_FAIL;
    }

    stub.pPrimitiveValue->AddRef();
    *ppValue = stub.pPrimitiveValue;
    return S_OK;
}

} // namespace DNCDbg::PrimitiveTypes
