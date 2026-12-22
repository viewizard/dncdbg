// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "dnmd_test_util.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <dnmd.h>
#include <dnmd_pdb.h>
#include <gtest/gtest.h>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

namespace util = DnmdTestUtil;
using ImportKind = md_imports__::imports_t::kind_t;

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

std::vector<uint8_t> MakePdbMetadata(const std::array<uint8_t, 20> &pdbId)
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
        util::TableStreamBuilder::Rows documents(documentCount, util::TableStreamBuilder::Row(4, 0));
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

void AppendImport(std::vector<uint8_t> &blob, uint8_t kind, const std::vector<uint32_t> &values)
{
    util::AppendU8(blob, kind);
    for (const uint32_t value : values)
    {
        util::AppendCompressedU32(blob, value);
    }
}

TEST(DnmdPdbIdTest, ReturnsPdbIdFromPdbStream)
{
    std::array<uint8_t, 20> pdbId{};
    for (size_t i = 0; i < pdbId.size(); ++i)
    {
        pdbId[i] = static_cast<uint8_t>(i + 1);
    }

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakePdbMetadata(pdbId)));

    std::array<uint8_t, 20> output{};
    size_t outputLen = output.size();
    ASSERT_TRUE(md_get_pdb_id(instance.Handle(), &outputLen, output.data()));
    EXPECT_EQ(outputLen, 20u);
    EXPECT_EQ(output, pdbId);
}

TEST(DnmdPdbIdTest, ReportsRequiredLengthForSmallOrNullBuffer)
{
    std::array<uint8_t, 20> pdbId{};
    pdbId[0] = 0xAB;
    pdbId[19] = 0xCD;

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakePdbMetadata(pdbId)));

    std::array<uint8_t, 19> smallBuffer{};
    smallBuffer.fill(0xCC);
    size_t outputLen = smallBuffer.size();
    EXPECT_FALSE(md_get_pdb_id(instance.Handle(), &outputLen, smallBuffer.data()));
    EXPECT_EQ(outputLen, 20u);
    for (const uint8_t value : smallBuffer)
    {
        EXPECT_EQ(value, 0xCC);
    }

    outputLen = 0;
    EXPECT_FALSE(md_get_pdb_id(instance.Handle(), &outputLen, nullptr));
    EXPECT_EQ(outputLen, 20u);

    outputLen = 20;
    EXPECT_FALSE(md_get_pdb_id(instance.Handle(), &outputLen, nullptr));
    EXPECT_EQ(outputLen, 20u);

    EXPECT_FALSE(md_get_pdb_id(instance.Handle(), nullptr, nullptr));
}

TEST(DnmdPdbIdTest, AcceptsLargerOutputBufferAndReportsActualSize)
{
    std::array<uint8_t, 20> pdbId{};
    pdbId[5] = 0x42;

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakePdbMetadata(pdbId)));

    std::array<uint8_t, 24> output{};
    size_t outputLen = output.size();
    ASSERT_TRUE(md_get_pdb_id(instance.Handle(), &outputLen, output.data()));
    EXPECT_EQ(outputLen, 20u);
    EXPECT_EQ(std::memcmp(output.data(), pdbId.data(), pdbId.size()), 0);
}

TEST(DnmdPdbIdTest, FailsWhenNoPdbStreamIsPresent)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(util::BlobHeapBuilder())));

    std::array<uint8_t, 20> output{};
    size_t outputLen = output.size();
    EXPECT_FALSE(md_get_pdb_id(instance.Handle(), &outputLen, output.data()));
    EXPECT_EQ(outputLen, output.size());
}

TEST(DnmdPdbIdTest, FailsForInvalidHandle)
{
    std::array<uint8_t, 20> output{};
    size_t outputLen = output.size();
    EXPECT_FALSE(md_get_pdb_id(nullptr, &outputLen, output.data()));
}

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

TEST(DnmdDocumentNameTest, ParsesSinglePartWithZeroSeparator)
{
    util::BlobHeapBuilder blobs;
    const uint32_t fileOffset = blobs.Add("file.cs");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    const std::vector<uint8_t> nameBlob = MakeDocumentNameBlob(0, {fileOffset});
    std::array<char, 32> buffer{};
    size_t nameLen = buffer.size();
    ASSERT_EQ(md_parse_document_name(instance.Handle(), nameBlob.data(), nameBlob.size(), buffer.data(), &nameLen),
              mdbpr_Success);
    EXPECT_EQ(nameLen, std::string_view("file.cs").size() + 1);
    EXPECT_STREQ(buffer.data(), "file.cs");
}

