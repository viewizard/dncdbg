// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The tests cover the Portable PDB API declared in dnmd_pdb.h: the PDB identity stored in the #Pdb
// stream, the document name, imports and sequence points blobs. Every metadata image is assembled
// in memory from the Portable PDB specification, so the tests do not depend on precompiled fixtures.

#include "unit-tests/third-party/dnmd_test_util.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <dnmd.h>
#include <dnmd_pdb.h>
#include <gtest/gtest.h>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{

namespace util = DnmdTestUtil;
using ImportKind = md_imports__::imports_t::kind_t;

// -----------------------------------------------------------------------------
// Helpers
// -----------------------------------------------------------------------------

std::vector<uint8_t> MakeEmptyTablesStream()
{
    return util::TableStreamBuilder().Build();
}

std::vector<uint8_t> MakeBlobMetadata(const util::BlobHeapBuilder &blobs)
{
    util::MetadataBuilder builder;
    builder.AddStream("#Blob", blobs.Bytes()).AddStream("#~", MakeEmptyTablesStream());
    return builder.Build();
}

std::vector<uint8_t> MakePdbMetadata(const std::array<uint8_t, util::pdbIdSize> &pdbId)
{
    const util::TableStreamBuilder::RowCounts referencedRows{};
    util::MetadataBuilder builder;
    builder.AddStream("#Pdb", util::BuildPdbStream(pdbId, 0, referencedRows)).AddStream("#~", MakeEmptyTablesStream());
    return builder.Build();
}

// Builds Portable PDB metadata containing a Document table and MethodDebugInformation rows.
// |documentColumns| holds the Document column value for each MethodDebugInformation row.
std::vector<uint8_t> BuildSequencePointsMetadata(uint32_t documentCount, const std::vector<uint32_t> &documentColumns)
{
    util::TableStreamBuilder tableBuilder;
    if (documentCount != 0)
    {
        const size_t documentColumnCount = util::GetTableColumns(mdtid_Document).size();
        util::TableStreamBuilder::Rows documents(documentCount, util::TableStreamBuilder::Row(documentColumnCount, 0));
        tableBuilder.AddTable(mdtid_Document, std::move(documents));
    }
    util::TableStreamBuilder::Rows methodDebugInformation;
    methodDebugInformation.reserve(documentColumns.size());
    for (const uint32_t documentColumn : documentColumns)
    {
        methodDebugInformation.push_back({documentColumn, 0});
    }
    tableBuilder.AddTable(mdtid_MethodDebugInformation, std::move(methodDebugInformation));

    util::MetadataBuilder builder;
    builder.AddStream("#~", tableBuilder.Build());
    return builder.Build();
}

// Provides storage aligned for any type, used for structures with flexible array members.
class AlignedStorage
{
  public:

    explicit AlignedStorage(size_t size)
        : m_storage((size + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t))
    {
    }

    template <typename T>
    T *As()
    {
        return reinterpret_cast<T *>(m_storage.data());
    }

  private:

    std::vector<std::max_align_t> m_storage;
};

// Appends an import entry: the kind byte followed by the compressed values of that kind.
void AppendImport(std::vector<uint8_t> &blob, uint8_t kind, const std::vector<uint32_t> &values)
{
    util::AppendU8(blob, kind);
    for (const uint32_t value : values)
    {
        util::AppendCompressedU32(blob, value);
    }
}

// Builds a DocumentName blob: the separator byte followed by the compressed offsets of the parts.
std::vector<uint8_t> MakeDocumentNameBlob(uint8_t separator, const std::vector<uint32_t> &partOffsets)
{
    std::vector<uint8_t> blob;
    blob.push_back(separator);
    for (const uint32_t offset : partOffsets)
    {
        util::AppendCompressedU32(blob, offset);
    }
    return blob;
}

// The payload of a sequence point record is stored in an anonymous union of
// md_sequence_points_t::record_t. The project clang-tidy checks do not allow accessing union
// members directly, so the payloads are copied into plain structures with the same layout before
// the fields are read. The field names are the C API names in camelCase, so the copy stays obvious.
struct SequencePointFields
{
    uint32_t rollingIlOffset;
    uint32_t deltaLines;
    int64_t deltaColumns;
    int64_t rollingStartLine;
    int64_t rollingStartColumn;
};

SequencePointFields ReadSequencePointFields(const md_sequence_points_t::record_t &record)
{
    static_assert(std::is_trivially_copyable_v<SequencePointFields>, "The payload mirror must be trivially copyable");

    SequencePointFields fields{};
    const auto *pRecordBytes = reinterpret_cast<const uint8_t *>(&record);
    std::memcpy(&fields, pRecordBytes + offsetof(md_sequence_points_t::record_t, sequence_point), sizeof(fields));
    return fields;
}

uint32_t ReadHiddenSequencePointOffset(const md_sequence_points_t::record_t &record)
{
    uint32_t offset = 0;
    const auto *pRecordBytes = reinterpret_cast<const uint8_t *>(&record);
    std::memcpy(&offset, pRecordBytes + offsetof(md_sequence_points_t::record_t, hidden_sequence_point),
                sizeof(offset));
    return offset;
}

mdcursor_t ReadDocumentRecordCursor(const md_sequence_points_t::record_t &record)
{
    mdcursor_t document{};
    const auto *pRecordBytes = reinterpret_cast<const uint8_t *>(&record);
    std::memcpy(&document, pRecordBytes + offsetof(md_sequence_points_t::record_t, document), sizeof(document));
    return document;
}

// -----------------------------------------------------------------------------
// PDB identity
// -----------------------------------------------------------------------------

TEST(DnmdPdbIdTest, ReturnsPdbIdFromPdbStream)
{
    const std::array<uint8_t, util::pdbIdSize> pdbId = util::MakePdbId();

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakePdbMetadata(pdbId)));

    std::array<uint8_t, util::pdbIdSize> output{};
    size_t outputLen = output.size();
    ASSERT_TRUE(md_get_pdb_id(instance.Handle(), &outputLen, output.data()));
    EXPECT_EQ(outputLen, util::pdbIdSize);
    EXPECT_EQ(output, pdbId);
}

TEST(DnmdPdbIdTest, ReportsRequiredLengthForSmallOrNullBuffer)
{
    constexpr uint8_t firstByte = 0xAB;
    constexpr uint8_t lastByte = 0xCD;
    constexpr uint8_t fillByte = 0xCC;
    constexpr size_t smallBufferSize = util::pdbIdSize - 1;

    std::array<uint8_t, util::pdbIdSize> pdbId{};
    pdbId.at(0) = firstByte;
    pdbId.at(pdbId.size() - 1) = lastByte;

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakePdbMetadata(pdbId)));

    std::array<uint8_t, smallBufferSize> smallBuffer{};
    smallBuffer.fill(fillByte);
    size_t outputLen = smallBuffer.size();
    EXPECT_FALSE(md_get_pdb_id(instance.Handle(), &outputLen, smallBuffer.data()));
    EXPECT_EQ(outputLen, util::pdbIdSize);
    for (const uint8_t value : smallBuffer)
    {
        EXPECT_EQ(value, fillByte);
    }

    outputLen = 0;
    EXPECT_FALSE(md_get_pdb_id(instance.Handle(), &outputLen, nullptr));
    EXPECT_EQ(outputLen, util::pdbIdSize);

    outputLen = util::pdbIdSize;
    EXPECT_FALSE(md_get_pdb_id(instance.Handle(), &outputLen, nullptr));
    EXPECT_EQ(outputLen, util::pdbIdSize);

    EXPECT_FALSE(md_get_pdb_id(instance.Handle(), nullptr, nullptr));
}

TEST(DnmdPdbIdTest, AcceptsLargerOutputBufferAndReportsActualSize)
{
    constexpr uint8_t markerByte = 0x42;
    constexpr size_t markerIndex = 5;
    constexpr size_t largerBufferSize = util::pdbIdSize + 4;

    std::array<uint8_t, util::pdbIdSize> pdbId{};
    pdbId.at(markerIndex) = markerByte;

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakePdbMetadata(pdbId)));

    std::array<uint8_t, largerBufferSize> output{};
    size_t outputLen = output.size();
    ASSERT_TRUE(md_get_pdb_id(instance.Handle(), &outputLen, output.data()));
    EXPECT_EQ(outputLen, util::pdbIdSize);
    EXPECT_EQ(std::memcmp(output.data(), pdbId.data(), pdbId.size()), 0);
}

