// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Imports and aliases of the code point of a stack frame
// (src/debugger/evaluation/evalhelpers/debuginfo.cpp): the lookup of the frame and the checks on the code point of
// the frame, the imports and the aliases taken from the debug info layer, the display names of the type imports and
// the type aliases resolved through the metadata helpers, and the default "System" namespace.
//
// The helpers sit between the expression evaluation and the layers below: they look up the frame of a thread through
// the frames layer, take the imports and the aliases of the IL offset of the instruction pointer from the debug
// info layer, and resolve the display names of the type imports and the type aliases through the metadata helpers,
// with the generic type arguments of the TypeSpec signatures parsed by the signature parser. The frames layer is
// the real layer of the debugger, which the fake thread of debuginfo_test_util.h serves, and the layers below the
// helpers are replaced by the doubles of debuginfo_test_stub.cpp, so the tests check which layers the helpers
// called, with which arguments and in which order. The type specifications of the module are served by
// MetadataTestUtil::FakeMetaDataImport.

#include "config/config.h"
#include "debugger/evaluation/evalhelpers/debuginfo.h"
#include "unit-tests/debugger/evaluation/evalhelpers/debuginfo_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace
{

namespace Config = DNCDbg::Config;
namespace EvalDebugInfoHelpers = DNCDbg::EvalDebugInfoHelpers;
namespace PDB = DNCDbg::PDB;

using DNCDbg::FrameLevel;

using EvalDebugInfoTestUtil::EvalDebugInfoStub;
using EvalDebugInfoTestUtil::FakeFrame;
using EvalDebugInfoTestUtil::FakeFunction;
using EvalDebugInfoTestUtil::FakeModule;
using EvalDebugInfoTestUtil::FakeThread;
using EvalDebugInfoTestUtil::GetStub;

using MetadataTestUtil::FakeMetaDataImport;

// The frame level of the code point under test and the IL offset of its instruction pointer. The active frame of the
// test thread is the frame at level zero, so the frames layer resolves the frame of the code point without a stack
// walk unless a test requests a deeper frame level.
constexpr int testFrameLevel = 0;
constexpr uint32_t testIlOffset = 12;

// The method token of the method of the frame under test.
constexpr mdMethodDef testMethodToken = static_cast<mdMethodDef>(TokenFromRid(1, mdtMethodDef));

// The type tokens of the type imports and the type aliases under test.
constexpr mdTypeDef firstTypeDefToken = static_cast<mdTypeDef>(TokenFromRid(11, mdtTypeDef));
constexpr mdTypeDef secondTypeDefToken = static_cast<mdTypeDef>(TokenFromRid(12, mdtTypeDef));
constexpr mdTypeRef firstTypeRefToken = static_cast<mdTypeRef>(TokenFromRid(21, mdtTypeRef));
constexpr mdTypeRef secondTypeRefToken = static_cast<mdTypeRef>(TokenFromRid(22, mdtTypeRef));

// The type specification token that the metadata of the tests does not declare.
constexpr mdTypeSpec unknownTypeSpecToken = static_cast<mdTypeSpec>(TokenFromRid(99, mdtTypeSpec));

// The name of the default namespace import.
constexpr const char *pDefaultNamespace = "System";

// Returns the entries of the given imports kind, or an empty vector when the imports do not have that kind.
[[nodiscard]] std::vector<PDB::Imports> GetImportsOfKind(const PDB::ImportsAndAliases &imports, PDB::ImportsKind kind)
{
    const auto findIt = imports.find(kind);
    if (findIt == imports.cend())
    {
        return {};
    }

    return findIt->second;
}

// Checks that the imports contain the default "System" namespace as the only namespace import.
void ExpectSystemNamespace(const PDB::ImportsAndAliases &imports)
{
    const auto findIt = imports.find(PDB::ImportsKind::ImportNamespace);
    ASSERT_NE(findIt, imports.cend());
    ASSERT_EQ(findIt->second.size(), 1U);
    EXPECT_EQ(findIt->second.at(0).targetNamespace, pDefaultNamespace);
    EXPECT_TRUE(findIt->second.at(0).alias.empty());
    EXPECT_TRUE(findIt->second.at(0).displayName.empty());
}

// Checks that the imports of a code point without debug info contain only the default "System" namespace.
void ExpectDefaultSystemNamespace(const PDB::ImportsAndAliases &imports)
{
    ASSERT_EQ(imports.size(), 1U);
    ExpectSystemNamespace(imports);
}

// Creates an entry of the import namespace list.
PDB::Imports MakeNamespaceImport(const std::string &targetNamespace)
{
    PDB::Imports entry;
    entry.targetNamespace = targetNamespace;
    return entry;
}

// Creates an entry of the type import list.
PDB::Imports MakeTypeImport(mdToken token)
{
    PDB::Imports entry;
    entry.token = token;
    return entry;
}

// Creates an entry of the type alias list.
PDB::Imports MakeTypeAlias(const std::string &alias, mdToken token)
{
    PDB::Imports entry;
    entry.alias = alias;
    entry.token = token;
    return entry;
}

// The fixture of the eval debug info helper tests. The fixture builds the debuggee of the stopped thread: the thread
// with the active frame, the frame with its function and the instruction pointer, the function with its module and
// the module with its metadata import. The metadata import declares the type specifications that a test adds, and the
// helpers pass the signature of a type specification to the signature parser.
//
// Just My Code is disabled in the fixture, so the frames layer resolves the frame of the code point at level zero
// through the active frame of the thread without a stack walk. Every test starts with a frame whose function,
// module, method token and instruction pointer are resolved, so the imports and the aliases of the code point are
// resolved unless a test configures other behavior.
class EvalDebugInfoHelpersTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = EvalDebugInfoStub{};

        m_savedJustMyCode = Config::GetJustMyCode();
        Config::SetJustMyCode(false);

        m_module.pMetaDataImport = &m_metaDataImport;
        m_function.pModule = &m_module;
        m_function.token = testMethodToken;
        m_frame.pFunction = &m_function;
        m_frame.ipOffset = testIlOffset;
        m_frame.mappingResult = MAPPING_EXACT;

        m_thread.pActiveFrame = m_frame.AsFrame();
    }

    void TearDown() override
    {
        Config::SetJustMyCode(m_savedJustMyCode);
        GetStub() = EvalDebugInfoStub{};
    }

    // Requests the imports and the aliases of the code point of the test frame at the given frame level.
    void CollectImports(FrameLevel frameLevel = FrameLevel{testFrameLevel})
    {
        EvalDebugInfoHelpers::GetImportsAndAliases(&m_thread, frameLevel, m_imports);
    }

  public:

    bool m_savedJustMyCode{true};
    FakeThread m_thread;
    FakeFrame m_frame;
    FakeFunction m_function;
    FakeModule m_module;
    FakeMetaDataImport m_metaDataImport;
    PDB::ImportsAndAliases m_imports;
};

