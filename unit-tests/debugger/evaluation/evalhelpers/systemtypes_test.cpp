// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Classes of the system types (src/debugger/evaluation/evalhelpers/systemtypes.cpp): the lookup of the class of a
// system type, the lookup of the class of a built-in element type, the caching of the classes of the
// System.Private.CoreLib types on the module load and the release of the cache.
//
// The stack machine evaluates the code of the debuggee, so it needs the classes of the system types (System.Int32,
// System.String, ...) and of the built-in element types (ELEMENT_TYPE_I4, ELEMENT_TYPE_STRING, ...) to create the
// values of the debuggee. The classes are resolved from the metadata of the System.Private.CoreLib module when the
// module load is reported and are kept in a process-wide cache, so a lookup of a class is a table access. The
// metadata of the module is served by MetadataTestUtil::FakeMetaDataImport and the managed debugging API by the
// doubles of systemtypes_test_util.h, so a test declares the type definitions of the metadata and checks which
// classes the layer creates, caches and releases.
//
// The cache is shared by the whole test executable and is filled once per debug session, so the fixture clears it
// before and after every test.
//
// The layer is compiled under the SystemTypesTest namespace (see unit-tests/CMakeLists.txt), so the tests share the
// test executable with the tests of the other debugger layers, whose stubs double the system types layer.

