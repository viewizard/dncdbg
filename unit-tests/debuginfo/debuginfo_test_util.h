// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGINFO_DEBUGINFO_TEST_UTIL_H
#define UNIT_TESTS_DEBUGINFO_DEBUGINFO_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*), used by the debug info tests.
//
// The debug info layer reads the PDB identity and the embedded PDB of a module from the memory image of the
// module, which it reads through ICorDebugProcess::ReadMemory(). The doubles below serve the image from memory,
// so a test builds the module image it needs (see PeImageBuilder) and checks how the debug info layer
// interprets it. The frame doubles provide the stack frames of the stepping functions. The metadata import
// double provides the type definitions and the methods of a module, which the debug sources layer enumerates
// to find the constructors of the module. The module, function and code doubles provide the functions of a
// module and the native code of a function, which the debugger uses to resolve the native address of an IL offset.
//
// The doubles are created and owned by the debuggee state of the tests (see debuginfo_test_stub.h). The member
// variables of a double are public, so a test sets up the state of the debuggee directly and checks what the code
// under test requested. The IUnknown methods keep the reference count of the object, because the code under test
// keeps a reference to ICorDebugModule while the module symbols are loaded, but a double is never destroyed by a
// release of the last reference, so a test can keep using it. The interface methods that the code under test does
// not use return E_NOTIMPL.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "utils/utf.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace DebugInfoTestUtil
{

// -----------------------------------------------------------------------------
// PE image format
// -----------------------------------------------------------------------------

// Signatures and magic values of the structures that the debug info layer reads from a module image.
inline constexpr uint16_t dosMagic = 0x5A4D;
inline constexpr uint32_t ntSignature = 0x00004550; // "PE\0\0"
inline constexpr uint16_t pe32Magic = 0x10B;
inline constexpr uint16_t pe32PlusMagic = 0x20B;
inline constexpr uint32_t rsdsSignature = 0x53445352; // "RSDS"
inline constexpr uint32_t mpdbSignature = 0x4244504D; // "MPDB"

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL), so the QueryInterface() doubles
// compare the requested interface ID with this value themselves.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// Sizes and offsets of the PE structures that the debug info layer reads.
inline constexpr size_t guidSize = 16;
inline constexpr size_t dosLfanewOffset = 60; // Offset of the NT headers address in the DOS header.
inline constexpr size_t ntHeadersOffset = 0x40;
inline constexpr size_t fileHeaderOffset = ntHeadersOffset + sizeof(uint32_t);
inline constexpr size_t fileHeaderSize = 20;
inline constexpr size_t numberOfSectionsOffset = 2;      // In the file header.
inline constexpr size_t sizeOfOptionalHeaderOffset = 16; // In the file header.
inline constexpr size_t optionalHeaderOffset = fileHeaderOffset + fileHeaderSize;
inline constexpr size_t optionalHeaderSizePe32 = 224;
inline constexpr size_t optionalHeaderSizePe32Plus = 240;
inline constexpr size_t debugDirectoryOffsetPe32 = 144;     // Data directory entry 6 of the PE32 header.
inline constexpr size_t debugDirectoryOffsetPe32Plus = 160; // Data directory entry 6 of the PE32+ header.
inline constexpr size_t sectionHeaderSize = 40;
inline constexpr size_t sectionVirtualSizeOffset = 8;
inline constexpr size_t sectionVirtualAddressOffset = 12;
inline constexpr size_t sectionSizeOfRawDataOffset = 16;
inline constexpr size_t sectionPointerToRawDataOffset = 20;
inline constexpr size_t debugDirectoryEntrySize = 28;
inline constexpr size_t debugDirectoryTimeDateStampOffset = 4;
inline constexpr size_t debugDirectoryTypeOffset = 12;
inline constexpr size_t debugDirectorySizeOfDataOffset = 16;
inline constexpr size_t debugDirectoryAddressOfRawDataOffset = 20;
inline constexpr size_t debugDirectoryPointerToRawDataOffset = 24;
inline constexpr size_t rsdsHeaderSize = 24; // Signature, PDB GUID and PDB age.
inline constexpr size_t mpdbHeaderSize = 8;  // Signature and size of the uncompressed PDB.

// Debug directory entry types that the debug info layer processes.
inline constexpr uint32_t debugTypeCodeView = 2;
inline constexpr uint32_t debugTypeEmbeddedPdb = 17;

// RVA of the section that PeImageBuilder creates for the file layout. The section covers the debug directory
// entries together with their raw data blocks, so the section table translates their RVAs to file offsets.
inline constexpr uint32_t fileLayoutSectionRva = 0x2000;

// Rounds `value` up to the next multiple of four.
[[nodiscard]] constexpr size_t AlignTo4(size_t value) noexcept
{
    return (value + 3U) & ~static_cast<size_t>(3U);
}

// Writes `value` into `image` at `offset` in the little-endian byte order used by the PE format. All
// architectures supported by the debugger are little-endian, the same way the packed PE structures of the
// debug info layer are read from the module image.
template <typename T>
void WriteValue(std::vector<uint8_t> &image, size_t offset, T value)
{
    static_assert(std::is_trivially_copyable_v<T>, "PE image values must be trivially copyable");
    std::memcpy(image.data() + offset, &value, sizeof(value));
}

// Appends `value` to `bytes` in the little-endian byte order.
template <typename T>
void AppendValue(std::vector<uint8_t> &bytes, T value)
{
    static_assert(std::is_trivially_copyable_v<T>, "PE image values must be trivially copyable");
    const auto *const pBytes = reinterpret_cast<const uint8_t *>(&value);
    bytes.insert(bytes.end(), pBytes, pBytes + sizeof(value));
}

// Builds the memory image of a module for the debug info tests: the DOS header, the NT headers, the optional
// header with the debug data directory, the debug directory entries and the raw data of the entries.
//
// The debug info layer reads a module image in one of two layouts:
//  - the loaded layout (BuildLoaded()): the module is a loaded PE image, so an RVA is the offset from the
//    module base address and the debug directory data is addressed by the AddressOfRawData field of the debug
//    directory entry. The image has no section table, so the file layout lookup fails;
//  - the file layout (BuildFile()): the module memory holds the PE image as a file, so an RVA is translated
//    to a file offset by the section table and the debug directory data is addressed by the PointerToRawData
//    field of the debug directory entry.
class PeImageBuilder
{
  public:

    // One debug directory entry and the raw data block that it points to.
    struct DebugEntry
    {
        uint32_t type{0};
        uint32_t timeDateStamp{0};
        std::vector<uint8_t> data;
    };

    // `optionalHeaderMagic` selects the PE32 (pe32Magic) or the PE32+ (pe32PlusMagic) optional header.
    explicit PeImageBuilder(uint16_t optionalHeaderMagic_ = pe32Magic)
        : m_optionalHeaderMagic(optionalHeaderMagic_)
    {
    }

