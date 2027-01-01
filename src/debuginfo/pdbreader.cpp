// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debuginfo/pdbreader.h"
#include "debuginfo/sourcefilemap.h"
#include "utils/filesystem.h"
#include "utils/utftoupper.h"
#include <array>
#include <cstring>
#include <dnmd.h>
#include <fstream>
#include <json/json.hpp>
#include <limits>
#include <string_view>

#define MINIZ_NO_ARCHIVE_APIS
#include <miniz/miniz.h>

namespace DNCDbg::PDBReader
{

namespace
{

// Hash and equality for mdcursor_t so it can be stored in unordered_set
struct MDCursorHash
{
    size_t operator()(const mdcursor_t &c) const noexcept
    {
        return std::hash<intptr_t>{}(c._reserved1) ^ (std::hash<intptr_t>{}(c._reserved2) << 1U);
    }
};

struct MDCursorEqual
{
    bool operator()(const mdcursor_t &a, const mdcursor_t &b) const noexcept
    {
        return a._reserved1 == b._reserved1 && a._reserved2 == b._reserved2;
    }
};

// GUIDs are taken from Roslyn source code:
// https://github.com/dotnet/roslyn/blob/afd10305a37c0ffb2cfb2c2d8446154c68cfa87a/src/Dependencies/CodeAnalysis.Debugging/PortableCustomDebugInfoKinds.cs#L14
// {6DA9A61E-F8C7-4874-BE62-68BC5630DF71}
constexpr std::array<uint8_t, 16> guidStateMachineHoistedLocalScopes{
    0x1e, 0xa6, 0xa9,
    0x6d, // Data1 (0x6DA9A61E)
    0xc7,
    0xf8, // Data2 (0xF8C7)
    0x74,
    0x48, // Data3 (0x4874)
    0xbe, 0x62, 0x68, 0xbc, 0x56, 0x30, 0xdf,
    0x71 // Data4 (BE62-68BC5630DF71)
};
// {54FD2AC5-E925-401A-9C2A-F94F171072F8}
constexpr std::array<uint8_t, 16> guidAsyncMethodSteppingInformation{
    0xc5, 0x2a, 0xfd,
    0x54, // Data1 (0x54FD2AC5)
    0x25,
    0xe9, // Data2 (0xE925)
    0x1a,
    0x40, // Data3 (0x401A)
    0x9c, 0x2a, 0xf9, 0x4f, 0x17, 0x10, 0x72,
    0xf8 // Data4 (9C2A-F94F171072F8)
};

// https://github.com/dotnet/roslyn/blob/ca7d6c1a040cda9fecd1ffe3720fb971251ace67/src/Dependencies/CodeAnalysis.Debugging/PortableCustomDebugInfoKinds.cs#L22
// {0E8A571B-6926-466E-B4AD-8AB04611F5FE}
constexpr std::array<uint8_t, 16> guidEmbeddedSource{
    0x1b, 0x57, 0x8a,
    0x0e, // Data1 (0x0E8A571B)
    0x26,
    0x69, // Data2 (0x6926)
    0x6e,
    0x46, // Data3 (0x466E)
    0xb4, 0xad, 0x8a, 0xb0, 0x46, 0x11, 0xf5,
    0xfe // Data4 (B4AD-8AB04611F5FE)
};

// https://github.com/dotnet/runtime/blob/main/docs/design/specs/PortablePdb-Metadata.md#document-table-0x30
// | _HashAlgorithm_ field value          | hash field semantics |
// |:-------------------------------------|:---------------------|
// | ff1816ec-aa5e-4d10-87f7-6f4963833460 | SHA-1 hash           |
// | 8829d00f-11b8-4213-878b-770e8597ac16 | SHA-256 hash         |
constexpr std::array<uint8_t, 16> guidSHA1{
    0xec, 0x16, 0x18,
    0xff, // Data1 (0xFF1816EC)
    0x5e,
    0xaa, // Data2 (0xAA5E)
    0x10,
    0x4d, // Data3 (0x4D10)
    0x87, 0xf7, 0x6f, 0x49, 0x63, 0x83, 0x34,
    0x60 // Data4 (87F7-6F4963833460)
};
constexpr std::array<uint8_t, 16> guidSHA256{
    0x0f, 0xd0, 0x29,
    0x88, // Data1 (0x8829D00F)
    0xb8,
    0x11, // Data2 (0x11B8)
    0x13,
    0x42, // Data3 (0x4213)
    0x87, 0x8b, 0x77, 0x0e, 0x85, 0x97, 0xac,
    0x16 // Data4 (878B-770E8597AC16)
};

// https://github.com/dotnet/roslyn/blob/c370e641f52fba0168c19b372d220809f37eec8f/src/Dependencies/CodeAnalysis.Debugging/PortableCustomDebugInfoKinds.cs#L21
// {CC110556-A091-4D38-9FEC-25AB9A351A6A}
constexpr std::array<uint8_t, 16> guidSourceLink{
    0x56, 0x05, 0x11,
    0xcc, // Data1 (0xCC110556)
    0x91,
    0xa0, // Data2 (0xA091)
    0x38,
    0x4d, // Data3 (0x4D38)
    0x9f, 0xec, 0x25, 0xab, 0x9a, 0x35, 0x1a,
    0x6a // Data4 (9FEC-25AB9A351A6A)
};

// Constants for parsing StateMachineHoistedLocalScopes blob
constexpr uint32_t uint32Size = 4;
constexpr uint32_t hoistedLocalEntrySize = 8; // 2 uint32 values: startOffset + length
constexpr uint32_t bitShift8 = 8;
constexpr uint32_t bitShift16 = 16;
constexpr uint32_t bitShift24 = 24;

// Constants for compressed integer parsing (ECMA-335 II.23.2 Blobs and sigs)
constexpr uint8_t compressedIntOneByteMask = 0x80;     // Top bit unset: 1-byte encoding
constexpr uint8_t compressedIntTwoBytePattern = 0x80;  // Top 2 bits: 10 = 2-byte encoding
constexpr uint8_t compressedIntFourBytePattern = 0xC0; // Top 3 bits: 110 = 4-byte encoding
constexpr uint8_t compressedIntTwoByteMask = 0xC0;     // Mask for checking 2-byte pattern
constexpr uint8_t compressedIntFourByteMask = 0xE0;    // Mask for checking 4-byte pattern

// Read little-endian uint32 from blob at given offset
uint32_t ReadLittleEndianUInt32(const uint8_t *pBlob, uint32_t offset)
{
    return static_cast<uint32_t>(pBlob[offset]) |
           (static_cast<uint32_t>(pBlob[offset + 1]) << bitShift8) |
           (static_cast<uint32_t>(pBlob[offset + 2]) << bitShift16) |
           (static_cast<uint32_t>(pBlob[offset + 3]) << bitShift24);
}

// Returns the size in bytes of a compressed integer at the given offset, or 0 on error.
// Note, this function only returns the byte count and does not decode the actual value.
uint32_t SkipCompressedInteger(const uint8_t *pBlob, uint32_t offset)
{
    if (pBlob == nullptr)
    {
        return 0;
    }

    const uint8_t firstByte = pBlob[offset];

    // Top bit unset: 1-byte encoding (values 0x00-0x7F)
    if ((firstByte & compressedIntOneByteMask) == 0)
    {
        return 1;
    }

    // Top 2 bits are 10: 2-byte encoding (values 0x80-0x3FFF)
    if ((firstByte & compressedIntTwoByteMask) == compressedIntTwoBytePattern)
    {
        return 2;
    }

    // Top 3 bits are 110: 4-byte encoding (values 0x4000-0x1FFFFFFF)
    if ((firstByte & compressedIntFourByteMask) == compressedIntFourBytePattern)
    {
        return 4;
    }

    // Invalid encoding (top 3 bits are 111)
    return 0;
}

// Decompress a raw deflate (no zlib header/footer) buffer into outBuffer.
// Returns true on success.
bool InflateDeflateBuffer(const uint8_t *pCompressedData, uint32_t compressedSize, std::string &outBuffer,
                          uint32_t uncompressedSize)
{
    if (uncompressedSize == 0)
    {
        outBuffer.clear();
        return true;
    }

    outBuffer.resize(uncompressedSize);

    z_stream stream{};
    // miniz declares z_stream::next_in as const, so the compressed data can be used in place without a copy.
    stream.next_in = pCompressedData;
    stream.avail_in = static_cast<unsigned int>(compressedSize);
    stream.next_out = reinterpret_cast<Bytef *>(outBuffer.data());
    stream.avail_out = static_cast<unsigned int>(uncompressedSize);

    // -MZ_DEFAULT_WINDOW_BITS (raw deflate/no header or footer)
    if (inflateInit2(&stream, -MZ_DEFAULT_WINDOW_BITS) != Z_OK)
    {
        outBuffer.clear();
        return false;
    }

    const int status = inflate(&stream, Z_FINISH);
    inflateEnd(&stream);

    if (status == Z_STREAM_END && stream.total_out == uncompressedSize)
    {
        return true;
    }

    outBuffer.clear();
    return false;
}

// Limit the PDB file size to 4 GB for consistency across platforms, since the metadata reader takes the
// size as a 32-bit value.
constexpr uint64_t maxPdbFileSize = std::numeric_limits<uint32_t>::max();

// Reads the whole PDB file into data. Returns false if the file cannot be opened, is empty, exceeds the
// size limit or cannot be read completely.
bool ReadPdbFileIntoMemory(const std::string &pdbPath, std::vector<uint8_t> &data)
{
#ifdef _WIN32
    const WSTRING wPdbPath = ToUtf16(pdbPath);
    std::ifstream file(wPdbPath.c_str(), std::ios::binary);
#else
    std::ifstream file(pdbPath, std::ios::binary);
#endif // _WIN32
    if (!file.is_open())
    {
        return false;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff fileSize = file.tellg();
    file.seekg(0, std::ios::beg);
    if (fileSize <= 0 || static_cast<uint64_t>(fileSize) > maxPdbFileSize)
    {
        return false;
    }

    data.resize(static_cast<size_t>(fileSize));
    if (!file.read(reinterpret_cast<char *>(data.data()), static_cast<std::streamsize>(data.size())))
    {
        data.clear();
        return false;
    }

    return true;
}

// Creates a metadata handle over the PDB data and verifies that the PDB ID matches pdbId.
// The data must outlive the handle. On success, a previous handle held by pdbHandle is destroyed and replaced.
HRESULT CreateVerifiedPdbHandle(const void *pPDBData, size_t pdbSize, const PDB::Identity &pdbId, mdhandle_t &pdbHandle)
{
    mdhandle_t tmpHandle = nullptr;
    if (!md_create_handle(pPDBData, pdbSize, &tmpHandle))
    {
        return E_FAIL;
    }

    std::array<uint8_t, PDB::identitySize> rawPdbId{};
    size_t size = PDB::identitySize;
    if (!md_get_pdb_id(tmpHandle, &size, rawPdbId.data()) || rawPdbId != pdbId)
    {
        md_destroy_handle(tmpHandle);
        return E_FAIL;
    }

    // Destroy any existing handle before assigning a new one
    if (pdbHandle != nullptr)
    {
        md_destroy_handle(pdbHandle);
    }
    pdbHandle = tmpHandle;
    return S_OK;
}

} // unnamed namespace

HRESULT OpenPDB(const std::string &pdbPath, const PDB::Identity &pdbId, bool loadIntoMemory, MemoryBuffer &memBuffer,
                std::vector<uint8_t> &inMemoryPdb, mdhandle_t &pdbHandle)
{
    if (loadIntoMemory)
    {
        // Read the whole PDB file into memory and use it the same way as an embedded PDB.
        std::vector<uint8_t> tmpData;
        if (!ReadPdbFileIntoMemory(pdbPath, tmpData))
        {
            return E_FAIL;
        }

        const HRESULT hr = CreateVerifiedPdbHandle(tmpData.data(), tmpData.size(), pdbId, pdbHandle);
        if (FAILED(hr))
        {
            return hr;
        }

        inMemoryPdb = std::move(tmpData);
        return S_OK;
    }

    MemoryBuffer tmpBuff;
    if (!tmpBuff.Open(pdbPath))
    {
        return E_FAIL;
    }

    const HRESULT hr = CreateVerifiedPdbHandle(tmpBuff.Data(), tmpBuff.Size(), pdbId, pdbHandle);
    if (FAILED(hr))
    {
        return hr;
    }

    memBuffer = std::move(tmpBuff);
    return S_OK;
}

HRESULT GetSourceFile(mdhandle_t pdbHandle, uint32_t sourceFileIndex, std::string &sourceFilePath,
                      std::string &algorithm, std::string &checksum)
{
    sourceFilePath.clear();
    algorithm.clear();
    checksum.clear();

    if (pdbHandle == nullptr)
    {
        return E_INVALIDARG;
    }

    // Create cursor to the Document table
    mdcursor_t docCursor{};
    uint32_t docCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_Document, &docCursor, &docCount))
    {
        return E_FAIL;
    }

