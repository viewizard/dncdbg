// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Portable PDB reader (src/debuginfo/pdbreader.cpp): the PDB file itself, the documents, the method ranges and
// sequence points, the local scopes with their variables, constants and import scopes, the async method stepping
// information, the state machine methods, the embedded sources and the SourceLink JSON.
//
// The real PDB reader is compiled under the PDBReaderTest namespace (see unit-tests/CMakeLists.txt), so the tests
// share the executable with the debug info tests, which use the PDB reader doubles of debuginfo_test_stub.cpp.
//
// The tests assemble Portable PDB images in memory from the Portable PDB specification (see PdbImageBuilder and
// SequencePointsBlobBuilder of pdbreader_test_util.h), so a test decides what the PDB contains and checks how the
// reader reports it. The source file map and the PDB files on disk are the only state that the tests share, so
// every test that uses the map starts and ends with an empty map, and the files are created in a temporary
// directory of the test.

#include "debuginfo/pdbreader.h"
#include "debuginfo/sourcefilemap.h"
// The raw deflate stream of the compressed embedded source tests is built by MakeDeflateStream() of the debug
// info test helpers, since this build of miniz has no compression API.
#include "unit-tests/debuginfo/debuginfo_test_util.h"
#include "unit-tests/debuginfo/pdbreader_test_util.h"
#include "unit-tests/utils/filesystem_test_util.h"
#include "utils/utftoupper.h"
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <limits>

namespace
{

namespace PDB = DNCDbg::PDB;
namespace PDBReader = DNCDbg::PDBReader;
namespace util = DnmdTestUtil;

using DNCDbg::BreakpointLocation;
using DNCDbg::PDBInfo;
using DNCDbg::WSTRING;
using DNCDbg::PDB::AsyncAwaitInfoBlock;
using DNCDbg::PDB::Imports;
using DNCDbg::PDB::ImportsKind;
using DNCDbg::PDB::LocalConstant;
using DNCDbg::PDB::MethodRange;
using DNCDbg::PDB::ResolvedBreakpoint;
using DNCDbg::PDB::SequencePoint;
using DNCDbg::PDB::SourceNameMap;
using DNCDbg::PDBReader::SequencePointsBuffer;
using DNCDbg::PDBReader::SourceFileIndexWithName;
using DNCDbg::PDBReader::SourceFileIndexWithNameAndURL;
using DNCDbg::SourceFileMap::SetSourceFileMap;
using PdbReaderTestUtil::guidAsyncMethodSteppingInformation;
using PdbReaderTestUtil::guidEmbeddedSource;
using PdbReaderTestUtil::guidSHA1;
using PdbReaderTestUtil::guidSHA256;
using PdbReaderTestUtil::guidSourceLink;
using PdbReaderTestUtil::guidStateMachineHoistedLocalScopes;
using PdbReaderTestUtil::guidUnknownHashAlgorithm;
using PdbReaderTestUtil::guidUnknownKind;
using PdbReaderTestUtil::hasCustomDebugInformationDocument;
using PdbReaderTestUtil::hasCustomDebugInformationMethodDef;
using PdbReaderTestUtil::hasCustomDebugInformationModule;
using PdbReaderTestUtil::MakeAsyncMethodSteppingInfoBlob;
using PdbReaderTestUtil::PdbImageBuilder;
using PdbReaderTestUtil::SequencePointsBlobBuilder;

// -----------------------------------------------------------------------------
// Images, files and fixtures shared by the tests
// -----------------------------------------------------------------------------

// Method tokens of the modules under test. The methods of a Portable PDB are addressed by the 1-based MethodDef
// row index, so the tokens match the row order of the MethodDebugInformation table.
constexpr mdMethodDef firstMethodToken = TokenFromRid(1U, mdtMethodDef);
constexpr mdMethodDef secondMethodToken = TokenFromRid(2U, mdtMethodDef);
constexpr mdMethodDef thirdMethodToken = TokenFromRid(3U, mdtMethodDef);
constexpr mdMethodDef fourthMethodToken = TokenFromRid(4U, mdtMethodDef);

// The sequence points of the methods that MakeSequencePointsImage() and MakeSequencePointsWithHiddenImage()
// build: the first statement is on line 10 (columns 5-20) at IL offset 0, the second one is on line 11 (columns
// 5-25) at IL offset 20, and the third one is on line 12 (columns 5-30) at IL offset 40 after a hidden sequence
// point at IL offset 30.
constexpr uint32_t firstSequencePointIlOffset = 0;
constexpr int32_t firstSequencePointStartLine = 10;
constexpr int32_t firstSequencePointStartColumn = 5;
constexpr int32_t firstSequencePointEndLine = 10;
constexpr int32_t firstSequencePointEndColumn = 20;
constexpr uint32_t secondSequencePointIlOffset = 20;
constexpr int32_t secondSequencePointStartLine = 11;
constexpr int32_t secondSequencePointStartColumn = 5;
constexpr int32_t secondSequencePointEndLine = 11;
constexpr int32_t secondSequencePointEndColumn = 25;
constexpr uint32_t hiddenSequencePointIlOffset = 30;
constexpr uint32_t thirdSequencePointIlOffset = 40;
constexpr int32_t thirdSequencePointStartLine = 12;
constexpr int32_t thirdSequencePointStartColumn = 5;
constexpr int32_t thirdSequencePointEndLine = 12;
constexpr int32_t thirdSequencePointEndColumn = 30;

// Returns a Portable PDB image of a module with a single document `path`.
std::vector<uint8_t> MakeDocumentImage(const std::string &path)
{
    PdbImageBuilder builder;
    builder.AddDocument(path);
    return builder.Build();
}

// Returns a Portable PDB image of a module with a single document `path` and a single method with a sequence
// point at IL offset 0 (line 10, columns 5-20) and another one at IL offset 20 (line 11, columns 5-25).
std::vector<uint8_t> MakeSequencePointsImage(const std::string &path)
{
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument(path);
    SequencePointsBlobBuilder seqPointsBuilder;
    seqPointsBuilder
        .AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine, firstSequencePointStartColumn,
                          firstSequencePointEndLine, firstSequencePointEndColumn)
        .AddSequencePoint(secondSequencePointIlOffset, secondSequencePointStartLine, secondSequencePointStartColumn,
                          secondSequencePointEndLine, secondSequencePointEndColumn);
    builder.AddMethodDebugInformation(documentRid, seqPointsBuilder.Build());
    return builder.Build();
}

// Returns the file name of the source file as the reader reports it, that is, uppercased on the case-insensitive
// file systems.
std::string ExpectedSourceFileName(const std::string &fileName)
{
#ifdef CASE_INSENSITIVE_FILENAME_COLLISION
    return DNCDbg::ToUppercase(fileName);
#else
    return fileName;
#endif
}

// Writes the image to `fileName` in the temporary directory of the test and returns the path of the file.
std::string WritePdbFile(const FileSystemTestUtil::TestDirectory &tempDir, const std::string &fileName,
                         const std::vector<uint8_t> &image)
{
    const std::filesystem::path filePath = tempDir.Path() / fileName;
    std::ofstream file(filePath, std::ios::binary | std::ios::trunc);
    if (!image.empty())
    {
        file.write(reinterpret_cast<const char *>(image.data()), static_cast<std::streamsize>(image.size()));
    }
    file.close();
    EXPECT_FALSE(file.fail()) << "Failed to write " << filePath.u8string();
    return filePath.u8string();
}

// The source file map is a global state of the process, so the tests that configure it start and end with an
// empty map.
class PdbReaderSourceFileMapTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        SetSourceFileMap({});
    }

    void TearDown() override
    {
        SetSourceFileMap({});
    }
};

// Checks that `sequencePoint` holds the given position and IL offset.
void ExpectSequencePoint(const SequencePoint &sequencePoint, int32_t startLine, int32_t startColumn, int32_t endLine,
                         int32_t endColumn, uint32_t ilOffset, uint32_t sourceFileIndex)
{
    EXPECT_EQ(sequencePoint.startLine, startLine);
    EXPECT_EQ(sequencePoint.startColumn, startColumn);
    EXPECT_EQ(sequencePoint.endLine, endLine);
    EXPECT_EQ(sequencePoint.endColumn, endColumn);
    EXPECT_EQ(sequencePoint.ilOffset, ilOffset);
    EXPECT_EQ(sequencePoint.sourceFileIndex, sourceFileIndex);
}

// -----------------------------------------------------------------------------
// OpenPDB()
// -----------------------------------------------------------------------------

// OpenPDB() opens a PDB file either by reading it into memory or by mapping it, and verifies the PDB ID of the
// file against the identity of the module that requests the PDB. PDBInfo owns the handle and the data the
// handle references, so the tests open the PDB into a PDBInfo.
TEST(PdbReaderOpenPdbTest, LoadsFileIntoMemory)
{
    const PDB::Identity pdbId = util::MakePdbId(7);
    PdbImageBuilder builder;
    builder.SetPdbId(pdbId);
    builder.AddDocument("/src/Program.cs");
    const std::vector<uint8_t> image = builder.Build();
    const FileSystemTestUtil::TestDirectory tempDir;
    const std::string pdbPath = WritePdbFile(tempDir, "program.pdb", image);

    PDBInfo pdbInfo;
    ASSERT_EQ(PDBReader::OpenPDB(pdbPath, pdbId, true, pdbInfo.m_memBuff, pdbInfo.m_inMemoryPdb, pdbInfo.m_pdbHandle),
              S_OK);

    // The whole file is held in memory, so no file is mapped by the memory buffer.
    EXPECT_EQ(pdbInfo.m_inMemoryPdb, image);
    EXPECT_EQ(pdbInfo.m_memBuff.Data(), nullptr);
    EXPECT_EQ(pdbInfo.m_memBuff.Size(), 0U);

    // The handle references the data that was read from the file.
    std::string sourceFilePath;
    std::string algorithm;
    std::string checksum;
    ASSERT_EQ(PDBReader::GetSourceFile(pdbInfo.m_pdbHandle, 0, sourceFilePath, algorithm, checksum), S_OK);
    EXPECT_EQ(sourceFilePath, "/src/Program.cs");
}

TEST(PdbReaderOpenPdbTest, MapsFileIntoMemory)
{
    const PDB::Identity pdbId = util::MakePdbId(7);
    PdbImageBuilder builder;
    builder.SetPdbId(pdbId);
    builder.AddDocument("/src/Program.cs");
    const std::vector<uint8_t> image = builder.Build();
    const FileSystemTestUtil::TestDirectory tempDir;
    const std::string pdbPath = WritePdbFile(tempDir, "program.pdb", image);

    PDBInfo pdbInfo;
    ASSERT_EQ(PDBReader::OpenPDB(pdbPath, pdbId, false, pdbInfo.m_memBuff, pdbInfo.m_inMemoryPdb, pdbInfo.m_pdbHandle),
              S_OK);

    // The file is mapped, so its data is served by the memory buffer and nothing is copied to memory.
    EXPECT_NE(pdbInfo.m_memBuff.Data(), nullptr);
    EXPECT_EQ(pdbInfo.m_memBuff.Size(), image.size());
    EXPECT_TRUE(pdbInfo.m_inMemoryPdb.empty());

    // The handle references the mapped data.
    std::string sourceFilePath;
    std::string algorithm;
    std::string checksum;
    ASSERT_EQ(PDBReader::GetSourceFile(pdbInfo.m_pdbHandle, 0, sourceFilePath, algorithm, checksum), S_OK);
    EXPECT_EQ(sourceFilePath, "/src/Program.cs");
}

TEST(PdbReaderOpenPdbTest, RejectsMismatchedPdbId)
{
    const PDB::Identity imagePdbId = util::MakePdbId(1);
    const PDB::Identity requestedPdbId = util::MakePdbId(2);
    PdbImageBuilder builder;
    builder.SetPdbId(imagePdbId);
    builder.AddDocument("/src/Program.cs");
    const FileSystemTestUtil::TestDirectory tempDir;
    const std::string pdbPath = WritePdbFile(tempDir, "program.pdb", builder.Build());

    // Neither the memory-mapped file nor the file in memory is accepted when the PDB ID does not match, and the
    // output parameters of the caller stay untouched.
    for (const bool loadIntoMemory : {true, false})
    {
        PDBInfo pdbInfo;
        EXPECT_EQ(PDBReader::OpenPDB(pdbPath, requestedPdbId, loadIntoMemory, pdbInfo.m_memBuff, pdbInfo.m_inMemoryPdb,
                                     pdbInfo.m_pdbHandle),
                  E_FAIL);
        EXPECT_EQ(pdbInfo.m_pdbHandle, nullptr);
        EXPECT_EQ(pdbInfo.m_memBuff.Data(), nullptr);
        EXPECT_TRUE(pdbInfo.m_inMemoryPdb.empty());
    }
}

TEST(PdbReaderOpenPdbTest, RejectsMissingFile)
{
    const FileSystemTestUtil::TestDirectory tempDir;
    const std::string missingPath = (tempDir.Path() / "missing.pdb").u8string();
    const PDB::Identity pdbId = util::MakePdbId();

    for (const bool loadIntoMemory : {true, false})
    {
        PDBInfo pdbInfo;
        EXPECT_EQ(PDBReader::OpenPDB(missingPath, pdbId, loadIntoMemory, pdbInfo.m_memBuff, pdbInfo.m_inMemoryPdb,
                                     pdbInfo.m_pdbHandle),
                  E_FAIL);
        EXPECT_EQ(pdbInfo.m_pdbHandle, nullptr);
    }
}

TEST(PdbReaderOpenPdbTest, RejectsEmptyFile)
{
    const PDB::Identity pdbId = util::MakePdbId();
    const FileSystemTestUtil::TestDirectory tempDir;
    const std::string pdbPath = WritePdbFile(tempDir, "empty.pdb", {});

    for (const bool loadIntoMemory : {true, false})
    {
        PDBInfo pdbInfo;
        EXPECT_EQ(PDBReader::OpenPDB(pdbPath, pdbId, loadIntoMemory, pdbInfo.m_memBuff, pdbInfo.m_inMemoryPdb,
                                     pdbInfo.m_pdbHandle),
                  E_FAIL);
        EXPECT_EQ(pdbInfo.m_pdbHandle, nullptr);
    }
}

TEST(PdbReaderOpenPdbTest, RejectsFileWithoutPdbMetadata)
{
    const PDB::Identity pdbId = util::MakePdbId();
    const FileSystemTestUtil::TestDirectory tempDir;
    const std::string pdbPath = WritePdbFile(tempDir, "invalid.pdb", std::vector<uint8_t>(64, 0xAB));

    for (const bool loadIntoMemory : {true, false})
    {
        PDBInfo pdbInfo;
        EXPECT_EQ(PDBReader::OpenPDB(pdbPath, pdbId, loadIntoMemory, pdbInfo.m_memBuff, pdbInfo.m_inMemoryPdb,
                                     pdbInfo.m_pdbHandle),
                  E_FAIL);
        EXPECT_EQ(pdbInfo.m_pdbHandle, nullptr);
        EXPECT_EQ(pdbInfo.m_memBuff.Data(), nullptr);
        EXPECT_TRUE(pdbInfo.m_inMemoryPdb.empty());
    }
}

TEST(PdbReaderOpenPdbTest, ReplacesPreviousHandle)
{
    const PDB::Identity pdbId = util::MakePdbId();
    const FileSystemTestUtil::TestDirectory tempDir;
    const std::string firstPath = WritePdbFile(tempDir, "first.pdb", MakeDocumentImage("/first/First.cs"));
    const std::string secondPath = WritePdbFile(tempDir, "second.pdb", MakeDocumentImage("/second/Second.cs"));

    PDBInfo pdbInfo;
    ASSERT_EQ(PDBReader::OpenPDB(firstPath, pdbId, true, pdbInfo.m_memBuff, pdbInfo.m_inMemoryPdb, pdbInfo.m_pdbHandle),
              S_OK);

    // Opening the next PDB destroys the handle of the previously opened one.
    ASSERT_EQ(
        PDBReader::OpenPDB(secondPath, pdbId, true, pdbInfo.m_memBuff, pdbInfo.m_inMemoryPdb, pdbInfo.m_pdbHandle),
        S_OK);

    std::string sourceFilePath;
    std::string algorithm;
    std::string checksum;
    ASSERT_EQ(PDBReader::GetSourceFile(pdbInfo.m_pdbHandle, 0, sourceFilePath, algorithm, checksum), S_OK);
    EXPECT_EQ(sourceFilePath, "/second/Second.cs");
}

// -----------------------------------------------------------------------------
// GetSourceFile()
// -----------------------------------------------------------------------------

// GetSourceFile() reports the path of the document of the PDB. The hash algorithm and the checksum of the
// document are optional, so a document without them is still reported.
TEST(PdbReaderGetSourceFileTest, ReturnsPathAndSha256Checksum)
{
    const std::vector<uint8_t> hash{0x01, 0xab, 0x00, 0xff};
    PdbImageBuilder builder;
    builder.AddDocument("/src/Program.cs", guidSHA256, hash);

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::string sourceFilePath;
    std::string algorithm;
    std::string checksum;
    ASSERT_EQ(PDBReader::GetSourceFile(instance.Handle(), 0, sourceFilePath, algorithm, checksum), S_OK);
    EXPECT_EQ(sourceFilePath, "/src/Program.cs");
    EXPECT_EQ(algorithm, "SHA256");
    // The checksum is the lowercase hexadecimal form of the hash bytes.
    EXPECT_EQ(checksum, "01ab00ff");
}

