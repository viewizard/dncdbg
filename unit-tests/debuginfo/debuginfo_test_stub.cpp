// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Test doubles of the layers that the debug info layer, the async info layer and the goto layer use
// (src/debuginfo).
// See debuginfo_test_stub.h for the description of the stub state and of the doubles.

#include "unit-tests/debuginfo/debuginfo_test_stub.h"
#include "debuginfo/pdbreader.h"
#include "debuginfo/sourcereference.h"
#include "unit-tests/third-party/dnmd_test_util.h"
#include "utils/filesystem.h"
#include "utils/utftoupper.h"
#include <algorithm>
#include <dnmd.h>
#include <utility>

namespace DebugInfoTestUtil
{

namespace
{

// Returns the PDB file that the given PDB handle refers to, or nullptr when the handle is not one of the PDB
// files that OpenPDB() opened.
const StubPdbFile *FindOpenedPdb(mdhandle_t pdbHandle)
{
    const DebugInfoStub &stub = GetStub();
    const auto findIt = stub.openedPdbs.find(pdbHandle);
    return (findIt == stub.openedPdbs.cend()) ? nullptr : findIt->second;
}

} // unnamed namespace

DebugInfoStub &GetStub()
{
    static DebugInfoStub debugInfoStub;
    return debugInfoStub;
}

std::vector<uint8_t> MakePdbImage()
{
    DnmdTestUtil::MetadataBuilder builder;
    builder.AddStream("#~", DnmdTestUtil::TableStreamBuilder().Build());
    builder.AddStream("#Strings", std::vector<uint8_t>{0});
    builder.AddStream("#Blob", std::vector<uint8_t>{0});
    builder.AddStream("#GUID", std::vector<uint8_t>{0});
    return builder.Build();
}

std::vector<uint8_t> MakeModuleImage(const std::string &pdbPath, bool fileLayout, uint16_t optionalHeaderMagic)
{
    PeImageBuilder builder(optionalHeaderMagic);
    builder.AddDebugEntry(debugTypeCodeView, MakeRsdsData(testPdbGuid, 1, pdbPath), testPdbTimeDateStamp);
    return fileLayout ? builder.BuildFile() : builder.BuildLoaded();
}

std::vector<uint8_t> MakeEmbeddedPdbModuleImage(const std::vector<uint8_t> &pdbImage, uint32_t uncompressedSize)
{
    PeImageBuilder builder;
    builder.AddDebugEntry(debugTypeEmbeddedPdb, MakeMpdbData(uncompressedSize, MakeDeflateStream(pdbImage)));
    return builder.BuildLoaded();
}

void AddPdbFile(const std::string &pdbPath, std::vector<StubSourceFile> sourceFiles)
{
    DebugInfoStub &stub = GetStub();
    if (stub.pdbImage.empty())
    {
        stub.pdbImage = MakePdbImage();
    }

    StubPdbFile pdbFile;
    pdbFile.path = pdbPath;
    pdbFile.sourceFiles = std::move(sourceFiles);
    for (size_t index = 0; index < pdbFile.sourceFiles.size(); ++index)
    {
        std::string fileName = DNCDbg::GetFileName(pdbFile.sourceFiles.at(index).path);
#ifdef CASE_INSENSITIVE_FILENAME_COLLISION
        // The PDB reader uppercases the source file names on case-insensitive file systems, so the lookup keys
        // of the stub must be uppercased the same way.
        fileName = DNCDbg::ToUppercase(fileName);
#endif
        pdbFile.sourceFileNameToIndices[std::move(fileName)].push_back(static_cast<uint32_t>(index));
    }

    const auto findIt = std::find_if(stub.pdbFiles.begin(), stub.pdbFiles.end(),
                                     [&](const StubPdbFile &existingFile) { return existingFile.path == pdbPath; });
    if (findIt == stub.pdbFiles.end())
    {
        stub.pdbFiles.push_back(std::move(pdbFile));
    }
    else
    {
        *findIt = std::move(pdbFile);
    }
}

FakeModule &AddModule(std::vector<uint8_t> image, CORDB_ADDRESS baseAddress, bool inMemory)
{
    DebugInfoStub &stub = GetStub();
    stub.processes.emplace_back();
    FakeProcess &process = stub.processes.back();
    process.image = std::move(image);
    process.imageBase = baseAddress;

    stub.modules.emplace_back(process, baseAddress, inMemory);
    FakeModule &module = stub.modules.back();
    module.pMetaDataImport = &stub.metaDataImport;
    return module;
}

DNCDbg::Module LoadModuleSymbols(ICorDebugModule *pModule, const std::string &modulePath)
{
    DNCDbg::Module module;
    module.path = modulePath;
    DNCDbg::DebugInfo::TryLoadModuleSymbols(pModule, module);
    return module;
}

FakeModule &AddLoadedModule(const std::string &pdbPath, std::vector<StubSourceFile> sourceFiles,
                            CORDB_ADDRESS modAddress)
{
    AddPdbFile(pdbPath, std::move(sourceFiles));
    FakeModule &module = AddModule(MakeModuleImage(pdbPath), modAddress, true);
    LoadModuleSymbols(&module);
    return module;
}

} // namespace DebugInfoTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the PDB reader layer
// -----------------------------------------------------------------------------