TEST(DnmdPdbIdTest, FailsWhenNoPdbStreamIsPresent)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(util::BlobHeapBuilder())));

    std::array<uint8_t, util::pdbIdSize> output{};
    size_t outputLen = output.size();
    EXPECT_FALSE(md_get_pdb_id(instance.Handle(), &outputLen, output.data()));
    EXPECT_EQ(outputLen, output.size());
}

TEST(DnmdPdbIdTest, FailsForInvalidHandle)
{
    std::array<uint8_t, util::pdbIdSize> output{};
    size_t outputLen = output.size();
    EXPECT_FALSE(md_get_pdb_id(nullptr, &outputLen, output.data()));
}

// -----------------------------------------------------------------------------
// Document names
// -----------------------------------------------------------------------------

TEST(DnmdDocumentNameTest, ParsesSinglePartWithZeroSeparator)
{
    constexpr size_t fileNameBufferSize = 32;

    util::BlobHeapBuilder blobs;
    const uint32_t fileOffset = blobs.Add("file.cs");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    const std::vector<uint8_t> nameBlob = MakeDocumentNameBlob(0, {fileOffset});
    std::array<char, fileNameBufferSize> buffer{};
    size_t nameLen = buffer.size();
    ASSERT_EQ(md_parse_document_name(instance.Handle(), nameBlob.data(), nameBlob.size(), buffer.data(), &nameLen),
              mdbpr_Success);
    EXPECT_EQ(nameLen, std::string_view("file.cs").size() + 1);
    EXPECT_STREQ(buffer.data(), "file.cs");
}

TEST(DnmdDocumentNameTest, ParsesMultiplePartsWithSeparators)
{
    constexpr size_t pathBufferSize = 64;

    util::BlobHeapBuilder blobs;
    const uint32_t srcOffset = blobs.Add("src");
    const uint32_t dirOffset = blobs.Add("dir");
    const uint32_t fileOffset = blobs.Add("file.cs");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    const std::vector<uint8_t> slashBlob = MakeDocumentNameBlob('/', {srcOffset, dirOffset, fileOffset});
    std::array<char, pathBufferSize> buffer{};
    size_t nameLen = buffer.size();
    ASSERT_EQ(md_parse_document_name(instance.Handle(), slashBlob.data(), slashBlob.size(), buffer.data(), &nameLen),
              mdbpr_Success);
    EXPECT_EQ(nameLen, std::string_view("src/dir/file.cs").size() + 1);
    EXPECT_STREQ(buffer.data(), "src/dir/file.cs");

    const std::vector<uint8_t> backslashBlob = MakeDocumentNameBlob('\\', {srcOffset, fileOffset});
    nameLen = buffer.size();
    ASSERT_EQ(
        md_parse_document_name(instance.Handle(), backslashBlob.data(), backslashBlob.size(), buffer.data(), &nameLen),
        mdbpr_Success);
    EXPECT_STREQ(buffer.data(), "src\\file.cs");

    // A zero separator turns the separators off while the parts are still concatenated.
    const std::vector<uint8_t> noSeparatorBlob = MakeDocumentNameBlob(0, {srcOffset, fileOffset});
    nameLen = buffer.size();
    ASSERT_EQ(md_parse_document_name(instance.Handle(), noSeparatorBlob.data(), noSeparatorBlob.size(), buffer.data(),
                                     &nameLen),
              mdbpr_Success);
    EXPECT_STREQ(buffer.data(), "srcfile.cs");
}

TEST(DnmdDocumentNameTest, ParsesBlobWithoutPartsAsEmptyName)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(util::BlobHeapBuilder())));

    // A blob that only holds the separator byte describes a document without name parts.
    constexpr char untouchedByte = static_cast<char>(0xCC);
    const std::vector<uint8_t> nameBlob{'/'};
    std::array<char, 4> buffer{};
    buffer.fill(untouchedByte);
    size_t nameLen = buffer.size();
    ASSERT_EQ(md_parse_document_name(instance.Handle(), nameBlob.data(), nameBlob.size(), buffer.data(), &nameLen),
              mdbpr_Success);
    EXPECT_EQ(nameLen, 1U);
    EXPECT_EQ(buffer.at(0), '\0');
}

TEST(DnmdDocumentNameTest, QueriesRequiredBufferLength)
{
    util::BlobHeapBuilder blobs;
    const uint32_t firstOffset = blobs.Add("abc");
    const uint32_t secondOffset = blobs.Add("def");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    const std::vector<uint8_t> nameBlob = MakeDocumentNameBlob('/', {firstOffset, secondOffset});
    const size_t expectedLength = std::string_view("abc/def").size() + 1;

    size_t nameLen = 0;
    EXPECT_EQ(md_parse_document_name(instance.Handle(), nameBlob.data(), nameBlob.size(), nullptr, &nameLen),
              mdbpr_InsufficientBuffer);
    EXPECT_EQ(nameLen, expectedLength);

    // The reported length does not depend on the size the caller passes with a null buffer.
    nameLen = expectedLength * 2;
    EXPECT_EQ(md_parse_document_name(instance.Handle(), nameBlob.data(), nameBlob.size(), nullptr, &nameLen),
              mdbpr_InsufficientBuffer);
    EXPECT_EQ(nameLen, expectedLength);
}

TEST(DnmdDocumentNameTest, RejectsTooSmallBufferAndReportsRequiredLength)
{
    constexpr char untouchedByte = static_cast<char>(0xCC);

    util::BlobHeapBuilder blobs;
    const uint32_t firstOffset = blobs.Add("longpart");
    const uint32_t secondOffset = blobs.Add("b");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    const std::vector<uint8_t> nameBlob = MakeDocumentNameBlob('/', {firstOffset, secondOffset});
    const size_t expectedLength = std::string_view("longpart/b").size() + 1;

    std::array<char, 4> smallBuffer{};
    smallBuffer.fill(untouchedByte);
    size_t nameLen = smallBuffer.size();
    EXPECT_EQ(md_parse_document_name(instance.Handle(), nameBlob.data(), nameBlob.size(), smallBuffer.data(), &nameLen),
              mdbpr_InsufficientBuffer);
    EXPECT_EQ(nameLen, expectedLength);
    // The first part did not fit, so no later part is written into the gap.
    for (const char value : smallBuffer)
    {
        EXPECT_EQ(value, untouchedByte);
    }

    std::array<char, expectedLength> exactBuffer{};
    nameLen = exactBuffer.size();
    ASSERT_EQ(md_parse_document_name(instance.Handle(), nameBlob.data(), nameBlob.size(), exactBuffer.data(), &nameLen),
              mdbpr_Success);
    EXPECT_EQ(nameLen, expectedLength);
    EXPECT_STREQ(exactBuffer.data(), "longpart/b");
    EXPECT_EQ(exactBuffer.back(), '\0');
}

TEST(DnmdDocumentNameTest, PreservesNonAsciiPartBytes)
{
    constexpr size_t nameBufferSize = 16;

    util::BlobHeapBuilder blobs;
    const std::vector<uint8_t> utf8Part{'c', 'a', 'f', static_cast<uint8_t>(0xC3), static_cast<uint8_t>(0xA9)};
    const uint32_t partOffset = blobs.Add(utf8Part);

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    const std::vector<uint8_t> nameBlob = MakeDocumentNameBlob(0, {partOffset});
    std::array<char, nameBufferSize> buffer{};
    size_t nameLen = buffer.size();
    ASSERT_EQ(md_parse_document_name(instance.Handle(), nameBlob.data(), nameBlob.size(), buffer.data(), &nameLen),
              mdbpr_Success);
    EXPECT_EQ(nameLen, utf8Part.size() + 1);
    EXPECT_EQ(std::memcmp(buffer.data(), utf8Part.data(), utf8Part.size()), 0);
    EXPECT_EQ(buffer.at(utf8Part.size()), '\0');
}

