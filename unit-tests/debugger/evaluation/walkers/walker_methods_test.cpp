// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Method lookup of the walkers (src/debugger/evaluation/walkers/walker_methods.cpp).
//
// WalkMethods() offers the methods of a type to the callback of the caller. The walker enumerates the method
// definitions of every type of the base chain of the type and offers each method with its UTF-8 name, the static
// flag, the parsed return type and parameters, the count of the generic parameters of a generic method and a
// callback that resolves the function of the method in the module of the type that declares it. The generic type
// arguments of the type are applied to the return type and to the parameters of every method, and a method whose
// signature cannot be read is skipped.
//
// The generic type parameters are collected for each type of the base chain separately, because the VAR numbers of
// a base type refer to its own type arguments.
//
// When the callback requests the fast exit, the walk stops and reports the type it stopped at to the caller that
// asks for the type; a walk that completes reports success and no type.
//
// The metadata of the debuggee is served by MetadataTestUtil::FakeMetaDataImport and the managed debugging API by
// the doubles of unit-tests/metadata/helpers_test_util.h. The metadata imports that derive from the double serve the
// broken metadata that the walker must tolerate. The tests assemble the method signatures from the ECMA-335
// encodings, so the bytes that the walker parses are visible in the tests themselves.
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
using DNCDbg::WSTRING;

using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeFunction;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeType;
using MetadataTestUtil::FakeValue;

// -----------------------------------------------------------------------------
// Test data
// -----------------------------------------------------------------------------

// The names that the tests declare in the metadata of the module: the names of the type definitions of the
// debuggee and the names of the methods of the walked types.
constexpr auto *pBookTypeName = W("Ns.Book");
constexpr auto *pDerivedTypeName = W("Ns.Derived");
constexpr auto *pBaseTypeName = W("Ns.Base");
constexpr auto *pGrandBaseTypeName = W("Ns.GrandBase");
constexpr auto *pListTypeName = W("Ns.List`1");
constexpr auto *pTwoParamListTypeName = W("Ns.List`2");
constexpr auto *pToStringMethodName = W("ToString");
constexpr auto *pAddMethodName = W("Add");
constexpr auto *pCreateMethodName = W("Create");
constexpr auto *pNonAsciiMethodName = W("Сумма");

// The calling convention bytes of the method signatures of the tests (ECMA-335 II.23.2.1): the DEFAULT calling
// convention of a static method, the HASTHIS calling convention of an instance method and the GENERIC flag of a
// method with generic parameters.
constexpr uint8_t sigCallConvDefault = 0x00;
constexpr uint8_t sigCallConvGeneric = 0x10;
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

// The attributes of the methods of the tests: the public instance method and the public static method.
constexpr DWORD publicInstanceMethodAttributes = mdPublic;
constexpr DWORD publicStaticMethodAttributes = mdPublic | mdStatic;

// The length of the long method name of the tests. The name is longer than the stack buffer of
// MetadataName::ReadName(), so the walker reads it into a heap buffer.
constexpr size_t longNameLength = 200;

// The signature size that the metadata of the tests reports behind a null signature pointer.
constexpr ULONG brokenSignatureSize = 4;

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

// Returns the signature bytes of the generic method parameter of the method with the ordinal `ordinal`.
[[nodiscard]] std::vector<uint8_t> MethodVarType(uint32_t ordinal)
{
    std::vector<uint8_t> type;
    AppendElementType(type, ELEMENT_TYPE_MVAR);
    AppendCompressedUint(type, ordinal);
    return type;
}

// Builder of the signature bytes of a method. The method is an instance method of the HASTHIS calling convention
// until the builder makes it static, and it has no generic parameters until the builder makes it generic.
class MethodSig
{
  public:

    // Creates the signature of a method that returns `returnType`.
    explicit MethodSig(std::vector<uint8_t> returnType)
        : m_returnType(std::move(returnType))
    {
    }

    // Makes the method static.
    MethodSig &Static()
    {
        m_isStatic = true;
        return *this;
    }

    // Appends a parameter of the method.
    MethodSig &Param(std::vector<uint8_t> paramType)
    {
        m_params.push_back(std::move(paramType));
        return *this;
    }

    // Makes the method a generic method with `genParamCount` generic parameters.
    MethodSig &Generic(uint32_t genParamCount)
    {
        m_genParamCount = genParamCount;
        return *this;
    }

    // Returns the signature bytes of the method: the calling convention, the count of the generic parameters of a
    // generic method, the count of the parameters, the return type and the parameters.
    [[nodiscard]] std::vector<uint8_t> Build() const
    {
        const bool isGeneric = (m_genParamCount != 0);
        uint8_t callConv = m_isStatic ? sigCallConvDefault : sigCallConvInstance;
        if (isGeneric)
        {
            callConv |= sigCallConvGeneric;
        }

        std::vector<uint8_t> sig{callConv};
        if (isGeneric)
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
    std::vector<uint8_t> m_returnType;
    uint32_t m_genParamCount{0};
    bool m_isStatic{false};
};

// -----------------------------------------------------------------------------
// Metadata builders and test doubles
// -----------------------------------------------------------------------------

// Metadata import that reports a broken signature for the methods that the test lists: GetMethodProps() reports a
// signature of a non-zero size behind a null signature pointer. The metadata of a real module can report a signature
// that cannot be read, and the walker must not follow the null pointer.
class FakeBrokenSignatureMetaDataImport final : public FakeMetaDataImport
{
  public:

    HRESULT STDMETHODCALLTYPE GetMethodProps(mdMethodDef mb, mdTypeDef *pClass, LPWSTR szMethod, ULONG cchMethod,
                                             ULONG *pchMethod, DWORD *pdwAttr, PCCOR_SIGNATURE *ppvSigBlob,
                                             ULONG *pcbSigBlob, ULONG *pulCodeRVA, DWORD *pdwImplFlags) override
    {
        const HRESULT hr = FakeMetaDataImport::GetMethodProps(mb, pClass, szMethod, cchMethod, pchMethod, pdwAttr,
                                                              ppvSigBlob, pcbSigBlob, pulCodeRVA, pdwImplFlags);
        if (FAILED(hr))
        {
            return hr;
        }

        if (std::find(brokenSignatureTokens.cbegin(), brokenSignatureTokens.cend(), mb) != brokenSignatureTokens.cend())
        {
            if (ppvSigBlob != nullptr)
            {
                *ppvSigBlob = nullptr;
            }
            if (pcbSigBlob != nullptr)
            {
                *pcbSigBlob = brokenSignatureSize;
            }
        }

        return hr;
    }

    // The methods whose signature GetMethodProps() reports behind a null signature pointer.
    std::vector<mdMethodDef> brokenSignatureTokens;
};

// Metadata import whose GetMethodProps() fails the read of the name of the methods that the test lists. The metadata
// of a real module can stop serving a method between its enumeration and its name read, and the walker must skip
// such a method.
class FakeNameFailingMetaDataImport final : public FakeMetaDataImport
{
  public:

    HRESULT STDMETHODCALLTYPE GetMethodProps(mdMethodDef mb, mdTypeDef *pClass, LPWSTR szMethod, ULONG cchMethod,
                                             ULONG *pchMethod, DWORD *pdwAttr, PCCOR_SIGNATURE *ppvSigBlob,
                                             ULONG *pcbSigBlob, ULONG *pulCodeRVA, DWORD *pdwImplFlags) override
    {
        if (std::find(nameFailingTokens.cbegin(), nameFailingTokens.cend(), mb) != nameFailingTokens.cend())
        {
            return E_FAIL;
        }

        return FakeMetaDataImport::GetMethodProps(mb, pClass, szMethod, cchMethod, pchMethod, pdwAttr, ppvSigBlob,
                                                  pcbSigBlob, pulCodeRVA, pdwImplFlags);
    }

    // The methods whose name read GetMethodProps() fails.
    std::vector<mdMethodDef> nameFailingTokens;
};

// A method that the callback of WalkMethods() was offered: the arguments passed to the callback and the result of
// the getFunction callback.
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

// The fixture of the method walker tests. The fixture serves the metadata of the module of the debuggee and binds
// the types of the tests to the type definitions of that metadata.
class WalkerMethodsTest : public ::testing::Test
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
    // closed the enumeration of the methods.
    void ExpectNoHeldReferences()
    {
        EXPECT_EQ(m_module.m_refCount, 1U);
        EXPECT_EQ(m_metaDataImport.m_refCount, 1U);
        EXPECT_TRUE(m_metaDataImport.m_enumerations.empty());
    }

    // Records the method that the walk offered to the callback: the arguments of the callback and the function
    // that the getFunction callback resolves for the method.
    void RecordMethod(bool isStatic, const std::string &name, Walkers::ReturnElementType &returnType,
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

    // Returns the callback of the walk, which records the offered method in `m_walked` and reports
    // `callbackResult` for it.
    [[nodiscard]] auto RecordCallback(HRESULT callbackResult)
    {
        return [this, callbackResult](bool isStatic, const std::string &name, Walkers::ReturnElementType &returnType,
                                      std::vector<SigElementType> &args, uint32_t genParamCount,
                                      const Walkers::GetFunctionCallback &getFunction) -> HRESULT
        {
            RecordMethod(isStatic, name, returnType, args, genParamCount, getFunction);
            return callbackResult;
        };
    }

    // Walks the methods of the type `pInputType` and records the offered methods in `m_walked`. The callback of
    // the walk reports `callbackResult` for every method that the walk offers. `ppResultType`, when not null,
    // receives the type that the walk stopped at.
    HRESULT WalkWithResult(ICorDebugType *pInputType, bool walkBaseType, ICorDebugType **ppResultType,
                           HRESULT callbackResult)
    {
        m_walked.clear();

        const auto cb = RecordCallback(callbackResult);
        return Walkers::WalkMethods(pInputType, walkBaseType, ppResultType, cb);
    }

    // Walks the methods of the type and records the offered methods, the callback reporting S_OK for every method.
    HRESULT Walk(ICorDebugType *pInputType, bool walkBaseType)
    {
        return WalkWithResult(pInputType, walkBaseType, nullptr, S_OK);
    }

    // Walks the methods of the exact type of the value and records the offered methods, the callback reporting
    // `callbackResult` for every method.
    HRESULT WalkValueWithResult(ICorDebugValue *pInputValue, bool walkBaseType, HRESULT callbackResult)
    {
        m_walked.clear();

        const auto cb = RecordCallback(callbackResult);
        return Walkers::WalkMethods(pInputValue, walkBaseType, cb);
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

    // The metadata import, the module and the function of the fake debuggee, the metadata import that fails the name
    // read of a method and the metadata import that reports a broken signature for a method.
    FakeMetaDataImport m_metaDataImport;
    FakeNameFailingMetaDataImport m_nameFailingMetaDataImport;
    FakeBrokenSignatureMetaDataImport m_brokenSignatureMetaDataImport;
    FakeModule m_module;
    FakeFunction m_function;

    // The methods that the walk offered to the callback, in the order the walk offered them.
    std::vector<WalkedMethod> m_walked;
};

// -----------------------------------------------------------------------------
// WalkMethods() method data
// -----------------------------------------------------------------------------

// A type without methods offers nothing, so the callback is never called and the walk reports success.
TEST_F(WalkerMethodsTest, WalkTypeWithoutMethodsOffersNothing)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type, false), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_module.requestedFunctionTokens.empty());
    ExpectNoHeldReferences();
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
}

