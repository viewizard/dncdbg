// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Modules of the metadata layer (src/metadata/modules.cpp).
//
// GetModuleMvid() reads the MVID of a module from its metadata scope, GetModuleFilePath() builds the module file path
// from the debugging API module name (and resolves the /proc/self prefix of Tizen module paths to the debuggee
// process ID), and LoadModuleMetadata() fills the metadata of a module: the JIT compiler flags and the JMC status of a
// loaded module, the module identifier and the native address range. The module registry keeps the loaded modules for
// the `modules` DAP request (GetModules()) and for the module unload callback (RemoveModule()), and the module walk
// (ForEachModule(), GetModuleWithName()) traverses the assemblies of the application domain of the debuggee.
//
// The metadata is served by MetadataTestUtil::FakeMetaDataImport. The module hierarchy of the walk is built from
// MetadataTestUtil::FakeThread, FakeProcess, FakeAppDomain and FakeAssembly, which enumerate the fake objects that a
// test links to the doubles (see metadata_test_util.h and helpers_test_util.h). The output events of the metadata
// load are captured from the protocol stream (see protocol/dap_events.cpp).

#include "config/config.h"
#include "metadata/attributes.h"
#include "metadata/modules.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include "unit-tests/protocol/protocol_test_util.h"
#include "utils/hresult.h"
#include "utils/print.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <gtest/gtest.h>
#include <json/json.hpp>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace
{

using nlohmann::json;

namespace Config = DNCDbg::Config;
namespace Modules = DNCDbg::Modules;

using DNCDbg::DebuggerAttribute;
using DNCDbg::Module;
using DNCDbg::PrintGUID;
using DNCDbg::S_CAN_EXIT;
using DNCDbg::SymbolStatus;
using DNCDbg::ToRelease;
using DNCDbg::ToUtf16;
using DNCDbg::WSTRING;

using MetadataTestUtil::FakeAppDomain;
using MetadataTestUtil::FakeAssembly;
using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeProcess;
using MetadataTestUtil::FakeThread;

using ProtocolTestUtil::ParseMessages;
using ProtocolTestUtil::ProtocolMessage;
using ProtocolTestUtil::StdoutCapture;

// -----------------------------------------------------------------------------
// Test data
// -----------------------------------------------------------------------------

// MVID of the metadata scope of the fake modules. The value is not meaningful for the module layer; it only keeps
// the module identifier apart from the zero GUID.
constexpr GUID testMvid{0x01020304U, 0x0506U, 0x0708U, {0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10}};
constexpr std::string_view testMvidText = "01020304-0506-0708-090a-0b0c0d0e0f10";

// MVIDs of the fake modules of the registry tests, which tell the registered modules apart.
constexpr GUID firstMvid{0x11111111U, 0x1111U, 0x1111U, {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11}};
constexpr GUID secondMvid{0x22222222U, 0x2222U, 0x2222U, {0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22}};

// The native image of the fake modules of the metadata load tests and the address range that the module layer builds
// from it. AddrToString() pads every address to 16 hexadecimal digits.
constexpr CORDB_ADDRESS testModuleBaseAddress = 0x7F0000000000ULL;
constexpr uint32_t testModuleSize = 0x2000U;
constexpr std::string_view testModuleAddressRange = "0x00007f0000000000-0x00007f0000002000";

// The stack buffer of GetModuleFilePath() holds 256 characters, including the null terminator, so a module path of
// 255 characters fits it and a path of 256 characters needs the heap buffer.
constexpr size_t maxStackPathLength = 255;
constexpr size_t firstHeapPathLength = 256;

// The process identifier of the fake debuggee of the module path tests.
constexpr DWORD testProcessId = 4321;

// -----------------------------------------------------------------------------
// Test helpers
// -----------------------------------------------------------------------------

// Returns a module path of the given length that starts with "/opt/" and ends with ".dll". The length must be
// greater than the combined length of the prefix and the extension.
std::string MakeModulePath(size_t length)
{
    constexpr std::string_view prefix = "/opt/";
    constexpr std::string_view extension = ".dll";
    std::string path(prefix);
    path.append(length - prefix.size() - extension.size(), 'a');
    path += extension;
    return path;
}

// A fake debuggee of the module walk: a thread of a process with one application domain. The objects are stored in
// deques, so the pointers between them stay valid when a test adds more modules or assemblies.
struct ModuleWalkTarget
{
    ModuleWalkTarget()
    {
        thread.pProcess = &process;
        process.appDomainEnum.appDomains.push_back(&appDomain);
    }

    // Adds a module with the given file path to the debuggee and returns it. The module has no assembly until a test
    // links it to one.
    FakeModule &AddModule(const WSTRING &name)
    {
        modules.emplace_back();
        FakeModule &module = modules.back();
        module.name = name;
        return module;
    }

    // Adds an assembly with no modules to the application domain and returns it.
    FakeAssembly &AddAssembly()
    {
        assemblies.emplace_back();
        FakeAssembly &assembly = assemblies.back();
        appDomain.assemblyEnum.assemblies.push_back(&assembly);
        return assembly;
    }

    // Adds an assembly with a single module of the given file path to the application domain and returns the module.
    // The assemblies are enumerated in the order the modules are added.
    FakeModule &AddAssemblyWithModule(const WSTRING &name)
    {
        FakeModule &module = AddModule(name);
        FakeAssembly &assembly = AddAssembly();
        assembly.moduleEnum.modules.push_back(&module);
        return module;
    }

    FakeThread thread;
    FakeProcess process;
    FakeAppDomain appDomain;
    std::deque<FakeAssembly> assemblies;
    std::deque<FakeModule> modules;
};

// A fake module that reports the given MVID through its metadata import.
struct ModuleWithMvid
{
    explicit ModuleWithMvid(const GUID &mvid)
    {
        metadataImport.mvid = mvid;
        module.pMetaDataImport = &metadataImport;
    }

    FakeMetaDataImport metadataImport;
    FakeModule module;
};

// Registers `count` modules in the module registry. The identifier of a module is its index and the name is the
// index with the "module" prefix, so a test can tell the modules apart.
void RegisterModules(size_t count)
{
    for (size_t index = 0; index < count; ++index)
    {
        Module &module = Modules::GetNewModuleRef();
        module.id = std::to_string(index);
        module.name = "module" + std::to_string(index);
    }
}

// Returns the identifiers of the given modules, in the order of the vector.
std::vector<std::string> GetModuleIds(const std::vector<Module> &modules)
{
    std::vector<std::string> ids;
    ids.reserve(modules.size());
    for (const Module &module : modules)
    {
        ids.push_back(module.id);
    }
    return ids;
}

// Walks the modules of `target` with a callback that records every visited module and returns S_OK. The result of
// the walk is returned through `walkResult`.
std::vector<ICorDebugModule *> CollectModules(ModuleWalkTarget &target, HRESULT &walkResult)
{
    std::vector<ICorDebugModule *> visitedModules;
    walkResult = Modules::ForEachModule(&target.thread, [&](ICorDebugModule *pModule) -> HRESULT
    {
        visitedModules.push_back(pModule);
        return S_OK;
    });
    return visitedModules;
}

// -----------------------------------------------------------------------------
// GetModuleMvid()
// -----------------------------------------------------------------------------

TEST(GetModuleMvidTest, FormatsMvidOfModuleMetadata)
{
    FakeMetaDataImport metadataImport;
    metadataImport.mvid = testMvid;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;

    std::string mvid;
    EXPECT_EQ(Modules::GetModuleMvid(&module, mvid), S_OK);
    EXPECT_EQ(mvid, testMvidText);
    // The metadata import reference taken by the call is released before the call returns.
    EXPECT_EQ(metadataImport.m_refCount, 1U);
}

TEST(GetModuleMvidTest, FailsWithoutModuleMetadata)
{
    FakeModule module;

    std::string mvid = "unchanged";
    EXPECT_EQ(Modules::GetModuleMvid(&module, mvid), E_NOINTERFACE);
    EXPECT_EQ(mvid, "unchanged");
}

TEST(GetModuleMvidTest, FailsWhenMetadataInterfaceRequestFails)
{
    FakeMetaDataImport metadataImport;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;
    module.metaDataInterfaceResult = E_FAIL;

    std::string mvid = "unchanged";
    EXPECT_EQ(Modules::GetModuleMvid(&module, mvid), E_FAIL);
    EXPECT_EQ(mvid, "unchanged");
}

TEST(GetModuleMvidTest, FailsWhenScopePropertiesCannotBeRead)
{
    FakeMetaDataImport metadataImport;
    metadataImport.getScopePropsResult = E_FAIL;
    FakeModule module;
    module.pMetaDataImport = &metadataImport;

    std::string mvid = "unchanged";
    EXPECT_EQ(Modules::GetModuleMvid(&module, mvid), E_FAIL);
    EXPECT_EQ(mvid, "unchanged");
    EXPECT_EQ(metadataImport.m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// GetModuleFilePath()
// -----------------------------------------------------------------------------

TEST(GetModuleFilePathTest, ReturnsPathOfModule)
{
    FakeModule module;
    module.name = W("/usr/share/dotnet/App.dll");

    EXPECT_EQ(Modules::GetModuleFilePath(&module), "/usr/share/dotnet/App.dll");
}

TEST(GetModuleFilePathTest, ConvertsNonAsciiPathToUtf8)
{
    FakeModule module;
    module.name = W("/tmp/caf\u00e9.dll");

    EXPECT_EQ(Modules::GetModuleFilePath(&module), "/tmp/caf\xc3\xa9.dll");
}

TEST(GetModuleFilePathTest, ReturnsEmptyPathForEmptyModuleName)
{
    FakeModule module;

    EXPECT_TRUE(Modules::GetModuleFilePath(&module).empty());
}

TEST(GetModuleFilePathTest, ReturnsEmptyPathWhenNameLengthCannotBeRead)
{
    FakeModule module;
    module.name = W("/opt/App.dll");
    module.getNameResult = E_FAIL;

    EXPECT_TRUE(Modules::GetModuleFilePath(&module).empty());
}

TEST(GetModuleFilePathTest, ReturnsEmptyPathWhenNameCannotBeRead)
{
    FakeModule module;
    module.name = W("/opt/App.dll");
    module.getNameFetchResult = E_FAIL;

    EXPECT_TRUE(Modules::GetModuleFilePath(&module).empty());
}

TEST(GetModuleFilePathTest, ReadsPathAtStackBufferLimit)
{
    const std::string path = MakeModulePath(maxStackPathLength);
    FakeModule module;
    module.name = ToUtf16(path);

    EXPECT_EQ(Modules::GetModuleFilePath(&module), path);
}

TEST(GetModuleFilePathTest, ReadsPathThatDoesNotFitStackBuffer)
{
    const std::string path = MakeModulePath(firstHeapPathLength);
    FakeModule module;
    module.name = ToUtf16(path);

    EXPECT_EQ(Modules::GetModuleFilePath(&module), path);
}

TEST(GetModuleFilePathTest, KeepsPathWithSimilarPrefix)
{
    FakeModule module;
    module.name = W("/proc/selfish/App.dll");

    EXPECT_EQ(Modules::GetModuleFilePath(&module), "/proc/selfish/App.dll");
}

TEST(GetModuleFilePathTest, ReplacesSelfWithProcessId)
{
    FakeProcess process;
    process.processId = testProcessId;
    FakeModule module;
    module.pProcess = &process;
    module.name = W("/proc/self/fd/8/bin/Xamarin.Forms.Platform.dll");

    EXPECT_EQ(Modules::GetModuleFilePath(&module), "/proc/4321/fd/8/bin/Xamarin.Forms.Platform.dll");
    // The process reference taken by the call is released before the call returns.
    EXPECT_EQ(process.m_refCount, 1U);
}

TEST(GetModuleFilePathTest, BuildsPathWithLargestProcessId)
{
    FakeProcess process;
    process.processId = std::numeric_limits<DWORD>::max();
    FakeModule module;
    module.pProcess = &process;
    module.name = W("/proc/self/fd/8/bin/App.dll");

    EXPECT_EQ(Modules::GetModuleFilePath(&module), "/proc/4294967295/fd/8/bin/App.dll");
}

TEST(GetModuleFilePathTest, ReplacesSelfInPathWithoutNestedPath)
{
    FakeProcess process;
    process.processId = testProcessId;
    FakeModule module;
    module.pProcess = &process;
    module.name = W("/proc/self/");

    EXPECT_EQ(Modules::GetModuleFilePath(&module), "/proc/4321/");
}

TEST(GetModuleFilePathTest, ReturnsEmptyPathWhenProcessQueryFails)
{
    FakeModule module;
    module.name = W("/proc/self/App.dll");

    EXPECT_TRUE(Modules::GetModuleFilePath(&module).empty());
}

TEST(GetModuleFilePathTest, ReturnsEmptyPathWhenProcessRequestFails)
{
    FakeProcess process;
    FakeModule module;
    module.pProcess = &process;
    module.getProcessResult = E_FAIL;
    module.name = W("/proc/self/App.dll");

    EXPECT_TRUE(Modules::GetModuleFilePath(&module).empty());
    EXPECT_EQ(process.m_refCount, 1U);
}

TEST(GetModuleFilePathTest, ReturnsEmptyPathWhenProcessIdCannotBeRead)
{
    FakeProcess process;
    process.getIDResult = E_FAIL;
    FakeModule module;
    module.pProcess = &process;
    module.name = W("/proc/self/App.dll");

    EXPECT_TRUE(Modules::GetModuleFilePath(&module).empty());
    EXPECT_EQ(process.m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// LoadModuleMetadata()
// -----------------------------------------------------------------------------

// A module metadata load target: the fake module, the metadata import that serves the metadata of the module and the
// module record that LoadModuleMetadata() fills.
struct ModuleMetadataTarget
{
    ModuleMetadataTarget()
    {
        metadataImport.mvid = testMvid;
        fakeModule.pMetaDataImport = &metadataImport;
        module.name = "App.dll";
        fakeModule.baseAddress = testModuleBaseAddress;
        fakeModule.size = testModuleSize;
    }

    FakeMetaDataImport metadataImport;
    FakeModule fakeModule;
    Module module;
};

// A module metadata load test. The protocol stream capture collects the output events that the metadata load emits.
class LoadModuleMetadataTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        Config::SetJustMyCode(true);
        Config::SetSuppressJITOptimizations(false);
        m_capture.Start();
    }

    void TearDown() override
    {
        // Restores the debugger options, so a test that changed them does not affect the other tests.
        Config::SetJustMyCode(true);
        Config::SetSuppressJITOptimizations(false);
        static_cast<void>(m_capture.Stop());
    }

    // Stops the capture and returns the bodies of the DAP output events that the metadata load emitted. The caller
    // checks the events without the capture redirecting the test output.
    [[nodiscard]] std::vector<json> TakeOutputEvents()
    {
        const std::vector<ProtocolMessage> messages = ParseMessages(m_capture.Stop());

        std::vector<json> events;
        events.reserve(messages.size());
        for (const ProtocolMessage &protocolMessage : messages)
        {
            EXPECT_EQ(protocolMessage.message.value("type", std::string()), "event");
            EXPECT_EQ(protocolMessage.message.value("event", std::string()), "output");
            events.push_back(protocolMessage.message.value("body", json::object()));
        }
        return events;
    }

  private:

    StdoutCapture m_capture;
};

TEST_F(LoadModuleMetadataTest, LoadedModuleDisablesOptimizationAndEnablesUserCode)
{
    Config::SetJustMyCode(false);
    ModuleMetadataTarget target;
    target.module.symbolStatus = SymbolStatus::Loaded;

    Modules::LoadModuleMetadata(&target.fakeModule, target.module);

    const std::vector<json> events = TakeOutputEvents();

    const std::vector<DWORD> expectedJitFlags{static_cast<DWORD>(CORDEBUG_JIT_DISABLE_OPTIMIZATION)};
    EXPECT_EQ(target.fakeModule.module2.setJITCompilerFlagsCalls, expectedJitFlags);
    const std::vector<BOOL> expectedJmcCalls{TRUE};
    EXPECT_EQ(target.fakeModule.module2.setJMCStatusCalls, expectedJmcCalls);
    EXPECT_EQ(target.fakeModule.module2.jmcStatus, TRUE);
    EXPECT_TRUE(target.module.isUserCode);
    EXPECT_FALSE(target.module.isOptimized);
    EXPECT_EQ(target.module.id, testMvidText);
    EXPECT_EQ(target.module.addressRange, testModuleAddressRange);
    // JustMyCode is disabled, so the module types are not scanned for the non-user code attributes.
    EXPECT_TRUE(target.metadataImport.requestedEnumBatchSizes.empty());
    EXPECT_EQ(target.fakeModule.module2.m_refCount, 1U);
    EXPECT_EQ(target.metadataImport.m_refCount, 1U);
    EXPECT_TRUE(events.empty());
}

TEST_F(LoadModuleMetadataTest, LoadedModuleDisablesJMCAttributesOfNonUserCodeType)
{
    ModuleMetadataTarget target;
    target.module.symbolStatus = SymbolStatus::Loaded;

    // A type marked with DebuggerNonUserCodeAttribute: the JMC setup disables the class.
    const mdTypeDef typeDef = target.metadataImport.AddTypeDef(W("Ns.Generated"));
    const mdTypeRef attributeType = target.metadataImport.AddTypeRef(DebuggerAttribute::GetNonUserCode());
    const mdMemberRef attributeCtor = target.metadataImport.AddMemberRef(attributeType, W(".ctor"));
    target.metadataImport.AddCustomAttribute(typeDef, attributeCtor, {});
    FakeClass typeClass;
    typeClass.pModule = &target.fakeModule;
    typeClass.token = typeDef;
    target.fakeModule.classes[typeDef] = &typeClass;

    Modules::LoadModuleMetadata(&target.fakeModule, target.module);

    const std::vector<json> events = TakeOutputEvents();

    const std::vector<BOOL> expectedClassCalls{FALSE};
    EXPECT_EQ(typeClass.class2.setJMCStatusCalls, expectedClassCalls);
    EXPECT_FALSE(typeClass.class2.jmcStatus);
    EXPECT_TRUE(target.module.isUserCode);
    EXPECT_TRUE(events.empty());
}

TEST_F(LoadModuleMetadataTest, LoadedModuleReportsReleaseBuildWhenJMCCannotBeSet)
{
    ModuleMetadataTarget target;
    target.module.symbolStatus = SymbolStatus::Loaded;
    target.fakeModule.module2.setJMCStatusResult = CORDBG_E_CANT_SET_TO_JMC;

    Modules::LoadModuleMetadata(&target.fakeModule, target.module);

    const std::vector<json> events = TakeOutputEvents();

    const std::vector<BOOL> expectedJmcCalls{TRUE};
    EXPECT_EQ(target.fakeModule.module2.setJMCStatusCalls, expectedJmcCalls);
    EXPECT_FALSE(target.module.isUserCode);
    // The module JMC status could not be enabled, so the module types are not examined.
    EXPECT_TRUE(target.metadataImport.requestedEnumBatchSizes.empty());

    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events.at(0).at("category"), "stderr");
    EXPECT_EQ(events.at(0).at("output"),
              "You are debugging a Release build of App.dll. Disabling JIT optimizations failed, in some cases "
              "(e.g. attach) this results in a degraded debugging experience (e.g. breakpoints will not be hit).\n");
    EXPECT_EQ(events.at(0).size(), 2U);
}

TEST_F(LoadModuleMetadataTest, LoadedModuleStaysSilentWhenJMCCannotBeSet)
{
    ModuleMetadataTarget target;
    target.module.symbolStatus = SymbolStatus::Loaded;
    target.fakeModule.module2.setJMCStatusResult = E_FAIL;

    Modules::LoadModuleMetadata(&target.fakeModule, target.module);

    const std::vector<json> events = TakeOutputEvents();

    EXPECT_FALSE(target.module.isUserCode);
    EXPECT_TRUE(target.metadataImport.requestedEnumBatchSizes.empty());
    EXPECT_TRUE(events.empty());
}

TEST_F(LoadModuleMetadataTest, LoadedModuleWithoutModule2DoesNotEnableUserCode)
{
    ModuleMetadataTarget target;
    target.module.symbolStatus = SymbolStatus::Loaded;
    target.fakeModule.supportModule2 = false;
    target.module.isOptimized = false;

    Modules::LoadModuleMetadata(&target.fakeModule, target.module);

    const std::vector<json> events = TakeOutputEvents();

    EXPECT_TRUE(target.fakeModule.module2.setJITCompilerFlagsCalls.empty());
    EXPECT_TRUE(target.fakeModule.module2.setJMCStatusCalls.empty());
    EXPECT_FALSE(target.module.isUserCode);
    // The optimization state of the module cannot be read without ICorDebugModule2.
    EXPECT_FALSE(target.module.isOptimized);
    EXPECT_EQ(target.module.id, testMvidText);
    EXPECT_EQ(target.module.addressRange, testModuleAddressRange);
    EXPECT_TRUE(events.empty());
}

TEST_F(LoadModuleMetadataTest, LoadedModuleContinuesWhenDisableOptimizationFails)
{
    ModuleMetadataTarget target;
    target.module.symbolStatus = SymbolStatus::Loaded;
    target.fakeModule.module2.setJITCompilerFlagsResult = E_FAIL;

    Modules::LoadModuleMetadata(&target.fakeModule, target.module);

    const std::vector<json> events = TakeOutputEvents();

    const std::vector<BOOL> expectedJmcCalls{TRUE};
    EXPECT_EQ(target.fakeModule.module2.setJMCStatusCalls, expectedJmcCalls);
    EXPECT_TRUE(target.module.isUserCode);
    // The JIT compiler flags of the module did not change, so the module is still optimized.
    EXPECT_TRUE(target.module.isOptimized);
    EXPECT_TRUE(events.empty());
}

TEST_F(LoadModuleMetadataTest, ReportsOptimizedModuleForDefaultJitFlags)
{
    ModuleMetadataTarget target;
    target.module.symbolStatus = SymbolStatus::Skipped;

    Modules::LoadModuleMetadata(&target.fakeModule, target.module);

    const std::vector<json> events = TakeOutputEvents();

    // CORDEBUG_JIT_DEFAULT keeps the optimization enabled, so the module must not be reported as not optimized.
    EXPECT_TRUE(target.module.isOptimized);
    EXPECT_TRUE(target.fakeModule.module2.setJITCompilerFlagsCalls.empty());
    EXPECT_TRUE(target.fakeModule.module2.setJMCStatusCalls.empty());
    EXPECT_FALSE(target.module.isUserCode);
    EXPECT_TRUE(events.empty());
}

TEST_F(LoadModuleMetadataTest, ReportsNotOptimizedModuleForDisabledOptimizationJitFlags)
{
    ModuleMetadataTarget target;
    constexpr std::array jitCompilerFlagsSet{static_cast<DWORD>(CORDEBUG_JIT_DISABLE_OPTIMIZATION),
                                             static_cast<DWORD>(CORDEBUG_JIT_ENABLE_ENC)};
    for (const DWORD jitCompilerFlags : jitCompilerFlagsSet)
    {
        target.module.symbolStatus = SymbolStatus::Skipped;
        target.fakeModule.module2.jitCompilerFlags = jitCompilerFlags;
        target.module.isOptimized = true;

        Modules::LoadModuleMetadata(&target.fakeModule, target.module);

        EXPECT_FALSE(target.module.isOptimized) << jitCompilerFlags;
    }

    const std::vector<json> events = TakeOutputEvents();
    EXPECT_TRUE(events.empty());
}

TEST_F(LoadModuleMetadataTest, KeepsOptimizationStateWhenJitFlagsCannotBeRead)
{
    ModuleMetadataTarget target;
    target.module.symbolStatus = SymbolStatus::Skipped;
    target.module.isOptimized = false;
    target.fakeModule.module2.getJITCompilerFlagsResult = E_FAIL;

    Modules::LoadModuleMetadata(&target.fakeModule, target.module);

    const std::vector<json> events = TakeOutputEvents();
    EXPECT_FALSE(target.module.isOptimized);
    EXPECT_TRUE(events.empty());
}

TEST_F(LoadModuleMetadataTest, SkippedModuleDisablesOptimizationWhenSuppressJitOptimizationsIsEnabled)
{
    Config::SetSuppressJITOptimizations(true);
    ModuleMetadataTarget target;
    target.module.symbolStatus = SymbolStatus::Skipped;

    Modules::LoadModuleMetadata(&target.fakeModule, target.module);

    const std::vector<json> events = TakeOutputEvents();

    const std::vector<DWORD> expectedJitFlags{static_cast<DWORD>(CORDEBUG_JIT_DISABLE_OPTIMIZATION)};
    EXPECT_EQ(target.fakeModule.module2.setJITCompilerFlagsCalls, expectedJitFlags);
    EXPECT_FALSE(target.module.isOptimized);
    EXPECT_FALSE(target.module.isUserCode);
    EXPECT_TRUE(target.fakeModule.module2.setJMCStatusCalls.empty());
    EXPECT_TRUE(target.metadataImport.requestedEnumBatchSizes.empty());
    EXPECT_TRUE(events.empty());
}

TEST_F(LoadModuleMetadataTest, NotFoundModuleDisablesOptimizationWhenSuppressJitOptimizationsIsEnabled)
{
    Config::SetSuppressJITOptimizations(true);
    ModuleMetadataTarget target;
    target.module.symbolStatus = SymbolStatus::NotFound;

    Modules::LoadModuleMetadata(&target.fakeModule, target.module);

    const std::vector<json> events = TakeOutputEvents();

    const std::vector<DWORD> expectedJitFlags{static_cast<DWORD>(CORDEBUG_JIT_DISABLE_OPTIMIZATION)};
    EXPECT_EQ(target.fakeModule.module2.setJITCompilerFlagsCalls, expectedJitFlags);
    EXPECT_FALSE(target.module.isOptimized);
    EXPECT_FALSE(target.module.isUserCode);
    EXPECT_TRUE(target.fakeModule.module2.setJMCStatusCalls.empty());
    EXPECT_TRUE(events.empty());
}

TEST_F(LoadModuleMetadataTest, ModuleWithoutModule2IgnoresSuppressJitOptimizations)
{
    Config::SetSuppressJITOptimizations(true);
    ModuleMetadataTarget target;
    target.module.symbolStatus = SymbolStatus::Skipped;
    target.fakeModule.supportModule2 = false;

    Modules::LoadModuleMetadata(&target.fakeModule, target.module);

    const std::vector<json> events = TakeOutputEvents();

    EXPECT_TRUE(target.fakeModule.module2.setJITCompilerFlagsCalls.empty());
    EXPECT_TRUE(target.module.isOptimized);
    EXPECT_TRUE(events.empty());
}

TEST_F(LoadModuleMetadataTest, ReportsMissingMvid)
{
    ModuleMetadataTarget target;
    target.module.symbolStatus = SymbolStatus::Skipped;
    target.fakeModule.metaDataInterfaceResult = E_FAIL;

    Modules::LoadModuleMetadata(&target.fakeModule, target.module);

    const std::vector<json> events = TakeOutputEvents();

    EXPECT_TRUE(target.module.id.empty());
    EXPECT_EQ(target.module.addressRange, testModuleAddressRange);

    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events.at(0).at("category"), "stderr");
    EXPECT_EQ(events.at(0).at("output"), "Could not calculate module ID for module App.dll.\n");
}

TEST_F(LoadModuleMetadataTest, ReportsMissingBaseAddress)
{
    ModuleMetadataTarget target;
    target.module.symbolStatus = SymbolStatus::Skipped;
    target.fakeModule.getBaseAddressResult = E_FAIL;

    Modules::LoadModuleMetadata(&target.fakeModule, target.module);

    const std::vector<json> events = TakeOutputEvents();

    EXPECT_EQ(target.module.id, testMvidText);
    EXPECT_TRUE(target.module.addressRange.empty());

    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events.at(0).at("category"), "stderr");
    EXPECT_EQ(events.at(0).at("output"), "Could not calculate module address range.\n");
}