// -----------------------------------------------------------------------------
// Frame and code point
// -----------------------------------------------------------------------------

// A thread whose frame cannot be looked up has no code point, so the imports fall back to the default "System"
// namespace.
TEST_F(EvalDebugInfoHelpersTest, FrameLookupFailureAddsDefaultSystemNamespace)
{
    m_thread.getActiveFrameResult = E_FAIL;

    CollectImports();

    ExpectDefaultSystemNamespace(m_imports);
    EXPECT_EQ(m_thread.getActiveFrameCalls, 1U);
    EXPECT_TRUE(GetStub().getImportsAndAliasesRequests.empty());
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 0U);
}

// A thread without an active frame has no frame at level zero, so the imports fall back to the default "System"
// namespace.
TEST_F(EvalDebugInfoHelpersTest, MissingFrameAddsDefaultSystemNamespace)
{
    m_thread.pActiveFrame = nullptr;

    CollectImports();

    ExpectDefaultSystemNamespace(m_imports);
    EXPECT_EQ(m_thread.getActiveFrameCalls, 1U);
    EXPECT_TRUE(GetStub().getImportsAndAliasesRequests.empty());
}

// A deeper frame level requires a stack walk of the thread; a thread without stack chains has no frame at that level,
// so the imports fall back to the default "System" namespace.
TEST_F(EvalDebugInfoHelpersTest, StackWalkFailureAddsDefaultSystemNamespace)
{
    CollectImports(FrameLevel{1});

    ExpectDefaultSystemNamespace(m_imports);
    EXPECT_EQ(m_thread.getActiveFrameCalls, 0U);
    EXPECT_TRUE(GetStub().getImportsAndAliasesRequests.empty());
}

// A frame without a function has no code point, so the imports fall back to the default "System" namespace.
TEST_F(EvalDebugInfoHelpersTest, FunctionLookupFailureAddsDefaultSystemNamespace)
{
    m_frame.getFunctionResult = E_FAIL;

    CollectImports();

    ExpectDefaultSystemNamespace(m_imports);
    EXPECT_EQ(m_frame.getIpCalls, 0U);
    EXPECT_TRUE(GetStub().getImportsAndAliasesRequests.empty());
}

// A function without a module has no code point, so the imports fall back to the default "System" namespace.
TEST_F(EvalDebugInfoHelpersTest, ModuleLookupFailureAddsDefaultSystemNamespace)
{
    m_function.getModuleResult = E_FAIL;

    CollectImports();

    ExpectDefaultSystemNamespace(m_imports);
    EXPECT_EQ(m_function.getModuleCalls, 1U);
    EXPECT_EQ(m_frame.getIpCalls, 0U);
    EXPECT_TRUE(GetStub().getImportsAndAliasesRequests.empty());
}

// A function without a method token has no code point, so the imports fall back to the default "System" namespace.
TEST_F(EvalDebugInfoHelpersTest, MethodTokenLookupFailureAddsDefaultSystemNamespace)
{
    m_function.getTokenResult = E_FAIL;

    CollectImports();

    ExpectDefaultSystemNamespace(m_imports);
    EXPECT_EQ(m_function.getModuleCalls, 1U);
    EXPECT_EQ(m_frame.getIpCalls, 0U);
    EXPECT_TRUE(GetStub().getImportsAndAliasesRequests.empty());
}

// A frame that is not an IL frame has no IL offset, so the imports fall back to the default "System" namespace.
TEST_F(EvalDebugInfoHelpersTest, UnsupportedIlFrameAddsDefaultSystemNamespace)
{
    m_frame.supportsILFrame = false;

    CollectImports();

    ExpectDefaultSystemNamespace(m_imports);
    EXPECT_EQ(m_frame.getIpCalls, 0U);
    EXPECT_TRUE(GetStub().getImportsAndAliasesRequests.empty());
}

