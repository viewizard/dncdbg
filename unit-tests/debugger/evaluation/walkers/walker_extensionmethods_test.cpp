// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Extension method lookup of the walkers (src/debugger/evaluation/walkers/walker_extensionmethods.cpp).
//
// The walkers keep a cache of the extension methods of the loaded modules. ManagedCallbackLoadModule() fills the
// cache of a module by reading its metadata: a module whose assembly is readable and carries no ExtensionAttribute
// declares no extension methods, and otherwise the walker caches the public static methods that carry
// ExtensionAttribute and are declared by a type that carries it as well. ManagedCallbackUnloadModule() drops the
// cache of an unloaded module and WalkExtensionMethodsCleanup() drops the cache of the whole debug session.
// WalkExtensionMethods() offers the cached extension methods that can be called on a value of a given type to the
// callback of the caller: the `this` parameter of an extension method is matched against the metadata name of the
// type, of its base types and of their interfaces, an extension method on System.Object applies to a value of any
// type, arrays and strings are also matched against the Base Class Library collection interfaces that they
// implement, and the other element types are matched by their element type only.
//
// The metadata of the debuggee is served by MetadataTestUtil::FakeMetaDataImport, the assembly scope of the module
// by MetadataTestUtil::FakeMetaDataAssemblyImport, and the managed debugging API of the module, the class and the
// type by the doubles of unit-tests/metadata/helpers_test_util.h. The tests assemble the method signatures from the
// ECMA-335 encodings, so the bytes that the walker parses are visible in the tests themselves.
//
// The cache is shared by the whole test executable, so the fixture clears it before and after every test. The
// modules of the tests are members of the fixture, because the cache holds references to them until the cleanup.
//
// The walkers namespace is renamed for the tests (see unit-tests/CMakeLists.txt), so the tests share the test
// executable with the tests of the other debugger layers, whose stubs double the walkers.

#include "debugger/evaluation/walkers/walkers.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include "utils/hresult.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <utility>
#include <vector>

namespace
{

namespace Walkers = DNCDbg::Walkers;

using DNCDbg::S_CAN_EXIT;
using DNCDbg::SigElementType;
using DNCDbg::ToRelease;

using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeFunction;
using MetadataTestUtil::FakeMetaDataAssemblyImport;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeType;

// -----------------------------------------------------------------------------
// Test data
// -----------------------------------------------------------------------------

// The names that the tests declare in the metadata of the modules: ExtensionAttribute, the collection interfaces
// whose extension methods resolve for arrays and strings, and the types of the debuggee.
constexpr auto *pExtensionAttributeName = W("System.Runtime.CompilerServices.ExtensionAttribute");
constexpr auto *pObjectTypeName = W("System.Object");
constexpr auto *pEnumerableTypeName = W("System.Collections.Generic.IEnumerable`1");
constexpr auto *pListTypeName = W("System.Collections.Generic.IList`1");
constexpr auto *pNonGenericEnumerableTypeName = W("System.Collections.IEnumerable");
constexpr auto *pNonGenericListTypeName = W("System.Collections.IList");
constexpr auto *pContainerTypeName = W("Ns.Extensions");
constexpr auto *pBookTypeName = W("Ns.Book");
constexpr auto *pOtherTypeName = W("Ns.Other");
constexpr auto *pBaseTypeName = W("Ns.Base");
constexpr auto *pGrandBaseTypeName = W("Ns.GrandBase");
constexpr auto *pInterfaceTypeName = W("Ns.IThing");
constexpr auto *pIteratorTypeName = W("Ns.Iterator");
constexpr auto *pListClassTypeName = W("Ns.List");
constexpr auto *pPointTypeName = W("Ns.Point");
constexpr auto *pOuterTypeName = W("Ns.Outer");
constexpr auto *pInnerTypeName = W("Inner");

// The base addresses of the two modules of the tests, which the cache uses to tell the modules apart.
constexpr CORDB_ADDRESS firstModuleAddress = 0x100000;
constexpr CORDB_ADDRESS secondModuleAddress = 0x200000;

// The rank of the multi-dimensional array of the tests.
constexpr uint32_t matrixRank = 2;

// The calling convention bytes of the method signatures of the tests (ECMA-335 II.23.2.1): the default calling
// convention and the GENERIC calling convention of a method with generic parameters.
constexpr uint8_t sigCallConvDefault = 0x00;
constexpr uint8_t sigCallConvGeneric = 0x10;

// The element type bytes of the primitive types of the signatures of the tests (ECMA-335 II.23.2).
constexpr uint8_t sigVoid = 0x01;
constexpr uint8_t sigInt32 = 0x08;
constexpr uint8_t sigInt64 = 0x0A;
constexpr uint8_t sigString = 0x0E;
constexpr uint8_t sigObject = 0x1C;

// Tags of the TypeDefOrRefEncoded token encoding (ECMA-335 II.23.2.8).
constexpr uint32_t typeDefTokenTag = 0;
constexpr uint32_t typeRefTokenTag = 1;
constexpr uint32_t typeSpecTokenTag = 2;

// Limits and prefix markers of the compressed unsigned integer encoding (ECMA-335 II.23.2): 0xxxxxxx for one byte,
// 10xxxxxx xxxxxxxx for two bytes and 110xxxxx xxxxxxxx xxxxxxxx xxxxxxxx for four bytes.
constexpr uint32_t compressedUint1ByteMax = 0x7FU;
constexpr uint32_t compressedUint2ByteMax = 0x3FFFU;
constexpr uint32_t compressedUint2BytePrefix = 0x80U;
constexpr uint32_t compressedUint4BytePrefix = 0xC0U;
constexpr uint32_t bitsPerByte = 8;
constexpr uint32_t byteMask = 0xFFU;

// The method attributes of the extension methods of the tests: public static, which the walker requires, and the
// attributes of the methods that the walker must skip.
constexpr DWORD publicStaticMethodAttributes = mdPublic | mdStatic;
constexpr DWORD privateStaticMethodAttributes = mdPrivate | mdStatic;
constexpr DWORD publicInstanceMethodAttributes = mdPublic;

// -----------------------------------------------------------------------------
// Signature builders (ECMA-335 II.23.2)
// -----------------------------------------------------------------------------

// Appends the element type byte of `elemType` to `sig`.
void AppendElementType(std::vector<uint8_t> &sig, CorElementType elemType)
{
    sig.push_back(static_cast<uint8_t>(elemType));
}

// Appends a compressed unsigned integer to `sig`.
void AppendCompressedUint(std::vector<uint8_t> &sig, uint32_t value)
{
    if (value <= compressedUint1ByteMax)
    {
        sig.push_back(static_cast<uint8_t>(value));
        return;
    }

    if (value <= compressedUint2ByteMax)
    {
        sig.push_back(static_cast<uint8_t>((value >> bitsPerByte) | compressedUint2BytePrefix));
        sig.push_back(static_cast<uint8_t>(value & byteMask));
        return;
    }

    sig.push_back(static_cast<uint8_t>((value >> (3 * bitsPerByte)) | compressedUint4BytePrefix));
    sig.push_back(static_cast<uint8_t>((value >> (2 * bitsPerByte)) & byteMask));
    sig.push_back(static_cast<uint8_t>((value >> bitsPerByte) & byteMask));
    sig.push_back(static_cast<uint8_t>(value & byteMask));
}

// Returns the tag of the TypeDefOrRefEncoded encoding of the type token `token`. The tests encode the tokens of the
// TypeDef, TypeRef and TypeSpec tables only.
[[nodiscard]] uint32_t TypeTokenTag(mdToken token)
{
    const DWORD table = TypeFromToken(token);
    if (table == mdtTypeDef)
    {
        return typeDefTokenTag;
    }
    if (table == mdtTypeRef)
    {
        return typeRefTokenTag;
    }
    return typeSpecTokenTag;
}

// Appends a TypeDefOrRefEncoded token to `sig`.
void AppendTypeToken(std::vector<uint8_t> &sig, mdToken token)
{
    AppendCompressedUint(sig, (RidFromToken(token) << 2) | TypeTokenTag(token));
}

// Returns the signature bytes of the class or value type `token` with the element type `elemType`.
[[nodiscard]] std::vector<uint8_t> ClassType(mdToken token, CorElementType elemType = ELEMENT_TYPE_CLASS)
{
    std::vector<uint8_t> type;
    AppendElementType(type, elemType);
    AppendTypeToken(type, token);
    return type;
}

// Returns the signature bytes of the generic parameter of a method with the given ordinal.
[[nodiscard]] std::vector<uint8_t> MethodVarType(uint32_t ordinal)
{
    std::vector<uint8_t> type;
    AppendElementType(type, ELEMENT_TYPE_MVAR);
    AppendCompressedUint(type, ordinal);
    return type;
}

// Returns the signature bytes of a generic instantiation of the class or value type `token` with the generic
// argument types `argTypes`.
[[nodiscard]] std::vector<uint8_t> GenericInstType(CorElementType innerElemType, mdToken token,
                                                   const std::vector<std::vector<uint8_t>> &argTypes)
{
    std::vector<uint8_t> type;
    AppendElementType(type, ELEMENT_TYPE_GENERICINST);
    AppendElementType(type, innerElemType);
    AppendTypeToken(type, token);
    AppendCompressedUint(type, static_cast<uint32_t>(argTypes.size()));
    for (const std::vector<uint8_t> &argType : argTypes)
    {
        type.insert(type.end(), argType.cbegin(), argType.cend());
    }
    return type;
}

// Returns the signature bytes of a single-dimensional zero-based array of `elementType`.
[[nodiscard]] std::vector<uint8_t> SzArrayType(const std::vector<uint8_t> &elementType)
{
    std::vector<uint8_t> type;
    AppendElementType(type, ELEMENT_TYPE_SZARRAY);
    type.insert(type.end(), elementType.cbegin(), elementType.cend());
    return type;
}

// Returns the signature bytes of a multi-dimensional array of `elementType` with the given rank and no sizes or
// lower bounds.
[[nodiscard]] std::vector<uint8_t> ArrayType(const std::vector<uint8_t> &elementType, uint32_t rank)
{
    std::vector<uint8_t> type;
    AppendElementType(type, ELEMENT_TYPE_ARRAY);
    type.insert(type.end(), elementType.cbegin(), elementType.cend());
    AppendCompressedUint(type, rank);
    AppendCompressedUint(type, 0); // Number of sizes.
    AppendCompressedUint(type, 0); // Number of lower bounds.
    return type;
}

// Returns the signature bytes of a method without parameters that returns `void`: the default calling convention,
// the count of the parameters (0) and the return type.
[[nodiscard]] std::vector<uint8_t> EmptyMethodSig()
{
    return {sigCallConvDefault, uint8_t{0}, sigVoid};
}

// Builder of the signature bytes of an extension method. An extension method takes the type of its `this`
// parameter as its first parameter, so the builder starts with it and appends the additional parameters, the
// return type and the generic parameters of the method.
class MethodSig
{
  public:

    // Creates the signature of a method that takes `thisType` as its only parameter and returns `void`.
    explicit MethodSig(std::vector<uint8_t> thisType)
    {
        m_params.push_back(std::move(thisType));
    }

    // Sets the return type of the method. A method whose return type is not set returns `void`.
    MethodSig &ReturnType(std::vector<uint8_t> returnType)
    {
        m_returnType = std::move(returnType);
        return *this;
    }

    // Appends a parameter of the method after the `this` parameter.
    MethodSig &Param(std::vector<uint8_t> paramType)
    {
        m_params.push_back(std::move(paramType));
        return *this;
    }

    // Makes the method a generic method with `genParamCount` generic parameters.
    MethodSig &Generic(uint32_t genParamCount)
    {
        m_genParamCount = genParamCount;
        m_isGeneric = true;
        return *this;
    }

    // Returns the signature bytes of the method: the calling convention, the count of the generic parameters of a
    // generic method, the count of the parameters, the return type and the parameters.
    [[nodiscard]] std::vector<uint8_t> Build() const
    {
        std::vector<uint8_t> sig{m_isGeneric ? sigCallConvGeneric : sigCallConvDefault};
        if (m_isGeneric)
        {
            AppendCompressedUint(sig, m_genParamCount);
        }
        AppendCompressedUint(sig, static_cast<uint32_t>(m_params.size()));
        sig.insert(sig.end(), m_returnType.cbegin(), m_returnType.cend());
        for (const std::vector<uint8_t> &paramType : m_params)
        {
            sig.insert(sig.end(), paramType.cbegin(), paramType.cend());
        }
        return sig;
    }

  private:

    std::vector<std::vector<uint8_t>> m_params;
    std::vector<uint8_t> m_returnType{sigVoid};
    uint32_t m_genParamCount{0};
    bool m_isGeneric{false};
};

// -----------------------------------------------------------------------------
// Metadata builders
// -----------------------------------------------------------------------------

// Adds ExtensionAttribute to the object with token `objectToken` of the metadata of a module. The attribute
// constructor is a member reference of a type reference named ExtensionAttribute, the same way as the compiler
// emits the attribute, and the blob holds no arguments, since the metadata layer reads only the name of the type
// of the attribute.
void AddExtensionAttribute(FakeMetaDataImport &metaDataImport, mdToken objectToken)
{
    const mdTypeRef attributeType = metaDataImport.AddTypeRef(pExtensionAttributeName);
    const mdMemberRef attributeCtor = metaDataImport.AddMemberRef(attributeType, W(".ctor"));
    metaDataImport.AddCustomAttribute(objectToken, attributeCtor, {});
}

// Adds a type definition that declares extension methods to the metadata of a module. The static class of the
// extension methods carries ExtensionAttribute, the same way as the compiler attributes the class.
mdTypeDef AddExtensionContainer(FakeMetaDataImport &metaDataImport, const WCHAR *pName)
{
    const mdTypeDef container = metaDataImport.AddTypeDef(pName);
    AddExtensionAttribute(metaDataImport, container);
    return container;
}

// Adds an extension method with the attributes `flags` to the container type `container` of the metadata of a
// module. The method carries ExtensionAttribute, the same way as the compiler attributes an extension method.
mdMethodDef AddExtensionMethod(FakeMetaDataImport &metaDataImport, mdTypeDef container, const WCHAR *pName,
                               std::vector<uint8_t> signature, DWORD flags = publicStaticMethodAttributes)
{
    const mdMethodDef methodDef = metaDataImport.AddMethodDef(container, pName, flags, std::move(signature));
    AddExtensionAttribute(metaDataImport, methodDef);
    return methodDef;
}

// Metadata import whose GetMethodProps() fails the read of a method name: the walker reads the name of a method
// only after it has accepted the cached `this` parameter and the signature of the method, so the double serves a
// module whose extension methods are cached and makes the name reads fail during the walk.
class FakeNameFailingMetaDataImport final : public FakeMetaDataImport
{
  public:

    HRESULT STDMETHODCALLTYPE GetMethodProps(mdMethodDef mb, mdTypeDef *pClass, LPWSTR szMethod, ULONG cchMethod,
                                             ULONG *pchMethod, DWORD *pdwAttr, PCCOR_SIGNATURE *ppvSigBlob,
                                             ULONG *pcbSigBlob, ULONG *pulCodeRVA, DWORD *pdwImplFlags) override
    {
        // The module load reads the attributes and the signature of a method without a name buffer, and the walk
        // reads the name of a method after the signature has been accepted.
        if (szMethod != nullptr)
        {
            return E_FAIL;
        }

        return FakeMetaDataImport::GetMethodProps(mb, pClass, szMethod, cchMethod, pchMethod, pdwAttr, ppvSigBlob,
                                                  pcbSigBlob, pulCodeRVA, pdwImplFlags);
    }
};

// A method that the callback of WalkExtensionMethods() was offered: the arguments passed to the callback and the
// result of the getFunction callback.
struct WalkedMethod
{
    bool isStatic{false};
    std::string name;
    SigElementType returnType;
    std::vector<SigElementType> args;
    uint32_t genParamCount{0};
    HRESULT getFunctionResult{S_OK};
    ICorDebugFunction *pFunction{nullptr};
};

// The fixture of the extension method walker tests. The fixture builds the modules of the debuggee: each module
// with its metadata import and the metadata import of its assembly. The fixture clears the extension methods cache
// before and after every test, so a test that leaves an entry behind does not affect the tests that follow it.
class WalkerExtensionMethodsTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        Walkers::WalkExtensionMethodsCleanup();

        m_module.baseAddress = firstModuleAddress;
        m_module.pMetaDataImport = &m_metaDataImport;
        m_module.pMetaDataAssemblyImport = &m_assemblyImport;

        m_secondModule.baseAddress = secondModuleAddress;
        m_secondModule.pMetaDataImport = &m_secondMetaDataImport;
        m_secondModule.pMetaDataAssemblyImport = &m_secondAssemblyImport;
    }

    void TearDown() override
    {
        m_walked.clear();

        Walkers::WalkExtensionMethodsCleanup();
    }

    // Adds ExtensionAttribute to the assembly of the first module.
    void AddAssemblyExtensionAttribute()
    {
        AddExtensionAttribute(m_metaDataImport, m_assemblyImport.assemblyToken);
    }

    // Binds a type of the debuggee to the type definition `typeDef` of the first module: the type reports the class,
    // and the class reports the module and the type definition token, the same way as the managed debugging API
    // reports the type of a value.
    void SetUpClassType(FakeType &type, FakeClass &typeClass, mdTypeDef typeDef, CorElementType elemType)
    {
        type.elemType = elemType;
        type.pClass = &typeClass;
        typeClass.pModule = &m_module;
        typeClass.token = typeDef;
    }

    // Binds an array type to its element type: the type reports the element type as its first type parameter, and a
    // multi-dimensional array type reports its rank.
    void SetUpArrayType(FakeType &arrayType, FakeType &elementType, CorElementType elemType, ULONG32 rank = 0)
    {
        arrayType.elemType = elemType;
        arrayType.pFirstTypeParameter = &elementType;
        arrayType.rank = rank;
    }

    // Reports the function `m_function` for the method `methodDef` of the first module, the same way as the managed
    // debugging API reports the function of a method token.
    void SetUpFunction(mdMethodDef methodDef)
    {
        m_function.token = methodDef;
        m_module.functions[methodDef] = &m_function;
    }

    // Expects that the extension methods cache holds no references to the first module, its metadata import and its
    // assembly metadata import.
    void ExpectNoCachedReferences()
    {
        EXPECT_EQ(m_module.m_refCount, 1U);
        EXPECT_EQ(m_metaDataImport.m_refCount, 1U);
        EXPECT_EQ(m_assemblyImport.m_refCount, 1U);
    }

    // Records the method that the walk offered to the callback: the arguments of the callback and the function that
    // the getFunction callback resolves for the method.
    void RecordMethod(bool isStatic, const std::string &name, SigElementType &returnType,
                      std::vector<SigElementType> &args, uint32_t genParamCount,
                      const Walkers::GetFunctionCallback &getFunction)
    {
        WalkedMethod method;
        method.isStatic = isStatic;
        method.name = name;
        method.returnType = returnType;
        method.args = args;
        method.genParamCount = genParamCount;

        ToRelease<ICorDebugFunction> trFunction;
        method.getFunctionResult = getFunction(&trFunction);
        method.pFunction = trFunction.GetPtr();
        m_walked.push_back(std::move(method));
    }

    // Walks the extension methods of the type `pInputType` with the element type `elemType`, as a value of the type
    // is walked, and records the offered methods in `m_walked`. The callback of the walk reports `callbackResult`
    // for every method that the walk offers.
    HRESULT WalkWithResult(ICorDebugType *pInputType, CorElementType elemType, HRESULT callbackResult)
    {
        m_walked.clear();

        const auto cb = [&](bool isStatic, const std::string &name, SigElementType &returnType,
                            std::vector<SigElementType> &args, uint32_t genParamCount,
                            const Walkers::GetFunctionCallback &getFunction) -> HRESULT
        {
            RecordMethod(isStatic, name, returnType, args, genParamCount, getFunction);
            return callbackResult;
        };

        return Walkers::WalkExtensionMethods(pInputType, elemType, cb);
    }

    // Walks the extension methods of the type and records the offered methods, the callback reporting S_OK for
    // every method.
    HRESULT Walk(ICorDebugType *pInputType, CorElementType elemType)
    {
        return WalkWithResult(pInputType, elemType, S_OK);
    }

    // Returns the names of the offered methods, in the order the walk offered them.
    [[nodiscard]] std::vector<std::string> WalkedNames() const
    {
        std::vector<std::string> names;
        names.reserve(m_walked.size());
        for (const WalkedMethod &method : m_walked)
        {
            names.push_back(method.name);
        }
        return names;
    }

  public:

    // The modules of the fake debuggee, each with the metadata import of the module and the metadata import of the
    // assembly of the module, and the functions of the extension methods of the modules. The modules and their
    // metadata imports are members of the fixture, because the cache holds references to them until the cleanup.
    FakeMetaDataImport m_metaDataImport;
    FakeMetaDataAssemblyImport m_assemblyImport;
    FakeModule m_module;
    FakeMetaDataImport m_secondMetaDataImport;
    FakeMetaDataAssemblyImport m_secondAssemblyImport;
    FakeModule m_secondModule;
    FakeNameFailingMetaDataImport m_nameFailingMetaDataImport;
    FakeFunction m_function;
    FakeFunction m_secondFunction;

    // The methods that the walk offered to the callback, in the order the walk offered them.
    std::vector<WalkedMethod> m_walked;
};

