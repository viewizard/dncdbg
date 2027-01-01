// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Indexer lookup of the walkers (src/debugger/evaluation/walkers/walker_indexers.cpp).
//
// WalkIndexers() offers the indexers of a type to the callback of the caller. The walker enumerates the properties
// of every type of the base chain of the type, and a property is an indexer when its getter is an instance method
// with at least one parameter: for such a getter the walker offers the parameter types to the callback, with the
// generic type arguments of the type applied to them, together with a callback that resolves the function of the
// getter in the module of the type. The walker skips a property whose getter is static, takes no parameters or
// cannot be read, and continues with the other properties of the type.
//
// The generic type parameters are collected for each type of the base chain separately, because the VAR numbers of
// a base type refer to its own type arguments.
//
// The metadata of the debuggee is served by MetadataTestUtil::FakeMetaDataImport and the managed debugging API by
// the doubles of unit-tests/metadata/helpers_test_util.h. The tests assemble the getter signatures from the
// ECMA-335 encodings, so the bytes that the walker parses are visible in the tests themselves.
//
// The walker keeps no state between the walks, so the tests check after a walk that the walker released the
// references that it took to the types, their classes, the module and its metadata import.
//
// The walkers namespace is renamed for the tests (see unit-tests/CMakeLists.txt), so the tests share the test
// executable with the tests of the other debugger layers, whose stubs double the walkers.

#include "debugger/evaluation/walkers/walkers.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include "utils/hresult.h"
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
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeType;

// -----------------------------------------------------------------------------
// Test data
// -----------------------------------------------------------------------------

// The names that the tests declare in the metadata of the module: the names of the type definitions of the
// debuggee and the names of the accessors and the property of an indexer.
constexpr auto *pBookTypeName = W("Ns.Book");
constexpr auto *pDerivedTypeName = W("Ns.Derived");
constexpr auto *pBaseTypeName = W("Ns.Base");
constexpr auto *pGrandBaseTypeName = W("Ns.GrandBase");
constexpr auto *pListTypeName = W("Ns.List`1");
constexpr auto *pTwoParamListTypeName = W("Ns.List`2");
constexpr auto *pItemPropertyName = W("Item");
constexpr auto *pGetterMethodName = W("get_Item");
constexpr auto *pSetterMethodName = W("set_Item");

// The calling convention bytes of the getter signatures of the tests (ECMA-335 II.23.2.1): the DEFAULT calling
// convention of a static method and the HASTHIS calling convention of an instance method.
constexpr uint8_t sigCallConvDefault = 0x00;
constexpr uint8_t sigCallConvInstance = 0x20;

// The element type bytes of the primitive types of the signatures of the tests (ECMA-335 II.23.2).
constexpr uint8_t sigVoid = 0x01;
constexpr uint8_t sigInt32 = 0x08;
constexpr uint8_t sigString = 0x0E;

// Tags of the TypeDefOrRefEncoded token encoding (ECMA-335 II.23.2.8).
constexpr uint32_t typeDefTokenTag = 0;
constexpr uint32_t typeRefTokenTag = 1;

// Limits and prefix markers of the compressed unsigned integer encoding (ECMA-335 II.23.2): 0xxxxxxx for one byte,
// 10xxxxxx xxxxxxxx for two bytes and 110xxxxx xxxxxxxx xxxxxxxx xxxxxxxx for four bytes.
constexpr uint32_t compressedUint1ByteMax = 0x7FU;
constexpr uint32_t compressedUint2ByteMax = 0x3FFFU;
constexpr uint32_t compressedUint2BytePrefix = 0x80U;
constexpr uint32_t compressedUint4BytePrefix = 0xC0U;
constexpr uint32_t bitsPerByte = 8;
constexpr uint32_t byteMask = 0xFFU;

// The attributes of the accessors of the indexers of the tests: the public instance accessor, which the walker
// accepts for a getter, and the attributes of the getter that the walker must skip.
constexpr DWORD publicInstanceAccessorAttributes = mdPublic;
constexpr DWORD publicStaticGetterAttributes = mdPublic | mdStatic;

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
// TypeDef and TypeRef tables only.
[[nodiscard]] uint32_t TypeTokenTag(mdToken token)
{
    return (TypeFromToken(token) == mdtTypeRef) ? typeRefTokenTag : typeDefTokenTag;
}

