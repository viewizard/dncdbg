// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Member walking of the walkers (src/debugger/evaluation/walkers/walker_members.cpp).
//
// WalkMembers() offers the fields and the properties of the value to the callback of the caller, and
// WalkStaticMembers() offers the static fields and the static properties of the type. The walkers read the members
// from the metadata of the type and of its base types, read the values of the members through the managed debugging
// API and the helpers that the doubles of walker_members_test_stub.cpp replace, and filter the members: the members
// that the debugger must not show (compiler generated names, DebuggerBrowsableState.Never members and the members of
// a null reference) are skipped, the members marked with DebuggerBrowsableState.RootHidden are unwrapped, and the
// walkers offer the elements of an array value by their indexes, the members of a type proxy value, the members of
// the underlying value of System.Nullable<T> and the members of the base types as well.
//
// The metadata of the debuggee is served by MetadataTestUtil::FakeMetaDataImport, the managed debugging API of the
// types, the classes, the functions, the frame and the thread by the doubles of
// unit-tests/metadata/helpers_test_util.h, the values, the types with their static fields and the memory image of the
// debuggee by the doubles of walker_members_test_util.h and unit-tests/debuginfo/debuginfo_test_util.h. The tests
// assemble the field and method signatures and the attribute blobs from the ECMA-335 encodings, so the bytes that
// the walkers parse are visible in the tests themselves.
//
// The internal state of the member walkers (the cache of the initialized types and the cache of the module image
// kinds) is shared by all the tests of the suite, so the fixture clears it before and after every test.
//
// The walkers namespace is renamed for the tests (see unit-tests/CMakeLists.txt), so the tests share the test
// executable with the tests of the other debugger layers, whose stubs double the walkers.

#include "config/config.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "unit-tests/debugger/evaluation/walkers/walker_members_test_util.h"
#include "unit-tests/debuginfo/debuginfo_test_util.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{

namespace Config = DNCDbg::Config;
namespace Walkers = DNCDbg::Walkers;

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::S_CAN_EXIT;
using DNCDbg::ToRelease;
using DNCDbg::WSTRING;

using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeCode;
using MetadataTestUtil::FakeFrame;
using MetadataTestUtil::FakeFunction;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeThread;
using MetadataTestUtil::FakeType;

using WalkerMembersTestUtil::FakeWalkerType;
using WalkerMembersTestUtil::FakeWalkerValue;
using WalkerMembersTestUtil::GetStub;
using WalkerMembersTestUtil::WalkerMembersStub;

// -----------------------------------------------------------------------------
// Test data
// -----------------------------------------------------------------------------

// The names that the tests declare in the metadata of the module: the names of the type definitions of the
// debuggee and the names of the fields and the properties of the walked types.
constexpr auto *pBookTypeName = W("Ns.Book");
constexpr auto *pBaseTypeName = W("Ns.Base");
constexpr auto *pDerivedTypeName = W("Ns.Derived");
constexpr auto *pProxyTypeName = W("Ns.BookProxy");
constexpr auto *pNumberTypeName = W("Ns.Number");
constexpr auto *pDecimalTypeName = W("System.Decimal");
constexpr auto *pNullableTypeName = W("System.Nullable`1");
constexpr auto *pObjectTypeName = W("System.Object");
constexpr auto *pValueTypeName = W("System.ValueType");
constexpr auto *pInt32TypeName = W("System.Int32");
constexpr auto *pDateTimeTypeName = W("Ns.DateTime");
constexpr auto *pSystemArrayTypeName = W("System.Array");
constexpr auto *pStringTypeName = W("System.String");

constexpr auto *pTitleFieldName = W("title");
constexpr auto *pValueFieldName = W("value");
constexpr auto *pHasValueFieldName = W("hasValue");
constexpr auto *pStaticFieldName = W("staticField");
constexpr auto *pLiteralFieldName = W("literal");
constexpr auto *pHiddenFieldName = W("<>k__BackingField");
constexpr auto *pNeverFieldName = W("never");
constexpr auto *pRootHiddenFieldName = W("items");
constexpr auto *pPublicFieldName = W("shown");
constexpr auto *pPrivateFieldName = W("hidden");
constexpr auto *pPropertyName = W("Title");
constexpr auto *pGetterMethodName = W("get_Title");
constexpr auto *pSetterMethodName = W("set_Title");
constexpr auto *pLengthPropertyName = W("Length");
constexpr auto *pLengthGetterMethodName = W("get_Length");
constexpr auto *pStaticCctorName = W(".cctor");

// The base address of the module of the tests.
constexpr CORDB_ADDRESS moduleBaseAddress = 0x100000;

// The addresses of the method tables of the types of the tests, which the type identifier of a type reports in its
// first token: the method table of a type and the method table of a second type of the same module.
constexpr CORDB_ADDRESS methodTableAddress = 0x5000;
constexpr CORDB_ADDRESS secondMethodTableAddress = 0x5010;

// The raw bytes of the single primitive value of the tests, which the tests read as a 64-bit integer.
constexpr uint64_t primitiveValueBytes = 42;

// The calling convention bytes of the method signatures of the tests (ECMA-335 II.23.2.1): the DEFAULT calling
// convention of a static method and the HASTHIS calling convention of an instance method.
constexpr uint8_t sigCallConvDefault = 0x00;
constexpr uint8_t sigCallConvInstance = 0x20;

// The calling convention byte and the element type byte of the field signatures of the tests (ECMA-335 II.23.2).
constexpr uint8_t sigField = 0x06;
constexpr uint8_t sigVoid = 0x01;

// The attributes of the fields and of the accessors of the tests: the public instance member, which the walkers
// offer, and the attributes of the members that the walkers must skip or treat specially.
constexpr DWORD publicInstanceFieldAttributes = fdPublic;
constexpr DWORD publicStaticFieldAttributes = fdPublic | fdStatic;
constexpr DWORD literalFieldAttributes = fdPublic | fdStatic | fdLiteral | fdHasDefault;
constexpr DWORD privateInstanceFieldAttributes = fdPrivate;
constexpr DWORD publicInstanceAccessorAttributes = mdPublic;
constexpr DWORD publicStaticAccessorAttributes = mdPublic | mdStatic;
constexpr DWORD privateInstanceAccessorAttributes = mdPrivate;

// The state of the DebuggerBrowsableAttribute of the members of the tests.
constexpr uint32_t browsableNever = 0;
constexpr uint32_t browsableRootHidden = 3;

// The names of the attribute types of the metadata of the tests.
constexpr auto *pBrowsableAttributeTypeName = W("System.Diagnostics.DebuggerBrowsableAttribute");
constexpr auto *pDisplayAttributeTypeName = W("System.Diagnostics.DebuggerDisplayAttribute");

// The bytes of the prolog of a custom attribute blob (0x0001) and the helpers for the compression of the blobs.
constexpr uint8_t blobPrologByte0 = 0x01;
constexpr uint8_t blobPrologByte1 = 0x00;
constexpr uint8_t bitsPerByte = 8;
constexpr uint8_t byteMask = 0xFF;

// -----------------------------------------------------------------------------
// Signature and attribute builders
// -----------------------------------------------------------------------------

// Returns the signature bytes of a field of the element type `elemType` (ECMA-335 II.23.2.4).
[[nodiscard]] std::vector<uint8_t> FieldSignature(CorElementType elemType)
{
    return {sigField, static_cast<uint8_t>(elemType)};
}

// Returns the signature bytes of a method with the calling convention `callConv`, the count of the parameters and
// the return type `returnType` (ECMA-335 II.23.2.1).
[[nodiscard]] std::vector<uint8_t> MethodSignature(uint8_t callConv, uint8_t argCount, uint8_t returnType = sigVoid)
{
    return {callConv, argCount, returnType};
}

// Appends the prolog of a custom attribute blob (0x0001) to `blob`.
void AppendBlobProlog(std::vector<uint8_t> &blob)
{
    blob.push_back(blobPrologByte0);
    blob.push_back(blobPrologByte1);
}

// Appends a 2-byte little-endian value to `blob`.
void AppendUint16LE(std::vector<uint8_t> &blob, uint16_t value)
{
    blob.push_back(static_cast<uint8_t>(value & byteMask));
    blob.push_back(static_cast<uint8_t>((value >> bitsPerByte) & byteMask));
}

// Appends a 4-byte little-endian value to `blob`.
void AppendUint32LE(std::vector<uint8_t> &blob, uint32_t value)
{
    for (uint32_t i = 0; i < 4; ++i)
    {
        blob.push_back(static_cast<uint8_t>((value >> (i * bitsPerByte)) & byteMask));
    }
}

// Appends a SerString to `blob`: a compressed length followed by the UTF-8 text. The lengths of the strings of the
// tests fit into the single-byte compressed form 0xxxxxxx.
void AppendSerString(std::vector<uint8_t> &blob, std::string_view text)
{
    blob.push_back(static_cast<uint8_t>(text.size()));
    blob.insert(blob.end(), text.cbegin(), text.cend());
}

// Builds the blob of a DebuggerBrowsableAttribute with the browsable state `state` and no named arguments.
[[nodiscard]] std::vector<uint8_t> MakeBrowsableAttributeBlob(uint32_t state)
{
    std::vector<uint8_t> blob;
    AppendBlobProlog(blob);
    AppendUint32LE(blob, state);
    AppendUint16LE(blob, 0); // Named arguments count.
    return blob;
}

// Builds the blob of a DebuggerDisplayAttribute with the display text `text` and no named arguments.
[[nodiscard]] std::vector<uint8_t> MakeDisplayAttributeBlob(std::string_view text)
{
    std::vector<uint8_t> blob;
    AppendBlobProlog(blob);
    AppendSerString(blob, text);
    AppendUint16LE(blob, 0); // Named arguments count.
    return blob;
}

// Adds a DebuggerBrowsableAttribute with the browsable state `state` to the metadata object `objectToken`.
void AddBrowsableAttribute(FakeMetaDataImport &metaDataImport, mdToken objectToken, uint32_t state)
{
    const mdTypeRef attributeType = metaDataImport.AddTypeRef(pBrowsableAttributeTypeName);
    const mdMemberRef attributeCtor = metaDataImport.AddMemberRef(attributeType, W(".ctor"));
    metaDataImport.AddCustomAttribute(objectToken, attributeCtor, MakeBrowsableAttributeBlob(state));
}

// Adds a DebuggerDisplayAttribute with the display text `text` to the metadata object `objectToken`.
void AddDisplayAttribute(FakeMetaDataImport &metaDataImport, mdToken objectToken, std::string_view text)
{
    const mdTypeRef attributeType = metaDataImport.AddTypeRef(pDisplayAttributeTypeName);
    const mdMemberRef attributeCtor = metaDataImport.AddMemberRef(attributeType, W(".ctor"));
    metaDataImport.AddCustomAttribute(objectToken, attributeCtor, MakeDisplayAttributeBlob(text));
}

// -----------------------------------------------------------------------------
// Module image builders
// -----------------------------------------------------------------------------

// The layout of the module images of the tests: the size of the image, the offsets of the PE headers, the offsets of
// the CLR (COR20) header in the loaded layout and in the file layout, and the offsets of the method table data of
// the tests.
constexpr uint16_t peDosMagic = 0x5A4D;
constexpr uint32_t peLfanewOffset = 0x3C;
constexpr uint32_t peNtHeaderOffset = 0x40;
constexpr uint32_t peNtSignature = 0x00004550;
constexpr uint32_t peFileHeaderOffset = peNtHeaderOffset + 4;
constexpr uint32_t peNumberOfSectionsOffset = 2;      // In the file header.
constexpr uint32_t peSizeOfOptionalHeaderOffset = 16; // In the file header.
constexpr uint32_t peOptionalHeaderOffset = peFileHeaderOffset + 20;
constexpr uint16_t pe32Magic = 0x10B;
constexpr uint16_t pe32PlusMagic = 0x20B;
constexpr uint32_t peOptionalHeaderSize32 = 224;
constexpr uint32_t peOptionalHeaderSize64 = 240;
constexpr uint32_t peComDataDirectoryOffset32 = 208; // In the optional header.
constexpr uint32_t peComDataDirectoryOffset64 = 224;
constexpr uint32_t cor20HeaderSize = 72;
constexpr uint32_t cor20MetadataDirectoryOffset = 8;
constexpr uint32_t cor20ManagedNativeHeaderOffset = 64;
constexpr uint32_t cor20LoadedOffset = 0x2000;
constexpr uint32_t cor20FileOffset = 0x400;
constexpr uint32_t metadataRva = 0x2100;
constexpr uint32_t rtrLoadedOffset = 0x2200;
constexpr uint32_t rtrSignatureValue = 0x00525452; // 'RTR'
constexpr uint32_t sectionRva = 0x2000;
constexpr uint32_t sectionSizeOfRawData = 0x1000;
constexpr size_t sectionNameSize = 8;                  // In the section header.
constexpr uint32_t sectionVirtualSizeOffset = 8;       // In the section header.
constexpr uint32_t sectionVirtualAddressOffset = 12;   // In the section header.
constexpr uint32_t sectionSizeOfRawDataOffset = 16;    // In the section header.
constexpr uint32_t sectionPointerToRawDataOffset = 20; // In the section header.
constexpr uint32_t moduleImageSize = 0x4000;
constexpr uint32_t methodTableOffset = 0x3000;
constexpr uint32_t methodTableAuxDataOffsetInImage = 0x3100;
// The offset of the auxiliary data pointer within the method table, which the walkers compute from the pointer
// size of the debuggee.
constexpr size_t methodTableAuxDataOffset = (sizeof(DWORD) * 3) + (sizeof(WORD) * 2) + (sizeof(void *) * 2);

// Writes the bytes of `value` into `image` at `offset`. The structures of the image are stored in the byte order of
// the host, the same way as the walkers read them into their packed structures.
template <typename T>
void WriteImageValue(std::vector<uint8_t> &image, size_t offset, const T &value)
{
    static_assert(std::is_trivially_copyable_v<T>, "Module image values must be trivially copyable");
    std::memcpy(image.data() + offset, &value, sizeof(value));
}

// Writes the PE headers of `image` up to the optional header and returns the offset of the optional header.
[[nodiscard]] uint32_t WritePeHeaders(std::vector<uint8_t> &image, uint16_t optionalHeaderMagic,
                                      uint16_t numberOfSections)
{
    const uint16_t optionalHeaderSize =
        (optionalHeaderMagic == pe32PlusMagic) ? peOptionalHeaderSize64 : peOptionalHeaderSize32;
    WriteImageValue<uint16_t>(image, 0, peDosMagic);
    WriteImageValue<uint32_t>(image, peLfanewOffset, peNtHeaderOffset);
    WriteImageValue<uint32_t>(image, peNtHeaderOffset, peNtSignature);
    WriteImageValue<uint16_t>(image, peFileHeaderOffset + peNumberOfSectionsOffset, numberOfSections);
    WriteImageValue<uint16_t>(image, peFileHeaderOffset + peSizeOfOptionalHeaderOffset, optionalHeaderSize);
    WriteImageValue<uint16_t>(image, peOptionalHeaderOffset, optionalHeaderMagic);
    return peOptionalHeaderOffset;
}

// Writes the COM descriptor data directory entry of the optional header at `optionalHeaderOffset`.
void WriteCor20DataDirectory(std::vector<uint8_t> &image, uint32_t optionalHeaderOffset, uint16_t optionalHeaderMagic,
                             uint32_t cor20Rva, uint32_t cor20Size)
{
    const uint32_t entryOffset =
        (optionalHeaderMagic == pe32PlusMagic) ? peComDataDirectoryOffset64 : peComDataDirectoryOffset32;
    WriteImageValue<uint32_t>(image, optionalHeaderOffset + entryOffset, cor20Rva);
    WriteImageValue<uint32_t>(image, optionalHeaderOffset + entryOffset + 4, cor20Size);
}

// Writes a CLR (COR20) header at `offset` of `image`: the header size, the metadata directory and the managed
// native header directory, which is null for an ordinary IL image.
void WriteCor20Header(std::vector<uint8_t> &image, uint32_t offset, uint32_t metadataDirectoryRva,
                      uint32_t managedNativeHeaderRva)
{
    WriteImageValue<uint32_t>(image, offset, cor20HeaderSize);
    WriteImageValue<uint32_t>(image, offset + cor20MetadataDirectoryOffset, metadataDirectoryRva);
    WriteImageValue<uint32_t>(image, offset + cor20ManagedNativeHeaderOffset, managedNativeHeaderRva);
}

// Builds the memory image of a module in the loaded layout: the relative virtual addresses of the loaded layout map
// to the offsets of the image. `metadataDirectoryRva` is the RVA of the metadata directory of the CLR header (0 for
// an invalid header), `managedNativeHeaderRva` is the RVA of the managed native header (0 for an ordinary IL image)
// and `rtrSignature` is the signature stored at the `rtrLoadedOffset` offset. The image has no section table, so
// the walkers cannot inspect it in the file layout.
[[nodiscard]] std::vector<uint8_t> BuildLoadedModuleImage(uint16_t optionalHeaderMagic, uint32_t metadataDirectoryRva,
                                                          uint32_t managedNativeHeaderRva, uint32_t rtrSignature)
{
    std::vector<uint8_t> image(moduleImageSize, 0);
    const uint32_t optionalHeaderOffset = WritePeHeaders(image, optionalHeaderMagic, 0);
    WriteCor20DataDirectory(image, optionalHeaderOffset, optionalHeaderMagic, cor20LoadedOffset, cor20HeaderSize);
    WriteCor20Header(image, cor20LoadedOffset, metadataDirectoryRva, managedNativeHeaderRva);
    if (managedNativeHeaderRva != 0)
    {
        WriteImageValue<uint32_t>(image, managedNativeHeaderRva, rtrSignature);
    }

    return image;
}

// Builds the memory image of a plain IL module in the file layout: the CLR header is at the `cor20FileOffset` file
// offset, and the single section of the section table translates the `sectionRva` RVA to that offset. The address
// of the loaded layout holds no CLR header, so the walkers inspect the image in the file layout only.
[[nodiscard]] std::vector<uint8_t> BuildFileModuleImage(uint16_t optionalHeaderMagic)
{
    std::vector<uint8_t> image(moduleImageSize, 0);
    const uint32_t optionalHeaderOffset = WritePeHeaders(image, optionalHeaderMagic, 1);
    WriteCor20DataDirectory(image, optionalHeaderOffset, optionalHeaderMagic, sectionRva, cor20HeaderSize);
    const uint32_t optionalHeaderSize =
        (optionalHeaderMagic == pe32PlusMagic) ? peOptionalHeaderSize64 : peOptionalHeaderSize32;
    const uint32_t sectionHeaderOffset = optionalHeaderOffset + optionalHeaderSize;
    const std::array<char, sectionNameSize> sectionName{'.', 't', 'e', 'x', 't', 0, 0, 0};
    WriteImageValue<std::array<char, sectionNameSize>>(image, sectionHeaderOffset, sectionName);
    WriteImageValue<uint32_t>(image, sectionHeaderOffset + sectionVirtualSizeOffset, sectionSizeOfRawData);
    WriteImageValue<uint32_t>(image, sectionHeaderOffset + sectionVirtualAddressOffset, sectionRva);
    WriteImageValue<uint32_t>(image, sectionHeaderOffset + sectionSizeOfRawDataOffset, sectionSizeOfRawData);
    WriteImageValue<uint32_t>(image, sectionHeaderOffset + sectionPointerToRawDataOffset, cor20FileOffset);
    WriteCor20Header(image, cor20FileOffset, metadataRva, 0);
    return image;
}