#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "unit-tests/debugger/evaluation/evalhelpers/systemtypes_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <array>
#include <cstddef>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace
{

namespace SystemTypes = DNCDbg::SystemTypes;

using DNCDbg::ToRelease;
using DNCDbg::ToUtf8;

using MetadataTestUtil::FakeMetaDataImport;
using SystemTypesTestUtil::FakeClass;
using SystemTypesTestUtil::FakeModule;

using SystemType = SystemTypes::SystemType;

// A system type of the stack machine and the full name of the type, as the metadata of System.Private.CoreLib
// stores the type definition.
struct SystemTypeCase
{
    SystemType systemType;
    const WCHAR *pName;
};

// The system types that the stack machine requests and the full names of their type definitions. The table follows
// the order of the SystemType enumerators, so a test looks up the case of a system type by the value of the
// enumerator.
constexpr std::array systemTypeCases{
    // clang-format off
    SystemTypeCase{SystemType::Void,    W("System.Void")},
    SystemTypeCase{SystemType::Boolean, W("System.Boolean")},
    SystemTypeCase{SystemType::Char,    W("System.Char")},
    SystemTypeCase{SystemType::SByte,   W("System.SByte")},
    SystemTypeCase{SystemType::Byte,    W("System.Byte")},
    SystemTypeCase{SystemType::Int16,   W("System.Int16")},
    SystemTypeCase{SystemType::UInt16,  W("System.UInt16")},
    SystemTypeCase{SystemType::Int32,   W("System.Int32")},
    SystemTypeCase{SystemType::UInt32,  W("System.UInt32")},
    SystemTypeCase{SystemType::Int64,   W("System.Int64")},
    SystemTypeCase{SystemType::UInt64,  W("System.UInt64")},
    SystemTypeCase{SystemType::Single,  W("System.Single")},
    SystemTypeCase{SystemType::Double,  W("System.Double")},
    SystemTypeCase{SystemType::IntPtr,  W("System.IntPtr")},
    SystemTypeCase{SystemType::UIntPtr, W("System.UIntPtr")},
    SystemTypeCase{SystemType::Decimal, W("System.Decimal")},
    SystemTypeCase{SystemType::Array,   W("System.Array")},
    SystemTypeCase{SystemType::Enum,    W("System.Enum")},
    SystemTypeCase{SystemType::String,  W("System.String")},
    // clang-format on
};

// Checks at compile time that the table of the tests covers every system type and follows the SystemType order, so
// the tests can take the case of a system type by the value of the enumerator.
constexpr bool IsSystemTypeCasesAligned()
{
    if (systemTypeCases.size() != static_cast<size_t>(SystemType::Size))
    {
        return false;
    }

    for (size_t i = 0; i < systemTypeCases.size(); i++)
    {
        if (static_cast<size_t>(systemTypeCases.at(i).systemType) != i)
        {
            return false;
        }
    }

    return true;
}

static_assert(IsSystemTypeCasesAligned(),
              "The system type table of the tests must cover the SystemType values in the enumerator order.");

// A built-in element type of the metadata, the name of the element type for the failure messages of the tests and
// the system type whose class the element type resolves to. `SystemType::Size` marks an element type that has no
// system type counterpart.
struct ElementTypeCase
{
    CorElementType elemType;
    const char *pName;
    SystemType systemType;
};

// The element type values of the element type table of the layer, including the gaps of the CorElementType
// enumeration, and the system type of each element type. The names of the element types are the names of the
// enumerators, and the element types that the enumeration does not define are named by their value.
constexpr std::array elementTypeCases{
    ElementTypeCase{ELEMENT_TYPE_END, "ELEMENT_TYPE_END", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_VOID, "ELEMENT_TYPE_VOID", SystemType::Void},
    ElementTypeCase{ELEMENT_TYPE_BOOLEAN, "ELEMENT_TYPE_BOOLEAN", SystemType::Boolean},
    ElementTypeCase{ELEMENT_TYPE_CHAR, "ELEMENT_TYPE_CHAR", SystemType::Char},
    ElementTypeCase{ELEMENT_TYPE_I1, "ELEMENT_TYPE_I1", SystemType::SByte},
    ElementTypeCase{ELEMENT_TYPE_U1, "ELEMENT_TYPE_U1", SystemType::Byte},
    ElementTypeCase{ELEMENT_TYPE_I2, "ELEMENT_TYPE_I2", SystemType::Int16},
    ElementTypeCase{ELEMENT_TYPE_U2, "ELEMENT_TYPE_U2", SystemType::UInt16},
    ElementTypeCase{ELEMENT_TYPE_I4, "ELEMENT_TYPE_I4", SystemType::Int32},
    ElementTypeCase{ELEMENT_TYPE_U4, "ELEMENT_TYPE_U4", SystemType::UInt32},
    ElementTypeCase{ELEMENT_TYPE_I8, "ELEMENT_TYPE_I8", SystemType::Int64},
    ElementTypeCase{ELEMENT_TYPE_U8, "ELEMENT_TYPE_U8", SystemType::UInt64},
    ElementTypeCase{ELEMENT_TYPE_R4, "ELEMENT_TYPE_R4", SystemType::Single},
    ElementTypeCase{ELEMENT_TYPE_R8, "ELEMENT_TYPE_R8", SystemType::Double},
    ElementTypeCase{ELEMENT_TYPE_STRING, "ELEMENT_TYPE_STRING", SystemType::String},
    ElementTypeCase{ELEMENT_TYPE_PTR, "ELEMENT_TYPE_PTR", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_BYREF, "ELEMENT_TYPE_BYREF", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_VALUETYPE, "ELEMENT_TYPE_VALUETYPE", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_CLASS, "ELEMENT_TYPE_CLASS", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_VAR, "ELEMENT_TYPE_VAR", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_ARRAY, "ELEMENT_TYPE_ARRAY", SystemType::Array},
    ElementTypeCase{ELEMENT_TYPE_GENERICINST, "ELEMENT_TYPE_GENERICINST", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_TYPEDBYREF, "ELEMENT_TYPE_TYPEDBYREF", SystemType::Size},
    ElementTypeCase{static_cast<CorElementType>(0x17), "undefined element type 0x17", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_I, "ELEMENT_TYPE_I", SystemType::IntPtr},
    ElementTypeCase{ELEMENT_TYPE_U, "ELEMENT_TYPE_U", SystemType::UIntPtr},
    ElementTypeCase{static_cast<CorElementType>(0x1a), "undefined element type 0x1a", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_FNPTR, "ELEMENT_TYPE_FNPTR", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_OBJECT, "ELEMENT_TYPE_OBJECT", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_SZARRAY, "ELEMENT_TYPE_SZARRAY", SystemType::Array},
    ElementTypeCase{ELEMENT_TYPE_MVAR, "ELEMENT_TYPE_MVAR", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_CMOD_REQD, "ELEMENT_TYPE_CMOD_REQD", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_CMOD_OPT, "ELEMENT_TYPE_CMOD_OPT", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_INTERNAL, "ELEMENT_TYPE_INTERNAL", SystemType::Size},
};

// Checks at compile time that the table of the tests lists every element type value of the enumeration exactly once,
// in the ascending order, so the tests cover the whole element type table of the layer.
constexpr bool IsElementTypeCasesAligned()
{
    if (elementTypeCases.size() != static_cast<size_t>(ELEMENT_TYPE_MAX))
    {
        return false;
    }

    for (size_t i = 0; i < elementTypeCases.size(); i++)
    {
        if (static_cast<size_t>(elementTypeCases.at(i).elemType) != i)
        {
            return false;
        }
    }

    return true;
}

static_assert(IsElementTypeCasesAligned(),
              "The element type table of the tests must cover the element type values in the ascending order.");

// The element types outside of the element type table of the layer: the first invalid element type value and the
// signature modifiers, the modifier bits, the sentinel and the pinned modifier. The table has no slot for them, so
// the layer rejects them the same way as an element type without a system type counterpart.
constexpr std::array outOfRangeElementTypes{
    ElementTypeCase{ELEMENT_TYPE_MAX, "ELEMENT_TYPE_MAX", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_MODIFIER, "ELEMENT_TYPE_MODIFIER", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_SENTINEL, "ELEMENT_TYPE_SENTINEL", SystemType::Size},
    ElementTypeCase{ELEMENT_TYPE_PINNED, "ELEMENT_TYPE_PINNED", SystemType::Size},
};

// Returns the full name of the system type, which the metadata of System.Private.CoreLib stores for its type
// definition, as UTF-8 for the failure messages of the tests.
[[nodiscard]] std::string GetSystemTypeName(SystemType systemType)
{
    return ToUtf8(systemTypeCases.at(static_cast<size_t>(systemType)).pName);
}

// Reports the module load of the module, the way the managed callback reports the load of System.Private.CoreLib,
// and checks the result of the call.
void LoadSystemTypes(FakeModule &module)
{
    ASSERT_EQ(SystemTypes::ManagedCallbackLoadModule(&module), S_OK);
}

// Checks that the class that a GetClass() call reported is the class that the module created for the type definition
// token, and that the class reports the token of the type definition. The caller releases the reference to the
// class when the caller is done with it, since the class is cached.
void ExpectReportedClass(FakeModule &module, ToRelease<ICorDebugClass> &trClass, mdTypeDef token,
                         const std::string &description)
{
    EXPECT_EQ(trClass.GetPtr(), static_cast<ICorDebugClass *>(module.FindClass(token))) << description;

    mdTypeDef reportedToken = mdTypeDefNil;
    ASSERT_EQ(trClass->GetToken(&reportedToken), S_OK) << description;
    EXPECT_EQ(reportedToken, token) << description;
}

// Checks that GetClass() reports the cached class of the system type, which the module created for the type
// definition token.
void ExpectClassOfToken(FakeModule &module, SystemType systemType, mdTypeDef token)
{
    const std::string description = GetSystemTypeName(systemType);

    ToRelease<ICorDebugClass> trClass;
    ASSERT_EQ(SystemTypes::GetClass(systemType, &trClass), S_OK) << description;
    ExpectReportedClass(module, trClass, token, description);
}

// Checks that GetClass() reports the cached class of the built-in element type, which the module created for the
// type definition token of the system type of the element type.
void ExpectClassOfToken(FakeModule &module, const ElementTypeCase &testCase, mdTypeDef token)
{
    const std::string description = std::string(testCase.pName) + " as " + GetSystemTypeName(testCase.systemType);

    ToRelease<ICorDebugClass> trClass;
    ASSERT_EQ(SystemTypes::GetClass(testCase.elemType, &trClass), S_OK) << description;
    ExpectReportedClass(module, trClass, token, description);
}

// Checks that GetClass() reports an invalid argument for every element type of `cases` that has no system type
// counterpart, and reports no class to the caller. The element types with a system type counterpart are skipped,
// since the tests of the system types resolve them.
template <size_t count>
void ExpectElementTypesRejected(const std::array<ElementTypeCase, count> &cases)
{
    for (const ElementTypeCase &testCase : cases)
    {
        if (testCase.systemType != SystemType::Size)
        {
            continue;
        }

        ToRelease<ICorDebugClass> trClass;
        EXPECT_EQ(SystemTypes::GetClass(testCase.elemType, &trClass), E_INVALIDARG) << testCase.pName;
        EXPECT_EQ(trClass.GetPtr(), nullptr) << testCase.pName;
    }
}

// Checks that GetClass() reports that the class of the system type is not loaded and reports no class to the caller.
void ExpectClassNotLoaded(SystemType systemType)
{
    ToRelease<ICorDebugClass> trClass;
    EXPECT_EQ(SystemTypes::GetClass(systemType, &trClass), CORDBG_E_CLASS_NOT_LOADED) << GetSystemTypeName(systemType);
    EXPECT_EQ(trClass.GetPtr(), nullptr) << GetSystemTypeName(systemType);
}

// Checks the number of references to the class that the module created for the type definition token: the module
// holds one reference of its own, and the cache holds one more reference to a cached class.
void ExpectClassReferenceCount(FakeModule &module, mdTypeDef token, ULONG expectedCount)
{
    FakeClass *pClass = module.FindClass(token);
    ASSERT_NE(pClass, nullptr);
    EXPECT_EQ(pClass->m_refCount, expectedCount);
}

// The fixture of the system types tests. The fixture builds the module of System.Private.CoreLib: the module with
// its metadata import, which declares the type definitions that a test adds, and the metadata import itself. The
// second module of the fixture serves the tests that load the classes from another module.
//
// The cache of the system types is shared by the whole test executable and the classes are cached once per debug
// session, so the fixture clears the cache before and after every test.
class SystemTypesLayerTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        SystemTypes::Cleanup();

        m_module.pMetaDataImport = &m_metaDataImport;
        m_secondModule.pMetaDataImport = &m_secondMetaDataImport;
    }

    void TearDown() override
    {
        // The cache holds references to the classes that the modules of the fixture own, so the cleanup releases
        // them while the modules are still alive.
        SystemTypes::Cleanup();
    }

    // Declares the type definition of the system type in the metadata of the module and returns the token of the type
    // definition.
    mdTypeDef AddSystemType(SystemType systemType)
    {
        return m_metaDataImport.AddTypeDef(systemTypeCases.at(static_cast<size_t>(systemType)).pName);
    }

    // Declares the type definitions of all system types in the metadata of the module and returns the token of each
    // type definition in the order of the system type table, so the token of a system type is
    // `tokens.at(static_cast<size_t>(systemType))`.
    std::vector<mdTypeDef> AddSystemTypes()
    {
        std::vector<mdTypeDef> tokens;
        tokens.reserve(systemTypeCases.size());
        for (const SystemTypeCase &testCase : systemTypeCases)
        {
            tokens.push_back(m_metaDataImport.AddTypeDef(testCase.pName));
        }
        return tokens;
    }

  public:

    // The module of the tests and the metadata import of the module.
    FakeModule m_module;
    FakeMetaDataImport m_metaDataImport;

    // The module of the tests that load the classes after the cache cleanup, and the metadata import of the module.
    FakeModule m_secondModule;
    FakeMetaDataImport m_secondMetaDataImport;
};