namespace DNCDbg::PDBReader
{

using DebugInfoTestUtil::DebugInfoStub;
using DebugInfoTestUtil::FindOpenedPdb;
using DebugInfoTestUtil::GetStub;
using DebugInfoTestUtil::StubPdbFile;
using DebugInfoTestUtil::StubSourceFile;

// Opens a PDB file for every path that a test registered in the stub, and creates the PDB handle from the PDB
// image of the stub, so the debug info layer owns a real PDB handle.
HRESULT OpenPDB(const std::string &pdbPath, const PDB::Identity &pdbId, bool loadIntoMemory,
                MemoryBuffer & /*memBuffer*/, std::vector<uint8_t> & /*inMemoryPdb*/, mdhandle_t &pdbHandle)
{
    DebugInfoStub &stub = GetStub();
    stub.openPdbRequests.push_back(DebugInfoStub::OpenPdbRequest{pdbPath, pdbId, loadIntoMemory});

    const auto findFile = std::find_if(stub.pdbFiles.cbegin(), stub.pdbFiles.cend(),
                                       [&](const StubPdbFile &pdbFile) { return pdbFile.path == pdbPath; });
    if (findFile == stub.pdbFiles.cend())
    {
        return E_FAIL;
    }

    if (!md_create_handle(stub.pdbImage.data(), stub.pdbImage.size(), &pdbHandle))
    {
        return E_FAIL;
    }

    // The map is assigned rather than emplaced, because the allocator may reuse the address of a PDB handle that
    // the debug info layer has already destroyed for a new handle.
    stub.openedPdbs.insert_or_assign(pdbHandle, &(*findFile));
    return S_OK;
}

// Returns the source file of the document index of an opened PDB. Like the real function, clears the output
// strings before reading the source file.
HRESULT GetSourceFile(mdhandle_t pdbHandle, uint32_t sourceFileIndex, std::string &sourceFilePath,
                      std::string &algorithm, std::string &checksum)
{
    sourceFilePath.clear();
    algorithm.clear();
    checksum.clear();

    const StubPdbFile *const pPdbFile = FindOpenedPdb(pdbHandle);
    if (pPdbFile == nullptr || sourceFileIndex >= pPdbFile->sourceFiles.size())
    {
        return E_FAIL;
    }

    const StubSourceFile &sourceFile = pPdbFile->sourceFiles.at(sourceFileIndex);
    sourceFilePath = sourceFile.path;
    algorithm = sourceFile.algorithm;
    checksum = sourceFile.checksum;
    return S_OK;
}

HRESULT GetAllSourceFiles(mdhandle_t pdbHandle, PDB::SourceNameMap &sourceFileNameToIndices)
{
    const DebugInfoStub &stub = GetStub();
    sourceFileNameToIndices.clear();
    if (FAILED(stub.getAllSourceFilesResult))
    {
        return stub.getAllSourceFilesResult;
    }

    const StubPdbFile *const pPdbFile = FindOpenedPdb(pdbHandle);
    if (pPdbFile == nullptr)
    {
        return E_FAIL;
    }

    sourceFileNameToIndices = pPdbFile->sourceFileNameToIndices;
    return S_OK;
}

HRESULT GetStepRangeFromILOffset(mdhandle_t /*pdbHandle*/, mdMethodDef methodToken, uint32_t ilOffset,
                                 uint32_t &ilStartOffset, uint32_t &ilEndOffset)
{
    DebugInfoStub &stub = GetStub();
    stub.getStepRangeRequests.push_back(DebugInfoStub::MethodRequest{methodToken, ilOffset});
    ilStartOffset = 0;
    ilEndOffset = 0;
    if (FAILED(stub.getStepRangeResult))
    {
        return stub.getStepRangeResult;
    }

    ilStartOffset = stub.stepStartOffset;
    ilEndOffset = stub.stepEndOffset;
    return S_OK;
}

HRESULT GetLocalVariableName(mdhandle_t /*pdbHandle*/, mdMethodDef methodToken, uint32_t ilOffset,
                             uint32_t localVarIndex, WSTRING &localVarName)
{
    DebugInfoStub &stub = GetStub();
    stub.getLocalVariableNameRequests.push_back(DebugInfoStub::LocalIndexRequest{methodToken, ilOffset, localVarIndex});
    localVarName.clear();
    if (FAILED(stub.getLocalVariableNameResult))
    {
        return stub.getLocalVariableNameResult;
    }

    localVarName = stub.localVariableName;
    return S_OK;
}

bool IsHoistedLocalInScope(mdhandle_t /*pdbHandle*/, mdMethodDef methodToken, uint32_t ilOffset,
                           uint32_t hoistedLocalIndex)
{
    DebugInfoStub &stub = GetStub();
    stub.isHoistedLocalInScopeRequests.push_back(
        DebugInfoStub::LocalIndexRequest{methodToken, ilOffset, hoistedLocalIndex});
    return stub.isHoistedLocalInScopeResult;
}

HRESULT GetNextUserCodeILOffset(mdhandle_t /*pdbHandle*/, mdMethodDef methodToken, uint32_t ilOffset,
                                uint32_t &ilNextOffset)
{
    DebugInfoStub &stub = GetStub();
    stub.getNextUserCodeILOffsetRequests.push_back(DebugInfoStub::MethodRequest{methodToken, ilOffset});
    ilNextOffset = 0;
    if (FAILED(stub.getNextUserCodeILOffsetResult))
    {
        return stub.getNextUserCodeILOffsetResult;
    }

    ilNextOffset = stub.nextUserCodeIlOffset;
    return S_OK;
}

HRESULT GetSequencePointByILOffset(mdhandle_t /*pdbHandle*/, mdMethodDef methodToken, uint32_t ilOffset,
                                   PDB::SequencePoint &sequencePoint)
{
    DebugInfoStub &stub = GetStub();
    stub.getSequencePointRequests.push_back(DebugInfoStub::MethodRequest{methodToken, ilOffset});
    sequencePoint = PDB::SequencePoint{};

    const auto findIt = stub.sequencePoints.find(std::make_pair(methodToken, ilOffset));
    if (findIt != stub.sequencePoints.cend())
    {
        const DebugInfoStub::PdbSequencePoint &entry = findIt->second;
        if (FAILED(entry.result))
        {
            return entry.result;
        }

        sequencePoint = entry.sequencePoint;
        return S_OK;
    }

    if (FAILED(stub.getSequencePointResult))
    {
        return stub.getSequencePointResult;
    }

    sequencePoint = stub.sequencePoint;
    return S_OK;
}

HRESULT GetLocalConstants(mdhandle_t /*pdbHandle*/, mdMethodDef methodToken, uint32_t ilOffset,
                          std::vector<PDB::LocalConstant> &localConsts)
{
    DebugInfoStub &stub = GetStub();
    stub.getLocalConstantsRequests.push_back(DebugInfoStub::MethodRequest{methodToken, ilOffset});
    localConsts.clear();
    if (FAILED(stub.getLocalConstantsResult))
    {
        return stub.getLocalConstantsResult;
    }

    localConsts = stub.localConstants;
    return S_OK;
}

HRESULT GetStateMachineMethods(mdhandle_t /*pdbHandle*/, std::unordered_map<uint32_t, uint32_t> &moveNextToKickoff,
                               std::unordered_map<uint32_t, uint32_t> &kickoffToMoveNext)
{
    const DebugInfoStub &stub = GetStub();
    moveNextToKickoff = stub.moveNextToKickoff;
    kickoffToMoveNext = stub.kickoffToMoveNext;
    return S_OK;
}

HRESULT GetImportsAndAliases(mdhandle_t /*pdbHandle*/, mdMethodDef methodToken, uint32_t ilOffset,
                             std::unordered_map<PDB::ImportsKind, std::vector<PDB::Imports>> &pdbImports)
{
    DebugInfoStub &stub = GetStub();
    stub.getImportsAndAliasesRequests.push_back(DebugInfoStub::MethodRequest{methodToken, ilOffset});
    pdbImports.clear();
    if (FAILED(stub.getImportsAndAliasesResult))
    {
        return stub.getImportsAndAliasesResult;
    }

    if (!stub.imports.empty())
    {
        pdbImports.emplace(stub.importsKind, stub.imports);
    }

    return S_OK;
}

HRESULT GetEmbeddedSource(mdhandle_t /*pdbHandle*/, uint32_t sourceFileIndex, std::string &sourceContent)
{
    DebugInfoStub &stub = GetStub();
    stub.getEmbeddedSourceIndices.push_back(sourceFileIndex);
    sourceContent.clear();
    if (FAILED(stub.getEmbeddedSourceResult))
    {
        return stub.getEmbeddedSourceResult;
    }

    sourceContent = stub.embeddedSource;
    return S_OK;
}

HRESULT GetBreakpointLocations(mdhandle_t /*pdbHandle*/, const std::vector<mdMethodDef> &methodTokens,
                               uint32_t sourceFileIndex, const BreakpointLocation &rangeToSearch,
                               std::vector<BreakpointLocation> &locations, SequencePointsBuffer & /*seqPointsBuffer*/)
{
    DebugInfoStub &stub = GetStub();
    stub.getBreakpointLocationsRequests.push_back(
        DebugInfoStub::BreakpointLocationsRequest{methodTokens, sourceFileIndex, rangeToSearch});
    locations.clear();
    if (FAILED(stub.getBreakpointLocationsResult))
    {
        return stub.getBreakpointLocationsResult;
    }

    locations = stub.breakpointLocations;
    return S_OK;
}

HRESULT GetMethodsRanges(mdhandle_t pdbHandle, const std::unordered_set<mdMethodDef> &constrTokens,
                         std::unordered_map<uint32_t, std::vector<PDB::MethodRange>> &srcMethodRanges)
{
    DebugInfoStub &stub = GetStub();
    stub.getMethodsRangesRequests.push_back(DebugInfoStub::GetMethodsRangesRequest{pdbHandle, constrTokens});

    // Like the real function, the output is cleared before the PDB is read.
    srcMethodRanges.clear();
    if (FAILED(stub.getMethodsRangesResult))
    {
        return stub.getMethodsRangesResult;
    }

    srcMethodRanges = stub.pdbMethodRanges;
    return S_OK;
}

HRESULT ResolveBreakpoints(mdhandle_t pdbHandle, const std::vector<mdMethodDef> &methodTokens,
                           mdMethodDef nestedMethodToken, uint32_t sourceFileIndex, int32_t sourceLine,
                           int32_t sourceColumn, std::vector<PDB::ResolvedBreakpoint> &resolvedBreakpoints,
                           SequencePointsBuffer & /*seqPointsBuffer*/)
{
    DebugInfoStub &stub = GetStub();
    stub.resolveBreakpointsRequests.push_back(DebugInfoStub::ResolveBreakpointsRequest{
        pdbHandle, methodTokens, nestedMethodToken, sourceFileIndex, sourceLine, sourceColumn});

    // Like the real function, the output is cleared before the PDB is read.
    resolvedBreakpoints.clear();
    if (FAILED(stub.resolveBreakpointsResult))
    {
        return stub.resolveBreakpointsResult;
    }

    for (const DebugInfoStub::PdbResolvedBreakpoint &breakpoint : stub.pdbResolvedBreakpoints)
    {
        resolvedBreakpoints.emplace_back(breakpoint.methodToken, breakpoint.startLine, breakpoint.startColumn,
                                         breakpoint.endLine, breakpoint.endColumn, breakpoint.ilOffset);
    }

    // Like the real function, a breakpoint that was not found in the PDB is an error.
    return resolvedBreakpoints.empty() ? E_FAIL : S_OK;
}

HRESULT GetGotoTarget(mdhandle_t pdbHandle, mdMethodDef methodToken, int32_t line, int32_t column,
                      PDB::SequencePoint &sequencePoint, std::string &output)
{
    DebugInfoStub &stub = GetStub();
    stub.getGotoTargetRequests.push_back(DebugInfoStub::GotoTargetRequest{pdbHandle, methodToken, line, column});

    // Like the real function, the call resets the outputs before it reports the result, so a failed call reports an
    // empty sequence point and, except for a position that has no executable code, an empty reason.
    sequencePoint = PDB::SequencePoint{};
    output.clear();

    if (FindOpenedPdb(pdbHandle) == nullptr)
    {
        return E_INVALIDARG;
    }

    const auto findIt = stub.gotoTargets.find(methodToken);
    if (findIt == stub.gotoTargets.cend())
    {
        return E_FAIL;
    }

    if (FAILED(findIt->second.result))
    {
        output = findIt->second.reason;
        return findIt->second.result;
    }

    sequencePoint = findIt->second.sequencePoint;
    return S_OK;
}

} // namespace DNCDbg::PDBReader

