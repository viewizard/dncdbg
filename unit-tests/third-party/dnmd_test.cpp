// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The tests cover the read-only metadata API declared in dnmd.h: handle creation, the tables and
// heaps streams, cursor movement and column access. Every metadata image is assembled in memory
// from the ECMA-335 definitions, so the tests do not depend on precompiled fixtures.

#include "unit-tests/third-party/dnmd_test_util.h"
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

// -----------------------------------------------------------------------------
// Metadata images used by the tests
// -----------------------------------------------------------------------------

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

// Size of an empty tables stream: the 4-byte reserved field, the major and minor version, the heap
// sizes and the second reserved byte, followed by the 8-byte valid table mask and the 8-byte
// sorted table mask.
constexpr size_t emptyTablesStreamSize = 24;

// Bit of the Module table in the valid table mask of the tables stream header.
constexpr uint64_t moduleTableBit = uint64_t{1} << static_cast<unsigned>(mdtid_Module);

// Bit of the TypeRef table in the valid table mask of the tables stream header.
constexpr uint64_t typeRefTableBit = uint64_t{1} << static_cast<unsigned>(mdtid_TypeRef);

// Table bit above mdtid_End, which has no column layout.
constexpr uint64_t tableBitBeyondMaxTableCount = uint64_t{1} << 60;

// Values stored in the CoreFixture rows and heaps. Every value is distinct, so a test that reads
// the wrong row or column gets a different result.
constexpr uint32_t moduleGeneration = 0x0012;
constexpr uint32_t typeDefFlagsFirstRow = 0xAABBCCDD;
constexpr uint32_t typeDefFlagsSecondRow = 0x11223344;
constexpr uint32_t methodRva = 0x11111111;
constexpr uint32_t fieldFlagsFirstRow = 0x0011;
constexpr uint32_t fieldFlagsSecondRow = 0x0022;
constexpr uint32_t fieldFlagsThirdRow = 0x0033;
constexpr uint32_t fieldFlagsFourthRow = 0x0044;
constexpr uint8_t mvidSeed = 0x40;
constexpr uint8_t encBaseIdSeed = 0x50;

struct CoreFixture
{
    std::vector<uint8_t> metadata;
    uint32_t moduleNameOffset = 0;
    uint32_t typeRefNameOffset = 0;
    uint32_t typeDefNameOffset = 0;
    uint32_t namespaceOffset = 0;
    uint32_t fieldNameOffset = 0;
    uint32_t methodNameOffset = 0;
    uint32_t blobOffsetFirst = 0;
    uint32_t blobOffsetSecond = 0;
    uint32_t mvidGuidIndex = 0;
    uint32_t encBaseIdGuidIndex = 0;
};

// Builds an image with a Module, a TypeRef, two TypeDef, four Field, four MethodDef and three Param
// rows. The list columns of the TypeDef and MethodDef rows point into the Field, MethodDef and Param
// tables, so the range tests can walk the lists.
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

    // The blob payloads are not valid signatures: only the blob offsets and lengths matter here.
    const std::vector<uint8_t> blobFirst{0x11, 0x22};
    const std::vector<uint8_t> blobSecond{0x33};

    util::BlobHeapBuilder blobs;
    fixture.blobOffsetFirst = blobs.Add(blobFirst);
    fixture.blobOffsetSecond = blobs.Add(blobSecond);

    util::GuidHeapBuilder guids;
    fixture.mvidGuidIndex = guids.Add(util::MakeGuid(mvidSeed));
    fixture.encBaseIdGuidIndex = guids.Add(util::MakeGuid(encBaseIdSeed));

    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Module, {{moduleGeneration, fixture.moduleNameOffset, fixture.mvidGuidIndex, 0,
                                          fixture.encBaseIdGuidIndex}});
    tableBuilder.AddTable(mdtid_TypeRef, {{util::MakeCodedIndex(util::CodedIndex::ResolutionScope, 0, 1),
                                           fixture.typeRefNameOffset, fixture.namespaceOffset}});
    tableBuilder.AddTable(mdtid_TypeDef,
                          {{typeDefFlagsFirstRow, fixture.typeDefNameOffset, fixture.namespaceOffset,
                            util::MakeCodedIndex(util::CodedIndex::TypeDefOrRef, 1, 1), 1, 1},
                           {typeDefFlagsSecondRow, fixture.typeDefNameOffset, fixture.namespaceOffset, 0, 3, 3}});
    tableBuilder.AddTable(mdtid_Field, {{fieldFlagsFirstRow, fixture.fieldNameOffset, fixture.blobOffsetFirst},
                                        {fieldFlagsSecondRow, fixture.fieldNameOffset, 0},
                                        {fieldFlagsThirdRow, fixture.fieldNameOffset, fixture.blobOffsetSecond},
                                        {fieldFlagsFourthRow, fixture.fieldNameOffset, 0}});
    tableBuilder.AddTable(mdtid_MethodDef,
                          {{methodRva, 0x0001, 0x0002, fixture.methodNameOffset, fixture.blobOffsetFirst, 1},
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

// -----------------------------------------------------------------------------
// Handle creation
// -----------------------------------------------------------------------------

TEST(DnmdCreateHandleTest, RejectsNullDataAndHandle)
{
    constexpr size_t nonZeroDataLength = 10;

    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(nullptr, 0, &handle));
    EXPECT_EQ(handle, nullptr);
    EXPECT_FALSE(md_create_handle(nullptr, nonZeroDataLength, &handle));

    const std::vector<uint8_t> metadata = MakeMinimalMetadata();
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), nullptr));
}

TEST(DnmdCreateHandleTest, RejectsInvalidSignature)
{
    constexpr uint32_t invalidSignature = 0x12345678;

    util::MetadataBuilder builder;
    builder.SetSignature(invalidSignature).AddStream("#~", MakeEmptyTablesStream());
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

    // Destroying a null handle is a no-op.
    md_destroy_handle(nullptr);
}