    if (sourceFileIndex >= docCount)
    {
        return E_FAIL;
    }

    if (sourceFileIndex != 0)
    {
        md_cursor_move(&docCursor, static_cast<int32_t>(sourceFileIndex));
    }

    // Get the Name blob from the Document table
    uint8_t const *pNameBlob = nullptr;
    uint32_t blobLen = 0;
    if (!md_get_column_value_as_blob(docCursor, mdtDocument_Name, &pNameBlob, &blobLen))
    {
        return E_FAIL;
    }

    if (pNameBlob == nullptr || blobLen == 0)
    {
        return E_FAIL;
    }

    // First, query the required buffer size
    size_t nameLen = 0;
    md_blob_parse_result_t result = md_parse_document_name(pdbHandle, pNameBlob, blobLen, nullptr, &nameLen);
    if (result != mdbpr_InsufficientBuffer || nameLen == 0)
    {
        return E_FAIL;
    }

    // Parse the document name into the caller-provided buffer, which is usually reused between calls.
    sourceFilePath.assign(nameLen, '\0');
    result = md_parse_document_name(pdbHandle, pNameBlob, blobLen, sourceFilePath.data(), &nameLen);
    if (result != mdbpr_Success)
    {
        sourceFilePath.clear();
        return E_FAIL;
    }

    // Remove null terminator that was included in the length
    if (!sourceFilePath.empty() && sourceFilePath.back() == '\0')
    {
        sourceFilePath.pop_back();
    }

    // The HashAlgorithm and Hash columns are optional in Portable PDBs; a document may
    // legitimately have no hash. Retrieval is therefore best-effort: on any failure or
    // unknown algorithm, algorithm/checksum are left empty (callers guard on emptiness)
    // rather than aborting the whole call, so the source file path is still returned.

    // Get the hash algorithm
    mdguid_t guid{};
    if (md_get_column_value_as_guid(docCursor, mdtDocument_HashAlgorithm, &guid))
    {
        std::string hashAlgo;
        if (std::memcmp(&guid, guidSHA256.data(), sizeof(mdguid_t)) == 0)
        {
            hashAlgo = "SHA256";
        }
        else if (std::memcmp(&guid, guidSHA1.data(), sizeof(mdguid_t)) == 0)
        {
            hashAlgo = "SHA1";
        }

        if (!hashAlgo.empty())
        {
            // Get the hash blob
            uint8_t const *pHashBlob = nullptr;
            uint32_t hashBlobLen = 0;
            if (md_get_column_value_as_blob(docCursor, mdtDocument_Hash, &pHashBlob, &hashBlobLen) &&
                pHashBlob != nullptr &&
                hashBlobLen > 0)
            {
                constexpr std::array<char, 16> hexChars{'0', '1', '2', '3', '4', '5', '6', '7',
                                                        '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
                constexpr uint8_t highNibbleShift = 4;
                constexpr uint8_t lowNibbleMask = 0x0F;
                checksum.reserve(static_cast<size_t>(hashBlobLen) * 2);
                for (uint32_t b = 0; b < hashBlobLen; ++b)
                {
                    // NOLINTBEGIN(cppcoreguidelines-pro-bounds-constant-array-index)
                    // NOLINTBEGIN(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
                    checksum.push_back(hexChars[static_cast<size_t>(pHashBlob[b] >> highNibbleShift)]);
                    checksum.push_back(hexChars[static_cast<size_t>(pHashBlob[b] & lowNibbleMask)]);
                    // NOLINTEND(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
                    // NOLINTEND(cppcoreguidelines-pro-bounds-constant-array-index)
                }
                algorithm = std::move(hashAlgo);
            }
        }
    }

    if (!SourceFileMap::IsEmpty())
    {
        // The path has been parsed into the caller's buffer, so apply the mapping only when needed.
        sourceFilePath = SourceFileMap::Path(sourceFilePath);
    }

    return S_OK;
}

HRESULT GetAllSourceFiles(mdhandle_t pdbHandle, PDB::SourceNameMap &sourceFileNameToIndices)
{
    sourceFileNameToIndices.clear();

    if (pdbHandle == nullptr)
    {
        return E_INVALIDARG;
    }

    // Create cursor to the Document table
    mdcursor_t docCursor{};
    uint32_t docCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_Document, &docCursor, &docCount))
    {
        return E_FAIL;
    }

    // The map holds at most one entry per document, so reserve the buckets once to avoid rehashing.
    sourceFileNameToIndices.reserve(docCount);

    // The document name buffer is reused between iterations, so parsing the next name reuses
    // the existing string capacity instead of allocating a new string for every document.
    std::string docFilePath;
    // The path mapping is constant during the scan; check it once instead of once per document.
    const bool hasSourceFileMap = !SourceFileMap::IsEmpty();

    // Iterate through all documents
    for (uint32_t i = 0; i < docCount; ++i)
    {
        // Get the Name blob from the Document table
        uint8_t const *pNameBlob = nullptr;
        uint32_t blobLen = 0;
        if (!md_get_column_value_as_blob(docCursor, mdtDocument_Name, &pNameBlob, &blobLen))
        {
            md_cursor_move(&docCursor, 1);
            continue;
        }

        if (pNameBlob == nullptr || blobLen == 0)
        {
            md_cursor_move(&docCursor, 1);
            continue;
        }

        // First, query the required buffer size
        size_t nameLen = 0;
        md_blob_parse_result_t result = md_parse_document_name(pdbHandle, pNameBlob, blobLen, nullptr, &nameLen);
        if (result != mdbpr_InsufficientBuffer || nameLen == 0)
        {
            md_cursor_move(&docCursor, 1);
            continue;
        }

        // Parse the document name into the reused buffer
        docFilePath.assign(nameLen, '\0');
        result = md_parse_document_name(pdbHandle, pNameBlob, blobLen, docFilePath.data(), &nameLen);
        if (result != mdbpr_Success)
        {
            md_cursor_move(&docCursor, 1);
            continue;
        }

        // Remove null terminator that was included in the length
        if (!docFilePath.empty() && docFilePath.back() == '\0')
        {
            docFilePath.pop_back();
        }

        // Map the full document path before extracting the file name, so the lookup
        // key matches the mapped paths returned to the client (see GetSourceFile()).
        // When no mapping is configured, skip constructing a full path copy and take the file name
        // directly from the reused buffer.
        std::string sourceFileName;
        if (!hasSourceFileMap)
        {
            sourceFileName = GetFileName(docFilePath);
        }
        else
        {
            sourceFileName = GetFileName(SourceFileMap::Path(docFilePath));
        }
#ifdef CASE_INSENSITIVE_FILENAME_COLLISION
        sourceFileName = ToUppercase(sourceFileName);
#endif

        // try_emplace() moves the name into the new map node, and leaves it untouched when the name
        // is already present, so no key copy is made in either case.
        sourceFileNameToIndices.try_emplace(std::move(sourceFileName)).first->second.push_back(i);
        md_cursor_move(&docCursor, 1);
    }

    return S_OK;
}

HRESULT GetMethodsRanges(mdhandle_t pdbHandle, const std::unordered_set<mdMethodDef> &constrTokens,
                         std::unordered_map<uint32_t, std::vector<PDB::MethodRange>> &srcMethodRanges)
{
    srcMethodRanges.clear();

    if (pdbHandle == nullptr)
    {
        return E_INVALIDARG;
    }

    // Create cursor to the Document table
    mdcursor_t docCursor{};
    uint32_t docCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_Document, &docCursor, &docCount))
    {
        return E_FAIL;
    }

    // Reserve space for all sources
    srcMethodRanges.reserve(docCount);

    // Create cursor to the MethodDebugInformation table
    mdcursor_t mdiCursor{};
    uint32_t mdiCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_MethodDebugInformation, &mdiCursor, &mdiCount))
    {
        return E_FAIL;
    }

    // The sequence points buffer is reused between methods to avoid a heap allocation for each one;
    // it grows only when a larger buffer is needed.
    SequencePointsBuffer seqPointsBuffer;

    // Iterate through all method debug information entries
    for (uint32_t i = 1; i <= mdiCount; ++i)
    {
        const mdToken methodToken = TokenFromRid(i, mdtMethodDef);

        // Get the SequencePoints blob
        uint8_t const *pSeqPointsBlob = nullptr;
        uint32_t blobLen = 0;
        if (!md_get_column_value_as_blob(mdiCursor, mdtMethodDebugInformation_SequencePoints, &pSeqPointsBlob,
                                         &blobLen))
        {
            md_cursor_move(&mdiCursor, 1);
            continue;
        }

        if (pSeqPointsBlob == nullptr || blobLen == 0)
        {
            md_cursor_move(&mdiCursor, 1);
            continue;
        }

        // First, query the required buffer size
        size_t bufferLen = 0;
        md_blob_parse_result_t result =
            md_parse_sequence_points(mdiCursor, pSeqPointsBlob, blobLen, nullptr, &bufferLen);
        if (result != mdbpr_InsufficientBuffer || bufferLen == 0)
        {
            md_cursor_move(&mdiCursor, 1);
            continue;
        }

        md_sequence_points_t *pSeqPoints = seqPointsBuffer.Reserve(bufferLen);
        result = md_parse_sequence_points(mdiCursor, pSeqPointsBlob, blobLen, pSeqPoints, &bufferLen);
        if (result != mdbpr_Success)
        {
            md_cursor_move(&mdiCursor, 1);
            continue;
        }

        // Extract line range from sequence points
        int32_t startLine = 0;
        int32_t startColumn = 0;
        int32_t endLine = 0;
        int32_t endColumn = 0;
        bool foundFirst = false;
        // Document token and index in sourceFiles vector returned by GetAllSourceFiles() method
        mdToken docToken{};
        uint32_t docIndex = 0;

        if (!md_cursor_to_token(pSeqPoints->document, &docToken) || IsNilToken(docToken))
        {
            // Document might be null for methods without source
            md_cursor_move(&mdiCursor, 1);
            continue;
        }
        docIndex = RidFromToken(docToken) - 1;

        // Check if this method is a constructor
        const bool isCtor = constrTokens.find(methodToken) != constrTokens.cend();

        for (uint32_t j = 0; j < pSeqPoints->record_count; ++j)
        {
            const auto &record = pSeqPoints->records[j];

            if (record.kind == md_sequence_points_t::record_t::mdsp_DocumentRecord)
            {
                // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
                if (!md_cursor_to_token(record.document.document, &docToken))
                {
                    continue;
                }
                docIndex = RidFromToken(docToken) - 1;

                continue;
            }

            if (record.kind == md_sequence_points_t::record_t::mdsp_SequencePointRecord)
            {
                if (!foundFirst)
                {
                    // First sequence point - set start position
                    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
                    startLine = static_cast<int32_t>(record.sequence_point.rolling_start_line);
                    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
                    startColumn = static_cast<int32_t>(record.sequence_point.rolling_start_column);
                    foundFirst = true;
                }
                // Update end position with each sequence point
                // NOLINTBEGIN(cppcoreguidelines-pro-type-union-access)
                endLine = static_cast<int32_t>(record.sequence_point.rolling_start_line +
                                               static_cast<int64_t>(record.sequence_point.delta_lines));
                endColumn = static_cast<int32_t>(record.sequence_point.rolling_start_column +
                                                 record.sequence_point.delta_columns);
                // NOLINTEND(cppcoreguidelines-pro-type-union-access)

                if (isCtor)
                {
                    // Add sequence point range to the source's collection
                    srcMethodRanges[docIndex].emplace_back(methodToken, startLine, endLine, startColumn, endColumn,
                                                           isCtor);
                    foundFirst = false;
                }
            }
        }

        if (!foundFirst || isCtor)
        {
            // No valid sequence points found, or this is a constructor that we add as sequence points
            md_cursor_move(&mdiCursor, 1);
            continue;
        }

        // Add method range to the source's collection
        srcMethodRanges[docIndex].emplace_back(methodToken, startLine, endLine, startColumn, endColumn, isCtor);

        md_cursor_move(&mdiCursor, 1);
    }

    return S_OK;
}

