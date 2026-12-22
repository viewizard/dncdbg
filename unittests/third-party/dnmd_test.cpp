// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "dnmd_test_util.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <dnmd.h>
#include <gtest/gtest.h>
#include <limits>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

namespace util = DnmdTestUtil;

std::vector<uint8_t> MakeEmptyTablesStream()
{
    return util::TableStreamBuilder().Build();
}

std::vector<uint8_t> MakeMinimalMetadata()
{
    util::MetadataBuilder builder;
    builder.AddStream("#~", MakeEmptyTablesStream());
    return builder.Build();
}

// Builds metadata with a single stream header and no stream data.
std::vector<uint8_t> MakeMetadataWithSingleStreamHeader(std::string_view streamName, uint32_t offset, uint32_t size)
{
    std::vector<uint8_t> out;
    util::AppendMetadataRoot(out, 0, 1, util::DefaultVersionBytes(),
                             static_cast<uint32_t>(util::DefaultVersionBytes().size()));
    util::AppendStreamHeader(out, streamName, offset, size);
    return out;
}

struct CoreFixture
{
    std::vector<uint8_t> metadata;
    uint32_t moduleNameOffset = 0;
    uint32_t typeRefNameOffset = 0;
    uint32_t typeDefNameOffset = 0;
    uint32_t namespaceOffset = 0;
    uint32_t fieldNameOffset = 0;
    uint32_t methodNameOffset = 0;
    uint32_t blobOffset1 = 0;
    uint32_t blobOffset2 = 0;
    uint32_t guidIndex1 = 0;
    uint32_t guidIndex2 = 0;
};

CoreFixture MakeCoreFixture()
{
    CoreFixture fixture;

    util::StringsHeapBuilder strings;
    fixture.moduleNameOffset = strings.Add("Module");
    fixture.typeRefNameOffset = strings.Add("TypeRef");
    fixture.typeDefNameOffset = strings.Add("TypeDef");
    fixture.namespaceOffset = strings.Add("Ns");
    fixture.fieldNameOffset = strings.Add("Field");
    fixture.methodNameOffset = strings.Add("Method");

    util::BlobHeapBuilder blobs;
    fixture.blobOffset1 = blobs.Add(std::vector<uint8_t>{0x11, 0x22});
    fixture.blobOffset2 = blobs.Add(std::vector<uint8_t>{0x33});

    util::GuidHeapBuilder guids;
    fixture.guidIndex1 = guids.Add(util::MakeGuid(0x40));
    fixture.guidIndex2 = guids.Add(util::MakeGuid(0x50));

    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Module,
                          {{0x0012, fixture.moduleNameOffset, fixture.guidIndex1, 0, fixture.guidIndex2}});
    tableBuilder.AddTable(mdtid_TypeRef, {{util::MakeCodedIndex(util::CodedIndex::ResolutionScope, 0, 1),
                                           fixture.typeRefNameOffset, fixture.namespaceOffset}});
    tableBuilder.AddTable(mdtid_TypeDef, {{0xAABBCCDD, fixture.typeDefNameOffset, fixture.namespaceOffset,
                                           util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 1, 1), 1, 1},
                                          {0x11223344, fixture.typeDefNameOffset, fixture.namespaceOffset, 0, 3, 3}});
    tableBuilder.AddTable(mdtid_Field, {{0x0011, fixture.fieldNameOffset, fixture.blobOffset1},
                                        {0x0022, fixture.fieldNameOffset, 0},
                                        {0x0033, fixture.fieldNameOffset, fixture.blobOffset2},
                                        {0x0044, fixture.fieldNameOffset, 0}});
    tableBuilder.AddTable(mdtid_MethodDef,
                          {{0x11111111, 0x0001, 0x0002, fixture.methodNameOffset, fixture.blobOffset1, 1},
                           {0, 0, 0, fixture.methodNameOffset, 0, 3},
                           {0, 0, 0, fixture.methodNameOffset, 0, 4},
                           {0, 0, 0, fixture.methodNameOffset, 0, 4}});
    tableBuilder.AddTable(mdtid_Param, {{0x0001, 1, fixture.namespaceOffset},
                                        {0x0002, 2, fixture.namespaceOffset},
                                        {0x0004, 3, fixture.namespaceOffset}});

    util::MetadataBuilder builder;
    builder.AddStream("#Strings", strings.Bytes())
        .AddStream("#Blob", blobs.Bytes())
        .AddStream("#GUID", guids.Bytes())
        .AddStream("#~", tableBuilder.Build());

    fixture.metadata = builder.Build();
    return fixture;
}

TEST(DnmdCreateHandleTest, RejectsNullDataAndHandle)
{
    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(nullptr, 0, &handle));
    EXPECT_EQ(handle, nullptr);
    EXPECT_FALSE(md_create_handle(nullptr, 10, &handle));

    const std::vector<uint8_t> metadata = MakeMinimalMetadata();
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), nullptr));
}

TEST(DnmdCreateHandleTest, RejectsInvalidSignature)
{
    util::MetadataBuilder builder;
    builder.SetSignature(0x12345678).AddStream("#~", MakeEmptyTablesStream());
    const std::vector<uint8_t> metadata = builder.Build();

    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
    EXPECT_EQ(handle, nullptr);
}

TEST(DnmdCreateHandleTest, AcceptsMinimalMetadata)
{
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(MakeMinimalMetadata()));
    ASSERT_NE(instance.Handle(), nullptr);

    // Handle destruction is safe, including a null handle.
    md_destroy_handle(nullptr);
}

TEST(DnmdCreateHandleTest, RejectsMetadataWithoutTablesStream)
{
    util::MetadataBuilder builder;
    const std::vector<uint8_t> metadata = builder.Build();

    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdCreateHandleTest, RejectsEmptyTablesStream)
{
    util::MetadataBuilder builder;
    builder.AddStream("#~", {});
    const std::vector<uint8_t> metadata = builder.Build();

    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdCreateHandleTest, RejectsEveryTruncatedPrefix)
{
    const std::vector<uint8_t> metadata = MakeMinimalMetadata();
    ASSERT_GT(metadata.size(), 1u);

    for (size_t length = 0; length < metadata.size(); ++length)
    {
        mdhandle_t handle = nullptr;
        EXPECT_FALSE(md_create_handle(metadata.data(), length, &handle)) << "length " << length;
        EXPECT_EQ(handle, nullptr) << "length " << length;
        if (handle != nullptr)
        {
            md_destroy_handle(handle);
        }
    }
}