TEST(DnmdDocumentNameTest, RejectsMalformedBlobs)
{
    constexpr size_t nameBufferSize = 32;

    util::BlobHeapBuilder blobs;
    const uint32_t validOffset = blobs.Add("ok");
    const std::vector<uint8_t> malformedEntry{0x7F, 0x41}; // Declares 127 bytes, only 1 remains.
    const uint32_t malformedOffset = blobs.AddRaw(malformedEntry);

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    std::array<char, nameBufferSize> buffer{};
    size_t nameLen = buffer.size();

    // An empty blob has no separator.
    const uint8_t dummy = 0;
    EXPECT_EQ(md_parse_document_name(instance.Handle(), &dummy, 0, buffer.data(), &nameLen), mdbpr_InvalidBlob);

    // Non-ASCII separator.
    const std::vector<uint8_t> badSeparator = MakeDocumentNameBlob(0x80, {validOffset});
    EXPECT_EQ(
        md_parse_document_name(instance.Handle(), badSeparator.data(), badSeparator.size(), buffer.data(), &nameLen),
        mdbpr_InvalidBlob);

    // Truncated compressed part offset.
    const std::vector<uint8_t> truncatedOffset{'/', 0x80};
    EXPECT_EQ(md_parse_document_name(instance.Handle(), truncatedOffset.data(), truncatedOffset.size(), buffer.data(),
                                     &nameLen),
              mdbpr_InvalidBlob);
    const std::vector<uint8_t> invalidPrefix{'/', 0xFF};
    EXPECT_EQ(
        md_parse_document_name(instance.Handle(), invalidPrefix.data(), invalidPrefix.size(), buffer.data(), &nameLen),
        mdbpr_InvalidBlob);

    // Part offset outside of the heap.
    const std::vector<uint8_t> outsideOffset{'/', 0x7F};
    EXPECT_EQ(
        md_parse_document_name(instance.Handle(), outsideOffset.data(), outsideOffset.size(), buffer.data(), &nameLen),
        mdbpr_InvalidBlob);

    // Part blob length exceeds the blob heap.
    const std::vector<uint8_t> malformedPart = MakeDocumentNameBlob('/', {malformedOffset});
    EXPECT_EQ(
        md_parse_document_name(instance.Handle(), malformedPart.data(), malformedPart.size(), buffer.data(), &nameLen),
        mdbpr_InvalidBlob);
}

TEST(DnmdDocumentNameTest, RejectsInvalidArguments)
{
    constexpr size_t nameBufferSize = 8;

    util::BlobHeapBuilder blobs;
    const uint32_t partOffset = blobs.Add("a");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    const std::vector<uint8_t> nameBlob = MakeDocumentNameBlob('/', {partOffset});
    std::array<char, nameBufferSize> buffer{};
    size_t nameLen = buffer.size();

    EXPECT_EQ(md_parse_document_name(nullptr, nameBlob.data(), nameBlob.size(), buffer.data(), &nameLen),
              mdbpr_InvalidArgument);
    EXPECT_EQ(md_parse_document_name(instance.Handle(), nullptr, nameBlob.size(), buffer.data(), &nameLen),
              mdbpr_InvalidArgument);
    EXPECT_EQ(md_parse_document_name(instance.Handle(), nameBlob.data(), nameBlob.size(), buffer.data(), nullptr),
              mdbpr_InvalidArgument);
}

// -----------------------------------------------------------------------------
// Imports
// -----------------------------------------------------------------------------

TEST(DnmdImportsTest, ParsesAllImportKinds)
{
    // Rows referenced by the import entries. The values differ between the entries, so a wrong
    // token table or row is visible in the checks below.
    constexpr uint32_t importAssemblyRow = 3;
    constexpr uint32_t importTypeRefRow = 5;
    constexpr uint32_t aliasAssemblyReferenceRow = 2;
    constexpr uint32_t aliasAssemblyNamespaceRow = 4;
    constexpr uint32_t aliasTypeSpecRow = 7;

    util::BlobHeapBuilder blobs;
    const uint32_t systemOffset = blobs.Add("System");
    const uint32_t collectionsOffset = blobs.Add("Collections");
    const uint32_t aliasOffset = blobs.Add("Alias");

    std::vector<uint8_t> importBlob;
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportNamespace), {systemOffset});
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportAssemblyNamespace),
                 {importAssemblyRow, collectionsOffset});
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportType),
                 {util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 1, importTypeRefRow)});
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportXmlNamespace), {aliasOffset, systemOffset});
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportAssemblyReferenceAlias), {aliasOffset});
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_AliasNamespace), {aliasOffset, collectionsOffset});
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_AliasAssemblyReference),
                 {aliasOffset, aliasAssemblyReferenceRow});
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_AliasAssemblyNamespace),
                 {aliasOffset, aliasAssemblyNamespaceRow, systemOffset});
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_AliasType),
                 {aliasOffset, util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 2, aliasTypeSpecRow)});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_imports(instance.Handle(), importBlob.data(), importBlob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    ASSERT_GE(bufferLen, sizeof(md_imports_t));

    // A buffer smaller than the reported size is rejected and the required size is returned again.
    AlignedStorage smallStorage(bufferLen);
    size_t smallLen = bufferLen - 1;
    EXPECT_EQ(md_parse_imports(instance.Handle(), importBlob.data(), importBlob.size(), smallStorage.As<md_imports_t>(),
                               &smallLen),
              mdbpr_InsufficientBuffer);
    EXPECT_EQ(smallLen, bufferLen);

    AlignedStorage storage(bufferLen);
    auto *pImports = storage.As<md_imports_t>();
    size_t parseLen = bufferLen;
    ASSERT_EQ(md_parse_imports(instance.Handle(), importBlob.data(), importBlob.size(), pImports, &parseLen),
              mdbpr_Success);

    const auto expectText = [](char const *pText, uint32_t length, std::string_view expected)
    {
        ASSERT_NE(pText, nullptr);
        EXPECT_EQ(length, expected.size());
        EXPECT_EQ(std::memcmp(pText, expected.data(), expected.size()), 0);
    };

    // Expected values of each entry: the kind, the alias, the assembly token, the target namespace
    // and the target type token. A null string or a zero token means the entry does not carry it.
    struct ExpectedImport
    {
        ImportKind kind;
        char const *pAlias;
        mdToken assembly;
        char const *pTargetNamespace;
        mdToken targetType;
    };

    const std::vector<ExpectedImport> expected{
        {ImportKind::mdidk_ImportNamespace, nullptr, 0, "System", 0},
        {ImportKind::mdidk_ImportAssemblyNamespace, nullptr, util::MakeToken(mdtid_AssemblyRef, importAssemblyRow),
         "Collections", 0},
        {ImportKind::mdidk_ImportType, nullptr, 0, nullptr, util::MakeToken(mdtid_TypeRef, importTypeRefRow)},
        {ImportKind::mdidk_ImportXmlNamespace, "Alias", 0, "System", 0},
        {ImportKind::mdidk_ImportAssemblyReferenceAlias, "Alias", 0, nullptr, 0},
        {ImportKind::mdidk_AliasNamespace, "Alias", 0, "Collections", 0},
        {ImportKind::mdidk_AliasAssemblyReference, "Alias",
         util::MakeToken(mdtid_AssemblyRef, aliasAssemblyReferenceRow), nullptr, 0},
        {ImportKind::mdidk_AliasAssemblyNamespace, "Alias",
         util::MakeToken(mdtid_AssemblyRef, aliasAssemblyNamespaceRow), "System", 0},
        {ImportKind::mdidk_AliasType, "Alias", 0, nullptr, util::MakeToken(mdtid_TypeSpec, aliasTypeSpecRow)},
    };
    ASSERT_EQ(pImports->count, expected.size());

    for (size_t i = 0; i < expected.size(); ++i)
    {
        const md_imports_t::imports_t &entry = pImports->imports[i];
        const ExpectedImport &expect = expected.at(i);
        EXPECT_EQ(entry.kind, expect.kind) << "entry " << i;
        if (expect.pAlias == nullptr)
        {
            EXPECT_EQ(entry.alias, nullptr) << "entry " << i;
            EXPECT_EQ(entry.alias_len, 0U) << "entry " << i;
        }
        else
        {
            expectText(entry.alias, entry.alias_len, expect.pAlias);
        }
        EXPECT_EQ(entry.assembly, expect.assembly) << "entry " << i;
        if (expect.pTargetNamespace == nullptr)
        {
            EXPECT_EQ(entry.target_namespace, nullptr) << "entry " << i;
            EXPECT_EQ(entry.target_namespace_len, 0U) << "entry " << i;
        }
        else
        {
            expectText(entry.target_namespace, entry.target_namespace_len, expect.pTargetNamespace);
        }
        EXPECT_EQ(entry.target_type, expect.targetType) << "entry " << i;
    }
}