// Builds the memory image of a module that the walkers cannot inspect as a PE image, with the method table of a
// type at the `methodTableOffset` offset of the image: the pointer to the auxiliary data of the method table points
// to the `auxDataAddress` debuggee address, where the auxiliary flags `auxFlags` are stored.
[[nodiscard]] std::vector<uint8_t> BuildMethodTableImage(uintptr_t auxDataAddress, DWORD auxFlags)
{
    std::vector<uint8_t> image(moduleImageSize, 0);
    WriteImageValue<uintptr_t>(image, methodTableOffset + methodTableAuxDataOffset, auxDataAddress);
    WriteImageValue<DWORD>(image, methodTableAuxDataOffsetInImage, auxFlags);
    return image;
}

// Returns whether the code under test requested a read of the memory at `address`.
[[nodiscard]] bool WasMemoryRead(const DebugInfoTestUtil::FakeProcess &process, CORDB_ADDRESS address)
{
    return std::any_of(process.readRequests.cbegin(), process.readRequests.cend(),
                       [address](const DebugInfoTestUtil::MemoryReadRequest &request)
    { return request.address == address; });
}

// -----------------------------------------------------------------------------
// Test fixture
// -----------------------------------------------------------------------------

// A member that a walk offered to the callback: the declaring type, the static flag, the name, the display text,
// the setter data and the result of the getValue callback of the member.
struct WalkedMember
{
    ICorDebugType *pType{nullptr};
    ICorDebugValue *pSetterThisValue{nullptr};
    ICorDebugType *pSetterPropertyType{nullptr};
    ICorDebugFunction *pSetterFunction{nullptr};
    ICorDebugValue *pValue{nullptr};
    std::string name;
    std::string textWithEval;
    std::string fallbackTypeName;
    HRESULT getValueResult{S_OK};
    bool isStatic{false};
    bool hasTextWithEval{false};
    bool hasSetterData{false};
    bool hasFallbackTypeName{false};
};

// The fixture of the member walker tests. The fixture builds the debuggee of the walked module: the module with
// its metadata import and its memory image, the thread with the process and the frame of the stopped thread, and
// the helper doubles of walker_members_test_stub.cpp configured with the frame of the fixture. Every test starts
// and ends with the internal state of the member walkers cleared, so the caches of the walkers do not leak from one
// test to another.
class WalkerMembersTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        Walkers::WalkMembersCleanup();
        GetStub() = WalkerMembersStub{};
        m_savedEvalFlags = Config::GetEvalFlags();
        Config::SetEvalFlags(Config::evalDefaults);
        Config::Initialize({});

        m_module.pMetaDataImport = &m_metaDataImport;
        m_module.pProcess = &m_process;
        m_module.baseAddress = moduleBaseAddress;
        m_process.imageBase = moduleBaseAddress;
        m_thread.pProcess = &m_process;
        GetStub().pFrame = &m_frame;
    }

    void TearDown() override
    {
        Walkers::WalkMembersCleanup();
        GetStub() = WalkerMembersStub{};
        Config::SetEvalFlags(m_savedEvalFlags);
        Config::Initialize({});
    }

    // Creates a value of the element type `elemType` that the fixture owns.
    FakeWalkerValue *MakeValue(CorElementType elemType)
    {
        m_values.push_back(std::make_unique<FakeWalkerValue>());
        FakeWalkerValue *pValue = m_values.back().get();
        pValue->elemType = elemType;
        return pValue;
    }

    // Creates a type of the element type `elemType` that the fixture owns.
    FakeWalkerType *MakeType(CorElementType elemType)
    {
        m_types.push_back(std::make_unique<FakeWalkerType>());
        FakeWalkerType *pType = m_types.back().get();
        pType->elemType = elemType;
        return pType;
    }

    // Creates a class of the type definition `typeDef` of the module of the fixture that the fixture owns.
    FakeClass *MakeClass(mdTypeDef typeDef)
    {
        m_classes.push_back(std::make_unique<FakeClass>());
        FakeClass *pClass = m_classes.back().get();
        pClass->pModule = &m_module;
        pClass->token = typeDef;
        return pClass;
    }

    // Creates a function of the method `methodDef` of the module of the fixture that the fixture owns and lets
    // the module resolve the function by the token of the method.
    FakeFunction *MakeFunction(mdMethodDef methodDef)
    {
        m_functions.push_back(std::make_unique<FakeFunction>());
        FakeFunction *pFunction = m_functions.back().get();
        pFunction->pModule = &m_module;
        pFunction->token = methodDef;
        m_module.functions[methodDef] = pFunction;
        return pFunction;
    }

    // Adds a type definition with the name `typeName` to the metadata of the module, creates the class and the type
    // of the definition, and connects them. `elemType` is the element type that the type reports, the element type
    // of a class by default, and `extends` is the token of the type that the definition extends.
    FakeWalkerType *MakeClassType(const WSTRING &typeName, CorElementType elemType = ELEMENT_TYPE_CLASS,
                                  mdToken extends = mdTokenNil)
    {
        const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(typeName, extends);
        FakeClass *pClass = MakeClass(typeDef);
        FakeWalkerType *pType = MakeType(elemType);
        pType->pClass = pClass;
        return pType;
    }

    // Creates a value of the element type `elemType` whose exact type is the type `pType`.
    FakeWalkerValue *MakeTypedValue(FakeWalkerType *pType, CorElementType elemType = ELEMENT_TYPE_CLASS)
    {
        FakeWalkerValue *pValue = MakeValue(elemType);
        pValue->pExactType = pType;
        return pValue;
    }

    // Adds a field with the element type `elemType` to the type definition `typeDef` and returns its token.
    mdFieldDef AddField(mdTypeDef typeDef, const WSTRING &name, DWORD flags, CorElementType elemType = ELEMENT_TYPE_I4)
    {
        return m_metaDataImport.AddFieldDef(typeDef, name, flags, FieldSignature(elemType));
    }

    // Adds a field with the signature bytes `signature` and the constant value `constant` to the type definition
    // `typeDef` and returns its token.
    mdFieldDef AddField(mdTypeDef typeDef, const WSTRING &name, DWORD flags, std::vector<uint8_t> signature,
                        std::vector<uint8_t> constant = {})
    {
        return m_metaDataImport.AddFieldDef(typeDef, name, flags, std::move(signature), std::move(constant));
    }

    // Adds a method with the signature bytes `signature` to the type definition `typeDef` and returns its token.
    mdMethodDef AddMethod(mdTypeDef typeDef, const WSTRING &name, DWORD flags, std::vector<uint8_t> signature)
    {
        return m_metaDataImport.AddMethodDef(typeDef, name, flags, std::move(signature));
    }

    // Adds a property with the name `name`, the getter `getter` and the setter `setter` to the type definition
    // `typeDef` and returns its token.
    mdProperty AddProperty(mdTypeDef typeDef, const WSTRING &name, mdMethodDef getter,
                           mdMethodDef setter = mdMethodDefNil)
    {
        return m_metaDataImport.AddPropertyDef(typeDef, name, setter, getter);
    }

    // Adds a static field `name` of the element type int and a static constructor to the type definition `typeDef`
    // and returns the token of the field. `cctorDef` receives the token of the static constructor.
    mdFieldDef AddStaticFieldAndConstructor(mdTypeDef typeDef, const WSTRING &name, mdMethodDef &cctorDef)
    {
        const mdFieldDef fieldDef = AddField(typeDef, name, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
        cctorDef = AddMethod(typeDef, pStaticCctorName, publicStaticAccessorAttributes,
                             MethodSignature(sigCallConvDefault, 0));
        return fieldDef;
    }

    // Returns the names of the members that the walk offered, in the order the walk offered them.
    [[nodiscard]] std::vector<std::string> WalkedNames() const
    {
        std::vector<std::string> names;
        names.reserve(m_walked.size());
        for (const WalkedMember &member : m_walked)
        {
            names.push_back(member.name);
        }
        return names;
    }

    // Records the member that the callback of a walk receives and returns the configured callback result.
    void RecordMember(ICorDebugType *pType, bool isStatic, const std::string &name,
                      const Walkers::GetValueCallback &getValue, Walkers::SetterData *pSetterData,
                      std::string *pTextWithEval)
    {
        WalkedMember member;
        member.pType = pType;
        member.isStatic = isStatic;
        member.name = name;
        if (pTextWithEval != nullptr)
        {
            member.hasTextWithEval = true;
            member.textWithEval = *pTextWithEval;
        }

        if (pSetterData != nullptr)
        {
            member.hasSetterData = true;
            member.pSetterThisValue = pSetterData->trThisValue.GetPtr();
            member.pSetterPropertyType = pSetterData->trPropertyType.GetPtr();
            member.pSetterFunction = pSetterData->trSetterFunction.GetPtr();
        }

        ToRelease<ICorDebugValue> trValue;
        member.getValueResult = getValue(&trValue, &member.fallbackTypeName);
        member.hasFallbackTypeName = !member.fallbackTypeName.empty();
        member.pValue = trValue.GetPtr();

        m_walked.push_back(std::move(member));
    }

    // Walks the members of the value `pInputValue` with the thread of the fixture and records the members that the
    // walk offers.
    HRESULT Walk(ICorDebugValue *pInputValue, FormatSpecifier specifier = FormatSpecifier::None,
                 bool provideSetterData = false)
    {
        return WalkWithThread(pInputValue, &m_thread, FrameLevel(0), specifier, provideSetterData);
    }

    // Walks the members of the value `pInputValue` with the thread `pThread` and records the members that the walk
    // offers.
    HRESULT WalkWithThread(ICorDebugValue *pInputValue, ICorDebugThread *pThread, FrameLevel frameLevel,
                           FormatSpecifier specifier = FormatSpecifier::None, bool provideSetterData = false)
    {
        m_walked.clear();

        const auto cb = [&](ICorDebugType *pType, bool isStatic, const std::string &name,
                            const Walkers::GetValueCallback &getValue, Walkers::SetterData *pSetterData,
                            std::string *pTextWithEval) -> HRESULT
        {
            RecordMember(pType, isStatic, name, getValue, pSetterData, pTextWithEval);
            return m_callbackResult;
        };

        return Walkers::WalkMembers(pInputValue, pThread, frameLevel, provideSetterData, specifier, cb);
    }

    // Walks the static members of the type `pInputType` and records the members that the walk offers.
    HRESULT WalkStatic(ICorDebugType *pInputType, FormatSpecifier specifier = FormatSpecifier::None,
                       bool provideSetterData = false)
    {
        return WalkStaticWithThread(pInputType, &m_thread, specifier, provideSetterData);
    }

    // Walks the static members of the type `pInputType` with the thread `pThread` and records the members that the
    // walk offers.
    HRESULT WalkStaticWithThread(ICorDebugType *pInputType, ICorDebugThread *pThread,
                                 FormatSpecifier specifier = FormatSpecifier::None, bool provideSetterData = false)
    {
        m_walked.clear();

        const auto cb = [&](ICorDebugType *pType, const std::string &name, const Walkers::GetValueCallback &getValue,
                            Walkers::SetterData *pSetterData, std::string *pTextWithEval) -> HRESULT
        {
            RecordMember(pType, true, name, getValue, pSetterData, pTextWithEval);
            return m_callbackResult;
        };

        return Walkers::WalkStaticMembers(pInputType, pThread, FrameLevel(0), provideSetterData, specifier, cb);
    }

  public:

    // The metadata import, the module, the thread, the frame and the memory image of the fake debuggee.
    FakeMetaDataImport m_metaDataImport;
    FakeModule m_module;
    FakeThread m_thread;
    FakeFrame m_frame;
    DebugInfoTestUtil::FakeProcess m_process;

    // The members that the walk offered to the callback, in the order the walk offered them.
    std::vector<WalkedMember> m_walked;

    // The result that the callback of a walk reports for every member that the walk offers.
    HRESULT m_callbackResult{S_OK};

    // The values, the types, the classes and the functions that the fixture owns.
    std::vector<std::unique_ptr<FakeWalkerValue>> m_values;
    std::vector<std::unique_ptr<FakeWalkerType>> m_types;
    std::vector<std::unique_ptr<FakeClass>> m_classes;
    std::vector<std::unique_ptr<FakeFunction>> m_functions;

    // The eval flags of the test run, restored after every test.
    uint32_t m_savedEvalFlags{0};
};

// -----------------------------------------------------------------------------
// WalkMembers(): fields and properties of the walked value
// -----------------------------------------------------------------------------

// An enumeration value has no members to show, so the walk offers nothing.
TEST_F(WalkerMembersTest, SkipsEnumerationValue)
{
    FakeWalkerValue *pValue = MakeValue(ELEMENT_TYPE_VALUETYPE);
    GetStub().isEnumerationValue = true;

    ASSERT_EQ(Walk(pValue), S_OK);
    EXPECT_TRUE(m_walked.empty());
    ASSERT_EQ(GetStub().isEnumerationValueRequests.size(), 1U);
    EXPECT_EQ(GetStub().isEnumerationValueRequests.at(0), pValue);
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
}

// A public instance field is offered with its name, and its value is read from the object value of the walked
// value.
TEST_F(WalkerMembersTest, OffersInstanceField)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdFieldDef fieldDef = AddField(typeDef, pTitleFieldName, publicInstanceFieldAttributes, ELEMENT_TYPE_STRING);
    FakeWalkerValue *pFieldValue = MakeValue(ELEMENT_TYPE_STRING);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    pValue->fieldValues[{typeDef, fieldDef}] = pFieldValue;

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);

    const WalkedMember &member = m_walked.at(0);
    EXPECT_EQ(member.pType, pType);
    EXPECT_FALSE(member.isStatic);
    EXPECT_EQ(member.name, "title");
    EXPECT_TRUE(member.hasTextWithEval);
    EXPECT_TRUE(member.textWithEval.empty());
    EXPECT_EQ(member.getValueResult, S_OK);
    EXPECT_EQ(member.pValue, pFieldValue);

    ASSERT_EQ(pValue->objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(pValue->objectValue.getFieldValueRequests.at(0).classToken, typeDef);
    EXPECT_EQ(pValue->objectValue.getFieldValueRequests.at(0).fieldDef, fieldDef);
    EXPECT_TRUE(m_metaDataImport.m_enumerations.empty());

    // The walk released the references that it took to the walked value, its type and the class of the type.
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pType->m_refCount, 1U);
    EXPECT_EQ(pType->pClass->m_refCount, 1U);
    EXPECT_EQ(m_module.m_refCount, 1U);
    EXPECT_EQ(m_metaDataImport.m_refCount, 1U);
}

// A walked value without the ICorDebugObjectValue interface fails the value of its field, and the walk continues with
// the other members.
TEST_F(WalkerMembersTest, FailsFieldValueWithoutObjectValue)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdFieldDef fieldDef = AddField(typeDef, pTitleFieldName, publicInstanceFieldAttributes);
    const mdMethodDef getter = AddMethod(typeDef, pGetterMethodName, publicInstanceAccessorAttributes,
                                         MethodSignature(sigCallConvInstance, 0));
    AddProperty(typeDef, pPropertyName, getter);
    MakeFunction(getter);
    FakeWalkerValue *pPropertyValue = MakeValue(ELEMENT_TYPE_STRING);
    GetStub().pCallFunctionValue = pPropertyValue;
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    pValue->supportObjectValue = false;
    pValue->fieldValues[{typeDef, fieldDef}] = MakeValue(ELEMENT_TYPE_I4);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 2U);

    const WalkedMember &fieldMember = m_walked.at(0);
    EXPECT_EQ(fieldMember.name, "title");
    EXPECT_EQ(fieldMember.getValueResult, E_NOINTERFACE);
    EXPECT_EQ(fieldMember.pValue, nullptr);

    const WalkedMember &propertyMember = m_walked.at(1);
    EXPECT_EQ(propertyMember.name, "Title");
    EXPECT_EQ(propertyMember.getValueResult, S_OK);
    EXPECT_EQ(propertyMember.pValue, pPropertyValue);

    EXPECT_TRUE(pValue->objectValue.getFieldValueRequests.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pPropertyValue->m_refCount, 1U);
}

// A field whose metadata cannot be read is skipped, and the walk continues with the other members of the type.
TEST_F(WalkerMembersTest, SkipsFieldWithUnreadableMetadata)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    AddField(typeDef, pTitleFieldName, publicInstanceFieldAttributes);
    const mdMethodDef getter = AddMethod(typeDef, pGetterMethodName, publicInstanceAccessorAttributes,
                                         MethodSignature(sigCallConvInstance, 0));
    AddProperty(typeDef, pPropertyName, getter);
    MakeFunction(getter);
    FakeWalkerValue *pPropertyValue = MakeValue(ELEMENT_TYPE_STRING);
    GetStub().pCallFunctionValue = pPropertyValue;
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    m_metaDataImport.getFieldPropsResult = E_FAIL;

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Title");
    EXPECT_EQ(m_walked.at(0).pValue, pPropertyValue);
    EXPECT_TRUE(pValue->objectValue.getFieldValueRequests.empty());
    EXPECT_TRUE(m_metaDataImport.m_enumerations.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A public instance property is offered with its name and its value is read by calling the getter of the property
// with the walked value as the `this` argument.
TEST_F(WalkerMembersTest, OffersInstanceProperty)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdMethodDef getter = AddMethod(typeDef, pGetterMethodName, publicInstanceAccessorAttributes,
                                         MethodSignature(sigCallConvInstance, 0));
    AddProperty(typeDef, pPropertyName, getter);
    FakeFunction *pGetterFunction = MakeFunction(getter);
    FakeWalkerValue *pPropertyValue = MakeValue(ELEMENT_TYPE_STRING);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    GetStub().pCallFunctionValue = pPropertyValue;

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);

    const WalkedMember &member = m_walked.at(0);
    EXPECT_EQ(member.pType, pType);
    EXPECT_FALSE(member.isStatic);
    EXPECT_EQ(member.name, "Title");
    EXPECT_TRUE(member.hasTextWithEval);
    EXPECT_TRUE(member.textWithEval.empty());
    EXPECT_EQ(member.getValueResult, S_OK);
    EXPECT_EQ(member.pValue, pPropertyValue);

    ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U);
    const WalkerMembersStub::CallFunctionRequest &request = GetStub().callFunctionRequests.at(0);
    EXPECT_EQ(request.pThread, &m_thread);
    EXPECT_EQ(request.pFunction, pGetterFunction);
    EXPECT_EQ(request.pArgType, pType);
    EXPECT_EQ(request.argValues, (std::vector<ICorDebugValue *>{pValue}));
    EXPECT_EQ(request.specifier, FormatSpecifier::None);

    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pGetterFunction->m_refCount, 1U);
    EXPECT_EQ(pType->m_refCount, 1U);
    EXPECT_EQ(m_metaDataImport.m_refCount, 1U);
}

