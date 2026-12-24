// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Debug info of the loaded modules (src/debuginfo/debuginfo.cpp): the PDB information of a module image, the
// search for the PDB file, the loaded symbols of a module, the lookup of a source file in the loaded PDBs, the
// source content and the functions that the debugger calls for a module, a frame or a source file.
//
// The tests replace the managed debugging API with the doubles of debuginfo_test_util.h, which serve a PE image
// that the test builds, and replace the layers below the debug info layer with the doubles of
// debuginfo_test_stub.h, so a test controls the PDB content of every module and checks what the debug info
// layer requested. The sources under test are compiled into the test executable, so the debug info layer of
// the tests is the real one. The loaded symbols and the stub state are global, so every test starts and ends
// with the debug info state cleared.

#include "config/config.h"
#include "debuginfo/debuginfo.h"
#include "unittests/debuginfo/debuginfo_test_stub.h"
#include "unittests/debuginfo/debuginfo_test_util.h"
#include "unittests/protocol/protocol_test_util.h"
#include <algorithm>
#include <cstring>
#include <gtest/gtest.h>
#include <string>
#include <utility>
#include <vector>

namespace
{

using DebugInfoTestUtil::AddModule;
using DebugInfoTestUtil::AddPdbFile;
using DebugInfoTestUtil::DebugInfoStub;
using DebugInfoTestUtil::FakeModule;
using DebugInfoTestUtil::firstModAddress;
using DebugInfoTestUtil::GetStub;
using DebugInfoTestUtil::guidSize;
using DebugInfoTestUtil::LoadModuleSymbols;
using DebugInfoTestUtil::MakeModuleImage;
using DebugInfoTestUtil::pe32PlusMagic;
using DebugInfoTestUtil::secondModAddress;
using DebugInfoTestUtil::testPdbGuid;
using DebugInfoTestUtil::testPdbTimeDateStamp;

using ProtocolTestUtil::ParseMessages;
using ProtocolTestUtil::ProtocolMessage;
using ProtocolTestUtil::StdoutCapture;

namespace DebugInfo = DNCDbg::DebugInfo;
namespace Config = DNCDbg::Config;

using DNCDbg::Module;
using DNCDbg::SymbolStatus;

using DNCDbg::PDB::Identity;

// The fixture of the debug info tests. The loaded symbols and the stub state are global, so every test starts
// and ends with the debug info state cleared.
class DebugInfoTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = DebugInfoStub{};
        Config::Initialize({});
        DebugInfo::Initialize();
        // The capture is started after the initialization, so the output of the setup is not captured.
        m_capture.Start();
    }

    void TearDown() override
    {
        static_cast<void>(m_capture.Stop());

        // The loaded symbols own the PDB handles that the stub created and the references to the fake modules,
        // so the symbols are released before the stub drops the PDB images and the test objects are destroyed.
        DebugInfo::Cleanup();
        GetStub() = DebugInfoStub{};
        Config::Initialize({});
    }

    // Returns the text that the debug info layer wrote to the standard output stream since the previous call.
    [[nodiscard]] std::string TakeStreamText()
    {
        const std::string text = m_capture.Stop();
        m_capture.Start();
        return text;
    }

    // Returns the DAP messages that the debug info layer emitted since the previous call.
    [[nodiscard]] std::vector<ProtocolMessage> TakeMessages()
    {
        return ParseMessages(TakeStreamText());
    }

    // Returns whether the debug info layer has the PDB information of a module at `modAddress`.
    [[nodiscard]] static bool HasPdbInfo(CORDB_ADDRESS modAddress)
    {
        return SUCCEEDED(DebugInfo::GetPDBInfo(modAddress, [](const DNCDbg::PDBInfo & /*pdbInfo*/) -> HRESULT
        {
            return S_OK;
        }));
    }

    // Loads the symbols of a module whose image has no PDB information and checks that the module is reported
    // without a PDB: none of the PDB file locations is requested from the PDB reader.
    static void ExpectModuleWithoutPdb(FakeModule &module)
    {
        const Module moduleInfo = LoadModuleSymbols(&module);

        EXPECT_EQ(moduleInfo.symbolStatus, SymbolStatus::NotFound);
        EXPECT_TRUE(moduleInfo.symbolFilePath.empty());
        EXPECT_TRUE(GetStub().openPdbRequests.empty());
        // The module is not referenced by the loaded symbols.
        EXPECT_EQ(module.RefCount(), 1U);
    }

    // Adds a module with the given image, which has no PDB information, and checks that the module is reported
    // without a PDB.
    static void ExpectModuleWithoutPdb(std::vector<uint8_t> image)
    {
        ExpectModuleWithoutPdb(AddModule(std::move(image), firstModAddress, true));
    }

  private:

    StdoutCapture m_capture;
};