// A frame whose instruction pointer cannot be read has no IL offset, so the imports fall back to the default
// "System" namespace.
TEST_F(EvalDebugInfoHelpersTest, InstructionPointerLookupFailureAddsDefaultSystemNamespace)
{
    m_frame.getIpResult = E_FAIL;

    CollectImports();

    ExpectDefaultSystemNamespace(m_imports);
    EXPECT_EQ(m_frame.getIpCalls, 1U);
    EXPECT_TRUE(GetStub().getImportsAndAliasesRequests.empty());
}

// An instruction pointer with an unmapped address has no IL offset, so the imports fall back to the default "System"
// namespace.
TEST_F(EvalDebugInfoHelpersTest, UnmappedInstructionPointerAddsDefaultSystemNamespace)
{
    m_frame.mappingResult = MAPPING_UNMAPPED_ADDRESS;

    CollectImports();

    ExpectDefaultSystemNamespace(m_imports);
    EXPECT_EQ(m_frame.getIpCalls, 1U);
    EXPECT_TRUE(GetStub().getImportsAndAliasesRequests.empty());
}

// An instruction pointer without mapping information has no IL offset, so the imports fall back to the default
// "System" namespace.
TEST_F(EvalDebugInfoHelpersTest, InstructionPointerWithoutMappingInfoAddsDefaultSystemNamespace)
{
    m_frame.mappingResult = MAPPING_NO_INFO;

    CollectImports();

    ExpectDefaultSystemNamespace(m_imports);
    EXPECT_EQ(m_frame.getIpCalls, 1U);
    EXPECT_TRUE(GetStub().getImportsAndAliasesRequests.empty());
}

// An instruction pointer with an approximate mapping still points to the code of the method, so the imports of the
// code point are resolved.
TEST_F(EvalDebugInfoHelpersTest, ApproximateInstructionPointerResolvesImports)
{
    m_frame.mappingResult = MAPPING_APPROXIMATE;

    CollectImports();

    ASSERT_EQ(GetStub().getImportsAndAliasesRequests.size(), 1U);
    EXPECT_EQ(GetStub().getImportsAndAliasesRequests.at(0).methodToken, testMethodToken);
    EXPECT_EQ(GetStub().getImportsAndAliasesRequests.at(0).ilOffset, testIlOffset);
}

// -----------------------------------------------------------------------------
// Imports from the debug info layer
// -----------------------------------------------------------------------------

// The namespace imports of the debug info layer are reported as is, and the metadata import of the module is not
// read for them.
TEST_F(EvalDebugInfoHelpersTest, KeepsNamespaceImportsFromDebugInfo)
{
    EvalDebugInfoStub &stub = GetStub();
    stub.imports.emplace(PDB::ImportsKind::ImportNamespace,
                         std::vector<PDB::Imports>{MakeNamespaceImport(pDefaultNamespace),
                                                   MakeNamespaceImport("System.Collections.Generic")});

    CollectImports();

    EXPECT_EQ(m_thread.getActiveFrameCalls, 1U);
    ASSERT_EQ(stub.getImportsAndAliasesRequests.size(), 1U);
    const EvalDebugInfoStub::GetImportsAndAliasesRequest &request = stub.getImportsAndAliasesRequests.at(0);
    EXPECT_EQ(request.pModule, static_cast<ICorDebugModule *>(&m_module));
    EXPECT_EQ(request.methodToken, testMethodToken);
    EXPECT_EQ(request.ilOffset, testIlOffset);

    EXPECT_EQ(m_imports.size(), 1U);
    const auto namespaceImports = GetImportsOfKind(m_imports, PDB::ImportsKind::ImportNamespace);
    ASSERT_EQ(namespaceImports.size(), 2U);
    EXPECT_EQ(namespaceImports.at(0).targetNamespace, pDefaultNamespace);
    EXPECT_EQ(namespaceImports.at(1).targetNamespace, "System.Collections.Generic");
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 0U);
    EXPECT_TRUE(stub.parseElementTypeRequests.empty());
    EXPECT_TRUE(stub.displayNameRequests.empty());
}

// A code point whose debug info reports no imports still gets the default "System" namespace.
TEST_F(EvalDebugInfoHelpersTest, NoImportsAddDefaultSystemNamespace)
{
    CollectImports();

    ExpectDefaultSystemNamespace(m_imports);
    EXPECT_EQ(GetStub().getImportsAndAliasesRequests.size(), 1U);
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 0U);
}

// The imports of a code point whose frame cannot be looked up do not keep the imports of a previous request.
TEST_F(EvalDebugInfoHelpersTest, ClearsPreviousImports)
{
    m_imports[PDB::ImportsKind::ImportNamespace].push_back(MakeNamespaceImport("Stale.Namespace"));
    m_imports[PDB::ImportsKind::ImportType].push_back(MakeTypeImport(firstTypeDefToken));
    m_thread.getActiveFrameResult = E_FAIL;

    CollectImports();

    ExpectDefaultSystemNamespace(m_imports);
    EXPECT_TRUE(GetStub().getImportsAndAliasesRequests.empty());
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 0U);
}

