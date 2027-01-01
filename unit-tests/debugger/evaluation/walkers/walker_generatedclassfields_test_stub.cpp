// Copyright (c) 2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the generated class fields walker tests
// (src/debugger/evaluation/walkers/walker_generatedclassfields.cpp).
//
// The generated class fields walker offers the fields of the compiler generated display class of a stack frame to the
// callback of the caller, reads the values of the fields through the managed debugging API and keeps the hoisted
// local fields that are in scope at the IL offset of the frame. The doubles below replace the evaluation value
// helpers that dereference the values of the display classes and the debug info layer that checks the scope of the
// hoisted local variables: they record the calls of the walker in WalkerGeneratedClassFieldsStub (see
// walker_generatedclassfields_test_util.h) and return the results stored there, so a test configures the results it
// needs and checks which helpers the walker called, with which arguments and in which order. The metadata and the
// managed debugging API of the debuggee are served by the doubles that the generated class fields walker test uses
// directly.
//
// The helpers that are doubled below are doubled by the other test suites as well, so the generated class fields
// walker and the doubles below are compiled with the names renamed for the generated class fields walker tests (see
// unit-tests/CMakeLists.txt), which lets the real walker and these doubles be linked into the test executable together
// with the doubles of the other test suites.

#include "debugger/evaluation/evalhelpers/value.h"
#include "debuginfo/debuginfo.h"
#include "unit-tests/debugger/evaluation/walkers/walker_generatedclassfields_test_util.h"

namespace WalkerGeneratedClassFieldsTestUtil
{

WalkerGeneratedClassFieldsStub &GetStub()
{
    static WalkerGeneratedClassFieldsStub stub;
    return stub;
}

} // namespace WalkerGeneratedClassFieldsTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the evaluation value helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalValueHelpers
{

using WalkerGeneratedClassFieldsTestUtil::GetStub;
using WalkerGeneratedClassFieldsTestUtil::WalkerGeneratedClassFieldsStub;

// Records the value of the request and reports the configured result. Like the real helper, a value without a
// configured replacement is reported as its own dereferenced and unboxed value, and a value that the test marks as a
// null reference is reported with the null reference flag set and the value itself, the same way as the real helper
// reports a null reference.
HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull)
{
    WalkerGeneratedClassFieldsStub &stub = GetStub();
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

} // namespace DNCDbg::EvalValueHelpers

// -----------------------------------------------------------------------------
// Test doubles of the debug info layer
// -----------------------------------------------------------------------------

namespace DNCDbg::DebugInfo
{

using WalkerGeneratedClassFieldsTestUtil::GetStub;
using WalkerGeneratedClassFieldsTestUtil::WalkerGeneratedClassFieldsStub;

// Records the module, the method, the IL offset and the hoisted local index of the request and reports whether the
// hoisted local variable is in scope: an index that the test did not configure is in scope, the same way as the debug
// info layer reports a hoisted local variable whose scope it cannot read.
bool IsHoistedLocalInScope(ICorDebugModule *pModule, mdMethodDef methodToken, uint32_t ilOffset,
                           uint32_t hoistedLocalIndex)
{
    WalkerGeneratedClassFieldsStub &stub = GetStub();
    stub.hoistedLocalScopeRequests.push_back(
        WalkerGeneratedClassFieldsStub::HoistedLocalScopeRequest{pModule, methodToken, ilOffset, hoistedLocalIndex});

    const auto findIt = stub.hoistedLocalScopeResults.find(hoistedLocalIndex);
    if (findIt == stub.hoistedLocalScopeResults.cend())
    {
        return true;
    }

    return findIt->second;
}

} // namespace DNCDbg::DebugInfo