// -----------------------------------------------------------------------------
// Classes of the system types
// -----------------------------------------------------------------------------

// The classes are cached when the module of System.Private.CoreLib loads, so a lookup before the load reports that
// the class is not loaded.
TEST_F(SystemTypesLayerTest, ClassOfSystemTypeIsNotLoadedBeforeModuleLoad)
{
    for (const SystemTypeCase &testCase : systemTypeCases)
    {
        ExpectClassNotLoaded(testCase.systemType);
    }
}

// A call without the output parameter reports an invalid argument, both before and after the classes are cached.
TEST_F(SystemTypesLayerTest, ClassOfSystemTypeWithoutOutputFails)
{
    EXPECT_EQ(SystemTypes::GetClass(SystemType::Int32, nullptr), E_INVALIDARG);

    AddSystemTypes();
    LoadSystemTypes(m_module);

    EXPECT_EQ(SystemTypes::GetClass(SystemType::Int32, nullptr), E_INVALIDARG);
}

// The cache holds a slot for each system type only, so the value that counts the system types reports an invalid
// argument, both before and after the classes are cached.
TEST_F(SystemTypesLayerTest, ClassOfUnknownSystemTypeFails)
{
    // SystemType::Size counts the system types, so the cache has no slot for it.
    ToRelease<ICorDebugClass> trClass;
    EXPECT_EQ(SystemTypes::GetClass(SystemType::Size, &trClass), E_INVALIDARG);
    EXPECT_EQ(trClass.GetPtr(), nullptr);

    AddSystemTypes();
    LoadSystemTypes(m_module);

    EXPECT_EQ(SystemTypes::GetClass(SystemType::Size, &trClass), E_INVALIDARG);
    EXPECT_EQ(trClass.GetPtr(), nullptr);
}