TEST(DnmdImportsTest, EmptyBlobProducesZeroImports)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(util::BlobHeapBuilder())));

    const uint8_t dummy = 0;
    size_t bufferLen = 0;
    EXPECT_EQ(md_parse_imports(instance.Handle(), &dummy, 0, nullptr, &bufferLen), mdbpr_InsufficientBuffer);
    EXPECT_EQ(bufferLen, sizeof(md_imports_t));

    AlignedStorage storage(bufferLen);
    auto *pImports = storage.As<md_imports_t>();
    size_t parseLen = bufferLen;
    ASSERT_EQ(md_parse_imports(instance.Handle(), &dummy, 0, pImports, &parseLen), mdbpr_Success);
    EXPECT_EQ(pImports->count, 0U);
}

TEST(DnmdImportsTest, AcceptsEmptyAliasAndNamespaceBlobs)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(util::BlobHeapBuilder())));

    // Offset 0 is the empty blob, so both the alias and the namespace resolve to zero characters.
    std::vector<uint8_t> importBlob;
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportXmlNamespace), {0, 0});

    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_imports(instance.Handle(), importBlob.data(), importBlob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    AlignedStorage storage(bufferLen);
    auto *pImports = storage.As<md_imports_t>();
    size_t parseLen = bufferLen;
    ASSERT_EQ(md_parse_imports(instance.Handle(), importBlob.data(), importBlob.size(), pImports, &parseLen),
              mdbpr_Success);
    ASSERT_EQ(pImports->count, 1U);

    const auto &entry = pImports->imports[0];
    EXPECT_EQ(entry.kind, ImportKind::mdidk_ImportXmlNamespace);
    EXPECT_NE(entry.alias, nullptr);
    EXPECT_EQ(entry.alias_len, 0U);
    EXPECT_NE(entry.target_namespace, nullptr);
    EXPECT_EQ(entry.target_namespace_len, 0U);
}

TEST(DnmdImportsTest, RejectsUnknownImportKind)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(util::BlobHeapBuilder())));

    // The kind byte is 1-based, so 0 is not a kind, 10 is the first value past the last kind and
    // 255 has the high bit set.
    constexpr uint8_t kindBelowFirst = 0;
    constexpr uint8_t kindPastLast = 10;
    constexpr uint8_t kindWithHighBit = 255;
    const std::array<uint8_t, 3> unknownKinds{kindBelowFirst, kindPastLast, kindWithHighBit};

    for (const uint8_t kind : unknownKinds)
    {
        size_t bufferLen = 0;
        EXPECT_EQ(md_parse_imports(instance.Handle(), &kind, 1, nullptr, &bufferLen), mdbpr_InvalidBlob)
            << "kind " << static_cast<int>(kind);
    }
}

TEST(DnmdImportsTest, RejectsEveryTruncatedImportOfEachKind)
{
    constexpr uint32_t importAssemblyRow = 3;
    constexpr uint32_t importTypeRow = 5;
    constexpr uint32_t aliasAssemblyReferenceRow = 2;
    constexpr uint32_t aliasAssemblyNamespaceRow = 4;
    constexpr uint32_t aliasTypeRow = 7;

    util::BlobHeapBuilder blobs;
    const uint32_t systemOffset = blobs.Add("System");
    const uint32_t collectionsOffset = blobs.Add("Collections");
    const uint32_t aliasOffset = blobs.Add("Alias");

    const std::vector<std::pair<uint8_t, std::vector<uint32_t>>> singleImports{
        {static_cast<uint8_t>(ImportKind::mdidk_ImportNamespace), {systemOffset}},
        {static_cast<uint8_t>(ImportKind::mdidk_ImportAssemblyNamespace), {importAssemblyRow, collectionsOffset}},
        {static_cast<uint8_t>(ImportKind::mdidk_ImportType),
         {util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 1, importTypeRow)}},
        {static_cast<uint8_t>(ImportKind::mdidk_ImportXmlNamespace), {aliasOffset, systemOffset}},
        {static_cast<uint8_t>(ImportKind::mdidk_ImportAssemblyReferenceAlias), {aliasOffset}},
        {static_cast<uint8_t>(ImportKind::mdidk_AliasAssemblyReference), {aliasOffset, aliasAssemblyReferenceRow}},
        {static_cast<uint8_t>(ImportKind::mdidk_AliasNamespace), {aliasOffset, collectionsOffset}},
        {static_cast<uint8_t>(ImportKind::mdidk_AliasAssemblyNamespace),
         {aliasOffset, aliasAssemblyNamespaceRow, systemOffset}},
        {static_cast<uint8_t>(ImportKind::mdidk_AliasType),
         {aliasOffset, util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 2, aliasTypeRow)}},
    };

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    for (const auto &single : singleImports)
    {
        std::vector<uint8_t> fullBlob;
        AppendImport(fullBlob, single.first, single.second);
        ASSERT_GE(fullBlob.size(), 2U);

        for (size_t length = 1; length < fullBlob.size(); ++length)
        {
            size_t bufferLen = 0;
            EXPECT_EQ(md_parse_imports(instance.Handle(), fullBlob.data(), length, nullptr, &bufferLen),
                      mdbpr_InvalidBlob)
                << "kind " << static_cast<int>(single.first) << " length " << length;
        }
    }

    // A valid import followed by a truncated one is rejected as well.
    std::vector<uint8_t> partialBlob;
    AppendImport(partialBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportNamespace), {systemOffset});
    AppendImport(partialBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportXmlNamespace), {aliasOffset, systemOffset});
    size_t bufferLen = 0;
    EXPECT_EQ(md_parse_imports(instance.Handle(), partialBlob.data(), partialBlob.size() - 1, nullptr, &bufferLen),
              mdbpr_InvalidBlob);
}