TEST(DnmdCreateHandleTest, RejectsMetadataWithoutTablesStream)
{
    const util::MetadataBuilder builder;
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
    ASSERT_GT(metadata.size(), 1U);

    for (size_t length = 0; length < metadata.size(); ++length)
    {
        mdhandle_t handle = nullptr;
        EXPECT_FALSE(md_create_handle(metadata.data(), length, &handle)) << "length " << length;
        EXPECT_EQ(handle, nullptr) << "length " << length;
        md_destroy_handle(handle);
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
    constexpr uint32_t versionLengthPastEnd = 1024;

    util::MetadataBuilder builder;
    builder.SetVersionLengthOverride(versionLengthPastEnd).AddStream("#~", MakeEmptyTablesStream());
    const std::vector<uint8_t> metadata = builder.Build();

    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdCreateHandleTest, RejectsMissingStreamNameTerminator)
{
    // The stream offset and size are valid; only the missing name terminator makes the header invalid.
    std::vector<uint8_t> metadata;
    util::AppendMetadataRoot(metadata, 0, 1, util::DefaultVersionBytes(),
                             static_cast<uint32_t>(util::DefaultVersionBytes().size()));
    util::AppendU32(metadata, 0);
    util::AppendU32(metadata, 0);
    util::AppendString(metadata, "#~#");

    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdCreateHandleTest, RejectsStreamOffsetPastEnd)
{
    constexpr uint32_t streamOffsetPastEnd = 0xFFFF;

    const std::vector<uint8_t> metadata = MakeMetadataWithSingleStreamHeader("#~", streamOffsetPastEnd, 0);

    mdhandle_t handle = nullptr;
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdCreateHandleTest, RejectsStreamSizePastEnd)
{
    // The stream starts right after its header, so the single byte of the stream is past the end.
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
    // Stream names are matched in full, so a name that only starts like a known one is rejected.
    const std::array<std::string_view, 7> prefixes{"#", "#S", "#St", "#B", "#G", "#P", "#J"};

    for (const std::string_view prefix : prefixes)
    {
        util::MetadataBuilder builder;
        builder.AddStream("#~", MakeEmptyTablesStream());
        builder.AddStream(prefix, {});
        const std::vector<uint8_t> metadata = builder.Build();

        mdhandle_t handle = nullptr;
        EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle)) << "prefix " << prefix;
        md_destroy_handle(handle);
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
    const util::TableStreamBuilder::RowCounts referencedRows{};
    const std::vector<uint8_t> pdbStream =
        util::BuildPdbStream(util::MakePdbId(), util::MakeToken(mdtid_MethodDef, 1), referencedRows);

    util::GuidHeapBuilder guids;
    guids.Add(util::MakeGuid(mvidSeed));

    util::MetadataBuilder builder;
    builder.AddStream("#Strings", std::vector<uint8_t>{0})
        .AddStream("#Blob", std::vector<uint8_t>{0})
        .AddStream("#GUID", guids.Bytes())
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
    // The #JTD marker requires the tables to be stored in the uncompressed #- stream.
    util::MetadataBuilder builder;
    builder.AddStream("#~", MakeEmptyTablesStream()).AddStream("#JTD", {});

    mdhandle_t handle = nullptr;
    const std::vector<uint8_t> metadata = builder.Build();
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

// -----------------------------------------------------------------------------
// Tables stream
// -----------------------------------------------------------------------------

TEST(DnmdTablesTest, RejectsEveryTruncatedTablesStreamHeader)
{
    const std::vector<uint8_t> tablesStream = MakeEmptyTablesStream();
    ASSERT_EQ(tablesStream.size(), emptyTablesStreamSize);

    for (size_t length = 0; length < tablesStream.size(); ++length)
    {
        util::MetadataBuilder builder;
        builder.AddStream("#~", std::vector<uint8_t>(tablesStream.data(), tablesStream.data() + length));
        mdhandle_t handle = nullptr;
        const std::vector<uint8_t> metadata = builder.Build();
        EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle)) << "length " << length;
        md_destroy_handle(handle);
    }
}

TEST(DnmdTablesTest, RejectsEveryTruncatedPrefixOfTableRows)
{
    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Module, {{0, 0, 0, 0, 0}});
    const std::vector<uint8_t> tablesStream = tableBuilder.Build();
    ASSERT_GT(tablesStream.size(), emptyTablesStreamSize);

    for (size_t length = 0; length < tablesStream.size(); ++length)
    {
        util::MetadataBuilder builder;
        builder.AddStream("#~", std::vector<uint8_t>(tablesStream.data(), tablesStream.data() + length));
        mdhandle_t handle = nullptr;
        const std::vector<uint8_t> metadata = builder.Build();
        EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle)) << "length " << length;
        md_destroy_handle(handle);
    }
}