HRESULT GetLocalConstants(mdhandle_t pdbHandle, mdMethodDef methodToken, uint32_t ilOffset,
                          std::vector<PDB::LocalConstant> &localConsts)
{
    localConsts.clear();

    if (pdbHandle == nullptr)
    {
        return E_INVALIDARG;
    }

    // Create cursor to the LocalScope table
    mdcursor_t lscopeCursor{};
    uint32_t lscopeCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_LocalScope, &lscopeCursor, &lscopeCount))
    {
        return E_FAIL;
    }

    // Iterate through all local scopes
    for (uint32_t i = 0; i < lscopeCount; ++i)
    {
        // Get the Method column to check if this scope belongs to our method
        mdToken scopeMethodToken = mdTokenNil;
        if (!md_get_column_value_as_token(lscopeCursor, mdtLocalScope_Method, &scopeMethodToken))
        {
            md_cursor_move(&lscopeCursor, 1);
            continue;
        }

        // Check if this scope belongs to the requested method
        if (scopeMethodToken != methodToken)
        {
            md_cursor_move(&lscopeCursor, 1);
            continue;
        }

        // Get StartOffset and Length to check IL offset range
        uint32_t startOffset = 0;
        uint32_t length = 0;
        if (!md_get_column_value_as_constant(lscopeCursor, mdtLocalScope_StartOffset, &startOffset) ||
            !md_get_column_value_as_constant(lscopeCursor, mdtLocalScope_Length, &length))
        {
            md_cursor_move(&lscopeCursor, 1);
            continue;
        }

        const uint32_t endOffset = startOffset + length;

        // Check if IL offset is within this scope [startOffset, endOffset)
        if (ilOffset < startOffset || ilOffset >= endOffset)
        {
            md_cursor_move(&lscopeCursor, 1);
            continue;
        }

        // Get the ConstantList range for this scope
        mdcursor_t constCursor{};
        uint32_t constCount = 0;
        if (!md_get_column_value_as_range(lscopeCursor, mdtLocalScope_ConstantList, &constCursor, &constCount))
        {
            md_cursor_move(&lscopeCursor, 1);
            continue;
        }

        // Iterate through all local constants in this scope
        for (uint32_t j = 0; j < constCount; ++j)
        {
            // Get the constant name
            char const *pName = nullptr;
            if (!md_get_column_value_as_utf8(constCursor, mdtLocalConstant_Name, &pName))
            {
                md_cursor_move(&constCursor, 1);
                continue;
            }

            // Get the signature blob
            uint8_t const *pSigBlob = nullptr;
            uint32_t sigLen = 0;
            if (!md_get_column_value_as_blob(constCursor, mdtLocalConstant_Signature, &pSigBlob, &sigLen))
            {
                md_cursor_move(&constCursor, 1);
                continue;
            }

            if (pName != nullptr && pSigBlob != nullptr && sigLen > 0)
            {
                PDB::LocalConstant &localConst = localConsts.emplace_back();
                localConst.name = ToUtf16(pName);
                localConst.signature.assign(pSigBlob, pSigBlob + sigLen);
            }

            md_cursor_move(&constCursor, 1);
        }

        md_cursor_move(&lscopeCursor, 1);
    }

    return S_OK;
}

HRESULT GetLocalVariableName(mdhandle_t pdbHandle, mdMethodDef methodToken, uint32_t ilOffset, uint32_t localVarIndex,
                             WSTRING &localVarName)
{
    localVarName.clear();

    if (pdbHandle == nullptr)
    {
        return E_INVALIDARG;
    }

    // Create cursor to the LocalScope table
    mdcursor_t lscopeCursor{};
    uint32_t lscopeCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_LocalScope, &lscopeCursor, &lscopeCount))
    {
        return E_FAIL;
    }

    // Iterate through all local scopes
    for (uint32_t i = 0; i < lscopeCount; ++i)
    {
        // Get the Method column to check if this scope belongs to our method
        mdToken scopeMethodToken = mdTokenNil;
        if (!md_get_column_value_as_token(lscopeCursor, mdtLocalScope_Method, &scopeMethodToken))
        {
            md_cursor_move(&lscopeCursor, 1);
            continue;
        }

        // Check if this scope belongs to the requested method
        if (scopeMethodToken != methodToken)
        {
            md_cursor_move(&lscopeCursor, 1);
            continue;
        }

        // Get StartOffset and Length to check IL offset range
        uint32_t startOffset = 0;
        uint32_t length = 0;
        if (!md_get_column_value_as_constant(lscopeCursor, mdtLocalScope_StartOffset, &startOffset) ||
            !md_get_column_value_as_constant(lscopeCursor, mdtLocalScope_Length, &length))
        {
            md_cursor_move(&lscopeCursor, 1);
            continue;
        }

        const uint32_t endOffset = startOffset + length;

        // Check if IL offset is within this scope [startOffset, endOffset)
        if (ilOffset < startOffset || ilOffset >= endOffset)
        {
            md_cursor_move(&lscopeCursor, 1);
            continue;
        }

        // Get the VariableList range for this scope
        mdcursor_t varCursor{};
        uint32_t varCount = 0;
        if (!md_get_column_value_as_range(lscopeCursor, mdtLocalScope_VariableList, &varCursor, &varCount))
        {
            md_cursor_move(&lscopeCursor, 1);
            continue;
        }

        // Iterate through all local variables in this scope
        for (uint32_t j = 0; j < varCount; ++j)
        {
            // Check local variable index
            uint32_t index = 0;
            if (!md_get_column_value_as_constant(varCursor, mdtLocalVariable_Index, &index) || index != localVarIndex)
            {
                md_cursor_move(&varCursor, 1);
                continue;
            }

            // Check local variable attributes
            uint32_t attributes = 0;
            constexpr uint32_t debuggerHidden = 0x0001;
            if (!md_get_column_value_as_constant(varCursor, mdtLocalVariable_Attributes, &attributes) ||
                (attributes & debuggerHidden) == debuggerHidden)
            {
                return E_FAIL;
            }

            // Get the variable name
            char const *pName = nullptr;
            if (!md_get_column_value_as_utf8(varCursor, mdtLocalVariable_Name, &pName) || pName == nullptr)
            {
                return E_FAIL;
            }

            localVarName = ToUtf16(pName);
            return S_OK;
        }

        md_cursor_move(&lscopeCursor, 1);
    }

    return E_FAIL;
}

bool IsHoistedLocalInScope(mdhandle_t pdbHandle, mdMethodDef methodToken, uint32_t ilOffset, uint32_t hoistedLocalIndex)
{
    // Fail-open: return true (in scope) if we can't check, to show variable by default
    if (pdbHandle == nullptr)
    {
        return true;
    }

    // Create cursor to the CustomDebugInformation table
    mdcursor_t cdiCursor{};
    uint32_t cdiCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_CustomDebugInformation, &cdiCursor, &cdiCount))
    {
        return true;
    }

    // Iterate through all custom debug information
    for (uint32_t i = 0; i < cdiCount; ++i)
    {
        // Get the Parent column to check if this information belongs to our method
        mdToken cdiMethodToken = mdTokenNil;
        if (!md_get_column_value_as_token(cdiCursor, mdtCustomDebugInformation_Parent, &cdiMethodToken) ||
            cdiMethodToken != methodToken)
        {
            md_cursor_move(&cdiCursor, 1);
            continue;
        }

        // Get the Kind column to check if this information belongs to hoisted locals
        mdguid_t guid{};
        if (!md_get_column_value_as_guid(cdiCursor, mdtCustomDebugInformation_Kind, &guid) ||
            std::memcmp(&guid, guidStateMachineHoistedLocalScopes.data(), sizeof(mdguid_t)) != 0)
        {
            md_cursor_move(&cdiCursor, 1);
            continue;
        }

        // Get the hoisted locals blob
        uint8_t const *pHlBlob = nullptr;
        uint32_t hlBlobSize = 0;
        if (!md_get_column_value_as_blob(cdiCursor, mdtCustomDebugInformation_Value, &pHlBlob, &hlBlobSize) ||
            hlBlobSize == 0)
        {
            break;
        }

        // Parse the hoisted locals blob: a sequence of (uint32 startOffset, uint32 length) pairs without a count
        // prefix. Only the pair addressed by hoistedLocalIndex is read. The byte offset is computed in 64 bits so that
        // it cannot wrap, and it is narrowed to uint32 only after the bounds check.
        const uint64_t entryOffset = static_cast<uint64_t>(hoistedLocalIndex) * hoistedLocalEntrySize;
        if (entryOffset + hoistedLocalEntrySize > hlBlobSize)
        {
            break;
        }
        const auto offset = static_cast<uint32_t>(entryOffset);

        // Note, startOffset and length are stored as uint32 in PDB and are always non-negative
        const uint32_t startOffset = ReadLittleEndianUInt32(pHlBlob, offset);
        const uint32_t length = ReadLittleEndianUInt32(pHlBlob, offset + uint32Size);

        const uint32_t endOffset = startOffset + length;

        // Check if IL offset is within this scope [startOffset, endOffset)
        return ilOffset >= startOffset && ilOffset < endOffset;
    }

    // Fail-open: if we couldn't find scope data for this index, show the variable
    return true;
}

