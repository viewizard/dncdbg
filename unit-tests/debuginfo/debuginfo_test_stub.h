// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGINFO_DEBUGINFO_TEST_STUB_H
#define UNIT_TESTS_DEBUGINFO_DEBUGINFO_TEST_STUB_H

// Test doubles of the layers that the debug info layer, the async info layer and the goto layer use
// (src/debuginfo).
//
// The debug info layer reads the PDB identity and the embedded PDB of a module from the module image through
// the managed debugging API, and reads the PDB data through the PDB reader layer. The doubles of this stub
// replace the PDB reader and the source reference layers, and the managed debugging API is replaced with the
// fakes of debuginfo_test_util.h, which serve a PE image that a test builds. A test controls the PDB content of
// every module and checks what the layers above requested.
//
// The stub state and the loaded symbols are global, so every test starts and ends with the state cleared. The
// module objects are owned by the stub, because the loaded symbols keep a reference to the module and a PDB
// handle that reads the PDB image of the stub until the debug info layer releases the symbols.

#include "debuginfo/debuginfo.h"
#include "unit-tests/debuginfo/debuginfo_test_util.h"
#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace DebugInfoTestUtil
{

// Module addresses and the module path that the tests use.
inline constexpr CORDB_ADDRESS firstModAddress = 0x10000000U;
inline constexpr CORDB_ADDRESS secondModAddress = 0x20000000U;
inline constexpr const char *pModuleFilePath = "/modules/test.dll";

// The PDB identity that the debug directory of the test modules stores.
inline constexpr std::array<uint8_t, guidSize> testPdbGuid{0x5A, 0x2B, 0x1C, 0x0D, 0x4E, 0x3F, 0x47, 0x50,
                                                           0x61, 0x72, 0x83, 0x94, 0xA5, 0xB6, 0xC7, 0xD8};
inline constexpr uint32_t testPdbTimeDateStamp = 0x60000000U;

// A source file of the PDB under test, as reported by the PDB reader doubles.
struct StubSourceFile
{
    std::string path;
    std::string algorithm;
    std::string checksum;
};

// The content of a PDB file served by the PDB reader doubles.
struct StubPdbFile
{
    // The path for which PDBReader::OpenPDB() succeeds.
    std::string path;
    // The source file names mapped to the document indices of the PDB, as returned by GetAllSourceFiles().
    DNCDbg::PDB::SourceNameMap sourceFileNameToIndices;
    // The source files by document index, as returned by GetSourceFile(). An index outside of the vector fails
    // the call, like a document index that the PDB does not have.
    std::vector<StubSourceFile> sourceFiles;
};

// The state of the test doubles of the layers below the debug info layer. The doubles record the requests of
// the debug info layer and return the values stored here, so a test can check which module, method, document
// index or source file the debug info layer requested and how it processed the result.
// The stub is a single object of the tests and the doubles serve one request at a time, so the padding between the
// fields costs no performance that matters, and the fields stay grouped by the doubles they belong to.
struct DebugInfoStub // NOLINT(clang-analyzer-optin.performance.Padding)
{
    // -------------------------------------------------------------------------
    // PDB reader doubles
    // -------------------------------------------------------------------------

    // The Portable PDB image that PDBReader::OpenPDB() creates the PDB handles from. AddPdbFile() builds the
    // image, and it must stay alive while a PDB handle refers to it, so it lives in the stub for the whole test.
    std::vector<uint8_t> pdbImage;
    // The PDB files that OpenPDB() can open: a path that AddPdbFile() registered is accepted, every other path
    // is rejected.
    std::deque<StubPdbFile> pdbFiles;
    // The PDB files that OpenPDB() opened, by PDB handle.
    std::unordered_map<mdhandle_t, const StubPdbFile *> openedPdbs;

    // The requests of PDBReader::OpenPDB(), in call order.
    struct OpenPdbRequest
    {
        std::string path;
        DNCDbg::PDB::Identity pdbId;
        bool loadIntoMemory{false};
    };
    std::vector<OpenPdbRequest> openPdbRequests;

    // Results and output values of the PDB reader doubles.
    HRESULT getAllSourceFilesResult{S_OK};
    HRESULT getStepRangeResult{S_OK};
    uint32_t stepStartOffset{0};
    uint32_t stepEndOffset{0};
    HRESULT getLocalVariableNameResult{S_OK};
    DNCDbg::WSTRING localVariableName;
    bool isHoistedLocalInScopeResult{true};
    HRESULT getNextUserCodeILOffsetResult{S_OK};
    uint32_t nextUserCodeIlOffset{0};
    HRESULT getSequencePointResult{S_OK};
    DNCDbg::PDB::SequencePoint sequencePoint;
    // The sequence points of PDBReader::GetSequencePointByILOffset(), keyed by the method token and the IL offset. A
    // request that has no entry reports `getSequencePointResult` and `sequencePoint`, so a test either reports the
    // same sequence point for every code point through those fields, or lists the code points that report a
    // different sequence point.
    struct PdbSequencePoint
    {
        HRESULT result{S_OK};
        DNCDbg::PDB::SequencePoint sequencePoint;
    };
    std::map<std::pair<mdMethodDef, uint32_t>, PdbSequencePoint> sequencePoints;
    HRESULT getLocalConstantsResult{S_OK};
    std::vector<DNCDbg::PDB::LocalConstant> localConstants;
    std::unordered_map<uint32_t, uint32_t> moveNextToKickoff;
    std::unordered_map<uint32_t, uint32_t> kickoffToMoveNext;
    HRESULT getImportsAndAliasesResult{S_OK};
    DNCDbg::PDB::ImportsKind importsKind{DNCDbg::PDB::ImportsKind::ImportNamespace};
    std::vector<DNCDbg::PDB::Imports> imports;
    HRESULT getEmbeddedSourceResult{S_OK};
    std::string embeddedSource;
    HRESULT getBreakpointLocationsResult{S_OK};
    std::vector<DNCDbg::BreakpointLocation> breakpointLocations;

    // The method tokens, IL offsets and document indices passed to the PDB reader doubles, in call order.
    struct MethodRequest
    {
        mdMethodDef methodToken{mdMethodDefNil};
        uint32_t ilOffset{0};
    };
    struct LocalIndexRequest
    {
        mdMethodDef methodToken{mdMethodDefNil};
        uint32_t ilOffset{0};
        uint32_t localIndex{0};
    };
    std::vector<MethodRequest> getStepRangeRequests;
    std::vector<LocalIndexRequest> getLocalVariableNameRequests;
    std::vector<LocalIndexRequest> isHoistedLocalInScopeRequests;
    std::vector<MethodRequest> getNextUserCodeILOffsetRequests;
    std::vector<MethodRequest> getSequencePointRequests;
    std::vector<MethodRequest> getLocalConstantsRequests;
    std::vector<MethodRequest> getImportsAndAliasesRequests;
    std::vector<uint32_t> getEmbeddedSourceIndices;

    // The requests of PDBReader::GetBreakpointLocations(), in call order.
    struct BreakpointLocationsRequest
    {
        std::vector<mdMethodDef> methodTokens;
        uint32_t sourceFileIndex{0};
        DNCDbg::BreakpointLocation rangeToSearch;
    };
    std::vector<BreakpointLocationsRequest> getBreakpointLocationsRequests;

    // -------------------------------------------------------------------------
    // PDB reader doubles of the method ranges and of the breakpoint resolution
    // -------------------------------------------------------------------------

    HRESULT getMethodsRangesResult{S_OK};
    // The method ranges of the source files returned by GetMethodsRanges().
    std::unordered_map<uint32_t, std::vector<DNCDbg::PDB::MethodRange>> pdbMethodRanges;
    // The PDB handles and constructor tokens passed to GetMethodsRanges(), in call order.
    struct GetMethodsRangesRequest
    {
        mdhandle_t pdbHandle{nullptr};
        std::unordered_set<mdMethodDef> constrTokens;
    };
    std::vector<GetMethodsRangesRequest> getMethodsRangesRequests;

    HRESULT resolveBreakpointsResult{S_OK};
    // The breakpoints that PDBReader::ResolveBreakpoints() reports as resolved.
    struct PdbResolvedBreakpoint
    {
        mdMethodDef methodToken{mdMethodDefNil};
        int32_t startLine{0};
        int32_t startColumn{0};
        int32_t endLine{0};
        int32_t endColumn{0};
        uint32_t ilOffset{0};
    };
    std::vector<PdbResolvedBreakpoint> pdbResolvedBreakpoints;
    // The requests of PDBReader::ResolveBreakpoints(), in call order.
    struct ResolveBreakpointsRequest
    {
        mdhandle_t pdbHandle{nullptr};
        std::vector<mdMethodDef> methodTokens;
        // The token of the closest nested method, or 0 when the breakpoint belongs to no nested method (the resolver
        // reports 0, not mdMethodDefNil, in that case).
        mdMethodDef nestedMethodToken{0};
        uint32_t sourceFileIndex{0};
        int32_t sourceLine{0};
        int32_t sourceColumn{0};
    };
    std::vector<ResolveBreakpointsRequest> resolveBreakpointsRequests;

    // -------------------------------------------------------------------------
    // PDB reader doubles of the goto targets
    // -------------------------------------------------------------------------

    // The goto targets that PDBReader::GetGotoTarget() reports, keyed by the method token. A method whose position
    // has no executable code is stored with the result of the call and the reason that the reader reports. A token
    // that is not in the map fails the call without a reason, the same way as a method without sequence points.
    struct PdbGotoTarget
    {
        HRESULT result{S_OK};
        DNCDbg::PDB::SequencePoint sequencePoint;
        std::string reason;
    };
    std::map<mdMethodDef, PdbGotoTarget> gotoTargets;

    // The requests of PDBReader::GetGotoTarget(), in call order.
    struct GotoTargetRequest
    {
        mdhandle_t pdbHandle{nullptr};
        mdMethodDef methodToken{mdMethodDefNil};
        int32_t line{0};
        int32_t column{0};
    };
    std::vector<GotoTargetRequest> getGotoTargetRequests;

    // -------------------------------------------------------------------------
    // Source reference doubles
    // -------------------------------------------------------------------------

    // The global file indices that SourceReference::GetGlobalIndex() reports for a source reference.
    struct SourceReferenceEntry
    {
        int32_t sourceReference{0};
        DNCDbg::PDB::GlobalFileIndex globalIndex;
    };
    std::vector<SourceReferenceEntry> sourceReferenceEntries;

    // The SourceLink URLs that SourceReference::GetSourceURL() reports for a global file index.
    struct SourceUrlEntry
    {
        DNCDbg::PDB::GlobalFileIndex globalIndex;
        std::string url;
    };
    std::vector<SourceUrlEntry> sourceUrls;

    // The sources that SourceReference::LoadModule() and UnloadModule() report.
    std::vector<DNCDbg::Source> loadedSources;
    std::vector<DNCDbg::Source> unloadedSources;

    // The PDB handles and module addresses passed to the SourceReference doubles, in call order.
    struct ModuleRequest
    {
        mdhandle_t pdbHandle{nullptr};
        CORDB_ADDRESS modAddress{0};
    };
    std::vector<ModuleRequest> loadModuleRequests;
    std::vector<ModuleRequest> unloadModuleRequests;
    std::vector<ModuleRequest> addLoadedSourcesRequests;
    int32_t initializeCalls{0};
    int32_t cleanupCalls{0};

    // -------------------------------------------------------------------------
    // Async method stepping data, read by the async info layer
    // -------------------------------------------------------------------------

    // Results of the doubles. By default the method is a normal (not async) method, which the PDB reader
    // reports as an error.
    HRESULT getAsyncMethodSteppingInfoResult{E_FAIL};
    HRESULT getLastIlOffsetResult{S_OK};
    // The await blocks and the last user code IL offset reported for the method.
    std::vector<DNCDbg::PDB::AsyncAwaitInfoBlock> awaits;
    uint32_t lastIlOffset{0};
    // The method tokens passed to the doubles, in call order.
    std::vector<mdMethodDef> getAsyncMethodSteppingInfoRequests;
    std::vector<mdMethodDef> getLastIlOffsetRequests;

    // -------------------------------------------------------------------------
    // Fake debuggee objects
    // -------------------------------------------------------------------------

    // The fake processes and the modules created by the tests. The objects live until the stub is reset,
    // because the loaded symbols keep a reference to the module.
    std::deque<FakeProcess> processes;
    std::deque<FakeModule> modules;
    // The metadata of the fake modules. A module has no type definitions and no methods until a test adds them to
    // this metadata, so the debug sources layer finds no constructors of the module by default.
    FakeMetaDataImport metaDataImport;
};

// Returns the state of the test doubles.
DebugInfoStub &GetStub();

// Registers the PDB file at `pdbPath` in the stub: the PDB reader doubles open this file and report the given
// source files for it. The file names are mapped to the document indices the way the PDB reader does it, so a
// test defines only the source files of the PDB. A file that is already registered is replaced.
void AddPdbFile(const std::string &pdbPath, std::vector<StubSourceFile> sourceFiles = {});

// Builds a minimal Portable PDB metadata image. The PDB handles of the tests are created from these bytes, so
// the debug info layer owns a real PDB handle and the PDB reader doubles can tell the PDB files apart by it.
std::vector<uint8_t> MakePdbImage();

// Builds the image of a module whose CodeView debug directory entry points to the PDB file `pdbPath`. The image
// is built in the file layout when `fileLayout` is set and in the loaded layout otherwise. The optional header
// magic selects the PE32 (pe32Magic) or the PE32+ (pe32PlusMagic) image.
std::vector<uint8_t> MakeModuleImage(const std::string &pdbPath, bool fileLayout = false,
                                     uint16_t optionalHeaderMagic = pe32Magic);

// Builds the image of a module with an embedded PDB debug directory entry: the PDB image is stored in
// uncompressed deflate blocks, and `uncompressedSize` is the size that the MPDB header reports.
std::vector<uint8_t> MakeEmbeddedPdbModuleImage(const std::vector<uint8_t> &pdbImage, uint32_t uncompressedSize);

// Creates a fake process with the module image and a module of the process. The objects live until the stub is
// reset. The module is a loaded PE image (loaded layout) when `inMemory` is set and a PE image as a file (file
// layout) otherwise. The metadata of the module is the empty metadata of the stub, so a test that needs type
// definitions and methods adds them to GetStub().metaDataImport.
FakeModule &AddModule(std::vector<uint8_t> image, CORDB_ADDRESS baseAddress, bool inMemory);

// Loads the symbols of the module through DebugInfo::TryLoadModuleSymbols(), the way the debugger does it.
DNCDbg::Module LoadModuleSymbols(ICorDebugModule *pModule, const std::string &modulePath = pModuleFilePath);

// Adds a module at `modAddress` whose PDB file at `pdbPath` contains the given source files, and loads the
// symbols of the module. The PDB file is registered in the stub.
FakeModule &AddLoadedModule(const std::string &pdbPath, std::vector<StubSourceFile> sourceFiles = {},
                            CORDB_ADDRESS modAddress = firstModAddress);

} // namespace DebugInfoTestUtil

#endif // UNIT_TESTS_DEBUGINFO_DEBUGINFO_TEST_STUB_H