// Appends a TypeDefOrRefEncoded token to `sig`.
void AppendTypeToken(std::vector<uint8_t> &sig, mdToken token)
{
    AppendCompressedUint(sig, (RidFromToken(token) << 2) | TypeTokenTag(token));
}

// Returns the signature bytes of the class `token`.
[[nodiscard]] std::vector<uint8_t> ClassType(mdToken token)
{
    std::vector<uint8_t> type;
    AppendElementType(type, ELEMENT_TYPE_CLASS);
    AppendTypeToken(type, token);
    return type;
}

// Returns the signature bytes of the generic type parameter of the type with the ordinal `ordinal`.
[[nodiscard]] std::vector<uint8_t> VarType(uint32_t ordinal)
{
    std::vector<uint8_t> type;
    AppendElementType(type, ELEMENT_TYPE_VAR);
    AppendCompressedUint(type, ordinal);
    return type;
}

// Builder of the signature bytes of a property accessor. The parameters of an indexer getter are the parameters of
// the indexer, so the builder appends them to the signature after the return type of the accessor.
class AccessorSig
{
  public:

    // Creates the signature of an accessor that returns `returnType`. `callConv` is the calling convention byte of
    // the accessor, the HASTHIS calling convention of an instance accessor by default.
    explicit AccessorSig(std::vector<uint8_t> returnType, uint8_t callConv = sigCallConvInstance)
        : m_callConv(callConv),
          m_returnType(std::move(returnType))
    {
    }

    // Appends a parameter of the accessor.
    AccessorSig &Param(std::vector<uint8_t> paramType)
    {
        m_params.push_back(std::move(paramType));
        return *this;
    }