HRESULT GetAsyncMethodSteppingInfo(mdhandle_t pdbHandle, mdMethodDef methodToken,
                                   std::vector<PDB::AsyncAwaitInfoBlock> &awaitInfos)
{
    awaitInfos.clear();

    if (pdbHandle == nullptr)
    {
        return E_INVALIDARG;
    }

    // Create cursor to the CustomDebugInformation table
    mdcursor_t cdiCursor{};
    uint32_t cdiCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_CustomDebugInformation, &cdiCursor, &cdiCount))
    {
        return E_FAIL;
    }

    // Iterate through all custom debug information
    for (uint32_t i = 0; i < cdiCount; ++i)
    {
        // Get the Parent column to check if this information belongs to our method
        mdToken cdiMethodToken = mdTokenNil;
        if (!md_get_column_value_as_token(cdiCursor, mdtCustomDebugInformation_Parent, &cdiMethodToken) ||
            cdiMethodToken != methodToken)
        {
            md_cursor_move(&cdiCursor, 1);
            continue;
        }

        // Get the Kind column to check if this is async method stepping information
        mdguid_t guid{};
        if (!md_get_column_value_as_guid(cdiCursor, mdtCustomDebugInformation_Kind, &guid) ||
            std::memcmp(&guid, guidAsyncMethodSteppingInformation.data(), sizeof(mdguid_t)) != 0)
        {
            md_cursor_move(&cdiCursor, 1);
            continue;
        }

        // Get the async method stepping blob
        // Format: catchHandlerOffset (4 bytes) followed by sequence of:
        //   yieldOffset (4 bytes) + resumeOffset (4 bytes) + kickoffMethodRid (compressed integer)
        uint8_t const *pAsyncBlob = nullptr;
        uint32_t asyncBlobSize = 0;
        if (!md_get_column_value_as_blob(cdiCursor, mdtCustomDebugInformation_Value, &pAsyncBlob, &asyncBlobSize) ||
            asyncBlobSize < uint32Size)
        {
            return E_FAIL;
        }

        // Skip catch handler offset (first 4 bytes)
        pAsyncBlob += uint32Size;
        asyncBlobSize -= uint32Size;

        // Parse await info blocks: each entry has yield/resume offsets (8 bytes) + compressed RID
        constexpr uint32_t awaitEntryFixedSize = uint32Size * 2; // yieldOffset + resumeOffset

        awaitInfos.reserve(asyncBlobSize / (awaitEntryFixedSize + 1));

        while (asyncBlobSize > awaitEntryFixedSize) // Need fixed part (8 bytes) + at least 1 byte for compressed RID
        {
            const uint32_t yieldOffset = ReadLittleEndianUInt32(pAsyncBlob, 0);
            const uint32_t resumeOffset = ReadLittleEndianUInt32(pAsyncBlob, uint32Size);

            // Skip the kickoff method MethodDef RID (compressed integer)
            const uint32_t ridSize = SkipCompressedInteger(pAsyncBlob, awaitEntryFixedSize);
            if (ridSize == 0 || asyncBlobSize < awaitEntryFixedSize + ridSize)
            {
                return E_FAIL;
            }

            pAsyncBlob += awaitEntryFixedSize + ridSize;
            asyncBlobSize -= awaitEntryFixedSize + ridSize;

            awaitInfos.emplace_back(yieldOffset, resumeOffset);
        }

        break;
    }

    return awaitInfos.empty() ? E_FAIL : S_OK;
}

HRESULT GetLastIlOffset(mdhandle_t pdbHandle, mdMethodDef methodToken, uint32_t &lastIlOffset)
{
    lastIlOffset = 0;

    if (pdbHandle == nullptr)
    {
        return E_INVALIDARG;
    }

    // Create cursor to the MethodDebugInformation table
    mdcursor_t mdiCursor{};
    uint32_t mdiCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_MethodDebugInformation, &mdiCursor, &mdiCount))
    {
        return E_FAIL;
    }

    if (IsNilToken(methodToken))
    {
        return E_INVALIDARG;
    }

    const uint32_t methodIndex = RidFromToken(methodToken) - 1;
    if (methodIndex >= mdiCount)
    {
        return E_INVALIDARG;
    }

    // Move cursor for requested method
    if (methodIndex != 0)
    {
        md_cursor_move(&mdiCursor, static_cast<int32_t>(methodIndex));
    }

    // Get the SequencePoints blob
    uint8_t const *pSeqPointsBlob = nullptr;
    uint32_t blobLen = 0;
    if (!md_get_column_value_as_blob(mdiCursor, mdtMethodDebugInformation_SequencePoints, &pSeqPointsBlob, &blobLen))
    {
        return E_FAIL;
    }

    if (pSeqPointsBlob == nullptr || blobLen == 0)
    {
        return E_FAIL;
    }

    // First, query the required buffer size
    size_t bufferLen = 0;
    md_blob_parse_result_t result = md_parse_sequence_points(mdiCursor, pSeqPointsBlob, blobLen, nullptr, &bufferLen);
    if (result != mdbpr_InsufficientBuffer || bufferLen == 0)
    {
        return E_FAIL;
    }

    SequencePointsBuffer seqPointsBuffer;
    md_sequence_points_t *pSeqPoints = seqPointsBuffer.Reserve(bufferLen);
    result = md_parse_sequence_points(mdiCursor, pSeqPointsBlob, blobLen, pSeqPoints, &bufferLen);
    if (result != mdbpr_Success)
    {
        return E_FAIL;
    }

    bool foundLastIlOffset = false;
    for (int32_t j = static_cast<int32_t>(pSeqPoints->record_count) - 1; j >= 0; --j)
    {
        const auto &record = pSeqPoints->records[j];

        if (record.kind != md_sequence_points_t::record_t::mdsp_SequencePointRecord)
        {
            continue;
        }

        lastIlOffset = record.sequence_point.rolling_il_offset; // NOLINT(cppcoreguidelines-pro-type-union-access)
        foundLastIlOffset = true;
        break;
    }

    return foundLastIlOffset ? S_OK : E_FAIL;
}

HRESULT GetSequencePointByILOffset(mdhandle_t pdbHandle, mdMethodDef methodToken, uint32_t ilOffset,
                                   PDB::SequencePoint &sequencePoint)
{
    sequencePoint.startLine = 0;
    sequencePoint.startColumn = 0;
    sequencePoint.endLine = 0;
    sequencePoint.endColumn = 0;
    sequencePoint.ilOffset = 0;
    sequencePoint.sourceFileIndex = 0;

    if (pdbHandle == nullptr)
    {
        return E_INVALIDARG;
    }

    // Create cursor to the MethodDebugInformation table
    mdcursor_t mdiCursor{};
    uint32_t mdiCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_MethodDebugInformation, &mdiCursor, &mdiCount))
    {
        return E_FAIL;
    }

    if (IsNilToken(methodToken))
    {
        return E_INVALIDARG;
    }

    const uint32_t methodIndex = RidFromToken(methodToken) - 1;
    if (methodIndex >= mdiCount)
    {
        return E_INVALIDARG;
    }

    // Move cursor for requested method
    if (methodIndex != 0)
    {
        md_cursor_move(&mdiCursor, static_cast<int32_t>(methodIndex));
    }

    // Get the SequencePoints blob
    uint8_t const *pSeqPointsBlob = nullptr;
    uint32_t blobLen = 0;
    if (!md_get_column_value_as_blob(mdiCursor, mdtMethodDebugInformation_SequencePoints, &pSeqPointsBlob, &blobLen))
    {
        return E_FAIL;
    }

    if (pSeqPointsBlob == nullptr || blobLen == 0)
    {
        return E_FAIL;
    }

    // First, query the required buffer size
    size_t bufferLen = 0;
    md_blob_parse_result_t result = md_parse_sequence_points(mdiCursor, pSeqPointsBlob, blobLen, nullptr, &bufferLen);
    if (result != mdbpr_InsufficientBuffer || bufferLen == 0)
    {
        return E_FAIL;
    }

    SequencePointsBuffer seqPointsBuffer;
    md_sequence_points_t *pSeqPoints = seqPointsBuffer.Reserve(bufferLen);
    result = md_parse_sequence_points(mdiCursor, pSeqPointsBlob, blobLen, pSeqPoints, &bufferLen);
    if (result != mdbpr_Success)
    {
        return E_FAIL;
    }

    // Document token and index in sourceFiles vector returned by GetAllSourceFiles() method
    mdToken docToken{};
    uint32_t docIndex = 0;

    if (!md_cursor_to_token(pSeqPoints->document, &docToken) || IsNilToken(docToken))
    {
        // Document might be null for methods without source
        return E_FAIL;
    }
    docIndex = RidFromToken(docToken) - 1;
    bool found = false;

    for (uint32_t j = 0; j < pSeqPoints->record_count; ++j)
    {
        const auto &record = pSeqPoints->records[j];

        if (record.kind == md_sequence_points_t::record_t::mdsp_DocumentRecord)
        {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
            if (!md_cursor_to_token(record.document.document, &docToken))
            {
                continue;
            }
            docIndex = RidFromToken(docToken) - 1;

            continue;
        }

        if (record.kind != md_sequence_points_t::record_t::mdsp_SequencePointRecord)
        {
            continue;
        }

        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
        const uint32_t recordIlOffset = record.sequence_point.rolling_il_offset;

        if (recordIlOffset > ilOffset)
        {
            break;
        }

        // NOLINTBEGIN(cppcoreguidelines-pro-type-union-access)
        sequencePoint.startLine = static_cast<int32_t>(record.sequence_point.rolling_start_line);
        sequencePoint.startColumn = static_cast<int32_t>(record.sequence_point.rolling_start_column);
        sequencePoint.endLine = static_cast<int32_t>(record.sequence_point.rolling_start_line +
                                                     static_cast<int64_t>(record.sequence_point.delta_lines));
        sequencePoint.endColumn =
            static_cast<int32_t>(record.sequence_point.rolling_start_column + record.sequence_point.delta_columns);
        // NOLINTEND(cppcoreguidelines-pro-type-union-access)
        sequencePoint.ilOffset = recordIlOffset;
        sequencePoint.sourceFileIndex = docIndex;
        found = true;
    }

    return found ? S_OK : E_FAIL;
}

HRESULT GetNextUserCodeILOffset(mdhandle_t pdbHandle, mdMethodDef methodToken, uint32_t ilOffset,
                                uint32_t &ilNextOffset)
{
    ilNextOffset = 0;

    if (pdbHandle == nullptr)
    {
        return E_INVALIDARG;
    }

    // Create cursor to the MethodDebugInformation table
    mdcursor_t mdiCursor{};
    uint32_t mdiCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_MethodDebugInformation, &mdiCursor, &mdiCount))
    {
        return E_FAIL;
    }

    if (IsNilToken(methodToken))
    {
        return E_INVALIDARG;
    }

    const uint32_t methodIndex = RidFromToken(methodToken) - 1;
    if (methodIndex >= mdiCount)
    {
        return E_INVALIDARG;
    }

    // Move cursor for requested method
    if (methodIndex != 0)
    {
        md_cursor_move(&mdiCursor, static_cast<int32_t>(methodIndex));
    }

    // Get the SequencePoints blob
    uint8_t const *pSeqPointsBlob = nullptr;
    uint32_t blobLen = 0;
    if (!md_get_column_value_as_blob(mdiCursor, mdtMethodDebugInformation_SequencePoints, &pSeqPointsBlob, &blobLen))
    {
        return E_FAIL;
    }

    if (pSeqPointsBlob == nullptr || blobLen == 0)
    {
        return CORDBG_E_CODE_NOT_AVAILABLE; // No user code found
    }

    // First, query the required buffer size
    size_t bufferLen = 0;
    md_blob_parse_result_t result = md_parse_sequence_points(mdiCursor, pSeqPointsBlob, blobLen, nullptr, &bufferLen);
    if (result != mdbpr_InsufficientBuffer || bufferLen == 0)
    {
        return E_FAIL;
    }

    SequencePointsBuffer seqPointsBuffer;
    md_sequence_points_t *pSeqPoints = seqPointsBuffer.Reserve(bufferLen);
    result = md_parse_sequence_points(mdiCursor, pSeqPointsBlob, blobLen, pSeqPoints, &bufferLen);
    if (result != mdbpr_Success)
    {
        return E_FAIL;
    }

    for (uint32_t j = 0; j < pSeqPoints->record_count; ++j)
    {
        const auto &record = pSeqPoints->records[j];

        if (record.kind != md_sequence_points_t::record_t::mdsp_SequencePointRecord)
        {
            continue;
        }

        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
        const uint32_t recordIlOffset = record.sequence_point.rolling_il_offset;

        if (recordIlOffset >= ilOffset)
        {
            ilNextOffset = recordIlOffset;
            return S_OK;
        }
    }

    // No user code found after ilOffset
    return CORDBG_E_CODE_NOT_AVAILABLE;
}