// The module load callback resolves the class of every system type: the type definitions are looked up in the order
// of the system type table, the class of each type definition is cached and the metadata interface of the module is
// released after the lookup.
TEST_F(SystemTypesLayerTest, ModuleLoadCachesClassOfEverySystemType)
{
    const std::vector<mdTypeDef> tokens = AddSystemTypes();

    LoadSystemTypes(m_module);

    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
    EXPECT_EQ(m_module.classFromTokenRequests, tokens);
    EXPECT_EQ(m_metaDataImport.m_refCount, 1U);

    for (const SystemTypeCase &testCase : systemTypeCases)
    {
        ExpectClassOfToken(m_module, testCase.systemType, tokens.at(static_cast<size_t>(testCase.systemType)));
    }
}

// The class of a system type is cached: a repeated lookup reports the same class object and adds a reference to it,
// which the caller releases.
TEST_F(SystemTypesLayerTest, ClassOfSystemTypeIsCachedAndAddsReference)
{
    const std::vector<mdTypeDef> tokens = AddSystemTypes();
    LoadSystemTypes(m_module);

    const mdTypeDef int32Token = tokens.at(static_cast<size_t>(SystemType::Int32));
    FakeClass *pClass = m_module.FindClass(int32Token);
    ASSERT_NE(pClass, nullptr);
    // The module holds the class, and the cache holds one reference to the cached class.
    EXPECT_EQ(pClass->m_refCount, 2U);

    ToRelease<ICorDebugClass> trFirst;
    ASSERT_EQ(SystemTypes::GetClass(SystemType::Int32, &trFirst), S_OK);
    EXPECT_EQ(trFirst.GetPtr(), static_cast<ICorDebugClass *>(pClass));
    EXPECT_EQ(pClass->m_refCount, 3U);

    ToRelease<ICorDebugClass> trSecond;
    ASSERT_EQ(SystemTypes::GetClass(SystemType::Int32, &trSecond), S_OK);
    EXPECT_EQ(trSecond.GetPtr(), trFirst.GetPtr());
    EXPECT_EQ(pClass->m_refCount, 4U);

    trFirst.Free();
    EXPECT_EQ(pClass->m_refCount, 3U);
    trSecond.Free();
    EXPECT_EQ(pClass->m_refCount, 2U);
}