TEST(DnmdDocumentNameTest, ParsesMultiplePartsWithSeparators)
{
    util::BlobHeapBuilder blobs;
    const uint32_t srcOffset = blobs.Add("src");
    const uint32_t dirOffset = blobs.Add("dir");
    const uint32_t fileOffset = blobs.Add("file.cs");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    const std::vector<uint8_t> slashBlob = MakeDocumentNameBlob('/', {srcOffset, dirOffset, fileOffset});
    std::array<char, 64> buffer{};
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

    const std::vector<uint8_t> noSeparatorBlob = MakeDocumentNameBlob(0, {srcOffset, fileOffset});
    nameLen = buffer.size();
    ASSERT_EQ(md_parse_document_name(instance.Handle(), noSeparatorBlob.data(), noSeparatorBlob.size(), buffer.data(),
                                     &nameLen),
              mdbpr_Success);
    EXPECT_STREQ(buffer.data(), "srcfile.cs");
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

    nameLen = 100;
    EXPECT_EQ(md_parse_document_name(instance.Handle(), nameBlob.data(), nameBlob.size(), nullptr, &nameLen),
              mdbpr_InsufficientBuffer);
    EXPECT_EQ(nameLen, expectedLength);
}

TEST(DnmdDocumentNameTest, RejectsTooSmallBufferAndReportsRequiredLength)
{
    util::BlobHeapBuilder blobs;
    const uint32_t firstOffset = blobs.Add("longpart");
    const uint32_t secondOffset = blobs.Add("b");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    const std::vector<uint8_t> nameBlob = MakeDocumentNameBlob('/', {firstOffset, secondOffset});
    const size_t expectedLength = std::string_view("longpart/b").size() + 1;
    ASSERT_EQ(expectedLength, 11u);

    std::array<char, 4> smallBuffer{};
    smallBuffer.fill(static_cast<char>(0xCC));
    size_t nameLen = smallBuffer.size();
    EXPECT_EQ(md_parse_document_name(instance.Handle(), nameBlob.data(), nameBlob.size(), smallBuffer.data(), &nameLen),
              mdbpr_InsufficientBuffer);
    EXPECT_EQ(nameLen, expectedLength);
    // The first part did not fit, so no later part is written into the gap.
    for (const char value : smallBuffer)
    {
        EXPECT_EQ(value, static_cast<char>(0xCC));
    }

    std::array<char, 11> exactBuffer{};
    nameLen = exactBuffer.size();
    ASSERT_EQ(md_parse_document_name(instance.Handle(), nameBlob.data(), nameBlob.size(), exactBuffer.data(), &nameLen),
              mdbpr_Success);
    EXPECT_EQ(nameLen, expectedLength);
    EXPECT_STREQ(exactBuffer.data(), "longpart/b");
    EXPECT_EQ(exactBuffer.back(), '\0');
}

TEST(DnmdDocumentNameTest, PreservesNonAsciiPartBytes)
{
    util::BlobHeapBuilder blobs;
    const std::vector<uint8_t> utf8Part{'c', 'a', 'f', static_cast<uint8_t>(0xC3), static_cast<uint8_t>(0xA9)};
    const uint32_t partOffset = blobs.Add(utf8Part);

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    const std::vector<uint8_t> nameBlob = MakeDocumentNameBlob(0, {partOffset});
    std::array<char, 16> buffer{};
    size_t nameLen = buffer.size();
    ASSERT_EQ(md_parse_document_name(instance.Handle(), nameBlob.data(), nameBlob.size(), buffer.data(), &nameLen),
              mdbpr_Success);
    EXPECT_EQ(nameLen, utf8Part.size() + 1);
    EXPECT_EQ(std::memcmp(buffer.data(), utf8Part.data(), utf8Part.size()), 0);
    EXPECT_EQ(buffer[utf8Part.size()], '\0');
}

TEST(DnmdDocumentNameTest, RejectsMalformedBlobs)
{
    util::BlobHeapBuilder blobs;
    const uint32_t validOffset = blobs.Add("ok");
    const uint32_t malformedOffset = blobs.AddRaw({0x7F, 0x41}); // Declares 127 bytes, only 1 remains.

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    std::array<char, 32> buffer{};
    size_t nameLen = buffer.size();

    // Empty blob has no separator.
    const uint8_t dummy = 0;
    EXPECT_EQ(md_parse_document_name(instance.Handle(), &dummy, 0, buffer.data(), &nameLen), mdbpr_InvalidBlob);

    // Non-ASCII separator.
    const std::vector<uint8_t> badSeparator = MakeDocumentNameBlob(0x80, {validOffset});
    EXPECT_EQ(
        md_parse_document_name(instance.Handle(), badSeparator.data(), badSeparator.size(), buffer.data(), &nameLen),
        mdbpr_InvalidBlob);

    // Truncated compressed part offset.
    const std::vector<uint8_t> truncatedOffset{0x2F, 0x80};
    EXPECT_EQ(md_parse_document_name(instance.Handle(), truncatedOffset.data(), truncatedOffset.size(), buffer.data(),
                                     &nameLen),
              mdbpr_InvalidBlob);
    const std::vector<uint8_t> invalidPrefix{0x2F, 0xFF};
    EXPECT_EQ(
        md_parse_document_name(instance.Handle(), invalidPrefix.data(), invalidPrefix.size(), buffer.data(), &nameLen),
        mdbpr_InvalidBlob);

    // Part offset outside of the heap.
    const std::vector<uint8_t> outsideOffset{0x2F, 0x7F};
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
    util::BlobHeapBuilder blobs;
    const uint32_t partOffset = blobs.Add("a");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    const std::vector<uint8_t> nameBlob = MakeDocumentNameBlob('/', {partOffset});
    std::array<char, 8> buffer{};
    size_t nameLen = buffer.size();

    EXPECT_EQ(md_parse_document_name(nullptr, nameBlob.data(), nameBlob.size(), buffer.data(), &nameLen),
              mdbpr_InvalidArgument);
    EXPECT_EQ(md_parse_document_name(instance.Handle(), nullptr, nameBlob.size(), buffer.data(), &nameLen),
              mdbpr_InvalidArgument);
    EXPECT_EQ(md_parse_document_name(instance.Handle(), nameBlob.data(), nameBlob.size(), buffer.data(), nullptr),
              mdbpr_InvalidArgument);
}

