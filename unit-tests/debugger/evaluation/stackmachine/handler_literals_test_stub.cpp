// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the literal handler tests
// (src/debugger/evaluation/stackmachine/handler_literals.cpp).
//
// The literal handlers create the values of the literals through the evaluation exec helpers and the primitive types
// layer, and read the classes of the value types (`decimal`, `nint`, `nuint`) through the system types layer. The
// doubles below replace those layers: they record the calls of the handlers in LiteralsStub (see
// handler_literals_test_util.h) and return the results stored there, so a test configures the created values, the
// classes of the types and the results of the calls, and checks which layers the handlers called, with which
// arguments and in which order.
//
// The layers that are doubled below are doubled by the other test suites as well, so the literal handlers and the
// doubles below are compiled with the names renamed for the literal handler tests (see unit-tests/CMakeLists.txt),
// which lets the real handlers and these doubles be linked into the test executable together with the doubles of the
// other test suites.
//
// The stack machine helpers are the real ones: the string literal handler restores the internal names of the
// expression with the helper of internal_helpers.cpp, which is compiled into the test executable under the namespaces
// of the stack machine helper tests. The double at the end of the file forwards the call to that function.

#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "debugger/evaluation/primitivetypes/types.h"
#include "debugger/evaluation/stackmachine/internal_helpers.h"
#include "unit-tests/debugger/evaluation/stackmachine/handler_literals_test_util.h"
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace LiteralsTestUtil
{

LiteralsStub &GetStub()
{
    static LiteralsStub stub;
    return stub;
}

} // namespace LiteralsTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the primitive types layer
// -----------------------------------------------------------------------------

namespace DNCDbg::PrimitiveTypes
{

using LiteralsTestUtil::GetStub;
using LiteralsTestUtil::LiteralsStub;

// Records the request, resets the output and reports the configured created value. The bytes of the value data are
// copied only when the test configures their size (see LiteralsStub::valueDataSize).
HRESULT CreateICorValue(ICorDebugThread *pThread, CorElementType elemType, void *pValueData, ICorDebugValue **ppValue)
{
    LiteralsStub &stub = GetStub();

    LiteralsStub::PrimitiveValueCreationRequest request;
    request.pThread = pThread;
    request.elemType = elemType;
    request.pValueData = pValueData;
    if (pValueData != nullptr && stub.valueDataSize > 0)
    {
        const auto *pData = static_cast<const uint8_t *>(pValueData);
        request.valueData.assign(pData, pData + stub.valueDataSize);
    }
    stub.createICorValueRequests.push_back(std::move(request));

    if (ppValue != nullptr)
    {
        *ppValue = nullptr;
    }

    if (FAILED(stub.createICorValueResult))
    {
        return stub.createICorValueResult;
    }

    if (ppValue != nullptr && stub.pPrimitiveValue != nullptr)
    {
        stub.pPrimitiveValue->AddRef();
        *ppValue = stub.pPrimitiveValue;
    }

    return S_OK;
}

} // namespace DNCDbg::PrimitiveTypes