TEST(DnmdCreateHandleTest, RejectsVersionWithoutTerminator)
{
    util::MetadataBuilder builder;
    builder.SetVersionBytes({'v', '1', '2', '3'}).AddStream("#~", MakeEmptyTablesStream());
    const std::vector<uint8_t> metadata = builder.Build();

    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdCreateHandleTest, RejectsZeroLengthVersion)
{
    util::MetadataBuilder builder;
    builder.SetVersionBytes({}).AddStream("#~", MakeEmptyTablesStream());
    const std::vector<uint8_t> metadata = builder.Build();

    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdCreateHandleTest, RejectsOverflowingVersionLength)
{
    util::MetadataBuilder builder;
    builder.SetVersionLengthOverride(std::numeric_limits<uint32_t>::max()).AddStream("#~", MakeEmptyTablesStream());
    const std::vector<uint8_t> metadata = builder.Build();

    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdCreateHandleTest, RejectsVersionLengthLargerThanRemainingData)
{
    util::MetadataBuilder builder;
    builder.SetVersionLengthOverride(1024).AddStream("#~", MakeEmptyTablesStream());
    const std::vector<uint8_t> metadata = builder.Build();

    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdCreateHandleTest, RejectsMissingStreamNameTerminator)
{
    std::vector<uint8_t> metadata;
    util::AppendMetadataRoot(metadata, 0, 1, util::DefaultVersionBytes(),
                             static_cast<uint32_t>(util::DefaultVersionBytes().size()));
    util::AppendU32(metadata, static_cast<uint32_t>(metadata.size() + 8 + 4));
    util::AppendU32(metadata, 0);
    util::AppendString(metadata, "#~#"); // No terminating null before the end of the image.

    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdCreateHandleTest, RejectsStreamOffsetPastEnd)
{
    const std::vector<uint8_t> metadata = MakeMetadataWithSingleStreamHeader("#~", 0xFFFF, 0);

    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdCreateHandleTest, RejectsStreamSizePastEnd)
{
    const uint32_t headerSize = static_cast<uint32_t>(MakeMetadataWithSingleStreamHeader("#~", 0, 0).size());
    const std::vector<uint8_t> metadata = MakeMetadataWithSingleStreamHeader("#~", headerSize, 1);

    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdCreateHandleTest, RejectsUnknownStreamName)
{
    const std::vector<uint8_t> metadata = MakeMetadataWithSingleStreamHeader("no-such-stream", 0, 0);

    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdCreateHandleTest, RejectsUnknownStreamThatStartsWithKnownNamePrefix)
{
    const std::array<std::string_view, 7> prefixes{"#", "#S", "#St", "#B", "#G", "#P", "#J"};

    for (const std::string_view prefix : prefixes)
    {
        util::MetadataBuilder builder;
        builder.AddStream("#~", MakeEmptyTablesStream());
        builder.AddStream(prefix, {});
        const std::vector<uint8_t> metadata = builder.Build();

        mdhandle_t handle = nullptr;
        EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle)) << "prefix " << prefix;
    }
}

TEST(DnmdCreateHandleTest, RejectsEmptyStreamName)
{
    util::MetadataBuilder builder;
    builder.AddStream("#~", MakeEmptyTablesStream());
    builder.AddStream("", MakeEmptyTablesStream());
    const std::vector<uint8_t> metadata = builder.Build();

    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdCreateHandleTest, AcceptsAllKnownStreams)
{
    const std::array<uint8_t, 20> pdbId{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20};
    const util::TableStreamBuilder::RowCounts referencedRows{};
    const std::vector<uint8_t> pdbStream = util::BuildPdbStream(pdbId, 0x06000001, referencedRows);

    util::MetadataBuilder builder;
    builder.AddStream("#Strings", std::vector<uint8_t>{0})
        .AddStream("#Blob", std::vector<uint8_t>{0})
        .AddStream("#GUID", std::vector<uint8_t>(16, 0))
        .AddStream("#US", std::vector<uint8_t>{0})
        .AddStream("#Pdb", pdbStream)
        .AddStream("#~", MakeEmptyTablesStream());

    util::MetadataInstance instance;
    EXPECT_TRUE(instance.Create(builder.Build()));
}

TEST(DnmdCreateHandleTest, AcceptsUncompressedTablesHeapStream)
{
    util::MetadataBuilder builder;
    builder.AddStream("#-", MakeEmptyTablesStream());

    util::MetadataInstance instance;
    EXPECT_TRUE(instance.Create(builder.Build()));
}

TEST(DnmdCreateHandleTest, AcceptsMinimalDeltaWithUncompressedTablesHeap)
{
    util::MetadataBuilder builder;
    builder.AddStream("#-", MakeEmptyTablesStream()).AddStream("#JTD", {});

    util::MetadataInstance instance;
    EXPECT_TRUE(instance.Create(builder.Build()));
}

TEST(DnmdCreateHandleTest, RejectsMinimalDeltaWithoutUncompressedTablesHeap)
{
    util::MetadataBuilder builder;
    builder.AddStream("#~", MakeEmptyTablesStream()).AddStream("#JTD", {});

    mdhandle_t handle = nullptr;
    const std::vector<uint8_t> metadata = builder.Build();
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdTablesTest, RejectsEveryTruncatedTablesStreamHeader)
{
    const std::vector<uint8_t> tablesStream = MakeEmptyTablesStream();
    ASSERT_EQ(tablesStream.size(), 24u);

    for (size_t length = 0; length < tablesStream.size(); ++length)
    {
        util::MetadataBuilder builder;
        builder.AddStream("#~", std::vector<uint8_t>(tablesStream.data(), tablesStream.data() + length));
        mdhandle_t handle = nullptr;
        const std::vector<uint8_t> metadata = builder.Build();
        EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle)) << "length " << length;
    }
}

TEST(DnmdTablesTest, RejectsEveryTruncatedPrefixOfTableRows)
{
    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Module, {{0, 0, 0, 0, 0}});
    const std::vector<uint8_t> tablesStream = tableBuilder.Build();
    ASSERT_GT(tablesStream.size(), 24u);

    for (size_t length = 0; length < tablesStream.size(); ++length)
    {
        util::MetadataBuilder builder;
        builder.AddStream("#~", std::vector<uint8_t>(tablesStream.data(), tablesStream.data() + length));
        mdhandle_t handle = nullptr;
        const std::vector<uint8_t> metadata = builder.Build();
        EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle)) << "length " << length;
    }
}

TEST(DnmdTablesTest, RejectsValidTableWithZeroRowCount)
{
    std::vector<uint8_t> stream;
    util::AppendU32(stream, 0);
    util::AppendU8(stream, 2);
    util::AppendU8(stream, 0);
    util::AppendU8(stream, 0);
    util::AppendU8(stream, 1);
    util::AppendU64(stream, uint64_t{1} << static_cast<unsigned>(mdtid_Module));
    util::AppendU64(stream, 0);
    util::AppendU32(stream, 0); // Module row count of 0 for a valid table bit.

    util::MetadataBuilder builder;
    builder.AddStream("#~", stream);
    mdhandle_t handle = nullptr;
    const std::vector<uint8_t> metadata = builder.Build();
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdTablesTest, RejectsRowSizeMultiplicationOverflow)
{
    // Module row size is 10 bytes for small heap indexes. Multiplying 10 by 0xCCCCCCCD wraps to 2
    // in 32-bit size_t arithmetic, which must not be accepted as a 2-byte row section.
    std::vector<uint8_t> stream;
    util::AppendU32(stream, 0);
    util::AppendU8(stream, 2);
    util::AppendU8(stream, 0);
    util::AppendU8(stream, 0);
    util::AppendU8(stream, 1);
    util::AppendU64(stream, uint64_t{1} << static_cast<unsigned>(mdtid_Module));
    util::AppendU64(stream, 0);
    util::AppendU32(stream, 0xCCCCCCCDu);
    util::AppendU16(stream, 0);

    util::MetadataBuilder builder;
    builder.AddStream("#~", stream);
    mdhandle_t handle = nullptr;
    const std::vector<uint8_t> metadata = builder.Build();
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdTablesTest, RejectsReservedTableIdWithRows)
{
#ifdef DNMD_PORTABLE_PDB
    constexpr unsigned reservedTableId = 0x2d; // Reserved table between GenericParamConstraint and Document.

    std::vector<uint8_t> stream;
    util::AppendU32(stream, 0);
    util::AppendU8(stream, 2);
    util::AppendU8(stream, 0);
    util::AppendU8(stream, 0);
    util::AppendU8(stream, 1);
    util::AppendU64(stream, uint64_t{1} << reservedTableId);
    util::AppendU64(stream, 0);
    util::AppendU32(stream, 1); // Row count for the reserved table.

    util::MetadataBuilder builder;
    builder.AddStream("#~", stream);
    mdhandle_t handle = nullptr;
    const std::vector<uint8_t> metadata = builder.Build();
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
#endif // DNMD_PORTABLE_PDB
}