TEST_F(LoadModuleMetadataTest, ReportsMissingModuleSize)
{
    ModuleMetadataTarget target;
    target.module.symbolStatus = SymbolStatus::Skipped;
    target.fakeModule.getSizeResult = E_FAIL;

    Modules::LoadModuleMetadata(&target.fakeModule, target.module);

    const std::vector<json> events = TakeOutputEvents();

    EXPECT_EQ(target.module.id, testMvidText);
    EXPECT_TRUE(target.module.addressRange.empty());

    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events.at(0).at("category"), "stderr");
    EXPECT_EQ(events.at(0).at("output"), "Could not calculate module address range.\n");
}

TEST_F(LoadModuleMetadataTest, ReplacesAddressRangeOfModule)
{
    ModuleMetadataTarget target;
    target.module.symbolStatus = SymbolStatus::Skipped;
    target.fakeModule.baseAddress = 0;
    target.fakeModule.size = 0;
    target.module.addressRange = "stale";

    Modules::LoadModuleMetadata(&target.fakeModule, target.module);

    const std::vector<json> events = TakeOutputEvents();

    EXPECT_EQ(target.module.addressRange, "0x0000000000000000-0x0000000000000000");
    EXPECT_TRUE(events.empty());
}

// -----------------------------------------------------------------------------
// Module registry: GetNewModuleRef(), RemoveModule(), GetModules(), Cleanup()
// -----------------------------------------------------------------------------