TEST(DnmdTablesTest, RejectsValidTableWithZeroRowCount)
{
    std::vector<uint8_t> stream;
    util::AppendTablesStreamHeader(stream, 0, moduleTableBit);
    util::AppendU32(stream, 0); // Module row count of 0 for a valid table bit.

    util::MetadataBuilder builder;
    builder.AddStream("#~", stream);
    mdhandle_t handle = nullptr;
    const std::vector<uint8_t> metadata = builder.Build();
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdTablesTest, RejectsRowSizeMultiplicationOverflow)
{
    // A Module row is 10 bytes wide with small heap indexes. Multiplying 10 by 0xCCCCCCCD wraps to 2
    // in 32-bit size_t arithmetic, so an unchecked implementation would accept a 2-byte row section.
    constexpr uint32_t wrappedRowCount = 0xCCCCCCCDU;

    std::vector<uint8_t> stream;
    util::AppendTablesStreamHeader(stream, 0, moduleTableBit);
    util::AppendU32(stream, wrappedRowCount);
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
    // Table id 0x2D is reserved: the Portable PDB tables start at the Document table (0x30).
    constexpr unsigned reservedTableId = 0x2D;

    std::vector<uint8_t> stream;
    util::AppendTablesStreamHeader(stream, 0, uint64_t{1} << reservedTableId);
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
    util::AppendTablesStreamHeader(stream, 0, tableBitBeyondMaxTableCount);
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
    util::AppendTablesStreamHeader(stream, 0, moduleTableBit | typeRefTableBit);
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
    util::AppendTablesStreamHeader(stream, util::heapSizeExtraData, 0);

    util::MetadataBuilder builder;
    builder.AddStream("#~", stream);
    mdhandle_t handle = nullptr;
    const std::vector<uint8_t> metadata = builder.Build();
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdTablesTest, AcceptsExtraDataBeforeTableRows)
{
    // The 0x40 heap size flag adds a 4-byte value between the row counts and the table rows.
    constexpr uint32_t moduleGenerationValue = 7;

    util::StringsHeapBuilder strings;
    const uint32_t nameOffset = strings.Add("Extra");

    util::TableStreamBuilder tableBuilder;
    tableBuilder.SetHeapSizes(util::heapSizeExtraData);
    tableBuilder.AddTable(mdtid_Module, {{moduleGenerationValue, nameOffset, 0, 0, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#Strings", strings.Bytes()).AddStream("#~", tableBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &cursor, &count));
    EXPECT_EQ(count, 1U);

    uint32_t generation = 0;
    ASSERT_TRUE(md_get_column_value_as_constant(cursor, mdtModule_Generation, &generation));
    EXPECT_EQ(generation, moduleGenerationValue);

    char const *pName = nullptr;
    ASSERT_TRUE(md_get_column_value_as_utf8(cursor, mdtModule_Name, &pName));
    EXPECT_STREQ(pName, "Extra");
}

TEST(DnmdTablesTest, AcceptsSortedTablesMask)
{
    // The mask marks the tables whose rows are sorted; any combination of its bits is accepted.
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
    // Every heap index is 4 bytes wide when the matching heap size flag is set.
    constexpr uint8_t largeHeapSizes = util::heapSizeStrings | util::heapSizeGuid | util::heapSizeBlob;
    constexpr uint32_t fieldFlags = 0x0006;
    const std::vector<uint8_t> signature{1, 2, 3, 4};

    util::StringsHeapBuilder strings;
    const uint32_t nameOffset = strings.Add("Large");
    util::BlobHeapBuilder blobs;
    const uint32_t signatureOffset = blobs.Add(signature);
    util::GuidHeapBuilder guids;
    const uint32_t mvidIndex = guids.Add(util::MakeGuid(mvidSeed));
    const uint32_t encIdIndex = guids.Add(util::MakeGuid(encBaseIdSeed));

    util::TableStreamBuilder tableBuilder;
    tableBuilder.SetHeapSizes(largeHeapSizes);
    tableBuilder.AddTable(mdtid_Module, {{0, nameOffset, mvidIndex, encIdIndex, 0}});
    tableBuilder.AddTable(mdtid_Field, {{fieldFlags, nameOffset, signatureOffset}});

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
    char const *pName = nullptr;
    ASSERT_TRUE(md_get_column_value_as_utf8(moduleCursor, mdtModule_Name, &pName));
    EXPECT_STREQ(pName, "Large");

    mdguid_t mvid{};
    ASSERT_TRUE(md_get_column_value_as_guid(moduleCursor, mdtModule_Mvid, &mvid));
    const std::array<uint8_t, 16> expectedMvid = util::MakeGuid(mvidSeed);
    EXPECT_EQ(std::memcmp(&mvid, expectedMvid.data(), sizeof(mvid)), 0);

    mdguid_t encId{};
    ASSERT_TRUE(md_get_column_value_as_guid(moduleCursor, mdtModule_EncId, &encId));
    const std::array<uint8_t, 16> expectedEncId = util::MakeGuid(encBaseIdSeed);
    EXPECT_EQ(std::memcmp(&encId, expectedEncId.data(), sizeof(encId)), 0);

    mdcursor_t fieldCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Field, &fieldCursor, &count));
    uint32_t flags = 0;
    ASSERT_TRUE(md_get_column_value_as_constant(fieldCursor, mdtField_Flags, &flags));
    EXPECT_EQ(flags, fieldFlags);

    uint8_t const *pBlob = nullptr;
    uint32_t blobLen = 0;
    ASSERT_TRUE(md_get_column_value_as_blob(fieldCursor, mdtField_Signature, &pBlob, &blobLen));
    ASSERT_EQ(blobLen, static_cast<uint32_t>(signature.size()));
    EXPECT_EQ(std::memcmp(pBlob, signature.data(), blobLen), 0);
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
    ASSERT_EQ(count, 1U);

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
    // The #Pdb stream is too short to hold the PDB ID and the two header fields that follow it.
    const std::vector<uint8_t> malformedPdbStream(8, 0xAA);

    util::MetadataBuilder builder;
    builder.AddStream("#Pdb", malformedPdbStream).AddStream("#~", MakeEmptyTablesStream());

    mdhandle_t handle = nullptr;
    const std::vector<uint8_t> metadata = builder.Build();
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdTablesTest, RejectsPdbStreamWithReferencedTableBitBeyondMaximumTableCount)
{
    std::vector<uint8_t> pdbStream;
    pdbStream.insert(pdbStream.end(), util::pdbIdSize, 0); // PDB ID
    util::AppendU32(pdbStream, 0);                         // Entry point
    util::AppendU64(pdbStream, tableBitBeyondMaxTableCount);

    util::MetadataBuilder builder;
    builder.AddStream("#Pdb", pdbStream).AddStream("#~", MakeEmptyTablesStream());

    mdhandle_t handle = nullptr;
    const std::vector<uint8_t> metadata = builder.Build();
    EXPECT_FALSE(md_create_handle(metadata.data(), metadata.size(), &handle));
}

TEST(DnmdTablesTest, PdbReferencedRowCountsAffectTableIndexWidth)
{
    constexpr uint32_t referencedMethodRows = 0x10000; // Forces a 4-byte MethodDef index.
    constexpr uint32_t methodRid = 0x12345;
    constexpr uint32_t startOffset = 0x11223344;
    constexpr uint32_t length = 0x55667788;

    util::TableStreamBuilder::RowCounts referencedRows{};
    referencedRows.at(static_cast<size_t>(mdtid_MethodDef)) = referencedMethodRows;

    util::TableStreamBuilder tableBuilder;
    tableBuilder.SetReferencedRowCounts(referencedRows);
    tableBuilder.AddTable(mdtid_LocalScope, {{methodRid, 0, 0, 0, startOffset, length}});

    const std::vector<uint8_t> pdbStream = util::BuildPdbStream(util::MakePdbId(), 0, referencedRows);

    util::MetadataBuilder builder;
    builder.AddStream("#Pdb", pdbStream).AddStream("#~", tableBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_LocalScope, &cursor, &count));
    ASSERT_EQ(count, 1U);

    mdToken methodToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(cursor, mdtLocalScope_Method, &methodToken));
    EXPECT_EQ(methodToken, util::MakeToken(mdtid_MethodDef, methodRid));

    uint32_t localStartOffset = 0;
    ASSERT_TRUE(md_get_column_value_as_constant(cursor, mdtLocalScope_StartOffset, &localStartOffset));
    EXPECT_EQ(localStartOffset, startOffset);

    uint32_t localLength = 0;
    ASSERT_TRUE(md_get_column_value_as_constant(cursor, mdtLocalScope_Length, &localLength));
    EXPECT_EQ(localLength, length);
}

