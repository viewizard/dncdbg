// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Types, display names and methods of the evaluated code
// (src/debugger/evaluation/evalhelpers/metadata.cpp): the type parameters of a type, the "this" reference of the
// compiler generated classes, the user code enclosing class, the display names of the frame type, of the methods and
// of the real code of the async state machines, the element type of a display type name, the type lookups in the
// metadata of the modules and the functions of the modules.
//
// The helpers sit between the expression evaluation and the layers below them: they resolve the frame of a thread
// through the frames layer, walk the modules of the application domain through the modules layer, dereference the
// values through the evaluation value helpers, read the generated class fields through the walkers and look up the
// kickoff methods of the async state machines through the debug info layer. The layers below the helpers are
// replaced by the doubles of metadata_test_stub.cpp, and the metadata and the managed debugging API of the debuggee
// are served by MetadataTestUtil::FakeMetaDataImport(2) and the doubles of unit-tests/metadata/helpers_test_util.h, so
// the tests check both which layers the helpers called, with which arguments and in which order, and how the
// metadata of the debuggee is interpreted. The type names, the generic arguments and the method signatures are real
// metadata of the tests, so the tests describe the metadata that a real module declares for the code under test.

#include "debugger/evaluation/evalhelpers/metadata.h"
#include "unit-tests/debugger/evaluation/evalhelpers/metadata_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <array>
#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <string_view>
#include <vector>

namespace
{

namespace EvalMetadataHelpers = DNCDbg::EvalMetadataHelpers;
namespace PDB = DNCDbg::PDB;

using DNCDbg::FrameLevel;
using DNCDbg::SigElementType;
using DNCDbg::ToRelease;
using DNCDbg::WSTRING;

using EvalMetadataHelpersTestUtil::EvalMetadataHelpersStub;
using EvalMetadataHelpersTestUtil::FakeFrame;
using EvalMetadataHelpersTestUtil::GetStub;

using MetadataTestUtil::FakeAppDomain;
using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeFunction;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeMetaDataImport2;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeThread;
using MetadataTestUtil::FakeType;
using MetadataTestUtil::FakeValue;

// The frame level of the frame under test. The frames layer is doubled, so the frame level reaches the stub as is.
constexpr int testFrameLevel = 2;

// The name of the type of the user code and the names of the compiler generated types that the Roslyn compiler
// declares: the async state machine of the method "Foo" and the display class of a lambda.
constexpr auto *pUserTypeName = W("Ns.C");
constexpr auto *pStateMachineTypeName = W("<Foo>d__1");
constexpr auto *pDisplayClassName = W("<>c");

// The names of the fields that the compiler generates for the "this" reference of the code of a generated class, for
// the reference to the display class of the compiler generated local scope and for a hoisted local of the generated
// code.
constexpr auto *pThisProxyFieldName = W("<>4__this");
constexpr auto *pDisplayClassFieldName = W("<>8__1");
constexpr auto *pHoistedLocalFieldName = W("<x>5__2");

// The names of the methods of the tests: the method of the user code, the MoveNext method of the state machine of
// that method, the lambda method and the method of the reusable generic type.
constexpr auto *pMethodName = W("Foo");
constexpr auto *pMoveNextMethodName = W("MoveNext");
constexpr auto *pLambdaMethodName = W("<Foo>b__0_0");
constexpr auto *pReusableMethodName = W("Add");

// The module file name of the functions lookup.
constexpr const char *pModuleFileName = "System.Private.CoreLib.dll";

// The type names of the metadata that the type lookups resolve: the generic types with one and two parameters, the
// TypeRef types that the type definitions extend and the built-in types that the tests declare in the metadata.
constexpr auto *pGenericTypeName = W("Ns.List`1");
constexpr auto *pDictionaryTypeName = W("Ns.Dictionary`2");
constexpr auto *pSystemValueTypeName = W("System.ValueType");
constexpr auto *pSystemObjectName = W("System.Object");
constexpr auto *pSystemInt32Name = W("System.Int32");
constexpr auto *pSystemConsoleName = W("System.Console");

// The element type bytes of the method signatures of the tests (ECMA-335 II.23.2): the calling convention of a method
// without generic parameters, the return type and the parameter types.
constexpr uint8_t sigCallConvDefault = 0x00;
constexpr uint8_t sigVoid = 0x01;
constexpr uint8_t sigInt32 = 0x08;
constexpr uint8_t sigString = 0x0e;
constexpr uint8_t sigByRef = 0x10;     // BYREF: a reference to the type that follows it
constexpr uint8_t sigTypeVar = 0x13;   // VAR: a generic parameter of the declaring type, followed by its ordinal
constexpr uint8_t sigMethodVar = 0x1e; // MVAR: a generic parameter of the method, followed by its ordinal

// The custom attribute blob prolog (ECMA-335 II.23.3).
constexpr uint8_t blobPrologLowByte = 0x01;
constexpr uint8_t blobPrologHighByte = 0x00;

// The method token that the metadata of the tests does not declare.
constexpr mdMethodDef unknownMethodToken = static_cast<mdMethodDef>(TokenFromRid(99, mdtMethodDef));

// Returns the signature bytes of a method without generic parameters: the default calling convention, the return
// type "void" and the given parameter types.
std::vector<uint8_t> MakeMethodSig(const std::vector<uint8_t> &paramTypes)
{
    std::vector<uint8_t> sig{sigCallConvDefault, static_cast<uint8_t>(paramTypes.size()), sigVoid};
    sig.insert(sig.end(), paramTypes.cbegin(), paramTypes.cend());
    return sig;
}

// Builds the blob of a custom attribute whose constructor takes a single string argument, as read by the metadata
// helpers. The test strings are short, so the length fits into one compressed integer byte.
std::vector<uint8_t> MakeStringAttributeBlob(std::string_view text)
{
    std::vector<uint8_t> blob;
    blob.push_back(blobPrologLowByte);
    blob.push_back(blobPrologHighByte);
    blob.push_back(static_cast<uint8_t>(text.size()));
    blob.insert(blob.end(), text.cbegin(), text.cend());
    return blob;
}

// Creates an entry of the namespace import list.
PDB::Imports MakeNamespaceImport(const std::string &targetNamespace)
{
    PDB::Imports entry;
    entry.targetNamespace = targetNamespace;
    return entry;
}

// Creates an entry of the namespace alias list: "using <alias> = <namespace>;".
PDB::Imports MakeNamespaceAlias(const std::string &alias, const std::string &targetNamespace)
{
    PDB::Imports entry;
    entry.alias = alias;
    entry.targetNamespace = targetNamespace;
    return entry;
}

// Creates an entry of the type alias list: "using <alias> = <type>;".
PDB::Imports MakeTypeAlias(const std::string &alias, const std::string &displayName)
{
    PDB::Imports entry;
    entry.alias = alias;
    entry.displayName = displayName;
    return entry;
}

// The fixture of the eval metadata helper tests. The fixture builds the debuggee of the code under test: the module
// with its metadata import, the class and the type of the class, the function of the method and the IL frame of the
// function. A test adds the metadata of the types and the methods that it needs, wires the members of the debuggee
// and checks which layers the helpers called and which names, types and tokens they reported.
class EvalMetadataHelpersLayerTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = EvalMetadataHelpersStub{};

        m_module.pMetaDataImport = &m_metaDataImport;
        m_class.pModule = &m_module;
        m_function.pModule = &m_module;
        m_frame.pFunction = &m_function;
        m_type.pClass = &m_class;
    }

    void TearDown() override
    {
        GetStub() = EvalMetadataHelpersStub{};
    }

    // Returns the ICorDebugFrame interface of the test frame, which the frames layer reports through the stub.
    [[nodiscard]] ICorDebugFrame *Frame() noexcept
    {
        return static_cast<ICorDebugFrame *>(&m_frame);
    }

    // Returns the state of the test doubles.
    [[nodiscard]] static EvalMetadataHelpersStub &Stub() noexcept
    {
        return GetStub();
    }

    // Returns the metadata import of the module, which the helpers read the metadata of the module through.
    [[nodiscard]] IMetaDataImport *MetaDataImport() noexcept
    {
        return &m_metaDataImport;
    }

    // Wires a type to its class: the type reports the class, the class reports the type definition token, and the
    // parameterized type of the class is the type itself, so the type creation of the helpers reports the type that
    // the test configured.
    void SetUpType(FakeType &type, FakeClass &typeClass, mdTypeDef typeDef, CorElementType elemType)
    {
        type.elemType = elemType;
        type.pClass = &typeClass;
        typeClass.token = typeDef;
        typeClass.pModule = &m_module;
        typeClass.class2.pParameterizedType = &type;
    }

    // Adds the method `name` of the type `typeDef` with the given attributes and signature bytes, and wires the
    // function of the frame to that method, so the frame reports the method that the test configured.
    mdMethodDef AddFrameMethod(mdTypeDef typeDef, const WSTRING &name, DWORD flags = 0,
                               std::vector<uint8_t> signature = {})
    {
        const mdMethodDef methodDef = m_metaDataImport.AddMethodDef(typeDef, name, flags, std::move(signature));
        m_function.token = methodDef;
        return methodDef;
    }

  public:

    // The debuggee of the tests: the thread, the frame, the function, the module, the class, the type and the
    // metadata of the module.
    FakeThread m_thread;
    FakeFrame m_frame;
    FakeFunction m_function;
    FakeModule m_module;
    FakeClass m_class;
    FakeType m_type;
    FakeMetaDataImport2 m_metaDataImport;
};

// -----------------------------------------------------------------------------
// EnumerateTypeParameters()
// -----------------------------------------------------------------------------

// The type parameters of the type are appended after the entries that the list of the caller holds.
TEST_F(EvalMetadataHelpersLayerTest, EnumerateTypeParametersAppendsTypeParameters)
{
    FakeType firstParam;
    FakeType secondParam;
    m_type.typeParameters = {&firstParam, &secondParam};

    FakeType existingParam;
    existingParam.AddRef();
    std::vector<ToRelease<ICorDebugType>> trTypeParams;
    trTypeParams.emplace_back(static_cast<ICorDebugType *>(&existingParam));

    EvalMetadataHelpers::EnumerateTypeParameters(&m_type, trTypeParams);

    ASSERT_EQ(trTypeParams.size(), 3U);
    EXPECT_EQ(trTypeParams.at(0).GetPtr(), static_cast<ICorDebugType *>(&existingParam));
    EXPECT_EQ(trTypeParams.at(1).GetPtr(), static_cast<ICorDebugType *>(&firstParam));
    EXPECT_EQ(trTypeParams.at(2).GetPtr(), static_cast<ICorDebugType *>(&secondParam));
}

// A type that cannot enumerate its type parameters contributes no entries, and the list of the caller is kept.
TEST_F(EvalMetadataHelpersLayerTest, EnumerateTypeParametersSkipsTypeWithoutEnumeration)
{
    m_type.typeParameters = {&m_type};
    m_type.enumerateTypeParametersResult = E_FAIL;

    std::vector<ToRelease<ICorDebugType>> trTypeParams;

    EvalMetadataHelpers::EnumerateTypeParameters(&m_type, trTypeParams);

    EXPECT_TRUE(trTypeParams.empty());
}

// A type whose enumeration reports no count contributes no entries, since the number of the type parameters cannot be
// read.
TEST_F(EvalMetadataHelpersLayerTest, EnumerateTypeParametersSkipsTypeWithoutCount)
{
    FakeType typeParam;
    m_type.typeParameters = {&typeParam};
    m_type.typeEnum.getCountResult = E_FAIL;

    std::vector<ToRelease<ICorDebugType>> trTypeParams;

    EvalMetadataHelpers::EnumerateTypeParameters(&m_type, trTypeParams);

    EXPECT_TRUE(trTypeParams.empty());
}

// A type without type parameters contributes no entries.
TEST_F(EvalMetadataHelpersLayerTest, EnumerateTypeParametersSkipsTypeWithoutTypeParameters)
{
    std::vector<ToRelease<ICorDebugType>> trTypeParams;

    EvalMetadataHelpers::EnumerateTypeParameters(&m_type, trTypeParams);

    EXPECT_TRUE(trTypeParams.empty());
}

// The enumeration reports the number of the type parameters in advance, so the entries that the enumeration did not
// fill are dropped.
TEST_F(EvalMetadataHelpersLayerTest, EnumerateTypeParametersDropsUnfilledTail)
{
    FakeType typeParam;
    m_type.typeParameters = {&typeParam};
    m_type.typeEnum.countOverride = 3;

    std::vector<ToRelease<ICorDebugType>> trTypeParams;

    EvalMetadataHelpers::EnumerateTypeParameters(&m_type, trTypeParams);

    ASSERT_EQ(trTypeParams.size(), 1U);
    EXPECT_EQ(trTypeParams.at(0).GetPtr(), static_cast<ICorDebugType *>(&typeParam));
}

// The type parameters that the enumeration does not fetch are dropped, so a fetch that fails contributes no entries.
TEST_F(EvalMetadataHelpersLayerTest, EnumerateTypeParametersDropsParametersWhenNextFails)
{
    FakeType typeParam;
    m_type.typeParameters = {&typeParam};
    m_type.typeEnum.nextResult = E_FAIL;

    std::vector<ToRelease<ICorDebugType>> trTypeParams;

    EvalMetadataHelpers::EnumerateTypeParameters(&m_type, trTypeParams);

    EXPECT_TRUE(trTypeParams.empty());
}

// -----------------------------------------------------------------------------
// FindThisProxyFieldValue()
// -----------------------------------------------------------------------------