TEST(DnmdImportsTest, RejectsInvalidBlobOffsetsAndMalformedBlobs)
{
    constexpr uint32_t offsetPastHeap = 0x7F;

    util::BlobHeapBuilder blobs;
    const uint32_t validOffset = blobs.Add("System");
    const std::vector<uint8_t> malformedEntry{0x7F, 0x41}; // Declares 127 bytes, only 1 remains.
    const uint32_t malformedOffset = blobs.AddRaw(malformedEntry);

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    std::vector<uint8_t> outsideBlob;
    AppendImport(outsideBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportNamespace), {offsetPastHeap});
    size_t bufferLen = 0;
    EXPECT_EQ(md_parse_imports(instance.Handle(), outsideBlob.data(), outsideBlob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    {
        AlignedStorage storage(bufferLen);
        size_t parseLen = bufferLen;
        EXPECT_EQ(md_parse_imports(instance.Handle(), outsideBlob.data(), outsideBlob.size(),
                                   storage.As<md_imports_t>(), &parseLen),
                  mdbpr_InvalidBlob);
    }

    std::vector<uint8_t> malformedBlob;
    AppendImport(malformedBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportNamespace), {malformedOffset});
    bufferLen = 0;
    EXPECT_EQ(md_parse_imports(instance.Handle(), malformedBlob.data(), malformedBlob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    {
        AlignedStorage storage(bufferLen);
        size_t parseLen = bufferLen;
        EXPECT_EQ(md_parse_imports(instance.Handle(), malformedBlob.data(), malformedBlob.size(),
                                   storage.As<md_imports_t>(), &parseLen),
                  mdbpr_InvalidBlob);
    }

    std::vector<uint8_t> validBlob;
    AppendImport(validBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportNamespace), {validOffset});
    bufferLen = 0;
    EXPECT_EQ(md_parse_imports(instance.Handle(), validBlob.data(), validBlob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
}

TEST(DnmdImportsTest, RejectsInvalidTypeCodedIndexTag)
{
    constexpr uint32_t tagOutsideTypeDefOrRef = 7; // TypeDefOrRef has three valid tags (0, 1 and 2).

    util::BlobHeapBuilder blobs;
    const uint32_t aliasOffset = blobs.Add("Alias");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    std::vector<uint8_t> importTypeBlob;
    AppendImport(importTypeBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportType), {tagOutsideTypeDefOrRef});
    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_imports(instance.Handle(), importTypeBlob.data(), importTypeBlob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    {
        AlignedStorage storage(bufferLen);
        size_t parseLen = bufferLen;
        EXPECT_EQ(md_parse_imports(instance.Handle(), importTypeBlob.data(), importTypeBlob.size(),
                                   storage.As<md_imports_t>(), &parseLen),
                  mdbpr_InvalidBlob);
    }

    std::vector<uint8_t> aliasTypeBlob;
    AppendImport(aliasTypeBlob, static_cast<uint8_t>(ImportKind::mdidk_AliasType),
                 {aliasOffset, tagOutsideTypeDefOrRef});
    bufferLen = 0;
    ASSERT_EQ(md_parse_imports(instance.Handle(), aliasTypeBlob.data(), aliasTypeBlob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    {
        AlignedStorage storage(bufferLen);
        size_t parseLen = bufferLen;
        EXPECT_EQ(md_parse_imports(instance.Handle(), aliasTypeBlob.data(), aliasTypeBlob.size(),
                                   storage.As<md_imports_t>(), &parseLen),
                  mdbpr_InvalidBlob);
    }
}

TEST(DnmdImportsTest, RejectsInvalidArguments)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(util::BlobHeapBuilder())));

    const uint8_t dummy = 0;
    size_t bufferLen = 0;
    EXPECT_EQ(md_parse_imports(nullptr, &dummy, 1, nullptr, &bufferLen), mdbpr_InvalidArgument);
    EXPECT_EQ(md_parse_imports(instance.Handle(), nullptr, 0, nullptr, &bufferLen), mdbpr_InvalidArgument);
    EXPECT_EQ(md_parse_imports(instance.Handle(), &dummy, 0, nullptr, nullptr), mdbpr_InvalidArgument);
}

TEST(DnmdImportsTest, RejectsOutOfRangeRidsInImportTokens)
{
    constexpr uint32_t ridPastTokenRange = 0x01000000;
    // A TypeDefOrRef coded index with the TypeRef tag 1 and the row 0x01000000.
    constexpr uint32_t typeCodedIndexPastTokenRange = 0x04000001;

    util::BlobHeapBuilder blobs;
    const uint32_t systemOffset = blobs.Add("System");
    const uint32_t aliasOffset = blobs.Add("Alias");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    const std::vector<std::pair<uint8_t, std::vector<uint32_t>>> badImports{
        {static_cast<uint8_t>(ImportKind::mdidk_ImportAssemblyNamespace), {ridPastTokenRange, systemOffset}},
        {static_cast<uint8_t>(ImportKind::mdidk_ImportType), {typeCodedIndexPastTokenRange}},
        {static_cast<uint8_t>(ImportKind::mdidk_AliasAssemblyReference), {aliasOffset, ridPastTokenRange}},
        {static_cast<uint8_t>(ImportKind::mdidk_AliasType), {aliasOffset, typeCodedIndexPastTokenRange}},
    };

    for (const auto &badImport : badImports)
    {
        std::vector<uint8_t> blob;
        AppendImport(blob, badImport.first, badImport.second);

        size_t bufferLen = 0;
        ASSERT_EQ(md_parse_imports(instance.Handle(), blob.data(), blob.size(), nullptr, &bufferLen),
                  mdbpr_InsufficientBuffer)
            << "kind " << static_cast<int>(badImport.first);
        AlignedStorage storage(bufferLen);
        size_t parseLen = bufferLen;
        EXPECT_EQ(md_parse_imports(instance.Handle(), blob.data(), blob.size(), storage.As<md_imports_t>(), &parseLen),
                  mdbpr_InvalidBlob)
            << "kind " << static_cast<int>(badImport.first);
    }
}

// -----------------------------------------------------------------------------
// Sequence points
// -----------------------------------------------------------------------------

TEST(DnmdSequencePointsTest, ParsesSingleSequencePointAndReportsRequiredSize)
{
    constexpr uint32_t deltaLines = 1;
    constexpr int32_t deltaColumns = 5;
    constexpr uint32_t startLine = 10;
    constexpr uint32_t startColumn = 3;

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(2, {1})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    std::vector<uint8_t> blob;
    util::AppendCompressedU32(blob, 0); // LocalSignature
    util::AppendCompressedU32(blob, 0); // ILOffset
    util::AppendCompressedU32(blob, deltaLines);
    util::AppendCompressedI32(blob, deltaColumns);
    util::AppendCompressedU32(blob, startLine);
    util::AppendCompressedU32(blob, startColumn);

    const size_t expectedSize = sizeof(md_sequence_points_t) + sizeof(md_sequence_points_t::record_t);
    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    EXPECT_EQ(bufferLen, expectedSize);

    AlignedStorage smallStorage(bufferLen);
    size_t smallLen = bufferLen - 1;
    EXPECT_EQ(
        md_parse_sequence_points(cursor, blob.data(), blob.size(), smallStorage.As<md_sequence_points_t>(), &smallLen),
        mdbpr_InsufficientBuffer);
    EXPECT_EQ(smallLen, expectedSize);

    AlignedStorage storage(bufferLen);
    auto *pSequencePoints = storage.As<md_sequence_points_t>();
    size_t parseLen = bufferLen;
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), pSequencePoints, &parseLen), mdbpr_Success);

    EXPECT_EQ(pSequencePoints->signature, 0U);
    EXPECT_EQ(pSequencePoints->record_count, 1U);
    mdToken documentToken = 0;
    ASSERT_TRUE(md_cursor_to_token(pSequencePoints->document, &documentToken));
    EXPECT_EQ(documentToken, util::MakeToken(mdtid_Document, 1));

    ASSERT_EQ(pSequencePoints->records[0].kind, md_sequence_points_t::record_t::mdsp_SequencePointRecord);
    const SequencePointFields record = ReadSequencePointFields(pSequencePoints->records[0]);
    EXPECT_EQ(record.rollingIlOffset, 0U);
    EXPECT_EQ(record.deltaLines, deltaLines);
    EXPECT_EQ(record.deltaColumns, deltaColumns);
    EXPECT_EQ(record.rollingStartLine, static_cast<int64_t>(startLine));
    EXPECT_EQ(record.rollingStartColumn, static_cast<int64_t>(startColumn));
}

TEST(DnmdSequencePointsTest, ParsesMultipleSequencePointsWithSignedDeltas)
{
    constexpr uint32_t deltaLinesFirst = 1;
    constexpr int32_t deltaColumnsFirst = 2;
    constexpr uint32_t startLineFirst = 10;
    constexpr uint32_t startColumnFirst = 5;
    constexpr uint32_t ilOffsetDelta = 10;
    constexpr uint32_t deltaLinesSecond = 2;
    constexpr int32_t deltaColumnsSecond = 3;
    constexpr int32_t deltaStartLine = -2;
    constexpr int32_t deltaStartColumn = 4;

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(2, {1})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    std::vector<uint8_t> blob;
    util::AppendCompressedU32(blob, 0); // LocalSignature
    util::AppendCompressedU32(blob, 0); // ILOffset
    util::AppendCompressedU32(blob, deltaLinesFirst);
    util::AppendCompressedI32(blob, deltaColumnsFirst);
    util::AppendCompressedU32(blob, startLineFirst);
    util::AppendCompressedU32(blob, startColumnFirst);
    util::AppendCompressedU32(blob, ilOffsetDelta);
    util::AppendCompressedU32(blob, deltaLinesSecond);
    util::AppendCompressedI32(blob, deltaColumnsSecond);
    util::AppendCompressedI32(blob, deltaStartLine);
    util::AppendCompressedI32(blob, deltaStartColumn);

    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    AlignedStorage storage(bufferLen);
    auto *pSequencePoints = storage.As<md_sequence_points_t>();
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), pSequencePoints, &bufferLen), mdbpr_Success);

    ASSERT_EQ(pSequencePoints->record_count, 2U);
    ASSERT_EQ(pSequencePoints->records[0].kind, md_sequence_points_t::record_t::mdsp_SequencePointRecord);
    const SequencePointFields first = ReadSequencePointFields(pSequencePoints->records[0]);
    EXPECT_EQ(first.rollingIlOffset, 0U);
    EXPECT_EQ(first.deltaLines, deltaLinesFirst);
    EXPECT_EQ(first.deltaColumns, deltaColumnsFirst);
    EXPECT_EQ(first.rollingStartLine, static_cast<int64_t>(startLineFirst));
    EXPECT_EQ(first.rollingStartColumn, static_cast<int64_t>(startColumnFirst));

    ASSERT_EQ(pSequencePoints->records[1].kind, md_sequence_points_t::record_t::mdsp_SequencePointRecord);
    const SequencePointFields second = ReadSequencePointFields(pSequencePoints->records[1]);
    EXPECT_EQ(second.rollingIlOffset, ilOffsetDelta);
    EXPECT_EQ(second.deltaLines, deltaLinesSecond);
    EXPECT_EQ(second.deltaColumns, deltaColumnsSecond);
    EXPECT_EQ(second.rollingStartLine, static_cast<int64_t>(startLineFirst) + deltaStartLine);
    EXPECT_EQ(second.rollingStartColumn, static_cast<int64_t>(startColumnFirst) + deltaStartColumn);
}