// -----------------------------------------------------------------------------
// ManagedCallbackLoadModule()
// -----------------------------------------------------------------------------

// A module whose assembly does not carry ExtensionAttribute declares no extension methods, so the walker skips the
// enumeration of the types of the module and takes no references to the module.
TEST_F(WalkerExtensionMethodsTest, LoadModuleSkipsModuleWithoutAssemblyAttribute)
{
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef bookRef = m_metaDataImport.AddTypeRef(pBookTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("Double"), MethodSig(ClassType(bookRef)).Build());

    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    // Only the assembly is queried for ExtensionAttribute, so the types of the module are not enumerated.
    const std::vector<mdToken> expectedAttributeObjects{m_assemblyImport.assemblyToken};
    EXPECT_EQ(m_metaDataImport.requestedAttributeObjects, expectedAttributeObjects);
    EXPECT_TRUE(m_metaDataImport.requestedEnumBatchSizes.empty());
    ExpectNoCachedReferences();
}

// A module whose assembly scope cannot be read has no assembly attributes to check, so the walker enumerates the
// types of the module and caches the extension methods that they declare.
TEST_F(WalkerExtensionMethodsTest, LoadModuleEnumeratesTypesWhenAssemblyScopeIsUnavailable)
{
    AddExtensionAttribute(m_metaDataImport, m_assemblyImport.assemblyToken);
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("Double"), MethodSig({sigInt32}).Build());
    m_assemblyImport.getAssemblyFromScopeResult = E_FAIL;

    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_EQ(m_module.m_refCount, 2U);
    EXPECT_EQ(m_metaDataImport.m_refCount, 2U);
    EXPECT_EQ(m_assemblyImport.m_refCount, 1U);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Double");
}

// A module without assembly metadata has no assembly attributes either, so the walker enumerates the types of the
// module.
TEST_F(WalkerExtensionMethodsTest, LoadModuleEnumeratesTypesWhenAssemblyMetadataIsMissing)
{
    m_module.pMetaDataAssemblyImport = nullptr;
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("Double"), MethodSig({sigInt32}).Build());

    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_EQ(m_module.m_refCount, 2U);
    EXPECT_EQ(m_metaDataImport.m_refCount, 2U);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    const std::vector<std::string> expectedNames{"Double"};
    EXPECT_EQ(WalkedNames(), expectedNames);
}

// A module without a metadata import cannot declare extension methods, so the load reports the failure of the
// metadata interface query and caches nothing.
TEST_F(WalkerExtensionMethodsTest, LoadModuleReportsMissingMetadata)
{
    m_module.pMetaDataImport = nullptr;

    EXPECT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), E_NOINTERFACE);
    ExpectNoCachedReferences();
}

// A module without a base address cannot be keyed in the cache, so the load reports the failure of the address query
// before it reads the metadata of the module.
TEST_F(WalkerExtensionMethodsTest, LoadModuleReportsUnavailableBaseAddress)
{
    AddAssemblyExtensionAttribute();
    m_module.getBaseAddressResult = E_FAIL;

    EXPECT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), E_FAIL);
    ExpectNoCachedReferences();
    EXPECT_TRUE(m_metaDataImport.requestedAttributeObjects.empty());
}

// The load caches the public static extension method of an attributed container type together with the module and
// the metadata import of the module, and the walk offers the method to the caller.
TEST_F(WalkerExtensionMethodsTest, LoadModuleCachesPublicStaticExtensionMethod)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdMethodDef methodDef =
        AddExtensionMethod(m_metaDataImport, container, W("Double"), MethodSig({sigInt32}).Build());

    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    // The cache holds the module and the metadata import of the module.
    EXPECT_EQ(m_module.m_refCount, 2U);
    EXPECT_EQ(m_metaDataImport.m_refCount, 2U);
    EXPECT_EQ(m_assemblyImport.m_refCount, 1U);

    // The assembly, the container and the method are queried for ExtensionAttribute, in this order.
    const std::vector<mdToken> expectedAttributeObjects{m_assemblyImport.assemblyToken, container, methodDef};
    EXPECT_EQ(m_metaDataImport.requestedAttributeObjects, expectedAttributeObjects);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);

    const WalkedMethod &method = m_walked.at(0);
    EXPECT_FALSE(method.isStatic);
    EXPECT_EQ(method.name, "Double");
    EXPECT_EQ(method.genParamCount, 0U);
    EXPECT_EQ(method.returnType.elemType, ELEMENT_TYPE_VOID);
    ASSERT_EQ(method.args.size(), 1U);
    EXPECT_EQ(method.args.at(0).elemType, ELEMENT_TYPE_I4);

    // The walk asks the module of the cached method for its function, and the module does not provide one.
    const std::vector<mdMethodDef> expectedFunctionTokens{methodDef};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(method.getFunctionResult, E_FAIL);
    EXPECT_EQ(method.pFunction, nullptr);
}

// The walker skips the methods of a type that does not carry ExtensionAttribute, even when the methods carry the
// attribute themselves, and the attribute of such a method is not queried.
TEST_F(WalkerExtensionMethodsTest, LoadModuleSkipsMethodsOfTypesWithoutExtensionAttribute)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef plainType = m_metaDataImport.AddTypeDef(pOtherTypeName);
    AddExtensionMethod(m_metaDataImport, plainType, W("Double"), MethodSig({sigInt32}).Build());

    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    const std::vector<mdToken> expectedAttributeObjects{m_assemblyImport.assemblyToken, plainType};
    EXPECT_EQ(m_metaDataImport.requestedAttributeObjects, expectedAttributeObjects);
    ExpectNoCachedReferences();

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    EXPECT_TRUE(m_walked.empty());
}

// The walker caches only the public static methods that carry ExtensionAttribute and have at least one parameter:
// the other methods of an attributed container are skipped, and the attributes of the methods with wrong
// accessibility are not queried.
TEST_F(WalkerExtensionMethodsTest, LoadModuleSkipsMethodsThatAreNotPublicStaticExtensions)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("PrivateStatic"), MethodSig({sigInt32}).Build(),
                       privateStaticMethodAttributes);
    AddExtensionMethod(m_metaDataImport, container, W("PublicInstance"), MethodSig({sigInt32}).Build(),
                       publicInstanceMethodAttributes);
    const mdMethodDef unmarkedMethod = m_metaDataImport.AddMethodDef(
        container, W("Unmarked"), publicStaticMethodAttributes, MethodSig({sigInt32}).Build());
    const mdMethodDef noArgMethod = AddExtensionMethod(m_metaDataImport, container, W("NoArg"), EmptyMethodSig());
    const mdMethodDef goodMethod =
        AddExtensionMethod(m_metaDataImport, container, W("Double"), MethodSig({sigInt32}).Build());

    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    const std::vector<mdToken> expectedAttributeObjects{m_assemblyImport.assemblyToken, container, unmarkedMethod,
                                                        noArgMethod, goodMethod};
    EXPECT_EQ(m_metaDataImport.requestedAttributeObjects, expectedAttributeObjects);
    EXPECT_EQ(m_module.m_refCount, 2U);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    const std::vector<std::string> expectedNames{"Double"};
    EXPECT_EQ(WalkedNames(), expectedNames);
    EXPECT_EQ(m_walked.at(0).args.size(), 1U);
}

// The walker caches nothing when every method of the attributed container types is skipped, and the load takes
// no references to the module.
TEST_F(WalkerExtensionMethodsTest, LoadModuleCachesNothingWhenNoMethodQualifies)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdMethodDef noArgMethod = AddExtensionMethod(m_metaDataImport, container, W("NoArg"), EmptyMethodSig());
    const mdMethodDef unmarkedMethod = m_metaDataImport.AddMethodDef(
        container, W("Unmarked"), publicStaticMethodAttributes, MethodSig({sigInt32}).Build());

    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    // The attributes of both methods are queried, in token order, since both are public static.
    const std::vector<mdToken> expectedAttributeObjects{m_assemblyImport.assemblyToken, container, noArgMethod,
                                                        unmarkedMethod};
    EXPECT_EQ(m_metaDataImport.requestedAttributeObjects, expectedAttributeObjects);
    ExpectNoCachedReferences();

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    EXPECT_TRUE(m_walked.empty());
}

// The walker skips the methods whose signature is missing or cannot be parsed as a method signature.
TEST_F(WalkerExtensionMethodsTest, LoadModuleSkipsMethodsWithUnreadableSignature)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdMethodDef emptySigMethod = AddExtensionMethod(m_metaDataImport, container, W("Empty"), {});
    const mdMethodDef malformedMethod =
        AddExtensionMethod(m_metaDataImport, container, W("Malformed"), {sigCallConvDefault});
    const mdMethodDef goodMethod =
        AddExtensionMethod(m_metaDataImport, container, W("Double"), MethodSig({sigInt32}).Build());

    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    const std::vector<mdToken> expectedAttributeObjects{m_assemblyImport.assemblyToken, container, emptySigMethod,
                                                        malformedMethod, goodMethod};
    EXPECT_EQ(m_metaDataImport.requestedAttributeObjects, expectedAttributeObjects);
    EXPECT_EQ(m_module.m_refCount, 2U);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    const std::vector<std::string> expectedNames{"Double"};
    EXPECT_EQ(WalkedNames(), expectedNames);
}