    // Returns the signature bytes of the accessor: the calling convention, the count of the parameters, the return
    // type and the parameters.
    [[nodiscard]] std::vector<uint8_t> Build() const
    {
        std::vector<uint8_t> sig{m_callConv};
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
    uint8_t m_callConv{sigCallConvInstance};
    std::vector<uint8_t> m_returnType;
};

// -----------------------------------------------------------------------------
// Metadata builders
// -----------------------------------------------------------------------------

// Adds a getter named get_Item with the signature bytes `signature` and the attributes `flags` to the type
// definition `typeDef` and returns the token of the getter.
mdMethodDef AddGetter(FakeMetaDataImport &metaDataImport, mdTypeDef typeDef, std::vector<uint8_t> signature,
                      DWORD flags = publicInstanceAccessorAttributes)
{
    return metaDataImport.AddMethodDef(typeDef, pGetterMethodName, flags, std::move(signature));
}

// Adds a property named Item to the type definition `typeDef` and returns its token. `getter` and `setter` are the
// tokens of the accessors of the property, or the nil token for a property without the accessor, the same way as
// the C# compiler declares the accessors of an indexer.
mdProperty AddItemProperty(FakeMetaDataImport &metaDataImport, mdTypeDef typeDef, mdMethodDef getter,
                           mdMethodDef setter = mdMethodDefNil)
{
    return metaDataImport.AddPropertyDef(typeDef, pItemPropertyName, setter, getter);
}

// Adds an indexer with a getter of the signature bytes `signature` to the type definition `typeDef` and returns the
// token of the getter.
mdMethodDef AddIndexer(FakeMetaDataImport &metaDataImport, mdTypeDef typeDef, std::vector<uint8_t> signature,
                       DWORD flags = publicInstanceAccessorAttributes)
{
    const mdMethodDef getter = AddGetter(metaDataImport, typeDef, std::move(signature), flags);
    AddItemProperty(metaDataImport, typeDef, getter);
    return getter;
}

// An indexer that the callback of WalkIndexers() was offered: the parameters of the getter and the result of the
// getFunction callback.
struct WalkedIndexer
{
    std::vector<SigElementType> args;
    HRESULT getFunctionResult{S_OK};
    ICorDebugFunction *pFunction{nullptr};
};

// The fixture of the indexer walker tests. The fixture serves the metadata of the module of the debuggee and binds
// the types of the tests to the type definitions of that metadata.
class WalkerIndexersTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        m_module.pMetaDataImport = &m_metaDataImport;
    }

    // Binds a type to the type definition `typeDef` of the module: the type reports the class, and the class
    // reports the module and the type definition token, the same way as the managed debugging API reports the type
    // of a value.
    void SetUpClassType(FakeType &type, FakeClass &typeClass, mdTypeDef typeDef,
                        CorElementType elemType = ELEMENT_TYPE_CLASS)
    {
        type.elemType = elemType;
        type.pClass = &typeClass;
        typeClass.pModule = &m_module;
        typeClass.token = typeDef;
    }

    // Reports the function `m_function` for the method `methodDef` of the module, the same way as the managed
    // debugging API reports the function of a method token.
    void SetUpFunction(mdMethodDef methodDef)
    {
        m_function.token = methodDef;
        m_module.functions[methodDef] = &m_function;
    }

    // Expects that the walk released the references that it took to the module and to its metadata import, and
    // closed the enumeration of the properties.
    void ExpectNoHeldReferences()
    {
        EXPECT_EQ(m_module.m_refCount, 1U);
        EXPECT_EQ(m_metaDataImport.m_refCount, 1U);
        EXPECT_TRUE(m_metaDataImport.m_enumerations.empty());
    }

    // Records the indexer that the walk offered to the callback: the parameters of the getter and the function
    // that the getFunction callback resolves for the getter.
    void RecordIndexer(const std::vector<SigElementType> &args, const Walkers::GetFunctionCallback &getFunction)
    {
        WalkedIndexer indexer;
        indexer.args = args;

        ToRelease<ICorDebugFunction> trFunction;
        indexer.getFunctionResult = getFunction(&trFunction);
        indexer.pFunction = trFunction.GetPtr();
        m_walked.push_back(std::move(indexer));
    }

    // Walks the indexers of the type `pInputType` and records the offered indexers in `m_walked`. The callback of
    // the walk reports `callbackResult` for every indexer that the walk offers.
    HRESULT WalkWithResult(ICorDebugType *pInputType, HRESULT callbackResult)
    {
        m_walked.clear();

        const auto cb = [&](std::vector<SigElementType> &args,
                            const Walkers::GetFunctionCallback &getFunction) -> HRESULT
        {
            RecordIndexer(args, getFunction);
            return callbackResult;
        };

        return Walkers::WalkIndexers(pInputType, cb);
    }

    // Walks the indexers of the type and records the offered indexers, the callback reporting S_OK for every
    // indexer.
    HRESULT Walk(ICorDebugType *pInputType)
    {
        return WalkWithResult(pInputType, S_OK);
    }

  public:

    // The metadata import and the module of the fake debuggee, and the function that the module serves for the
    // getter of an indexer.
    FakeMetaDataImport m_metaDataImport;
    FakeModule m_module;
    FakeFunction m_function;

    // The indexers that the walk offered to the callback, in the order the walk offered them.
    std::vector<WalkedIndexer> m_walked;
};

// -----------------------------------------------------------------------------
// WalkIndexers() indexer detection
// -----------------------------------------------------------------------------

// A type without properties has no indexers, so the walk offers nothing and reports success.
TEST_F(WalkerIndexersTest, WalkTypeWithoutPropertiesOffersNothing)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_module.requestedFunctionTokens.empty());
    ExpectNoHeldReferences();
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
}

// A property without a getter cannot be read as an indexer, so the walker skips it and offers the other indexers
// of the type. A property without accessors has no getter either, so the walker skips it the same way.
TEST_F(WalkerIndexersTest, SkipsPropertyWithoutGetter)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef setter = m_metaDataImport.AddMethodDef(
        typeDef, pSetterMethodName, publicInstanceAccessorAttributes, AccessorSig({sigVoid}).Param({sigInt32}).Build());
    AddItemProperty(m_metaDataImport, typeDef, mdMethodDefNil, setter);
    // The property declares no accessors at all, so the metadata reports the nil token as its getter.
    AddItemProperty(m_metaDataImport, typeDef, mdMethodDefNil, mdMethodDefNil);
    const mdMethodDef getter =
        AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigString}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_STRING);

    const std::vector<mdMethodDef> expectedFunctionTokens{getter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    ExpectNoHeldReferences();
}