TEST(DnmdImportsTest, ParsesAllImportKinds)
{
    util::BlobHeapBuilder blobs;
    const uint32_t systemOffset = blobs.Add("System");
    const uint32_t collectionsOffset = blobs.Add("Collections");
    const uint32_t aliasOffset = blobs.Add("Alias");

    std::vector<uint8_t> importBlob;
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportNamespace), {systemOffset});
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportAssemblyNamespace), {3, collectionsOffset});
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportType),
                 {util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 1, 5)});
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportXmlNamespace), {aliasOffset, systemOffset});
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportAssemblyReferenceAlias), {aliasOffset});
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_AliasNamespace), {aliasOffset, collectionsOffset});
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_AliasAssemblyReference), {aliasOffset, 2});
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_AliasAssemblyNamespace),
                 {aliasOffset, 4, systemOffset});
    AppendImport(importBlob, static_cast<uint8_t>(ImportKind::mdidk_AliasType),
                 {aliasOffset, util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 2, 7)});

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
    md_imports_t *imports = storage.As<md_imports_t>();
    size_t parseLen = bufferLen;
    ASSERT_EQ(md_parse_imports(instance.Handle(), importBlob.data(), importBlob.size(), imports, &parseLen),
              mdbpr_Success);
    ASSERT_EQ(imports->count, 9u);

    auto expectText = [](char const *text, uint32_t length, std::string_view expected)
    {
        ASSERT_NE(text, nullptr);
        EXPECT_EQ(length, expected.size());
        EXPECT_EQ(std::memcmp(text, expected.data(), expected.size()), 0);
    };

    const auto &entry0 = imports->imports[0];
    EXPECT_EQ(entry0.kind, ImportKind::mdidk_ImportNamespace);
    expectText(entry0.target_namespace, entry0.target_namespace_len, "System");
    EXPECT_EQ(entry0.alias, nullptr);
    EXPECT_EQ(entry0.alias_len, 0u);
    EXPECT_EQ(entry0.assembly, 0u);
    EXPECT_EQ(entry0.target_type, 0u);

    const auto &entry1 = imports->imports[1];
    EXPECT_EQ(entry1.kind, ImportKind::mdidk_ImportAssemblyNamespace);
    EXPECT_EQ(entry1.assembly, util::MakeToken(mdtid_AssemblyRef, 3));
    expectText(entry1.target_namespace, entry1.target_namespace_len, "Collections");
    EXPECT_EQ(entry1.alias, nullptr);

    const auto &entry2 = imports->imports[2];
    EXPECT_EQ(entry2.kind, ImportKind::mdidk_ImportType);
    EXPECT_EQ(entry2.target_type, util::MakeToken(mdtid_TypeRef, 5));
    EXPECT_EQ(entry2.alias, nullptr);
    EXPECT_EQ(entry2.target_namespace, nullptr);

    const auto &entry3 = imports->imports[3];
    EXPECT_EQ(entry3.kind, ImportKind::mdidk_ImportXmlNamespace);
    expectText(entry3.alias, entry3.alias_len, "Alias");
    expectText(entry3.target_namespace, entry3.target_namespace_len, "System");

    const auto &entry4 = imports->imports[4];
    EXPECT_EQ(entry4.kind, ImportKind::mdidk_ImportAssemblyReferenceAlias);
    expectText(entry4.alias, entry4.alias_len, "Alias");
    EXPECT_EQ(entry4.target_namespace, nullptr);
    EXPECT_EQ(entry4.assembly, 0u);
    EXPECT_EQ(entry4.target_type, 0u);

    const auto &entry5 = imports->imports[5];
    EXPECT_EQ(entry5.kind, ImportKind::mdidk_AliasNamespace);
    expectText(entry5.alias, entry5.alias_len, "Alias");
    expectText(entry5.target_namespace, entry5.target_namespace_len, "Collections");

    const auto &entry6 = imports->imports[6];
    EXPECT_EQ(entry6.kind, ImportKind::mdidk_AliasAssemblyReference);
    expectText(entry6.alias, entry6.alias_len, "Alias");
    EXPECT_EQ(entry6.assembly, util::MakeToken(mdtid_AssemblyRef, 2));
    EXPECT_EQ(entry6.target_namespace, nullptr);

    const auto &entry7 = imports->imports[7];
    EXPECT_EQ(entry7.kind, ImportKind::mdidk_AliasAssemblyNamespace);
    expectText(entry7.alias, entry7.alias_len, "Alias");
    EXPECT_EQ(entry7.assembly, util::MakeToken(mdtid_AssemblyRef, 4));
    expectText(entry7.target_namespace, entry7.target_namespace_len, "System");

    const auto &entry8 = imports->imports[8];
    EXPECT_EQ(entry8.kind, ImportKind::mdidk_AliasType);
    expectText(entry8.alias, entry8.alias_len, "Alias");
    EXPECT_EQ(entry8.target_type, util::MakeToken(mdtid_TypeSpec, 7));
    EXPECT_EQ(entry8.target_namespace, nullptr);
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
    md_imports_t *imports = storage.As<md_imports_t>();
    size_t parseLen = bufferLen;
    ASSERT_EQ(md_parse_imports(instance.Handle(), &dummy, 0, imports, &parseLen), mdbpr_Success);
    EXPECT_EQ(imports->count, 0u);
}

