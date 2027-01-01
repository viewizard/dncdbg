// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the eval debug info helper tests
// (src/debugger/evaluation/evalhelpers/debuginfo.cpp).
//
// The eval debug info helpers resolve the imports and the aliases of the code point of a stack frame: they look up
// the frame of a thread through the frames layer, take the imports and the aliases of the code point from the debug
// info layer, and resolve the display names of the type imports and the type aliases through the metadata helpers
// and the signature parser. The doubles below replace the debug info layer, the metadata helpers and the signature
// parser: they record the calls of the helpers in EvalDebugInfoStub (see debuginfo_test_util.h) and return the
// results stored there, so a test configures the results it needs and checks which layers the helpers called, with
// which arguments and in which order. The frames layer is the real layer of the debugger, which the fake thread of
// debuginfo_test_util.h serves.
//
// The layers that are doubled below are doubled by the other test suites as well, so the eval debug info helpers and
// the doubles below are compiled with the names renamed for the eval debug info helper tests (see
// unit-tests/CMakeLists.txt), which lets the real helpers and these doubles be linked into the test executable
// together with the doubles of the other test suites.

#include "debuginfo/debuginfo.h"
#include "metadata/helpers.h"
#include "unit-tests/debugger/evaluation/evalhelpers/debuginfo_test_util.h"
#include <cstddef>
#include <utility>

namespace EvalDebugInfoTestUtil
{

EvalDebugInfoStub &GetStub()
{
    static EvalDebugInfoStub stub;
    return stub;
}

} // namespace EvalDebugInfoTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the debug info layer
// -----------------------------------------------------------------------------

namespace DNCDbg::DebugInfo
{

using EvalDebugInfoTestUtil::EvalDebugInfoStub;
using EvalDebugInfoTestUtil::GetStub;

// Records the module, the method token and the IL offset of the request for the imports and the aliases, and
// reports the configured imports. Like the real function, the output is cleared before the PDB is read, so a failed
// call reports no imports.
HRESULT GetImportsAndAliases(ICorDebugModule *pModule, mdMethodDef methodToken, uint32_t ilOffset,
                             PDB::ImportsAndAliases &pdbImports)
{
    EvalDebugInfoStub &stub = GetStub();
    stub.getImportsAndAliasesRequests.push_back(
        EvalDebugInfoStub::GetImportsAndAliasesRequest{pModule, methodToken, ilOffset});

    pdbImports.clear();
    if (FAILED(stub.getImportsAndAliasesResult))
    {
        return stub.getImportsAndAliasesResult;
    }

    pdbImports = stub.imports;
    return S_OK;
}

} // namespace DNCDbg::DebugInfo

// -----------------------------------------------------------------------------
// Test doubles of the metadata helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::MetadataHelpers
{

using EvalDebugInfoTestUtil::EvalDebugInfoStub;
using EvalDebugInfoTestUtil::GetStub;

// Records the token, the metadata import and the generic type arguments of the request for the display name, and
// reports the display name that the test configured. Like the real helper, the display name is cleared before the
// token is resolved, and a token whose target type cannot be resolved leaves it empty.
HRESULT GetFQDisplayNameForToken(mdToken token, IMetaDataImport *pMDImport, std::string &displayName,
                                 gsl::span<std::string> *pArgs)
{
    EvalDebugInfoStub &stub = GetStub();

    EvalDebugInfoStub::DisplayNameRequest request;
    request.token = token;
    request.pMDImport = pMDImport;
    request.hasArgs = (pArgs != nullptr);
    if (pArgs != nullptr)
    {
        for (const std::string &arg : *pArgs)
        {
            request.args.push_back(arg);
        }
        // Like the real helper, the generic type arguments are consumed from the span.
        *pArgs = gsl::span<std::string>{};
    }
    stub.displayNameRequests.push_back(std::move(request));

    displayName.clear();

    const auto findIt = stub.displayNames.find(token);
    if (findIt == stub.displayNames.cend())
    {
        return E_FAIL;
    }

    displayName = findIt->second;
    return S_OK;
}

} // namespace DNCDbg::MetadataHelpers

// -----------------------------------------------------------------------------
// Test doubles of the signature parser
// -----------------------------------------------------------------------------

namespace DNCDbg
{

using EvalDebugInfoTestUtil::EvalDebugInfoStub;
using EvalDebugInfoTestUtil::GetStub;

// Records the signature, the flags and the arguments storage that the helpers passed to the parser, and reports the
// generic type arguments and the result that the test configured. Like the real parser, a call appends the generic
// type arguments to the output vector of the caller and leaves the parsed element type in its output, so the double
// fills the element type with non-default fields, which a test checks against the next call.
HRESULT ParseElementType(IMetaDataImport *pMDImport, PCCOR_SIGNATURE &pSig, PCCOR_SIGNATURE pSigEnd, DWORD flags,
                         SigElementType &sigElementType, std::vector<std::string> *pArgs, bool addElementTypeName)
{
    EvalDebugInfoStub &stub = GetStub();

    const SigElementType clearedElementType;
    EvalDebugInfoStub::ParseElementTypeRequest request;
    request.pMDImport = pMDImport;
    if (pSig != nullptr && pSigEnd != nullptr)
    {
        request.signature.assign(pSig, pSigEnd);
    }
    request.flags = flags;
    request.addElementTypeName = addElementTypeName;
    request.hasArgs = (pArgs != nullptr);
    request.argsBefore = (pArgs != nullptr) ? pArgs->size() : 0U;
    request.elementTypeWasCleared = (sigElementType.elemType == clearedElementType.elemType) &&
                                    sigElementType.metadataTypeName.empty() &&
                                    (sigElementType.typeToken == clearedElementType.typeToken) &&
                                    sigElementType.parameterModifier.empty() &&
                                    (sigElementType.genericElemType == clearedElementType.genericElemType) &&
                                    (sigElementType.varNum == clearedElementType.varNum);
    const size_t callIndex = stub.parseElementTypeRequests.size();
    stub.parseElementTypeRequests.push_back(std::move(request));

    sigElementType.elemType = ELEMENT_TYPE_CLASS;
    sigElementType.metadataTypeName = "Namespace.ParsedType";
    sigElementType.typeToken = static_cast<mdToken>(TokenFromRid(1, mdtTypeDef));
    sigElementType.parameterModifier = "ref";
    sigElementType.genericElemType = ELEMENT_TYPE_VAR;
    sigElementType.varNum = 1;

    if (pArgs != nullptr && callIndex < stub.parseElementTypeArgs.size())
    {
        for (const std::string &arg : stub.parseElementTypeArgs.at(callIndex))
        {
            pArgs->push_back(arg);
        }
    }

    if (callIndex < stub.parseElementTypeResults.size())
    {
        return stub.parseElementTypeResults.at(callIndex);
    }

    return S_OK;
}

} // namespace DNCDbg