// A module registry test. The registry is a process-wide state of the module layer, so every test starts and ends
// with an empty registry.
class ModuleRegistryTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        Modules::Cleanup();
    }

    void TearDown() override
    {
        Modules::Cleanup();
    }
};

TEST_F(ModuleRegistryTest, GetNewModuleRefReturnsDefaultModule)
{
    const Module &module = Modules::GetNewModuleRef();

    EXPECT_TRUE(module.id.empty());
    EXPECT_TRUE(module.name.empty());
    EXPECT_TRUE(module.path.empty());
    EXPECT_TRUE(module.isOptimized);
    EXPECT_FALSE(module.isUserCode);
    EXPECT_EQ(module.symbolStatus, SymbolStatus::Skipped);
    EXPECT_TRUE(module.symbolFilePath.empty());
    EXPECT_TRUE(module.addressRange.empty());
}

TEST_F(ModuleRegistryTest, GetNewModuleRefAppendsModuleAndKeepsReferencesStable)
{
    Module &firstModule = Modules::GetNewModuleRef();
    firstModule.id = "first";

    Module &secondModule = Modules::GetNewModuleRef();

    EXPECT_EQ(firstModule.id, "first");
    EXPECT_TRUE(secondModule.id.empty());
    EXPECT_NE(&firstModule, &secondModule);

    std::vector<Module> modules;
    size_t totalModules = 0;
    Modules::GetModules(0, 0, modules, totalModules);
    EXPECT_EQ(totalModules, 2U);
    const std::vector<std::string> expectedIds{"first", ""};
    EXPECT_EQ(GetModuleIds(modules), expectedIds);
}