TEST(DnmdSequencePointsTest, ParsesHiddenSequencePointsAndFirstNonHiddenStart)
{
    constexpr uint32_t firstHiddenIlOffset = 5;
    constexpr uint32_t ilOffsetToVisiblePoint = 3;
    constexpr uint32_t deltaLines = 1;
    constexpr int32_t deltaColumns = 4;
    constexpr uint32_t startLine = 20;
    constexpr uint32_t startColumn = 7;
    constexpr uint32_t lastHiddenIlOffset = 2;

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(2, {1})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    std::vector<uint8_t> blob;
    util::AppendCompressedU32(blob, 0); // LocalSignature
    // Hidden sequence point: DeltaLines and DeltaColumns are both 0.
    util::AppendCompressedU32(blob, firstHiddenIlOffset);
    util::AppendCompressedU32(blob, 0);
    util::AppendCompressedU32(blob, 0);
    // The first non-hidden sequence point stores StartLine and StartColumn as absolute values.
    util::AppendCompressedU32(blob, ilOffsetToVisiblePoint);
    util::AppendCompressedU32(blob, deltaLines);
    util::AppendCompressedI32(blob, deltaColumns);
    util::AppendCompressedU32(blob, startLine);
    util::AppendCompressedU32(blob, startColumn);
    // Second hidden sequence point.
    util::AppendCompressedU32(blob, lastHiddenIlOffset);
    util::AppendCompressedU32(blob, 0);
    util::AppendCompressedU32(blob, 0);

    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    AlignedStorage storage(bufferLen);
    auto *pSequencePoints = storage.As<md_sequence_points_t>();
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), pSequencePoints, &bufferLen), mdbpr_Success);

    ASSERT_EQ(pSequencePoints->record_count, 3U);
    ASSERT_EQ(pSequencePoints->records[0].kind, md_sequence_points_t::record_t::mdsp_HiddenSequencePointRecord);
    EXPECT_EQ(ReadHiddenSequencePointOffset(pSequencePoints->records[0]), firstHiddenIlOffset);

    ASSERT_EQ(pSequencePoints->records[1].kind, md_sequence_points_t::record_t::mdsp_SequencePointRecord);
    const SequencePointFields visible = ReadSequencePointFields(pSequencePoints->records[1]);
    EXPECT_EQ(visible.rollingIlOffset, firstHiddenIlOffset + ilOffsetToVisiblePoint);
    EXPECT_EQ(visible.deltaLines, deltaLines);
    EXPECT_EQ(visible.deltaColumns, deltaColumns);
    EXPECT_EQ(visible.rollingStartLine, static_cast<int64_t>(startLine));
    EXPECT_EQ(visible.rollingStartColumn, static_cast<int64_t>(startColumn));

    ASSERT_EQ(pSequencePoints->records[2].kind, md_sequence_points_t::record_t::mdsp_HiddenSequencePointRecord);
    EXPECT_EQ(ReadHiddenSequencePointOffset(pSequencePoints->records[2]), visible.rollingIlOffset + lastHiddenIlOffset);
}

TEST(DnmdSequencePointsTest, ParsesDocumentRecordBetweenSequencePoints)
{
    constexpr uint32_t documentRid = 2;
    constexpr int32_t deltaColumnsFirst = 2;
    constexpr uint32_t ilOffsetAfterDocument = 4;
    constexpr uint32_t deltaLines = 1;
    constexpr int32_t deltaStartLine = 3;
    constexpr int32_t deltaStartColumn = 2;

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(2, {1})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    std::vector<uint8_t> blob;
    util::AppendCompressedU32(blob, 0); // LocalSignature
    util::AppendCompressedU32(blob, 0); // ILOffset
    util::AppendCompressedU32(blob, deltaLines);
    util::AppendCompressedI32(blob, deltaColumnsFirst);
    util::AppendCompressedU32(blob, 1); // StartLine
    util::AppendCompressedU32(blob, 1); // StartColumn
    util::AppendCompressedU32(blob, 0); // Document record: ILOffset 0 marks the record
    util::AppendCompressedU32(blob, documentRid);
    util::AppendCompressedU32(blob, ilOffsetAfterDocument);
    util::AppendCompressedU32(blob, deltaLines);
    util::AppendCompressedI32(blob, 0); // DeltaColumns
    util::AppendCompressedI32(blob, deltaStartLine);
    util::AppendCompressedI32(blob, deltaStartColumn);

    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    AlignedStorage storage(bufferLen);
    auto *pSequencePoints = storage.As<md_sequence_points_t>();
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), pSequencePoints, &bufferLen), mdbpr_Success);

    ASSERT_EQ(pSequencePoints->record_count, 3U);

    ASSERT_EQ(pSequencePoints->records[1].kind, md_sequence_points_t::record_t::mdsp_DocumentRecord);
    mdToken documentToken = 0;
    ASSERT_TRUE(md_cursor_to_token(ReadDocumentRecordCursor(pSequencePoints->records[1]), &documentToken));
    EXPECT_EQ(documentToken, util::MakeToken(mdtid_Document, documentRid));

    ASSERT_EQ(pSequencePoints->records[2].kind, md_sequence_points_t::record_t::mdsp_SequencePointRecord);
    const SequencePointFields last = ReadSequencePointFields(pSequencePoints->records[2]);
    EXPECT_EQ(last.rollingIlOffset, ilOffsetAfterDocument);
    EXPECT_EQ(last.deltaLines, deltaLines);
    EXPECT_EQ(last.deltaColumns, 0);
    EXPECT_EQ(last.rollingStartLine, int64_t{1} + deltaStartLine);
    EXPECT_EQ(last.rollingStartColumn, int64_t{1} + deltaStartColumn);
}
TEST(DnmdSequencePointsTest, ParsesInitialDocumentFromBlobWhenDocumentColumnIsNull)
{
    constexpr uint32_t initialDocumentRid = 2;
    constexpr uint32_t deltaLines = 1;
    constexpr int32_t deltaColumns = 2;
    constexpr uint32_t startLine = 5;
    constexpr uint32_t startColumn = 6;

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(3, {0})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    std::vector<uint8_t> blob;
    util::AppendCompressedU32(blob, 0); // LocalSignature
    util::AppendCompressedU32(blob, initialDocumentRid);
    util::AppendCompressedU32(blob, 0); // ILOffset
    util::AppendCompressedU32(blob, deltaLines);
    util::AppendCompressedI32(blob, deltaColumns);
    util::AppendCompressedU32(blob, startLine);
    util::AppendCompressedU32(blob, startColumn);

    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    AlignedStorage storage(bufferLen);
    auto *pSequencePoints = storage.As<md_sequence_points_t>();
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), pSequencePoints, &bufferLen), mdbpr_Success);

    mdToken documentToken = 0;
    ASSERT_TRUE(md_cursor_to_token(pSequencePoints->document, &documentToken));
    EXPECT_EQ(documentToken, util::MakeToken(mdtid_Document, initialDocumentRid));
    ASSERT_EQ(pSequencePoints->record_count, 1U);
    ASSERT_EQ(pSequencePoints->records[0].kind, md_sequence_points_t::record_t::mdsp_SequencePointRecord);
    const SequencePointFields record = ReadSequencePointFields(pSequencePoints->records[0]);
    EXPECT_EQ(record.rollingStartLine, static_cast<int64_t>(startLine));
    EXPECT_EQ(record.rollingStartColumn, static_cast<int64_t>(startColumn));
}