// -----------------------------------------------------------------------------
// Test doubles of the evaluation exec helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalExec
{

using LiteralsTestUtil::GetStub;
using LiteralsTestUtil::LiteralsStub;

// Records the call, resets the output and reports the configured created value. The bytes of the value data are
// copied only when the test configures their size (see LiteralsStub::valueDataSize).
HRESULT CreateValueType(ICorDebugThread *pThread, ICorDebugClass *pValueTypeClass, void *pValueData,
                        ICorDebugValue **ppValue)
{
    LiteralsStub &stub = GetStub();

    LiteralsStub::ValueTypeCreationRequest request;
    request.pThread = pThread;
    request.pClass = pValueTypeClass;
    request.pValueData = pValueData;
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

    if (ppValue != nullptr && stub.pValueTypeValue != nullptr)
    {
        stub.pValueTypeValue->AddRef();
        *ppValue = stub.pValueTypeValue;
    }

    return S_OK;
}

// Records the call, resets the output and reports the configured created string.
HRESULT CreateString(ICorDebugThread *pThread, const std::string &value, ICorDebugValue **ppNewString)
{
    LiteralsStub &stub = GetStub();

    LiteralsStub::StringCreationRequest request;
    request.pThread = pThread;
    request.value = value;
    stub.createStringRequests.push_back(std::move(request));

    if (ppNewString != nullptr)
    {
        *ppNewString = nullptr;
    }

    if (FAILED(stub.createStringResult))
    {
        return stub.createStringResult;
    }

    if (ppNewString != nullptr && stub.pStringValue != nullptr)
    {
        stub.pStringValue->AddRef();
        *ppNewString = stub.pStringValue;
    }

    return S_OK;
}

// Records the call, resets the output and reports the configured created boolean value.
HRESULT CreateBooleanValue(ICorDebugThread *pThread, ICorDebugValue **ppValue, bool setToTrue)
{
    LiteralsStub &stub = GetStub();

    LiteralsStub::BooleanCreationRequest request;
    request.pThread = pThread;
    request.setToTrue = setToTrue;
    stub.createBooleanValueRequests.push_back(request);

    if (ppValue != nullptr)
    {
        *ppValue = nullptr;
    }

    if (FAILED(stub.createBooleanValueResult))
    {
        return stub.createBooleanValueResult;
    }

    if (ppValue != nullptr && stub.pBooleanValue != nullptr)
    {
        stub.pBooleanValue->AddRef();
        *ppValue = stub.pBooleanValue;
    }

    return S_OK;
}

// Records the call, resets the output and reports the configured created null value.
HRESULT CreateNullValue(ICorDebugThread *pThread, ICorDebugValue **ppValue)
{
    LiteralsStub &stub = GetStub();
    stub.createNullValueRequests.push_back(pThread);

    if (ppValue != nullptr)
    {
        *ppValue = nullptr;
    }

    if (FAILED(stub.createNullValueResult))
    {
        return stub.createNullValueResult;
    }

    if (ppValue != nullptr && stub.pNullValue != nullptr)
    {
        stub.pNullValue->AddRef();
        *ppValue = stub.pNullValue;
    }

    return S_OK;
}

} // namespace DNCDbg::EvalExec

// -----------------------------------------------------------------------------
// Test doubles of the system types layer
// -----------------------------------------------------------------------------

namespace DNCDbg::SystemTypes
{

using LiteralsTestUtil::GetStub;
using LiteralsTestUtil::LiteralsStub;

// Records the request and reports the configured class of the system type. A system type without a configured class
// fails the request, the same way as the real layer fails a request for a system type that the debuggee does not
// declare.
HRESULT GetClass(SystemType systemType, ICorDebugClass **ppClass)
{
    LiteralsStub &stub = GetStub();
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
    LiteralsStub &stub = GetStub();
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
// Test doubles of the stack machine helpers
// -----------------------------------------------------------------------------

// The real internal name replacement, which internal_helpers.cpp compiles under the stack machine namespace of the
// stack machine helper tests (see unit-tests/CMakeLists.txt). The declaration is repeated here, since the header of the
// helpers is included under the stack machine namespace of these tests.
namespace DNCDbg::EvalStackMachineInternalHelpersTest
{

void ReplaceInternalNames(std::string &expression, bool restore);

} // namespace DNCDbg::EvalStackMachineInternalHelpersTest

namespace DNCDbg::EvalStackMachine
{

// Forwards the restoration of the internal names of a string literal to the real helper, which changes the text of the
// expression in place, the same way as the handler, which these tests cover, calls that helper.
void ReplaceInternalNames(std::string &expression, bool restore)
{
    DNCDbg::EvalStackMachineInternalHelpersTest::ReplaceInternalNames(expression, restore);
}

} // namespace DNCDbg::EvalStackMachine