TEST(PdbReaderGetSourceFileTest, ReturnsPathAndSha1Checksum)
{
    const std::vector<uint8_t> hash{0xde, 0xad, 0xbe, 0xef};
    PdbImageBuilder builder;
    builder.AddDocument("/src/Program.cs", guidSHA1, hash);

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::string sourceFilePath;
    std::string algorithm;
    std::string checksum;
    ASSERT_EQ(PDBReader::GetSourceFile(instance.Handle(), 0, sourceFilePath, algorithm, checksum), S_OK);
    EXPECT_EQ(sourceFilePath, "/src/Program.cs");
    EXPECT_EQ(algorithm, "SHA1");
    EXPECT_EQ(checksum, "deadbeef");
}

TEST(PdbReaderGetSourceFileTest, LeavesChecksumEmptyForUnknownHashAlgorithm)
{
    const std::vector<uint8_t> hash{0x01, 0x02};
    PdbImageBuilder builder;
    builder.AddDocument("/src/Program.cs", guidUnknownHashAlgorithm, hash);

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::string sourceFilePath;
    std::string algorithm;
    std::string checksum;
    ASSERT_EQ(PDBReader::GetSourceFile(instance.Handle(), 0, sourceFilePath, algorithm, checksum), S_OK);
    EXPECT_EQ(sourceFilePath, "/src/Program.cs");
    EXPECT_TRUE(algorithm.empty());
    EXPECT_TRUE(checksum.empty());
}

// A known hash algorithm without a hash blob tells nothing about the document content, so the reader reports
// neither the algorithm nor the checksum: callers guard on the emptiness of the checksum.
TEST(PdbReaderGetSourceFileTest, LeavesChecksumEmptyWithoutHash)
{
    PdbImageBuilder builder;
    builder.AddDocument("/src/Program.cs", guidSHA256, {});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::string sourceFilePath;
    std::string algorithm;
    std::string checksum;
    ASSERT_EQ(PDBReader::GetSourceFile(instance.Handle(), 0, sourceFilePath, algorithm, checksum), S_OK);
    EXPECT_EQ(sourceFilePath, "/src/Program.cs");
    EXPECT_TRUE(algorithm.empty());
    EXPECT_TRUE(checksum.empty());
}

TEST(PdbReaderGetSourceFileTest, ReturnsPathOfDocumentWithoutHashInformation)
{
    PdbImageBuilder builder;
    builder.AddDocument("/src/Program.cs");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::string sourceFilePath;
    std::string algorithm;
    std::string checksum;
    ASSERT_EQ(PDBReader::GetSourceFile(instance.Handle(), 0, sourceFilePath, algorithm, checksum), S_OK);
    EXPECT_EQ(sourceFilePath, "/src/Program.cs");
    EXPECT_TRUE(algorithm.empty());
    EXPECT_TRUE(checksum.empty());
}

TEST(PdbReaderGetSourceFileTest, ReturnsDocumentByIndex)
{
    PdbImageBuilder builder;
    builder.AddDocument("/src/Program.cs");
    builder.AddDocument("/src/Other.cs");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::string sourceFilePath;
    std::string algorithm;
    std::string checksum;
    ASSERT_EQ(PDBReader::GetSourceFile(instance.Handle(), 1, sourceFilePath, algorithm, checksum), S_OK);
    EXPECT_EQ(sourceFilePath, "/src/Other.cs");
}

TEST(PdbReaderGetSourceFileTest, RejectsNullHandle)
{
    std::string sourceFilePath = "source";
    std::string algorithm = "algorithm";
    std::string checksum = "checksum";

    EXPECT_EQ(PDBReader::GetSourceFile(nullptr, 0, sourceFilePath, algorithm, checksum), E_INVALIDARG);
    // The output strings are cleared even when the call fails.
    EXPECT_TRUE(sourceFilePath.empty());
    EXPECT_TRUE(algorithm.empty());
    EXPECT_TRUE(checksum.empty());
}

// A document index outside of the Document table must not be reported as the first document of the PDB.
TEST(PdbReaderGetSourceFileTest, RejectsOutOfRangeDocumentIndex)
{
    PdbImageBuilder builder;
    builder.AddDocument("/src/Program.cs");
    builder.AddDocument("/src/Other.cs");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    for (const uint32_t sourceFileIndex : {2U, 3U, std::numeric_limits<uint32_t>::max()})
    {
        std::string sourceFilePath;
        std::string algorithm;
        std::string checksum;
        EXPECT_EQ(PDBReader::GetSourceFile(instance.Handle(), sourceFileIndex, sourceFilePath, algorithm, checksum),
                  E_FAIL)
            << "document index " << sourceFileIndex;
        EXPECT_TRUE(sourceFilePath.empty());
    }
}

TEST_F(PdbReaderSourceFileMapTest, AppliesSourceFileMap)
{
    PdbImageBuilder builder;
    builder.AddDocument("/old/Program.cs");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    SetSourceFileMap({{"/old", "/new"}});

    std::string sourceFilePath;
    std::string algorithm;
    std::string checksum;
    ASSERT_EQ(PDBReader::GetSourceFile(instance.Handle(), 0, sourceFilePath, algorithm, checksum), S_OK);
    EXPECT_EQ(sourceFilePath, "/new/Program.cs");
}

// -----------------------------------------------------------------------------
// GetAllSourceFiles()
// -----------------------------------------------------------------------------

// GetAllSourceFiles() maps the file names of the documents of the PDB to their document indices. A source file
// name that several documents share (the same file name in different directories) keeps every document index in
// ascending order.
TEST(PdbReaderGetAllSourceFilesTest, MapsFileNamesToDocumentIndices)
{
    PdbImageBuilder builder;
    builder.AddDocument("/src/Program.cs");
    builder.AddDocument("/src/Other.cs");
    builder.AddDocument("/tests/Program.cs");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SourceNameMap sourceFileNameToIndices;
    ASSERT_EQ(PDBReader::GetAllSourceFiles(instance.Handle(), sourceFileNameToIndices), S_OK);
    ASSERT_EQ(sourceFileNameToIndices.size(), 2U);

    const auto programIt = sourceFileNameToIndices.find(ExpectedSourceFileName("Program.cs"));
    ASSERT_NE(programIt, sourceFileNameToIndices.cend());
    EXPECT_EQ(programIt->second, (std::vector<uint32_t>{0, 2}));

    const auto otherIt = sourceFileNameToIndices.find(ExpectedSourceFileName("Other.cs"));
    ASSERT_NE(otherIt, sourceFileNameToIndices.cend());
    EXPECT_EQ(otherIt->second, (std::vector<uint32_t>{1}));
}

// The file name of a document is taken from the full path, so the path separators of every platform are
// significant, even when the PDB was built on another platform.
TEST(PdbReaderGetAllSourceFilesTest, TakesFileNameFromWindowsPath)
{
    PdbImageBuilder builder;
    builder.AddDocument("C:\\src\\Program.cs");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SourceNameMap sourceFileNameToIndices;
    ASSERT_EQ(PDBReader::GetAllSourceFiles(instance.Handle(), sourceFileNameToIndices), S_OK);
    ASSERT_EQ(sourceFileNameToIndices.size(), 1U);
    EXPECT_NE(sourceFileNameToIndices.find(ExpectedSourceFileName("Program.cs")), sourceFileNameToIndices.cend());
}

TEST(PdbReaderGetAllSourceFilesTest, RejectsNullHandle)
{
    SourceNameMap sourceFileNameToIndices;
    sourceFileNameToIndices.emplace("source", std::vector<uint32_t>{0});

    EXPECT_EQ(PDBReader::GetAllSourceFiles(nullptr, sourceFileNameToIndices), E_INVALIDARG);
    EXPECT_TRUE(sourceFileNameToIndices.empty());
}

TEST(PdbReaderGetAllSourceFilesTest, RejectsPdbWithoutDocuments)
{
    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    builder.AddCustomDebugInformation(hasCustomDebugInformationMethodDef, 1, guidUnknownKind, {1, 2, 3});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SourceNameMap sourceFileNameToIndices;
    EXPECT_EQ(PDBReader::GetAllSourceFiles(instance.Handle(), sourceFileNameToIndices), E_FAIL);
    EXPECT_TRUE(sourceFileNameToIndices.empty());
}

// The source file map is applied to the full path of a document before its file name is taken, so a mapping that
// renames the file changes the name of the map entry.
TEST_F(PdbReaderSourceFileMapTest, GetAllSourceFilesAppliesSourceFileMap)
{
    PdbImageBuilder builder;
    builder.AddDocument("/old/Program.cs");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    SetSourceFileMap({{"/old/Program.cs", "/new/Renamed.cs"}});

    SourceNameMap sourceFileNameToIndices;
    ASSERT_EQ(PDBReader::GetAllSourceFiles(instance.Handle(), sourceFileNameToIndices), S_OK);
    EXPECT_NE(sourceFileNameToIndices.find(ExpectedSourceFileName("Renamed.cs")), sourceFileNameToIndices.cend());
    EXPECT_EQ(sourceFileNameToIndices.find(ExpectedSourceFileName("Program.cs")), sourceFileNameToIndices.cend());
}

// -----------------------------------------------------------------------------
// GetMethodsRanges()
// -----------------------------------------------------------------------------

// Checks that `methodRange` holds the given method and position range.
void ExpectMethodRange(const MethodRange &methodRange, mdMethodDef methodToken, int32_t startLine, int32_t startColumn,
                       int32_t endLine, int32_t endColumn, bool isCtor)
{
    EXPECT_EQ(methodRange.methodToken, methodToken);
    EXPECT_EQ(methodRange.startLine, startLine);
    EXPECT_EQ(methodRange.startColumn, startColumn);
    EXPECT_EQ(methodRange.endLine, endLine);
    EXPECT_EQ(methodRange.endColumn, endColumn);
    EXPECT_EQ(methodRange.isCtor, isCtor);
}

// The range of a method is the span of its sequence points within a document: the start of the first sequence
// point and the end of the last one.
TEST(PdbReaderGetMethodsRangesTest, ReportsRangeOfMethod)
{
    constexpr int32_t secondEndLine = 13;
    constexpr int32_t secondEndColumn = 10;
    constexpr int32_t thirdLine = 15;
    constexpr int32_t thirdStartColumn = 1;
    constexpr int32_t thirdEndColumn = 30;

    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    SequencePointsBlobBuilder seqPointsBuilder;
    seqPointsBuilder
        .AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine, firstSequencePointStartColumn,
                          firstSequencePointEndLine, firstSequencePointEndColumn)
        .AddSequencePoint(secondSequencePointIlOffset, secondSequencePointStartLine, secondSequencePointStartColumn,
                          secondEndLine, secondEndColumn)
        .AddSequencePoint(thirdSequencePointIlOffset, thirdLine, thirdStartColumn, thirdLine, thirdEndColumn);
    builder.AddMethodDebugInformation(documentRid, seqPointsBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::unordered_map<uint32_t, std::vector<MethodRange>> srcMethodRanges;
    ASSERT_EQ(PDBReader::GetMethodsRanges(instance.Handle(), {}, srcMethodRanges), S_OK);
    ASSERT_EQ(srcMethodRanges.size(), 1U);
    const std::vector<MethodRange> &ranges = srcMethodRanges.at(0);
    ASSERT_EQ(ranges.size(), 1U);
    ExpectMethodRange(ranges.at(0), firstMethodToken, firstSequencePointStartLine, firstSequencePointStartColumn,
                      thirdLine, thirdEndColumn, false);
}

// A constructor is reported as a range per sequence point, since the constructors of the type are resolved one
// sequence point at a time.
TEST(PdbReaderGetMethodsRangesTest, ReportsRangePerSequencePointOfConstructor)
{
    constexpr int32_t secondEndLine = 13;
    constexpr int32_t secondEndColumn = 10;

    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    SequencePointsBlobBuilder seqPointsBuilder;
    seqPointsBuilder
        .AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine, firstSequencePointStartColumn,
                          firstSequencePointEndLine, firstSequencePointEndColumn)
        .AddSequencePoint(secondSequencePointIlOffset, secondSequencePointStartLine, secondSequencePointStartColumn,
                          secondEndLine, secondEndColumn);
    builder.AddMethodDebugInformation(documentRid, seqPointsBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::unordered_map<uint32_t, std::vector<MethodRange>> srcMethodRanges;
    ASSERT_EQ(PDBReader::GetMethodsRanges(instance.Handle(), {firstMethodToken}, srcMethodRanges), S_OK);
    ASSERT_EQ(srcMethodRanges.size(), 1U);
    const std::vector<MethodRange> &ranges = srcMethodRanges.at(0);
    ASSERT_EQ(ranges.size(), 2U);
    ExpectMethodRange(ranges.at(0), firstMethodToken, firstSequencePointStartLine, firstSequencePointStartColumn,
                      firstSequencePointEndLine, firstSequencePointEndColumn, true);
    ExpectMethodRange(ranges.at(1), firstMethodToken, secondSequencePointStartLine, secondSequencePointStartColumn,
                      secondEndLine, secondEndColumn, true);
}

TEST(PdbReaderGetMethodsRangesTest, ReportsRangesOfAllMethods)
{
    constexpr int32_t secondMethodLine = 30;
    constexpr int32_t secondMethodStartColumn = 5;
    constexpr int32_t secondMethodEndColumn = 20;

    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    SequencePointsBlobBuilder firstSeqPointsBuilder;
    firstSeqPointsBuilder.AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine,
                                           firstSequencePointStartColumn, firstSequencePointEndLine,
                                           firstSequencePointEndColumn);
    SequencePointsBlobBuilder secondSeqPointsBuilder;
    secondSeqPointsBuilder.AddSequencePoint(0, secondMethodLine, secondMethodStartColumn, secondMethodLine,
                                            secondMethodEndColumn);
    builder.AddMethodDebugInformation(documentRid, firstSeqPointsBuilder.Build());
    builder.AddMethodDebugInformation(documentRid, secondSeqPointsBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::unordered_map<uint32_t, std::vector<MethodRange>> srcMethodRanges;
    ASSERT_EQ(PDBReader::GetMethodsRanges(instance.Handle(), {}, srcMethodRanges), S_OK);
    ASSERT_EQ(srcMethodRanges.size(), 1U);
    const std::vector<MethodRange> &ranges = srcMethodRanges.at(0);
    ASSERT_EQ(ranges.size(), 2U);
    ExpectMethodRange(ranges.at(0), firstMethodToken, firstSequencePointStartLine, firstSequencePointStartColumn,
                      firstSequencePointEndLine, firstSequencePointEndColumn, false);
    ExpectMethodRange(ranges.at(1), secondMethodToken, secondMethodLine, secondMethodStartColumn, secondMethodLine,
                      secondMethodEndColumn, false);
}