// The module load callback can be delivered more than once for the same module: the second load finds the cached
// module and does not enumerate its metadata again.
TEST_F(WalkerExtensionMethodsTest, LoadModuleIgnoresRepeatedLoad)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("Double"), MethodSig({sigInt32}).Build());

    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);
    const size_t attributeQueryCount = m_metaDataImport.requestedAttributeObjects.size();
    const size_t enumBatchSizeCount = m_metaDataImport.requestedEnumBatchSizes.size();

    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    EXPECT_EQ(m_metaDataImport.requestedAttributeObjects.size(), attributeQueryCount);
    EXPECT_EQ(m_metaDataImport.requestedEnumBatchSizes.size(), enumBatchSizeCount);
    EXPECT_EQ(m_module.m_refCount, 2U);
    EXPECT_EQ(m_metaDataImport.m_refCount, 2U);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    const std::vector<std::string> expectedNames{"Double"};
    EXPECT_EQ(WalkedNames(), expectedNames);
}

// The cache keeps the extension methods of every attributed container type of the module, in metadata token order.
TEST_F(WalkerExtensionMethodsTest, LoadModuleCachesMethodsOfEveryContainerType)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef firstContainer = AddExtensionContainer(m_metaDataImport, W("Ns.FirstExtensions"));
    const mdTypeDef secondContainer = AddExtensionContainer(m_metaDataImport, W("Ns.SecondExtensions"));
    const mdMethodDef firstMethod =
        AddExtensionMethod(m_metaDataImport, firstContainer, W("First"), MethodSig({sigInt32}).Build());
    const mdMethodDef secondMethod =
        AddExtensionMethod(m_metaDataImport, secondContainer, W("Second"), MethodSig({sigInt32}).Build());

    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    const std::vector<std::string> expectedNames{"First", "Second"};
    EXPECT_EQ(WalkedNames(), expectedNames);

    const std::vector<mdMethodDef> expectedFunctionTokens{firstMethod, secondMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
}

// The cache keeps the extension methods of every loaded module, and the walk resolves the function of every offered
// method in the module that declares the method.
TEST_F(WalkerExtensionMethodsTest, LoadModuleCachesMethodsOfSeveralModules)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef firstContainer = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdMethodDef firstMethod =
        AddExtensionMethod(m_metaDataImport, firstContainer, W("First"), MethodSig({sigInt32}).Build());
    SetUpFunction(firstMethod);

    AddExtensionAttribute(m_secondMetaDataImport, m_secondAssemblyImport.assemblyToken);
    const mdTypeDef secondContainer = AddExtensionContainer(m_secondMetaDataImport, pContainerTypeName);
    const mdMethodDef secondMethod =
        AddExtensionMethod(m_secondMetaDataImport, secondContainer, W("Second"), MethodSig({sigInt32}).Build());
    m_secondFunction.token = secondMethod;
    m_secondModule.functions[secondMethod] = &m_secondFunction;

    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_secondModule), S_OK);

    EXPECT_EQ(m_module.m_refCount, 2U);
    EXPECT_EQ(m_secondModule.m_refCount, 2U);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    ASSERT_EQ(m_walked.size(), 2U);

    // The modules are cached in an unordered map, so the walk does not promise an order of the modules.
    std::vector<std::string> names = WalkedNames();
    std::sort(names.begin(), names.end());
    const std::vector<std::string> expectedNames{"First", "Second"};
    EXPECT_EQ(names, expectedNames);

    for (const WalkedMethod &method : m_walked)
    {
        const bool isFirst = (method.name == "First");
        EXPECT_EQ(method.getFunctionResult, S_OK);
        EXPECT_EQ(method.pFunction, isFirst ? static_cast<ICorDebugFunction *>(&m_function)
                                            : static_cast<ICorDebugFunction *>(&m_secondFunction));
    }

    const std::vector<mdMethodDef> expectedFirstTokens{firstMethod};
    const std::vector<mdMethodDef> expectedSecondTokens{secondMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFirstTokens);
    EXPECT_EQ(m_secondModule.requestedFunctionTokens, expectedSecondTokens);
}

// The load reports a failed enumeration of the types of the module and caches nothing, so the next load of the
// module enumerates the types again.
TEST_F(WalkerExtensionMethodsTest, LoadModuleReportsTypeEnumerationFailure)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("Double"), MethodSig({sigInt32}).Build());
    m_metaDataImport.enumTypeDefsResult = E_FAIL;

    EXPECT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), E_FAIL);
    ExpectNoCachedReferences();

    // The failed load left no cache entry behind.
    m_metaDataImport.enumTypeDefsResult = S_OK;
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);
    EXPECT_EQ(m_module.m_refCount, 2U);
    EXPECT_EQ(m_metaDataImport.m_refCount, 2U);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    const std::vector<std::string> expectedNames{"Double"};
    EXPECT_EQ(WalkedNames(), expectedNames);
}

// The load reports a failed enumeration of the methods of an attributed container type and caches nothing.
TEST_F(WalkerExtensionMethodsTest, LoadModuleReportsMethodEnumerationFailure)
{
    AddAssemblyExtensionAttribute();
    AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    m_metaDataImport.enumMethodsResult = E_FAIL;

    EXPECT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), E_FAIL);
    ExpectNoCachedReferences();
}

// -----------------------------------------------------------------------------
// ManagedCallbackUnloadModule() and WalkExtensionMethodsCleanup()
// -----------------------------------------------------------------------------

// The unload drops the cache entry of the module and releases the references that the cache holds to the module and
// its metadata import.
TEST_F(WalkerExtensionMethodsTest, UnloadModuleDropsCachedExtensionMethods)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("Double"), MethodSig({sigInt32}).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    ASSERT_EQ(Walkers::ManagedCallbackUnloadModule(&m_module), S_OK);
    ExpectNoCachedReferences();

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    EXPECT_TRUE(m_walked.empty());

    // Unloading a module without a cache entry succeeds and changes nothing.
    ASSERT_EQ(Walkers::ManagedCallbackUnloadModule(&m_module), S_OK);
    ExpectNoCachedReferences();
}

// The unload of a module whose base address cannot be read reports the failure and keeps the cache entry.
TEST_F(WalkerExtensionMethodsTest, UnloadModuleReportsUnavailableBaseAddress)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("Double"), MethodSig({sigInt32}).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    m_module.getBaseAddressResult = E_FAIL;
    EXPECT_EQ(Walkers::ManagedCallbackUnloadModule(&m_module), E_FAIL);
    EXPECT_EQ(m_module.m_refCount, 2U);
    EXPECT_EQ(m_metaDataImport.m_refCount, 2U);

    // The cached method is still offered, since the failed unload did not change the cache.
    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    const std::vector<std::string> expectedNames{"Double"};
    EXPECT_EQ(WalkedNames(), expectedNames);
}

// The unload drops the cache entry of the unloaded module only, so the extension methods of another module stay
// cached.
TEST_F(WalkerExtensionMethodsTest, UnloadModuleDropsOnlyUnloadedModule)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef firstContainer = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    AddExtensionMethod(m_metaDataImport, firstContainer, W("First"), MethodSig({sigInt32}).Build());

    AddExtensionAttribute(m_secondMetaDataImport, m_secondAssemblyImport.assemblyToken);
    const mdTypeDef secondContainer = AddExtensionContainer(m_secondMetaDataImport, pContainerTypeName);
    AddExtensionMethod(m_secondMetaDataImport, secondContainer, W("Second"), MethodSig({sigInt32}).Build());

    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_secondModule), S_OK);

    ASSERT_EQ(Walkers::ManagedCallbackUnloadModule(&m_module), S_OK);
    ExpectNoCachedReferences();
    EXPECT_EQ(m_secondModule.m_refCount, 2U);
    EXPECT_EQ(m_secondMetaDataImport.m_refCount, 2U);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    const std::vector<std::string> expectedNames{"Second"};
    EXPECT_EQ(WalkedNames(), expectedNames);
}

// The cleanup drops the cache of the whole debug session and releases every reference that the cache holds.
TEST_F(WalkerExtensionMethodsTest, CleanupDropsCachedExtensionMethods)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef firstContainer = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    AddExtensionMethod(m_metaDataImport, firstContainer, W("First"), MethodSig({sigInt32}).Build());

    AddExtensionAttribute(m_secondMetaDataImport, m_secondAssemblyImport.assemblyToken);
    const mdTypeDef secondContainer = AddExtensionContainer(m_secondMetaDataImport, pContainerTypeName);
    AddExtensionMethod(m_secondMetaDataImport, secondContainer, W("Second"), MethodSig({sigInt32}).Build());

    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_secondModule), S_OK);

    Walkers::WalkExtensionMethodsCleanup();
    ExpectNoCachedReferences();
    EXPECT_EQ(m_secondModule.m_refCount, 1U);
    EXPECT_EQ(m_secondMetaDataImport.m_refCount, 1U);
    EXPECT_EQ(m_secondAssemblyImport.m_refCount, 1U);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    EXPECT_TRUE(m_walked.empty());

    // A cleanup without cached modules succeeds and changes nothing.
    Walkers::WalkExtensionMethodsCleanup();
    ExpectNoCachedReferences();
}