HRESULT GetStepRangeFromILOffset(mdhandle_t pdbHandle, mdMethodDef methodToken, uint32_t ilOffset,
                                 uint32_t &ilStartOffset, uint32_t &ilEndOffset)
{
    ilStartOffset = 0;
    ilEndOffset = 0;

    if (pdbHandle == nullptr)
    {
        return E_INVALIDARG;
    }

    // Create cursor to the MethodDebugInformation table
    mdcursor_t mdiCursor{};
    uint32_t mdiCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_MethodDebugInformation, &mdiCursor, &mdiCount))
    {
        return E_FAIL;
    }

    if (IsNilToken(methodToken))
    {
        return E_INVALIDARG;
    }

    const uint32_t methodIndex = RidFromToken(methodToken) - 1;
    if (methodIndex >= mdiCount)
    {
        return E_INVALIDARG;
    }

    // Move cursor for requested method
    if (methodIndex != 0)
    {
        md_cursor_move(&mdiCursor, static_cast<int32_t>(methodIndex));
    }

    // Get the SequencePoints blob
    uint8_t const *pSeqPointsBlob = nullptr;
    uint32_t blobLen = 0;
    if (!md_get_column_value_as_blob(mdiCursor, mdtMethodDebugInformation_SequencePoints, &pSeqPointsBlob, &blobLen))
    {
        return E_FAIL;
    }

    if (pSeqPointsBlob == nullptr || blobLen == 0)
    {
        return E_FAIL;
    }

    // First, query the required buffer size
    size_t bufferLen = 0;
    md_blob_parse_result_t result = md_parse_sequence_points(mdiCursor, pSeqPointsBlob, blobLen, nullptr, &bufferLen);
    if (result != mdbpr_InsufficientBuffer || bufferLen == 0)
    {
        return E_FAIL;
    }

    SequencePointsBuffer seqPointsBuffer;
    md_sequence_points_t *pSeqPoints = seqPointsBuffer.Reserve(bufferLen);
    result = md_parse_sequence_points(mdiCursor, pSeqPointsBlob, blobLen, pSeqPoints, &bufferLen);
    if (result != mdbpr_Success)
    {
        return E_FAIL;
    }

    bool found = false;
    for (uint32_t j = 0; j < pSeqPoints->record_count; ++j)
    {
        const auto &record = pSeqPoints->records[j];

        if (record.kind != md_sequence_points_t::record_t::mdsp_SequencePointRecord)
        {
            continue;
        }

        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
        const uint32_t recordIlOffset = record.sequence_point.rolling_il_offset;

        if (recordIlOffset <= ilOffset)
        {
            ilStartOffset = recordIlOffset;
            // If returning [recordIlOffset, recordIlOffset] (last sequence point in method), caller should calculate
            // end offset by IL code size
            ilEndOffset = recordIlOffset;
            found = true;
            continue;
        }

        // Could return [0, recordIlOffset] range; this is OK
        ilEndOffset = recordIlOffset;
        found = true;
        break;
    }

    return found ? S_OK : E_FAIL;
}

HRESULT ResolveBreakpoints(mdhandle_t pdbHandle, const std::vector<mdMethodDef> &methodTokens,
                           mdMethodDef nestedMethodToken, uint32_t sourceFileIndex, int32_t sourceLine,
                           int32_t sourceColumn, std::vector<PDB::ResolvedBreakpoint> &resolvedBreakpoints,
                           SequencePointsBuffer &seqPointsBuffer)
{
    resolvedBreakpoints.clear();

    if (pdbHandle == nullptr || methodTokens.empty())
    {
        return E_INVALIDARG;
    }

    resolvedBreakpoints.reserve(methodTokens.size());

    // One cursor to the MethodDebugInformation table is created and copied per lookup below, since the
    // table and its row count do not change while resolving breakpoints.
    mdcursor_t mdiBaseCursor{};
    uint32_t mdiCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_MethodDebugInformation, &mdiBaseCursor, &mdiCount))
    {
        return E_FAIL;
    }

    enum class Position : uint8_t
    {
        First,
        Last
    };

    const auto SequencePointForSourceLine = [&](Position reqPos, mdMethodDef methodToken,
                                                PDB::SequencePoint &nearestSP) -> HRESULT
    {
        mdcursor_t mdiCursor = mdiBaseCursor;

        if (IsNilToken(methodToken))
        {
            return E_INVALIDARG;
        }

        const uint32_t methodIndex = RidFromToken(methodToken) - 1;
        if (methodIndex >= mdiCount)
        {
            return E_INVALIDARG;
        }

        // Move cursor for requested method
        if (methodIndex != 0)
        {
            md_cursor_move(&mdiCursor, static_cast<int32_t>(methodIndex));
        }

        // Get the SequencePoints blob
        uint8_t const *pSeqPointsBlob = nullptr;
        uint32_t blobLen = 0;
        if (!md_get_column_value_as_blob(mdiCursor, mdtMethodDebugInformation_SequencePoints, &pSeqPointsBlob,
                                         &blobLen))
        {
            return E_FAIL;
        }

        if (pSeqPointsBlob == nullptr || blobLen == 0)
        {
            return E_FAIL;
        }

        // First, query the required buffer size
        size_t bufferLen = 0;
        md_blob_parse_result_t result =
            md_parse_sequence_points(mdiCursor, pSeqPointsBlob, blobLen, nullptr, &bufferLen);
        if (result != mdbpr_InsufficientBuffer || bufferLen == 0)
        {
            return E_FAIL;
        }

        md_sequence_points_t *pSeqPoints = seqPointsBuffer.Reserve(bufferLen);
        result = md_parse_sequence_points(mdiCursor, pSeqPointsBlob, blobLen, pSeqPoints, &bufferLen);
        if (result != mdbpr_Success)
        {
            return E_FAIL;
        }

        // Document token and index in sourceFiles vector returned by GetAllSourceFiles() method
        mdToken docToken{};
        uint32_t docIndex = 0;

        if (!md_cursor_to_token(pSeqPoints->document, &docToken) || IsNilToken(docToken))
        {
            // Document might be null for methods without source
            return E_FAIL;
        }
        docIndex = RidFromToken(docToken) - 1;

        // In case nestedMethodToken + sourceLine is part of a constructor (tokenNum > 1), we could have cases:
        // 1. type FieldName1 = new Type();
        //    void MethodName() {}; type FieldName2 = new Type(); ...  <-- sourceLine
        // 2. type FieldName1 = new Type(); void MethodName() {}; ...  <-- sourceLine
        //    type FieldName2 = new Type();
        // In the first case, we need to set up a breakpoint in nestedMethodToken's method (MethodName in examples
        // above), in the second case - ignore it.

        // In case nestedMethodToken + sourceLine is in a normal method, we could have cases:
        // 1. ... line without code ...                                <-- sourceLine
        //    void MethodName { ...
        // 2. ... line with code ... void MethodName { ...             <-- sourceLine
        // We need to check if nestedMethodToken's method code is closer to sourceLine than code from methodToken's
        // method. If sourceLine is closer to nestedMethodToken's method code - set up a breakpoint in
        // nestedMethodToken's method.

        bool found = false;

        for (uint32_t j = 0; j < pSeqPoints->record_count; ++j)
        {
            const auto &record = pSeqPoints->records[j];

            if (record.kind == md_sequence_points_t::record_t::mdsp_DocumentRecord)
            {
                // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
                if (!md_cursor_to_token(record.document.document, &docToken))
                {
                    continue;
                }
                docIndex = RidFromToken(docToken) - 1;

                continue;
            }

            if (record.kind != md_sequence_points_t::record_t::mdsp_SequencePointRecord)
            {
                continue;
            }

            // NOLINTBEGIN(cppcoreguidelines-pro-type-union-access)
            const auto startLine = static_cast<int32_t>(record.sequence_point.rolling_start_line);
            const auto startColumn = static_cast<int32_t>(record.sequence_point.rolling_start_column);
            const auto endLine = static_cast<int32_t>(record.sequence_point.rolling_start_line +
                                                      static_cast<int64_t>(record.sequence_point.delta_lines));
            const auto endColumn =
                static_cast<int32_t>(record.sequence_point.rolling_start_column + record.sequence_point.delta_columns);
            // NOLINTEND(cppcoreguidelines-pro-type-union-access)

            // Note, in case of constructors, we must care about source too, since we may have a situation when
            // a field/property has the same line in another source.
            if (sourceFileIndex != docIndex ||
                endLine < sourceLine ||
                (sourceLine == endLine && endColumn < sourceColumn))
            {
                continue;
            }

            if (!found)
            {
                found = true;
            }
            else if (endLine != nearestSP.endLine)
            {
                if ((reqPos != Position::First || endLine >= nearestSP.endLine) &&
                    (reqPos != Position::Last || endLine <= nearestSP.endLine))
                {
                    continue;
                }
            }
            else
            {
                if ((reqPos != Position::First || endColumn >= nearestSP.endColumn) &&
                    (reqPos != Position::Last || endColumn <= nearestSP.endColumn))
                {
                    continue;
                }
            }

            nearestSP.startLine = startLine;
            nearestSP.startColumn = startColumn;
            nearestSP.endLine = endLine;
            nearestSP.endColumn = endColumn;
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
            nearestSP.ilOffset = record.sequence_point.rolling_il_offset;
            nearestSP.sourceFileIndex = docIndex;
        }

        // A method that has no sequence point of the requested source file at or after the requested position
        // cannot be resolved, so the caller does not report a breakpoint for it.
        return found ? S_OK : E_FAIL;
    };

    for (const auto &token : methodTokens)
    {
        PDB::SequencePoint currentSP;
        if (FAILED(SequencePointForSourceLine(Position::First, token, currentSP)))
        {
            continue;
        }

        // Check if nestedMethodToken is within range of currentSP. Example -
        //     await Parallel.ForEachAsync(userHandlers, parallelOptions, async (uri, token) =>   <- breakpoint at
        //     this line
        //     {
        //        await new HttpClient().GetAsync("https://google.com");
        //     });
        // nestedMethodToken here is the anonymous async func, and having a breakpoint at the 1st line should
        // break on the outer call. A nested method without a sequence point at the requested position does not
        // take the breakpoint, so the outer method keeps it.
        PDB::SequencePoint nestedStartSP;
        PDB::SequencePoint nestedEndSP;
        if (nestedMethodToken != 0 &&
            nestedMethodToken != mdMethodDefNil &&
            SUCCEEDED(SequencePointForSourceLine(Position::First, nestedMethodToken, nestedStartSP)) &&
            SUCCEEDED(SequencePointForSourceLine(Position::Last, nestedMethodToken, nestedEndSP)))
        {
            const bool nestedWithinOuter =
                (nestedStartSP.startLine > currentSP.startLine ||
                 (nestedStartSP.startLine == currentSP.startLine &&
                  nestedStartSP.startColumn > currentSP.startColumn)) &&
                (nestedEndSP.endLine < currentSP.endLine ||
                 (nestedEndSP.endLine == currentSP.endLine && nestedEndSP.endColumn < currentSP.endColumn));

            // When a column is provided, the breakpoint belongs to the nested method only if the column is at/after
            // the nested method's start column. When no column is provided (sourceColumn == 0), the breakpoint
            // belongs to the outer method (same behavior as before column support was added).
            const bool columnInNested = (sourceColumn != 0) && (sourceColumn >= nestedStartSP.startColumn);

            if (nestedWithinOuter && !columnInNested)
            {
                resolvedBreakpoints.emplace_back(token, currentSP.startLine, currentSP.startColumn, currentSP.endLine,
                                                 currentSP.endColumn, currentSP.ilOffset);
                break;
            }

            // Note, sequence points can't partially overlap each other, since the same lexemes can't belong to 2
            // different sequence points. In this case, we can check not the "line" (start line - end line data) but
            // only the "point" (end line data) for the current method sequence point and the first nested method
            // sequence point.
            if (currentSP.endLine > nestedStartSP.endLine ||
                (currentSP.endLine == nestedStartSP.endLine && currentSP.endColumn > nestedStartSP.endColumn))
            {
                resolvedBreakpoints.emplace_back(nestedMethodToken, nestedStartSP.startLine, nestedStartSP.startColumn,
                                                 nestedStartSP.endLine, nestedStartSP.endColumn,
                                                 nestedStartSP.ilOffset);
                // When methodTokens.size() > 1, we can have lines added to multiple constructors. In this case, the
                // result will be the same for all methodTokens. We need unique tokens only for breakpoints, to prevent
                // adding nestedMethodToken multiple times.
                break;
            }
        }

        nestedMethodToken = 0; // Don't check nested block in the next cycle (will have the same results).

        resolvedBreakpoints.emplace_back(token, currentSP.startLine, currentSP.startColumn, currentSP.endLine,
                                         currentSP.endColumn, currentSP.ilOffset);
    }

    return resolvedBreakpoints.empty() ? E_FAIL : S_OK;
}

