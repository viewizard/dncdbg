// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINT_ENTRY_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINT_ENTRY_TEST_UTIL_H

// Test doubles and helpers of the entry breakpoint tests (src/debugger/breakpoints/breakpoint_entry.cpp).
//
// The entry breakpoint layer reads the entry point token of a module file, resolves the state machine of an async
// Main method through the metadata import interface of the module, and activates, compares and deactivates the entry
// breakpoint through the breakpoint helpers. The helpers of this file serve that data to the layer under test:
// - EntryPointImage and MakeEntryPointImage() build the PE file of a module whose COM descriptor (COR20) header
//   reports the entry point token that a test needs, including the malformed files that the lookup must reject;
// - FakeModule reports the path, the base address and the metadata import of the module;
// - FakeFunctionBreakpoint and FakeBreakpoint are the breakpoints that the debugger reports to the entry breakpoint
//   layer: the entry breakpoint is a function breakpoint, and a breakpoint of another kind is not;
// - BreakpointHelpersStub holds the requests of the layer under test to the breakpoint helpers and the results that
//   the helpers double reports (see breakpoint_entry_test_stub.cpp).
//
// The metadata import of the tests is MetadataTestUtil::FakeMetaDataImport, which serves the type definitions and
// the methods of a module, so a test describes the compiled async Main method directly. The IL offset of the first
// user code line of an async method comes from the debug info layer, which the doubles of the debuginfo test stub
// drive (see debuginfo_test_stub.h).
//
// The doubles keep the reference count of the object, but a release of the last reference never destroys the object,
// so a test keeps using the objects it created. The interface methods that the entry breakpoint layer does not use
// return E_NOTIMPL.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "utils/utf.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <optional>
#include <type_traits>
#include <vector>

namespace BreakpointEntryTestUtil
{

using DNCDbg::WSTRING;

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL), so the QueryInterface() doubles
// compare the requested interface ID with this value themselves.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// The magic values of the optional header of the PE32 and of the PE32+ module files.
inline constexpr uint16_t pe32Magic = 0x10BU;
inline constexpr uint16_t pe32PlusMagic = 0x20BU;

// The magic of the optional header of a ROM image: the optional header format that the entry point token lookup
// does not support.
inline constexpr uint16_t romImageMagic = 0x107U;

// The sizes of the optional header of the PE32 and of the PE32+ module files, which cover the data directories
// including the COM descriptor directory.
inline constexpr uint16_t optionalHeaderSizePe32 = 224;
inline constexpr uint16_t optionalHeaderSizePe32Plus = 240;

// The DOS magic and the NT headers signature of the module files of the tests. The entry point token lookup does not
// check the signatures, but the files of the tests are PE files.
inline constexpr uint16_t dosMagic = 0x5A4DU;        // "MZ"
inline constexpr uint32_t ntSignature = 0x00004550U; // "PE\0\0"

// Sizes and offsets of the PE file structures that the entry point token lookup reads.
inline constexpr size_t dosLfanewOffset = 60; // Offset of the NT headers address in the DOS header.
inline constexpr size_t ntSignatureSize = 4;
inline constexpr size_t fileHeaderSize = 20;
inline constexpr size_t numberOfSectionsOffset = 2;      // In the file header.
inline constexpr size_t sizeOfOptionalHeaderOffset = 16; // In the file header.
inline constexpr size_t dataDirectoryEntrySize = 8;
inline constexpr size_t comDirectoryIndex = 14; // The COM descriptor directory entry of the data directories.

// The offsets of the COM descriptor data directory entry within the optional header of the PE32 and of the PE32+
// module files.
inline constexpr size_t comDirectoryOffsetInOptionalHeaderPe32 =
    offsetof(IMAGE_OPTIONAL_HEADER32, DataDirectory) + (comDirectoryIndex * dataDirectoryEntrySize);
inline constexpr size_t comDirectoryOffsetInOptionalHeaderPe32Plus =
    offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory) + (comDirectoryIndex * dataDirectoryEntrySize);

inline constexpr size_t sectionHeaderSize = 40;
inline constexpr size_t sectionVirtualAddressOffset = 12;
inline constexpr size_t sectionSizeOfRawDataOffset = 16;
inline constexpr size_t sectionPointerToRawDataOffset = 20;
inline constexpr size_t corHeaderSize = 72;
inline constexpr size_t corHeaderFlagsOffset = 16;
inline constexpr size_t corHeaderEntryPointTokenOffset = 20;

