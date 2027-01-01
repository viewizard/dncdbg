// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_THIRD_PARTY_DNMD_TEST_UTIL_H
#define UNIT_TESTS_THIRD_PARTY_DNMD_TEST_UTIL_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <dnmd.h>
#include <dnmd_pdb.h>
#include <gtest/gtest.h>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Helpers shared by the dnmd unit tests. The builders below assemble metadata images from scratch
// according to ECMA-335 and the Portable PDB specification, so the tests do not depend on any
// precompiled binary fixtures.
namespace DnmdTestUtil
{

inline constexpr uint32_t metadataSignature = 0x424A5342; // "BSJB", ECMA-335 II.24.2.1
inline constexpr uint8_t heapSizeStrings = 0x01;
inline constexpr uint8_t heapSizeGuid = 0x02;
inline constexpr uint8_t heapSizeBlob = 0x04;
inline constexpr uint8_t heapSizeExtraData = 0x40;
inline constexpr size_t maxTableCount = static_cast<size_t>(mdtid_End);
inline constexpr size_t maxTokenTypeCount = 64;

// Fixed bytes of the tables stream header: the major and minor version and the second reserved byte.
inline constexpr uint8_t tableStreamMajorVersion = 2;
inline constexpr uint8_t tableStreamMinorVersion = 0;
inline constexpr uint8_t tableStreamReservedByte = 1;

// Length of the PDB ID stored at the start of the #Pdb stream.
inline constexpr size_t pdbIdSize = 20;

static_assert(maxTableCount <= maxTokenTypeCount, "Metadata table count must fit in a 64-bit mask");

// -----------------------------------------------------------------------------
// Little-endian byte writers
// -----------------------------------------------------------------------------

inline void AppendU8(std::vector<uint8_t> &out, uint8_t value)
{
    out.push_back(value);
}

inline void AppendU16(std::vector<uint8_t> &out, uint16_t value)
{
    out.push_back(static_cast<uint8_t>(value & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
}

inline void AppendU32(std::vector<uint8_t> &out, uint32_t value)
{
    out.push_back(static_cast<uint8_t>(value & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 24) & 0xFF));
}

inline void AppendU64(std::vector<uint8_t> &out, uint64_t value)
{
    for (int i = 0; i < 8; ++i)
    {
        out.push_back(static_cast<uint8_t>((value >> (i * 8)) & 0xFF));
    }
}

inline void AppendBytes(std::vector<uint8_t> &out, const std::vector<uint8_t> &data)
{
    out.insert(out.end(), data.cbegin(), data.cend());
}

inline void AppendString(std::vector<uint8_t> &out, std::string_view text)
{
    out.insert(out.end(), text.cbegin(), text.cend());
}

inline size_t AlignTo4(size_t value)
{
    return (value + 3) & ~static_cast<size_t>(3);
}

inline void PadTo4(std::vector<uint8_t> &out)
{
    while ((out.size() % 4) != 0)
    {
        out.push_back(0);
    }
}

// Append |value| in the ECMA-335 II.23.2 compressed unsigned integer format.
inline void AppendCompressedU32(std::vector<uint8_t> &out, uint32_t value)
{
    if (value < 0x80)
    {
        out.push_back(static_cast<uint8_t>(value));
    }
    else if (value < 0x4000)
    {
        out.push_back(static_cast<uint8_t>(0x80 | (value >> 8)));
        out.push_back(static_cast<uint8_t>(value & 0xFF));
    }
    else if (value <= 0x1FFFFFFF)
    {
        out.push_back(static_cast<uint8_t>(0xC0 | (value >> 24)));
        out.push_back(static_cast<uint8_t>((value >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(value & 0xFF));
    }
    else
    {
        ADD_FAILURE() << "Compressed unsigned value out of range: " << value;
    }
}

// Append |value| in the ECMA-335 II.23.2 compressed signed integer format. The encoding uses the
// smallest representation that can hold the value.
inline void AppendCompressedI32(std::vector<uint8_t> &out, int32_t value)
{
    if (value >= -64 && value <= 63)
    {
        uint32_t raw =
            value >= 0 ? (static_cast<uint32_t>(value) << 1) : ((static_cast<uint32_t>(value) & 0x3F) << 1) | 1U;
        AppendCompressedU32(out, raw);
    }
    else if (value >= -8192 && value <= 8191)
    {
        uint32_t raw =
            value >= 0 ? (static_cast<uint32_t>(value) << 1) : ((static_cast<uint32_t>(value) & 0x1FFF) << 1) | 1U;
        out.push_back(static_cast<uint8_t>(0x80 | (raw >> 8)));
        out.push_back(static_cast<uint8_t>(raw & 0xFF));
    }
    else if (value >= -268435456 && value <= 268435455)
    {
        uint32_t raw =
            value >= 0 ? (static_cast<uint32_t>(value) << 1) : ((static_cast<uint32_t>(value) & 0x0FFFFFFF) << 1) | 1U;
        out.push_back(static_cast<uint8_t>(0xC0 | (raw >> 24)));
        out.push_back(static_cast<uint8_t>((raw >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((raw >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(raw & 0xFF));
    }
    else
    {
        ADD_FAILURE() << "Compressed signed value out of range: " << value;
    }
}

// -----------------------------------------------------------------------------
// Handle ownership
// -----------------------------------------------------------------------------

// Owns a metadata handle. The metadata bytes must outlive the handle object.
class MetadataHandle
{
  public:

    MetadataHandle() = default;

    ~MetadataHandle()
    {
        Reset();
    }

    MetadataHandle(const MetadataHandle &) = delete;
    MetadataHandle &operator=(const MetadataHandle &) = delete;

    MetadataHandle(MetadataHandle &&other) noexcept
        : m_handle(other.m_handle)
    {
        other.m_handle = nullptr;
    }

    MetadataHandle &operator=(MetadataHandle &&other) noexcept
    {
        if (this != &other)
        {
            Reset();
            m_handle = other.m_handle;
            other.m_handle = nullptr;
        }
        return *this;
    }

    bool Create(const std::vector<uint8_t> &metadata)
    {
        Reset();
        return md_create_handle(metadata.data(), metadata.size(), &m_handle);
    }

    void Reset() noexcept
    {
        if (m_handle != nullptr)
        {
            md_destroy_handle(m_handle);
            m_handle = nullptr;
        }
    }

    mdhandle_t Get() const noexcept
    {
        return m_handle;
    }

  private:

    mdhandle_t m_handle = nullptr;
};

// Owns metadata bytes together with a handle created over them. The handle is destroyed before the bytes.
class MetadataInstance
{
  public:

    MetadataInstance() = default;

    MetadataInstance(const MetadataInstance &) = delete;
    MetadataInstance &operator=(const MetadataInstance &) = delete;

    bool Create(std::vector<uint8_t> metadata)
    {
        m_handle.Reset();
        m_metadata = std::move(metadata);
        return m_handle.Create(m_metadata);
    }

    mdhandle_t Handle() const noexcept
    {
        return m_handle.Get();
    }

    const std::vector<uint8_t> &Bytes() const noexcept
    {
        return m_metadata;
    }

  private:

    std::vector<uint8_t> m_metadata;
    MetadataHandle m_handle;
};

// -----------------------------------------------------------------------------
// Heaps
// -----------------------------------------------------------------------------

// Builds a #Strings heap. Offset 0 is always the empty string.
class StringsHeapBuilder
{
  public:

    StringsHeapBuilder() = default;

    uint32_t Add(std::string_view text)
    {
        const auto offset = static_cast<uint32_t>(m_data.size());
        AppendString(m_data, text);
        m_data.push_back(0);
        return offset;
    }

    uint32_t AddRaw(const std::vector<uint8_t> &raw)
    {
        const auto offset = static_cast<uint32_t>(m_data.size());
        AppendBytes(m_data, raw);
        return offset;
    }

    const std::vector<uint8_t> &Bytes() const noexcept
    {
        return m_data;
    }

  private:

    // II.24.2.3: the first character must be '\0'.
    std::vector<uint8_t> m_data{0};
};

// Builds a #Blob heap. Offset 0 points at the empty blob.
class BlobHeapBuilder
{
  public:

    BlobHeapBuilder() = default;

    uint32_t Add(const std::vector<uint8_t> &blob)
    {
        const auto offset = static_cast<uint32_t>(m_data.size());
        AppendCompressedU32(m_data, static_cast<uint32_t>(blob.size()));
        AppendBytes(m_data, blob);
        return offset;
    }

    uint32_t Add(std::string_view text)
    {
        const std::vector<uint8_t> blob(text.cbegin(), text.cend());
        return Add(blob);
    }

    // Adds bytes to the heap without a length prefix. Used to build malformed blob entries.
    uint32_t AddRaw(const std::vector<uint8_t> &raw)
    {
        const auto offset = static_cast<uint32_t>(m_data.size());
        AppendBytes(m_data, raw);
        return offset;
    }

    const std::vector<uint8_t> &Bytes() const noexcept
    {
        return m_data;
    }

  private:

    // II.24.2.4: the first element must be 0.
    std::vector<uint8_t> m_data{0};
};

// Builds a #GUID heap. GUID indices are 1-based.
class GuidHeapBuilder
{
  public:

    uint32_t Add(const std::array<uint8_t, 16> &guid)
    {
        m_data.insert(m_data.end(), guid.cbegin(), guid.cend());
        return static_cast<uint32_t>(m_data.size() / 16);
    }

    const std::vector<uint8_t> &Bytes() const noexcept
    {
        return m_data;
    }

  private:

    std::vector<uint8_t> m_data;
};

inline std::array<uint8_t, 16> MakeGuid(uint8_t seed)
{
    std::array<uint8_t, 16> guid{};
    for (size_t i = 0; i < guid.size(); ++i)
    {
        guid[i] = static_cast<uint8_t>(seed + i);
    }
    return guid;
}

// -----------------------------------------------------------------------------
// Metadata root
// -----------------------------------------------------------------------------

inline const std::vector<uint8_t> &DefaultVersionBytes()
{
    static const std::vector<uint8_t> version{'v', '4', '.', '0', '.', '3', '0', '3', '1', '9', 0};
    return version;
}

// Appends a metadata root header. |versionLength| is stored in the header; |versionBytes| are padded
// with zeros to a 4-byte boundary as the runtime does.
inline void AppendMetadataRoot(std::vector<uint8_t> &out, uint16_t flags, uint16_t streamCount,
                               const std::vector<uint8_t> &versionBytes, uint32_t versionLength,
                               uint32_t signature = metadataSignature, uint16_t majorVersion = 1,
                               uint16_t minorVersion = 1, uint32_t reserved = 0)
{
    AppendU32(out, signature);
    AppendU16(out, majorVersion);
    AppendU16(out, minorVersion);
    AppendU32(out, reserved);
    AppendU32(out, versionLength);
    AppendBytes(out, versionBytes);
    const size_t paddedSize = AlignTo4(versionBytes.size());
    out.insert(out.end(), paddedSize - versionBytes.size(), 0);
    AppendU16(out, flags);
    AppendU16(out, streamCount);
}

inline void AppendStreamHeader(std::vector<uint8_t> &out, std::string_view name, uint32_t offset, uint32_t size)
{
    AppendU32(out, offset);
    AppendU32(out, size);
    AppendString(out, name);
    out.push_back(0);
    const size_t paddedSize = AlignTo4(name.size() + 1);
    out.insert(out.end(), paddedSize - (name.size() + 1), 0);
}

// Builds a full metadata image from a list of streams.
class MetadataBuilder
{
  public:

    struct Stream
    {
        std::string name;
        std::vector<uint8_t> data;
    };

    MetadataBuilder &SetSignature(uint32_t signature)
    {
        m_signature = signature;
        return *this;
    }

    MetadataBuilder &SetMajorVersion(uint16_t majorVersion)
    {
        m_majorVersion = majorVersion;
        return *this;
    }

    MetadataBuilder &SetMinorVersion(uint16_t minorVersion)
    {
        m_minorVersion = minorVersion;
        return *this;
    }

    MetadataBuilder &SetFlags(uint16_t flags)
    {
        m_flags = flags;
        return *this;
    }

    MetadataBuilder &SetVersionBytes(std::vector<uint8_t> versionBytes)
    {
        m_versionBytes = std::move(versionBytes);
        return *this;
    }

    MetadataBuilder &SetVersionLengthOverride(uint32_t versionLength)
    {
        m_versionLength = versionLength;
        return *this;
    }

    MetadataBuilder &AddStream(std::string_view name, std::vector<uint8_t> data)
    {
        m_streams.push_back(Stream{std::string(name), std::move(data)});
        return *this;
    }

    std::vector<uint8_t> Build() const
    {
        size_t headerSize = 16 + AlignTo4(m_versionBytes.size()) + 4;
        for (const Stream &stream : m_streams)
        {
            headerSize += 8 + AlignTo4(stream.name.size() + 1);
        }

        std::vector<uint32_t> offsets(m_streams.size(), 0);
        size_t current = headerSize;
        for (size_t i = 0; i < m_streams.size(); ++i)
        {
            offsets[i] = static_cast<uint32_t>(current);
            current += m_streams[i].data.size();
            if (i + 1 < m_streams.size())
            {
                current = AlignTo4(current);
            }
        }

        std::vector<uint8_t> out;
        AppendMetadataRoot(out, m_flags, static_cast<uint16_t>(m_streams.size()), m_versionBytes,
                           m_versionLength.value_or(static_cast<uint32_t>(m_versionBytes.size())), m_signature,
                           m_majorVersion, m_minorVersion);
        for (size_t i = 0; i < m_streams.size(); ++i)
        {
            AppendStreamHeader(out, m_streams[i].name, offsets[i], static_cast<uint32_t>(m_streams[i].data.size()));
        }
        for (size_t i = 0; i < m_streams.size(); ++i)
        {
            AppendBytes(out, m_streams[i].data);
            if (i + 1 < m_streams.size())
            {
                PadTo4(out);
            }
        }
        return out;
    }

  private:

    uint32_t m_signature = metadataSignature;
    uint16_t m_majorVersion = 1;
    uint16_t m_minorVersion = 1;
    uint16_t m_flags = 0;
    std::vector<uint8_t> m_versionBytes = DefaultVersionBytes();
    std::optional<uint32_t> m_versionLength;
    std::vector<Stream> m_streams;
};

// -----------------------------------------------------------------------------
// Table stream
// -----------------------------------------------------------------------------

enum class ColumnKind : uint8_t
{
    Constant2,
    Constant4,
    StringIndex,
    GuidIndex,
    BlobIndex,
    TableIndex,
    CodedIndex,
};

struct ColumnSpec
{
    ColumnKind kind;
    uint8_t reference;
};

constexpr ColumnSpec Constant2()
{
    return ColumnSpec{ColumnKind::Constant2, 0};
}

constexpr ColumnSpec Constant4()
{
    return ColumnSpec{ColumnKind::Constant4, 0};
}

constexpr ColumnSpec StringIndex()
{
    return ColumnSpec{ColumnKind::StringIndex, 0};
}

constexpr ColumnSpec GuidIndex()
{
    return ColumnSpec{ColumnKind::GuidIndex, 0};
}

constexpr ColumnSpec BlobIndex()
{
    return ColumnSpec{ColumnKind::BlobIndex, 0};
}

constexpr ColumnSpec TableIndex(mdtable_id_t table)
{
    return ColumnSpec{ColumnKind::TableIndex, static_cast<uint8_t>(table)};
}

// Coded index identifiers in the order defined by ECMA-335 II.24.2.6 (and the Portable PDB spec).
enum class CodedIndex : uint8_t
{
    TypeDefOrRef,
    HasConstant,
    HasCustomAttribute,
    HasFieldMarshall,
    HasDeclSecurity,
    MemberRefParent,
    HasSemantics,
    MethodDefOrRef,
    MemberForwarded,
    Implementation,
    CustomAttributeType,
    ResolutionScope,
    TypeOrMethodDef,
    HasCustomDebugInformation,
};

struct CodedIndexSpec
{
    const mdtable_id_t *pTables;
    uint8_t count;
    uint8_t bits;
};

inline CodedIndexSpec GetCodedIndexSpec(CodedIndex index)
{
    static constexpr mdtable_id_t typeDefOrRef[] = {mdtid_TypeDef, mdtid_TypeRef, mdtid_TypeSpec};
    static constexpr mdtable_id_t hasConstant[] = {mdtid_Field, mdtid_Param, mdtid_Property};
    static constexpr mdtable_id_t hasCustomAttribute[] = {
        mdtid_MethodDef,        mdtid_Field,        mdtid_TypeRef,
        mdtid_TypeDef,          mdtid_Param,        mdtid_InterfaceImpl,
        mdtid_MemberRef,        mdtid_Module,       mdtid_DeclSecurity,
        mdtid_Property,         mdtid_Event,        mdtid_StandAloneSig,
        mdtid_ModuleRef,        mdtid_TypeSpec,     mdtid_Assembly,
        mdtid_AssemblyRef,      mdtid_File,         mdtid_ExportedType,
        mdtid_ManifestResource, mdtid_GenericParam, mdtid_GenericParamConstraint,
        mdtid_MethodSpec,
    };
    static constexpr mdtable_id_t hasFieldMarshall[] = {mdtid_Field, mdtid_Param};
    static constexpr mdtable_id_t hasDeclSecurity[] = {mdtid_TypeDef, mdtid_MethodDef, mdtid_Assembly};
    static constexpr mdtable_id_t memberRefParent[] = {mdtid_TypeDef, mdtid_TypeRef, mdtid_ModuleRef, mdtid_MethodDef,
                                                       mdtid_TypeSpec};
    static constexpr mdtable_id_t hasSemantics[] = {mdtid_Event, mdtid_Property};
    static constexpr mdtable_id_t methodDefOrRef[] = {mdtid_MethodDef, mdtid_MemberRef};
    static constexpr mdtable_id_t memberForwarded[] = {mdtid_Field, mdtid_MethodDef};
    static constexpr mdtable_id_t implementation[] = {mdtid_File, mdtid_AssemblyRef, mdtid_ExportedType};
    static constexpr mdtable_id_t customAttributeType[] = {mdtid_Unused, mdtid_Unused, mdtid_MethodDef, mdtid_MemberRef,
                                                           mdtid_Unused};
    static constexpr mdtable_id_t resolutionScope[] = {mdtid_Module, mdtid_ModuleRef, mdtid_AssemblyRef, mdtid_TypeRef};
    static constexpr mdtable_id_t typeOrMethodDef[] = {mdtid_TypeDef, mdtid_MethodDef};
    static constexpr mdtable_id_t hasCustomDebugInformation[] = {
        mdtid_MethodDef,        mdtid_Field,         mdtid_TypeRef,
        mdtid_TypeDef,          mdtid_Param,         mdtid_InterfaceImpl,
        mdtid_MemberRef,        mdtid_Module,        mdtid_DeclSecurity,
        mdtid_Property,         mdtid_Event,         mdtid_StandAloneSig,
        mdtid_ModuleRef,        mdtid_TypeSpec,      mdtid_Assembly,
        mdtid_AssemblyRef,      mdtid_File,          mdtid_ExportedType,
        mdtid_ManifestResource, mdtid_GenericParam,  mdtid_GenericParamConstraint,
        mdtid_MethodSpec,       mdtid_Document,      mdtid_LocalScope,
        mdtid_LocalVariable,    mdtid_LocalConstant, mdtid_ImportScope,
    };

    switch (index)
    {
        case CodedIndex::TypeDefOrRef:
            return {typeDefOrRef, 3, 2};
        case CodedIndex::HasConstant:
            return {hasConstant, 3, 2};
        case CodedIndex::HasCustomAttribute:
            return {hasCustomAttribute, 22, 5};
        case CodedIndex::HasFieldMarshall:
            return {hasFieldMarshall, 2, 1};
        case CodedIndex::HasDeclSecurity:
            return {hasDeclSecurity, 3, 2};
        case CodedIndex::MemberRefParent:
            return {memberRefParent, 5, 3};
        case CodedIndex::HasSemantics:
            return {hasSemantics, 2, 1};
        case CodedIndex::MethodDefOrRef:
            return {methodDefOrRef, 2, 1};
        case CodedIndex::MemberForwarded:
            return {memberForwarded, 2, 1};
        case CodedIndex::Implementation:
            return {implementation, 3, 2};
        case CodedIndex::CustomAttributeType:
            return {customAttributeType, 5, 3};
        case CodedIndex::ResolutionScope:
            return {resolutionScope, 4, 2};
        case CodedIndex::TypeOrMethodDef:
            return {typeOrMethodDef, 2, 1};
        case CodedIndex::HasCustomDebugInformation:
            return {hasCustomDebugInformation, 27, 5};
    }
    ADD_FAILURE() << "Unknown coded index";
    return {nullptr, 0, 0};
}

constexpr ColumnSpec CodedIndexColumn(CodedIndex index)
{
    return ColumnSpec{ColumnKind::CodedIndex, static_cast<uint8_t>(index)};
}

// Returns the column layout of a metadata table in specification order.
inline const std::vector<ColumnSpec> &GetTableColumns(mdtable_id_t id)
{
    static const std::vector<ColumnSpec> module{Constant2(), StringIndex(), GuidIndex(), GuidIndex(), GuidIndex()};
    static const std::vector<ColumnSpec> typeRef{CodedIndexColumn(CodedIndex::ResolutionScope), StringIndex(),
                                                 StringIndex()};
    static const std::vector<ColumnSpec> typeDef{Constant4(),
                                                 StringIndex(),
                                                 StringIndex(),
                                                 CodedIndexColumn(CodedIndex::TypeDefOrRef),
                                                 TableIndex(mdtid_Field),
                                                 TableIndex(mdtid_MethodDef)};
    static const std::vector<ColumnSpec> fieldPtr{TableIndex(mdtid_Field)};
    static const std::vector<ColumnSpec> field{Constant2(), StringIndex(), BlobIndex()};
    static const std::vector<ColumnSpec> methodPtr{TableIndex(mdtid_MethodDef)};
    static const std::vector<ColumnSpec> methodDef{Constant4(),   Constant2(), Constant2(),
                                                   StringIndex(), BlobIndex(), TableIndex(mdtid_Param)};
    static const std::vector<ColumnSpec> paramPtr{TableIndex(mdtid_Param)};
    static const std::vector<ColumnSpec> param{Constant2(), Constant2(), StringIndex()};
    static const std::vector<ColumnSpec> interfaceImpl{TableIndex(mdtid_TypeDef),
                                                       CodedIndexColumn(CodedIndex::TypeDefOrRef)};
    static const std::vector<ColumnSpec> memberRef{CodedIndexColumn(CodedIndex::MemberRefParent), StringIndex(),
                                                   BlobIndex()};
    static const std::vector<ColumnSpec> constant{Constant2(), CodedIndexColumn(CodedIndex::HasConstant), BlobIndex()};
    static const std::vector<ColumnSpec> customAttribute{CodedIndexColumn(CodedIndex::HasCustomAttribute),
                                                         CodedIndexColumn(CodedIndex::CustomAttributeType),
                                                         BlobIndex()};
    static const std::vector<ColumnSpec> fieldMarshal{CodedIndexColumn(CodedIndex::HasFieldMarshall), BlobIndex()};
    static const std::vector<ColumnSpec> declSecurity{Constant2(), CodedIndexColumn(CodedIndex::HasDeclSecurity),
                                                      BlobIndex()};
    static const std::vector<ColumnSpec> classLayout{Constant2(), Constant4(), TableIndex(mdtid_TypeDef)};
    static const std::vector<ColumnSpec> fieldLayout{Constant4(), TableIndex(mdtid_Field)};
    static const std::vector<ColumnSpec> standAloneSig{BlobIndex()};
    static const std::vector<ColumnSpec> eventMap{TableIndex(mdtid_TypeDef), TableIndex(mdtid_Event)};
    static const std::vector<ColumnSpec> eventPtr{TableIndex(mdtid_Event)};
    static const std::vector<ColumnSpec> event{Constant2(), StringIndex(), CodedIndexColumn(CodedIndex::TypeDefOrRef)};
    static const std::vector<ColumnSpec> propertyMap{TableIndex(mdtid_TypeDef), TableIndex(mdtid_Property)};
    static const std::vector<ColumnSpec> propertyPtr{TableIndex(mdtid_Property)};
    static const std::vector<ColumnSpec> property{Constant2(), StringIndex(), BlobIndex()};
    static const std::vector<ColumnSpec> methodSemantics{Constant2(), TableIndex(mdtid_MethodDef),
                                                         CodedIndexColumn(CodedIndex::HasSemantics)};
    static const std::vector<ColumnSpec> methodImpl{TableIndex(mdtid_TypeDef),
                                                    CodedIndexColumn(CodedIndex::MethodDefOrRef),
                                                    CodedIndexColumn(CodedIndex::MethodDefOrRef)};
    static const std::vector<ColumnSpec> moduleRef{StringIndex()};
    static const std::vector<ColumnSpec> typeSpec{BlobIndex()};
    static const std::vector<ColumnSpec> implMap{Constant2(), CodedIndexColumn(CodedIndex::MemberForwarded),
                                                 StringIndex(), TableIndex(mdtid_ModuleRef)};
    static const std::vector<ColumnSpec> fieldRva{Constant4(), TableIndex(mdtid_Field)};
    static const std::vector<ColumnSpec> encLog{Constant4(), Constant4()};
    static const std::vector<ColumnSpec> encMap{Constant4()};
    static const std::vector<ColumnSpec> assembly{Constant4(), Constant2(), Constant2(),   Constant2(),  Constant2(),
                                                  Constant4(), BlobIndex(), StringIndex(), StringIndex()};
    static const std::vector<ColumnSpec> assemblyProcessor{Constant4()};
    static const std::vector<ColumnSpec> assemblyOs{Constant4(), Constant4(), Constant4()};
    static const std::vector<ColumnSpec> assemblyRef{Constant2(),   Constant2(),   Constant2(),
                                                     Constant2(),   Constant4(),   BlobIndex(),
                                                     StringIndex(), StringIndex(), BlobIndex()};
    static const std::vector<ColumnSpec> assemblyRefProcessor{Constant4(), TableIndex(mdtid_AssemblyRef)};
    static const std::vector<ColumnSpec> assemblyRefOs{Constant4(), Constant4(), Constant4(),
                                                       TableIndex(mdtid_AssemblyRef)};
    static const std::vector<ColumnSpec> file{Constant4(), StringIndex(), BlobIndex()};
    static const std::vector<ColumnSpec> exportedType{Constant4(), Constant4(), StringIndex(), StringIndex(),
                                                      CodedIndexColumn(CodedIndex::Implementation)};
    static const std::vector<ColumnSpec> manifestResource{Constant4(), Constant4(), StringIndex(),
                                                          CodedIndexColumn(CodedIndex::Implementation)};
    static const std::vector<ColumnSpec> nestedClass{TableIndex(mdtid_TypeDef), TableIndex(mdtid_TypeDef)};
    static const std::vector<ColumnSpec> genericParam{Constant2(), Constant2(),
                                                      CodedIndexColumn(CodedIndex::TypeOrMethodDef), StringIndex()};
    static const std::vector<ColumnSpec> methodSpec{CodedIndexColumn(CodedIndex::MethodDefOrRef), BlobIndex()};
    static const std::vector<ColumnSpec> genericParamConstraint{TableIndex(mdtid_GenericParam),
                                                                CodedIndexColumn(CodedIndex::TypeDefOrRef)};
#ifdef DNMD_PORTABLE_PDB
    static const std::vector<ColumnSpec> document{BlobIndex(), GuidIndex(), BlobIndex(), GuidIndex()};
    static const std::vector<ColumnSpec> methodDebugInformation{TableIndex(mdtid_Document), BlobIndex()};
    static const std::vector<ColumnSpec> localScope{TableIndex(mdtid_MethodDef),
                                                    TableIndex(mdtid_ImportScope),
                                                    TableIndex(mdtid_LocalVariable),
                                                    TableIndex(mdtid_LocalConstant),
                                                    Constant4(),
                                                    Constant4()};
    static const std::vector<ColumnSpec> localVariable{Constant2(), Constant2(), StringIndex()};
    static const std::vector<ColumnSpec> localConstant{StringIndex(), BlobIndex()};
    static const std::vector<ColumnSpec> importScope{TableIndex(mdtid_ImportScope), BlobIndex()};
    static const std::vector<ColumnSpec> stateMachineMethod{TableIndex(mdtid_MethodDef), TableIndex(mdtid_MethodDef)};
    static const std::vector<ColumnSpec> customDebugInformation{CodedIndexColumn(CodedIndex::HasCustomDebugInformation),
                                                                GuidIndex(), BlobIndex()};
#endif // DNMD_PORTABLE_PDB

    switch (id)
    {
        case mdtid_Module:
            return module;
        case mdtid_TypeRef:
            return typeRef;
        case mdtid_TypeDef:
            return typeDef;
        case mdtid_FieldPtr:
            return fieldPtr;
        case mdtid_Field:
            return field;
        case mdtid_MethodPtr:
            return methodPtr;
        case mdtid_MethodDef:
            return methodDef;
        case mdtid_ParamPtr:
            return paramPtr;
        case mdtid_Param:
            return param;
        case mdtid_InterfaceImpl:
            return interfaceImpl;
        case mdtid_MemberRef:
            return memberRef;
        case mdtid_Constant:
            return constant;
        case mdtid_CustomAttribute:
            return customAttribute;
        case mdtid_FieldMarshal:
            return fieldMarshal;
        case mdtid_DeclSecurity:
            return declSecurity;
        case mdtid_ClassLayout:
            return classLayout;
        case mdtid_FieldLayout:
            return fieldLayout;
        case mdtid_StandAloneSig:
            return standAloneSig;
        case mdtid_EventMap:
            return eventMap;
        case mdtid_EventPtr:
            return eventPtr;
        case mdtid_Event:
            return event;
        case mdtid_PropertyMap:
            return propertyMap;
        case mdtid_PropertyPtr:
            return propertyPtr;
        case mdtid_Property:
            return property;
        case mdtid_MethodSemantics:
            return methodSemantics;
        case mdtid_MethodImpl:
            return methodImpl;
        case mdtid_ModuleRef:
            return moduleRef;
        case mdtid_TypeSpec:
            return typeSpec;
        case mdtid_ImplMap:
            return implMap;
        case mdtid_FieldRva:
            return fieldRva;
        case mdtid_ENCLog:
            return encLog;
        case mdtid_ENCMap:
            return encMap;
        case mdtid_Assembly:
            return assembly;
        case mdtid_AssemblyProcessor:
            return assemblyProcessor;
        case mdtid_AssemblyOS:
            return assemblyOs;
        case mdtid_AssemblyRef:
            return assemblyRef;
        case mdtid_AssemblyRefProcessor:
            return assemblyRefProcessor;
        case mdtid_AssemblyRefOS:
            return assemblyRefOs;
        case mdtid_File:
            return file;
        case mdtid_ExportedType:
            return exportedType;
        case mdtid_ManifestResource:
            return manifestResource;
        case mdtid_NestedClass:
            return nestedClass;
        case mdtid_GenericParam:
            return genericParam;
        case mdtid_MethodSpec:
            return methodSpec;
        case mdtid_GenericParamConstraint:
            return genericParamConstraint;
#ifdef DNMD_PORTABLE_PDB
        case mdtid_Document:
            return document;
        case mdtid_MethodDebugInformation:
            return methodDebugInformation;
        case mdtid_LocalScope:
            return localScope;
        case mdtid_LocalVariable:
            return localVariable;
        case mdtid_LocalConstant:
            return localConstant;
        case mdtid_ImportScope:
            return importScope;
        case mdtid_StateMachineMethod:
            return stateMachineMethod;
        case mdtid_CustomDebugInformation:
            return customDebugInformation;
#endif // DNMD_PORTABLE_PDB
        default:
            break;
    }

    static const std::vector<ColumnSpec> empty;
    return empty;
}

// Builds the #~ or #- metadata tables stream. Column widths are computed from the same rules as the
// ECMA-335 specification, including referenced row counts from the #Pdb stream.
class TableStreamBuilder
{
  public:

    using Row = std::vector<uint32_t>;
    using Rows = std::vector<Row>;
    using RowCounts = std::array<uint32_t, maxTableCount>;

    TableStreamBuilder &SetHeapSizes(uint8_t heapSizes)
    {
        m_heapSizes = heapSizes;
        return *this;
    }

    TableStreamBuilder &SetMinimalDelta(bool minimalDelta)
    {
        m_minimalDelta = minimalDelta;
        return *this;
    }

    TableStreamBuilder &SetSortedTables(uint64_t sortedTables)
    {
        m_sortedTables = sortedTables;
        return *this;
    }

    TableStreamBuilder &SetMajorVersion(uint8_t majorVersion)
    {
        m_majorVersion = majorVersion;
        return *this;
    }

    TableStreamBuilder &SetMinorVersion(uint8_t minorVersion)
    {
        m_minorVersion = minorVersion;
        return *this;
    }

    TableStreamBuilder &SetReservedByte(uint8_t reserved)
    {
        m_reserved = reserved;
        return *this;
    }

    TableStreamBuilder &SetReferencedRowCounts(const RowCounts &rowCounts)
    {
        m_referencedRowCounts = rowCounts;
        return *this;
    }

    TableStreamBuilder &AddTable(mdtable_id_t id, Rows rows)
    {
        const auto index = static_cast<size_t>(id);
        if (index >= maxTableCount || rows.empty())
        {
            ADD_FAILURE() << "Invalid table id or empty table in table stream builder";
            return *this;
        }
        m_tables[index] = std::move(rows);
        return *this;
    }

    std::vector<uint8_t> Build() const
    {
        RowCounts rowCounts{};
        uint64_t validTables = 0;
        for (size_t i = 0; i < maxTableCount; ++i)
        {
            rowCounts[i] = static_cast<uint32_t>(m_tables[i].size()) + m_referencedRowCounts[i];
            if (!m_tables[i].empty())
            {
                validTables |= uint64_t{1} << i;
            }
        }

        std::vector<uint8_t> out;
        AppendU32(out, 0); // Reserved
        AppendU8(out, m_majorVersion);
        AppendU8(out, m_minorVersion);
        AppendU8(out, m_heapSizes);
        AppendU8(out, m_reserved);
        AppendU64(out, validTables);
        AppendU64(out, m_sortedTables);

        for (size_t i = 0; i < maxTableCount; ++i)
        {
            if ((validTables & (uint64_t{1} << i)) != 0)
            {
                AppendU32(out, static_cast<uint32_t>(m_tables[i].size()));
            }
        }

        // 0x40 ExtraData flag: an extra 4-byte integer precedes the table rows.
        if ((m_heapSizes & heapSizeExtraData) != 0)
        {
            AppendU32(out, 0);
        }

        for (size_t i = 0; i < maxTableCount; ++i)
        {
            if (m_tables[i].empty())
            {
                continue;
            }
            const std::vector<ColumnSpec> &columns = GetTableColumns(static_cast<mdtable_id_t>(i));
            if (columns.empty())
            {
                ADD_FAILURE() << "No column layout for table id " << i;
                continue;
            }
            for (const Row &row : m_tables[i])
            {
                if (row.size() != columns.size())
                {
                    ADD_FAILURE() << "Row has " << row.size() << " values, expected " << columns.size() << " for table "
                                  << i;
                    continue;
                }
                for (size_t c = 0; c < columns.size(); ++c)
                {
                    const uint8_t width = ColumnWidth(columns[c], rowCounts);
                    if (width == 2)
                    {
                        if (row[c] > 0xFFFF)
                        {
                            ADD_FAILURE() << "Value " << row[c] << " does not fit in a 2-byte column";
                        }
                        AppendU16(out, static_cast<uint16_t>(row[c] & 0xFFFF));
                    }
                    else
                    {
                        AppendU32(out, row[c]);
                    }
                }
            }
        }
        return out;
    }

  private:

    uint8_t ColumnWidth(const ColumnSpec &column, const RowCounts &rowCounts) const
    {
        switch (column.kind)
        {
            case ColumnKind::Constant2:
                return 2;
            case ColumnKind::Constant4:
                return 4;
            case ColumnKind::StringIndex:
                return (m_heapSizes & heapSizeStrings) != 0 ? 4 : 2;
            case ColumnKind::GuidIndex:
                return (m_heapSizes & heapSizeGuid) != 0 ? 4 : 2;
            case ColumnKind::BlobIndex:
                return (m_heapSizes & heapSizeBlob) != 0 ? 4 : 2;
            case ColumnKind::TableIndex:
                return (rowCounts[column.reference] < 0x10000 && !m_minimalDelta) ? 2 : 4;
            case ColumnKind::CodedIndex:
            {
                const CodedIndexSpec spec = GetCodedIndexSpec(static_cast<CodedIndex>(column.reference));
                uint32_t maxRows = 0;
                for (uint8_t i = 0; i < spec.count; ++i)
                {
                    if (spec.pTables[i] != mdtid_Unused)
                    {
                        maxRows = std::max(maxRows, rowCounts[static_cast<size_t>(spec.pTables[i])]);
                    }
                }
                const uint32_t maxRows2b = uint32_t{1} << (16 - spec.bits);
                return (maxRows < maxRows2b && !m_minimalDelta) ? 2 : 4;
            }
        }
        ADD_FAILURE() << "Unknown column kind";
        return 4;
    }

    uint8_t m_heapSizes = 0;
    bool m_minimalDelta = false;
    uint64_t m_sortedTables = 0;
    uint8_t m_majorVersion = tableStreamMajorVersion;
    uint8_t m_minorVersion = tableStreamMinorVersion;
    uint8_t m_reserved = tableStreamReservedByte;
    RowCounts m_referencedRowCounts{};
    std::array<Rows, maxTableCount> m_tables;
};

// Appends a tables stream header without row counts and row data, for the tests that need a header
// with values the TableStreamBuilder never produces.
inline void AppendTablesStreamHeader(std::vector<uint8_t> &out, uint8_t heapSizes, uint64_t validTables,
                                     uint64_t sortedTables = 0)
{
    AppendU32(out, 0); // Reserved
    AppendU8(out, tableStreamMajorVersion);
    AppendU8(out, tableStreamMinorVersion);
    AppendU8(out, heapSizes);
    AppendU8(out, tableStreamReservedByte);
    AppendU64(out, validTables);
    AppendU64(out, sortedTables);
}

// Returns a PDB ID whose bytes increase from |seed|, so tests can tell one ID from another.
inline std::array<uint8_t, pdbIdSize> MakePdbId(uint8_t seed = 1)
{
    std::array<uint8_t, pdbIdSize> pdbId{};
    for (size_t i = 0; i < pdbId.size(); ++i)
    {
        pdbId[i] = static_cast<uint8_t>(seed + i);
    }
    return pdbId;
}

// Builds the #Pdb stream of a Portable PDB: PDB ID, entry point token, referenced type system tables mask
// and the row counts of the referenced type system tables.
inline std::vector<uint8_t> BuildPdbStream(const std::array<uint8_t, pdbIdSize> &pdbId, mdToken entryPoint,
                                           const std::array<uint32_t, maxTableCount> &referencedRowCounts)
{
    std::vector<uint8_t> out;
    out.insert(out.end(), pdbId.cbegin(), pdbId.cend());
    AppendU32(out, entryPoint);
    uint64_t mask = 0;
    for (size_t i = 0; i < maxTableCount; ++i)
    {
        if (referencedRowCounts[i] != 0)
        {
            mask |= uint64_t{1} << i;
        }
    }
    AppendU64(out, mask);
    for (size_t i = 0; i < maxTableCount; ++i)
    {
        if (referencedRowCounts[i] != 0)
        {
            AppendU32(out, referencedRowCounts[i]);
        }
    }
    return out;
}

// Returns a token whose table part is |table| and whose row part is |row|.
inline mdToken MakeToken(mdtable_id_t table, uint32_t row)
{
    return (static_cast<uint32_t>(table) << 24) | (row & 0x00FFFFFFU);
}

// Returns a coded index value with the given tag and row.
inline uint32_t MakeCodedIndex(CodedIndex index, uint32_t tag, uint32_t row)
{
    const CodedIndexSpec spec = GetCodedIndexSpec(index);
    EXPECT_LT(tag, spec.count);
    return (row << spec.bits) | (tag & ((uint32_t{1} << spec.bits) - 1));
}

} // namespace DnmdTestUtil

#endif // UNIT_TESTS_THIRD_PARTY_DNMD_TEST_UTIL_H