// A module that is loaded at the base address of an unloaded module replaces the cache entry of the unloaded module.
TEST_F(WalkerExtensionMethodsTest, LoadModuleReplacesUnloadedModuleAtSameAddress)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef firstContainer = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    AddExtensionMethod(m_metaDataImport, firstContainer, W("Double"), MethodSig({sigInt32}).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);
    ASSERT_EQ(Walkers::ManagedCallbackUnloadModule(&m_module), S_OK);

    // The second module is loaded at the base address that the unloaded module held.
    m_secondModule.baseAddress = firstModuleAddress;
    AddExtensionAttribute(m_secondMetaDataImport, m_secondAssemblyImport.assemblyToken);
    const mdTypeDef secondContainer = AddExtensionContainer(m_secondMetaDataImport, pContainerTypeName);
    AddExtensionMethod(m_secondMetaDataImport, secondContainer, W("Triple"), MethodSig({sigInt32}).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_secondModule), S_OK);

    ExpectNoCachedReferences();
    EXPECT_EQ(m_secondModule.m_refCount, 2U);
    EXPECT_EQ(m_secondMetaDataImport.m_refCount, 2U);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    const std::vector<std::string> expectedNames{"Triple"};
    EXPECT_EQ(WalkedNames(), expectedNames);
}

// -----------------------------------------------------------------------------
// WalkExtensionMethods() for classes, value types and interfaces
// -----------------------------------------------------------------------------

// The walk offers the extension method whose `this` parameter is the class of the value and skips the methods of
// other classes.
TEST_F(WalkerExtensionMethodsTest, WalkClassMatchesTypeName)
{
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef bookRef = m_metaDataImport.AddTypeRef(pBookTypeName);
    const mdTypeRef otherRef = m_metaDataImport.AddTypeRef(pOtherTypeName);
    const mdMethodDef bookMethod =
        AddExtensionMethod(m_metaDataImport, container, W("BookMethod"), MethodSig(ClassType(bookRef)).Build());
    AddExtensionMethod(m_metaDataImport, container, W("OtherMethod"), MethodSig(ClassType(otherRef)).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeClass bookClass;
    FakeType bookType;
    SetUpClassType(bookType, bookClass, bookTypeDef, ELEMENT_TYPE_CLASS);

    ASSERT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);

    const WalkedMethod &method = m_walked.at(0);
    EXPECT_EQ(method.name, "BookMethod");
    ASSERT_EQ(method.args.size(), 1U);
    EXPECT_EQ(method.args.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(method.args.at(0).metadataTypeName, "Ns.Book");
    EXPECT_EQ(method.args.at(0).typeToken, bookRef);

    const std::vector<mdMethodDef> expectedFunctionTokens{bookMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);

    // The walk releases the references that it takes to the type, the class and the metadata import of the module.
    EXPECT_EQ(bookClass.m_refCount, 1U);
    EXPECT_EQ(bookType.m_refCount, 1U);
    EXPECT_EQ(m_metaDataImport.m_refCount, 2U);
}

// The `this` parameter of an extension method that the same module declares can reference the type definition of
// the extended type rather than a type reference, and the walk matches such a method by the same metadata type name.
TEST_F(WalkerExtensionMethodsTest, WalkClassMatchesTypeNameOfTypeDefinition)
{
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdTypeDef otherTypeDef = m_metaDataImport.AddTypeDef(pOtherTypeName);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdMethodDef bookMethod =
        AddExtensionMethod(m_metaDataImport, container, W("BookMethod"), MethodSig(ClassType(bookTypeDef)).Build());
    AddExtensionMethod(m_metaDataImport, container, W("OtherMethod"), MethodSig(ClassType(otherTypeDef)).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeClass bookClass;
    FakeType bookType;
    SetUpClassType(bookType, bookClass, bookTypeDef, ELEMENT_TYPE_CLASS);

    ASSERT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), S_OK);
    const std::vector<std::string> expectedNames{"BookMethod"};
    EXPECT_EQ(WalkedNames(), expectedNames);
    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(m_walked.at(0).args.at(0).metadataTypeName, "Ns.Book");
    EXPECT_EQ(m_walked.at(0).args.at(0).typeToken, bookTypeDef);

    const std::vector<mdMethodDef> expectedFunctionTokens{bookMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
}

// The walk matches the extension methods of a value type by the metadata name of the type.
TEST_F(WalkerExtensionMethodsTest, WalkValueTypeMatchesTypeName)
{
    const mdTypeDef pointTypeDef = m_metaDataImport.AddTypeDef(pPointTypeName);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef pointRef = m_metaDataImport.AddTypeRef(pPointTypeName);
    const mdTypeRef otherRef = m_metaDataImport.AddTypeRef(pOtherTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("PointMethod"),
                       MethodSig(ClassType(pointRef, ELEMENT_TYPE_VALUETYPE)).Build());
    AddExtensionMethod(m_metaDataImport, container, W("OtherMethod"), MethodSig(ClassType(otherRef)).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeClass pointClass;
    FakeType pointType;
    SetUpClassType(pointType, pointClass, pointTypeDef, ELEMENT_TYPE_VALUETYPE);

    ASSERT_EQ(Walk(&pointType, ELEMENT_TYPE_VALUETYPE), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "PointMethod");
    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_VALUETYPE);
    EXPECT_EQ(m_walked.at(0).args.at(0).metadataTypeName, "Ns.Point");
}

// The walk matches the extension methods of the interfaces that a value type implements, including the fully
// instantiated generic interfaces of the value type.
TEST_F(WalkerExtensionMethodsTest, WalkValueTypeMatchesInterfaceOfType)
{
    const mdTypeDef pointTypeDef = m_metaDataImport.AddTypeDef(pPointTypeName);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef enumerableRef = m_metaDataImport.AddTypeRef(pEnumerableTypeName);
    const mdTypeRef otherRef = m_metaDataImport.AddTypeRef(pOtherTypeName);
    const mdTypeSpec enumerableIntSpec =
        m_metaDataImport.AddTypeSpec(GenericInstType(ELEMENT_TYPE_CLASS, enumerableRef, {{sigInt32}}));
    m_metaDataImport.AddInterfaceImpl(pointTypeDef, enumerableIntSpec);
    AddExtensionMethod(m_metaDataImport, container, W("EnumerableMethod"),
                       MethodSig(GenericInstType(ELEMENT_TYPE_CLASS, enumerableRef, {{sigInt32}})).Build());
    AddExtensionMethod(m_metaDataImport, container, W("OtherMethod"), MethodSig(ClassType(otherRef)).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeClass pointClass;
    FakeType pointType;
    SetUpClassType(pointType, pointClass, pointTypeDef, ELEMENT_TYPE_VALUETYPE);

    ASSERT_EQ(Walk(&pointType, ELEMENT_TYPE_VALUETYPE), S_OK);
    const std::vector<std::string> expectedNames{"EnumerableMethod"};
    EXPECT_EQ(WalkedNames(), expectedNames);
    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(m_walked.at(0).args.at(0).metadataTypeName, "System.Collections.Generic.IEnumerable`1");
}

// The walk matches the extension methods of the base types of the class of the value, including the base types
// that the direct base type inherits from.
TEST_F(WalkerExtensionMethodsTest, WalkClassMatchesBaseType)
{
    const mdTypeDef grandBaseTypeDef = m_metaDataImport.AddTypeDef(pGrandBaseTypeName);
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef grandBaseRef = m_metaDataImport.AddTypeRef(pGrandBaseTypeName);
    const mdTypeRef baseRef = m_metaDataImport.AddTypeRef(pBaseTypeName);
    const mdTypeRef otherRef = m_metaDataImport.AddTypeRef(pOtherTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("GrandBaseMethod"), MethodSig(ClassType(grandBaseRef)).Build());
    AddExtensionMethod(m_metaDataImport, container, W("BaseMethod"), MethodSig(ClassType(baseRef)).Build());
    AddExtensionMethod(m_metaDataImport, container, W("OtherMethod"), MethodSig(ClassType(otherRef)).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeClass grandBaseClass;
    FakeType grandBaseType;
    SetUpClassType(grandBaseType, grandBaseClass, grandBaseTypeDef, ELEMENT_TYPE_CLASS);

    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef, ELEMENT_TYPE_CLASS);
    baseType.pBase = &grandBaseType;

    FakeClass bookClass;
    FakeType bookType;
    SetUpClassType(bookType, bookClass, bookTypeDef, ELEMENT_TYPE_CLASS);
    bookType.pBase = &baseType;

    ASSERT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), S_OK);
    const std::vector<std::string> expectedNames{"GrandBaseMethod", "BaseMethod"};
    EXPECT_EQ(WalkedNames(), expectedNames);
}

