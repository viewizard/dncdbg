// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Type proxy helpers (src/debugger/evaluation/evalhelpers/typeproxy.cpp): the lookup of the DebuggerTypeProxyAttribute
// of a type, the resolution of the proxy class and of its constructor in the metadata of the modules, the type
// arguments of the proxy class, the constructor call and the cache of the checked types.
//
// The debugger shows the members of a type through the proxy class that the DebuggerTypeProxyAttribute of the type
// specifies: the helpers look up the attribute of the type of the value and of its base types, read the name of the
// proxy class from the attribute, resolve the proxy class in the metadata of the module that the name refers to, pick
// the public instance constructor that takes the type itself or one of its interfaces and call that constructor with
// the type arguments of the proxy class. The attribute lookup result and the proxy constructor are cached per module
// and type, so a type that has already been checked is not checked again, and the cache entries of a module are
// dropped when the module is unloaded.
//
// The metadata and the managed debugging API of the debuggee are served by MetadataTestUtil::FakeMetaDataImport(2),
// MetadataTestUtil::FakeMetaDataAssemblyImport and the doubles of unit-tests/metadata/helpers_test_util.h, so the tests
// describe the metadata that a real module declares for the code under test. The expression evaluation and the
// modules layer are replaced by the doubles of typeproxy_test_stub.cpp (see typeproxy_test_util.h), so a test
// configures the result of the constructor call and the modules of the debuggee, and checks which constructor, type
// arguments and arguments the helpers passed to the layers below.
//
// The cache is shared by the whole test executable, so the fixture clears it before and after every test.
//
// The helpers and the doubles of their tests are compiled with the evaluation and the modules namespaces renamed
// (see unit-tests/CMakeLists.txt), which lets the real helpers and the doubles of their tests be linked into the test
// executable together with the doubles of the other test suites.

#include "debugger/evaluation/evalhelpers/typeproxy.h"
#include "unit-tests/debugger/evaluation/evalhelpers/typeproxy_test_util.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <gtest/gtest.h>
#include <string>
#include <string_view>
#include <vector>

namespace
{

namespace TypeProxy = DNCDbg::TypeProxy;

using DNCDbg::ToRelease;
using DNCDbg::ToUtf16;
using DNCDbg::ToUtf8;
using DNCDbg::WSTRING;

using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeFunction;
using MetadataTestUtil::FakeMetaDataAssemblyImport;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeThread;
using MetadataTestUtil::FakeType;
using MetadataTestUtil::FakeValue;

using TypeProxyTestUtil::FakeEval;
using TypeProxyTestUtil::GetStub;
using TypeProxyTestUtil::TypeProxyStub;

// The base addresses of the modules of the tests: the module of the displayed type and the module that holds the proxy
// class of the cross-module tests.
constexpr CORDB_ADDRESS displayedModuleAddress = 0x1000;
constexpr CORDB_ADDRESS proxyModuleAddress = 0x2000;

// The file paths of the modules of the tests: the module of the displayed type and the module that holds the proxy
// class of the cross-module tests. The assembly name of a proxy type name is the file name of the module without the
// file extension.
constexpr auto *pDisplayedModuleFileName = W("/assemblies/Display.dll");
constexpr auto *pProxyModuleFileName = W("/assemblies/Proxy.dll");

// The metadata names of the types of the tests: the displayed type and the types of its base type chain, the proxy
// class nested in the displayed type, the top-level proxy class, the generic displayed type, the generic types that
// enclose a nested proxy class, the type argument of the displayed type and the interfaces that the displayed type
// implements.
constexpr auto *pDisplayedTypeName = W("Ns.Display");
constexpr auto *pDerivedTypeName = W("Ns.Derived");
constexpr auto *pBaseTypeName = W("Ns.Base");
constexpr auto *pRootTypeName = W("Ns.Root");
constexpr auto *pNestedProxyTypeName = W("Proxy");
constexpr auto *pTopLevelProxyTypeName = W("Ns.Proxy");
constexpr auto *pGenericDisplayedTypeName = W("Ns.Box`1");
constexpr auto *pOuterTypeName = W("Ns.Outer`1");
constexpr auto *pMiddleTypeName = W("Middle`2");
constexpr auto *pNestedGenericProxyTypeName = W("Proxy`1");
constexpr auto *pArgumentTypeName = W("Ns.Argument");
constexpr auto *pInterfaceTypeName = W("Ns.IDisplay");
constexpr auto *pGenericInterfaceTypeName = W("Ns.ICollection`1");

// The metadata names of the attributes that the tests declare in the metadata of the debuggee. The custom attributes
// are read by their constructor, so the metadata of the tests declares the attribute types as type references and the
// constructors as member references of those types.
constexpr auto *pTypeProxyAttributeTypeName = W("System.Diagnostics.DebuggerTypeProxyAttribute");
constexpr auto *pDisplayAttributeTypeName = W("System.Diagnostics.DebuggerDisplayAttribute");
constexpr auto *pConstructorName = W(".ctor");

// The token of a type reference that the metadata of the tests does not declare. An interface implementation of a test
// refers to it when the name of the interface type must not be resolved.
constexpr mdToken missingTypeRefToken{static_cast<mdToken>(TokenFromRid(100U, mdtTypeRef))};

// The names of the assembly level DebuggerTypeProxyAttribute arguments and the type name that the attribute targets.
// `TargetTypeName` is a string argument and `Target` is a type argument, which the metadata of the attribute stores
// with different serialization types.
constexpr std::string_view targetTypeNameArgument = "TargetTypeName";
constexpr std::string_view targetArgument = "Target";

// The method attributes of a public instance constructor in C#.
constexpr DWORD publicConstructorAttributes = mdPublic | mdHideBySig | mdSpecialName | mdRTSpecialName;

// The bytes of the method signatures of the tests (ECMA-335 II.23.2): the calling convention kinds of an instance and
// of a static method, and the element types of the return value, of the parameter and of the generic argument.
constexpr uint8_t sigCallConvDefault = 0x00;
constexpr uint8_t sigCallConvHasThis = 0x20;
constexpr uint8_t sigVoid = 0x01;
constexpr uint8_t sigClass = 0x12;
constexpr uint8_t sigTypeVar = 0x13;
constexpr uint8_t sigGenericInst = 0x15;

// Tags of the TypeDefOrRefEncoded token encoding (ECMA-335 II.23.2.8).
constexpr uint32_t typeDefTokenTag = 0;
constexpr uint32_t typeRefTokenTag = 1;
constexpr uint32_t typeSpecTokenTag = 2;

// Limits and prefix markers of the compressed unsigned integer encoding (ECMA-335 II.23.2): 0xxxxxxx for one byte,
// 10xxxxxx xxxxxxxx for two bytes and 110xxxxx xxxxxxxx xxxxxxxx xxxxxxxx for four bytes.
constexpr uint32_t compressedUintMax1Byte = 0x7F;
constexpr uint32_t compressedUintMax2Byte = 0x3FFF;
constexpr uint8_t compressedUint2BytePrefix = 0x80;
constexpr uint8_t compressedUint4BytePrefix = 0xC0;
constexpr uint32_t bitsPerByte = 8;
constexpr uint32_t byteMask = 0xFF;

// The prolog bytes of a custom attribute blob (ECMA-335 II.23.3).
constexpr uint8_t blobPrologLowByte = 0x01;
constexpr uint8_t blobPrologHighByte = 0x00;

// Appends the prolog of a custom attribute blob to `blob`.
void AppendBlobProlog(std::vector<uint8_t> &blob)
{
    blob.push_back(blobPrologLowByte);
    blob.push_back(blobPrologHighByte);
}

// Appends a compressed unsigned integer (ECMA-335 II.23.2) to `blob`.
void AppendCompressedUint(std::vector<uint8_t> &blob, uint32_t value)
{
    if (value <= compressedUintMax1Byte)
    {
        blob.push_back(static_cast<uint8_t>(value));
        return;
    }

    if (value <= compressedUintMax2Byte)
    {
        blob.push_back(static_cast<uint8_t>((value >> bitsPerByte) | compressedUint2BytePrefix));
        blob.push_back(static_cast<uint8_t>(value & byteMask));
        return;
    }

    blob.push_back(static_cast<uint8_t>((value >> (3 * bitsPerByte)) | compressedUint4BytePrefix));
    blob.push_back(static_cast<uint8_t>((value >> (2 * bitsPerByte)) & byteMask));
    blob.push_back(static_cast<uint8_t>((value >> bitsPerByte) & byteMask));
    blob.push_back(static_cast<uint8_t>(value & byteMask));
}

// Appends a 2-byte little-endian value to `blob`.
void AppendUint16LE(std::vector<uint8_t> &blob, uint16_t value)
{
    blob.push_back(static_cast<uint8_t>(value & byteMask));
    blob.push_back(static_cast<uint8_t>((value >> bitsPerByte) & byteMask));
}

// Appends a SerString (a compressed length followed by the UTF-8 text) to `blob`.
void AppendSerString(std::vector<uint8_t> &blob, std::string_view text)
{
    AppendCompressedUint(blob, static_cast<uint32_t>(text.size()));
    blob.insert(blob.end(), text.cbegin(), text.cend());
}

// Appends the TypeDefOrRefEncoded encoding (ECMA-335 II.23.2.8) of `token` to `sig`. The encoding carries the table
// that the token belongs to, so the metadata resolves the token to a type definition, a type reference or a type
// specification.
void AppendTypeToken(std::vector<uint8_t> &sig, mdToken token)
{
    uint32_t tag = typeSpecTokenTag;
    if (TypeFromToken(token) == mdtTypeDef)
    {
        tag = typeDefTokenTag;
    }
    else if (TypeFromToken(token) == mdtTypeRef)
    {
        tag = typeRefTokenTag;
    }

    AppendCompressedUint(sig, (RidFromToken(token) << 2) | tag);
}

// Builds the blob of an attribute whose constructor takes a single string argument and that has no named arguments,
// which is the format of the DebuggerTypeProxyAttribute and of the DebuggerDisplayAttribute of the tests.
std::vector<uint8_t> MakeStringAttributeBlob(std::string_view text)
{
    std::vector<uint8_t> blob;
    AppendBlobProlog(blob);
    AppendSerString(blob, text);
    AppendUint16LE(blob, 0); // Named arguments count.

    return blob;
}

// Builds the blob of an assembly level DebuggerTypeProxyAttribute whose constructor takes the proxy type name and that
// targets the type named `targetTypeName` through the named argument `argumentName` with the serialization type
// `serializationType`.
std::vector<uint8_t> MakeAssemblyTypeProxyAttributeBlob(std::string_view proxyTypeName, std::string_view argumentName,
                                                        CorSerializationType serializationType,
                                                        std::string_view targetTypeName)
{
    std::vector<uint8_t> blob;
    AppendBlobProlog(blob);
    AppendSerString(blob, proxyTypeName);
    AppendUint16LE(blob, 1); // Named arguments count.
    blob.push_back(static_cast<uint8_t>(SERIALIZATION_TYPE_PROPERTY));
    blob.push_back(static_cast<uint8_t>(serializationType));
    AppendSerString(blob, argumentName);
    AppendSerString(blob, targetTypeName);

    return blob;
}

// Returns the signature bytes of a constructor with the given parameter types: the HASTHIS calling convention of an
// instance method, the parameter count, the "void" return type and the class type of every parameter.
std::vector<uint8_t> MakeConstructorSig(const std::vector<mdToken> &parameterTypes)
{
    std::vector<uint8_t> sig;
    sig.push_back(static_cast<uint8_t>(sigCallConvDefault | sigCallConvHasThis));
    AppendCompressedUint(sig, static_cast<uint32_t>(parameterTypes.size()));
    sig.push_back(sigVoid);

    for (const mdToken parameterType : parameterTypes)
    {
        sig.push_back(sigClass);
        AppendTypeToken(sig, parameterType);
    }

    return sig;
}

// Returns the signature bytes of a generic instantiation of the type `token` with `argCount` generic arguments, which
// are the type parameters of the declaring type. The metadata name of a generic instantiation is the metadata name of
// the generic type definition, the same way as the metadata API reports the type of a generic instantiation.
std::vector<uint8_t> MakeGenericInstSig(mdToken token, uint32_t argCount)
{
    std::vector<uint8_t> sig;
    sig.push_back(sigGenericInst);
    sig.push_back(sigClass);
    AppendTypeToken(sig, token);
    AppendCompressedUint(sig, argCount);

    for (uint32_t i = 0; i < argCount; ++i)
    {
        sig.push_back(sigTypeVar);
        AppendCompressedUint(sig, i);
    }

    return sig;
}

// Adds a DebuggerTypeProxyAttribute with the given proxy type name to the metadata object with token `objectToken`.
void AddTypeProxyAttribute(FakeMetaDataImport &metadataImport, mdToken objectToken, std::string_view proxyTypeName)
{
    const mdTypeRef attributeType = metadataImport.AddTypeRef(pTypeProxyAttributeTypeName);
    const mdMemberRef attributeCtor = metadataImport.AddMemberRef(attributeType, pConstructorName);
    metadataImport.AddCustomAttribute(objectToken, attributeCtor, MakeStringAttributeBlob(proxyTypeName));
}

// Adds an assembly level DebuggerTypeProxyAttribute with the given proxy type name that targets the type named
// `targetTypeName` through the named argument `argumentName` with the serialization type `serializationType`.
void AddAssemblyTypeProxyAttribute(FakeMetaDataImport &metadataImport, FakeMetaDataAssemblyImport &assemblyImport,
                                   std::string_view proxyTypeName, std::string_view argumentName,
                                   CorSerializationType serializationType, std::string_view targetTypeName)
{
    const mdTypeRef attributeType = metadataImport.AddTypeRef(pTypeProxyAttributeTypeName);
    const mdMemberRef attributeCtor = metadataImport.AddMemberRef(attributeType, pConstructorName);
    metadataImport.AddCustomAttribute(
        assemblyImport.assemblyToken, attributeCtor,
        MakeAssemblyTypeProxyAttributeBlob(proxyTypeName, argumentName, serializationType, targetTypeName));
}

// Adds a DebuggerDisplayAttribute with the given display text to the metadata object with token `objectToken`.
void AddDisplayAttribute(FakeMetaDataImport &metadataImport, mdToken objectToken, std::string_view text)
{
    const mdTypeRef attributeType = metadataImport.AddTypeRef(pDisplayAttributeTypeName);
    const mdMemberRef attributeCtor = metadataImport.AddMemberRef(attributeType, pConstructorName);
    metadataImport.AddCustomAttribute(objectToken, attributeCtor, MakeStringAttributeBlob(text));
}

// A type of the module of the displayed type: the token of its type definition, the type that the definition
// describes and the class of the definition.
struct TypeGraph
{
    mdTypeDef typeDef{mdTypeDefNil};
    FakeType type;
    FakeClass typeClass;
};

// A proxy class of the tests: the type definition of the class, the token of its constructor and the function of the
// constructor, which the module of the class resolves from the token.
struct ProxyClass
{
    mdTypeDef typeDef{mdTypeDefNil};
    mdMethodDef constrMethodDef{mdMethodDefNil};
    FakeFunction *pFunction{nullptr};
};

// The fixture of the type proxy tests. The fixture serves the metadata, the modules and the thread of the fake
// debuggee and resets the type proxy caches and the stub state before and after every test.
class TypeProxyLayerTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        TypeProxy::Cleanup();
        GetStub() = TypeProxyStub{};