// The "this" reference of the generated code is stored in the "<>4__this" field of the display class, so the value
// of that field is reported, and the value passed by the caller is dereferenced first.
TEST_F(EvalMetadataHelpersLayerTest, FindsThisProxyFieldOfDisplayClass)
{
    const mdTypeDef displayClassTypeDef = m_metaDataImport.AddTypeDef(W("Ns.C+<>c__DisplayClass0_0"));
    m_metaDataImport.AddFieldDef(displayClassTypeDef, pHoistedLocalFieldName);
    const mdFieldDef thisProxyFieldDef = m_metaDataImport.AddFieldDef(displayClassTypeDef, pThisProxyFieldName);
    m_class.token = displayClassTypeDef;

    FakeValue thisProxyValue;
    FakeValue displayClassValue;
    displayClassValue.objectValue.fieldValues[{displayClassTypeDef, thisProxyFieldDef}] = &thisProxyValue;

    ICorDebugValue *pResultValue = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindThisProxyFieldValue(MetaDataImport(), &m_class, displayClassTypeDef,
                                                           &displayClassValue, &pResultValue),
              S_OK);
    EXPECT_EQ(pResultValue, &thisProxyValue);

    ASSERT_EQ(Stub().dereferenceRequests.size(), 1U);
    EXPECT_EQ(Stub().dereferenceRequests.at(0).pValue, &displayClassValue);
    EXPECT_TRUE(Stub().dereferenceRequests.at(0).hasIsNullOutput);

    ASSERT_EQ(displayClassValue.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(displayClassValue.objectValue.getFieldValueRequests.at(0).classToken, displayClassTypeDef);
    EXPECT_EQ(displayClassValue.objectValue.getFieldValueRequests.at(0).fieldDef, thisProxyFieldDef);
}

// The value of generated code is stored in a nested display class, which the "<>8__1" field of the outer display
// class references; the walk follows the reference and reports the "this" reference of the nested class.
TEST_F(EvalMetadataHelpersLayerTest, FollowsNestedDisplayClassToThisProxyField)
{
    const mdTypeDef outerTypeDef = m_metaDataImport.AddTypeDef(W("Ns.C+<>c__DisplayClass0_0"));
    const mdFieldDef nestedFieldDef = m_metaDataImport.AddFieldDef(outerTypeDef, pDisplayClassFieldName);
    const mdTypeDef nestedTypeDef = m_metaDataImport.AddNestedTypeDef(W("<>c__DisplayClass0_1"), outerTypeDef);
    const mdFieldDef thisProxyFieldDef = m_metaDataImport.AddFieldDef(nestedTypeDef, pThisProxyFieldName);
    m_class.token = outerTypeDef;

    FakeClass nestedClass;
    FakeType nestedType;
    SetUpType(nestedType, nestedClass, nestedTypeDef, ELEMENT_TYPE_CLASS);

    FakeValue thisProxyValue;
    FakeValue nestedValue;
    nestedValue.value2.pExactType = &nestedType;
    nestedValue.objectValue.fieldValues[{nestedTypeDef, thisProxyFieldDef}] = &thisProxyValue;
    FakeValue outerValue;
    outerValue.objectValue.fieldValues[{outerTypeDef, nestedFieldDef}] = &nestedValue;

    ICorDebugValue *pResultValue = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindThisProxyFieldValue(MetaDataImport(), &m_class, outerTypeDef, &outerValue,
                                                           &pResultValue),
              S_OK);
    EXPECT_EQ(pResultValue, &thisProxyValue);

    ASSERT_EQ(Stub().dereferenceRequests.size(), 2U);
    EXPECT_EQ(Stub().dereferenceRequests.at(0).pValue, &outerValue);
    EXPECT_EQ(Stub().dereferenceRequests.at(1).pValue, &nestedValue);

    ASSERT_EQ(outerValue.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(outerValue.objectValue.getFieldValueRequests.at(0).classToken, outerTypeDef);
    EXPECT_EQ(outerValue.objectValue.getFieldValueRequests.at(0).fieldDef, nestedFieldDef);
    ASSERT_EQ(nestedValue.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(nestedValue.objectValue.getFieldValueRequests.at(0).classToken, nestedTypeDef);
    EXPECT_EQ(nestedValue.objectValue.getFieldValueRequests.at(0).fieldDef, thisProxyFieldDef);
}

// A display class without the generated fields of the "this" reference and of a nested display class reports success
// without a value.
TEST_F(EvalMetadataHelpersLayerTest, ReportsNoThisProxyFieldWithoutGeneratedField)
{
    const mdTypeDef displayClassTypeDef = m_metaDataImport.AddTypeDef(W("Ns.C+<>c__DisplayClass0_0"));
    m_metaDataImport.AddFieldDef(displayClassTypeDef, pHoistedLocalFieldName);
    m_metaDataImport.AddFieldDef(displayClassTypeDef, W("x"));
    m_class.token = displayClassTypeDef;

    FakeValue displayClassValue;

    ICorDebugValue *pResultValue = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindThisProxyFieldValue(MetaDataImport(), &m_class, displayClassTypeDef,
                                                           &displayClassValue, &pResultValue),
              S_OK);
    EXPECT_EQ(pResultValue, nullptr);
    EXPECT_TRUE(displayClassValue.objectValue.getFieldValueRequests.empty());
}

// A null reference has no fields to inspect, so the lookup rejects the value.
TEST_F(EvalMetadataHelpersLayerTest, FindThisProxyFieldRejectsNullReference)
{
    const mdTypeDef displayClassTypeDef = m_metaDataImport.AddTypeDef(W("Ns.C+<>c__DisplayClass0_0"));
    m_metaDataImport.AddFieldDef(displayClassTypeDef, pThisProxyFieldName);
    m_class.token = displayClassTypeDef;
    Stub().dereferencedIsNull = TRUE;

    FakeValue displayClassValue;

    ICorDebugValue *pResultValue = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindThisProxyFieldValue(MetaDataImport(), &m_class, displayClassTypeDef,
                                                           &displayClassValue, &pResultValue),
              E_INVALIDARG);
    EXPECT_EQ(pResultValue, nullptr);
    EXPECT_TRUE(displayClassValue.objectValue.getFieldValueRequests.empty());
}

// The failure of the dereference of the value is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, FindThisProxyFieldPropagatesDereferenceFailure)
{
    const mdTypeDef displayClassTypeDef = m_metaDataImport.AddTypeDef(W("Ns.C+<>c__DisplayClass0_0"));
    m_metaDataImport.AddFieldDef(displayClassTypeDef, pThisProxyFieldName);
    m_class.token = displayClassTypeDef;
    Stub().dereferenceResult = E_FAIL;

    FakeValue displayClassValue;

    ICorDebugValue *pResultValue = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindThisProxyFieldValue(MetaDataImport(), &m_class, displayClassTypeDef,
                                                           &displayClassValue, &pResultValue),
              E_FAIL);
    EXPECT_TRUE(displayClassValue.objectValue.getFieldValueRequests.empty());
}

// The failure of the enumeration of the fields is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, FindThisProxyFieldPropagatesFieldEnumerationFailure)
{
    const mdTypeDef displayClassTypeDef = m_metaDataImport.AddTypeDef(W("Ns.C+<>c__DisplayClass0_0"));
    m_metaDataImport.AddFieldDef(displayClassTypeDef, pThisProxyFieldName);
    m_class.token = displayClassTypeDef;
    m_metaDataImport.enumFieldsResult = E_FAIL;

    FakeValue displayClassValue;

    ICorDebugValue *pResultValue = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindThisProxyFieldValue(MetaDataImport(), &m_class, displayClassTypeDef,
                                                           &displayClassValue, &pResultValue),
              E_FAIL);
}

// The failure of the read of a field name is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, FindThisProxyFieldPropagatesFieldNameFailure)
{
    const mdTypeDef displayClassTypeDef = m_metaDataImport.AddTypeDef(W("Ns.C+<>c__DisplayClass0_0"));
    m_metaDataImport.AddFieldDef(displayClassTypeDef, pThisProxyFieldName);
    m_class.token = displayClassTypeDef;
    m_metaDataImport.getFieldPropsResult = E_FAIL;

    FakeValue displayClassValue;

    ICorDebugValue *pResultValue = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindThisProxyFieldValue(MetaDataImport(), &m_class, displayClassTypeDef,
                                                           &displayClassValue, &pResultValue),
              E_FAIL);
}

// The failure of the read of the value of the "this" reference field is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, FindThisProxyFieldPropagatesFieldValueFailure)
{
    const mdTypeDef displayClassTypeDef = m_metaDataImport.AddTypeDef(W("Ns.C+<>c__DisplayClass0_0"));
    m_metaDataImport.AddFieldDef(displayClassTypeDef, pThisProxyFieldName);
    m_class.token = displayClassTypeDef;

    // The value of the field is not configured, so the read of the field value fails.
    FakeValue displayClassValue;

    ICorDebugValue *pResultValue = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindThisProxyFieldValue(MetaDataImport(), &m_class, displayClassTypeDef,
                                                           &displayClassValue, &pResultValue),
              E_FAIL);
    ASSERT_EQ(displayClassValue.objectValue.getFieldValueRequests.size(), 1U);
}

// A value that does not expose the object value interface has no fields to read, so the lookup reports that the
// interface is not available.
TEST_F(EvalMetadataHelpersLayerTest, FindThisProxyFieldFailsWithoutObjectValueInterface)
{
    const mdTypeDef displayClassTypeDef = m_metaDataImport.AddTypeDef(W("Ns.C+<>c__DisplayClass0_0"));
    m_metaDataImport.AddFieldDef(displayClassTypeDef, pThisProxyFieldName);
    m_class.token = displayClassTypeDef;

    FakeValue displayClassValue;
    displayClassValue.supportObjectValue = false;

    ICorDebugValue *pResultValue = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindThisProxyFieldValue(MetaDataImport(), &m_class, displayClassTypeDef,
                                                           &displayClassValue, &pResultValue),
              E_NOINTERFACE);
}

// A nested display class whose field holds no value cannot be inspected, so the walk fails.
TEST_F(EvalMetadataHelpersLayerTest, FindThisProxyFieldPropagatesNestedFieldValueFailure)
{
    const mdTypeDef outerTypeDef = m_metaDataImport.AddTypeDef(W("Ns.C+<>c__DisplayClass0_0"));
    const mdFieldDef nestedFieldDef = m_metaDataImport.AddFieldDef(outerTypeDef, pDisplayClassFieldName);
    m_class.token = outerTypeDef;

    // The value of the field of the nested display class is not configured, so the read of the field value fails.
    FakeValue outerValue;

    ICorDebugValue *pResultValue = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindThisProxyFieldValue(MetaDataImport(), &m_class, outerTypeDef, &outerValue,
                                                           &pResultValue),
              E_FAIL);
    EXPECT_EQ(pResultValue, nullptr);
    ASSERT_EQ(outerValue.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(outerValue.objectValue.getFieldValueRequests.at(0).classToken, outerTypeDef);
    EXPECT_EQ(outerValue.objectValue.getFieldValueRequests.at(0).fieldDef, nestedFieldDef);
}

// A nested display class whose exact type cannot be read fails the walk, since the class of the nested value is not
// known.
TEST_F(EvalMetadataHelpersLayerTest, FindThisProxyFieldPropagatesNestedValueTypeFailure)
{
    const mdTypeDef outerTypeDef = m_metaDataImport.AddTypeDef(W("Ns.C+<>c__DisplayClass0_0"));
    const mdFieldDef nestedFieldDef = m_metaDataImport.AddFieldDef(outerTypeDef, pDisplayClassFieldName);
    m_class.token = outerTypeDef;

    FakeValue nestedValue;
    nestedValue.value2.getExactTypeResult = E_FAIL;
    FakeValue outerValue;
    outerValue.objectValue.fieldValues[{outerTypeDef, nestedFieldDef}] = &nestedValue;

    ICorDebugValue *pResultValue = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindThisProxyFieldValue(MetaDataImport(), &m_class, outerTypeDef, &outerValue,
                                                           &pResultValue),
              E_FAIL);
}

// A nested display class value that does not expose the value 2 interface has no exact type, so the walk fails.
TEST_F(EvalMetadataHelpersLayerTest, FindThisProxyFieldPropagatesNestedValueInterfaceFailure)
{
    const mdTypeDef outerTypeDef = m_metaDataImport.AddTypeDef(W("Ns.C+<>c__DisplayClass0_0"));
    const mdFieldDef nestedFieldDef = m_metaDataImport.AddFieldDef(outerTypeDef, pDisplayClassFieldName);
    m_class.token = outerTypeDef;

    FakeValue nestedValue;
    nestedValue.supportValue2 = false;
    FakeValue outerValue;
    outerValue.objectValue.fieldValues[{outerTypeDef, nestedFieldDef}] = &nestedValue;

    ICorDebugValue *pResultValue = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindThisProxyFieldValue(MetaDataImport(), &m_class, outerTypeDef, &outerValue,
                                                           &pResultValue),
              E_NOINTERFACE);
    EXPECT_EQ(pResultValue, nullptr);
}

// The failure of the read of the token of the class of a nested display class is reported to the caller, since the
// walk cannot continue to the nested class without its type definition token.
TEST_F(EvalMetadataHelpersLayerTest, FindThisProxyFieldPropagatesNestedClassTokenFailure)
{
    const mdTypeDef outerTypeDef = m_metaDataImport.AddTypeDef(W("Ns.C+<>c__DisplayClass0_0"));
    const mdFieldDef nestedFieldDef = m_metaDataImport.AddFieldDef(outerTypeDef, pDisplayClassFieldName);
    const mdTypeDef nestedTypeDef = m_metaDataImport.AddNestedTypeDef(W("<>c__DisplayClass0_1"), outerTypeDef);
    m_class.token = outerTypeDef;

    FakeClass nestedClass;
    FakeType nestedType;
    SetUpType(nestedType, nestedClass, nestedTypeDef, ELEMENT_TYPE_CLASS);
    nestedClass.getTokenResult = E_FAIL;

    FakeValue nestedValue;
    nestedValue.value2.pExactType = &nestedType;
    FakeValue outerValue;
    outerValue.objectValue.fieldValues[{outerTypeDef, nestedFieldDef}] = &nestedValue;

    ICorDebugValue *pResultValue = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindThisProxyFieldValue(MetaDataImport(), &m_class, outerTypeDef, &outerValue,
                                                           &pResultValue),
              E_FAIL);
    EXPECT_EQ(pResultValue, nullptr);
}

// -----------------------------------------------------------------------------
// GetFirstUserCodeEnclosingClass()
// -----------------------------------------------------------------------------