// The entry point token of the valid module files of the tests: the method with row number one of the MethodDef
// table.
inline constexpr mdMethodDef testEntryPointToken = static_cast<mdMethodDef>(TokenFromRid(1, mdtMethodDef));

// The layout of the valid module files of the tests: the address of the NT headers of the DOS header, the virtual
// address of the section, the raw data of the section and the RVA of the COM descriptor header, which the section
// covers at the start of its raw data.
inline constexpr uint32_t testNtHeadersAddress = 0x80;
inline constexpr uint32_t testSectionVirtualAddress = 0x2000;
inline constexpr uint32_t testSectionRawDataSize = 0x200;
inline constexpr uint32_t testSectionRawDataOffset = 0x200;

// The virtual address of the sections that the section table lists before the section that holds the COM descriptor
// header. Such a section describes the raw data of the section at an address below the RVA of the header of the tests,
// so it does not cover the header.
inline constexpr uint32_t otherSectionVirtualAddress = 0x1000;

// Writes `value` into `image` at `offset` in the little-endian byte order of the PE format. All architectures that
// the debugger supports are little-endian, the same way as the entry point token lookup reads the fields of the
// file.
template <typename T>
void WriteValue(std::vector<uint8_t> &image, size_t offset, T value)
{
    static_assert(std::is_trivially_copyable_v<T>, "A PE file value must be trivially copyable");
    std::memcpy(image.data() + offset, &value, sizeof(value));
}

// -----------------------------------------------------------------------------
// Module PE file
// -----------------------------------------------------------------------------

// The PE file of a module for the entry point token lookup. The file has the DOS header, the NT headers with the
// optional header and its COM descriptor data directory entry, the section table and, in the raw data of the
// section, the COM descriptor (COR20) header that reports the entry point token of the module. The tests start from
// a valid file and change a field to build the file that a test needs, including the malformed files that the
// lookup must reject.
struct EntryPointImage
{
    // The address of the NT headers reported by the DOS header (the e_lfanew field).
    uint32_t ntHeadersAddress{testNtHeadersAddress};
    // The magic of the optional header: pe32Magic (PE32) or pe32PlusMagic (PE32+).
    uint16_t optionalHeaderMagic{pe32Magic};
    // The size of the optional header reported by the file header. By default the file reports the size of the
    // optional header of the magic, which has room for the COM descriptor data directory entry; a test sets the
    // size to build an optional header that is too short for the entry.
    std::optional<uint16_t> sizeOfOptionalHeader;
    // The number of sections reported by the file header. The last section covers the RVA of the COM descriptor
    // header, and the sections before it do not (see otherSectionVirtualAddress).
    uint16_t numberOfSections{1};
    // The virtual address of the section, the size of its raw data and the offset of the raw data in the file.
    uint32_t sectionVirtualAddress{testSectionVirtualAddress};
    uint32_t sectionRawDataSize{testSectionRawDataSize};
    uint32_t sectionRawDataOffset{testSectionRawDataOffset};
    // The RVA of the COM descriptor header reported by the COM descriptor data directory entry.
    uint32_t corHeaderRva{testSectionVirtualAddress};
    // The flags and the entry point token of the COM descriptor header. A module without an entry point (a library)
    // reports the zero token.
    uint32_t corFlags{0};
    mdMethodDef entryPointToken{testEntryPointToken};
};

// The offsets of the structures of the PE file that the entry point token lookup reads, so a test can cut the file
// at the structure that it needs to check.
struct EntryPointFileLayout
{
    size_t fileHeaderOffset{0};     // The file header that follows the NT headers signature.
    size_t optionalHeaderOffset{0}; // The optional header.
    size_t comDirectoryOffset{0};   // The COM descriptor data directory entry.
    size_t sectionTableOffset{0};   // The section table.
    // The COM descriptor (COR20) header, or zero when the section does not cover the RVA of the header, so the file
    // has no header to look up.
    size_t corHeaderOffset{0};
    // The size of the file.
    size_t endOffset{0};
};

// Returns the size of the optional header of the file of `image`.
[[nodiscard]] inline uint16_t GetSizeOfOptionalHeader(const EntryPointImage &image)
{
    if (image.sizeOfOptionalHeader.has_value())
    {
        return image.sizeOfOptionalHeader.value();
    }

    return (image.optionalHeaderMagic == pe32PlusMagic) ? optionalHeaderSizePe32Plus : optionalHeaderSizePe32;
}