// The walk matches the extension methods of the interfaces that the base types of the class implement.
TEST_F(WalkerExtensionMethodsTest, WalkClassMatchesInterfaceOfBaseType)
{
    const mdTypeDef iteratorTypeDef = m_metaDataImport.AddTypeDef(pIteratorTypeName);
    const mdTypeDef listTypeDef = m_metaDataImport.AddTypeDef(pListClassTypeName);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef enumerableRef = m_metaDataImport.AddTypeRef(pEnumerableTypeName);
    const mdTypeSpec enumerableIntSpec =
        m_metaDataImport.AddTypeSpec(GenericInstType(ELEMENT_TYPE_CLASS, enumerableRef, {{sigInt32}}));
    m_metaDataImport.AddInterfaceImpl(iteratorTypeDef, enumerableIntSpec);
    const mdMethodDef firstMethod =
        AddExtensionMethod(m_metaDataImport, container, W("First"),
                           MethodSig(GenericInstType(ELEMENT_TYPE_CLASS, enumerableRef, {MethodVarType(0)}))
                               .ReturnType(MethodVarType(0))
                               .Generic(1)
                               .Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeClass iteratorClass;
    FakeType iteratorType;
    SetUpClassType(iteratorType, iteratorClass, iteratorTypeDef, ELEMENT_TYPE_CLASS);

    FakeClass listClass;
    FakeType listType;
    SetUpClassType(listType, listClass, listTypeDef, ELEMENT_TYPE_CLASS);
    listType.pBase = &iteratorType;

    ASSERT_EQ(Walk(&listType, ELEMENT_TYPE_CLASS), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);

    const WalkedMethod &method = m_walked.at(0);
    EXPECT_EQ(method.name, "First");
    EXPECT_EQ(method.genParamCount, 1U);
    EXPECT_EQ(method.returnType.elemType, ELEMENT_TYPE_MVAR);
    EXPECT_EQ(method.returnType.varNum, 0U);
    ASSERT_EQ(method.args.size(), 1U);
    EXPECT_EQ(method.args.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(method.args.at(0).metadataTypeName, "System.Collections.Generic.IEnumerable`1");

    const std::vector<mdMethodDef> expectedFunctionTokens{firstMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
}

// The walk matches the extension methods of the interfaces that the class of the value implements.
TEST_F(WalkerExtensionMethodsTest, WalkClassMatchesInterfaceOfType)
{
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdTypeDef otherTypeDef = m_metaDataImport.AddTypeDef(pOtherTypeName);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef interfaceRef = m_metaDataImport.AddTypeRef(pInterfaceTypeName);
    m_metaDataImport.AddInterfaceImpl(bookTypeDef, interfaceRef);
    AddExtensionMethod(m_metaDataImport, container, W("InterfaceMethod"), MethodSig(ClassType(interfaceRef)).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeClass bookClass;
    FakeType bookType;
    SetUpClassType(bookType, bookClass, bookTypeDef, ELEMENT_TYPE_CLASS);

    ASSERT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), S_OK);
    const std::vector<std::string> expectedNames{"InterfaceMethod"};
    EXPECT_EQ(WalkedNames(), expectedNames);

    // A type that does not implement the interface is not offered the method.
    FakeClass otherClass;
    FakeType otherType;
    SetUpClassType(otherType, otherClass, otherTypeDef, ELEMENT_TYPE_CLASS);
    ASSERT_EQ(Walk(&otherType, ELEMENT_TYPE_CLASS), S_OK);
    EXPECT_TRUE(m_walked.empty());
}

// The walk matches the extension methods of a nested type by the metadata name of the type with '+' separators.
TEST_F(WalkerExtensionMethodsTest, WalkClassMatchesNestedTypeName)
{
    const mdTypeDef outerTypeDef = m_metaDataImport.AddTypeDef(pOuterTypeName);
    const mdTypeDef innerTypeDef = m_metaDataImport.AddNestedTypeDef(pInnerTypeName, outerTypeDef);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef innerRef = m_metaDataImport.AddTypeRef(W("Ns.Outer+Inner"));
    AddExtensionMethod(m_metaDataImport, container, W("InnerMethod"), MethodSig(ClassType(innerRef)).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeClass innerClass;
    FakeType innerType;
    SetUpClassType(innerType, innerClass, innerTypeDef, ELEMENT_TYPE_CLASS);

    ASSERT_EQ(Walk(&innerType, ELEMENT_TYPE_CLASS), S_OK);
    const std::vector<std::string> expectedNames{"InnerMethod"};
    EXPECT_EQ(WalkedNames(), expectedNames);
}

// An extension method whose `this` parameter is the System.Object class rather than the `object` element type can be
// called on a class, since the walk collects the base types of the class.
TEST_F(WalkerExtensionMethodsTest, WalkClassMatchesObjectExtensionThroughBaseType)
{
    const mdTypeDef objectTypeDef = m_metaDataImport.AddTypeDef(pObjectTypeName);
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef objectRef = m_metaDataImport.AddTypeRef(pObjectTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("ObjectMethod"), MethodSig(ClassType(objectRef)).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeClass objectClass;
    FakeType objectType;
    SetUpClassType(objectType, objectClass, objectTypeDef, ELEMENT_TYPE_CLASS);

    FakeClass bookClass;
    FakeType bookType;
    SetUpClassType(bookType, bookClass, bookTypeDef, ELEMENT_TYPE_CLASS);
    bookType.pBase = &objectType;

    ASSERT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), S_OK);
    const std::vector<std::string> expectedNames{"ObjectMethod"};
    EXPECT_EQ(WalkedNames(), expectedNames);
}

// The `this` parameter of an extension method on System.Object is encoded as ELEMENT_TYPE_OBJECT, the way the C#
// compiler encodes the `object` keyword, and the walk offers such a method for a value of any type.
TEST_F(WalkerExtensionMethodsTest, WalkObjectExtensionMatchesEveryElementType)
{
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdTypeDef pointTypeDef = m_metaDataImport.AddTypeDef(pPointTypeName);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdMethodDef objectMethod =
        AddExtensionMethod(m_metaDataImport, container, W("ObjectMethod"), MethodSig({sigObject}).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeClass bookClass;
    FakeType bookType;
    SetUpClassType(bookType, bookClass, bookTypeDef, ELEMENT_TYPE_CLASS);

    FakeClass pointClass;
    FakeType pointType;
    SetUpClassType(pointType, pointClass, pointTypeDef, ELEMENT_TYPE_VALUETYPE);

    FakeType elementType;
    elementType.elemType = ELEMENT_TYPE_I4;
    FakeType szArrayType;
    SetUpArrayType(szArrayType, elementType, ELEMENT_TYPE_SZARRAY);
    FakeType arrayType;
    SetUpArrayType(arrayType, elementType, ELEMENT_TYPE_ARRAY, matrixRank);

    FakeType stringType;
    stringType.elemType = ELEMENT_TYPE_STRING;
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType objectType;
    objectType.elemType = ELEMENT_TYPE_OBJECT;

    const std::vector<std::pair<FakeType *, CorElementType>> receivers{
        {&bookType, ELEMENT_TYPE_CLASS},    {&pointType, ELEMENT_TYPE_VALUETYPE}, {&szArrayType, ELEMENT_TYPE_SZARRAY},
        {&arrayType, ELEMENT_TYPE_ARRAY},   {&stringType, ELEMENT_TYPE_STRING},   {&intType, ELEMENT_TYPE_I4},
        {&objectType, ELEMENT_TYPE_OBJECT},
    };

    const std::vector<std::string> expectedNames{"ObjectMethod"};
    for (const auto &[pReceiver, elemType] : receivers)
    {
        ASSERT_EQ(Walk(pReceiver, elemType), S_OK);
        EXPECT_EQ(WalkedNames(), expectedNames);
        ASSERT_EQ(m_walked.at(0).args.size(), 1U);
        EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_OBJECT);
    }

    ASSERT_EQ(m_module.requestedFunctionTokens.size(), receivers.size());
    const bool allObjectMethods =
        std::all_of(m_module.requestedFunctionTokens.cbegin(), m_module.requestedFunctionTokens.cend(),
                    [objectMethod](mdMethodDef methodDef) { return methodDef == objectMethod; });
    EXPECT_TRUE(allObjectMethods);
}

// The walk offers the extension methods that match the type and collects no base types when the base type of the
// type cannot be read.
TEST_F(WalkerExtensionMethodsTest, WalkClassToleratesUnavailableBaseType)
{
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef bookRef = m_metaDataImport.AddTypeRef(pBookTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("BookMethod"), MethodSig(ClassType(bookRef)).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeClass bookClass;
    FakeType bookType;
    SetUpClassType(bookType, bookClass, bookTypeDef, ELEMENT_TYPE_CLASS);
    bookType.getBaseResult = E_FAIL;

    ASSERT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), S_OK);
    const std::vector<std::string> expectedNames{"BookMethod"};
    EXPECT_EQ(WalkedNames(), expectedNames);
}

// The walk reports the failures of the managed debugging API calls and of the metadata lookups that read the class of
// the value.
TEST_F(WalkerExtensionMethodsTest, WalkClassReportsTypeLookupFailure)
{
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef bookRef = m_metaDataImport.AddTypeRef(pBookTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("BookMethod"), MethodSig(ClassType(bookRef)).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeClass bookClass;
    FakeType bookType;
    SetUpClassType(bookType, bookClass, bookTypeDef, ELEMENT_TYPE_CLASS);

    // The class of the type cannot be read.
    bookType.getClassResult = E_FAIL;
    EXPECT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    bookType.getClassResult = S_OK;

    // The module of the class cannot be read.
    bookClass.getModuleResult = E_FAIL;
    EXPECT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    bookClass.getModuleResult = S_OK;

    // The type definition token of the class cannot be read.
    bookClass.getTokenResult = E_FAIL;
    EXPECT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    bookClass.getTokenResult = S_OK;

    // The metadata import of the module cannot be read.
    m_module.metaDataInterfaceResult = E_FAIL;
    EXPECT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    m_module.metaDataInterfaceResult = S_OK;

    // The name of the type definition cannot be read.
    m_metaDataImport.getTypeDefPropsResult = E_FAIL;
    EXPECT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    m_metaDataImport.getTypeDefPropsResult = S_OK;

    // The walk succeeds again once the class of the type is readable.
    ASSERT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), S_OK);
    const std::vector<std::string> expectedNames{"BookMethod"};
    EXPECT_EQ(WalkedNames(), expectedNames);
}

// The walk reports the failure of the class lookup of a base type.
TEST_F(WalkerExtensionMethodsTest, WalkClassReportsBaseTypeLookupFailure)
{
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef bookRef = m_metaDataImport.AddTypeRef(pBookTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("BookMethod"), MethodSig(ClassType(bookRef)).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef, ELEMENT_TYPE_CLASS);
    baseType.getClassResult = E_FAIL;

    FakeClass bookClass;
    FakeType bookType;
    SetUpClassType(bookType, bookClass, bookTypeDef, ELEMENT_TYPE_CLASS);
    bookType.pBase = &baseType;

    EXPECT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
}

// The walk skips an interface implementation whose properties or whose interface type cannot be read, and offers the
// extension method of the interface again once the implementation is readable.
TEST_F(WalkerExtensionMethodsTest, WalkClassIgnoresUnreadableInterfaceImpls)
{
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef interfaceRef = m_metaDataImport.AddTypeRef(pInterfaceTypeName);
    m_metaDataImport.AddInterfaceImpl(bookTypeDef, interfaceRef);
    AddExtensionMethod(m_metaDataImport, container, W("InterfaceMethod"), MethodSig(ClassType(interfaceRef)).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeClass bookClass;
    FakeType bookType;
    SetUpClassType(bookType, bookClass, bookTypeDef, ELEMENT_TYPE_CLASS);

    // The properties of the interface implementation cannot be read.
    m_metaDataImport.getInterfaceImplPropsResult = E_FAIL;
    ASSERT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), S_OK);
    EXPECT_TRUE(m_walked.empty());
    m_metaDataImport.getInterfaceImplPropsResult = S_OK;

    // The name of the interface type cannot be read.
    m_metaDataImport.getTypeRefPropsResult = E_FAIL;
    ASSERT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), S_OK);
    EXPECT_TRUE(m_walked.empty());
    m_metaDataImport.getTypeRefPropsResult = S_OK;

    // The walk succeeds again once the interface of the class is readable.
    ASSERT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), S_OK);
    const std::vector<std::string> expectedNames{"InterfaceMethod"};
    EXPECT_EQ(WalkedNames(), expectedNames);
}