// Methods without debug information, with hidden sequence points only, or without a document have no range.
TEST(PdbReaderGetMethodsRangesTest, SkipsMethodsWithoutSourceRange)
{
    constexpr int32_t fourthMethodLine = 40;
    constexpr int32_t fourthMethodStartColumn = 5;
    constexpr int32_t fourthMethodEndColumn = 20;

    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    const std::vector<uint8_t> hiddenOnly =
        SequencePointsBlobBuilder().AddHiddenSequencePoint(0).AddHiddenSequencePoint(10).Build();
    const std::vector<uint8_t> withoutDocument =
        SequencePointsBlobBuilder().SetInitialDocument(0).AddSequencePoint(0, 10, 5, 10, 20).Build();
    // The first method has no debug information, the second one only hidden sequence points, and the third one
    // has no document of its own.
    builder.AddMethodDebugInformation(0, {});
    builder.AddMethodDebugInformation(documentRid, hiddenOnly);
    builder.AddMethodDebugInformation(0, withoutDocument);
    builder.AddMethodDebugInformation(documentRid, SequencePointsBlobBuilder()
                                                       .AddSequencePoint(0, fourthMethodLine, fourthMethodStartColumn,
                                                                         fourthMethodLine, fourthMethodEndColumn)
                                                       .Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::unordered_map<uint32_t, std::vector<MethodRange>> srcMethodRanges;
    ASSERT_EQ(PDBReader::GetMethodsRanges(instance.Handle(), {}, srcMethodRanges), S_OK);
    ASSERT_EQ(srcMethodRanges.size(), 1U);
    const std::vector<MethodRange> &ranges = srcMethodRanges.at(0);
    ASSERT_EQ(ranges.size(), 1U);
    ExpectMethodRange(ranges.at(0), fourthMethodToken, fourthMethodLine, fourthMethodStartColumn, fourthMethodLine,
                      fourthMethodEndColumn, false);
}

// A document record switches the document in the middle of the method, so the sequence points that follow it
// belong to the document of the record.
TEST(PdbReaderGetMethodsRangesTest, UsesDocumentOfDocumentRecord)
{
    constexpr uint32_t generatedIlOffset = 20;
    constexpr int32_t generatedLine = 20;
    constexpr int32_t generatedStartColumn = 5;
    constexpr int32_t generatedEndColumn = 25;

    PdbImageBuilder builder;
    const uint32_t firstDocumentRid = builder.AddDocument("/src/Program.cs");
    const uint32_t secondDocumentRid = builder.AddDocument("/src/Generated.cs");
    SequencePointsBlobBuilder seqPointsBuilder;
    seqPointsBuilder
        .AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine, firstSequencePointStartColumn,
                          firstSequencePointEndLine, firstSequencePointEndColumn)
        .AddDocumentRecord(secondDocumentRid)
        .AddSequencePoint(generatedIlOffset, generatedLine, generatedStartColumn, generatedLine, generatedEndColumn);
    builder.AddMethodDebugInformation(firstDocumentRid, seqPointsBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::unordered_map<uint32_t, std::vector<MethodRange>> srcMethodRanges;
    ASSERT_EQ(PDBReader::GetMethodsRanges(instance.Handle(), {firstMethodToken}, srcMethodRanges), S_OK);
    ASSERT_EQ(srcMethodRanges.size(), 2U);
    ASSERT_EQ(srcMethodRanges.at(0).size(), 1U);
    ExpectMethodRange(srcMethodRanges.at(0).at(0), firstMethodToken, firstSequencePointStartLine,
                      firstSequencePointStartColumn, firstSequencePointEndLine, firstSequencePointEndColumn, true);
    ASSERT_EQ(srcMethodRanges.at(1).size(), 1U);
    ExpectMethodRange(srcMethodRanges.at(1).at(0), firstMethodToken, generatedLine, generatedStartColumn, generatedLine,
                      generatedEndColumn, true);
}

TEST(PdbReaderGetMethodsRangesTest, RejectsNullHandle)
{
    std::unordered_map<uint32_t, std::vector<MethodRange>> srcMethodRanges;
    srcMethodRanges.emplace(0, std::vector<MethodRange>());

    EXPECT_EQ(PDBReader::GetMethodsRanges(nullptr, {}, srcMethodRanges), E_INVALIDARG);
    EXPECT_TRUE(srcMethodRanges.empty());
}

TEST(PdbReaderGetMethodsRangesTest, RejectsPdbWithoutMethodDebugInformation)
{
    PdbImageBuilder builder;
    builder.AddDocument("/src/Program.cs");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::unordered_map<uint32_t, std::vector<MethodRange>> srcMethodRanges;
    EXPECT_EQ(PDBReader::GetMethodsRanges(instance.Handle(), {}, srcMethodRanges), E_FAIL);
    EXPECT_TRUE(srcMethodRanges.empty());
}

// -----------------------------------------------------------------------------
// Local scopes, local variables and local constants
// -----------------------------------------------------------------------------

// The columns of the LocalScope table, in row order: the MethodDef row of the method, the ImportScope row of the
// scope, the first LocalVariable row and the first LocalConstant row that the scope lists, the start IL offset
// and the length of the scope. A scope covers the IL offsets [startOffset, startOffset + length).

// Attributes of a LocalVariable row (Portable PDB spec, 2.4): the variable is hidden from the debugger.
constexpr uint32_t localVariableDebuggerHidden = 0x0001;

// Signatures of the LocalConstant rows (Portable PDB spec, 2.4): the element type of the constant followed by the
// value of the constant, which the reader reports as the raw blob of the PDB. The signatures below are the int32
// constant with the value 100, the int32 and the uint32 element types without a value and the empty string.
constexpr uint8_t int32ConstantSignature = 0x08;
constexpr uint8_t int32ConstantValue = 0x64;
constexpr uint8_t uint32ConstantSignature = 0x09;
constexpr uint8_t emptyStringConstantSignature = 0x0e;

// GetLocalConstants() reports the constants of the local scopes that cover the requested IL offset. The
// signature of a constant is the raw blob of the PDB, which the debugger parses.
TEST(PdbReaderGetLocalConstantsTest, ReportsConstantsOfScope)
{
    constexpr uint32_t scopeStartOffset = 20;
    constexpr uint32_t scopeLength = 20;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    builder.AddRow(mdtid_LocalConstant,
                   {builder.AddString("MaxValue"), builder.AddBlob({int32ConstantSignature, int32ConstantValue})});
    builder.AddRow(mdtid_LocalConstant, {builder.AddString("Empty"), builder.AddBlob({emptyStringConstantSignature})});
    // LocalScope row: method 1, no import scope, no local variables, constants 1-2, IL offsets [20, 40).
    builder.AddRow(mdtid_LocalScope, {1, 0, 0, 1, scopeStartOffset, scopeLength});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::vector<LocalConstant> localConsts;
    ASSERT_EQ(PDBReader::GetLocalConstants(instance.Handle(), firstMethodToken, 20, localConsts), S_OK);
    ASSERT_EQ(localConsts.size(), 2U);
    EXPECT_EQ(localConsts.at(0).name, W("MaxValue"));
    EXPECT_EQ(localConsts.at(0).signature, (std::vector<uint8_t>{int32ConstantSignature, int32ConstantValue}));
    EXPECT_EQ(localConsts.at(1).name, W("Empty"));
    EXPECT_EQ(localConsts.at(1).signature, (std::vector<uint8_t>{emptyStringConstantSignature}));
}

// The scope covers the IL offsets from its start offset up to the end of the scope, so the first offset of the
// next scope belongs to that scope only.
TEST(PdbReaderGetLocalConstantsTest, CoversHalfOpenILOffsetRange)
{
    constexpr uint32_t firstScopeLength = 20;
    constexpr uint32_t secondScopeStartOffset = 20;
    constexpr uint32_t secondScopeLength = 20;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    builder.AddRow(mdtid_LocalConstant, {builder.AddString("First"), builder.AddBlob({int32ConstantSignature})});
    builder.AddRow(mdtid_LocalConstant, {builder.AddString("Second"), builder.AddBlob({uint32ConstantSignature})});
    // LocalScope rows: method 1, no import scope, no local variables, one constant each, IL offsets [0, 20) and
    // [20, 40).
    builder.AddRow(mdtid_LocalScope, {1, 0, 0, 1, 0, firstScopeLength});
    builder.AddRow(mdtid_LocalScope, {1, 0, 0, 2, secondScopeStartOffset, secondScopeLength});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::vector<LocalConstant> localConsts;
    ASSERT_EQ(PDBReader::GetLocalConstants(instance.Handle(), firstMethodToken, 19, localConsts), S_OK);
    ASSERT_EQ(localConsts.size(), 1U);
    EXPECT_EQ(localConsts.at(0).name, W("First"));

    localConsts.clear();
    ASSERT_EQ(PDBReader::GetLocalConstants(instance.Handle(), firstMethodToken, 20, localConsts), S_OK);
    ASSERT_EQ(localConsts.size(), 1U);
    EXPECT_EQ(localConsts.at(0).name, W("Second"));

    // The IL offset beyond the last scope has no constants.
    localConsts.clear();
    ASSERT_EQ(PDBReader::GetLocalConstants(instance.Handle(), firstMethodToken, 40, localConsts), S_OK);
    EXPECT_TRUE(localConsts.empty());
}

// Nested scopes that cover the same IL offset are reported together, in the row order of the scopes.
TEST(PdbReaderGetLocalConstantsTest, ReportsConstantsOfNestedScopes)
{
    constexpr uint32_t outerScopeLength = 40;
    constexpr uint32_t innerScopeStartOffset = 10;
    constexpr uint32_t innerScopeLength = 10;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    builder.AddRow(mdtid_LocalConstant, {builder.AddString("Outer"), builder.AddBlob({int32ConstantSignature})});
    builder.AddRow(mdtid_LocalConstant, {builder.AddString("Inner"), builder.AddBlob({uint32ConstantSignature})});
    // LocalScope rows: method 1, no import scope, no local variables, one constant each, IL offsets [0, 40) and
    // [10, 20).
    builder.AddRow(mdtid_LocalScope, {1, 0, 0, 1, 0, outerScopeLength});
    builder.AddRow(mdtid_LocalScope, {1, 0, 0, 2, innerScopeStartOffset, innerScopeLength});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::vector<LocalConstant> localConsts;
    ASSERT_EQ(PDBReader::GetLocalConstants(instance.Handle(), firstMethodToken, 15, localConsts), S_OK);
    ASSERT_EQ(localConsts.size(), 2U);
    EXPECT_EQ(localConsts.at(0).name, W("Outer"));
    EXPECT_EQ(localConsts.at(1).name, W("Inner"));
}

TEST(PdbReaderGetLocalConstantsTest, SkipsConstantsOfOtherMethods)
{
    constexpr uint32_t scopeLength = 20;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(2);
    builder.AddRow(mdtid_LocalConstant, {builder.AddString("Value"), builder.AddBlob({int32ConstantSignature})});
    // LocalScope row: method 2, no import scope, no local variables, one constant, IL offsets [0, 20).
    builder.AddRow(mdtid_LocalScope, {2, 0, 0, 1, 0, scopeLength});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::vector<LocalConstant> localConsts;
    ASSERT_EQ(PDBReader::GetLocalConstants(instance.Handle(), firstMethodToken, 0, localConsts), S_OK);
    EXPECT_TRUE(localConsts.empty());
}

// A constant without a signature blob cannot be displayed, so it is not reported.
TEST(PdbReaderGetLocalConstantsTest, SkipsConstantWithoutSignature)
{
    constexpr uint32_t scopeLength = 20;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    builder.AddRow(mdtid_LocalConstant, {builder.AddString("WithoutSignature"), 0});
    builder.AddRow(mdtid_LocalConstant, {builder.AddString("Value"), builder.AddBlob({int32ConstantSignature})});
    // LocalScope row: method 1, no import scope, no local variables, constants 1-2, IL offsets [0, 20).
    builder.AddRow(mdtid_LocalScope, {1, 0, 0, 1, 0, scopeLength});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::vector<LocalConstant> localConsts;
    ASSERT_EQ(PDBReader::GetLocalConstants(instance.Handle(), firstMethodToken, 0, localConsts), S_OK);
    ASSERT_EQ(localConsts.size(), 1U);
    EXPECT_EQ(localConsts.at(0).name, W("Value"));
}

TEST(PdbReaderGetLocalConstantsTest, RejectsNullHandle)
{
    std::vector<LocalConstant> localConsts(1);

    EXPECT_EQ(PDBReader::GetLocalConstants(nullptr, firstMethodToken, 0, localConsts), E_INVALIDARG);
    EXPECT_TRUE(localConsts.empty());
}

TEST(PdbReaderGetLocalConstantsTest, RejectsPdbWithoutLocalScopes)
{
    PdbImageBuilder builder;
    builder.AddDocument("/src/Program.cs");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::vector<LocalConstant> localConsts;
    EXPECT_EQ(PDBReader::GetLocalConstants(instance.Handle(), firstMethodToken, 0, localConsts), E_FAIL);
    EXPECT_TRUE(localConsts.empty());
}

// -----------------------------------------------------------------------------
// GetLocalVariableName()
// -----------------------------------------------------------------------------

// The columns of the LocalVariable table, in row order: the attributes of the variable, the index of the
// variable (the local slot of the method) and the name of the variable.

// A local variable is addressed by the index of the variable, so only the variable with the requested index in
// the scope that covers the IL offset is reported.
TEST(PdbReaderGetLocalVariableNameTest, ReportsNameOfVariable)
{
    constexpr uint32_t scopeLength = 20;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    builder.AddRow(mdtid_LocalVariable, {0, 0, builder.AddString("first")});
    builder.AddRow(mdtid_LocalVariable, {0, 1, builder.AddString("second")});
    // LocalScope row: method 1, no import scope, variables 1-2, no local constants, IL offsets [0, 20).
    builder.AddRow(mdtid_LocalScope, {1, 0, 1, 0, 0, scopeLength});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    WSTRING localVarName;
    ASSERT_EQ(PDBReader::GetLocalVariableName(instance.Handle(), firstMethodToken, 0, 1, localVarName), S_OK);
    EXPECT_EQ(localVarName, W("second"));
}

// The name is stored in the PDB as UTF-8 and reported as UTF-16.
TEST(PdbReaderGetLocalVariableNameTest, ConvertsVariableNameToUtf16)
{
    constexpr uint32_t scopeLength = 20;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    // The name is the UTF-8 form of "\u0438\u043c\u044f".
    builder.AddRow(mdtid_LocalVariable, {0, 0, builder.AddString("\xD0\xB8\xD0\xBC\xD1\x8F")});
    builder.AddRow(mdtid_LocalScope, {1, 0, 1, 0, 0, scopeLength});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    WSTRING localVarName;
    ASSERT_EQ(PDBReader::GetLocalVariableName(instance.Handle(), firstMethodToken, 0, 0, localVarName), S_OK);
    EXPECT_EQ(localVarName, W("\u0438\u043c\u044f"));
}

// A variable that the compiler marked as hidden is reported as not found, so the debugger does not show it.
TEST(PdbReaderGetLocalVariableNameTest, RejectsHiddenVariable)
{
    constexpr uint32_t scopeLength = 20;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    builder.AddRow(mdtid_LocalVariable, {localVariableDebuggerHidden, 0, builder.AddString("hidden")});
    builder.AddRow(mdtid_LocalScope, {1, 0, 1, 0, 0, scopeLength});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    WSTRING localVarName;
    EXPECT_EQ(PDBReader::GetLocalVariableName(instance.Handle(), firstMethodToken, 0, 0, localVarName), E_FAIL);
    EXPECT_TRUE(localVarName.empty());
}

TEST(PdbReaderGetLocalVariableNameTest, RejectsUnknownIndex)
{
    constexpr uint32_t scopeLength = 20;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    builder.AddRow(mdtid_LocalVariable, {0, 0, builder.AddString("first")});
    builder.AddRow(mdtid_LocalScope, {1, 0, 1, 0, 0, scopeLength});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    WSTRING localVarName;
    EXPECT_EQ(PDBReader::GetLocalVariableName(instance.Handle(), firstMethodToken, 0, 1, localVarName), E_FAIL);
    EXPECT_TRUE(localVarName.empty());
}

TEST(PdbReaderGetLocalVariableNameTest, SkipsVariableOfScopeOutsideILOffset)
{
    constexpr uint32_t scopeStartOffset = 10;
    constexpr uint32_t scopeLength = 10;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    builder.AddRow(mdtid_LocalVariable, {0, 0, builder.AddString("first")});
    // LocalScope row: method 1, no import scope, one variable, no local constants, IL offsets [10, 20).
    builder.AddRow(mdtid_LocalScope, {1, 0, 1, 0, scopeStartOffset, scopeLength});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    WSTRING localVarName;
    EXPECT_EQ(PDBReader::GetLocalVariableName(instance.Handle(), firstMethodToken, 20, 0, localVarName), E_FAIL);
    EXPECT_EQ(PDBReader::GetLocalVariableName(instance.Handle(), firstMethodToken, 9, 0, localVarName), E_FAIL);
    EXPECT_TRUE(localVarName.empty());
}

TEST(PdbReaderGetLocalVariableNameTest, SkipsVariableOfOtherMethod)
{
    constexpr uint32_t scopeLength = 20;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(2);
    builder.AddRow(mdtid_LocalVariable, {0, 0, builder.AddString("first")});
    // LocalScope row: method 2, no import scope, one variable, no local constants, IL offsets [0, 20).
    builder.AddRow(mdtid_LocalScope, {2, 0, 1, 0, 0, scopeLength});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    WSTRING localVarName;
    EXPECT_EQ(PDBReader::GetLocalVariableName(instance.Handle(), firstMethodToken, 0, 0, localVarName), E_FAIL);
    EXPECT_TRUE(localVarName.empty());
}

TEST(PdbReaderGetLocalVariableNameTest, RejectsNullHandle)
{
    WSTRING localVarName = W("name");

    EXPECT_EQ(PDBReader::GetLocalVariableName(nullptr, firstMethodToken, 0, 0, localVarName), E_INVALIDARG);
    EXPECT_TRUE(localVarName.empty());
}

TEST(PdbReaderGetLocalVariableNameTest, RejectsPdbWithoutLocalScopes)
{
    PdbImageBuilder builder;
    builder.AddDocument("/src/Program.cs");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    WSTRING localVarName;
    EXPECT_EQ(PDBReader::GetLocalVariableName(instance.Handle(), firstMethodToken, 0, 0, localVarName), E_FAIL);
    EXPECT_TRUE(localVarName.empty());
}

// -----------------------------------------------------------------------------
// IsHoistedLocalInScope()
// -----------------------------------------------------------------------------

// Returns the StateMachineHoistedLocalScopes blob of an async method: the IL offset range [startOffset,
// startOffset + length) of every hoisted local of the method. The ranges are stored without a count in front of
// them and are addressed by the index of the hoisted local.
std::vector<uint8_t> MakeHoistedLocalScopesBlob(const std::vector<std::pair<uint32_t, uint32_t>> &scopes)
{
    std::vector<uint8_t> blob;
    for (const auto &[startOffset, length] : scopes)
    {
        util::AppendU32(blob, startOffset);
        util::AppendU32(blob, length);
    }
    return blob;
}

// A hoisted local (a local of an async method that the compiler moved to a field of the state machine) is in
// scope while the IL offset of the method is inside the range that the custom debug information of the method
// stores for the local.
TEST(PdbReaderIsHoistedLocalInScopeTest, ReportsScopeOfHoistedLocal)
{
    constexpr uint32_t firstScopeStartOffset = 10;
    constexpr uint32_t firstScopeLength = 20;
    constexpr uint32_t secondScopeStartOffset = 40;
    constexpr uint32_t secondScopeLength = 5;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    builder.AddCustomDebugInformation(hasCustomDebugInformationMethodDef, 1, guidStateMachineHoistedLocalScopes,
                                      MakeHoistedLocalScopesBlob({{firstScopeStartOffset, firstScopeLength},
                                                                  {secondScopeStartOffset, secondScopeLength}}));

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    // The first hoisted local is in scope at the IL offsets [10, 30).
    EXPECT_FALSE(PDBReader::IsHoistedLocalInScope(instance.Handle(), firstMethodToken, 9, 0));
    EXPECT_TRUE(PDBReader::IsHoistedLocalInScope(instance.Handle(), firstMethodToken, 10, 0));
    EXPECT_TRUE(PDBReader::IsHoistedLocalInScope(instance.Handle(), firstMethodToken, 29, 0));
    EXPECT_FALSE(PDBReader::IsHoistedLocalInScope(instance.Handle(), firstMethodToken, 30, 0));

    // The second hoisted local is in scope at the IL offsets [40, 45).
    EXPECT_FALSE(PDBReader::IsHoistedLocalInScope(instance.Handle(), firstMethodToken, 39, 1));
    EXPECT_TRUE(PDBReader::IsHoistedLocalInScope(instance.Handle(), firstMethodToken, 40, 1));
    EXPECT_TRUE(PDBReader::IsHoistedLocalInScope(instance.Handle(), firstMethodToken, 44, 1));
    EXPECT_FALSE(PDBReader::IsHoistedLocalInScope(instance.Handle(), firstMethodToken, 45, 1));
}

// A hoisted local without a scope record, a method without the record of the hoisted locals, a record of another
// kind and a null handle are reported as in scope, so the debugger shows the variable instead of hiding it.
TEST(PdbReaderIsHoistedLocalInScopeTest, ReportsInScopeWhenScopeIsUnknown)
{
    constexpr uint32_t scopeStartOffset = 10;
    constexpr uint32_t scopeLength = 20;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(3);
    builder.AddCustomDebugInformation(hasCustomDebugInformationMethodDef, 1, guidStateMachineHoistedLocalScopes,
                                      MakeHoistedLocalScopesBlob({{scopeStartOffset, scopeLength}}));
    builder.AddCustomDebugInformation(hasCustomDebugInformationMethodDef, 2, guidUnknownKind,
                                      MakeHoistedLocalScopesBlob({{scopeStartOffset, scopeLength}}));

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    // The method has a scope record only for the first hoisted local, so the other hoisted locals are in scope.
    EXPECT_TRUE(PDBReader::IsHoistedLocalInScope(instance.Handle(), firstMethodToken, 15, 1));
    // The method has no scope record of the hoisted locals, so the hoisted local is in scope.
    EXPECT_TRUE(PDBReader::IsHoistedLocalInScope(instance.Handle(), thirdMethodToken, 0, 0));
    // The record of the second method has another kind.
    EXPECT_TRUE(PDBReader::IsHoistedLocalInScope(instance.Handle(), secondMethodToken, 0, 0));
    EXPECT_TRUE(PDBReader::IsHoistedLocalInScope(nullptr, firstMethodToken, 0, 0));
}

TEST(PdbReaderIsHoistedLocalInScopeTest, ReportsInScopeWithoutHoistedLocalScopes)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeDocumentImage("/src/Program.cs")));

    EXPECT_TRUE(PDBReader::IsHoistedLocalInScope(instance.Handle(), firstMethodToken, 0, 0));
}