TEST(DnmdTablesTest, PdbReferencedRowCountsAffectCodedIndexWidth)
{
    // HasCustomAttribute has 5 tag bits, so 2048 referenced TypeDef rows force a 4-byte coded index.
    constexpr uint32_t referencedTypeDefRows = 2048;

    util::TableStreamBuilder::RowCounts referencedRows{};
    referencedRows.at(static_cast<size_t>(mdtid_TypeDef)) = referencedTypeDefRows;

    util::TableStreamBuilder tableBuilder;
    tableBuilder.SetReferencedRowCounts(referencedRows);
    tableBuilder.AddTable(mdtid_CustomAttribute,
                          {{util::MakeCodedIndex(util::CodedIndex::HasCustomAttribute, 3, 1),
                            util::MakeCodedIndex(util::CodedIndex::CustomAttributeType, 2, 1), 0}});

    const std::vector<uint8_t> pdbStream = util::BuildPdbStream(util::MakePdbId(), 0, referencedRows);

    util::MetadataBuilder builder;
    builder.AddStream("#Pdb", pdbStream).AddStream("#~", tableBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_CustomAttribute, &cursor, &count));
    ASSERT_EQ(count, 1U);

    mdToken parentToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(cursor, mdtCustomAttribute_Parent, &parentToken));
    EXPECT_EQ(parentToken, util::MakeToken(mdtid_TypeDef, 1));

    mdToken typeToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(cursor, mdtCustomAttribute_Type, &typeToken));
    EXPECT_EQ(typeToken, util::MakeToken(mdtid_MethodDef, 1));

    uint8_t const *pBlob = nullptr;
    uint32_t blobLen = 1;
    ASSERT_TRUE(md_get_column_value_as_blob(cursor, mdtCustomAttribute_Value, &pBlob, &blobLen));
    EXPECT_EQ(blobLen, 0U);
}

TEST(DnmdTablesTest, IndirectionTablesTakePrecedenceForListTargets)
{
    // The uncompressed #- stream holds the *Ptr indirection tables: FieldList points into FieldPtr.
    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Field, {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}});
    tableBuilder.AddTable(mdtid_FieldPtr, {{3}});
    tableBuilder.AddTable(mdtid_TypeDef, {{0, 0, 0, 0, 1, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#-", tableBuilder.Build());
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

TEST(DnmdTablesTest, IndirectionTablesTakePrecedenceForParamEventAndPropertyLists)
{
    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_TypeDef, {{0, 0, 0, 0, 0, 0}});
    tableBuilder.AddTable(mdtid_MethodDef, {{0, 0, 0, 0, 0, 1}});
    tableBuilder.AddTable(mdtid_Param, {{0, 0, 0}, {0, 0, 0}});
    tableBuilder.AddTable(mdtid_ParamPtr, {{2}});
    tableBuilder.AddTable(mdtid_Event, {{0, 0, 0}});
    tableBuilder.AddTable(mdtid_EventPtr, {{1}});
    tableBuilder.AddTable(mdtid_EventMap, {{1, 1}});
    tableBuilder.AddTable(mdtid_Property, {{0, 0, 0}});
    tableBuilder.AddTable(mdtid_PropertyPtr, {{1}});
    tableBuilder.AddTable(mdtid_PropertyMap, {{1, 1}});

    util::MetadataBuilder builder;
    builder.AddStream("#-", tableBuilder.Build());
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t methodCursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDef, &methodCursor, &count));
    mdToken paramListToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(methodCursor, mdtMethodDef_ParamList, &paramListToken));
    EXPECT_EQ(paramListToken, util::MakeToken(mdtid_ParamPtr, 1));

    mdcursor_t paramPtrCursor{};
    ASSERT_TRUE(md_get_column_value_as_cursor(methodCursor, mdtMethodDef_ParamList, &paramPtrCursor));
    mdToken paramToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(paramPtrCursor, mdtParamPtr_Param, &paramToken));
    EXPECT_EQ(paramToken, util::MakeToken(mdtid_Param, 2));

    mdcursor_t eventMapCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_EventMap, &eventMapCursor, &count));
    mdToken eventListToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(eventMapCursor, mdtEventMap_EventList, &eventListToken));
    EXPECT_EQ(eventListToken, util::MakeToken(mdtid_EventPtr, 1));

    mdcursor_t propertyMapCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_PropertyMap, &propertyMapCursor, &count));
    mdToken propertyListToken = 0;
    ASSERT_TRUE(md_get_column_value_as_token(propertyMapCursor, mdtPropertyMap_PropertyList, &propertyListToken));
    EXPECT_EQ(propertyListToken, util::MakeToken(mdtid_PropertyPtr, 1));
}