TEST(DnmdImportsTest, RejectsUnknownImportKind)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(util::BlobHeapBuilder())));

    const std::array<uint8_t, 3> unknownKinds{0, 10, 255};
    for (const uint8_t kind : unknownKinds)
    {
        size_t bufferLen = 0;
        EXPECT_EQ(md_parse_imports(instance.Handle(), &kind, 1, nullptr, &bufferLen), mdbpr_InvalidBlob)
            << "kind " << static_cast<int>(kind);
    }
}

TEST(DnmdImportsTest, RejectsEveryTruncatedImportOfEachKind)
{
    util::BlobHeapBuilder blobs;
    const uint32_t systemOffset = blobs.Add("System");
    const uint32_t collectionsOffset = blobs.Add("Collections");
    const uint32_t aliasOffset = blobs.Add("Alias");

    const std::vector<std::pair<uint8_t, std::vector<uint32_t>>> singleImports{
        {static_cast<uint8_t>(ImportKind::mdidk_ImportNamespace), {systemOffset}},
        {static_cast<uint8_t>(ImportKind::mdidk_ImportAssemblyNamespace), {3, collectionsOffset}},
        {static_cast<uint8_t>(ImportKind::mdidk_ImportType),
         {util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 1, 5)}},
        {static_cast<uint8_t>(ImportKind::mdidk_ImportXmlNamespace), {aliasOffset, systemOffset}},
        {static_cast<uint8_t>(ImportKind::mdidk_ImportAssemblyReferenceAlias), {aliasOffset}},
        {static_cast<uint8_t>(ImportKind::mdidk_AliasAssemblyReference), {aliasOffset, 2}},
        {static_cast<uint8_t>(ImportKind::mdidk_AliasNamespace), {aliasOffset, collectionsOffset}},
        {static_cast<uint8_t>(ImportKind::mdidk_AliasAssemblyNamespace), {aliasOffset, 4, systemOffset}},
        {static_cast<uint8_t>(ImportKind::mdidk_AliasType),
         {aliasOffset, util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 2, 7)}},
    };

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    for (const auto &single : singleImports)
    {
        std::vector<uint8_t> fullBlob;
        AppendImport(fullBlob, single.first, single.second);
        ASSERT_GE(fullBlob.size(), 2u);

        for (size_t length = 1; length < fullBlob.size(); ++length)
        {
            size_t bufferLen = 0;
            EXPECT_EQ(md_parse_imports(instance.Handle(), fullBlob.data(), length, nullptr, &bufferLen),
                      mdbpr_InvalidBlob)
                << "kind " << static_cast<int>(single.first) << " length " << length;
        }
    }
}

TEST(DnmdImportsTest, RejectsInvalidBlobOffsetsAndMalformedBlobs)
{
    util::BlobHeapBuilder blobs;
    const uint32_t validOffset = blobs.Add("System");
    const uint32_t malformedOffset = blobs.AddRaw({0x7F, 0x41}); // Declares 127 bytes, only 1 remains.

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    std::vector<uint8_t> outsideBlob;
    AppendImport(outsideBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportNamespace), {0x7F});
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
    util::BlobHeapBuilder blobs;
    const uint32_t aliasOffset = blobs.Add("Alias");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    // TypeDefOrRef has three valid tags (0, 1, 2); tag 3 is invalid.
    std::vector<uint8_t> importTypeBlob;
    AppendImport(importTypeBlob, static_cast<uint8_t>(ImportKind::mdidk_ImportType), {7});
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
    AppendImport(aliasTypeBlob, static_cast<uint8_t>(ImportKind::mdidk_AliasType), {aliasOffset, 7});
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