// The walk offers the name, the static flag, the return type and the parameters of an instance method, and the
// getFunction callback resolves the function of the method in the module of the type.
TEST_F(WalkerMethodsTest, WalkOffersMethodData)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef toString = m_metaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Param({sigString}).Build());
    SetUpFunction(toString);

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type, false), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);

    const WalkedMethod &method = m_walked.at(0);
    EXPECT_FALSE(method.isStatic);
    EXPECT_EQ(method.name, "ToString");
    // The walker parses the signature without the names of the types, so the types of the signature have no name.
    EXPECT_EQ(method.returnType.elemType, ELEMENT_TYPE_I4);
    EXPECT_TRUE(method.returnType.metadataTypeName.empty());
    ASSERT_EQ(method.args.size(), 1U);
    EXPECT_EQ(method.args.at(0).elemType, ELEMENT_TYPE_STRING);
    EXPECT_TRUE(method.args.at(0).metadataTypeName.empty());
    EXPECT_EQ(method.genParamCount, 0U);
    EXPECT_EQ(method.getFunctionResult, S_OK);
    EXPECT_EQ(method.pFunction, static_cast<ICorDebugFunction *>(&m_function));

    const std::vector<mdMethodDef> expectedFunctionTokens{toString};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(m_function.m_refCount, 1U);
    ExpectNoHeldReferences();
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
}

// The walk reports a static method as static, the same way as the attributes of the method definition declare it.
TEST_F(WalkerMethodsTest, WalkOffersStaticMethod)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef create = m_metaDataImport.AddMethodDef(typeDef, pCreateMethodName, publicStaticMethodAttributes,
                                                             MethodSig({sigInt32}).Static().Build());
    SetUpFunction(create);

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type, false), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_TRUE(m_walked.at(0).isStatic);
    EXPECT_EQ(m_walked.at(0).name, "Create");
    EXPECT_TRUE(m_walked.at(0).args.empty());
    EXPECT_EQ(m_walked.at(0).getFunctionResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_function));

    const std::vector<mdMethodDef> expectedFunctionTokens{create};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(m_function.m_refCount, 1U);
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk offers every method of the type in metadata token order.
TEST_F(WalkerMethodsTest, WalkOffersEveryMethodOfType)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef toString = m_metaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigString}).Build());
    const mdMethodDef add =
        m_metaDataImport.AddMethodDef(typeDef, pAddMethodName, publicInstanceMethodAttributes,
                                      MethodSig({sigVoid}).Param({sigInt32}).Param({sigString}).Build());
    const mdMethodDef create = m_metaDataImport.AddMethodDef(typeDef, pCreateMethodName, publicStaticMethodAttributes,
                                                             MethodSig({sigInt32}).Static().Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type, false), S_OK);
    const std::vector<std::string> expectedNames{"ToString", "Add", "Create"};
    EXPECT_EQ(WalkedNames(), expectedNames);
    ASSERT_EQ(m_walked.size(), 3U);

    // Each method is offered with the data of its own signature, so the reused buffers do not leak between methods.
    EXPECT_EQ(m_walked.at(0).returnType.elemType, ELEMENT_TYPE_STRING);
    EXPECT_TRUE(m_walked.at(0).args.empty());
    EXPECT_EQ(m_walked.at(1).returnType.elemType, ELEMENT_TYPE_VOID);
    ASSERT_EQ(m_walked.at(1).args.size(), 2U);
    EXPECT_EQ(m_walked.at(1).args.at(0).elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(m_walked.at(1).args.at(1).elemType, ELEMENT_TYPE_STRING);
    EXPECT_EQ(m_walked.at(2).returnType.elemType, ELEMENT_TYPE_I4);
    EXPECT_TRUE(m_walked.at(2).args.empty());
    EXPECT_TRUE(m_walked.at(2).isStatic);

    const std::vector<mdMethodDef> expectedFunctionTokens{toString, add, create};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk reports the count of the generic parameters of a generic method and keeps the generic method
// parameters of its signature, which the caller resolves with the generic method arguments of the call. The
// generic method parameters are kept even when the type declares generic type parameters of its own.
TEST_F(WalkerMethodsTest, WalkOffersGenericMethodParameterCount)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pListTypeName);
    m_metaDataImport.AddMethodDef(typeDef, pAddMethodName, publicInstanceMethodAttributes,
                                  MethodSig(MethodVarType(1)).Generic(2).Param(MethodVarType(0)).Build());

    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.typeParameters = {&intType};

    ASSERT_EQ(Walk(&type, false), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Add");
    EXPECT_EQ(m_walked.at(0).genParamCount, 2U);
    EXPECT_EQ(m_walked.at(0).returnType.elemType, ELEMENT_TYPE_MVAR);
    EXPECT_EQ(m_walked.at(0).returnType.genericElemType, ELEMENT_TYPE_MVAR);
    EXPECT_EQ(m_walked.at(0).returnType.varNum, 1U);
    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_MVAR);
    EXPECT_EQ(m_walked.at(0).args.at(0).genericElemType, ELEMENT_TYPE_MVAR);
    EXPECT_EQ(m_walked.at(0).args.at(0).varNum, 0U);
    EXPECT_EQ(intType.m_refCount, 1U);
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk converts a method name with non-ASCII characters to UTF-8.
TEST_F(WalkerMethodsTest, ConvertsNonAsciiMethodName)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    m_metaDataImport.AddMethodDef(typeDef, pNonAsciiMethodName, publicInstanceMethodAttributes,
                                  MethodSig({sigInt32}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type, false), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Сумма");
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk reads a method name that is longer than the stack buffer of the name reader into a heap buffer and
// offers the whole name.
TEST_F(WalkerMethodsTest, ReadsLongMethodName)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    WSTRING longName = W("T");
    longName.append(longNameLength, W('x'));
    m_metaDataImport.AddMethodDef(typeDef, longName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type, false), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "T" + std::string(longNameLength, 'x'));
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A method whose name cannot be read is skipped, and the walk continues with the other methods of the type.
TEST_F(WalkerMethodsTest, SkipsMethodWithUnreadableName)
{
    // The module of the test serves the metadata import that fails the name read of the first method.
    m_module.pMetaDataImport = &m_nameFailingMetaDataImport;

    const mdTypeDef typeDef = m_nameFailingMetaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef toString = m_nameFailingMetaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());
    const mdMethodDef add = m_nameFailingMetaDataImport.AddMethodDef(
        typeDef, pAddMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());
    m_nameFailingMetaDataImport.nameFailingTokens = {toString};
    SetUpFunction(add);

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type, false), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Add");

    const std::vector<mdMethodDef> expectedFunctionTokens{add};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(m_nameFailingMetaDataImport.m_refCount, 1U);
    EXPECT_TRUE(m_nameFailingMetaDataImport.m_enumerations.empty());
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walker skips the methods whose signature is missing or cannot be parsed, and offers the methods with a
// readable signature.
TEST_F(WalkerMethodsTest, SkipsMethodsWithUnreadableSignature)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    // The method has no signature at all.
    m_metaDataImport.AddMethodDef(typeDef, pToStringMethodName, publicInstanceMethodAttributes, {});
    // The signature has the calling convention byte only, so the count of the parameters is missing.
    m_metaDataImport.AddMethodDef(typeDef, pToStringMethodName, publicInstanceMethodAttributes, {sigCallConvInstance});
    // The signature claims one parameter, but the return type and the parameter are missing.
    m_metaDataImport.AddMethodDef(typeDef, pToStringMethodName, publicInstanceMethodAttributes,
                                  {sigCallConvInstance, 0x01});
    // The signature claims one parameter, but the parameter is missing after the return type.
    m_metaDataImport.AddMethodDef(typeDef, pToStringMethodName, publicInstanceMethodAttributes,
                                  {sigCallConvInstance, 0x01, sigInt32});
    const mdMethodDef add = m_metaDataImport.AddMethodDef(typeDef, pAddMethodName, publicInstanceMethodAttributes,
                                                          MethodSig({sigInt32}).Param({sigString}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type, false), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Add");
    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_STRING);

    const std::vector<mdMethodDef> expectedFunctionTokens{add};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A method whose metadata reports a signature size without the signature bytes is skipped, and the walk does not