// A type of the user code is its own user code class.
TEST_F(EvalMetadataHelpersLayerTest, GetFirstUserCodeEnclosingClassKeepsUserType)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);

    mdTypeDef resultTypeDef = mdTypeDefNil;
    EXPECT_EQ(EvalMetadataHelpers::GetFirstUserCodeEnclosingClass(MetaDataImport(), userTypeDef, resultTypeDef), S_OK);
    EXPECT_EQ(resultTypeDef, userTypeDef);
}

// The types that the compiler generates for the lambdas and the async state machines are nested classes, so the walk
// goes up to the class of the user code that encloses them.
TEST_F(EvalMetadataHelpersLayerTest, GetFirstUserCodeEnclosingClassWalksUpToUserType)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef stateMachineTypeDef = m_metaDataImport.AddNestedTypeDef(pStateMachineTypeName, userTypeDef);
    const mdTypeDef displayClassTypeDef = m_metaDataImport.AddNestedTypeDef(pDisplayClassName, stateMachineTypeDef);

    mdTypeDef resultTypeDef = mdTypeDefNil;
    EXPECT_EQ(EvalMetadataHelpers::GetFirstUserCodeEnclosingClass(MetaDataImport(), displayClassTypeDef, resultTypeDef),
              S_OK);
    EXPECT_EQ(resultTypeDef, userTypeDef);
}

// A synthesized name of a type at the top level has no enclosing class, so the lookup fails.
TEST_F(EvalMetadataHelpersLayerTest, GetFirstUserCodeEnclosingClassFailsForTopLevelGeneratedType)
{
    const mdTypeDef generatedTypeDef = m_metaDataImport.AddTypeDef(pStateMachineTypeName);

    mdTypeDef resultTypeDef = mdTypeDefNil;
    EXPECT_EQ(EvalMetadataHelpers::GetFirstUserCodeEnclosingClass(MetaDataImport(), generatedTypeDef, resultTypeDef),
              E_FAIL);
    EXPECT_EQ(resultTypeDef, mdTypeDefNil);
}

// The failure of the read of a type name is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, GetFirstUserCodeEnclosingClassPropagatesTypeNameFailure)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    m_metaDataImport.getTypeDefPropsResult = E_FAIL;

    mdTypeDef resultTypeDef = mdTypeDefNil;
    EXPECT_EQ(EvalMetadataHelpers::GetFirstUserCodeEnclosingClass(MetaDataImport(), userTypeDef, resultTypeDef),
              E_FAIL);
    EXPECT_EQ(resultTypeDef, mdTypeDefNil);
}

// The failure of the lookup of the enclosing class is reported to the caller, since the nested type whose name could
// not be skipped stays unresolved.
TEST_F(EvalMetadataHelpersLayerTest, GetFirstUserCodeEnclosingClassPropagatesEnclosingClassFailure)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef stateMachineTypeDef = m_metaDataImport.AddNestedTypeDef(pStateMachineTypeName, userTypeDef);
    m_metaDataImport.getNestedClassPropsResult = E_FAIL;

    mdTypeDef resultTypeDef = mdTypeDefNil;
    EXPECT_EQ(EvalMetadataHelpers::GetFirstUserCodeEnclosingClass(MetaDataImport(), stateMachineTypeDef, resultTypeDef),
              E_FAIL);
    EXPECT_EQ(resultTypeDef, mdTypeDefNil);
}

// -----------------------------------------------------------------------------
// GetFQDisplayTypeName()
// -----------------------------------------------------------------------------

// The frame of the code point is resolved through the frames layer, and the failure of the frame lookup is reported
// to the caller without touching the results.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNamePropagatesFrameLookupFailure)
{
    Stub().getFrameAtResult = E_FAIL;

    std::string displayTypeName = "unchanged";
    bool haveThis = true;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        E_FAIL);
    ASSERT_EQ(Stub().getFrameAtRequests.size(), 1U);
    EXPECT_EQ(Stub().getFrameAtRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(Stub().getFrameAtRequests.at(0).level.GetScalarValue(), testFrameLevel);
    EXPECT_EQ(displayTypeName, "unchanged");
    EXPECT_TRUE(haveThis);
}

// A thread without a frame at the frame level has no method to report.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNameFailsWithoutFrame)
{
    std::string displayTypeName;
    bool haveThis = false;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        E_FAIL);
    EXPECT_EQ(Stub().getFrameAtRequests.size(), 1U);
    EXPECT_TRUE(displayTypeName.empty());
}

// The failure of the lookup of the function of the frame is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNamePropagatesFunctionLookupFailure)
{
    Stub().pFoundFrame = Frame();
    m_frame.getFunctionResult = E_FAIL;

    std::string displayTypeName;
    bool haveThis = false;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        E_FAIL);
}

// The failure of the lookup of the module of the function is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNamePropagatesModuleLookupFailure)
{
    Stub().pFoundFrame = Frame();
    m_function.pModule = nullptr;

    std::string displayTypeName;
    bool haveThis = false;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        E_FAIL);
}

// The failure of the lookup of the metadata import of the module is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNamePropagatesMetadataInterfaceFailure)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    AddFrameMethod(typeDef, pMethodName);
    Stub().pFoundFrame = Frame();
    m_module.metaDataInterfaceResult = E_FAIL;

    std::string displayTypeName;
    bool haveThis = false;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        E_FAIL);
}

// The failure of the lookup of the method token of the function is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNamePropagatesMethodTokenFailure)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    AddFrameMethod(typeDef, pMethodName);
    Stub().pFoundFrame = Frame();
    m_function.getTokenResult = E_FAIL;

    std::string displayTypeName;
    bool haveThis = false;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        E_FAIL);
}

// A method token that the metadata of the module does not declare fails the read of the method, so the name of the
// type of the frame cannot be resolved.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNamePropagatesMethodNameFailure)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    AddFrameMethod(typeDef, pMethodName);
    m_function.token = unknownMethodToken;
    Stub().pFoundFrame = Frame();

    std::string displayTypeName;
    bool haveThis = false;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        E_INVALIDARG);
}

// The declaring type of the method of the frame must be a type definition, so a method whose declaring token is not
// a type definition fails the lookup.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNameRejectsNonTypeDefDeclaringType)
{
    const mdTypeRef typeRef = m_metaDataImport.AddTypeRef(pUserTypeName);
    AddFrameMethod(static_cast<mdTypeDef>(typeRef), pMethodName);
    Stub().pFoundFrame = Frame();

    std::string displayTypeName;
    bool haveThis = false;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        E_FAIL);
}

// The failure of the resolution of the name of the declaring type is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNamePropagatesDisplayNameFailure)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    AddFrameMethod(typeDef, pMethodName, mdStatic);
    Stub().pFoundFrame = Frame();
    m_metaDataImport.getTypeDefPropsResult = E_FAIL;

    std::string displayTypeName = "unchanged";
    bool haveThis = true;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        E_FAIL);
    EXPECT_TRUE(displayTypeName.empty());
    EXPECT_FALSE(haveThis);
}

// A static method has no "this" reference, and the name of the type that declares the method is reported. The
// generated code of the method and the frame arguments are not read for a static method.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNameReportsStaticMethodWithoutThis)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    AddFrameMethod(typeDef, pMethodName, mdStatic);
    Stub().pFoundFrame = Frame();
    m_frame.supportILFrame = false;

    std::string displayTypeName;
    bool haveThis = true;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        S_OK);
    EXPECT_EQ(displayTypeName, "Ns.C");
    EXPECT_FALSE(haveThis);
}

// An instance method of the user code has a "this" reference, and the name of the type that declares the method is
// reported.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNameReportsInstanceMethodWithThis)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    AddFrameMethod(typeDef, pMethodName);
    Stub().pFoundFrame = Frame();
    m_frame.supportILFrame = false;

    std::string displayTypeName;
    bool haveThis = false;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        S_OK);
    EXPECT_EQ(displayTypeName, "Ns.C");
    EXPECT_TRUE(haveThis);
}

// The generic arguments of the frame fill the generic parameter list of the name of the type.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNameResolvesGenericTypeArguments)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pGenericTypeName);
    AddFrameMethod(typeDef, pMethodName);
    Stub().pFoundFrame = Frame();
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    m_frame.ilFrame2.typeParameters = {&intType};

    std::string displayTypeName;
    bool haveThis = false;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        S_OK);
    EXPECT_EQ(displayTypeName, "Ns.List<int>");
    EXPECT_TRUE(haveThis);
}

// The MoveNext method of an async state machine is compiler generated code: the name of the type of the user code
// that encloses the state machine is reported, and the state machine reports the "this" reference of the user code
// that its "<>4__this" field holds.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNameResolvesAsyncStateMachine)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef stateMachineTypeDef = m_metaDataImport.AddNestedTypeDef(pStateMachineTypeName, userTypeDef);
    const mdFieldDef thisProxyFieldDef = m_metaDataImport.AddFieldDef(stateMachineTypeDef, pThisProxyFieldName);
    AddFrameMethod(stateMachineTypeDef, pMoveNextMethodName);
    Stub().pFoundFrame = Frame();
    m_function.pClass = &m_class;
    m_class.token = stateMachineTypeDef;

    FakeValue userThis;
    FakeValue stateMachineValue;
    stateMachineValue.objectValue.fieldValues[{stateMachineTypeDef, thisProxyFieldDef}] = &userThis;
    m_frame.arguments = {&stateMachineValue};

    std::string displayTypeName;
    bool haveThis = false;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        S_OK);
    EXPECT_EQ(displayTypeName, "Ns.C");
    EXPECT_TRUE(haveThis);

    ASSERT_EQ(m_frame.requestedArguments.size(), 1U);
    EXPECT_EQ(m_frame.requestedArguments.at(0), 0U);
    ASSERT_EQ(Stub().dereferenceRequests.size(), 1U);
    EXPECT_EQ(Stub().dereferenceRequests.at(0).pValue, &stateMachineValue);
    ASSERT_EQ(stateMachineValue.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(stateMachineValue.objectValue.getFieldValueRequests.at(0).classToken, stateMachineTypeDef);
    EXPECT_EQ(stateMachineValue.objectValue.getFieldValueRequests.at(0).fieldDef, thisProxyFieldDef);
}

// An async state machine of a static method holds no "this" reference, so the name of the type of the user code is
// reported without the "this" reference.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNameReportsAsyncStateMachineWithoutThis)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef stateMachineTypeDef = m_metaDataImport.AddNestedTypeDef(pStateMachineTypeName, userTypeDef);
    AddFrameMethod(stateMachineTypeDef, pMoveNextMethodName);
    Stub().pFoundFrame = Frame();
    m_function.pClass = &m_class;
    m_class.token = stateMachineTypeDef;

    FakeValue stateMachineValue;
    m_frame.arguments = {&stateMachineValue};

    std::string displayTypeName;
    bool haveThis = true;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        S_OK);
    EXPECT_EQ(displayTypeName, "Ns.C");
    EXPECT_FALSE(haveThis);
}

// The failure of the lookup of the class of the function of a generated method is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNamePropagatesFunctionClassFailure)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef stateMachineTypeDef = m_metaDataImport.AddNestedTypeDef(pStateMachineTypeName, userTypeDef);
    AddFrameMethod(stateMachineTypeDef, pMoveNextMethodName);
    Stub().pFoundFrame = Frame();
    m_function.getClassResult = E_FAIL;

    std::string displayTypeName;
    bool haveThis = false;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        E_FAIL);
    EXPECT_TRUE(displayTypeName.empty());
}

// A frame that is not an IL frame has no arguments to read, so the lookup of the "this" reference of a generated
// method reports that the interface is not available.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNameFailsWithoutILFrame)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef stateMachineTypeDef = m_metaDataImport.AddNestedTypeDef(pStateMachineTypeName, userTypeDef);
    AddFrameMethod(stateMachineTypeDef, pMoveNextMethodName);
    Stub().pFoundFrame = Frame();
    m_function.pClass = &m_class;
    m_class.token = stateMachineTypeDef;
    m_frame.supportILFrame = false;

    std::string displayTypeName;
    bool haveThis = false;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        E_NOINTERFACE);
    EXPECT_TRUE(displayTypeName.empty());
}

// The failure of the read of the "this" argument of a generated method is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNamePropagatesThisArgumentFailure)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef stateMachineTypeDef = m_metaDataImport.AddNestedTypeDef(pStateMachineTypeName, userTypeDef);
    AddFrameMethod(stateMachineTypeDef, pMoveNextMethodName);
    Stub().pFoundFrame = Frame();
    m_function.pClass = &m_class;
    m_class.token = stateMachineTypeDef;
    m_frame.getArgumentResult = E_FAIL;

    std::string displayTypeName;
    bool haveThis = false;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        E_FAIL);
    EXPECT_TRUE(displayTypeName.empty());
}

// A null "this" reference of the generated code has no fields to inspect, so the failure of the lookup of the "this"
// reference of the user code is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNamePropagatesThisProxyFailure)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef stateMachineTypeDef = m_metaDataImport.AddNestedTypeDef(pStateMachineTypeName, userTypeDef);
    AddFrameMethod(stateMachineTypeDef, pMoveNextMethodName);
    Stub().pFoundFrame = Frame();
    m_function.pClass = &m_class;
    m_class.token = stateMachineTypeDef;
    Stub().dereferencedIsNull = TRUE;

    FakeValue stateMachineValue;
    m_frame.arguments = {&stateMachineValue};

    std::string displayTypeName;
    bool haveThis = false;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        E_INVALIDARG);
    EXPECT_TRUE(displayTypeName.empty());
    EXPECT_TRUE(haveThis);
}

// The method of a lambda lives in the display class of the lambda, so the name of the type of the user code that
// encloses the display class is reported.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayTypeNameResolvesLambdaDisplayClass)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef displayClassTypeDef = m_metaDataImport.AddNestedTypeDef(pDisplayClassName, userTypeDef);
    AddFrameMethod(displayClassTypeDef, pLambdaMethodName);
    Stub().pFoundFrame = Frame();
    m_function.pClass = &m_class;
    m_class.token = displayClassTypeDef;

    FakeValue displayClassValue;
    m_frame.arguments = {&displayClassValue};

    std::string displayTypeName;
    bool haveThis = true;
    EXPECT_EQ(
        EvalMetadataHelpers::GetFQDisplayTypeName(&m_thread, FrameLevel{testFrameLevel}, displayTypeName, haveThis),
        S_OK);
    EXPECT_EQ(displayTypeName, "Ns.C");
    EXPECT_FALSE(haveThis);
}