// Returns the offsets of the structures of the file that MakeEntryPointImage() builds for `image`.
[[nodiscard]] inline EntryPointFileLayout GetEntryPointFileLayout(const EntryPointImage &image)
{
    EntryPointFileLayout layout;
    layout.fileHeaderOffset = static_cast<size_t>(image.ntHeadersAddress) + ntSignatureSize;
    layout.optionalHeaderOffset = layout.fileHeaderOffset + fileHeaderSize;
    const size_t optionalHeaderComDirectoryOffset = (image.optionalHeaderMagic == pe32PlusMagic)
                                                        ? comDirectoryOffsetInOptionalHeaderPe32Plus
                                                        : comDirectoryOffsetInOptionalHeaderPe32;
    layout.comDirectoryOffset = layout.optionalHeaderOffset + optionalHeaderComDirectoryOffset;
    layout.sectionTableOffset = layout.optionalHeaderOffset + GetSizeOfOptionalHeader(image);

    // The COM descriptor header is stored in the raw data of the section, so the file has the header only when the
    // section covers the RVA of the header.
    if (image.corHeaderRva >= image.sectionVirtualAddress &&
        (image.corHeaderRva - image.sectionVirtualAddress) < image.sectionRawDataSize)
    {
        layout.corHeaderOffset =
            static_cast<size_t>(image.sectionRawDataOffset) + (image.corHeaderRva - image.sectionVirtualAddress);
    }

    layout.endOffset =
        std::max(layout.comDirectoryOffset + dataDirectoryEntrySize,
                 layout.sectionTableOffset + (static_cast<size_t>(image.numberOfSections) * sectionHeaderSize));
    if (layout.corHeaderOffset != 0)
    {
        layout.endOffset = std::max(layout.endOffset, layout.corHeaderOffset + corHeaderSize);
    }

    return layout;
}

// Builds the PE file of the entry point tests from `image`.
[[nodiscard]] inline std::vector<uint8_t> MakeEntryPointImage(const EntryPointImage &image)
{
    const EntryPointFileLayout layout = GetEntryPointFileLayout(image);
    std::vector<uint8_t> file(layout.endOffset, 0);

    // The DOS header and the NT headers: the signatures, the address of the NT headers and the file header.
    WriteValue<uint16_t>(file, 0, dosMagic);
    WriteValue<uint32_t>(file, dosLfanewOffset, image.ntHeadersAddress);
    WriteValue<uint32_t>(file, image.ntHeadersAddress, ntSignature);
    WriteValue<uint16_t>(file, layout.fileHeaderOffset + numberOfSectionsOffset, image.numberOfSections);
    WriteValue<uint16_t>(file, layout.fileHeaderOffset + sizeOfOptionalHeaderOffset, GetSizeOfOptionalHeader(image));
    WriteValue<uint16_t>(file, layout.optionalHeaderOffset, image.optionalHeaderMagic);

    // The COM descriptor data directory entry reports the RVA of the COM descriptor header. The other data
    // directories are empty, so the header is reported by this entry only.
    WriteValue<uint32_t>(file, layout.comDirectoryOffset, image.corHeaderRva);

    // The section table translates the RVA of the COM descriptor header to the offset of its raw data.
    for (uint16_t index = 0; index < image.numberOfSections; ++index)
    {
        const size_t sectionOffset = layout.sectionTableOffset + (static_cast<size_t>(index) * sectionHeaderSize);
        // The section that holds the COM descriptor header comes last in the section table, and the sections before
        // it do not cover the RVA of the header.
        const uint32_t sectionVirtualAddress =
            (index + 1 == image.numberOfSections) ? image.sectionVirtualAddress : otherSectionVirtualAddress;
        WriteValue<uint32_t>(file, sectionOffset + sectionVirtualAddressOffset, sectionVirtualAddress);
        WriteValue<uint32_t>(file, sectionOffset + sectionSizeOfRawDataOffset, image.sectionRawDataSize);
        WriteValue<uint32_t>(file, sectionOffset + sectionPointerToRawDataOffset, image.sectionRawDataOffset);
    }

    // The COM descriptor header reports the flags and the entry point token of the module. A file whose section
    // does not cover the RVA of the header has no header.
    if (layout.corHeaderOffset != 0)
    {
        WriteValue<uint32_t>(file, layout.corHeaderOffset + corHeaderFlagsOffset, image.corFlags);
        WriteValue<uint32_t>(file, layout.corHeaderOffset + corHeaderEntryPointTokenOffset,
                             static_cast<uint32_t>(image.entryPointToken));
    }

    return file;
}

