// Copyright (c) 2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the stack variables walker tests
// (src/debugger/evaluation/walkers/walker_stackvars.cpp).
//
// The stack variables walker reports the variables of a stack frame: it takes the frame of the stopped thread
// through the frames layer, resolves the values of the arguments and of the locals through the managed debugging
// API, reads the names of the locals and the local constants through the debug info layer, creates the values of
// the constants through the eval exec helpers, follows the compiler generated classes of async methods and lambdas
// through the generated class fields walk of the walkers and the eval metadata helpers, and resolves the value of
// "this" through the eval metadata helpers. The doubles below replace those helpers: they record the calls of the
// walker in WalkerStackVarsStub (see walker_stackvars_test_util.h) and return the results stored there, so a test
// configures the results it needs and checks which helpers the walker called, with which arguments and in which
// order. The metadata and the managed debugging API of the debuggee are served by the doubles that the stack
// variables walker test uses directly.
//
// The helpers that are doubled below are doubled by the other test suites as well, so the stack variables walker and
// the doubles below are compiled with the names renamed for the stack variables walker tests (see
// unit-tests/CMakeLists.txt), which lets the real walker and these doubles be linked into the test executable together
// with the doubles of the other test suites.

#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/frames.h" // NOLINT(misc-include-cleaner)
#include "debuginfo/debuginfo.h"
#include "unit-tests/debugger/evaluation/walkers/walker_stackvars_test_util.h"
#include <string>
#include <utility>
#include <vector>

namespace WalkerStackVarsTestUtil
{

WalkerStackVarsStub &GetStub()
{
    static WalkerStackVarsStub stub;
    return stub;
}

} // namespace WalkerStackVarsTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the frames layer
// -----------------------------------------------------------------------------