HRESULT GetStateMachineMethods(mdhandle_t pdbHandle, std::unordered_map<uint32_t, uint32_t> &moveNextToKickoff,
                               std::unordered_map<uint32_t, uint32_t> &kickoffToMoveNext)
{
    moveNextToKickoff.clear();
    kickoffToMoveNext.clear();

    if (pdbHandle == nullptr)
    {
        return E_INVALIDARG;
    }

    // Create cursor to the StateMachineMethod table
    mdcursor_t smmCursor{};
    uint32_t smmCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_StateMachineMethod, &smmCursor, &smmCount) || smmCount == 0)
    {
        return E_FAIL;
    }

    moveNextToKickoff.reserve(smmCount);
    kickoffToMoveNext.reserve(smmCount);

    // Iterate through all state machine method entries
    for (uint32_t i = 0; i < smmCount; ++i)
    {
        mdToken moveNextMethodToken = mdTokenNil;
        if (!md_get_column_value_as_token(smmCursor, mdtStateMachineMethod_MoveNextMethod, &moveNextMethodToken))
        {
            md_cursor_move(&smmCursor, 1);
            continue;
        }

        mdToken kickoffMethodToken = mdTokenNil;
        if (!md_get_column_value_as_token(smmCursor, mdtStateMachineMethod_KickoffMethod, &kickoffMethodToken))
        {
            md_cursor_move(&smmCursor, 1);
            continue;
        }

        moveNextToKickoff.emplace(moveNextMethodToken, kickoffMethodToken);
        kickoffToMoveNext.emplace(kickoffMethodToken, moveNextMethodToken);
        md_cursor_move(&smmCursor, 1);
    }

    return S_OK;
}

HRESULT GetImportsAndAliases(mdhandle_t pdbHandle, mdMethodDef methodToken, uint32_t ilOffset,
                             std::unordered_map<PDB::ImportsKind, std::vector<PDB::Imports>> &pdbImports)
{
    pdbImports.clear();

    if (pdbHandle == nullptr)
    {
        return E_INVALIDARG;
    }

    // Reserve the buckets once for all ImportsKind values instead of rehashing while the imports are added.
    pdbImports.reserve(static_cast<size_t>(PDB::ImportsKind::AliasType));

    // Create cursor to the LocalScope table
    mdcursor_t lscopeCursor{};
    uint32_t lscopeCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_LocalScope, &lscopeCursor, &lscopeCount))
    {
        return E_FAIL;
    }

    // Aligned storage for md_parse_imports() output, shared by all ImportScope rows and grown only when needed.
    AlignedBuffer<md_imports_t> importsStorage;

    // Cycle detection for the ImportScope parent walk. The set is shared by all scopes and cleared
    // before each walk, so its buckets are allocated once per call instead of once per scope.
    std::unordered_set<mdcursor_t, MDCursorHash, MDCursorEqual> visitedImportScopes;

    // Iterate through all local scopes
    for (uint32_t i = 0; i < lscopeCount; ++i)
    {
        // Get the Method column to check if this scope belongs to our method
        mdToken scopeMethodToken = mdTokenNil;
        if (!md_get_column_value_as_token(lscopeCursor, mdtLocalScope_Method, &scopeMethodToken))
        {
            md_cursor_move(&lscopeCursor, 1);
            continue;
        }

        // Check if this scope belongs to the requested method
        if (scopeMethodToken != methodToken)
        {
            md_cursor_move(&lscopeCursor, 1);
            continue;
        }

        // Get StartOffset and Length to check IL offset range
        uint32_t startOffset = 0;
        uint32_t length = 0;
        if (!md_get_column_value_as_constant(lscopeCursor, mdtLocalScope_StartOffset, &startOffset) ||
            !md_get_column_value_as_constant(lscopeCursor, mdtLocalScope_Length, &length))
        {
            md_cursor_move(&lscopeCursor, 1);
            continue;
        }

        const uint32_t endOffset = startOffset + length;

        // Check if IL offset is within this scope [startOffset, endOffset)
        if (ilOffset < startOffset || ilOffset >= endOffset)
        {
            md_cursor_move(&lscopeCursor, 1);
            continue;
        }

        mdcursor_t importScopeCursor{};
        if (!md_get_column_value_as_cursor(lscopeCursor, mdtLocalScope_ImportScope, &importScopeCursor))
        {
            md_cursor_move(&lscopeCursor, 1);
            continue;
        }

        // Walk the ImportScope chain following the Parent column up to the root.
        visitedImportScopes.clear();

        // Advance importScopeCursor to its Parent. Returns false (and leaves
        // the cursor unchanged) if there is no parent or the read fails,
        // signaling that the walk should stop.
        const auto moveToParent = [&importScopeCursor]() -> bool
        {
            mdcursor_t parentCursor{};
            if (!md_get_column_value_as_cursor(importScopeCursor, mdtImportScope_Parent, &parentCursor))
            {
                return false;
            }
            importScopeCursor = parentCursor;
            return true;
        };

        // A null/empty cursor means no (more) import scope to process
        while (importScopeCursor._reserved1 != 0 || importScopeCursor._reserved2 != 0)
        {
            // Stop if we've already visited this cursor (cycle protection)
            if (!visitedImportScopes.insert(importScopeCursor).second)
            {
                break;
            }

            // Get the Imports blob for this ImportScope row
            uint8_t const *pImportBlob = nullptr;
            uint32_t blobLen = 0;
            if (!md_get_column_value_as_blob(importScopeCursor, mdtImportScope_Imports, &pImportBlob, &blobLen) ||
                pImportBlob == nullptr ||
                blobLen == 0)
            {
                // No imports blob on this row; try to follow the parent chain.
                if (!moveToParent())
                {
                    break;
                }
                continue;
            }

            // First, query the required buffer size
            size_t bufferLen = 0;
            md_blob_parse_result_t result = md_parse_imports(pdbHandle, pImportBlob, blobLen, nullptr, &bufferLen);
            if (result != mdbpr_InsufficientBuffer || bufferLen == 0)
            {
                if (!moveToParent())
                {
                    break;
                }
                continue;
            }

            auto *pImports = importsStorage.Reserve(bufferLen);

            result = md_parse_imports(pdbHandle, pImportBlob, blobLen, pImports, &bufferLen);
            if (result != mdbpr_Success)
            {
                if (!moveToParent())
                {
                    break;
                }
                continue;
            }

            for (uint32_t k = 0; k < pImports->count; ++k)
            {
                const auto &entry = pImports->imports[k];

                switch (entry.kind)
                {
                    case md_imports__::imports_t::kind_t::mdidk_ImportNamespace:
                    {
                        auto &vec = pdbImports[PDB::ImportsKind::ImportNamespace];
                        vec.emplace_back();
                        vec.back().targetNamespace = std::string(entry.target_namespace, entry.target_namespace_len);
                        break;
                    }
                    case md_imports__::imports_t::kind_t::mdidk_ImportAssemblyNamespace:
                    {
                        auto &vec = pdbImports[PDB::ImportsKind::ImportAssemblyNamespace];
                        vec.emplace_back();
                        vec.back().targetNamespace = std::string(entry.target_namespace, entry.target_namespace_len);
                        vec.back().token = entry.assembly;
                        break;
                    }
                    case md_imports__::imports_t::kind_t::mdidk_ImportType:
                    {
                        auto &vec = pdbImports[PDB::ImportsKind::ImportType];
                        vec.emplace_back();
                        vec.back().token = entry.target_type;
                        break;
                    }
                    case md_imports__::imports_t::kind_t::mdidk_ImportXmlNamespace:
                    {
                        auto &vec = pdbImports[PDB::ImportsKind::ImportXmlNamespace];
                        vec.emplace_back();
                        vec.back().alias = std::string(entry.alias, entry.alias_len);
                        vec.back().targetNamespace = std::string(entry.target_namespace, entry.target_namespace_len);
                        break;
                    }
                    case md_imports__::imports_t::kind_t::mdidk_ImportAssemblyReferenceAlias:
                    {
                        auto &vec = pdbImports[PDB::ImportsKind::ImportAssemblyReferenceAlias];
                        vec.emplace_back();
                        vec.back().alias = std::string(entry.alias, entry.alias_len);
                        break;
                    }
                    case md_imports__::imports_t::kind_t::mdidk_AliasAssemblyReference:
                    {
                        auto &vec = pdbImports[PDB::ImportsKind::AliasAssemblyReference];
                        vec.emplace_back();
                        vec.back().alias = std::string(entry.alias, entry.alias_len);
                        vec.back().token = entry.assembly;
                        break;
                    }
                    case md_imports__::imports_t::kind_t::mdidk_AliasNamespace:
                    {
                        auto &vec = pdbImports[PDB::ImportsKind::AliasNamespace];
                        vec.emplace_back();
                        vec.back().alias = std::string(entry.alias, entry.alias_len);
                        vec.back().targetNamespace = std::string(entry.target_namespace, entry.target_namespace_len);
                        break;
                    }
                    case md_imports__::imports_t::kind_t::mdidk_AliasAssemblyNamespace:
                    {
                        auto &vec = pdbImports[PDB::ImportsKind::AliasAssemblyNamespace];
                        vec.emplace_back();
                        vec.back().alias = std::string(entry.alias, entry.alias_len);
                        vec.back().token = entry.assembly;
                        vec.back().targetNamespace = std::string(entry.target_namespace, entry.target_namespace_len);
                        break;
                    }
                    case md_imports__::imports_t::kind_t::mdidk_AliasType:
                    {
                        auto &vec = pdbImports[PDB::ImportsKind::AliasType];
                        vec.emplace_back();
                        vec.back().alias = std::string(entry.alias, entry.alias_len);
                        vec.back().token = entry.target_type;
                        break;
                    }
                    default:
                        break;
                }
            }

            // Follow the Parent column to the enclosing ImportScope, if any
            if (!moveToParent())
            {
                break;
            }
        }

        md_cursor_move(&lscopeCursor, 1);
    }

    return S_OK;
}