// The walk tolerates a failed enumeration of the interface implementations of the type: the extension methods of
// the interfaces are not offered, and the methods that match the metadata type name are still offered.
TEST_F(WalkerExtensionMethodsTest, WalkClassToleratesInterfaceImplEnumerationFailure)
{
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef interfaceRef = m_metaDataImport.AddTypeRef(pInterfaceTypeName);
    const mdTypeRef bookRef = m_metaDataImport.AddTypeRef(pBookTypeName);
    m_metaDataImport.AddInterfaceImpl(bookTypeDef, interfaceRef);
    AddExtensionMethod(m_metaDataImport, container, W("InterfaceMethod"), MethodSig(ClassType(interfaceRef)).Build());
    AddExtensionMethod(m_metaDataImport, container, W("BookMethod"), MethodSig(ClassType(bookRef)).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    m_metaDataImport.enumInterfaceImplsResult = E_FAIL;

    FakeClass bookClass;
    FakeType bookType;
    SetUpClassType(bookType, bookClass, bookTypeDef, ELEMENT_TYPE_CLASS);

    ASSERT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), S_OK);
    const std::vector<std::string> expectedNames{"BookMethod"};
    EXPECT_EQ(WalkedNames(), expectedNames);
}

// -----------------------------------------------------------------------------
// WalkExtensionMethods() for arrays, strings and primitive types
// -----------------------------------------------------------------------------

// The walk matches the extension methods of a single-dimensional array by the metadata name of the array and by the
// collection interfaces that an array implements.
TEST_F(WalkerExtensionMethodsTest, WalkSzArrayMatchesArrayTypeNameAndCollectionInterfaces)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef listRef = m_metaDataImport.AddTypeRef(pListTypeName);
    const mdTypeRef nonGenericEnumerableRef = m_metaDataImport.AddTypeRef(pNonGenericEnumerableTypeName);
    const mdMethodDef arrayMethod =
        AddExtensionMethod(m_metaDataImport, container, W("ArrayMethod"), MethodSig(SzArrayType({sigInt32})).Build());
    const mdMethodDef listMethod = AddExtensionMethod(
        m_metaDataImport, container, W("ListMethod"),
        MethodSig(GenericInstType(ELEMENT_TYPE_CLASS, listRef, {MethodVarType(0)})).Generic(1).Build());
    const mdMethodDef enumerableMethod = AddExtensionMethod(m_metaDataImport, container, W("EnumerableMethod"),
                                                            MethodSig(ClassType(nonGenericEnumerableRef)).Build());
    AddExtensionMethod(m_metaDataImport, container, W("LongArrayMethod"), MethodSig(SzArrayType({sigInt64})).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeType elementType;
    elementType.elemType = ELEMENT_TYPE_I4;
    FakeType arrayType;
    SetUpArrayType(arrayType, elementType, ELEMENT_TYPE_SZARRAY);

    ASSERT_EQ(Walk(&arrayType, ELEMENT_TYPE_SZARRAY), S_OK);
    const std::vector<std::string> expectedNames{"ArrayMethod", "ListMethod", "EnumerableMethod"};
    EXPECT_EQ(WalkedNames(), expectedNames);

    const std::vector<mdMethodDef> expectedFunctionTokens{arrayMethod, listMethod, enumerableMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);

    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_SZARRAY);
    EXPECT_EQ(m_walked.at(0).args.at(0).metadataTypeName, "int[]");
}

// The walk matches the extension methods of an array of a class by the metadata name of the array.
TEST_F(WalkerExtensionMethodsTest, WalkSzArrayMatchesArrayOfClassTypeName)
{
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef bookRef = m_metaDataImport.AddTypeRef(pBookTypeName);
    const mdTypeRef otherRef = m_metaDataImport.AddTypeRef(pOtherTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("BookArrayMethod"),
                       MethodSig(SzArrayType(ClassType(bookRef))).Build());
    AddExtensionMethod(m_metaDataImport, container, W("OtherArrayMethod"),
                       MethodSig(SzArrayType(ClassType(otherRef))).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeClass bookClass;
    FakeType bookElementType;
    SetUpClassType(bookElementType, bookClass, bookTypeDef, ELEMENT_TYPE_CLASS);

    FakeType arrayType;
    SetUpArrayType(arrayType, bookElementType, ELEMENT_TYPE_SZARRAY);

    ASSERT_EQ(Walk(&arrayType, ELEMENT_TYPE_SZARRAY), S_OK);
    const std::vector<std::string> expectedNames{"BookArrayMethod"};
    EXPECT_EQ(WalkedNames(), expectedNames);
    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).metadataTypeName, "Ns.Book[]");
}

// The walk reports the failure of the lookup of the element type of an array.
TEST_F(WalkerExtensionMethodsTest, WalkSzArrayReportsElementTypeLookupFailure)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("ArrayMethod"), MethodSig(SzArrayType({sigInt32})).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    // The element type of the array is a class that the type does not report.
    FakeType elementType;
    elementType.elemType = ELEMENT_TYPE_CLASS;
    FakeType arrayType;
    SetUpArrayType(arrayType, elementType, ELEMENT_TYPE_SZARRAY);

    EXPECT_EQ(Walk(&arrayType, ELEMENT_TYPE_SZARRAY), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
}

// The walk matches the extension methods of a multi-dimensional array by the metadata name of the array and by the
// non-generic collection interfaces that a multi-dimensional array implements.
TEST_F(WalkerExtensionMethodsTest, WalkArrayMatchesMultiDimensionalTypeName)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef listRef = m_metaDataImport.AddTypeRef(pListTypeName);
    const mdTypeRef nonGenericListRef = m_metaDataImport.AddTypeRef(pNonGenericListTypeName);
    const mdTypeRef nonGenericEnumerableRef = m_metaDataImport.AddTypeRef(pNonGenericEnumerableTypeName);
    const mdMethodDef matrixMethod = AddExtensionMethod(m_metaDataImport, container, W("MatrixMethod"),
                                                        MethodSig(ArrayType({sigInt32}, matrixRank)).Build());
    AddExtensionMethod(m_metaDataImport, container, W("ListMethod"),
                       MethodSig(GenericInstType(ELEMENT_TYPE_CLASS, listRef, {MethodVarType(0)})).Generic(1).Build());
    const mdMethodDef nonGenericListMethod = AddExtensionMethod(m_metaDataImport, container, W("NonGenericListMethod"),
                                                                MethodSig(ClassType(nonGenericListRef)).Build());
    const mdMethodDef enumerableMethod = AddExtensionMethod(m_metaDataImport, container, W("EnumerableMethod"),
                                                            MethodSig(ClassType(nonGenericEnumerableRef)).Build());
    AddExtensionMethod(m_metaDataImport, container, W("ArrayMethod"), MethodSig(SzArrayType({sigInt32})).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeType elementType;
    elementType.elemType = ELEMENT_TYPE_I4;
    FakeType arrayType;
    SetUpArrayType(arrayType, elementType, ELEMENT_TYPE_ARRAY, matrixRank);

    ASSERT_EQ(Walk(&arrayType, ELEMENT_TYPE_ARRAY), S_OK);
    const std::vector<std::string> expectedNames{"MatrixMethod", "NonGenericListMethod", "EnumerableMethod"};
    EXPECT_EQ(WalkedNames(), expectedNames);

    const std::vector<mdMethodDef> expectedFunctionTokens{matrixMethod, nonGenericListMethod, enumerableMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);

    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_ARRAY);
    EXPECT_EQ(m_walked.at(0).args.at(0).metadataTypeName, "int[,]");
}

// The walk matches the extension methods of a string by the element type of the string and by the collection
// interfaces that a string implements, without reading the class of the string.
TEST_F(WalkerExtensionMethodsTest, WalkStringMatchesElementTypeAndCollectionInterfaces)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef enumerableRef = m_metaDataImport.AddTypeRef(pEnumerableTypeName);
    const mdTypeRef nonGenericEnumerableRef = m_metaDataImport.AddTypeRef(pNonGenericEnumerableTypeName);
    const mdTypeRef listRef = m_metaDataImport.AddTypeRef(pListTypeName);
    const mdTypeRef objectRef = m_metaDataImport.AddTypeRef(pObjectTypeName);
    const mdMethodDef stringMethod =
        AddExtensionMethod(m_metaDataImport, container, W("StringMethod"), MethodSig({sigString}).Build());
    AddExtensionMethod(m_metaDataImport, container, W("IntMethod"), MethodSig({sigInt32}).Build());
    AddExtensionMethod(m_metaDataImport, container, W("ObjectMethod"), MethodSig(ClassType(objectRef)).Build());
    const mdMethodDef genericEnumerableMethod = AddExtensionMethod(
        m_metaDataImport, container, W("GenericEnumerableMethod"),
        MethodSig(GenericInstType(ELEMENT_TYPE_CLASS, enumerableRef, {MethodVarType(0)})).Generic(1).Build());
    AddExtensionMethod(m_metaDataImport, container, W("ListMethod"),
                       MethodSig(GenericInstType(ELEMENT_TYPE_CLASS, listRef, {MethodVarType(0)})).Generic(1).Build());
    const mdMethodDef enumerableMethod = AddExtensionMethod(m_metaDataImport, container, W("EnumerableMethod"),
                                                            MethodSig(ClassType(nonGenericEnumerableRef)).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    // The string lookup does not read the class of the type, so a failed class lookup does not fail the walk.
    FakeType stringType;
    stringType.elemType = ELEMENT_TYPE_STRING;
    stringType.getClassResult = E_FAIL;

    ASSERT_EQ(Walk(&stringType, ELEMENT_TYPE_STRING), S_OK);
    const std::vector<std::string> expectedNames{"StringMethod", "GenericEnumerableMethod", "EnumerableMethod"};
    EXPECT_EQ(WalkedNames(), expectedNames);

    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_STRING);
    EXPECT_TRUE(m_walked.at(0).args.at(0).metadataTypeName.empty());

    const std::vector<mdMethodDef> expectedFunctionTokens{stringMethod, genericEnumerableMethod, enumerableMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
}

