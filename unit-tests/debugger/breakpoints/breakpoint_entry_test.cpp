// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Entry breakpoints (src/debugger/breakpoints/breakpoint_entry.cpp): the lookup of the entry point token in the
// module file, the setup of the entry breakpoint of a module (including the state machine of an async Main method),
// the report of a hit of the entry breakpoint and the cleanup of the entry breakpoint state.
//
// The entry breakpoint layer reads the entry point token from the file of the module, which the tests write into a
// temporary directory (see breakpoint_entry_test_util.h), resolves the symbols of the module through the real debug
// info layer, which the doubles of the debuginfo test stub drive (see debuginfo_test_stub.h), and reads the type
// definitions and the methods of the module through MetadataTestUtil::FakeMetaDataImport. The activation, the
// comparison and the deactivation of the breakpoints are the calls of the breakpoint helpers, which the doubles of
// breakpoint_entry_test_stub.cpp serve.
//
// The entry breakpoint layer keeps the entry breakpoint in a process-wide state, so the fixture releases the entry
// breakpoint before and after every test, and the doubles of the tests start in their default state.

#include "config/config.h"
#include "debugger/breakpoints/breakpoint_entry.h"
#include "debuginfo/debuginfo.h"
#include "unit-tests/debugger/breakpoints/breakpoint_entry_test_util.h"
#include "unit-tests/debuginfo/debuginfo_test_stub.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include "unit-tests/utils/filesystem_test_util.h"
#include "utils/utf.h"
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace
{

namespace Config = DNCDbg::Config;
namespace DebugInfo = DNCDbg::DebugInfo;
namespace EntryBreakpoint = DNCDbg::EntryBreakpoint;

using DNCDbg::ToUtf16;
using DNCDbg::WSTRING;

using BreakpointEntryTestUtil::BreakpointHelpersStub;
using BreakpointEntryTestUtil::comDirectoryOffsetInOptionalHeaderPe32Plus;
using BreakpointEntryTestUtil::corHeaderEntryPointTokenOffset;
using BreakpointEntryTestUtil::corHeaderSize;
using BreakpointEntryTestUtil::dosLfanewOffset;
using BreakpointEntryTestUtil::EntryPointFileLayout;
using BreakpointEntryTestUtil::EntryPointImage;
using BreakpointEntryTestUtil::FakeBreakpoint;
using BreakpointEntryTestUtil::FakeFunctionBreakpoint;
using BreakpointEntryTestUtil::FakeModule;
using BreakpointEntryTestUtil::GetEntryPointFileLayout;
using BreakpointEntryTestUtil::MakeEntryPointImage;
using BreakpointEntryTestUtil::optionalHeaderSizePe32Plus;
using BreakpointEntryTestUtil::pe32PlusMagic;
using BreakpointEntryTestUtil::romImageMagic;
using BreakpointEntryTestUtil::testEntryPointToken;
using BreakpointEntryTestUtil::WriteValue;
using DebugInfoTestUtil::DebugInfoStub;
using MetadataTestUtil::FakeMetaDataImport;

// The module address, the PDB file and the module file name of the tests.
constexpr CORDB_ADDRESS testModAddress = DebugInfoTestUtil::firstModAddress;
constexpr const char *pTestPdbPath = "/pdbs/test.pdb";
constexpr const char *pTestModuleFileName = "App.dll";

// The IL offset of the first user code line of the async Main method of the tests.
constexpr uint32_t asyncUserCodeIlOffset = 5;

// The offset of the COM descriptor header within the raw data of the section of the tests: the section covers the
// header not at the start of its raw data.
constexpr uint32_t comHeaderOffsetInSectionData = 0x40;

// The entry point token of a module without an entry point: a library reports the zero token.
constexpr mdMethodDef libraryEntryPointToken = 0;

// The stack buffer of the metadata name reader holds 128 characters, so a state machine type name with this many
// extra characters is longer than the buffer and is read from a heap buffer.
constexpr size_t longStateMachineNameLength = 200;

// -----------------------------------------------------------------------------
// Helpers
// -----------------------------------------------------------------------------

// Returns the state of the doubles of the debug info layer, which report the IL offset of the first user code line
// of an async Main method.
[[nodiscard]] DebugInfoStub &GetDebugInfoStub()
{
    return DebugInfoTestUtil::GetStub();
}

// Returns the state of the doubles of the breakpoint helpers.
[[nodiscard]] BreakpointHelpersStub &GetBreakpointHelpersStub()
{
    return BreakpointEntryTestUtil::GetStub();
}

// The fixture of the entry breakpoint tests. The entry breakpoint layer, the debug info layer and the stub state are
// global, so every test starts and ends with that state cleared. The module of the tests is loaded from the file
// that the test writes into the directory of the fixture, so the entry point token lookup reads a real file.
class BreakpointEntryTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetDebugInfoStub() = DebugInfoStub{};
        Config::Initialize({});
        Config::SetStopAtEntry(true);
        DebugInfo::Initialize();
        // The entry breakpoint layer keeps the entry breakpoint in a process-wide state, so the entry breakpoint is
        // released before the doubles that own the breakpoints are reset.
        EntryBreakpoint::Cleanup();
        GetBreakpointHelpersStub() = BreakpointHelpersStub{};

        m_module.baseAddress = testModAddress;
        m_module.pMetaDataImport = &m_metaDataImport;
    }

    void TearDown() override
    {
        EntryBreakpoint::Cleanup();
        GetBreakpointHelpersStub() = BreakpointHelpersStub{};
        DebugInfo::Cleanup();
        GetDebugInfoStub() = DebugInfoStub{};
        Config::SetStopAtEntry(false);
        Config::Initialize({});
    }

  public:

    // Returns the path of the module file of the tests.
    [[nodiscard]] std::filesystem::path GetModuleFilePath() const
    {
        return m_testDir.Path() / pTestModuleFileName;
    }

    // Writes the bytes of `file` into the module file of the tests, and sets the path of the module to that file.
    void SetModuleFile(const std::vector<uint8_t> &file)
    {
        const std::filesystem::path filePath = GetModuleFilePath();
        std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char *>(file.data()), static_cast<std::streamsize>(file.size()));
        out.close();
        if (out.fail())
        {
            ADD_FAILURE() << "Failed to write the module file " << filePath.u8string();
        }

        m_module.name = ToUtf16(filePath.u8string());
    }

    // Reports the load of the module of the tests, whose file holds `file`, and returns the result of the module
    // load callback.
    [[nodiscard]] HRESULT LoadModule(const std::vector<uint8_t> &file)
    {
        SetModuleFile(file);
        return EntryBreakpoint::ManagedCallbackLoadModule(&m_module);
    }

    // Reports the load of the module of the tests whose entry point token is `entryPointToken`, and returns the
    // result of the module load callback.
    [[nodiscard]] HRESULT LoadModuleWithEntryPointToken(mdMethodDef entryPointToken)
    {
        EntryPointImage image;
        image.entryPointToken = entryPointToken;
        return LoadModule(MakeEntryPointImage(image));
    }

    // Loads the symbols of the module of the tests, so the entry breakpoint layer resolves the IL offset of the first
    // user code line of an async Main method through the debug info layer.
    void AddModuleSymbols()
    {
        DebugInfoTestUtil::AddLoadedModule(pTestPdbPath, {}, testModAddress);
    }

    // Adds the `Program` class with the entry method `entryMethodName` to the metadata of the module of the tests,
    // and returns the token of the method.
    mdMethodDef AddMainMethod(const WSTRING &entryMethodName)
    {
        const mdTypeDef mainClass = m_metaDataImport.AddTypeDef(W("Program"));
        return m_metaDataImport.AddMethodDef(mainClass, entryMethodName);
    }

    // Adds the type definitions and the methods of an async Main method to the metadata of the module of the tests:
    // the `Program` class with the `<Main>` entry method, and the compiler-generated state machine
    // `Program.<Main>d__0` nested in the class, with the `MoveNext` method that holds the user code of `Main`.
    // Returns the token of the entry method; `moveNextToken` receives the token of the `MoveNext` method.
    mdMethodDef AddAsyncMain(mdMethodDef &moveNextToken)
    {
        const mdTypeDef mainClass = m_metaDataImport.AddTypeDef(W("Program"));
        const mdMethodDef entryPointToken = m_metaDataImport.AddMethodDef(mainClass, W("<Main>"));
        const mdTypeDef stateMachine = m_metaDataImport.AddNestedTypeDef(W("<Main>d__0"), mainClass);
        moveNextToken = m_metaDataImport.AddMethodDef(stateMachine, W("MoveNext"));
        return entryPointToken;
    }

    // Returns the activation requests of the entry breakpoint layer to the breakpoint helpers, in call order.
    [[nodiscard]] const std::vector<BreakpointHelpersStub::ActivationRequest> &GetActivateRequests() const
    {
        return GetBreakpointHelpersStub().activateRequests;
    }

    // Checks that the entry breakpoint layer activated the entry breakpoint of `methodToken` at `ilOffset` in the
    // module of the tests, and that it requested no other breakpoint.
    void ExpectActivatedEntryPoint(mdMethodDef methodToken, uint32_t ilOffset)
    {
        const std::vector<BreakpointHelpersStub::ActivationRequest> &requests = GetActivateRequests();
        ASSERT_EQ(requests.size(), 1U);
        EXPECT_EQ(requests.at(0).modAddress, testModAddress);
        EXPECT_EQ(requests.at(0).methodToken, methodToken);
        EXPECT_EQ(requests.at(0).ilOffset, ilOffset);
        EXPECT_EQ(requests.at(0).pModule, &m_module);
    }

    // Checks that the entry breakpoint layer requested no activation of a breakpoint.
    void ExpectNoEntryBreakpoint()
    {
        EXPECT_TRUE(GetActivateRequests().empty());
    }

    // The directory of the module file of the tests. The directory is removed with the file when the test ends.
    FileSystemTestUtil::TestDirectory m_testDir;

    // The metadata of the module of the tests, reported by the metadata import interface of the module.
    FakeMetaDataImport m_metaDataImport;

    // The module of the tests.
    FakeModule m_module;

    // The breakpoint that is not a function breakpoint, and the function breakpoint that the entry breakpoint layer
    // did not activate.
    FakeBreakpoint m_breakpoint;
    FakeFunctionBreakpoint m_otherBreakpoint;
};