// -----------------------------------------------------------------------------
// GetAsyncMethodSteppingInfo()
// -----------------------------------------------------------------------------

TEST(PdbReaderGetAsyncMethodSteppingInfoTest, ReportsAwaitBlocks)
{
    constexpr uint32_t firstYieldOffset = 10;
    constexpr uint32_t firstResumeOffset = 20;
    constexpr uint32_t secondYieldOffset = 30;
    constexpr uint32_t secondResumeOffset = 40;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    builder.AddCustomDebugInformation(hasCustomDebugInformationMethodDef, 1, guidAsyncMethodSteppingInformation,
                                      MakeAsyncMethodSteppingInfoBlob({{firstYieldOffset, firstResumeOffset},
                                                                       {secondYieldOffset, secondResumeOffset}}));

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::vector<AsyncAwaitInfoBlock> awaitInfos;
    ASSERT_EQ(PDBReader::GetAsyncMethodSteppingInfo(instance.Handle(), firstMethodToken, awaitInfos), S_OK);
    ASSERT_EQ(awaitInfos.size(), 2U);
    EXPECT_EQ(awaitInfos.at(0).yieldOffset, 10U);
    EXPECT_EQ(awaitInfos.at(0).resumeOffset, 20U);
    EXPECT_EQ(awaitInfos.at(1).yieldOffset, 30U);
    EXPECT_EQ(awaitInfos.at(1).resumeOffset, 40U);
}

// The async method stepping information of a method is the only record of the method that the reader reports, so
// the records of other methods and of other kinds are skipped.
TEST(PdbReaderGetAsyncMethodSteppingInfoTest, SkipsRecordsOfOtherMethodsAndKinds)
{
    constexpr uint32_t otherMethodYieldOffset = 10;
    constexpr uint32_t otherMethodResumeOffset = 20;
    constexpr uint32_t unknownKindYieldOffset = 30;
    constexpr uint32_t unknownKindResumeOffset = 40;
    constexpr uint32_t yieldOffset = 50;
    constexpr uint32_t resumeOffset = 60;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(2);
    builder.AddCustomDebugInformation(
        hasCustomDebugInformationMethodDef, 2, guidAsyncMethodSteppingInformation,
        MakeAsyncMethodSteppingInfoBlob({{otherMethodYieldOffset, otherMethodResumeOffset}}));
    builder.AddCustomDebugInformation(
        hasCustomDebugInformationMethodDef, 1, guidUnknownKind,
        MakeAsyncMethodSteppingInfoBlob({{unknownKindYieldOffset, unknownKindResumeOffset}}));
    builder.AddCustomDebugInformation(hasCustomDebugInformationMethodDef, 1, guidAsyncMethodSteppingInformation,
                                      MakeAsyncMethodSteppingInfoBlob({{yieldOffset, resumeOffset}}));

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::vector<AsyncAwaitInfoBlock> awaitInfos;
    ASSERT_EQ(PDBReader::GetAsyncMethodSteppingInfo(instance.Handle(), firstMethodToken, awaitInfos), S_OK);
    ASSERT_EQ(awaitInfos.size(), 1U);
    EXPECT_EQ(awaitInfos.at(0).yieldOffset, 50U);
    EXPECT_EQ(awaitInfos.at(0).resumeOffset, 60U);
}

// A method without await blocks is a normal method, which the reader reports as an error.
TEST(PdbReaderGetAsyncMethodSteppingInfoTest, RejectsMethodWithoutAwaitBlocks)
{
    constexpr uint32_t staleYieldOffset = 10;
    constexpr uint32_t staleResumeOffset = 20;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    builder.AddCustomDebugInformation(hasCustomDebugInformationMethodDef, 1, guidUnknownKind, {1, 2, 3});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::vector<AsyncAwaitInfoBlock> awaitInfos{AsyncAwaitInfoBlock{staleYieldOffset, staleResumeOffset}};
    EXPECT_EQ(PDBReader::GetAsyncMethodSteppingInfo(instance.Handle(), firstMethodToken, awaitInfos), E_FAIL);
    EXPECT_TRUE(awaitInfos.empty());
    EXPECT_EQ(PDBReader::GetAsyncMethodSteppingInfo(nullptr, firstMethodToken, awaitInfos), E_INVALIDARG);
    EXPECT_TRUE(awaitInfos.empty());
}

TEST(PdbReaderGetAsyncMethodSteppingInfoTest, RejectsMalformedAwaitBlocks)
{
    constexpr uint32_t awaitYieldOffset = 10;
    constexpr uint32_t awaitResumeOffset = 20;
    constexpr uint8_t invalidCompressedInteger = 0xE0;

    // The catch handler offset is the minimum size of the blob, so a blob without await blocks reports an error.
    const std::vector<uint8_t> withoutBlocks = MakeAsyncMethodSteppingInfoBlob({});
    // The RID of the kickoff method is encoded as a compressed integer, and a compressed integer that starts with
    // the bits 111 is invalid.
    std::vector<uint8_t> invalidRid = MakeAsyncMethodSteppingInfoBlob({});
    util::AppendU32(invalidRid, awaitYieldOffset);
    util::AppendU32(invalidRid, awaitResumeOffset);
    util::AppendU8(invalidRid, invalidCompressedInteger);

    for (const std::vector<uint8_t> &blob : {withoutBlocks, invalidRid})
    {
        PdbImageBuilder builder;
        builder.SetMethodDefCount(1);
        builder.AddCustomDebugInformation(hasCustomDebugInformationMethodDef, 1, guidAsyncMethodSteppingInformation,
                                          blob);

        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(builder.Build()));

        std::vector<AsyncAwaitInfoBlock> awaitInfos;
        EXPECT_EQ(PDBReader::GetAsyncMethodSteppingInfo(instance.Handle(), firstMethodToken, awaitInfos), E_FAIL);
        EXPECT_TRUE(awaitInfos.empty());
    }
}

// -----------------------------------------------------------------------------
// GetLastIlOffset()
// -----------------------------------------------------------------------------

// The value that the tests store into an IL offset output parameter before the call, so that a reader that does
// not write the parameter cannot pass the check of the reported offset.
constexpr uint32_t initialIlOffset = 100;

// The last IL offset of a method is the IL offset of its last sequence point, which is the offset after which the
// method returns to its caller.
TEST(PdbReaderGetLastIlOffsetTest, ReportsLastSequencePointOffset)
{
    constexpr uint32_t hiddenIlOffset = 20;
    constexpr uint32_t lastSequencePointIlOffset = 30;
    constexpr int32_t lastSequencePointLine = 11;
    constexpr int32_t statementStartColumn = 5;
    constexpr int32_t statementEndColumn = 20;
    constexpr uint32_t otherMethodIlOffset = 40;
    constexpr int32_t otherMethodLine = 12;

    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    SequencePointsBlobBuilder seqPointsBuilder;
    seqPointsBuilder
        .AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine, firstSequencePointStartColumn,
                          firstSequencePointEndLine, firstSequencePointEndColumn)
        .AddHiddenSequencePoint(hiddenIlOffset)
        .AddSequencePoint(lastSequencePointIlOffset, lastSequencePointLine, statementStartColumn, lastSequencePointLine,
                          statementEndColumn);
    builder.AddMethodDebugInformation(documentRid, seqPointsBuilder.Build());
    builder.AddMethodDebugInformation(documentRid,
                                      SequencePointsBlobBuilder()
                                          .AddSequencePoint(otherMethodIlOffset, otherMethodLine, statementStartColumn,
                                                            otherMethodLine, statementEndColumn)
                                          .Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    uint32_t lastIlOffset = 0;
    ASSERT_EQ(PDBReader::GetLastIlOffset(instance.Handle(), firstMethodToken, lastIlOffset), S_OK);
    EXPECT_EQ(lastIlOffset, 30U);

    // The method is addressed by the MethodDef row, so the second method reports its own offset.
    ASSERT_EQ(PDBReader::GetLastIlOffset(instance.Handle(), secondMethodToken, lastIlOffset), S_OK);
    EXPECT_EQ(lastIlOffset, 40U);
}

TEST(PdbReaderGetLastIlOffsetTest, RejectsMethodsWithoutSequencePoints)
{
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    builder.AddMethodDebugInformation(0, {});
    builder.AddMethodDebugInformation(documentRid, SequencePointsBlobBuilder().Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    // The first method has no debug information and the second one has no sequence points.
    for (const mdMethodDef methodToken : {firstMethodToken, secondMethodToken})
    {
        uint32_t lastIlOffset = initialIlOffset;
        EXPECT_EQ(PDBReader::GetLastIlOffset(instance.Handle(), methodToken, lastIlOffset), E_FAIL);
        EXPECT_EQ(lastIlOffset, 0U);
    }
}

TEST(PdbReaderGetLastIlOffsetTest, RejectsMethodOutsideOfPdb)
{
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    builder.AddMethodDebugInformation(documentRid,
                                      SequencePointsBlobBuilder()
                                          .AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine,
                                                            firstSequencePointStartColumn, firstSequencePointEndLine,
                                                            firstSequencePointEndColumn)
                                          .Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    // The PDB has the debug information of a single method.
    uint32_t lastIlOffset = 0;
    EXPECT_EQ(PDBReader::GetLastIlOffset(instance.Handle(), secondMethodToken, lastIlOffset), E_INVALIDARG);
    EXPECT_EQ(PDBReader::GetLastIlOffset(instance.Handle(), mdMethodDefNil, lastIlOffset), E_INVALIDARG);
    EXPECT_EQ(PDBReader::GetLastIlOffset(nullptr, firstMethodToken, lastIlOffset), E_INVALIDARG);
}

// -----------------------------------------------------------------------------
// GetSequencePointByILOffset()
// -----------------------------------------------------------------------------

// Returns a PDB image with a single document `path` and a single method whose sequence points are at the IL
// offsets 0, 20 and 40, with a hidden sequence point at the IL offset 30.
std::vector<uint8_t> MakeSequencePointsWithHiddenImage(const std::string &path)
{
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument(path);
    SequencePointsBlobBuilder seqPointsBuilder;
    seqPointsBuilder
        .AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine, firstSequencePointStartColumn,
                          firstSequencePointEndLine, firstSequencePointEndColumn)
        .AddSequencePoint(secondSequencePointIlOffset, secondSequencePointStartLine, secondSequencePointStartColumn,
                          secondSequencePointEndLine, secondSequencePointEndColumn)
        .AddHiddenSequencePoint(hiddenSequencePointIlOffset)
        .AddSequencePoint(thirdSequencePointIlOffset, thirdSequencePointStartLine, thirdSequencePointStartColumn,
                          thirdSequencePointEndLine, thirdSequencePointEndColumn);
    builder.AddMethodDebugInformation(documentRid, seqPointsBuilder.Build());
    return builder.Build();
}

// The sequence point of an IL offset is the last sequence point at or before the offset, since a sequence point
// describes the code from its own IL offset up to the next sequence point.
TEST(PdbReaderGetSequencePointByILOffsetTest, ReportsSequencePointOfILOffset)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeSequencePointsWithHiddenImage("/src/Program.cs")));

    SequencePoint sequencePoint;
    ASSERT_EQ(PDBReader::GetSequencePointByILOffset(instance.Handle(), firstMethodToken, 0, sequencePoint), S_OK);
    ExpectSequencePoint(sequencePoint, firstSequencePointStartLine, firstSequencePointStartColumn,
                        firstSequencePointEndLine, firstSequencePointEndColumn, firstSequencePointIlOffset, 0);

    // The sequence point covers the IL offsets up to the next sequence point.
    ASSERT_EQ(PDBReader::GetSequencePointByILOffset(instance.Handle(), firstMethodToken, 25, sequencePoint), S_OK);
    ExpectSequencePoint(sequencePoint, secondSequencePointStartLine, secondSequencePointStartColumn,
                        secondSequencePointEndLine, secondSequencePointEndColumn, secondSequencePointIlOffset, 0);

    // The hidden sequence point at the IL offset 30 does not replace the sequence point at the IL offset 20.
    ASSERT_EQ(PDBReader::GetSequencePointByILOffset(instance.Handle(), firstMethodToken, 35, sequencePoint), S_OK);
    ExpectSequencePoint(sequencePoint, secondSequencePointStartLine, secondSequencePointStartColumn,
                        secondSequencePointEndLine, secondSequencePointEndColumn, secondSequencePointIlOffset, 0);

    // The IL offsets after the last sequence point belong to the last sequence point.
    ASSERT_EQ(PDBReader::GetSequencePointByILOffset(instance.Handle(), firstMethodToken, 100, sequencePoint), S_OK);
    ExpectSequencePoint(sequencePoint, thirdSequencePointStartLine, thirdSequencePointStartColumn,
                        thirdSequencePointEndLine, thirdSequencePointEndColumn, thirdSequencePointIlOffset, 0);
}