// A failed debug info request reports the default "System" namespace, not the imports that the debug info layer would
// report for a successful request.
TEST_F(EvalDebugInfoHelpersTest, KeepsDefaultSystemNamespaceWhenDebugInfoFails)
{
    GetStub().imports.emplace(PDB::ImportsKind::ImportNamespace,
                              std::vector<PDB::Imports>{MakeNamespaceImport("Ignored.Namespace")});
    GetStub().getImportsAndAliasesResult = E_FAIL;

    CollectImports();

    ExpectDefaultSystemNamespace(m_imports);
    EXPECT_EQ(GetStub().getImportsAndAliasesRequests.size(), 1U);
    EXPECT_TRUE(GetStub().displayNameRequests.empty());
}

// The default "System" namespace is appended to the empty namespace import list of a code point whose debug info
// reports type imports.
TEST_F(EvalDebugInfoHelpersTest, AddsDefaultSystemNamespaceAlongsideTypeImports)
{
    EvalDebugInfoStub &stub = GetStub();
    stub.imports.emplace(PDB::ImportsKind::ImportNamespace, std::vector<PDB::Imports>{});
    stub.imports.emplace(PDB::ImportsKind::ImportType, std::vector<PDB::Imports>{MakeTypeImport(firstTypeDefToken)});
    stub.displayNames[firstTypeDefToken] = "Namespace.FirstType";

    CollectImports();

    EXPECT_EQ(m_imports.size(), 2U);
    ExpectSystemNamespace(m_imports);
    const auto typeImports = GetImportsOfKind(m_imports, PDB::ImportsKind::ImportType);
    ASSERT_EQ(typeImports.size(), 1U);
    EXPECT_EQ(typeImports.at(0).token, firstTypeDefToken);
    EXPECT_EQ(typeImports.at(0).displayName, "Namespace.FirstType");
}

// Namespace imports, including the namespace imports of referenced assemblies, do not reference type tokens, so the
// metadata import of the module is not read for them.
TEST_F(EvalDebugInfoHelpersTest, SkipsMetadataResolutionWhenOnlyNamespaceImports)
{
    EvalDebugInfoStub &stub = GetStub();
    stub.imports.emplace(
        PDB::ImportsKind::ImportNamespace,
        std::vector<PDB::Imports>{MakeNamespaceImport(pDefaultNamespace), MakeNamespaceImport("System.IO")});
    stub.imports.emplace(PDB::ImportsKind::ImportAssemblyNamespace,
                         std::vector<PDB::Imports>{MakeNamespaceImport("System.Linq")});

    CollectImports();

    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 0U);
    EXPECT_TRUE(stub.parseElementTypeRequests.empty());
    EXPECT_TRUE(stub.displayNameRequests.empty());
    const auto namespaceImports = GetImportsOfKind(m_imports, PDB::ImportsKind::ImportNamespace);
    ASSERT_EQ(namespaceImports.size(), 2U);
    EXPECT_EQ(namespaceImports.at(0).targetNamespace, pDefaultNamespace);
    EXPECT_EQ(namespaceImports.at(1).targetNamespace, "System.IO");
    const auto assemblyImports = GetImportsOfKind(m_imports, PDB::ImportsKind::ImportAssemblyNamespace);
    ASSERT_EQ(assemblyImports.size(), 1U);
    EXPECT_EQ(assemblyImports.at(0).targetNamespace, "System.Linq");
}

// Empty type import and type alias lists do not reference type tokens, so the metadata import of the module is not
// read, and the empty lists are reported as is.
TEST_F(EvalDebugInfoHelpersTest, SkipsMetadataResolutionWhenTypeImportListsAreEmpty)
{
    EvalDebugInfoStub &stub = GetStub();
    stub.imports.emplace(PDB::ImportsKind::ImportNamespace,
                         std::vector<PDB::Imports>{MakeNamespaceImport(pDefaultNamespace)});
    stub.imports.emplace(PDB::ImportsKind::ImportType, std::vector<PDB::Imports>{});
    stub.imports.emplace(PDB::ImportsKind::AliasType, std::vector<PDB::Imports>{});

    CollectImports();

    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 0U);
    EXPECT_TRUE(stub.parseElementTypeRequests.empty());
    EXPECT_TRUE(stub.displayNameRequests.empty());
    const auto importType = m_imports.find(PDB::ImportsKind::ImportType);
    ASSERT_NE(importType, m_imports.cend());
    EXPECT_TRUE(importType->second.empty());
    const auto aliasType = m_imports.find(PDB::ImportsKind::AliasType);
    ASSERT_NE(aliasType, m_imports.cend());
    EXPECT_TRUE(aliasType->second.empty());
}

// -----------------------------------------------------------------------------
// Display names of the type imports and the type aliases
// -----------------------------------------------------------------------------