// A compiler generated field is hidden from the walk, and the DisplaysHiddenMembers specifier shows it.
TEST_F(WalkerMembersTest, SkipsCompilerGeneratedFieldUnlessHiddenRequested)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdFieldDef fieldDef = AddField(typeDef, pHiddenFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    pValue->fieldValues[{typeDef, fieldDef}] = MakeValue(ELEMENT_TYPE_I4);

    ASSERT_EQ(Walk(pValue), S_OK);
    EXPECT_TRUE(m_walked.empty());

    ASSERT_EQ(Walk(pValue, FormatSpecifier::DisplaysHiddenMembers), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "<>k__BackingField");
}

// A field marked with DebuggerBrowsableState.Never is hidden from the walk, and the raw mode shows it.
TEST_F(WalkerMembersTest, SkipsNeverBrowsableFieldUnlessRawMode)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdFieldDef fieldDef = AddField(typeDef, pNeverFieldName, publicInstanceFieldAttributes);
    AddBrowsableAttribute(m_metaDataImport, fieldDef, browsableNever);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    pValue->fieldValues[{typeDef, fieldDef}] = MakeValue(ELEMENT_TYPE_I4);

    ASSERT_EQ(Walk(pValue), S_OK);
    EXPECT_TRUE(m_walked.empty());

    ASSERT_EQ(Walk(pValue, FormatSpecifier::DisplaysInRawMode), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "never");
}

// The raw mode of the eval flags shows a field marked with DebuggerBrowsableState.Never as well.
TEST_F(WalkerMembersTest, RawModeEvalFlagShowsNeverBrowsableField)
{
    Config::SetEvalFlags(Config::evalShowRawValues);
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdFieldDef fieldDef = AddField(typeDef, pNeverFieldName, publicInstanceFieldAttributes);
    AddBrowsableAttribute(m_metaDataImport, fieldDef, browsableNever);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    pValue->fieldValues[{typeDef, fieldDef}] = MakeValue(ELEMENT_TYPE_I4);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "never");
}

// A property marked with DebuggerBrowsableState.Never is hidden from the walk, and the raw mode shows it.
TEST_F(WalkerMembersTest, SkipsNeverBrowsablePropertyUnlessRawMode)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdMethodDef getter = AddMethod(typeDef, pGetterMethodName, publicInstanceAccessorAttributes,
                                         MethodSignature(sigCallConvInstance, 0));
    const mdProperty property = AddProperty(typeDef, pPropertyName, getter);
    AddBrowsableAttribute(m_metaDataImport, property, browsableNever);
    MakeFunction(getter);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    GetStub().pCallFunctionValue = MakeValue(ELEMENT_TYPE_STRING);

    ASSERT_EQ(Walk(pValue), S_OK);
    EXPECT_TRUE(m_walked.empty());

    ASSERT_EQ(Walk(pValue, FormatSpecifier::DisplaysInRawMode), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Title");
}

// The display text of the DebuggerDisplayAttribute of a field is passed to the callback.
TEST_F(WalkerMembersTest, OffersDisplayTextOfField)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdFieldDef fieldDef = AddField(typeDef, pTitleFieldName, publicInstanceFieldAttributes);
    AddDisplayAttribute(m_metaDataImport, fieldDef, "The title");
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    pValue->fieldValues[{typeDef, fieldDef}] = MakeValue(ELEMENT_TYPE_STRING);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_TRUE(m_walked.at(0).hasTextWithEval);
    EXPECT_EQ(m_walked.at(0).textWithEval, "The title");
}

// The display text of the DebuggerDisplayAttribute of a property is passed to the callback.
TEST_F(WalkerMembersTest, OffersDisplayTextOfProperty)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdMethodDef getter = AddMethod(typeDef, pGetterMethodName, publicInstanceAccessorAttributes,
                                         MethodSignature(sigCallConvInstance, 0));
    const mdProperty property = AddProperty(typeDef, pPropertyName, getter);
    AddDisplayAttribute(m_metaDataImport, property, "The title text");
    MakeFunction(getter);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    GetStub().pCallFunctionValue = MakeValue(ELEMENT_TYPE_STRING);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_TRUE(m_walked.at(0).hasTextWithEval);
    EXPECT_EQ(m_walked.at(0).textWithEval, "The title text");
}

// A property whose getter takes parameters is an indexer, so the member walk skips it.
TEST_F(WalkerMembersTest, SkipsPropertyWithParameters)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdMethodDef indexerGetter =
        AddMethod(typeDef, W("get_Item"), publicInstanceAccessorAttributes, MethodSignature(sigCallConvInstance, 1));
    const mdMethodDef plainGetter = AddMethod(typeDef, pGetterMethodName, publicInstanceAccessorAttributes,
                                              MethodSignature(sigCallConvInstance, 0));
    AddProperty(typeDef, W("Item"), indexerGetter);
    AddProperty(typeDef, pPropertyName, plainGetter);
    FakeFunction *pGetterFunction = MakeFunction(plainGetter);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    GetStub().pCallFunctionValue = MakeValue(ELEMENT_TYPE_STRING);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Title");
    ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U);
    EXPECT_EQ(GetStub().callFunctionRequests.at(0).pFunction, pGetterFunction);
}

// A property without a getter cannot be read, so the member walk skips it.
TEST_F(WalkerMembersTest, SkipsPropertyWithoutGetter)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    AddProperty(typeDef, pPropertyName, mdMethodDefNil);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(GetStub().callFunctionRequests.empty());
}

// A property whose metadata cannot be read is skipped, and the walk continues with the other members of the type.
TEST_F(WalkerMembersTest, SkipsPropertyWithUnreadableMetadata)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdFieldDef fieldDef = AddField(typeDef, pTitleFieldName, publicInstanceFieldAttributes);
    const mdMethodDef getter = AddMethod(typeDef, pGetterMethodName, publicInstanceAccessorAttributes,
                                         MethodSignature(sigCallConvInstance, 0));
    AddProperty(typeDef, pPropertyName, getter);
    MakeFunction(getter);
    FakeWalkerValue *pFieldValue = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    pValue->fieldValues[{typeDef, fieldDef}] = pFieldValue;
    m_metaDataImport.getPropertyPropsResult = E_FAIL;

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "title");
    EXPECT_EQ(m_walked.at(0).pValue, pFieldValue);
    EXPECT_TRUE(GetStub().callFunctionRequests.empty());
    EXPECT_TRUE(m_metaDataImport.m_enumerations.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A property whose getter metadata cannot be read is skipped, and the walk continues with the other properties of
// the type.
TEST_F(WalkerMembersTest, SkipsPropertyWithUnreadableGetter)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdMethodDef removedGetter = AddMethod(typeDef, pGetterMethodName, publicInstanceAccessorAttributes,
                                                MethodSignature(sigCallConvInstance, 0));
    AddProperty(typeDef, pPropertyName, removedGetter);
    const mdMethodDef getter = AddMethod(typeDef, pLengthGetterMethodName, publicInstanceAccessorAttributes,
                                         MethodSignature(sigCallConvInstance, 0));
    AddProperty(typeDef, pLengthPropertyName, getter);
    MakeFunction(getter);
    // The metadata of the type no longer serves the getter of the first property.
    m_metaDataImport.m_methodDefs.erase(removedGetter);
    FakeWalkerValue *pLengthValue = MakeValue(ELEMENT_TYPE_I4);
    GetStub().pCallFunctionValue = pLengthValue;
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Length");
    EXPECT_EQ(m_walked.at(0).pValue, pLengthValue);
    ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U);
    EXPECT_EQ(GetStub().callFunctionRequests.at(0).pFunction,
              static_cast<ICorDebugFunction *>(m_module.functions.at(getter)));
    EXPECT_TRUE(m_metaDataImport.m_enumerations.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// The setter data of a property is offered to the callback when the walk requests it.
TEST_F(WalkerMembersTest, ProvidesSetterDataOfProperty)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdMethodDef getter = AddMethod(typeDef, pGetterMethodName, publicInstanceAccessorAttributes,
                                         MethodSignature(sigCallConvInstance, 0));
    const mdMethodDef setter = AddMethod(typeDef, pSetterMethodName, publicInstanceAccessorAttributes,
                                         MethodSignature(sigCallConvInstance, 1));
    AddProperty(typeDef, pPropertyName, getter, setter);
    MakeFunction(getter);
    FakeFunction *pSetterFunction = MakeFunction(setter);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    GetStub().pCallFunctionValue = MakeValue(ELEMENT_TYPE_STRING);

    ASSERT_EQ(Walk(pValue, FormatSpecifier::None, true), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    const WalkedMember &member = m_walked.at(0);
    EXPECT_TRUE(member.hasSetterData);
    EXPECT_EQ(member.pSetterThisValue, pValue);
    EXPECT_EQ(member.pSetterPropertyType, pType);
    EXPECT_EQ(member.pSetterFunction, pSetterFunction);
}

// A property without a setter reports no setter function in the setter data.
TEST_F(WalkerMembersTest, ProvidesSetterDataWithoutSetter)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdMethodDef getter = AddMethod(typeDef, pGetterMethodName, publicInstanceAccessorAttributes,
                                         MethodSignature(sigCallConvInstance, 0));
    AddProperty(typeDef, pPropertyName, getter);
    MakeFunction(getter);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    GetStub().pCallFunctionValue = MakeValue(ELEMENT_TYPE_STRING);

    ASSERT_EQ(Walk(pValue, FormatSpecifier::None, true), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    const WalkedMember &member = m_walked.at(0);
    EXPECT_TRUE(member.hasSetterData);
    EXPECT_EQ(member.pSetterThisValue, pValue);
    EXPECT_EQ(member.pSetterPropertyType, pType);
    EXPECT_EQ(member.pSetterFunction, nullptr);
}

// A walk without the setter data request passes no setter data to the callback.
TEST_F(WalkerMembersTest, PassesNoSetterDataUnlessRequested)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdMethodDef getter = AddMethod(typeDef, pGetterMethodName, publicInstanceAccessorAttributes,
                                         MethodSignature(sigCallConvInstance, 0));
    AddProperty(typeDef, pPropertyName, getter);
    MakeFunction(getter);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    GetStub().pCallFunctionValue = MakeValue(ELEMENT_TYPE_STRING);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_FALSE(m_walked.at(0).hasSetterData);
}