        m_module.pMetaDataImport = &m_metadataImport;
        m_module.pMetaDataAssemblyImport = &m_assemblyImport;
        m_module.name = pDisplayedModuleFileName;
        m_module.baseAddress = displayedModuleAddress;

        m_proxyModule.pMetaDataImport = &m_proxyMetadataImport;
        m_proxyModule.name = pProxyModuleFileName;
        m_proxyModule.baseAddress = proxyModuleAddress;

        m_thread.pEval = &m_eval;
        m_eval.pCreatedValue = &m_nullObjectValue;
        m_nullObjectValue.value2.pExactType = &m_objectType;
    }

    void TearDown() override
    {
        TypeProxy::Cleanup();
        GetStub() = TypeProxyStub{};
    }

    // Returns the metadata import of the module of the displayed type.
    [[nodiscard]] FakeMetaDataImport &GetMetaDataImport()
    {
        return m_metadataImport;
    }

    // Returns the metadata import of the module that holds the proxy class of the cross-module tests.
    [[nodiscard]] FakeMetaDataImport &GetProxyMetaDataImport()
    {
        return m_proxyMetadataImport;
    }

    // Returns the assembly metadata import of the module of the displayed type.
    [[nodiscard]] FakeMetaDataAssemblyImport &GetAssemblyImport()
    {
        return m_assemblyImport;
    }

    // Returns the module of the displayed type.
    [[nodiscard]] FakeModule &GetModule()
    {
        return m_module;
    }

    // Returns the module that holds the proxy class of the cross-module tests.
    [[nodiscard]] FakeModule &GetProxyModule()
    {
        return m_proxyModule;
    }

    // Returns the thread of the stopped debuggee.
    [[nodiscard]] FakeThread &GetThread()
    {
        return m_thread;
    }

    // Returns the eval object of the thread, which the helpers create the null System.Object value through.
    [[nodiscard]] FakeEval &GetEval()
    {
        return m_eval;
    }

    // Returns the type that the helpers create as the null System.Object value, which they pass as the type argument
    // of the type parameters of the enclosing classes of the proxy class.
    [[nodiscard]] FakeType &GetObjectType()
    {
        return m_objectType;
    }

    // Returns the type of the displayed value of the tests.
    [[nodiscard]] FakeType &GetDisplayedType()
    {
        return *m_pDisplayedType;
    }

    // Returns the type of the type definition `typeDef` of the metadata of the module of the displayed type, and
    // creates it on first use. The class of the type belongs to the type definition and to the module of the displayed
    // type.
    FakeType &GetType(mdTypeDef typeDef)
    {
        for (TypeGraph &graph : m_types)
        {
            if (graph.typeDef == typeDef)
            {
                return graph.type;
            }
        }

        m_types.emplace_back();
        TypeGraph &graph = m_types.back();
        graph.typeDef = typeDef;
        graph.type.elemType = ELEMENT_TYPE_CLASS;
        graph.type.pClass = &graph.typeClass;
        graph.typeClass.token = typeDef;
        graph.typeClass.pModule = &m_module;
        return graph.type;
    }

    // Adds a type with the given metadata name to the metadata of the module of the displayed type and makes it the
    // type of the displayed value of the tests. Returns the type definition of the type.
    mdTypeDef SetUpDisplayedType(const WSTRING &metadataName)
    {
        const mdTypeDef typeDef = m_metadataImport.AddTypeDef(metadataName);
        SetUpDisplayedType(typeDef);
        return typeDef;
    }

    // Makes the type definition `typeDef` of the metadata of the module of the displayed type the type of the
    // displayed value of the tests.
    void SetUpDisplayedType(mdTypeDef typeDef)
    {
        m_displayedTypeDef = typeDef;
        m_pDisplayedType = &GetType(typeDef);
    }

    // Makes the type definition `derivedTypeDef` extend the type definition `baseTypeDef` and returns the type of the
    // base type, which the helpers read through the base type of the displayed type.
    FakeType &SetUpBaseType(mdTypeDef derivedTypeDef, mdTypeDef baseTypeDef)
    {
        FakeType &baseType = GetType(baseTypeDef);
        GetType(derivedTypeDef).pBase = &baseType;
        return baseType;
    }

    // Adds a proxy class with the given name and a public instance constructor that takes the given parameter types to
    // `metadataImport`, nested in the type definition `enclosingTypeDef` (mdTypeDefNil for a top-level class), and
    // registers the function of the constructor in `module`, so the helpers resolve the function from the constructor
    // token the same way as the module of the managed debugging API does.
    ProxyClass AddProxyClass(FakeMetaDataImport &metadataImport, FakeModule &module, mdTypeDef enclosingTypeDef,
                             const WSTRING &name, const std::vector<mdToken> &parameterTypes)
    {
        ProxyClass proxyClass;
        proxyClass.typeDef = (enclosingTypeDef == mdTypeDefNil)
                                 ? metadataImport.AddTypeDef(name)
                                 : metadataImport.AddNestedTypeDef(name, enclosingTypeDef);
        proxyClass.constrMethodDef = metadataImport.AddMethodDef(
            proxyClass.typeDef, pConstructorName, publicConstructorAttributes, MakeConstructorSig(parameterTypes));
        proxyClass.pFunction = &AddConstructorFunction(module, proxyClass.constrMethodDef);
        return proxyClass;
    }

    // Registers the function of the constructor with token `constrMethodDef` in `module`, so the helpers resolve the
    // function from the constructor token, and returns the function.
    FakeFunction &AddConstructorFunction(FakeModule &module, mdMethodDef constrMethodDef)
    {
        m_functions.emplace_back();
        module.functions[constrMethodDef] = &m_functions.back();
        return m_functions.back();
    }

    // Adds a proxy class with the given name and constructor to the metadata of the module of the displayed type.
    ProxyClass AddProxyClass(mdTypeDef enclosingTypeDef, const WSTRING &name,
                             const std::vector<mdToken> &parameterTypes)
    {
        return AddProxyClass(m_metadataImport, m_module, enclosingTypeDef, name, parameterTypes);
    }

    // Adds the proxy class `Proxy` nested in the type definition `displayedTypeDef` with a public instance constructor
    // that takes `displayedTypeDef`, adds the DebuggerTypeProxyAttribute that names the proxy class to the displayed
    // type and configures the stub to report the constructed proxy value. Returns the proxy class.
    ProxyClass AddNestedProxy(mdTypeDef displayedTypeDef)
    {
        const ProxyClass proxyClass = AddProxyClass(displayedTypeDef, pNestedProxyTypeName, {displayedTypeDef});
        AddTypeProxyAttribute(m_metadataImport, displayedTypeDef, "Proxy");
        UseConstructedValue();
        return proxyClass;
    }

    // Adds the top-level proxy class `Ns.Proxy` with a public instance constructor that takes the given parameter
    // types, adds the DebuggerTypeProxyAttribute that names the proxy class to the type definition `targetTypeDef` and
    // configures the stub to report the constructed proxy value. Returns the proxy class.
    ProxyClass AddTopLevelProxy(mdTypeDef targetTypeDef, const std::vector<mdToken> &parameterTypes)
    {
        const ProxyClass proxyClass = AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, parameterTypes);
        AddTypeProxyAttribute(m_metadataImport, targetTypeDef, "Ns.Proxy");
        UseConstructedValue();
        return proxyClass;
    }

    // Configures the stub to report the value of the fixture as the constructed proxy value.
    void UseConstructedValue()
    {
        GetStub().pConstructedValue = &m_proxyValue;
    }

    // Calls GetDebuggerTypeProxyValue() for the type and the value of the fixture and returns the result of the call.
    // The reported proxy value is released before the call and kept by the fixture.
    HRESULT GetTypeProxyValue()
    {
        m_trProxyValue.Free();
        return TypeProxy::GetDebuggerTypeProxyValue(&m_thread, &m_module, &m_frontValue, m_pDisplayedType,
                                                    m_displayedTypeDef, &m_trProxyValue);
    }

    // Calls GetTypeProxyValue() and checks that the call succeeds and reports the proxy value of the stub.
    void ExpectTypeProxyValue()
    {
        ASSERT_EQ(GetTypeProxyValue(), S_OK);
        EXPECT_EQ(m_trProxyValue.GetPtr(), GetStub().pConstructedValue);
    }

    // Checks the arguments of the CallConstructor() call with the given index: the thread, the constructor, the type
    // arguments of the proxy class, the constructor arguments and the result value output of the helpers.
    void ExpectCallConstructor(size_t callIndex, ICorDebugFunction *pExpectedConstructor,
                               const std::vector<ICorDebugType *> &expectedTypeParams,
                               const std::vector<ICorDebugValue *> &expectedArgs)
    {
        const TypeProxyStub &stub = GetStub();
        ASSERT_GT(stub.callConstructorCalls.size(), callIndex);
        const TypeProxyStub::CallConstructorCall &call = stub.callConstructorCalls.at(callIndex);
        EXPECT_EQ(call.pThread, &m_thread);
        EXPECT_EQ(call.pConstructor, pExpectedConstructor);
        EXPECT_EQ(call.typeParams, expectedTypeParams);
        EXPECT_EQ(call.args, expectedArgs);
        EXPECT_EQ(call.ppEvalResult, m_trProxyValue.GetRef());
    }

  public:

    // The metadata, the assembly metadata and the module of the displayed type.
    FakeMetaDataImport m_metadataImport;
    FakeMetaDataAssemblyImport m_assemblyImport;
    FakeModule m_module;

    // The metadata and the module that hold the proxy class of the cross-module tests.
    FakeMetaDataImport m_proxyMetadataImport;
    FakeModule m_proxyModule;

    // The thread of the stopped debuggee and the eval object that the thread reports.
    FakeThread m_thread;
    FakeEval m_eval;

    // The value that the helpers create as the null System.Object value and the type of that value.
    FakeValue m_nullObjectValue;
    FakeType m_objectType;

    // The displayed value and the proxy value that the stub reports as the constructed proxy value.
    FakeValue m_frontValue;
    FakeValue m_proxyValue;

    // The types of the module of the displayed type, the functions of the proxy constructors and the proxy value of
    // the last call. The containers are std::deque, because the tests keep pointers to the types and to the functions
    // while they create more of them.
    std::deque<TypeGraph> m_types;
    std::deque<FakeFunction> m_functions;
    ToRelease<ICorDebugValue> m_trProxyValue;

    // The type definition of the displayed type and the type of the displayed value.
    mdTypeDef m_displayedTypeDef{mdTypeDefNil};
    FakeType *m_pDisplayedType{nullptr};
};