// An indexer getter cannot be static in C#, so the walker skips a static getter even when it takes parameters.
TEST_F(WalkerIndexersTest, SkipsStaticGetter)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    // The static getter is the only property of the type, so the walk offers nothing at all.
    AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}, sigCallConvDefault).Param({sigInt32}).Build(),
               publicStaticGetterAttributes);

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_module.requestedFunctionTokens.empty());
    ExpectNoHeldReferences();
}

// A property whose instance getter takes no parameters is a plain property, not an indexer, so the walker skips
// it.
TEST_F(WalkerIndexersTest, SkipsGetterWithoutParameters)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    // The plain property is the only property of the type, so the walk offers nothing at all.
    const mdMethodDef plainGetter = AddGetter(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Build());
    AddItemProperty(m_metaDataImport, typeDef, plainGetter);

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_module.requestedFunctionTokens.empty());
    ExpectNoHeldReferences();
}

// The walker skips the getters whose signature is missing or cannot be parsed, and offers the indexers with a
// readable signature.
TEST_F(WalkerIndexersTest, SkipsGettersWithUnreadableSignature)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    // The getter has no signature at all.
    AddIndexer(m_metaDataImport, typeDef, {});
    // The signature claims one parameter, but the return type and the parameter are missing.
    AddIndexer(m_metaDataImport, typeDef, {sigCallConvInstance, 0x01});
    // The signature claims one parameter, but the parameter is missing after the return type.
    AddIndexer(m_metaDataImport, typeDef, {sigCallConvInstance, 0x01, sigInt32});
    // The signature has the calling convention byte only, so the count of the parameters is missing.
    AddIndexer(m_metaDataImport, typeDef, {sigCallConvInstance});
    const mdMethodDef getter =
        AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigString}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_STRING);

    const std::vector<mdMethodDef> expectedFunctionTokens{getter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    ExpectNoHeldReferences();
}

// A property whose getter metadata cannot be read is skipped, and the walk continues with the other properties of
// the type.
TEST_F(WalkerIndexersTest, SkipsPropertyWithUnreadableGetter)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef removedGetter =
        AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigInt32}).Build());
    const mdMethodDef getter =
        AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigString}).Build());

    // The metadata of the type no longer serves the getter of the first indexer.
    m_metaDataImport.m_methodDefs.erase(removedGetter);

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_STRING);

    const std::vector<mdMethodDef> expectedFunctionTokens{getter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    ExpectNoHeldReferences();
}

// A failed read of the properties of a type skips every property of that type and does not fail the walk.
TEST_F(WalkerIndexersTest, SkipsTypeWhenPropertyPropsFail)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigInt32}).Build());
    m_metaDataImport.getPropertyPropsResult = E_FAIL;

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_module.requestedFunctionTokens.empty());
    ExpectNoHeldReferences();
}

// The walker skips an indexer whose parameter refers to a generic type parameter that the type does not declare,
// and offers the indexers whose parameters can be resolved.
TEST_F(WalkerIndexersTest, SkipsIndexerWithUnresolvedGenericParameter)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param(VarType(1)).Build());
    const mdMethodDef getter = AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param(VarType(0)).Build());

    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.typeParameters = {&intType};

    ASSERT_EQ(Walk(&type), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_I4);

    const std::vector<mdMethodDef> expectedFunctionTokens{getter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    ExpectNoHeldReferences();
}

// -----------------------------------------------------------------------------
// WalkIndexers() callback data
// -----------------------------------------------------------------------------

// The walk offers the parameters of the indexer getter and resolves the function of the getter in the module of
// the type.
TEST_F(WalkerIndexersTest, WalkOffersIndexerParameters)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef getter =
        AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigString}).Build());
    SetUpFunction(getter);

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);

    const WalkedIndexer &indexer = m_walked.at(0);
    ASSERT_EQ(indexer.args.size(), 1U);
    EXPECT_EQ(indexer.args.at(0).elemType, ELEMENT_TYPE_STRING);
    // The walker parses the signature without the names of the primitive types, so the parameter has no name.
    EXPECT_TRUE(indexer.args.at(0).metadataTypeName.empty());
    EXPECT_EQ(indexer.args.at(0).typeToken, mdTokenNil);
    EXPECT_EQ(indexer.getFunctionResult, S_OK);
    EXPECT_EQ(indexer.pFunction, static_cast<ICorDebugFunction *>(&m_function));

    const std::vector<mdMethodDef> expectedFunctionTokens{getter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(m_function.m_refCount, 1U);
    ExpectNoHeldReferences();
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
}

