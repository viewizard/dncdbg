// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Source references of the sources that are not available on disk (src/debuginfo/sourcereference.cpp): the source
// reference of an embedded or SourceLink source, the mapping between a source reference and its global file index,
// and the sources of a loaded module.
//
// The source reference layer is compiled under the SourceReferenceTest namespace against the real PDB reader, which
// is compiled under the PDBReaderTest namespace (see unit-tests/CMakeLists.txt), so the tests share the executable
// with the debug info tests, which use the source reference doubles of debuginfo_test_stub.cpp.
//
// The tests assemble Portable PDB images in memory (see PdbImageBuilder of pdbreader_test_util.h), so a test decides
// which documents the PDB has, which of them are embedded or mapped by SourceLink and which source files exist on
// disk. The source reference state is global, so every test starts and ends with the state cleared.

#include "debuginfo/sourcereference.h"
#include "unit-tests/debuginfo/pdbreader_test_util.h"
#include "unit-tests/utils/filesystem_test_util.h"
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace
{

namespace PDB = DNCDbg::PDB;
namespace SourceReference = DNCDbg::SourceReference;
namespace util = DnmdTestUtil;

using DNCDbg::Checksum;
using DNCDbg::Source;
using PdbReaderTestUtil::guidEmbeddedSource;
using PdbReaderTestUtil::guidSHA256;
using PdbReaderTestUtil::guidSourceLink;
using PdbReaderTestUtil::guidUnknownHashAlgorithm;
using PdbReaderTestUtil::hasCustomDebugInformationDocument;
using PdbReaderTestUtil::hasCustomDebugInformationModule;
using PdbReaderTestUtil::PdbImageBuilder;

// Module addresses of the modules under test.
constexpr CORDB_ADDRESS firstModAddress = 0x10000000U;
constexpr CORDB_ADDRESS secondModAddress = 0x20000000U;

// Document paths of the modules under test.
constexpr const char *pProgramPath = "/src/Program.cs";
constexpr const char *pOtherPath = "/src/Other.cs";

// The source references that the tests expect. Initialize() resets the source reference counter in every test, so
// the first registered source of a test has the first source reference.
constexpr int32_t firstSourceReference = 1;
constexpr int32_t secondSourceReference = 2;
constexpr int32_t thirdSourceReference = 3;
constexpr int32_t fourthSourceReference = 4;

// The source reference and the global file index that the outputs of a failed lookup hold: a test sets the outputs
// to these values before the call, so a change of the output is easy to spot.
constexpr int32_t unchangedSourceReference = 42;
constexpr uint32_t unchangedSourceFileIndex = 7U;

// The source reference of the local source that the tests put in the sources vector themselves. The source is not
// a source of a loaded module, so the layer keeps its entry as it is.
constexpr int32_t unregisteredSourceReference = 99;

// The SourceLink record of the tests: every source file under "/src" is mapped to the same path under
// "https://example.com".
constexpr const char *pSourceLinkJson = R"({"documents":{"/src/*":"https://example.com/src/*"}})";
constexpr const char *pProgramUrl = "https://example.com/src/Program.cs";
constexpr const char *pOtherUrl = "https://example.com/src/Other.cs";

// The prefix that GetSourceReference() puts in front of the local path of a source that is not available on disk or
// at a SourceLink URL.
constexpr const char *pExtractedSourcePathPrefix = "Source file extracted from PDB file. Original path: ";

// -----------------------------------------------------------------------------
// Helpers
// -----------------------------------------------------------------------------

// Returns the EmbeddedSource blob of a document: the size of the uncompressed source followed by the source data.
// The size is 0, because the source data is stored uncompressed. The tests need only the record of the document,
// so the source data is a short placeholder.
std::vector<uint8_t> MakeEmbeddedSourceBlob(const std::string &source)
{
    std::vector<uint8_t> blob;
    util::AppendU32(blob, 0);
    blob.insert(blob.end(), source.cbegin(), source.cend());
    return blob;
}

// Adds an EmbeddedSource record to the document row `documentRid` of `builder`.
void AddEmbeddedSourceRecord(PdbImageBuilder &builder, uint32_t documentRid)
{
    builder.AddCustomDebugInformation(hasCustomDebugInformationDocument, documentRid, guidEmbeddedSource,
                                      MakeEmbeddedSourceBlob("class Program {}"));
}

// Adds a document with the given path and an EmbeddedSource record for it to `builder`, and returns the row index
// of the document.
uint32_t AddEmbeddedSourceDocument(PdbImageBuilder &builder, const std::string &path)
{
    const uint32_t documentRid = builder.AddDocument(path);
    AddEmbeddedSourceRecord(builder, documentRid);
    return documentRid;
}

// Adds the SourceLink record of the module to `builder`. The record is the JSON object that maps the path patterns
// of the documents to the URL patterns of the source files.
void AddSourceLinkRecord(PdbImageBuilder &builder, const std::string &sourceLinkJson)
{
    builder.AddCustomDebugInformation(hasCustomDebugInformationModule, 1, guidSourceLink,
                                      std::vector<uint8_t>(sourceLinkJson.cbegin(), sourceLinkJson.cend()));
}

// The fields of a Source that the tests check.
struct ExpectedSource
{
    std::string name;
    std::string path;
    int32_t sourceReference{0};
    std::vector<Checksum> checksums;
};

// Checks that `globalIndex` holds the given module address and document index.
void ExpectGlobalFileIndex(const PDB::GlobalFileIndex &globalIndex, CORDB_ADDRESS modAddress, uint32_t sourceFileIndex)
{
    EXPECT_EQ(globalIndex.modAddress, modAddress);
    EXPECT_EQ(globalIndex.sourceFileIndex, sourceFileIndex);
}

// Checks that `source` holds the fields of `expected`.
void ExpectSource(const Source &source, const ExpectedSource &expected)
{
    EXPECT_EQ(source.name, expected.name);
    EXPECT_EQ(source.path, expected.path);
    EXPECT_EQ(source.sourceReference, expected.sourceReference);
    ASSERT_EQ(source.checksums.size(), expected.checksums.size());
    for (size_t index = 0; index < expected.checksums.size(); ++index)
    {
        EXPECT_EQ(source.checksums.at(index).algorithm, expected.checksums.at(index).algorithm);
        EXPECT_EQ(source.checksums.at(index).checksum, expected.checksums.at(index).checksum);
    }
}

// Checks that `sources` holds the expected sources in the reported order.
void ExpectSourcesInOrder(const std::vector<Source> &sources, const std::vector<ExpectedSource> &expectedSources)
{
    ASSERT_EQ(sources.size(), expectedSources.size());
    for (size_t index = 0; index < expectedSources.size(); ++index)
    {
        ExpectSource(sources.at(index), expectedSources.at(index));
    }
}

// Checks that `sources` holds the expected sources, regardless of the order in which the sources are reported.
// The expected sources must be in ascending source reference order, because the reported sources are sorted by
// source reference before the comparison: AddLoadedSourcesForModule() and UnloadModule() report the sources in the
// iteration order of the internal maps, which is unspecified.
void ExpectSourcesInAnyOrder(const std::vector<Source> &sources, const std::vector<ExpectedSource> &expectedSources)
{
    std::vector<Source> sortedSources = sources;
    std::sort(sortedSources.begin(), sortedSources.end(),
              [](const Source &left, const Source &right) { return left.sourceReference < right.sourceReference; });
    ExpectSourcesInOrder(sortedSources, expectedSources);
}

// The source reference state is global, so every test starts and ends with the state cleared. Initialize() also
// resets the source reference counter, so the source references of every test start from the first one.
class SourceReferenceLayerTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        SourceReference::Initialize();
    }

    void TearDown() override
    {
        SourceReference::Cleanup();
    }
};

// -----------------------------------------------------------------------------
// GetGlobalIndex()
// -----------------------------------------------------------------------------

TEST_F(SourceReferenceLayerTest, GetGlobalIndexRejectsUnknownSourceReference)
{
    PDB::GlobalFileIndex globalIndex{secondModAddress, unchangedSourceFileIndex};

    // A debug session without loaded modules has no source references.
    EXPECT_EQ(SourceReference::GetGlobalIndex(0, globalIndex), E_INVALIDARG);
    EXPECT_EQ(SourceReference::GetGlobalIndex(firstSourceReference, globalIndex), E_INVALIDARG);
    EXPECT_EQ(SourceReference::GetGlobalIndex(-1, globalIndex), E_INVALIDARG);
    // A failed lookup does not change the output.
    ExpectGlobalFileIndex(globalIndex, secondModAddress, unchangedSourceFileIndex);
}

TEST_F(SourceReferenceLayerTest, GetGlobalIndexReportsGlobalFileIndexOfSourceReference)
{
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, pProgramPath);
    AddEmbeddedSourceDocument(builder, pOtherPath);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), firstModAddress).size(), 2U);

    PDB::GlobalFileIndex globalIndex;
    ASSERT_EQ(SourceReference::GetGlobalIndex(firstSourceReference, globalIndex), S_OK);
    ExpectGlobalFileIndex(globalIndex, firstModAddress, 0U);
    ASSERT_EQ(SourceReference::GetGlobalIndex(secondSourceReference, globalIndex), S_OK);
    ExpectGlobalFileIndex(globalIndex, firstModAddress, 1U);

    // The document with the same index in another module has its own source reference.
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), secondModAddress).size(), 2U);
    ASSERT_EQ(SourceReference::GetGlobalIndex(thirdSourceReference, globalIndex), S_OK);
    ExpectGlobalFileIndex(globalIndex, secondModAddress, 0U);
    ASSERT_EQ(SourceReference::GetGlobalIndex(fourthSourceReference, globalIndex), S_OK);
    ExpectGlobalFileIndex(globalIndex, secondModAddress, 1U);
}

// -----------------------------------------------------------------------------
// GetSourceReference()
// -----------------------------------------------------------------------------

TEST_F(SourceReferenceLayerTest, GetSourceReferenceRejectsUnknownGlobalFileIndex)
{
    int32_t sourceReference = unchangedSourceReference;
    std::string sourceFilePath = "source";

    EXPECT_EQ(SourceReference::GetSourceReference({firstModAddress, 0U}, sourceReference, sourceFilePath),
              E_INVALIDARG);
    // A failed lookup does not change the outputs.
    EXPECT_EQ(sourceReference, unchangedSourceReference);
    EXPECT_EQ(sourceFilePath, "source");
}

TEST_F(SourceReferenceLayerTest, GetSourceReferenceReportsExtractedSourcePath)
{
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, pProgramPath);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), firstModAddress).size(), 1U);

    int32_t sourceReference = 0;
    std::string sourceFilePath = pProgramPath;
    ASSERT_EQ(SourceReference::GetSourceReference({firstModAddress, 0U}, sourceReference, sourceFilePath), S_OK);
    EXPECT_EQ(sourceReference, firstSourceReference);
    // The source is read from the PDB file, so the corrected path of the stack frame carries the prefix of an
    // extracted source in front of the original path.
    EXPECT_EQ(sourceFilePath, std::string(pExtractedSourcePathPrefix) + pProgramPath);
}

TEST_F(SourceReferenceLayerTest, GetSourceReferenceReportsSourceLinkUrl)
{
    PdbImageBuilder builder;
    builder.AddDocument(pProgramPath);
    AddSourceLinkRecord(builder, pSourceLinkJson);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), firstModAddress).size(), 1U);

    int32_t sourceReference = 0;
    std::string sourceFilePath = pProgramPath;
    ASSERT_EQ(SourceReference::GetSourceReference({firstModAddress, 0U}, sourceReference, sourceFilePath), S_OK);
    EXPECT_EQ(sourceReference, firstSourceReference);
    // A SourceLink source is available at its URL, so the URL replaces the local path of the stack frame.
    EXPECT_EQ(sourceFilePath, pProgramUrl);
}

TEST_F(SourceReferenceLayerTest, GetSourceReferenceRejectsSourceOnDisk)
{
    const FileSystemTestUtil::TestDirectory tempDir;
    const std::filesystem::path sourcePath = tempDir.Path() / "Program.cs";
    FileSystemTestUtil::CreateTestFile(sourcePath);
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, sourcePath.generic_u8string());
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    // A source file that exists on disk needs no source reference.
    EXPECT_TRUE(SourceReference::LoadModule(instance.Handle(), firstModAddress).empty());

    int32_t sourceReference = unchangedSourceReference;
    std::string sourceFilePath = "source";
    EXPECT_EQ(SourceReference::GetSourceReference({firstModAddress, 0U}, sourceReference, sourceFilePath),
              E_INVALIDARG);
    EXPECT_EQ(sourceReference, unchangedSourceReference);
    EXPECT_EQ(sourceFilePath, "source");
}

// -----------------------------------------------------------------------------
// GetSourceURL()
// -----------------------------------------------------------------------------

TEST_F(SourceReferenceLayerTest, GetSourceURLRejectsUnknownGlobalFileIndex)
{
    std::string url = "url";

    EXPECT_EQ(SourceReference::GetSourceURL({firstModAddress, 0U}, url), E_INVALIDARG);
    // A failed lookup does not change the output.
    EXPECT_EQ(url, "url");
}

TEST_F(SourceReferenceLayerTest, GetSourceURLRejectsEmbeddedSource)
{
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, pProgramPath);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), firstModAddress).size(), 1U);

    // An embedded source has no SourceLink URL.
    std::string url = "url";
    EXPECT_EQ(SourceReference::GetSourceURL({firstModAddress, 0U}, url), E_INVALIDARG);
    EXPECT_EQ(url, "url");
}

TEST_F(SourceReferenceLayerTest, GetSourceURLReportsSourceLinkUrl)
{
    PdbImageBuilder builder;
    builder.AddDocument(pProgramPath);
    AddSourceLinkRecord(builder, pSourceLinkJson);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), firstModAddress).size(), 1U);

    std::string url;
    ASSERT_EQ(SourceReference::GetSourceURL({firstModAddress, 0U}, url), S_OK);
    EXPECT_EQ(url, pProgramUrl);
}

// -----------------------------------------------------------------------------
// LoadModule()
// -----------------------------------------------------------------------------

TEST_F(SourceReferenceLayerTest, LoadModuleAcceptsModuleWithoutSources)
{
    // A PDB without embedded sources and without a SourceLink record registers no source reference.
    PdbImageBuilder builder;
    builder.AddDocument(pProgramPath);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    EXPECT_TRUE(SourceReference::LoadModule(instance.Handle(), firstModAddress).empty());

    PDB::GlobalFileIndex globalIndex;
    EXPECT_EQ(SourceReference::GetGlobalIndex(firstSourceReference, globalIndex), E_INVALIDARG);
}

TEST_F(SourceReferenceLayerTest, LoadModuleAcceptsNullPdbHandle)
{
    // The PDB reader rejects a null PDB handle, so the module registers no source reference.
    EXPECT_TRUE(SourceReference::LoadModule(nullptr, firstModAddress).empty());

    PDB::GlobalFileIndex globalIndex;
    EXPECT_EQ(SourceReference::GetGlobalIndex(firstSourceReference, globalIndex), E_INVALIDARG);
}

TEST_F(SourceReferenceLayerTest, LoadModuleReportsEmbeddedSource)
{
    const std::vector<uint8_t> hash{0x01, 0xab, 0x00, 0xff};
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument(pProgramPath, guidSHA256, hash);
    AddEmbeddedSourceRecord(builder, documentRid);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    const std::vector<Source> sources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInOrder(sources,
                         {{"Program.cs", pProgramPath, firstSourceReference, {Checksum{"SHA256", "01ab00ff"}}}});

    PDB::GlobalFileIndex globalIndex;
    ASSERT_EQ(SourceReference::GetGlobalIndex(firstSourceReference, globalIndex), S_OK);
    ExpectGlobalFileIndex(globalIndex, firstModAddress, 0U);
}

TEST_F(SourceReferenceLayerTest, LoadModuleSkipsChecksumsWithoutHashInformation)
{
    // A document without hash information, a document with a hash algorithm but no hash and a document with an
    // unknown hash algorithm say nothing about the source content, so no checksum is reported.
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, "/src/NoHash.cs");
    const uint32_t emptyHashDocumentRid = builder.AddDocument("/src/EmptyHash.cs", guidSHA256, {});
    AddEmbeddedSourceRecord(builder, emptyHashDocumentRid);
    const uint32_t unknownAlgorithmDocumentRid =
        builder.AddDocument("/src/UnknownHash.cs", guidUnknownHashAlgorithm, {0x01, 0x02});
    AddEmbeddedSourceRecord(builder, unknownAlgorithmDocumentRid);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    const std::vector<Source> sources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInOrder(sources, {{"NoHash.cs", "/src/NoHash.cs", firstSourceReference},
                                   {"EmptyHash.cs", "/src/EmptyHash.cs", secondSourceReference},
                                   {"UnknownHash.cs", "/src/UnknownHash.cs", thirdSourceReference}});
}

TEST_F(SourceReferenceLayerTest, LoadModuleReportsEmbeddedSourcesInDocumentOrder)
{
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, pProgramPath);
    AddEmbeddedSourceDocument(builder, pOtherPath);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    // The sources are reported in the PDB document order, so the first document has the first source reference.
    const std::vector<Source> sources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInOrder(
        sources, {{"Program.cs", pProgramPath, firstSourceReference}, {"Other.cs", pOtherPath, secondSourceReference}});
}

TEST_F(SourceReferenceLayerTest, LoadModuleSkipsEmbeddedSourceOnDisk)
{
    const FileSystemTestUtil::TestDirectory tempDir;
    const std::filesystem::path sourcePath = tempDir.Path() / "Program.cs";
    FileSystemTestUtil::CreateTestFile(sourcePath);
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, sourcePath.generic_u8string());
    AddEmbeddedSourceDocument(builder, pOtherPath);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    // The source file of the first document exists on disk, so only the second document gets a source reference.
    const std::vector<Source> sources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInOrder(sources, {{"Other.cs", pOtherPath, firstSourceReference}});

    PDB::GlobalFileIndex globalIndex;
    ASSERT_EQ(SourceReference::GetGlobalIndex(firstSourceReference, globalIndex), S_OK);
    ExpectGlobalFileIndex(globalIndex, firstModAddress, 1U);
    EXPECT_EQ(SourceReference::GetGlobalIndex(secondSourceReference, globalIndex), E_INVALIDARG);
}

TEST_F(SourceReferenceLayerTest, LoadModuleRegistersSourceWhenPathIsDirectory)
{
    // A directory at the document path is not a source file, so the source is read from the PDB file.
    const FileSystemTestUtil::TestDirectory tempDir;
    const std::string directoryPath = tempDir.Path().generic_u8string();
    const std::string directoryName = tempDir.Path().filename().generic_u8string();
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, directoryPath);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    const std::vector<Source> sources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInOrder(sources, {{directoryName, directoryPath, firstSourceReference}});
}

TEST_F(SourceReferenceLayerTest, LoadModuleReportsSourceLinkSource)
{
    PdbImageBuilder builder;
    builder.AddDocument(pProgramPath);
    builder.AddDocument("/other/Other.cs");
    AddSourceLinkRecord(builder, pSourceLinkJson);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    // Only the document that the SourceLink record maps is reported, with the URL instead of the local path.
    const std::vector<Source> sources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInOrder(sources, {{"Program.cs", pProgramUrl, firstSourceReference}});

    std::string url;
    ASSERT_EQ(SourceReference::GetSourceURL({firstModAddress, 0U}, url), S_OK);
    EXPECT_EQ(url, pProgramUrl);
}

TEST_F(SourceReferenceLayerTest, LoadModulePrefersEmbeddedSourceOverSourceLink)
{
    // The document has an embedded source and is mapped by SourceLink: the embedded source is used, because it does
    // not require a download.
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, pProgramPath);
    AddSourceLinkRecord(builder, pSourceLinkJson);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    const std::vector<Source> sources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInOrder(sources, {{"Program.cs", pProgramPath, firstSourceReference}});

    std::string url = "url";
    EXPECT_EQ(SourceReference::GetSourceURL({firstModAddress, 0U}, url), E_INVALIDARG);
    EXPECT_EQ(url, "url");

    int32_t sourceReference = 0;
    std::string sourceFilePath = pProgramPath;
    ASSERT_EQ(SourceReference::GetSourceReference({firstModAddress, 0U}, sourceReference, sourceFilePath), S_OK);
    EXPECT_EQ(sourceReference, firstSourceReference);
    EXPECT_EQ(sourceFilePath, std::string(pExtractedSourcePathPrefix) + pProgramPath);
}

TEST_F(SourceReferenceLayerTest, LoadModuleReportsEmbeddedAndSourceLinkSources)
{
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, pProgramPath);
    builder.AddDocument(pOtherPath);
    AddSourceLinkRecord(builder, pSourceLinkJson);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    // The embedded source is registered first, then the SourceLink source of the other document. The SourceLink
    // record maps both documents, but the source that has an EmbeddedSource record is not registered again.
    const std::vector<Source> sources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInOrder(
        sources, {{"Program.cs", pProgramPath, firstSourceReference}, {"Other.cs", pOtherUrl, secondSourceReference}});

    std::string url = "url";
    EXPECT_EQ(SourceReference::GetSourceURL({firstModAddress, 0U}, url), E_INVALIDARG);
    EXPECT_EQ(url, "url");
    ASSERT_EQ(SourceReference::GetSourceURL({firstModAddress, 1U}, url), S_OK);
    EXPECT_EQ(url, pOtherUrl);
}

TEST_F(SourceReferenceLayerTest, LoadModuleAcceptsMalformedSourceLink)
{
    // A malformed SourceLink record does not fail the load of the module sources: the embedded sources are still
    // registered.
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, pProgramPath);
    AddSourceLinkRecord(builder, "not a json");
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    const std::vector<Source> sources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInOrder(sources, {{"Program.cs", pProgramPath, firstSourceReference}});
}

TEST_F(SourceReferenceLayerTest, LoadModuleSkipsSourceLinkSourceOnDisk)
{
    const FileSystemTestUtil::TestDirectory tempDir;
    const std::filesystem::path existingSourcePath = tempDir.Path() / "Program.cs";
    FileSystemTestUtil::CreateTestFile(existingSourcePath);
    const std::filesystem::path missingSourcePath = tempDir.Path() / "Other.cs";
    PdbImageBuilder builder;
    builder.AddDocument(existingSourcePath.generic_u8string());
    builder.AddDocument(missingSourcePath.generic_u8string());
    // The SourceLink record maps every file of the test directory to the same file name under "https://example.com".
    const std::string sourceLinkJson =
        R"({"documents":{")" + tempDir.Path().generic_u8string() + R"(/*":"https://example.com/*"}})";
    AddSourceLinkRecord(builder, sourceLinkJson);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    // The source file of the first document exists on disk, so only the second document gets a source reference.
    const std::vector<Source> sources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInOrder(sources, {{"Other.cs", "https://example.com/Other.cs", firstSourceReference}});
}

TEST_F(SourceReferenceLayerTest, LoadModuleRegistersDuplicateEmbeddedRecordsOnce)
{
    // A PDB with more than one EmbeddedSource record for a document registers the document once, so the module gets
    // a single source reference.
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument(pProgramPath);
    AddEmbeddedSourceRecord(builder, documentRid);
    AddEmbeddedSourceRecord(builder, documentRid);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    const std::vector<Source> sources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInOrder(sources, {{"Program.cs", pProgramPath, firstSourceReference}});

    PDB::GlobalFileIndex globalIndex;
    EXPECT_EQ(SourceReference::GetGlobalIndex(secondSourceReference, globalIndex), E_INVALIDARG);
    ASSERT_EQ(SourceReference::GetGlobalIndex(firstSourceReference, globalIndex), S_OK);
    ExpectGlobalFileIndex(globalIndex, firstModAddress, 0U);
}

TEST_F(SourceReferenceLayerTest, LoadModuleDoesNotRegisterLoadedModuleSourcesAgain)
{
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, pProgramPath);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    const std::vector<Source> sources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInOrder(sources, {{"Program.cs", pProgramPath, firstSourceReference}});

    // The sources of the module are already registered, so loading them again registers nothing and reports no
    // sources.
    EXPECT_TRUE(SourceReference::LoadModule(instance.Handle(), firstModAddress).empty());

    PDB::GlobalFileIndex globalIndex;
    EXPECT_EQ(SourceReference::GetGlobalIndex(secondSourceReference, globalIndex), E_INVALIDARG);
    ASSERT_EQ(SourceReference::GetGlobalIndex(firstSourceReference, globalIndex), S_OK);
    ExpectGlobalFileIndex(globalIndex, firstModAddress, 0U);
}

TEST_F(SourceReferenceLayerTest, LoadModuleAssignsUniqueSourceReferencesToModules)
{
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, pProgramPath);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    const std::vector<Source> firstSources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    const std::vector<Source> secondSources = SourceReference::LoadModule(instance.Handle(), secondModAddress);
    ExpectSourcesInOrder(firstSources, {{"Program.cs", pProgramPath, firstSourceReference}});
    ExpectSourcesInOrder(secondSources, {{"Program.cs", pProgramPath, secondSourceReference}});

    int32_t sourceReference = 0;
    std::string sourceFilePath = pProgramPath;
    ASSERT_EQ(SourceReference::GetSourceReference({firstModAddress, 0U}, sourceReference, sourceFilePath), S_OK);
    EXPECT_EQ(sourceReference, firstSourceReference);
    sourceFilePath = pProgramPath;
    ASSERT_EQ(SourceReference::GetSourceReference({secondModAddress, 0U}, sourceReference, sourceFilePath), S_OK);
    EXPECT_EQ(sourceReference, secondSourceReference);
    EXPECT_EQ(sourceFilePath, std::string(pExtractedSourcePathPrefix) + pProgramPath);
}

// -----------------------------------------------------------------------------
// AddLoadedSourcesForModule()
// -----------------------------------------------------------------------------

TEST_F(SourceReferenceLayerTest, AddLoadedSourcesForModuleAppendsSourcesOfModule)
{
    const std::vector<uint8_t> hash{0x01, 0xab, 0x00, 0xff};
    PdbImageBuilder builder;
    const uint32_t programRid = builder.AddDocument(pProgramPath, guidSHA256, hash);
    AddEmbeddedSourceRecord(builder, programRid);
    builder.AddDocument(pOtherPath);
    AddSourceLinkRecord(builder, pSourceLinkJson);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), firstModAddress).size(), 2U);
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), secondModAddress).size(), 2U);

    // The sources are appended to the existing content of the vector, and only the sources of the requested module
    // are added.
    std::vector<Source> sources{Source("/local/Local.cs", unregisteredSourceReference)};
    SourceReference::AddLoadedSourcesForModule(instance.Handle(), firstModAddress, sources);
    ExpectSourcesInAnyOrder(sources,
                            {{"Program.cs", pProgramPath, firstSourceReference, {Checksum{"SHA256", "01ab00ff"}}},
                             {"Other.cs", pOtherUrl, secondSourceReference},
                             {"Local.cs", "/local/Local.cs", unregisteredSourceReference}});

    SourceReference::AddLoadedSourcesForModule(instance.Handle(), secondModAddress, sources);
    ExpectSourcesInAnyOrder(sources,
                            {{"Program.cs", pProgramPath, firstSourceReference, {Checksum{"SHA256", "01ab00ff"}}},
                             {"Other.cs", pOtherUrl, secondSourceReference},
                             {"Program.cs", pProgramPath, thirdSourceReference, {Checksum{"SHA256", "01ab00ff"}}},
                             {"Other.cs", pOtherUrl, fourthSourceReference},
                             {"Local.cs", "/local/Local.cs", unregisteredSourceReference}});
}

TEST_F(SourceReferenceLayerTest, AddLoadedSourcesForModuleReportsNothingForUnknownModule)
{
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, pProgramPath);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), firstModAddress).size(), 1U);

    std::vector<Source> sources{Source("/local/Local.cs", unregisteredSourceReference)};
    SourceReference::AddLoadedSourcesForModule(instance.Handle(), secondModAddress, sources);
    ExpectSourcesInAnyOrder(sources, {{"Local.cs", "/local/Local.cs", unregisteredSourceReference}});
}

TEST_F(SourceReferenceLayerTest, AddLoadedSourcesForModuleReportsNothingAfterUnload)
{
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, pProgramPath);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), firstModAddress).size(), 1U);
    ASSERT_EQ(SourceReference::UnloadModule(instance.Handle(), firstModAddress).size(), 1U);

    std::vector<Source> sources{Source("/local/Local.cs", unregisteredSourceReference)};
    SourceReference::AddLoadedSourcesForModule(instance.Handle(), firstModAddress, sources);
    ExpectSourcesInAnyOrder(sources, {{"Local.cs", "/local/Local.cs", unregisteredSourceReference}});
}

TEST_F(SourceReferenceLayerTest, AddLoadedSourcesForModuleSkipsSourcesWhenPdbHandleInvalid)
{
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, pProgramPath);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), firstModAddress).size(), 1U);

    // The source files cannot be read with a null PDB handle, so the sources of the module are skipped.
    std::vector<Source> sources{Source("/local/Local.cs", unregisteredSourceReference)};
    SourceReference::AddLoadedSourcesForModule(nullptr, firstModAddress, sources);
    ExpectSourcesInAnyOrder(sources, {{"Local.cs", "/local/Local.cs", unregisteredSourceReference}});
}

// -----------------------------------------------------------------------------
// UnloadModule()
// -----------------------------------------------------------------------------

TEST_F(SourceReferenceLayerTest, UnloadModuleReportsRemovedSources)
{
    const std::vector<uint8_t> hash{0x01, 0xab, 0x00, 0xff};
    PdbImageBuilder builder;
    const uint32_t programRid = builder.AddDocument(pProgramPath, guidSHA256, hash);
    AddEmbeddedSourceRecord(builder, programRid);
    builder.AddDocument(pOtherPath);
    AddSourceLinkRecord(builder, pSourceLinkJson);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), firstModAddress).size(), 2U);
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), secondModAddress).size(), 2U);

    const std::vector<Source> removedSources = SourceReference::UnloadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInAnyOrder(removedSources,
                            {{"Program.cs", pProgramPath, firstSourceReference, {Checksum{"SHA256", "01ab00ff"}}},
                             {"Other.cs", pOtherUrl, secondSourceReference}});

    // The source references of the unloaded module are no longer known, and the sources of the other module stay
    // registered.
    PDB::GlobalFileIndex globalIndex;
    EXPECT_EQ(SourceReference::GetGlobalIndex(firstSourceReference, globalIndex), E_INVALIDARG);
    EXPECT_EQ(SourceReference::GetGlobalIndex(secondSourceReference, globalIndex), E_INVALIDARG);
    ASSERT_EQ(SourceReference::GetGlobalIndex(thirdSourceReference, globalIndex), S_OK);
    ExpectGlobalFileIndex(globalIndex, secondModAddress, 0U);

    int32_t sourceReference = unchangedSourceReference;
    std::string sourceFilePath = "source";
    EXPECT_EQ(SourceReference::GetSourceReference({firstModAddress, 0U}, sourceReference, sourceFilePath),
              E_INVALIDARG);
    EXPECT_EQ(sourceReference, unchangedSourceReference);
    EXPECT_EQ(sourceFilePath, "source");

    sourceFilePath = pProgramPath;
    ASSERT_EQ(SourceReference::GetSourceReference({secondModAddress, 0U}, sourceReference, sourceFilePath), S_OK);
    EXPECT_EQ(sourceReference, thirdSourceReference);
    EXPECT_EQ(sourceFilePath, std::string(pExtractedSourcePathPrefix) + pProgramPath);

    std::string url = "url";
    EXPECT_EQ(SourceReference::GetSourceURL({firstModAddress, 1U}, url), E_INVALIDARG);
    EXPECT_EQ(url, "url");
    ASSERT_EQ(SourceReference::GetSourceURL({secondModAddress, 1U}, url), S_OK);
    EXPECT_EQ(url, pOtherUrl);
}

TEST_F(SourceReferenceLayerTest, UnloadModuleReportsNothingForUnknownModule)
{
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, pProgramPath);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), firstModAddress).size(), 1U);

    EXPECT_TRUE(SourceReference::UnloadModule(instance.Handle(), secondModAddress).empty());

    // The sources of the loaded module stay registered.
    PDB::GlobalFileIndex globalIndex;
    ASSERT_EQ(SourceReference::GetGlobalIndex(firstSourceReference, globalIndex), S_OK);
    ExpectGlobalFileIndex(globalIndex, firstModAddress, 0U);
}

TEST_F(SourceReferenceLayerTest, UnloadModuleReportsNothingForModuleWithoutSources)
{
    PdbImageBuilder builder;
    builder.AddDocument(pProgramPath);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    EXPECT_TRUE(SourceReference::UnloadModule(instance.Handle(), firstModAddress).empty());
}

TEST_F(SourceReferenceLayerTest, UnloadModuleKeepsSourceReferenceCounter)
{
    PdbImageBuilder builder;
    builder.AddDocument(pProgramPath);
    AddSourceLinkRecord(builder, pSourceLinkJson);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    const std::vector<Source> firstSources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInOrder(firstSources, {{"Program.cs", pProgramUrl, firstSourceReference}});
    const std::vector<Source> removedSources = SourceReference::UnloadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInAnyOrder(removedSources, {{"Program.cs", pProgramUrl, firstSourceReference}});

    // The source reference counter is not reset by UnloadModule(), so the source gets a new source reference.
    const std::vector<Source> secondSources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInOrder(secondSources, {{"Program.cs", pProgramUrl, secondSourceReference}});

    PDB::GlobalFileIndex globalIndex;
    EXPECT_EQ(SourceReference::GetGlobalIndex(firstSourceReference, globalIndex), E_INVALIDARG);
    std::string url;
    ASSERT_EQ(SourceReference::GetSourceURL({firstModAddress, 0U}, url), S_OK);
    EXPECT_EQ(url, pProgramUrl);
}

TEST_F(SourceReferenceLayerTest, UnloadModuleRemovesSourcesWhenPdbHandleInvalid)
{
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, pProgramPath);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), firstModAddress).size(), 1U);

    // The source files cannot be read with a null PDB handle, so the removed sources are not reported, but the
    // sources of the module are still unregistered.
    EXPECT_TRUE(SourceReference::UnloadModule(nullptr, firstModAddress).empty());

    PDB::GlobalFileIndex globalIndex;
    EXPECT_EQ(SourceReference::GetGlobalIndex(firstSourceReference, globalIndex), E_INVALIDARG);
    int32_t sourceReference = unchangedSourceReference;
    std::string sourceFilePath = "source";
    EXPECT_EQ(SourceReference::GetSourceReference({firstModAddress, 0U}, sourceReference, sourceFilePath),
              E_INVALIDARG);
    EXPECT_EQ(sourceReference, unchangedSourceReference);
    EXPECT_EQ(sourceFilePath, "source");
}

// -----------------------------------------------------------------------------
// Initialize() and Cleanup()
// -----------------------------------------------------------------------------

TEST_F(SourceReferenceLayerTest, InitializeResetsSourceReferences)
{
    PdbImageBuilder builder;
    AddEmbeddedSourceDocument(builder, pProgramPath);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), firstModAddress).size(), 1U);

    SourceReference::Initialize();

    // The state of the layer and the source reference counter are reset, so the sources of the next debug session
    // start from the first source reference.
    PDB::GlobalFileIndex globalIndex;
    EXPECT_EQ(SourceReference::GetGlobalIndex(firstSourceReference, globalIndex), E_INVALIDARG);
    int32_t sourceReference = unchangedSourceReference;
    std::string sourceFilePath = "source";
    EXPECT_EQ(SourceReference::GetSourceReference({firstModAddress, 0U}, sourceReference, sourceFilePath),
              E_INVALIDARG);
    EXPECT_EQ(sourceReference, unchangedSourceReference);
    EXPECT_EQ(sourceFilePath, "source");

    const std::vector<Source> sources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInOrder(sources, {{"Program.cs", pProgramPath, firstSourceReference}});
    ASSERT_EQ(SourceReference::GetGlobalIndex(firstSourceReference, globalIndex), S_OK);
    ExpectGlobalFileIndex(globalIndex, firstModAddress, 0U);
}

TEST_F(SourceReferenceLayerTest, CleanupClearsSourcesButKeepsSourceReferencesUnique)
{
    PdbImageBuilder builder;
    builder.AddDocument(pProgramPath);
    AddSourceLinkRecord(builder, pSourceLinkJson);
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    ASSERT_EQ(SourceReference::LoadModule(instance.Handle(), firstModAddress).size(), 1U);

    SourceReference::Cleanup();

    // The state of the layer is cleared, but the source reference counter is not reset, so source references stay
    // unique across debug sessions.
    PDB::GlobalFileIndex globalIndex;
    EXPECT_EQ(SourceReference::GetGlobalIndex(firstSourceReference, globalIndex), E_INVALIDARG);
    std::string url;
    EXPECT_EQ(SourceReference::GetSourceURL({firstModAddress, 0U}, url), E_INVALIDARG);
    std::vector<Source> loadedSources{Source("/local/Local.cs", unregisteredSourceReference)};
    SourceReference::AddLoadedSourcesForModule(instance.Handle(), firstModAddress, loadedSources);
    ExpectSourcesInAnyOrder(loadedSources, {{"Local.cs", "/local/Local.cs", unregisteredSourceReference}});

    const std::vector<Source> sources = SourceReference::LoadModule(instance.Handle(), firstModAddress);
    ExpectSourcesInOrder(sources, {{"Program.cs", pProgramUrl, secondSourceReference}});
    ASSERT_EQ(SourceReference::GetSourceURL({firstModAddress, 0U}, url), S_OK);
    EXPECT_EQ(url, pProgramUrl);
}

} // unnamed namespace