// -----------------------------------------------------------------------------
// Attribute lookup
// -----------------------------------------------------------------------------

// A type without a DebuggerTypeProxyAttribute has no proxy value, and the helpers neither create the type of
// System.Object nor call a constructor.
TEST_F(TypeProxyLayerTest, TypeWithoutAttributeReportsFailure)
{
    SetUpDisplayedType(pDisplayedTypeName);

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
    EXPECT_TRUE(GetEval().createValueRequests.empty());
}

// The result of the attribute lookup is cached, so a type without the attribute is not checked again on the next
// call.
TEST_F(TypeProxyLayerTest, TypeWithoutAttributeIsCheckedOnce)
{
    SetUpDisplayedType(pDisplayedTypeName);
    ASSERT_EQ(GetTypeProxyValue(), E_FAIL);
    const size_t attributeEnumerations = GetMetaDataImport().requestedEnumBatchSizes.size();

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_EQ(GetMetaDataImport().requestedEnumBatchSizes.size(), attributeEnumerations);
}

// A DebuggerDisplayAttribute is a different attribute, so a type that has only that attribute has no proxy value.
TEST_F(TypeProxyLayerTest, DisplayAttributeIsNotAProxy)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddDisplayAttribute(GetMetaDataImport(), displayedTypeDef, "Display text");

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A type with a DebuggerTypeProxyAttribute has a proxy value: the helpers call the public instance constructor of the
// proxy class that the attribute names, which takes the displayed value as its only argument.
TEST_F(TypeProxyLayerTest, CreatesProxyValueOfTypeWithAttribute)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const ProxyClass proxyClass = AddNestedProxy(displayedTypeDef);

    ExpectTypeProxyValue();
    ASSERT_EQ(GetStub().callConstructorCalls.size(), 1U);
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
    // The proxy class is nested in the displayed type, so the helpers resolve the function of the proxy constructor in
    // the module of the displayed type.
    const std::vector<mdMethodDef> expectedTokens{proxyClass.constrMethodDef};
    EXPECT_EQ(GetModule().requestedFunctionTokens, expectedTokens);
}

// The proxy constructor of a checked type is cached, so the next call resolves the cached constructor without looking
// up the attribute and the proxy class again.
TEST_F(TypeProxyLayerTest, SecondCallUsesCachedProxyConstructor)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const ProxyClass proxyClass = AddNestedProxy(displayedTypeDef);
    ASSERT_EQ(GetTypeProxyValue(), S_OK);
    const size_t attributeEnumerations = GetMetaDataImport().requestedEnumBatchSizes.size();
    const size_t customAttributeReads = GetMetaDataImport().requestedCustomAttributes.size();

    ExpectTypeProxyValue();
    EXPECT_EQ(GetMetaDataImport().requestedEnumBatchSizes.size(), attributeEnumerations);
    EXPECT_EQ(GetMetaDataImport().requestedCustomAttributes.size(), customAttributeReads);
    ASSERT_EQ(GetStub().callConstructorCalls.size(), 2U);
    ExpectCallConstructor(1, proxyClass.pFunction, {}, {&m_frontValue});
    const std::vector<mdMethodDef> expectedTokens{proxyClass.constrMethodDef, proxyClass.constrMethodDef};
    EXPECT_EQ(GetModule().requestedFunctionTokens, expectedTokens);
}