// A document record switches the document of the sequence points that follow it.
TEST(PdbReaderGetSequencePointByILOffsetTest, ReportsDocumentOfDocumentRecord)
{
    constexpr uint32_t generatedIlOffset = 20;
    constexpr int32_t generatedLine = 20;
    constexpr int32_t generatedStartColumn = 5;
    constexpr int32_t generatedEndColumn = 25;

    PdbImageBuilder builder;
    const uint32_t firstDocumentRid = builder.AddDocument("/src/Program.cs");
    const uint32_t secondDocumentRid = builder.AddDocument("/src/Generated.cs");
    SequencePointsBlobBuilder seqPointsBuilder;
    seqPointsBuilder
        .AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine, firstSequencePointStartColumn,
                          firstSequencePointEndLine, firstSequencePointEndColumn)
        .AddDocumentRecord(secondDocumentRid)
        .AddSequencePoint(generatedIlOffset, generatedLine, generatedStartColumn, generatedLine, generatedEndColumn);
    builder.AddMethodDebugInformation(firstDocumentRid, seqPointsBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SequencePoint sequencePoint;
    ASSERT_EQ(PDBReader::GetSequencePointByILOffset(instance.Handle(), firstMethodToken, 10, sequencePoint), S_OK);
    EXPECT_EQ(sequencePoint.sourceFileIndex, 0U);

    ASSERT_EQ(PDBReader::GetSequencePointByILOffset(instance.Handle(), firstMethodToken, 30, sequencePoint), S_OK);
    EXPECT_EQ(sequencePoint.sourceFileIndex, 1U);
}

TEST(PdbReaderGetSequencePointByILOffsetTest, RejectsOffsetBeforeFirstSequencePoint)
{
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    builder.AddMethodDebugInformation(documentRid,
                                      SequencePointsBlobBuilder()
                                          .AddSequencePoint(secondSequencePointIlOffset, secondSequencePointStartLine,
                                                            secondSequencePointStartColumn, secondSequencePointEndLine,
                                                            secondSequencePointEndColumn)
                                          .Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SequencePoint sequencePoint;
    EXPECT_EQ(PDBReader::GetSequencePointByILOffset(instance.Handle(), firstMethodToken, 10, sequencePoint), E_FAIL);
    ExpectSequencePoint(sequencePoint, 0, 0, 0, 0, 0, 0);

    EXPECT_EQ(PDBReader::GetSequencePointByILOffset(instance.Handle(), secondMethodToken, 20, sequencePoint),
              E_INVALIDARG);
    EXPECT_EQ(PDBReader::GetSequencePointByILOffset(nullptr, firstMethodToken, 20, sequencePoint), E_INVALIDARG);
}

// -----------------------------------------------------------------------------
// GetNextUserCodeILOffset()
// -----------------------------------------------------------------------------

// The next user code IL offset is the first sequence point at or after the requested IL offset, so a step over
// the code of a sequence point stops at the next sequence point.
TEST(PdbReaderGetNextUserCodeILOffsetTest, ReportsNextSequencePointOffset)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeSequencePointsWithHiddenImage("/src/Program.cs")));

    struct NextOffsetCase
    {
        uint32_t ilOffset{0};
        HRESULT expectedResult{S_OK};
        uint32_t expectedNextOffset{0};
    };
    const std::vector<NextOffsetCase> cases{
        {0, S_OK, 0},                         // The first sequence point.
        {1, S_OK, 20},                        // Inside the first sequence point.
        {20, S_OK, 20},                       // The second sequence point.
        {31, S_OK, 40},                       // The hidden sequence point is skipped.
        {41, CORDBG_E_CODE_NOT_AVAILABLE, 0}, // After the last sequence point.
        {std::numeric_limits<uint32_t>::max(), CORDBG_E_CODE_NOT_AVAILABLE, 0},
    };

    for (const NextOffsetCase &testCase : cases)
    {
        uint32_t ilNextOffset = initialIlOffset;
        EXPECT_EQ(
            PDBReader::GetNextUserCodeILOffset(instance.Handle(), firstMethodToken, testCase.ilOffset, ilNextOffset),
            testCase.expectedResult)
            << "IL offset " << testCase.ilOffset;
        EXPECT_EQ(ilNextOffset, testCase.expectedNextOffset) << "IL offset " << testCase.ilOffset;
    }
}

TEST(PdbReaderGetNextUserCodeILOffsetTest, RejectsMethodWithoutSequencePoints)
{
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    builder.AddMethodDebugInformation(documentRid, {});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    // The method has no user code, so the next offset is reported as unavailable.
    uint32_t ilNextOffset = initialIlOffset;
    EXPECT_EQ(PDBReader::GetNextUserCodeILOffset(instance.Handle(), firstMethodToken, 0, ilNextOffset),
              CORDBG_E_CODE_NOT_AVAILABLE);
    EXPECT_EQ(ilNextOffset, 0U);
    EXPECT_EQ(PDBReader::GetNextUserCodeILOffset(instance.Handle(), secondMethodToken, 0, ilNextOffset), E_INVALIDARG);
    EXPECT_EQ(PDBReader::GetNextUserCodeILOffset(nullptr, firstMethodToken, 0, ilNextOffset), E_INVALIDARG);
}

// -----------------------------------------------------------------------------
// GetStepRangeFromILOffset()
// -----------------------------------------------------------------------------

// The step range of an IL offset is the range between the sequence point of the offset and the next sequence
// point, so a step over the code stops at the next sequence point.
TEST(PdbReaderGetStepRangeFromILOffsetTest, ReportsStepRangeOfILOffset)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeSequencePointsWithHiddenImage("/src/Program.cs")));

    struct StepRangeCase
    {
        uint32_t ilOffset{0};
        uint32_t expectedStartOffset{0};
        uint32_t expectedEndOffset{0};
    };
    const std::vector<StepRangeCase> cases{
        {0, 0, 20},   // The first sequence point.
        {5, 0, 20},   // Inside the first sequence point.
        {25, 20, 40}, // Inside the second sequence point; the hidden sequence point is skipped.
        {40, 40, 40}, // The last sequence point; the caller uses the IL code size of the method.
        {100, 40, 40},
    };

    for (const StepRangeCase &testCase : cases)
    {
        uint32_t ilStartOffset = initialIlOffset;
        uint32_t ilEndOffset = initialIlOffset;
        ASSERT_EQ(PDBReader::GetStepRangeFromILOffset(instance.Handle(), firstMethodToken, testCase.ilOffset,
                                                      ilStartOffset, ilEndOffset),
                  S_OK)
            << "IL offset " << testCase.ilOffset;
        EXPECT_EQ(ilStartOffset, testCase.expectedStartOffset) << "IL offset " << testCase.ilOffset;
        EXPECT_EQ(ilEndOffset, testCase.expectedEndOffset) << "IL offset " << testCase.ilOffset;
    }
}

// An IL offset before the first sequence point of a method resolves to the step range that starts at offset 0 and
// ends at the first sequence point.
TEST(PdbReaderGetStepRangeFromILOffsetTest, ReportsStepRangeBeforeFirstSequencePoint)
{
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    builder.AddMethodDebugInformation(documentRid,
                                      SequencePointsBlobBuilder()
                                          .AddSequencePoint(secondSequencePointIlOffset, secondSequencePointStartLine,
                                                            secondSequencePointStartColumn, secondSequencePointEndLine,
                                                            secondSequencePointEndColumn)
                                          .Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    uint32_t ilStartOffset = initialIlOffset;
    uint32_t ilEndOffset = initialIlOffset;
    ASSERT_EQ(PDBReader::GetStepRangeFromILOffset(instance.Handle(), firstMethodToken, 10, ilStartOffset, ilEndOffset),
              S_OK);
    EXPECT_EQ(ilStartOffset, 0U);
    EXPECT_EQ(ilEndOffset, 20U);
}

TEST(PdbReaderGetStepRangeFromILOffsetTest, RejectsMethodWithoutSequencePoints)
{
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    builder.AddMethodDebugInformation(documentRid, {});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    uint32_t ilStartOffset = initialIlOffset;
    uint32_t ilEndOffset = initialIlOffset;
    EXPECT_EQ(PDBReader::GetStepRangeFromILOffset(instance.Handle(), firstMethodToken, 0, ilStartOffset, ilEndOffset),
              E_FAIL);
    EXPECT_EQ(ilStartOffset, 0U);
    EXPECT_EQ(ilEndOffset, 0U);
    EXPECT_EQ(PDBReader::GetStepRangeFromILOffset(instance.Handle(), secondMethodToken, 0, ilStartOffset, ilEndOffset),
              E_INVALIDARG);
    EXPECT_EQ(PDBReader::GetStepRangeFromILOffset(nullptr, firstMethodToken, 0, ilStartOffset, ilEndOffset),
              E_INVALIDARG);
}

// -----------------------------------------------------------------------------
// ResolveBreakpoints()
// -----------------------------------------------------------------------------

// A breakpoint of a source line is resolved to the sequence point that covers the line: the sequence point with
// the smallest end position at or after the requested position, and the end column selects the sequence point
// when several of them end on the same line.
TEST(PdbReaderResolveBreakpointsTest, ResolvesBreakpointOfLine)
{
    constexpr int32_t secondLine = 12;
    constexpr int32_t secondEndColumn = 30;
    constexpr int32_t thirdLine = 14;
    constexpr int32_t thirdEndColumn = 25;
    constexpr int32_t startColumn = 5;

    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    SequencePointsBlobBuilder seqPointsBuilder;
    seqPointsBuilder
        .AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine, startColumn,
                          firstSequencePointEndLine, firstSequencePointEndColumn)
        .AddSequencePoint(secondSequencePointIlOffset, secondLine, startColumn, secondLine, secondEndColumn)
        .AddSequencePoint(thirdSequencePointIlOffset, thirdLine, startColumn, thirdLine, thirdEndColumn);
    builder.AddMethodDebugInformation(documentRid, seqPointsBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SequencePointsBuffer seqPointsBuffer;
    std::vector<ResolvedBreakpoint> resolvedBreakpoints;

    // The line of the first sequence point.
    ASSERT_EQ(PDBReader::ResolveBreakpoints(instance.Handle(), {firstMethodToken}, 0, 0, 10, 0, resolvedBreakpoints,
                                            seqPointsBuffer),
              S_OK);
    ASSERT_EQ(resolvedBreakpoints.size(), 1U);
    EXPECT_EQ(resolvedBreakpoints.at(0).methodToken, firstMethodToken);
    EXPECT_EQ(resolvedBreakpoints.at(0).startLine, 10);
    EXPECT_EQ(resolvedBreakpoints.at(0).endLine, 10);
    EXPECT_EQ(resolvedBreakpoints.at(0).ilOffset, 0U);

    // A line between two sequence points is resolved to the code that follows it.
    resolvedBreakpoints.clear();
    ASSERT_EQ(PDBReader::ResolveBreakpoints(instance.Handle(), {firstMethodToken}, 0, 0, 11, 0, resolvedBreakpoints,
                                            seqPointsBuffer),
              S_OK);
    ASSERT_EQ(resolvedBreakpoints.size(), 1U);
    EXPECT_EQ(resolvedBreakpoints.at(0).startLine, 12);
    EXPECT_EQ(resolvedBreakpoints.at(0).ilOffset, 20U);
}

// A breakpoint of a line that the method does not cover is not resolved, and neither is a breakpoint of a
// method that has no debug information for the document.
TEST(PdbReaderResolveBreakpointsTest, RejectsBreakpointOutsideOfMethod)
{
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    const uint32_t otherDocumentRid = builder.AddDocument("/src/Other.cs");
    builder.AddMethodDebugInformation(documentRid,
                                      SequencePointsBlobBuilder()
                                          .AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine,
                                                            firstSequencePointStartColumn, firstSequencePointEndLine,
                                                            firstSequencePointEndColumn)
                                          .Build());
    builder.AddMethodDebugInformation(otherDocumentRid,
                                      SequencePointsBlobBuilder()
                                          .AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine,
                                                            firstSequencePointStartColumn, firstSequencePointEndLine,
                                                            firstSequencePointEndColumn)
                                          .Build());
    builder.AddMethodDebugInformation(0, {});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SequencePointsBuffer seqPointsBuffer;
    std::vector<ResolvedBreakpoint> resolvedBreakpoints;

    // The line is after the last sequence point of the method.
    EXPECT_EQ(PDBReader::ResolveBreakpoints(instance.Handle(), {firstMethodToken}, 0, 0, 11, 0, resolvedBreakpoints,
                                            seqPointsBuffer),
              E_FAIL);
    EXPECT_TRUE(resolvedBreakpoints.empty());

    // The sequence points of the method belong to another document.
    EXPECT_EQ(PDBReader::ResolveBreakpoints(instance.Handle(), {secondMethodToken}, 0, 0, 10, 0, resolvedBreakpoints,
                                            seqPointsBuffer),
              E_FAIL);
    EXPECT_TRUE(resolvedBreakpoints.empty());

    // The method has no debug information, and the PDB has no method of the requested token.
    EXPECT_EQ(PDBReader::ResolveBreakpoints(instance.Handle(), {thirdMethodToken}, 0, 0, 10, 0, resolvedBreakpoints,
                                            seqPointsBuffer),
              E_FAIL);
    EXPECT_EQ(PDBReader::ResolveBreakpoints(instance.Handle(), {fourthMethodToken}, 0, 0, 10, 0, resolvedBreakpoints,
                                            seqPointsBuffer),
              E_FAIL);
    EXPECT_EQ(
        PDBReader::ResolveBreakpoints(nullptr, {firstMethodToken}, 0, 0, 10, 0, resolvedBreakpoints, seqPointsBuffer),
        E_INVALIDARG);
    EXPECT_EQ(PDBReader::ResolveBreakpoints(instance.Handle(), {}, 0, 0, 10, 0, resolvedBreakpoints, seqPointsBuffer),
              E_INVALIDARG);
}

// A breakpoint of a line that several methods share is resolved for every method: the constructors of a type are
// resolved at once, since the line of a field initializer belongs to all of them.
TEST(PdbReaderResolveBreakpointsTest, ResolvesBreakpointOfEveryMethod)
{
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    builder.AddMethodDebugInformation(documentRid,
                                      SequencePointsBlobBuilder()
                                          .AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine,
                                                            firstSequencePointStartColumn, firstSequencePointEndLine,
                                                            firstSequencePointEndColumn)
                                          .Build());
    builder.AddMethodDebugInformation(documentRid,
                                      SequencePointsBlobBuilder()
                                          .AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine,
                                                            firstSequencePointStartColumn, firstSequencePointEndLine,
                                                            firstSequencePointEndColumn)
                                          .Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SequencePointsBuffer seqPointsBuffer;
    std::vector<ResolvedBreakpoint> resolvedBreakpoints;
    ASSERT_EQ(PDBReader::ResolveBreakpoints(instance.Handle(), {firstMethodToken, secondMethodToken}, 0, 0, 10, 0,
                                            resolvedBreakpoints, seqPointsBuffer),
              S_OK);
    ASSERT_EQ(resolvedBreakpoints.size(), 2U);
    EXPECT_EQ(resolvedBreakpoints.at(0).methodToken, firstMethodToken);
    EXPECT_EQ(resolvedBreakpoints.at(1).methodToken, secondMethodToken);
}