// -----------------------------------------------------------------------------
// Fake module
// -----------------------------------------------------------------------------

// Module of a fake debuggee. The entry breakpoint layer opens the file whose path the module reports to read the
// entry point token of the module, resolves the symbols of the module by the base address of the module and
// enumerates the type definitions of the module through the metadata import interface of the module.
class FakeModule final : public ICorDebugModule
{
  public:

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

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess ** /*ppProcess*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetBaseAddress(CORDB_ADDRESS *pAddress) override
    {
        if (FAILED(getBaseAddressResult))
        {
            return getBaseAddressResult;
        }

        if (pAddress == nullptr)
        {
            return E_INVALIDARG;
        }

        *pAddress = baseAddress;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetAssembly(ICorDebugAssembly ** /*ppAssembly*/) override
    {
        return E_NOTIMPL;
    }

    // Like the managed debugging API, the call reports the length of the name (including the null terminator) and
    // copies the name into the caller's buffer only when the buffer is not null.
    HRESULT STDMETHODCALLTYPE GetName(ULONG32 cchName, ULONG32 *pcchName, WCHAR *szName) override
    {
        if (FAILED(getNameResult))
        {
            return getNameResult;
        }

        if (pcchName != nullptr)
        {
            *pcchName = static_cast<ULONG32>(name.size()) + 1;
        }

        if (szName == nullptr || cchName == 0)
        {
            return S_OK;
        }

        const size_t copySize = std::min<size_t>(name.size(), static_cast<size_t>(cchName) - 1);
        std::copy_n(name.data(), copySize, szName);
        szName[copySize] = 0;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE EnableJITDebugging(BOOL /*bTrackJITInfo*/, BOOL /*bAllowJitOpts*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnableClassLoadCallbacks(BOOL /*bClassLoadCallbacks*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFunctionFromToken(mdMethodDef /*methodDef*/,
                                                   ICorDebugFunction ** /*ppFunction*/) override
    {
        return E_NOTIMPL;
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

    // Only the metadata import interface is served, so a module without metadata reports no metadata at all.
    HRESULT STDMETHODCALLTYPE GetMetaDataInterface(REFIID riid, IUnknown **ppObj) override
    {
        if (FAILED(getMetaDataInterfaceResult))
        {
            return getMetaDataInterfaceResult;
        }

        if (ppObj == nullptr)
        {
            return E_INVALIDARG;
        }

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

    HRESULT STDMETHODCALLTYPE IsInMemory(BOOL * /*pInMemory*/) override
    {
        return E_NOTIMPL;
    }

    // The name of the module (the path of the module file) reported by GetName().
    WSTRING name;

    // The base address of the module reported by GetBaseAddress().
    CORDB_ADDRESS baseAddress{0};

    // The metadata import that GetMetaDataInterface() reports, or nullptr when the module has no metadata.
    IMetaDataImport *pMetaDataImport{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getNameResult{S_OK};
    HRESULT getBaseAddressResult{S_OK};
    HRESULT getMetaDataInterfaceResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// -----------------------------------------------------------------------------
// Fake breakpoints
// -----------------------------------------------------------------------------

// Breakpoint of a fake debuggee that the debugger reports to the entry breakpoint layer. The entry breakpoint is a
// function breakpoint of the entry point method, so the layer checks the breakpoint of a hit through the
// ICorDebugFunctionBreakpoint interface. The breakpoint keeps the reference count of the object, but it is owned by
// the stub that created it, so a release of the last reference never destroys the object.
class FakeFunctionBreakpoint final : public ICorDebugFunctionBreakpoint
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugFunctionBreakpoint)
        {
            *ppvObject = static_cast<ICorDebugFunctionBreakpoint *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugBreakpoint)
        {
            *ppvObject = static_cast<ICorDebugBreakpoint *>(this);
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

    // ICorDebugBreakpoint

    // The entry breakpoint layer activates and deactivates the entry breakpoint through the breakpoint helpers, so
    // the double only reports the state that the caller set.
    HRESULT STDMETHODCALLTYPE Activate(BOOL bActive) override
    {
        isActive = (bActive != FALSE);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE IsActive(BOOL *pbActive) override
    {
        if (pbActive == nullptr)
        {
            return E_INVALIDARG;
        }

        *pbActive = isActive ? TRUE : FALSE;
        return S_OK;
    }

    // ICorDebugFunctionBreakpoint

    // The entry breakpoint layer compares the breakpoints through the breakpoint helpers, so the double does not
    // describe the function and the IL offset of the breakpoint.
    HRESULT STDMETHODCALLTYPE GetFunction(ICorDebugFunction ** /*ppFunction*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetOffset(ULONG32 * /*pnOffset*/) override
    {
        return E_NOTIMPL;
    }

    // Whether the breakpoint is active, reported by IsActive().
    bool isActive{false};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Breakpoint of a fake debuggee that is not a function breakpoint (for example, a breakpoint of a source line). The
// entry breakpoint layer reports a hit of the entry breakpoint only for a function breakpoint, so it rejects this
// breakpoint with E_NOINTERFACE. The object is owned by the test, so a release of the last reference never destroys
// the object.
class FakeBreakpoint final : public ICorDebugBreakpoint
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugBreakpoint)
        {
            *ppvObject = static_cast<ICorDebugBreakpoint *>(this);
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

    // ICorDebugBreakpoint

    HRESULT STDMETHODCALLTYPE Activate(BOOL bActive) override
    {
        isActive = (bActive != FALSE);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE IsActive(BOOL *pbActive) override
    {
        if (pbActive == nullptr)
        {
            return E_INVALIDARG;
        }

        *pbActive = isActive ? TRUE : FALSE;
        return S_OK;
    }

    // Whether the breakpoint is active, reported by IsActive().
    bool isActive{false};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// -----------------------------------------------------------------------------
// Breakpoint helpers doubles
// -----------------------------------------------------------------------------

// The state of the doubles of the breakpoint helpers that the entry breakpoint layer uses: the entry breakpoint is
// activated for a code point of a module, the hit of a breakpoint is detected by the comparison of the breakpoints,
// and the entry breakpoint is deactivated when it is hit. The doubles record the requests of the layer under test
// and return the results stored here, so a test checks which code point the layer activated and which breakpoints it
// compared. The stub is reset before and after every test, and the entry breakpoint layer releases the breakpoints
// that the stub created before the reset (see breakpoint_entry_test_stub.cpp).
struct BreakpointHelpersStub
{
    // A request of ActivateManagedBreakpoint().
    struct ActivationRequest
    {
        CORDB_ADDRESS modAddress{0};
        uint32_t methodToken{0};
        uint32_t ilOffset{0};
        ICorDebugModule *pModule{nullptr};
    };

    // A request of IsSameFunctionBreakpoint().
    struct ComparisonRequest
    {
        ICorDebugFunctionBreakpoint *pBreakpoint1{nullptr};
        ICorDebugFunctionBreakpoint *pBreakpoint2{nullptr};
    };

    // The requests of ActivateManagedBreakpoint(), in call order.
    std::vector<ActivationRequest> activateRequests;
    // The result of ActivateManagedBreakpoint().
    HRESULT activateResult{S_OK};
    // The breakpoints that ActivateManagedBreakpoint() returned, in call order. Like the registry of the real
    // implementation, the stub keeps a reference to every breakpoint, so the caller owns a reference of its own.
    // The breakpoints live in the stub until the test ends, because the entry breakpoint layer keeps a pointer to the
    // breakpoint until it releases it.
    std::deque<FakeFunctionBreakpoint> activatedBreakpoints;

    // The requests of IsSameFunctionBreakpoint(), in call order.
    std::vector<ComparisonRequest> compareRequests;
    // The result of IsSameFunctionBreakpoint() that a test can force to fail. The double reports the breakpoints as
    // the same breakpoint only when they are the same object, the way the entry breakpoint layer keeps the breakpoint
    // that ActivateManagedBreakpoint() returned.
    HRESULT compareResult{S_OK};

    // The result of DeactivateManagedBreakpoint() that a test can force to fail. The double releases the reference of
    // the caller only when the call succeeds, the way the real function keeps the breakpoint in the registry when
    // the deactivation fails.
    HRESULT deactivateResult{S_OK};

    // The breakpoints passed to DeactivateManagedBreakpoint(), in call order.
    std::vector<ICorDebugFunctionBreakpoint *> deactivateRequests;
};

// Returns the state of the doubles of the breakpoint helpers.
BreakpointHelpersStub &GetStub();

} // namespace BreakpointEntryTestUtil

#endif // UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINT_ENTRY_TEST_UTIL_H