TEST(DnmdTablesTest, EveryMetadataTableInitializesAndExposesItsColumns)
{
    // Builds an image with one row of zeros in every table that has a column layout, then reads
    // every column of every table with the getter that matches the column kind.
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
        EXPECT_EQ(count, 1U);
        mdToken token = 0;
        ASSERT_TRUE(md_cursor_to_token(cursor, &token));
        EXPECT_EQ(token, util::MakeToken(id, 1));

        const std::vector<util::ColumnSpec> &columns = util::GetTableColumns(id);
        for (size_t c = 0; c < columns.size(); ++c)
        {
            const util::ColumnSpec &column = columns.at(c);
            const auto col = static_cast<col_index_t>(c);
            switch (column.kind)
            {
                case util::ColumnKind::Constant2:
                case util::ColumnKind::Constant4:
                {
                    uint32_t value = 1;
                    ASSERT_TRUE(md_get_column_value_as_constant(cursor, col, &value))
                        << "table " << static_cast<int>(id) << " column " << c;
                    EXPECT_EQ(value, 0U);
                    break;
                }
                case util::ColumnKind::StringIndex:
                {
                    char const *pStr = nullptr;
                    ASSERT_TRUE(md_get_column_value_as_utf8(cursor, col, &pStr));
                    ASSERT_NE(pStr, nullptr);
                    EXPECT_EQ(pStr[0], '\0');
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
                    uint8_t const *pBlob = nullptr;
                    uint32_t blobLen = 1;
                    ASSERT_TRUE(md_get_column_value_as_blob(cursor, col, &pBlob, &blobLen));
                    EXPECT_EQ(blobLen, 0U);
                    break;
                }
                case util::ColumnKind::TableIndex:
                case util::ColumnKind::CodedIndex:
                {
                    // A value of 0 carries the tag 0, which selects the first table of every coded
                    // index except CustomAttributeType, where tag 0 refers to an unused table.
                    mdToken columnToken = 0;
                    const bool expectSuccess =
                        !(column.kind == util::ColumnKind::CodedIndex &&
                          column.reference == static_cast<uint8_t>(util::CodedIndex::CustomAttributeType));
                    EXPECT_EQ(md_get_column_value_as_token(cursor, col, &columnToken), expectSuccess)
                        << "table " << static_cast<int>(id) << " column " << c;
                    break;
                }
            }
        }
    }
}

// -----------------------------------------------------------------------------
// Heaps
// -----------------------------------------------------------------------------

TEST(DnmdStreamsTest, StringsHeapTrailingNullPaddingIsTrimmed)
{
    // The #Strings heap of this image is "A\0" followed by three zero padding bytes. Handle creation
    // trims the padding, so an offset into the padding is treated as an offset past the heap.
    constexpr uint32_t offsetPastHeap = 0xFFFF;

    util::StringsHeapBuilder strings;
    const uint32_t stringOffset = strings.Add("A");
    const auto paddingOffset = static_cast<uint32_t>(strings.Bytes().size() + 1);
    strings.AddRaw({0, 0, 0});

    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(
        mdtid_Module,
        {{0, 0, 0, 0, 0}, {0, stringOffset, 0, 0, 0}, {0, paddingOffset, 0, 0, 0}, {0, offsetPastHeap, 0, 0, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#Strings", strings.Bytes()).AddStream("#~", tableBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &cursor, &count));
    ASSERT_EQ(count, 4U);

    char const *pName = nullptr;
    ASSERT_TRUE(md_get_column_value_as_utf8(cursor, mdtModule_Name, &pName));
    EXPECT_STREQ(pName, "");

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_get_column_value_as_utf8(cursor, mdtModule_Name, &pName));
    EXPECT_STREQ(pName, "A");

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    EXPECT_FALSE(md_get_column_value_as_utf8(cursor, mdtModule_Name, &pName));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    EXPECT_FALSE(md_get_column_value_as_utf8(cursor, mdtModule_Name, &pName));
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
    char const *pName = nullptr;
    ASSERT_TRUE(md_get_column_value_as_utf8(cursor, mdtModule_Name, &pName));
    EXPECT_STREQ(pName, "");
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
    char const *pName = nullptr;
    EXPECT_FALSE(md_get_column_value_as_utf8(cursor, mdtModule_Name, &pName));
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
    char const *pName = nullptr;
    ASSERT_TRUE(md_get_column_value_as_utf8(moduleCursor, mdtModule_Name, &pName));
    EXPECT_STREQ(pName, "");

    mdguid_t guid{};
    ASSERT_TRUE(md_get_column_value_as_guid(moduleCursor, mdtModule_Mvid, &guid));
    const mdguid_t zeroGuid{};
    EXPECT_EQ(std::memcmp(&guid, &zeroGuid, sizeof(guid)), 0);

    mdcursor_t fieldCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Field, &fieldCursor, &count));
    uint8_t const *pBlob = nullptr;
    uint32_t blobLen = 1;
    ASSERT_TRUE(md_get_column_value_as_blob(fieldCursor, mdtField_Signature, &pBlob, &blobLen));
    EXPECT_EQ(blobLen, 0U);
}

TEST(DnmdStreamsTest, BlobHeapReturnsValidAndRejectsMalformedEntries)
{
    constexpr uint32_t offsetPastHeap = 0xFFFF;
    const std::vector<uint8_t> validBlob{1, 2, 3};
    const std::vector<uint8_t> overlongEntry{0x7F, 0xAA, 0xBB}; // Declares 127 bytes, only 2 remain.
    const std::vector<uint8_t> invalidPrefixEntry{0xFF};        // Invalid compressed length prefix.
    const std::vector<uint8_t> missingDataEntry{0x01};          // Declares 1 byte, no data follows.

    util::BlobHeapBuilder blobs;
    const uint32_t emptyOffset = 0;
    const uint32_t validOffset = blobs.Add(validBlob);
    const uint32_t overlongOffset = blobs.AddRaw(overlongEntry);
    const uint32_t invalidPrefixOffset = blobs.AddRaw(invalidPrefixEntry);
    const uint32_t missingDataOffset = blobs.AddRaw(missingDataEntry);

    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Field, {{0, 0, emptyOffset},
                                        {0, 0, validOffset},
                                        {0, 0, overlongOffset},
                                        {0, 0, invalidPrefixOffset},
                                        {0, 0, missingDataOffset},
                                        {0, 0, offsetPastHeap}});

    util::MetadataBuilder builder;
    builder.AddStream("#Blob", blobs.Bytes()).AddStream("#~", tableBuilder.Build());

    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Field, &cursor, &count));
    ASSERT_EQ(count, 6U);

    uint8_t const *pBlob = nullptr;
    uint32_t blobLen = 0;
    ASSERT_TRUE(md_get_column_value_as_blob(cursor, mdtField_Signature, &pBlob, &blobLen));
    EXPECT_EQ(blobLen, 0U);

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_get_column_value_as_blob(cursor, mdtField_Signature, &pBlob, &blobLen));
    ASSERT_EQ(blobLen, static_cast<uint32_t>(validBlob.size()));
    EXPECT_EQ(std::memcmp(pBlob, validBlob.data(), blobLen), 0);

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    EXPECT_FALSE(md_get_column_value_as_blob(cursor, mdtField_Signature, &pBlob, &blobLen));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    EXPECT_FALSE(md_get_column_value_as_blob(cursor, mdtField_Signature, &pBlob, &blobLen));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    EXPECT_FALSE(md_get_column_value_as_blob(cursor, mdtField_Signature, &pBlob, &blobLen));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    EXPECT_FALSE(md_get_column_value_as_blob(cursor, mdtField_Signature, &pBlob, &blobLen));
}