// The type definitions that the metadata of the module does not declare leave the cache slots empty: the classes of
// those system types are not loaded, while the other system types still resolve.
TEST_F(SystemTypesLayerTest, MissingTypeDefinitionLeavesClassNotLoaded)
{
    const mdTypeDef int32Token = AddSystemType(SystemType::Int32);
    const mdTypeDef doubleToken = AddSystemType(SystemType::Double);

    LoadSystemTypes(m_module);

    // The type definitions are looked up in the order of the system type table, so the requests follow the tokens.
    EXPECT_EQ(m_module.classFromTokenRequests, std::vector<mdTypeDef>({int32Token, doubleToken}));
    ExpectClassOfToken(m_module, SystemType::Int32, int32Token);
    ExpectClassOfToken(m_module, SystemType::Double, doubleToken);
    ExpectClassNotLoaded(SystemType::Decimal);
    ExpectClassNotLoaded(SystemType::String);

    // The element type of a system type whose class is not loaded reports the same result as the system type, while
    // the element type of a loaded system type resolves the class.
    ToRelease<ICorDebugClass> trClass;
    EXPECT_EQ(SystemTypes::GetClass(ELEMENT_TYPE_SZARRAY, &trClass), CORDBG_E_CLASS_NOT_LOADED);
    EXPECT_EQ(trClass.GetPtr(), nullptr);
    EXPECT_EQ(SystemTypes::GetClass(ELEMENT_TYPE_I4, &trClass), S_OK);
}