// -----------------------------------------------------------------------------
// GetFQDisplayRealCodeMethodName() of a frame
// -----------------------------------------------------------------------------

// A method without parameters is reported with the name of its declaring type, and its kickoff method is looked up
// through the debug info layer first.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameReportsMethodWithoutParameters)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef = AddFrameMethod(typeDef, pMethodName, 0, MakeMethodSig({}));
    FakeValue thisValue;
    m_frame.arguments = {&thisValue};
    Stub().debugInfoKickoffResult = E_FAIL;

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.Foo()");

    ASSERT_EQ(Stub().kickoffMethodRequests.size(), 1U);
    EXPECT_EQ(Stub().kickoffMethodRequests.at(0).pModule, &m_module);
    EXPECT_EQ(Stub().kickoffMethodRequests.at(0).moveNextMethodToken, methodDef);
    EXPECT_TRUE(Stub().walkGeneratedClassFieldsRequests.empty());
}

// The parameters of a static method are reported with their types and their names, and the arguments of the frame
// start from the first parameter, since a static method has no "this" reference.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameReportsStaticMethodParameters)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef = AddFrameMethod(typeDef, pMethodName, mdStatic, MakeMethodSig({sigInt32, sigString}));
    m_metaDataImport.AddParamDef(methodDef, 1, 0, W("a"));
    m_metaDataImport.AddParamDef(methodDef, 2, 0, W("b"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType stringType;
    stringType.elemType = ELEMENT_TYPE_STRING;
    FakeValue intValue;
    intValue.value2.pExactType = &intType;
    FakeValue stringValue;
    stringValue.value2.pExactType = &stringType;
    m_frame.arguments = {&intValue, &stringValue};
    Stub().debugInfoKickoffResult = E_FAIL;

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.Foo(int a, string b)");
    EXPECT_EQ(m_frame.requestedArguments, std::vector<DWORD>({0, 1}));
}

// The arguments of an instance method start with the "this" reference, so the "this" reference is excluded from the
// parameter list and the parameters are read from the following arguments of the frame.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameExcludesThisFromParameters)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef = AddFrameMethod(typeDef, pMethodName, 0, MakeMethodSig({sigInt32}));
    m_metaDataImport.AddParamDef(methodDef, 1, 0, W("a"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeValue intValue;
    intValue.value2.pExactType = &intType;
    FakeValue thisValue;
    m_frame.arguments = {&thisValue, &intValue};
    Stub().debugInfoKickoffResult = E_FAIL;

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.Foo(int a)");
    EXPECT_EQ(m_frame.requestedArguments, std::vector<DWORD>({1}));
}

// An instance method whose frame reports no arguments at all has no parameters, since the count of the arguments has
// no "this" reference to exclude.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameSkipsParametersWithoutArguments)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    AddFrameMethod(typeDef, pMethodName, 0, MakeMethodSig({sigInt32}));
    Stub().debugInfoKickoffResult = E_FAIL;

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.Foo()");
    EXPECT_TRUE(m_frame.requestedArguments.empty());
}

// The by-ref parameters of a method are reported with the modifier of the parameter attributes: "ref" for a
// parameter that is passed both in and out, "out" for the out parameters and "in" for the in parameters.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameReportsParameterModifiers)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef = AddFrameMethod(
        typeDef, pMethodName, mdStatic, MakeMethodSig({sigByRef, sigInt32, sigByRef, sigInt32, sigByRef, sigString}));
    m_metaDataImport.AddParamDef(methodDef, 1, pdIn | pdOut, W("a"));
    m_metaDataImport.AddParamDef(methodDef, 2, pdOut, W("b"));
    m_metaDataImport.AddParamDef(methodDef, 3, pdIn, W("c"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType stringType;
    stringType.elemType = ELEMENT_TYPE_STRING;
    FakeValue intValue;
    intValue.value2.pExactType = &intType;
    FakeValue stringValue;
    stringValue.value2.pExactType = &stringType;
    m_frame.arguments = {&intValue, &intValue, &stringValue};
    Stub().debugInfoKickoffResult = E_FAIL;

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.Foo(ref int a, out int b, in string c)");
}

// The arguments of a method are not available when the frame does not report a value for a parameter; the types of the
// parameters are then taken from the method signature.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameFallsBackToSignatureTypes)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef = AddFrameMethod(typeDef, pMethodName, mdStatic, MakeMethodSig({sigInt32, sigString}));
    m_metaDataImport.AddParamDef(methodDef, 1, 0, W("a"));
    m_metaDataImport.AddParamDef(methodDef, 2, 0, W("b"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeValue intValue;
    intValue.value2.pExactType = &intType;
    m_frame.arguments = {&intValue, nullptr};
    Stub().debugInfoKickoffResult = E_FAIL;

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.Foo(int a, string b)");
    EXPECT_EQ(m_frame.requestedArguments, std::vector<DWORD>({0, 1}));
}

// The generic parameters of the type and of the method have no metadata type names, so the display name of the
// generic method reports only the names of the parameters when the frame does not report their values.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameSkipsGenericParameterTypes)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef =
        AddFrameMethod(typeDef, pMethodName, mdStatic, MakeMethodSig({sigTypeVar, 0, sigMethodVar, 0}));
    m_metaDataImport.AddParamDef(methodDef, 1, 0, W("a"));
    m_metaDataImport.AddParamDef(methodDef, 2, 0, W("b"));
    m_frame.arguments = {nullptr, nullptr};
    Stub().debugInfoKickoffResult = E_FAIL;

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.Foo(a, b)");
}

// A parameter without a Param table row has no name, so it is skipped and the parameters that follow keep their
// separator.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameSkipsParametersWithoutRows)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef =
        AddFrameMethod(typeDef, pMethodName, mdStatic, MakeMethodSig({sigInt32, sigString, sigInt32}));
    m_metaDataImport.AddParamDef(methodDef, 1, 0, W("a"));
    m_metaDataImport.AddParamDef(methodDef, 3, 0, W("c"));
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeValue intValue;
    intValue.value2.pExactType = &intType;
    m_frame.arguments = {&intValue, &intValue, &intValue};
    Stub().debugInfoKickoffResult = E_FAIL;

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.Foo(int a, int c)");
}

// A parameter whose name cannot be read has no name, so it is skipped.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameSkipsUnreadableParameterNames)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef = AddFrameMethod(typeDef, pMethodName, mdStatic, MakeMethodSig({sigInt32, sigInt32}));
    m_metaDataImport.AddParamDef(methodDef, 1, 0, W("a"));
    m_metaDataImport.AddParamDef(methodDef, 2, 0, W("b"));
    m_metaDataImport.getParamPropsResult = E_FAIL;
    FakeValue intValue;
    m_frame.arguments = {&intValue, &intValue};
    Stub().debugInfoKickoffResult = E_FAIL;

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.Foo()");
}

// -----------------------------------------------------------------------------
// GetFQDisplayRealCodeMethodName() of a frame: async state machines
// -----------------------------------------------------------------------------

// The MoveNext method of an async state machine is reported as the kickoff method of the state machine, and the
// parameters of the kickoff method are the generated fields of the state machine.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameResolvesAsyncStateMachine)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef moveNextDef = AddFrameMethod(typeDef, pMoveNextMethodName, 0, MakeMethodSig({}));
    const mdMethodDef kickoffDef =
        m_metaDataImport.AddMethodDef(typeDef, W("FooAsync"), 0, MakeMethodSig({sigInt32, sigString}));
    m_metaDataImport.AddParamDef(kickoffDef, 1, 0, W("a"));
    m_metaDataImport.AddParamDef(kickoffDef, 2, 0, W("b"));
    Stub().debugInfoKickoffToken = kickoffDef;

    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType stringType;
    stringType.elemType = ELEMENT_TYPE_STRING;
    FakeValue intValue;
    intValue.value2.pExactType = &intType;
    FakeValue stringValue;
    stringValue.value2.pExactType = &stringType;
    FakeValue thisValue;
    m_frame.arguments = {&thisValue};
    Stub().generatedClassFields = {{"a", &intValue}, {"b", &stringValue}};

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.FooAsync(int a, string b)");

    ASSERT_EQ(Stub().kickoffMethodRequests.size(), 1U);
    EXPECT_EQ(Stub().kickoffMethodRequests.at(0).pModule, &m_module);
    EXPECT_EQ(Stub().kickoffMethodRequests.at(0).moveNextMethodToken, moveNextDef);
    ASSERT_EQ(Stub().walkGeneratedClassFieldsRequests.size(), 1U);
    const EvalMetadataHelpersStub::WalkGeneratedClassFieldsRequest &walkRequest =
        Stub().walkGeneratedClassFieldsRequests.at(0);
    EXPECT_EQ(walkRequest.pMDImport, MetaDataImport());
    EXPECT_EQ(walkRequest.pInputValue, &thisValue);
    EXPECT_EQ(walkRequest.currentIlOffset, 0U);
    EXPECT_EQ(walkRequest.methodDef, kickoffDef);
    EXPECT_EQ(walkRequest.pModule, &m_module);
    EXPECT_EQ(walkRequest.usedNamesCount, 0U);
}

// The kickoff method is looked up in the metadata of the module when the debug info layer has no state machine data
// for the MoveNext method.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameFallsBackToMetadataKickoffMethod)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef stateMachineTypeDef = m_metaDataImport.AddNestedTypeDef(pStateMachineTypeName, typeDef);
    const mdMethodDef moveNextDef = AddFrameMethod(stateMachineTypeDef, pMoveNextMethodName, 0, MakeMethodSig({}));
    const mdMethodDef kickoffDef = m_metaDataImport.AddMethodDef(typeDef, W("FooAsync"), mdStatic, MakeMethodSig({}));
    const mdTypeRef attributeType =
        m_metaDataImport.AddTypeRef(W("System.Runtime.CompilerServices.AsyncStateMachineAttribute"));
    const mdMemberRef attributeCtor = m_metaDataImport.AddMemberRef(attributeType, W(".ctor"));
    m_metaDataImport.AddCustomAttribute(kickoffDef, attributeCtor, MakeStringAttributeBlob("Ns.C+<Foo>d__1"));
    Stub().debugInfoKickoffResult = E_FAIL;
    FakeValue thisValue;
    m_frame.arguments = {&thisValue};

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.FooAsync()");

    ASSERT_EQ(Stub().kickoffMethodRequests.size(), 1U);
    EXPECT_EQ(Stub().kickoffMethodRequests.at(0).moveNextMethodToken, moveNextDef);
    ASSERT_EQ(Stub().walkGeneratedClassFieldsRequests.size(), 1U);
    EXPECT_EQ(Stub().walkGeneratedClassFieldsRequests.at(0).methodDef, kickoffDef);
}

// The failure of the walk of the generated class fields leaves the async method without parameters.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameReportsAsyncMethodWithoutFields)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    AddFrameMethod(typeDef, pMoveNextMethodName, 0, MakeMethodSig({}));
    const mdMethodDef kickoffDef = m_metaDataImport.AddMethodDef(typeDef, W("FooAsync"), 0, MakeMethodSig({sigInt32}));
    m_metaDataImport.AddParamDef(kickoffDef, 1, 0, W("a"));
    Stub().debugInfoKickoffToken = kickoffDef;
    Stub().walkGeneratedClassFieldsResult = E_FAIL;

    FakeValue thisValue;
    m_frame.arguments = {&thisValue};

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.FooAsync()");
    ASSERT_EQ(Stub().walkGeneratedClassFieldsRequests.size(), 1U);
}

// A generated field whose value cannot be read is skipped, so the parameter that the field holds is not reported.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameSkipsAsyncFieldWithoutValue)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    AddFrameMethod(typeDef, pMoveNextMethodName, 0, MakeMethodSig({}));
    const mdMethodDef kickoffDef =
        m_metaDataImport.AddMethodDef(typeDef, W("FooAsync"), 0, MakeMethodSig({sigInt32, sigString}));
    m_metaDataImport.AddParamDef(kickoffDef, 1, 0, W("a"));
    m_metaDataImport.AddParamDef(kickoffDef, 2, 0, W("b"));
    Stub().debugInfoKickoffToken = kickoffDef;

    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeValue intValue;
    intValue.value2.pExactType = &intType;
    FakeValue thisValue;
    m_frame.arguments = {&thisValue};
    // The value of the field "b" is not readable, so the parameter "b" is not reported.
    Stub().generatedClassFields = {{"a", &intValue}, {"b", nullptr}};

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.FooAsync(int a)");
    ASSERT_EQ(Stub().walkGeneratedClassFieldsRequests.size(), 1U);
}

// An async state machine without a "this" reference has no generated fields to read, so the walk is not called and
// the kickoff method is reported without parameters.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameSkipsWalkWithoutThisReference)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    AddFrameMethod(typeDef, pMoveNextMethodName, 0, MakeMethodSig({}));
    const mdMethodDef kickoffDef = m_metaDataImport.AddMethodDef(typeDef, W("FooAsync"), 0, MakeMethodSig({sigInt32}));
    m_metaDataImport.AddParamDef(kickoffDef, 1, 0, W("a"));
    Stub().debugInfoKickoffToken = kickoffDef;

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.FooAsync()");
    EXPECT_TRUE(Stub().walkGeneratedClassFieldsRequests.empty());
}

// An argument value without an exact type has an unknown type name, which is reported in the parameter list.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameReportsUnknownArgumentType)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef = AddFrameMethod(typeDef, pMethodName, mdStatic, MakeMethodSig({sigInt32}));
    m_metaDataImport.AddParamDef(methodDef, 1, 0, W("a"));
    FakeValue unknownValue;
    unknownValue.supportValue2 = false;
    m_frame.arguments = {&unknownValue};
    Stub().debugInfoKickoffResult = E_FAIL;

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.Foo(<unknown> a)");
}

// A frame whose function cannot be read has no method to report.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNamePropagatesFunctionLookupFailure)
{
    m_frame.getFunctionResult = E_FAIL;

    std::string displayName = "unchanged";
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), E_FAIL);
    EXPECT_EQ(displayName, "unchanged");
}