// follow the null signature pointer.
TEST_F(WalkerMethodsTest, SkipsMethodWithNullSignature)
{
    // The module of the test serves the metadata import that reports the broken signature.
    m_module.pMetaDataImport = &m_brokenSignatureMetaDataImport;

    const mdTypeDef typeDef = m_brokenSignatureMetaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef broken = m_brokenSignatureMetaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());
    const mdMethodDef add = m_brokenSignatureMetaDataImport.AddMethodDef(
        typeDef, pAddMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());
    m_brokenSignatureMetaDataImport.brokenSignatureTokens = {broken};
    SetUpFunction(add);

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type, false), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Add");
    EXPECT_EQ(m_walked.at(0).getFunctionResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_function));

    const std::vector<mdMethodDef> expectedFunctionTokens{add};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(m_brokenSignatureMetaDataImport.m_refCount, 1U);
    EXPECT_TRUE(m_brokenSignatureMetaDataImport.m_enumerations.empty());
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk applies the generic type arguments of the type to the return type and to the parameters of the methods.
TEST_F(WalkerMethodsTest, AppliesGenericTypeArguments)
{
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pTwoParamListTypeName);
    const mdMethodDef toString = m_metaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig(VarType(0)).Build());
    const mdMethodDef add = m_metaDataImport.AddMethodDef(typeDef, pAddMethodName, publicInstanceMethodAttributes,
                                                          MethodSig({sigVoid}).Param(VarType(1)).Build());

    FakeClass bookClass;
    FakeType bookType;
    SetUpClassType(bookType, bookClass, bookTypeDef);
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.typeParameters = {&bookType, &intType};

    ASSERT_EQ(Walk(&type, false), S_OK);
    ASSERT_EQ(m_walked.size(), 2U);

    // The walker does not read the token of a type argument, and the substitution replaces the reference.
    EXPECT_EQ(m_walked.at(0).returnType.elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(m_walked.at(0).returnType.metadataTypeName, "Ns.Book");
    EXPECT_EQ(m_walked.at(0).returnType.typeToken, mdTokenNil);
    EXPECT_EQ(m_walked.at(0).returnType.genericElemType, ELEMENT_TYPE_END);
    EXPECT_EQ(m_walked.at(0).returnType.varNum, 0U);

    ASSERT_EQ(m_walked.at(1).args.size(), 1U);
    EXPECT_EQ(m_walked.at(1).args.at(0).elemType, ELEMENT_TYPE_I4);
    EXPECT_TRUE(m_walked.at(1).args.at(0).metadataTypeName.empty());

    const std::vector<mdMethodDef> expectedFunctionTokens{toString, add};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    ExpectNoHeldReferences();
    EXPECT_EQ(bookType.m_refCount, 1U);
    EXPECT_EQ(bookClass.m_refCount, 1U);
}