// The module that holds the proxy class is kept by the cache of the proxy modules, so the module stays referenced
// until the cache entries are dropped.
TEST_F(TypeProxyLayerTest, CachedProxyModuleIsKeptReferenced)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddNestedProxy(displayedTypeDef);
    ASSERT_EQ(GetModule().m_refCount, 1U);

    ASSERT_EQ(GetTypeProxyValue(), S_OK);
    EXPECT_EQ(GetModule().m_refCount, 2U);

    TypeProxy::Cleanup();
    EXPECT_EQ(GetModule().m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// Base types of the displayed type
// -----------------------------------------------------------------------------

// The attribute lookup walks the base types, so a type without the attribute of its own uses the proxy class that the
// attribute of its base type names.
TEST_F(TypeProxyLayerTest, AttributeOfBaseTypeIsUsed)
{
    const mdTypeDef baseTypeDef = GetMetaDataImport().AddTypeDef(pBaseTypeName);
    const mdTypeDef derivedTypeDef = SetUpDisplayedType(pDerivedTypeName);
    SetUpBaseType(derivedTypeDef, baseTypeDef);
    const ProxyClass proxyClass = AddTopLevelProxy(baseTypeDef, {baseTypeDef});

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// The attribute lookup walks the whole base type chain, so the attribute of the root of the chain applies to the types
// below it.
TEST_F(TypeProxyLayerTest, AttributeOfRootTypeIsUsed)
{
    const mdTypeDef rootTypeDef = GetMetaDataImport().AddTypeDef(pRootTypeName);
    const mdTypeDef baseTypeDef = GetMetaDataImport().AddTypeDef(pBaseTypeName);
    const mdTypeDef derivedTypeDef = SetUpDisplayedType(pDerivedTypeName);
    SetUpBaseType(derivedTypeDef, baseTypeDef);
    SetUpBaseType(baseTypeDef, rootTypeDef);
    const ProxyClass proxyClass = AddTopLevelProxy(rootTypeDef, {rootTypeDef});

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// The constructor of the proxy class takes the type that declares the attribute, so the constructor of the type that
// inherits the attribute is not used.
TEST_F(TypeProxyLayerTest, ProxyConstructorTakesTheAttributeTargetType)
{
    const mdTypeDef baseTypeDef = GetMetaDataImport().AddTypeDef(pBaseTypeName);
    const mdTypeDef derivedTypeDef = SetUpDisplayedType(pDerivedTypeName);
    SetUpBaseType(derivedTypeDef, baseTypeDef);
    AddTopLevelProxy(baseTypeDef, {derivedTypeDef});

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// The base type chain without an attribute ends the lookup, so a type whose base type chain has no attribute has no
// proxy value.
TEST_F(TypeProxyLayerTest, BaseTypeChainWithoutAttributeReportsFailure)
{
    const mdTypeDef baseTypeDef = GetMetaDataImport().AddTypeDef(pBaseTypeName);
    const mdTypeDef derivedTypeDef = SetUpDisplayedType(pDerivedTypeName);
    SetUpBaseType(derivedTypeDef, baseTypeDef);

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A failed query of the base type ends the attribute lookup, so a type whose base type cannot be read has no proxy
// value, even when the base type has an attribute.
TEST_F(TypeProxyLayerTest, BaseTypeLookupFailureReportsFailure)
{
    const mdTypeDef baseTypeDef = GetMetaDataImport().AddTypeDef(pBaseTypeName);
    const mdTypeDef derivedTypeDef = SetUpDisplayedType(pDerivedTypeName);
    SetUpBaseType(derivedTypeDef, baseTypeDef);
    AddTopLevelProxy(baseTypeDef, {baseTypeDef});
    GetDisplayedType().getBaseResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// The attribute of the type itself takes precedence over the attribute of its base type.
TEST_F(TypeProxyLayerTest, AttributeOfTypeTakesPrecedenceOverBaseType)
{
    const mdTypeDef baseTypeDef = GetMetaDataImport().AddTypeDef(pBaseTypeName);
    const mdTypeDef derivedTypeDef = SetUpDisplayedType(pDerivedTypeName);
    SetUpBaseType(derivedTypeDef, baseTypeDef);
    const ProxyClass baseProxyClass = AddTopLevelProxy(baseTypeDef, {baseTypeDef});
    const ProxyClass derivedProxyClass = AddNestedProxy(derivedTypeDef);

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, derivedProxyClass.pFunction, {}, {&m_frontValue});
    EXPECT_NE(baseProxyClass.pFunction, derivedProxyClass.pFunction);
}

// -----------------------------------------------------------------------------
// Assembly level attribute
// -----------------------------------------------------------------------------

// An assembly level DebuggerTypeProxyAttribute applies to the type that its `TargetTypeName` argument names.
TEST_F(TypeProxyLayerTest, AssemblyAttributeWithTargetTypeNameApplies)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const ProxyClass proxyClass = AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeDef});
    AddAssemblyTypeProxyAttribute(GetMetaDataImport(), GetAssemblyImport(), "Ns.Proxy", targetTypeNameArgument,
                                  SERIALIZATION_TYPE_STRING, "Ns.Display");
    UseConstructedValue();

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// An assembly level DebuggerTypeProxyAttribute applies to the type that its `Target` argument names, which the
// metadata of the attribute stores with the serialization type of a type.
TEST_F(TypeProxyLayerTest, AssemblyAttributeWithTargetApplies)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const ProxyClass proxyClass = AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeDef});
    AddAssemblyTypeProxyAttribute(GetMetaDataImport(), GetAssemblyImport(), "Ns.Proxy", targetArgument,
                                  SERIALIZATION_TYPE_TYPE, "Ns.Display");
    UseConstructedValue();

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// An assembly level DebuggerTypeProxyAttribute that targets another type does not apply to the displayed type.
TEST_F(TypeProxyLayerTest, AssemblyAttributeOfOtherTypeIsIgnored)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeDef});
    AddAssemblyTypeProxyAttribute(GetMetaDataImport(), GetAssemblyImport(), "Ns.Proxy", targetArgument,
                                  SERIALIZATION_TYPE_TYPE, "Ns.Other");
    UseConstructedValue();

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// The assembly level attribute lookup walks the base types as well, so an attribute that targets the base type of
// the displayed type applies to it.
TEST_F(TypeProxyLayerTest, AssemblyAttributeOfBaseTypeIsUsed)
{
    const mdTypeDef baseTypeDef = GetMetaDataImport().AddTypeDef(pBaseTypeName);
    const mdTypeDef derivedTypeDef = SetUpDisplayedType(pDerivedTypeName);
    SetUpBaseType(derivedTypeDef, baseTypeDef);
    const ProxyClass proxyClass = AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {baseTypeDef});
    AddAssemblyTypeProxyAttribute(GetMetaDataImport(), GetAssemblyImport(), "Ns.Proxy", targetTypeNameArgument,
                                  SERIALIZATION_TYPE_STRING, "Ns.Base");
    UseConstructedValue();

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// The DebuggerTypeProxyAttribute of the type takes precedence over the assembly level attribute that targets the type.
TEST_F(TypeProxyLayerTest, TypeAttributeTakesPrecedenceOverAssemblyAttribute)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const ProxyClass proxyClass = AddNestedProxy(displayedTypeDef);
    AddAssemblyTypeProxyAttribute(GetMetaDataImport(), GetAssemblyImport(), "Ns.Proxy", targetArgument,
                                  SERIALIZATION_TYPE_TYPE, "Ns.Display");

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// A module without assembly metadata has no assembly level attribute.
TEST_F(TypeProxyLayerTest, ModuleWithoutAssemblyMetadataHasNoAssemblyAttribute)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeDef});
    AddAssemblyTypeProxyAttribute(GetMetaDataImport(), GetAssemblyImport(), "Ns.Proxy", targetArgument,
                                  SERIALIZATION_TYPE_TYPE, "Ns.Display");
    UseConstructedValue();
    GetModule().pMetaDataAssemblyImport = nullptr;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A failed lookup of the assembly of the metadata scope hides the assembly level attributes, so the type has no proxy
// value.
TEST_F(TypeProxyLayerTest, AssemblyScopeFailureReportsNoAssemblyAttribute)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeDef});
    AddAssemblyTypeProxyAttribute(GetMetaDataImport(), GetAssemblyImport(), "Ns.Proxy", targetArgument,
                                  SERIALIZATION_TYPE_TYPE, "Ns.Display");
    UseConstructedValue();
    GetAssemblyImport().getAssemblyFromScopeResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// -----------------------------------------------------------------------------
// Proxy type name
// -----------------------------------------------------------------------------