    // Adds a debug directory entry of the given type with the raw data block `data`.
    PeImageBuilder &AddDebugEntry(uint32_t type, std::vector<uint8_t> data, uint32_t timeDateStamp = 0)
    {
        m_entries.push_back(DebugEntry{type, timeDateStamp, std::move(data)});
        return *this;
    }

    // Replaces the size of the debug directory that is written into the data directory of the optional header.
    // By default the size of the debug directory entries is written, so the debug info layer reads all of them.
    PeImageBuilder &SetDebugDirectorySize(uint32_t size)
    {
        m_debugDirectorySize = size;
        return *this;
    }

    // Builds the image in the loaded layout.
    [[nodiscard]] std::vector<uint8_t> BuildLoaded() const
    {
        const DataLayout layout = MakeDataLayout(AlignTo4(HeadersEndOffset()));
        std::vector<uint8_t> image(layout.endOffset, 0);

        WriteHeaders(image, 0, static_cast<uint32_t>(layout.entriesOffset), DebugDirectorySize());
        for (size_t index = 0; index < m_entries.size(); ++index)
        {
            const DebugEntry &entry = m_entries.at(index);
            const size_t blockOffset = layout.blockOffsets.at(index);
            // An RVA of the loaded layout is the offset from the module base address, so the data of the entry
            // is addressed by AddressOfRawData only.
            WriteDebugEntry(image, layout.entriesOffset + index * debugDirectoryEntrySize, entry,
                            static_cast<uint32_t>(blockOffset), 0);
            WriteBlock(image, blockOffset, entry);
        }

        return image;
    }

    // Builds the image in the file layout.
    [[nodiscard]] std::vector<uint8_t> BuildFile() const
    {
        const DataLayout layout = MakeDataLayout(AlignTo4(HeadersEndOffset() + sectionHeaderSize));
        std::vector<uint8_t> image(layout.endOffset, 0);

        WriteHeaders(image, 1, fileLayoutSectionRva, DebugDirectorySize());
        // The single section covers the whole data area, so the section table translates the RVA of every
        // debug directory entry to the matching file offset.
        const auto dataSize = static_cast<uint32_t>(layout.endOffset - layout.entriesOffset);
        WriteSectionHeader(image, HeadersEndOffset(), fileLayoutSectionRva, dataSize,
                           static_cast<uint32_t>(layout.entriesOffset));

        for (size_t index = 0; index < m_entries.size(); ++index)
        {
            const DebugEntry &entry = m_entries.at(index);
            const size_t blockOffset = layout.blockOffsets.at(index);
            const auto blockRva = static_cast<uint32_t>(fileLayoutSectionRva + (blockOffset - layout.entriesOffset));
            WriteDebugEntry(image, layout.entriesOffset + index * debugDirectoryEntrySize, entry, blockRva,
                            static_cast<uint32_t>(blockOffset));
            WriteBlock(image, blockOffset, entry);
        }

        return image;
    }

  private:

    // Offsets of the debug directory entries and of the raw data blocks of the entries within the image.
    struct DataLayout
    {
        size_t entriesOffset{0};
        std::vector<size_t> blockOffsets;
        size_t endOffset{0};
    };

    [[nodiscard]] size_t OptionalHeaderSize() const noexcept
    {
        return (m_optionalHeaderMagic == pe32PlusMagic) ? optionalHeaderSizePe32Plus : optionalHeaderSizePe32;
    }

    [[nodiscard]] size_t DebugDirectoryOffset() const noexcept
    {
        return (m_optionalHeaderMagic == pe32PlusMagic) ? debugDirectoryOffsetPe32Plus : debugDirectoryOffsetPe32;
    }

    [[nodiscard]] size_t HeadersEndOffset() const noexcept
    {
        return optionalHeaderOffset + OptionalHeaderSize();
    }

    [[nodiscard]] uint32_t DebugDirectorySize() const noexcept
    {
        return m_debugDirectorySize.value_or(static_cast<uint32_t>(m_entries.size() * debugDirectoryEntrySize));
    }

    // Lays out the debug directory entries and their raw data blocks in the data area that starts at
    // `dataAreaOffset`.
    [[nodiscard]] DataLayout MakeDataLayout(size_t dataAreaOffset) const
    {
        DataLayout layout;
        layout.entriesOffset = dataAreaOffset;

        size_t offset = dataAreaOffset + m_entries.size() * debugDirectoryEntrySize;
        for (const DebugEntry &entry : m_entries)
        {
            offset = AlignTo4(offset);
            layout.blockOffsets.push_back(offset);
            offset += entry.data.size();
        }

        layout.endOffset = offset;
        return layout;
    }

    // Writes the DOS header, the NT headers and the optional header with the debug data directory.
    void WriteHeaders(std::vector<uint8_t> &image, uint16_t numberOfSections, uint32_t debugDirectoryRva,
                      uint32_t debugDirectorySize) const
    {
        WriteValue<uint16_t>(image, 0, dosMagic);
        WriteValue<uint32_t>(image, dosLfanewOffset, ntHeadersOffset);

        WriteValue<uint32_t>(image, ntHeadersOffset, ntSignature);
        WriteValue<uint16_t>(image, fileHeaderOffset + numberOfSectionsOffset, numberOfSections);
        WriteValue<uint16_t>(image, fileHeaderOffset + sizeOfOptionalHeaderOffset,
                             static_cast<uint16_t>(OptionalHeaderSize()));

        WriteValue<uint16_t>(image, optionalHeaderOffset, m_optionalHeaderMagic);
        const size_t dataDirectoryOffset = optionalHeaderOffset + DebugDirectoryOffset();
        WriteValue<uint32_t>(image, dataDirectoryOffset, debugDirectoryRva);
        WriteValue<uint32_t>(image, dataDirectoryOffset + sizeof(uint32_t), debugDirectorySize);
    }

    // Writes a section header that maps a virtual address range to the file offset range of the same size.
    static void WriteSectionHeader(std::vector<uint8_t> &image, size_t sectionOffset, uint32_t virtualAddress,
                                   uint32_t size, uint32_t pointerToRawData)
    {
        constexpr std::array<char, 8> sectionName{'.', 'r', 'd', 'a', 't', 'a', '\0', '\0'};
        std::memcpy(image.data() + sectionOffset, sectionName.data(), sectionName.size());
        WriteValue<uint32_t>(image, sectionOffset + sectionVirtualSizeOffset, size);
        WriteValue<uint32_t>(image, sectionOffset + sectionVirtualAddressOffset, virtualAddress);
        WriteValue<uint32_t>(image, sectionOffset + sectionSizeOfRawDataOffset, size);
        WriteValue<uint32_t>(image, sectionOffset + sectionPointerToRawDataOffset, pointerToRawData);
    }