HRESULT GetGotoTarget(mdhandle_t pdbHandle, mdMethodDef methodToken, int32_t line, int32_t column,
                      PDB::SequencePoint &sequencePoint, std::string &output)
{
    sequencePoint.startLine = 0;
    sequencePoint.startColumn = 0;
    sequencePoint.endLine = 0;
    sequencePoint.endColumn = 0;
    sequencePoint.ilOffset = 0;
    sequencePoint.sourceFileIndex = 0;
    output.clear();

    if (pdbHandle == nullptr)
    {
        return E_INVALIDARG;
    }

    // Create cursor to the MethodDebugInformation table
    mdcursor_t mdiCursor{};
    uint32_t mdiCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_MethodDebugInformation, &mdiCursor, &mdiCount))
    {
        return E_FAIL;
    }

    if (IsNilToken(methodToken))
    {
        return E_INVALIDARG;
    }

    const uint32_t methodIndex = RidFromToken(methodToken) - 1;
    if (methodIndex >= mdiCount)
    {
        return E_INVALIDARG;
    }

    // Move cursor for requested method
    if (methodIndex != 0)
    {
        md_cursor_move(&mdiCursor, static_cast<int32_t>(methodIndex));
    }

    // Get the SequencePoints blob
    uint8_t const *pSeqPointsBlob = nullptr;
    uint32_t blobLen = 0;
    if (!md_get_column_value_as_blob(mdiCursor, mdtMethodDebugInformation_SequencePoints, &pSeqPointsBlob, &blobLen))
    {
        return E_FAIL;
    }

    if (pSeqPointsBlob == nullptr || blobLen == 0)
    {
        return E_FAIL;
    }

    // First, query the required buffer size
    size_t bufferLen = 0;
    md_blob_parse_result_t result = md_parse_sequence_points(mdiCursor, pSeqPointsBlob, blobLen, nullptr, &bufferLen);
    if (result != mdbpr_InsufficientBuffer || bufferLen == 0)
    {
        return E_FAIL;
    }

    SequencePointsBuffer seqPointsBuffer;
    md_sequence_points_t *pSeqPoints = seqPointsBuffer.Reserve(bufferLen);
    result = md_parse_sequence_points(mdiCursor, pSeqPointsBlob, blobLen, pSeqPoints, &bufferLen);
    if (result != mdbpr_Success)
    {
        return E_FAIL;
    }

    // Document token and index in sourceFiles vector returned by GetAllSourceFiles() method
    mdToken docToken{};
    uint32_t docIndex = 0;

    if (!md_cursor_to_token(pSeqPoints->document, &docToken) || IsNilToken(docToken))
    {
        // Document might be null for methods without source
        return E_FAIL;
    }
    docIndex = RidFromToken(docToken) - 1;

    for (uint32_t j = 0; j < pSeqPoints->record_count; ++j)
    {
        const auto &record = pSeqPoints->records[j];

        if (record.kind == md_sequence_points_t::record_t::mdsp_DocumentRecord)
        {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
            if (!md_cursor_to_token(record.document.document, &docToken))
            {
                continue;
            }
            docIndex = RidFromToken(docToken) - 1;

            continue;
        }

        if (record.kind != md_sequence_points_t::record_t::mdsp_SequencePointRecord)
        {
            continue;
        }

        // NOLINTBEGIN(cppcoreguidelines-pro-type-union-access)
        const auto startLine = static_cast<int32_t>(record.sequence_point.rolling_start_line);
        const auto startColumn = static_cast<int32_t>(record.sequence_point.rolling_start_column);
        const auto endLine = static_cast<int32_t>(record.sequence_point.rolling_start_line +
                                                  static_cast<int64_t>(record.sequence_point.delta_lines));
        const auto endColumn =
            static_cast<int32_t>(record.sequence_point.rolling_start_column + record.sequence_point.delta_columns);
        // NOLINTEND(cppcoreguidelines-pro-type-union-access)

        if (line < startLine || line > endLine || (line == endLine && column > endColumn))
        {
            continue;
        }

        if ((line > startLine && line < endLine) ||
            (line == startLine && column >= startColumn) ||
            (line == endLine && column <= endColumn))
        {
            sequencePoint.startLine = startLine;
            sequencePoint.startColumn = startColumn;
            sequencePoint.endLine = endLine;
            sequencePoint.endColumn = endColumn;
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
            sequencePoint.ilOffset = record.sequence_point.rolling_il_offset;
            sequencePoint.sourceFileIndex = docIndex;
            break;
        }

        if (sequencePoint.startLine != 0 && startColumn > sequencePoint.startColumn)
        {
            continue;
        }

        sequencePoint.startLine = startLine;
        sequencePoint.startColumn = startColumn;
        sequencePoint.endLine = endLine;
        sequencePoint.endColumn = endColumn;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
        sequencePoint.ilOffset = record.sequence_point.rolling_il_offset;
        sequencePoint.sourceFileIndex = docIndex;
    }

    if (sequencePoint.startLine == 0)
    {
        output = "No executable code of the debugger's target code type is associated with this line. "
                 "Possible causes include: conditional compilation, compiler optimization, or the target "
                 "architecture of this line is not supported by the current debugger code type.";

        return E_INVALIDARG;
    }

    return S_OK;
}

HRESULT GetEmbeddedSource(mdhandle_t pdbHandle, uint32_t sourceFileIndex, std::string &sourceContent)
{
    sourceContent.clear();

    if (pdbHandle == nullptr)
    {
        return E_INVALIDARG;
    }

    // Build the Document token for the requested source file index.
    // Document table token type is 0x30 (mdtid_Document), rows are 1-based.
    constexpr uint32_t documentTokenType = 0x30000000;
    const mdToken documentToken = TokenFromRid(sourceFileIndex + 1, documentTokenType);

    // Create cursor to the CustomDebugInformation table
    mdcursor_t cdiCursor{};
    uint32_t cdiCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_CustomDebugInformation, &cdiCursor, &cdiCount))
    {
        return E_FAIL;
    }

    // Iterate through all custom debug information entries looking for an
    // EmbeddedSource record whose Parent is the requested document.
    for (uint32_t i = 0; i < cdiCount; ++i)
    {
        // Get the Parent column to check if this information belongs to our document
        mdToken cdiParentToken = mdTokenNil;
        if (!md_get_column_value_as_token(cdiCursor, mdtCustomDebugInformation_Parent, &cdiParentToken) ||
            cdiParentToken != documentToken)
        {
            md_cursor_move(&cdiCursor, 1);
            continue;
        }

        // Get the Kind column to check if this is embedded source information
        mdguid_t guid{};
        if (!md_get_column_value_as_guid(cdiCursor, mdtCustomDebugInformation_Kind, &guid) ||
            std::memcmp(&guid, guidEmbeddedSource.data(), sizeof(mdguid_t)) != 0)
        {
            md_cursor_move(&cdiCursor, 1);
            continue;
        }
        // Get the embedded source blob
        // Format (Roslyn EmbeddedSource):
        //   First 4 bytes: uncompressed size (little-endian uint32)
        //   Remaining bytes: source data
        //   If the uncompressed size is 0: data is stored uncompressed
        //   Otherwise: data is raw deflate-compressed
        uint8_t const *pSrcBlob = nullptr;
        uint32_t srcBlobSize = 0;
        if (!md_get_column_value_as_blob(cdiCursor, mdtCustomDebugInformation_Value, &pSrcBlob, &srcBlobSize) ||
            pSrcBlob == nullptr ||
            srcBlobSize == 0)
        {
            return E_FAIL;
        }

        // Need at least 4 bytes for the uncompressed size
        if (srcBlobSize < 4)
        {
            return E_FAIL;
        }

        const uint32_t uncompressedSize = ReadLittleEndianUInt32(pSrcBlob, 0);
        const uint32_t dataOffset = 4;
        const uint32_t dataSize = srcBlobSize - dataOffset;
        const uint8_t *pSourceData = pSrcBlob + dataOffset;

        if (dataSize == 0)
        {
            // Empty source
            return S_OK;
        }

        if (uncompressedSize == 0)
        {
            // Data is stored uncompressed
            sourceContent.assign(reinterpret_cast<const char *>(pSourceData), dataSize);
            return S_OK;
        }

        // Data is stored compressed (raw deflate)
        if (!InflateDeflateBuffer(pSourceData, dataSize, sourceContent, uncompressedSize))
        {
            return E_FAIL;
        }

        return S_OK;
    }

    // No embedded source found for the requested document
    return E_FAIL;
}

HRESULT ListEmbeddedSources(mdhandle_t pdbHandle, SourceFileIndexWithName &sourceFileIndexWithName)
{
    sourceFileIndexWithName.clear();

    if (pdbHandle == nullptr)
    {
        return E_INVALIDARG;
    }

    // Create cursor to the CustomDebugInformation table
    mdcursor_t cdiCursor{};
    uint32_t cdiCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_CustomDebugInformation, &cdiCursor, &cdiCount))
    {
        return E_FAIL;
    }

    // Create cursor to the Document table
    mdcursor_t docCursorBase{};
    uint32_t docCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_Document, &docCursorBase, &docCount))
    {
        return E_FAIL;
    }

    // Document table token type is 0x30 (mdtid_Document), rows are 1-based
    constexpr uint32_t documentTokenType = 0x30000000;

    // The document name buffer is reused between iterations, so parsing the next name reuses
    // the existing string capacity instead of allocating a new string for every document.
    std::string docFilePath;
    // The path mapping is constant during the scan; check it once instead of once per document.
    const bool hasSourceFileMap = !SourceFileMap::IsEmpty();

    // Iterate through all custom debug information entries looking for an EmbeddedSource record
    for (uint32_t i = 0; i < cdiCount; ++i)
    {
        // Get the Parent column, which references the document this embedded source belongs to;
        // skip entries with a parent outside of the Document table
        mdToken cdiParentToken = mdTokenNil;
        if (!md_get_column_value_as_token(cdiCursor, mdtCustomDebugInformation_Parent, &cdiParentToken) ||
            TypeFromToken(cdiParentToken) != documentTokenType ||
            IsNilToken(cdiParentToken))
        {
            md_cursor_move(&cdiCursor, 1);
            continue;
        }
        const uint32_t docIndex = RidFromToken(cdiParentToken) - 1;

        // Skip if the parent token does not reference a valid document row
        if (docIndex >= docCount)
        {
            md_cursor_move(&cdiCursor, 1);
            continue;
        }

        // Get the Kind column to check if this is embedded source information
        mdguid_t guid{};
        if (!md_get_column_value_as_guid(cdiCursor, mdtCustomDebugInformation_Kind, &guid) ||
            std::memcmp(&guid, guidEmbeddedSource.data(), sizeof(mdguid_t)) != 0)
        {
            md_cursor_move(&cdiCursor, 1);
            continue;
        }

        mdcursor_t docCursor = docCursorBase;
        if (docIndex != 0)
        {
            md_cursor_move(&docCursor, static_cast<int32_t>(docIndex));
        }

        // Get the Name blob from the Document table
        uint8_t const *pNameBlob = nullptr;
        uint32_t blobLen = 0;
        if (!md_get_column_value_as_blob(docCursor, mdtDocument_Name, &pNameBlob, &blobLen))
        {
            md_cursor_move(&cdiCursor, 1);
            continue;
        }

        if (pNameBlob == nullptr || blobLen == 0)
        {
            md_cursor_move(&cdiCursor, 1);
            continue;
        }

        // First, query the required buffer size
        size_t nameLen = 0;
        md_blob_parse_result_t result = md_parse_document_name(pdbHandle, pNameBlob, blobLen, nullptr, &nameLen);
        if (result != mdbpr_InsufficientBuffer || nameLen == 0)
        {
            md_cursor_move(&cdiCursor, 1);
            continue;
        }

        // Parse the document name into the reused buffer
        docFilePath.assign(nameLen, '\0');
        result = md_parse_document_name(pdbHandle, pNameBlob, blobLen, docFilePath.data(), &nameLen);
        if (result != mdbpr_Success)
        {
            md_cursor_move(&cdiCursor, 1);
            continue;
        }

        // Remove null terminator that was included in the length
        if (!docFilePath.empty() && docFilePath.back() == '\0')
        {
            docFilePath.pop_back();
        }

        sourceFileIndexWithName.emplace_back(docIndex,
                                             hasSourceFileMap ? SourceFileMap::Path(docFilePath) : docFilePath);

        md_cursor_move(&cdiCursor, 1);
    }

    return sourceFileIndexWithName.empty() ? E_FAIL : S_OK;
}