// A breakpoint of a line that starts an anonymous or local function belongs to the method that the line resolves
// to: the nested method is reported when the requested position is inside it, and the outer method otherwise,
// since the line of the outer method starts before the nested function.
TEST(PdbReaderResolveBreakpointsTest, ResolvesNestedMethodOfLine)
{
    // The outer method covers the lines 10-15 and the nested method the lines 11-13.
    constexpr int32_t outerStartLine = 10;
    constexpr int32_t startColumn = 5;
    constexpr int32_t outerEndLine = 15;
    constexpr int32_t outerEndColumn = 60;
    constexpr int32_t nestedStartLine = 11;
    constexpr int32_t nestedStartColumn = 9;
    constexpr int32_t nestedEndColumn = 40;
    constexpr uint32_t nestedIlOffset = 20;
    constexpr int32_t nestedSecondLine = 13;
    constexpr int32_t nestedSecondEndColumn = 20;

    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    builder.AddMethodDebugInformation(
        documentRid, SequencePointsBlobBuilder()
                         .AddSequencePoint(0, outerStartLine, startColumn, outerEndLine, outerEndColumn)
                         .Build());
    builder.AddMethodDebugInformation(
        documentRid,
        SequencePointsBlobBuilder()
            .AddSequencePoint(0, nestedStartLine, nestedStartColumn, nestedStartLine, nestedEndColumn)
            .AddSequencePoint(nestedIlOffset, nestedSecondLine, startColumn, nestedSecondLine, nestedSecondEndColumn)
            .Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SequencePointsBuffer seqPointsBuffer;
    std::vector<ResolvedBreakpoint> resolvedBreakpoints;

    // Without a column the breakpoint belongs to the outer method that starts on the line.
    ASSERT_EQ(PDBReader::ResolveBreakpoints(instance.Handle(), {firstMethodToken}, secondMethodToken, 0, 10, 0,
                                            resolvedBreakpoints, seqPointsBuffer),
              S_OK);
    ASSERT_EQ(resolvedBreakpoints.size(), 1U);
    EXPECT_EQ(resolvedBreakpoints.at(0).methodToken, firstMethodToken);
    EXPECT_EQ(resolvedBreakpoints.at(0).startLine, 10);
    EXPECT_EQ(resolvedBreakpoints.at(0).endLine, 15);

    // A column inside the nested method resolves the breakpoint to the nested method.
    resolvedBreakpoints.clear();
    ASSERT_EQ(PDBReader::ResolveBreakpoints(instance.Handle(), {firstMethodToken}, secondMethodToken, 0, 11, 20,
                                            resolvedBreakpoints, seqPointsBuffer),
              S_OK);
    ASSERT_EQ(resolvedBreakpoints.size(), 1U);
    EXPECT_EQ(resolvedBreakpoints.at(0).methodToken, secondMethodToken);
    EXPECT_EQ(resolvedBreakpoints.at(0).startLine, 11);
    EXPECT_EQ(resolvedBreakpoints.at(0).startColumn, 9);
    EXPECT_EQ(resolvedBreakpoints.at(0).endLine, 11);
    EXPECT_EQ(resolvedBreakpoints.at(0).endColumn, 40);
}

// A nested method that is not inside the sequence point of the outer method does not take the breakpoint of the
// line, so the breakpoint stays in the outer method.
TEST(PdbReaderResolveBreakpointsTest, ResolvesOuterMethodForNestedMethodOutsideOfIt)
{
    constexpr int32_t outerLine = 10;
    constexpr int32_t startColumn = 5;
    constexpr int32_t outerEndColumn = 60;
    constexpr int32_t nestedLine = 12;
    constexpr int32_t nestedEndColumn = 20;

    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    builder.AddMethodDebugInformation(
        documentRid,
        SequencePointsBlobBuilder().AddSequencePoint(0, outerLine, startColumn, outerLine, outerEndColumn).Build());
    builder.AddMethodDebugInformation(
        documentRid,
        SequencePointsBlobBuilder().AddSequencePoint(0, nestedLine, startColumn, nestedLine, nestedEndColumn).Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SequencePointsBuffer seqPointsBuffer;
    std::vector<ResolvedBreakpoint> resolvedBreakpoints;
    ASSERT_EQ(PDBReader::ResolveBreakpoints(instance.Handle(), {firstMethodToken}, secondMethodToken, 0, 10, 0,
                                            resolvedBreakpoints, seqPointsBuffer),
              S_OK);
    ASSERT_EQ(resolvedBreakpoints.size(), 1U);
    EXPECT_EQ(resolvedBreakpoints.at(0).methodToken, firstMethodToken);
    EXPECT_EQ(resolvedBreakpoints.at(0).startLine, 10);
}

// -----------------------------------------------------------------------------
// GetStateMachineMethods()
// -----------------------------------------------------------------------------

// The state machine methods of a module map the MoveNext() method of a state machine to its kickoff method, and
// the kickoff method back to MoveNext().
TEST(PdbReaderGetStateMachineMethodsTest, ReportsStateMachineMethods)
{
    PdbImageBuilder builder;
    builder.SetMethodDefCount(4);
    // StateMachineMethod rows: the MoveNext() method and the kickoff method of every state machine.
    builder.AddRow(mdtid_StateMachineMethod, {1, 2});
    builder.AddRow(mdtid_StateMachineMethod, {3, 4});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::unordered_map<uint32_t, uint32_t> moveNextToKickoff;
    std::unordered_map<uint32_t, uint32_t> kickoffToMoveNext;
    ASSERT_EQ(PDBReader::GetStateMachineMethods(instance.Handle(), moveNextToKickoff, kickoffToMoveNext), S_OK);
    // The methods are reported by their tokens rather than by their row indices.
    EXPECT_EQ(moveNextToKickoff, (std::unordered_map<uint32_t, uint32_t>{{firstMethodToken, secondMethodToken},
                                                                         {thirdMethodToken, fourthMethodToken}}));
    EXPECT_EQ(kickoffToMoveNext, (std::unordered_map<uint32_t, uint32_t>{{secondMethodToken, firstMethodToken},
                                                                         {fourthMethodToken, thirdMethodToken}}));
}

// A module without state machines has no state machine methods, which the reader reports as an error.
TEST(PdbReaderGetStateMachineMethodsTest, RejectsModuleWithoutStateMachines)
{
    PdbImageBuilder builder;
    builder.AddDocument("/src/Program.cs");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::unordered_map<uint32_t, uint32_t> moveNextToKickoff{{1, 1}};
    std::unordered_map<uint32_t, uint32_t> kickoffToMoveNext{{1, 1}};
    EXPECT_EQ(PDBReader::GetStateMachineMethods(instance.Handle(), moveNextToKickoff, kickoffToMoveNext), E_FAIL);
    EXPECT_TRUE(moveNextToKickoff.empty());
    EXPECT_TRUE(kickoffToMoveNext.empty());
    EXPECT_EQ(PDBReader::GetStateMachineMethods(nullptr, moveNextToKickoff, kickoffToMoveNext), E_INVALIDARG);
    EXPECT_TRUE(moveNextToKickoff.empty());
}

// -----------------------------------------------------------------------------
// GetImportsAndAliases()
// -----------------------------------------------------------------------------

// Kinds of the imports of an Imports blob (Portable PDB spec, 2.4).
constexpr uint8_t importNamespaceKind = 1;
constexpr uint8_t importAssemblyNamespaceKind = 2;
constexpr uint8_t importTypeKind = 3;
constexpr uint8_t importXmlNamespaceKind = 4;
constexpr uint8_t importAssemblyReferenceAliasKind = 5;
constexpr uint8_t aliasAssemblyReferenceKind = 6;
constexpr uint8_t aliasNamespaceKind = 7;
constexpr uint8_t aliasAssemblyNamespaceKind = 8;
constexpr uint8_t aliasTypeKind = 9;

// An import kind that the reader does not know.
constexpr uint8_t unknownImportKind = 0xFF;

// Appends an import to `blob`: the kind of the import followed by the compressed values of that kind. The
// values are the offsets of the names in the #Blob heap, the RIDs of the referenced assemblies and the coded
// index of a referenced type.
void AppendImport(std::vector<uint8_t> &blob, uint8_t kind, const std::vector<uint32_t> &values)
{
    util::AppendU8(blob, kind);
    for (const uint32_t value : values)
    {
        util::AppendCompressedU32(blob, value);
    }
}

// The imports of a method are stored in the import scopes of its local scopes: the scope of the method names the
// namespaces, the types and the aliases that the compiler imported for the code.
TEST(PdbReaderGetImportsAndAliasesTest, ReportsImportsOfImportScope)
{
    constexpr uint32_t scopeLength = 20;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    const uint32_t systemNamespace = builder.AddBlobText("System");
    const uint32_t collectionsNamespace = builder.AddBlobText("System.Collections");
    const uint32_t ioAlias = builder.AddBlobText("IO");
    const uint32_t xmlAlias = builder.AddBlobText("xml");
    const uint32_t uriNamespace = builder.AddBlobText("http://schemas.microsoft.com/uri");

    std::vector<uint8_t> imports;
    AppendImport(imports, importNamespaceKind, {systemNamespace});
    AppendImport(imports, importAssemblyNamespaceKind, {1, collectionsNamespace});
    AppendImport(imports, importTypeKind, {util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 0, 1)});
    AppendImport(imports, importXmlNamespaceKind, {xmlAlias, uriNamespace});
    AppendImport(imports, importAssemblyReferenceAliasKind, {ioAlias});
    AppendImport(imports, aliasAssemblyReferenceKind, {ioAlias, 2});
    AppendImport(imports, aliasNamespaceKind, {ioAlias, collectionsNamespace});
    AppendImport(imports, aliasAssemblyNamespaceKind, {ioAlias, 3, collectionsNamespace});
    AppendImport(imports, aliasTypeKind, {ioAlias, util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 1, 2)});

    // ImportScope row: no parent, the imports of the scope. LocalScope row: method 1, import scope 1, no local
    // variables, no local constants, IL offsets [0, 20).
    builder.AddRow(mdtid_ImportScope, {0, builder.AddBlob(imports)});
    builder.AddRow(mdtid_LocalScope, {1, 1, 0, 0, 0, scopeLength});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::unordered_map<ImportsKind, std::vector<Imports>> pdbImports;
    ASSERT_EQ(PDBReader::GetImportsAndAliases(instance.Handle(), firstMethodToken, 0, pdbImports), S_OK);
    ASSERT_EQ(pdbImports.size(), 9U);

    const std::vector<Imports> &namespaces = pdbImports.at(ImportsKind::ImportNamespace);
    ASSERT_EQ(namespaces.size(), 1U);
    EXPECT_TRUE(namespaces.at(0).alias.empty());
    EXPECT_EQ(namespaces.at(0).targetNamespace, "System");
    EXPECT_EQ(namespaces.at(0).token, 0U);

    // An import of a namespace of a referenced assembly reports the assembly token as well.
    const std::vector<Imports> &assemblies = pdbImports.at(ImportsKind::ImportAssemblyNamespace);
    ASSERT_EQ(assemblies.size(), 1U);
    EXPECT_EQ(assemblies.at(0).targetNamespace, "System.Collections");
    EXPECT_EQ(assemblies.at(0).token, TokenFromRid(1U, mdtAssemblyRef));

    // An imported type is reported as the token of the type definition.
    const std::vector<Imports> &types = pdbImports.at(ImportsKind::ImportType);
    ASSERT_EQ(types.size(), 1U);
    EXPECT_EQ(types.at(0).token, TokenFromRid(1U, mdtTypeDef));

    const std::vector<Imports> &xmlNamespaces = pdbImports.at(ImportsKind::ImportXmlNamespace);
    ASSERT_EQ(xmlNamespaces.size(), 1U);
    EXPECT_EQ(xmlNamespaces.at(0).alias, "xml");
    EXPECT_EQ(xmlNamespaces.at(0).targetNamespace, "http://schemas.microsoft.com/uri");

    const std::vector<Imports> &assemblyReferenceAliases = pdbImports.at(ImportsKind::ImportAssemblyReferenceAlias);
    ASSERT_EQ(assemblyReferenceAliases.size(), 1U);
    EXPECT_EQ(assemblyReferenceAliases.at(0).alias, "IO");

    const std::vector<Imports> &assemblyAliases = pdbImports.at(ImportsKind::AliasAssemblyReference);
    ASSERT_EQ(assemblyAliases.size(), 1U);
    EXPECT_EQ(assemblyAliases.at(0).alias, "IO");
    EXPECT_EQ(assemblyAliases.at(0).token, TokenFromRid(2U, mdtAssemblyRef));

    const std::vector<Imports> &namespaceAliases = pdbImports.at(ImportsKind::AliasNamespace);
    ASSERT_EQ(namespaceAliases.size(), 1U);
    EXPECT_EQ(namespaceAliases.at(0).alias, "IO");
    EXPECT_EQ(namespaceAliases.at(0).targetNamespace, "System.Collections");

    const std::vector<Imports> &assemblyNamespaceAliases = pdbImports.at(ImportsKind::AliasAssemblyNamespace);
    ASSERT_EQ(assemblyNamespaceAliases.size(), 1U);
    EXPECT_EQ(assemblyNamespaceAliases.at(0).alias, "IO");
    EXPECT_EQ(assemblyNamespaceAliases.at(0).token, TokenFromRid(3U, mdtAssemblyRef));
    EXPECT_EQ(assemblyNamespaceAliases.at(0).targetNamespace, "System.Collections");

    // An aliased type is reported as the token of the type reference.
    const std::vector<Imports> &typeAliases = pdbImports.at(ImportsKind::AliasType);
    ASSERT_EQ(typeAliases.size(), 1U);
    EXPECT_EQ(typeAliases.at(0).alias, "IO");
    EXPECT_EQ(typeAliases.at(0).token, TokenFromRid(2U, mdtTypeRef));
}

// The import scopes of a method form a chain: a scope holds the imports of the code block that declares it, and
// the parent of the scope holds the imports of the enclosing block, so the imports of the whole chain are the
// imports of the method.
TEST(PdbReaderGetImportsAndAliasesTest, ReportsImportsOfParentImportScopes)
{
    constexpr uint32_t scopeLength = 20;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    std::vector<uint8_t> methodImports;
    AppendImport(methodImports, importNamespaceKind, {builder.AddBlobText("System.Collections")});
    std::vector<uint8_t> moduleImports;
    AppendImport(moduleImports, importNamespaceKind, {builder.AddBlobText("System")});
    // ImportScope rows: the scope of the method has import scope 1 as its parent.
    builder.AddRow(mdtid_ImportScope, {0, builder.AddBlob(moduleImports)});
    builder.AddRow(mdtid_ImportScope, {1, builder.AddBlob(methodImports)});
    // LocalScope row: method 1, import scope 2, no local variables, no local constants, IL offsets [0, 20).
    builder.AddRow(mdtid_LocalScope, {1, 2, 0, 0, 0, scopeLength});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::unordered_map<ImportsKind, std::vector<Imports>> pdbImports;
    ASSERT_EQ(PDBReader::GetImportsAndAliases(instance.Handle(), firstMethodToken, 0, pdbImports), S_OK);
    ASSERT_EQ(pdbImports.size(), 1U);
    // The imports of the scope of the method are reported before the imports of its parent.
    const std::vector<Imports> &namespaces = pdbImports.at(ImportsKind::ImportNamespace);
    ASSERT_EQ(namespaces.size(), 2U);
    EXPECT_EQ(namespaces.at(0).targetNamespace, "System.Collections");
    EXPECT_EQ(namespaces.at(1).targetNamespace, "System");
}

// A chain of import scopes that references itself is a malformed PDB: the reader stops at the scope that it has
// already read instead of walking the chain forever.
TEST(PdbReaderGetImportsAndAliasesTest, StopsAtImportScopeCycle)
{
    constexpr uint32_t scopeLength = 20;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    std::vector<uint8_t> imports;
    AppendImport(imports, importNamespaceKind, {builder.AddBlobText("System")});
    // ImportScope rows: every scope is the parent of the other one.
    builder.AddRow(mdtid_ImportScope, {2, builder.AddBlob(imports)});
    builder.AddRow(mdtid_ImportScope, {1, builder.AddBlob(imports)});
    // LocalScope row: method 1, import scope 1, no local variables, no local constants, IL offsets [0, 20).
    builder.AddRow(mdtid_LocalScope, {1, 1, 0, 0, 0, scopeLength});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::unordered_map<ImportsKind, std::vector<Imports>> pdbImports;
    ASSERT_EQ(PDBReader::GetImportsAndAliases(instance.Handle(), firstMethodToken, 0, pdbImports), S_OK);
    // Both scopes are part of the chain, and the walk stops at the first scope that it revisits.
    const std::vector<Imports> &namespaces = pdbImports.at(ImportsKind::ImportNamespace);
    ASSERT_EQ(namespaces.size(), 2U);
    EXPECT_EQ(namespaces.at(0).targetNamespace, "System");
    EXPECT_EQ(namespaces.at(1).targetNamespace, "System");
}

// A scope without imports and a scope whose imports cannot be parsed are skipped, and the walk follows their
// parents, since the imports of the enclosing block are still valid.
TEST(PdbReaderGetImportsAndAliasesTest, SkipsImportScopesWithoutImports)
{
    constexpr uint32_t scopeLength = 20;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    std::vector<uint8_t> imports;
    AppendImport(imports, importNamespaceKind, {builder.AddBlobText("System")});
    // ImportScope rows: the scope of the method has no imports blob, its parent has an unknown import kind, and
    // the root scope has the valid imports.
    builder.AddRow(mdtid_ImportScope, {0, builder.AddBlob(imports)});
    builder.AddRow(mdtid_ImportScope, {1, builder.AddBlob({unknownImportKind})});
    builder.AddRow(mdtid_ImportScope, {2, 0});
    // LocalScope row: method 1, import scope 3, no local variables, no local constants, IL offsets [0, 20).
    builder.AddRow(mdtid_LocalScope, {1, 3, 0, 0, 0, scopeLength});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::unordered_map<ImportsKind, std::vector<Imports>> pdbImports;
    ASSERT_EQ(PDBReader::GetImportsAndAliases(instance.Handle(), firstMethodToken, 0, pdbImports), S_OK);
    ASSERT_EQ(pdbImports.size(), 1U);
    const std::vector<Imports> &namespaces = pdbImports.at(ImportsKind::ImportNamespace);
    ASSERT_EQ(namespaces.size(), 1U);
    EXPECT_EQ(namespaces.at(0).targetNamespace, "System");
}

TEST(PdbReaderGetImportsAndAliasesTest, ReportsNoImportsOutsideOfScope)
{
    constexpr uint32_t scopeStartOffset = 10;
    constexpr uint32_t scopeLength = 10;

    PdbImageBuilder builder;
    builder.SetMethodDefCount(1);
    std::vector<uint8_t> imports;
    AppendImport(imports, importNamespaceKind, {builder.AddBlobText("System")});
    builder.AddRow(mdtid_ImportScope, {0, builder.AddBlob(imports)});
    // LocalScope row: method 1, import scope 1, no local variables, no local constants, IL offsets [10, 20).
    builder.AddRow(mdtid_LocalScope, {1, 1, 0, 0, scopeStartOffset, scopeLength});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    // The IL offset is outside of the scope of the method, so no imports are reported.
    std::unordered_map<ImportsKind, std::vector<Imports>> pdbImports;
    ASSERT_EQ(PDBReader::GetImportsAndAliases(instance.Handle(), firstMethodToken, 0, pdbImports), S_OK);
    EXPECT_TRUE(pdbImports.empty());

    EXPECT_EQ(PDBReader::GetImportsAndAliases(nullptr, firstMethodToken, 0, pdbImports), E_INVALIDARG);
    EXPECT_TRUE(pdbImports.empty());
}