// A callback that reports S_CAN_EXIT stops the walk, and the walk returns success.
TEST_F(WalkerMembersTest, FastExitOnCanExitCallback)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdFieldDef firstField = AddField(typeDef, pTitleFieldName, publicInstanceFieldAttributes);
    AddField(typeDef, pValueFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    pValue->fieldValues[{typeDef, firstField}] = MakeValue(ELEMENT_TYPE_I4);
    m_callbackResult = S_CAN_EXIT;

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "title");
    EXPECT_TRUE(m_metaDataImport.m_enumerations.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A callback failure fails the walk and closes the enumeration of the members.
TEST_F(WalkerMembersTest, PropagatesCallbackFailure)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    AddField(typeDef, pTitleFieldName, publicInstanceFieldAttributes);
    AddField(typeDef, pValueFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    m_callbackResult = E_FAIL;

    EXPECT_EQ(Walk(pValue), E_FAIL);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_TRUE(m_metaDataImport.m_enumerations.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A failure of the value helpers fails the walk before the first member is offered.
TEST_F(WalkerMembersTest, PropagatesDereferenceFailure)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    AddField(pType->pClass->token, pTitleFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    GetStub().dereferenceResult = E_FAIL;

    EXPECT_EQ(Walk(pValue), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A failure of the exact type of the walked value fails the walk.
TEST_F(WalkerMembersTest, PropagatesExactTypeFailure)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    AddField(pType->pClass->token, pTitleFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    pValue->getExactTypeResult = E_FAIL;

    EXPECT_EQ(Walk(pValue), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A failure to read the element type of the walked value fails the walk.
TEST_F(WalkerMembersTest, PropagatesElementTypeFailure)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    AddField(pType->pClass->token, pTitleFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    pValue->getTypeResult = E_FAIL;

    EXPECT_EQ(Walk(pValue), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A null reference offers its static members only.
TEST_F(WalkerMembersTest, OffersStaticMembersOfNullReference)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    AddField(typeDef, pTitleFieldName, publicInstanceFieldAttributes);
    const mdFieldDef staticField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes);
    FakeWalkerValue *pStaticValue = MakeValue(ELEMENT_TYPE_I4);
    pType->staticFieldValues[staticField] = pStaticValue;
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    GetStub().dereferenceResults[pValue] = WalkerMembersStub::DereferenceResult{S_OK, true, nullptr};

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);

    const WalkedMember &member = m_walked.at(0);
    EXPECT_TRUE(member.isStatic);
    EXPECT_EQ(member.name, "staticField");
    EXPECT_EQ(member.getValueResult, S_OK);
    EXPECT_EQ(member.pValue, pStaticValue);

    EXPECT_EQ(pType->getTypeIdCalls, 1U);
    EXPECT_TRUE(GetStub().callStaticConstructorRequests.empty());
    EXPECT_TRUE(GetStub().typeProxyRequests.empty());
    ASSERT_EQ(pType->getStaticFieldValueRequests.size(), 1U);
    EXPECT_EQ(pType->getStaticFieldValueRequests.at(0).fieldDef, staticField);
    EXPECT_EQ(pType->getStaticFieldValueRequests.at(0).pFrame, &m_frame);
    ASSERT_EQ(GetStub().getFrameAtRequests.size(), 1U);
    EXPECT_EQ(GetStub().getFrameAtRequests.at(0).pThread, &m_thread);

    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pType->m_refCount, 1U);
    EXPECT_EQ(pStaticValue->m_refCount, 1U);
}

// The members of the base types are offered after the members of the walked type.
TEST_F(WalkerMembersTest, WalksBaseTypeMembers)
{
    FakeWalkerType *pBaseType = MakeClassType(pBaseTypeName);
    FakeWalkerType *pDerivedType = MakeClassType(pDerivedTypeName, ELEMENT_TYPE_CLASS, pBaseType->pClass->token);
    pDerivedType->pBase = pBaseType;
    const mdTypeDef derivedTypeDef = pDerivedType->pClass->token;
    const mdTypeDef baseTypeDef = pBaseType->pClass->token;
    const mdFieldDef derivedField = AddField(derivedTypeDef, pTitleFieldName, publicInstanceFieldAttributes);
    const mdFieldDef baseField = AddField(baseTypeDef, pValueFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pValue = MakeTypedValue(pDerivedType);
    pValue->fieldValues[{derivedTypeDef, derivedField}] = MakeValue(ELEMENT_TYPE_I4);
    pValue->fieldValues[{baseTypeDef, baseField}] = MakeValue(ELEMENT_TYPE_I4);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).name, "title");
    EXPECT_EQ(m_walked.at(0).pType, pDerivedType);
    EXPECT_EQ(m_walked.at(1).name, "value");
    EXPECT_EQ(m_walked.at(1).pType, pBaseType);
    EXPECT_EQ(pDerivedType->getBaseCalls, 1U);
    EXPECT_EQ(pBaseType->getBaseCalls, 1U);
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pDerivedType->m_refCount, 1U);
    EXPECT_EQ(pBaseType->m_refCount, 1U);
}

// The members of System.Object are not offered: the walk stops at the base type System.Object.
TEST_F(WalkerMembersTest, StopsAtSystemObjectBase)
{
    FakeWalkerType *pObjectType = MakeClassType(pObjectTypeName);
    FakeWalkerType *pDerivedType = MakeClassType(pDerivedTypeName, ELEMENT_TYPE_CLASS, pObjectType->pClass->token);
    pDerivedType->pBase = pObjectType;
    const mdTypeDef derivedTypeDef = pDerivedType->pClass->token;
    const mdTypeDef objectTypeDef = pObjectType->pClass->token;
    const mdFieldDef derivedField = AddField(derivedTypeDef, pTitleFieldName, publicInstanceFieldAttributes);
    const mdFieldDef objectField = AddField(objectTypeDef, pValueFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pValue = MakeTypedValue(pDerivedType);
    pValue->fieldValues[{derivedTypeDef, derivedField}] = MakeValue(ELEMENT_TYPE_I4);
    pValue->fieldValues[{objectTypeDef, objectField}] = MakeValue(ELEMENT_TYPE_I4);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "title");
    EXPECT_EQ(pObjectType->getClassCalls, 1U); // Only the metadata type name of the base type is resolved.
    EXPECT_EQ(pObjectType->getBaseCalls, 0U);
    ASSERT_EQ(pValue->objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(pValue->objectValue.getFieldValueRequests.at(0).fieldDef, derivedField);
}

// The members of System.ValueType are not offered: the walk of a value type stops at System.ValueType.
TEST_F(WalkerMembersTest, StopsAtSystemValueTypeBase)
{
    FakeWalkerType *pValueType = MakeClassType(pValueTypeName, ELEMENT_TYPE_VALUETYPE);
    FakeWalkerType *pNumberType = MakeClassType(pNumberTypeName, ELEMENT_TYPE_VALUETYPE, pValueType->pClass->token);
    pNumberType->pBase = pValueType;
    const mdTypeDef numberTypeDef = pNumberType->pClass->token;
    const mdTypeDef valueTypeDef = pValueType->pClass->token;
    const mdFieldDef numberField = AddField(numberTypeDef, pTitleFieldName, publicInstanceFieldAttributes);
    const mdFieldDef valueTypeField = AddField(valueTypeDef, pValueFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pValue = MakeTypedValue(pNumberType, ELEMENT_TYPE_VALUETYPE);
    pValue->fieldValues[{numberTypeDef, numberField}] = MakeValue(ELEMENT_TYPE_I4);
    pValue->fieldValues[{valueTypeDef, valueTypeField}] = MakeValue(ELEMENT_TYPE_I4);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "title");
    EXPECT_EQ(pValueType->getClassCalls, 1U);
    EXPECT_EQ(pValueType->getBaseCalls, 0U);
}

// A pointer value is offered as a single member with an empty name and the dereferenced value.
TEST_F(WalkerMembersTest, OffersPointerValue)
{
    FakeWalkerValue *pValue = MakeValue(ELEMENT_TYPE_PTR);
    FakeWalkerValue *pDereferencedValue = MakeValue(ELEMENT_TYPE_I4);
    GetStub().dereferenceResults[pValue] = WalkerMembersStub::DereferenceResult{S_OK, false, pDereferencedValue};

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);

    const WalkedMember &member = m_walked.at(0);
    EXPECT_EQ(member.pType, nullptr);
    EXPECT_FALSE(member.isStatic);
    EXPECT_TRUE(member.name.empty());
    EXPECT_FALSE(member.hasTextWithEval);
    EXPECT_FALSE(member.hasSetterData);
    EXPECT_EQ(member.getValueResult, S_OK);
    EXPECT_EQ(member.pValue, pDereferencedValue);
    EXPECT_EQ(pValue->getExactTypeCalls, 0U);
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pDereferencedValue->m_refCount, 1U);
}

// A System.Decimal value is treated as a primitive value, so the walk offers no members for it.
TEST_F(WalkerMembersTest, SkipsDecimalValue)
{
    FakeWalkerType *pDecimalType = MakeClassType(pDecimalTypeName, ELEMENT_TYPE_VALUETYPE);
    AddField(pDecimalType->pClass->token, pValueFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pValue = MakeTypedValue(pDecimalType, ELEMENT_TYPE_VALUETYPE);

    ASSERT_EQ(Walk(pValue), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(pDecimalType->getClassCalls, 1U); // Only the metadata type name is resolved.
    EXPECT_TRUE(GetStub().typeProxyRequests.empty());
}

// The members of the underlying value of System.Nullable<T> are offered instead of the members of the nullable
// type itself.
TEST_F(WalkerMembersTest, UnwrapsNullableValue)
{
    FakeWalkerType *pNullableType = MakeClassType(pNullableTypeName, ELEMENT_TYPE_VALUETYPE);
    FakeWalkerType *pNumberType = MakeClassType(pNumberTypeName, ELEMENT_TYPE_VALUETYPE);
    const mdTypeDef nullableTypeDef = pNullableType->pClass->token;
    const mdTypeDef numberTypeDef = pNumberType->pClass->token;
    const mdFieldDef numberField = AddField(numberTypeDef, pValueFieldName, publicInstanceFieldAttributes);
    AddField(nullableTypeDef, pValueFieldName, publicInstanceFieldAttributes);
    AddField(nullableTypeDef, pHasValueFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pNumberValue = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pNullableType, ELEMENT_TYPE_VALUETYPE);
    pValue->fieldValues[{numberTypeDef, numberField}] = pNumberValue;
    FakeWalkerValue *pUnderlyingValue = MakeTypedValue(pNumberType, ELEMENT_TYPE_VALUETYPE);
    GetStub().nullableHasValue = true;
    GetStub().pNullableValue = pUnderlyingValue;

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "value");
    EXPECT_EQ(m_walked.at(0).pType, pNumberType);
    EXPECT_EQ(m_walked.at(0).pValue, pNumberValue);
    ASSERT_EQ(GetStub().getNullableValueRequests.size(), 1U);
    EXPECT_EQ(GetStub().getNullableValueRequests.at(0), pValue);
    EXPECT_EQ(pUnderlyingValue->m_refCount, 1U);
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A System.Nullable<T> without a value offers nothing.
TEST_F(WalkerMembersTest, NullableWithoutValueOffersNothing)
{
    FakeWalkerType *pNullableType = MakeClassType(pNullableTypeName, ELEMENT_TYPE_VALUETYPE);
    AddField(pNullableType->pClass->token, pValueFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pValue = MakeTypedValue(pNullableType, ELEMENT_TYPE_VALUETYPE);
    GetStub().nullableHasValue = false;

    ASSERT_EQ(Walk(pValue), S_OK);
    EXPECT_TRUE(m_walked.empty());
    ASSERT_EQ(GetStub().getNullableValueRequests.size(), 1U);
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A failure to read the value of System.Nullable<T> fails the walk.
TEST_F(WalkerMembersTest, PropagatesNullableValueFailure)
{
    FakeWalkerType *pNullableType = MakeClassType(pNullableTypeName, ELEMENT_TYPE_VALUETYPE);
    FakeWalkerValue *pValue = MakeTypedValue(pNullableType, ELEMENT_TYPE_VALUETYPE);
    GetStub().getNullableValueResult = E_FAIL;

    EXPECT_EQ(Walk(pValue), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// The WalkContainerMembers specifier walks both the underlying value of System.Nullable<T> and the members of the
// nullable type itself.
TEST_F(WalkerMembersTest, WalkContainerMembersWalksNullableMembers)
{
    FakeWalkerType *pNullableType = MakeClassType(pNullableTypeName, ELEMENT_TYPE_VALUETYPE);
    FakeWalkerType *pNumberType = MakeClassType(pNumberTypeName, ELEMENT_TYPE_VALUETYPE);
    const mdTypeDef nullableTypeDef = pNullableType->pClass->token;
    const mdTypeDef numberTypeDef = pNumberType->pClass->token;
    const mdFieldDef numberField = AddField(numberTypeDef, pTitleFieldName, publicInstanceFieldAttributes);
    const mdFieldDef valueField = AddField(nullableTypeDef, pValueFieldName, publicInstanceFieldAttributes);
    const mdFieldDef hasValueField = AddField(nullableTypeDef, pHasValueFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pValue = MakeTypedValue(pNullableType, ELEMENT_TYPE_VALUETYPE);
    pValue->fieldValues[{numberTypeDef, numberField}] = MakeValue(ELEMENT_TYPE_I4);
    pValue->fieldValues[{nullableTypeDef, valueField}] = MakeValue(ELEMENT_TYPE_I4);
    pValue->fieldValues[{nullableTypeDef, hasValueField}] = MakeValue(ELEMENT_TYPE_BOOLEAN);
    FakeWalkerValue *pUnderlyingValue = MakeTypedValue(pNumberType, ELEMENT_TYPE_VALUETYPE);
    GetStub().nullableHasValue = true;
    GetStub().pNullableValue = pUnderlyingValue;

    ASSERT_EQ(Walk(pValue, FormatSpecifier::WalkContainerMembers), S_OK);
    EXPECT_EQ(WalkedNames(), (std::vector<std::string>{"title", "value", "hasValue"}));
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pUnderlyingValue->m_refCount, 1U);
}

// The elements of an array value are offered with their indexes.
TEST_F(WalkerMembersTest, OffersArrayElements)
{
    FakeWalkerValue *pArrayValue = MakeValue(ELEMENT_TYPE_SZARRAY);
    pArrayValue->supportArrayValue = true;
    pArrayValue->rank = 1;
    pArrayValue->count = 2;
    pArrayValue->dimensions = {2};
    FakeWalkerValue *pFirstElement = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pSecondElement = MakeValue(ELEMENT_TYPE_I4);
    pArrayValue->elements[0] = pFirstElement;
    pArrayValue->elements[1] = pSecondElement;

    ASSERT_EQ(Walk(pArrayValue), S_OK);
    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).name, "[0]");
    EXPECT_EQ(m_walked.at(1).name, "[1]");
    EXPECT_EQ(m_walked.at(0).pType, nullptr);
    EXPECT_FALSE(m_walked.at(0).isStatic);
    EXPECT_FALSE(m_walked.at(0).hasTextWithEval);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, pFirstElement);
    EXPECT_EQ(m_walked.at(1).pValue, pSecondElement);
    EXPECT_EQ(pArrayValue->arrayValue.getElementAtPositionRequests, (std::vector<uint32_t>{0U, 1U}));
    EXPECT_EQ(pArrayValue->getExactTypeCalls, 0U);
    EXPECT_EQ(pArrayValue->m_refCount, 1U);
}

// The indexes of a multi-dimensional array with non-zero base indices are offered in the odometer order.
TEST_F(WalkerMembersTest, OffersArrayElementsWithBaseIndices)
{
    FakeWalkerValue *pArrayValue = MakeValue(ELEMENT_TYPE_ARRAY);
    pArrayValue->supportArrayValue = true;
    pArrayValue->rank = 2;
    pArrayValue->count = 2;
    pArrayValue->dimensions = {1, 2};
    pArrayValue->hasBaseIndices = true;
    pArrayValue->baseIndices = {1, 2};
    pArrayValue->elements[0] = MakeValue(ELEMENT_TYPE_I4);
    pArrayValue->elements[1] = MakeValue(ELEMENT_TYPE_I4);

    ASSERT_EQ(Walk(pArrayValue), S_OK);
    EXPECT_EQ(WalkedNames(), (std::vector<std::string>{"[1, 2]", "[1, 3]"}));
    EXPECT_EQ(pArrayValue->arrayValue.getElementAtPositionRequests, (std::vector<uint32_t>{0U, 1U}));
    EXPECT_EQ(pArrayValue->m_refCount, 1U);
}

// The indexes of a multi-dimensional array are offered in the odometer order: the last index changes fastest and
// the carry resets the indexes of the preceding dimensions.
TEST_F(WalkerMembersTest, OffersArrayElementsInOdometerOrder)
{
    FakeWalkerValue *pArrayValue = MakeValue(ELEMENT_TYPE_ARRAY);
    pArrayValue->supportArrayValue = true;
    pArrayValue->rank = 2;
    pArrayValue->count = 4;
    pArrayValue->dimensions = {2, 2};
    for (uint32_t i = 0; i < pArrayValue->count; ++i)
    {
        pArrayValue->elements[i] = MakeValue(ELEMENT_TYPE_I4);
    }

    ASSERT_EQ(Walk(pArrayValue), S_OK);
    EXPECT_EQ(WalkedNames(), (std::vector<std::string>{"[0, 0]", "[0, 1]", "[1, 0]", "[1, 1]"}));
    EXPECT_EQ(pArrayValue->arrayValue.getElementAtPositionRequests, (std::vector<uint32_t>{0U, 1U, 2U, 3U}));
    EXPECT_EQ(pArrayValue->m_refCount, 1U);
}

// A failure to read the base indices of an array is tolerated: the indices of the elements start at zero.
TEST_F(WalkerMembersTest, OffersArrayElementsWhenBaseIndicesFail)
{
    FakeWalkerValue *pArrayValue = MakeValue(ELEMENT_TYPE_SZARRAY);
    pArrayValue->supportArrayValue = true;
    pArrayValue->rank = 1;
    pArrayValue->count = 2;
    pArrayValue->dimensions = {2};
    pArrayValue->hasBaseIndices = true;
    pArrayValue->hasBaseIndicesResult = E_FAIL;
    pArrayValue->elements[0] = MakeValue(ELEMENT_TYPE_I4);
    pArrayValue->elements[1] = MakeValue(ELEMENT_TYPE_I4);

    ASSERT_EQ(Walk(pArrayValue), S_OK);
    EXPECT_EQ(WalkedNames(), (std::vector<std::string>{"[0]", "[1]"}));
    EXPECT_EQ(pArrayValue->arrayValue.getElementAtPositionRequests, (std::vector<uint32_t>{0U, 1U}));
    EXPECT_EQ(pArrayValue->m_refCount, 1U);
}

// An element that the debuggee cannot read fails the getValue callback of the member, and the walk continues.
TEST_F(WalkerMembersTest, ReportsUnreadableArrayElement)
{
    FakeWalkerValue *pArrayValue = MakeValue(ELEMENT_TYPE_SZARRAY);
    pArrayValue->supportArrayValue = true;
    pArrayValue->rank = 1;
    pArrayValue->count = 1;
    pArrayValue->dimensions = {1};

    ASSERT_EQ(Walk(pArrayValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "[0]");
    EXPECT_EQ(m_walked.at(0).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_EQ(pArrayValue->m_refCount, 1U);
}

// A failure to read the size of the array fails the walk before the first element is offered.
TEST_F(WalkerMembersTest, PropagatesArrayCountFailure)
{
    FakeWalkerValue *pArrayValue = MakeValue(ELEMENT_TYPE_SZARRAY);
    pArrayValue->supportArrayValue = true;
    pArrayValue->getCountResult = E_FAIL;

    EXPECT_EQ(Walk(pArrayValue), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(pArrayValue->m_refCount, 1U);
}

// A failure to read the rank of the array fails the walk before the first element is offered.
TEST_F(WalkerMembersTest, PropagatesArrayRankFailure)
{
    FakeWalkerValue *pArrayValue = MakeValue(ELEMENT_TYPE_SZARRAY);
    pArrayValue->supportArrayValue = true;
    pArrayValue->getRankResult = E_FAIL;

    EXPECT_EQ(Walk(pArrayValue), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(pArrayValue->arrayValue.getElementAtPositionRequests.empty());
    EXPECT_EQ(pArrayValue->m_refCount, 1U);
}

// The WalkContainerMembers specifier walks the members of System.Array instead of the array elements.
TEST_F(WalkerMembersTest, WalkContainerMembersWalksArrayTypeMembers)
{
    FakeWalkerType *pArrayType = MakeClassType(pSystemArrayTypeName);
    FakeClass *pArrayClass = pArrayType->pClass;
    const mdTypeDef arrayTypeDef = pArrayClass->token;
    const mdMethodDef getter = AddMethod(arrayTypeDef, pLengthGetterMethodName, publicInstanceAccessorAttributes,
                                         MethodSignature(sigCallConvInstance, 0));
    AddProperty(arrayTypeDef, pLengthPropertyName, getter);
    MakeFunction(getter);

    FakeType parameterizedType;
    parameterizedType.elemType = ELEMENT_TYPE_CLASS;
    parameterizedType.pClass = pArrayClass;
    pArrayClass->class2.pParameterizedType = &parameterizedType;
    GetStub().pSystemClass = pArrayClass;

    FakeWalkerValue *pLengthValue = MakeValue(ELEMENT_TYPE_I4);
    GetStub().pCallFunctionValue = pLengthValue;
    FakeWalkerValue *pArrayValue = MakeValue(ELEMENT_TYPE_SZARRAY);
    pArrayValue->pExactType = MakeType(ELEMENT_TYPE_SZARRAY);

    ASSERT_EQ(Walk(pArrayValue, FormatSpecifier::WalkContainerMembers), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Length");
    EXPECT_EQ(m_walked.at(0).pType, &parameterizedType);
    EXPECT_EQ(m_walked.at(0).pValue, pLengthValue);
    EXPECT_EQ(GetStub().getSystemClassRequests,
              (std::vector<DNCDbg::SystemTypes::SystemType>{DNCDbg::SystemTypes::SystemType::Array}));
    ASSERT_EQ(pArrayClass->class2.getParameterizedTypeRequests.size(), 1U);
    EXPECT_EQ(pArrayClass->class2.getParameterizedTypeRequests.at(0).elementType, ELEMENT_TYPE_CLASS);
    EXPECT_TRUE(pArrayClass->class2.getParameterizedTypeRequests.at(0).typeArgs.empty());
    ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U);
    EXPECT_EQ(GetStub().callFunctionRequests.at(0).pArgType, &parameterizedType);
    EXPECT_EQ(GetStub().callFunctionRequests.at(0).argValues, (std::vector<ICorDebugValue *>{pArrayValue}));
    EXPECT_EQ(pArrayValue->m_refCount, 1U);
}

// A failure to resolve the class of System.Array fails the walk of the members of an array type.
TEST_F(WalkerMembersTest, WalkContainerMembersFailsWithoutArrayClass)
{
    FakeWalkerValue *pArrayValue = MakeValue(ELEMENT_TYPE_SZARRAY);
    pArrayValue->pExactType = MakeType(ELEMENT_TYPE_SZARRAY);
    GetStub().getSystemClassResult = E_FAIL;

    EXPECT_EQ(Walk(pArrayValue, FormatSpecifier::WalkContainerMembers), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(pArrayValue->m_refCount, 1U);
}

// The members of a type proxy value are offered instead of the members of the walked value, and the hidden
// members of the proxy are skipped.
TEST_F(WalkerMembersTest, WalksTypeProxyMembers)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    FakeWalkerType *pProxyType = MakeClassType(pProxyTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdTypeDef proxyTypeDef = pProxyType->pClass->token;
    AddField(typeDef, pTitleFieldName, publicInstanceFieldAttributes);
    const mdFieldDef publicField = AddField(proxyTypeDef, pPublicFieldName, publicInstanceFieldAttributes);
    AddField(proxyTypeDef, pPrivateFieldName, privateInstanceFieldAttributes);
    FakeWalkerValue *pPublicFieldValue = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    FakeWalkerValue *pProxyValue = MakeTypedValue(pProxyType);
    pProxyValue->fieldValues[{proxyTypeDef, publicField}] = pPublicFieldValue;
    GetStub().getTypeProxyResult = S_OK;
    GetStub().pTypeProxyValue = pProxyValue;

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "shown");
    EXPECT_EQ(m_walked.at(0).pType, pProxyType);
    EXPECT_FALSE(m_walked.at(0).isStatic);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, pPublicFieldValue);

    ASSERT_EQ(GetStub().typeProxyRequests.size(), 1U);
    const WalkerMembersStub::TypeProxyRequest &request = GetStub().typeProxyRequests.at(0);
    EXPECT_EQ(request.pThread, &m_thread);
    EXPECT_EQ(request.pModule, &m_module);
    EXPECT_EQ(request.pFrontValue, pValue);
    EXPECT_EQ(request.pType, pType);
    EXPECT_EQ(request.currentTypeDef, typeDef);
    EXPECT_TRUE(pValue->objectValue.getFieldValueRequests.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pProxyValue->m_refCount, 1U);
    EXPECT_EQ(pProxyType->m_refCount, 1U);
}

// The DisplaysHiddenMembers specifier shows the hidden members of a type proxy value.
TEST_F(WalkerMembersTest, WalksHiddenTypeProxyMembersWhenRequested)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    FakeWalkerType *pProxyType = MakeClassType(pProxyTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdTypeDef proxyTypeDef = pProxyType->pClass->token;
    AddField(typeDef, pTitleFieldName, publicInstanceFieldAttributes);
    const mdFieldDef publicField = AddField(proxyTypeDef, pPublicFieldName, publicInstanceFieldAttributes);
    const mdFieldDef privateField = AddField(proxyTypeDef, pPrivateFieldName, privateInstanceFieldAttributes);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    FakeWalkerValue *pProxyValue = MakeTypedValue(pProxyType);
    pProxyValue->fieldValues[{proxyTypeDef, publicField}] = MakeValue(ELEMENT_TYPE_I4);
    pProxyValue->fieldValues[{proxyTypeDef, privateField}] = MakeValue(ELEMENT_TYPE_I4);
    GetStub().getTypeProxyResult = S_OK;
    GetStub().pTypeProxyValue = pProxyValue;

    ASSERT_EQ(Walk(pValue, FormatSpecifier::DisplaysHiddenMembers), S_OK);
    EXPECT_EQ(WalkedNames(), (std::vector<std::string>{"shown", "hidden"}));
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pProxyValue->m_refCount, 1U);
}

// A hidden property of a type proxy value is skipped, and the DisplaysHiddenMembers specifier shows it.
TEST_F(WalkerMembersTest, SkipsHiddenTypeProxyPropertyUnlessHiddenRequested)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    FakeWalkerType *pProxyType = MakeClassType(pProxyTypeName);
    const mdTypeDef proxyTypeDef = pProxyType->pClass->token;
    AddField(pType->pClass->token, pTitleFieldName, publicInstanceFieldAttributes);
    const mdMethodDef publicGetter = AddMethod(proxyTypeDef, pLengthGetterMethodName, publicInstanceAccessorAttributes,
                                               MethodSignature(sigCallConvInstance, 0));
    AddProperty(proxyTypeDef, pLengthPropertyName, publicGetter);
    const mdMethodDef privateGetter = AddMethod(proxyTypeDef, pGetterMethodName, privateInstanceAccessorAttributes,
                                                MethodSignature(sigCallConvInstance, 0));
    AddProperty(proxyTypeDef, pPropertyName, privateGetter);
    MakeFunction(publicGetter);
    MakeFunction(privateGetter);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    FakeWalkerValue *pProxyValue = MakeTypedValue(pProxyType);
    GetStub().pCallFunctionValue = MakeValue(ELEMENT_TYPE_I4);
    GetStub().getTypeProxyResult = S_OK;
    GetStub().pTypeProxyValue = pProxyValue;

    ASSERT_EQ(Walk(pValue), S_OK);
    EXPECT_EQ(WalkedNames(), (std::vector<std::string>{"Length"}));

    ASSERT_EQ(Walk(pValue, FormatSpecifier::DisplaysHiddenMembers), S_OK);
    EXPECT_EQ(WalkedNames(), (std::vector<std::string>{"Length", "Title"}));
    ASSERT_EQ(GetStub().callFunctionRequests.size(), 3U);
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pProxyValue->m_refCount, 1U);
}

// The raw mode does not look up the type proxy of the type, so the members of the walked value are offered.
TEST_F(WalkerMembersTest, RawModeSkipsTypeProxy)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    FakeWalkerType *pProxyType = MakeClassType(pProxyTypeName);
    AddField(pType->pClass->token, pTitleFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    FakeWalkerValue *pProxyValue = MakeTypedValue(pProxyType);
    GetStub().getTypeProxyResult = S_OK;
    GetStub().pTypeProxyValue = pProxyValue;

    ASSERT_EQ(Walk(pValue, FormatSpecifier::DisplaysInRawMode), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "title");
    EXPECT_EQ(m_walked.at(0).pType, pType);
    EXPECT_TRUE(GetStub().typeProxyRequests.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pProxyValue->m_refCount, 1U);
}

// The WalkContainerMembers specifier offers both the members of the walked value and the members of its type
// proxy value.
TEST_F(WalkerMembersTest, WalkContainerMembersOffersTypeProxyMembers)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    FakeWalkerType *pProxyType = MakeClassType(pProxyTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdTypeDef proxyTypeDef = pProxyType->pClass->token;
    AddField(typeDef, pTitleFieldName, publicInstanceFieldAttributes);
    const mdFieldDef publicField = AddField(proxyTypeDef, pPublicFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    pValue->fieldValues[{typeDef, AddField(typeDef, pValueFieldName, publicInstanceFieldAttributes)}] =
        MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pProxyValue = MakeTypedValue(pProxyType);
    pProxyValue->fieldValues[{proxyTypeDef, publicField}] = MakeValue(ELEMENT_TYPE_I4);
    GetStub().getTypeProxyResult = S_OK;
    GetStub().pTypeProxyValue = pProxyValue;

    ASSERT_EQ(Walk(pValue, FormatSpecifier::WalkContainerMembers), S_OK);
    EXPECT_EQ(WalkedNames(), (std::vector<std::string>{"title", "value", "shown"}));
    EXPECT_EQ(m_walked.at(0).pType, pType);
    EXPECT_EQ(m_walked.at(1).pType, pType);
    EXPECT_EQ(m_walked.at(2).pType, pProxyType);
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pProxyValue->m_refCount, 1U);
}

// A member marked with DebuggerBrowsableState.RootHidden is unwrapped: the members of its value are offered
// instead of the member itself.
TEST_F(WalkerMembersTest, UnwrapsRootHiddenField)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    FakeWalkerType *pItemType = MakeClassType(pNumberTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdTypeDef itemTypeDef = pItemType->pClass->token;
    const mdFieldDef rootHiddenField = AddField(typeDef, pRootHiddenFieldName, publicInstanceFieldAttributes);
    AddBrowsableAttribute(m_metaDataImport, rootHiddenField, browsableRootHidden);
    const mdFieldDef itemField = AddField(itemTypeDef, pTitleFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pItemValue = MakeTypedValue(pItemType);
    FakeWalkerValue *pItemFieldValue = MakeValue(ELEMENT_TYPE_I4);
    pItemValue->fieldValues[{itemTypeDef, itemField}] = pItemFieldValue;
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    pValue->fieldValues[{typeDef, rootHiddenField}] = pItemValue;

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "title");
    EXPECT_EQ(m_walked.at(0).pType, pItemType);
    EXPECT_FALSE(m_walked.at(0).isStatic);
    EXPECT_EQ(m_walked.at(0).pValue, pItemFieldValue);
    ASSERT_EQ(pValue->objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(pValue->objectValue.getFieldValueRequests.at(0).fieldDef, rootHiddenField);
    ASSERT_EQ(pItemValue->objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(pItemValue->objectValue.getFieldValueRequests.at(0).fieldDef, itemField);
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pItemValue->m_refCount, 1U);
    EXPECT_EQ(pItemFieldValue->m_refCount, 1U);
}

// A RootHidden member whose value is a null value is not unwrapped and does not fail the walk.
TEST_F(WalkerMembersTest, DoesNotUnwrapNullRootHiddenValue)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef rootHiddenField = AddField(typeDef, pRootHiddenFieldName, publicStaticFieldAttributes);
    AddBrowsableAttribute(m_metaDataImport, rootHiddenField, browsableRootHidden);
    pType->staticFieldValues[rootHiddenField] = nullptr;
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    EXPECT_TRUE(m_walked.empty());
    ASSERT_EQ(pType->getStaticFieldValueRequests.size(), 1U);
    EXPECT_EQ(pType->getStaticFieldValueRequests.at(0).fieldDef, rootHiddenField);
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A zero limit of the RootHidden walk disables unwrapping, so the hidden member is not offered at all.
TEST_F(WalkerMembersTest, ZeroRootHiddenWalkLimitDisablesUnwrapping)
{
    Config::Initialize({{"DNCDBG_ROOTHIDDEN_WALK_LIMIT", "0"}});
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    FakeWalkerType *pItemType = MakeClassType(pNumberTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdTypeDef itemTypeDef = pItemType->pClass->token;
    const mdFieldDef rootHiddenField = AddField(typeDef, pRootHiddenFieldName, publicInstanceFieldAttributes);
    AddBrowsableAttribute(m_metaDataImport, rootHiddenField, browsableRootHidden);
    const mdFieldDef itemField = AddField(itemTypeDef, pTitleFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pItemValue = MakeTypedValue(pItemType);
    pItemValue->fieldValues[{itemTypeDef, itemField}] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    pValue->fieldValues[{typeDef, rootHiddenField}] = pItemValue;

    ASSERT_EQ(Walk(pValue), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pItemValue->m_refCount, 1U);
}

// The RootHidden walk limit counts the unwrapped members: with a limit of one, the second hidden member is not
// unwrapped.
TEST_F(WalkerMembersTest, RootHiddenWalkLimitStopsFurtherUnwrapping)
{
    Config::Initialize({{"DNCDBG_ROOTHIDDEN_WALK_LIMIT", "1"}});
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    FakeWalkerType *pFirstItemType = MakeClassType(pNumberTypeName);
    FakeWalkerType *pSecondItemType = MakeClassType(pDateTimeTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdFieldDef firstHiddenField = AddField(typeDef, pRootHiddenFieldName, publicInstanceFieldAttributes);
    const mdFieldDef secondHiddenField = AddField(typeDef, pPublicFieldName, publicInstanceFieldAttributes);
    AddBrowsableAttribute(m_metaDataImport, firstHiddenField, browsableRootHidden);
    AddBrowsableAttribute(m_metaDataImport, secondHiddenField, browsableRootHidden);
    AddField(pFirstItemType->pClass->token, pTitleFieldName, publicInstanceFieldAttributes);
    AddField(pSecondItemType->pClass->token, pValueFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pFirstItemValue = MakeTypedValue(pFirstItemType);
    FakeWalkerValue *pSecondItemValue = MakeTypedValue(pSecondItemType);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    pValue->fieldValues[{typeDef, firstHiddenField}] = pFirstItemValue;
    pValue->fieldValues[{typeDef, secondHiddenField}] = pSecondItemValue;

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "title");
    EXPECT_EQ(m_walked.at(0).pType, pFirstItemType);
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pFirstItemValue->m_refCount, 1U);
    EXPECT_EQ(pSecondItemValue->m_refCount, 1U);
}

// The WalkContainerMembers specifier offers a RootHidden member and unwraps its value as well.
TEST_F(WalkerMembersTest, WalkContainerMembersOffersRootHiddenField)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    FakeWalkerType *pItemType = MakeClassType(pNumberTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdTypeDef itemTypeDef = pItemType->pClass->token;
    const mdFieldDef rootHiddenField = AddField(typeDef, pRootHiddenFieldName, publicInstanceFieldAttributes);
    AddBrowsableAttribute(m_metaDataImport, rootHiddenField, browsableRootHidden);
    const mdFieldDef itemField = AddField(itemTypeDef, pTitleFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pItemValue = MakeTypedValue(pItemType);
    pItemValue->fieldValues[{itemTypeDef, itemField}] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    pValue->fieldValues[{typeDef, rootHiddenField}] = pItemValue;

    ASSERT_EQ(Walk(pValue, FormatSpecifier::WalkContainerMembers), S_OK);
    EXPECT_EQ(WalkedNames(), (std::vector<std::string>{"items", "title"}));
    EXPECT_EQ(m_walked.at(0).pType, pType);
    EXPECT_EQ(m_walked.at(0).pValue, pItemValue);
    EXPECT_EQ(m_walked.at(1).pType, pItemType);
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pItemValue->m_refCount, 1U);
}

// A literal static field of the walked type is offered with the constant value from the metadata of the field, and
// the walk does not read the debuggee frame or the static field value for it.
TEST_F(WalkerMembersTest, OffersLiteralField)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const std::vector<uint8_t> constant{0x2A, 0x00, 0x00, 0x00};
    const mdFieldDef literalField =
        AddField(typeDef, pLiteralFieldName, literalFieldAttributes, FieldSignature(ELEMENT_TYPE_I4), constant);
    FakeWalkerValue *pLiteralValue = MakeValue(ELEMENT_TYPE_I4);
    GetStub().pLiteralFieldValue = pLiteralValue;
    GetStub().literalDisplayTypeName = "int";
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);

    const WalkedMember &member = m_walked.at(0);
    EXPECT_TRUE(member.isStatic);
    EXPECT_EQ(member.name, "literal");
    EXPECT_EQ(member.getValueResult, S_OK);
    EXPECT_EQ(member.pValue, pLiteralValue);
    EXPECT_TRUE(member.hasFallbackTypeName);
    EXPECT_EQ(member.fallbackTypeName, "int");

    ASSERT_EQ(GetStub().literalFieldRequests.size(), 1U);
    const WalkerMembersStub::LiteralFieldRequest &request = GetStub().literalFieldRequests.at(0);
    EXPECT_EQ(request.pThread, &m_thread);
    EXPECT_EQ(request.elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(request.metadataTypeName, "int");
    ASSERT_NE(request.pRawValue, nullptr);
    EXPECT_EQ(request.rawValueLength, constant.size());
    EXPECT_EQ(std::memcmp(request.pRawValue, constant.data(), constant.size()), 0);

    EXPECT_TRUE(GetStub().getFrameAtRequests.empty());
    EXPECT_TRUE(pType->getStaticFieldValueRequests.empty());
    ASSERT_EQ(m_metaDataImport.requestedAttributeObjects.size(), 1U);
    EXPECT_EQ(literalField, m_metaDataImport.requestedAttributeObjects.at(0));
    EXPECT_EQ(pLiteralValue->m_refCount, 1U);
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// WalkStaticMembers(): static fields and static properties
// -----------------------------------------------------------------------------

// The static walk offers the static fields and the static properties of the type and skips the instance members.
TEST_F(WalkerMembersTest, WalkStaticMembersSkipsInstanceMembers)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    AddField(typeDef, pTitleFieldName, publicInstanceFieldAttributes);
    const mdFieldDef staticField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes);
    FakeWalkerValue *pStaticValue = MakeValue(ELEMENT_TYPE_I4);
    pType->staticFieldValues[staticField] = pStaticValue;
    const mdMethodDef instanceGetter = AddMethod(typeDef, pGetterMethodName, publicInstanceAccessorAttributes,
                                                 MethodSignature(sigCallConvInstance, 0));
    AddProperty(typeDef, pPropertyName, instanceGetter);
    const mdMethodDef staticGetter = AddMethod(typeDef, pLengthGetterMethodName, publicStaticAccessorAttributes,
                                               MethodSignature(sigCallConvDefault, 0));
    AddProperty(typeDef, pLengthPropertyName, staticGetter);
    FakeFunction *pStaticGetterFunction = MakeFunction(staticGetter);
    FakeWalkerValue *pPropertyValue = MakeValue(ELEMENT_TYPE_I4);
    GetStub().pCallFunctionValue = pPropertyValue;

    ASSERT_EQ(WalkStatic(pType, FormatSpecifier::DisplaysHiddenMembers), S_OK);
    EXPECT_EQ(WalkedNames(), (std::vector<std::string>{"staticField", "Length"}));
    ASSERT_EQ(m_walked.size(), 2U);

    const WalkedMember &fieldMember = m_walked.at(0);
    EXPECT_TRUE(fieldMember.isStatic);
    EXPECT_EQ(fieldMember.pType, pType);
    EXPECT_EQ(fieldMember.getValueResult, S_OK);
    EXPECT_EQ(fieldMember.pValue, pStaticValue);

    const WalkedMember &propertyMember = m_walked.at(1);
    EXPECT_TRUE(propertyMember.isStatic);
    EXPECT_EQ(propertyMember.pType, pType);
    EXPECT_EQ(propertyMember.getValueResult, S_OK);
    EXPECT_EQ(propertyMember.pValue, pPropertyValue);

    ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U);
    const WalkerMembersStub::CallFunctionRequest &request = GetStub().callFunctionRequests.at(0);
    EXPECT_EQ(request.pThread, &m_thread);
    EXPECT_EQ(request.pFunction, pStaticGetterFunction);
    EXPECT_EQ(request.pArgType, pType);
    EXPECT_TRUE(request.argValues.empty());
    EXPECT_EQ(request.specifier, FormatSpecifier::DisplaysHiddenMembers);

    EXPECT_EQ(pType->getTypeIdCalls, 1U);
    EXPECT_TRUE(GetStub().callStaticConstructorRequests.empty());
    EXPECT_EQ(pType->m_refCount, 1U);
    EXPECT_EQ(pStaticValue->m_refCount, 1U);
    EXPECT_EQ(pPropertyValue->m_refCount, 1U);
    EXPECT_EQ(m_frame.m_refCount, 1U);
}

// An enumeration type has no static members to show, so the static walk offers nothing.
TEST_F(WalkerMembersTest, WalkStaticMembersSkipsEnumerationType)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName, ELEMENT_TYPE_VALUETYPE);
    AddField(pType->pClass->token, pStaticFieldName, publicStaticFieldAttributes);
    GetStub().isEnumerationType = true;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    EXPECT_TRUE(m_walked.empty());
    ASSERT_EQ(GetStub().isEnumerationTypeRequests.size(), 1U);
    EXPECT_EQ(GetStub().isEnumerationTypeRequests.at(0), pType);
    EXPECT_EQ(pType->getTypeCalls, 1U);
    EXPECT_EQ(pType->getClassCalls, 0U);
    EXPECT_EQ(pType->m_refCount, 1U);
}

// A type that is not a class or a value type has no static members, so the static walk offers nothing.
TEST_F(WalkerMembersTest, WalkStaticMembersSkipsNonCompositeType)
{
    FakeWalkerType *pType = MakeType(ELEMENT_TYPE_I4);

    ASSERT_EQ(WalkStatic(pType), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(GetStub().isEnumerationTypeRequests.empty());
    EXPECT_EQ(pType->getTypeCalls, 1U);
    EXPECT_EQ(pType->m_refCount, 1U);
}

// A static property whose getter takes parameters cannot be evaluated without them, so the static walk skips it.
TEST_F(WalkerMembersTest, WalkStaticMembersSkipsStaticPropertyWithParameters)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdMethodDef indexerGetter =
        AddMethod(typeDef, W("get_Item"), publicStaticAccessorAttributes, MethodSignature(sigCallConvDefault, 1));
    const mdMethodDef plainGetter = AddMethod(typeDef, pLengthGetterMethodName, publicStaticAccessorAttributes,
                                              MethodSignature(sigCallConvDefault, 0));
    AddProperty(typeDef, W("Item"), indexerGetter);
    AddProperty(typeDef, pLengthPropertyName, plainGetter);
    MakeFunction(plainGetter);
    GetStub().pCallFunctionValue = MakeValue(ELEMENT_TYPE_I4);

    ASSERT_EQ(WalkStatic(pType), S_OK);
    EXPECT_EQ(WalkedNames(), (std::vector<std::string>{"Length"}));
    EXPECT_EQ(pType->m_refCount, 1U);
}

// A static property without a getter cannot be read, so the static walk skips it.
TEST_F(WalkerMembersTest, WalkStaticMembersSkipsStaticPropertyWithoutGetter)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    AddProperty(typeDef, pLengthPropertyName, mdMethodDefNil);

    ASSERT_EQ(WalkStatic(pType), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(GetStub().callFunctionRequests.empty());
    EXPECT_EQ(pType->m_refCount, 1U);
}

// A static field whose metadata cannot be read is skipped, and the static walk continues with the other members of
// the type.
TEST_F(WalkerMembersTest, WalkStaticMembersSkipsFieldWithUnreadableMetadata)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    AddField(typeDef, pTitleFieldName, publicStaticFieldAttributes);
    const mdMethodDef getter = AddMethod(typeDef, pLengthGetterMethodName, publicStaticAccessorAttributes,
                                         MethodSignature(sigCallConvDefault, 0));
    AddProperty(typeDef, pLengthPropertyName, getter);
    MakeFunction(getter);
    FakeWalkerValue *pLengthValue = MakeValue(ELEMENT_TYPE_I4);
    GetStub().pCallFunctionValue = pLengthValue;
    m_metaDataImport.getFieldPropsResult = E_FAIL;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Length");
    EXPECT_EQ(m_walked.at(0).pValue, pLengthValue);
    EXPECT_TRUE(m_metaDataImport.m_enumerations.empty());
    EXPECT_EQ(pType->m_refCount, 1U);
}

// A static property whose metadata cannot be read is skipped, and the static walk continues with the other members
// of the type.
TEST_F(WalkerMembersTest, WalkStaticMembersSkipsPropertyWithUnreadableMetadata)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef staticField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    const mdMethodDef getter = AddMethod(typeDef, pLengthGetterMethodName, publicStaticAccessorAttributes,
                                         MethodSignature(sigCallConvDefault, 0));
    AddProperty(typeDef, pLengthPropertyName, getter);
    MakeFunction(getter);
    FakeWalkerValue *pStaticValue = MakeValue(ELEMENT_TYPE_I4);
    pType->staticFieldValues[staticField] = pStaticValue;
    m_metaDataImport.getPropertyPropsResult = E_FAIL;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "staticField");
    EXPECT_EQ(m_walked.at(0).pValue, pStaticValue);
    EXPECT_TRUE(GetStub().callFunctionRequests.empty());
    EXPECT_TRUE(m_metaDataImport.m_enumerations.empty());
    EXPECT_EQ(pType->m_refCount, 1U);
}