// The type definitions are looked up by their full names, so a type definition with the simple name of a system type
// does not resolve the system type.
TEST_F(SystemTypesLayerTest, TypeDefinitionWithSimpleNameDoesNotResolveSystemType)
{
    m_metaDataImport.AddTypeDef(W("Int32"));

    LoadSystemTypes(m_module);

    EXPECT_TRUE(m_module.classFromTokenRequests.empty());
    ExpectClassNotLoaded(SystemType::Int32);
}

// The type definitions are looked up at the top level of the module, so a nested type definition with the full name
// of a system type does not resolve the system type.
TEST_F(SystemTypesLayerTest, NestedTypeDefinitionDoesNotResolveSystemType)
{
    const mdTypeDef enclosingToken = m_metaDataImport.AddTypeDef(W("System"));
    m_metaDataImport.AddNestedTypeDef(W("System.Int32"), enclosingToken);

    LoadSystemTypes(m_module);

    EXPECT_TRUE(m_module.classFromTokenRequests.empty());
    ExpectClassNotLoaded(SystemType::Int32);
}

// -----------------------------------------------------------------------------
// Module load
// -----------------------------------------------------------------------------

// A module load callback without a module reports an invalid argument and leaves the classes not loaded.
TEST_F(SystemTypesLayerTest, ModuleLoadWithoutModuleFails)
{
    EXPECT_EQ(SystemTypes::ManagedCallbackLoadModule(nullptr), E_INVALIDARG);
    ExpectClassNotLoaded(SystemType::Void);
}

// The module load callback can be reported more than once, so a repeated callback of the same module reports
// success without reading the metadata again and adds no references to the cached classes.
TEST_F(SystemTypesLayerTest, RepeatedModuleLoadKeepsCachedClasses)
{
    const std::vector<mdTypeDef> tokens = AddSystemTypes();
    LoadSystemTypes(m_module);

    EXPECT_EQ(SystemTypes::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
    EXPECT_EQ(m_module.classFromTokenRequests, tokens);
    for (const SystemTypeCase &testCase : systemTypeCases)
    {
        ExpectClassReferenceCount(m_module, tokens.at(static_cast<size_t>(testCase.systemType)), 2U);
    }
}

// The classes are cached by the first module load callback, so the callback of another module does not replace the
// cached classes and does not read the metadata of that module.
TEST_F(SystemTypesLayerTest, LoadOfAnotherModuleKeepsCachedClasses)
{
    const std::vector<mdTypeDef> tokens = AddSystemTypes();
    LoadSystemTypes(m_module);

    EXPECT_EQ(SystemTypes::ManagedCallbackLoadModule(&m_secondModule), S_OK);

    EXPECT_EQ(m_secondModule.getMetaDataInterfaceCalls, 0U);
    EXPECT_TRUE(m_secondModule.classFromTokenRequests.empty());
    ExpectClassOfToken(m_module, SystemType::String, tokens.at(static_cast<size_t>(SystemType::String)));
}

// A module whose metadata interface cannot be read fails the module load callback, and the classes are not marked as
// loaded: the next callback of a module with metadata resolves and caches the classes.
TEST_F(SystemTypesLayerTest, MetadataInterfaceFailureKeepsClassesNotLoaded)
{
    const std::vector<mdTypeDef> tokens = AddSystemTypes();
    m_module.getMetaDataInterfaceResult = E_FAIL;

    EXPECT_EQ(SystemTypes::ManagedCallbackLoadModule(&m_module), E_FAIL);

    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
    EXPECT_TRUE(m_module.classFromTokenRequests.empty());
    ExpectClassNotLoaded(SystemType::Int32);

    m_module.getMetaDataInterfaceResult = S_OK;
    LoadSystemTypes(m_module);

    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 2U);
    EXPECT_EQ(m_module.classFromTokenRequests, tokens);
    ExpectClassOfToken(m_module, SystemType::Int32, tokens.at(static_cast<size_t>(SystemType::Int32)));
}