// The display names of the type imports and the type aliases are resolved through the metadata import of the module,
// the type imports are processed first, and the tokens of the entries that do not reference a type specification are
// resolved without generic type arguments.
TEST_F(EvalDebugInfoHelpersTest, ResolvesDisplayNamesOfTypeImportsAndAliases)
{
    EvalDebugInfoStub &stub = GetStub();
    stub.imports.emplace(PDB::ImportsKind::ImportNamespace,
                         std::vector<PDB::Imports>{MakeNamespaceImport(pDefaultNamespace)});
    stub.imports.emplace(PDB::ImportsKind::ImportType, std::vector<PDB::Imports>{MakeTypeImport(firstTypeDefToken),
                                                                                 MakeTypeImport(firstTypeRefToken)});
    stub.imports.emplace(PDB::ImportsKind::AliasType,
                         std::vector<PDB::Imports>{MakeTypeAlias("FirstAlias", secondTypeDefToken),
                                                   MakeTypeAlias("SecondAlias", secondTypeRefToken)});
    stub.displayNames[firstTypeDefToken] = "Namespace.FirstType";
    stub.displayNames[firstTypeRefToken] = "Namespace.SecondType";
    stub.displayNames[secondTypeDefToken] = "Namespace.AliasTarget";
    stub.displayNames[secondTypeRefToken] = "Namespace.SecondAliasTarget";

    CollectImports();

    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
    EXPECT_TRUE(stub.parseElementTypeRequests.empty());
    ASSERT_EQ(stub.displayNameRequests.size(), 4U);
    const std::vector<mdToken> expectedTokens{firstTypeDefToken, firstTypeRefToken, secondTypeDefToken,
                                              secondTypeRefToken};
    for (size_t i = 0; i < expectedTokens.size(); ++i)
    {
        const EvalDebugInfoStub::DisplayNameRequest &request = stub.displayNameRequests.at(i);
        EXPECT_EQ(request.token, expectedTokens.at(i));
        EXPECT_EQ(request.pMDImport, m_module.pMetaDataImport);
        EXPECT_FALSE(request.hasArgs);
        EXPECT_TRUE(request.args.empty());
    }

    EXPECT_EQ(m_imports.size(), 3U);
    ExpectSystemNamespace(m_imports);
    const auto typeImports = GetImportsOfKind(m_imports, PDB::ImportsKind::ImportType);
    ASSERT_EQ(typeImports.size(), 2U);
    EXPECT_EQ(typeImports.at(0).displayName, "Namespace.FirstType");
    EXPECT_EQ(typeImports.at(1).displayName, "Namespace.SecondType");
    const auto aliasTypes = GetImportsOfKind(m_imports, PDB::ImportsKind::AliasType);
    ASSERT_EQ(aliasTypes.size(), 2U);
    EXPECT_EQ(aliasTypes.at(0).alias, "FirstAlias");
    EXPECT_EQ(aliasTypes.at(0).displayName, "Namespace.AliasTarget");
    EXPECT_EQ(aliasTypes.at(1).alias, "SecondAlias");
    EXPECT_EQ(aliasTypes.at(1).displayName, "Namespace.SecondAliasTarget");
}

// An empty type import list does not need the display name resolution, so only the display names of the type aliases
// of the code point are resolved through the metadata import of the module, and the empty list is reported as is.
TEST_F(EvalDebugInfoHelpersTest, ResolvesDisplayNamesWhenOnlyTypeAliases)
{
    EvalDebugInfoStub &stub = GetStub();
    stub.imports.emplace(PDB::ImportsKind::ImportType, std::vector<PDB::Imports>{});
    stub.imports.emplace(PDB::ImportsKind::AliasType,
                         std::vector<PDB::Imports>{MakeTypeAlias("Alias", firstTypeDefToken)});
    stub.displayNames[firstTypeDefToken] = "Namespace.AliasTarget";

    CollectImports();

    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
    EXPECT_TRUE(stub.parseElementTypeRequests.empty());
    ASSERT_EQ(stub.displayNameRequests.size(), 1U);
    EXPECT_EQ(stub.displayNameRequests.at(0).token, firstTypeDefToken);
    EXPECT_EQ(stub.displayNameRequests.at(0).pMDImport, m_module.pMetaDataImport);
    EXPECT_FALSE(stub.displayNameRequests.at(0).hasArgs);

    EXPECT_EQ(m_imports.size(), 3U);
    ExpectSystemNamespace(m_imports);
    const auto importType = m_imports.find(PDB::ImportsKind::ImportType);
    ASSERT_NE(importType, m_imports.cend());
    EXPECT_TRUE(importType->second.empty());
    const auto aliasTypes = GetImportsOfKind(m_imports, PDB::ImportsKind::AliasType);
    ASSERT_EQ(aliasTypes.size(), 1U);
    EXPECT_EQ(aliasTypes.at(0).alias, "Alias");
    EXPECT_EQ(aliasTypes.at(0).displayName, "Namespace.AliasTarget");
}