// The walk reports the parameters of a multi-parameter indexer in signature order, with the metadata name of a
// class parameter.
TEST_F(WalkerIndexersTest, WalkOffersMultiParameterIndexer)
{
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef getter = AddIndexer(
        m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigInt32}).Param(ClassType(bookTypeDef)).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);

    const WalkedIndexer &indexer = m_walked.at(0);
    ASSERT_EQ(indexer.args.size(), 2U);
    EXPECT_EQ(indexer.args.at(0).elemType, ELEMENT_TYPE_I4);
    EXPECT_TRUE(indexer.args.at(0).metadataTypeName.empty());
    EXPECT_EQ(indexer.args.at(1).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(indexer.args.at(1).metadataTypeName, "Ns.Book");
    EXPECT_EQ(indexer.args.at(1).typeToken, bookTypeDef);

    // The module serves no function for the getter, so the callback resolves none.
    const std::vector<mdMethodDef> expectedFunctionTokens{getter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(indexer.getFunctionResult, E_FAIL);
    EXPECT_EQ(indexer.pFunction, nullptr);
    ExpectNoHeldReferences();
}

// The walk offers every indexer of the type in metadata token order and skips the plain properties of the type.
TEST_F(WalkerIndexersTest, WalkOffersEveryIndexerOfType)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef firstGetter =
        AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigInt32}).Build());
    // The plain property takes no parameters, so the walker skips it.
    const mdMethodDef plainGetter = AddGetter(m_metaDataImport, typeDef, AccessorSig({sigString}).Build());
    AddItemProperty(m_metaDataImport, typeDef, plainGetter);
    const mdMethodDef secondGetter =
        AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigString}).Param({sigString}).Build());
    const mdMethodDef thirdGetter =
        AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigInt32}).Param({sigString}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type), S_OK);
    ASSERT_EQ(m_walked.size(), 3U);
    EXPECT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(1).args.size(), 1U);
    EXPECT_EQ(m_walked.at(2).args.size(), 2U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(m_walked.at(1).args.at(0).elemType, ELEMENT_TYPE_STRING);
    EXPECT_EQ(m_walked.at(2).args.at(0).elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(m_walked.at(2).args.at(1).elemType, ELEMENT_TYPE_STRING);

    const std::vector<mdMethodDef> expectedFunctionTokens{firstGetter, secondGetter, thirdGetter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    ExpectNoHeldReferences();
}

// The walk applies the generic type arguments of the type to the parameters of the indexer getters.
TEST_F(WalkerIndexersTest, AppliesGenericTypeArguments)
{
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pTwoParamListTypeName);
    const mdMethodDef firstGetter =
        AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param(VarType(0)).Build());
    const mdMethodDef secondGetter =
        AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param(VarType(1)).Build());

    FakeClass bookClass;
    FakeType bookType;
    SetUpClassType(bookType, bookClass, bookTypeDef);
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.typeParameters = {&bookType, &intType};

    ASSERT_EQ(Walk(&type), S_OK);
    ASSERT_EQ(m_walked.size(), 2U);

    const WalkedIndexer &first = m_walked.at(0);
    ASSERT_EQ(first.args.size(), 1U);
    EXPECT_EQ(first.args.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(first.args.at(0).metadataTypeName, "Ns.Book");
    // The walker does not read the token of a type argument, and the substitution replaces the reference.
    EXPECT_EQ(first.args.at(0).typeToken, mdTokenNil);
    EXPECT_EQ(first.args.at(0).genericElemType, ELEMENT_TYPE_END);
    EXPECT_EQ(first.args.at(0).varNum, 0U);

    const WalkedIndexer &second = m_walked.at(1);
    ASSERT_EQ(second.args.size(), 1U);
    EXPECT_EQ(second.args.at(0).elemType, ELEMENT_TYPE_I4);
    EXPECT_TRUE(second.args.at(0).metadataTypeName.empty());

    const std::vector<mdMethodDef> expectedFunctionTokens{firstGetter, secondGetter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    ExpectNoHeldReferences();
    EXPECT_EQ(bookType.m_refCount, 1U);
    EXPECT_EQ(bookClass.m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// WalkIndexers() base chain
// -----------------------------------------------------------------------------

// The walk offers the indexers of the base types as well, the indexers of the derived type first.
TEST_F(WalkerIndexersTest, WalksBaseTypes)
{
    const mdTypeDef grandBaseTypeDef = m_metaDataImport.AddTypeDef(pGrandBaseTypeName);
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdTypeRef bookRef = m_metaDataImport.AddTypeRef(pBookTypeName);
    const mdMethodDef getter = AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigInt32}).Build());
    const mdMethodDef baseGetter =
        AddIndexer(m_metaDataImport, baseTypeDef, AccessorSig({sigInt32}).Param({sigString}).Build());
    const mdMethodDef grandBaseGetter =
        AddIndexer(m_metaDataImport, grandBaseTypeDef, AccessorSig({sigInt32}).Param(ClassType(bookRef)).Build());

    FakeClass grandBaseClass;
    FakeType grandBaseType;
    SetUpClassType(grandBaseType, grandBaseClass, grandBaseTypeDef);
    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef);
    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    baseType.pBase = &grandBaseType;
    type.pBase = &baseType;

    ASSERT_EQ(Walk(&type), S_OK);
    ASSERT_EQ(m_walked.size(), 3U);

    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_I4);
    ASSERT_EQ(m_walked.at(1).args.size(), 1U);
    EXPECT_EQ(m_walked.at(1).args.at(0).elemType, ELEMENT_TYPE_STRING);
    ASSERT_EQ(m_walked.at(2).args.size(), 1U);
    EXPECT_EQ(m_walked.at(2).args.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(m_walked.at(2).args.at(0).metadataTypeName, "Ns.Book");
    EXPECT_EQ(m_walked.at(2).args.at(0).typeToken, bookRef);

    const std::vector<mdMethodDef> expectedFunctionTokens{getter, baseGetter, grandBaseGetter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);

    // The walk released the references that it took to the types, the classes, the module and the metadata import.
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(baseType.m_refCount, 1U);
    EXPECT_EQ(grandBaseType.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    EXPECT_EQ(baseClass.m_refCount, 1U);
    EXPECT_EQ(grandBaseClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The getFunction callback of an indexer resolves the function of the getter in the module of the type that declares
// the getter, so an indexer of a base type is resolved in the module of the base type.
TEST_F(WalkerIndexersTest, ResolvesGetterFunctionInModuleOfDeclaringType)
{
    // The base type belongs to another module, which serves its own metadata import and the function of the base
    // indexer.
    FakeMetaDataImport baseMetaDataImport;
    FakeModule baseModule;
    FakeFunction baseFunction;
    baseModule.pMetaDataImport = &baseMetaDataImport;

    const mdTypeDef baseTypeDef = baseMetaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef getter = AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigInt32}).Build());
    const mdMethodDef baseGetter =
        AddIndexer(baseMetaDataImport, baseTypeDef, AccessorSig({sigInt32}).Param({sigString}).Build());

    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef);
    baseClass.pModule = &baseModule;
    baseFunction.token = baseGetter;
    baseModule.functions[baseGetter] = &baseFunction;

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.pBase = &baseType;
    SetUpFunction(getter);

    ASSERT_EQ(Walk(&type), S_OK);
    ASSERT_EQ(m_walked.size(), 2U);

    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(m_walked.at(0).getFunctionResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_function));
    ASSERT_EQ(m_walked.at(1).args.size(), 1U);
    EXPECT_EQ(m_walked.at(1).args.at(0).elemType, ELEMENT_TYPE_STRING);
    EXPECT_EQ(m_walked.at(1).getFunctionResult, S_OK);
    EXPECT_EQ(m_walked.at(1).pFunction, static_cast<ICorDebugFunction *>(&baseFunction));

    const std::vector<mdMethodDef> expectedFunctionTokens{getter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    const std::vector<mdMethodDef> expectedBaseFunctionTokens{baseGetter};
    EXPECT_EQ(baseModule.requestedFunctionTokens, expectedBaseFunctionTokens);

    // The walk released the references that it took to the types, the classes, both modules and their metadata
    // imports.
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(baseType.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    EXPECT_EQ(baseClass.m_refCount, 1U);
    EXPECT_EQ(m_function.m_refCount, 1U);
    EXPECT_EQ(baseFunction.m_refCount, 1U);
    ExpectNoHeldReferences();
    EXPECT_EQ(baseModule.m_refCount, 1U);
    EXPECT_EQ(baseMetaDataImport.m_refCount, 1U);
}

// The walk collects the generic type parameters of every type of the base chain separately, because the VAR
// numbers of a base type refer to its own type arguments.
TEST_F(WalkerIndexersTest, AppliesGenericTypeArgumentsOfEachBaseType)
{
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(W("Ns.Base`1"));
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(W("Ns.Derived`1"));
    const mdMethodDef getter = AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param(VarType(0)).Build());
    const mdMethodDef baseGetter =
        AddIndexer(m_metaDataImport, baseTypeDef, AccessorSig({sigInt32}).Param(VarType(0)).Build());

    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;
    FakeType stringType;
    stringType.elemType = ELEMENT_TYPE_STRING;

    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef);
    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.pBase = &baseType;
    type.typeParameters = {&intType};
    baseType.typeParameters = {&stringType};

    ASSERT_EQ(Walk(&type), S_OK);
    ASSERT_EQ(m_walked.size(), 2U);

    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_I4);
    ASSERT_EQ(m_walked.at(1).args.size(), 1U);
    EXPECT_EQ(m_walked.at(1).args.at(0).elemType, ELEMENT_TYPE_STRING);

    const std::vector<mdMethodDef> expectedFunctionTokens{getter, baseGetter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    ExpectNoHeldReferences();
}