// The failure of the enumeration of the arguments of the method leaves the name of the method without parameters,
// since the failure of the parameter list is left out of the name.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameIgnoresArgumentEnumerationFailure)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef = AddFrameMethod(typeDef, pMethodName, mdStatic, MakeMethodSig({sigInt32}));
    m_metaDataImport.AddParamDef(methodDef, 1, 0, W("a"));
    m_frame.enumerateArgumentsResult = E_FAIL;
    Stub().debugInfoKickoffResult = E_FAIL;

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.Foo()");
}

// The failure of the read of the number of the arguments of the method leaves the name of the method without
// parameters, since the failure of the parameter list is left out of the name.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameIgnoresArgumentCountFailure)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef = AddFrameMethod(typeDef, pMethodName, mdStatic, MakeMethodSig({sigInt32}));
    m_metaDataImport.AddParamDef(methodDef, 1, 0, W("a"));
    m_frame.valueEnum.getCountResult = E_FAIL;
    Stub().debugInfoKickoffResult = E_FAIL;

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.Foo()");
}

// A frame that is not an IL frame publishes no parameters, and the failure of the parameter list is left out of the
// name of the method, which is still assembled.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameIgnoresMissingILFrame)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef = AddFrameMethod(typeDef, pMethodName, mdStatic, MakeMethodSig({sigInt32}));
    m_metaDataImport.AddParamDef(methodDef, 1, 0, W("a"));
    m_frame.supportILFrame = false;
    Stub().debugInfoKickoffResult = E_FAIL;

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.Foo()");
}

// A module whose metadata import does not expose the generic parameters of the metadata fails the resolution of the
// declaring type of the method, and the failure is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNamePropagatesMetadataInterfaceFailure)
{
    FakeMetaDataImport metaDataImport;
    const mdTypeDef typeDef = metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef =
        metaDataImport.AddMethodDef(typeDef, pMethodName, mdStatic, MakeMethodSig({sigInt32}));
    m_module.pMetaDataImport = &metaDataImport;
    m_function.token = methodDef;

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(Frame(), displayName), E_NOINTERFACE);
    EXPECT_TRUE(displayName.empty());
}

// -----------------------------------------------------------------------------
// GetFQDisplayRealCodeMethodName() of a module
// -----------------------------------------------------------------------------

// A method of a module is reported with the name of its declaring type and the types of the parameters that the
// method signature declares.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameOfModuleReportsParameters)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef =
        m_metaDataImport.AddMethodDef(typeDef, pMethodName, mdStatic, MakeMethodSig({sigInt32, sigString}));
    m_metaDataImport.AddParamDef(methodDef, 1, 0, W("a"));
    m_metaDataImport.AddParamDef(methodDef, 2, 0, W("b"));

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(&m_module, methodDef, displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.Foo(int a, string b)");
}

// Without a frame, the generic parameters of the declaring type and of the method are reported with the names of
// their declarations.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameOfModuleReportsGenericParameters)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pGenericTypeName);
    m_metaDataImport.AddGenericParam(typeDef, W("T"));
    const mdMethodDef methodDef =
        m_metaDataImport.AddMethodDef(typeDef, pReusableMethodName, 0, MakeMethodSig({sigTypeVar, 0, sigMethodVar, 0}));
    m_metaDataImport.AddGenericParam(methodDef, W("TM"));
    m_metaDataImport.AddParamDef(methodDef, 1, 0, W("a"));
    m_metaDataImport.AddParamDef(methodDef, 2, 0, W("b"));

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(&m_module, methodDef, displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.List<T>.Add<TM>(T a, TM b)");
}

// The kickoff method of an async state machine is resolved through the metadata of the module when the method token
// is the MoveNext method of the state machine, and the parameters of the kickoff method are reported.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameOfModuleResolvesAsyncStateMachine)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef stateMachineTypeDef = m_metaDataImport.AddNestedTypeDef(pStateMachineTypeName, userTypeDef);
    const mdMethodDef moveNextDef =
        m_metaDataImport.AddMethodDef(stateMachineTypeDef, pMoveNextMethodName, 0, MakeMethodSig({}));
    const mdMethodDef kickoffDef =
        m_metaDataImport.AddMethodDef(userTypeDef, W("FooAsync"), 0, MakeMethodSig({sigInt32}));
    m_metaDataImport.AddParamDef(kickoffDef, 1, 0, W("a"));
    const mdTypeRef attributeType =
        m_metaDataImport.AddTypeRef(W("System.Runtime.CompilerServices.AsyncStateMachineAttribute"));
    const mdMemberRef attributeCtor = m_metaDataImport.AddMemberRef(attributeType, W(".ctor"));
    m_metaDataImport.AddCustomAttribute(kickoffDef, attributeCtor, MakeStringAttributeBlob("Ns.C+<Foo>d__1"));

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(&m_module, moveNextDef, displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.FooAsync(int a)");
}

// The parameters of a method of a module keep the modifiers of their attributes, and the parameters without a Param
// table row are skipped.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameOfModuleSkipsMissingParameters)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef = m_metaDataImport.AddMethodDef(
        typeDef, pMethodName, mdStatic, MakeMethodSig({sigByRef, sigInt32, sigByRef, sigInt32}));
    m_metaDataImport.AddParamDef(methodDef, 1, pdOut, W("a"));

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(&m_module, methodDef, displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.Foo(out int a)");
}

// The failure of the signature parsing leaves the method without parameters, since only the parsed part of the
// signature is reported.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameOfModuleIgnoresBrokenSignature)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef =
        m_metaDataImport.AddMethodDef(typeDef, pMethodName, mdStatic, std::vector<uint8_t>{0x00});
    m_metaDataImport.AddParamDef(methodDef, 1, 0, W("a"));

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(&m_module, methodDef, displayName), S_OK);
    EXPECT_EQ(displayName, "Ns.C.Foo()");
}

// A method token that the metadata of the module does not declare fails the resolution of the method name.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameOfModulePropagatesMethodNameFailure)
{
    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(&m_module, unknownMethodToken, displayName),
              E_INVALIDARG);
    EXPECT_TRUE(displayName.empty());
}

// A module whose metadata import does not expose the generic parameters of the metadata fails the resolution of the
// method name.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeMethodNameOfModulePropagatesMetadataInterfaceFailure)
{
    FakeMetaDataImport metaDataImport;
    const mdTypeDef typeDef = metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef = metaDataImport.AddMethodDef(typeDef, pMethodName, mdStatic, MakeMethodSig({}));
    m_module.pMetaDataImport = &metaDataImport;

    std::string displayName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(&m_module, methodDef, displayName), E_NOINTERFACE);
    EXPECT_TRUE(displayName.empty());
}

// -----------------------------------------------------------------------------
// GetFQDisplayRealCodeTypeName()
// -----------------------------------------------------------------------------

// The name of the type that declares the method of the frame is reported, and a stale name of a previous request is
// replaced.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeTypeNameReportsDeclaringType)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef = AddFrameMethod(typeDef, pMethodName, 0, MakeMethodSig({}));
    Stub().debugInfoKickoffResult = E_FAIL;

    std::string displayTypeName = "Ns.Stale";
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeTypeName(Frame(), displayTypeName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.C");
    ASSERT_EQ(Stub().kickoffMethodRequests.size(), 1U);
    EXPECT_EQ(Stub().kickoffMethodRequests.at(0).moveNextMethodToken, methodDef);
}

// The declaring type of the kickoff method is reported for a MoveNext method of an async state machine.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeTypeNameReportsKickoffMethodType)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef stateMachineTypeDef = m_metaDataImport.AddNestedTypeDef(pStateMachineTypeName, userTypeDef);
    AddFrameMethod(stateMachineTypeDef, pMoveNextMethodName, 0, MakeMethodSig({}));
    const mdMethodDef kickoffDef = m_metaDataImport.AddMethodDef(userTypeDef, W("FooAsync"), 0, MakeMethodSig({}));
    Stub().debugInfoKickoffToken = kickoffDef;

    std::string displayTypeName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeTypeName(Frame(), displayTypeName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.C");
}

// The declaring type of the kickoff method that the metadata of the module reports is reported for a MoveNext method
// of an async state machine when the debug info layer has no state machine data.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeTypeNameResolvesKickoffMethodFromMetadata)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef stateMachineTypeDef = m_metaDataImport.AddNestedTypeDef(pStateMachineTypeName, userTypeDef);
    AddFrameMethod(stateMachineTypeDef, pMoveNextMethodName, 0, MakeMethodSig({}));
    const mdMethodDef kickoffDef = m_metaDataImport.AddMethodDef(userTypeDef, W("FooAsync"), 0, MakeMethodSig({}));
    const mdTypeRef attributeType =
        m_metaDataImport.AddTypeRef(W("System.Runtime.CompilerServices.AsyncStateMachineAttribute"));
    const mdMemberRef attributeCtor = m_metaDataImport.AddMemberRef(attributeType, W(".ctor"));
    m_metaDataImport.AddCustomAttribute(kickoffDef, attributeCtor, MakeStringAttributeBlob("Ns.C+<Foo>d__1"));

    std::string displayTypeName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeTypeName(Frame(), displayTypeName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.C");
}

// A method without a declaring type has no type to report.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeTypeNameFailsWithoutDeclaringType)
{
    const mdMethodDef methodDef = m_metaDataImport.AddMethodDef(mdTypeDefNil, pMethodName, 0, MakeMethodSig({}));
    m_function.token = methodDef;
    Stub().debugInfoKickoffResult = E_FAIL;

    std::string displayTypeName = "Ns.Stale";
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeTypeName(Frame(), displayTypeName), E_FAIL);
    EXPECT_TRUE(displayTypeName.empty());
}

// The failure of the lookup of the module of the function is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeTypeNamePropagatesModuleLookupFailure)
{
    m_function.pModule = nullptr;

    std::string displayTypeName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeTypeName(Frame(), displayTypeName), E_FAIL);
    EXPECT_TRUE(displayTypeName.empty());
}

// The failure of the lookup of the metadata import of the module is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeTypeNamePropagatesMetadataInterfaceFailure)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    AddFrameMethod(typeDef, pMethodName, 0, MakeMethodSig({}));
    m_module.metaDataInterfaceResult = E_FAIL;

    std::string displayTypeName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeTypeName(Frame(), displayTypeName), E_FAIL);
    EXPECT_TRUE(displayTypeName.empty());
}

// The generic arguments of the frame fill the generic parameter list of the name of the declaring type.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeTypeNameResolvesGenericTypeArguments)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pGenericTypeName);
    AddFrameMethod(typeDef, pMethodName, 0, MakeMethodSig({}));
    Stub().debugInfoKickoffResult = E_FAIL;
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    m_frame.ilFrame2.typeParameters = {&intType};

    std::string displayTypeName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeTypeName(Frame(), displayTypeName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.List<int>");
}

// The frame that cannot enumerate its generic arguments still reports the declaring type of its method; the metadata
// name of the generic type is then reported as is, since the generic parameters cannot be filled in.
TEST_F(EvalMetadataHelpersLayerTest, GetFQDisplayRealCodeTypeNameIgnoresMissingGenericArguments)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pGenericTypeName);
    AddFrameMethod(typeDef, pMethodName, 0, MakeMethodSig({}));
    Stub().debugInfoKickoffResult = E_FAIL;
    m_frame.supportILFrame2 = false;

    std::string displayTypeName;
    EXPECT_EQ(EvalMetadataHelpers::GetFQDisplayRealCodeTypeName(Frame(), displayTypeName), S_OK);
    EXPECT_EQ(displayTypeName, "Ns.List`1");
}

// -----------------------------------------------------------------------------
// GetSigElementTypeByDisplayTypeName()
// -----------------------------------------------------------------------------

// The names of the C# predefined types are resolved to their element types without reading the metadata of the
// modules.
TEST_F(EvalMetadataHelpersLayerTest, GetSigElementTypeByDisplayTypeNameResolvesPredefinedTypes)
{
    struct PredefinedType
    {
        const char *pDisplayTypeName;
        CorElementType elemType;
    };
    // clang-format off
    constexpr std::array predefinedTypes{
        PredefinedType{"bool",   ELEMENT_TYPE_BOOLEAN},
        PredefinedType{"byte",   ELEMENT_TYPE_U1},
        PredefinedType{"char",   ELEMENT_TYPE_CHAR},
        PredefinedType{"double", ELEMENT_TYPE_R8},
        PredefinedType{"float",  ELEMENT_TYPE_R4},
        PredefinedType{"int",    ELEMENT_TYPE_I4},
        PredefinedType{"long",   ELEMENT_TYPE_I8},
        PredefinedType{"nint",   ELEMENT_TYPE_I},
        PredefinedType{"nuint",  ELEMENT_TYPE_U},
        PredefinedType{"object", ELEMENT_TYPE_OBJECT},
        PredefinedType{"sbyte",  ELEMENT_TYPE_I1},
        PredefinedType{"short",  ELEMENT_TYPE_I2},
        PredefinedType{"string", ELEMENT_TYPE_STRING},
        PredefinedType{"uint",   ELEMENT_TYPE_U4},
        PredefinedType{"ulong",  ELEMENT_TYPE_U8},
        PredefinedType{"ushort", ELEMENT_TYPE_U2},
        PredefinedType{"void",   ELEMENT_TYPE_VOID}
    };
    // clang-format on
    const PDB::ImportsAndAliases pdbImports;

    for (const PredefinedType &predefined : predefinedTypes)
    {
        const SigElementType sigElemType =
            EvalMetadataHelpers::GetSigElementTypeByDisplayTypeName(&m_thread, predefined.pDisplayTypeName, pdbImports);
        EXPECT_EQ(sigElemType.elemType, predefined.elemType) << predefined.pDisplayTypeName;
        EXPECT_TRUE(sigElemType.metadataTypeName.empty()) << predefined.pDisplayTypeName;
    }

    EXPECT_TRUE(Stub().forEachModuleRequests.empty());
}