// A TypeSpec entry resolves its generic type arguments from the signature of the token through the signature parser,
// and passes the arguments to the metadata helpers with the metadata import of the module.
TEST_F(EvalDebugInfoHelpersTest, ResolvesGenericArgumentsOfTypeSpecImport)
{
    // The signature bytes of the type specification under test. The parser is doubled, so the test checks that the
    // helpers pass the signature of the token to the parser, not that the parser interprets the bytes.
    const std::vector<uint8_t> typeSpecSignature{0x15, 0x12, 0x08, 0x0E};
    const mdTypeSpec typeSpecToken = m_metaDataImport.AddTypeSpec(typeSpecSignature);

    EvalDebugInfoStub &stub = GetStub();
    stub.imports.emplace(PDB::ImportsKind::ImportType, std::vector<PDB::Imports>{MakeTypeImport(typeSpecToken)});
    stub.displayNames[typeSpecToken] = "System.Collections.Generic.Dictionary<string, int>";
    stub.parseElementTypeArgs.push_back({"string", "int"});

    CollectImports();

    ASSERT_EQ(stub.parseElementTypeRequests.size(), 1U);
    const EvalDebugInfoStub::ParseElementTypeRequest &parseRequest = stub.parseElementTypeRequests.at(0);
    EXPECT_EQ(parseRequest.pMDImport, m_module.pMetaDataImport);
    EXPECT_EQ(parseRequest.signature, typeSpecSignature);
    EXPECT_EQ(parseRequest.flags, 0U);
    EXPECT_FALSE(parseRequest.addElementTypeName);
    EXPECT_TRUE(parseRequest.hasArgs);
    EXPECT_EQ(parseRequest.argsBefore, 0U);
    EXPECT_TRUE(parseRequest.elementTypeWasCleared);

    ASSERT_EQ(stub.displayNameRequests.size(), 1U);
    const EvalDebugInfoStub::DisplayNameRequest &displayRequest = stub.displayNameRequests.at(0);
    EXPECT_EQ(displayRequest.token, typeSpecToken);
    EXPECT_EQ(displayRequest.pMDImport, m_module.pMetaDataImport);
    EXPECT_TRUE(displayRequest.hasArgs);
    EXPECT_EQ(displayRequest.args, std::vector<std::string>({"string", "int"}));

    const auto typeImports = GetImportsOfKind(m_imports, PDB::ImportsKind::ImportType);
    ASSERT_EQ(typeImports.size(), 1U);
    EXPECT_EQ(typeImports.at(0).token, typeSpecToken);
    EXPECT_EQ(typeImports.at(0).displayName, "System.Collections.Generic.Dictionary<string, int>");
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
}

// A TypeSpec entry whose signature holds no generic type arguments is resolved like a generic one: the helpers pass
// the empty arguments list to the metadata helpers, not a missing one.
TEST_F(EvalDebugInfoHelpersTest, ResolvesTypeSpecImportWithoutGenericArguments)
{
    // The signature bytes of the type specification under test are opaque to the test, since the parser is doubled.
    const std::vector<uint8_t> typeSpecSignature{0x15, 0x0D};
    const mdTypeSpec typeSpecToken = m_metaDataImport.AddTypeSpec(typeSpecSignature);

    EvalDebugInfoStub &stub = GetStub();
    stub.imports.emplace(PDB::ImportsKind::ImportType, std::vector<PDB::Imports>{MakeTypeImport(typeSpecToken)});
    stub.displayNames[typeSpecToken] = "Namespace.ArrayType";

    CollectImports();

    ASSERT_EQ(stub.parseElementTypeRequests.size(), 1U);
    EXPECT_TRUE(stub.parseElementTypeRequests.at(0).hasArgs);

    ASSERT_EQ(stub.displayNameRequests.size(), 1U);
    const EvalDebugInfoStub::DisplayNameRequest &displayRequest = stub.displayNameRequests.at(0);
    EXPECT_EQ(displayRequest.token, typeSpecToken);
    EXPECT_TRUE(displayRequest.hasArgs);
    EXPECT_TRUE(displayRequest.args.empty());

    const auto typeImports = GetImportsOfKind(m_imports, PDB::ImportsKind::ImportType);
    ASSERT_EQ(typeImports.size(), 1U);
    EXPECT_EQ(typeImports.at(0).displayName, "Namespace.ArrayType");
}

// The generic type arguments of a TypeSpec entry belong to that entry only, so an entry that follows it in the list
// and does not reference a type specification is resolved without arguments.
TEST_F(EvalDebugInfoHelpersTest, ResolvesEntryAfterTypeSpecWithoutArguments)
{
    const std::vector<uint8_t> typeSpecSignature{0x15, 0x12, 0x08, 0x0E};
    const mdTypeSpec typeSpecToken = m_metaDataImport.AddTypeSpec(typeSpecSignature);

    EvalDebugInfoStub &stub = GetStub();
    stub.imports.emplace(PDB::ImportsKind::ImportType,
                         std::vector<PDB::Imports>{MakeTypeImport(typeSpecToken), MakeTypeImport(firstTypeDefToken)});
    stub.displayNames[typeSpecToken] = "System.Collections.Generic.List<int>";
    stub.displayNames[firstTypeDefToken] = "Namespace.FirstType";
    stub.parseElementTypeArgs = {{"int"}};

    CollectImports();

    ASSERT_EQ(stub.displayNameRequests.size(), 2U);
    const EvalDebugInfoStub::DisplayNameRequest &typeSpecRequest = stub.displayNameRequests.at(0);
    EXPECT_EQ(typeSpecRequest.token, typeSpecToken);
    EXPECT_TRUE(typeSpecRequest.hasArgs);
    EXPECT_EQ(typeSpecRequest.args, std::vector<std::string>({"int"}));
    const EvalDebugInfoStub::DisplayNameRequest &plainRequest = stub.displayNameRequests.at(1);
    EXPECT_EQ(plainRequest.token, firstTypeDefToken);
    EXPECT_FALSE(plainRequest.hasArgs);
    EXPECT_TRUE(plainRequest.args.empty());

    const auto typeImports = GetImportsOfKind(m_imports, PDB::ImportsKind::ImportType);
    ASSERT_EQ(typeImports.size(), 2U);
    EXPECT_EQ(typeImports.at(0).displayName, "System.Collections.Generic.List<int>");
    EXPECT_EQ(typeImports.at(1).displayName, "Namespace.FirstType");
}

