// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGINFO_PDBREADER_TEST_UTIL_H
#define UNIT_TESTS_DEBUGINFO_PDBREADER_TEST_UTIL_H

// Builders of the Portable PDB images that the PDB reader tests use to check how the reader reports a PDB.
//
// The images are assembled in memory from the Portable PDB specification, so a test decides what a PDB contains
// (the documents, the methods with their sequence points, the local scopes and the custom debug information) and
// checks how the PDB reader reports it. The metadata images are built with the builders of the dnmd tests (see
// unit-tests/third-party/dnmd_test_util.h).

#include "debuginfo/pdb.h"
#include "unit-tests/third-party/dnmd_test_util.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace PdbReaderTestUtil
{

namespace util = DnmdTestUtil;

// -----------------------------------------------------------------------------
// GUIDs of the Portable PDB content
// -----------------------------------------------------------------------------

// Size of a GUID in bytes.
inline constexpr size_t guidSize = 16;

// The GUIDs below are the memory layout of the GUIDs that the Portable PDB producers write to the #GUID heap:
// they hold the same bytes as the constants that the reader compares them with.

// {6DA9A61E-F8C7-4874-BE62-68BC5630DF71}, the kind of the StateMachineHoistedLocalScopes records.
inline constexpr std::array<uint8_t, guidSize> guidStateMachineHoistedLocalScopes{
    0x1e, 0xa6, 0xa9, 0x6d, 0xc7, 0xf8, 0x74, 0x48, 0xbe, 0x62, 0x68, 0xbc, 0x56, 0x30, 0xdf, 0x71};
// {54FD2AC5-E925-401A-9C2A-F94F171072F8}, the kind of the AsyncMethodSteppingInformation records.
inline constexpr std::array<uint8_t, guidSize> guidAsyncMethodSteppingInformation{
    0xc5, 0x2a, 0xfd, 0x54, 0x25, 0xe9, 0x1a, 0x40, 0x9c, 0x2a, 0xf9, 0x4f, 0x17, 0x10, 0x72, 0xf8};
// {0E8A571B-6926-466E-B4AD-8AB04611F5FE}, the kind of the EmbeddedSource records.
inline constexpr std::array<uint8_t, guidSize> guidEmbeddedSource{0x1b, 0x57, 0x8a, 0x0e, 0x26, 0x69, 0x6e, 0x46,
                                                                  0xb4, 0xad, 0x8a, 0xb0, 0x46, 0x11, 0xf5, 0xfe};
// {CC110556-A091-4D38-9FEC-25AB9A351A6A}, the kind of the SourceLink record.
inline constexpr std::array<uint8_t, guidSize> guidSourceLink{0x56, 0x05, 0x11, 0xcc, 0x91, 0xa0, 0x38, 0x4d,
                                                              0x9f, 0xec, 0x25, 0xab, 0x9a, 0x35, 0x1a, 0x6a};
// A custom debug information kind that the reader does not process.
inline constexpr std::array<uint8_t, guidSize> guidUnknownKind{0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
                                                               0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10};
// {FF1816EC-AA5E-4D10-87F7-6F4963833460}, the hash algorithm of the SHA-1 document hash.
inline constexpr std::array<uint8_t, guidSize> guidSHA1{0xec, 0x16, 0x18, 0xff, 0x5e, 0xaa, 0x10, 0x4d,
                                                        0x87, 0xf7, 0x6f, 0x49, 0x63, 0x83, 0x34, 0x60};
// {8829D00F-11B8-4213-878B-770E8597AC16}, the hash algorithm of the SHA-256 document hash.
inline constexpr std::array<uint8_t, guidSize> guidSHA256{0x0f, 0xd0, 0x29, 0x88, 0xb8, 0x11, 0x13, 0x42,
                                                          0x87, 0x8b, 0x77, 0x0e, 0x85, 0x97, 0xac, 0x16};
// A hash algorithm that the reader does not know, so no checksum is reported for it.
inline constexpr std::array<uint8_t, guidSize> guidUnknownHashAlgorithm{0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
                                                                        0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f, 0x20};

// -----------------------------------------------------------------------------
// Tags of the HasCustomDebugInformation coded index
// -----------------------------------------------------------------------------

// The Parent column of a CustomDebugInformation row is a coded index, so the tag of the coded index selects the
// table of the parent entity: the module of the SourceLink record, the method of an async method stepping
// information record or the document of an embedded source record.
inline constexpr uint32_t hasCustomDebugInformationModule = 7;
inline constexpr uint32_t hasCustomDebugInformationMethodDef = 0;
inline constexpr uint32_t hasCustomDebugInformationDocument = 22;

// Returns the Parent column value of a custom debug information record attached to `row` of the entity with the
// given tag.
inline uint32_t CustomDebugInformationParent(uint32_t tag, uint32_t row)
{
    return util::MakeCodedIndex(util::CodedIndex::HasCustomDebugInformation, tag, row);
}

// The separator of the parts of a DocumentName blob. The separator is stored once in front of the parts and joins
// them when the path is reconstructed, so a path of a document is stored as the parts of the path rather than as a
// single string.
inline constexpr uint8_t documentNameSeparator = '/';

// -----------------------------------------------------------------------------
// Portable PDB image builder
// -----------------------------------------------------------------------------

// Builds a Portable PDB image: the #Pdb stream with the PDB ID and the row counts of the referenced type system
// tables, the #~ tables stream and the #Strings, #GUID and #Blob heaps. The heaps are filled on demand and the
// values returned by Add...() are used as the column values of the table rows. The rows of a table are stored in
// the order they are added, so the rows of a table must be added in row order.
class PdbImageBuilder
{
  public:

    // Sets the PDB ID stored in the #Pdb stream.
    PdbImageBuilder &SetPdbId(const DNCDbg::PDB::Identity &pdbId)
    {
        m_pdbId = pdbId;
        return *this;
    }

    // Declares the number of MethodDef rows of the module. A Portable PDB has no type system tables of its own,
    // so the module is described by the row counts of the #Pdb stream, and the method columns of the PDB tables
    // are indexed by the MethodDef row.
    PdbImageBuilder &SetMethodDefCount(uint32_t count)
    {
        m_referencedRowCounts.at(static_cast<size_t>(mdtid_MethodDef)) = count;
        return *this;
    }

    // Adds a blob to the #Blob heap and returns its offset for a BlobIndex column.
    uint32_t AddBlob(const std::vector<uint8_t> &blob)
    {
        return m_blobs.Add(blob);
    }

    // Adds the UTF-8 text as a blob to the #Blob heap (a part of a document path) and returns its offset.
    uint32_t AddBlobText(std::string_view text)
    {
        return m_blobs.Add(text);
    }

    // Adds a string to the #Strings heap and returns its offset for a StringIndex column.
    uint32_t AddString(std::string_view text)
    {
        return m_strings.Add(text);
    }

    // Adds a GUID to the #GUID heap and returns its 1-based index for a GuidIndex column.
    uint32_t AddGuid(const std::array<uint8_t, guidSize> &guid)
    {
        return m_guids.Add(guid);
    }

    // Adds a document row without hash information and returns the 1-based row index of the document.
    uint32_t AddDocument(std::string_view path)
    {
        // The document name blob holds the separator followed by the offsets of the path parts in the #Blob
        // heap. The separator joins the parts, so the leading separator of an absolute path is an empty first
        // part in front of it.
        std::vector<uint8_t> nameBlob;
        util::AppendU8(nameBlob, documentNameSeparator);
        for (size_t partStart = 0;;)
        {
            const size_t separatorPos = path.find(static_cast<char>(documentNameSeparator), partStart);
            const bool isLastPart = separatorPos == std::string_view::npos;
            const size_t partEnd = isLastPart ? path.size() : separatorPos;
            const std::string_view part = path.substr(partStart, partEnd - partStart);
            util::AppendCompressedU32(nameBlob, AddBlobText(part));
            if (isLastPart)
            {
                break;
            }
            partStart = partEnd + 1;
        }

        const uint32_t documentRid = RowCount(mdtid_Document) + 1;
        AddRow(mdtid_Document, {AddBlob(nameBlob), 0, 0, 0});
        return documentRid;
    }

    // Adds a document row with the given hash algorithm and source file hash and returns the 1-based row index of
    // the document. An empty hash stores the hash algorithm without a hash.
    uint32_t AddDocument(std::string_view path, const std::array<uint8_t, guidSize> &hashAlgorithm,
                         const std::vector<uint8_t> &hash)
    {
        const uint32_t documentRid = AddDocument(path);
        util::TableStreamBuilder::Row &row = m_tables.at(static_cast<size_t>(mdtid_Document)).at(documentRid - 1);
        row.at(mdtDocument_HashAlgorithm) = AddGuid(hashAlgorithm);
        if (!hash.empty())
        {
            row.at(mdtDocument_Hash) = AddBlob(hash);
        }
        return documentRid;
    }

    // Adds a MethodDebugInformation row for the next method of the module. An empty sequence points blob stores
    // a method without debug information, and a document row index of 0 stores a method whose document is
    // written to the sequence points blob instead.
    void AddMethodDebugInformation(uint32_t documentRid, const std::vector<uint8_t> &sequencePointsBlob)
    {
        AddRow(mdtid_MethodDebugInformation,
               {documentRid, sequencePointsBlob.empty() ? 0U : AddBlob(sequencePointsBlob)});
    }

    // Adds a custom debug information record attached to the row `parentRow` of the table that the coded index
    // tag `parentTag` selects.
    void AddCustomDebugInformation(uint32_t parentTag, uint32_t parentRow, const std::array<uint8_t, guidSize> &kind,
                                   const std::vector<uint8_t> &value)
    {
        AddRow(mdtid_CustomDebugInformation,
               {CustomDebugInformationParent(parentTag, parentRow), AddGuid(kind), AddBlob(value)});
    }

    // Adds a row to a table.
    void AddRow(mdtable_id_t table, util::TableStreamBuilder::Row row)
    {
        m_tables.at(static_cast<size_t>(table)).push_back(std::move(row));
    }

    // Returns the number of rows added to the table so far.
    [[nodiscard]] uint32_t RowCount(mdtable_id_t table) const
    {
        return static_cast<uint32_t>(m_tables.at(static_cast<size_t>(table)).size());
    }

    // Builds the Portable PDB image from the added rows, the heaps and the PDB ID.
    [[nodiscard]] std::vector<uint8_t> Build() const
    {
        util::TableStreamBuilder tableBuilder;
        tableBuilder.SetReferencedRowCounts(m_referencedRowCounts);
        for (size_t table = 0; table < util::maxTableCount; ++table)
        {
            if (!m_tables.at(table).empty())
            {
                tableBuilder.AddTable(static_cast<mdtable_id_t>(table), m_tables.at(table));
            }
        }

        util::MetadataBuilder metadataBuilder;
        metadataBuilder.AddStream("#Pdb", util::BuildPdbStream(m_pdbId, 0, m_referencedRowCounts))
            .AddStream("#~", tableBuilder.Build())
            .AddStream("#Strings", m_strings.Bytes())
            .AddStream("#GUID", m_guids.Bytes())
            .AddStream("#Blob", m_blobs.Bytes());
        return metadataBuilder.Build();
    }

  private:

    DNCDbg::PDB::Identity m_pdbId = util::MakePdbId();
    util::TableStreamBuilder::RowCounts m_referencedRowCounts{};
    util::StringsHeapBuilder m_strings;
    util::GuidHeapBuilder m_guids;
    util::BlobHeapBuilder m_blobs;
    std::array<util::TableStreamBuilder::Rows, util::maxTableCount> m_tables;
};

// -----------------------------------------------------------------------------
// Sequence points blob builder
// -----------------------------------------------------------------------------

// Builds a SequencePoints blob (Portable PDB spec, 2.6). The sequence points are added with absolute IL offsets
// and positions, and the builder computes the deltas that the blob encodes.
class SequencePointsBlobBuilder
{
  public:

    // Sets the LocalSignature token written to the header of the blob.
    SequencePointsBlobBuilder &SetLocalSignature(uint32_t token)
    {
        m_localSignature = token;
        return *this;
    }

    // Writes the document row index into the header of the blob instead of the Document column of the
    // MethodDebugInformation row. A document row index of 0 stores a method without a document.
    SequencePointsBlobBuilder &SetInitialDocument(uint32_t documentRid)
    {
        m_initialDocument = documentRid;
        return *this;
    }

    // Adds a sequence point at the given IL offset that covers the position range from the start position to the
    // end position. The end position must not precede the start position, and the IL offsets of the sequence
    // points must be added in ascending order.
    SequencePointsBlobBuilder &AddSequencePoint(uint32_t ilOffset, int32_t startLine, int32_t startColumn,
                                                int32_t endLine, int32_t endColumn)
    {
        Record record;
        record.kind = Record::Kind::SequencePoint;
        record.ilOffset = ilOffset;
        record.startLine = startLine;
        record.startColumn = startColumn;
        record.endLine = endLine;
        record.endColumn = endColumn;
        m_records.push_back(record);
        return *this;
    }

    // Adds a hidden sequence point at the given IL offset.
    SequencePointsBlobBuilder &AddHiddenSequencePoint(uint32_t ilOffset)
    {
        Record record;
        record.kind = Record::Kind::Hidden;
        record.ilOffset = ilOffset;
        m_records.push_back(record);
        return *this;
    }

    // Adds a document record that switches the document at the IL offset of the previous record.
    SequencePointsBlobBuilder &AddDocumentRecord(uint32_t documentRid)
    {
        Record record;
        record.kind = Record::Kind::Document;
        record.documentRid = documentRid;
        m_records.push_back(record);
        return *this;
    }

    // Returns the SequencePoints blob of the added records.
    [[nodiscard]] std::vector<uint8_t> Build() const;

  private:

    struct Record
    {
        enum class Kind : uint8_t
        {
            SequencePoint,
            Hidden,
            Document
        };

        Kind kind{Kind::SequencePoint};
        uint32_t ilOffset{0};
        int32_t startLine{0};
        int32_t startColumn{0};
        int32_t endLine{0};
        int32_t endColumn{0};
        uint32_t documentRid{0};
    };

    uint32_t m_localSignature{0};
    std::optional<uint32_t> m_initialDocument;
    std::vector<Record> m_records;
};

inline std::vector<uint8_t> SequencePointsBlobBuilder::Build() const
{
    std::vector<uint8_t> blob;
    util::AppendCompressedU32(blob, m_localSignature);
    if (m_initialDocument.has_value())
    {
        util::AppendCompressedU32(blob, m_initialDocument.value());
    }

    uint32_t previousIlOffset = 0;
    int32_t previousStartLine = 0;
    int32_t previousStartColumn = 0;
    bool hasPreviousSequencePoint = false;

    for (const Record &record : m_records)
    {
        if (record.kind == Record::Kind::Document)
        {
            // A document record is encoded as an IL offset delta of zero.
            util::AppendCompressedU32(blob, 0);
            util::AppendCompressedU32(blob, record.documentRid);
            continue;
        }

        util::AppendCompressedU32(blob, record.ilOffset - previousIlOffset);
        previousIlOffset = record.ilOffset;

        if (record.kind == Record::Kind::Hidden)
        {
            // A hidden sequence point is encoded as zero line and column deltas.
            util::AppendCompressedU32(blob, 0);
            util::AppendCompressedU32(blob, 0);
            continue;
        }

        const auto deltaLines = static_cast<uint32_t>(record.endLine - record.startLine);
        const int32_t deltaColumns = record.endColumn - record.startColumn;
        util::AppendCompressedU32(blob, deltaLines);
        if (deltaLines == 0)
        {
            // Without a line delta the column delta is unsigned, otherwise it is signed.
            util::AppendCompressedU32(blob, static_cast<uint32_t>(deltaColumns));
        }
        else
        {
            util::AppendCompressedI32(blob, deltaColumns);
        }

        if (hasPreviousSequencePoint)
        {
            // The first sequence point stores the absolute start position; the following ones store the delta
            // from the previous sequence point.
            util::AppendCompressedI32(blob, record.startLine - previousStartLine);
            util::AppendCompressedI32(blob, record.startColumn - previousStartColumn);
        }
        else
        {
            util::AppendCompressedU32(blob, static_cast<uint32_t>(record.startLine));
            util::AppendCompressedU32(blob, static_cast<uint32_t>(record.startColumn));
            hasPreviousSequencePoint = true;
        }

        previousStartLine = record.startLine;
        previousStartColumn = record.startColumn;
    }

    return blob;
}

// -----------------------------------------------------------------------------
// Custom debug information blobs
// -----------------------------------------------------------------------------

// The IL offset of the catch handler of an async method is stored in front of the await blocks of the method. The
// PDB reader skips it, so its value is not significant for the await blocks.
inline constexpr uint32_t asyncCatchHandlerOffset = 0xFFFFFFFF;

// Returns the AsyncMethodSteppingInformation blob of an async method: the IL offset of the catch handler followed
// by the await blocks of the method. Every await block consists of the IL offset where the execution yields, the
// IL offset where it resumes and the compressed RID of the kickoff method.
inline std::vector<uint8_t> MakeAsyncMethodSteppingInfoBlob(const std::vector<DNCDbg::PDB::AsyncAwaitInfoBlock> &awaits,
                                                            uint32_t kickoffMethodRid = 1)
{
    std::vector<uint8_t> blob;
    util::AppendU32(blob, asyncCatchHandlerOffset);
    for (const DNCDbg::PDB::AsyncAwaitInfoBlock &awaitInfo : awaits)
    {
        util::AppendU32(blob, awaitInfo.yieldOffset);
        util::AppendU32(blob, awaitInfo.resumeOffset);
        util::AppendCompressedU32(blob, kickoffMethodRid);
    }
    return blob;
}

} // namespace PdbReaderTestUtil

#endif // UNIT_TESTS_DEBUGINFO_PDBREADER_TEST_UTIL_H