// The walk matches the extension methods of a primitive element type by the element type only, without reading the
// class of the value.
TEST_F(WalkerExtensionMethodsTest, WalkPrimitiveMatchesElementType)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef bookRef = m_metaDataImport.AddTypeRef(pBookTypeName);
    const mdMethodDef intMethod =
        AddExtensionMethod(m_metaDataImport, container, W("IntMethod"), MethodSig({sigInt32}).Build());
    AddExtensionMethod(m_metaDataImport, container, W("LongMethod"), MethodSig({sigInt64}).Build());
    AddExtensionMethod(m_metaDataImport, container, W("BookMethod"), MethodSig(ClassType(bookRef)).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    // The primitive lookup does not read the class of the value, so a failed class lookup does not fail the walk.
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    intType.getClassResult = E_FAIL;

    ASSERT_EQ(Walk(&intType, ELEMENT_TYPE_I4), S_OK);
    const std::vector<std::string> expectedNames{"IntMethod"};
    EXPECT_EQ(WalkedNames(), expectedNames);

    const std::vector<mdMethodDef> expectedFunctionTokens{intMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);

    // An element type without a matching extension method is offered nothing.
    FakeType boolType;
    boolType.elemType = ELEMENT_TYPE_BOOLEAN;
    ASSERT_EQ(Walk(&boolType, ELEMENT_TYPE_BOOLEAN), S_OK);
    EXPECT_TRUE(m_walked.empty());
}

// -----------------------------------------------------------------------------
// WalkExtensionMethods() callbacks and method data
// -----------------------------------------------------------------------------

// A walk without loaded modules offers nothing and reports success.
TEST_F(WalkerExtensionMethodsTest, WalkWithoutLoadedModulesOffersNothing)
{
    FakeType type;
    type.elemType = ELEMENT_TYPE_BOOLEAN;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_BOOLEAN), S_OK);
    EXPECT_TRUE(m_walked.empty());
}

// The walk reports the complete signature of the offered method: the name, the return type, the parameters with the
// `this` parameter first, the count of the generic parameters and the function of the method.
TEST_F(WalkerExtensionMethodsTest, WalkOffersFullSignatureData)
{
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdTypeRef bookRef = m_metaDataImport.AddTypeRef(pBookTypeName);
    const mdMethodDef wrapMethod =
        AddExtensionMethod(m_metaDataImport, container, W("Wrap"),
                           MethodSig(ClassType(bookRef)).Param({sigInt32}).ReturnType({sigString}).Generic(2).Build());
    SetUpFunction(wrapMethod);
    const mdMethodDef unwrapMethod = AddExtensionMethod(
        m_metaDataImport, container, W("Unwrap"), MethodSig(ClassType(bookRef)).ReturnType(ClassType(bookRef)).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeClass bookClass;
    FakeType bookType;
    SetUpClassType(bookType, bookClass, bookTypeDef, ELEMENT_TYPE_CLASS);

    ASSERT_EQ(Walk(&bookType, ELEMENT_TYPE_CLASS), S_OK);
    ASSERT_EQ(m_walked.size(), 2U);

    const WalkedMethod &wrap = m_walked.at(0);
    EXPECT_FALSE(wrap.isStatic);
    EXPECT_EQ(wrap.name, "Wrap");
    EXPECT_EQ(wrap.genParamCount, 2U);
    EXPECT_EQ(wrap.returnType.elemType, ELEMENT_TYPE_STRING);
    EXPECT_TRUE(wrap.returnType.metadataTypeName.empty());
    ASSERT_EQ(wrap.args.size(), 2U);
    EXPECT_EQ(wrap.args.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(wrap.args.at(0).metadataTypeName, "Ns.Book");
    EXPECT_EQ(wrap.args.at(1).elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(wrap.getFunctionResult, S_OK);
    EXPECT_EQ(wrap.pFunction, static_cast<ICorDebugFunction *>(&m_function));

    const WalkedMethod &unwrap = m_walked.at(1);
    EXPECT_EQ(unwrap.name, "Unwrap");
    EXPECT_EQ(unwrap.genParamCount, 0U);
    EXPECT_EQ(unwrap.returnType.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(unwrap.returnType.metadataTypeName, "Ns.Book");
    ASSERT_EQ(unwrap.args.size(), 1U);
    EXPECT_EQ(unwrap.getFunctionResult, E_FAIL);
    EXPECT_EQ(unwrap.pFunction, nullptr);

    const std::vector<mdMethodDef> expectedFunctionTokens{wrapMethod, unwrapMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(m_function.m_refCount, 1U);
}

// The walk offers every overload of an extension method whose `this` parameter matches, and the caller resolves the
// overload by the parameters of the call.
TEST_F(WalkerExtensionMethodsTest, WalkOffersOverloadsOfSameName)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("Double"), MethodSig({sigInt32}).Build());
    AddExtensionMethod(m_metaDataImport, container, W("Double"), MethodSig({sigInt32}).Param({sigInt32}).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    const std::vector<std::string> expectedNames{"Double", "Double"};
    EXPECT_EQ(WalkedNames(), expectedNames);
    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(1).args.size(), 2U);
}

// The walk stops when the callback reports S_CAN_EXIT, and the walk reports success.
TEST_F(WalkerExtensionMethodsTest, WalkStopsWhenCallbackRequestsExit)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdMethodDef firstMethod =
        AddExtensionMethod(m_metaDataImport, container, W("First"), MethodSig({sigInt32}).Build());
    AddExtensionMethod(m_metaDataImport, container, W("Second"), MethodSig({sigInt32}).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(WalkWithResult(&type, ELEMENT_TYPE_I4, S_CAN_EXIT), S_OK);
    const std::vector<std::string> expectedNames{"First"};
    EXPECT_EQ(WalkedNames(), expectedNames);

    const std::vector<mdMethodDef> expectedFunctionTokens{firstMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
}

// The walk continues to the next method when the callback reports a success code other than S_CAN_EXIT.
TEST_F(WalkerExtensionMethodsTest, WalkContinuesWhenCallbackReportsOtherSuccessCode)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("First"), MethodSig({sigInt32}).Build());
    AddExtensionMethod(m_metaDataImport, container, W("Second"), MethodSig({sigInt32}).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(WalkWithResult(&type, ELEMENT_TYPE_I4, S_FALSE), S_OK);
    const std::vector<std::string> expectedNames{"First", "Second"};
    EXPECT_EQ(WalkedNames(), expectedNames);
}

// The walk reports the failure of the callback and stops the walk.
TEST_F(WalkerExtensionMethodsTest, WalkReportsCallbackFailure)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    AddExtensionMethod(m_metaDataImport, container, W("First"), MethodSig({sigInt32}).Build());
    AddExtensionMethod(m_metaDataImport, container, W("Second"), MethodSig({sigInt32}).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(WalkWithResult(&type, ELEMENT_TYPE_I4, E_FAIL), E_FAIL);
    const std::vector<std::string> expectedNames{"First"};
    EXPECT_EQ(WalkedNames(), expectedNames);
}

// The walk skips a matching method whose metadata cannot be read or whose signature loses the `this` parameter, and
// still offers the other methods of the module.
TEST_F(WalkerExtensionMethodsTest, WalkSkipsMethodsWithUnreadableMetadata)
{
    AddAssemblyExtensionAttribute();
    const mdTypeDef container = AddExtensionContainer(m_metaDataImport, pContainerTypeName);
    const mdMethodDef goodMethod =
        AddExtensionMethod(m_metaDataImport, container, W("Good"), MethodSig({sigInt32}).Build());
    const mdMethodDef removedMethod =
        AddExtensionMethod(m_metaDataImport, container, W("Removed"), MethodSig({sigInt32}).Build());
    const mdMethodDef emptySigMethod =
        AddExtensionMethod(m_metaDataImport, container, W("EmptySig"), MethodSig({sigInt32}).Build());
    const mdMethodDef malformedMethod =
        AddExtensionMethod(m_metaDataImport, container, W("Malformed"), MethodSig({sigInt32}).Build());
    const mdMethodDef noArgMethod =
        AddExtensionMethod(m_metaDataImport, container, W("NoArg"), MethodSig({sigInt32}).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);

    // The metadata of the module changes after the load: the module no longer serves the removed method, the
    // signatures of the other methods become unreadable or lose their parameters.
    m_metaDataImport.m_methodDefs.erase(removedMethod);
    m_metaDataImport.m_methodDefs.at(emptySigMethod).signature.clear();
    m_metaDataImport.m_methodDefs.at(malformedMethod).signature = {sigCallConvDefault};
    m_metaDataImport.m_methodDefs.at(noArgMethod).signature = EmptyMethodSig();

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    const std::vector<std::string> expectedNames{"Good"};
    EXPECT_EQ(WalkedNames(), expectedNames);

    const std::vector<mdMethodDef> expectedFunctionTokens{goodMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
}

// The walk skips a matching method whose name cannot be read and reports success, since the name is read after the
// walk has accepted the cached `this` parameter and the signature of the method.
TEST_F(WalkerExtensionMethodsTest, WalkSkipsMethodWhoseNameCannotBeRead)
{
    m_module.pMetaDataImport = &m_nameFailingMetaDataImport;
    AddExtensionAttribute(m_nameFailingMetaDataImport, m_assemblyImport.assemblyToken);
    const mdTypeDef container = AddExtensionContainer(m_nameFailingMetaDataImport, pContainerTypeName);
    AddExtensionMethod(m_nameFailingMetaDataImport, container, W("Double"), MethodSig({sigInt32}).Build());
    ASSERT_EQ(Walkers::ManagedCallbackLoadModule(&m_module), S_OK);
    EXPECT_EQ(m_nameFailingMetaDataImport.m_refCount, 2U);

    FakeType type;
    type.elemType = ELEMENT_TYPE_I4;
    ASSERT_EQ(Walk(&type, ELEMENT_TYPE_I4), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_module.requestedFunctionTokens.empty());
}

} // unnamed namespace