TEST(DnmdTablesTest, RejectsValidTableBitBeyondMaximumTableCount)
{
    std::vector<uint8_t> stream;
    util::AppendU32(stream, 0);
    util::AppendU8(stream, 2);
    util::AppendU8(stream, 0);
    util::AppendU8(stream, 0);
    util::AppendU8(stream, 1);
    util::AppendU64(stream, uint64_t{1} << 60);
    util::AppendU64(stream, 0);
    util::AppendU32(stream, 1); // No valid table consumes this row count.

    util::MetadataBuilder builder;
    builder.AddStream("#~", stream);
    mdhandle_t handle = nullptr;
    const std::vector<uint8_t> metadata = builder.Build();
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdTablesTest, RejectsTruncatedRowCountList)
{
    std::vector<uint8_t> stream;
    util::AppendU32(stream, 0);
    util::AppendU8(stream, 2);
    util::AppendU8(stream, 0);
    util::AppendU8(stream, 0);
    util::AppendU8(stream, 1);
    util::AppendU64(stream, (uint64_t{1} << static_cast<unsigned>(mdtid_Module)) | uint64_t{1});
    util::AppendU64(stream, 0);
    util::AppendU32(stream, 1); // Only one of the two row counts is present.

    util::MetadataBuilder builder;
    builder.AddStream("#~", stream);
    mdhandle_t handle = nullptr;
    const std::vector<uint8_t> metadata = builder.Build();
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdTablesTest, RejectsExtraDataFlagWithoutExtraBytes)
{
    std::vector<uint8_t> stream;
    util::AppendU32(stream, 0);
    util::AppendU8(stream, 2);
    util::AppendU8(stream, 0);
    util::AppendU8(stream, util::heapSizeExtraData);
    util::AppendU8(stream, 1);
    util::AppendU64(stream, 0);
    util::AppendU64(stream, 0);

    util::MetadataBuilder builder;
    builder.AddStream("#~", stream);
    mdhandle_t handle = nullptr;
    const std::vector<uint8_t> metadata = builder.Build();
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdTablesTest, AcceptsExtraDataAfterRowCounts)
{
    util::StringsHeapBuilder strings;
    const uint32_t nameOffset = strings.Add("Extra");

    util::TableStreamBuilder tableBuilder;
    tableBuilder.SetHeapSizes(util::heapSizeExtraData);
    tableBuilder.AddTable(mdtid_Module, {{7, nameOffset, 0, 0, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#Strings", strings.Bytes()).AddStream("#~", tableBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &cursor, &count));
    EXPECT_EQ(count, 1u);

    uint32_t generation = 0;
    ASSERT_TRUE(md_get_column_value_as_constant(cursor, mdtModule_Generation, &generation));
    EXPECT_EQ(generation, 7u);

    char const *name = nullptr;
    ASSERT_TRUE(md_get_column_value_as_utf8(cursor, mdtModule_Name, &name));
    EXPECT_STREQ(name, "Extra");
}

TEST(DnmdTablesTest, AcceptsSortedTablesMask)
{
    util::TableStreamBuilder tableBuilder;
    tableBuilder.SetSortedTables(std::numeric_limits<uint64_t>::max());
    tableBuilder.AddTable(mdtid_Module, {{0, 0, 0, 0, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#~", tableBuilder.Build());

    util::MetadataInstance instance;
    EXPECT_TRUE(instance.Create(builder.Build()));
}

TEST(DnmdTablesTest, AcceptsLargeHeapSizeFlags)
{
    util::StringsHeapBuilder strings;
    const uint32_t nameOffset = strings.Add("Large");
    util::BlobHeapBuilder blobs;
    const uint32_t signatureOffset = blobs.Add(std::vector<uint8_t>{1, 2, 3, 4});
    util::GuidHeapBuilder guids;
    const uint32_t guidIndex1 = guids.Add(util::MakeGuid(0x10));
    const uint32_t guidIndex2 = guids.Add(util::MakeGuid(0x30));

    util::TableStreamBuilder tableBuilder;
    tableBuilder.SetHeapSizes(util::heapSizeStrings | util::heapSizeGuid | util::heapSizeBlob);
    tableBuilder.AddTable(mdtid_Module, {{0, nameOffset, guidIndex2, 0, 0}});
    tableBuilder.AddTable(mdtid_Field, {{0x0006, nameOffset, signatureOffset}});

    util::MetadataBuilder builder;
    builder.AddStream("#Strings", strings.Bytes())
        .AddStream("#GUID", guids.Bytes())
        .AddStream("#Blob", blobs.Bytes())
        .AddStream("#~", tableBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t moduleCursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &moduleCursor, &count));
    char const *name = nullptr;
    ASSERT_TRUE(md_get_column_value_as_utf8(moduleCursor, mdtModule_Name, &name));
    EXPECT_STREQ(name, "Large");
    mdguid_t guid{};
    ASSERT_TRUE(md_get_column_value_as_guid(moduleCursor, mdtModule_Mvid, &guid));
    const std::array<uint8_t, 16> expectedGuid = util::MakeGuid(0x30);
    EXPECT_EQ(std::memcmp(&guid, expectedGuid.data(), sizeof(guid)), 0);
    EXPECT_NE(guidIndex1, guidIndex2);

    mdcursor_t fieldCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Field, &fieldCursor, &count));
    uint32_t flags = 0;
    ASSERT_TRUE(md_get_column_value_as_constant(fieldCursor, mdtField_Flags, &flags));
    EXPECT_EQ(flags, 0x0006u);
    uint8_t const *blob = nullptr;
    uint32_t blobLen = 0;
    ASSERT_TRUE(md_get_column_value_as_blob(fieldCursor, mdtField_Signature, &blob, &blobLen));
    ASSERT_EQ(blobLen, 4u);
    const std::vector<uint8_t> expectedBlob{1, 2, 3, 4};
    EXPECT_EQ(std::memcmp(blob, expectedBlob.data(), blobLen), 0);
}

TEST(DnmdTablesTest, MinimalDeltaForcesFourByteTableAndCodedIndexes)
{
    util::StringsHeapBuilder strings;
    const uint32_t nameOffset = strings.Add("Delta");

    util::TableStreamBuilder tableBuilder;
    tableBuilder.SetMinimalDelta(true);
    tableBuilder.AddTable(mdtid_Module, {{0, nameOffset, 0, 0, 0}});
    tableBuilder.AddTable(mdtid_TypeRef, {{0, nameOffset, nameOffset}});
    tableBuilder.AddTable(
        mdtid_TypeDef, {{0, nameOffset, nameOffset, util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 1, 1), 1, 1}});
    tableBuilder.AddTable(mdtid_Field, {{0, nameOffset, 0}});
    tableBuilder.AddTable(mdtid_MethodDef, {{0, 0, 0, nameOffset, 0, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#Strings", strings.Bytes()).AddStream("#-", tableBuilder.Build()).AddStream("#JTD", {});

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t typeDefCursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_TypeDef, &typeDefCursor, &count));
    ASSERT_EQ(count, 1u);

    mdToken extendsToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(typeDefCursor, mdtTypeDef_Extends, &extendsToken));
    EXPECT_EQ(extendsToken, util::MakeToken(mdtid_TypeRef, 1));

    mdToken fieldListToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(typeDefCursor, mdtTypeDef_FieldList, &fieldListToken));
    EXPECT_EQ(fieldListToken, util::MakeToken(mdtid_Field, 1));

    mdToken methodListToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(typeDefCursor, mdtTypeDef_MethodList, &methodListToken));
    EXPECT_EQ(methodListToken, util::MakeToken(mdtid_MethodDef, 1));
}