// The proxy type name is trimmed, so the spaces around the name of the attribute do not change the proxy class that
// the attribute refers to.
TEST_F(TypeProxyLayerTest, ProxyTypeNameIsTrimmed)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const ProxyClass proxyClass = AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "  Ns.Proxy \t");
    UseConstructedValue();

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// The parts of a proxy type name are separated by '+', so a proxy class nested in a top-level type is resolved by the
// metadata name of the nested class.
TEST_F(TypeProxyLayerTest, ProxyTypeNameOfNestedType)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const mdTypeDef outerTypeDef = GetMetaDataImport().AddTypeDef(W("Ns.Outer"));
    const ProxyClass proxyClass = AddProxyClass(outerTypeDef, pNestedProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Outer+Proxy");
    UseConstructedValue();

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// A proxy type name that the metadata of the module does not declare yields no proxy value.
TEST_F(TypeProxyLayerTest, UnknownProxyTypeReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Missing");
    UseConstructedValue();

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A simple proxy type name is the name of a class nested in the type with the attribute, so a class of that name that
// the type does not declare yields no proxy value, even when the module declares a top-level class of the same name.
TEST_F(TypeProxyLayerTest, UnknownNestedProxyTypeReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Proxy");
    UseConstructedValue();

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A proxy type name with a part that the metadata of the module does not declare yields no proxy value.
TEST_F(TypeProxyLayerTest, UnknownNestedPartOfProxyTypeReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const mdTypeDef outerTypeDef = GetMetaDataImport().AddTypeDef(W("Ns.Outer"));
    AddProxyClass(outerTypeDef, pNestedProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Outer+Missing");
    UseConstructedValue();

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A proxy type name that is only whitespace yields no proxy value.
TEST_F(TypeProxyLayerTest, WhitespaceProxyTypeNameReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "   ");

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// An empty proxy type name in the attribute yields no proxy value.
TEST_F(TypeProxyLayerTest, EmptyProxyTypeNameAttributeReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "");

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A proxy type name without a type part names no proxy class, so the type has no proxy value.
TEST_F(TypeProxyLayerTest, ProxyTypeNameWithoutTypePartReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, ",");
    UseConstructedValue();

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A failed proxy lookup does not keep the type checked, so the type is checked again on the next call and uses the
// proxy class once the metadata of the module provides it.
TEST_F(TypeProxyLayerTest, FailedProxyLookupIsCheckedAgain)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy");
    UseConstructedValue();
    ASSERT_EQ(GetTypeProxyValue(), E_FAIL);

    const ProxyClass proxyClass = AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeDef});
    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// -----------------------------------------------------------------------------
// Proxy constructor
// -----------------------------------------------------------------------------

// The constructor of the proxy class may take an interface of the displayed type instead of the type itself.
TEST_F(TypeProxyLayerTest, ProxyConstructorTakesInterfaceOfDisplayedType)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const mdTypeRef interfaceTypeRef = GetMetaDataImport().AddTypeRef(pInterfaceTypeName);
    GetMetaDataImport().AddInterfaceImpl(displayedTypeDef, interfaceTypeRef);
    const ProxyClass proxyClass = AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {interfaceTypeRef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy");
    UseConstructedValue();

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// A failed query of the properties of an interface implementation is skipped, so the displayed type itself still
// matches the proxy constructor.
TEST_F(TypeProxyLayerTest, FailedInterfaceImplQueryIsSkipped)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const mdTypeRef interfaceTypeRef = GetMetaDataImport().AddTypeRef(pInterfaceTypeName);
    GetMetaDataImport().AddInterfaceImpl(displayedTypeDef, interfaceTypeRef);
    const ProxyClass proxyClass = AddNestedProxy(displayedTypeDef);
    GetMetaDataImport().getInterfaceImplPropsResult = E_FAIL;

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// A failed query of the metadata name of an interface implementation is skipped, so the displayed type itself still
// matches the proxy constructor.
TEST_F(TypeProxyLayerTest, FailedInterfaceTypeNameQueryIsSkipped)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    GetMetaDataImport().AddInterfaceImpl(displayedTypeDef, missingTypeRefToken);
    const ProxyClass proxyClass = AddNestedProxy(displayedTypeDef);

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// The constructor of the proxy class may take an interface of the type that declares the attribute, so an interface
// of the base type is a candidate argument when the attribute is declared by the base type.
TEST_F(TypeProxyLayerTest, ProxyConstructorTakesInterfaceOfBaseType)
{
    const mdTypeDef baseTypeDef = GetMetaDataImport().AddTypeDef(pBaseTypeName);
    const mdTypeDef derivedTypeDef = SetUpDisplayedType(pDerivedTypeName);
    SetUpBaseType(derivedTypeDef, baseTypeDef);
    const mdTypeRef interfaceTypeRef = GetMetaDataImport().AddTypeRef(pInterfaceTypeName);
    GetMetaDataImport().AddInterfaceImpl(baseTypeDef, interfaceTypeRef);
    const ProxyClass proxyClass = AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {interfaceTypeRef});
    AddTypeProxyAttribute(GetMetaDataImport(), baseTypeDef, "Ns.Proxy");
    UseConstructedValue();

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// The name of a generic interface of the displayed type is read from its type specification, so the constructor that
// takes the generic interface of the displayed type is the proxy constructor.
TEST_F(TypeProxyLayerTest, ProxyConstructorTakesGenericInterfaceOfDisplayedType)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const mdTypeRef interfaceTypeRef = GetMetaDataImport().AddTypeRef(pGenericInterfaceTypeName);
    const mdTypeSpec interfaceTypeSpec = GetMetaDataImport().AddTypeSpec(MakeGenericInstSig(interfaceTypeRef, 1));
    GetMetaDataImport().AddInterfaceImpl(displayedTypeDef, interfaceTypeSpec);
    const ProxyClass proxyClass = AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {interfaceTypeSpec});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy");
    UseConstructedValue();

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// A constructor that takes a type other than the displayed type or one of its interfaces is not the proxy constructor.
TEST_F(TypeProxyLayerTest, ProxyConstructorOfOtherParameterTypeIsNotUsed)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const mdTypeDef argumentTypeDef = GetMetaDataImport().AddTypeDef(pArgumentTypeName);
    AddTopLevelProxy(displayedTypeDef, {argumentTypeDef});

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A constructor that takes a type of the same simple name as the displayed type, but declared in another scope, is
// not the proxy constructor.
TEST_F(TypeProxyLayerTest, ProxyConstructorOfOtherTypeScopeIsNotUsed)
{
    const mdTypeDef outerTypeDef = GetMetaDataImport().AddTypeDef(W("Ns.Outer"));
    const mdTypeDef nestedTypeDef = GetMetaDataImport().AddNestedTypeDef(W("Inner"), outerTypeDef);
    SetUpDisplayedType(nestedTypeDef);
    const mdTypeDef topLevelTypeDef = GetMetaDataImport().AddTypeDef(W("Ns.Inner"));
    AddTopLevelProxy(nestedTypeDef, {topLevelTypeDef});

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A proxy constructor takes exactly one argument, so a constructor without arguments and a constructor with two
// arguments are not proxy constructors.
TEST_F(TypeProxyLayerTest, ProxyConstructorWithOtherParameterCountIsNotUsed)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy");
    UseConstructedValue();
    ASSERT_EQ(GetTypeProxyValue(), E_FAIL);

    const mdTypeDef otherDisplayedTypeDef = SetUpDisplayedType(W("Ns.OtherDisplay"));
    AddProxyClass(mdTypeDefNil, W("Ns.OtherProxy"), {otherDisplayedTypeDef, otherDisplayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), otherDisplayedTypeDef, "Ns.OtherProxy");

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A proxy constructor must be a public instance constructor with the runtime special name of a constructor, so a
// constructor with other attributes is not used.
TEST_F(TypeProxyLayerTest, ProxyConstructorWithOtherAttributesIsNotUsed)
{
    const std::vector<DWORD> invalidAttributes{
        static_cast<DWORD>(mdPrivate | mdHideBySig | mdSpecialName | mdRTSpecialName), // Not public.
        static_cast<DWORD>(mdFamily | mdHideBySig | mdSpecialName | mdRTSpecialName),  // Family access.
        static_cast<DWORD>(publicConstructorAttributes | mdStatic),                    // Static.
        static_cast<DWORD>(mdPublic | mdHideBySig | mdSpecialName),                    // Not a runtime special name.
    };

    for (size_t i = 0; i < invalidAttributes.size(); ++i)
    {
        const std::string suffix = std::to_string(i);
        const mdTypeDef displayedTypeDef = SetUpDisplayedType(ToUtf16("Ns.Display" + suffix));
        const WSTRING proxyTypeName = ToUtf16("Ns.Proxy" + suffix);
        const mdTypeDef proxyTypeDef = GetMetaDataImport().AddTypeDef(proxyTypeName);
        GetMetaDataImport().AddMethodDef(proxyTypeDef, pConstructorName, invalidAttributes.at(i),
                                         MakeConstructorSig({displayedTypeDef}));
        AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, ToUtf8(proxyTypeName.c_str()));

        EXPECT_EQ(GetTypeProxyValue(), E_FAIL) << "proxy class: " << ToUtf8(proxyTypeName.c_str());
    }

    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// -----------------------------------------------------------------------------
// Type arguments of the proxy class
// -----------------------------------------------------------------------------

// The type arguments of the proxy class are the type arguments of the displayed type, which follow the type
// arguments of the enclosing classes of the proxy class. The enclosing classes get System.Object, which the helpers
// create through the eval object of the thread.
TEST_F(TypeProxyLayerTest, GenericProxyReceivesDisplayedTypeArguments)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pGenericDisplayedTypeName);
    const mdTypeDef argumentTypeDef = GetMetaDataImport().AddTypeDef(pArgumentTypeName);
    GetDisplayedType().typeParameters.push_back(&GetType(argumentTypeDef));
    const ProxyClass proxyClass = AddProxyClass(displayedTypeDef, pNestedGenericProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Box`1+Proxy`1");
    UseConstructedValue();

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {&m_objectType, &GetType(argumentTypeDef)}, {&m_frontValue});

    // The helpers create the null System.Object value through the eval object of the thread and read its exact type.
    ASSERT_EQ(GetEval().createValueRequests.size(), 1U);
    EXPECT_EQ(GetEval().createValueRequests.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(GetEval().createValueRequests.at(0).pElementClass, nullptr);
}

// A proxy class that is not nested in the generic displayed type receives the type arguments of the displayed type,
// and the classes that enclose the proxy class have no type parameters, so the helpers do not create the System.Object
// value through the eval object.
TEST_F(TypeProxyLayerTest, TopLevelProxyReceivesDisplayedTypeArguments)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pGenericDisplayedTypeName);
    const mdTypeDef argumentTypeDef = GetMetaDataImport().AddTypeDef(pArgumentTypeName);
    GetDisplayedType().typeParameters.push_back(&GetType(argumentTypeDef));
    const ProxyClass proxyClass = AddTopLevelProxy(displayedTypeDef, {displayedTypeDef});

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {&GetType(argumentTypeDef)}, {&m_frontValue});
    EXPECT_TRUE(GetEval().createValueRequests.empty());
}