// -----------------------------------------------------------------------------
// Test doubles of the source reference layer
// -----------------------------------------------------------------------------

namespace DNCDbg::SourceReference
{

using DebugInfoTestUtil::DebugInfoStub;
using DebugInfoTestUtil::GetStub;

HRESULT GetGlobalIndex(int32_t sourceReference, PDB::GlobalFileIndex &globalIndex)
{
    const DebugInfoStub &stub = GetStub();
    const auto findIt = std::find_if(stub.sourceReferenceEntries.cbegin(), stub.sourceReferenceEntries.cend(),
                                     [&](const DebugInfoStub::SourceReferenceEntry &entry)
    { return entry.sourceReference == sourceReference; });
    if (findIt == stub.sourceReferenceEntries.cend())
    {
        return E_FAIL;
    }

    globalIndex = findIt->globalIndex;
    return S_OK;
}

HRESULT GetSourceURL(const PDB::GlobalFileIndex &globalIndex, std::string &url)
{
    const DebugInfoStub &stub = GetStub();
    const auto findIt =
        std::find_if(stub.sourceUrls.cbegin(), stub.sourceUrls.cend(),
                     [&](const DebugInfoStub::SourceUrlEntry &entry) { return entry.globalIndex == globalIndex; });
    if (findIt == stub.sourceUrls.cend())
    {
        return E_FAIL;
    }

    url = findIt->url;
    return S_OK;
}

void AddLoadedSourcesForModule(mdhandle_t pdbHandle, CORDB_ADDRESS modAddress, std::vector<Source> &sources)
{
    DebugInfoStub &stub = GetStub();
    stub.addLoadedSourcesRequests.push_back(DebugInfoStub::ModuleRequest{pdbHandle, modAddress});
    sources.insert(sources.end(), stub.loadedSources.cbegin(), stub.loadedSources.cend());
}

std::vector<Source> LoadModule(mdhandle_t pdbHandle, CORDB_ADDRESS modAddress)
{
    DebugInfoStub &stub = GetStub();
    stub.loadModuleRequests.push_back(DebugInfoStub::ModuleRequest{pdbHandle, modAddress});
    return stub.loadedSources;
}

std::vector<Source> UnloadModule(mdhandle_t pdbHandle, CORDB_ADDRESS modAddress)
{
    DebugInfoStub &stub = GetStub();
    stub.unloadModuleRequests.push_back(DebugInfoStub::ModuleRequest{pdbHandle, modAddress});
    return stub.unloadedSources;
}

void Initialize()
{
    ++GetStub().initializeCalls;
}

void Cleanup()
{
    ++GetStub().cleanupCalls;
}

} // namespace DNCDbg::SourceReference