TEST(DnmdTablesTest, RejectsMalformedPdbStreamDuringTableInitialization)
{
    util::MetadataBuilder builder;
    builder.AddStream("#Pdb", std::vector<uint8_t>(8, 0xAA)).AddStream("#~", MakeEmptyTablesStream());

    mdhandle_t handle = nullptr;
    const std::vector<uint8_t> metadata = builder.Build();
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdTablesTest, RejectsPdbStreamWithReferencedTableBitBeyondMaximumTableCount)
{
    std::vector<uint8_t> pdbStream;
    pdbStream.insert(pdbStream.end(), 20, 0); // PDB ID
    util::AppendU32(pdbStream, 0);            // Entry point
    util::AppendU64(pdbStream, uint64_t{1} << 60);

    util::MetadataBuilder builder;
    builder.AddStream("#Pdb", pdbStream).AddStream("#~", MakeEmptyTablesStream());

    mdhandle_t handle = nullptr;
    const std::vector<uint8_t> metadata = builder.Build();
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdTablesTest, PdbReferencedRowCountsAffectTableIndexWidth)
{
    constexpr uint32_t referencedMethodRows = 0x10000; // Forces 4-byte MethodDef index.
    constexpr uint32_t methodRid = 0x12345;

    util::TableStreamBuilder::RowCounts referencedRows{};
    referencedRows[static_cast<size_t>(mdtid_MethodDef)] = referencedMethodRows;

    util::TableStreamBuilder tableBuilder;
    tableBuilder.SetReferencedRowCounts(referencedRows);
    tableBuilder.AddTable(mdtid_LocalScope, {{methodRid, 0, 0, 0, 0x11223344, 0x55667788}});

    const std::array<uint8_t, 20> pdbId{};
    const std::vector<uint8_t> pdbStream = util::BuildPdbStream(pdbId, 0, referencedRows);

    util::MetadataBuilder builder;
    builder.AddStream("#Pdb", pdbStream).AddStream("#~", tableBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_LocalScope, &cursor, &count));
    ASSERT_EQ(count, 1u);

    mdToken methodToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(cursor, mdtLocalScope_Method, &methodToken));
    EXPECT_EQ(methodToken, util::MakeToken(mdtid_MethodDef, methodRid));

    uint32_t startOffset = 0;
    ASSERT_TRUE(md_get_column_value_as_constant(cursor, mdtLocalScope_StartOffset, &startOffset));
    EXPECT_EQ(startOffset, 0x11223344u);

    uint32_t length = 0;
    ASSERT_TRUE(md_get_column_value_as_constant(cursor, mdtLocalScope_Length, &length));
    EXPECT_EQ(length, 0x55667788u);
}

TEST(DnmdTablesTest, PdbReferencedRowCountsAffectCodedIndexWidth)
{
    // HasCustomAttribute has 5 tag bits, so 2048 referenced TypeDef rows force a 4-byte coded index.
    constexpr uint32_t referencedTypeDefRows = 2048;

    util::TableStreamBuilder::RowCounts referencedRows{};
    referencedRows[static_cast<size_t>(mdtid_TypeDef)] = referencedTypeDefRows;

    util::TableStreamBuilder tableBuilder;
    tableBuilder.SetReferencedRowCounts(referencedRows);
    tableBuilder.AddTable(mdtid_CustomAttribute,
                          {{util::MakeCodedIndex(util::CodedIndex::HasCustomAttribute, 3, 1),
                            util::MakeCodedIndex(util::CodedIndex::CustomAttributeType, 2, 1), 0}});

    const std::array<uint8_t, 20> pdbId{};
    const std::vector<uint8_t> pdbStream = util::BuildPdbStream(pdbId, 0, referencedRows);

    util::MetadataBuilder builder;
    builder.AddStream("#Pdb", pdbStream).AddStream("#~", tableBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_CustomAttribute, &cursor, &count));
    ASSERT_EQ(count, 1u);

    mdToken parentToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(cursor, mdtCustomAttribute_Parent, &parentToken));
    EXPECT_EQ(parentToken, util::MakeToken(mdtid_TypeDef, 1));

    mdToken typeToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(cursor, mdtCustomAttribute_Type, &typeToken));
    EXPECT_EQ(typeToken, util::MakeToken(mdtid_MethodDef, 1));

    uint8_t const *blob = nullptr;
    uint32_t blobLen = 1;
    ASSERT_TRUE(md_get_column_value_as_blob(cursor, mdtCustomAttribute_Value, &blob, &blobLen));
    EXPECT_EQ(blobLen, 0u);
}

TEST(DnmdTablesTest, IndirectionTableTakesPrecedenceForListTargets)
{
    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Field, {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}});
    tableBuilder.AddTable(mdtid_FieldPtr, {{3}});
    tableBuilder.AddTable(mdtid_TypeDef, {{0, 0, 0, 0, 1, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#~", tableBuilder.Build());
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t typeDefCursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_TypeDef, &typeDefCursor, &count));

    mdToken fieldListToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(typeDefCursor, mdtTypeDef_FieldList, &fieldListToken));
    EXPECT_EQ(fieldListToken, util::MakeToken(mdtid_FieldPtr, 1));

    mdcursor_t fieldPtrCursor{};
    ASSERT_TRUE(md_get_column_value_as_cursor(typeDefCursor, mdtTypeDef_FieldList, &fieldPtrCursor));
    mdToken fieldToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(fieldPtrCursor, mdtFieldPtr_Field, &fieldToken));
    EXPECT_EQ(fieldToken, util::MakeToken(mdtid_Field, 3));
}