// The "decimal" type has no element type of its own, so it is resolved as the "System.Decimal" type of the metadata
// of the modules, and the element type and the metadata type name of that type are reported.
TEST_F(EvalMetadataHelpersLayerTest, GetSigElementTypeByDisplayTypeNameResolvesDecimalType)
{
    const mdTypeRef valueTypeRef = m_metaDataImport.AddTypeRef(pSystemValueTypeName);
    const mdTypeDef decimalTypeDef = m_metaDataImport.AddTypeDef(W("System.Decimal"), valueTypeRef);
    SetUpType(m_type, m_class, decimalTypeDef, ELEMENT_TYPE_VALUETYPE);
    m_module.classes[decimalTypeDef] = &m_class;
    Stub().modules = {&m_module};
    const PDB::ImportsAndAliases pdbImports;

    const SigElementType sigElemType =
        EvalMetadataHelpers::GetSigElementTypeByDisplayTypeName(&m_thread, "decimal", pdbImports);

    EXPECT_EQ(sigElemType.elemType, ELEMENT_TYPE_VALUETYPE);
    EXPECT_EQ(sigElemType.metadataTypeName, "System.Decimal");
    ASSERT_EQ(m_class.class2.getParameterizedTypeRequests.size(), 1U);
    EXPECT_EQ(m_class.class2.getParameterizedTypeRequests.at(0).elementType, ELEMENT_TYPE_VALUETYPE);
}

// A type that the metadata of the modules declares is reported with its element type and the fully-qualified
// metadata type name of the type.
TEST_F(EvalMetadataHelpersLayerTest, GetSigElementTypeByDisplayTypeNameResolvesDeclaredType)
{
    const mdTypeRef objectRef = m_metaDataImport.AddTypeRef(pSystemObjectName);
    const mdTypeDef fooTypeDef = m_metaDataImport.AddTypeDef(W("Ns.Foo"), objectRef);
    SetUpType(m_type, m_class, fooTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[fooTypeDef] = &m_class;
    Stub().modules = {&m_module};
    const PDB::ImportsAndAliases pdbImports;

    const SigElementType sigElemType =
        EvalMetadataHelpers::GetSigElementTypeByDisplayTypeName(&m_thread, "Ns.Foo", pdbImports);

    EXPECT_EQ(sigElemType.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(sigElemType.metadataTypeName, "Ns.Foo");
    ASSERT_EQ(m_class.class2.getParameterizedTypeRequests.size(), 1U);
    EXPECT_EQ(m_class.class2.getParameterizedTypeRequests.at(0).elementType, ELEMENT_TYPE_CLASS);
}

// The generic arguments of a generic display type name are resolved through the type lookup, and the element type and
// the fully-qualified metadata type name of the constructed type are reported.
TEST_F(EvalMetadataHelpersLayerTest, GetSigElementTypeByDisplayTypeNameResolvesGenericType)
{
    const mdTypeRef objectRef = m_metaDataImport.AddTypeRef(pSystemObjectName);
    const mdTypeRef valueTypeRef = m_metaDataImport.AddTypeRef(pSystemValueTypeName);
    const mdTypeDef intTypeDef = m_metaDataImport.AddTypeDef(pSystemInt32Name, valueTypeRef);
    FakeClass intClass;
    FakeType intType;
    SetUpType(intType, intClass, intTypeDef, ELEMENT_TYPE_VALUETYPE);
    m_module.classes[intTypeDef] = &intClass;
    const mdTypeDef listTypeDef = m_metaDataImport.AddTypeDef(pGenericTypeName, objectRef);
    SetUpType(m_type, m_class, listTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[listTypeDef] = &m_class;
    Stub().modules = {&m_module};
    const PDB::ImportsAndAliases pdbImports;

    const SigElementType sigElemType =
        EvalMetadataHelpers::GetSigElementTypeByDisplayTypeName(&m_thread, "Ns.List<int>", pdbImports);

    EXPECT_EQ(sigElemType.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(sigElemType.metadataTypeName, "Ns.List`1");
}

// A display type name without a namespace is resolved through the imported namespaces of the caller, and the element
// type and the metadata type name of the resolved type are reported.
TEST_F(EvalMetadataHelpersLayerTest, GetSigElementTypeByDisplayTypeNameAppliesImportedNamespace)
{
    const mdTypeDef consoleTypeDef =
        m_metaDataImport.AddTypeDef(pSystemConsoleName, m_metaDataImport.AddTypeRef(pSystemObjectName));
    SetUpType(m_type, m_class, consoleTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[consoleTypeDef] = &m_class;
    Stub().modules = {&m_module};

    PDB::ImportsAndAliases pdbImports;
    pdbImports[PDB::ImportsKind::ImportNamespace] = {MakeNamespaceImport("System")};

    const SigElementType sigElemType =
        EvalMetadataHelpers::GetSigElementTypeByDisplayTypeName(&m_thread, "Console", pdbImports);

    EXPECT_EQ(sigElemType.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(sigElemType.metadataTypeName, "System.Console");
}

// A type that the metadata of the modules does not declare is reported as a class with the display name that the
// caller passed, so the name is kept.
TEST_F(EvalMetadataHelpersLayerTest, GetSigElementTypeByDisplayTypeNameKeepsUnknownTypeName)
{
    Stub().modules = {&m_module};
    const PDB::ImportsAndAliases pdbImports;

    const SigElementType sigElemType =
        EvalMetadataHelpers::GetSigElementTypeByDisplayTypeName(&m_thread, "Ns.Unknown", pdbImports);

    EXPECT_EQ(sigElemType.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(sigElemType.metadataTypeName, "Ns.Unknown");
    ASSERT_EQ(Stub().forEachModuleRequests.size(), 1U);
    EXPECT_EQ(Stub().forEachModuleRequests.at(0).callbackCalls, 1U);
}

// A type whose kind cannot be read from the managed debugging API of the type is reported as a class with the
// display name that the caller passed.
TEST_F(EvalMetadataHelpersLayerTest, GetSigElementTypeByDisplayTypeNameKeepsNameWhenTypeKindIsUnknown)
{
    const mdTypeRef objectRef = m_metaDataImport.AddTypeRef(pSystemObjectName);
    const mdTypeDef fooTypeDef = m_metaDataImport.AddTypeDef(W("Ns.Foo"), objectRef);
    SetUpType(m_type, m_class, fooTypeDef, ELEMENT_TYPE_CLASS);
    m_type.getTypeResult = E_FAIL;
    m_module.classes[fooTypeDef] = &m_class;
    Stub().modules = {&m_module};
    const PDB::ImportsAndAliases pdbImports;

    const SigElementType sigElemType =
        EvalMetadataHelpers::GetSigElementTypeByDisplayTypeName(&m_thread, "Ns.Foo", pdbImports);

    EXPECT_EQ(sigElemType.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(sigElemType.metadataTypeName, "Ns.Foo");
}

// The failure of the modules walk leaves the name of the type unresolved, so the display name that the caller passed
// is kept.
TEST_F(EvalMetadataHelpersLayerTest, GetSigElementTypeByDisplayTypeNameKeepsNameWhenModulesUnavailable)
{
    Stub().forEachModuleResult = E_FAIL;
    const PDB::ImportsAndAliases pdbImports;

    const SigElementType sigElemType =
        EvalMetadataHelpers::GetSigElementTypeByDisplayTypeName(&m_thread, "Ns.Foo", pdbImports);

    EXPECT_EQ(sigElemType.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(sigElemType.metadataTypeName, "Ns.Foo");
}

// -----------------------------------------------------------------------------
// FindType()
// -----------------------------------------------------------------------------

// A type lookup without identifiers is rejected.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeRejectsEmptyIdentifiers)
{
    std::vector<std::string> identifiers;
    int nextIdentifier = 0;
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugType *pType = nullptr;

    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType),
              E_INVALIDARG);
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, &m_module, pdbImports, &pType),
              E_INVALIDARG);
    EXPECT_EQ(pType, nullptr);
    EXPECT_TRUE(Stub().forEachModuleRequests.empty());
}

// The type lookup searches the modules of the application domain and reports the type of the first module that
// declares the type.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeResolvesTypeInModules)
{
    FakeModule otherModule;
    FakeMetaDataImport2 otherMetaDataImport;
    otherModule.pMetaDataImport = &otherMetaDataImport;
    const mdTypeDef fooTypeDef =
        otherMetaDataImport.AddTypeDef(W("Ns.Foo"), otherMetaDataImport.AddTypeRef(pSystemObjectName));
    FakeClass fooClass;
    FakeType fooType;
    SetUpType(fooType, fooClass, fooTypeDef, ELEMENT_TYPE_CLASS);
    fooClass.pModule = &otherModule;
    otherModule.classes[fooTypeDef] = &fooClass;
    Stub().modules = {&m_module, &otherModule};

    std::vector<std::string> identifiers{"Ns", "Foo"};
    int nextIdentifier = 0;
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType), S_OK);
    EXPECT_EQ(pType, static_cast<ICorDebugType *>(&fooType));
    EXPECT_EQ(nextIdentifier, 2);
    ASSERT_EQ(Stub().forEachModuleRequests.size(), 1U);
    EXPECT_EQ(Stub().forEachModuleRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(Stub().forEachModuleRequests.at(0).callbackCalls, 2U);
    EXPECT_EQ(otherModule.requestedClassTokens, std::vector<mdTypeDef>({fooTypeDef}));
    EXPECT_TRUE(m_module.requestedClassTokens.empty());
}

// A type lookup with a fixed module searches that module only and creates the type of the type definition.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeResolvesTypeInGivenModule)
{
    const mdTypeDef fooTypeDef =
        m_metaDataImport.AddTypeDef(W("Ns.Foo"), m_metaDataImport.AddTypeRef(pSystemObjectName));
    SetUpType(m_type, m_class, fooTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[fooTypeDef] = &m_class;

    std::vector<std::string> identifiers{"Ns", "Foo"};
    int nextIdentifier = 0;
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, &m_module, pdbImports, &pType),
              S_OK);
    EXPECT_EQ(pType, static_cast<ICorDebugType *>(&m_type));
    EXPECT_EQ(nextIdentifier, 2);
    EXPECT_TRUE(Stub().forEachModuleRequests.empty());
    ASSERT_EQ(m_module.requestedClassTokens.size(), 1U);
    EXPECT_EQ(m_module.requestedClassTokens.at(0), fooTypeDef);
    ASSERT_EQ(m_class.class2.getParameterizedTypeRequests.size(), 1U);
    EXPECT_EQ(m_class.class2.getParameterizedTypeRequests.at(0).elementType, ELEMENT_TYPE_CLASS);
    EXPECT_TRUE(m_class.class2.getParameterizedTypeRequests.at(0).typeArgs.empty());
}

// A type lookup that asks only for the identifiers that the type covers does not create the type.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeDoesNotCreateTypeWithoutOutput)
{
    const mdTypeDef fooTypeDef =
        m_metaDataImport.AddTypeDef(W("Ns.Foo"), m_metaDataImport.AddTypeRef(pSystemObjectName));
    SetUpType(m_type, m_class, fooTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[fooTypeDef] = &m_class;

    std::vector<std::string> identifiers{"Ns", "Foo", "Bar"};
    int nextIdentifier = 0;
    const PDB::ImportsAndAliases pdbImports;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, &m_module, pdbImports, nullptr),
              S_OK);
    EXPECT_EQ(nextIdentifier, 2);
    EXPECT_TRUE(m_module.requestedClassTokens.empty());
    EXPECT_TRUE(m_class.class2.getParameterizedTypeRequests.empty());
}

// A type that no module declares has no type, and the identifiers that the lookup covered stay unchanged.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeFailsWhenTypeIsNotFound)
{
    Stub().modules = {&m_module};

    std::vector<std::string> identifiers{"Ns", "Missing"};
    int nextIdentifier = 0;
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType),
              E_FAIL);
    EXPECT_EQ(pType, nullptr);
    EXPECT_EQ(nextIdentifier, 0);
}

// A type that the fixed module does not declare has no type, even when the modules walk is available.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeFailsInModuleWhenTypeIsNotFound)
{
    Stub().modules = {&m_module};

    std::vector<std::string> identifiers{"Ns", "Missing"};
    int nextIdentifier = 0;
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, &m_module, pdbImports, &pType),
              E_FAIL);
    EXPECT_EQ(pType, nullptr);
    EXPECT_TRUE(Stub().forEachModuleRequests.empty());
}

// A nested type of the identifier path is resolved inside the type definition that the prefix of the path names.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeResolvesNestedType)
{
    const mdTypeRef objectRef = m_metaDataImport.AddTypeRef(pSystemObjectName);
    const mdTypeDef outerTypeDef = m_metaDataImport.AddTypeDef(W("Ns.Foo"), objectRef);
    const mdTypeDef nestedTypeDef = m_metaDataImport.AddNestedTypeDef(W("Inner"), outerTypeDef, objectRef);
    SetUpType(m_type, m_class, nestedTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[nestedTypeDef] = &m_class;
    Stub().modules = {&m_module};

    std::vector<std::string> identifiers{"Ns", "Foo", "Inner", "Extra"};
    int nextIdentifier = 0;
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType), S_OK);
    EXPECT_EQ(pType, static_cast<ICorDebugType *>(&m_type));
    EXPECT_EQ(nextIdentifier, 3);
    EXPECT_EQ(m_module.requestedClassTokens, std::vector<mdTypeDef>({nestedTypeDef}));
}

// The first identifier of a path is replaced with the namespace of a matching namespace alias.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeAppliesNamespaceAlias)
{
    const mdTypeDef consoleTypeDef =
        m_metaDataImport.AddTypeDef(pSystemConsoleName, m_metaDataImport.AddTypeRef(pSystemObjectName));
    SetUpType(m_type, m_class, consoleTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[consoleTypeDef] = &m_class;
    Stub().modules = {&m_module};

    PDB::ImportsAndAliases pdbImports;
    pdbImports[PDB::ImportsKind::AliasNamespace] = {MakeNamespaceAlias("Sys", "System")};

    std::vector<std::string> identifiers{"Sys", "Console"};
    int nextIdentifier = 0;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType), S_OK);
    EXPECT_EQ(pType, static_cast<ICorDebugType *>(&m_type));
    EXPECT_EQ(nextIdentifier, 2);
    EXPECT_EQ(identifiers, std::vector<std::string>({"System", "Console"}));
}