TEST(DnmdStreamsTest, GuidHeapReturnsNullAndStoredGuids)
{
    constexpr uint8_t firstSeed = 0x10;
    constexpr uint8_t secondSeed = 0x20;

    const std::array<uint8_t, 16> firstGuid = util::MakeGuid(firstSeed);
    const std::array<uint8_t, 16> secondGuid = util::MakeGuid(secondSeed);

    util::GuidHeapBuilder guids;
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
    ASSERT_EQ(count, 4U);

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

// -----------------------------------------------------------------------------
// Column access
// -----------------------------------------------------------------------------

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
    EXPECT_EQ(generation, moduleGeneration);

    mdcursor_t fieldCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Field, &fieldCursor, &count));
    uint32_t flags = 0;
    ASSERT_TRUE(md_get_column_value_as_constant(fieldCursor, mdtField_Flags, &flags));
    EXPECT_EQ(flags, fieldFlagsFirstRow);

    mdcursor_t typeDefCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_TypeDef, &typeDefCursor, &count));
    uint32_t typeFlags = 0;
    ASSERT_TRUE(md_get_column_value_as_constant(typeDefCursor, mdtTypeDef_Flags, &typeFlags));
    EXPECT_EQ(typeFlags, typeDefFlagsFirstRow);

    mdcursor_t methodCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_MethodDef, &methodCursor, &count));
    uint32_t rva = 0;
    ASSERT_TRUE(md_get_column_value_as_constant(methodCursor, mdtMethodDef_Rva, &rva));
    EXPECT_EQ(rva, methodRva);
}