TEST(DnmdSequencePointsTest, NullInitialDocumentProducesNullDocumentCursor)
{
    constexpr uint32_t deltaLines = 1;
    constexpr int32_t deltaColumns = 2;
    constexpr uint32_t startLine = 5;
    constexpr uint32_t startColumn = 6;

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {0})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    std::vector<uint8_t> blob;
    util::AppendCompressedU32(blob, 0); // LocalSignature
    util::AppendCompressedU32(blob, 0); // InitialDocument RID 0
    util::AppendCompressedU32(blob, 0); // ILOffset
    util::AppendCompressedU32(blob, deltaLines);
    util::AppendCompressedI32(blob, deltaColumns);
    util::AppendCompressedU32(blob, startLine);
    util::AppendCompressedU32(blob, startColumn);

    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    AlignedStorage storage(bufferLen);
    auto *pSequencePoints = storage.As<md_sequence_points_t>();
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), pSequencePoints, &bufferLen), mdbpr_Success);

    mdToken documentToken = 1;
    ASSERT_TRUE(md_cursor_to_token(pSequencePoints->document, &documentToken));
    EXPECT_EQ(documentToken, util::MakeToken(mdtid_Document, 0));
}

TEST(DnmdSequencePointsTest, ParsesSequencePointWithZeroLineDelta)
{
    // DeltaLines 0 with a non-zero DeltaColumns is not a hidden sequence point, and DeltaColumns is
    // stored as a compressed unsigned integer rather than a signed one.
    constexpr uint32_t deltaColumns = 5;
    constexpr uint32_t startLine = 10;
    constexpr uint32_t startColumn = 20;

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {1})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    std::vector<uint8_t> blob;
    util::AppendCompressedU32(blob, 0);            // LocalSignature
    util::AppendCompressedU32(blob, 0);            // ILOffset
    util::AppendCompressedU32(blob, 0);            // DeltaLines
    util::AppendCompressedU32(blob, deltaColumns); // DeltaColumns, unsigned because DeltaLines is 0
    util::AppendCompressedU32(blob, startLine);
    util::AppendCompressedU32(blob, startColumn);

    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    AlignedStorage storage(bufferLen);
    auto *pSequencePoints = storage.As<md_sequence_points_t>();
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), pSequencePoints, &bufferLen), mdbpr_Success);

    ASSERT_EQ(pSequencePoints->record_count, 1U);
    ASSERT_EQ(pSequencePoints->records[0].kind, md_sequence_points_t::record_t::mdsp_SequencePointRecord);
    const SequencePointFields record = ReadSequencePointFields(pSequencePoints->records[0]);
    EXPECT_EQ(record.rollingIlOffset, 0U);
    EXPECT_EQ(record.deltaLines, 0U);
    EXPECT_EQ(record.deltaColumns, deltaColumns);
    EXPECT_EQ(record.rollingStartLine, static_cast<int64_t>(startLine));
    EXPECT_EQ(record.rollingStartColumn, static_cast<int64_t>(startColumn));
}

TEST(DnmdSequencePointsTest, RejectsInvalidDocumentCursorValues)
{
    const std::vector<uint8_t> headerBlob{0}; // LocalSignature only.

    // The Document column is one past the end of the Document table.
    {
        constexpr uint32_t documentColumnPastLastRow = 3;
        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(2, {documentColumnPastLastRow})));

        mdcursor_t cursor{};
        uint32_t count = 0;
        ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

        size_t bufferLen = 0;
        ASSERT_EQ(md_parse_sequence_points(cursor, headerBlob.data(), headerBlob.size(), nullptr, &bufferLen),
                  mdbpr_InsufficientBuffer);
        AlignedStorage storage(bufferLen);
        EXPECT_EQ(md_parse_sequence_points(cursor, headerBlob.data(), headerBlob.size(),
                                           storage.As<md_sequence_points_t>(), &bufferLen),
                  mdbpr_InvalidBlob);
    }

    // The Document column is beyond the end cursor allowed by md_get_column_value_as_cursor.
    {
        constexpr uint32_t documentColumnPastEndCursor = 10;
        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(2, {documentColumnPastEndCursor})));

        mdcursor_t cursor{};
        uint32_t count = 0;
        ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

        size_t bufferLen = 0;
        EXPECT_EQ(md_parse_sequence_points(cursor, headerBlob.data(), headerBlob.size(), nullptr, &bufferLen),
                  mdbpr_InvalidBlob);
    }

    // The InitialDocument RID in the blob does not exist in the Document table.
    {
        constexpr uint8_t missingDocumentRid = 5;
        const std::vector<uint8_t> blob{0, missingDocumentRid}; // LocalSignature, InitialDocument

        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {0})));

        mdcursor_t cursor{};
        uint32_t count = 0;
        ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

        size_t bufferLen = 0;
        ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
                  mdbpr_InsufficientBuffer);
        AlignedStorage storage(bufferLen);
        EXPECT_EQ(
            md_parse_sequence_points(cursor, blob.data(), blob.size(), storage.As<md_sequence_points_t>(), &bufferLen),
            mdbpr_InvalidBlob);
    }
}

TEST(DnmdSequencePointsTest, RejectsMalformedAndTruncatedBlobs)
{
    constexpr uint8_t invalidPrefix = 0xFF;
    constexpr uint32_t startLine = 5;
    constexpr uint32_t startColumn = 6;
    constexpr size_t singleSequencePointSize = 6; // One byte per field of the sequence point.

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {1})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    // An empty blob has no LocalSignature.
    const uint8_t dummy = 0;
    size_t bufferLen = 0;
    EXPECT_EQ(md_parse_sequence_points(cursor, &dummy, 0, nullptr, &bufferLen), mdbpr_InvalidBlob);

    // An invalid compressed integer prefix and a truncated four byte compressed integer.
    EXPECT_EQ(md_parse_sequence_points(cursor, &invalidPrefix, 1, nullptr, &bufferLen), mdbpr_InvalidBlob);
    const std::array<uint8_t, 1> truncatedFourByte{0xC0};
    EXPECT_EQ(md_parse_sequence_points(cursor, truncatedFourByte.data(), truncatedFourByte.size(), nullptr, &bufferLen),
              mdbpr_InvalidBlob);

    std::vector<uint8_t> fullBlob;
    util::AppendCompressedU32(fullBlob, 0);           // LocalSignature
    util::AppendCompressedU32(fullBlob, 0);           // ILOffset
    util::AppendCompressedU32(fullBlob, 1);           // DeltaLines
    util::AppendCompressedI32(fullBlob, 2);           // DeltaColumns
    util::AppendCompressedU32(fullBlob, startLine);   // StartLine
    util::AppendCompressedU32(fullBlob, startColumn); // StartColumn
    ASSERT_EQ(fullBlob.size(), singleSequencePointSize);

    // Every truncated prefix of the blob is rejected.
    for (size_t length = 2; length < fullBlob.size(); ++length)
    {
        EXPECT_EQ(md_parse_sequence_points(cursor, fullBlob.data(), length, nullptr, &bufferLen), mdbpr_InvalidBlob)
            << "length " << length;
    }
}

TEST(DnmdSequencePointsTest, RejectsMissingInitialDocumentWithoutReadingPastEnd)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {0})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    // The blob has a LocalSignature, but the null Document column also requires an InitialDocument.
    const uint8_t headerOnly = 0;
    size_t bufferLen = 0;
    EXPECT_EQ(md_parse_sequence_points(cursor, &headerOnly, 1, nullptr, &bufferLen), mdbpr_InvalidBlob);
}

TEST(DnmdSequencePointsTest, RejectsIlOffsetOverflow)
{
    constexpr uint32_t maxCompressedIlOffset = 0x1FFFFFFF;
    constexpr size_t recordsToOverflow = 9; // Eight maximum offsets fit, the ninth overflows.

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {1})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    std::vector<uint8_t> blob;
    util::AppendCompressedU32(blob, 0); // LocalSignature
    for (size_t i = 0; i < recordsToOverflow; ++i)
    {
        util::AppendCompressedU32(blob, maxCompressedIlOffset);
        util::AppendCompressedU32(blob, 0); // DeltaLines
        util::AppendCompressedU32(blob, 0); // DeltaColumns
    }

    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    AlignedStorage storage(bufferLen);
    EXPECT_EQ(
        md_parse_sequence_points(cursor, blob.data(), blob.size(), storage.As<md_sequence_points_t>(), &bufferLen),
        mdbpr_InvalidBlob);
}