// A TypeSpec entry whose signature cannot be read is skipped, leaving the display name of the entry empty, while the
// other entries of the list are still resolved.
TEST_F(EvalDebugInfoHelpersTest, SkipsTypeSpecImportWhoseSignatureCannotBeRead)
{
    EvalDebugInfoStub &stub = GetStub();
    stub.imports.emplace(PDB::ImportsKind::ImportType, std::vector<PDB::Imports>{MakeTypeImport(unknownTypeSpecToken),
                                                                                 MakeTypeImport(firstTypeDefToken)});
    stub.displayNames[unknownTypeSpecToken] = "Namespace.UnknownTypeSpec";
    stub.displayNames[firstTypeDefToken] = "Namespace.FirstType";

    CollectImports();

    EXPECT_TRUE(stub.parseElementTypeRequests.empty());
    ASSERT_EQ(stub.displayNameRequests.size(), 1U);
    EXPECT_EQ(stub.displayNameRequests.at(0).token, firstTypeDefToken);
    EXPECT_FALSE(stub.displayNameRequests.at(0).hasArgs);

    const auto typeImports = GetImportsOfKind(m_imports, PDB::ImportsKind::ImportType);
    ASSERT_EQ(typeImports.size(), 2U);
    EXPECT_EQ(typeImports.at(0).token, unknownTypeSpecToken);
    EXPECT_TRUE(typeImports.at(0).displayName.empty());
    EXPECT_EQ(typeImports.at(1).displayName, "Namespace.FirstType");
}

// A TypeSpec entry whose signature cannot be parsed is skipped, while the next entry parses its signature into the
// cleared arguments storage and the cleared element type, and the other entries of the list are still resolved.
TEST_F(EvalDebugInfoHelpersTest, SkipsUnparsableTypeSpecImportAndClearsArguments)
{
    const std::vector<uint8_t> firstSignature{0x15, 0x12, 0x08, 0x0E};
    const std::vector<uint8_t> secondSignature{0x15, 0x12, 0x09, 0x0E};
    const mdTypeSpec firstTypeSpecToken = m_metaDataImport.AddTypeSpec(firstSignature);
    const mdTypeSpec secondTypeSpecToken = m_metaDataImport.AddTypeSpec(secondSignature);

    EvalDebugInfoStub &stub = GetStub();
    stub.imports.emplace(PDB::ImportsKind::AliasType,
                         std::vector<PDB::Imports>{MakeTypeAlias("FirstAlias", firstTypeSpecToken),
                                                   MakeTypeAlias("SecondAlias", secondTypeSpecToken)});
    stub.displayNames[firstTypeSpecToken] = "Namespace.FirstTypeSpec";
    stub.displayNames[secondTypeSpecToken] = "Namespace.SecondTypeSpec";
    stub.parseElementTypeArgs = {{"stale"}, {"int"}};
    stub.parseElementTypeResults = {E_INVALIDARG};

    CollectImports();

    ASSERT_EQ(stub.parseElementTypeRequests.size(), 2U);
    const EvalDebugInfoStub::ParseElementTypeRequest &firstParse = stub.parseElementTypeRequests.at(0);
    EXPECT_EQ(firstParse.signature, firstSignature);
    EXPECT_EQ(firstParse.argsBefore, 0U);
    EXPECT_TRUE(firstParse.elementTypeWasCleared);
    const EvalDebugInfoStub::ParseElementTypeRequest &secondParse = stub.parseElementTypeRequests.at(1);
    EXPECT_EQ(secondParse.signature, secondSignature);
    EXPECT_EQ(secondParse.argsBefore, 0U);
    EXPECT_TRUE(secondParse.elementTypeWasCleared);

    ASSERT_EQ(stub.displayNameRequests.size(), 1U);
    EXPECT_EQ(stub.displayNameRequests.at(0).token, secondTypeSpecToken);
    EXPECT_TRUE(stub.displayNameRequests.at(0).hasArgs);
    EXPECT_EQ(stub.displayNameRequests.at(0).args, std::vector<std::string>({"int"}));

    const auto aliasTypes = GetImportsOfKind(m_imports, PDB::ImportsKind::AliasType);
    ASSERT_EQ(aliasTypes.size(), 2U);
    EXPECT_EQ(aliasTypes.at(0).alias, "FirstAlias");
    EXPECT_TRUE(aliasTypes.at(0).displayName.empty());
    EXPECT_EQ(aliasTypes.at(1).alias, "SecondAlias");
    EXPECT_EQ(aliasTypes.at(1).displayName, "Namespace.SecondTypeSpec");
}