TEST_F(ModuleRegistryTest, RemoveModuleRemovesMatchingModule)
{
    ModuleWithMvid secondTarget(secondMvid);

    Module &firstEntry = Modules::GetNewModuleRef();
    firstEntry.id = PrintGUID(firstMvid);
    firstEntry.name = "first";
    Module &secondEntry = Modules::GetNewModuleRef();
    secondEntry.id = PrintGUID(secondMvid);
    secondEntry.name = "second";
    secondEntry.path = "/app/Second.dll";
    secondEntry.isUserCode = true;

    Module removedModule;
    EXPECT_EQ(Modules::RemoveModule(&secondTarget.module, removedModule), S_OK);
    EXPECT_EQ(removedModule.id, PrintGUID(secondMvid));
    EXPECT_EQ(removedModule.name, "second");
    EXPECT_EQ(removedModule.path, "/app/Second.dll");
    EXPECT_TRUE(removedModule.isUserCode);

    std::vector<Module> modules;
    size_t totalModules = 0;
    Modules::GetModules(0, 0, modules, totalModules);
    EXPECT_EQ(totalModules, 1U);
    const std::vector<std::string> expectedIds{PrintGUID(firstMvid)};
    EXPECT_EQ(GetModuleIds(modules), expectedIds);
}

TEST_F(ModuleRegistryTest, RemoveModuleRemovesOnlyFirstModuleWithMvid)
{
    ModuleWithMvid target(firstMvid);

    Module &firstEntry = Modules::GetNewModuleRef();
    firstEntry.id = PrintGUID(firstMvid);
    firstEntry.name = "first";
    Module &secondEntry = Modules::GetNewModuleRef();
    secondEntry.id = PrintGUID(firstMvid);
    secondEntry.name = "second";

    Module removedModule;
    EXPECT_EQ(Modules::RemoveModule(&target.module, removedModule), S_OK);
    EXPECT_EQ(removedModule.name, "first");

    std::vector<Module> modules;
    size_t totalModules = 0;
    Modules::GetModules(0, 0, modules, totalModules);
    EXPECT_EQ(totalModules, 1U);
    ASSERT_EQ(modules.size(), 1U);
    EXPECT_EQ(modules.at(0).name, "second");
}