// A static property whose getter metadata cannot be read is skipped, and the static walk continues with the other
// properties of the type.
TEST_F(WalkerMembersTest, WalkStaticMembersSkipsPropertyWithUnreadableGetter)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdMethodDef removedGetter =
        AddMethod(typeDef, pGetterMethodName, publicStaticAccessorAttributes, MethodSignature(sigCallConvDefault, 0));
    AddProperty(typeDef, pPropertyName, removedGetter);
    const mdMethodDef getter = AddMethod(typeDef, pLengthGetterMethodName, publicStaticAccessorAttributes,
                                         MethodSignature(sigCallConvDefault, 0));
    AddProperty(typeDef, pLengthPropertyName, getter);
    MakeFunction(getter);
    // The metadata of the type no longer serves the getter of the first property.
    m_metaDataImport.m_methodDefs.erase(removedGetter);
    FakeWalkerValue *pLengthValue = MakeValue(ELEMENT_TYPE_I4);
    GetStub().pCallFunctionValue = pLengthValue;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Length");
    EXPECT_EQ(m_walked.at(0).pValue, pLengthValue);
    ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U);
    EXPECT_EQ(GetStub().callFunctionRequests.at(0).pFunction,
              static_cast<ICorDebugFunction *>(m_module.functions.at(getter)));
    EXPECT_TRUE(m_metaDataImport.m_enumerations.empty());
    EXPECT_EQ(pType->m_refCount, 1U);
}