// A method whose parameter refers to a generic type parameter that the type does not declare is skipped, and the
// methods whose parameters can be resolved are offered.
TEST_F(WalkerMethodsTest, SkipsMethodWithUnresolvedGenericArgument)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pListTypeName);
    m_metaDataImport.AddMethodDef(typeDef, pToStringMethodName, publicInstanceMethodAttributes,
                                  MethodSig({sigInt32}).Param(VarType(1)).Build());
    const mdMethodDef add = m_metaDataImport.AddMethodDef(typeDef, pAddMethodName, publicInstanceMethodAttributes,
                                                          MethodSig({sigInt32}).Param(VarType(0)).Build());

    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.typeParameters = {&intType};

    ASSERT_EQ(Walk(&type, false), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Add");
    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_I4);

    const std::vector<mdMethodDef> expectedFunctionTokens{add};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(intType.m_refCount, 1U);
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The failure of the enumeration of the generic type parameters of the type does not fail the walk: the methods
// whose signatures do not refer to the generic type parameters are still offered.
TEST_F(WalkerMethodsTest, WalksMethodsWhenTypeParameterEnumerationFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pListTypeName);
    const mdMethodDef add = m_metaDataImport.AddMethodDef(typeDef, pAddMethodName, publicInstanceMethodAttributes,
                                                          MethodSig({sigInt32}).Param({sigString}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    // The type parameters of the type cannot be enumerated.
    type.enumerateTypeParametersResult = E_FAIL;

    ASSERT_EQ(Walk(&type, false), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Add");
    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_STRING);

    const std::vector<mdMethodDef> expectedFunctionTokens{add};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A method whose return type refers to a generic type parameter that the type does not declare is skipped, and the
// methods whose return type can be resolved are offered.
TEST_F(WalkerMethodsTest, SkipsMethodWithUnresolvedGenericReturnType)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pListTypeName);
    m_metaDataImport.AddMethodDef(typeDef, pToStringMethodName, publicInstanceMethodAttributes,
                                  MethodSig(VarType(1)).Build());
    const mdMethodDef add = m_metaDataImport.AddMethodDef(typeDef, pAddMethodName, publicInstanceMethodAttributes,
                                                          MethodSig(VarType(0)).Build());

    FakeType stringType;
    stringType.elemType = ELEMENT_TYPE_STRING;

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.typeParameters = {&stringType};

    ASSERT_EQ(Walk(&type, false), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "Add");
    EXPECT_EQ(m_walked.at(0).returnType.elemType, ELEMENT_TYPE_STRING);

    const std::vector<mdMethodDef> expectedFunctionTokens{add};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(stringType.m_refCount, 1U);
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The getFunction callback reports the failure of the module to serve the function of a method, and the walk offers
// the other methods.
TEST_F(WalkerMethodsTest, ReportsMissingFunctionOfMethod)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef toString = m_metaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());
    const mdMethodDef add = m_metaDataImport.AddMethodDef(typeDef, pAddMethodName, publicInstanceMethodAttributes,
                                                          MethodSig({sigInt32}).Build());
    // The module serves the function of the second method only.
    SetUpFunction(add);

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type, false), S_OK);
    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).name, "ToString");
    EXPECT_EQ(m_walked.at(0).getFunctionResult, E_FAIL);
    EXPECT_EQ(m_walked.at(0).pFunction, nullptr);
    EXPECT_EQ(m_walked.at(1).name, "Add");
    EXPECT_EQ(m_walked.at(1).getFunctionResult, S_OK);
    EXPECT_EQ(m_walked.at(1).pFunction, static_cast<ICorDebugFunction *>(&m_function));

    const std::vector<mdMethodDef> expectedFunctionTokens{toString, add};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(m_function.m_refCount, 1U);
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// -----------------------------------------------------------------------------
// WalkMethods() base chain
// -----------------------------------------------------------------------------

// The walk offers the methods of the base types as well, the methods of the derived type first.
TEST_F(WalkerMethodsTest, WalksBaseTypes)
{
    const mdTypeDef grandBaseTypeDef = m_metaDataImport.AddTypeDef(pGrandBaseTypeName);
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdTypeRef bookRef = m_metaDataImport.AddTypeRef(pBookTypeName);
    const mdMethodDef derivedMethod = m_metaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());
    const mdMethodDef baseMethod = m_metaDataImport.AddMethodDef(
        baseTypeDef, pAddMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Param({sigString}).Build());
    const mdMethodDef grandBaseMethod =
        m_metaDataImport.AddMethodDef(grandBaseTypeDef, pCreateMethodName, publicStaticMethodAttributes,
                                      MethodSig({sigInt32}).Static().Param(ClassType(bookRef)).Build());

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

    ASSERT_EQ(Walk(&type, true), S_OK);
    const std::vector<std::string> expectedNames{"ToString", "Add", "Create"};
    EXPECT_EQ(WalkedNames(), expectedNames);
    ASSERT_EQ(m_walked.size(), 3U);

    EXPECT_EQ(m_walked.at(0).returnType.elemType, ELEMENT_TYPE_I4);
    ASSERT_EQ(m_walked.at(1).args.size(), 1U);
    EXPECT_EQ(m_walked.at(1).args.at(0).elemType, ELEMENT_TYPE_STRING);
    EXPECT_TRUE(m_walked.at(2).isStatic);
    ASSERT_EQ(m_walked.at(2).args.size(), 1U);
    EXPECT_EQ(m_walked.at(2).args.at(0).elemType, ELEMENT_TYPE_CLASS);
    EXPECT_EQ(m_walked.at(2).args.at(0).metadataTypeName, "Ns.Book");
    EXPECT_EQ(m_walked.at(2).args.at(0).typeToken, bookRef);

    const std::vector<mdMethodDef> expectedFunctionTokens{derivedMethod, baseMethod, grandBaseMethod};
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