// A module without metadata fails the module load callback with the result of the metadata interface request, and
// the classes are not marked as loaded.
TEST_F(SystemTypesLayerTest, ModuleWithoutMetadataFailsModuleLoad)
{
    m_module.pMetaDataImport = nullptr;

    EXPECT_EQ(SystemTypes::ManagedCallbackLoadModule(&m_module), E_NOINTERFACE);

    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
    EXPECT_TRUE(m_module.classFromTokenRequests.empty());
    ExpectClassNotLoaded(SystemType::Void);
}

// A class that the module cannot create leaves the cache slot of the system type empty, while the classes of the
// other system types are still cached. The element type of the system type without the class reports the same result
// as the system type, and the cache is marked as loaded, so a repeated module load callback does not retry the
// creation of the class.
TEST_F(SystemTypesLayerTest, ClassCreationFailureLeavesClassNotLoaded)
{
    const std::vector<mdTypeDef> tokens = AddSystemTypes();
    m_module.classFromTokenResults.emplace(tokens.at(static_cast<size_t>(SystemType::Int32)), E_FAIL);

    LoadSystemTypes(m_module);

    EXPECT_EQ(m_module.classFromTokenRequests, tokens);
    for (const SystemTypeCase &testCase : systemTypeCases)
    {
        const mdTypeDef token = tokens.at(static_cast<size_t>(testCase.systemType));
        if (testCase.systemType == SystemType::Int32)
        {
            ExpectClassNotLoaded(testCase.systemType);
        }
        else
        {
            ExpectClassOfToken(m_module, testCase.systemType, token);
        }
    }

    ToRelease<ICorDebugClass> trClass;
    EXPECT_EQ(SystemTypes::GetClass(ELEMENT_TYPE_I4, &trClass), CORDBG_E_CLASS_NOT_LOADED);
    EXPECT_EQ(trClass.GetPtr(), nullptr);

    EXPECT_EQ(SystemTypes::ManagedCallbackLoadModule(&m_module), S_OK);
    EXPECT_EQ(m_module.getMetaDataInterfaceCalls, 1U);
    EXPECT_EQ(m_module.classFromTokenRequests, tokens);
    ExpectClassNotLoaded(SystemType::Int32);
}

// -----------------------------------------------------------------------------
// Cache cleanup
// -----------------------------------------------------------------------------

// The cache cleanup releases the cached classes: the module keeps its own reference to each class, and the classes
// of the system types are no longer loaded.
TEST_F(SystemTypesLayerTest, CleanupReleasesCachedClasses)
{
    const std::vector<mdTypeDef> tokens = AddSystemTypes();
    LoadSystemTypes(m_module);

    SystemTypes::Cleanup();

    for (const SystemTypeCase &testCase : systemTypeCases)
    {
        const mdTypeDef token = tokens.at(static_cast<size_t>(testCase.systemType));
        ExpectClassReferenceCount(m_module, token, 1U);
        ExpectClassNotLoaded(testCase.systemType);
    }
}

// The cache cleanup is safe on an empty cache, and the cleanup can be repeated.
TEST_F(SystemTypesLayerTest, CleanupIsSafeWithoutCachedClasses)
{
    SystemTypes::Cleanup();
    SystemTypes::Cleanup();

    ExpectClassNotLoaded(SystemType::Void);
}