TEST_F(ModuleRegistryTest, RemoveModuleFailsForUnknownModule)
{
    ModuleWithMvid target(firstMvid);
    Module &entry = Modules::GetNewModuleRef();
    entry.id = PrintGUID(secondMvid);

    Module removedModule;
    removedModule.id = "unchanged";
    EXPECT_EQ(Modules::RemoveModule(&target.module, removedModule), E_INVALIDARG);
    EXPECT_EQ(removedModule.id, "unchanged");

    std::vector<Module> modules;
    size_t totalModules = 0;
    Modules::GetModules(0, 0, modules, totalModules);
    EXPECT_EQ(totalModules, 1U);
}

TEST_F(ModuleRegistryTest, RemoveModuleFailsInEmptyRegistry)
{
    ModuleWithMvid target(firstMvid);

    Module removedModule;
    EXPECT_EQ(Modules::RemoveModule(&target.module, removedModule), E_INVALIDARG);
}

TEST_F(ModuleRegistryTest, RemoveModuleFailsWithoutModuleMetadata)
{
    FakeModule module;
    Module &entry = Modules::GetNewModuleRef();
    entry.id = PrintGUID(firstMvid);

    Module removedModule;
    EXPECT_EQ(Modules::RemoveModule(&module, removedModule), E_NOINTERFACE);

    std::vector<Module> modules;
    size_t totalModules = 0;
    Modules::GetModules(0, 0, modules, totalModules);
    EXPECT_EQ(totalModules, 1U);
}