// A PDB without local scopes has no imports of any method.
TEST(PdbReaderGetImportsAndAliasesTest, RejectsPdbWithoutLocalScopes)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeDocumentImage("/src/Program.cs")));

    std::unordered_map<ImportsKind, std::vector<Imports>> pdbImports;
    EXPECT_EQ(PDBReader::GetImportsAndAliases(instance.Handle(), firstMethodToken, 0, pdbImports), E_FAIL);
    EXPECT_TRUE(pdbImports.empty());
}

// -----------------------------------------------------------------------------
// GetEmbeddedSource()
// -----------------------------------------------------------------------------

// Returns the EmbeddedSource blob of a document: the size of the uncompressed source followed by the source
// data. A size of 0 stores the source data uncompressed; otherwise the data is a raw deflate stream.
std::vector<uint8_t> MakeEmbeddedSourceBlob(const std::string &source, bool compressed)
{
    std::vector<uint8_t> blob;
    util::AppendU32(blob, compressed ? static_cast<uint32_t>(source.size()) : 0U);
    const std::vector<uint8_t> data(source.cbegin(), source.cend());
    if (compressed)
    {
        const std::vector<uint8_t> deflateStream = DebugInfoTestUtil::MakeDeflateStream(data);
        blob.insert(blob.end(), deflateStream.cbegin(), deflateStream.cend());
    }
    else
    {
        blob.insert(blob.end(), data.cbegin(), data.cend());
    }
    return blob;
}

// The source of a document is stored in the PDB as an EmbeddedSource record of the document, so the debugger can
// show the source of a module without the source files.
TEST(PdbReaderGetEmbeddedSourceTest, ReportsCompressedSource)
{
    const std::string source = "class Program\n{\n    static void Main() {}\n}\n";
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    builder.AddCustomDebugInformation(hasCustomDebugInformationDocument, documentRid, guidEmbeddedSource,
                                      MakeEmbeddedSourceBlob(source, true));

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::string sourceContent;
    ASSERT_EQ(PDBReader::GetEmbeddedSource(instance.Handle(), 0, sourceContent), S_OK);
    EXPECT_EQ(sourceContent, source);
}

TEST(PdbReaderGetEmbeddedSourceTest, ReportsUncompressedSource)
{
    const std::string source = "class Program {}";
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    builder.AddCustomDebugInformation(hasCustomDebugInformationDocument, documentRid, guidEmbeddedSource,
                                      MakeEmbeddedSourceBlob(source, false));

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::string sourceContent;
    ASSERT_EQ(PDBReader::GetEmbeddedSource(instance.Handle(), 0, sourceContent), S_OK);
    EXPECT_EQ(sourceContent, source);
}

// A document without source data is reported as an empty source, and a document without an EmbeddedSource record
// is reported as an error.
TEST(PdbReaderGetEmbeddedSourceTest, ReportsEmptySource)
{
    PdbImageBuilder builder;
    builder.AddDocument("/src/Program.cs");
    const uint32_t secondDocumentRid = builder.AddDocument("/src/Empty.cs");
    builder.AddCustomDebugInformation(hasCustomDebugInformationDocument, secondDocumentRid, guidEmbeddedSource,
                                      MakeEmbeddedSourceBlob({}, false));

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    // The second document has an EmbeddedSource record without source data.
    std::string sourceContent = "source";
    ASSERT_EQ(PDBReader::GetEmbeddedSource(instance.Handle(), 1, sourceContent), S_OK);
    EXPECT_TRUE(sourceContent.empty());

    // The first document has no EmbeddedSource record.
    EXPECT_EQ(PDBReader::GetEmbeddedSource(instance.Handle(), 0, sourceContent), E_FAIL);
    EXPECT_TRUE(sourceContent.empty());
    EXPECT_EQ(PDBReader::GetEmbeddedSource(nullptr, 1, sourceContent), E_INVALIDARG);
    EXPECT_TRUE(sourceContent.empty());
}

// The kind and the parent of a custom debug information record select the source of a document, so a record of
// another document is not the source of the requested one.
TEST(PdbReaderGetEmbeddedSourceTest, SkipsRecordsOfOtherDocumentsAndKinds)
{
    const std::string source = "class Other {}";
    PdbImageBuilder builder;
    const uint32_t firstDocumentRid = builder.AddDocument("/src/Program.cs");
    const uint32_t secondDocumentRid = builder.AddDocument("/src/Other.cs");
    builder.AddCustomDebugInformation(hasCustomDebugInformationDocument, firstDocumentRid, guidUnknownKind,
                                      MakeEmbeddedSourceBlob("class Unknown {}", false));
    builder.AddCustomDebugInformation(hasCustomDebugInformationDocument, secondDocumentRid, guidEmbeddedSource,
                                      MakeEmbeddedSourceBlob(source, false));

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    std::string sourceContent;
    ASSERT_EQ(PDBReader::GetEmbeddedSource(instance.Handle(), 1, sourceContent), S_OK);
    EXPECT_EQ(sourceContent, source);
    EXPECT_EQ(PDBReader::GetEmbeddedSource(instance.Handle(), 0, sourceContent), E_FAIL);
    EXPECT_TRUE(sourceContent.empty());
}

TEST(PdbReaderGetEmbeddedSourceTest, RejectsMalformedSourceData)
{
    constexpr uint32_t declaredSourceSize = 10;
    constexpr uint8_t notDeflateByte = 0xFF;
    constexpr uint8_t wrongSizeByte = 0xFF;

    // A blob that is too short to hold the uncompressed size, a blob whose deflate stream does not inflate and a
    // blob whose uncompressed size does not match the stream are rejected.
    const std::vector<uint8_t> tooShort{0, 0, 0};
    std::vector<uint8_t> notDeflate;
    util::AppendU32(notDeflate, declaredSourceSize);
    util::AppendBytes(notDeflate, {notDeflateByte, notDeflateByte, notDeflateByte, notDeflateByte});
    std::vector<uint8_t> wrongSize = MakeEmbeddedSourceBlob("class Program {}", true);
    wrongSize.at(0) = wrongSizeByte;

    for (const std::vector<uint8_t> &blob : {tooShort, notDeflate, wrongSize})
    {
        PdbImageBuilder builder;
        const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
        builder.AddCustomDebugInformation(hasCustomDebugInformationDocument, documentRid, guidEmbeddedSource, blob);

        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(builder.Build()));

        std::string sourceContent;
        EXPECT_EQ(PDBReader::GetEmbeddedSource(instance.Handle(), 0, sourceContent), E_FAIL);
        EXPECT_TRUE(sourceContent.empty());
    }
}

// -----------------------------------------------------------------------------
// ListEmbeddedSources()
// -----------------------------------------------------------------------------

// The embedded sources of the PDB are reported with the document indices of their documents, so the debugger can
// request the source of a document that the module refers to.
TEST(PdbReaderListEmbeddedSourcesTest, ReportsEmbeddedSources)
{
    PdbImageBuilder builder;
    const uint32_t firstDocumentRid = builder.AddDocument("/src/Program.cs");
    const uint32_t secondDocumentRid = builder.AddDocument("/src/Other.cs");
    builder.AddCustomDebugInformation(hasCustomDebugInformationDocument, firstDocumentRid, guidEmbeddedSource,
                                      MakeEmbeddedSourceBlob("class Program {}", false));
    builder.AddCustomDebugInformation(hasCustomDebugInformationDocument, secondDocumentRid, guidEmbeddedSource,
                                      MakeEmbeddedSourceBlob("class Other {}", false));

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SourceFileIndexWithName sources;
    ASSERT_EQ(PDBReader::ListEmbeddedSources(instance.Handle(), sources), S_OK);
    ASSERT_EQ(sources.size(), 2U);
    EXPECT_EQ(sources.at(0).first, 0U);
    EXPECT_EQ(sources.at(0).second, "/src/Program.cs");
    EXPECT_EQ(sources.at(1).first, 1U);
    EXPECT_EQ(sources.at(1).second, "/src/Other.cs");
    // The document index is the one of GetSourceFile() and GetAllSourceFiles().
    std::string sourceFilePath;
    std::string algorithm;
    std::string checksum;
    ASSERT_EQ(PDBReader::GetSourceFile(instance.Handle(), sources.at(1).first, sourceFilePath, algorithm, checksum),
              S_OK);
    EXPECT_EQ(sourceFilePath, sources.at(1).second);
}

// Only the EmbeddedSource records of documents are embedded sources: the records of other entities and the
// records of documents that the PDB does not have are skipped.
TEST(PdbReaderListEmbeddedSourcesTest, SkipsRecordsOutsideOfDocuments)
{
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    builder.AddCustomDebugInformation(hasCustomDebugInformationModule, 1, guidEmbeddedSource,
                                      MakeEmbeddedSourceBlob("module", false));
    builder.AddCustomDebugInformation(hasCustomDebugInformationDocument, documentRid + 1, guidEmbeddedSource,
                                      MakeEmbeddedSourceBlob("missing document", false));
    builder.AddCustomDebugInformation(hasCustomDebugInformationDocument, documentRid, guidUnknownKind,
                                      MakeEmbeddedSourceBlob("unknown kind", false));
    builder.AddCustomDebugInformation(hasCustomDebugInformationDocument, documentRid, guidEmbeddedSource,
                                      MakeEmbeddedSourceBlob("class Program {}", false));

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SourceFileIndexWithName sources;
    ASSERT_EQ(PDBReader::ListEmbeddedSources(instance.Handle(), sources), S_OK);
    ASSERT_EQ(sources.size(), 1U);
    EXPECT_EQ(sources.at(0).first, 0U);
    EXPECT_EQ(sources.at(0).second, "/src/Program.cs");
}

TEST(PdbReaderListEmbeddedSourcesTest, RejectsPdbWithoutEmbeddedSources)
{
    PdbImageBuilder builder;
    builder.AddDocument("/src/Program.cs");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SourceFileIndexWithName sources{{0, "source"}};
    EXPECT_EQ(PDBReader::ListEmbeddedSources(instance.Handle(), sources), E_FAIL);
    EXPECT_TRUE(sources.empty());
    EXPECT_EQ(PDBReader::ListEmbeddedSources(nullptr, sources), E_INVALIDARG);
    EXPECT_TRUE(sources.empty());
}

TEST_F(PdbReaderSourceFileMapTest, ListEmbeddedSourcesAppliesSourceFileMap)
{
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/old/Program.cs");
    builder.AddCustomDebugInformation(hasCustomDebugInformationDocument, documentRid, guidEmbeddedSource,
                                      MakeEmbeddedSourceBlob("class Program {}", false));

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    SetSourceFileMap({{"/old", "/new"}});

    SourceFileIndexWithName sources;
    ASSERT_EQ(PDBReader::ListEmbeddedSources(instance.Handle(), sources), S_OK);
    ASSERT_EQ(sources.size(), 1U);
    EXPECT_EQ(sources.at(0).second, "/new/Program.cs");
}

// -----------------------------------------------------------------------------
// ListSourceLinkSources()
// -----------------------------------------------------------------------------

// Returns the blob of the SourceLink record that is attached to the module: the JSON object that maps the
// patterns of the document paths to the URLs of the source files.
std::vector<uint8_t> MakeSourceLinkBlob(const std::string &sourceLinkJson)
{
    return {sourceLinkJson.cbegin(), sourceLinkJson.cend()};
}