TEST(DnmdSequencePointsTest, ParsesSingleSequencePointAndReportsRequiredSize)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(2, {1})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    std::vector<uint8_t> blob;
    util::AppendCompressedU32(blob, 0);  // LocalSignature
    util::AppendCompressedU32(blob, 0);  // ILOffset
    util::AppendCompressedU32(blob, 1);  // DeltaLines
    util::AppendCompressedI32(blob, 5);  // DeltaColumns
    util::AppendCompressedU32(blob, 10); // StartLine
    util::AppendCompressedU32(blob, 3);  // StartColumn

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
    md_sequence_points_t *sequencePoints = storage.As<md_sequence_points_t>();
    size_t parseLen = bufferLen;
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), sequencePoints, &parseLen), mdbpr_Success);

    EXPECT_EQ(sequencePoints->signature, 0u);
    EXPECT_EQ(sequencePoints->record_count, 1u);
    mdToken documentToken = 0;
    ASSERT_TRUE(md_cursor_to_token(sequencePoints->document, &documentToken));
    EXPECT_EQ(documentToken, util::MakeToken(mdtid_Document, 1));

    const md_sequence_points_t::record_t &record = sequencePoints->records[0];
    ASSERT_EQ(record.kind, md_sequence_points_t::record_t::mdsp_SequencePointRecord);
    EXPECT_EQ(record.sequence_point.rolling_il_offset, 0u);
    EXPECT_EQ(record.sequence_point.delta_lines, 1u);
    EXPECT_EQ(record.sequence_point.delta_columns, 5);
    EXPECT_EQ(record.sequence_point.rolling_start_line, 10);
    EXPECT_EQ(record.sequence_point.rolling_start_column, 3);
}

TEST(DnmdSequencePointsTest, ParsesMultipleSequencePointsWithSignedDeltas)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(2, {1})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    std::vector<uint8_t> blob;
    util::AppendCompressedU32(blob, 0);  // LocalSignature
    util::AppendCompressedU32(blob, 0);  // ILOffset
    util::AppendCompressedU32(blob, 1);  // DeltaLines
    util::AppendCompressedI32(blob, 2);  // DeltaColumns
    util::AppendCompressedU32(blob, 10); // StartLine
    util::AppendCompressedU32(blob, 5);  // StartColumn
    util::AppendCompressedU32(blob, 10); // ILOffset delta
    util::AppendCompressedU32(blob, 2);  // DeltaLines
    util::AppendCompressedI32(blob, 3);  // DeltaColumns
    util::AppendCompressedI32(blob, -2); // DeltaStartLine
    util::AppendCompressedI32(blob, 4);  // DeltaStartColumn

    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    AlignedStorage storage(bufferLen);
    md_sequence_points_t *sequencePoints = storage.As<md_sequence_points_t>();
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), sequencePoints, &bufferLen), mdbpr_Success);

    ASSERT_EQ(sequencePoints->record_count, 2u);
    const md_sequence_points_t::record_t &first = sequencePoints->records[0];
    ASSERT_EQ(first.kind, md_sequence_points_t::record_t::mdsp_SequencePointRecord);
    EXPECT_EQ(first.sequence_point.rolling_il_offset, 0u);
    EXPECT_EQ(first.sequence_point.delta_lines, 1u);
    EXPECT_EQ(first.sequence_point.delta_columns, 2);
    EXPECT_EQ(first.sequence_point.rolling_start_line, 10);
    EXPECT_EQ(first.sequence_point.rolling_start_column, 5);

    const md_sequence_points_t::record_t &second = sequencePoints->records[1];
    ASSERT_EQ(second.kind, md_sequence_points_t::record_t::mdsp_SequencePointRecord);
    EXPECT_EQ(second.sequence_point.rolling_il_offset, 10u);
    EXPECT_EQ(second.sequence_point.delta_lines, 2u);
    EXPECT_EQ(second.sequence_point.delta_columns, 3);
    EXPECT_EQ(second.sequence_point.rolling_start_line, 8);
    EXPECT_EQ(second.sequence_point.rolling_start_column, 9);
}

TEST(DnmdSequencePointsTest, ParsesHiddenSequencePointsAndFirstNonHiddenStart)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(2, {1})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    std::vector<uint8_t> blob;
    util::AppendCompressedU32(blob, 0); // LocalSignature
    // Hidden sequence point.
    util::AppendCompressedU32(blob, 5);
    util::AppendCompressedU32(blob, 0);
    util::AppendCompressedU32(blob, 0);
    // First non-hidden sequence point: StartLine and StartColumn are absolute.
    util::AppendCompressedU32(blob, 3);
    util::AppendCompressedU32(blob, 1);
    util::AppendCompressedI32(blob, 4);
    util::AppendCompressedU32(blob, 20);
    util::AppendCompressedU32(blob, 7);
    // Second hidden sequence point.
    util::AppendCompressedU32(blob, 2);
    util::AppendCompressedU32(blob, 0);
    util::AppendCompressedU32(blob, 0);

    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    AlignedStorage storage(bufferLen);
    md_sequence_points_t *sequencePoints = storage.As<md_sequence_points_t>();
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), sequencePoints, &bufferLen), mdbpr_Success);

    ASSERT_EQ(sequencePoints->record_count, 3u);
    ASSERT_EQ(sequencePoints->records[0].kind, md_sequence_points_t::record_t::mdsp_HiddenSequencePointRecord);
    EXPECT_EQ(sequencePoints->records[0].hidden_sequence_point.rolling_il_offset, 5u);

    const md_sequence_points_t::record_t &middle = sequencePoints->records[1];
    ASSERT_EQ(middle.kind, md_sequence_points_t::record_t::mdsp_SequencePointRecord);
    EXPECT_EQ(middle.sequence_point.rolling_il_offset, 8u);
    EXPECT_EQ(middle.sequence_point.delta_lines, 1u);
    EXPECT_EQ(middle.sequence_point.delta_columns, 4);
    EXPECT_EQ(middle.sequence_point.rolling_start_line, 20);
    EXPECT_EQ(middle.sequence_point.rolling_start_column, 7);

    ASSERT_EQ(sequencePoints->records[2].kind, md_sequence_points_t::record_t::mdsp_HiddenSequencePointRecord);
    EXPECT_EQ(sequencePoints->records[2].hidden_sequence_point.rolling_il_offset, 10u);
}