    // Writes a debug directory entry that points to the raw data block of the entry.
    static void WriteDebugEntry(std::vector<uint8_t> &image, size_t entryOffset, const DebugEntry &entry,
                                uint32_t addressOfRawData, uint32_t pointerToRawData)
    {
        WriteValue<uint32_t>(image, entryOffset + debugDirectoryTimeDateStampOffset, entry.timeDateStamp);
        WriteValue<uint32_t>(image, entryOffset + debugDirectoryTypeOffset, entry.type);
        WriteValue<uint32_t>(image, entryOffset + debugDirectorySizeOfDataOffset,
                             static_cast<uint32_t>(entry.data.size()));
        WriteValue<uint32_t>(image, entryOffset + debugDirectoryAddressOfRawDataOffset, addressOfRawData);
        WriteValue<uint32_t>(image, entryOffset + debugDirectoryPointerToRawDataOffset, pointerToRawData);
    }

    // Writes the raw data block of a debug directory entry.
    static void WriteBlock(std::vector<uint8_t> &image, size_t blockOffset, const DebugEntry &entry)
    {
        if (!entry.data.empty())
        {
            std::memcpy(image.data() + blockOffset, entry.data.data(), entry.data.size());
        }
    }

    uint16_t m_optionalHeaderMagic{pe32Magic};
    std::vector<DebugEntry> m_entries;
    std::optional<uint32_t> m_debugDirectorySize;
};

// -----------------------------------------------------------------------------
// Raw data blocks of the debug directory entries
// -----------------------------------------------------------------------------

// Returns the raw data block of a CodeView debug directory entry: the RSDS signature, the PDB GUID, the PDB
// age and the null-terminated path of the PDB file.
[[nodiscard]] inline std::vector<uint8_t> MakeRsdsData(const std::array<uint8_t, guidSize> &guid, uint32_t age,
                                                       const std::string &pdbPath)
{
    std::vector<uint8_t> data;
    data.reserve(rsdsHeaderSize + pdbPath.size() + 1);
    AppendValue<uint32_t>(data, rsdsSignature);
    data.insert(data.end(), guid.cbegin(), guid.cend());
    AppendValue<uint32_t>(data, age);
    data.insert(data.end(), pdbPath.cbegin(), pdbPath.cend());
    data.push_back(0);
    return data;
}

// Returns the raw data block of an embedded PDB debug directory entry: the MPDB header with the size of the
// uncompressed PDB followed by the raw deflate stream `compressedData` of the embedded PDB.
[[nodiscard]] inline std::vector<uint8_t> MakeMpdbData(uint32_t uncompressedSize,
                                                       const std::vector<uint8_t> &compressedData)
{
    std::vector<uint8_t> data;
    data.reserve(mpdbHeaderSize + compressedData.size());
    AppendValue<uint32_t>(data, mpdbSignature);
    AppendValue<uint32_t>(data, uncompressedSize);
    data.insert(data.end(), compressedData.cbegin(), compressedData.cend());
    return data;
}

// Returns a raw deflate stream (RFC 1951) that expands to `data`. The data is stored in uncompressed deflate
// blocks, which is enough for the embedded PDB tests: this build of miniz has no compression API (see
// MINIZ_NO_DEFLATE_APIS in miniz_export.h), so the compressed stream is assembled here and the debug info layer
// only needs data that can be inflated.
[[nodiscard]] inline std::vector<uint8_t> MakeDeflateStream(const std::vector<uint8_t> &data)
{
    using DataIterator = std::vector<uint8_t>::const_iterator;

    constexpr size_t maxStoredBlockSize = 65535;
    // A stored block header consists of the block flags, the length and the one's complement of the length.
    constexpr size_t storedBlockHeaderSize = 5;

    const size_t blockCount = (data.size() / maxStoredBlockSize) + 1;
    std::vector<uint8_t> stream;
    stream.reserve(data.size() + (blockCount * storedBlockHeaderSize));

    size_t offset = 0;
    do
    {
        const size_t blockSize = std::min(maxStoredBlockSize, data.size() - offset);
        const auto length = static_cast<uint16_t>(blockSize);

        // The final block flag is the lowest bit, the block type 00 (stored, uncompressed) is the next two bits.
        stream.push_back((offset + blockSize == data.size()) ? 0x01 : 0x00);
        AppendValue<uint16_t>(stream, length);
        AppendValue<uint16_t>(stream, static_cast<uint16_t>(~length));

        const auto first = static_cast<DataIterator::difference_type>(offset);
        const auto last = static_cast<DataIterator::difference_type>(offset + blockSize);
        stream.insert(stream.end(), data.cbegin() + first, data.cbegin() + last);

        offset += blockSize;
    }
    while (offset < data.size());

    return stream;
}

// -----------------------------------------------------------------------------
// Fake debuggee objects
// -----------------------------------------------------------------------------

// A read of the memory of the fake process.
struct MemoryReadRequest
{
    CORDB_ADDRESS address{0};
    uint32_t size{0};
};