// The setter data of a static property has no `this` value: it reports the type and the setter function.
TEST_F(WalkerMembersTest, WalkStaticMembersProvidesSetterData)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdMethodDef getter = AddMethod(typeDef, pLengthGetterMethodName, publicStaticAccessorAttributes,
                                         MethodSignature(sigCallConvDefault, 0));
    const mdMethodDef setter =
        AddMethod(typeDef, W("set_Length"), publicStaticAccessorAttributes, MethodSignature(sigCallConvDefault, 1));
    AddProperty(typeDef, pLengthPropertyName, getter, setter);
    MakeFunction(getter);
    FakeFunction *pSetterFunction = MakeFunction(setter);
    GetStub().pCallFunctionValue = MakeValue(ELEMENT_TYPE_I4);

    ASSERT_EQ(WalkStatic(pType, FormatSpecifier::None, true), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    const WalkedMember &member = m_walked.at(0);
    EXPECT_TRUE(member.hasSetterData);
    EXPECT_EQ(member.pSetterThisValue, nullptr);
    EXPECT_EQ(member.pSetterPropertyType, pType);
    EXPECT_EQ(member.pSetterFunction, pSetterFunction);
}

// A callback that reports S_CAN_EXIT stops the static walk, and the walk returns success.
TEST_F(WalkerMembersTest, WalkStaticMembersFastExitOnCanExitCallback)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef firstField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes);
    const mdFieldDef secondField = AddField(typeDef, pLiteralFieldName, literalFieldAttributes, ELEMENT_TYPE_I4);
    pType->staticFieldValues[firstField] = MakeValue(ELEMENT_TYPE_I4);
    pType->staticFieldValues[secondField] = MakeValue(ELEMENT_TYPE_I4);
    m_callbackResult = S_CAN_EXIT;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "staticField");
    EXPECT_TRUE(m_metaDataImport.m_enumerations.empty());
    EXPECT_EQ(pType->m_refCount, 1U);
}

// A callback failure fails the static walk and closes the enumeration of the members.
TEST_F(WalkerMembersTest, WalkStaticMembersPropagatesCallbackFailure)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef firstField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes);
    AddField(typeDef, pValueFieldName, publicStaticFieldAttributes);
    pType->staticFieldValues[firstField] = MakeValue(ELEMENT_TYPE_I4);
    m_callbackResult = E_FAIL;

    EXPECT_EQ(WalkStatic(pType), E_FAIL);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_TRUE(m_metaDataImport.m_enumerations.empty());
    EXPECT_EQ(pType->m_refCount, 1U);
}

// The static members of the base types are offered after the static members of the walked type.
TEST_F(WalkerMembersTest, WalkStaticMembersWalksBaseTypeMembers)
{
    FakeWalkerType *pBaseType = MakeClassType(pBaseTypeName);
    FakeWalkerType *pDerivedType = MakeClassType(pDerivedTypeName, ELEMENT_TYPE_CLASS, pBaseType->pClass->token);
    pDerivedType->pBase = pBaseType;
    pDerivedType->typeId.token1 = methodTableAddress;
    pBaseType->typeId.token1 = secondMethodTableAddress;
    const mdTypeDef derivedTypeDef = pDerivedType->pClass->token;
    const mdTypeDef baseTypeDef = pBaseType->pClass->token;
    const mdFieldDef derivedField = AddField(derivedTypeDef, pTitleFieldName, publicStaticFieldAttributes);
    const mdFieldDef baseField = AddField(baseTypeDef, pValueFieldName, publicStaticFieldAttributes);
    pDerivedType->staticFieldValues[derivedField] = MakeValue(ELEMENT_TYPE_I4);
    pBaseType->staticFieldValues[baseField] = MakeValue(ELEMENT_TYPE_I4);

    ASSERT_EQ(WalkStatic(pDerivedType), S_OK);
    EXPECT_EQ(WalkedNames(), (std::vector<std::string>{"title", "value"}));
    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).pType, pDerivedType);
    EXPECT_EQ(m_walked.at(1).pType, pBaseType);
    EXPECT_TRUE(m_walked.at(0).isStatic);
    EXPECT_TRUE(m_walked.at(1).isStatic);
    EXPECT_EQ(pDerivedType->getTypeIdCalls, 1U);
    EXPECT_EQ(pBaseType->getTypeIdCalls, 1U);
    EXPECT_EQ(pDerivedType->m_refCount, 1U);
    EXPECT_EQ(pBaseType->m_refCount, 1U);
}

// A literal static field is offered with the constant value from the metadata of the field, and the walk does not
// read the debuggee frame or the static field value for it.
TEST_F(WalkerMembersTest, WalkStaticMembersOffersLiteralField)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const std::vector<uint8_t> constant{0x2A, 0x00, 0x00, 0x00};
    const mdFieldDef literalField =
        AddField(typeDef, pLiteralFieldName, literalFieldAttributes, FieldSignature(ELEMENT_TYPE_I4), constant);
    FakeWalkerValue *pLiteralValue = MakeValue(ELEMENT_TYPE_I4);
    GetStub().pLiteralFieldValue = pLiteralValue;
    GetStub().literalDisplayTypeName = "int";

    ASSERT_EQ(WalkStatic(pType), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);

    const WalkedMember &member = m_walked.at(0);
    EXPECT_TRUE(member.isStatic);
    EXPECT_EQ(member.name, "literal");
    EXPECT_EQ(member.getValueResult, S_OK);
    EXPECT_EQ(member.pValue, pLiteralValue);
    EXPECT_TRUE(member.hasFallbackTypeName);
    EXPECT_EQ(member.fallbackTypeName, "int");

    ASSERT_EQ(GetStub().literalFieldRequests.size(), 1U);
    const WalkerMembersStub::LiteralFieldRequest &request = GetStub().literalFieldRequests.at(0);
    EXPECT_EQ(request.pThread, &m_thread);
    EXPECT_EQ(request.elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(request.metadataTypeName, "int");
    ASSERT_NE(request.pRawValue, nullptr);
    EXPECT_EQ(request.rawValueLength, constant.size());
    EXPECT_EQ(std::memcmp(request.pRawValue, constant.data(), constant.size()), 0);

    EXPECT_TRUE(GetStub().callStaticConstructorRequests.empty());
    EXPECT_TRUE(GetStub().getFrameAtRequests.empty());
    EXPECT_TRUE(pType->getStaticFieldValueRequests.empty());
    ASSERT_EQ(m_metaDataImport.requestedAttributeObjects.size(), 1U);
    EXPECT_EQ(literalField, m_metaDataImport.requestedAttributeObjects.at(0));
    EXPECT_EQ(pLiteralValue->m_refCount, 1U);
}

// A static field whose value the debuggee does not report is offered with the default value of the field type.
TEST_F(WalkerMembersTest, WalkStaticMembersOffersDefaultValueOfMissingStaticField)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef staticField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    pType->getStaticFieldValueResult = CORDBG_E_STATIC_VAR_NOT_AVAILABLE;
    FakeWalkerValue *pDefaultValue = MakeValue(ELEMENT_TYPE_I4);
    GetStub().pStaticFieldDefaultValue = pDefaultValue;
    GetStub().staticFieldDefaultDisplayTypeName = "int";

    ASSERT_EQ(WalkStatic(pType), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);

    const WalkedMember &member = m_walked.at(0);
    EXPECT_EQ(member.getValueResult, S_OK);
    EXPECT_EQ(member.pValue, pDefaultValue);
    EXPECT_TRUE(member.hasFallbackTypeName);
    EXPECT_EQ(member.fallbackTypeName, "int");

    ASSERT_EQ(pType->getStaticFieldValueRequests.size(), 1U);
    EXPECT_EQ(pType->getStaticFieldValueRequests.at(0).fieldDef, staticField);
    ASSERT_EQ(GetStub().staticFieldDefaultRequests.size(), 1U);
    EXPECT_EQ(GetStub().staticFieldDefaultRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().staticFieldDefaultRequests.at(0).elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(pDefaultValue->m_refCount, 1U);
    EXPECT_EQ(m_frame.m_refCount, 1U);
}

// A static field whose value the debuggee reports as null is offered with a null value, and the walk recreates no
// default value for it.
TEST_F(WalkerMembersTest, WalkStaticMembersOffersNullStaticFieldValue)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef staticField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    pType->staticFieldValues[staticField] = nullptr;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    const WalkedMember &member = m_walked.at(0);
    EXPECT_EQ(member.name, "staticField");
    EXPECT_EQ(member.getValueResult, S_OK);
    EXPECT_EQ(member.pValue, nullptr);
    EXPECT_FALSE(member.hasFallbackTypeName);
    EXPECT_TRUE(GetStub().staticFieldDefaultRequests.empty());
    EXPECT_TRUE(GetStub().primitiveValueRequests.empty());
    ASSERT_EQ(pType->getStaticFieldValueRequests.size(), 1U);
    EXPECT_EQ(pType->getStaticFieldValueRequests.at(0).fieldDef, staticField);
    EXPECT_EQ(pType->m_refCount, 1U);
}

// A static field value whose metadata type name is a primitive type is recreated as a primitive value of the
// element type of the primitive.
TEST_F(WalkerMembersTest, WalkStaticMembersRecreatesPrimitiveFieldValue)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef staticField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    FakeWalkerType *pInt32Type = MakeClassType(pInt32TypeName, ELEMENT_TYPE_VALUETYPE);
    FakeWalkerValue *pStaticValue = MakeTypedValue(pInt32Type, ELEMENT_TYPE_VALUETYPE);
    pStaticValue->genericBytes = primitiveValueBytes;
    pType->staticFieldValues[staticField] = pStaticValue;
    FakeWalkerValue *pPrimitiveValue = MakeValue(ELEMENT_TYPE_I4);
    GetStub().pPrimitiveValue = pPrimitiveValue;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, pPrimitiveValue);
    EXPECT_FALSE(m_walked.at(0).hasFallbackTypeName);

    ASSERT_EQ(GetStub().primitiveValueRequests.size(), 1U);
    const WalkerMembersStub::PrimitiveValueRequest &request = GetStub().primitiveValueRequests.at(0);
    EXPECT_EQ(request.pThread, &m_thread);
    EXPECT_EQ(request.elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(request.data, primitiveValueBytes);
    EXPECT_EQ(pStaticValue->getValueCalls, 1U);
    EXPECT_EQ(pStaticValue->m_refCount, 1U);
    EXPECT_EQ(pPrimitiveValue->m_refCount, 1U);
    EXPECT_EQ(pInt32Type->m_refCount, 1U);
}

// A static field value that is a primitive element type value or a metadata type that is not a primitive is
// passed through unchanged.
TEST_F(WalkerMembersTest, WalkStaticMembersPassesThroughNonPrimitiveFieldValues)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef primitiveField = AddField(typeDef, pTitleFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    const mdFieldDef numberField = AddField(typeDef, pValueFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    FakeWalkerType *pNumberType = MakeClassType(pNumberTypeName, ELEMENT_TYPE_VALUETYPE);
    FakeWalkerValue *pPrimitiveElementValue = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pNumberValue = MakeTypedValue(pNumberType, ELEMENT_TYPE_VALUETYPE);
    pType->staticFieldValues[primitiveField] = pPrimitiveElementValue;
    pType->staticFieldValues[numberField] = pNumberValue;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, pPrimitiveElementValue);
    EXPECT_EQ(m_walked.at(1).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(1).pValue, pNumberValue);
    EXPECT_TRUE(GetStub().primitiveValueRequests.empty());
    EXPECT_EQ(pPrimitiveElementValue->getValueCalls, 0U);
    EXPECT_EQ(pNumberValue->getValueCalls, 0U);
    EXPECT_EQ(pPrimitiveElementValue->m_refCount, 1U);
    EXPECT_EQ(pNumberValue->m_refCount, 1U);
}

// A static field value that reports no generic value interface cannot be recreated as a primitive value, so the
// getValue callback of the field fails.
TEST_F(WalkerMembersTest, WalkStaticMembersFailsRecreationWithoutGenericValue)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef staticField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    FakeWalkerType *pInt32Type = MakeClassType(pInt32TypeName, ELEMENT_TYPE_VALUETYPE);
    FakeWalkerValue *pStaticValue = MakeTypedValue(pInt32Type, ELEMENT_TYPE_VALUETYPE);
    pStaticValue->supportGenericValue = false;
    pType->staticFieldValues[staticField] = pStaticValue;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_TRUE(m_walked.at(0).isStatic);
    EXPECT_EQ(m_walked.at(0).getValueResult, E_NOINTERFACE);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_TRUE(GetStub().primitiveValueRequests.empty());
    EXPECT_EQ(pType->m_refCount, 1U);
    EXPECT_EQ(pStaticValue->m_refCount, 1U);
}

// When the primitive types layer fails to recreate the static field value, the getValue callback of the field
// reports the failure.
TEST_F(WalkerMembersTest, WalkStaticMembersFailsRecreationOfPrimitiveValue)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef staticField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    FakeWalkerType *pInt32Type = MakeClassType(pInt32TypeName, ELEMENT_TYPE_VALUETYPE);
    FakeWalkerValue *pStaticValue = MakeTypedValue(pInt32Type, ELEMENT_TYPE_VALUETYPE);
    pStaticValue->genericBytes = primitiveValueBytes;
    pType->staticFieldValues[staticField] = pStaticValue;
    GetStub().createPrimitiveValueResult = E_FAIL;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    ASSERT_EQ(GetStub().primitiveValueRequests.size(), 1U);
    EXPECT_EQ(GetStub().primitiveValueRequests.at(0).data, primitiveValueBytes);
    EXPECT_EQ(pType->m_refCount, 1U);
    EXPECT_EQ(pStaticValue->m_refCount, 1U);
}

// A static field value whose raw bytes the debuggee does not report cannot be recreated as a primitive value, so
// the getValue callback of the field reports the failure.
TEST_F(WalkerMembersTest, WalkStaticMembersFailsRecreationOfUnreadableValue)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef staticField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    FakeWalkerType *pInt32Type = MakeClassType(pInt32TypeName, ELEMENT_TYPE_VALUETYPE);
    FakeWalkerValue *pStaticValue = MakeTypedValue(pInt32Type, ELEMENT_TYPE_VALUETYPE);
    pStaticValue->getValueResult = E_FAIL;
    pType->staticFieldValues[staticField] = pStaticValue;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_EQ(pStaticValue->getValueCalls, 1U);
    EXPECT_TRUE(GetStub().primitiveValueRequests.empty());
    EXPECT_EQ(pType->m_refCount, 1U);
    EXPECT_EQ(pStaticValue->m_refCount, 1U);
}

// A static field value whose metadata type name cannot be resolved cannot be recreated as a primitive value, so
// the getValue callback of the field reports the failure.
TEST_F(WalkerMembersTest, WalkStaticMembersFailsRecreationWithoutTypeName)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef staticField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    FakeWalkerType *pValueType = MakeType(ELEMENT_TYPE_VALUETYPE);
    FakeWalkerValue *pStaticValue = MakeTypedValue(pValueType, ELEMENT_TYPE_VALUETYPE);
    pType->staticFieldValues[staticField] = pStaticValue;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_EQ(pStaticValue->getValueCalls, 0U);
    EXPECT_TRUE(GetStub().primitiveValueRequests.empty());
    EXPECT_EQ(pType->m_refCount, 1U);
    EXPECT_EQ(pStaticValue->m_refCount, 1U);
}

// A failure to read the frame of the thread fails the value of a static field.
TEST_F(WalkerMembersTest, WalkStaticMembersFailsStaticFieldValueWithoutFrame)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef staticField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    GetStub().getFrameAtResult = E_FAIL;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_TRUE(pType->getStaticFieldValueRequests.empty());
    EXPECT_EQ(pType->m_refCount, 1U);
}

// The frame level of the walk is passed to the frame lookup of the static field value.
TEST_F(WalkerMembersTest, PassesFrameLevelToFrameLookupOfStaticField)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef staticField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(WalkWithThread(pValue, &m_thread, FrameLevel(2)), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    ASSERT_EQ(GetStub().getFrameAtRequests.size(), 1U);
    EXPECT_EQ(GetStub().getFrameAtRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(GetStub().getFrameAtRequests.at(0).level, FrameLevel(2));
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A static field value without a thread fails the value of the field before the frame is requested.
TEST_F(WalkerMembersTest, WalkStaticMembersFailsStaticFieldValueWithoutThread)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef staticField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);

    ASSERT_EQ(WalkStaticWithThread(pType, nullptr), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, E_FAIL);
    EXPECT_TRUE(GetStub().getFrameAtRequests.empty());
    EXPECT_TRUE(pType->getStaticFieldValueRequests.empty());
}

// A static property value without a thread fails the value of the property before the getter is called.
TEST_F(WalkerMembersTest, WalkStaticMembersFailsStaticPropertyValueWithoutThread)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdMethodDef getter = AddMethod(typeDef, pLengthGetterMethodName, publicStaticAccessorAttributes,
                                         MethodSignature(sigCallConvDefault, 0));
    AddProperty(typeDef, pLengthPropertyName, getter);
    MakeFunction(getter);

    ASSERT_EQ(WalkStaticWithThread(pType, nullptr), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Length");
    EXPECT_EQ(m_walked.at(0).getValueResult, E_FAIL);
    EXPECT_TRUE(GetStub().callFunctionRequests.empty());
}