TEST(DnmdSequencePointsTest, ParsesDocumentRecordBetweenSequencePoints)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(2, {1})));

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
    util::AppendCompressedU32(blob, 0); // Document record: ILOffset 0
    util::AppendCompressedU32(blob, 2); // Document record: document RID 2
    util::AppendCompressedU32(blob, 4); // ILOffset delta
    util::AppendCompressedU32(blob, 1); // DeltaLines
    util::AppendCompressedI32(blob, 0); // DeltaColumns
    util::AppendCompressedI32(blob, 3); // DeltaStartLine
    util::AppendCompressedI32(blob, 2); // DeltaStartColumn

    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    AlignedStorage storage(bufferLen);
    md_sequence_points_t *sequencePoints = storage.As<md_sequence_points_t>();
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), sequencePoints, &bufferLen), mdbpr_Success);

    ASSERT_EQ(sequencePoints->record_count, 3u);

    const md_sequence_points_t::record_t &documentRecord = sequencePoints->records[1];
    ASSERT_EQ(documentRecord.kind, md_sequence_points_t::record_t::mdsp_DocumentRecord);
    mdToken documentToken = 0;
    ASSERT_TRUE(md_cursor_to_token(documentRecord.document.document, &documentToken));
    EXPECT_EQ(documentToken, util::MakeToken(mdtid_Document, 2));

    const md_sequence_points_t::record_t &last = sequencePoints->records[2];
    ASSERT_EQ(last.kind, md_sequence_points_t::record_t::mdsp_SequencePointRecord);
    EXPECT_EQ(last.sequence_point.rolling_il_offset, 4u);
    EXPECT_EQ(last.sequence_point.delta_lines, 1u);
    EXPECT_EQ(last.sequence_point.delta_columns, 0);
    EXPECT_EQ(last.sequence_point.rolling_start_line, 4);
    EXPECT_EQ(last.sequence_point.rolling_start_column, 3);
}

TEST(DnmdSequencePointsTest, ParsesInitialDocumentFromBlobWhenDocumentColumnIsNull)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(3, {0})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    std::vector<uint8_t> blob;
    util::AppendCompressedU32(blob, 0); // LocalSignature
    util::AppendCompressedU32(blob, 2); // InitialDocument
    util::AppendCompressedU32(blob, 0); // ILOffset
    util::AppendCompressedU32(blob, 1); // DeltaLines
    util::AppendCompressedI32(blob, 2); // DeltaColumns
    util::AppendCompressedU32(blob, 5); // StartLine
    util::AppendCompressedU32(blob, 6); // StartColumn

    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    AlignedStorage storage(bufferLen);
    md_sequence_points_t *sequencePoints = storage.As<md_sequence_points_t>();
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), sequencePoints, &bufferLen), mdbpr_Success);

    mdToken documentToken = 0;
    ASSERT_TRUE(md_cursor_to_token(sequencePoints->document, &documentToken));
    EXPECT_EQ(documentToken, util::MakeToken(mdtid_Document, 2));
    ASSERT_EQ(sequencePoints->record_count, 1u);
    EXPECT_EQ(sequencePoints->records[0].sequence_point.rolling_start_line, 5);
    EXPECT_EQ(sequencePoints->records[0].sequence_point.rolling_start_column, 6);
}

TEST(DnmdSequencePointsTest, NullInitialDocumentProducesNullDocumentCursor)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {0})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    std::vector<uint8_t> blob;
    util::AppendCompressedU32(blob, 0); // LocalSignature
    util::AppendCompressedU32(blob, 0); // InitialDocument
    util::AppendCompressedU32(blob, 0); // ILOffset
    util::AppendCompressedU32(blob, 1); // DeltaLines
    util::AppendCompressedI32(blob, 2); // DeltaColumns
    util::AppendCompressedU32(blob, 5); // StartLine
    util::AppendCompressedU32(blob, 6); // StartColumn

    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InsufficientBuffer);
    AlignedStorage storage(bufferLen);
    md_sequence_points_t *sequencePoints = storage.As<md_sequence_points_t>();
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), sequencePoints, &bufferLen), mdbpr_Success);

    mdToken documentToken = 1;
    ASSERT_TRUE(md_cursor_to_token(sequencePoints->document, &documentToken));
    EXPECT_EQ(documentToken, util::MakeToken(mdtid_Document, 0));
}