// A type whose base type cannot be read is the last type of the walk, and the walk reports success.
TEST_F(WalkerIndexersTest, StopsBaseWalkWhenBaseLookupFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef getter = AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigInt32}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.getBaseResult = E_FAIL;

    ASSERT_EQ(Walk(&type), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);

    const std::vector<mdMethodDef> expectedFunctionTokens{getter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(type.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A base type whose class cannot be read fails the walk after the indexers of the derived type were offered.
TEST_F(WalkerIndexersTest, ReportsBaseTypeLookupFailure)
{
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef getter = AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigInt32}).Build());

    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef);
    baseType.getClassResult = E_FAIL;
    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.pBase = &baseType;

    EXPECT_EQ(Walk(&type), E_FAIL);
    ASSERT_EQ(m_walked.size(), 1U);
    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_I4);

    const std::vector<mdMethodDef> expectedFunctionTokens{getter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);

    // The walk released the references that it took to the types and their classes.
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(baseType.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    EXPECT_EQ(baseClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A base type whose own base type cannot be read is the last type of the walk, and the walk reports success.
TEST_F(WalkerIndexersTest, StopsWalkWhenBaseLookupOfBaseTypeFails)
{
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef getter = AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigInt32}).Build());
    const mdMethodDef baseGetter =
        AddIndexer(m_metaDataImport, baseTypeDef, AccessorSig({sigInt32}).Param({sigString}).Build());

    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef);
    baseType.getBaseResult = E_FAIL;
    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.pBase = &baseType;

    ASSERT_EQ(Walk(&type), S_OK);
    ASSERT_EQ(m_walked.size(), 2U);
    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_I4);
    ASSERT_EQ(m_walked.at(1).args.size(), 1U);
    EXPECT_EQ(m_walked.at(1).args.at(0).elemType, ELEMENT_TYPE_STRING);

    const std::vector<mdMethodDef> expectedFunctionTokens{getter, baseGetter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);

    // The walk released the references that it took to the types and their classes.
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(baseType.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    EXPECT_EQ(baseClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// -----------------------------------------------------------------------------
// WalkIndexers() failures
// -----------------------------------------------------------------------------

// The walk reports the failure of the class lookup of the type.
TEST_F(WalkerIndexersTest, ReportsClassLookupFailure)
{
    FakeType type;
    type.elemType = ELEMENT_TYPE_CLASS;

    EXPECT_EQ(Walk(&type), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(type.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk reports the failure of the module lookup of the class of the type.
TEST_F(WalkerIndexersTest, ReportsModuleLookupFailure)
{
    FakeClass typeClass;
    typeClass.getModuleResult = E_FAIL;
    FakeType type;
    SetUpClassType(type, typeClass, mdTypeDefNil);

    EXPECT_EQ(Walk(&type), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk reports the failure of the token lookup of the class of the type.
TEST_F(WalkerIndexersTest, ReportsTokenLookupFailure)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigInt32}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    typeClass.getTokenResult = E_FAIL;

    EXPECT_EQ(Walk(&type), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk reports the failure of the metadata lookup of the module of the type.
TEST_F(WalkerIndexersTest, ReportsMetadataLookupFailure)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigInt32}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    // The module has no metadata import to report.
    m_module.pMetaDataImport = nullptr;

    EXPECT_EQ(Walk(&type), E_NOINTERFACE);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk reports the failure of the enumeration of the properties of the type.
TEST_F(WalkerIndexersTest, ReportsPropertyEnumerationFailure)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigInt32}).Build());
    m_metaDataImport.enumPropertiesResult = E_FAIL;

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    EXPECT_EQ(Walk(&type), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk reports the failure of the metadata of a generic type parameter of the type.
TEST_F(WalkerIndexersTest, ReportsGenericParameterLookupFailure)
{
    const mdTypeDef argTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pListTypeName);
    AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param(VarType(0)).Build());

    FakeClass argClass;
    FakeType argType;
    SetUpClassType(argType, argClass, argTypeDef);
    // The metadata of the type definition of the type argument cannot be read.
    argClass.getTokenResult = E_FAIL;

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.typeParameters = {&argType};

    EXPECT_EQ(Walk(&type), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(argType.m_refCount, 1U);
    EXPECT_EQ(argClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// -----------------------------------------------------------------------------
// WalkIndexers() callback results
// -----------------------------------------------------------------------------

// The walk stops when the callback reports S_CAN_EXIT, reports S_CAN_EXIT itself and does not walk the base types
// of the type.
TEST_F(WalkerIndexersTest, StopsWalkWhenCallbackRequestsExit)
{
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef getter = AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigInt32}).Build());
    AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigString}).Build());
    AddIndexer(m_metaDataImport, baseTypeDef, AccessorSig({sigInt32}).Param({sigInt32}).Build());

    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef);
    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.pBase = &baseType;

    ASSERT_EQ(WalkWithResult(&type, S_CAN_EXIT), S_CAN_EXIT);
    ASSERT_EQ(m_walked.size(), 1U);
    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_I4);

    const std::vector<mdMethodDef> expectedFunctionTokens{getter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);

    // The walk released the references of the type it stopped at.
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(baseType.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk continues to the next indexer when the callback reports a success code other than S_CAN_EXIT.
TEST_F(WalkerIndexersTest, ContinuesWhenCallbackReportsOtherSuccessCode)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef firstGetter =
        AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigInt32}).Build());
    const mdMethodDef secondGetter =
        AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigString}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(WalkWithResult(&type, S_FALSE), S_OK);
    ASSERT_EQ(m_walked.size(), 2U);

    const std::vector<mdMethodDef> expectedFunctionTokens{firstGetter, secondGetter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    ExpectNoHeldReferences();
}

// The walk reports the failure of the callback and stops the walk, without walking the base types of the type.
TEST_F(WalkerIndexersTest, ReportsCallbackFailure)
{
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef getter = AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigInt32}).Build());
    AddIndexer(m_metaDataImport, typeDef, AccessorSig({sigInt32}).Param({sigString}).Build());
    AddIndexer(m_metaDataImport, baseTypeDef, AccessorSig({sigInt32}).Param({sigInt32}).Build());

    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef);
    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.pBase = &baseType;

    ASSERT_EQ(WalkWithResult(&type, E_FAIL), E_FAIL);
    ASSERT_EQ(m_walked.size(), 1U);

    const std::vector<mdMethodDef> expectedFunctionTokens{getter};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);

    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(baseType.m_refCount, 1U);
    ExpectNoHeldReferences();
}

} // unnamed namespace