TEST(DnmdStreamsTest, StringsHeapTrailingNullPaddingIsTrimmed)
{
    util::StringsHeapBuilder strings;
    const uint32_t stringOffset = strings.Add("A");
    const uint32_t trimmedOffset = static_cast<uint32_t>(strings.Bytes().size() + 1);
    strings.AddRaw({0, 0, 0}); // Trailing padding trimmed by md_create_handle.

    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(
        mdtid_Module, {{0, 0, 0, 0, 0}, {0, stringOffset, 0, 0, 0}, {0, trimmedOffset, 0, 0, 0}, {0, 0xFFFF, 0, 0, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#Strings", strings.Bytes()).AddStream("#~", tableBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &cursor, &count));
    ASSERT_EQ(count, 4u);

    char const *name = nullptr;
    ASSERT_TRUE(md_get_column_value_as_utf8(cursor, mdtModule_Name, &name));
    EXPECT_STREQ(name, "");

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_get_column_value_as_utf8(cursor, mdtModule_Name, &name));
    EXPECT_STREQ(name, "A");

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    EXPECT_FALSE(md_get_column_value_as_utf8(cursor, mdtModule_Name, &name));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    EXPECT_FALSE(md_get_column_value_as_utf8(cursor, mdtModule_Name, &name));
}

TEST(DnmdStreamsTest, AcceptsEmptyStringsHeapStream)
{
    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Module, {{0, 0, 0, 0, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#Strings", {}).AddStream("#~", tableBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &cursor, &count));
    char const *name = nullptr;
    ASSERT_TRUE(md_get_column_value_as_utf8(cursor, mdtModule_Name, &name));
    EXPECT_STREQ(name, "");
}

TEST(DnmdStreamsTest, StringsHeapRequiresNullTerminator)
{
    util::StringsHeapBuilder strings;
    strings.AddRaw({'A', 'B'}); // No terminating null after the string.

    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Module, {{0, 1, 0, 0, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#Strings", strings.Bytes()).AddStream("#~", tableBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &cursor, &count));
    char const *name = nullptr;
    EXPECT_FALSE(md_get_column_value_as_utf8(cursor, mdtModule_Name, &name));
}

TEST(DnmdStreamsTest, AcceptsMetadataWithoutOptionalHeaps)
{
    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Module, {{0, 0, 0, 0, 0}});
    tableBuilder.AddTable(mdtid_Field, {{0, 0, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#~", tableBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t moduleCursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &moduleCursor, &count));
    char const *name = nullptr;
    ASSERT_TRUE(md_get_column_value_as_utf8(moduleCursor, mdtModule_Name, &name));
    EXPECT_STREQ(name, "");

    mdguid_t guid{};
    ASSERT_TRUE(md_get_column_value_as_guid(moduleCursor, mdtModule_Mvid, &guid));
    const mdguid_t zeroGuid{};
    EXPECT_EQ(std::memcmp(&guid, &zeroGuid, sizeof(guid)), 0);

    mdcursor_t fieldCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Field, &fieldCursor, &count));
    uint8_t const *blob = nullptr;
    uint32_t blobLen = 1;
    ASSERT_TRUE(md_get_column_value_as_blob(fieldCursor, mdtField_Signature, &blob, &blobLen));
    EXPECT_EQ(blobLen, 0u);
}

TEST(DnmdStreamsTest, BlobHeapReturnsValidAndRejectsMalformedEntries)
{
    util::BlobHeapBuilder blobs;
    const uint32_t emptyOffset = 0;
    const uint32_t validOffset = blobs.Add(std::vector<uint8_t>{1, 2, 3});
    const uint32_t overlongOffset = blobs.AddRaw({0x7F, 0xAA, 0xBB}); // Declares 127 bytes, only 2 remain.
    const uint32_t invalidPrefixOffset = blobs.AddRaw({0xFF});
    const uint32_t missingDataOffset = blobs.AddRaw({0x01}); // Declares 1 byte, no data follows.

    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Field, {{0, 0, emptyOffset},
                                        {0, 0, validOffset},
                                        {0, 0, overlongOffset},
                                        {0, 0, invalidPrefixOffset},
                                        {0, 0, missingDataOffset},
                                        {0, 0, 0xFFFF}});

    util::MetadataBuilder builder;
    builder.AddStream("#Blob", blobs.Bytes()).AddStream("#~", tableBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Field, &cursor, &count));
    ASSERT_EQ(count, 6u);

    uint8_t const *blob = nullptr;
    uint32_t blobLen = 0;
    ASSERT_TRUE(md_get_column_value_as_blob(cursor, mdtField_Signature, &blob, &blobLen));
    EXPECT_EQ(blobLen, 0u);

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_get_column_value_as_blob(cursor, mdtField_Signature, &blob, &blobLen));
    ASSERT_EQ(blobLen, 3u);
    const std::vector<uint8_t> expected{1, 2, 3};
    EXPECT_EQ(std::memcmp(blob, expected.data(), blobLen), 0);

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    EXPECT_FALSE(md_get_column_value_as_blob(cursor, mdtField_Signature, &blob, &blobLen));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    EXPECT_FALSE(md_get_column_value_as_blob(cursor, mdtField_Signature, &blob, &blobLen));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    EXPECT_FALSE(md_get_column_value_as_blob(cursor, mdtField_Signature, &blob, &blobLen));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    EXPECT_FALSE(md_get_column_value_as_blob(cursor, mdtField_Signature, &blob, &blobLen));
}

TEST(DnmdStreamsTest, GuidHeapReturnsNullAndStoredGuids)
{
    util::GuidHeapBuilder guids;
    const std::array<uint8_t, 16> firstGuid = util::MakeGuid(0x10);
    const std::array<uint8_t, 16> secondGuid = util::MakeGuid(0x20);
    const uint32_t firstIndex = guids.Add(firstGuid);
    const uint32_t secondIndex = guids.Add(secondGuid);

    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(
        mdtid_Module,
        {{0, 0, 0, 0, 0}, {0, 0, firstIndex, 0, 0}, {0, 0, secondIndex, 0, 0}, {0, 0, secondIndex + 1, 0, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#GUID", guids.Bytes()).AddStream("#~", tableBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &cursor, &count));
    ASSERT_EQ(count, 4u);

    mdguid_t guid{};
    ASSERT_TRUE(md_get_column_value_as_guid(cursor, mdtModule_Mvid, &guid));
    const mdguid_t zeroGuid{};
    EXPECT_EQ(std::memcmp(&guid, &zeroGuid, sizeof(guid)), 0);

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_get_column_value_as_guid(cursor, mdtModule_Mvid, &guid));
    EXPECT_EQ(std::memcmp(&guid, firstGuid.data(), sizeof(guid)), 0);

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_get_column_value_as_guid(cursor, mdtModule_Mvid, &guid));
    EXPECT_EQ(std::memcmp(&guid, secondGuid.data(), sizeof(guid)), 0);

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    EXPECT_FALSE(md_get_column_value_as_guid(cursor, mdtModule_Mvid, &guid));
}

TEST(DnmdColumnAccessTest, ReadsConstantColumnsOfBothWidths)
{
    const CoreFixture fixture = MakeCoreFixture();
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(fixture.metadata));

    mdcursor_t moduleCursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &moduleCursor, &count));
    uint32_t generation = 0;
    ASSERT_TRUE(md_get_column_value_as_constant(moduleCursor, mdtModule_Generation, &generation));
    EXPECT_EQ(generation, 0x0012u);

    mdcursor_t fieldCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Field, &fieldCursor, &count));
    uint32_t flags = 0;
    ASSERT_TRUE(md_get_column_value_as_constant(fieldCursor, mdtField_Flags, &flags));
    EXPECT_EQ(flags, 0x0011u);

    mdcursor_t typeDefCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_TypeDef, &typeDefCursor, &count));
    uint32_t typeFlags = 0;
    ASSERT_TRUE(md_get_column_value_as_constant(typeDefCursor, mdtTypeDef_Flags, &typeFlags));
    EXPECT_EQ(typeFlags, 0xAABBCCDDu);

    mdcursor_t methodCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDef, &methodCursor, &count));
    uint32_t rva = 0;
    ASSERT_TRUE(md_get_column_value_as_constant(methodCursor, mdtMethodDef_Rva, &rva));
    EXPECT_EQ(rva, 0x11111111u);
}