// -----------------------------------------------------------------------------
// Module symbols
// -----------------------------------------------------------------------------

TEST_F(DebugInfoTest, LoadsSymbolsOfModuleInMemory)
{
    AddPdbFile("/pdbs/test.pdb");
    FakeModule &module = AddModule(MakeModuleImage("/pdbs/test.pdb"), firstModAddress, true);

    const Module moduleInfo = LoadModuleSymbols(&module);

    EXPECT_EQ(moduleInfo.symbolStatus, SymbolStatus::Loaded);
    EXPECT_EQ(moduleInfo.symbolFilePath, "/pdbs/test.pdb");
    // The loaded symbols keep a reference to the module until the symbols are unloaded.
    EXPECT_EQ(module.RefCount(), 2U);

    // The PDB identity of the debug directory is passed to the PDB reader.
    ASSERT_EQ(GetStub().openPdbRequests.size(), 1U);
    const DebugInfoStub::OpenPdbRequest &openRequest = GetStub().openPdbRequests.at(0);
    EXPECT_EQ(openRequest.path, "/pdbs/test.pdb");
    EXPECT_FALSE(openRequest.loadIntoMemory);
    Identity expectedPdbId{};
    std::copy(testPdbGuid.cbegin(), testPdbGuid.cend(), expectedPdbId.begin());
    std::memcpy(expectedPdbId.data() + guidSize, &testPdbTimeDateStamp, sizeof(testPdbTimeDateStamp));
    EXPECT_EQ(openRequest.pdbId, expectedPdbId);

    // The symbols are registered for the module address.
    EXPECT_TRUE(HasPdbInfo(firstModAddress));
    EXPECT_FALSE(HasPdbInfo(secondModAddress));
}

TEST_F(DebugInfoTest, LoadsSymbolsOfModuleFileImage)
{
    AddPdbFile("/pdbs/test.pdb");
    FakeModule &module = AddModule(MakeModuleImage("/pdbs/test.pdb", true), firstModAddress, false);

    const Module moduleInfo = LoadModuleSymbols(&module);

    EXPECT_EQ(moduleInfo.symbolStatus, SymbolStatus::Loaded);
    EXPECT_EQ(moduleInfo.symbolFilePath, "/pdbs/test.pdb");
}

TEST_F(DebugInfoTest, ReadsDebugDirectoryOfPe32PlusModule)
{
    AddPdbFile("/pdbs/test.pdb");
    FakeModule &module = AddModule(MakeModuleImage("/pdbs/test.pdb", false, pe32PlusMagic), firstModAddress, true);

    const Module moduleInfo = LoadModuleSymbols(&module);

    EXPECT_EQ(moduleInfo.symbolStatus, SymbolStatus::Loaded);
    EXPECT_EQ(moduleInfo.symbolFilePath, "/pdbs/test.pdb");
}

TEST_F(DebugInfoTest, ReadsDebugDirectoryOfPe32PlusModuleFileImage)
{
    AddPdbFile("/pdbs/test.pdb");
    FakeModule &module = AddModule(MakeModuleImage("/pdbs/test.pdb", true, pe32PlusMagic), firstModAddress, false);

    const Module moduleInfo = LoadModuleSymbols(&module);

    EXPECT_EQ(moduleInfo.symbolStatus, SymbolStatus::Loaded);
    EXPECT_EQ(moduleInfo.symbolFilePath, "/pdbs/test.pdb");
}

TEST_F(DebugInfoTest, FallsBackToFileLayoutOfLoadedModule)
{
    // The module is a loaded image, but its memory holds the PE file layout, so the debug directory is found
    // through the section table only.
    AddPdbFile("/pdbs/test.pdb");
    FakeModule &module = AddModule(MakeModuleImage("/pdbs/test.pdb", true), firstModAddress, true);

    const Module moduleInfo = LoadModuleSymbols(&module);

    EXPECT_EQ(moduleInfo.symbolStatus, SymbolStatus::Loaded);
    EXPECT_EQ(moduleInfo.symbolFilePath, "/pdbs/test.pdb");
}

TEST_F(DebugInfoTest, FallsBackToLoadedLayoutOfModuleFileImage)
{
    // The module is a file image, but its memory holds the loaded layout without a section table, so the debug
    // directory is found through the RVAs of the loaded layout only.
    AddPdbFile("/pdbs/test.pdb");
    FakeModule &module = AddModule(MakeModuleImage("/pdbs/test.pdb", false), firstModAddress, false);

    const Module moduleInfo = LoadModuleSymbols(&module);

    EXPECT_EQ(moduleInfo.symbolStatus, SymbolStatus::Loaded);
    EXPECT_EQ(moduleInfo.symbolFilePath, "/pdbs/test.pdb");
}

} // unnamed namespace