TEST(DnmdSequencePointsTest, RejectsNullArgumentsAndInvalidCursor)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {1})));

    const std::vector<uint8_t> blob{0};
    const mdcursor_t nullCursor{};
    size_t bufferLen = 0;
    EXPECT_EQ(md_parse_sequence_points(nullCursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InvalidArgument);

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));
    EXPECT_EQ(md_parse_sequence_points(cursor, nullptr, blob.size(), nullptr, &bufferLen), mdbpr_InvalidArgument);
    EXPECT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, nullptr), mdbpr_InvalidArgument);

    // The cursor returned by md_cursor_move() is the end cursor, which does not address a row.
    mdcursor_t endCursor = cursor;
    ASSERT_TRUE(md_cursor_move(&endCursor, 1));
    EXPECT_EQ(md_parse_sequence_points(endCursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InvalidArgument);
}

TEST(DnmdSequencePointsTest, SignedDeltaBoundariesAreDecoded)
{
    constexpr uint32_t deltaLines = 1;
    constexpr uint32_t ilOffsetDelta = 1;
    constexpr uint32_t startLine = 100;
    constexpr uint32_t startColumn = 100;

    // The values span both sides of the boundaries of the one, two and four byte signed encodings.
    const std::vector<int32_t> values{-1, 0, 1, -64, 63, -65, 4095, -4096, 8191, -8192, 8192, -268435456, 268435455};

    for (const int32_t value : values)
    {
        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {1})));

        mdcursor_t cursor{};
        uint32_t count = 0;
        ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

        std::vector<uint8_t> blob;
        util::AppendCompressedU32(blob, 0); // LocalSignature
        util::AppendCompressedU32(blob, 0); // ILOffset
        util::AppendCompressedU32(blob, deltaLines);
        util::AppendCompressedI32(blob, 2); // DeltaColumns
        util::AppendCompressedU32(blob, startLine);
        util::AppendCompressedU32(blob, startColumn);
        util::AppendCompressedU32(blob, ilOffsetDelta);
        util::AppendCompressedU32(blob, deltaLines);
        util::AppendCompressedI32(blob, value); // DeltaColumns
        util::AppendCompressedI32(blob, value); // DeltaStartLine
        util::AppendCompressedI32(blob, value); // DeltaStartColumn

        size_t bufferLen = 0;
        ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
                  mdbpr_InsufficientBuffer)
            << "value " << value;
        AlignedStorage storage(bufferLen);
        auto *pSequencePoints = storage.As<md_sequence_points_t>();
        ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), pSequencePoints, &bufferLen),
                  mdbpr_Success)
            << "value " << value;

        ASSERT_EQ(pSequencePoints->record_count, 2U);
        ASSERT_EQ(pSequencePoints->records[1].kind, md_sequence_points_t::record_t::mdsp_SequencePointRecord);
        const SequencePointFields second = ReadSequencePointFields(pSequencePoints->records[1]);
        EXPECT_EQ(second.rollingIlOffset, ilOffsetDelta);
        EXPECT_EQ(second.deltaLines, deltaLines);
        EXPECT_EQ(second.deltaColumns, value);
        EXPECT_EQ(second.rollingStartLine, static_cast<int64_t>(startLine) + value);
        EXPECT_EQ(second.rollingStartColumn, static_cast<int64_t>(startColumn) + value);
    }
}

TEST(DnmdSequencePointsTest, ParsesBlobWithoutSequencePointRecords)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {1})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    // A blob with only a LocalSignature describes a method without sequence points.
    const uint8_t headerOnly = 0;
    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_sequence_points(cursor, &headerOnly, 1, nullptr, &bufferLen), mdbpr_InsufficientBuffer);
    EXPECT_EQ(bufferLen, sizeof(md_sequence_points_t));

    AlignedStorage storage(bufferLen);
    auto *pSequencePoints = storage.As<md_sequence_points_t>();
    ASSERT_EQ(md_parse_sequence_points(cursor, &headerOnly, 1, pSequencePoints, &bufferLen), mdbpr_Success);
    EXPECT_EQ(pSequencePoints->record_count, 0U);
    mdToken documentToken = 0;
    ASSERT_TRUE(md_cursor_to_token(pSequencePoints->document, &documentToken));
    EXPECT_EQ(documentToken, util::MakeToken(mdtid_Document, 1));
}

TEST(DnmdSequencePointsTest, NullInitialDocumentWithoutDocumentTableUsesDocumentToken)
{
    // The image has no Document table, so the null Document column is a null cursor for a table
    // that was never initialized.
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(0, {0})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    std::vector<uint8_t> blob;
    util::AppendCompressedU32(blob, 0); // LocalSignature
    util::AppendCompressedU32(blob, 0); // InitialDocument

    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    AlignedStorage storage(bufferLen);
    auto *pSequencePoints = storage.As<md_sequence_points_t>();
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), pSequencePoints, &bufferLen), mdbpr_Success);

    mdToken documentToken = 1;
    ASSERT_TRUE(md_cursor_to_token(pSequencePoints->document, &documentToken));
    EXPECT_EQ(documentToken, util::MakeToken(mdtid_Document, 0));
}

TEST(DnmdSequencePointsTest, RejectsOutOfRangeDocumentRids)
{
    constexpr uint32_t ridPastTokenRange = 0x01000001;

    // The InitialDocument RID exceeds the 24-bit token row range.
    {
        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {0})));

        mdcursor_t cursor{};
        uint32_t count = 0;
        ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

        std::vector<uint8_t> blob;
        util::AppendCompressedU32(blob, 0);                 // LocalSignature
        util::AppendCompressedU32(blob, ridPastTokenRange); // InitialDocument

        size_t bufferLen = 0;
        ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
                  mdbpr_InsufficientBuffer);
        AlignedStorage storage(bufferLen);
        EXPECT_EQ(
            md_parse_sequence_points(cursor, blob.data(), blob.size(), storage.As<md_sequence_points_t>(), &bufferLen),
            mdbpr_InvalidBlob);
    }

    // The RID of a document record exceeds the 24-bit token row range.
    {
        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {1})));

        mdcursor_t cursor{};
        uint32_t count = 0;
        ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

        std::vector<uint8_t> blob;
        util::AppendCompressedU32(blob, 0); // LocalSignature
        util::AppendCompressedU32(blob, 0); // ILOffset
        util::AppendCompressedU32(blob, 1); // DeltaLines
        util::AppendCompressedI32(blob, 2); // DeltaColumns
        util::AppendCompressedU32(blob, 1); // StartLine
        util::AppendCompressedU32(blob, 1); // StartColumn
        util::AppendCompressedU32(blob, 0); // Document record: ILOffset
        util::AppendCompressedU32(blob, ridPastTokenRange);

        size_t bufferLen = 0;
        ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
                  mdbpr_InsufficientBuffer);
        AlignedStorage storage(bufferLen);
        EXPECT_EQ(
            md_parse_sequence_points(cursor, blob.data(), blob.size(), storage.As<md_sequence_points_t>(), &bufferLen),
            mdbpr_InvalidBlob);
    }

    // A document record with RID 0 does not address a Document row.
    {
        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {1})));

        mdcursor_t cursor{};
        uint32_t count = 0;
        ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

        std::vector<uint8_t> blob;
        util::AppendCompressedU32(blob, 0); // LocalSignature
        util::AppendCompressedU32(blob, 0); // ILOffset
        util::AppendCompressedU32(blob, 1); // DeltaLines
        util::AppendCompressedI32(blob, 2); // DeltaColumns
        util::AppendCompressedU32(blob, 1); // StartLine
        util::AppendCompressedU32(blob, 1); // StartColumn
        util::AppendCompressedU32(blob, 0); // Document record: ILOffset
        util::AppendCompressedU32(blob, 0); // Document record: document RID

        size_t bufferLen = 0;
        ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
                  mdbpr_InsufficientBuffer);
        AlignedStorage storage(bufferLen);
        EXPECT_EQ(
            md_parse_sequence_points(cursor, blob.data(), blob.size(), storage.As<md_sequence_points_t>(), &bufferLen),
            mdbpr_InvalidBlob);
    }
}

} // unnamed namespace