// The arguments storage is shared by the type import list and the type alias list, so the TypeSpec entry of the type
// alias list starts with the cleared arguments storage and the cleared element type.
TEST_F(EvalDebugInfoHelpersTest, ReusesArgumentStorageBetweenImportLists)
{
    const std::vector<uint8_t> importSignature{0x15, 0x12, 0x08, 0x0E};
    const std::vector<uint8_t> aliasSignature{0x15, 0x12, 0x09, 0x0E};
    const mdTypeSpec importTypeSpecToken = m_metaDataImport.AddTypeSpec(importSignature);
    const mdTypeSpec aliasTypeSpecToken = m_metaDataImport.AddTypeSpec(aliasSignature);

    EvalDebugInfoStub &stub = GetStub();
    stub.imports.emplace(PDB::ImportsKind::ImportNamespace,
                         std::vector<PDB::Imports>{MakeNamespaceImport(pDefaultNamespace)});
    stub.imports.emplace(PDB::ImportsKind::ImportType, std::vector<PDB::Imports>{MakeTypeImport(importTypeSpecToken)});
    stub.imports.emplace(PDB::ImportsKind::AliasType,
                         std::vector<PDB::Imports>{MakeTypeAlias("Alias", aliasTypeSpecToken)});
    stub.displayNames[importTypeSpecToken] = "System.Collections.Generic.List<int>";
    stub.displayNames[aliasTypeSpecToken] = "System.Collections.Generic.Dictionary<string, int>";
    stub.parseElementTypeArgs = {{"int"}, {"string"}};

    CollectImports();

    ASSERT_EQ(stub.parseElementTypeRequests.size(), 2U);
    const EvalDebugInfoStub::ParseElementTypeRequest &importParse = stub.parseElementTypeRequests.at(0);
    EXPECT_EQ(importParse.signature, importSignature);
    EXPECT_EQ(importParse.argsBefore, 0U);
    EXPECT_TRUE(importParse.elementTypeWasCleared);
    const EvalDebugInfoStub::ParseElementTypeRequest &aliasParse = stub.parseElementTypeRequests.at(1);
    EXPECT_EQ(aliasParse.signature, aliasSignature);
    EXPECT_EQ(aliasParse.argsBefore, 0U);
    EXPECT_TRUE(aliasParse.elementTypeWasCleared);

    ASSERT_EQ(stub.displayNameRequests.size(), 2U);
    EXPECT_EQ(stub.displayNameRequests.at(0).token, importTypeSpecToken);
    EXPECT_TRUE(stub.displayNameRequests.at(0).hasArgs);
    EXPECT_EQ(stub.displayNameRequests.at(0).args, std::vector<std::string>({"int"}));
    EXPECT_EQ(stub.displayNameRequests.at(1).token, aliasTypeSpecToken);
    EXPECT_TRUE(stub.displayNameRequests.at(1).hasArgs);
    EXPECT_EQ(stub.displayNameRequests.at(1).args, std::vector<std::string>({"string"}));

    const auto typeImports = GetImportsOfKind(m_imports, PDB::ImportsKind::ImportType);
    ASSERT_EQ(typeImports.size(), 1U);
    EXPECT_EQ(typeImports.at(0).displayName, "System.Collections.Generic.List<int>");
    const auto aliasTypes = GetImportsOfKind(m_imports, PDB::ImportsKind::AliasType);
    ASSERT_EQ(aliasTypes.size(), 1U);
    EXPECT_EQ(aliasTypes.at(0).alias, "Alias");
    EXPECT_EQ(aliasTypes.at(0).token, aliasTypeSpecToken);
    EXPECT_EQ(aliasTypes.at(0).displayName, "System.Collections.Generic.Dictionary<string, int>");
}

// An entry whose display name cannot be resolved keeps an empty display name, while the other entries of the list
// are still resolved.
TEST_F(EvalDebugInfoHelpersTest, ContinuesWhenDisplayNameCannotBeResolved)
{
    EvalDebugInfoStub &stub = GetStub();
    stub.imports.emplace(PDB::ImportsKind::ImportType, std::vector<PDB::Imports>{MakeTypeImport(firstTypeDefToken),
                                                                                 MakeTypeImport(secondTypeDefToken)});
    stub.displayNames[secondTypeDefToken] = "Namespace.SecondType";

    CollectImports();

    ASSERT_EQ(stub.displayNameRequests.size(), 2U);
    EXPECT_EQ(stub.displayNameRequests.at(0).token, firstTypeDefToken);
    EXPECT_EQ(stub.displayNameRequests.at(1).token, secondTypeDefToken);

    const auto typeImports = GetImportsOfKind(m_imports, PDB::ImportsKind::ImportType);
    ASSERT_EQ(typeImports.size(), 2U);
    EXPECT_TRUE(typeImports.at(0).displayName.empty());
    EXPECT_EQ(typeImports.at(1).displayName, "Namespace.SecondType");
}

// A module whose metadata import cannot be read reports the imports without display names, and the default "System"
// namespace is added to the imports of the code point.
TEST_F(EvalDebugInfoHelpersTest, KeepsImportsWhenMetadataInterfaceIsUnavailable)
{
    EvalDebugInfoStub &stub = GetStub();
    stub.imports.emplace(PDB::ImportsKind::ImportType, std::vector<PDB::Imports>{MakeTypeImport(firstTypeDefToken)});
    stub.displayNames[firstTypeDefToken] = "Namespace.FirstType";
    m_module.getMetaDataInterfaceResult = E_FAIL;

    CollectImports();

    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
    EXPECT_TRUE(stub.parseElementTypeRequests.empty());
    EXPECT_TRUE(stub.displayNameRequests.empty());
    EXPECT_EQ(m_imports.size(), 2U);
    ExpectSystemNamespace(m_imports);
    const auto typeImports = GetImportsOfKind(m_imports, PDB::ImportsKind::ImportType);
    ASSERT_EQ(typeImports.size(), 1U);
    EXPECT_EQ(typeImports.at(0).token, firstTypeDefToken);
    EXPECT_TRUE(typeImports.at(0).displayName.empty());
}

} // unnamed namespace