TEST(DnmdColumnAccessTest, ReadsStringBlobAndGuidColumns)
{
    const CoreFixture fixture = MakeCoreFixture();
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(fixture.metadata));

    mdcursor_t moduleCursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &moduleCursor, &count));

    char const *name = nullptr;
    ASSERT_TRUE(md_get_column_value_as_utf8(moduleCursor, mdtModule_Name, &name));
    EXPECT_STREQ(name, "Module");

    mdguid_t guid{};
    ASSERT_TRUE(md_get_column_value_as_guid(moduleCursor, mdtModule_Mvid, &guid));
    const std::array<uint8_t, 16> expectedGuid1 = util::MakeGuid(0x40);
    EXPECT_EQ(std::memcmp(&guid, expectedGuid1.data(), sizeof(guid)), 0);

    mdguid_t encGuid{};
    ASSERT_TRUE(md_get_column_value_as_guid(moduleCursor, mdtModule_EncBaseId, &encGuid));
    const std::array<uint8_t, 16> expectedGuid2 = util::MakeGuid(0x50);
    EXPECT_EQ(std::memcmp(&encGuid, expectedGuid2.data(), sizeof(encGuid)), 0);

    mdcursor_t fieldCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Field, &fieldCursor, &count));

    char const *fieldName = nullptr;
    ASSERT_TRUE(md_get_column_value_as_utf8(fieldCursor, mdtField_Name, &fieldName));
    EXPECT_STREQ(fieldName, "Field");

    uint8_t const *blob = nullptr;
    uint32_t blobLen = 0;
    ASSERT_TRUE(md_get_column_value_as_blob(fieldCursor, mdtField_Signature, &blob, &blobLen));
    ASSERT_EQ(blobLen, 2u);
    const std::vector<uint8_t> expectedBlob{0x11, 0x22};
    EXPECT_EQ(std::memcmp(blob, expectedBlob.data(), blobLen), 0);

    ASSERT_TRUE(md_cursor_move(&fieldCursor, 1));
    ASSERT_TRUE(md_get_column_value_as_blob(fieldCursor, mdtField_Signature, &blob, &blobLen));
    EXPECT_EQ(blobLen, 0u);
}

TEST(DnmdColumnAccessTest, GettersRejectColumnsOfOtherKinds)
{
    const CoreFixture fixture = MakeCoreFixture();
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(fixture.metadata));

    mdcursor_t moduleCursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &moduleCursor, &count));

    uint32_t constant = 0;
    EXPECT_FALSE(md_get_column_value_as_constant(moduleCursor, mdtModule_Name, &constant));
    mdToken tk = 0;
    EXPECT_FALSE(md_get_column_value_as_token(moduleCursor, mdtModule_Generation, &tk));
    mdcursor_t target{};
    EXPECT_FALSE(md_get_column_value_as_cursor(moduleCursor, mdtModule_Generation, &target));
    uint8_t const *blob = nullptr;
    uint32_t blobLen = 0;
    EXPECT_FALSE(md_get_column_value_as_blob(moduleCursor, mdtModule_Generation, &blob, &blobLen));
    mdguid_t guid{};
    EXPECT_FALSE(md_get_column_value_as_guid(moduleCursor, mdtModule_Generation, &guid));
    char const *str = nullptr;
    EXPECT_FALSE(md_get_column_value_as_utf8(moduleCursor, mdtModule_Generation, &str));

    mdcursor_t fieldCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Field, &fieldCursor, &count));
    EXPECT_FALSE(md_get_column_value_as_blob(fieldCursor, mdtField_Flags, &blob, &blobLen));
    EXPECT_FALSE(md_get_column_value_as_utf8(fieldCursor, mdtField_Signature, &str));
}

TEST(DnmdColumnAccessTest, ReadsTableAndCodedIndexColumnsAsTokens)
{
    const CoreFixture fixture = MakeCoreFixture();
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(fixture.metadata));

    mdcursor_t typeRefCursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_TypeRef, &typeRefCursor, &count));
    mdToken resolutionScope = 0;
    ASSERT_TRUE(md_get_column_value_as_token(typeRefCursor, mdtTypeRef_ResolutionScope, &resolutionScope));
    EXPECT_EQ(resolutionScope, util::MakeToken(mdtid_Module, 1));

    mdcursor_t typeDefCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_TypeDef, &typeDefCursor, &count));
    mdToken extendsToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(typeDefCursor, mdtTypeDef_Extends, &extendsToken));
    EXPECT_EQ(extendsToken, util::MakeToken(mdtid_TypeRef, 1));

    mdToken fieldListToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(typeDefCursor, mdtTypeDef_FieldList, &fieldListToken));
    EXPECT_EQ(fieldListToken, util::MakeToken(mdtid_Field, 1));

    ASSERT_TRUE(md_cursor_move(&typeDefCursor, 1));
    mdToken nullExtendsToken = 1;
    ASSERT_TRUE(md_get_column_value_as_token(typeDefCursor, mdtTypeDef_Extends, &nullExtendsToken));
    EXPECT_EQ(nullExtendsToken, util::MakeToken(mdtid_TypeDef, 0));
}

TEST(DnmdColumnAccessTest, CodedIndexWithUnusedTagIsRejected)
{
    util::BlobHeapBuilder blobs;
    const uint32_t blobOffset = blobs.Add(std::vector<uint8_t>{0x01});

    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(
        mdtid_CustomAttribute,
        {{util::MakeCodedIndex(util::CodedIndex::HasCustomAttribute, 3, 1), 0, blobOffset}, {0, 7, blobOffset}});

    util::MetadataBuilder builder;
    builder.AddStream("#Blob", blobs.Bytes()).AddStream("#~", tableBuilder.Build());
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_CustomAttribute, &cursor, &count));
    ASSERT_EQ(count, 2u);

    mdToken tk = 0;
    EXPECT_FALSE(md_get_column_value_as_token(cursor, mdtCustomAttribute_Type, &tk));
    mdcursor_t target{};
    EXPECT_FALSE(md_get_column_value_as_cursor(cursor, mdtCustomAttribute_Type, &target));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    EXPECT_FALSE(md_get_column_value_as_token(cursor, mdtCustomAttribute_Type, &tk));
    EXPECT_FALSE(md_get_column_value_as_cursor(cursor, mdtCustomAttribute_Type, &target));
}

TEST(DnmdColumnAccessTest, ReadsIndexColumnAsCursorAndHandlesNullAndEndRows)
{
    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Field, {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}});
    tableBuilder.AddTable(mdtid_TypeDef, {{0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 5, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#~", tableBuilder.Build());
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_TypeDef, &cursor, &count));
    ASSERT_EQ(count, 2u);

    mdcursor_t nullTarget{};
    ASSERT_TRUE(md_get_column_value_as_cursor(cursor, mdtTypeDef_FieldList, &nullTarget));
    mdToken nullToken = 1;
    ASSERT_TRUE(md_cursor_to_token(nullTarget, &nullToken));
    EXPECT_EQ(nullToken, util::MakeToken(mdtid_Field, 0));
    EXPECT_EQ(md_extract_handle_from_cursor(nullTarget), instance.Handle());

    uint32_t constant = 0;
    EXPECT_FALSE(md_get_column_value_as_constant(nullTarget, mdtField_Flags, &constant));

    // The row after the last row of the TypeDef table has FieldList = Field.row_count + 1, the end cursor.
    mdcursor_t secondRow = cursor;
    ASSERT_TRUE(md_cursor_move(&secondRow, 1));
    mdcursor_t endTarget{};
    ASSERT_TRUE(md_get_column_value_as_cursor(secondRow, mdtTypeDef_FieldList, &endTarget));
    mdToken endToken = 1;
    ASSERT_TRUE(md_cursor_to_token(endTarget, &endToken));
    EXPECT_EQ(endToken, util::MakeToken(mdtid_Field, 5));
    EXPECT_FALSE(md_get_column_value_as_constant(endTarget, mdtField_Flags, &constant));
    EXPECT_FALSE(md_cursor_move(&endTarget, 1));
}