// The walk offers the methods of the input type only when the caller does not ask for the base types.
TEST_F(WalkerMethodsTest, DoesNotWalkBaseTypesWhenNotRequested)
{
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef derivedMethod = m_metaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());
    m_metaDataImport.AddMethodDef(baseTypeDef, pAddMethodName, publicInstanceMethodAttributes,
                                  MethodSig({sigInt32}).Build());

    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef);
    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.pBase = &baseType;

    ASSERT_EQ(Walk(&type, false), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "ToString");

    const std::vector<mdMethodDef> expectedFunctionTokens{derivedMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(baseType.m_refCount, 1U);
    EXPECT_EQ(baseClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A type of the base chain without methods does not stop the walk: the walk continues with the methods of the
// base types that follow it.
TEST_F(WalkerMethodsTest, ContinuesWalkPastTypeWithoutMethods)
{
    const mdTypeDef grandBaseTypeDef = m_metaDataImport.AddTypeDef(pGrandBaseTypeName);
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef derivedMethod = m_metaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());
    const mdMethodDef grandBaseMethod = m_metaDataImport.AddMethodDef(
        grandBaseTypeDef, pCreateMethodName, publicStaticMethodAttributes, MethodSig({sigInt32}).Static().Build());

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

    ASSERT_EQ(Walk(&type, true), S_OK);
    const std::vector<std::string> expectedNames{"ToString", "Create"};
    EXPECT_EQ(WalkedNames(), expectedNames);

    const std::vector<mdMethodDef> expectedFunctionTokens{derivedMethod, grandBaseMethod};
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

// The walk collects the generic type parameters of every type of the base chain separately, because the VAR
// numbers of a base type refer to its own type arguments.
TEST_F(WalkerMethodsTest, AppliesGenericTypeArgumentsOfEachBaseType)
{
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(W("Ns.Base`1"));
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(W("Ns.Derived`1"));
    const mdMethodDef derivedMethod = m_metaDataImport.AddMethodDef(
        typeDef, pAddMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Param(VarType(0)).Build());
    const mdMethodDef baseMethod = m_metaDataImport.AddMethodDef(
        baseTypeDef, pAddMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Param(VarType(0)).Build());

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

    ASSERT_EQ(Walk(&type, true), S_OK);
    ASSERT_EQ(m_walked.size(), 2U);
    ASSERT_EQ(m_walked.at(0).args.size(), 1U);
    EXPECT_EQ(m_walked.at(0).args.at(0).elemType, ELEMENT_TYPE_I4);
    ASSERT_EQ(m_walked.at(1).args.size(), 1U);
    EXPECT_EQ(m_walked.at(1).args.at(0).elemType, ELEMENT_TYPE_STRING);

    const std::vector<mdMethodDef> expectedFunctionTokens{derivedMethod, baseMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);

    // The walk released the references that it took to the types, their classes and their type arguments.
    EXPECT_EQ(intType.m_refCount, 1U);
    EXPECT_EQ(stringType.m_refCount, 1U);
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(baseType.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    EXPECT_EQ(baseClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The getFunction callback of a method resolves the function in the module of the type that declares the method, so
// a method of a base type is resolved in the module of the base type.
TEST_F(WalkerMethodsTest, ResolvesFunctionInModuleOfDeclaringType)
{
    // The base type belongs to another module, which serves its own metadata import and the function of the base
    // method.
    FakeMetaDataImport baseMetaDataImport;
    FakeModule baseModule;
    FakeFunction baseFunction;
    baseModule.pMetaDataImport = &baseMetaDataImport;

    const mdTypeDef baseTypeDef = baseMetaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef derivedMethod = m_metaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());
    const mdMethodDef baseMethod = baseMetaDataImport.AddMethodDef(
        baseTypeDef, pAddMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());

    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef);
    baseClass.pModule = &baseModule;
    baseFunction.token = baseMethod;
    baseModule.functions[baseMethod] = &baseFunction;

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.pBase = &baseType;
    SetUpFunction(derivedMethod);

    ASSERT_EQ(Walk(&type, true), S_OK);
    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).name, "ToString");
    EXPECT_EQ(m_walked.at(0).getFunctionResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_function));
    EXPECT_EQ(m_walked.at(1).name, "Add");
    EXPECT_EQ(m_walked.at(1).getFunctionResult, S_OK);
    EXPECT_EQ(m_walked.at(1).pFunction, static_cast<ICorDebugFunction *>(&baseFunction));

    const std::vector<mdMethodDef> expectedFunctionTokens{derivedMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    const std::vector<mdMethodDef> expectedBaseFunctionTokens{baseMethod};
    EXPECT_EQ(baseModule.requestedFunctionTokens, expectedBaseFunctionTokens);

    // The walk released the references that it took to the types, the classes, both modules and their metadata
    // imports.
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(baseType.m_refCount, 1U);
    EXPECT_EQ(m_function.m_refCount, 1U);
    EXPECT_EQ(baseFunction.m_refCount, 1U);
    ExpectNoHeldReferences();
    EXPECT_EQ(baseModule.m_refCount, 1U);
    EXPECT_EQ(baseMetaDataImport.m_refCount, 1U);
    EXPECT_TRUE(baseMetaDataImport.m_enumerations.empty());
}

// A type whose base type cannot be read is the last type of the walk, and the walk reports success.
TEST_F(WalkerMethodsTest, StopsBaseWalkWhenBaseLookupFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef toString = m_metaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.getBaseResult = E_FAIL;

    ASSERT_EQ(Walk(&type, true), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "ToString");

    const std::vector<mdMethodDef> expectedFunctionTokens{toString};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(type.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A type without a base type is the last type of the walk, and the walk reports success.
TEST_F(WalkerMethodsTest, StopsBaseWalkWhenBaseTypeAbsent)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef toString = m_metaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ASSERT_EQ(Walk(&type, true), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "ToString");

    const std::vector<mdMethodDef> expectedFunctionTokens{toString};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A base type whose class cannot be read fails the walk after the methods of the derived type were offered.
TEST_F(WalkerMethodsTest, ReportsBaseTypeLookupFailure)
{
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef derivedMethod = m_metaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());
    m_metaDataImport.AddMethodDef(baseTypeDef, pAddMethodName, publicInstanceMethodAttributes,
                                  MethodSig({sigInt32}).Build());

    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef);
    baseType.getClassResult = E_FAIL;
    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.pBase = &baseType;

    EXPECT_EQ(Walk(&type, true), E_FAIL);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "ToString");

    const std::vector<mdMethodDef> expectedFunctionTokens{derivedMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);

    // The walk released the references that it took to the types and their classes.
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(baseType.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    EXPECT_EQ(baseClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A base type whose own base type cannot be read is the last type of the walk, and the walk reports success.
TEST_F(WalkerMethodsTest, StopsWalkWhenBaseLookupOfBaseTypeFails)
{
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef derivedMethod = m_metaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());
    const mdMethodDef baseMethod = m_metaDataImport.AddMethodDef(
        baseTypeDef, pAddMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());

    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef);
    baseType.getBaseResult = E_FAIL;
    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.pBase = &baseType;

    ASSERT_EQ(Walk(&type, true), S_OK);
    const std::vector<std::string> expectedNames{"ToString", "Add"};
    EXPECT_EQ(WalkedNames(), expectedNames);

    const std::vector<mdMethodDef> expectedFunctionTokens{derivedMethod, baseMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);

    // The walk released the references that it took to the types and their classes.
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(baseType.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    EXPECT_EQ(baseClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// -----------------------------------------------------------------------------
// WalkMethods() failures
// -----------------------------------------------------------------------------

// The walk reports the failure of the class lookup of the type.
TEST_F(WalkerMethodsTest, ReportsClassLookupFailure)
{
    FakeType type;
    type.elemType = ELEMENT_TYPE_CLASS;

    EXPECT_EQ(Walk(&type, false), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(type.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk reports the failure of the module lookup of the class of the type.
TEST_F(WalkerMethodsTest, ReportsModuleLookupFailure)
{
    FakeClass typeClass;
    typeClass.getModuleResult = E_FAIL;
    FakeType type;
    SetUpClassType(type, typeClass, mdTypeDefNil);

    EXPECT_EQ(Walk(&type, false), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk reports the failure of the token lookup of the class of the type.
TEST_F(WalkerMethodsTest, ReportsTokenLookupFailure)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    m_metaDataImport.AddMethodDef(typeDef, pToStringMethodName, publicInstanceMethodAttributes,
                                  MethodSig({sigInt32}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    typeClass.getTokenResult = E_FAIL;

    EXPECT_EQ(Walk(&type, false), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk reports the failure of the metadata lookup of the module of the type.
TEST_F(WalkerMethodsTest, ReportsMetadataLookupFailure)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    m_metaDataImport.AddMethodDef(typeDef, pToStringMethodName, publicInstanceMethodAttributes,
                                  MethodSig({sigInt32}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    // The module has no metadata import to report.
    m_module.pMetaDataImport = nullptr;

    EXPECT_EQ(Walk(&type, false), E_NOINTERFACE);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk reports the failure of the enumeration of the methods of the type.
TEST_F(WalkerMethodsTest, ReportsMethodEnumerationFailure)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    m_metaDataImport.AddMethodDef(typeDef, pToStringMethodName, publicInstanceMethodAttributes,
                                  MethodSig({sigInt32}).Build());
    m_metaDataImport.enumMethodsResult = E_FAIL;

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    EXPECT_EQ(Walk(&type, false), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(typeClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk reports the failure of the metadata of a generic type parameter of the type.
TEST_F(WalkerMethodsTest, ReportsGenericParameterLookupFailure)
{
    const mdTypeDef argTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pListTypeName);
    m_metaDataImport.AddMethodDef(typeDef, pAddMethodName, publicInstanceMethodAttributes,
                                  MethodSig({sigInt32}).Param(VarType(0)).Build());

    FakeClass argClass;
    FakeType argType;
    SetUpClassType(argType, argClass, argTypeDef);
    // The metadata of the type definition of the type argument cannot be read.
    argClass.getTokenResult = E_FAIL;

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.typeParameters = {&argType};

    EXPECT_EQ(Walk(&type, false), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(argType.m_refCount, 1U);
    EXPECT_EQ(argClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// -----------------------------------------------------------------------------
// WalkMethods() value overload
// -----------------------------------------------------------------------------

// The walk of a value resolves the exact type of the value and offers the methods of that type.
TEST_F(WalkerMethodsTest, WalkValueOffersMethodsOfExactType)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef toString = m_metaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());
    SetUpFunction(toString);

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    FakeValue value;
    value.value2.pExactType = &type;

    ASSERT_EQ(WalkValueWithResult(&value, false, S_OK), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "ToString");
    EXPECT_EQ(m_walked.at(0).getFunctionResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_function));

    const std::vector<mdMethodDef> expectedFunctionTokens{toString};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_EQ(m_function.m_refCount, 1U);
    ExpectNoHeldReferences();
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(value.value2.m_refCount, 1U);
}

// The walk of a value walks the base types of the exact type when the caller asks for them.
TEST_F(WalkerMethodsTest, WalkValueWalksBaseTypes)
{
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    m_metaDataImport.AddMethodDef(typeDef, pToStringMethodName, publicInstanceMethodAttributes,
                                  MethodSig({sigInt32}).Build());
    m_metaDataImport.AddMethodDef(baseTypeDef, pAddMethodName, publicInstanceMethodAttributes,
                                  MethodSig({sigInt32}).Build());

    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef);
    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.pBase = &baseType;
    FakeValue value;
    value.value2.pExactType = &type;

    ASSERT_EQ(WalkValueWithResult(&value, true, S_OK), S_OK);
    const std::vector<std::string> expectedNames{"ToString", "Add"};
    EXPECT_EQ(WalkedNames(), expectedNames);
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(baseType.m_refCount, 1U);
    EXPECT_EQ(value.value2.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk of a value stops when the callback requests the fast exit and reports success, since the caller does not
// ask for the type the walk stops at.
TEST_F(WalkerMethodsTest, WalkValueStopsWhenCallbackRequestsExit)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    m_metaDataImport.AddMethodDef(typeDef, pToStringMethodName, publicInstanceMethodAttributes,
                                  MethodSig({sigInt32}).Build());
    m_metaDataImport.AddMethodDef(typeDef, pAddMethodName, publicInstanceMethodAttributes,
                                  MethodSig({sigInt32}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    FakeValue value;
    value.value2.pExactType = &type;

    ASSERT_EQ(WalkValueWithResult(&value, false, S_CAN_EXIT), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "ToString");
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(value.value2.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A value that does not report the exact type interface fails the walk before the first method is offered.
TEST_F(WalkerMethodsTest, ReportsValueWithoutExactTypeInterface)
{
    FakeValue value;
    value.supportValue2 = false;

    EXPECT_EQ(WalkValueWithResult(&value, false, S_OK), E_NOINTERFACE);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_module.requestedFunctionTokens.empty());
    ExpectNoHeldReferences();
}

// The walk reports the failure of the exact type lookup of the value.
TEST_F(WalkerMethodsTest, ReportsExactTypeLookupFailure)
{
    FakeType type;
    FakeValue value;
    value.value2.pExactType = &type;
    value.value2.getExactTypeResult = E_FAIL;

    EXPECT_EQ(WalkValueWithResult(&value, false, S_OK), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_module.requestedFunctionTokens.empty());
    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(value.value2.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// -----------------------------------------------------------------------------
// WalkMethods() callback results
// -----------------------------------------------------------------------------

// The walk stops when the callback reports S_CAN_EXIT, reports S_OK itself and does not walk the base types of the
// type. The caller that asks for the type the walk stops at receives the input type.
TEST_F(WalkerMethodsTest, StopsWalkWhenCallbackRequestsExit)
{
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef toString = m_metaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());
    m_metaDataImport.AddMethodDef(typeDef, pAddMethodName, publicInstanceMethodAttributes,
                                  MethodSig({sigInt32}).Build());
    m_metaDataImport.AddMethodDef(baseTypeDef, pCreateMethodName, publicStaticMethodAttributes,
                                  MethodSig({sigInt32}).Static().Build());

    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef);
    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.pBase = &baseType;

    ToRelease<ICorDebugType> trResultType;
    ASSERT_EQ(WalkWithResult(&type, true, &trResultType, S_CAN_EXIT), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "ToString");

    const std::vector<mdMethodDef> expectedFunctionTokens{toString};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);

    // The result type is the input type, which the caller and the test hold until the caller releases it.
    EXPECT_EQ(trResultType.GetPtr(), static_cast<ICorDebugType *>(&type));
    EXPECT_EQ(type.m_refCount, 2U);
    trResultType.Free();
    EXPECT_EQ(type.m_refCount, 1U);

    // The walk released the references of the type it stopped at, and did not walk the base types.
    EXPECT_EQ(baseType.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk reports the base type as the type it stopped at when the callback requests the fast exit for a method of
// a base type.
TEST_F(WalkerMethodsTest, ReportsBaseTypeWhenCallbackRequestsExitInBaseType)
{
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef baseMethod = m_metaDataImport.AddMethodDef(
        baseTypeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());

    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef);
    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.pBase = &baseType;

    ToRelease<ICorDebugType> trResultType;
    ASSERT_EQ(WalkWithResult(&type, true, &trResultType, S_CAN_EXIT), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "ToString");

    const std::vector<mdMethodDef> expectedFunctionTokens{baseMethod};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);

    EXPECT_EQ(trResultType.GetPtr(), static_cast<ICorDebugType *>(&baseType));
    EXPECT_EQ(baseType.m_refCount, 2U);
    trResultType.Free();
    EXPECT_EQ(baseType.m_refCount, 1U);
    EXPECT_EQ(type.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk leaves the result type of the caller unset and reports success when it completes without the fast exit.
TEST_F(WalkerMethodsTest, KeepsResultTypeUnsetWhenWalkCompletes)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    m_metaDataImport.AddMethodDef(typeDef, pToStringMethodName, publicInstanceMethodAttributes,
                                  MethodSig({sigInt32}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ToRelease<ICorDebugType> trResultType;
    ASSERT_EQ(WalkWithResult(&type, false, &trResultType, S_OK), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(trResultType.GetPtr(), nullptr);
    EXPECT_EQ(type.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walk continues to the next method when the callback reports a success code other than S_CAN_EXIT.
TEST_F(WalkerMethodsTest, ContinuesWhenCallbackReportsOtherSuccessCode)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef toString = m_metaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());
    const mdMethodDef add = m_metaDataImport.AddMethodDef(typeDef, pAddMethodName, publicInstanceMethodAttributes,
                                                          MethodSig({sigInt32}).Build());

    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);

    ToRelease<ICorDebugType> trResultType;
    ASSERT_EQ(WalkWithResult(&type, false, &trResultType, S_FALSE), S_OK);
    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(trResultType.GetPtr(), nullptr);

    const std::vector<mdMethodDef> expectedFunctionTokens{toString, add};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);
    ExpectNoHeldReferences();
}

// The walk reports the failure of the callback and stops the walk, without walking the base types of the type and
// without reporting a result type.
TEST_F(WalkerMethodsTest, ReportsCallbackFailure)
{
    const mdTypeDef baseTypeDef = m_metaDataImport.AddTypeDef(pBaseTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDerivedTypeName);
    const mdMethodDef toString = m_metaDataImport.AddMethodDef(
        typeDef, pToStringMethodName, publicInstanceMethodAttributes, MethodSig({sigInt32}).Build());
    m_metaDataImport.AddMethodDef(typeDef, pAddMethodName, publicInstanceMethodAttributes,
                                  MethodSig({sigInt32}).Build());
    m_metaDataImport.AddMethodDef(baseTypeDef, pCreateMethodName, publicStaticMethodAttributes,
                                  MethodSig({sigInt32}).Static().Build());

    FakeClass baseClass;
    FakeType baseType;
    SetUpClassType(baseType, baseClass, baseTypeDef);
    FakeClass typeClass;
    FakeType type;
    SetUpClassType(type, typeClass, typeDef);
    type.pBase = &baseType;

    ToRelease<ICorDebugType> trResultType;
    ASSERT_EQ(WalkWithResult(&type, true, &trResultType, E_FAIL), E_FAIL);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, "ToString");
    EXPECT_EQ(trResultType.GetPtr(), nullptr);

    const std::vector<mdMethodDef> expectedFunctionTokens{toString};
    EXPECT_EQ(m_module.requestedFunctionTokens, expectedFunctionTokens);

    EXPECT_EQ(type.m_refCount, 1U);
    EXPECT_EQ(baseType.m_refCount, 1U);
    ExpectNoHeldReferences();
}

} // unnamed namespace