TEST(DnmdColumnAccessTest, ReadsStringBlobAndGuidColumns)
{
    const CoreFixture fixture = MakeCoreFixture();
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(fixture.metadata));

    mdcursor_t moduleCursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &moduleCursor, &count));

    char const *pName = nullptr;
    ASSERT_TRUE(md_get_column_value_as_utf8(moduleCursor, mdtModule_Name, &pName));
    EXPECT_STREQ(pName, "Module");

    mdguid_t mvid{};
    ASSERT_TRUE(md_get_column_value_as_guid(moduleCursor, mdtModule_Mvid, &mvid));
    const std::array<uint8_t, 16> expectedMvid = util::MakeGuid(mvidSeed);
    EXPECT_EQ(std::memcmp(&mvid, expectedMvid.data(), sizeof(mvid)), 0);

    mdguid_t encBaseId{};
    ASSERT_TRUE(md_get_column_value_as_guid(moduleCursor, mdtModule_EncBaseId, &encBaseId));
    const std::array<uint8_t, 16> expectedEncBaseId = util::MakeGuid(encBaseIdSeed);
    EXPECT_EQ(std::memcmp(&encBaseId, expectedEncBaseId.data(), sizeof(encBaseId)), 0);

    mdcursor_t fieldCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Field, &fieldCursor, &count));

    char const *pFieldName = nullptr;
    ASSERT_TRUE(md_get_column_value_as_utf8(fieldCursor, mdtField_Name, &pFieldName));
    EXPECT_STREQ(pFieldName, "Field");

    uint8_t const *pBlob = nullptr;
    uint32_t blobLen = 0;
    ASSERT_TRUE(md_get_column_value_as_blob(fieldCursor, mdtField_Signature, &pBlob, &blobLen));
    const std::vector<uint8_t> expectedBlob{0x11, 0x22};
    ASSERT_EQ(blobLen, static_cast<uint32_t>(expectedBlob.size()));
    EXPECT_EQ(std::memcmp(pBlob, expectedBlob.data(), blobLen), 0);

    ASSERT_TRUE(md_cursor_move(&fieldCursor, 1));
    ASSERT_TRUE(md_get_column_value_as_blob(fieldCursor, mdtField_Signature, &pBlob, &blobLen));
    EXPECT_EQ(blobLen, 0U);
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
    uint8_t const *pBlob = nullptr;
    uint32_t blobLen = 0;
    EXPECT_FALSE(md_get_column_value_as_blob(moduleCursor, mdtModule_Generation, &pBlob, &blobLen));
    mdguid_t guid{};
    EXPECT_FALSE(md_get_column_value_as_guid(moduleCursor, mdtModule_Generation, &guid));
    char const *pStr = nullptr;
    EXPECT_FALSE(md_get_column_value_as_utf8(moduleCursor, mdtModule_Generation, &pStr));

    mdcursor_t fieldCursor{};
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Field, &fieldCursor, &count));
    EXPECT_FALSE(md_get_column_value_as_blob(fieldCursor, mdtField_Flags, &pBlob, &blobLen));
    EXPECT_FALSE(md_get_column_value_as_utf8(fieldCursor, mdtField_Signature, &pStr));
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

    mdcursor_t extendsCursor{};
    ASSERT_TRUE(md_get_column_value_as_cursor(typeDefCursor, mdtTypeDef_Extends, &extendsCursor));
    mdToken extendsCursorToken = 0;
    ASSERT_TRUE(md_cursor_to_token(extendsCursor, &extendsCursorToken));
    EXPECT_EQ(extendsCursorToken, util::MakeToken(mdtid_TypeRef, 1));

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
    // The CustomAttributeType coded index maps tag 0 and tag 1 to an unused table and has only
    // five entries, so tag 7 is outside the map.
    constexpr uint32_t unusedTagCodedIndex = 0;
    constexpr uint32_t tagOutsideMapCodedIndex = 7;

    util::BlobHeapBuilder blobs;
    const uint32_t blobOffset = blobs.Add(std::vector<uint8_t>{0x01});

    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_CustomAttribute, {{util::MakeCodedIndex(util::CodedIndex::HasCustomAttribute, 3, 1),
                                                   unusedTagCodedIndex, blobOffset},
                                                  {0, tagOutsideMapCodedIndex, blobOffset}});

    util::MetadataBuilder builder;
    builder.AddStream("#Blob", blobs.Bytes()).AddStream("#~", tableBuilder.Build());
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_CustomAttribute, &cursor, &count));
    ASSERT_EQ(count, 2U);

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
    constexpr uint32_t fieldListEndRow = 5; // One past the four Field rows.

    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Field, {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}});
    tableBuilder.AddTable(mdtid_TypeDef, {{0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, fieldListEndRow, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#~", tableBuilder.Build());
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_TypeDef, &cursor, &count));
    ASSERT_EQ(count, 2U);

    mdcursor_t nullTarget{};
    ASSERT_TRUE(md_get_column_value_as_cursor(cursor, mdtTypeDef_FieldList, &nullTarget));
    mdToken nullToken = 1;
    ASSERT_TRUE(md_cursor_to_token(nullTarget, &nullToken));
    EXPECT_EQ(nullToken, util::MakeToken(mdtid_Field, 0));
    EXPECT_EQ(md_extract_handle_from_cursor(nullTarget), instance.Handle());

    uint32_t constant = 0;
    EXPECT_FALSE(md_get_column_value_as_constant(nullTarget, mdtField_Flags, &constant));

    // The second TypeDef row stores Field.row_count + 1 in FieldList, which is the end cursor of
    // the Field table.
    mdcursor_t secondRow = cursor;
    ASSERT_TRUE(md_cursor_move(&secondRow, 1));
    mdcursor_t endTarget{};
    ASSERT_TRUE(md_get_column_value_as_cursor(secondRow, mdtTypeDef_FieldList, &endTarget));
    mdToken endToken = 1;
    ASSERT_TRUE(md_cursor_to_token(endTarget, &endToken));
    EXPECT_EQ(endToken, util::MakeToken(mdtid_Field, fieldListEndRow));
    EXPECT_FALSE(md_get_column_value_as_constant(endTarget, mdtField_Flags, &constant));
    EXPECT_FALSE(md_cursor_move(&endTarget, 1));

    // The end cursor can be moved back to the last row of the table.
    ASSERT_TRUE(md_cursor_move(&endTarget, -1));
    mdToken lastToken = 0;
    ASSERT_TRUE(md_cursor_to_token(endTarget, &lastToken));
    EXPECT_EQ(lastToken, util::MakeToken(mdtid_Field, fieldListEndRow - 1));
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
    char const *pStr = nullptr;
    EXPECT_FALSE(md_get_column_value_as_utf8(nullCursor, mdtModule_Name, &pStr));

    mdToken nilToken = 1;
    ASSERT_TRUE(md_cursor_to_token(nullCursor, &nilToken));
    EXPECT_EQ(nilToken, 0U);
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
    ASSERT_EQ(count, 2U);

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
    // The target tables are not present in this image, so the last row is a valid token but not a
    // valid cursor.
    EXPECT_FALSE(md_get_column_value_as_cursor(cursor, mdtTypeDef_Extends, &target));
}

TEST(DnmdColumnAccessTest, RejectsColumnIndexPastTableColumns)
{
    const CoreFixture fixture = MakeCoreFixture();
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(fixture.metadata));

    // The Module table has five columns, so the column count is the first invalid column index.
    constexpr auto columnPastLastColumn = static_cast<col_index_t>(mdtModule_ColCount);

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &cursor, &count));

    uint32_t constant = 0;
    EXPECT_FALSE(md_get_column_value_as_constant(cursor, columnPastLastColumn, &constant));
    mdToken token = 0;
    EXPECT_FALSE(md_get_column_value_as_token(cursor, columnPastLastColumn, &token));
    mdcursor_t target{};
    EXPECT_FALSE(md_get_column_value_as_cursor(cursor, columnPastLastColumn, &target));
    uint32_t rangeCount = 0;
    EXPECT_FALSE(md_get_column_value_as_range(cursor, columnPastLastColumn, &target, &rangeCount));
    uint8_t const *pBlob = nullptr;
    uint32_t blobLen = 0;
    EXPECT_FALSE(md_get_column_value_as_blob(cursor, columnPastLastColumn, &pBlob, &blobLen));
    mdguid_t guid{};
    EXPECT_FALSE(md_get_column_value_as_guid(cursor, columnPastLastColumn, &guid));
    char const *pStr = nullptr;
    EXPECT_FALSE(md_get_column_value_as_utf8(cursor, columnPastLastColumn, &pStr));
}

// -----------------------------------------------------------------------------
// Ranges
// -----------------------------------------------------------------------------