TEST(DnmdSequencePointsTest, RejectsInvalidDocumentCursorValues)
{
    // Document column is one past the end of the Document table.
    {
        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(2, {3})));

        mdcursor_t cursor{};
        uint32_t count = 0;
        ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

        const std::vector<uint8_t> headerBlob{0}; // LocalSignature only
        size_t bufferLen = 0;
        ASSERT_EQ(md_parse_sequence_points(cursor, headerBlob.data(), headerBlob.size(), nullptr, &bufferLen),
                  mdbpr_InsufficientBuffer);
        AlignedStorage storage(bufferLen);
        EXPECT_EQ(md_parse_sequence_points(cursor, headerBlob.data(), headerBlob.size(),
                                           storage.As<md_sequence_points_t>(), &bufferLen),
                  mdbpr_InvalidBlob);
    }

    // Document column is beyond the end cursor allowed by md_get_column_value_as_cursor.
    {
        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(2, {10})));

        mdcursor_t cursor{};
        uint32_t count = 0;
        ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

        const std::vector<uint8_t> headerBlob{0};
        size_t bufferLen = 0;
        EXPECT_EQ(md_parse_sequence_points(cursor, headerBlob.data(), headerBlob.size(), nullptr, &bufferLen),
                  mdbpr_InvalidBlob);
    }

    // InitialDocument RID in the blob does not exist in the Document table.
    {
        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {0})));

        mdcursor_t cursor{};
        uint32_t count = 0;
        ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

        const std::vector<uint8_t> blob{0, 5}; // LocalSignature, InitialDocument RID 5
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
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {1})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    const uint8_t dummy = 0;
    size_t bufferLen = 0;
    EXPECT_EQ(md_parse_sequence_points(cursor, &dummy, 0, nullptr, &bufferLen), mdbpr_InvalidBlob);

    const uint8_t invalidPrefix = 0xFF;
    EXPECT_EQ(md_parse_sequence_points(cursor, &invalidPrefix, 1, nullptr, &bufferLen), mdbpr_InvalidBlob);

    const std::array<uint8_t, 1> truncatedFourByte{0xC0};
    EXPECT_EQ(md_parse_sequence_points(cursor, truncatedFourByte.data(), truncatedFourByte.size(), nullptr, &bufferLen),
              mdbpr_InvalidBlob);

    std::vector<uint8_t> fullBlob;
    util::AppendCompressedU32(fullBlob, 0); // LocalSignature
    util::AppendCompressedU32(fullBlob, 0); // ILOffset
    util::AppendCompressedU32(fullBlob, 1); // DeltaLines
    util::AppendCompressedI32(fullBlob, 2); // DeltaColumns
    util::AppendCompressedU32(fullBlob, 5); // StartLine
    util::AppendCompressedU32(fullBlob, 6); // StartColumn
    ASSERT_EQ(fullBlob.size(), 6u);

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

    const uint8_t headerOnly = 0; // LocalSignature without the required InitialDocument.
    size_t bufferLen = 0;
    EXPECT_EQ(md_parse_sequence_points(cursor, &headerOnly, 1, nullptr, &bufferLen), mdbpr_InvalidBlob);
}

TEST(DnmdSequencePointsTest, RejectsIlOffsetOverflow)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {1})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    std::vector<uint8_t> blob;
    util::AppendCompressedU32(blob, 0); // LocalSignature
    for (int i = 0; i < 9; ++i)
    {
        util::AppendCompressedU32(blob, 0x1FFFFFFF);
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

    mdcursor_t endCursor = cursor;
    ASSERT_TRUE(md_cursor_move(&endCursor, 1));
    EXPECT_EQ(md_parse_sequence_points(endCursor, blob.data(), blob.size(), nullptr, &bufferLen),
              mdbpr_InvalidArgument);
}

TEST(DnmdSequencePointsTest, SignedDeltaBoundariesAreDecoded)
{
    const std::vector<int32_t> values{-1, 0, 1, -64, 63, -65, 4095, -4096, 8191, -8192, 8192, -268435456, 268435455};

    for (const int32_t value : values)
    {
        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {1})));

        mdcursor_t cursor{};
        uint32_t count = 0;
        ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

        std::vector<uint8_t> blob;
        util::AppendCompressedU32(blob, 0);     // LocalSignature
        util::AppendCompressedU32(blob, 0);     // ILOffset
        util::AppendCompressedU32(blob, 1);     // DeltaLines
        util::AppendCompressedI32(blob, 2);     // DeltaColumns
        util::AppendCompressedU32(blob, 100);   // StartLine
        util::AppendCompressedU32(blob, 100);   // StartColumn
        util::AppendCompressedU32(blob, 1);     // ILOffset delta
        util::AppendCompressedU32(blob, 1);     // DeltaLines
        util::AppendCompressedI32(blob, value); // DeltaColumns
        util::AppendCompressedI32(blob, value); // DeltaStartLine
        util::AppendCompressedI32(blob, value); // DeltaStartColumn

        size_t bufferLen = 0;
        ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
                  mdbpr_InsufficientBuffer)
            << "value " << value;
        AlignedStorage storage(bufferLen);
        md_sequence_points_t *sequencePoints = storage.As<md_sequence_points_t>();
        ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), sequencePoints, &bufferLen), mdbpr_Success)
            << "value " << value;

        ASSERT_EQ(sequencePoints->record_count, 2u);
        const md_sequence_points_t::record_t &second = sequencePoints->records[1];
        ASSERT_EQ(second.kind, md_sequence_points_t::record_t::mdsp_SequencePointRecord);
        EXPECT_EQ(second.sequence_point.rolling_il_offset, 1u);
        EXPECT_EQ(second.sequence_point.delta_lines, 1u);
        EXPECT_EQ(second.sequence_point.delta_columns, value);
        EXPECT_EQ(second.sequence_point.rolling_start_line, 100 + value);
        EXPECT_EQ(second.sequence_point.rolling_start_column, 100 + value);
    }
}