// -----------------------------------------------------------------------------
// Test doubles of the async method stepping data
// -----------------------------------------------------------------------------

namespace DNCDbg::PDBReader
{

using DebugInfoTestUtil::DebugInfoStub;
using DebugInfoTestUtil::GetStub;

HRESULT GetAsyncMethodSteppingInfo(mdhandle_t /*pdbHandle*/, mdMethodDef methodToken,
                                   std::vector<PDB::AsyncAwaitInfoBlock> &awaitInfos)
{
    DebugInfoStub &stub = GetStub();
    stub.getAsyncMethodSteppingInfoRequests.push_back(methodToken);

    // Like the real function, clears the output and reports an error for a method without await blocks.
    awaitInfos.clear();
    if (FAILED(stub.getAsyncMethodSteppingInfoResult))
    {
        return stub.getAsyncMethodSteppingInfoResult;
    }

    awaitInfos = stub.awaits;
    return S_OK;
}

HRESULT GetLastIlOffset(mdhandle_t /*pdbHandle*/, mdMethodDef methodToken, uint32_t &lastIlOffset)
{
    DebugInfoStub &stub = GetStub();
    stub.getLastIlOffsetRequests.push_back(methodToken);

    // Like the real function, resets the output before the PDB is read.
    lastIlOffset = 0;
    if (FAILED(stub.getLastIlOffsetResult))
    {
        return stub.getLastIlOffsetResult;
    }

    lastIlOffset = stub.lastIlOffset;
    return S_OK;
}

} // namespace DNCDbg::PDBReader