// The first identifier of a path is replaced with the identifiers of the type of a matching type alias.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeAppliesTypeAlias)
{
    const mdTypeDef fooTypeDef =
        m_metaDataImport.AddTypeDef(W("Ns.Foo"), m_metaDataImport.AddTypeRef(pSystemObjectName));
    SetUpType(m_type, m_class, fooTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[fooTypeDef] = &m_class;
    Stub().modules = {&m_module};

    PDB::ImportsAndAliases pdbImports;
    pdbImports[PDB::ImportsKind::AliasType] = {MakeTypeAlias("MyFoo", "Ns.Foo")};

    std::vector<std::string> identifiers{"MyFoo"};
    int nextIdentifier = 0;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType), S_OK);
    EXPECT_EQ(pType, static_cast<ICorDebugType *>(&m_type));
    EXPECT_EQ(nextIdentifier, 2);
    EXPECT_EQ(identifiers, std::vector<std::string>({"Ns", "Foo"}));
}

// A type alias whose display name could not be resolved does not replace the identifiers, so the path fails the
// lookup.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeSkipsTypeAliasWithoutDisplayName)
{
    Stub().modules = {&m_module};

    PDB::ImportsAndAliases pdbImports;
    pdbImports[PDB::ImportsKind::AliasType] = {MakeTypeAlias("MyFoo", "")};

    std::vector<std::string> identifiers{"MyFoo"};
    int nextIdentifier = 0;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType),
              E_FAIL);
    EXPECT_EQ(pType, nullptr);
    EXPECT_EQ(identifiers, std::vector<std::string>({"MyFoo"}));
}

// The aliases apply to the leading identifier of a path only, so a lookup that continues a path skips them.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeSkipsAliasesInsidePath)
{
    const mdTypeDef consoleTypeDef =
        m_metaDataImport.AddTypeDef(pSystemConsoleName, m_metaDataImport.AddTypeRef(pSystemObjectName));
    SetUpType(m_type, m_class, consoleTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[consoleTypeDef] = &m_class;
    Stub().modules = {&m_module};

    PDB::ImportsAndAliases pdbImports;
    pdbImports[PDB::ImportsKind::AliasNamespace] = {MakeNamespaceAlias("Console", "System")};

    std::vector<std::string> identifiers{"Ns", "Console"};
    int nextIdentifier = 1;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType),
              E_FAIL);
    EXPECT_EQ(pType, nullptr);
    EXPECT_EQ(nextIdentifier, 1);
    EXPECT_EQ(identifiers, std::vector<std::string>({"Ns", "Console"}));
}

// A type whose path does not start with a namespace is looked up with each imported namespace prefixed onto its
// leading identifier, and the first imported namespace that resolves the type wins.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeAppliesImportedNamespace)
{
    const mdTypeDef consoleTypeDef =
        m_metaDataImport.AddTypeDef(pSystemConsoleName, m_metaDataImport.AddTypeRef(pSystemObjectName));
    SetUpType(m_type, m_class, consoleTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[consoleTypeDef] = &m_class;
    Stub().modules = {&m_module};

    PDB::ImportsAndAliases pdbImports;
    pdbImports[PDB::ImportsKind::ImportNamespace] = {MakeNamespaceImport("System.IO"), MakeNamespaceImport("System")};

    std::vector<std::string> identifiers{"Console"};
    int nextIdentifier = 0;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType), S_OK);
    EXPECT_EQ(pType, static_cast<ICorDebugType *>(&m_type));
    EXPECT_EQ(nextIdentifier, 1);

    // The identifiers of the caller are not changed, since the imported namespaces are only tried.
    EXPECT_EQ(identifiers, std::vector<std::string>({"Console"}));

    // The modules are walked once for the path itself and once for each imported namespace, until the type is found.
    ASSERT_EQ(Stub().forEachModuleRequests.size(), 3U);
    EXPECT_EQ(Stub().forEachModuleRequests.at(0).callbackCalls, 1U);
    EXPECT_EQ(Stub().forEachModuleRequests.at(1).callbackCalls, 1U);
    EXPECT_EQ(Stub().forEachModuleRequests.at(2).callbackCalls, 1U);
}

// A type lookup with a fixed module applies the imported namespaces to that module, without a walk of the modules.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeAppliesImportedNamespaceInGivenModule)
{
    const mdTypeDef consoleTypeDef =
        m_metaDataImport.AddTypeDef(pSystemConsoleName, m_metaDataImport.AddTypeRef(pSystemObjectName));
    SetUpType(m_type, m_class, consoleTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[consoleTypeDef] = &m_class;

    PDB::ImportsAndAliases pdbImports;
    pdbImports[PDB::ImportsKind::ImportNamespace] = {MakeNamespaceImport("System")};

    std::vector<std::string> identifiers{"Console"};
    int nextIdentifier = 0;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, &m_module, pdbImports, &pType),
              S_OK);
    EXPECT_EQ(pType, static_cast<ICorDebugType *>(&m_type));
    EXPECT_EQ(nextIdentifier, 1);
    EXPECT_TRUE(Stub().forEachModuleRequests.empty());
}

// A type lookup with a fixed module fails when no imported namespace resolves the type in that module, without a
// walk of the modules.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeFailsWhenNoImportedNamespaceResolvesTypeInGivenModule)
{
    PDB::ImportsAndAliases pdbImports;
    pdbImports[PDB::ImportsKind::ImportNamespace] = {MakeNamespaceImport("System")};

    std::vector<std::string> identifiers{"Console"};
    int nextIdentifier = 0;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, &m_module, pdbImports, &pType),
              E_FAIL);
    EXPECT_EQ(pType, nullptr);
    EXPECT_EQ(nextIdentifier, 0);
    EXPECT_EQ(identifiers, std::vector<std::string>({"Console"}));
    EXPECT_TRUE(Stub().forEachModuleRequests.empty());
}

// A path that no imported namespace resolves fails the lookup, and the identifiers of the caller are kept.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeFailsWhenNoImportedNamespaceResolvesType)
{
    Stub().modules = {&m_module};

    PDB::ImportsAndAliases pdbImports;
    pdbImports[PDB::ImportsKind::ImportNamespace] = {MakeNamespaceImport("System")};

    std::vector<std::string> identifiers{"Console"};
    int nextIdentifier = 0;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType),
              E_FAIL);
    EXPECT_EQ(pType, nullptr);
    EXPECT_EQ(nextIdentifier, 0);
    EXPECT_EQ(identifiers, std::vector<std::string>({"Console"}));
    ASSERT_EQ(Stub().forEachModuleRequests.size(), 2U);
}

// A module whose metadata import cannot be read does not resolve the type of the path.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeFailsWhenMetadataInterfaceIsUnavailable)
{
    const mdTypeDef fooTypeDef =
        m_metaDataImport.AddTypeDef(W("Ns.Foo"), m_metaDataImport.AddTypeRef(pSystemObjectName));
    SetUpType(m_type, m_class, fooTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[fooTypeDef] = &m_class;
    m_module.metaDataInterfaceResult = E_FAIL;
    Stub().modules = {&m_module};

    std::vector<std::string> identifiers{"Ns", "Foo"};
    int nextIdentifier = 0;
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType),
              E_FAIL);
    EXPECT_EQ(pType, nullptr);
    EXPECT_EQ(nextIdentifier, 0);
}

// The failure of the creation of the type is reported to the caller, although the type definition is found.
TEST_F(EvalMetadataHelpersLayerTest, FindTypePropagatesTypeCreationFailure)
{
    const mdTypeDef fooTypeDef =
        m_metaDataImport.AddTypeDef(W("Ns.Foo"), m_metaDataImport.AddTypeRef(pSystemObjectName));
    SetUpType(m_type, m_class, fooTypeDef, ELEMENT_TYPE_CLASS);
    m_class.class2.pParameterizedType = nullptr;
    m_module.classes[fooTypeDef] = &m_class;
    Stub().modules = {&m_module};

    std::vector<std::string> identifiers{"Ns", "Foo"};
    int nextIdentifier = 0;
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType),
              E_FAIL);
    EXPECT_EQ(pType, nullptr);
    EXPECT_EQ(nextIdentifier, 2);
}

// The generic arguments of a type are resolved recursively and passed to the type of the generic type definition: the
// argument type is created without generic arguments of its own, and the type of the generic type definition reports
// the kind of the type and its generic arguments.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeResolvesGenericArguments)
{
    const mdTypeRef objectRef = m_metaDataImport.AddTypeRef(pSystemObjectName);
    const mdTypeRef valueTypeRef = m_metaDataImport.AddTypeRef(pSystemValueTypeName);
    const mdTypeDef intTypeDef = m_metaDataImport.AddTypeDef(pSystemInt32Name, valueTypeRef);
    FakeClass intClass;
    FakeType intType;
    SetUpType(intType, intClass, intTypeDef, ELEMENT_TYPE_VALUETYPE);
    m_module.classes[intTypeDef] = &intClass;
    const mdTypeDef listTypeDef = m_metaDataImport.AddTypeDef(pGenericTypeName, objectRef);
    SetUpType(m_type, m_class, listTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[listTypeDef] = &m_class;
    Stub().modules = {&m_module};

    std::vector<std::string> identifiers{"Ns", "List<int>"};
    int nextIdentifier = 0;
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType), S_OK);
    EXPECT_EQ(pType, static_cast<ICorDebugType *>(&m_type));
    EXPECT_EQ(nextIdentifier, 2);

    ASSERT_EQ(intClass.class2.getParameterizedTypeRequests.size(), 1U);
    EXPECT_EQ(intClass.class2.getParameterizedTypeRequests.at(0).elementType, ELEMENT_TYPE_VALUETYPE);
    EXPECT_TRUE(intClass.class2.getParameterizedTypeRequests.at(0).typeArgs.empty());
    ASSERT_EQ(m_class.class2.getParameterizedTypeRequests.size(), 1U);
    EXPECT_EQ(m_class.class2.getParameterizedTypeRequests.at(0).elementType, ELEMENT_TYPE_CLASS);
    const std::vector<ICorDebugType *> expectedTypeArgs{static_cast<ICorDebugType *>(&intType)};
    EXPECT_EQ(m_class.class2.getParameterizedTypeRequests.at(0).typeArgs, expectedTypeArgs);
}

// A generic argument that a type uses more than once is resolved once, and every occurrence of the argument reports
// the same type.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeResolvesRepeatedGenericArgumentOnce)
{
    const mdTypeRef objectRef = m_metaDataImport.AddTypeRef(pSystemObjectName);
    const mdTypeRef valueTypeRef = m_metaDataImport.AddTypeRef(pSystemValueTypeName);
    const mdTypeDef intTypeDef = m_metaDataImport.AddTypeDef(pSystemInt32Name, valueTypeRef);
    FakeClass intClass;
    FakeType intType;
    SetUpType(intType, intClass, intTypeDef, ELEMENT_TYPE_VALUETYPE);
    m_module.classes[intTypeDef] = &intClass;
    const mdTypeDef dictionaryTypeDef = m_metaDataImport.AddTypeDef(pDictionaryTypeName, objectRef);
    SetUpType(m_type, m_class, dictionaryTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[dictionaryTypeDef] = &m_class;
    Stub().modules = {&m_module};

    std::vector<std::string> identifiers{"Ns", "Dictionary<int, int>"};
    int nextIdentifier = 0;
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType), S_OK);
    EXPECT_EQ(pType, static_cast<ICorDebugType *>(&m_type));
    EXPECT_EQ(nextIdentifier, 2);

    EXPECT_EQ(intClass.class2.getParameterizedTypeRequests.size(), 1U);
    ASSERT_EQ(m_class.class2.getParameterizedTypeRequests.size(), 1U);
    const std::vector<ICorDebugType *> expectedTypeArgs{static_cast<ICorDebugType *>(&intType),
                                                        static_cast<ICorDebugType *>(&intType)};
    EXPECT_EQ(m_class.class2.getParameterizedTypeRequests.at(0).typeArgs, expectedTypeArgs);
}

// A generic argument that no module declares fails the resolution of the generic type, although the generic type
// itself is found.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeFailsWhenGenericArgumentIsNotFound)
{
    const mdTypeRef objectRef = m_metaDataImport.AddTypeRef(pSystemObjectName);
    const mdTypeDef listTypeDef = m_metaDataImport.AddTypeDef(pGenericTypeName, objectRef);
    SetUpType(m_type, m_class, listTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[listTypeDef] = &m_class;
    Stub().modules = {&m_module};

    std::vector<std::string> identifiers{"Ns", "List<Missing>"};
    int nextIdentifier = 0;
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType),
              E_FAIL);
    EXPECT_EQ(pType, nullptr);
    EXPECT_EQ(nextIdentifier, 2);
    EXPECT_TRUE(m_class.class2.getParameterizedTypeRequests.empty());
}

// The array rank of a generic argument is applied to the type of the argument through the application domain of the
// thread.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeResolvesArrayGenericArgument)
{
    const mdTypeRef objectRef = m_metaDataImport.AddTypeRef(pSystemObjectName);
    const mdTypeRef valueTypeRef = m_metaDataImport.AddTypeRef(pSystemValueTypeName);
    const mdTypeDef intTypeDef = m_metaDataImport.AddTypeDef(pSystemInt32Name, valueTypeRef);
    FakeClass intClass;
    FakeType intType;
    SetUpType(intType, intClass, intTypeDef, ELEMENT_TYPE_VALUETYPE);
    m_module.classes[intTypeDef] = &intClass;
    const mdTypeDef listTypeDef = m_metaDataImport.AddTypeDef(pGenericTypeName, objectRef);
    SetUpType(m_type, m_class, listTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[listTypeDef] = &m_class;
    Stub().modules = {&m_module};

    FakeAppDomain appDomain;
    FakeType intArrayType;
    intArrayType.elemType = ELEMENT_TYPE_SZARRAY;
    intArrayType.pFirstTypeParameter = &intType;
    appDomain.appDomain2.arrayTypes = {
        MetadataTestUtil::FakeAppDomain2::ArrayType{ELEMENT_TYPE_SZARRAY, 1, &intType, &intArrayType}};
    m_thread.pAppDomain = &appDomain;

    std::vector<std::string> identifiers{"Ns", "List<int[]>"};
    int nextIdentifier = 0;
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType), S_OK);
    EXPECT_EQ(pType, static_cast<ICorDebugType *>(&m_type));
    EXPECT_EQ(nextIdentifier, 2);

    ASSERT_EQ(appDomain.appDomain2.arrayTypeRequests.size(), 1U);
    EXPECT_EQ(appDomain.appDomain2.arrayTypeRequests.at(0).elementType, ELEMENT_TYPE_SZARRAY);
    EXPECT_EQ(appDomain.appDomain2.arrayTypeRequests.at(0).rank, 1U);
    EXPECT_EQ(appDomain.appDomain2.arrayTypeRequests.at(0).pElementType, static_cast<ICorDebugType *>(&intType));
    ASSERT_EQ(m_class.class2.getParameterizedTypeRequests.size(), 1U);
    const std::vector<ICorDebugType *> expectedTypeArgs{static_cast<ICorDebugType *>(&intArrayType)};
    EXPECT_EQ(m_class.class2.getParameterizedTypeRequests.at(0).typeArgs, expectedTypeArgs);
}