TEST(DnmdSequencePointsTest, ParsesBlobWithoutSequencePointRecords)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {1})));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

    const uint8_t headerOnly = 0; // LocalSignature only.
    size_t bufferLen = 0;
    ASSERT_EQ(md_parse_sequence_points(cursor, &headerOnly, 1, nullptr, &bufferLen), mdbpr_InsufficientBuffer);
    EXPECT_EQ(bufferLen, sizeof(md_sequence_points_t));

    AlignedStorage storage(bufferLen);
    md_sequence_points_t *sequencePoints = storage.As<md_sequence_points_t>();
    ASSERT_EQ(md_parse_sequence_points(cursor, &headerOnly, 1, sequencePoints, &bufferLen), mdbpr_Success);
    EXPECT_EQ(sequencePoints->record_count, 0u);
    mdToken documentToken = 0;
    ASSERT_TRUE(md_cursor_to_token(sequencePoints->document, &documentToken));
    EXPECT_EQ(documentToken, util::MakeToken(mdtid_Document, 1));
}

TEST(DnmdSequencePointsTest, NullInitialDocumentWithoutDocumentTableUsesDocumentToken)
{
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
    md_sequence_points_t *sequencePoints = storage.As<md_sequence_points_t>();
    ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), sequencePoints, &bufferLen), mdbpr_Success);

    mdToken documentToken = 1;
    ASSERT_TRUE(md_cursor_to_token(sequencePoints->document, &documentToken));
    EXPECT_EQ(documentToken, util::MakeToken(mdtid_Document, 0));
}

TEST(DnmdSequencePointsTest, RejectsOutOfRangeDocumentRids)
{
    // InitialDocument RID exceeds the 24-bit token row range.
    {
        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {0})));

        mdcursor_t cursor{};
        uint32_t count = 0;
        ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

        std::vector<uint8_t> blob;
        util::AppendCompressedU32(blob, 0);          // LocalSignature
        util::AppendCompressedU32(blob, 0x01000001); // InitialDocument

        size_t bufferLen = 0;
        ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
                  mdbpr_InsufficientBuffer);
        AlignedStorage storage(bufferLen);
        EXPECT_EQ(
            md_parse_sequence_points(cursor, blob.data(), blob.size(), storage.As<md_sequence_points_t>(), &bufferLen),
            mdbpr_InvalidBlob);
    }

    // Document record RID exceeds the 24-bit token row range.
    {
        util::MetadataInstance instance;
        ASSERT_TRUE(instance.Create(BuildSequencePointsMetadata(1, {1})));

        mdcursor_t cursor{};
        uint32_t count = 0;
        ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDebugInformation, &cursor, &count));

        std::vector<uint8_t> blob;
        util::AppendCompressedU32(blob, 0);          // LocalSignature
        util::AppendCompressedU32(blob, 0);          // ILOffset
        util::AppendCompressedU32(blob, 1);          // DeltaLines
        util::AppendCompressedI32(blob, 2);          // DeltaColumns
        util::AppendCompressedU32(blob, 1);          // StartLine
        util::AppendCompressedU32(blob, 1);          // StartColumn
        util::AppendCompressedU32(blob, 0);          // Document record: ILOffset
        util::AppendCompressedU32(blob, 0x01000001); // Document record: document RID

        size_t bufferLen = 0;
        ASSERT_EQ(md_parse_sequence_points(cursor, blob.data(), blob.size(), nullptr, &bufferLen),
                  mdbpr_InsufficientBuffer);
        AlignedStorage storage(bufferLen);
        EXPECT_EQ(
            md_parse_sequence_points(cursor, blob.data(), blob.size(), storage.As<md_sequence_points_t>(), &bufferLen),
            mdbpr_InvalidBlob);
    }
}

TEST(DnmdImportsTest, RejectsOutOfRangeRidsInImportTokens)
{
    util::BlobHeapBuilder blobs;
    const uint32_t systemOffset = blobs.Add("System");
    const uint32_t aliasOffset = blobs.Add("Alias");

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeBlobMetadata(blobs)));

    const std::vector<std::pair<uint8_t, std::vector<uint32_t>>> badImports{
        {static_cast<uint8_t>(ImportKind::mdidk_ImportAssemblyNamespace), {0x01000000, systemOffset}},
        {static_cast<uint8_t>(ImportKind::mdidk_ImportType), {0x04000001}},
        {static_cast<uint8_t>(ImportKind::mdidk_AliasAssemblyReference), {aliasOffset, 0x01000000}},
        {static_cast<uint8_t>(ImportKind::mdidk_AliasType), {aliasOffset, 0x04000001}},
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

} // unnamed namespace