TEST(DnmdRangeTest, ReturnsTypeDefFieldAndMethodListRanges)
{
    const CoreFixture fixture = MakeCoreFixture();
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(fixture.metadata));

    mdcursor_t typeDefCursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_TypeDef, &typeDefCursor, &count));
    ASSERT_EQ(count, 2U);

    mdcursor_t rangeCursor{};
    uint32_t rangeCount = 0;
    ASSERT_TRUE(md_get_column_value_as_range(typeDefCursor, mdtTypeDef_FieldList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 2U);
    mdToken rangeToken = 0;
    ASSERT_TRUE(md_cursor_to_token(rangeCursor, &rangeToken));
    EXPECT_EQ(rangeToken, util::MakeToken(mdtid_Field, 1));

    ASSERT_TRUE(md_get_column_value_as_range(typeDefCursor, mdtTypeDef_MethodList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 2U);
    ASSERT_TRUE(md_cursor_to_token(rangeCursor, &rangeToken));
    EXPECT_EQ(rangeToken, util::MakeToken(mdtid_MethodDef, 1));

    ASSERT_TRUE(md_cursor_move(&typeDefCursor, 1));
    ASSERT_TRUE(md_get_column_value_as_range(typeDefCursor, mdtTypeDef_FieldList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 2U);
    ASSERT_TRUE(md_cursor_to_token(rangeCursor, &rangeToken));
    EXPECT_EQ(rangeToken, util::MakeToken(mdtid_Field, 3));

    ASSERT_TRUE(md_get_column_value_as_range(typeDefCursor, mdtTypeDef_MethodList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 2U);
    ASSERT_TRUE(md_cursor_to_token(rangeCursor, &rangeToken));
    EXPECT_EQ(rangeToken, util::MakeToken(mdtid_MethodDef, 3));

    // A non-index column cannot form a range.
    EXPECT_FALSE(md_get_column_value_as_range(typeDefCursor, mdtTypeDef_Flags, &rangeCursor, &rangeCount));
    EXPECT_FALSE(md_get_column_value_as_range(typeDefCursor, mdtTypeDef_FieldList, nullptr, &rangeCount));
    EXPECT_FALSE(md_get_column_value_as_range(typeDefCursor, mdtTypeDef_FieldList, &rangeCursor, nullptr));
}

TEST(DnmdRangeTest, SkipsNullEntriesAndHandlesEndOfTable)
{
    constexpr uint32_t fieldListEndRow = 5; // One past the four Field rows.

    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Field, {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}});
    tableBuilder.AddTable(mdtid_TypeDef, {{0, 0, 0, 0, 1, 0},
                                          {0, 0, 0, 0, 0, 0},
                                          {0, 0, 0, 0, 3, 0},
                                          {0, 0, 0, 0, 0, 0},
                                          {0, 0, 0, 0, fieldListEndRow, 0}});

    util::MetadataBuilder builder;
    builder.AddStream("#~", tableBuilder.Build());
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(builder.Build()));

    mdcursor_t cursor{};
    uint32_t count = 0;
    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_TypeDef, &cursor, &count));
    ASSERT_EQ(count, 5U);

    mdcursor_t rangeCursor{};
    uint32_t rangeCount = 0;
    mdToken token = 0;

    ASSERT_TRUE(md_get_column_value_as_range(cursor, mdtTypeDef_FieldList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 2U);
    ASSERT_TRUE(md_cursor_to_token(rangeCursor, &token));
    EXPECT_EQ(token, util::MakeToken(mdtid_Field, 1));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_get_column_value_as_range(cursor, mdtTypeDef_FieldList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 0U);
    ASSERT_TRUE(md_cursor_to_token(rangeCursor, &token));
    EXPECT_EQ(token, util::MakeToken(mdtid_Field, 0));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_get_column_value_as_range(cursor, mdtTypeDef_FieldList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 2U);
    ASSERT_TRUE(md_cursor_to_token(rangeCursor, &token));
    EXPECT_EQ(token, util::MakeToken(mdtid_Field, 3));

    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_get_column_value_as_range(cursor, mdtTypeDef_FieldList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 0U);

    // An end cursor starts an empty range and remains the range cursor.
    ASSERT_TRUE(md_cursor_move(&cursor, 1));
    ASSERT_TRUE(md_get_column_value_as_range(cursor, mdtTypeDef_FieldList, &rangeCursor, &rangeCount));
    EXPECT_EQ(rangeCount, 0U);
    ASSERT_TRUE(md_cursor_to_token(rangeCursor, &token));
    EXPECT_EQ(token, util::MakeToken(mdtid_Field, fieldListEndRow));
}

TEST(DnmdRangeTest, NextRowWithInvalidIndexFailsRange)
{
    constexpr uint32_t indexPastEndRow = 100;

    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Field, {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}});
    tableBuilder.AddTable(mdtid_TypeDef, {{0, 0, 0, 0, 1, 0}, {0, 0, 0, 0, indexPastEndRow, 0}});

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

TEST(DnmdRangeTest, NextRowWithLowerIndexFailsRange)
{
    util::TableStreamBuilder tableBuilder;
    tableBuilder.AddTable(mdtid_Field, {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}});
    tableBuilder.AddTable(mdtid_TypeDef, {{0, 0, 0, 0, 3, 0}, {0, 0, 0, 0, 1, 0}});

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

// -----------------------------------------------------------------------------
// Cursors
// -----------------------------------------------------------------------------

TEST(DnmdCursorTest, CreateCursorValidatesArgumentsAndTableRows)
{
    const CoreFixture fixture = MakeCoreFixture();
    util::MetadataInstance instance;
    ASSERT_TRUE(instance.Create(fixture.metadata));

    constexpr int tableIdPastMaximum = 63;

    mdcursor_t cursor{};
    uint32_t count = 0;
    EXPECT_FALSE(md_create_cursor(nullptr, mdtid_Module, &cursor, &count));
    EXPECT_FALSE(md_create_cursor(instance.Handle(), mdtid_Module, nullptr, &count));
    EXPECT_FALSE(md_create_cursor(instance.Handle(), mdtid_Module, &cursor, nullptr));
    EXPECT_FALSE(md_create_cursor(instance.Handle(), mdtid_TypeSpec, &cursor, &count));
    EXPECT_FALSE(md_create_cursor(instance.Handle(), mdtid_Unused, &cursor, &count));
    EXPECT_FALSE(md_create_cursor(instance.Handle(), mdtid_End, &cursor, &count));
    EXPECT_FALSE(md_create_cursor(instance.Handle(), static_cast<mdtable_id_t>(tableIdPastMaximum), &cursor, &count));

    ASSERT_TRUE(md_create_cursor(instance.Handle(), mdtid_Module, &cursor, &count));
    EXPECT_EQ(count, 1U);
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

    constexpr int32_t deltaPastStart = -100;
    EXPECT_FALSE(md_cursor_move(&cursor, -1));
    EXPECT_FALSE(md_cursor_move(&cursor, deltaPastStart));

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

} // unnamed namespace