TEST(DnmdColumnAccessTest, CursorToMissingTableIsAllowedForNullAndFirstRowOnly)
{
    // TypeSpec (tag 2) is not present in the table stream, so its table has zero rows.
    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_TypeDef, {{0, 0, 0, util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 2, 0), 0, 0},
                                          {0, 0, 0, util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 2, 1), 0, 0},
                                          {0, 0, 0, util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 2, 2), 0, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#~", tableBuilder.Build());
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_TypeDef, &cursor, &count));

    mdcursor_t target{};
    ASSERT_TRUE(md_get_column_value_as_cursor(cursor, mdtTypeDef_Extends, &target));
    mdToken token = 0;
    ASSERT_TRUE(md_cursor_to_token(target, &token));
    EXPECT_EQ(token, util::MakeToken(mdtid_TypeSpec, 0));
    EXPECT_EQ(md_extract_handle_from_cursor(target), nullptr);

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_get_column_value_as_cursor(cursor, mdtTypeDef_Extends, &target));
    ASSERT_TRUE(md_cursor_to_token(target, &token));
    EXPECT_EQ(token, util::MakeToken(mdtid_TypeSpec, 1));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    EXPECT_FALSE(md_get_column_value_as_cursor(cursor, mdtTypeDef_Extends, &target));
}

TEST(DnmdColumnAccessTest, GetterOnNullTableCursorIsRejected)
{
    const CoreFixture fixture = MakeCoreFixture();
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(fixture.metadata));

    const mdcursor_t nullCursor{};
    uint32_t constant = 0;
    EXPECT_FALSE(md_get_column_value_as_constant(nullCursor, mdtModule_Generation, &constant));
    mdToken token = 0;
    EXPECT_FALSE(md_get_column_value_as_token(nullCursor, mdtModule_Name, &token));
    mdcursor_t target{};
    EXPECT_FALSE(md_get_column_value_as_cursor(nullCursor, mdtModule_Name, &target));
    char const *str = nullptr;
    EXPECT_FALSE(md_get_column_value_as_utf8(nullCursor, mdtModule_Name, &str));

    mdToken nilToken = 1;
    ASSERT_TRUE(md_cursor_to_token(nullCursor, &nilToken));
    EXPECT_EQ(nilToken, 0u);
    EXPECT_EQ(md_extract_handle_from_cursor(nullCursor), nullptr);
}

TEST(DnmdColumnAccessTest, RejectsOutOfRangeRidInIndexColumns)
{
    constexpr uint32_t maxRid = 0x00FFFFFF;
    constexpr uint32_t tooLargeRid = 0x01000000;

    util::TableStreamBuilder tableBuilder;
    tableBuilder.SetMinimalDelta(true);
    tableBuilder.AddTable(
        mdtid_TypeDef, {{0, 0, 0, util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 1, tooLargeRid), tooLargeRid, 0},
                        {0, 0, 0, util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 1, maxRid), maxRid, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#-", tableBuilder.Build()).AddStream("#JTD", {});
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_TypeDef, &cursor, &count));
    ASSERT_EQ(count, 2u);

    mdToken token = 0;
    mdcursor_t target{};
    EXPECT_FALSE(md_get_column_value_as_token(cursor, mdtTypeDef_Extends, &token));
    EXPECT_FALSE(md_get_column_value_as_cursor(cursor, mdtTypeDef_Extends, &target));
    EXPECT_FALSE(md_get_column_value_as_token(cursor, mdtTypeDef_FieldList, &token));
    EXPECT_FALSE(md_get_column_value_as_cursor(cursor, mdtTypeDef_FieldList, &target));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_get_column_value_as_token(cursor, mdtTypeDef_Extends, &token));
    EXPECT_EQ(token, util::MakeToken(mdtid_TypeRef, maxRid));
    ASSERT_TRUE(md_get_column_value_as_token(cursor, mdtTypeDef_FieldList, &token));
    EXPECT_EQ(token, util::MakeToken(mdtid_Field, maxRid));
    EXPECT_FALSE(md_get_column_value_as_cursor(cursor, mdtTypeDef_Extends, &target));
}

TEST(DnmdRangeTest, ReturnsTypedefFieldAndMethodListRanges)
{
    const CoreFixture fixture = MakeCoreFixture();
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(fixture.metadata));

    mdcursor_t typeDefCursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_TypeDef, &typeDefCursor, &count));
    ASSERT_EQ(count, 2u);

    mdcursor_t rangeCursor{};
    uint32_t rangeCount = 0;
    ASSERT_TRUE(md_get_column_value_as_range(typeDefCursor, mdtTypeDef_FieldList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 2u);
    mdToken rangeToken = 0;
    ASSERT_TRUE(md_cursor_to_token(rangeCursor, &rangeToken));
    EXPECT_EQ(rangeToken, util::MakeToken(mdtid_Field, 1));

    ASSERT_TRUE(md_get_column_value_as_range(typeDefCursor, mdtTypeDef_MethodList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 2u);
    ASSERT_TRUE(md_cursor_to_token(rangeCursor, &rangeToken));
    EXPECT_EQ(rangeToken, util::MakeToken(mdtid_MethodDef, 1));

    ASSERT_TRUE(md_cursor_move(&typeDefCursor, 1));
    ASSERT_TRUE(md_get_column_value_as_range(typeDefCursor, mdtTypeDef_FieldList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 2u);
    ASSERT_TRUE(md_cursor_to_token(rangeCursor, &rangeToken));
    EXPECT_EQ(rangeToken, util::MakeToken(mdtid_Field, 3));

    ASSERT_TRUE(md_get_column_value_as_range(typeDefCursor, mdtTypeDef_MethodList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 2u);
    ASSERT_TRUE(md_cursor_to_token(rangeCursor, &rangeToken));
    EXPECT_EQ(rangeToken, util::MakeToken(mdtid_MethodDef, 3));

    // A non-index column cannot form a range.
    EXPECT_FALSE(md_get_column_value_as_range(typeDefCursor, mdtTypeDef_Flags, &rangeCursor, &rangeCount));
    EXPECT_FALSE(md_get_column_value_as_range(typeDefCursor, mdtTypeDef_FieldList, nullptr, &rangeCount));
    EXPECT_FALSE(md_get_column_value_as_range(typeDefCursor, mdtTypeDef_FieldList, &rangeCursor, nullptr));
}

TEST(DnmdRangeTest, SkipsNullEntriesAndHandlesEndOfTable)
{
    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Field, {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}});
    tableBuilder.AddTable(mdtid_TypeDef,
                          {{0, 0, 0, 0, 1, 0}, {0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 3, 0}, {0, 0, 0, 0, 0, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#~", tableBuilder.Build());
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_TypeDef, &cursor, &count));
    ASSERT_EQ(count, 4u);

    mdcursor_t rangeCursor{};
    uint32_t rangeCount = 0;

    ASSERT_TRUE(md_get_column_value_as_range(cursor, mdtTypeDef_FieldList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 2u);
    mdToken token = 0;
    ASSERT_TRUE(md_cursor_to_token(rangeCursor, &token));
    EXPECT_EQ(token, util::MakeToken(mdtid_Field, 1));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_get_column_value_as_range(cursor, mdtTypeDef_FieldList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 0u);
    ASSERT_TRUE(md_cursor_to_token(rangeCursor, &token));
    EXPECT_EQ(token, util::MakeToken(mdtid_Field, 0));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_get_column_value_as_range(cursor, mdtTypeDef_FieldList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 2u);
    ASSERT_TRUE(md_cursor_to_token(rangeCursor, &token));
    EXPECT_EQ(token, util::MakeToken(mdtid_Field, 3));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_get_column_value_as_range(cursor, mdtTypeDef_FieldList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 0u);
}

TEST(DnmdRangeTest, NextRowWithInvalidIndexFailsRange)
{
    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Field, {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}});
    tableBuilder.AddTable(mdtid_TypeDef, {{0, 0, 0, 0, 1, 0}, {0, 0, 0, 0, 100, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#~", tableBuilder.Build());
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_TypeDef, &cursor, &count));

    mdcursor_t rangeCursor{};
    uint32_t rangeCount = 0;
    EXPECT_FALSE(md_get_column_value_as_range(cursor, mdtTypeDef_FieldList, &rangeCursor, &rangeCount));
}

TEST(DnmdCursorTest, CreateCursorValidatesArgumentsAndTableRows)
{
    const CoreFixture fixture = MakeCoreFixture();
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(fixture.metadata));

    mdcursor_t cursor{};
    uint32_t count = 0;
    EXPECT_FALSE(md_create_cursor(nullptr, mdtid_Module, &cursor, &count));
    EXPECT_FALSE(md_create_cursor(instance.Handle(), mdtid_Module, nullptr, &count));
    EXPECT_FALSE(md_create_cursor(instance.Handle(), mdtid_Module, &cursor, nullptr));
    EXPECT_FALSE(md_create_cursor(instance.Handle(), mdtid_TypeSpec, &cursor, &count));
    EXPECT_FALSE(md_create_cursor(instance.Handle(), mdtid_End, &cursor, &count));
    EXPECT_FALSE(md_create_cursor(instance.Handle(), static_cast<mdtable_id_t>(63), &cursor, &count));

    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &cursor, &count));
    EXPECT_EQ(count, 1u);
}