TEST_F(ModuleRegistryTest, GetModulesReturnsAllModulesForZeroCount)
{
    RegisterModules(3);
    std::vector<Module> modules;
    size_t totalModules = 0;

    Modules::GetModules(0, 0, modules, totalModules);

    EXPECT_EQ(totalModules, 3U);
    const std::vector<std::string> expectedIds{"0", "1", "2"};
    EXPECT_EQ(GetModuleIds(modules), expectedIds);
}

TEST_F(ModuleRegistryTest, GetModulesTreatsNegativeCountAsAllModules)
{
    RegisterModules(3);
    std::vector<Module> modules;
    size_t totalModules = 0;

    Modules::GetModules(1, -1, modules, totalModules);

    EXPECT_EQ(totalModules, 3U);
    const std::vector<std::string> expectedIds{"1", "2"};
    EXPECT_EQ(GetModuleIds(modules), expectedIds);
}

TEST_F(ModuleRegistryTest, GetModulesStartsFromRequestedModule)
{
    RegisterModules(3);
    std::vector<Module> modules;
    size_t totalModules = 0;

    Modules::GetModules(1, 0, modules, totalModules);

    EXPECT_EQ(totalModules, 3U);
    const std::vector<std::string> expectedIds{"1", "2"};
    EXPECT_EQ(GetModuleIds(modules), expectedIds);
}

TEST_F(ModuleRegistryTest, GetModulesLimitsCountToRequestedModuleCount)
{
    RegisterModules(3);
    std::vector<Module> modules;
    size_t totalModules = 0;

    Modules::GetModules(1, 1, modules, totalModules);

    EXPECT_EQ(totalModules, 3U);
    const std::vector<std::string> expectedIds{"1"};
    EXPECT_EQ(GetModuleIds(modules), expectedIds);
}

TEST_F(ModuleRegistryTest, GetModulesLimitsCountToRemainingModules)
{
    RegisterModules(3);
    std::vector<Module> modules;
    size_t totalModules = 0;

    constexpr int requestedModuleCount = 10;
    Modules::GetModules(1, requestedModuleCount, modules, totalModules);

    EXPECT_EQ(totalModules, 3U);
    const std::vector<std::string> expectedIds{"1", "2"};
    EXPECT_EQ(GetModuleIds(modules), expectedIds);
}

TEST_F(ModuleRegistryTest, GetModulesAppendsToExistingModules)
{
    RegisterModules(2);
    std::vector<Module> modules;
    modules.emplace_back();
    modules.back().id = "existing";
    size_t totalModules = 0;

    Modules::GetModules(0, 0, modules, totalModules);

    EXPECT_EQ(totalModules, 2U);
    const std::vector<std::string> expectedIds{"existing", "0", "1"};
    EXPECT_EQ(GetModuleIds(modules), expectedIds);
}

TEST_F(ModuleRegistryTest, GetModulesReturnsNothingForStartOutOfRange)
{
    RegisterModules(3);
    constexpr std::array startModules{-1, 3, 4};

    for (const int startModule : startModules)
    {
        std::vector<Module> modules;
        size_t totalModules = 0;

        Modules::GetModules(startModule, 0, modules, totalModules);

        EXPECT_EQ(totalModules, 3U) << startModule;
        EXPECT_TRUE(modules.empty()) << startModule;
    }
}

TEST_F(ModuleRegistryTest, GetModulesReportsZeroTotalForEmptyRegistry)
{
    std::vector<Module> modules;
    size_t totalModules = 0;

    Modules::GetModules(0, 0, modules, totalModules);

    EXPECT_EQ(totalModules, 0U);
    EXPECT_TRUE(modules.empty());
}

TEST_F(ModuleRegistryTest, CleanupRemovesAllModules)
{
    RegisterModules(2);

    Modules::Cleanup();

    std::vector<Module> modules;
    size_t totalModules = 0;
    Modules::GetModules(0, 0, modules, totalModules);
    EXPECT_EQ(totalModules, 0U);
    EXPECT_TRUE(modules.empty());
}

// -----------------------------------------------------------------------------
// ForEachModule()
// -----------------------------------------------------------------------------

TEST(ForEachModuleTest, VisitsAllModulesInOrder)
{
    ModuleWalkTarget target;
    FakeModule &firstModule = target.AddAssemblyWithModule(W("/app/First.dll"));
    FakeModule &secondModule = target.AddAssemblyWithModule(W("/app/Second.dll"));
    FakeModule &thirdModule = target.AddAssemblyWithModule(W("/app/Third.dll"));

    HRESULT walkResult = E_FAIL;
    const std::vector<ICorDebugModule *> visitedModules = CollectModules(target, walkResult);

    EXPECT_EQ(walkResult, S_OK);
    const std::vector<ICorDebugModule *> expectedModules{&firstModule, &secondModule, &thirdModule};
    EXPECT_EQ(visitedModules, expectedModules);
    // The references taken during the walk are released before the walk returns.
    EXPECT_EQ(target.process.m_refCount, 1U);
    EXPECT_EQ(target.appDomain.m_refCount, 1U);
    EXPECT_EQ(firstModule.m_refCount, 1U);
    EXPECT_EQ(secondModule.m_refCount, 1U);
    EXPECT_EQ(thirdModule.m_refCount, 1U);
}

