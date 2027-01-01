// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the frames tests (src/debugger/frames.cpp).
//
// The frames layer resolves the display method names of the managed frames through the evaluation helpers,
// dereferences the current exception value before it reads the call stack of the exception object, and reads the
// source reference and the corrected source path of a source file through the source reference layer. The
// doubles below replace those layers: they record the requests of the frames layer in FramesStub (see
// frames_test_util.h) and return the results stored there, so a test configures the names, the exception value
// and the source references it needs and checks which methods the frames layer resolved.

#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debuginfo/sourcereference.h"
#include "unit-tests/debugger/frames_test_util.h"
#include <algorithm>
#include <string>

namespace FramesTestUtil
{

FramesStub &GetStub()
{
    static FramesStub framesStub;
    return framesStub;
}

} // namespace FramesTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the evaluation helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalMetadataHelpers
{

using FramesTestUtil::FramesStub;
using FramesTestUtil::GetStub;

namespace
{

// Fills `displayName` with the display method name that the stub reports for the method token. Like the real
// function, the call fails for a method whose name the debug info layer cannot resolve, which leaves the output
// empty.
HRESULT ResolveDisplayMethodName(mdMethodDef methodToken, std::string &displayName)
{
    FramesStub &stub = GetStub();
    stub.displayMethodNameRequests.push_back(methodToken);

    const auto findIt = stub.displayMethodNames.find(methodToken);
    if (findIt == stub.displayMethodNames.cend())
    {
        displayName.clear();
        return E_FAIL;
    }

    displayName = findIt->second;
    return S_OK;
}

} // unnamed namespace

HRESULT GetFQDisplayRealCodeMethodName(ICorDebugFrame *pFrame, std::string &displayName)
{
    // The frames layer resolves the name of a frame through its function, so the frame reports the method token
    // of the function in the same way as the managed debugging API does.
    mdMethodDef methodToken = mdMethodDefNil;
    const HRESULT hr = pFrame->GetFunctionToken(&methodToken);
    if (FAILED(hr))
    {
        return hr;
    }

    return ResolveDisplayMethodName(methodToken, displayName);
}

HRESULT GetFQDisplayRealCodeMethodName(ICorDebugModule * /*pModule*/, mdMethodDef methodToken, std::string &displayName)
{
    return ResolveDisplayMethodName(methodToken, displayName);
}

} // namespace DNCDbg::EvalMetadataHelpers

namespace DNCDbg::EvalValueHelpers
{

using FramesTestUtil::FramesStub;
using FramesTestUtil::GetStub;

HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull)
{
    FramesStub &stub = GetStub();
    stub.dereferenceAndUnboxValueRequests.push_back(pValue);

    if (ppOutputValue == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppOutputValue = nullptr;
    if (pIsNull != nullptr)
    {
        *pIsNull = FALSE;
    }

    if (FAILED(stub.dereferenceAndUnboxValueResult))
    {
        return stub.dereferenceAndUnboxValueResult;
    }

    // The exception value of a thread is an object reference, so by default the value is reported as its own
    // dereferenced and unboxed value.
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

namespace DNCDbg::SourceReference
{

using FramesTestUtil::FramesStub;
using FramesTestUtil::GetStub;

HRESULT GetSourceReference(const PDB::GlobalFileIndex &globalIndex, int32_t &sourceReference,
                           std::string &correctSourceFilePath)
{
    FramesStub &stub = GetStub();
    stub.getSourceReferenceRequests.push_back(globalIndex);

    const auto findIt =
        std::find_if(stub.sourceReferenceEntries.cbegin(), stub.sourceReferenceEntries.cend(),
                     [&](const FramesStub::SourceReferenceEntry &entry) { return entry.globalIndex == globalIndex; });
    if (findIt == stub.sourceReferenceEntries.cend())
    {
        return E_INVALIDARG;
    }

    sourceReference = findIt->sourceReference;
    // An entry without a path keeps the path that the caller read from the PDB, which lets a test check the path
    // of the source without duplicating it.
    if (!findIt->sourceFilePath.empty())
    {
        correctSourceFilePath = findIt->sourceFilePath;
    }

    return S_OK;
}

} // namespace DNCDbg::SourceReference
