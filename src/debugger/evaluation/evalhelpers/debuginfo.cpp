// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/evalhelpers/debuginfo.h"
#include "debugger/frames.h" // NOLINT(misc-include-cleaner) - unit tests related nolint
#include "debuginfo/debuginfo.h"
#include "metadata/helpers.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include <gsl/span>

namespace DNCDbg::EvalDebugInfoHelpers
{

namespace
{

// Applies the fully-qualified "display" name to every entry of the given imports list.
// `argsStorage` is a scratch buffer for the generic type arguments resolved from TypeSpec signatures.
// ParseElementType() appends the arguments of the parsed entry to it, so the buffer is cleared before
// every entry, while its capacity is reused between entries and between both import lists.
void ApplyTokenDisplayNames(IMetaDataImport *pMDImport, std::vector<PDB::Imports> &imports,
                            std::vector<std::string> &argsStorage)
{
    // Scratch objects shared by all entries, so they are not re-created for every entry.
    gsl::span<std::string> args;
    SigElementType sigType;

    for (auto &entry : imports)
    {
        // For TypeSpec tokens, pre-resolve the generic type arguments from the signature
        // so that GetFQDisplayNameForToken() can substitute them into the display name.
        gsl::span<std::string> *pArgs = nullptr;
        if (TypeFromToken(entry.token) == mdtTypeSpec)
        {
            PCCOR_SIGNATURE pSig = nullptr;
            ULONG cbSig = 0;
            argsStorage.clear();
            // Reset the fields left over from the previous entry.
            sigType.Clear();
            // Only the generic type arguments collected by the parser are needed here; the element type name is not.
            if (FAILED(pMDImport->GetTypeSpecFromToken(entry.token, &pSig, &cbSig)) ||
                FAILED(ParseElementType(pMDImport, pSig, pSig + cbSig, 0, sigType, &argsStorage, false)))
            {
                // Skip entries whose TypeSpec signature cannot be parsed.
                continue;
            }
            args = gsl::span<std::string>(argsStorage);
            pArgs = &args;
        }

        // Entries whose target type cannot be resolved keep an empty (or partial) display name.
        MetadataHelpers::GetFQDisplayNameForToken(entry.token, pMDImport, entry.displayName, pArgs);
    }
}

} // unnamed namespace

void GetImportsAndAliases(ICorDebugThread *pThread, FrameLevel frameLevel, PDB::ImportsAndAliases &pdbImports)
{
    pdbImports.clear();

    // Scratch buffer for the generic type arguments, shared by both import lists processed below.
    // It stays empty (and therefore unallocated) unless there are TypeSpec imports to resolve.
    std::vector<std::string> argsStorage;

    const auto getImportsAndAliases = [&]() -> HRESULT
    {
        HRESULT hr = S_OK;
        ToRelease<ICorDebugFrame> trFrame;
        IfFailRet(GetFrameAt(pThread, frameLevel, &trFrame));
        if (trFrame == nullptr)
        {
            return E_FAIL;
        }

        ToRelease<ICorDebugFunction> trFunction;
        IfFailRet(trFrame->GetFunction(&trFunction));

        ToRelease<ICorDebugModule> trModule;
        IfFailRet(trFunction->GetModule(&trModule));

        mdMethodDef methodDef = mdMethodDefNil;
        IfFailRet(trFunction->GetToken(&methodDef));

        ToRelease<ICorDebugILFrame> trILFrame;
        IfFailRet(trFrame->QueryInterface(IID_ICorDebugILFrame, reinterpret_cast<void **>(&trILFrame)));

        uint32_t currentIlOffset = 0;
        CorDebugMappingResult mappingResult = MAPPING_NO_INFO;
        IfFailRet(trILFrame->GetIP(&currentIlOffset, &mappingResult));
        if (mappingResult == MAPPING_UNMAPPED_ADDRESS || mappingResult == MAPPING_NO_INFO)
        {
            return E_FAIL;
        }

        IfFailRet(DebugInfo::GetImportsAndAliases(trModule, methodDef, currentIlOffset, pdbImports));

        const auto importType = pdbImports.find(PDB::ImportsKind::ImportType);
        const auto aliasType = pdbImports.find(PDB::ImportsKind::AliasType);
        const bool hasImportTypes = (importType != pdbImports.cend()) && !importType->second.empty();
        const bool hasAliasTypes = (aliasType != pdbImports.cend()) && !aliasType->second.empty();

        // Only ImportType and AliasType entries reference type tokens that need a display name. Other imports
        // (namespaces are the common case) are already complete, so the comparatively heavy
        // GetMetaDataInterface() call is skipped when there are no such entries to resolve.
        if (!hasImportTypes && !hasAliasTypes)
        {
            return S_OK;
        }

        ToRelease<IMetaDataImport> trMDImport;
        IfFailRet(trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

        if (hasImportTypes)
        {
            ApplyTokenDisplayNames(trMDImport, importType->second, argsStorage);
        }

        if (hasAliasTypes)
        {
            ApplyTokenDisplayNames(trMDImport, aliasType->second, argsStorage);
        }

        return S_OK;
    };

    getImportsAndAliases();

    // In case of failure (or no debug info for this code), add the default "System" namespace.
    auto &importNamespace = pdbImports[PDB::ImportsKind::ImportNamespace];
    if (importNamespace.empty())
    {
        importNamespace.emplace_back().targetNamespace = "System";
    }
}

} // namespace DNCDbg::EvalDebugInfoHelpers