// -----------------------------------------------------------------------------
// Entry point token lookup
// -----------------------------------------------------------------------------

// A PE32 module reports the entry point token of the COM descriptor header, so the entry breakpoint is activated at
// the entry point method of the module, at the IL offset zero.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointOfPe32Module)
{
    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_OK);

    ExpectActivatedEntryPoint(testEntryPointToken, 0);

    // The entry breakpoint layer keeps a reference to the entry breakpoint, and the helpers double keeps one, the
    // way the registry of the real implementation shares the breakpoint.
    ASSERT_EQ(GetBreakpointHelpersStub().activatedBreakpoints.size(), 1U);
    EXPECT_EQ(GetBreakpointHelpersStub().activatedBreakpoints.back().m_refCount, 2U);
}

// A PE32+ module reports the entry point token of the COM descriptor header through the PE32+ layout of the
// optional header, so the entry breakpoint is activated at the entry point method of the module.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointOfPe32PlusModule)
{
    EntryPointImage image;
    image.optionalHeaderMagic = pe32PlusMagic;

    ASSERT_EQ(LoadModule(MakeEntryPointImage(image)), S_OK);
    ExpectActivatedEntryPoint(image.entryPointToken, 0);
}

// The section maps the RVA of the COM descriptor header to the raw data of the file, so a header that does not
// start at the raw data of the section is found at its offset within the raw data.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointOfComHeaderInsideSectionData)
{
    EntryPointImage image;
    image.corHeaderRva = image.sectionVirtualAddress + comHeaderOffsetInSectionData;

    ASSERT_EQ(LoadModule(MakeEntryPointImage(image)), S_OK);
    ExpectActivatedEntryPoint(image.entryPointToken, 0);
}