// The cache cleanup allows the classes to be loaded again from another module: the callback reads the metadata of
// that module and caches its classes, while the classes of the first module stay released.
TEST_F(SystemTypesLayerTest, CleanupAllowsReloadFromAnotherModule)
{
    const std::vector<mdTypeDef> firstTokens = AddSystemTypes();
    LoadSystemTypes(m_module);

    SystemTypes::Cleanup();

    const mdTypeDef secondStringToken = m_secondMetaDataImport.AddTypeDef(W("System.String"));
    LoadSystemTypes(m_secondModule);

    EXPECT_EQ(m_secondModule.getMetaDataInterfaceCalls, 1U);
    EXPECT_EQ(m_secondModule.classFromTokenRequests, std::vector<mdTypeDef>({secondStringToken}));
    ExpectClassOfToken(m_secondModule, SystemType::String, secondStringToken);

    for (const SystemTypeCase &testCase : systemTypeCases)
    {
        const mdTypeDef token = firstTokens.at(static_cast<size_t>(testCase.systemType));
        ExpectClassReferenceCount(m_module, token, 1U);
        if (testCase.systemType != SystemType::String)
        {
            ExpectClassNotLoaded(testCase.systemType);
        }
    }
}

// -----------------------------------------------------------------------------
// Classes of the built-in element types
// -----------------------------------------------------------------------------

// An element type whose class is not cached reports that the class is not loaded, the same way as the system type of
// the element type.
TEST_F(SystemTypesLayerTest, ClassOfElementTypeIsNotLoadedBeforeModuleLoad)
{
    for (const ElementTypeCase &testCase : elementTypeCases)
    {
        if (testCase.systemType == SystemType::Size)
        {
            continue;
        }

        ToRelease<ICorDebugClass> trClass;
        EXPECT_EQ(SystemTypes::GetClass(testCase.elemType, &trClass), CORDBG_E_CLASS_NOT_LOADED) << testCase.pName;
        EXPECT_EQ(trClass.GetPtr(), nullptr) << testCase.pName;
    }
}

// A call without the output parameter reports an invalid argument, for the element types with and without a system
// type counterpart, both before and after the classes are cached.
TEST_F(SystemTypesLayerTest, ClassOfElementTypeWithoutOutputFails)
{
    EXPECT_EQ(SystemTypes::GetClass(ELEMENT_TYPE_I4, nullptr), E_INVALIDARG);
    EXPECT_EQ(SystemTypes::GetClass(ELEMENT_TYPE_CLASS, nullptr), E_INVALIDARG);

    AddSystemTypes();
    LoadSystemTypes(m_module);

    EXPECT_EQ(SystemTypes::GetClass(ELEMENT_TYPE_I4, nullptr), E_INVALIDARG);
    EXPECT_EQ(SystemTypes::GetClass(ELEMENT_TYPE_CLASS, nullptr), E_INVALIDARG);
}

// Every element type that has a system type counterpart resolves to the cached class of that system type.
TEST_F(SystemTypesLayerTest, ElementTypeResolvesToClassOfSystemType)
{
    const std::vector<mdTypeDef> tokens = AddSystemTypes();
    LoadSystemTypes(m_module);

    for (const ElementTypeCase &testCase : elementTypeCases)
    {
        if (testCase.systemType == SystemType::Size)
        {
            continue;
        }

        ExpectClassOfToken(m_module, testCase, tokens.at(static_cast<size_t>(testCase.systemType)));
    }
}

// Every element type without a system type counterpart reports an invalid argument, both before and after the
// classes are cached: the element type table of the layer has no slot for the element types that the metadata
// describes with a type token, for the gaps of the CorElementType enumeration and for the modifier bits, which follow
// the element type table.
TEST_F(SystemTypesLayerTest, ElementTypeWithoutSystemTypeFails)
{
    const std::vector<mdTypeDef> tokens = AddSystemTypes();

    ExpectElementTypesRejected(elementTypeCases);
    ExpectElementTypesRejected(outOfRangeElementTypes);

    LoadSystemTypes(m_module);

    ExpectElementTypesRejected(elementTypeCases);
    ExpectElementTypesRejected(outOfRangeElementTypes);

    // The rejected element type lookups request no class from the module.
    EXPECT_EQ(m_module.classFromTokenRequests, tokens);
}

} // unnamed namespace