// Every generic parameter of the enclosing classes of the proxy class gets a System.Object type argument, so the
// type arguments of the displayed type follow the type arguments of the whole enclosing type chain.
TEST_F(TypeProxyLayerTest, EnclosingTypeParametersAreFilledWithObject)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const mdTypeDef outerTypeDef = GetMetaDataImport().AddTypeDef(pOuterTypeName);
    const mdTypeDef middleTypeDef = GetMetaDataImport().AddNestedTypeDef(pMiddleTypeName, outerTypeDef);
    const ProxyClass proxyClass = AddProxyClass(middleTypeDef, pNestedGenericProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Outer`1+Middle`2+Proxy`1");
    UseConstructedValue();

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {&m_objectType, &m_objectType, &m_objectType}, {&m_frontValue});
    // The System.Object type is created once for all the type parameters of the enclosing classes.
    EXPECT_EQ(GetEval().createValueRequests.size(), 1U);
}

// A failed count query of the type parameter enumeration only skips the reservation of the type arguments, so the
// type arguments of the displayed type are still passed to the proxy constructor.
TEST_F(TypeProxyLayerTest, FailedTypeParameterCountStillPassesTypeArguments)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pGenericDisplayedTypeName);
    const mdTypeDef argumentTypeDef = GetMetaDataImport().AddTypeDef(pArgumentTypeName);
    FakeType &displayedType = GetDisplayedType();
    displayedType.typeParameters.push_back(&GetType(argumentTypeDef));
    displayedType.typeEnum.getCountResult = E_FAIL;
    const ProxyClass proxyClass = AddProxyClass(displayedTypeDef, pNestedGenericProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Box`1+Proxy`1");
    UseConstructedValue();

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {&m_objectType, &GetType(argumentTypeDef)}, {&m_frontValue});
}

// A type whose type parameters cannot be enumerated still gets the proxy value: the type arguments of the enclosing
// classes of the proxy class are passed, and no type argument of the displayed type is added.
TEST_F(TypeProxyLayerTest, FailedTypeParameterEnumerationStillCreatesProxyValue)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pGenericDisplayedTypeName);
    const mdTypeDef argumentTypeDef = GetMetaDataImport().AddTypeDef(pArgumentTypeName);
    FakeType &displayedType = GetDisplayedType();
    displayedType.typeParameters.push_back(&GetType(argumentTypeDef));
    displayedType.enumerateTypeParametersResult = E_FAIL;
    const ProxyClass proxyClass = AddProxyClass(displayedTypeDef, pNestedGenericProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Box`1+Proxy`1");
    UseConstructedValue();

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {&m_objectType}, {&m_frontValue});
}

// The type arguments of the enclosing classes of the proxy class require the System.Object type of the thread, so a
// thread that cannot create an eval object fails the proxy value creation.
TEST_F(TypeProxyLayerTest, FailedCreateEvalReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pGenericDisplayedTypeName);
    const mdTypeDef argumentTypeDef = GetMetaDataImport().AddTypeDef(pArgumentTypeName);
    GetDisplayedType().typeParameters.push_back(&GetType(argumentTypeDef));
    AddProxyClass(displayedTypeDef, pNestedGenericProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Box`1+Proxy`1");
    UseConstructedValue();
    GetThread().createEvalResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// The System.Object type is read from the value that the eval object creates, so a failed value creation fails the
// proxy value creation.
TEST_F(TypeProxyLayerTest, FailedSystemObjectValueCreationReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pGenericDisplayedTypeName);
    const mdTypeDef argumentTypeDef = GetMetaDataImport().AddTypeDef(pArgumentTypeName);
    GetDisplayedType().typeParameters.push_back(&GetType(argumentTypeDef));
    AddProxyClass(displayedTypeDef, pNestedGenericProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Box`1+Proxy`1");
    UseConstructedValue();
    GetEval().createValueResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// The System.Object type is the exact type of the null System.Object value, so a failed exact type query fails the
// proxy value creation.
TEST_F(TypeProxyLayerTest, FailedSystemObjectTypeQueryReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pGenericDisplayedTypeName);
    const mdTypeDef argumentTypeDef = GetMetaDataImport().AddTypeDef(pArgumentTypeName);
    GetDisplayedType().typeParameters.push_back(&GetType(argumentTypeDef));
    AddProxyClass(displayedTypeDef, pNestedGenericProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Box`1+Proxy`1");
    UseConstructedValue();
    m_nullObjectValue.value2.getExactTypeResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// The System.Object type is read through the ICorDebugValue2 interface of the null System.Object value, so a value
// without that interface fails the proxy value creation.
TEST_F(TypeProxyLayerTest, MissingSystemObjectValueInterfaceReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pGenericDisplayedTypeName);
    const mdTypeDef argumentTypeDef = GetMetaDataImport().AddTypeDef(pArgumentTypeName);
    GetDisplayedType().typeParameters.push_back(&GetType(argumentTypeDef));
    AddProxyClass(displayedTypeDef, pNestedGenericProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Box`1+Proxy`1");
    UseConstructedValue();
    m_nullObjectValue.supportValue2 = false;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// -----------------------------------------------------------------------------
// Constructor call
// -----------------------------------------------------------------------------

// A failed constructor call fails the proxy value creation, and the type is not left checked, so the next call
// retries the constructor call.
TEST_F(TypeProxyLayerTest, FailedConstructorCallReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const ProxyClass proxyClass = AddNestedProxy(displayedTypeDef);
    GetStub().callConstructorResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    ASSERT_EQ(GetStub().callConstructorCalls.size(), 1U);
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});

    GetStub().callConstructorResult = S_OK;
    ExpectTypeProxyValue();
    ASSERT_EQ(GetStub().callConstructorCalls.size(), 2U);
    ExpectCallConstructor(1, proxyClass.pFunction, {}, {&m_frontValue});
}

// -----------------------------------------------------------------------------
// Proxy class of another module
// -----------------------------------------------------------------------------

// A proxy type name that is qualified by an assembly name resolves the module of the assembly by the file name of
// the module, and the constructor of the proxy class is resolved in the metadata of that module.
TEST_F(TypeProxyLayerTest, AssemblyQualifiedProxyTypeIsResolvedInItsModule)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    // The proxy class of the other module refers to the displayed type by a type reference of its own metadata.
    const mdTypeRef displayedTypeRef = GetProxyMetaDataImport().AddTypeRef(pDisplayedTypeName);
    const ProxyClass proxyClass = AddProxyClass(GetProxyMetaDataImport(), GetProxyModule(), mdTypeDefNil,
                                                pTopLevelProxyTypeName, {displayedTypeRef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy, Proxy");
    UseConstructedValue();
    GetStub().modules = {&m_module, &m_proxyModule};

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
    ASSERT_EQ(GetStub().forEachModuleCalls.size(), 1U);
    EXPECT_EQ(GetStub().forEachModuleCalls.at(0).pThread, &m_thread);
    // The walk stops at the module that matches the assembly name, so only the modules before it are offered.
    EXPECT_EQ(GetStub().forEachModuleCalls.at(0).callbackCalls, 2U);
    const std::vector<mdMethodDef> expectedTokens{proxyClass.constrMethodDef};
    EXPECT_EQ(GetProxyModule().requestedFunctionTokens, expectedTokens);
    EXPECT_TRUE(GetModule().requestedFunctionTokens.empty());
}

// A proxy type name that is qualified by the assembly name of the module of the attribute resolves the proxy class in
// that module; the module walk matches the module of the attribute itself.
TEST_F(TypeProxyLayerTest, AssemblyQualifiedProxyTypeOfAttributeModule)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const ProxyClass proxyClass = AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy, Display");
    UseConstructedValue();
    GetStub().modules = {&m_module};

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
    ASSERT_EQ(GetStub().forEachModuleCalls.size(), 1U);
    EXPECT_EQ(GetStub().forEachModuleCalls.at(0).callbackCalls, 1U);
}

// The properties of a full assembly name follow the assembly name, so a proxy type name that is qualified by a full
// assembly name resolves the proxy class in the module of that assembly.
TEST_F(TypeProxyLayerTest, FullAssemblyNameWithPropertiesIsResolvedInItsModule)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const mdTypeRef displayedTypeRef = GetProxyMetaDataImport().AddTypeRef(pDisplayedTypeName);
    const ProxyClass proxyClass = AddProxyClass(GetProxyMetaDataImport(), GetProxyModule(), mdTypeDefNil,
                                                pTopLevelProxyTypeName, {displayedTypeRef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef,
                          "Ns.Proxy, Proxy, Version=1.0.0.0, Culture=neutral, PublicKeyToken=null");
    UseConstructedValue();
    GetStub().modules = {&m_module, &m_proxyModule};

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
    ASSERT_EQ(GetStub().forEachModuleCalls.size(), 1U);
    // The walk stops at the module that matches the assembly name, so only the modules before it are offered.
    EXPECT_EQ(GetStub().forEachModuleCalls.at(0).callbackCalls, 2U);
}

// The constructor of the proxy class of another module may take an interface of the displayed type: the candidate
// argument names are read from the metadata of the module of the attribute, and the signature of the constructor is
// read from the metadata of the module of the proxy class.
TEST_F(TypeProxyLayerTest, CrossModuleProxyConstructorTakesInterface)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const mdTypeRef interfaceTypeRef = GetMetaDataImport().AddTypeRef(pInterfaceTypeName);
    GetMetaDataImport().AddInterfaceImpl(displayedTypeDef, interfaceTypeRef);
    const mdTypeRef proxyInterfaceTypeRef = GetProxyMetaDataImport().AddTypeRef(pInterfaceTypeName);
    const ProxyClass proxyClass = AddProxyClass(GetProxyMetaDataImport(), GetProxyModule(), mdTypeDefNil,
                                                pTopLevelProxyTypeName, {proxyInterfaceTypeRef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy, Proxy");
    UseConstructedValue();
    GetStub().modules = {&m_module, &m_proxyModule};

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// A proxy type name that is qualified by an assembly name is resolved in the module of that assembly only, so a type
// that the metadata of that module does not declare yields no proxy value, even when the module of the attribute
// declares a type of the same name.
TEST_F(TypeProxyLayerTest, AssemblyQualifiedProxyTypeMissingInItsModuleReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy, Proxy");
    UseConstructedValue();
    GetStub().modules = {&m_module, &m_proxyModule};

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
    ASSERT_EQ(GetStub().forEachModuleCalls.size(), 1U);
    // The walk stops at the module that matches the assembly name.
    EXPECT_EQ(GetStub().forEachModuleCalls.at(0).callbackCalls, 2U);
}

// The module that holds the proxy class is cached, so the next call resolves the constructor of the proxy class
// without walking the modules of the application domain again.
TEST_F(TypeProxyLayerTest, CrossModuleProxyIsCached)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const mdTypeRef displayedTypeRef = GetProxyMetaDataImport().AddTypeRef(pDisplayedTypeName);
    const ProxyClass proxyClass = AddProxyClass(GetProxyMetaDataImport(), GetProxyModule(), mdTypeDefNil,
                                                pTopLevelProxyTypeName, {displayedTypeRef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy, Proxy");
    UseConstructedValue();
    GetStub().modules = {&m_module, &m_proxyModule};
    ASSERT_EQ(GetTypeProxyValue(), S_OK);
    // The cache of the proxy modules keeps the module of the proxy class referenced.
    EXPECT_EQ(GetModule().m_refCount, 1U);
    EXPECT_EQ(GetProxyModule().m_refCount, 2U);

    ExpectTypeProxyValue();
    EXPECT_EQ(GetProxyModule().m_refCount, 2U);
    ASSERT_EQ(GetStub().forEachModuleCalls.size(), 1U);
    ASSERT_EQ(GetStub().callConstructorCalls.size(), 2U);
    ExpectCallConstructor(1, proxyClass.pFunction, {}, {&m_frontValue});
}

// The cache of the proxy modules takes a single reference to the module that holds the proxy classes, so a second
// proxy class of the same module does not add a reference to the module.
TEST_F(TypeProxyLayerTest, ProxyModuleIsCachedOnce)
{
    const mdTypeDef firstTypeDef = SetUpDisplayedType(W("Ns.Display0"));
    const mdTypeRef firstDisplayedTypeRef = GetProxyMetaDataImport().AddTypeRef(W("Ns.Display0"));
    AddProxyClass(GetProxyMetaDataImport(), GetProxyModule(), mdTypeDefNil, W("Ns.Proxy0"), {firstDisplayedTypeRef});
    AddTypeProxyAttribute(GetMetaDataImport(), firstTypeDef, "Ns.Proxy0, Proxy");
    UseConstructedValue();
    GetStub().modules = {&m_module, &m_proxyModule};
    ASSERT_EQ(GetTypeProxyValue(), S_OK);
    ASSERT_EQ(GetProxyModule().m_refCount, 2U);

    const mdTypeDef secondTypeDef = SetUpDisplayedType(W("Ns.Display1"));
    const mdTypeRef secondDisplayedTypeRef = GetProxyMetaDataImport().AddTypeRef(W("Ns.Display1"));
    const ProxyClass secondProxyClass = AddProxyClass(GetProxyMetaDataImport(), GetProxyModule(), mdTypeDefNil,
                                                      W("Ns.Proxy1"), {secondDisplayedTypeRef});
    AddTypeProxyAttribute(GetMetaDataImport(), secondTypeDef, "Ns.Proxy1, Proxy");

    ExpectTypeProxyValue();
    ExpectCallConstructor(1, secondProxyClass.pFunction, {}, {&m_frontValue});
    EXPECT_EQ(GetProxyModule().m_refCount, 2U);
    // The proxy class is cached per type definition, so the modules are walked again for the second type.
    EXPECT_EQ(GetStub().forEachModuleCalls.size(), 2U);
}

// A type whose proxy class module has been unloaded has no proxy value, and the attribute of the type is not looked
// up again, since the type stays in the cache of the checked types.
TEST_F(TypeProxyLayerTest, UnloadedProxyModuleReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const mdTypeRef displayedTypeRef = GetProxyMetaDataImport().AddTypeRef(pDisplayedTypeName);
    AddProxyClass(GetProxyMetaDataImport(), GetProxyModule(), mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeRef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy, Proxy");
    UseConstructedValue();
    GetStub().modules = {&m_module, &m_proxyModule};
    ASSERT_EQ(GetTypeProxyValue(), S_OK);
    ASSERT_EQ(TypeProxy::ManagedCallbackUnloadModule(&m_proxyModule), S_OK);
    EXPECT_EQ(GetProxyModule().m_refCount, 1U);
    const size_t attributeEnumerations = GetMetaDataImport().requestedEnumBatchSizes.size();

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_EQ(GetMetaDataImport().requestedEnumBatchSizes.size(), attributeEnumerations);
}

// A proxy type name whose assembly has no loaded module is looked up in the module of the attribute, so a type that
// the metadata of that module does not declare yields no proxy value.
TEST_F(TypeProxyLayerTest, UnknownAssemblyNameReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy, Other");
    UseConstructedValue();
    GetStub().modules = {&m_module};

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
    ASSERT_EQ(GetStub().forEachModuleCalls.size(), 1U);
    EXPECT_EQ(GetStub().forEachModuleCalls.at(0).callbackCalls, 1U);
}

// An assembly name that is empty after the comma does not name an assembly, so the proxy class is resolved in the
// module of the attribute and no module walk runs.
TEST_F(TypeProxyLayerTest, EmptyAssemblyNameIsIgnored)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const ProxyClass proxyClass = AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy, ");
    UseConstructedValue();

    ExpectTypeProxyValue();
    EXPECT_TRUE(GetStub().forEachModuleCalls.empty());
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// The named properties of a full assembly name do not name an assembly, so a proxy type name that is qualified by
// the properties of the assembly resolves the proxy class in the module of the attribute, and no module walk runs.
TEST_F(TypeProxyLayerTest, AssemblyNamePropertiesAreNotAnAssemblyName)
{
    const std::vector<std::string> nameSuffixes{"Version=1.0.0.0, Culture=neutral", "Culture=neutral",
                                                "PublicKeyToken=null"};
    UseConstructedValue();
    GetStub().modules = {&m_proxyModule};

    for (size_t i = 0; i < nameSuffixes.size(); ++i)
    {
        const std::string suffix = std::to_string(i);
        const mdTypeDef displayedTypeDef = SetUpDisplayedType(ToUtf16("Ns.Display" + suffix));
        const WSTRING proxyTypeName = ToUtf16("Ns.Proxy" + suffix);
        const ProxyClass proxyClass = AddProxyClass(mdTypeDefNil, proxyTypeName, {displayedTypeDef});
        AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef,
                              ToUtf8(proxyTypeName.c_str()) + ", " + nameSuffixes.at(i));

        ExpectTypeProxyValue();
        EXPECT_TRUE(GetStub().forEachModuleCalls.empty());
        ExpectCallConstructor(i, proxyClass.pFunction, {}, {&m_frontValue});
    }
}

// A module without a readable name and a module of another assembly are skipped in the module walk, so the proxy
// class of the following module is found.
TEST_F(TypeProxyLayerTest, ModulesWithoutAssemblyNameAreSkipped)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const mdTypeRef displayedTypeRef = GetProxyMetaDataImport().AddTypeRef(pDisplayedTypeName);
    const ProxyClass proxyClass = AddProxyClass(GetProxyMetaDataImport(), GetProxyModule(), mdTypeDefNil,
                                                pTopLevelProxyTypeName, {displayedTypeRef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy, Proxy");
    UseConstructedValue();

    FakeModule unnamedModule;
    FakeModule failedNameModule;
    failedNameModule.getNameResult = E_FAIL;
    FakeModule brokenNameModule;
    brokenNameModule.name = W("/assemblies/Proxy.dll");
    brokenNameModule.getNameFetchResult = E_FAIL;
    FakeModule otherModule;
    otherModule.name = W("/assemblies/Other.dll");
    GetStub().modules = {&unnamedModule, &failedNameModule, &brokenNameModule, &otherModule, &m_proxyModule};

    ExpectTypeProxyValue();
    ASSERT_EQ(GetStub().forEachModuleCalls.size(), 1U);
    EXPECT_EQ(GetStub().forEachModuleCalls.at(0).callbackCalls, 5U);
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});
}

// A failed walk of the modules of the application domain fails the proxy value creation.
TEST_F(TypeProxyLayerTest, FailedModuleWalkReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy, Proxy");
    UseConstructedValue();
    GetStub().forEachModuleResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    ASSERT_EQ(GetStub().forEachModuleCalls.size(), 1U);
    EXPECT_EQ(GetStub().forEachModuleCalls.at(0).callbackCalls, 0U);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// -----------------------------------------------------------------------------
// Cache of the checked types
// -----------------------------------------------------------------------------

// ManagedCallbackUnloadModule() drops the cached types of the unloaded module, so the type is checked again and is
// proxied from the metadata that the module still provides.
TEST_F(TypeProxyLayerTest, UnloadedModuleDropsCacheEntries)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const ProxyClass proxyClass = AddNestedProxy(displayedTypeDef);
    ASSERT_EQ(GetTypeProxyValue(), S_OK);
    const size_t attributeEnumerations = GetMetaDataImport().requestedEnumBatchSizes.size();

    ASSERT_EQ(TypeProxy::ManagedCallbackUnloadModule(&m_module), S_OK);
    EXPECT_EQ(GetModule().m_refCount, 1U);

    ExpectTypeProxyValue();
    EXPECT_GT(GetMetaDataImport().requestedEnumBatchSizes.size(), attributeEnumerations);
    ASSERT_EQ(GetStub().callConstructorCalls.size(), 2U);
    ExpectCallConstructor(1, proxyClass.pFunction, {}, {&m_frontValue});
}

// ManagedCallbackUnloadModule() drops the entries of the unloaded module only, so the type of another module stays
// checked.
TEST_F(TypeProxyLayerTest, UnloadingOtherModuleKeepsCacheEntries)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const ProxyClass proxyClass = AddNestedProxy(displayedTypeDef);
    ASSERT_EQ(GetTypeProxyValue(), S_OK);
    const size_t attributeEnumerations = GetMetaDataImport().requestedEnumBatchSizes.size();

    ASSERT_EQ(TypeProxy::ManagedCallbackUnloadModule(&m_proxyModule), S_OK);

    ExpectTypeProxyValue();
    EXPECT_EQ(GetMetaDataImport().requestedEnumBatchSizes.size(), attributeEnumerations);
    ASSERT_EQ(GetStub().callConstructorCalls.size(), 2U);
    ExpectCallConstructor(1, proxyClass.pFunction, {}, {&m_frontValue});
}

// ManagedCallbackUnloadModule() reports the failure of the module address query.
TEST_F(TypeProxyLayerTest, UnloadModuleReportsAddressFailure)
{
    GetModule().getBaseAddressResult = E_FAIL;
    EXPECT_EQ(TypeProxy::ManagedCallbackUnloadModule(&m_module), E_FAIL);
}

// Cleanup() drops the cached types and proxy modules, so the type is checked again after the cleanup.
TEST_F(TypeProxyLayerTest, CleanupDropsCacheEntries)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddNestedProxy(displayedTypeDef);
    ASSERT_EQ(GetTypeProxyValue(), S_OK);
    const size_t attributeEnumerations = GetMetaDataImport().requestedEnumBatchSizes.size();

    TypeProxy::Cleanup();
    EXPECT_EQ(GetModule().m_refCount, 1U);

    EXPECT_EQ(GetTypeProxyValue(), S_OK);
    EXPECT_GT(GetMetaDataImport().requestedEnumBatchSizes.size(), attributeEnumerations);
    EXPECT_EQ(GetModule().m_refCount, 2U);
}

// The cache is keyed by the type definition, so a type without a proxy does not affect the proxy of another type of
// the same module.
TEST_F(TypeProxyLayerTest, CacheIsPerTypeDefinition)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const ProxyClass proxyClass = AddNestedProxy(displayedTypeDef);
    const mdTypeDef plainTypeDef = GetMetaDataImport().AddTypeDef(W("Ns.Plain"));

    SetUpDisplayedType(plainTypeDef);
    ASSERT_EQ(GetTypeProxyValue(), E_FAIL);

    SetUpDisplayedType(displayedTypeDef);
    ExpectTypeProxyValue();
    ExpectCallConstructor(0, proxyClass.pFunction, {}, {&m_frontValue});

    SetUpDisplayedType(plainTypeDef);
    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_EQ(GetStub().callConstructorCalls.size(), 1U);
}

// A constructor call through the cache that fails does not drop the cache entry, so the attribute is not looked up
// again and the next call retries the constructor from the cache with the type arguments of the cache.
TEST_F(TypeProxyLayerTest, FailedCachedConstructorCallKeepsCache)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pGenericDisplayedTypeName);
    const mdTypeDef argumentTypeDef = GetMetaDataImport().AddTypeDef(pArgumentTypeName);
    GetDisplayedType().typeParameters.push_back(&GetType(argumentTypeDef));
    const ProxyClass proxyClass = AddProxyClass(displayedTypeDef, pNestedGenericProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Box`1+Proxy`1");
    UseConstructedValue();
    ASSERT_EQ(GetTypeProxyValue(), S_OK);
    const size_t attributeEnumerations = GetMetaDataImport().requestedEnumBatchSizes.size();

    GetStub().callConstructorResult = E_FAIL;
    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_EQ(GetMetaDataImport().requestedEnumBatchSizes.size(), attributeEnumerations);
    ASSERT_EQ(GetStub().callConstructorCalls.size(), 2U);
    ExpectCallConstructor(1, proxyClass.pFunction, {&m_objectType, &GetType(argumentTypeDef)}, {&m_frontValue});

    GetStub().callConstructorResult = S_OK;
    ExpectTypeProxyValue();
    EXPECT_EQ(GetMetaDataImport().requestedEnumBatchSizes.size(), attributeEnumerations);
    ASSERT_EQ(GetStub().callConstructorCalls.size(), 3U);
    ExpectCallConstructor(2, proxyClass.pFunction, {&m_objectType, &GetType(argumentTypeDef)}, {&m_frontValue});
}

// The cached proxy constructor is resolved to a function of the proxy module on every call, so a failed function
// lookup fails the proxy value creation without looking up the attribute or calling the constructor, and the type
// stays cached.
TEST_F(TypeProxyLayerTest, FailedCachedFunctionLookupKeepsCache)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const ProxyClass proxyClass = AddNestedProxy(displayedTypeDef);
    ASSERT_EQ(GetTypeProxyValue(), S_OK);
    const size_t attributeEnumerations = GetMetaDataImport().requestedEnumBatchSizes.size();

    GetModule().getFunctionFromTokenResult = E_FAIL;
    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_EQ(GetMetaDataImport().requestedEnumBatchSizes.size(), attributeEnumerations);
    EXPECT_EQ(GetStub().callConstructorCalls.size(), 1U);

    GetModule().getFunctionFromTokenResult = S_OK;
    ExpectTypeProxyValue();
    ASSERT_EQ(GetStub().callConstructorCalls.size(), 2U);
    ExpectCallConstructor(1, proxyClass.pFunction, {}, {&m_frontValue});
}

// -----------------------------------------------------------------------------
// Failures of the metadata and of the managed debugging API
// -----------------------------------------------------------------------------

// A module without metadata has no attribute, so the type has no proxy value.
TEST_F(TypeProxyLayerTest, ModuleWithoutMetadataReportsFailure)
{
    SetUpDisplayedType(pDisplayedTypeName);
    GetModule().pMetaDataImport = nullptr;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A failed query of the metadata interface of the module hides the attributes of the type.
TEST_F(TypeProxyLayerTest, ModuleMetadataFailureReportsFailure)
{
    SetUpDisplayedType(pDisplayedTypeName);
    GetModule().metaDataInterfaceResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A type without a class is not checked for the attribute, which is the case of the array and pointer types.
TEST_F(TypeProxyLayerTest, TypeWithoutClassReportsFailure)
{
    SetUpDisplayedType(pDisplayedTypeName);
    GetDisplayedType().getClassResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A class that reports no module does not describe a type of the metadata, so the attributes of the type cannot be
// read.
TEST_F(TypeProxyLayerTest, ClassWithoutModuleReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddNestedProxy(displayedTypeDef);
    GetType(displayedTypeDef).pClass->getModuleResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A class that reports no type definition token does not describe a type of the metadata, so the attributes of the
// type cannot be read.
TEST_F(TypeProxyLayerTest, ClassWithoutTokenReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddNestedProxy(displayedTypeDef);
    GetType(displayedTypeDef).pClass->getTokenResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// The metadata of the module that holds the proxy class is read through the module interface, so a failed query of
// that interface fails the proxy value creation.
TEST_F(TypeProxyLayerTest, ProxyModuleMetadataFailureReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const mdTypeRef displayedTypeRef = GetProxyMetaDataImport().AddTypeRef(pDisplayedTypeName);
    AddProxyClass(GetProxyMetaDataImport(), GetProxyModule(), mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeRef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy, Proxy");
    UseConstructedValue();
    GetStub().modules = {&m_proxyModule};
    GetProxyModule().metaDataInterfaceResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A proxy constructor that the module cannot resolve to a function fails the proxy value creation.
TEST_F(TypeProxyLayerTest, ModuleFunctionLookupFailureReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddNestedProxy(displayedTypeDef);
    GetModule().getFunctionFromTokenResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// The base addresses of the modules are read before the type arguments are collected and the constructor of the proxy
// class is called, so a module without a base address fails the proxy value creation without collecting the type
// arguments or running the constructor.
TEST_F(TypeProxyLayerTest, ModuleWithoutBaseAddressReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pGenericDisplayedTypeName);
    const mdTypeDef argumentTypeDef = GetMetaDataImport().AddTypeDef(pArgumentTypeName);
    GetDisplayedType().typeParameters.push_back(&GetType(argumentTypeDef));
    AddProxyClass(displayedTypeDef, pNestedGenericProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Box`1+Proxy`1");
    UseConstructedValue();
    GetModule().getBaseAddressResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
    EXPECT_TRUE(GetEval().createValueRequests.empty());
}

// The module address is read on every call, so a failed address query fails the proxy value creation even when the
// type is cached, without collecting the type arguments or running the constructor again.
TEST_F(TypeProxyLayerTest, CachedTypeWithBaseAddressFailureReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pGenericDisplayedTypeName);
    const mdTypeDef argumentTypeDef = GetMetaDataImport().AddTypeDef(pArgumentTypeName);
    GetDisplayedType().typeParameters.push_back(&GetType(argumentTypeDef));
    AddProxyClass(displayedTypeDef, pNestedGenericProxyTypeName, {displayedTypeDef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Box`1+Proxy`1");
    UseConstructedValue();
    ASSERT_EQ(GetTypeProxyValue(), S_OK);
    const size_t createValueRequests = GetEval().createValueRequests.size();

    GetModule().getBaseAddressResult = E_FAIL;
    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_EQ(GetEval().createValueRequests.size(), createValueRequests);
    EXPECT_EQ(GetStub().callConstructorCalls.size(), 1U);
}

// The base address of the module that holds the proxy class is read before the constructor is called as well, so a
// proxy module without a base address fails the proxy value creation without running the constructor.
TEST_F(TypeProxyLayerTest, ProxyModuleWithoutBaseAddressReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const mdTypeRef displayedTypeRef = GetProxyMetaDataImport().AddTypeRef(pDisplayedTypeName);
    AddProxyClass(GetProxyMetaDataImport(), GetProxyModule(), mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeRef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy, Proxy");
    UseConstructedValue();
    GetStub().modules = {&m_module, &m_proxyModule};
    GetProxyModule().getBaseAddressResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// The base address of the module that holds the proxy class is read before the type arguments are collected as well,
// so a proxy module without a base address fails the proxy value creation without collecting the type arguments of
// the enclosing classes of the proxy class.
TEST_F(TypeProxyLayerTest, ProxyModuleBaseAddressIsReadBeforeTypeArguments)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pGenericDisplayedTypeName);
    const mdTypeDef argumentTypeDef = GetMetaDataImport().AddTypeDef(pArgumentTypeName);
    GetDisplayedType().typeParameters.push_back(&GetType(argumentTypeDef));
    const mdTypeDef outerTypeDef = GetProxyMetaDataImport().AddTypeDef(pOuterTypeName);
    const mdTypeRef displayedTypeRef = GetProxyMetaDataImport().AddTypeRef(pGenericDisplayedTypeName);
    const mdTypeDef proxyTypeDef = GetProxyMetaDataImport().AddNestedTypeDef(pNestedProxyTypeName, outerTypeDef);
    const mdMethodDef constrMethodDef = GetProxyMetaDataImport().AddMethodDef(
        proxyTypeDef, pConstructorName, publicConstructorAttributes, MakeConstructorSig({displayedTypeRef}));
    AddConstructorFunction(GetProxyModule(), constrMethodDef);
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Outer`1+Proxy, Proxy");
    UseConstructedValue();
    GetStub().modules = {&m_module, &m_proxyModule};
    GetProxyModule().getBaseAddressResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
    EXPECT_TRUE(GetEval().createValueRequests.empty());
}