HRESULT ListSourceLinkSources(mdhandle_t pdbHandle, SourceFileIndexWithNameAndURL &sourceFileIndexWithNameAndURL)
{
    sourceFileIndexWithNameAndURL.clear();

    if (pdbHandle == nullptr)
    {
        return E_INVALIDARG;
    }

    // SourceLink custom debug information is attached to the module row and contains
    // a JSON object of the form {"documents": {"path-pattern": "url-pattern"}}.
    mdcursor_t cdiCursor{};
    uint32_t cdiCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_CustomDebugInformation, &cdiCursor, &cdiCount))
    {
        return E_FAIL;
    }

    std::string sourceLinkJson;

    // Module table token type is 0x00 (mdtid_Module); the module is always row 1
    constexpr uint32_t moduleTokenType = 0x00000000;
    constexpr mdToken moduleToken = TokenFromRid(1U, moduleTokenType);
    for (uint32_t i = 0; i < cdiCount; ++i)
    {
        mdToken parentToken = mdTokenNil;
        mdguid_t kind{};
        uint8_t const *pValue = nullptr;
        uint32_t valueLength = 0;
        if (md_get_column_value_as_token(cdiCursor, mdtCustomDebugInformation_Parent, &parentToken) &&
            parentToken == moduleToken &&
            md_get_column_value_as_guid(cdiCursor, mdtCustomDebugInformation_Kind, &kind) &&
            std::memcmp(&kind, guidSourceLink.data(), sizeof(mdguid_t)) == 0 &&
            md_get_column_value_as_blob(cdiCursor, mdtCustomDebugInformation_Value, &pValue, &valueLength) &&
            pValue != nullptr &&
            valueLength != 0)
        {
            sourceLinkJson.assign(reinterpret_cast<const char *>(pValue), valueLength);
            break;
        }

        md_cursor_move(&cdiCursor, 1);
    }

    if (sourceLinkJson.empty())
    {
        return E_FAIL;
    }

    // Use ordered_json to preserve the pattern order from the SourceLink JSON.
    nlohmann::ordered_json sourceLink;
    try
    {
        sourceLink = nlohmann::ordered_json::parse(sourceLinkJson);
    }
    catch (const nlohmann::json::exception &)
    {
        return E_FAIL;
    }

    // Refer to the `documents` object in place; `sourceLink` outlives it for the rest of the function.
    const auto documentsIt = sourceLink.find("documents");
    if (documentsIt == sourceLink.cend() || !documentsIt->is_object())
    {
        return E_FAIL;
    }
    const auto &documents = *documentsIt;

    mdcursor_t docCursor{};
    uint32_t docCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_Document, &docCursor, &docCount))
    {
        return E_FAIL;
    }

    // Buffers reused between documents, so their allocated capacity is kept.
    std::string documentPath;
    std::string capture;
    // The path mapping is constant during the scan; check it once instead of once per document.
    const bool hasSourceFileMap = !SourceFileMap::IsEmpty();

    // SourceLink patterns use '*' as a wildcard; the text matched by the '*' in the
    // path pattern is substituted for the '*' in the URL pattern.
    const auto MatchPattern = [](std::string_view path, std::string_view pattern, std::string &capture)
    {
        const size_t wildcard = pattern.find('*');
        if (wildcard == std::string_view::npos)
        {
            capture.clear();
            return path == pattern;
        }

        const std::string_view prefix = pattern.substr(0, wildcard);
        const std::string_view suffix = pattern.substr(wildcard + 1);
        if (path.size() < prefix.size() + suffix.size() ||
            path.compare(0, prefix.size(), prefix) != 0 ||
            path.compare(path.size() - suffix.size(), suffix.size(), suffix) != 0)
        {
            return false;
        }

        capture.assign(path.data() + prefix.size(), path.size() - prefix.size() - suffix.size());
        return true;
    };

    for (uint32_t docIndex = 0; docIndex < docCount; ++docIndex)
    {
        // Get the Name blob from the Document table
        uint8_t const *pNameBlob = nullptr;
        uint32_t blobLength = 0;
        if (!md_get_column_value_as_blob(docCursor, mdtDocument_Name, &pNameBlob, &blobLength) ||
            pNameBlob == nullptr ||
            blobLength == 0)
        {
            md_cursor_move(&docCursor, 1);
            continue;
        }

        // First, query the required buffer size
        size_t nameLength = 0;
        md_blob_parse_result_t parseResult =
            md_parse_document_name(pdbHandle, pNameBlob, blobLength, nullptr, &nameLength);
        if (parseResult != mdbpr_InsufficientBuffer || nameLength == 0)
        {
            md_cursor_move(&docCursor, 1);
            continue;
        }

        // Parse the document name into the reused buffer
        documentPath.assign(nameLength, '\0');
        parseResult = md_parse_document_name(pdbHandle, pNameBlob, blobLength, documentPath.data(), &nameLength);
        if (parseResult != mdbpr_Success)
        {
            md_cursor_move(&docCursor, 1);
            continue;
        }

        // Remove null terminator that was included in the length
        if (!documentPath.empty() && documentPath.back() == '\0')
        {
            documentPath.pop_back();
        }

        // Patterns are tried in order; the first match determines the URL
        for (const auto &[pathPattern, urlPattern] : documents.items())
        {
            if (!urlPattern.is_string())
            {
                continue;
            }

            if (!MatchPattern(documentPath, pathPattern, capture))
            {
                continue;
            }

            std::string url = urlPattern;
            const size_t urlWildcard = url.find('*');
            if (urlWildcard != std::string::npos)
            {
                url.replace(urlWildcard, 1, capture);
            }

            sourceFileIndexWithNameAndURL.emplace_back(
                docIndex, hasSourceFileMap ? SourceFileMap::Path(documentPath) : documentPath, std::move(url));
            break;
        }

        md_cursor_move(&docCursor, 1);
    }

    return sourceFileIndexWithNameAndURL.empty() ? E_FAIL : S_OK;
}

HRESULT GetBreakpointLocations(mdhandle_t pdbHandle, const std::vector<mdMethodDef> &methodTokens,
                               uint32_t sourceFileIndex, const BreakpointLocation &rangeToSearch,
                               std::vector<BreakpointLocation> &locations, SequencePointsBuffer &seqPointsBuffer)
{
    locations.clear();

    if (pdbHandle == nullptr || methodTokens.empty() || rangeToSearch.line <= 0)
    {
        return E_INVALIDARG;
    }

    // At least one location is usually produced for each method that intersects the range.
    locations.reserve(methodTokens.size());

    // Normalize the search range: when the end of the range is not provided (zero), the range
    // covers the rest of the start line (DAP sends a single line for gutter breakpoints).
    const int32_t rangeStartLine = rangeToSearch.line;
    const int32_t rangeStartColumn = rangeToSearch.column;
    const int32_t rangeEndLine = (rangeToSearch.endLine != 0) ? rangeToSearch.endLine : rangeToSearch.line;
    const int32_t rangeEndColumn =
        (rangeToSearch.endColumn != 0) ? rangeToSearch.endColumn : std::numeric_limits<int32_t>::max();

    // Add a location to the result, resolving duplicates:
    // - identical sequence points (constructors may repeat them for the same source) are added only once;
    // - sequence points with the same start but a different end are collapsed into the larger one.
    const auto AddLocation = [&locations](int32_t startLine, int32_t startColumn, int32_t endLine, int32_t endColumn)
    {
        for (auto &location : locations)
        {
            if (location.line != startLine || location.column != startColumn)
            {
                continue;
            }

            // Same start position: keep the larger end
            if (location.endLine < endLine || (location.endLine == endLine && location.endColumn < endColumn))
            {
                location.endLine = endLine;
                location.endColumn = endColumn;
            }
            return;
        }

        locations.push_back(BreakpointLocation{startLine, startColumn, endLine, endColumn});
    };

    // A single cursor to the MethodDebugInformation table is enough for all methods: copy the base
    // cursor and move the copy to the required row.
    mdcursor_t mdiBaseCursor{};
    uint32_t mdiCount = 0;
    if (!md_create_cursor(pdbHandle, mdtid_MethodDebugInformation, &mdiBaseCursor, &mdiCount))
    {
        return S_OK;
    }

    for (const auto &methodToken : methodTokens)
    {
        mdcursor_t mdiCursor = mdiBaseCursor;

        if (IsNilToken(methodToken))
        {
            continue;
        }

        const uint32_t methodIndex = RidFromToken(methodToken) - 1;
        if (methodIndex >= mdiCount)
        {
            continue;
        }

        // Move cursor for requested method
        if (methodIndex != 0)
        {
            md_cursor_move(&mdiCursor, static_cast<int32_t>(methodIndex));
        }

        // Get the SequencePoints blob
        uint8_t const *pSeqPointsBlob = nullptr;
        uint32_t blobLen = 0;
        if (!md_get_column_value_as_blob(mdiCursor, mdtMethodDebugInformation_SequencePoints, &pSeqPointsBlob,
                                         &blobLen))
        {
            continue;
        }

        if (pSeqPointsBlob == nullptr || blobLen == 0)
        {
            continue;
        }

        // First, query the required buffer size
        size_t bufferLen = 0;
        md_blob_parse_result_t result =
            md_parse_sequence_points(mdiCursor, pSeqPointsBlob, blobLen, nullptr, &bufferLen);
        if (result != mdbpr_InsufficientBuffer || bufferLen == 0)
        {
            continue;
        }

        md_sequence_points_t *pSeqPoints = seqPointsBuffer.Reserve(bufferLen);
        result = md_parse_sequence_points(mdiCursor, pSeqPointsBlob, blobLen, pSeqPoints, &bufferLen);
        if (result != mdbpr_Success)
        {
            continue;
        }

        // Document token and index in sourceFiles vector returned by GetAllSourceFiles() method
        mdToken docToken{};
        uint32_t docIndex = 0;

        if (!md_cursor_to_token(pSeqPoints->document, &docToken) || IsNilToken(docToken))
        {
            // Document might be null for methods without source
            continue;
        }
        docIndex = RidFromToken(docToken) - 1;

        for (uint32_t j = 0; j < pSeqPoints->record_count; ++j)
        {
            const auto &record = pSeqPoints->records[j];

            if (record.kind == md_sequence_points_t::record_t::mdsp_DocumentRecord)
            {
                // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
                if (!md_cursor_to_token(record.document.document, &docToken))
                {
                    continue;
                }
                docIndex = RidFromToken(docToken) - 1;

                continue;
            }

            if (record.kind != md_sequence_points_t::record_t::mdsp_SequencePointRecord)
            {
                continue;
            }

            // Note, in case of constructors, we must care about source too, since we may have a situation when
            // a field/property has the same line in another source.
            if (sourceFileIndex != docIndex)
            {
                continue;
            }

            // NOLINTBEGIN(cppcoreguidelines-pro-type-union-access)
            const auto startLine = static_cast<int32_t>(record.sequence_point.rolling_start_line);
            const auto startColumn = static_cast<int32_t>(record.sequence_point.rolling_start_column);
            const auto endLine = static_cast<int32_t>(record.sequence_point.rolling_start_line +
                                                      static_cast<int64_t>(record.sequence_point.delta_lines));
            const auto endColumn =
                static_cast<int32_t>(record.sequence_point.rolling_start_column + record.sequence_point.delta_columns);
            // NOLINTEND(cppcoreguidelines-pro-type-union-access)

            // Skip sequence points that do not intersect the requested range
            if ((endLine < rangeStartLine || (endLine == rangeStartLine && endColumn < rangeStartColumn)) ||
                (startLine > rangeEndLine || (startLine == rangeEndLine && startColumn > rangeEndColumn)))
            {
                continue;
            }

            AddLocation(startLine, startColumn, endLine, endColumn);
        }
    }

    return S_OK;
}

} // namespace DNCDbg::PDBReader