// The static members of the type of a static RootHidden field value are offered instead of the field itself.
TEST_F(WalkerMembersTest, WalkStaticMembersUnwrapsRootHiddenField)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    FakeWalkerType *pItemType = MakeClassType(pNumberTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdTypeDef itemTypeDef = pItemType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    pItemType->typeId.token1 = secondMethodTableAddress;
    const mdFieldDef rootHiddenField = AddField(typeDef, pRootHiddenFieldName, publicStaticFieldAttributes);
    AddBrowsableAttribute(m_metaDataImport, rootHiddenField, browsableRootHidden);
    const mdFieldDef itemField = AddField(itemTypeDef, pTitleFieldName, publicStaticFieldAttributes);
    FakeWalkerValue *pItemValue = MakeTypedValue(pItemType);
    FakeWalkerValue *pItemFieldValue = MakeValue(ELEMENT_TYPE_I4);
    pType->staticFieldValues[rootHiddenField] = pItemValue;
    pItemType->staticFieldValues[itemField] = pItemFieldValue;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_TRUE(m_walked.at(0).isStatic);
    EXPECT_EQ(m_walked.at(0).name, "title");
    EXPECT_EQ(m_walked.at(0).pType, pItemType);
    EXPECT_EQ(m_walked.at(0).pValue, pItemFieldValue);
    EXPECT_EQ(pType->m_refCount, 1U);
    EXPECT_EQ(pItemType->m_refCount, 1U);
    EXPECT_EQ(pItemValue->m_refCount, 1U);
    EXPECT_EQ(pItemFieldValue->m_refCount, 1U);
}

// A static RootHidden field whose value cannot be dereferenced is not unwrapped and does not fail the walk.
TEST_F(WalkerMembersTest, WalkStaticMembersIgnoresUnreadableRootHiddenValue)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    FakeWalkerType *pItemType = MakeClassType(pNumberTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef rootHiddenField = AddField(typeDef, pRootHiddenFieldName, publicStaticFieldAttributes);
    AddBrowsableAttribute(m_metaDataImport, rootHiddenField, browsableRootHidden);
    AddField(pItemType->pClass->token, pTitleFieldName, publicStaticFieldAttributes);
    FakeWalkerValue *pItemValue = MakeTypedValue(pItemType);
    pType->staticFieldValues[rootHiddenField] = pItemValue;
    GetStub().dereferenceResults[pItemValue] = WalkerMembersStub::DereferenceResult{E_FAIL, false, nullptr};

    ASSERT_EQ(WalkStatic(pType), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(pType->m_refCount, 1U);
    EXPECT_EQ(pItemType->m_refCount, 1U);
    EXPECT_EQ(pItemValue->m_refCount, 1U);
}

// A static RootHidden field whose value is a null reference is not unwrapped and does not fail the walk.
TEST_F(WalkerMembersTest, WalkStaticMembersDoesNotUnwrapNullReferenceRootHiddenValue)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    FakeWalkerType *pItemType = MakeClassType(pNumberTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef rootHiddenField = AddField(typeDef, pRootHiddenFieldName, publicStaticFieldAttributes);
    AddBrowsableAttribute(m_metaDataImport, rootHiddenField, browsableRootHidden);
    AddField(pItemType->pClass->token, pTitleFieldName, publicStaticFieldAttributes);
    FakeWalkerValue *pItemValue = MakeTypedValue(pItemType);
    pType->staticFieldValues[rootHiddenField] = pItemValue;
    GetStub().dereferenceResults[pItemValue] = WalkerMembersStub::DereferenceResult{S_OK, true, nullptr};

    ASSERT_EQ(WalkStatic(pType), S_OK);
    EXPECT_TRUE(m_walked.empty());
    ASSERT_EQ(GetStub().dereferenceRequests.size(), 1U);
    EXPECT_EQ(GetStub().dereferenceRequests.at(0), pItemValue);
    EXPECT_EQ(pType->m_refCount, 1U);
    EXPECT_EQ(pItemType->m_refCount, 1U);
    EXPECT_EQ(pItemValue->m_refCount, 1U);
}

// A static RootHidden field whose value is not a class or a value type is not unwrapped and does not fail the
// walk.
TEST_F(WalkerMembersTest, WalkStaticMembersDoesNotUnwrapPrimitiveRootHiddenValue)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef rootHiddenField = AddField(typeDef, pRootHiddenFieldName, publicStaticFieldAttributes);
    AddBrowsableAttribute(m_metaDataImport, rootHiddenField, browsableRootHidden);
    FakeWalkerType *pInt32Type = MakeType(ELEMENT_TYPE_I4);
    FakeWalkerValue *pItemValue = MakeTypedValue(pInt32Type, ELEMENT_TYPE_I4);
    pType->staticFieldValues[rootHiddenField] = pItemValue;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    EXPECT_TRUE(m_walked.empty());
    ASSERT_EQ(GetStub().dereferenceRequests.size(), 1U);
    EXPECT_EQ(pType->m_refCount, 1U);
    EXPECT_EQ(pInt32Type->m_refCount, 1U);
    EXPECT_EQ(pItemValue->m_refCount, 1U);
}

// A static RootHidden field without a value is not unwrapped and does not fail the static walk.
TEST_F(WalkerMembersTest, WalkStaticMembersIgnoresNullRootHiddenValue)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef rootHiddenField = AddField(typeDef, pRootHiddenFieldName, publicStaticFieldAttributes);
    AddBrowsableAttribute(m_metaDataImport, rootHiddenField, browsableRootHidden);
    pType->staticFieldValues[rootHiddenField] = nullptr;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    EXPECT_TRUE(m_walked.empty());
    ASSERT_EQ(pType->getStaticFieldValueRequests.size(), 1U);
    EXPECT_EQ(pType->getStaticFieldValueRequests.at(0).fieldDef, rootHiddenField);
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    EXPECT_EQ(pType->m_refCount, 1U);
}

// A static property marked with DebuggerBrowsableState.RootHidden is unwrapped: the static members of the type of
// the value of its getter are offered instead of the property itself.
TEST_F(WalkerMembersTest, WalkStaticMembersUnwrapsRootHiddenProperty)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    FakeWalkerType *pItemType = MakeClassType(pNumberTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdTypeDef itemTypeDef = pItemType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    pItemType->typeId.token1 = secondMethodTableAddress;
    const mdMethodDef getter = AddMethod(typeDef, pLengthGetterMethodName, publicStaticAccessorAttributes,
                                         MethodSignature(sigCallConvDefault, 0));
    const mdProperty property = AddProperty(typeDef, pLengthPropertyName, getter);
    AddBrowsableAttribute(m_metaDataImport, property, browsableRootHidden);
    MakeFunction(getter);
    const mdFieldDef itemField = AddField(itemTypeDef, pTitleFieldName, publicStaticFieldAttributes);
    FakeWalkerValue *pItemValue = MakeTypedValue(pItemType);
    FakeWalkerValue *pItemFieldValue = MakeValue(ELEMENT_TYPE_I4);
    pItemType->staticFieldValues[itemField] = pItemFieldValue;
    GetStub().pCallFunctionValue = pItemValue;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_TRUE(m_walked.at(0).isStatic);
    EXPECT_EQ(m_walked.at(0).name, "title");
    EXPECT_EQ(m_walked.at(0).pType, pItemType);
    EXPECT_EQ(m_walked.at(0).pValue, pItemFieldValue);

    ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U);
    EXPECT_EQ(GetStub().callFunctionRequests.at(0).pFunction,
              static_cast<ICorDebugFunction *>(m_module.functions.at(getter)));
    EXPECT_EQ(pType->m_refCount, 1U);
    EXPECT_EQ(pItemType->m_refCount, 1U);
    EXPECT_EQ(pItemValue->m_refCount, 1U);
    EXPECT_EQ(pItemFieldValue->m_refCount, 1U);
}

// A static RootHidden property whose getter fails is not unwrapped and does not fail the static walk.
TEST_F(WalkerMembersTest, WalkStaticMembersIgnoresUnreadableRootHiddenProperty)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdMethodDef getter = AddMethod(typeDef, pLengthGetterMethodName, publicStaticAccessorAttributes,
                                         MethodSignature(sigCallConvDefault, 0));
    const mdProperty property = AddProperty(typeDef, pLengthPropertyName, getter);
    AddBrowsableAttribute(m_metaDataImport, property, browsableRootHidden);
    MakeFunction(getter);
    GetStub().callFunctionResult = E_FAIL;

    ASSERT_EQ(WalkStatic(pType), S_OK);
    EXPECT_TRUE(m_walked.empty());
    ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U);
    EXPECT_EQ(pType->m_refCount, 1U);
}