TEST(ForEachModuleTest, SucceedsWithoutAssemblies)
{
    ModuleWalkTarget target;

    HRESULT walkResult = E_FAIL;
    const std::vector<ICorDebugModule *> visitedModules = CollectModules(target, walkResult);

    EXPECT_EQ(walkResult, S_OK);
    EXPECT_TRUE(visitedModules.empty());
}

TEST(ForEachModuleTest, UsesFirstModuleOfAssembly)
{
    ModuleWalkTarget target;
    FakeModule &firstModule = target.AddModule(W("/app/First.dll"));
    FakeModule &secondModule = target.AddModule(W("/app/Second.dll"));
    FakeAssembly &assembly = target.AddAssembly();
    assembly.moduleEnum.modules.push_back(&firstModule);
    assembly.moduleEnum.modules.push_back(&secondModule);

    HRESULT walkResult = E_FAIL;
    const std::vector<ICorDebugModule *> visitedModules = CollectModules(target, walkResult);

    EXPECT_EQ(walkResult, S_OK);
    const std::vector<ICorDebugModule *> expectedModules{&firstModule};
    EXPECT_EQ(visitedModules, expectedModules);
}

TEST(ForEachModuleTest, UsesOnlyFirstApplicationDomain)
{
    ModuleWalkTarget target;
    FakeModule &firstModule = target.AddAssemblyWithModule(W("/app/First.dll"));

    // A second application domain with its own assembly and module: the walk serves only one domain per process.
    FakeModule secondModule;
    secondModule.name = W("/app/Second.dll");
    FakeAssembly secondAssembly;
    secondAssembly.moduleEnum.modules.push_back(&secondModule);
    FakeAppDomain secondAppDomain;
    secondAppDomain.assemblyEnum.assemblies.push_back(&secondAssembly);
    target.process.appDomainEnum.appDomains.push_back(&secondAppDomain);

    HRESULT walkResult = E_FAIL;
    const std::vector<ICorDebugModule *> visitedModules = CollectModules(target, walkResult);

    EXPECT_EQ(walkResult, S_OK);
    const std::vector<ICorDebugModule *> expectedModules{&firstModule};
    EXPECT_EQ(visitedModules, expectedModules);
}

TEST(ForEachModuleTest, ReturnsCallbackFailure)
{
    ModuleWalkTarget target;
    target.AddAssemblyWithModule(W("/app/First.dll"));
    target.AddAssemblyWithModule(W("/app/Second.dll"));

    size_t callCount = 0;
    const HRESULT walkResult = Modules::ForEachModule(&target.thread, [&](ICorDebugModule * /*pModule*/) -> HRESULT
    {
        ++callCount;
        return E_FAIL;
    });

    EXPECT_EQ(walkResult, E_FAIL);
    EXPECT_EQ(callCount, 1U);
}

TEST(ForEachModuleTest, StopsAtCanExitAndReturnsSuccess)
{
    ModuleWalkTarget target;
    FakeModule &firstModule = target.AddAssemblyWithModule(W("/app/First.dll"));
    FakeModule &secondModule = target.AddAssemblyWithModule(W("/app/Second.dll"));
    target.AddAssemblyWithModule(W("/app/Third.dll"));

    std::vector<ICorDebugModule *> visitedModules;
    const HRESULT walkResult = Modules::ForEachModule(&target.thread, [&](ICorDebugModule *pModule) -> HRESULT
    {
        visitedModules.push_back(pModule);
        return pModule == &secondModule ? S_CAN_EXIT : S_OK;
    });

    EXPECT_EQ(walkResult, S_OK);
    const std::vector<ICorDebugModule *> expectedModules{&firstModule, &secondModule};
    EXPECT_EQ(visitedModules, expectedModules);
}

TEST(ForEachModuleTest, ContinuesAfterOtherSuccessCodes)
{
    ModuleWalkTarget target;
    target.AddAssemblyWithModule(W("/app/First.dll"));
    target.AddAssemblyWithModule(W("/app/Second.dll"));

    size_t callCount = 0;
    const HRESULT walkResult = Modules::ForEachModule(&target.thread, [&](ICorDebugModule * /*pModule*/) -> HRESULT
    {
        ++callCount;
        return S_FALSE;
    });

    // A success code of the callback other than S_CAN_EXIT does not stop the walk, which reports success.
    EXPECT_EQ(walkResult, S_OK);
    EXPECT_EQ(callCount, 2U);
}

TEST(ForEachModuleTest, FailsWhenProcessQueryFails)
{
    ModuleWalkTarget target;
    target.AddAssemblyWithModule(W("/app/App.dll"));
    target.thread.getProcessResult = E_FAIL;

    HRESULT walkResult = S_OK;
    const std::vector<ICorDebugModule *> visitedModules = CollectModules(target, walkResult);

    EXPECT_EQ(walkResult, E_FAIL);
    EXPECT_TRUE(visitedModules.empty());
}

TEST(ForEachModuleTest, FailsWhenAppDomainEnumerationFails)
{
    ModuleWalkTarget target;
    target.AddAssemblyWithModule(W("/app/App.dll"));
    target.process.enumerateAppDomainsResult = E_FAIL;

    HRESULT walkResult = S_OK;
    const std::vector<ICorDebugModule *> visitedModules = CollectModules(target, walkResult);

    EXPECT_EQ(walkResult, E_FAIL);
    EXPECT_TRUE(visitedModules.empty());
}

TEST(ForEachModuleTest, FailsWhenAppDomainNextFails)
{
    ModuleWalkTarget target;
    target.AddAssemblyWithModule(W("/app/App.dll"));
    target.process.appDomainEnum.nextResult = E_FAIL;

    HRESULT walkResult = S_OK;
    const std::vector<ICorDebugModule *> visitedModules = CollectModules(target, walkResult);

    EXPECT_EQ(walkResult, E_FAIL);
    EXPECT_TRUE(visitedModules.empty());
}

TEST(ForEachModuleTest, FailsWithoutApplicationDomains)
{
    ModuleWalkTarget target;
    target.AddAssemblyWithModule(W("/app/App.dll"));
    target.process.appDomainEnum.appDomains.clear();

    HRESULT walkResult = S_OK;
    const std::vector<ICorDebugModule *> visitedModules = CollectModules(target, walkResult);

    EXPECT_EQ(walkResult, E_FAIL);
    EXPECT_TRUE(visitedModules.empty());
}

TEST(ForEachModuleTest, FailsWhenAssemblyEnumerationFails)
{
    ModuleWalkTarget target;
    target.AddAssemblyWithModule(W("/app/App.dll"));
    target.appDomain.enumerateAssembliesResult = E_FAIL;

    HRESULT walkResult = S_OK;
    const std::vector<ICorDebugModule *> visitedModules = CollectModules(target, walkResult);

    EXPECT_EQ(walkResult, E_FAIL);
    EXPECT_TRUE(visitedModules.empty());
}