// The SourceLink record of the module maps the documents of the PDB to the URLs of the source files: the text
// that the path pattern matches with its '*' is substituted into the URL pattern.
TEST(PdbReaderListSourceLinkSourcesTest, ReportsSourceLinkUrls)
{
    PdbImageBuilder builder;
    builder.AddDocument("/src/Program.cs");
    builder.AddDocument("/other/Other.cs");
    builder.AddCustomDebugInformation(hasCustomDebugInformationModule, 1, guidSourceLink,
                                      MakeSourceLinkBlob(R"({"documents":{"/src/*":"https://example.com/src/*"}})"));

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SourceFileIndexWithNameAndURL sources;
    ASSERT_EQ(PDBReader::ListSourceLinkSources(instance.Handle(), sources), S_OK);
    ASSERT_EQ(sources.size(), 1U);
    EXPECT_EQ(std::get<0>(sources.at(0)), 0U);
    EXPECT_EQ(std::get<1>(sources.at(0)), "/src/Program.cs");
    EXPECT_EQ(std::get<2>(sources.at(0)), "https://example.com/src/Program.cs");
}

// The patterns of the SourceLink JSON are tried in the order of the JSON object: both patterns of the test
// match the document path, and the first of them determines the URL.
TEST(PdbReaderListSourceLinkSourcesTest, ReportsUrlOfFirstMatchingPattern)
{
    struct PatternOrderCase
    {
        std::string sourceLinkJson;
        std::string expectedUrl;
    };
    const std::vector<PatternOrderCase> cases{
        {R"({"documents":{"/src/*":"https://first/*",)"
         R"("*/Program.cs":"https://second*"}})",
         "https://first/Program.cs"},
        {R"({"documents":{"*/Program.cs":"https://second*",)"
         R"("/src/*":"https://first/*"}})",
         "https://second/src"},
    };

    for (const PatternOrderCase &testCase : cases)
    {
        PdbImageBuilder builder;
        builder.AddDocument("/src/Program.cs");
        builder.AddCustomDebugInformation(hasCustomDebugInformationModule, 1, guidSourceLink,
                                          MakeSourceLinkBlob(testCase.sourceLinkJson));

        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(builder.Build()));

        SourceFileIndexWithNameAndURL sources;
        ASSERT_EQ(PDBReader::ListSourceLinkSources(instance.Handle(), sources), S_OK);
        ASSERT_EQ(sources.size(), 1U);
        EXPECT_EQ(std::get<2>(sources.at(0)), testCase.expectedUrl) << testCase.sourceLinkJson;
    }
}

// A pattern without a wildcard matches the whole path, and a URL pattern without a wildcard is used as it is.
TEST(PdbReaderListSourceLinkSourcesTest, ReportsUrlWithoutWildcard)
{
    PdbImageBuilder builder;
    builder.AddDocument("/src/Program.cs");
    builder.AddDocument("/src/Other.cs");
    builder.AddCustomDebugInformation(
        hasCustomDebugInformationModule, 1, guidSourceLink,
        MakeSourceLinkBlob(R"({"documents":{"/src/Program.cs":"https://example.com/"}})"));

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SourceFileIndexWithNameAndURL sources;
    ASSERT_EQ(PDBReader::ListSourceLinkSources(instance.Handle(), sources), S_OK);
    ASSERT_EQ(sources.size(), 1U);
    EXPECT_EQ(std::get<1>(sources.at(0)), "/src/Program.cs");
    EXPECT_EQ(std::get<2>(sources.at(0)), "https://example.com/");
}

// A SourceLink record that is missing, that is not a JSON object or that has no documents object maps no
// documents of the PDB.
TEST(PdbReaderListSourceLinkSourcesTest, RejectsMalformedSourceLink)
{
    const std::vector<std::string> sourceLinks{"not a json", R"({"documents":{}})", R"({"documents":42})",
                                               R"({"other":{"/src/*":"https://example.com/*"}})"};
    for (const std::string &sourceLink : sourceLinks)
    {
        PdbImageBuilder builder;
        builder.AddDocument("/src/Program.cs");
        builder.AddCustomDebugInformation(hasCustomDebugInformationModule, 1, guidSourceLink,
                                          MakeSourceLinkBlob(sourceLink));

        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(builder.Build()));

        SourceFileIndexWithNameAndURL sources{{0, "path", "url"}};
        EXPECT_EQ(PDBReader::ListSourceLinkSources(instance.Handle(), sources), E_FAIL) << sourceLink;
        EXPECT_TRUE(sources.empty());
    }

    // A PDB without a SourceLink record maps no documents as well.
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeDocumentImage("/src/Program.cs")));
    SourceFileIndexWithNameAndURL sources;
    EXPECT_EQ(PDBReader::ListSourceLinkSources(instance.Handle(), sources), E_FAIL);
    EXPECT_EQ(PDBReader::ListSourceLinkSources(nullptr, sources), E_INVALIDARG);
}

TEST_F(PdbReaderSourceFileMapTest, ListSourceLinkSourcesAppliesSourceFileMap)
{
    PdbImageBuilder builder;
    builder.AddDocument("/old/Program.cs");
    builder.AddCustomDebugInformation(hasCustomDebugInformationModule, 1, guidSourceLink,
                                      MakeSourceLinkBlob(R"({"documents":{"/old/*":"https://example.com/*"}})"));

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));
    SetSourceFileMap({{"/old", "/new"}});

    SourceFileIndexWithNameAndURL sources;
    ASSERT_EQ(PDBReader::ListSourceLinkSources(instance.Handle(), sources), S_OK);
    ASSERT_EQ(sources.size(), 1U);
    // The source file map is applied to the path of the document that is reported, but the patterns of the
    // SourceLink record match the path that the PDB stores.
    EXPECT_EQ(std::get<1>(sources.at(0)), "/new/Program.cs");
    EXPECT_EQ(std::get<2>(sources.at(0)), "https://example.com/Program.cs");
}

// -----------------------------------------------------------------------------
// GetGotoTarget()
// -----------------------------------------------------------------------------

// The message that the reader reports when the position of the target has no executable code.
constexpr const char *pNoExecutableCodeMessage =
    "No executable code of the debugger's target code type is associated with this line. "
    "Possible causes include: conditional compilation, compiler optimization, or the target "
    "architecture of this line is not supported by the current debugger code type.";

// A goto target of a source position is the sequence point that covers the position, so the debugger sets the
// instruction pointer to the code of the position.
TEST(PdbReaderGetGotoTargetTest, ReportsSequencePointOfPosition)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeSequencePointsImage("/src/Program.cs")));

    SequencePoint sequencePoint;
    std::string output;
    ASSERT_EQ(PDBReader::GetGotoTarget(instance.Handle(), firstMethodToken, 10, 10, sequencePoint, output), S_OK);
    ExpectSequencePoint(sequencePoint, firstSequencePointStartLine, firstSequencePointStartColumn,
                        firstSequencePointEndLine, firstSequencePointEndColumn, firstSequencePointIlOffset, 0);
    EXPECT_TRUE(output.empty());

    ASSERT_EQ(PDBReader::GetGotoTarget(instance.Handle(), firstMethodToken, 11, 20, sequencePoint, output), S_OK);
    ExpectSequencePoint(sequencePoint, secondSequencePointStartLine, secondSequencePointStartColumn,
                        secondSequencePointEndLine, secondSequencePointEndColumn, secondSequencePointIlOffset, 0);
}

// A position without executable code is reported to the debugger, and the sequence point stays empty.
TEST(PdbReaderGetGotoTargetTest, RejectsPositionWithoutExecutableCode)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeSequencePointsImage("/src/Program.cs")));

    SequencePoint sequencePoint;
    std::string output;
    for (const int32_t line : {9, 12})
    {
        EXPECT_EQ(PDBReader::GetGotoTarget(instance.Handle(), firstMethodToken, line, 0, sequencePoint, output),
                  E_INVALIDARG)
            << "line " << line;
        ExpectSequencePoint(sequencePoint, 0, 0, 0, 0, 0, 0);
        EXPECT_EQ(output, pNoExecutableCodeMessage) << "line " << line;
    }
}

// The code of a sequence point covers every position of the sequence point, so a target inside the code of a
// multi-line sequence point is the sequence point itself.
TEST(PdbReaderGetGotoTargetTest, ReportsSequencePointOfMultiLineCode)
{
    constexpr int32_t startLine = 10;
    constexpr int32_t startColumn = 5;
    constexpr int32_t endLine = 12;
    constexpr int32_t endColumn = 20;

    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    builder.AddMethodDebugInformation(
        documentRid,
        SequencePointsBlobBuilder().AddSequencePoint(0, startLine, startColumn, endLine, endColumn).Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SequencePoint sequencePoint;
    std::string output;
    // A line inside the sequence point.
    ASSERT_EQ(PDBReader::GetGotoTarget(instance.Handle(), firstMethodToken, 11, 0, sequencePoint, output), S_OK);
    ExpectSequencePoint(sequencePoint, startLine, startColumn, endLine, endColumn, 0, 0);

    // A column before the start column of the sequence point on the line: the code that follows the position is
    // reported.
    ASSERT_EQ(PDBReader::GetGotoTarget(instance.Handle(), firstMethodToken, 10, 3, sequencePoint, output), S_OK);
    ExpectSequencePoint(sequencePoint, startLine, startColumn, endLine, endColumn, 0, 0);

    // A position after the end of the sequence point has no executable code.
    EXPECT_EQ(PDBReader::GetGotoTarget(instance.Handle(), firstMethodToken, 12, 25, sequencePoint, output),
              E_INVALIDARG);
    EXPECT_EQ(output, pNoExecutableCodeMessage);
}

// The sequence point whose start column follows the requested column is reported when a line has no code that
// covers the position, and the closest of them is reported when several sequence points start on the line.
TEST(PdbReaderGetGotoTargetTest, ReportsClosestSequencePointOfColumn)
{
    constexpr int32_t startLine = 10;
    constexpr int32_t startColumn = 5;
    constexpr int32_t endLine = 12;
    constexpr int32_t endColumn = 20;
    constexpr uint32_t secondIlOffset = 20;
    constexpr int32_t secondStartColumn = 25;
    constexpr int32_t secondEndLine = 14;
    constexpr int32_t secondEndColumn = 30;

    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    SequencePointsBlobBuilder seqPointsBuilder;
    seqPointsBuilder.AddSequencePoint(0, startLine, startColumn, endLine, endColumn)
        .AddSequencePoint(secondIlOffset, startLine, secondStartColumn, secondEndLine, secondEndColumn);
    builder.AddMethodDebugInformation(documentRid, seqPointsBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SequencePoint sequencePoint;
    std::string output;
    ASSERT_EQ(PDBReader::GetGotoTarget(instance.Handle(), firstMethodToken, 10, 3, sequencePoint, output), S_OK);
    ExpectSequencePoint(sequencePoint, startLine, startColumn, endLine, endColumn, 0, 0);
}

TEST(PdbReaderGetGotoTargetTest, RejectsMethodWithoutExecutableCode)
{
    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    builder.AddMethodDebugInformation(documentRid, {});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    SequencePoint sequencePoint;
    std::string output = "output";
    EXPECT_EQ(PDBReader::GetGotoTarget(instance.Handle(), firstMethodToken, 10, 0, sequencePoint, output), E_FAIL);
    EXPECT_TRUE(output.empty());
    EXPECT_EQ(PDBReader::GetGotoTarget(instance.Handle(), secondMethodToken, 10, 0, sequencePoint, output),
              E_INVALIDARG);
    EXPECT_EQ(PDBReader::GetGotoTarget(nullptr, firstMethodToken, 10, 0, sequencePoint, output), E_INVALIDARG);
}

// -----------------------------------------------------------------------------
// GetBreakpointLocations()
// -----------------------------------------------------------------------------

// Checks that `location` covers the given source range.
void ExpectLocation(const BreakpointLocation &location, int32_t line, int32_t column, int32_t endLine,
                    int32_t endColumn)
{
    EXPECT_EQ(location.line, line);
    EXPECT_EQ(location.column, column);
    EXPECT_EQ(location.endLine, endLine);
    EXPECT_EQ(location.endColumn, endColumn);
}

// A breakpoint of a source line is resolved to the sequence points of the line, so the debugger knows the code
// that the line has.
TEST(PdbReaderGetBreakpointLocationsTest, ReportsLocationsOfLine)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeSequencePointsImage("/src/Program.cs")));

    BreakpointLocation rangeToSearch;
    rangeToSearch.line = secondSequencePointStartLine;
    std::vector<BreakpointLocation> locations;
    SequencePointsBuffer seqPointsBuffer;
    ASSERT_EQ(PDBReader::GetBreakpointLocations(instance.Handle(), {firstMethodToken}, 0, rangeToSearch, locations,
                                                seqPointsBuffer),
              S_OK);
    ASSERT_EQ(locations.size(), 1U);
    ExpectLocation(locations.at(0), secondSequencePointStartLine, secondSequencePointStartColumn,
                   secondSequencePointEndLine, secondSequencePointEndColumn);
}

// A breakpoint of a range of source lines is resolved to every sequence point that intersects the range.
TEST(PdbReaderGetBreakpointLocationsTest, ReportsLocationsOfRange)
{
    constexpr int32_t rangeStartColumn = 10;
    constexpr int32_t rangeEndColumn = 10;
    constexpr int32_t lineBeforeMethod = 9;

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeSequencePointsImage("/src/Program.cs")));

    BreakpointLocation rangeToSearch;
    rangeToSearch.line = firstSequencePointStartLine;
    rangeToSearch.column = rangeStartColumn;
    rangeToSearch.endLine = secondSequencePointStartLine;
    rangeToSearch.endColumn = rangeEndColumn;
    std::vector<BreakpointLocation> locations;
    SequencePointsBuffer seqPointsBuffer;
    ASSERT_EQ(PDBReader::GetBreakpointLocations(instance.Handle(), {firstMethodToken}, 0, rangeToSearch, locations,
                                                seqPointsBuffer),
              S_OK);
    ASSERT_EQ(locations.size(), 2U);
    ExpectLocation(locations.at(0), firstSequencePointStartLine, firstSequencePointStartColumn,
                   firstSequencePointEndLine, firstSequencePointEndColumn);
    ExpectLocation(locations.at(1), secondSequencePointStartLine, secondSequencePointStartColumn,
                   secondSequencePointEndLine, secondSequencePointEndColumn);

    // A range before the first sequence point of the method has no locations.
    locations.clear();
    rangeToSearch.line = lineBeforeMethod;
    rangeToSearch.column = 0;
    rangeToSearch.endLine = lineBeforeMethod;
    rangeToSearch.endColumn = 0;
    ASSERT_EQ(PDBReader::GetBreakpointLocations(instance.Handle(), {firstMethodToken}, 0, rangeToSearch, locations,
                                                seqPointsBuffer),
              S_OK);
    EXPECT_TRUE(locations.empty());
}

// Without the end of the search range, the range covers the rest of the start line, the way the debugger sends a
// breakpoint of a source line from the gutter of the editor.
TEST(PdbReaderGetBreakpointLocationsTest, DefaultsEndOfRangeToStartLine)
{
    constexpr int32_t rangeStartColumn = 15;
    constexpr int32_t columnAfterStatement = 21;

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeSequencePointsImage("/src/Program.cs")));

    BreakpointLocation rangeToSearch;
    rangeToSearch.line = firstSequencePointStartLine;
    rangeToSearch.column = rangeStartColumn;
    std::vector<BreakpointLocation> locations;
    SequencePointsBuffer seqPointsBuffer;
    ASSERT_EQ(PDBReader::GetBreakpointLocations(instance.Handle(), {firstMethodToken}, 0, rangeToSearch, locations,
                                                seqPointsBuffer),
              S_OK);
    // The sequence point of the line ends at the column 20, so it intersects the range that starts at the
    // column 15.
    ASSERT_EQ(locations.size(), 1U);
    ExpectLocation(locations.at(0), firstSequencePointStartLine, firstSequencePointStartColumn,
                   firstSequencePointEndLine, firstSequencePointEndColumn);

    // The sequence point ends before the requested column.
    locations.clear();
    rangeToSearch.column = columnAfterStatement;
    ASSERT_EQ(PDBReader::GetBreakpointLocations(instance.Handle(), {firstMethodToken}, 0, rangeToSearch, locations,
                                                seqPointsBuffer),
              S_OK);
    EXPECT_TRUE(locations.empty());
}

// Two methods can resolve a breakpoint to the same start position, for example, when a constructor and the method
// of a field initializer share the line. A sequence point that ends later covers the earlier one, so the location
// is reported once with the larger end.
TEST(PdbReaderGetBreakpointLocationsTest, CollapsesLocationsOfSameStart)
{
    constexpr int32_t longerEndColumn = 40;

    PdbImageBuilder builder;
    const uint32_t documentRid = builder.AddDocument("/src/Program.cs");
    builder.AddMethodDebugInformation(documentRid,
                                      SequencePointsBlobBuilder()
                                          .AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine,
                                                            firstSequencePointStartColumn, firstSequencePointEndLine,
                                                            firstSequencePointEndColumn)
                                          .Build());
    builder.AddMethodDebugInformation(
        documentRid, SequencePointsBlobBuilder()
                         .AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine,
                                           firstSequencePointStartColumn, firstSequencePointEndLine, longerEndColumn)
                         .Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    BreakpointLocation rangeToSearch;
    rangeToSearch.line = firstSequencePointStartLine;
    std::vector<BreakpointLocation> locations;
    SequencePointsBuffer seqPointsBuffer;
    ASSERT_EQ(PDBReader::GetBreakpointLocations(instance.Handle(), {firstMethodToken, secondMethodToken}, 0,
                                                rangeToSearch, locations, seqPointsBuffer),
              S_OK);
    ASSERT_EQ(locations.size(), 1U);
    ExpectLocation(locations.at(0), firstSequencePointStartLine, firstSequencePointStartColumn,
                   firstSequencePointEndLine, longerEndColumn);
}

// A sequence point of another document is not a location of the requested source file.
TEST(PdbReaderGetBreakpointLocationsTest, SkipsSequencePointsOfOtherDocuments)
{
    constexpr int32_t otherDocumentLine = 20;
    constexpr int32_t otherDocumentStartColumn = 5;
    constexpr int32_t otherDocumentEndColumn = 20;

    PdbImageBuilder builder;
    const uint32_t firstDocumentRid = builder.AddDocument("/src/Program.cs");
    const uint32_t secondDocumentRid = builder.AddDocument("/src/Other.cs");
    builder.AddMethodDebugInformation(firstDocumentRid,
                                      SequencePointsBlobBuilder()
                                          .AddSequencePoint(firstSequencePointIlOffset, firstSequencePointStartLine,
                                                            firstSequencePointStartColumn, firstSequencePointEndLine,
                                                            firstSequencePointEndColumn)
                                          .Build());
    builder.AddMethodDebugInformation(
        secondDocumentRid,
        SequencePointsBlobBuilder()
            .AddSequencePoint(0, otherDocumentLine, otherDocumentStartColumn, otherDocumentLine, otherDocumentEndColumn)
            .Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    BreakpointLocation rangeToSearch;
    rangeToSearch.line = firstSequencePointStartLine;
    rangeToSearch.endLine = otherDocumentLine;
    std::vector<BreakpointLocation> locations;
    SequencePointsBuffer seqPointsBuffer;
    ASSERT_EQ(PDBReader::GetBreakpointLocations(instance.Handle(), {firstMethodToken, secondMethodToken}, 1,
                                                rangeToSearch, locations, seqPointsBuffer),
              S_OK);
    // Only the sequence point of the second method belongs to the requested document.
    ASSERT_EQ(locations.size(), 1U);
    ExpectLocation(locations.at(0), otherDocumentLine, otherDocumentStartColumn, otherDocumentLine,
                   otherDocumentEndColumn);
}

TEST(PdbReaderGetBreakpointLocationsTest, RejectsInvalidArguments)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeSequencePointsImage("/src/Program.cs")));

    BreakpointLocation rangeToSearch;
    rangeToSearch.line = firstSequencePointStartLine;
    std::vector<BreakpointLocation> locations{{firstSequencePointStartLine, firstSequencePointStartColumn,
                                               firstSequencePointEndLine, firstSequencePointEndColumn}};
    SequencePointsBuffer seqPointsBuffer;

    // A line of 0 is not a source line, and a breakpoint needs at least one method to search in.
    EXPECT_EQ(PDBReader::GetBreakpointLocations(instance.Handle(), {firstMethodToken}, 0, BreakpointLocation{},
                                                locations, seqPointsBuffer),
              E_INVALIDARG);
    EXPECT_TRUE(locations.empty());
    locations.push_back(BreakpointLocation{firstSequencePointStartLine, firstSequencePointStartColumn,
                                           firstSequencePointEndLine, firstSequencePointEndColumn});
    EXPECT_EQ(PDBReader::GetBreakpointLocations(instance.Handle(), {}, 0, rangeToSearch, locations, seqPointsBuffer),
              E_INVALIDARG);
    EXPECT_TRUE(locations.empty());
    EXPECT_EQ(
        PDBReader::GetBreakpointLocations(nullptr, {firstMethodToken}, 0, rangeToSearch, locations, seqPointsBuffer),
        E_INVALIDARG);
}

// -----------------------------------------------------------------------------
// AlignedBuffer
// -----------------------------------------------------------------------------

// The parser writes whole structures into the buffer, so the storage of the buffer must be aligned for the
// element type, which the storage of a byte vector does not guarantee.
TEST(PdbReaderAlignedBufferTest, ReservesAlignedStorage)
{
    constexpr size_t overAlignedAlignment = 32;

    struct alignas(overAlignedAlignment) OverAligned
    {
        uint64_t value{0};
    };

    PDBReader::AlignedBuffer<OverAligned> buffer;
    const auto *pStorage = reinterpret_cast<const uint8_t *>(buffer.Reserve(sizeof(OverAligned)));
    ASSERT_NE(pStorage, nullptr);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(pStorage) % alignof(OverAligned), 0U);
}

// The buffer is reused between the methods of a PDB, so the storage is kept while the requested size fits into
// it and is replaced only by a larger one.
TEST(PdbReaderAlignedBufferTest, ReusesStorageOfCapacity)
{
    PDBReader::AlignedBuffer<md_sequence_points_t> buffer;
    const md_sequence_points_t *const pStorage = buffer.Reserve(64);
    ASSERT_NE(pStorage, nullptr);
    EXPECT_EQ(buffer.Reserve(64), pStorage);
    EXPECT_EQ(buffer.Reserve(32), pStorage);

    // A larger request returns a buffer that holds the requested size.
    const md_sequence_points_t *const pGrown = buffer.Reserve(4096);
    ASSERT_NE(pGrown, nullptr);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(pGrown) % alignof(md_sequence_points_t), 0U);
    EXPECT_EQ(buffer.Reserve(2048), pGrown);
}

} // unnamed namespace