// A module file has several sections, so the entry point token lookup skips the sections that do not cover the RVA
// of the COM descriptor header and finds the header in the section that does.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointOfComHeaderAfterOtherSections)
{
    EntryPointImage image;
    image.numberOfSections = 3;

    ASSERT_EQ(LoadModule(MakeEntryPointImage(image)), S_OK);
    ExpectActivatedEntryPoint(image.entryPointToken, 0);
}

// A module without an entry point (a library) reports the zero token, so the module load reports no entry
// breakpoint.
TEST_F(BreakpointEntryTest, ReportsModuleWithoutEntryPoint)
{
    ASSERT_EQ(LoadModuleWithEntryPointToken(libraryEntryPointToken), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// The COM descriptor header reports the entry point as a metadata token, and only a method token can be the entry
// point of a module, so a token of another table cannot be the entry point.
TEST_F(BreakpointEntryTest, RejectsEntryPointThatIsNotMethodToken)
{
    constexpr auto fieldToken = static_cast<mdMethodDef>(TokenFromRid(1, mdtFieldDef));

    ASSERT_EQ(LoadModuleWithEntryPointToken(fieldToken), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// The nil method token is not a method of the module, so the module load reports no entry breakpoint.
TEST_F(BreakpointEntryTest, RejectsNilEntryPointToken)
{
    ASSERT_EQ(LoadModuleWithEntryPointToken(mdMethodDefNil), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// The entry breakpoint layer opens the file whose path the module reports, so a module whose file the test has not
// written reports no entry breakpoint.
TEST_F(BreakpointEntryTest, ReportsModuleWithoutFile)
{
    m_module.name = ToUtf16(GetModuleFilePath().u8string());

    EXPECT_EQ(EntryBreakpoint::ManagedCallbackLoadModule(&m_module), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// A module whose name cannot be read has no file to open, so the module load reports no entry breakpoint.
TEST_F(BreakpointEntryTest, ReportsModuleWithoutPath)
{
    m_module.getNameResult = E_FAIL;

    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// A module without a name has no file to open, so the module load reports no entry breakpoint.
TEST_F(BreakpointEntryTest, ReportsModuleWithoutName)
{
    EXPECT_EQ(EntryBreakpoint::ManagedCallbackLoadModule(&m_module), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// A file that is shorter than the DOS header has no NT headers address, so the entry point token lookup reports no
// entry point.
TEST_F(BreakpointEntryTest, ReportsFileShorterThanDosHeader)
{
    std::vector<uint8_t> file = MakeEntryPointImage(EntryPointImage{});
    ASSERT_GT(file.size(), dosLfanewOffset);
    file.resize(dosLfanewOffset);

    ASSERT_EQ(LoadModule(file), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// A negative address of the NT headers is not a file offset, so the entry point token lookup rejects the file before
// it uses the address.
TEST_F(BreakpointEntryTest, RejectsNegativeNtHeadersAddress)
{
    const EntryPointImage image;
    std::vector<uint8_t> file = MakeEntryPointImage(image);
    WriteValue<int32_t>(file, dosLfanewOffset, -static_cast<int32_t>(image.ntHeadersAddress));

    ASSERT_EQ(LoadModule(file), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// A file that ends with the file header has no optional header, so the entry point token lookup reports no entry
// point.
TEST_F(BreakpointEntryTest, ReportsFileWithoutOptionalHeaderMagic)
{
    const EntryPointImage image;
    const EntryPointFileLayout layout = GetEntryPointFileLayout(image);
    std::vector<uint8_t> file = MakeEntryPointImage(image);
    file.resize(layout.optionalHeaderOffset);

    ASSERT_EQ(LoadModule(file), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// A file that ends before the COM descriptor directory entry reports no entry point.
TEST_F(BreakpointEntryTest, ReportsTruncatedComDescriptorDirectory)
{
    const EntryPointImage image;
    const EntryPointFileLayout layout = GetEntryPointFileLayout(image);
    std::vector<uint8_t> file = MakeEntryPointImage(image);
    file.resize(layout.comDirectoryOffset);

    ASSERT_EQ(LoadModule(file), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// The COM descriptor directory entry is a part of the optional header, so an optional header that ends before the
// entry reports no entry point.
TEST_F(BreakpointEntryTest, RejectsOptionalHeaderWithoutComDescriptorDirectory)
{
    EntryPointImage image;
    const EntryPointFileLayout layout = GetEntryPointFileLayout(image);
    image.sizeOfOptionalHeader = static_cast<uint16_t>((layout.comDirectoryOffset - layout.optionalHeaderOffset) - 1U);

    ASSERT_EQ(LoadModule(MakeEntryPointImage(image)), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// An optional header that ends inside the COM descriptor directory entry has no room for the RVA of the COM
// descriptor header, so the module reports no entry point.
TEST_F(BreakpointEntryTest, RejectsComDescriptorDirectoryWithoutRva)
{
    EntryPointImage image;
    const EntryPointFileLayout layout = GetEntryPointFileLayout(image);
    const size_t comDirectoryOffsetInOptionalHeader = layout.comDirectoryOffset - layout.optionalHeaderOffset;
    image.sizeOfOptionalHeader = static_cast<uint16_t>((comDirectoryOffsetInOptionalHeader + sizeof(uint32_t)) - 1U);

    ASSERT_EQ(LoadModule(MakeEntryPointImage(image)), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// A file without sections has no section that maps the RVA of the COM descriptor header to the file, so the module
// reports no entry point.
TEST_F(BreakpointEntryTest, ReportsModuleWithoutSections)
{
    EntryPointImage image;
    image.numberOfSections = 0;

    ASSERT_EQ(LoadModule(MakeEntryPointImage(image)), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// A file that ends inside the section table has no section that describes the file, so the module reports no entry
// point.
TEST_F(BreakpointEntryTest, ReportsTruncatedSectionTable)
{
    const EntryPointImage image;
    const EntryPointFileLayout layout = GetEntryPointFileLayout(image);
    std::vector<uint8_t> file = MakeEntryPointImage(image);
    file.resize(layout.sectionTableOffset + 1U);

    ASSERT_EQ(LoadModule(file), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// A module without a COM descriptor (for example, a native module) has a COM descriptor directory entry that points
// to no header, so the module reports no entry point.
TEST_F(BreakpointEntryTest, ReportsModuleWithoutComDescriptor)
{
    EntryPointImage image;
    image.corHeaderRva = 0;

    ASSERT_EQ(LoadModule(MakeEntryPointImage(image)), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// The COM descriptor header is addressed by the RVA within a section, so a header whose RVA precedes the section is
// not found.
TEST_F(BreakpointEntryTest, RejectsComDescriptorHeaderBeforeSection)
{
    EntryPointImage image;
    image.corHeaderRva = image.sectionVirtualAddress - 1U;

    ASSERT_EQ(LoadModule(MakeEntryPointImage(image)), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// A section maps the raw data of the file up to the size of the raw data only, so a COM descriptor header whose RVA
// is beyond the raw data of the section is not found, even when the file holds the header after the section.
TEST_F(BreakpointEntryTest, RejectsComDescriptorHeaderAfterSectionData)
{
    EntryPointImage image;
    image.corHeaderRva = image.sectionVirtualAddress + image.sectionRawDataSize;
    std::vector<uint8_t> file = MakeEntryPointImage(image);

    // The file holds a COM descriptor header with a valid entry point token after the raw data of the section, which
    // the section does not cover, so only the check of the section raw data size keeps the lookup from reading it.
    const size_t corHeaderOffset = static_cast<size_t>(image.sectionRawDataOffset) + image.sectionRawDataSize;
    file.resize(corHeaderOffset + corHeaderSize);
    WriteValue<uint32_t>(file, corHeaderOffset + corHeaderEntryPointTokenOffset,
                         static_cast<uint32_t>(testEntryPointToken));

    ASSERT_EQ(LoadModule(file), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// A file that ends inside the COM descriptor header reports no entry point.
TEST_F(BreakpointEntryTest, ReportsTruncatedComDescriptorHeader)
{
    const EntryPointImage image;
    const EntryPointFileLayout layout = GetEntryPointFileLayout(image);
    std::vector<uint8_t> file = MakeEntryPointImage(image);
    file.resize(layout.corHeaderOffset + 1U);

    ASSERT_EQ(LoadModule(file), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// A native entry point of a module is an RVA of native code, not a token of the metadata, so the module reports no
// entry point token.
TEST_F(BreakpointEntryTest, RejectsNativeEntryPoint)
{
    EntryPointImage image;
    image.corFlags = COMIMAGE_FLAGS_NATIVE_ENTRYPOINT;

    ASSERT_EQ(LoadModule(MakeEntryPointImage(image)), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// An optional header of an unknown format places the data directories at an offset that the lookup does not know.
// The module reports no entry point token, even when the file holds a COM descriptor directory entry of the PE32+
// layout that points to a valid COM descriptor header.
TEST_F(BreakpointEntryTest, RejectsOptionalHeaderOfUnknownFormat)
{
    EntryPointImage image;
    image.optionalHeaderMagic = romImageMagic;
    // The optional header is large enough for the COM descriptor directory entry of the PE32+ layout, so the lookup
    // would accept the file if it treated the unknown format as PE32+.
    image.sizeOfOptionalHeader = optionalHeaderSizePe32Plus;
    std::vector<uint8_t> file = MakeEntryPointImage(image);

    // The PE32+ layout places the COM descriptor directory entry after the entry of the PE32 layout, so the file
    // reports the RVA of the COM descriptor header there as well.
    const EntryPointFileLayout layout = GetEntryPointFileLayout(image);
    WriteValue<uint32_t>(file, layout.optionalHeaderOffset + comDirectoryOffsetInOptionalHeaderPe32Plus,
                         image.corHeaderRva);

    ASSERT_EQ(LoadModule(file), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// -----------------------------------------------------------------------------
// Module load
// -----------------------------------------------------------------------------

// The option that stops the debugger at the entry point is disabled, so the module load reports no entry breakpoint.
TEST_F(BreakpointEntryTest, ReportsModuleLoadWithoutStopAtEntry)
{
    Config::SetStopAtEntry(false);

    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_FALSE);
    ExpectNoEntryBreakpoint();
}

// The entry breakpoint layer sets the entry breakpoint of the first module with an entry point only, so a module
// that is loaded after the entry breakpoint is set reports no entry breakpoint.
TEST_F(BreakpointEntryTest, ReportsSecondModuleLoadWithoutEntryBreakpoint)
{
    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_OK);

    EXPECT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_FALSE);
    ExpectActivatedEntryPoint(testEntryPointToken, 0);
}

// A module without an entry point sets no entry breakpoint, so a module that is loaded after the library sets the
// entry breakpoint of the module.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointOfModuleAfterLibrary)
{
    ASSERT_EQ(LoadModuleWithEntryPointToken(libraryEntryPointToken), S_FALSE);

    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_OK);
    ExpectActivatedEntryPoint(testEntryPointToken, 0);
}

// A module whose base address cannot be read fails the module load, and the entry breakpoint is not set.
TEST_F(BreakpointEntryTest, ReportsModuleWithoutBaseAddress)
{
    m_module.getBaseAddressResult = E_FAIL;

    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), E_FAIL);
    ExpectNoEntryBreakpoint();
}

// A module whose entry breakpoint cannot be activated fails the module load, and the entry breakpoint stays unset,
// so the next module load activates it.
TEST_F(BreakpointEntryTest, ReportsModuleWhoseEntryBreakpointCannotBeActivated)
{
    GetBreakpointHelpersStub().activateResult = E_FAIL;

    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), E_FAIL);
    EXPECT_EQ(GetActivateRequests().size(), 1U);

    GetBreakpointHelpersStub().activateResult = S_OK;
    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_OK);
    const std::vector<BreakpointHelpersStub::ActivationRequest> &requests = GetActivateRequests();
    ASSERT_EQ(requests.size(), 2U);
    EXPECT_EQ(requests.at(1).methodToken, testEntryPointToken);
    EXPECT_EQ(requests.at(1).ilOffset, 0U);
}

// -----------------------------------------------------------------------------
// Async Main method
// -----------------------------------------------------------------------------

// The entry point of an async Main method is the compiler-generated `<Main>` method, which starts the state machine
// of the method, so the entry breakpoint is activated in the `MoveNext` method of the state machine, at the first
// line of user code.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointOfAsyncMainMethod)
{
    AddModuleSymbols();
    GetDebugInfoStub().nextUserCodeIlOffset = asyncUserCodeIlOffset;

    mdMethodDef moveNextToken = mdMethodDefNil;
    const mdMethodDef entryPointToken = AddAsyncMain(moveNextToken);

    ASSERT_EQ(LoadModuleWithEntryPointToken(entryPointToken), S_OK);
    ExpectActivatedEntryPoint(moveNextToken, asyncUserCodeIlOffset);

    // The layer resolves the first line of user code of the `MoveNext` method from the IL offset zero.
    const std::vector<DebugInfoStub::MethodRequest> &ilOffsetRequests =
        GetDebugInfoStub().getNextUserCodeILOffsetRequests;
    ASSERT_EQ(ilOffsetRequests.size(), 1U);
    EXPECT_EQ(ilOffsetRequests.at(0).methodToken, moveNextToken);
    EXPECT_EQ(ilOffsetRequests.at(0).ilOffset, 0U);
}

// The name of the state machine type does not fit the stack buffer of the metadata name reader, so the entry
// breakpoint layer reads the name from a heap buffer.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointOfAsyncMainMethodWithLongTypeName)
{
    AddModuleSymbols();
    GetDebugInfoStub().nextUserCodeIlOffset = asyncUserCodeIlOffset;

    const mdTypeDef mainClass = m_metaDataImport.AddTypeDef(W("Program"));
    const mdMethodDef entryPointToken = m_metaDataImport.AddMethodDef(mainClass, W("<Main>"));
    WSTRING stateMachineName = W("<Main>d__");
    stateMachineName.append(longStateMachineNameLength, W('0'));
    const mdTypeDef stateMachine = m_metaDataImport.AddNestedTypeDef(stateMachineName, mainClass);
    const mdMethodDef moveNextToken = m_metaDataImport.AddMethodDef(stateMachine, W("MoveNext"));

    ASSERT_EQ(LoadModuleWithEntryPointToken(entryPointToken), S_OK);
    ExpectActivatedEntryPoint(moveNextToken, asyncUserCodeIlOffset);
}

// The entry method of a synchronous Main method holds the user code itself, so the entry breakpoint is activated in
// the entry method and the layer does not enumerate the type definitions of the module.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointOfMainMethod)
{
    const mdMethodDef mainToken = AddMainMethod(W("Main"));

    ASSERT_EQ(LoadModuleWithEntryPointToken(mainToken), S_OK);
    ExpectActivatedEntryPoint(mainToken, 0);
    EXPECT_TRUE(m_metaDataImport.requestedEnumBatchSizes.empty());
}

// The state machine of an async Main method has a `MoveNext` method, so a nested type of the entry method class
// without that method is not the state machine, and the entry breakpoint uses the entry method.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointWhenStateMachineHasNoMoveNext)
{
    AddModuleSymbols();
    GetDebugInfoStub().nextUserCodeIlOffset = asyncUserCodeIlOffset;

    const mdTypeDef mainClass = m_metaDataImport.AddTypeDef(W("Program"));
    const mdMethodDef entryPointToken = m_metaDataImport.AddMethodDef(mainClass, W("<Main>"));
    m_metaDataImport.AddNestedTypeDef(W("<Main>d__0"), mainClass);

    ASSERT_EQ(LoadModuleWithEntryPointToken(entryPointToken), S_OK);
    ExpectActivatedEntryPoint(entryPointToken, 0);
    EXPECT_TRUE(GetDebugInfoStub().getNextUserCodeILOffsetRequests.empty());
}

// The state machine of an async Main method is nested in the class of the entry method, so a nested type with the
// state machine name that is nested in another class is not the state machine, and the entry breakpoint uses the
// entry method.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointWhenStateMachineIsNestedInOtherClass)
{
    AddModuleSymbols();
    GetDebugInfoStub().nextUserCodeIlOffset = asyncUserCodeIlOffset;

    const mdTypeDef mainClass = m_metaDataImport.AddTypeDef(W("Program"));
    const mdMethodDef entryPointToken = m_metaDataImport.AddMethodDef(mainClass, W("<Main>"));
    const mdTypeDef otherClass = m_metaDataImport.AddTypeDef(W("Other"));
    const mdTypeDef stateMachine = m_metaDataImport.AddNestedTypeDef(W("<Main>d__0"), otherClass);
    m_metaDataImport.AddMethodDef(stateMachine, W("MoveNext"));

    ASSERT_EQ(LoadModuleWithEntryPointToken(entryPointToken), S_OK);
    ExpectActivatedEntryPoint(entryPointToken, 0);
}

// The compiler names the state machine type of an async Main method with the `<Main>d__` prefix, so a nested type
// of the entry method class with another name is not the state machine, and the entry breakpoint uses the entry
// method.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointWhenNestedTypeIsNotStateMachine)
{
    AddModuleSymbols();
    GetDebugInfoStub().nextUserCodeIlOffset = asyncUserCodeIlOffset;

    const mdTypeDef mainClass = m_metaDataImport.AddTypeDef(W("Program"));
    const mdMethodDef entryPointToken = m_metaDataImport.AddMethodDef(mainClass, W("<Main>"));
    const mdTypeDef nestedClass = m_metaDataImport.AddNestedTypeDef(W("Helper"), mainClass);
    m_metaDataImport.AddMethodDef(nestedClass, W("MoveNext"));

    ASSERT_EQ(LoadModuleWithEntryPointToken(entryPointToken), S_OK);
    ExpectActivatedEntryPoint(entryPointToken, 0);
}

// A nested type of the entry method class that starts with the state machine prefix but has no `MoveNext` method is
// not the state machine, so the entry breakpoint layer continues the type definition enumeration and finds the
// state machine that follows.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointOfStateMachineThatFollowsAnotherNestedType)
{
    AddModuleSymbols();
    GetDebugInfoStub().nextUserCodeIlOffset = asyncUserCodeIlOffset;

    const mdTypeDef mainClass = m_metaDataImport.AddTypeDef(W("Program"));
    const mdMethodDef entryPointToken = m_metaDataImport.AddMethodDef(mainClass, W("<Main>"));
    m_metaDataImport.AddNestedTypeDef(W("<Main>d__0"), mainClass);
    const mdTypeDef stateMachine = m_metaDataImport.AddNestedTypeDef(W("<Main>d__1"), mainClass);
    const mdMethodDef moveNextToken = m_metaDataImport.AddMethodDef(stateMachine, W("MoveNext"));

    ASSERT_EQ(LoadModuleWithEntryPointToken(entryPointToken), S_OK);
    ExpectActivatedEntryPoint(moveNextToken, asyncUserCodeIlOffset);
}

// The entry breakpoint layer stops the type definition enumeration at the first state machine of the module, so the
// entry breakpoint of a second state machine of the module is not requested.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointOfFirstStateMachine)
{
    AddModuleSymbols();
    GetDebugInfoStub().nextUserCodeIlOffset = asyncUserCodeIlOffset;

    const mdTypeDef mainClass = m_metaDataImport.AddTypeDef(W("Program"));
    const mdMethodDef entryPointToken = m_metaDataImport.AddMethodDef(mainClass, W("<Main>"));
    const mdTypeDef firstStateMachine = m_metaDataImport.AddNestedTypeDef(W("<Main>d__0"), mainClass);
    const mdMethodDef firstMoveNextToken = m_metaDataImport.AddMethodDef(firstStateMachine, W("MoveNext"));
    const mdTypeDef secondStateMachine = m_metaDataImport.AddNestedTypeDef(W("<Main>d__1"), mainClass);
    m_metaDataImport.AddMethodDef(secondStateMachine, W("MoveNext"));

    ASSERT_EQ(LoadModuleWithEntryPointToken(entryPointToken), S_OK);
    ExpectActivatedEntryPoint(firstMoveNextToken, asyncUserCodeIlOffset);
}

// A module that has no metadata import interface leaves the entry method as the entry point, at the IL offset zero.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointWhenMetaDataInterfaceIsNotAvailable)
{
    m_module.getMetaDataInterfaceResult = E_FAIL;

    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_OK);
    ExpectActivatedEntryPoint(testEntryPointToken, 0);
}

// A module whose metadata does not describe the entry method leaves the entry method as the entry point, at the IL
// offset zero, so the async Main method is not detected.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointWhenEntryMethodIsNotInMetadata)
{
    AddModuleSymbols();
    GetDebugInfoStub().nextUserCodeIlOffset = asyncUserCodeIlOffset;

    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_OK);
    ExpectActivatedEntryPoint(testEntryPointToken, 0);
    EXPECT_TRUE(GetDebugInfoStub().getNextUserCodeILOffsetRequests.empty());
}

// A state machine type whose name cannot be read is not a state machine of the entry method, so the entry breakpoint
// layer stops the type definition enumeration and keeps the entry method as the entry point.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointWhenStateMachineTypeNameCannotBeRead)
{
    AddModuleSymbols();
    GetDebugInfoStub().nextUserCodeIlOffset = asyncUserCodeIlOffset;

    mdMethodDef moveNextToken = mdMethodDefNil;
    const mdMethodDef entryPointToken = AddAsyncMain(moveNextToken);
    m_metaDataImport.getTypeDefPropsResult = E_FAIL;

    ASSERT_EQ(LoadModuleWithEntryPointToken(entryPointToken), S_OK);
    ExpectActivatedEntryPoint(entryPointToken, 0);
    EXPECT_TRUE(GetDebugInfoStub().getNextUserCodeILOffsetRequests.empty());
}

// A nested type whose enclosing type cannot be read is not a state machine of the entry method class, so the entry
// breakpoint layer keeps the entry method as the entry point.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointWhenEnclosingTypeCannotBeRead)
{
    AddModuleSymbols();
    GetDebugInfoStub().nextUserCodeIlOffset = asyncUserCodeIlOffset;

    mdMethodDef moveNextToken = mdMethodDefNil;
    const mdMethodDef entryPointToken = AddAsyncMain(moveNextToken);
    m_metaDataImport.getNestedClassPropsResult = E_FAIL;

    ASSERT_EQ(LoadModuleWithEntryPointToken(entryPointToken), S_OK);
    ExpectActivatedEntryPoint(entryPointToken, 0);
    EXPECT_TRUE(GetDebugInfoStub().getNextUserCodeILOffsetRequests.empty());
}

// A failed type definition enumeration keeps the entry method as the entry point of the module.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointWhenTypeDefEnumerationFails)
{
    AddModuleSymbols();
    GetDebugInfoStub().nextUserCodeIlOffset = asyncUserCodeIlOffset;

    mdMethodDef moveNextToken = mdMethodDefNil;
    const mdMethodDef entryPointToken = AddAsyncMain(moveNextToken);
    m_metaDataImport.enumTypeDefsResult = E_FAIL;

    ASSERT_EQ(LoadModuleWithEntryPointToken(entryPointToken), S_OK);
    ExpectActivatedEntryPoint(entryPointToken, 0);
    EXPECT_TRUE(GetDebugInfoStub().getNextUserCodeILOffsetRequests.empty());
}

// A failed enumeration of the `MoveNext` method keeps the entry method as the entry point of the module.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointWhenMoveNextEnumerationFails)
{
    AddModuleSymbols();
    GetDebugInfoStub().nextUserCodeIlOffset = asyncUserCodeIlOffset;

    mdMethodDef moveNextToken = mdMethodDefNil;
    const mdMethodDef entryPointToken = AddAsyncMain(moveNextToken);
    m_metaDataImport.enumMethodsWithNameResult = E_FAIL;

    ASSERT_EQ(LoadModuleWithEntryPointToken(entryPointToken), S_OK);
    ExpectActivatedEntryPoint(entryPointToken, 0);
    EXPECT_TRUE(GetDebugInfoStub().getNextUserCodeILOffsetRequests.empty());
}

// The first user code line of an async method is resolved from the symbols of the module, so a failed lookup keeps
// the entry method as the entry point of the module, at the IL offset zero.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointWhenNextUserCodeIlOffsetFails)
{
    AddModuleSymbols();
    GetDebugInfoStub().getNextUserCodeILOffsetResult = E_FAIL;

    mdMethodDef moveNextToken = mdMethodDefNil;
    const mdMethodDef entryPointToken = AddAsyncMain(moveNextToken);

    ASSERT_EQ(LoadModuleWithEntryPointToken(entryPointToken), S_OK);
    ExpectActivatedEntryPoint(entryPointToken, 0);

    const std::vector<DebugInfoStub::MethodRequest> &ilOffsetRequests =
        GetDebugInfoStub().getNextUserCodeILOffsetRequests;
    ASSERT_EQ(ilOffsetRequests.size(), 1U);
    EXPECT_EQ(ilOffsetRequests.at(0).methodToken, moveNextToken);
}

// A module without symbols has no PDB that describes the first user code line of an async method, so the entry
// method stays the entry point of the module.
TEST_F(BreakpointEntryTest, LoadsEntryPointBreakpointOfAsyncMainMethodWithoutSymbols)
{
    mdMethodDef moveNextToken = mdMethodDefNil;
    const mdMethodDef entryPointToken = AddAsyncMain(moveNextToken);

    ASSERT_EQ(LoadModuleWithEntryPointToken(entryPointToken), S_OK);
    ExpectActivatedEntryPoint(entryPointToken, 0);
    EXPECT_TRUE(GetDebugInfoStub().getNextUserCodeILOffsetRequests.empty());
}

// -----------------------------------------------------------------------------
// Entry breakpoint hit
// -----------------------------------------------------------------------------

// A hit of the entry breakpoint reports the entry breakpoint as hit, and the entry breakpoint is deactivated and
// released, so a repeated hit reports no entry breakpoint.
TEST_F(BreakpointEntryTest, ReportsHitOfEntryBreakpoint)
{
    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_OK);
    ASSERT_EQ(GetBreakpointHelpersStub().activatedBreakpoints.size(), 1U);
    FakeFunctionBreakpoint &entryBreakpoint = GetBreakpointHelpersStub().activatedBreakpoints.back();

    EXPECT_EQ(EntryBreakpoint::CheckBreakpointHit(&entryBreakpoint), S_OK);

    // The hit deactivates the entry breakpoint: the layer passed the entry breakpoint to the helpers, and released
    // its reference to the breakpoint.
    const std::vector<ICorDebugFunctionBreakpoint *> &deactivateRequests =
        GetBreakpointHelpersStub().deactivateRequests;
    ASSERT_EQ(deactivateRequests.size(), 1U);
    EXPECT_EQ(deactivateRequests.at(0), &entryBreakpoint);
    EXPECT_EQ(entryBreakpoint.m_refCount, 1U);

    // The entry breakpoint is released, so a repeated hit of the breakpoint reports no entry breakpoint without the
    // comparison of the breakpoints.
    const size_t compareRequestCount = GetBreakpointHelpersStub().compareRequests.size();
    EXPECT_EQ(EntryBreakpoint::CheckBreakpointHit(&entryBreakpoint), S_FALSE);
    EXPECT_EQ(GetBreakpointHelpersStub().compareRequests.size(), compareRequestCount);
}

// The comparison of the breakpoints reports the breakpoint of the hit as another breakpoint, so the hit is not the
// hit of the entry breakpoint and the entry breakpoint stays active.
TEST_F(BreakpointEntryTest, ReportsNoHitOfOtherBreakpoint)
{
    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_OK);
    ASSERT_EQ(GetBreakpointHelpersStub().activatedBreakpoints.size(), 1U);
    FakeFunctionBreakpoint &entryBreakpoint = GetBreakpointHelpersStub().activatedBreakpoints.back();

    EXPECT_EQ(EntryBreakpoint::CheckBreakpointHit(&m_otherBreakpoint), S_FALSE);

    const std::vector<BreakpointHelpersStub::ComparisonRequest> &compareRequests =
        GetBreakpointHelpersStub().compareRequests;
    ASSERT_EQ(compareRequests.size(), 1U);
    EXPECT_EQ(compareRequests.at(0).pBreakpoint1, &m_otherBreakpoint);
    EXPECT_EQ(compareRequests.at(0).pBreakpoint2, &entryBreakpoint);
    EXPECT_TRUE(GetBreakpointHelpersStub().deactivateRequests.empty());

    // The entry breakpoint stays active, so the hit of the entry breakpoint is reported.
    EXPECT_EQ(EntryBreakpoint::CheckBreakpointHit(&entryBreakpoint), S_OK);
}

// A breakpoint that is not a function breakpoint cannot be the entry breakpoint, so the layer rejects the hit with
// the error of the interface query.
TEST_F(BreakpointEntryTest, ReportsNoHitOfBreakpointThatIsNotFunctionBreakpoint)
{
    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_OK);

    EXPECT_EQ(EntryBreakpoint::CheckBreakpointHit(&m_breakpoint), E_NOINTERFACE);
    EXPECT_TRUE(GetBreakpointHelpersStub().compareRequests.empty());
    EXPECT_TRUE(GetBreakpointHelpersStub().deactivateRequests.empty());
}

// A failed comparison rejects the hit with the error of the comparison, and the entry breakpoint stays active.
TEST_F(BreakpointEntryTest, ReportsFailedComparisonOfBreakpoints)
{
    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_OK);
    ASSERT_EQ(GetBreakpointHelpersStub().activatedBreakpoints.size(), 1U);
    FakeFunctionBreakpoint &entryBreakpoint = GetBreakpointHelpersStub().activatedBreakpoints.back();

    GetBreakpointHelpersStub().compareResult = E_FAIL;

    EXPECT_EQ(EntryBreakpoint::CheckBreakpointHit(&entryBreakpoint), E_FAIL);
    EXPECT_TRUE(GetBreakpointHelpersStub().deactivateRequests.empty());

    GetBreakpointHelpersStub().compareResult = S_OK;
    EXPECT_EQ(EntryBreakpoint::CheckBreakpointHit(&entryBreakpoint), S_OK);
}

// A failed deactivation does not change the reported hit: the layer reports the hit of the entry breakpoint even
// when the breakpoint cannot be deactivated, and the entry breakpoint stays in the state, so a repeated hit retries
// the deactivation.
TEST_F(BreakpointEntryTest, ReportsHitWhenDeactivationFails)
{
    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_OK);
    ASSERT_EQ(GetBreakpointHelpersStub().activatedBreakpoints.size(), 1U);
    FakeFunctionBreakpoint &entryBreakpoint = GetBreakpointHelpersStub().activatedBreakpoints.back();

    GetBreakpointHelpersStub().deactivateResult = E_FAIL;

    EXPECT_EQ(EntryBreakpoint::CheckBreakpointHit(&entryBreakpoint), S_OK);
    ASSERT_EQ(GetBreakpointHelpersStub().deactivateRequests.size(), 1U);

    // The failed deactivation released no reference, so the layer keeps the entry breakpoint and the next hit of
    // the entry breakpoint retries the deactivation.
    EXPECT_EQ(entryBreakpoint.m_refCount, 2U);

    GetBreakpointHelpersStub().deactivateResult = S_OK;
    EXPECT_EQ(EntryBreakpoint::CheckBreakpointHit(&entryBreakpoint), S_OK);
    ASSERT_EQ(GetBreakpointHelpersStub().deactivateRequests.size(), 2U);
    EXPECT_EQ(entryBreakpoint.m_refCount, 1U);
}

// The option that stops the debugger at the entry point is disabled, so a breakpoint hit reports no entry
// breakpoint without the comparison of the breakpoints.
TEST_F(BreakpointEntryTest, ReportsNoHitWithoutStopAtEntry)
{
    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_OK);
    ASSERT_EQ(GetBreakpointHelpersStub().activatedBreakpoints.size(), 1U);
    FakeFunctionBreakpoint &entryBreakpoint = GetBreakpointHelpersStub().activatedBreakpoints.back();

    Config::SetStopAtEntry(false);

    EXPECT_EQ(EntryBreakpoint::CheckBreakpointHit(&entryBreakpoint), S_FALSE);
    EXPECT_TRUE(GetBreakpointHelpersStub().compareRequests.empty());
}

// A breakpoint hit without a loaded entry breakpoint reports no entry breakpoint without the comparison of the
// breakpoints.
TEST_F(BreakpointEntryTest, ReportsNoHitWithoutEntryBreakpoint)
{
    EXPECT_EQ(EntryBreakpoint::CheckBreakpointHit(&m_otherBreakpoint), S_FALSE);
    EXPECT_TRUE(GetBreakpointHelpersStub().compareRequests.empty());
    EXPECT_TRUE(GetBreakpointHelpersStub().deactivateRequests.empty());
}

// -----------------------------------------------------------------------------
// Cleanup
// -----------------------------------------------------------------------------

// Cleanup releases the entry breakpoint, so a breakpoint hit reports no entry breakpoint and the next module load
// activates a new entry breakpoint.
TEST_F(BreakpointEntryTest, CleanupReleasesEntryBreakpoint)
{
    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_OK);
    ASSERT_EQ(GetBreakpointHelpersStub().activatedBreakpoints.size(), 1U);
    FakeFunctionBreakpoint &firstEntryBreakpoint = GetBreakpointHelpersStub().activatedBreakpoints.back();

    EntryBreakpoint::Cleanup();

    // Only the reference of the helpers double is left, so the entry breakpoint layer released its reference.
    EXPECT_EQ(firstEntryBreakpoint.m_refCount, 1U);
    EXPECT_EQ(EntryBreakpoint::CheckBreakpointHit(&firstEntryBreakpoint), S_FALSE);

    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_OK);
    const std::vector<BreakpointHelpersStub::ActivationRequest> &requests = GetActivateRequests();
    ASSERT_EQ(requests.size(), 2U);
    ASSERT_EQ(GetBreakpointHelpersStub().activatedBreakpoints.size(), 2U);
    EXPECT_EQ(EntryBreakpoint::CheckBreakpointHit(&GetBreakpointHelpersStub().activatedBreakpoints.back()), S_OK);
}

// Cleanup after a hit releases no reference the second time: the hit already released the reference of the layer,
// so the cleanup keeps the reference of the helpers double and the entry breakpoint state empty.
TEST_F(BreakpointEntryTest, CleanupAfterHitReleasesNoSecondReference)
{
    ASSERT_EQ(LoadModuleWithEntryPointToken(testEntryPointToken), S_OK);
    ASSERT_EQ(GetBreakpointHelpersStub().activatedBreakpoints.size(), 1U);
    FakeFunctionBreakpoint &entryBreakpoint = GetBreakpointHelpersStub().activatedBreakpoints.back();
    ASSERT_EQ(EntryBreakpoint::CheckBreakpointHit(&entryBreakpoint), S_OK);
    const size_t compareRequestCount = GetBreakpointHelpersStub().compareRequests.size();

    EntryBreakpoint::Cleanup();

    // The entry breakpoint is released, so a breakpoint hit reports no entry breakpoint without the comparison of
    // the breakpoints.
    EXPECT_EQ(entryBreakpoint.m_refCount, 1U);
    EXPECT_EQ(EntryBreakpoint::CheckBreakpointHit(&entryBreakpoint), S_FALSE);
    EXPECT_EQ(GetBreakpointHelpersStub().compareRequests.size(), compareRequestCount);
}

// Cleanup without a loaded entry breakpoint leaves the entry breakpoint state empty, so a breakpoint hit reports no
// entry breakpoint.
TEST_F(BreakpointEntryTest, CleanupWithoutEntryBreakpoint)
{
    EntryBreakpoint::Cleanup();

    EXPECT_EQ(EntryBreakpoint::CheckBreakpointHit(&m_otherBreakpoint), S_FALSE);
    EXPECT_TRUE(GetBreakpointHelpersStub().compareRequests.empty());
}

} // unnamed namespace