// A failed query of the metadata name of the proxy type fails the proxy value creation.
TEST_F(TypeProxyLayerTest, ProxyTypeMetadataFailureReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddNestedProxy(displayedTypeDef);
    GetMetaDataImport().getTypeDefPropsResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// The name of the type that an assembly level DebuggerTypeProxyAttribute targets is read through the metadata of the
// type definition, so a failed query hides the assembly level attribute and the type has no proxy value.
TEST_F(TypeProxyLayerTest, AssemblyAttributeTypeNameFailureReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    AddProxyClass(mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeDef});
    AddAssemblyTypeProxyAttribute(GetMetaDataImport(), GetAssemblyImport(), "Ns.Proxy", targetArgument,
                                  SERIALIZATION_TYPE_TYPE, "Ns.Display");
    UseConstructedValue();
    GetMetaDataImport().getTypeDefPropsResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// The name of the type that declares the attribute is read from the metadata of the attribute module to collect the
// constructor argument candidates, so a failed query leaves no candidates and the type has no proxy value.
TEST_F(TypeProxyLayerTest, AttributeTypeNameQueryFailureReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const mdTypeRef displayedTypeRef = GetProxyMetaDataImport().AddTypeRef(pDisplayedTypeName);
    AddProxyClass(GetProxyMetaDataImport(), GetProxyModule(), mdTypeDefNil, pTopLevelProxyTypeName, {displayedTypeRef});
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy, Proxy");
    UseConstructedValue();
    GetStub().modules = {&m_module, &m_proxyModule};
    GetMetaDataImport().getTypeDefPropsResult = E_FAIL;

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// A proxy class without constructors has no proxy constructor, so the type has no proxy value.
TEST_F(TypeProxyLayerTest, ProxyClassWithoutConstructorReportsFailure)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    GetMetaDataImport().AddTypeDef(pTopLevelProxyTypeName);
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy");
    UseConstructedValue();

    EXPECT_EQ(GetTypeProxyValue(), E_FAIL);
    EXPECT_TRUE(GetStub().callConstructorCalls.empty());
}

// The constructor enumeration skips the constructors that are not proxy constructors, so the proxy constructor is used
// when it follows the constructors that take other parameters, have other attributes and have a malformed signature.
TEST_F(TypeProxyLayerTest, ProxyConstructorIsSearchedAfterOtherCandidates)
{
    const mdTypeDef displayedTypeDef = SetUpDisplayedType(pDisplayedTypeName);
    const mdTypeDef proxyTypeDef = GetMetaDataImport().AddTypeDef(pTopLevelProxyTypeName);
    const mdTypeDef argumentTypeDef = GetMetaDataImport().AddTypeDef(pArgumentTypeName);
    GetMetaDataImport().AddMethodDef(proxyTypeDef, pConstructorName, publicConstructorAttributes,
                                     MakeConstructorSig({argumentTypeDef}));
    GetMetaDataImport().AddMethodDef(proxyTypeDef, pConstructorName,
                                     mdPrivate | mdHideBySig | mdSpecialName | mdRTSpecialName,
                                     MakeConstructorSig({displayedTypeDef}));
    GetMetaDataImport().AddMethodDef(proxyTypeDef, pConstructorName, publicConstructorAttributes,
                                     MakeConstructorSig({displayedTypeDef, displayedTypeDef}));
    GetMetaDataImport().AddMethodDef(proxyTypeDef, pConstructorName, publicConstructorAttributes,
                                     std::vector<uint8_t>{sigCallConvHasThis}); // Truncated signature.
    const mdMethodDef proxyConstrMethodDef = GetMetaDataImport().AddMethodDef(
        proxyTypeDef, pConstructorName, publicConstructorAttributes, MakeConstructorSig({displayedTypeDef}));
    FakeFunction &function = AddConstructorFunction(m_module, proxyConstrMethodDef);
    AddTypeProxyAttribute(GetMetaDataImport(), displayedTypeDef, "Ns.Proxy");
    UseConstructedValue();

    ExpectTypeProxyValue();
    ExpectCallConstructor(0, &function, {}, {&m_frontValue});
    const std::vector<mdMethodDef> expectedTokens{proxyConstrMethodDef};
    EXPECT_EQ(GetModule().requestedFunctionTokens, expectedTokens);
}

} // unnamed namespace