namespace DNCDbg
{

using WalkerStackVarsTestUtil::GetStub;
using WalkerStackVarsTestUtil::WalkerStackVarsStub;

// Records the thread and the frame level of the request and reports the configured frame. Like the frames layer, a
// request without a configured frame succeeds with a null frame, which the walker treats as a failed lookup.
HRESULT GetFrameAt(ICorDebugThread *pThread, FrameLevel level, ICorDebugFrame **ppFrame)
{
    WalkerStackVarsStub &stub = GetStub();
    stub.getFrameAtRequests.push_back(WalkerStackVarsStub::GetFrameAtRequest{pThread, level});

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

using WalkerStackVarsTestUtil::GetStub;
using WalkerStackVarsTestUtil::WalkerStackVarsStub;

// Records the value of the request and reports the configured result. Like the real helper, a value without a
// configured replacement is reported as its own dereferenced and unboxed value, and a value that the test marks as
// a null reference is reported with the null reference flag set and the reference value itself, the same way as the
// real helper reports a null reference.
HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull)
{
    WalkerStackVarsStub &stub = GetStub();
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
// Test doubles of the evaluation metadata helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalMetadataHelpers
{

using WalkerStackVarsTestUtil::GetStub;
using WalkerStackVarsTestUtil::WalkerStackVarsStub;

// Records the frame of the request and reports the configured display type name.
HRESULT GetFQDisplayRealCodeTypeName(ICorDebugFrame *pFrame, std::string &displayTypeName)
{
    WalkerStackVarsStub &stub = GetStub();
    stub.displayTypeNameRequests.push_back(pFrame);

    if (FAILED(stub.getDisplayTypeNameResult))
    {
        return stub.getDisplayTypeNameResult;
    }

    displayTypeName = stub.displayTypeName;
    return S_OK;
}

// Records the metadata import, the class, the type definition token and the value of the generated class object of
// the request, and reports the configured value of the "this" proxy field. A request without a configured value
// succeeds with a null value, the same way as the real helper reports a generated class without a "this" proxy field.
HRESULT FindThisProxyFieldValue(IMetaDataImport *pMDImport, ICorDebugClass *pClass, mdTypeDef typeDef,
                                ICorDebugValue *pInputValue, ICorDebugValue **ppResultValue)
{
    WalkerStackVarsStub &stub = GetStub();
    stub.findThisProxyFieldValueRequests.push_back(
        WalkerStackVarsStub::FindThisProxyFieldValueRequest{pMDImport, pClass, typeDef, pInputValue});

    if (ppResultValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppResultValue = nullptr;
    if (FAILED(stub.findThisProxyFieldValueResult))
    {
        return stub.findThisProxyFieldValueResult;
    }

    if (stub.pThisProxyFieldValue != nullptr)
    {
        stub.pThisProxyFieldValue->AddRef();
        *ppResultValue = stub.pThisProxyFieldValue;
    }

    return S_OK;
}

// Records the type definition token of the generated class of the request and reports the configured type definition
// token of the user code that encloses it.
HRESULT GetFirstUserCodeEnclosingClass(IMetaDataImport *pMDImport, mdTypeDef typeDef, mdTypeDef &userTypeDef)
{
    WalkerStackVarsStub &stub = GetStub();
    stub.enclosingClassRequests.push_back(WalkerStackVarsStub::EnclosingClassRequest{pMDImport, typeDef});

    if (FAILED(stub.getEnclosingClassResult))
    {
        return stub.getEnclosingClassResult;
    }

    userTypeDef = stub.userThisTypeDef;
    return S_OK;
}

} // namespace DNCDbg::EvalMetadataHelpers

// -----------------------------------------------------------------------------
// Test doubles of the eval exec helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalExec
{

using WalkerStackVarsTestUtil::GetStub;
using WalkerStackVarsTestUtil::WalkerStackVarsStub;

// Records the thread and the element type of the constant and reports the configured value and display type name.
HRESULT CreateLiteralLocalValue(ICorDebugThread *pThread, const SigConstant &sigConstant,
                                ICorDebugValue **ppLiteralValue, std::string &realDisplayTypeName)
{
    WalkerStackVarsStub &stub = GetStub();

    WalkerStackVarsStub::LiteralLocalRequest request;
    request.pThread = pThread;
    request.elemType = sigConstant.elementType.elemType;
    request.metadataTypeName = sigConstant.elementType.metadataTypeName;
    stub.literalLocalRequests.push_back(std::move(request));

    if (ppLiteralValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppLiteralValue = nullptr;
    if (FAILED(stub.createLiteralLocalValueResult))
    {
        return stub.createLiteralLocalValueResult;
    }

    if (stub.pLiteralValue == nullptr)
    {
        return E_FAIL;
    }

    stub.pLiteralValue->AddRef();
    *ppLiteralValue = stub.pLiteralValue;
    realDisplayTypeName = stub.literalDisplayTypeName;
    return S_OK;
}

} // namespace DNCDbg::EvalExec

// -----------------------------------------------------------------------------
// Test doubles of the debug info layer
// -----------------------------------------------------------------------------

namespace DNCDbg::DebugInfo
{

using WalkerStackVarsTestUtil::GetStub;
using WalkerStackVarsTestUtil::WalkerStackVarsStub;

// Records the module, the method, the IL offset and the index of the local variable of the request and reports the
// configured name of the local variable. A local variable without a configured name fails the request, the same way
// as a PDB that does not name the local variable fails the lookup.
HRESULT GetFrameNamedLocalVariable(ICorDebugModule *pModule, mdMethodDef methodToken, uint32_t ilOffset,
                                   uint32_t localIndex, WSTRING &localName)
{
    WalkerStackVarsStub &stub = GetStub();
    stub.localVariableRequests.push_back(
        WalkerStackVarsStub::LocalVariableRequest{pModule, methodToken, ilOffset, localIndex});

    const auto findIt = stub.localVariables.find(localIndex);
    if (findIt == stub.localVariables.cend())
    {
        return E_FAIL;
    }

    if (FAILED(findIt->second.result))
    {
        return findIt->second.result;
    }

    localName = findIt->second.name;
    return S_OK;
}

// Records the module, the method and the IL offset of the request and reports the configured constants.
HRESULT GetLocalConstants(ICorDebugModule *pModule, mdMethodDef methodToken, uint32_t ilOffset,
                          std::vector<PDB::LocalConstant> &constants)
{
    WalkerStackVarsStub &stub = GetStub();
    stub.localConstantsRequests.push_back(WalkerStackVarsStub::LocalConstantsRequest{pModule, methodToken, ilOffset});

    if (FAILED(stub.getLocalConstantsResult))
    {
        return stub.getLocalConstantsResult;
    }

    constants = stub.localConstants;
    return S_OK;
}

} // namespace DNCDbg::DebugInfo

// -----------------------------------------------------------------------------
// Test doubles of the walkers
// -----------------------------------------------------------------------------

namespace DNCDbg::Walkers
{

using WalkerStackVarsTestUtil::GetStub;
using WalkerStackVarsTestUtil::WalkerStackVarsStub;

// Records the value, the IL offset, the method, the module and the names that the walker reported as used, and
// reports the configured result. The names of the configured fields are marked as used, the same way as the real
// walk marks the names of the fields that it offers to the callback of the caller.
HRESULT WalkGeneratedClassFields(IMetaDataImport *pMDImport, ICorDebugValue *pInputValue, uint32_t currentIlOffset,
                                 std::unordered_set<WSTRING> &usedNames, mdMethodDef methodDef,
                                 ICorDebugModule *pModule, const WalkStackVarsCallback & /*cb*/)
{
    WalkerStackVarsStub &stub = GetStub();

    WalkerStackVarsStub::GeneratedClassFieldsRequest request;
    request.pMDImport = pMDImport;
    request.pInputValue = pInputValue;
    request.currentIlOffset = currentIlOffset;
    request.methodDef = methodDef;
    request.pModule = pModule;
    request.usedNames = usedNames;
    stub.generatedClassFieldsRequests.push_back(std::move(request));

    if (FAILED(stub.walkGeneratedClassFieldsResult))
    {
        return stub.walkGeneratedClassFieldsResult;
    }

    for (const auto &name : stub.reportedFieldNames)
    {
        usedNames.insert(name);
    }

    return stub.walkGeneratedClassFieldsResult;
}

} // namespace DNCDbg::Walkers