TEST(DnmdCursorTest, TokenToCursorValidatesTokenAndRows)
{
    const CoreFixture fixture = MakeCoreFixture();
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(fixture.metadata));

    mdcursor_t cursor{};
    EXPECT_FALSE(md_token_to_cursor(nullptr, util::MakeToken(mdtid_Module, 1), &cursor));
    EXPECT_FALSE(md_token_to_cursor(instance.Handle(), util::MakeToken(mdtid_Module, 1), nullptr));
    EXPECT_FALSE(md_token_to_cursor(instance.Handle(), util::MakeToken(mdtid_Module, 0), &cursor));
    EXPECT_FALSE(md_token_to_cursor(instance.Handle(), util::MakeToken(mdtid_Module, 2), &cursor));
    EXPECT_FALSE(md_token_to_cursor(instance.Handle(), util::MakeToken(mdtid_End, 1), &cursor));
    EXPECT_FALSE(md_token_to_cursor(instance.Handle(), util::MakeToken(mdtid_TypeSpec, 1), &cursor));

    ASSERT_TRUE(md_token_to_cursor(instance.Handle(), util::MakeToken(mdtid_Module, 1), &cursor));
    mdToken token = 0;
    ASSERT_TRUE(md_cursor_to_token(cursor, &token));
    EXPECT_EQ(token, util::MakeToken(mdtid_Module, 1));
}

TEST(DnmdCursorTest, CursorMoveWalksRowsIncludingEndCursor)
{
    const CoreFixture fixture = MakeCoreFixture();
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(fixture.metadata));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &cursor, &count));

    ASSERT_TRUE(md_cursor_move(&cursor, 0));
    mdToken token = 0;
    ASSERT_TRUE(md_cursor_to_token(cursor, &token));
    EXPECT_EQ(token, util::MakeToken(mdtid_Module, 1));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_cursor_to_token(cursor, &token));
    EXPECT_EQ(token, util::MakeToken(mdtid_Module, 2));

    EXPECT_FALSE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_cursor_move(&cursor, -1));
    ASSERT_TRUE(md_cursor_to_token(cursor, &token));
    EXPECT_EQ(token, util::MakeToken(mdtid_Module, 1));

    EXPECT_FALSE(md_cursor_move(&cursor, -1));
    EXPECT_FALSE(md_cursor_move(&cursor, -100));

    mdcursor_t nullCursor{};
    EXPECT_FALSE(md_cursor_move(&nullCursor, 1));
    EXPECT_FALSE(md_cursor_move(nullptr, 1));
}

TEST(DnmdCursorTest, ExtractHandleFromCursor)
{
    const CoreFixture fixture = MakeCoreFixture();
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(fixture.metadata));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDef, &cursor, &count));
    EXPECT_EQ(md_extract_handle_from_cursor(cursor), instance.Handle());
}

TEST(DnmdTablesTest, EveryMetadataTableInitializesAndExposesItsColumns)
{
    util::TableStreamBuilder tableBuilder;
    std::vector<mdtable_id_t> tableIds;
    for (size_t i = 0; i < util::maxTableCount; ++i)
    {
        const auto id = static_cast<mdtable_id_t>(i);
        const std::vector<util::ColumnSpec> &columns = util::GetTableColumns(id);
        if (columns.empty())
        {
            continue;
        }
        util::TableStreamBuilder::Rows rows(1, util::TableStreamBuilder::Row(columns.size(), 0));
        tableBuilder.AddTable(id, std::move(rows));
        tableIds.push_back(id);
    }
    ASSERT_FALSE(tableIds.empty());

    util::MetadataBuilder builder;
    builder.AddStream("#~", tableBuilder.Build());
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    for (const mdtable_id_t id : tableIds)
    {
        mdcursor_t cursor{};
        uint32_t count = 0;
        ASSERT_TRUE(md_create_cursor(instance.Handle(), id, &cursor, &count)) << "table " << static_cast<int>(id);
        EXPECT_EQ(count, 1u);
        mdToken token = 0;
        ASSERT_TRUE(md_cursor_to_token(cursor, &token));
        EXPECT_EQ(token, util::MakeToken(id, 1));

        const std::vector<util::ColumnSpec> &columns = util::GetTableColumns(id);
        for (size_t c = 0; c < columns.size(); ++c)
        {
            const auto col = static_cast<col_index_t>(c);
            switch (columns[c].kind)
            {
                case util::ColumnKind::Constant2:
                case util::ColumnKind::Constant4:
                {
                    uint32_t value = 1;
                    ASSERT_TRUE(md_get_column_value_as_constant(cursor, col, &value));
                    EXPECT_EQ(value, 0u);
                    break;
                }
                case util::ColumnKind::StringIndex:
                {
                    char const *str = nullptr;
                    ASSERT_TRUE(md_get_column_value_as_utf8(cursor, col, &str));
                    ASSERT_NE(str, nullptr);
                    EXPECT_EQ(str[0], '\0');
                    break;
                }
                case util::ColumnKind::GuidIndex:
                {
                    mdguid_t guid{};
                    ASSERT_TRUE(md_get_column_value_as_guid(cursor, col, &guid));
                    const mdguid_t zeroGuid{};
                    EXPECT_EQ(std::memcmp(&guid, &zeroGuid, sizeof(guid)), 0);
                    break;
                }
                case util::ColumnKind::BlobIndex:
                {
                    uint8_t const *blob = nullptr;
                    uint32_t blobLen = 1;
                    ASSERT_TRUE(md_get_column_value_as_blob(cursor, col, &blob, &blobLen));
                    EXPECT_EQ(blobLen, 0u);
                    break;
                }
                case util::ColumnKind::TableIndex:
                case util::ColumnKind::CodedIndex:
                {
                    mdToken columnToken = 0;
                    const bool expectSuccess =
                        !(columns[c].kind == util::ColumnKind::CodedIndex &&
                          columns[c].reference == static_cast<uint8_t>(util::CodedIndex::CustomAttributeType));
                    EXPECT_EQ(md_get_column_value_as_token(cursor, col, &columnToken), expectSuccess)
                        << "table " << static_cast<int>(id) << " column " << c;
                    break;
                }
            }
        }
    }
}

} // unnamed namespace