// The WalkContainerMembers specifier offers a static RootHidden field and unwraps its value as well.
TEST_F(WalkerMembersTest, WalkStaticMembersWalkContainerMembersOffersRootHiddenField)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    FakeWalkerType *pItemType = MakeClassType(pNumberTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdTypeDef itemTypeDef = pItemType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    pItemType->typeId.token1 = secondMethodTableAddress;
    const mdFieldDef rootHiddenField = AddField(typeDef, pRootHiddenFieldName, publicStaticFieldAttributes);
    AddBrowsableAttribute(m_metaDataImport, rootHiddenField, browsableRootHidden);
    const mdFieldDef itemField = AddField(itemTypeDef, pTitleFieldName, publicStaticFieldAttributes);
    FakeWalkerValue *pItemValue = MakeTypedValue(pItemType);
    FakeWalkerValue *pItemFieldValue = MakeValue(ELEMENT_TYPE_I4);
    pType->staticFieldValues[rootHiddenField] = pItemValue;
    pItemType->staticFieldValues[itemField] = pItemFieldValue;

    ASSERT_EQ(WalkStatic(pType, FormatSpecifier::WalkContainerMembers), S_OK);
    EXPECT_EQ(WalkedNames(), (std::vector<std::string>{"items", "title"}));
    EXPECT_EQ(m_walked.at(0).pType, pType);
    EXPECT_EQ(m_walked.at(0).pValue, pItemValue);
    EXPECT_EQ(m_walked.at(1).pType, pItemType);
    EXPECT_EQ(pType->m_refCount, 1U);
    EXPECT_EQ(pItemType->m_refCount, 1U);
    EXPECT_EQ(pItemValue->m_refCount, 1U);
    EXPECT_EQ(pItemFieldValue->m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// Static field initialization and module image inspection
// -----------------------------------------------------------------------------

// The initialization state of a type is cached by the method table of the type: the walk reads the type identifier
// on every static field access, while the initialization check resolves the class of the type once only.
TEST_F(WalkerMembersTest, CachesInitializationStateOfType)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef staticField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(pType->getTypeIdCalls, 1U);
    const size_t classCallsAfterFirstWalk = pType->getClassCalls;

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(pType->getTypeIdCalls, 2U);
    EXPECT_EQ(pType->getClassCalls, classCallsAfterFirstWalk + 1U);
    EXPECT_TRUE(GetStub().callStaticConstructorRequests.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pType->m_refCount, 1U);
}

// A plain IL image is detected in the loaded layout, and the JIT-compiled static constructor means that the class
// has already been initialized.
TEST_F(WalkerMembersTest, PlainLoadedImageWithJitCompiledConstructorSkipsStaticConstructor)
{
    m_process.image = BuildLoadedModuleImage(pe32Magic, metadataRva, 0, 0);
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    FakeFunction *pCctorFunction = MakeFunction(cctorDef);
    FakeCode cctorCode;
    pCctorFunction->pNativeCode = &cctorCode;
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_TRUE(GetStub().callStaticConstructorRequests.empty());
    EXPECT_TRUE(WasMemoryRead(m_process, moduleBaseAddress + cor20LoadedOffset));
    EXPECT_EQ(std::count(m_module.requestedFunctionTokens.cbegin(), m_module.requestedFunctionTokens.cend(), cctorDef),
              1);
    EXPECT_EQ(cctorCode.m_refCount, 1U);
    EXPECT_EQ(pCctorFunction->m_refCount, 1U);
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A plain IL image of a PE32+ module is detected in the loaded layout, and a static constructor without native code
// means that the class is not initialized yet, so the walk calls the static constructor once.
TEST_F(WalkerMembersTest, PlainLoadedImageWithInterpretedConstructorCallsStaticConstructor)
{
    m_process.image = BuildLoadedModuleImage(pe32PlusMagic, metadataRva, 0, 0);
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    MakeFunction(cctorDef);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue, FormatSpecifier::DisplaysHiddenMembers), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    ASSERT_EQ(GetStub().callStaticConstructorRequests.size(), 1U);
    const WalkerMembersStub::CallStaticConstructorRequest &request = GetStub().callStaticConstructorRequests.at(0);
    EXPECT_EQ(request.pThread, &m_thread);
    EXPECT_EQ(request.pType, pType);
    EXPECT_EQ(request.specifier, FormatSpecifier::DisplaysHiddenMembers);

    // The initialization of the class is cached, so a second walk neither calls the static constructor nor reads the
    // module image again.
    const size_t readCount = m_process.readRequests.size();
    ASSERT_EQ(Walk(pValue, FormatSpecifier::DisplaysHiddenMembers), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 1U);
    EXPECT_EQ(m_process.readRequests.size(), readCount);
    EXPECT_EQ(pType->getTypeIdCalls, 2U);
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A plain IL image whose static constructor the module cannot resolve leaves the class undetermined, so the walk
// calls the static constructor.
TEST_F(WalkerMembersTest, PlainLoadedImageWithoutResolvableConstructorCallsStaticConstructor)
{
    m_process.image = BuildLoadedModuleImage(pe32Magic, metadataRva, 0, 0);
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    ASSERT_EQ(GetStub().callStaticConstructorRequests.size(), 1U);
    EXPECT_EQ(std::count(m_module.requestedFunctionTokens.cbegin(), m_module.requestedFunctionTokens.cend(), cctorDef),
              1);
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pType->m_refCount, 1U);
}

// A plain IL image is detected in the file layout, where the section table translates the RVA of the CLR header to
// the file offset of the header.
TEST_F(WalkerMembersTest, PlainFileImageWithJitCompiledConstructorSkipsStaticConstructor)
{
    m_process.image = BuildFileModuleImage(pe32Magic);
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    FakeFunction *pCctorFunction = MakeFunction(cctorDef);
    FakeCode cctorCode;
    pCctorFunction->pNativeCode = &cctorCode;
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_TRUE(GetStub().callStaticConstructorRequests.empty());
    EXPECT_TRUE(WasMemoryRead(m_process, moduleBaseAddress + cor20FileOffset));
    EXPECT_TRUE(WasMemoryRead(m_process, moduleBaseAddress + peFileHeaderOffset + peNumberOfSectionsOffset));
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A ReadyToRun image is not a plain IL image, so the walkers read the initialization state of the class from the
// method table of the debuggee, and the class that is not initialized yet gets its static constructor called.
TEST_F(WalkerMembersTest, ReadyToRunImageCallsStaticConstructor)
{
    m_process.image = BuildLoadedModuleImage(pe32Magic, metadataRva, rtrLoadedOffset, rtrSignatureValue);
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    MakeFunction(cctorDef);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 1U);
    EXPECT_TRUE(WasMemoryRead(m_process, moduleBaseAddress + rtrLoadedOffset));
    EXPECT_FALSE(WasMemoryRead(m_process, moduleBaseAddress + peFileHeaderOffset + peNumberOfSectionsOffset));
    EXPECT_TRUE(WasMemoryRead(m_process, methodTableAddress));
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A managed native header without the 'RTR' signature is not a ReadyToRun image, so the walkers inspect the file
// layout of the image as well.
TEST_F(WalkerMembersTest, InvalidReadyToRunSignatureFallsBackToFileLayout)
{
    m_process.image = BuildLoadedModuleImage(pe32Magic, metadataRva, rtrLoadedOffset, 0);
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    MakeFunction(cctorDef);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 1U);
    EXPECT_TRUE(WasMemoryRead(m_process, moduleBaseAddress + rtrLoadedOffset));
    EXPECT_TRUE(WasMemoryRead(m_process, moduleBaseAddress + peFileHeaderOffset + peNumberOfSectionsOffset));
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// The walkers read the initialization flag of the class from the auxiliary data of the method table of the type, so
// a class with the Initialized flag keeps its static constructor untouched.
TEST_F(WalkerMembersTest, MethodTableInitializedFlagSkipsStaticConstructor)
{
    m_process.image = BuildMethodTableImage(moduleBaseAddress + methodTableAuxDataOffsetInImage, 0x1);
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = moduleBaseAddress + methodTableOffset;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    MakeFunction(cctorDef);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_TRUE(GetStub().callStaticConstructorRequests.empty());
    EXPECT_TRUE(WasMemoryRead(m_process, moduleBaseAddress + methodTableOffset));
    EXPECT_TRUE(WasMemoryRead(m_process, moduleBaseAddress + methodTableAuxDataOffsetInImage));
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// An initialization flag that the debuggee reports with a partial read is not misread: the class gets its static
// constructor called.
TEST_F(WalkerMembersTest, PartiallyReadInitializationFlagCallsStaticConstructor)
{
    m_process.image = BuildMethodTableImage(moduleBaseAddress + methodTableAuxDataOffsetInImage, 0x1);
    m_process.partialReadAddress = moduleBaseAddress + methodTableAuxDataOffsetInImage;
    m_process.partialReadBytes = 2;
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = moduleBaseAddress + methodTableOffset;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    MakeFunction(cctorDef);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 1U);
    EXPECT_TRUE(WasMemoryRead(m_process, moduleBaseAddress + methodTableOffset));
    EXPECT_TRUE(WasMemoryRead(m_process, moduleBaseAddress + methodTableAuxDataOffsetInImage));
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A module image whose header the debuggee serves partially cannot be inspected, so the walkers read the
// initialization state of the class from the method table of the debuggee.
TEST_F(WalkerMembersTest, PartiallyReadModuleImageFallsBackToMethodTable)
{
    m_process.image = BuildLoadedModuleImage(pe32Magic, metadataRva, 0, 0);
    m_process.partialReadAddress = moduleBaseAddress + cor20LoadedOffset;
    m_process.partialReadBytes = 2;
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    MakeFunction(cctorDef);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 1U);
    EXPECT_TRUE(WasMemoryRead(m_process, moduleBaseAddress + cor20LoadedOffset));
    EXPECT_TRUE(WasMemoryRead(m_process, methodTableAddress));
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A class whose method table auxiliary flags have no Initialized flag gets its static constructor called.
TEST_F(WalkerMembersTest, MethodTableUninitializedFlagCallsStaticConstructor)
{
    m_process.image = BuildMethodTableImage(moduleBaseAddress + methodTableAuxDataOffsetInImage, 0);
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = moduleBaseAddress + methodTableOffset;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    MakeFunction(cctorDef);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 1U);
    EXPECT_TRUE(WasMemoryRead(m_process, moduleBaseAddress + methodTableOffset));
    EXPECT_TRUE(WasMemoryRead(m_process, moduleBaseAddress + methodTableAuxDataOffsetInImage));
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A method table without auxiliary data has no initialization flag, so the class gets its static constructor
// called.
TEST_F(WalkerMembersTest, MethodTableWithoutAuxiliaryDataCallsStaticConstructor)
{
    m_process.image = BuildMethodTableImage(0, 0);
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = moduleBaseAddress + methodTableOffset;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    MakeFunction(cctorDef);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 1U);
    EXPECT_TRUE(WasMemoryRead(m_process, moduleBaseAddress + methodTableOffset));
    EXPECT_FALSE(WasMemoryRead(m_process, moduleBaseAddress + methodTableAuxDataOffsetInImage));
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A method table that the debuggee serves partially has no readable auxiliary data pointer, so the class gets
// its static constructor called.
TEST_F(WalkerMembersTest, PartiallyReadMethodTableCallsStaticConstructor)
{
    m_process.image = BuildMethodTableImage(moduleBaseAddress + methodTableAuxDataOffsetInImage, 0x1);
    m_process.partialReadAddress = moduleBaseAddress + methodTableOffset;
    m_process.partialReadBytes = 2;
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = moduleBaseAddress + methodTableOffset;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    MakeFunction(cctorDef);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 1U);
    EXPECT_TRUE(WasMemoryRead(m_process, moduleBaseAddress + methodTableOffset));
    EXPECT_FALSE(WasMemoryRead(m_process, moduleBaseAddress + methodTableAuxDataOffsetInImage));
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// The kind of the module image is cached per module, so the second type of the module reuses the plain IL image
// kind of the first type without reading the image again.
TEST_F(WalkerMembersTest, ModuleImageKindIsCachedPerModule)
{
    m_process.image = BuildLoadedModuleImage(pe32Magic, metadataRva, 0, 0);
    FakeWalkerType *pFirstType = MakeClassType(pBookTypeName);
    pFirstType->typeId.token1 = methodTableAddress;
    mdMethodDef firstCctorDef = mdMethodDefNil;
    const mdFieldDef firstStaticField =
        AddStaticFieldAndConstructor(pFirstType->pClass->token, pStaticFieldName, firstCctorDef);
    FakeFunction *pFirstCctorFunction = MakeFunction(firstCctorDef);
    FakeCode firstCctorCode;
    pFirstCctorFunction->pNativeCode = &firstCctorCode;
    pFirstType->staticFieldValues[firstStaticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pFirstValue = MakeTypedValue(pFirstType);

    ASSERT_EQ(Walk(pFirstValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_TRUE(GetStub().callStaticConstructorRequests.empty());
    const size_t readCount = m_process.readRequests.size();
    ASSERT_NE(readCount, 0U);

    FakeWalkerType *pSecondType = MakeClassType(pNumberTypeName);
    pSecondType->typeId.token1 = secondMethodTableAddress;
    mdMethodDef secondCctorDef = mdMethodDefNil;
    const mdFieldDef secondStaticField =
        AddStaticFieldAndConstructor(pSecondType->pClass->token, pValueFieldName, secondCctorDef);
    FakeFunction *pSecondCctorFunction = MakeFunction(secondCctorDef);
    FakeCode secondCctorCode;
    pSecondCctorFunction->pNativeCode = &secondCctorCode;
    pSecondType->staticFieldValues[secondStaticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pSecondValue = MakeTypedValue(pSecondType);

    ASSERT_EQ(Walk(pSecondValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_TRUE(GetStub().callStaticConstructorRequests.empty());
    EXPECT_EQ(m_process.readRequests.size(), readCount);
    EXPECT_EQ(pFirstType->m_refCount, 1U);
    EXPECT_EQ(pSecondType->m_refCount, 1U);
    EXPECT_EQ(pFirstValue->m_refCount, 1U);
    EXPECT_EQ(pSecondValue->m_refCount, 1U);
}

// An undetermined module image is cached as not being a plain IL image: the second type of the module reads only
// the method table of the type.
TEST_F(WalkerMembersTest, UndeterminedModuleImageIsCached)
{
    m_process.image = BuildLoadedModuleImage(pe32Magic, 0, 0, 0);
    FakeWalkerType *pFirstType = MakeClassType(pBookTypeName);
    pFirstType->typeId.token1 = methodTableAddress;
    mdMethodDef firstCctorDef = mdMethodDefNil;
    const mdFieldDef firstStaticField =
        AddStaticFieldAndConstructor(pFirstType->pClass->token, pStaticFieldName, firstCctorDef);
    MakeFunction(firstCctorDef);
    pFirstType->staticFieldValues[firstStaticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pFirstValue = MakeTypedValue(pFirstType);

    ASSERT_EQ(Walk(pFirstValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 1U);
    const size_t readCountAfterFirstWalk = m_process.readRequests.size();

    FakeWalkerType *pSecondType = MakeClassType(pNumberTypeName);
    pSecondType->typeId.token1 = secondMethodTableAddress;
    mdMethodDef secondCctorDef = mdMethodDefNil;
    const mdFieldDef secondStaticField =
        AddStaticFieldAndConstructor(pSecondType->pClass->token, pValueFieldName, secondCctorDef);
    MakeFunction(secondCctorDef);
    pSecondType->staticFieldValues[secondStaticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pSecondValue = MakeTypedValue(pSecondType);

    ASSERT_EQ(Walk(pSecondValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 2U);
    ASSERT_EQ(m_process.readRequests.size(), readCountAfterFirstWalk + 1U);
    EXPECT_EQ(m_process.readRequests.back().address, secondMethodTableAddress);
    EXPECT_EQ(pFirstType->m_refCount, 1U);
    EXPECT_EQ(pSecondType->m_refCount, 1U);
}

// A type without ICorDebugType2 cannot be cached by its method table, so the walk calls the static constructor on
// every access to a static field of the type.
TEST_F(WalkerMembersTest, TypeWithoutTypeIdCallsStaticConstructorOnEveryWalk)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->supportType2 = false;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    MakeFunction(cctorDef);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 1U);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 2U);
    EXPECT_EQ(pType->getTypeIdCalls, 0U);
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A type whose type identifier reports no method table cannot be cached either, so the walk calls the static
// constructor on every access to a static field of the type.
TEST_F(WalkerMembersTest, ZeroMethodTableAddressCallsStaticConstructorOnEveryWalk)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = 0;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    MakeFunction(cctorDef);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 1U);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 2U);
    // The type identifier is read before and after the static constructor call of every walk.
    EXPECT_EQ(pType->getTypeIdCalls, 4U);
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// WalkMembersCleanup() drops the cached initialization states and the cached module image kinds.
TEST_F(WalkerMembersTest, WalkMembersCleanupClearsCaches)
{
    m_process.image = BuildLoadedModuleImage(pe32Magic, metadataRva, 0, 0);
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    MakeFunction(cctorDef);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    ASSERT_EQ(GetStub().callStaticConstructorRequests.size(), 1U);
    const size_t readCount = m_process.readRequests.size();
    ASSERT_NE(readCount, 0U);

    Walkers::WalkMembersCleanup();

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 2U);
    EXPECT_GT(m_process.readRequests.size(), readCount);
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pType->m_refCount, 1U);
}

// A module at the zero base address cannot be inspected, so the walkers switch to the type initialization state of
// the debuggee memory without reading the memory image.
TEST_F(WalkerMembersTest, ZeroModuleBaseAddressFailsImageInspection)
{
    m_process.image = BuildLoadedModuleImage(pe32Magic, metadataRva, 0, 0);
    m_module.baseAddress = 0;
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    MakeFunction(cctorDef);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 1U);
    EXPECT_FALSE(WasMemoryRead(m_process, 0));
    ASSERT_EQ(m_process.readRequests.size(), 1U); // Only the method table read of the fallback.
    EXPECT_EQ(m_process.readRequests.at(0).address, methodTableAddress);
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// The members of a string value are offered only when the walk requests the members of the container: a string is
// otherwise treated as a primitive value.
TEST_F(WalkerMembersTest, StringValueMembersOnlyWalkedInContainerMode)
{
    FakeWalkerType *pStringType = MakeClassType(pStringTypeName, ELEMENT_TYPE_STRING);
    const mdTypeDef typeDef = pStringType->pClass->token;
    const mdMethodDef getter = AddMethod(typeDef, pLengthGetterMethodName, publicInstanceAccessorAttributes,
                                         MethodSignature(sigCallConvInstance, 0));
    AddProperty(typeDef, pLengthPropertyName, getter);
    MakeFunction(getter);
    FakeWalkerValue *pValue = MakeTypedValue(pStringType, ELEMENT_TYPE_STRING);
    FakeWalkerValue *pLengthValue = MakeValue(ELEMENT_TYPE_I4);
    GetStub().pCallFunctionValue = pLengthValue;

    ASSERT_EQ(Walk(pValue), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(GetStub().callFunctionRequests.empty());

    ASSERT_EQ(Walk(pValue, FormatSpecifier::WalkContainerMembers), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Length");
    EXPECT_EQ(m_walked.at(0).pType, pStringType);
    EXPECT_EQ(m_walked.at(0).pValue, pLengthValue);
    ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U);
    EXPECT_EQ(GetStub().callFunctionRequests.at(0).argValues, (std::vector<ICorDebugValue *>{pValue}));
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A primitive value that is not a string, a class or a value type offers no members.
TEST_F(WalkerMembersTest, SkipsPrimitiveValueMembers)
{
    FakeWalkerType *pInt32Type = MakeClassType(pInt32TypeName, ELEMENT_TYPE_I4);
    AddField(pInt32Type->pClass->token, pValueFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pValue = MakeTypedValue(pInt32Type, ELEMENT_TYPE_I4);

    ASSERT_EQ(Walk(pValue), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(pInt32Type->getClassCalls, 0U);
    EXPECT_TRUE(GetStub().typeProxyRequests.empty());
    EXPECT_EQ(pValue->getExactTypeCalls, 1U);
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A property whose getter function the module cannot resolve fails the getValue callback of the member.
TEST_F(WalkerMembersTest, PropertyWithoutFunctionFailsValue)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdMethodDef getter = AddMethod(typeDef, pGetterMethodName, publicInstanceAccessorAttributes,
                                         MethodSignature(sigCallConvInstance, 0));
    AddProperty(typeDef, pPropertyName, getter);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_TRUE(GetStub().callFunctionRequests.empty());
}

// A property marked with DebuggerBrowsableState.RootHidden is unwrapped: the members of the value of its getter
// are offered instead of the property itself.
TEST_F(WalkerMembersTest, UnwrapsRootHiddenProperty)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    FakeWalkerType *pItemType = MakeClassType(pNumberTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdTypeDef itemTypeDef = pItemType->pClass->token;
    const mdMethodDef getter = AddMethod(typeDef, pGetterMethodName, publicInstanceAccessorAttributes,
                                         MethodSignature(sigCallConvInstance, 0));
    const mdProperty property = AddProperty(typeDef, pPropertyName, getter);
    AddBrowsableAttribute(m_metaDataImport, property, browsableRootHidden);
    MakeFunction(getter);
    const mdFieldDef itemField = AddField(itemTypeDef, pTitleFieldName, publicInstanceFieldAttributes);
    FakeWalkerValue *pItemValue = MakeTypedValue(pItemType);
    FakeWalkerValue *pItemFieldValue = MakeValue(ELEMENT_TYPE_I4);
    pItemValue->fieldValues[{itemTypeDef, itemField}] = pItemFieldValue;
    GetStub().pCallFunctionValue = pItemValue;
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "title");
    EXPECT_EQ(m_walked.at(0).pType, pItemType);
    EXPECT_EQ(m_walked.at(0).pValue, pItemFieldValue);
    EXPECT_FALSE(m_walked.at(0).isStatic);
    ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U);
    EXPECT_EQ(GetStub().callFunctionRequests.at(0).pFunction,
              static_cast<ICorDebugFunction *>(m_module.functions.at(getter)));
    EXPECT_EQ(pValue->m_refCount, 1U);
    EXPECT_EQ(pItemValue->m_refCount, 1U);
    EXPECT_EQ(pItemFieldValue->m_refCount, 1U);
}

// A RootHidden property whose getter fails is not unwrapped and does not fail the walk.
TEST_F(WalkerMembersTest, IgnoresUnreadableRootHiddenProperty)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdMethodDef getter = AddMethod(typeDef, pGetterMethodName, publicInstanceAccessorAttributes,
                                         MethodSignature(sigCallConvInstance, 0));
    const mdProperty property = AddProperty(typeDef, pPropertyName, getter);
    AddBrowsableAttribute(m_metaDataImport, property, browsableRootHidden);
    MakeFunction(getter);
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    GetStub().callFunctionResult = E_FAIL;

    ASSERT_EQ(Walk(pValue), S_OK);
    EXPECT_TRUE(m_walked.empty());
    ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U);
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A null reference offers its static properties only.
TEST_F(WalkerMembersTest, OffersStaticPropertyOfNullReference)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdMethodDef instanceGetter = AddMethod(typeDef, pGetterMethodName, publicInstanceAccessorAttributes,
                                                 MethodSignature(sigCallConvInstance, 0));
    AddProperty(typeDef, pPropertyName, instanceGetter);
    const mdMethodDef staticGetter = AddMethod(typeDef, pLengthGetterMethodName, publicStaticAccessorAttributes,
                                               MethodSignature(sigCallConvDefault, 0));
    AddProperty(typeDef, pLengthPropertyName, staticGetter);
    MakeFunction(staticGetter);
    FakeWalkerValue *pPropertyValue = MakeValue(ELEMENT_TYPE_I4);
    GetStub().pCallFunctionValue = pPropertyValue;
    FakeWalkerValue *pValue = MakeTypedValue(pType);
    GetStub().dereferenceResults[pValue] = WalkerMembersStub::DereferenceResult{S_OK, true, nullptr};

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_TRUE(m_walked.at(0).isStatic);
    EXPECT_EQ(m_walked.at(0).name, "Length");
    EXPECT_EQ(m_walked.at(0).pValue, pPropertyValue);
    ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U);
    EXPECT_TRUE(GetStub().callFunctionRequests.at(0).argValues.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A failure of the static constructor call fails the getValue callback of the static field.
TEST_F(WalkerMembersTest, StaticFieldValueFailsWhenStaticConstructorFails)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->supportType2 = false;
    const mdFieldDef staticField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    GetStub().callStaticConstructorResult = E_FAIL;
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, E_FAIL);
    EXPECT_EQ(GetStub().callStaticConstructorRequests.size(), 1U);
    EXPECT_TRUE(pType->getStaticFieldValueRequests.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A failure to read the static field value fails the getValue callback of the field without a default value.
TEST_F(WalkerMembersTest, StaticFieldValueFailsWhenStaticFieldReadFails)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    pType->getStaticFieldValueResult = E_FAIL;
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_TRUE(GetStub().staticFieldDefaultRequests.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A static field value without a thread fails the value of the field before the frame is requested.
TEST_F(WalkerMembersTest, StaticFieldValueFailsWithoutThread)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef staticField = AddField(typeDef, pStaticFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(WalkWithThread(pValue, nullptr, FrameLevel(0)), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "staticField");
    EXPECT_EQ(m_walked.at(0).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_TRUE(GetStub().getFrameAtRequests.empty());
    EXPECT_TRUE(pType->getStaticFieldValueRequests.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A static property value without a thread fails the value of the property before the getter is called.
TEST_F(WalkerMembersTest, StaticPropertyValueFailsWithoutThread)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    const mdMethodDef getter = AddMethod(typeDef, pLengthGetterMethodName, publicStaticAccessorAttributes,
                                         MethodSignature(sigCallConvDefault, 0));
    AddProperty(typeDef, pLengthPropertyName, getter);
    MakeFunction(getter);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(WalkWithThread(pValue, nullptr, FrameLevel(0)), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Length");
    EXPECT_EQ(m_walked.at(0).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_TRUE(GetStub().callFunctionRequests.empty());
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A zero limit of the RootHidden walk disables the unwrapping of the static RootHidden fields as well.
TEST_F(WalkerMembersTest, WalkStaticMembersZeroRootHiddenWalkLimitDisablesUnwrapping)
{
    Config::Initialize({{"DNCDBG_ROOTHIDDEN_WALK_LIMIT", "0"}});
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    FakeWalkerType *pItemType = MakeClassType(pNumberTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef rootHiddenField = AddField(typeDef, pRootHiddenFieldName, publicStaticFieldAttributes);
    AddBrowsableAttribute(m_metaDataImport, rootHiddenField, browsableRootHidden);
    AddField(pItemType->pClass->token, pTitleFieldName, publicStaticFieldAttributes);
    pType->staticFieldValues[rootHiddenField] = MakeTypedValue(pItemType);

    ASSERT_EQ(WalkStatic(pType), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(pType->m_refCount, 1U);
    EXPECT_EQ(pItemType->m_refCount, 1U);
}

// A plain IL image of a PE32+ module is detected in the file layout as well.
TEST_F(WalkerMembersTest, PlainFilePe32PlusImageIsDetected)
{
    m_process.image = BuildFileModuleImage(pe32PlusMagic);
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    mdMethodDef cctorDef = mdMethodDefNil;
    const mdFieldDef staticField = AddStaticFieldAndConstructor(typeDef, pStaticFieldName, cctorDef);
    FakeFunction *pCctorFunction = MakeFunction(cctorDef);
    FakeCode cctorCode;
    pCctorFunction->pNativeCode = &cctorCode;
    pType->staticFieldValues[staticField] = MakeValue(ELEMENT_TYPE_I4);
    FakeWalkerValue *pValue = MakeTypedValue(pType);

    ASSERT_EQ(Walk(pValue), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_TRUE(GetStub().callStaticConstructorRequests.empty());
    EXPECT_TRUE(WasMemoryRead(m_process, moduleBaseAddress + cor20FileOffset));
    EXPECT_EQ(cctorCode.m_refCount, 1U);
    EXPECT_EQ(pValue->m_refCount, 1U);
}

// A compiler generated static field is hidden from the static walk, and the DisplaysHiddenMembers specifier shows
// it.
TEST_F(WalkerMembersTest, WalkStaticMembersSkipsCompilerGeneratedFieldUnlessHiddenRequested)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef hiddenField = AddField(typeDef, pHiddenFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    pType->staticFieldValues[hiddenField] = MakeValue(ELEMENT_TYPE_I4);

    ASSERT_EQ(WalkStatic(pType), S_OK);
    EXPECT_TRUE(m_walked.empty());

    ASSERT_EQ(WalkStatic(pType, FormatSpecifier::DisplaysHiddenMembers), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "<>k__BackingField");
}

// A static field marked with DebuggerBrowsableState.Never is hidden from the static walk, and the raw mode shows
// it.
TEST_F(WalkerMembersTest, WalkStaticMembersSkipsNeverBrowsableFieldUnlessRawMode)
{
    FakeWalkerType *pType = MakeClassType(pBookTypeName);
    const mdTypeDef typeDef = pType->pClass->token;
    pType->typeId.token1 = methodTableAddress;
    const mdFieldDef neverField = AddField(typeDef, pNeverFieldName, publicStaticFieldAttributes, ELEMENT_TYPE_I4);
    AddBrowsableAttribute(m_metaDataImport, neverField, browsableNever);
    pType->staticFieldValues[neverField] = MakeValue(ELEMENT_TYPE_I4);

    ASSERT_EQ(WalkStatic(pType), S_OK);
    EXPECT_TRUE(m_walked.empty());

    ASSERT_EQ(WalkStatic(pType, FormatSpecifier::DisplaysInRawMode), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "never");
}

} // unnamed namespace