// The array ranks of a generic argument are applied from the innermost rank to the outermost one, so a jagged array
// wraps the array type of the inner rank and a multi-dimensional array reports its rank.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeResolvesNestedArrayRanks)
{
    const mdTypeRef objectRef = m_metaDataImport.AddTypeRef(pSystemObjectName);
    const mdTypeRef valueTypeRef = m_metaDataImport.AddTypeRef(pSystemValueTypeName);
    const mdTypeDef intTypeDef = m_metaDataImport.AddTypeDef(pSystemInt32Name, valueTypeRef);
    FakeClass intClass;
    FakeType intType;
    SetUpType(intType, intClass, intTypeDef, ELEMENT_TYPE_VALUETYPE);
    m_module.classes[intTypeDef] = &intClass;
    const mdTypeDef listTypeDef = m_metaDataImport.AddTypeDef(pGenericTypeName, objectRef);
    SetUpType(m_type, m_class, listTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[listTypeDef] = &m_class;
    Stub().modules = {&m_module};

    FakeAppDomain appDomain;
    FakeType intArrayType;
    intArrayType.elemType = ELEMENT_TYPE_SZARRAY;
    intArrayType.pFirstTypeParameter = &intType;
    FakeType intArrayOfArrayType;
    intArrayOfArrayType.elemType = ELEMENT_TYPE_SZARRAY;
    intArrayOfArrayType.pFirstTypeParameter = &intArrayType;
    appDomain.appDomain2.arrayTypes = {
        MetadataTestUtil::FakeAppDomain2::ArrayType{ELEMENT_TYPE_SZARRAY, 1, &intType, &intArrayType},
        MetadataTestUtil::FakeAppDomain2::ArrayType{ELEMENT_TYPE_SZARRAY, 1, &intArrayType, &intArrayOfArrayType}};
    m_thread.pAppDomain = &appDomain;

    std::vector<std::string> identifiers{"Ns", "List<int[][]>"};
    int nextIdentifier = 0;
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType), S_OK);
    EXPECT_EQ(pType, static_cast<ICorDebugType *>(&m_type));
    EXPECT_EQ(nextIdentifier, 2);

    ASSERT_EQ(appDomain.appDomain2.arrayTypeRequests.size(), 2U);
    EXPECT_EQ(appDomain.appDomain2.arrayTypeRequests.at(0).pElementType, static_cast<ICorDebugType *>(&intType));
    EXPECT_EQ(appDomain.appDomain2.arrayTypeRequests.at(1).pElementType, static_cast<ICorDebugType *>(&intArrayType));
    ASSERT_EQ(m_class.class2.getParameterizedTypeRequests.size(), 1U);
    const std::vector<ICorDebugType *> expectedTypeArgs{static_cast<ICorDebugType *>(&intArrayOfArrayType)};
    EXPECT_EQ(m_class.class2.getParameterizedTypeRequests.at(0).typeArgs, expectedTypeArgs);

    // The ranks of a multi-dimensional array are reported with the array element type of the rank.
    appDomain.appDomain2.arrayTypeRequests.clear();
    appDomain.appDomain2.arrayTypes = {
        MetadataTestUtil::FakeAppDomain2::ArrayType{ELEMENT_TYPE_ARRAY, 2, &intType, &intArrayOfArrayType}};
    m_class.class2.getParameterizedTypeRequests.clear();
    identifiers = {"Ns", "List<int[,]>"};
    nextIdentifier = 0;
    pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType), S_OK);
    ASSERT_EQ(appDomain.appDomain2.arrayTypeRequests.size(), 1U);
    EXPECT_EQ(appDomain.appDomain2.arrayTypeRequests.at(0).elementType, ELEMENT_TYPE_ARRAY);
    EXPECT_EQ(appDomain.appDomain2.arrayTypeRequests.at(0).rank, 2U);
    ASSERT_EQ(m_class.class2.getParameterizedTypeRequests.size(), 1U);
    EXPECT_EQ(m_class.class2.getParameterizedTypeRequests.at(0).typeArgs, expectedTypeArgs);
}

// A thread without an application domain cannot create the array type of a generic argument, so the resolution of
// the generic type fails.
TEST_F(EvalMetadataHelpersLayerTest, FindTypePropagatesArrayTypeFailure)
{
    const mdTypeRef objectRef = m_metaDataImport.AddTypeRef(pSystemObjectName);
    const mdTypeRef valueTypeRef = m_metaDataImport.AddTypeRef(pSystemValueTypeName);
    const mdTypeDef intTypeDef = m_metaDataImport.AddTypeDef(pSystemInt32Name, valueTypeRef);
    FakeClass intClass;
    FakeType intType;
    SetUpType(intType, intClass, intTypeDef, ELEMENT_TYPE_VALUETYPE);
    m_module.classes[intTypeDef] = &intClass;
    const mdTypeDef listTypeDef = m_metaDataImport.AddTypeDef(pGenericTypeName, objectRef);
    SetUpType(m_type, m_class, listTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[listTypeDef] = &m_class;
    Stub().modules = {&m_module};

    // The thread has no application domain, so the array type of the generic argument cannot be created.
    std::vector<std::string> identifiers{"Ns", "List<int[]>"};
    int nextIdentifier = 0;
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType),
              E_FAIL);
    EXPECT_EQ(pType, nullptr);
}

// A generic argument that contains the type itself through a type alias is a circular type dependency, which the
// resolution rejects instead of spinning forever.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeRejectsCircularGenericDependency)
{
    const mdTypeDef loopTypeDef =
        m_metaDataImport.AddTypeDef(W("Ns.Loop`1"), m_metaDataImport.AddTypeRef(pSystemObjectName));
    SetUpType(m_type, m_class, loopTypeDef, ELEMENT_TYPE_CLASS);
    m_module.classes[loopTypeDef] = &m_class;
    Stub().modules = {&m_module};

    // The alias expands the type "Loop" to the generic type "Loop<Loop>", so the generic argument of the type is the
    // type itself.
    PDB::ImportsAndAliases pdbImports;
    pdbImports[PDB::ImportsKind::AliasType] = {MakeTypeAlias("Loop", "Ns.Loop<Loop>")};

    std::vector<std::string> identifiers{"Loop"};
    int nextIdentifier = 0;
    ICorDebugType *pType = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindType(identifiers, nextIdentifier, &m_thread, nullptr, pdbImports, &pType),
              E_FAIL);
    EXPECT_EQ(pType, nullptr);
    EXPECT_TRUE(m_class.class2.getParameterizedTypeRequests.empty());
}

// -----------------------------------------------------------------------------
// FindTypeModule()
// -----------------------------------------------------------------------------

// The module that declares a type is reported, and the type lookup walks the modules of the application domain.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeModuleReportsModuleOfType)
{
    m_metaDataImport.AddTypeDef(W("Ns.Foo"), m_metaDataImport.AddTypeRef(pSystemObjectName));
    Stub().modules = {&m_module};

    std::vector<std::string> identifiers{"Ns", "Foo"};
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugModule *pModule = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindTypeModule(identifiers, &m_thread, pdbImports, &pModule), S_OK);
    EXPECT_EQ(pModule, static_cast<ICorDebugModule *>(&m_module));
    ASSERT_EQ(Stub().forEachModuleRequests.size(), 1U);
    EXPECT_EQ(Stub().forEachModuleRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(Stub().forEachModuleRequests.at(0).callbackCalls, 1U);
    EXPECT_TRUE(m_module.requestedClassTokens.empty());
}

// A module is not reported to a caller that does not ask for it, and the type is still looked up.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeModuleResolvesTypeWithoutOutput)
{
    m_metaDataImport.AddTypeDef(W("Ns.Foo"), m_metaDataImport.AddTypeRef(pSystemObjectName));
    Stub().modules = {&m_module};

    std::vector<std::string> identifiers{"Ns", "Foo"};
    const PDB::ImportsAndAliases pdbImports;
    EXPECT_EQ(EvalMetadataHelpers::FindTypeModule(identifiers, &m_thread, pdbImports, nullptr), S_OK);
    ASSERT_EQ(Stub().forEachModuleRequests.size(), 1U);
}

// A type that no module declares has no module, and the lookup reports the failure.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeModuleFailsWhenTypeIsNotFound)
{
    Stub().modules = {&m_module};

    std::vector<std::string> identifiers{"Ns", "Missing"};
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugModule *pModule = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindTypeModule(identifiers, &m_thread, pdbImports, &pModule), E_FAIL);
    EXPECT_EQ(pModule, nullptr);
}

// A type lookup without identifiers is rejected.
TEST_F(EvalMetadataHelpersLayerTest, FindTypeModuleRejectsEmptyIdentifiers)
{
    std::vector<std::string> identifiers;
    const PDB::ImportsAndAliases pdbImports;
    ICorDebugModule *pModule = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindTypeModule(identifiers, &m_thread, pdbImports, &pModule), E_INVALIDARG);
    EXPECT_EQ(pModule, nullptr);
    EXPECT_TRUE(Stub().forEachModuleRequests.empty());
}

// -----------------------------------------------------------------------------
// FindFunctionInModule()
// -----------------------------------------------------------------------------

// The function of a method is looked up by the file name of the module, the name of its type and the name of the
// method.
TEST_F(EvalMetadataHelpersLayerTest, FindFunctionInModuleResolvesFunction)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(W("System.GC"));
    const mdMethodDef methodDef = m_metaDataImport.AddMethodDef(typeDef, W("SuppressFinalize"), mdStatic);
    m_module.functions[methodDef] = &m_function;
    Stub().pModuleWithName = &m_module;

    ICorDebugFunction *pFunction = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindFunctionInModule(&m_thread, pModuleFileName, W("System.GC"),
                                                        W("SuppressFinalize"), &pFunction),
              S_OK);
    EXPECT_EQ(pFunction, static_cast<ICorDebugFunction *>(&m_function));
    ASSERT_EQ(Stub().getModuleWithNameRequests.size(), 1U);
    EXPECT_EQ(Stub().getModuleWithNameRequests.at(0).pThread, &m_thread);
    EXPECT_EQ(Stub().getModuleWithNameRequests.at(0).moduleFileName, pModuleFileName);
    EXPECT_EQ(m_module.requestedFunctionTokens, std::vector<mdMethodDef>({methodDef}));
}

// A module that the modules layer does not report fails the lookup.
TEST_F(EvalMetadataHelpersLayerTest, FindFunctionInModulePropagatesModuleLookupFailure)
{
    Stub().getModuleWithNameResult = E_FAIL;

    ICorDebugFunction *pFunction = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindFunctionInModule(&m_thread, pModuleFileName, W("System.GC"),
                                                        W("SuppressFinalize"), &pFunction),
              E_FAIL);
    EXPECT_EQ(pFunction, nullptr);
}

// A type that the module does not declare fails the lookup.
TEST_F(EvalMetadataHelpersLayerTest, FindFunctionInModuleFailsForUnknownType)
{
    Stub().pModuleWithName = &m_module;

    ICorDebugFunction *pFunction = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindFunctionInModule(&m_thread, pModuleFileName, W("System.GC"),
                                                        W("SuppressFinalize"), &pFunction),
              E_FAIL);
    EXPECT_EQ(pFunction, nullptr);
}

// A method that the type does not declare fails the lookup, and no function is read for the method.
TEST_F(EvalMetadataHelpersLayerTest, FindFunctionInModuleFailsForUnknownMethod)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(W("System.GC"));
    m_metaDataImport.AddMethodDef(typeDef, W("Other"), mdStatic);
    Stub().pModuleWithName = &m_module;

    ICorDebugFunction *pFunction = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindFunctionInModule(&m_thread, pModuleFileName, W("System.GC"),
                                                        W("SuppressFinalize"), &pFunction),
              E_FAIL);
    EXPECT_EQ(pFunction, nullptr);
    EXPECT_TRUE(m_module.requestedFunctionTokens.empty());
}

// The failure of the lookup of the function of the method token is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, FindFunctionInModulePropagatesFunctionLookupFailure)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(W("System.GC"));
    m_metaDataImport.AddMethodDef(typeDef, W("SuppressFinalize"), mdStatic);
    Stub().pModuleWithName = &m_module;

    ICorDebugFunction *pFunction = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindFunctionInModule(&m_thread, pModuleFileName, W("System.GC"),
                                                        W("SuppressFinalize"), &pFunction),
              E_FAIL);
    EXPECT_EQ(pFunction, nullptr);
    EXPECT_EQ(m_module.requestedFunctionTokens.size(), 1U);
}

// The failure of the metadata import of the module is reported to the caller.
TEST_F(EvalMetadataHelpersLayerTest, FindFunctionInModulePropagatesMetadataInterfaceFailure)
{
    Stub().pModuleWithName = &m_module;
    m_module.metaDataInterfaceResult = E_FAIL;

    ICorDebugFunction *pFunction = nullptr;
    EXPECT_EQ(EvalMetadataHelpers::FindFunctionInModule(&m_thread, pModuleFileName, W("System.GC"),
                                                        W("SuppressFinalize"), &pFunction),
              E_FAIL);
    EXPECT_EQ(pFunction, nullptr);
}

} // unnamed namespace