TEST(ForEachModuleTest, FailsWhenAssemblyNextFails)
{
    ModuleWalkTarget target;
    target.AddAssemblyWithModule(W("/app/App.dll"));
    target.appDomain.assemblyEnum.nextResult = E_FAIL;

    HRESULT walkResult = S_OK;
    const std::vector<ICorDebugModule *> visitedModules = CollectModules(target, walkResult);

    EXPECT_EQ(walkResult, E_FAIL);
    EXPECT_TRUE(visitedModules.empty());
}

TEST(ForEachModuleTest, FailsWhenAssemblyHasNoModules)
{
    ModuleWalkTarget target;
    target.AddAssembly();

    HRESULT walkResult = S_OK;
    const std::vector<ICorDebugModule *> visitedModules = CollectModules(target, walkResult);

    EXPECT_EQ(walkResult, E_FAIL);
    EXPECT_TRUE(visitedModules.empty());
}

TEST(ForEachModuleTest, FailsWhenModuleEnumerationFails)
{
    ModuleWalkTarget target;
    target.AddAssemblyWithModule(W("/app/App.dll"));
    target.assemblies.back().enumerateModulesResult = E_FAIL;

    HRESULT walkResult = S_OK;
    const std::vector<ICorDebugModule *> visitedModules = CollectModules(target, walkResult);

    EXPECT_EQ(walkResult, E_FAIL);
    EXPECT_TRUE(visitedModules.empty());
}

TEST(ForEachModuleTest, FailsWhenModuleNextFails)
{
    ModuleWalkTarget target;
    target.AddAssemblyWithModule(W("/app/App.dll"));
    target.assemblies.back().moduleEnum.nextResult = E_FAIL;

    HRESULT walkResult = S_OK;
    const std::vector<ICorDebugModule *> visitedModules = CollectModules(target, walkResult);

    EXPECT_EQ(walkResult, E_FAIL);
    EXPECT_TRUE(visitedModules.empty());
}

// -----------------------------------------------------------------------------
// GetModuleWithName()
// -----------------------------------------------------------------------------

TEST(GetModuleWithNameTest, FindsModuleByFileName)
{
    ModuleWalkTarget target;
    FakeModule &firstModule = target.AddAssemblyWithModule(W("/app/First.dll"));
    FakeModule &secondModule = target.AddAssemblyWithModule(W("/app/Second.dll"));

    ToRelease<ICorDebugModule> trModule;
    EXPECT_EQ(Modules::GetModuleWithName(&target.thread, "Second.dll", &trModule), S_OK);
    EXPECT_EQ(trModule.GetPtr(), static_cast<ICorDebugModule *>(&secondModule));
    // The returned reference is owned by the caller, and the walk has released its own references.
    EXPECT_EQ(secondModule.m_refCount, 2U);
    EXPECT_EQ(firstModule.m_refCount, 1U);
    trModule.Free();
    EXPECT_EQ(secondModule.m_refCount, 1U);
}

TEST(GetModuleWithNameTest, MatchesOnlyFileName)
{
    ModuleWalkTarget target;
    target.AddAssemblyWithModule(W("/app/App.dll"));

    ToRelease<ICorDebugModule> trModule;
    EXPECT_EQ(Modules::GetModuleWithName(&target.thread, "/app/App.dll", &trModule), E_FAIL);
    EXPECT_EQ(trModule.GetPtr(), nullptr);
}

TEST(GetModuleWithNameTest, MatchesModuleWithoutDirectory)
{
    ModuleWalkTarget target;
    FakeModule &module = target.AddAssemblyWithModule(W("App.dll"));

    ToRelease<ICorDebugModule> trModule;
    EXPECT_EQ(Modules::GetModuleWithName(&target.thread, "App.dll", &trModule), S_OK);
    EXPECT_EQ(trModule.GetPtr(), static_cast<ICorDebugModule *>(&module));
}

TEST(GetModuleWithNameTest, MatchesModulePathSeparatedWithBackslashes)
{
    ModuleWalkTarget target;
    FakeModule &module = target.AddAssemblyWithModule(W("C:\\app\\App.dll"));

    ToRelease<ICorDebugModule> trModule;
    EXPECT_EQ(Modules::GetModuleWithName(&target.thread, "App.dll", &trModule), S_OK);
    EXPECT_EQ(trModule.GetPtr(), static_cast<ICorDebugModule *>(&module));
}

TEST(GetModuleWithNameTest, StopsAtFirstMatchingModule)
{
    ModuleWalkTarget target;
    FakeModule &firstModule = target.AddAssemblyWithModule(W("/first/App.dll"));
    target.AddAssemblyWithModule(W("/second/App.dll"));

    ToRelease<ICorDebugModule> trModule;
    EXPECT_EQ(Modules::GetModuleWithName(&target.thread, "App.dll", &trModule), S_OK);
    EXPECT_EQ(trModule.GetPtr(), static_cast<ICorDebugModule *>(&firstModule));
}

TEST(GetModuleWithNameTest, IgnoresModulesWithUnreadablePath)
{
    ModuleWalkTarget target;
    FakeModule &unnamedModule = target.AddAssemblyWithModule(W("/app/First.dll"));
    unnamedModule.getNameResult = E_FAIL;
    FakeModule &namedModule = target.AddAssemblyWithModule(W("/app/Second.dll"));

    ToRelease<ICorDebugModule> trModule;
    EXPECT_EQ(Modules::GetModuleWithName(&target.thread, "Second.dll", &trModule), S_OK);
    EXPECT_EQ(trModule.GetPtr(), static_cast<ICorDebugModule *>(&namedModule));
}

TEST(GetModuleWithNameTest, ResetsOutputWhenModuleIsNotFound)
{
    ModuleWalkTarget target;
    FakeModule &module = target.AddAssemblyWithModule(W("/app/App.dll"));
    ICorDebugModule *pModule = &module;

    EXPECT_EQ(Modules::GetModuleWithName(&target.thread, "Other.dll", &pModule), E_FAIL);
    EXPECT_EQ(pModule, nullptr);
}

TEST(GetModuleWithNameTest, FailsWhenWalkFails)
{
    ModuleWalkTarget target;
    target.AddAssemblyWithModule(W("/app/App.dll"));
    target.thread.getProcessResult = E_FAIL;

    ToRelease<ICorDebugModule> trModule;
    EXPECT_EQ(Modules::GetModuleWithName(&target.thread, "App.dll", &trModule), E_FAIL);
    EXPECT_EQ(trModule.GetPtr(), nullptr);
}

} // unnamed namespace