// Debuggee process with an in-memory image. ReadMemory() serves the bytes of `image` that start at `imageBase`;
// a read that is not fully inside the image fails, the same way a read of memory that the debuggee does not
// have fails. A read at `partialReadAddress` serves only `partialReadBytes` bytes, the same way as the debuggee
// serves a read that reaches past the end of its memory.
class FakeProcess final : public ICorDebugProcess
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugProcess)
        {
            *ppvObject = static_cast<ICorDebugProcess *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugProcess

    HRESULT STDMETHODCALLTYPE ReadMemory(CORDB_ADDRESS address, DWORD size, BYTE *buffer, SIZE_T *read) override
    {
        readRequests.push_back(MemoryReadRequest{address, static_cast<uint32_t>(size)});

        if (read != nullptr)
        {
            *read = 0;
        }

        if (address < imageBase || address - imageBase > image.size() || size > image.size() - (address - imageBase))
        {
            return E_FAIL;
        }

        const auto offset = static_cast<size_t>(address - imageBase);
        uint32_t servedSize = size;
        if (partialReadBytes != 0 && partialReadBytes < size && address == partialReadAddress)
        {
            servedSize = partialReadBytes;
        }

        if (servedSize > 0)
        {
            std::memcpy(buffer, image.data() + offset, servedSize);
        }

        if (read != nullptr)
        {
            *read = servedSize;
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetID(DWORD * /*pdwProcessId*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetHandle(HPROCESS * /*phProcessHandle*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetThread(DWORD /*dwThreadId*/, ICorDebugThread ** /*ppThread*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateObjects(ICorDebugObjectEnum ** /*ppObjects*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsTransitionStub(CORDB_ADDRESS /*address*/, BOOL * /*pbTransitionStub*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsOSSuspended(DWORD /*threadID*/, BOOL * /*pbSuspended*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetThreadContext(DWORD /*threadID*/, ULONG32 /*contextSize*/, BYTE * /*context*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetThreadContext(DWORD /*threadID*/, ULONG32 /*contextSize*/, BYTE * /*context*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE WriteMemory(CORDB_ADDRESS /*address*/, DWORD /*size*/, BYTE * /*buffer*/,
                                          SIZE_T * /*written*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ClearCurrentException(DWORD /*threadID*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnableLogMessages(BOOL /*fOnOff*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ModifyLogSwitch(WCHAR * /*pLogSwitchName*/, LONG /*lLevel*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateAppDomains(ICorDebugAppDomainEnum ** /*ppAppDomains*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ThreadForFiberCookie(DWORD /*fiberCookie*/, ICorDebugThread ** /*ppThread*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetHelperThreadID(DWORD * /*pThreadID*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugController

    HRESULT STDMETHODCALLTYPE Stop(DWORD /*dwTimeoutIgnored*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Continue(BOOL /*fIsOutOfBand*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsRunning(BOOL * /*pbRunning*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE HasQueuedCallbacks(ICorDebugThread * /*pThread*/, BOOL * /*pbQueued*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateThreads(ICorDebugThreadEnum ** /*ppThreads*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetAllThreadsDebugState(CorDebugThreadState /*state*/,
                                                      ICorDebugThread * /*pExceptThisThread*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Detach() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Terminate(UINT /*exitCode*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CanCommitChanges(ULONG /*cSnapshots*/, ICorDebugEditAndContinueSnapshot ** /*pSnapshots*/,
                                               ICorDebugErrorInfoEnum ** /*pError*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CommitChanges(ULONG /*cSnapshots*/, ICorDebugEditAndContinueSnapshot ** /*pSnapshots*/,
                                            ICorDebugErrorInfoEnum ** /*pError*/) override
    {
        return E_NOTIMPL;
    }

    // The memory of the process: the bytes of `image` are readable starting at `imageBase`.
    std::vector<uint8_t> image;
    CORDB_ADDRESS imageBase{0};
    // The reads requested by the code under test, in call order.
    std::vector<MemoryReadRequest> readRequests;
    // The address whose read serves `partialReadBytes` bytes instead of the requested count. A zero byte count
    // disables the partial reads, and a read of at most `partialReadBytes` bytes is served fully, so only a larger
    // read at that address is served partially.
    CORDB_ADDRESS partialReadAddress{0};
    uint32_t partialReadBytes{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Metadata import of a fake module. The double serves the type definitions of the module and the methods of a
// type, so a test controls the methods that the debug sources layer enumerates. The methods of IMetaDataImport
// that the debug sources layer does not use return E_NOTIMPL, the same way as the other doubles; IsValidToken()
// reports FALSE, because the method returns a flag instead of an HRESULT.
class FakeMetaDataImport final : public IMetaDataImport
{
  public:

    // A method of a type definition: the token of the method, the type definition that owns it and the name of
    // the method, for example, ".ctor".
    struct Method
    {
        mdMethodDef token{mdMethodDefNil};
        mdTypeDef owner{mdTypeDefNil};
        DNCDbg::WSTRING name;
    };

    // Adds a type definition to the module.
    void AddType(mdTypeDef typeDef)
    {
        typeDefs.push_back(typeDef);
    }

    // Adds a method with the given name to a type definition.
    void AddMethod(mdTypeDef owner, mdMethodDef token, const DNCDbg::WSTRING &name)
    {
        methods.push_back(Method{token, owner, name});
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_IMetaDataImport)
        {
            *ppvObject = static_cast<IMetaDataImport *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // IMetaDataImport

    void STDMETHODCALLTYPE CloseEnum(HCORENUM hEnum) override
    {
        const auto findIt = std::find_if(enumerations.begin(), enumerations.end(), [&](const Enumeration &enumeration)
        { return static_cast<const void *>(&enumeration) == hEnum; });
        if (findIt != enumerations.end())
        {
            enumerations.erase(findIt);
        }
    }

    HRESULT STDMETHODCALLTYPE CountEnum(HCORENUM /*hEnum*/, ULONG * /*pulCount*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ResetEnum(HCORENUM /*hEnum*/, ULONG /*ulPos*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumTypeDefs(HCORENUM *phEnum, mdTypeDef *rTypeDefs, ULONG cMax,
                                           ULONG *pcTypeDefs) override
    {
        if (phEnum == nullptr || pcTypeDefs == nullptr)
        {
            return E_INVALIDARG;
        }

        if (*phEnum == nullptr)
        {
            *phEnum = CreateEnumeration(std::vector<mdToken>(typeDefs.cbegin(), typeDefs.cend()));
        }

        *pcTypeDefs = NextBatch(*phEnum, rTypeDefs, cMax);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumInterfaceImpls(HCORENUM * /*phEnum*/, mdTypeDef /*td*/, mdInterfaceImpl * /*rImpls*/,
                                                 ULONG /*cMax*/, ULONG * /*pcImpls*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumTypeRefs(HCORENUM * /*phEnum*/, mdTypeRef * /*rTypeRefs*/, ULONG /*cMax*/,
                                           ULONG * /*pcTypeRefs*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE FindTypeDefByName(LPCWSTR /*szTypeDef*/, mdToken /*tkEnclosingClass*/,
                                                mdTypeDef * /*ptd*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetScopeProps(LPWSTR /*szName*/, ULONG /*cchName*/, ULONG * /*pchName*/,
                                            GUID * /*pmvid*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetModuleFromScope(mdModule * /*pmd*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetTypeDefProps(mdTypeDef /*td*/, LPWSTR /*szTypeDef*/, ULONG /*cchTypeDef*/,
                                              ULONG * /*pchTypeDef*/, DWORD * /*pdwTypeDefFlags*/,
                                              mdToken * /*ptkExtends*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetInterfaceImplProps(mdInterfaceImpl /*iiImpl*/, mdTypeDef * /*pClass*/,
                                                    mdToken * /*ptkIface*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetTypeRefProps(mdTypeRef /*tr*/, mdToken * /*ptkResolutionScope*/, LPWSTR /*szName*/,
                                              ULONG /*cchName*/, ULONG * /*pchName*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ResolveTypeRef(mdTypeRef /*tr*/, REFIID /*riid*/, IUnknown ** /*ppIScope*/,
                                             mdTypeDef * /*ptd*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMembers(HCORENUM * /*phEnum*/, mdTypeDef /*cl*/, mdToken * /*rMembers*/,
                                          ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMembersWithName(HCORENUM * /*phEnum*/, mdTypeDef /*cl*/, LPCWSTR /*szName*/,
                                                  mdToken * /*rMembers*/, ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMethods(HCORENUM * /*phEnum*/, mdTypeDef /*cl*/, mdMethodDef * /*rMethods*/,
                                          ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMethodsWithName(HCORENUM *phEnum, mdTypeDef cl, LPCWSTR szName, mdMethodDef *rMethods,
                                                  ULONG cMax, ULONG *pcTokens) override
    {
        if (phEnum == nullptr || pcTokens == nullptr)
        {
            return E_INVALIDARG;
        }

        if (*phEnum == nullptr)
        {
            std::vector<mdToken> tokens;
            if (szName != nullptr)
            {
                for (const Method &method : methods)
                {
                    if (method.owner == cl && method.name == szName)
                    {
                        tokens.push_back(method.token);
                    }
                }
            }
            *phEnum = CreateEnumeration(std::move(tokens));
        }

        *pcTokens = NextBatch(*phEnum, rMethods, cMax);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumFields(HCORENUM * /*phEnum*/, mdTypeDef /*cl*/, mdFieldDef * /*rFields*/,
                                         ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumFieldsWithName(HCORENUM * /*phEnum*/, mdTypeDef /*cl*/, LPCWSTR /*szName*/,
                                                 mdFieldDef * /*rFields*/, ULONG /*cMax*/,
                                                 ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumParams(HCORENUM * /*phEnum*/, mdMethodDef /*mb*/, mdParamDef * /*rParams*/,
                                         ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMemberRefs(HCORENUM * /*phEnum*/, mdToken /*tkParent*/, mdMemberRef * /*rMemberRefs*/,
                                             ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMethodImpls(HCORENUM * /*phEnum*/, mdTypeDef /*td*/, mdToken * /*rMethodBody*/,
                                              mdToken * /*rMethodDecl*/, ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumPermissionSets(HCORENUM * /*phEnum*/, mdToken /*tk*/, DWORD /*dwActions*/,
                                                 mdPermission * /*rPermission*/, ULONG /*cMax*/,
                                                 ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE FindMember(mdTypeDef /*td*/, LPCWSTR /*szName*/, PCCOR_SIGNATURE /*pvSigBlob*/,
                                         ULONG /*cbSigBlob*/, mdToken * /*pmb*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE FindMethod(mdTypeDef /*td*/, LPCWSTR /*szName*/, PCCOR_SIGNATURE /*pvSigBlob*/,
                                         ULONG /*cbSigBlob*/, mdMethodDef * /*pmb*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE FindField(mdTypeDef /*td*/, LPCWSTR /*szName*/, PCCOR_SIGNATURE /*pvSigBlob*/,
                                        ULONG /*cbSigBlob*/, mdFieldDef * /*pmb*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE FindMemberRef(mdTypeRef /*td*/, LPCWSTR /*szName*/, PCCOR_SIGNATURE /*pvSigBlob*/,
                                            ULONG /*cbSigBlob*/, mdMemberRef * /*pmr*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetMethodProps(mdMethodDef /*mb*/, mdTypeDef * /*pClass*/, LPWSTR /*szMethod*/,
                                             ULONG /*cchMethod*/, ULONG * /*pchMethod*/, DWORD * /*pdwAttr*/,
                                             PCCOR_SIGNATURE * /*ppvSigBlob*/, ULONG * /*pcbSigBlob*/,
                                             ULONG * /*pulCodeRVA*/, DWORD * /*pdwImplFlags*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetMemberRefProps(mdMemberRef /*mr*/, mdToken * /*ptk*/, LPWSTR /*szMember*/,
                                                ULONG /*cchMember*/, ULONG * /*pchMember*/,
                                                PCCOR_SIGNATURE * /*ppvSigBlob*/, ULONG * /*pbSig*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumProperties(HCORENUM * /*phEnum*/, mdTypeDef /*td*/, mdProperty * /*rProperties*/,
                                             ULONG /*cMax*/, ULONG * /*pcProperties*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumEvents(HCORENUM * /*phEnum*/, mdTypeDef /*td*/, mdEvent * /*rEvents*/, ULONG /*cMax*/,
                                         ULONG * /*pcEvents*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetEventProps(mdEvent /*ev*/, mdTypeDef * /*pClass*/, LPCWSTR /*szEvent*/,
                                            ULONG /*cchEvent*/, ULONG * /*pchEvent*/, DWORD * /*pdwEventFlags*/,
                                            mdToken * /*ptkEventType*/, mdMethodDef * /*pmdAddOn*/,
                                            mdMethodDef * /*pmdRemoveOn*/, mdMethodDef * /*pmdFire*/,
                                            mdMethodDef * /*rmdOtherMethod*/, ULONG /*cMax*/,
                                            ULONG * /*pcOtherMethod*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMethodSemantics(HCORENUM * /*phEnum*/, mdMethodDef /*mb*/, mdToken * /*rEventProp*/,
                                                  ULONG /*cMax*/, ULONG * /*pcEventProp*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetMethodSemantics(mdMethodDef /*mb*/, mdToken /*tkEventProp*/,
                                                 DWORD * /*pdwSemanticsFlags*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetClassLayout(mdTypeDef /*td*/, DWORD * /*pdwPackSize*/,
                                             COR_FIELD_OFFSET * /*rFieldOffset*/, ULONG /*cMax*/,
                                             ULONG * /*pcFieldOffset*/, ULONG * /*pulClassSize*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFieldMarshal(mdToken /*tk*/, PCCOR_SIGNATURE * /*ppvNativeType*/,
                                              ULONG * /*pcbNativeType*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetRVA(mdToken /*tk*/, ULONG * /*pulCodeRVA*/, DWORD * /*pdwImplFlags*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetPermissionSetProps(mdPermission /*pm*/, DWORD * /*pdwAction*/,
                                                    const void ** /*ppvPermission*/, ULONG * /*pcbPermission*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetSigFromToken(mdSignature /*mdSig*/, PCCOR_SIGNATURE * /*ppvSig*/,
                                              ULONG * /*pcbSig*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetModuleRefProps(mdModuleRef /*mur*/, LPWSTR /*szName*/, ULONG /*cchName*/,
                                                ULONG * /*pchName*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumModuleRefs(HCORENUM * /*phEnum*/, mdModuleRef * /*rModuleRefs*/, ULONG /*cmax*/,
                                             ULONG * /*pcModuleRefs*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetTypeSpecFromToken(mdTypeSpec /*typespec*/, PCCOR_SIGNATURE * /*ppvSig*/,
                                                   ULONG * /*pcbSig*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetNameFromToken(mdToken /*tk*/, MDUTF8CSTR * /*pszUtf8NamePtr*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumUnresolvedMethods(HCORENUM * /*phEnum*/, mdToken * /*rMethods*/, ULONG /*cMax*/,
                                                    ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetUserString(mdString /*stk*/, LPWSTR /*szString*/, ULONG /*cchString*/,
                                            ULONG * /*pchString*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetPinvokeMap(mdToken /*tk*/, DWORD * /*pdwMappingFlags*/, LPWSTR /*szImportName*/,
                                            ULONG /*cchImportName*/, ULONG * /*pchImportName*/,
                                            mdModuleRef * /*pmrImportDLL*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumSignatures(HCORENUM * /*phEnum*/, mdSignature * /*rSignatures*/, ULONG /*cmax*/,
                                             ULONG * /*pcSignatures*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumTypeSpecs(HCORENUM * /*phEnum*/, mdTypeSpec * /*rTypeSpecs*/, ULONG /*cmax*/,
                                            ULONG * /*pcTypeSpecs*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumUserStrings(HCORENUM * /*phEnum*/, mdString * /*rStrings*/, ULONG /*cmax*/,
                                              ULONG * /*pcStrings*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetParamForMethodIndex(mdMethodDef /*md*/, ULONG /*ulParamSeq*/,
                                                     mdParamDef * /*ppd*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumCustomAttributes(HCORENUM * /*phEnum*/, mdToken /*tk*/, mdToken /*tkType*/,
                                                   mdCustomAttribute * /*rCustomAttributes*/, ULONG /*cMax*/,
                                                   ULONG * /*pcCustomAttributes*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCustomAttributeProps(mdCustomAttribute /*cv*/, mdToken * /*ptkObj*/,
                                                      mdToken * /*ptkType*/, const void ** /*ppBlob*/,
                                                      ULONG * /*pcbSize*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE FindTypeRef(mdToken /*tkResolutionScope*/, LPCWSTR /*szName*/,
                                          mdTypeRef * /*ptr*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetMemberProps(mdToken /*mb*/, mdTypeDef * /*pClass*/, LPWSTR /*szMember*/,
                                             ULONG /*cchMember*/, ULONG * /*pchMember*/, DWORD * /*pdwAttr*/,
                                             PCCOR_SIGNATURE * /*ppvSigBlob*/, ULONG * /*pcbSigBlob*/,
                                             ULONG * /*pulCodeRVA*/, DWORD * /*pdwImplFlags*/,
                                             DWORD * /*pdwCPlusTypeFlag*/, UVCP_CONSTANT * /*ppValue*/,
                                             ULONG * /*pcchValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFieldProps(mdFieldDef /*mb*/, mdTypeDef * /*pClass*/, LPWSTR /*szField*/,
                                            ULONG /*cchField*/, ULONG * /*pchField*/, DWORD * /*pdwAttr*/,
                                            PCCOR_SIGNATURE * /*ppvSigBlob*/, ULONG * /*pcbSigBlob*/,
                                            DWORD * /*pdwCPlusTypeFlag*/, UVCP_CONSTANT * /*ppValue*/,
                                            ULONG * /*pcchValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyProps(mdProperty /*prop*/, mdTypeDef * /*pClass*/, LPCWSTR /*szProperty*/,
                                               ULONG /*cchProperty*/, ULONG * /*pchProperty*/, DWORD * /*pdwPropFlags*/,
                                               PCCOR_SIGNATURE * /*ppvSig*/, ULONG * /*pbSig*/,
                                               DWORD * /*pdwCPlusTypeFlag*/, UVCP_CONSTANT * /*ppDefaultValue*/,
                                               ULONG * /*pcchDefaultValue*/, mdMethodDef * /*pmdSetter*/,
                                               mdMethodDef * /*pmdGetter*/, mdMethodDef * /*rmdOtherMethod*/,
                                               ULONG /*cMax*/, ULONG * /*pcOtherMethod*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetParamProps(mdParamDef /*tk*/, mdMethodDef * /*pmd*/, ULONG * /*pulSequence*/,
                                            LPWSTR /*szName*/, ULONG /*cchName*/, ULONG * /*pchName*/,
                                            DWORD * /*pdwAttr*/, DWORD * /*pdwCPlusTypeFlag*/,
                                            UVCP_CONSTANT * /*ppValue*/, ULONG * /*pcchValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCustomAttributeByName(mdToken /*tkObj*/, LPCWSTR /*szName*/, const void ** /*ppData*/,
                                                       ULONG * /*pcbData*/) override
    {
        return E_NOTIMPL;
    }

    BOOL STDMETHODCALLTYPE IsValidToken(mdToken /*tk*/) override
    {
        return FALSE;
    }

    HRESULT STDMETHODCALLTYPE GetNestedClassProps(mdTypeDef /*tdNestedClass*/,
                                                  mdTypeDef * /*ptdEnclosingClass*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetNativeCallConvFromSig(const void * /*pvSig*/, ULONG /*cbSig*/,
                                                       ULONG * /*pCallConv*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsGlobal(mdToken /*pd*/, int * /*pbGlobal*/) override
    {
        return E_NOTIMPL;
    }

  private:

    // The metadata of the module: the type definitions and the methods of the types.
    std::vector<mdTypeDef> typeDefs;
    std::vector<Method> methods;

    // The number of references to the object.
    ULONG m_refCount{1};

    // An open enumeration: the pending tokens and the position of the next token to return. The handle of an
    // enumeration is the address of its state, and CloseEnum() removes the state.
    struct Enumeration
    {
        std::vector<mdToken> tokens;
        size_t next{0};
    };

    // Creates an enumeration that returns the given tokens, and returns its handle.
    HCORENUM CreateEnumeration(std::vector<mdToken> &&tokens)
    {
        enumerations.push_back(Enumeration{std::move(tokens), 0});
        return &enumerations.back();
    }

    // Stores the next batch of the tokens of the enumeration in `pTokens` and returns the number of tokens stored.
    [[nodiscard]] static ULONG NextBatch(HCORENUM hEnum, mdToken *pTokens, ULONG maxCount)
    {
        Enumeration &enumeration = *static_cast<Enumeration *>(hEnum);
        ULONG count = 0;
        while (count < maxCount && enumeration.next < enumeration.tokens.size())
        {
            if (pTokens != nullptr)
            {
                pTokens[count] = enumeration.tokens.at(enumeration.next);
            }
            ++count;
            ++enumeration.next;
        }

        return count;
    }

    // The open enumerations. The states are kept in a std::deque, because the handle of an enumeration is the
    // address of its state and the other states must not move when an enumeration is added or closed.
    std::deque<Enumeration> enumerations;
};

// Module of a fake debuggee process. The image of the module is read through the memory of the process at the
// module base address, so the module and the process share the image. The metadata of the module is served by the
// metadata import assigned to pMetaDataImport, and a module without a metadata import reports that it has no
// metadata. The functions of the module are served by the functions map, and the result members inject failures
// of the methods that the code under test calls.
class FakeModule final : public ICorDebugModule
{
  public:

    FakeModule(FakeProcess &process_, CORDB_ADDRESS baseAddress_, bool inMemory_)
        : baseAddress(baseAddress_),
          inMemory(inMemory_),
          m_pProcess(&process_)
    {
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugModule)
        {
            *ppvObject = static_cast<ICorDebugModule *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugModule

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess **ppProcess) override
    {
        if (FAILED(processResult))
        {
            return processResult;
        }

        if (ppProcess == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppProcess = m_pProcess;
        m_pProcess->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetBaseAddress(CORDB_ADDRESS *pAddress) override
    {
        const HRESULT result = (baseAddressResults.empty() ? S_OK : baseAddressResults.front());
        if (!baseAddressResults.empty())
        {
            baseAddressResults.erase(baseAddressResults.begin());
        }

        if (FAILED(result))
        {
            return result;
        }

        if (pAddress == nullptr)
        {
            return E_INVALIDARG;
        }

        *pAddress = baseAddress;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE IsInMemory(BOOL *pInMemory) override
    {
        if (FAILED(isInMemoryResult))
        {
            return isInMemoryResult;
        }

        if (pInMemory == nullptr)
        {
            return E_INVALIDARG;
        }

        *pInMemory = inMemory ? TRUE : FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetAssembly(ICorDebugAssembly ** /*ppAssembly*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetName(ULONG32 /*cchName*/, ULONG32 * /*pcchName*/, WCHAR * /*szName*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnableJITDebugging(BOOL /*bTrackJITInfo*/, BOOL /*bAllowJitOpts*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnableClassLoadCallbacks(BOOL /*bClassLoadCallbacks*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFunctionFromToken(mdMethodDef methodDef, ICorDebugFunction **ppFunction) override
    {
        if (FAILED(functionFromTokenResult))
        {
            return functionFromTokenResult;
        }

        if (ppFunction == nullptr)
        {
            return E_INVALIDARG;
        }

        // Like the managed debugging API, the module serves the functions of the methods that it has.
        const auto findIt = functions.find(methodDef);
        if (findIt == functions.cend())
        {
            *ppFunction = nullptr;
            return E_FAIL;
        }

        *ppFunction = findIt->second;
        (*ppFunction)->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetFunctionFromRVA(CORDB_ADDRESS /*rva*/, ICorDebugFunction ** /*ppFunction*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetClassFromToken(mdTypeDef /*typeDef*/, ICorDebugClass ** /*ppClass*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ICorDebugModuleBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetEditAndContinueSnapshot(ICorDebugEditAndContinueSnapshot ** /*ppSnapshot*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetMetaDataInterface(REFIID riid, IUnknown **ppObj) override
    {
        if (FAILED(metaDataInterfaceResult))
        {
            return metaDataInterfaceResult;
        }

        if (ppObj == nullptr)
        {
            return E_INVALIDARG;
        }

        // A module without a metadata import has no metadata to return, and only the metadata import interface is
        // served.
        if (pMetaDataImport == nullptr || riid != IID_IMetaDataImport)
        {
            *ppObj = nullptr;
            return E_NOINTERFACE;
        }

        *ppObj = static_cast<IUnknown *>(pMetaDataImport);
        pMetaDataImport->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetToken(mdModule * /*pToken*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsDynamic(BOOL * /*pDynamic*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetGlobalVariableValue(mdFieldDef /*fieldDef*/, ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 * /*pcBytes*/) override
    {
        return E_NOTIMPL;
    }

    // The address at which the image of the module is readable in the memory of the process.
    CORDB_ADDRESS baseAddress{0};
    // Whether the module is a loaded PE image (loaded layout) or a PE image as a file (file layout).
    bool inMemory{false};
    // The metadata import that GetMetaDataInterface() returns, or nullptr when the module has no metadata.
    FakeMetaDataImport *pMetaDataImport{nullptr};
    // The functions of the module, keyed by the method token, reported by GetFunctionFromToken().
    std::map<mdMethodDef, ICorDebugFunction *> functions;

    // Results of the methods that a test can force to fail. The GetBaseAddress() results are consumed by the
    // calls in order, so a test can make the second call fail; a call after the last result succeeds.
    HRESULT processResult{S_OK};
    std::vector<HRESULT> baseAddressResults;
    HRESULT isInMemoryResult{S_OK};
    HRESULT metaDataInterfaceResult{S_OK};
    HRESULT functionFromTokenResult{S_OK};

    // Returns the number of references that the code under test holds to the module.
    [[nodiscard]] ULONG RefCount() const noexcept
    {
        return m_refCount;
    }

    // The process that owns the module.
    FakeProcess *m_pProcess{nullptr};
    // The number of references to the object.
    ULONG m_refCount{1};
};

// Code of a fake function. The code reports the size of its IL code, and the native code also reports the address
// of the code and the IL-to-native mapping, which the debugger uses to resolve the native address of an IL offset.
class FakeCode final : public ICorDebugCode
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugCode)
        {
            *ppvObject = static_cast<ICorDebugCode *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugCode

    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 *pcBytes) override
    {
        if (FAILED(sizeResult))
        {
            return sizeResult;
        }

        if (pcBytes == nullptr)
        {
            return E_INVALIDARG;
        }

        *pcBytes = size;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE IsIL(BOOL * /*pbIL*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFunction(ICorDebugFunction ** /*ppFunction*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetAddress(CORDB_ADDRESS *pStart) override
    {
        if (FAILED(addressResult))
        {
            return addressResult;
        }

        if (pStart == nullptr)
        {
            return E_INVALIDARG;
        }

        *pStart = address;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ULONG32 /*offset*/,
                                               ICorDebugFunctionBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCode(ULONG32 /*startOffset*/, ULONG32 /*endOffset*/, ULONG32 /*cBufferAlloc*/,
                                      BYTE * /*buffer*/, ULONG32 * /*pcBufferSize*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetVersionNumber(ULONG32 * /*nVersion*/) override
    {
        return E_NOTIMPL;
    }

    // Like the managed debugging API, the call reports the full number of the mapping entries in `pcMap` and
    // copies as many of them as fit into the caller's buffer, so a call with a null buffer is the way to query
    // the number of entries.
    HRESULT STDMETHODCALLTYPE GetILToNativeMapping(ULONG32 cMap, ULONG32 *pcMap,
                                                   COR_DEBUG_IL_TO_NATIVE_MAP *map) override
    {
        if (pcMap == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(ilToNativeMappingResult))
        {
            return ilToNativeMappingResult;
        }

        *pcMap = static_cast<ULONG32>(ilToNativeMap.size());
        if (map != nullptr)
        {
            const size_t copyCount = std::min<size_t>(cMap, ilToNativeMap.size());
            std::copy_n(ilToNativeMap.cbegin(), copyCount, map);
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetEnCRemapSequencePoints(ULONG32 /*cMap*/, ULONG32 * /*pcMap*/,
                                                        ULONG32 * /*offsets*/) override
    {
        return E_NOTIMPL;
    }

    // The size of the IL code in bytes, as reported by GetSize().
    uint32_t size{0};
    // The address of the native code, as reported by GetAddress().
    CORDB_ADDRESS address{0};
    // The IL-to-native mapping of the native code, reported by GetILToNativeMapping() in the order it was set by
    // the test.
    std::vector<COR_DEBUG_IL_TO_NATIVE_MAP> ilToNativeMap;

    // Results of the methods that a test can force to fail.
    HRESULT sizeResult{S_OK};
    HRESULT addressResult{S_OK};
    HRESULT ilToNativeMappingResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function of a fake module. The function, the module, the IL code and the native code of the function form a
// chain of pointers to each other, so a test sets the links it needs.
class FakeFunction final : public ICorDebugFunction
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugFunction)
        {
            *ppvObject = static_cast<ICorDebugFunction *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugFunction

    HRESULT STDMETHODCALLTYPE GetModule(ICorDebugModule **ppModule) override
    {
        if (FAILED(moduleResult))
        {
            return moduleResult;
        }

        if (ppModule == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pModule == nullptr)
        {
            return E_FAIL;
        }

        *ppModule = pModule;
        pModule->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetToken(mdMethodDef *pMethodDef) override
    {
        if (FAILED(tokenResult))
        {
            return tokenResult;
        }

        if (pMethodDef == nullptr)
        {
            return E_INVALIDARG;
        }

        *pMethodDef = token;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetILCode(ICorDebugCode **ppCode) override
    {
        if (FAILED(ilCodeResult))
        {
            return ilCodeResult;
        }

        if (ppCode == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pIlCode == nullptr)
        {
            return E_FAIL;
        }

        *ppCode = pIlCode;
        pIlCode->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetClass(ICorDebugClass ** /*ppClass*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetNativeCode(ICorDebugCode **ppCode) override
    {
        if (FAILED(nativeCodeResult))
        {
            return nativeCodeResult;
        }

        if (ppCode == nullptr)
        {
            return E_INVALIDARG;
        }

        // A method that is not compiled yet has no native code.
        if (pNativeCode == nullptr)
        {
            *ppCode = nullptr;
            return E_FAIL;
        }

        *ppCode = pNativeCode;
        pNativeCode->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ICorDebugFunctionBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetLocalVarSigToken(mdSignature * /*pmdSig*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCurrentVersionNumber(ULONG32 * /*pnCurrentVersion*/) override
    {
        return E_NOTIMPL;
    }

    // The module that contains the function, the IL code and the native code of the function.
    FakeModule *pModule{nullptr};
    FakeCode *pIlCode{nullptr};
    FakeCode *pNativeCode{nullptr};
    // The method token of the function, as reported by GetToken().
    mdMethodDef token{mdMethodDefNil};

    // Results of the methods that a test can force to fail.
    HRESULT moduleResult{S_OK};
    HRESULT tokenResult{S_OK};
    HRESULT ilCodeResult{S_OK};
    HRESULT nativeCodeResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Stack frame of a fake thread. The frame is an ICorDebugILFrame, so the QueryInterface() call that the debug
// info layer makes to obtain the IL frame returns the same object.
class FakeFrame final : public ICorDebugILFrame
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugFrame || riid == IID_ICorDebugILFrame)
        {
            *ppvObject = static_cast<ICorDebugILFrame *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugFrame

    HRESULT STDMETHODCALLTYPE GetFunction(ICorDebugFunction **ppFunction) override
    {
        if (FAILED(functionResult))
        {
            return functionResult;
        }

        if (ppFunction == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pFunction == nullptr)
        {
            return E_FAIL;
        }

        *ppFunction = pFunction;
        pFunction->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetFunctionToken(mdMethodDef *pToken) override
    {
        if (FAILED(functionTokenResult))
        {
            return functionTokenResult;
        }

        if (pToken == nullptr)
        {
            return E_INVALIDARG;
        }

        *pToken = functionToken;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetChain(ICorDebugChain ** /*ppChain*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCode(ICorDebugCode ** /*ppCode*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetStackRange(CORDB_ADDRESS * /*pStart*/, CORDB_ADDRESS * /*pEnd*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCaller(ICorDebugFrame ** /*ppFrame*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCallee(ICorDebugFrame ** /*ppFrame*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateStepper(ICorDebugStepper ** /*ppStepper*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugILFrame

    HRESULT STDMETHODCALLTYPE GetIP(ULONG32 *pnOffset, CorDebugMappingResult *pMappingResult) override
    {
        if (FAILED(ipResult))
        {
            return ipResult;
        }

        if (pnOffset == nullptr || pMappingResult == nullptr)
        {
            return E_INVALIDARG;
        }

        *pnOffset = ilOffset;
        *pMappingResult = mappingResult;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetIP(ULONG32 /*nOffset*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateLocalVariables(ICorDebugValueEnum ** /*ppValueEnum*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetLocalVariable(DWORD /*dwIndex*/, ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateArguments(ICorDebugValueEnum ** /*ppValueEnum*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetArgument(DWORD /*dwIndex*/, ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetStackDepth(ULONG32 * /*pDepth*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetStackValue(DWORD /*dwIndex*/, ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CanSetIP(ULONG32 /*nOffset*/) override
    {
        return E_NOTIMPL;
    }

    // The function that the frame executes and the method token reported by the frame.
    FakeFunction *pFunction{nullptr};
    mdMethodDef functionToken{mdMethodDefNil};
    // The IL offset of the instruction pointer and the mapping result of the offset.
    uint32_t ilOffset{0};
    CorDebugMappingResult mappingResult{MAPPING_EXACT};

    // Results of the methods that a test can force to fail.
    HRESULT functionResult{S_OK};
    HRESULT functionTokenResult{S_OK};
    HRESULT ipResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of a fake debuggee process. The active frame of the thread is the frame under test; a thread without
// an active frame reports a null frame, like a thread that has no managed frames.
class FakeThread final : public ICorDebugThread
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugThread)
        {
            *ppvObject = static_cast<ICorDebugThread *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugThread

    HRESULT STDMETHODCALLTYPE GetActiveFrame(ICorDebugFrame **ppFrame) override
    {
        if (FAILED(activeFrameResult))
        {
            return activeFrameResult;
        }

        if (ppFrame == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppFrame = pActiveFrame;
        if (pActiveFrame != nullptr)
        {
            pActiveFrame->AddRef();
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess ** /*ppProcess*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetID(DWORD * /*pdwThreadId*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetHandle(HTHREAD * /*phThreadHandle*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetAppDomain(ICorDebugAppDomain ** /*ppAppDomain*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetDebugState(CorDebugThreadState /*state*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetDebugState(CorDebugThreadState * /*pState*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetUserState(CorDebugUserState * /*pState*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCurrentException(ICorDebugValue ** /*ppExceptionObject*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ClearCurrentException() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateStepper(ICorDebugStepper ** /*ppStepper*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateChains(ICorDebugChainEnum ** /*ppChains*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetActiveChain(ICorDebugChain ** /*ppChain*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetRegisterSet(ICorDebugRegisterSet ** /*ppRegisters*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateEval(ICorDebugEval ** /*ppEval*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    // The active frame of the thread, or nullptr when the thread has no active frame.
    FakeFrame *pActiveFrame{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT activeFrameResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace DebugInfoTestUtil

#endif // UNIT_TESTS_DEBUGINFO_DEBUGINFO_TEST_UTIL_H
