// Copyright (c) 2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Stack variable walking of the walkers (src/debugger/evaluation/walkers/walker_stackvars.cpp).
//
// WalkStackVars() offers the variables of a stack frame to the callback of the caller, in the same order as the
// debugger of Visual Studio Code: "this", the arguments of the method, its local variables, the local constants of
// the PDB, the fields of the compiler generated class of an async method or of a lambda, and the primary constructor
// parameter fields of the class of "this". Each variable is offered with its UTF-8 name and a callback that resolves
// the value of the variable, so the caller resolves the values of only the variables it shows.
//
// The walker takes the frame of the stopped thread through the frames layer, reads the function of the frame, its
// module, the metadata of the module and the IL offset where the execution stopped, and reports nothing when the
// offset is not mapped to the method. The walker releases the frame after it offers a variable and takes the frame
// again when the callback resolves the value of the next variable, because the eval call of the callback can neuter
// the frame.
//
// An argument or a local variable whose value the debugger cannot read is still offered, so the caller reports the
// variable as unavailable at the instruction pointer. The fallback type name of an argument comes from the signature
// of the method, which the walker parses at most once, and only when the caller asks for the fallback name. A local
// variable of a display class is not offered: the walker offers the fields of the display class object instead. The
// walker keeps the names of the offered variables in a set, so a name is never offered twice: the constants of the
// PDB, the fields of the generated classes and the primary constructor parameter fields are checked against the
// names of the arguments, of the locals and of the fields that the walk offered before.
//
// The metadata of the debuggee is served by MetadataTestUtil::FakeMetaDataImport, the managed debugging API by the
// doubles of unit-tests/metadata/helpers_test_util.h, and the frame of the debuggee by the doubles of
// walker_stackvars_test_util.h. The helpers that the walker calls are replaced by the doubles of
// walker_stackvars_test_stub.cpp, so the tests configure the results the walker receives from the frames layer, the
// evaluation helpers, the debug info layer and the generated class fields walk.
//
// The tests assemble the method signatures and the constant signatures from the ECMA-335 encodings, so the bytes
// that the walker passes to the signature parser are visible in the tests themselves.
//
// The stack variables walker and its tests are compiled with the names of the doubled layers renamed (see
// unit-tests/CMakeLists.txt), so the tests share the test executable with the tests of the other debugger layers,
// whose stubs double the walkers.

#include "debugger/evaluation/walkers/walkers.h"
#include "debuginfo/pdb.h"
#include "unit-tests/debugger/evaluation/walkers/walker_stackvars_test_util.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <utility>
#include <vector>

namespace
{

namespace Walkers = DNCDbg::Walkers;

using DNCDbg::FrameLevel;
using DNCDbg::S_CAN_EXIT;
using DNCDbg::ToRelease;
using DNCDbg::WSTRING;
using DNCDbg::PDB::LocalConstant;

using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeFunction;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeThread;
using MetadataTestUtil::FakeValue;

using WalkerStackVarsTestUtil::FakeFrame;
using WalkerStackVarsTestUtil::GetStub;
using WalkerStackVarsTestUtil::WalkerStackVarsStub;

// -----------------------------------------------------------------------------
// Test data
// -----------------------------------------------------------------------------

// The names that the tests declare in the metadata of the module: the names of the type definitions of the debuggee
// and the names of the methods that the frames of the tests execute.
constexpr auto *pBookTypeName = W("Ns.Book");
constexpr auto *pUserTypeName = W("Ns.Worker");
constexpr auto *pStateMachineTypeName = W("Ns.Worker+<RunAsync>d__3");
constexpr auto *pDisplayClassTypeName = W("Ns.Worker+<>c");
constexpr auto *pRunMethodName = W("Run");
constexpr auto *pMoveNextMethodName = W("MoveNext");
constexpr auto *pLambdaMethodName = W("<Run>b__0_0");

// The names of the parameters, of the local variables and of the constants of the tests.
constexpr auto *pTitleParameterName = W("title");
constexpr auto *pCountParameterName = W("count");
constexpr auto *pSumLocalName = W("sum");
constexpr auto *pTempLocalName = W("temp");
constexpr auto *pTotalConstantName = W("total");
constexpr auto *pTextConstantName = W("text");

// The names of the compiler generated local variables, constants and fields of the tests: a display class local
// variable, a hoisted local variable or field, a synthesized constant, the primary constructor parameter fields of
// the class of the tests and a second primary constructor parameter field that has the name of the first one.
constexpr auto *pDisplayClassLocalName = W("<>8__1");
constexpr auto *pHoistedLocalName = W("<sum>5__1");
constexpr auto *pSynthesizedConstantName = W("<>9__0_0");
constexpr auto *pTitleFieldName = W("<title>P");
constexpr auto *pAgeFieldName = W("<age>P");
constexpr auto *pRepeatedTitleFieldName = W("<title>P__1");

// The names of the fields of the class of the tests that are not primary constructor parameter fields: a static
// field, a literal field and a field with a normal name.
constexpr auto *pStaticFieldName = W("cache");
constexpr auto *pLiteralFieldName = W("serial");
constexpr auto *pNormalFieldName = W("items");

// The size of the stack buffer that the metadata name reader uses for a name: a longer name is read into a heap
// buffer of the reported size.
constexpr size_t stackNameChars = 128;

// The attributes of the methods of the tests: the public instance method and the public static method, and the
// attributes of the fields of the tests: the public instance field, the public static field and the public literal
// field.
constexpr DWORD publicInstanceMethodAttributes = mdPublic;
constexpr DWORD publicStaticMethodAttributes = mdPublic | mdStatic;
constexpr DWORD publicInstanceFieldAttributes = fdPublic;
constexpr DWORD publicStaticFieldAttributes = fdPublic | fdStatic;
constexpr DWORD publicLiteralFieldAttributes = fdPublic | fdLiteral;

// The calling convention bytes of the method signatures of the tests (ECMA-335 II.23.2.1): the DEFAULT calling
// convention of a static method and the HASTHIS calling convention of an instance method.
constexpr uint8_t sigCallConvDefault = 0x00;
constexpr uint8_t sigCallConvInstance = 0x20;

// The element type bytes of the types of the signatures of the tests (ECMA-335 II.23.2), and the element type byte
// that no type of a method signature uses, which fails the parse of a signature.
constexpr uint8_t sigVoid = 0x01;
constexpr uint8_t sigInt32 = 0x08;
constexpr uint8_t sigString = 0x0E;
constexpr uint8_t sigUnknownElementType = 0xFF;

// Tags of the TypeDefOrRefEncoded token encoding (ECMA-335 II.23.2.8).
constexpr uint32_t typeDefTokenTag = 0;

// Limits and prefix markers of the compressed unsigned integer encoding (ECMA-335 II.23.2): 0xxxxxxx for one byte,
// 10xxxxxx xxxxxxxx for two bytes and 110xxxxx xxxxxxxx xxxxxxxx xxxxxxxx for four bytes.
constexpr uint32_t compressedUint1ByteMax = 0x7FU;
constexpr uint32_t compressedUint2ByteMax = 0x3FFFU;
constexpr uint32_t compressedUint2BytePrefix = 0x80U;
constexpr uint32_t compressedUint4BytePrefix = 0xC0U;
constexpr uint32_t bitsPerByte = 8;
constexpr uint32_t byteMask = 0xFFU;

// The frame level and the IL offset of the frame of the tests.
constexpr uint32_t walkFrameLevel = 3;
constexpr uint32_t currentIlOffset = 0x0E;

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

// Appends a TypeDefOrRefEncoded token of the type definition `token` to `sig`. The tests encode the tokens of the
// TypeDef table only.
void AppendTypeDefToken(std::vector<uint8_t> &sig, mdTypeDef token)
{
    AppendCompressedUint(sig, (RidFromToken(token) << 2) | typeDefTokenTag);
}

// Returns the signature bytes of a parameter of the type definition `token`.
[[nodiscard]] std::vector<uint8_t> ClassType(mdTypeDef token)
{
    std::vector<uint8_t> type;
    AppendElementType(type, ELEMENT_TYPE_CLASS);
    AppendTypeDefToken(type, token);
    return type;
}

// Builder of the signature bytes of a method. The method is an instance method of the HASTHIS calling convention
// until the builder makes it static, and it returns void.
class MethodSig
{
  public:

    // Appends a parameter of the method.
    MethodSig &Param(std::vector<uint8_t> paramType)
    {
        m_params.push_back(std::move(paramType));
        return *this;
    }

    // Makes the method static.
    MethodSig &Static()
    {
        m_callConv = sigCallConvDefault;
        return *this;
    }

    // Returns the signature bytes of the method: the calling convention, the count of the parameters, the return type
    // and the parameters.
    [[nodiscard]] std::vector<uint8_t> Build() const
    {
        std::vector<uint8_t> sig{m_callConv};
        AppendCompressedUint(sig, static_cast<uint32_t>(m_params.size()));
        sig.push_back(sigVoid);
        for (const std::vector<uint8_t> &paramType : m_params)
        {
            sig.insert(sig.end(), paramType.cbegin(), paramType.cend());
        }
        return sig;
    }

  private:

    std::vector<std::vector<uint8_t>> m_params;
    uint8_t m_callConv{sigCallConvInstance};
};

// -----------------------------------------------------------------------------
// Test fixture
// -----------------------------------------------------------------------------

// A variable that the walk of the frame offered to the callback: the name of the variable, the result of the
// getValue callback, the value and the fallback type name that it reported.
struct WalkedVariable
{
    std::string name;
    HRESULT getValueResult{S_OK};
    ICorDebugValue *pValue{nullptr};
    std::string fallbackTypeName;
};

// The fixture of the stack variables walker tests. The fixture serves the metadata of the module of the debuggee,
// binds the frame of the tests to the function of the method of the test and handles the walk of the frame. The
// fixture clears the state of the test doubles before and after every test, so the results that a test configures and
// the objects that a test wires together do not outlive it.
class WalkerStackVarsTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = WalkerStackVarsStub{};

        m_module.pMetaDataImport = &m_metaDataImport;
        m_function.pModule = &m_module;
        m_function.pClass = &m_class;
        m_class.pModule = &m_module;
        m_frame.pFunction = &m_function;
        m_frame.ilOffset = currentIlOffset;
        GetStub().pFrame = &m_frame;
    }

    void TearDown() override
    {
        GetStub() = WalkerStackVarsStub{};
    }

    // Binds the frame of the tests to the method with the name `pName`, the attributes `flags` and the signature
    // bytes `signature` of the type definition `typeDef` of the module, and returns the token of the method.
    mdMethodDef SetUpMethod(mdTypeDef typeDef, const WCHAR *pName, std::vector<uint8_t> signature,
                            DWORD flags = publicInstanceMethodAttributes)
    {
        const mdMethodDef methodDef = m_metaDataImport.AddMethodDef(typeDef, pName, flags, std::move(signature));
        m_function.token = methodDef;
        m_class.token = typeDef;
        return methodDef;
    }

    // Adds an argument of the frame: the value of the argument with the index `index`, which is the index of the
    // argument of the method, the argument 0 of an instance method being the "this" reference.
    void SetUpArgument(DWORD index, ICorDebugValue &value)
    {
        m_frame.arguments.emplace(index, FakeFrame::Variable{S_OK, &value});
    }

    // Adds a local variable of the frame: the name that the PDB reports for the local variable with the index `index`
    // and the value of the local variable.
    void SetUpLocal(uint32_t index, const WCHAR *pName, ICorDebugValue &value)
    {
        GetStub().localVariables.emplace(index, WalkerStackVarsStub::LocalVariableResult{S_OK, WSTRING(pName)});
        m_frame.locals.emplace(index, FakeFrame::Variable{S_OK, &value});
    }

    // Adds a constant of the method, which the PDB reports with the name `pName` and the signature bytes `signature`.
    void AddConstant(const WCHAR *pName, std::vector<uint8_t> signature)
    {
        GetStub().localConstants.push_back(LocalConstant{WSTRING(pName), std::move(signature)});
    }

    // Expects that the walk released the references that it took to the frame, to the enumerations of the frame, to
    // the function, to the module, to the metadata import and to the class of the method, and closed the metadata
    // enumerations.
    void ExpectNoHeldReferences()
    {
        EXPECT_EQ(m_frame.m_refCount, 1U);
        EXPECT_EQ(m_frame.localsEnum.m_refCount, 1U);
        EXPECT_EQ(m_frame.argumentsEnum.m_refCount, 1U);
        EXPECT_EQ(m_function.m_refCount, 1U);
        EXPECT_EQ(m_module.m_refCount, 1U);
        EXPECT_EQ(m_metaDataImport.m_refCount, 1U);
        EXPECT_EQ(m_class.m_refCount, 1U);
        EXPECT_TRUE(m_metaDataImport.m_enumerations.empty());
    }

    // Records the variable that the walk offered to the callback: the result of the getValue callback, the value it
    // reported and the fallback type name of the variable.
    void RecordVariable(const std::string &name, const Walkers::GetValueCallback &getValue,
                        bool requestFallbackTypeName)
    {
        WalkedVariable variable;
        variable.name = name;

        ToRelease<ICorDebugValue> trValue;
        std::string fallbackTypeName;
        // The caller of the walk asks for the fallback type name of the variable, the same way as the debugger does
        // to report the type of a variable that the debuggee cannot read.
        variable.getValueResult = getValue(&trValue, requestFallbackTypeName ? &fallbackTypeName : nullptr);
        variable.pValue = trValue.GetPtr();
        variable.fallbackTypeName = std::move(fallbackTypeName);

        m_walked.push_back(std::move(variable));
    }

    // Walks the variables of the frame, records the offered variables in `m_walked` and reports the result of
    // `callbackResultFn` for every offered variable.
    template <typename ResultFn>
    HRESULT WalkWithCallback(const ResultFn &callbackResultFn, bool requestFallbackTypeName = true)
    {
        m_walked.clear();

        const auto cb = [&](const std::string &name, const Walkers::GetValueCallback &getValue) -> HRESULT
        {
            RecordVariable(name, getValue, requestFallbackTypeName);
            return callbackResultFn(name);
        };

        return Walkers::WalkStackVars(&m_thread, FrameLevel(walkFrameLevel), cb);
    }

    // Walks the variables of the frame, the callback of the walk reporting `callbackResult` for every variable.
    HRESULT WalkWithResult(HRESULT callbackResult, bool requestFallbackTypeName = true)
    {
        return WalkWithCallback([callbackResult](const std::string &) { return callbackResult; },
                                requestFallbackTypeName);
    }

    // Walks the variables of the frame, the callback of the walk reporting the fast exit for the variable with the
    // name `exitName` and success for the other variables.
    HRESULT WalkWithExit(const std::string &exitName, bool requestFallbackTypeName = true)
    {
        const auto callbackResultFn = [&exitName](const std::string &name)
        {
            return (name == exitName) ? S_CAN_EXIT : S_OK;
        };
        return WalkWithCallback(callbackResultFn, requestFallbackTypeName);
    }

    // Walks the variables of the frame, the callback of the walk reporting S_OK for every variable.
    HRESULT Walk(bool requestFallbackTypeName = true)
    {
        return WalkWithResult(S_OK, requestFallbackTypeName);
    }

    // Expects that the walk offered the variables with the given names, in the given order.
    void ExpectWalkedNames(const std::vector<std::string> &names)
    {
        std::vector<std::string> walkedNames;
        walkedNames.reserve(m_walked.size());
        for (const auto &variable : m_walked)
        {
            walkedNames.push_back(variable.name);
        }
        EXPECT_EQ(walkedNames, names);
    }

    // Expects that the walk requested the frame of the stopped thread at the level of the tests, `count` times. The
    // walker takes the frame once at the start of the walk, the callback of the first variable resolves the value
    // through that frame, and the walker takes the frame again for every variable after it, since the callback can
    // neuter the frame.
    void ExpectFrameRequests(size_t count)
    {
        ASSERT_EQ(GetStub().getFrameAtRequests.size(), count);
        for (const auto &request : GetStub().getFrameAtRequests)
        {
            EXPECT_EQ(request.pThread, static_cast<ICorDebugThread *>(&m_thread));
            EXPECT_EQ(request.level, FrameLevel(walkFrameLevel));
        }
    }

  public:

    // The metadata import, the module, the function, the class and the frame of the debuggee, and the thread that the
    // walk requests the frame of.
    FakeMetaDataImport m_metaDataImport;
    FakeModule m_module;
    FakeFunction m_function;
    FakeClass m_class;
    FakeFrame m_frame;
    FakeThread m_thread;

    // The variables that the walk offered to the callback, in the order the walk offered them.
    std::vector<WalkedVariable> m_walked;
};

// -----------------------------------------------------------------------------
// WalkStackVars() frame lookup
// -----------------------------------------------------------------------------

// A frame that the frames layer does not find fails the walk before any variable is offered.
TEST_F(WalkerStackVarsTest, FailsWhenFrameNotFound)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    GetStub().pFrame = nullptr;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    ExpectFrameRequests(1);
    ExpectNoHeldReferences();
}

// A failed lookup of the frame fails the walk with the result of the frames layer.
TEST_F(WalkerStackVarsTest, FailsWhenFrameLookupFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    GetStub().getFrameAtResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    ExpectFrameRequests(1);
    ExpectNoHeldReferences();
}

// The walker takes the function of the frame to read the method that the frame executes, so a frame without a
// function fails the walk before any variable is offered.
TEST_F(WalkerStackVarsTest, FailsWhenFunctionUnavailable)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    m_frame.getFunctionResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    ExpectNoHeldReferences();
}

// The walker takes the module that loads the function of the frame, so a function without a module fails the walk
// before any variable is offered.
TEST_F(WalkerStackVarsTest, FailsWhenModuleUnavailable)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    m_function.getModuleResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    ExpectNoHeldReferences();
}

// The walker reads the metadata of the module of the function, so a module that does not report its metadata fails
// the walk before any variable is offered.
TEST_F(WalkerStackVarsTest, FailsWhenMetadataUnavailable)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    m_module.metaDataInterfaceResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    ExpectNoHeldReferences();
}

// The walker reads the name, the attributes and the signature of the method of the frame to recognize the generated
// code of async methods and lambdas, so a method that the metadata no longer declares fails the walk before any
// variable is offered.
TEST_F(WalkerStackVarsTest, FailsWhenMethodNameUnreadable)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());
    m_metaDataImport.m_methodDefs.erase(methodDef);

    EXPECT_EQ(Walk(), E_INVALIDARG);
    EXPECT_TRUE(m_walked.empty());
    ExpectNoHeldReferences();
}

// The walker reads the token of the method of the function, so a function without a token fails the walk before any
// variable is offered.
TEST_F(WalkerStackVarsTest, FailsWhenFunctionTokenUnavailable)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    m_function.getTokenResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    ExpectNoHeldReferences();
}

// The walker reads the arguments and the local variables through the IL frame interface of the frame, so a frame
// that does not report that interface fails the walk before any variable is offered.
TEST_F(WalkerStackVarsTest, FailsWhenILFrameUnavailable)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    m_frame.supportILFrame = false;

    EXPECT_EQ(Walk(), E_NOINTERFACE);
    EXPECT_TRUE(m_walked.empty());
    ExpectNoHeldReferences();
}

// A failed read of the instruction pointer of the frame fails the walk before any variable is offered.
TEST_F(WalkerStackVarsTest, FailsWhenIPUnavailable)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    m_frame.getIPResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    ExpectNoHeldReferences();
}

// An instruction pointer that the debugger does not map to the method leaves the locals and the arguments
// unavailable, so the walk reports nothing: the unmapped address case and the case without any mapping information.
TEST_F(WalkerStackVarsTest, ReportsNothingWhenIPUnmapped)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    m_frame.mappingResult = MAPPING_UNMAPPED_ADDRESS;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());

    m_frame.mappingResult = MAPPING_NO_INFO;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    ExpectFrameRequests(2);
    ExpectNoHeldReferences();
}

// -----------------------------------------------------------------------------
// WalkStackVars() arguments
// -----------------------------------------------------------------------------

// A static method has no "this" reference, so the walk offers its arguments starting from the first one and reads the
// parameters of the method by the one-based sequence numbers of the Param table.
TEST_F(WalkerStackVarsTest, WalksArgumentsOfStaticMethod)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef =
        SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Param({sigInt32}).Param({sigString}).Build(),
                    publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pTitleParameterName);
    m_metaDataImport.AddParamDef(methodDef, 2, 0, pCountParameterName);

    FakeValue titleValue;
    FakeValue countValue;
    SetUpArgument(0, titleValue);
    SetUpArgument(1, countValue);
    m_frame.argumentsEnum.count = 2;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"title", "count"});

    // The parameters of a static method are read by the sequence numbers that are one more than the indexes of the
    // arguments of the frame, since the sequence 0 of the Param table holds the return value of the method.
    const std::vector<ULONG> expectedSequences{1, 2};
    EXPECT_EQ(m_metaDataImport.requestedParamSequences, expectedSequences);
    const std::vector<DWORD> expectedArguments{0, 1};
    EXPECT_EQ(m_frame.requestedArguments, expectedArguments);

    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&titleValue));
    EXPECT_EQ(m_walked.at(1).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&countValue));

    // A static method has no generated class, so the walker looks neither for the "this" proxy field nor for the user
    // code class that encloses it.
    EXPECT_TRUE(GetStub().findThisProxyFieldValueRequests.empty());
    EXPECT_TRUE(GetStub().enclosingClassRequests.empty());
    ExpectFrameRequests(2);
    ExpectNoHeldReferences();
}

// An instance method has the "this" reference at the argument 0 of the frame, so the walk offers "this" first and
// reads the parameters of the method by the sequence numbers of the arguments of the frame, which omit the return
// value and "this".
TEST_F(WalkerStackVarsTest, WalksThisOfInstanceMethodFirst)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, MethodSig().Param({sigInt32}).Build());
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pCountParameterName);

    FakeValue thisValue;
    FakeValue countValue;
    SetUpArgument(0, thisValue);
    SetUpArgument(1, countValue);
    m_frame.argumentsEnum.count = 2;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this", "count"});

    const std::vector<ULONG> expectedSequences{1};
    EXPECT_EQ(m_metaDataImport.requestedParamSequences, expectedSequences);
    const std::vector<DWORD> expectedArguments{0, 1};
    EXPECT_EQ(m_frame.requestedArguments, expectedArguments);

    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&thisValue));
    EXPECT_EQ(m_walked.at(1).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&countValue));

    // The class of a method of the user code is the class of "this", so the walker resolves no other class.
    EXPECT_TRUE(m_module.requestedClassTokens.empty());
    EXPECT_TRUE(GetStub().findThisProxyFieldValueRequests.empty());
    ExpectFrameRequests(2);
    // The callback of the walk released the values of the variables that the frame reported.
    EXPECT_EQ(thisValue.m_refCount, 1U);
    EXPECT_EQ(countValue.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walker stops the walk when the callback of "this" reports the fast exit, and reports success to the caller: the
// walker reads no parameter of the method after it.
TEST_F(WalkerStackVarsTest, StopsWalkWhenThisCallbackExits)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, MethodSig().Param({sigInt32}).Build());
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pCountParameterName);

    FakeValue thisValue;
    FakeValue countValue;
    SetUpArgument(0, thisValue);
    SetUpArgument(1, countValue);
    m_frame.argumentsEnum.count = 2;

    ASSERT_EQ(WalkWithResult(S_CAN_EXIT), S_OK);
    ExpectWalkedNames({"this"});

    EXPECT_TRUE(m_metaDataImport.requestedParamSequences.empty());
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&thisValue));
    // The callback of the walk released the value of "this" that the frame reported.
    EXPECT_EQ(thisValue.m_refCount, 1U);
    ExpectFrameRequests(1);
    ExpectNoHeldReferences();
}

// A failed callback of "this" fails the walk, and the walker reports the result of the callback to the caller: the
// walker reads no parameter of the method after it.
TEST_F(WalkerStackVarsTest, FailsWhenThisCallbackFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, MethodSig().Param({sigInt32}).Build());
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pCountParameterName);

    FakeValue thisValue;
    FakeValue countValue;
    SetUpArgument(0, thisValue);
    SetUpArgument(1, countValue);
    m_frame.argumentsEnum.count = 2;

    EXPECT_EQ(WalkWithResult(E_FAIL), E_FAIL);
    ExpectWalkedNames({"this"});

    EXPECT_TRUE(m_metaDataImport.requestedParamSequences.empty());
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&thisValue));
    // The callback of the walk released the value of "this" that the frame reported.
    EXPECT_EQ(thisValue.m_refCount, 1U);
    ExpectFrameRequests(1);
    ExpectNoHeldReferences();
}

// The walker reads the class of the method to detect the generated code of async methods and lambdas, so a method
// without a class fails the walk.
TEST_F(WalkerStackVarsTest, FailsWhenClassOfMethodUnavailable)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    m_function.getClassResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    ExpectNoHeldReferences();
}

// The walker reads the token of the class of the method to detect the generated code of async methods and lambdas, so
// a class without a token fails the walk before any variable is offered.
TEST_F(WalkerStackVarsTest, FailsWhenClassTokenUnavailable)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    m_class.getTokenResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    ExpectFrameRequests(1);
    ExpectNoHeldReferences();
}

// The walker reads the name of the class of the method to recognize the generated code of async methods and lambdas,
// so a class whose name the metadata does not report fails the walk before any variable is offered.
TEST_F(WalkerStackVarsTest, FailsWhenGeneratedCodeKindUnreadable)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    m_metaDataImport.getTypeDefPropsResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    ExpectFrameRequests(1);
    ExpectNoHeldReferences();
}

// A "this" reference that the frame cannot report fails the walk, since the walker reports the failure of the frame
// itself and not a variable that the debuggee cannot read.
TEST_F(WalkerStackVarsTest, FailsWhenThisUnavailable)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    m_frame.arguments.emplace(0, FakeFrame::Variable{E_FAIL, nullptr});

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    ExpectNoHeldReferences();
}

// An unavailable "this" reference is still offered, so the caller reports the type of the class of the method: the
// walker asks the evaluation metadata helpers for the display type name of the real code type of the frame.
TEST_F(WalkerStackVarsTest, OffersThisWhenNotAvailable)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, MethodSig().Param({sigInt32}).Build());
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pCountParameterName);

    FakeValue countValue;
    m_frame.arguments.emplace(0, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    m_frame.arguments.emplace(1, FakeFrame::Variable{S_OK, &countValue});
    m_frame.argumentsEnum.count = 2;
    GetStub().displayTypeName = "Ns.Book";

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this", "count"});

    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).getValueResult, CORDBG_E_IL_VAR_NOT_AVAILABLE);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_EQ(m_walked.at(0).fallbackTypeName, "Ns.Book");
    EXPECT_EQ(m_walked.at(1).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&countValue));

    const std::vector<ICorDebugFrame *> expectedFrames{static_cast<ICorDebugFrame *>(&m_frame)};
    EXPECT_EQ(GetStub().displayTypeNameRequests, expectedFrames);
    ExpectNoHeldReferences();
}

// The walker stops the walk when the callback of an unavailable "this" reference reports the fast exit, and reports
// success to the caller.
TEST_F(WalkerStackVarsTest, StopsWalkWhenUnavailableThisCallbackExits)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    m_frame.arguments.emplace(0, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    m_frame.argumentsEnum.count = 1;

    ASSERT_EQ(WalkWithResult(S_CAN_EXIT), S_OK);
    ExpectWalkedNames({"this"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, CORDBG_E_IL_VAR_NOT_AVAILABLE);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_EQ(GetStub().displayTypeNameRequests.size(), 1U);
    ExpectFrameRequests(1);
    ExpectNoHeldReferences();
}

// A failed callback of an unavailable "this" reference fails the walk, and the walker reports the result of the
// callback to the caller.
TEST_F(WalkerStackVarsTest, FailsWhenUnavailableThisCallbackFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    m_frame.arguments.emplace(0, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    m_frame.argumentsEnum.count = 1;

    EXPECT_EQ(WalkWithResult(E_FAIL), E_FAIL);
    ExpectWalkedNames({"this"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, CORDBG_E_IL_VAR_NOT_AVAILABLE);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_EQ(GetStub().displayTypeNameRequests.size(), 1U);
    ExpectFrameRequests(1);
    ExpectNoHeldReferences();
}

// A failed read of the display type name of an unavailable "this" reference leaves the fallback type name empty: the
// walker reports the variable the same way, since the type name is best effort only.
TEST_F(WalkerStackVarsTest, OffersThisWhenDisplayTypeNameReadFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    m_frame.arguments.emplace(0, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    m_frame.argumentsEnum.count = 1;
    GetStub().getDisplayTypeNameResult = E_FAIL;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, CORDBG_E_IL_VAR_NOT_AVAILABLE);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_TRUE(m_walked.at(0).fallbackTypeName.empty());
    EXPECT_EQ(GetStub().displayTypeNameRequests.size(), 1U);
    ExpectNoHeldReferences();
}

// A caller that does not ask for the fallback type name of a variable receives no display type name for an
// unavailable "this" reference.
TEST_F(WalkerStackVarsTest, DoesNotRequestDisplayTypeNameWithoutFallbackRequest)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    m_frame.arguments.emplace(0, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    m_frame.argumentsEnum.count = 1;
    GetStub().displayTypeName = "Ns.Book";

    ASSERT_EQ(Walk(false), S_OK);
    ExpectWalkedNames({"this"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, CORDBG_E_IL_VAR_NOT_AVAILABLE);
    EXPECT_TRUE(m_walked.at(0).fallbackTypeName.empty());
    EXPECT_TRUE(GetStub().displayTypeNameRequests.empty());
    ExpectNoHeldReferences();
}

// An argument without a Param row of the metadata has no name, so the walker skips it and continues with the other
// arguments of the method.
TEST_F(WalkerStackVarsTest, SkipsArgumentWithoutParamRow)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef =
        SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Param({sigInt32}).Param({sigString}).Build(),
                    publicStaticMethodAttributes);
    // Only the second parameter of the method has a Param row.
    m_metaDataImport.AddParamDef(methodDef, 2, 0, pCountParameterName);

    FakeValue countValue;
    SetUpArgument(1, countValue);
    m_frame.argumentsEnum.count = 2;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"count"});

    const std::vector<ULONG> expectedSequences{1, 2};
    EXPECT_EQ(m_metaDataImport.requestedParamSequences, expectedSequences);
    // The walker resolves the value of the offered argument only, so the argument of the skipped parameter is never
    // requested from the frame.
    const std::vector<DWORD> expectedArguments{1};
    EXPECT_EQ(m_frame.requestedArguments, expectedArguments);

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&countValue));
    ExpectFrameRequests(1);
    ExpectNoHeldReferences();
}

// An argument whose name the metadata does not report is skipped, and the walk continues with the local variables of
// the frame.
TEST_F(WalkerStackVarsTest, SkipsArgumentWithUnreadableName)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Param({sigInt32}).Build(),
                                              publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pCountParameterName);
    m_metaDataImport.getParamPropsResult = E_FAIL;

    FakeValue sumValue;
    SetUpLocal(0, pSumLocalName, sumValue);
    m_frame.argumentsEnum.count = 1;
    m_frame.localsEnum.count = 1;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"sum"});

    const std::vector<ULONG> expectedSequences{1};
    EXPECT_EQ(m_metaDataImport.requestedParamSequences, expectedSequences);
    EXPECT_TRUE(m_frame.requestedArguments.empty());
    ExpectNoHeldReferences();
}

// The walker reads the name of an argument that does not fit into the stack buffer of the metadata name reader into
// a heap buffer, so the long name is offered in full.
TEST_F(WalkerStackVarsTest, WalksArgumentWithLongName)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Param({sigInt32}).Build(),
                                              publicStaticMethodAttributes);

    WSTRING longName(stackNameChars + 1, W('a'));
    longName += W("end");
    m_metaDataImport.AddParamDef(methodDef, 1, 0, longName);

    FakeValue longValue;
    SetUpArgument(0, longValue);
    m_frame.argumentsEnum.count = 1;

    ASSERT_EQ(Walk(), S_OK);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).name, std::string(stackNameChars + 1, 'a') + "end");
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&longValue));
    ExpectNoHeldReferences();
}

// An argument whose value the debugger cannot read is still offered, with the fallback type name that the walker
// reads from the signature of the method: the C# name of a primitive type and the metadata name of a class.
TEST_F(WalkerStackVarsTest, ReportsFallbackTypeNameOfUnavailableArgument)
{
    const mdTypeDef bookTypeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdMethodDef methodDef =
        SetUpMethod(typeDef, pRunMethodName, MethodSig().Param({sigInt32}).Param(ClassType(bookTypeDef)).Build());
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pCountParameterName);
    m_metaDataImport.AddParamDef(methodDef, 2, 0, pTitleParameterName);

    FakeValue thisValue;
    SetUpArgument(0, thisValue);
    m_frame.arguments.emplace(1, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    m_frame.arguments.emplace(2, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    m_frame.argumentsEnum.count = 3;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this", "count", "title"});

    ASSERT_EQ(m_walked.size(), 3U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(1).getValueResult, CORDBG_E_IL_VAR_NOT_AVAILABLE);
    EXPECT_EQ(m_walked.at(1).pValue, nullptr);
    EXPECT_EQ(m_walked.at(1).fallbackTypeName, "int");
    EXPECT_EQ(m_walked.at(2).getValueResult, CORDBG_E_IL_VAR_NOT_AVAILABLE);
    EXPECT_EQ(m_walked.at(2).pValue, nullptr);
    EXPECT_EQ(m_walked.at(2).fallbackTypeName, "Ns.Book");
    ExpectNoHeldReferences();
}

// The walker parses the signature of the method once, when the debugger reports the first unavailable argument, and
// reads the parameters of the other unavailable arguments from the parsed signature.
TEST_F(WalkerStackVarsTest, ParsesMethodSignatureOnce)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef =
        SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Param({sigInt32}).Param({sigString}).Build(),
                    publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pTitleParameterName);
    m_metaDataImport.AddParamDef(methodDef, 2, 0, pCountParameterName);

    m_frame.arguments.emplace(0, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    m_frame.arguments.emplace(1, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    m_frame.argumentsEnum.count = 2;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"title", "count"});
    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).fallbackTypeName, "int");
    EXPECT_EQ(m_walked.at(1).fallbackTypeName, "string");

    // The walker reads the name of the first argument (sequence number 1), parses the signature of the method once,
    // which reads the Param table rows of both parameters, and reads the name of the second argument (sequence
    // number 2). A second parse of the signature would request two more rows.
    const std::vector<ULONG> expectedSequences{1, 1, 2, 2};
    EXPECT_EQ(m_metaDataImport.requestedParamSequences, expectedSequences);
    ExpectNoHeldReferences();
}

// A caller that does not ask for the fallback type name of a variable makes the walker skip the parse of the signature
// of the method.
TEST_F(WalkerStackVarsTest, DoesNotParseMethodSignatureWithoutFallbackRequest)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Param({sigInt32}).Build(),
                                              publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pCountParameterName);

    m_frame.arguments.emplace(0, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    m_frame.argumentsEnum.count = 1;

    ASSERT_EQ(Walk(false), S_OK);
    ExpectWalkedNames({"count"});
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, CORDBG_E_IL_VAR_NOT_AVAILABLE);
    EXPECT_TRUE(m_walked.at(0).fallbackTypeName.empty());

    const std::vector<ULONG> expectedSequences{1};
    EXPECT_EQ(m_metaDataImport.requestedParamSequences, expectedSequences);
    ExpectNoHeldReferences();
}

// A method whose signature cannot be parsed still offers its unavailable arguments, with an empty fallback type name,
// so the caller reports the variable as unavailable without a type name.
TEST_F(WalkerStackVarsTest, KeepsArgumentWhenSignatureUnreadable)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    // The method has no signature bytes in the metadata at all.
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, {}, publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pCountParameterName);

    m_frame.arguments.emplace(0, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    m_frame.argumentsEnum.count = 1;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"count"});
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, CORDBG_E_IL_VAR_NOT_AVAILABLE);
    EXPECT_TRUE(m_walked.at(0).fallbackTypeName.empty());
    ExpectNoHeldReferences();
}

// The walker parses the signature of the method at most once: a parse that fails is not attempted again for the
// following unavailable arguments of the method.
TEST_F(WalkerStackVarsTest, DoesNotParseMethodSignatureAgainAfterFailedParse)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    // The signature of the method declares two parameters, and the second of them carries an element type byte that
    // no type of a method signature uses, so the parse of the signature fails after it reads both Param table rows.
    std::vector<uint8_t> signature;
    signature.push_back(sigCallConvDefault);
    AppendCompressedUint(signature, 2U);
    signature.push_back(sigVoid);
    signature.push_back(sigInt32);
    signature.push_back(sigUnknownElementType);
    const mdMethodDef methodDef =
        SetUpMethod(typeDef, pRunMethodName, std::move(signature), publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pTitleParameterName);
    m_metaDataImport.AddParamDef(methodDef, 2, 0, pCountParameterName);

    m_frame.arguments.emplace(0, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    m_frame.arguments.emplace(1, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    m_frame.argumentsEnum.count = 2;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"title", "count"});
    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).getValueResult, CORDBG_E_IL_VAR_NOT_AVAILABLE);
    EXPECT_TRUE(m_walked.at(0).fallbackTypeName.empty());
    EXPECT_EQ(m_walked.at(1).getValueResult, CORDBG_E_IL_VAR_NOT_AVAILABLE);
    EXPECT_TRUE(m_walked.at(1).fallbackTypeName.empty());

    // The walker reads the Param table row of every argument and, once, the rows that the parse of the signature
    // reads before it fails. A second parse of the signature would read the rows of both parameters again.
    const std::vector<ULONG> expectedSequences{1, 1, 2, 2};
    EXPECT_EQ(m_metaDataImport.requestedParamSequences, expectedSequences);
    ExpectNoHeldReferences();
}

// An argument whose index is outside of the parameters of the signature of the method has no fallback type name: the
// signature of the method declares fewer parameters than the frame reports arguments.
TEST_F(WalkerStackVarsTest, KeepsArgumentOutsideSignatureParameters)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef =
        SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Build(), publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pCountParameterName);

    m_frame.arguments.emplace(0, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    m_frame.argumentsEnum.count = 1;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"count"});
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, CORDBG_E_IL_VAR_NOT_AVAILABLE);
    EXPECT_TRUE(m_walked.at(0).fallbackTypeName.empty());
    ExpectNoHeldReferences();
}

// A failed read of the value of an argument is reported to the caller, which keeps the walk going: the caller decides
// how to report the variable that the debuggee cannot read.
TEST_F(WalkerStackVarsTest, ReportsFailedArgumentValue)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Param({sigInt32}).Build(),
                                              publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pCountParameterName);

    m_frame.arguments.emplace(0, FakeFrame::Variable{E_FAIL, nullptr});
    m_frame.argumentsEnum.count = 1;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"count"});
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    ExpectNoHeldReferences();
}

// A frame whose IL frame interface the debugger cannot query makes resolving the values of the following arguments
// fail, and the walk keeps going: the eval of the callback can resume the debuggee into a frame that is not an IL
// frame.
TEST_F(WalkerStackVarsTest, ReportsFailedArgumentValueWhenILFrameQueryFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef =
        SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Param({sigInt32}).Param({sigString}).Build(),
                    publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pTitleParameterName);
    m_metaDataImport.AddParamDef(methodDef, 2, 0, pCountParameterName);

    FakeValue titleValue;
    FakeValue countValue;
    SetUpArgument(0, titleValue);
    SetUpArgument(1, countValue);
    m_frame.argumentsEnum.count = 2;

    // The frame of the debuggee is not an IL frame after the eval of the first argument.
    const auto dropILFrame = [this](const std::string &name) -> HRESULT
    {
        if (name == "title")
        {
            m_frame.supportILFrame = false;
        }
        return S_OK;
    };

    ASSERT_EQ(WalkWithCallback(dropILFrame), S_OK);
    ExpectWalkedNames({"title", "count"});

    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&titleValue));
    EXPECT_EQ(m_walked.at(1).getValueResult, E_NOINTERFACE);
    EXPECT_EQ(m_walked.at(1).pValue, nullptr);

    // The walker requested the frame at the start of the walk and once more when it resolved the value of the second
    // argument.
    ExpectFrameRequests(2);
    ExpectNoHeldReferences();
}

// The walker releases the frame and its IL frame interface before it takes the frame again, so a callback that
// resolves the value of a variable a second time, after the debuggee resumed back into an IL frame, receives the
// value: the setter of a stack variable resolves the value of the variable again in the same way.
TEST_F(WalkerStackVarsTest, ResolvesArgumentAgainWhenILFrameQueryFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef =
        SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Param({sigInt32}).Param({sigString}).Build(),
                    publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pTitleParameterName);
    m_metaDataImport.AddParamDef(methodDef, 2, 0, pCountParameterName);

    FakeValue titleValue;
    FakeValue countValue;
    SetUpArgument(0, titleValue);
    SetUpArgument(1, countValue);
    m_frame.argumentsEnum.count = 2;

    HRESULT firstResult = S_OK;
    HRESULT secondResult = S_OK;
    ToRelease<ICorDebugValue> trFirstValue;
    ToRelease<ICorDebugValue> trSecondValue;
    const auto resolveTwice = [&](const std::string &name, const Walkers::GetValueCallback &getValue) -> HRESULT
    {
        if (name == "title")
        {
            // The eval of the callback resumes the debuggee into a frame that is not an IL frame.
            m_frame.supportILFrame = false;
            return S_OK;
        }

        if (name == "count")
        {
            firstResult = getValue(&trFirstValue, nullptr);
            // The eval of the next resolution resumes the debuggee back into an IL frame.
            m_frame.supportILFrame = true;
            secondResult = getValue(&trSecondValue, nullptr);
        }

        return S_OK;
    };

    ASSERT_EQ(Walkers::WalkStackVars(&m_thread, FrameLevel(walkFrameLevel), resolveTwice), S_OK);
    EXPECT_EQ(firstResult, E_NOINTERFACE);
    EXPECT_EQ(trFirstValue.GetPtr(), nullptr);
    EXPECT_EQ(secondResult, S_OK);
    EXPECT_EQ(trSecondValue.GetPtr(), static_cast<ICorDebugValue *>(&countValue));

    // The walker requested the frame at the start of the walk, once for the first resolution of the argument, which
    // found the frame of the failed query held, and once more for the second resolution, which took the frame again.
    ExpectFrameRequests(3);
    ExpectNoHeldReferences();
}

// The callback of "this" resolves the value of "this" through the callback of the variable, so a caller that
// resolves the value again, the same way as the setter of a stack variable does, receives the value and the walker
// releases the reference that it took to "this" when the walk ends.
TEST_F(WalkerStackVarsTest, ResolvesThisAgainWhenRequestedAgain)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    FakeValue thisValue;
    SetUpArgument(0, thisValue);
    m_frame.argumentsEnum.count = 1;

    HRESULT firstResult = S_OK;
    HRESULT secondResult = S_OK;
    ToRelease<ICorDebugValue> trFirstValue;
    ToRelease<ICorDebugValue> trSecondValue;
    const auto resolveTwice = [&](const std::string &name, const Walkers::GetValueCallback &getValue) -> HRESULT
    {
        if (name == "this")
        {
            firstResult = getValue(&trFirstValue, nullptr);
            secondResult = getValue(&trSecondValue, nullptr);
        }
        return S_OK;
    };

    ASSERT_EQ(Walkers::WalkStackVars(&m_thread, FrameLevel(walkFrameLevel), resolveTwice), S_OK);
    EXPECT_EQ(firstResult, S_OK);
    EXPECT_EQ(trFirstValue.GetPtr(), static_cast<ICorDebugValue *>(&thisValue));
    EXPECT_EQ(secondResult, S_OK);
    EXPECT_EQ(trSecondValue.GetPtr(), static_cast<ICorDebugValue *>(&thisValue));
    // The caller holds the two references that the callback of "this" took to the value.
    EXPECT_EQ(thisValue.m_refCount, 3U);

    trFirstValue.Free();
    trSecondValue.Free();
    EXPECT_EQ(thisValue.m_refCount, 1U);
    ExpectFrameRequests(1);
    ExpectNoHeldReferences();
}

// A frame that the debugger cannot take again during the resolution of a value makes the resolution fail, and the
// walk keeps going: the eval of the callback can continue the debuggee, which takes the frame of the walk away. The
// test covers both a lookup of the frame that succeeds with a null frame and a lookup that fails.
TEST_F(WalkerStackVarsTest, ReportsFailedValueWhenFrameCannotBeTakenAgain)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef =
        SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Param({sigInt32}).Param({sigString}).Build(),
                    publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pTitleParameterName);
    m_metaDataImport.AddParamDef(methodDef, 2, 0, pCountParameterName);

    FakeValue titleValue;
    FakeValue countValue;
    SetUpArgument(0, titleValue);
    SetUpArgument(1, countValue);
    m_frame.argumentsEnum.count = 2;

    // The eval of the first variable continues the debuggee, so the lookup of the frame of the second variable
    // succeeds with no frame.
    const auto releaseFrame = [](const std::string &name) -> HRESULT
    {
        if (name == "title")
        {
            GetStub().pFrame = nullptr;
        }
        return S_OK;
    };

    ASSERT_EQ(WalkWithCallback(releaseFrame), S_OK);
    ExpectWalkedNames({"title", "count"});
    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&titleValue));
    EXPECT_EQ(m_walked.at(1).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(1).pValue, nullptr);

    // The same walk with a failing lookup of the frame reports the resolution of the second variable the same way.
    GetStub().pFrame = &m_frame;
    const auto failFrameLookup = [](const std::string &name) -> HRESULT
    {
        if (name == "title")
        {
            GetStub().getFrameAtResult = E_FAIL;
        }
        return S_OK;
    };

    ASSERT_EQ(WalkWithCallback(failFrameLookup), S_OK);
    ExpectWalkedNames({"title", "count"});
    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(1).getValueResult, E_FAIL);

    // The walker requested the frame at the start of both walks and once more for the second variable of each walk:
    // four requests in total.
    ExpectFrameRequests(4);
    ExpectNoHeldReferences();
}

// The walker offers a variable with a callback that resolves the value of the variable, so the values are read only
// when the callback resolves them: a callback that ignores the values makes the walker take the frame of the thread
// once and read no argument, no local variable and no constant of the method.
TEST_F(WalkerStackVarsTest, ResolvesValuesOnlyWhenCallbackRequestsThem)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Param({sigInt32}).Build(),
                                              publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pCountParameterName);

    FakeValue countValue;
    FakeValue sumValue;
    SetUpArgument(0, countValue);
    SetUpLocal(0, pSumLocalName, sumValue);
    AddConstant(pTotalConstantName, {sigInt32});
    m_frame.argumentsEnum.count = 1;
    m_frame.localsEnum.count = 1;

    size_t offeredCount = 0;
    const auto ignoreValues = [&offeredCount](const std::string &, const Walkers::GetValueCallback &)
    {
        ++offeredCount;
        return S_OK;
    };

    ASSERT_EQ(Walkers::WalkStackVars(&m_thread, FrameLevel(walkFrameLevel), ignoreValues), S_OK);
    EXPECT_EQ(offeredCount, 3U);

    EXPECT_TRUE(m_frame.requestedArguments.empty());
    EXPECT_TRUE(m_frame.requestedLocals.empty());
    EXPECT_TRUE(GetStub().literalLocalRequests.empty());
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    ExpectFrameRequests(1);
    ExpectNoHeldReferences();
}

// The walker stops the walk when the callback of an argument reports the fast exit, and reports success to the
// caller.
TEST_F(WalkerStackVarsTest, StopsWalkWhenArgumentCallbackExits)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef =
        SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Param({sigInt32}).Param({sigString}).Build(),
                    publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pTitleParameterName);
    m_metaDataImport.AddParamDef(methodDef, 2, 0, pCountParameterName);

    FakeValue titleValue;
    FakeValue countValue;
    SetUpArgument(0, titleValue);
    SetUpArgument(1, countValue);
    m_frame.argumentsEnum.count = 2;

    ASSERT_EQ(WalkWithResult(S_CAN_EXIT), S_OK);
    ExpectWalkedNames({"title"});

    // The walker reads no further parameter of the method after the fast exit.
    const std::vector<ULONG> expectedSequences{1};
    EXPECT_EQ(m_metaDataImport.requestedParamSequences, expectedSequences);
    ExpectNoHeldReferences();
}

// A failed callback of a variable fails the walk, and the walker reports the result of the callback to the caller.
TEST_F(WalkerStackVarsTest, FailsWhenVariableCallbackFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef =
        SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Param({sigInt32}).Param({sigString}).Build(),
                    publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pTitleParameterName);
    m_metaDataImport.AddParamDef(methodDef, 2, 0, pCountParameterName);

    FakeValue titleValue;
    FakeValue countValue;
    SetUpArgument(0, titleValue);
    SetUpArgument(1, countValue);
    m_frame.argumentsEnum.count = 2;

    EXPECT_EQ(WalkWithResult(E_FAIL), E_FAIL);
    ExpectWalkedNames({"title"});
    // The walker reads no further parameter of the method after the failed callback.
    const std::vector<ULONG> expectedSequences{1};
    EXPECT_EQ(m_metaDataImport.requestedParamSequences, expectedSequences);
    ExpectNoHeldReferences();
}

// A frame without arguments, locals and constants has no variables to offer, so the walk reports nothing and reads
// the constants of the method once.
TEST_F(WalkerStackVarsTest, WalksMethodWithoutVariables)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build(), publicStaticMethodAttributes);

    ASSERT_EQ(Walk(), S_OK);
    EXPECT_TRUE(m_walked.empty());

    ASSERT_EQ(GetStub().localConstantsRequests.size(), 1U);
    const WalkerStackVarsStub::LocalConstantsRequest &constantsRequest = GetStub().localConstantsRequests.at(0);
    EXPECT_EQ(constantsRequest.pModule, static_cast<ICorDebugModule *>(&m_module));
    EXPECT_EQ(constantsRequest.methodDef, m_function.token);
    EXPECT_EQ(constantsRequest.ilOffset, currentIlOffset);
    ExpectNoHeldReferences();
}

// -----------------------------------------------------------------------------
// WalkStackVars() local variables
// -----------------------------------------------------------------------------

// The walker reads the counts of the locals and of the arguments of the frame once, so a failed enumeration of the
// locals fails the walk before the arguments are enumerated and before any variable is offered.
TEST_F(WalkerStackVarsTest, FailsWhenLocalsEnumerationFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build(), publicStaticMethodAttributes);

    m_frame.enumerateLocalVariablesResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(m_frame.enumerateArgumentsCalls, 0U);
    ExpectNoHeldReferences();
}

// A failed count of the local variables of the frame fails the walk before any variable is offered.
TEST_F(WalkerStackVarsTest, FailsWhenLocalsCountFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build(), publicStaticMethodAttributes);

    m_frame.localsEnum.getCountResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    ExpectNoHeldReferences();
}

// A failed enumeration of the arguments of the frame fails the walk before any variable is offered.
TEST_F(WalkerStackVarsTest, FailsWhenArgumentsEnumerationFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build(), publicStaticMethodAttributes);

    m_frame.enumerateArgumentsResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    ExpectNoHeldReferences();
}

// A failed count of the arguments of the frame fails the walk before any variable is offered.
TEST_F(WalkerStackVarsTest, FailsWhenArgumentsCountFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build(), publicStaticMethodAttributes);

    m_frame.argumentsEnum.getCountResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    ExpectNoHeldReferences();
}

// The walker reads the name of every local variable of the frame from the PDB and offers the locals after the
// arguments of the method.
TEST_F(WalkerStackVarsTest, WalksLocalsAfterArguments)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, MethodSig().Param({sigInt32}).Build());
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pCountParameterName);

    FakeValue thisValue;
    FakeValue countValue;
    FakeValue sumValue;
    FakeValue tempValue;
    SetUpArgument(0, thisValue);
    SetUpArgument(1, countValue);
    SetUpLocal(0, pSumLocalName, sumValue);
    SetUpLocal(1, pTempLocalName, tempValue);
    m_frame.argumentsEnum.count = 2;
    m_frame.localsEnum.count = 2;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this", "count", "sum", "temp"});

    ASSERT_EQ(GetStub().localVariableRequests.size(), 2U);
    for (uint32_t index = 0; index < 2; ++index)
    {
        const WalkerStackVarsStub::LocalVariableRequest &request = GetStub().localVariableRequests.at(index);
        EXPECT_EQ(request.pModule, static_cast<ICorDebugModule *>(&m_module));
        EXPECT_EQ(request.methodDef, methodDef);
        EXPECT_EQ(request.ilOffset, currentIlOffset);
        EXPECT_EQ(request.localIndex, index);
    }

    // The walker reads the counts of the arguments and of the locals of the frame once, before it walks the
    // variables.
    EXPECT_EQ(m_frame.enumerateArgumentsCalls, 1U);
    EXPECT_EQ(m_frame.enumerateLocalVariablesCalls, 1U);

    const std::vector<DWORD> expectedLocals{0, 1};
    EXPECT_EQ(m_frame.requestedLocals, expectedLocals);
    ASSERT_EQ(m_walked.size(), 4U);
    EXPECT_EQ(m_walked.at(2).pValue, static_cast<ICorDebugValue *>(&sumValue));
    EXPECT_EQ(m_walked.at(3).pValue, static_cast<ICorDebugValue *>(&tempValue));
    ExpectFrameRequests(4);
    ExpectNoHeldReferences();
}

// A local variable that the PDB does not name is skipped, and the walk continues with the other locals of the frame.
TEST_F(WalkerStackVarsTest, SkipsLocalWithoutName)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build(), publicStaticMethodAttributes);

    // Only the second local variable of the frame has a name in the PDB.
    FakeValue sumValue;
    SetUpLocal(1, pSumLocalName, sumValue);
    m_frame.localsEnum.count = 2;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"sum"});

    ASSERT_EQ(GetStub().localVariableRequests.size(), 2U);
    EXPECT_EQ(GetStub().localVariableRequests.at(0).localIndex, 0U);
    EXPECT_EQ(GetStub().localVariableRequests.at(1).localIndex, 1U);
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&sumValue));
    ExpectFrameRequests(1);
    ExpectNoHeldReferences();
}

// A failed read of the value of a local variable is reported to the caller, which keeps the walk going: the caller
// reports the variable as unavailable at the instruction pointer.
TEST_F(WalkerStackVarsTest, ReportsUnavailableLocalValue)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build(), publicStaticMethodAttributes);

    GetStub().localVariables.emplace(0, WalkerStackVarsStub::LocalVariableResult{S_OK, WSTRING(pSumLocalName)});
    m_frame.locals.emplace(0, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    FakeValue tempValue;
    SetUpLocal(1, pTempLocalName, tempValue);
    m_frame.localsEnum.count = 2;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"sum", "temp"});

    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).getValueResult, CORDBG_E_IL_VAR_NOT_AVAILABLE);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_EQ(m_walked.at(1).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&tempValue));
    ExpectNoHeldReferences();
}

// A frame that the debugger cannot take again during the resolution of a local variable makes the resolution fail,
// and the walk keeps going: the eval of the callback can continue the debuggee, which takes the frame of the walk
// away.
TEST_F(WalkerStackVarsTest, ReportsFailedLocalValueWhenFrameCannotBeTakenAgain)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Build(), publicStaticMethodAttributes);

    FakeValue sumValue;
    FakeValue tempValue;
    SetUpLocal(0, pSumLocalName, sumValue);
    SetUpLocal(1, pTempLocalName, tempValue);
    m_frame.localsEnum.count = 2;

    // The eval of the first variable continues the debuggee, so the lookup of the frame of the second variable
    // succeeds with no frame.
    const auto releaseFrame = [](const std::string &name) -> HRESULT
    {
        if (name == "sum")
        {
            GetStub().pFrame = nullptr;
        }
        return S_OK;
    };

    ASSERT_EQ(WalkWithCallback(releaseFrame), S_OK);
    ExpectWalkedNames({"sum", "temp"});
    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&sumValue));
    EXPECT_EQ(m_walked.at(1).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(1).pValue, nullptr);
    ExpectFrameRequests(2);
    ExpectNoHeldReferences();
}

// The walker stops the walk when the callback of a local variable reports the fast exit, and reports success to the
// caller: the walker offers neither the local variables after it nor the local constants of the method.
TEST_F(WalkerStackVarsTest, StopsWalkWhenLocalCallbackExits)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Build(), publicStaticMethodAttributes);

    FakeValue sumValue;
    FakeValue tempValue;
    SetUpLocal(0, pSumLocalName, sumValue);
    SetUpLocal(1, pTempLocalName, tempValue);
    m_frame.localsEnum.count = 2;
    AddConstant(pTotalConstantName, {sigInt32});
    FakeValue totalValue;
    GetStub().pLiteralValue = &totalValue;

    ASSERT_EQ(WalkWithExit("sum"), S_OK);
    ExpectWalkedNames({"sum"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&sumValue));
    // The walker reads the name of the local variable of the fast exit only, and reads no local constant.
    ASSERT_EQ(GetStub().localVariableRequests.size(), 1U);
    EXPECT_TRUE(GetStub().localConstantsRequests.empty());
    EXPECT_TRUE(GetStub().literalLocalRequests.empty());
    ExpectNoHeldReferences();
}

// A failed callback of a local variable fails the walk, and the walker reports the result of the callback to the
// caller.
TEST_F(WalkerStackVarsTest, FailsWhenLocalCallbackFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Build(), publicStaticMethodAttributes);

    FakeValue sumValue;
    FakeValue tempValue;
    SetUpLocal(0, pSumLocalName, sumValue);
    SetUpLocal(1, pTempLocalName, tempValue);
    m_frame.localsEnum.count = 2;

    EXPECT_EQ(WalkWithResult(E_FAIL), E_FAIL);
    ExpectWalkedNames({"sum"});

    // The walker reads no further local variable of the frame after the failed callback.
    ASSERT_EQ(GetStub().localVariableRequests.size(), 1U);
    ExpectNoHeldReferences();
}

// The walker does not offer a local variable of a display class: it offers the fields of the display class object
// instead, which hold the locals that the compiler hoisted into the object.
TEST_F(WalkerStackVarsTest, WalksDisplayClassLocalFields)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, MethodSig().Param({sigInt32}).Build());
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pCountParameterName);

    FakeValue thisValue;
    FakeValue countValue;
    FakeValue displayClassValue;
    FakeValue sumValue;
    SetUpArgument(0, thisValue);
    SetUpArgument(1, countValue);
    SetUpLocal(0, pDisplayClassLocalName, displayClassValue);
    SetUpLocal(1, pSumLocalName, sumValue);
    m_frame.argumentsEnum.count = 2;
    m_frame.localsEnum.count = 2;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this", "count", "sum"});

    ASSERT_EQ(GetStub().generatedClassFieldsRequests.size(), 1U);
    const WalkerStackVarsStub::GeneratedClassFieldsRequest &fieldsRequest =
        GetStub().generatedClassFieldsRequests.at(0);
    EXPECT_EQ(fieldsRequest.pMDImport, static_cast<IMetaDataImport *>(&m_metaDataImport));
    EXPECT_EQ(fieldsRequest.pInputValue, static_cast<ICorDebugValue *>(&displayClassValue));
    EXPECT_EQ(fieldsRequest.currentIlOffset, currentIlOffset);
    EXPECT_EQ(fieldsRequest.methodDef, methodDef);
    EXPECT_EQ(fieldsRequest.pModule, static_cast<ICorDebugModule *>(&m_module));
    // The walker reports the names of the variables that it offered before the display class local to the walk of the
    // fields, so the walk does not offer them a second time.
    EXPECT_EQ(fieldsRequest.usedNames.count(WSTRING(pCountParameterName)), 1U);
    EXPECT_EQ(fieldsRequest.usedNames.count(WSTRING(pSumLocalName)), 0U);
    // The display class local itself is not a variable of the frame, so its name is not reported as used.
    EXPECT_EQ(fieldsRequest.usedNames.count(WSTRING(pDisplayClassLocalName)), 0U);
    EXPECT_EQ(displayClassValue.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A local variable of a synthesized name that is not a display class local is offered by its name from the PDB: only
// the display class locals are replaced with the walk of the fields of their object.
TEST_F(WalkerStackVarsTest, WalksSynthesizedLocalOfOtherGeneratedKind)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Build(), publicStaticMethodAttributes);

    FakeValue sumValue;
    SetUpLocal(0, pHoistedLocalName, sumValue);
    m_frame.localsEnum.count = 1;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"<sum>5__1"});

    EXPECT_TRUE(GetStub().generatedClassFieldsRequests.empty());
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&sumValue));
    ExpectFrameRequests(1);
    ExpectNoHeldReferences();
}

// A display class local variable whose value the debuggee cannot read is skipped without failing the walk, since the
// compiler can optimize the object away: the walk continues with the other locals of the frame.
TEST_F(WalkerStackVarsTest, SkipsUnavailableDisplayClassLocal)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build(), publicStaticMethodAttributes);

    GetStub().localVariables.emplace(0,
                                     WalkerStackVarsStub::LocalVariableResult{S_OK, WSTRING(pDisplayClassLocalName)});
    m_frame.locals.emplace(0, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    FakeValue sumValue;
    SetUpLocal(1, pSumLocalName, sumValue);
    m_frame.localsEnum.count = 2;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"sum"});

    EXPECT_TRUE(GetStub().generatedClassFieldsRequests.empty());
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&sumValue));
    ExpectNoHeldReferences();
}

// A frame whose IL frame interface the debugger cannot query makes resolving the values of the following variables
// fail, and the walk keeps going: the eval of the callback can resume the debuggee into a frame that is not an IL
// frame. The walker takes the frame again for every variable, so the walk recovers when the interface is available
// again.
TEST_F(WalkerStackVarsTest, ReportsFailedValueWhenILFrameQueryFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Param({sigInt32}).Build(),
                                              publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pTitleParameterName);

    FakeValue titleValue;
    FakeValue displayClassValue;
    FakeValue sumValue;
    FakeValue tempValue;
    SetUpArgument(0, titleValue);
    SetUpLocal(0, pDisplayClassLocalName, displayClassValue);
    SetUpLocal(1, pSumLocalName, sumValue);
    SetUpLocal(2, pTempLocalName, tempValue);
    m_frame.argumentsEnum.count = 1;
    m_frame.localsEnum.count = 3;

    // The frame of the debuggee is not an IL frame after the eval of the argument, and it is an IL frame again after
    // the eval of the local variable of the name "sum".
    const auto toggleILFrame = [this](const std::string &name) -> HRESULT
    {
        if (name == "title")
        {
            m_frame.supportILFrame = false;
        }
        if (name == "sum")
        {
            m_frame.supportILFrame = true;
        }
        return S_OK;
    };

    ASSERT_EQ(WalkWithCallback(toggleILFrame), S_OK);
    ExpectWalkedNames({"title", "sum", "temp"});

    // The display class local whose value cannot be resolved is skipped, the local variable after it is reported as
    // unavailable, and the last local variable is resolved when the interface is available again.
    EXPECT_TRUE(GetStub().generatedClassFieldsRequests.empty());
    ASSERT_EQ(m_walked.size(), 3U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&titleValue));
    EXPECT_EQ(m_walked.at(1).getValueResult, E_NOINTERFACE);
    EXPECT_EQ(m_walked.at(1).pValue, nullptr);
    EXPECT_EQ(m_walked.at(2).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(2).pValue, static_cast<ICorDebugValue *>(&tempValue));

    ExpectFrameRequests(4);
    ExpectNoHeldReferences();
}

// The walker stops the walk when the walk of the display class fields reports the fast exit, and reports success to
// the caller.
TEST_F(WalkerStackVarsTest, StopsWalkWhenDisplayClassFieldsExit)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build(), publicStaticMethodAttributes);

    FakeValue displayClassValue;
    FakeValue sumValue;
    SetUpLocal(0, pDisplayClassLocalName, displayClassValue);
    SetUpLocal(1, pSumLocalName, sumValue);
    m_frame.localsEnum.count = 2;
    GetStub().walkGeneratedClassFieldsResult = S_CAN_EXIT;

    ASSERT_EQ(Walk(), S_OK);
    EXPECT_TRUE(m_walked.empty());

    ASSERT_EQ(GetStub().generatedClassFieldsRequests.size(), 1U);
    EXPECT_EQ(GetStub().localVariableRequests.size(), 1U);
    ExpectNoHeldReferences();
}

// A failed walk of the display class fields fails the walk of the variables of the frame.
TEST_F(WalkerStackVarsTest, FailsWhenDisplayClassFieldsWalkFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build(), publicStaticMethodAttributes);

    FakeValue displayClassValue;
    FakeValue sumValue;
    SetUpLocal(0, pDisplayClassLocalName, displayClassValue);
    SetUpLocal(1, pSumLocalName, sumValue);
    m_frame.localsEnum.count = 2;
    GetStub().walkGeneratedClassFieldsResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(GetStub().localVariableRequests.size(), 1U);
    EXPECT_EQ(displayClassValue.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// -----------------------------------------------------------------------------
// WalkStackVars() local constants
// -----------------------------------------------------------------------------

// The walker reads the local constants of the method from the PDB, parses the signature of every constant and creates
// the value of the constant through the eval exec helpers, after the local variables of the frame.
TEST_F(WalkerStackVarsTest, WalksLocalConstants)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Param({sigInt32}).Build(),
                                              publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pCountParameterName);

    FakeValue countValue;
    FakeValue sumValue;
    FakeValue totalValue;
    SetUpArgument(0, countValue);
    SetUpLocal(0, pSumLocalName, sumValue);
    AddConstant(pTotalConstantName, {sigInt32});
    // The string constant carries the bytes of its value after the element type of the signature.
    AddConstant(pTextConstantName, {sigString, 'h', 'i'});
    m_frame.argumentsEnum.count = 1;
    m_frame.localsEnum.count = 1;
    GetStub().pLiteralValue = &totalValue;
    GetStub().literalDisplayTypeName = "int";

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"count", "sum", "total", "text"});

    ASSERT_EQ(GetStub().literalLocalRequests.size(), 2U);
    EXPECT_EQ(GetStub().literalLocalRequests.at(0).pThread, static_cast<ICorDebugThread *>(&m_thread));
    EXPECT_EQ(GetStub().literalLocalRequests.at(0).elemType, ELEMENT_TYPE_I4);
    EXPECT_EQ(GetStub().literalLocalRequests.at(0).metadataTypeName, "int");
    EXPECT_EQ(GetStub().literalLocalRequests.at(1).pThread, static_cast<ICorDebugThread *>(&m_thread));
    EXPECT_EQ(GetStub().literalLocalRequests.at(1).elemType, ELEMENT_TYPE_STRING);
    EXPECT_EQ(GetStub().literalLocalRequests.at(1).metadataTypeName, "string");

    ASSERT_EQ(m_walked.size(), 4U);
    EXPECT_EQ(m_walked.at(2).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(2).pValue, static_cast<ICorDebugValue *>(&totalValue));
    EXPECT_EQ(m_walked.at(2).fallbackTypeName, "int");
    EXPECT_EQ(m_walked.at(3).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(3).pValue, static_cast<ICorDebugValue *>(&totalValue));
    EXPECT_EQ(m_walked.at(3).fallbackTypeName, "int");
    EXPECT_EQ(totalValue.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A constant of the PDB whose name is already used by an argument or a local variable of the frame is skipped, so the
// walk offers the name once.
TEST_F(WalkerStackVarsTest, SkipsConstantWithUsedName)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Param({sigInt32}).Build(),
                                              publicStaticMethodAttributes);
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pTotalConstantName);

    FakeValue totalValue;
    SetUpArgument(0, totalValue);
    AddConstant(pTotalConstantName, {sigInt32});
    AddConstant(pTextConstantName, {sigString});
    m_frame.argumentsEnum.count = 1;
    GetStub().pLiteralValue = &totalValue;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"total", "text"});
    EXPECT_EQ(GetStub().literalLocalRequests.size(), 1U);
    ExpectNoHeldReferences();
}

// Two constants of the PDB with the same name are offered once: the walker keeps the name of every offered constant
// in the set of the used names as well.
TEST_F(WalkerStackVarsTest, DeduplicatesLocalConstants)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Build(), publicStaticMethodAttributes);

    AddConstant(pTotalConstantName, {sigInt32});
    AddConstant(pTotalConstantName, {sigString});
    FakeValue totalValue;
    GetStub().pLiteralValue = &totalValue;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"total"});
    EXPECT_EQ(GetStub().literalLocalRequests.size(), 1U);
    ExpectNoHeldReferences();
}

// A constant of a synthesized name is a compiler generated constant, so the walker skips it.
TEST_F(WalkerStackVarsTest, SkipsSynthesizedConstant)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Build(), publicStaticMethodAttributes);

    AddConstant(pSynthesizedConstantName, {sigInt32});
    AddConstant(pTotalConstantName, {sigInt32});
    FakeValue totalValue;
    GetStub().pLiteralValue = &totalValue;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"total"});
    EXPECT_EQ(GetStub().literalLocalRequests.size(), 1U);
    ExpectNoHeldReferences();
}

// A failed read of the local constants of the method does not fail the walk: the method simply has no constants.
TEST_F(WalkerStackVarsTest, SkipsConstantsWhenReadFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Build(), publicStaticMethodAttributes);

    AddConstant(pTotalConstantName, {sigInt32});
    GetStub().getLocalConstantsResult = E_FAIL;

    ASSERT_EQ(Walk(), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(GetStub().literalLocalRequests.empty());
    ExpectNoHeldReferences();
}

// A constant whose value the eval exec helpers cannot create is reported to the caller, which keeps the walk going:
// the walk offers the constants after it as well.
TEST_F(WalkerStackVarsTest, ReportsConstantCreationFailure)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Build(), publicStaticMethodAttributes);

    AddConstant(pTotalConstantName, {sigInt32});
    AddConstant(pTextConstantName, {sigString});
    GetStub().createLiteralLocalValueResult = E_FAIL;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"total", "text"});
    EXPECT_EQ(GetStub().literalLocalRequests.size(), 2U);
    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_EQ(m_walked.at(1).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(1).pValue, nullptr);
    ExpectNoHeldReferences();
}

// A constant whose signature cannot be parsed fails the resolution of its value, and the walker creates no value for
// it.
TEST_F(WalkerStackVarsTest, ReportsConstantWithUnreadableSignature)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Build(), publicStaticMethodAttributes);

    // The PDB reports the constant without any signature bytes.
    AddConstant(pTotalConstantName, {});
    FakeValue totalValue;
    GetStub().pLiteralValue = &totalValue;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"total"});
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, E_POINTER);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_TRUE(GetStub().literalLocalRequests.empty());
    ExpectNoHeldReferences();
}

// A constant whose signature declares an element type that no constant has fails the parse of the signature, and the
// walker creates no value for the constant.
TEST_F(WalkerStackVarsTest, ReportsConstantWithUnsupportedElementType)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Build(), publicStaticMethodAttributes);

    AddConstant(pTotalConstantName, {sigUnknownElementType});
    FakeValue totalValue;
    GetStub().pLiteralValue = &totalValue;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"total"});
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, E_INVALIDARG);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_TRUE(GetStub().literalLocalRequests.empty());
    ExpectNoHeldReferences();
}

// A caller that does not ask for the fallback type name of a variable receives no display type name for a constant.
TEST_F(WalkerStackVarsTest, DoesNotReportConstantDisplayTypeNameWithoutFallbackRequest)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Build(), publicStaticMethodAttributes);

    AddConstant(pTotalConstantName, {sigInt32});
    FakeValue totalValue;
    GetStub().pLiteralValue = &totalValue;
    GetStub().literalDisplayTypeName = "int";

    ASSERT_EQ(Walk(false), S_OK);
    ExpectWalkedNames({"total"});
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&totalValue));
    EXPECT_TRUE(m_walked.at(0).fallbackTypeName.empty());
    ExpectNoHeldReferences();
}

// The walker stops the walk when the callback of a constant reports the fast exit, and reports success to the
// caller.
TEST_F(WalkerStackVarsTest, StopsWalkWhenConstantCallbackExits)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Build(), publicStaticMethodAttributes);

    AddConstant(pTotalConstantName, {sigInt32});
    AddConstant(pTextConstantName, {sigString});
    FakeValue totalValue;
    GetStub().pLiteralValue = &totalValue;

    ASSERT_EQ(WalkWithResult(S_CAN_EXIT), S_OK);
    ExpectWalkedNames({"total"});
    EXPECT_EQ(GetStub().literalLocalRequests.size(), 1U);
    ExpectNoHeldReferences();
}

// A failed callback of a constant fails the walk, and the walker offers no constant after it.
TEST_F(WalkerStackVarsTest, FailsWhenConstantCallbackFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Static().Build(), publicStaticMethodAttributes);

    AddConstant(pTotalConstantName, {sigInt32});
    AddConstant(pTextConstantName, {sigString});
    FakeValue totalValue;
    GetStub().pLiteralValue = &totalValue;

    EXPECT_EQ(WalkWithResult(E_FAIL), E_FAIL);
    ExpectWalkedNames({"total"});
    EXPECT_EQ(GetStub().literalLocalRequests.size(), 1U);
    ExpectNoHeldReferences();
}

// The walker keeps the names of the fields that the walk of a display class offered, so a constant of the same name as
// a field of the display class is skipped.
TEST_F(WalkerStackVarsTest, SkipsConstantWithNameOfDisplayClassField)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build(), publicStaticMethodAttributes);

    FakeValue displayClassValue;
    SetUpLocal(0, pDisplayClassLocalName, displayClassValue);
    m_frame.localsEnum.count = 1;
    // The walk of the display class fields offers a hoisted local variable of the name of the constant.
    GetStub().reportedFieldNames.emplace_back(pTotalConstantName);
    AddConstant(pTotalConstantName, {sigInt32});
    AddConstant(pTextConstantName, {sigString});
    FakeValue totalValue;
    GetStub().pLiteralValue = &totalValue;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"text"});
    EXPECT_EQ(GetStub().literalLocalRequests.size(), 1U);
    ExpectNoHeldReferences();
}

// -----------------------------------------------------------------------------
// WalkStackVars() generated class fields
// -----------------------------------------------------------------------------

// The "this" reference of an async method is the state machine object, so the walker reports the value of the "this"
// proxy field of the state machine as "this", resolves the user code class that encloses the state machine and walks
// the fields of the state machine object, which hold the hoisted locals of the async method.
TEST_F(WalkerStackVarsTest, WalksStateMachineFieldsOfAsyncMethod)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pStateMachineTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pMoveNextMethodName, MethodSig().Build());

    FakeValue stateMachineValue;
    FakeValue userThisValue;
    SetUpArgument(0, stateMachineValue);
    m_frame.argumentsEnum.count = 1;
    GetStub().pThisProxyFieldValue = &userThisValue;
    GetStub().userThisTypeDef = userTypeDef;
    FakeClass userClass;
    userClass.pModule = &m_module;
    userClass.token = userTypeDef;
    m_module.classes[userTypeDef] = &userClass;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this"});

    // The walker reports the value of the "this" proxy field of the state machine object as "this".
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&userThisValue));

    ASSERT_EQ(GetStub().findThisProxyFieldValueRequests.size(), 1U);
    const WalkerStackVarsStub::FindThisProxyFieldValueRequest &proxyRequest =
        GetStub().findThisProxyFieldValueRequests.at(0);
    EXPECT_EQ(proxyRequest.pMDImport, static_cast<IMetaDataImport *>(&m_metaDataImport));
    EXPECT_EQ(proxyRequest.pClass, static_cast<ICorDebugClass *>(&m_class));
    EXPECT_EQ(proxyRequest.typeDef, typeDef);
    EXPECT_EQ(proxyRequest.pInputValue, static_cast<ICorDebugValue *>(&stateMachineValue));

    ASSERT_EQ(GetStub().enclosingClassRequests.size(), 1U);
    EXPECT_EQ(GetStub().enclosingClassRequests.at(0).pMDImport, static_cast<IMetaDataImport *>(&m_metaDataImport));
    EXPECT_EQ(GetStub().enclosingClassRequests.at(0).typeDef, typeDef);
    const std::vector<mdTypeDef> expectedClassTokens{userTypeDef};
    EXPECT_EQ(m_module.requestedClassTokens, expectedClassTokens);

    ASSERT_EQ(GetStub().generatedClassFieldsRequests.size(), 1U);
    const WalkerStackVarsStub::GeneratedClassFieldsRequest &fieldsRequest =
        GetStub().generatedClassFieldsRequests.at(0);
    EXPECT_EQ(fieldsRequest.pMDImport, static_cast<IMetaDataImport *>(&m_metaDataImport));
    EXPECT_EQ(fieldsRequest.pInputValue, static_cast<ICorDebugValue *>(&stateMachineValue));
    EXPECT_EQ(fieldsRequest.currentIlOffset, currentIlOffset);
    EXPECT_EQ(fieldsRequest.methodDef, methodDef);
    EXPECT_EQ(fieldsRequest.pModule, static_cast<ICorDebugModule *>(&m_module));
    EXPECT_EQ(userThisValue.m_refCount, 1U);
    EXPECT_EQ(userClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walker walks the fields of the state machine object of an async method and then the primary constructor
// parameter fields of the user code class that encloses the state machine, which it reads from the value of "this"
// that the state machine object stores in its "this" proxy field.
TEST_F(WalkerStackVarsTest, WalksPrimaryConstructorFieldsOfEnclosingClass)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pStateMachineTypeName);
    SetUpMethod(typeDef, pMoveNextMethodName, MethodSig().Build());

    const mdFieldDef titleFieldDef =
        m_metaDataImport.AddFieldDef(userTypeDef, pTitleFieldName, publicInstanceFieldAttributes, {sigString});

    FakeValue stateMachineValue;
    FakeValue userThisValue;
    FakeValue titleFieldValue;
    SetUpArgument(0, stateMachineValue);
    m_frame.argumentsEnum.count = 1;
    GetStub().pThisProxyFieldValue = &userThisValue;
    GetStub().userThisTypeDef = userTypeDef;
    FakeClass userClass;
    userClass.pModule = &m_module;
    userClass.token = userTypeDef;
    m_module.classes[userTypeDef] = &userClass;
    userThisValue.objectValue.fieldValues.emplace(std::make_pair(userTypeDef, titleFieldDef), &titleFieldValue);

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this", "title"});

    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&userThisValue));
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&titleFieldValue));

    // The walker walks the fields of the state machine object and then reads the field of the user code class from
    // the value of "this".
    ASSERT_EQ(GetStub().generatedClassFieldsRequests.size(), 1U);
    EXPECT_EQ(GetStub().generatedClassFieldsRequests.at(0).pInputValue,
              static_cast<ICorDebugValue *>(&stateMachineValue));
    ASSERT_EQ(userThisValue.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(userThisValue.objectValue.getFieldValueRequests.at(0).classToken, userTypeDef);
    EXPECT_EQ(userThisValue.objectValue.getFieldValueRequests.at(0).fieldDef, titleFieldDef);
    EXPECT_EQ(titleFieldValue.m_refCount, 1U);
    EXPECT_EQ(userClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The "this" reference of an async method that the debugger cannot read is still offered, and the walker looks for no
// "this" proxy field and walks no fields, since there is no state machine object to read the fields of.
TEST_F(WalkerStackVarsTest, OffersUnavailableThisOfGeneratedMethod)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pStateMachineTypeName);
    SetUpMethod(typeDef, pMoveNextMethodName, MethodSig().Build());

    m_frame.arguments.emplace(0, FakeFrame::Variable{CORDBG_E_IL_VAR_NOT_AVAILABLE, nullptr});
    m_frame.argumentsEnum.count = 1;
    GetStub().displayTypeName = "Ns.Worker";

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, CORDBG_E_IL_VAR_NOT_AVAILABLE);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_EQ(m_walked.at(0).fallbackTypeName, "Ns.Worker");

    EXPECT_TRUE(GetStub().findThisProxyFieldValueRequests.empty());
    EXPECT_TRUE(GetStub().enclosingClassRequests.empty());
    EXPECT_TRUE(m_module.requestedClassTokens.empty());
    EXPECT_TRUE(GetStub().generatedClassFieldsRequests.empty());
    EXPECT_EQ(GetStub().displayTypeNameRequests.size(), 1U);
    ExpectNoHeldReferences();
}

// The walker stops the walk when the callback of the "this" proxy field of a generated class reports the fast exit,
// and does not walk the fields of the generated class object after it.
TEST_F(WalkerStackVarsTest, StopsWalkWhenProxyThisCallbackExits)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pStateMachineTypeName);
    SetUpMethod(typeDef, pMoveNextMethodName, MethodSig().Build());

    FakeValue stateMachineValue;
    FakeValue userThisValue;
    SetUpArgument(0, stateMachineValue);
    m_frame.argumentsEnum.count = 1;
    GetStub().pThisProxyFieldValue = &userThisValue;
    GetStub().userThisTypeDef = userTypeDef;
    FakeClass userClass;
    userClass.pModule = &m_module;
    userClass.token = userTypeDef;
    m_module.classes[userTypeDef] = &userClass;

    ASSERT_EQ(WalkWithResult(S_CAN_EXIT), S_OK);
    ExpectWalkedNames({"this"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&userThisValue));
    EXPECT_EQ(userThisValue.m_refCount, 1U);

    ASSERT_EQ(GetStub().findThisProxyFieldValueRequests.size(), 1U);
    EXPECT_EQ(GetStub().enclosingClassRequests.size(), 1U);
    EXPECT_TRUE(GetStub().generatedClassFieldsRequests.empty());
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    EXPECT_EQ(userClass.m_refCount, 1U);
    ExpectFrameRequests(1);
    ExpectNoHeldReferences();
}

// A failed callback of the "this" proxy field of a generated class fails the walk, and the walker does not walk the
// fields of the generated class object after it.
TEST_F(WalkerStackVarsTest, FailsWhenProxyThisCallbackFails)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pStateMachineTypeName);
    SetUpMethod(typeDef, pMoveNextMethodName, MethodSig().Build());

    FakeValue stateMachineValue;
    FakeValue userThisValue;
    SetUpArgument(0, stateMachineValue);
    m_frame.argumentsEnum.count = 1;
    GetStub().pThisProxyFieldValue = &userThisValue;
    GetStub().userThisTypeDef = userTypeDef;
    FakeClass userClass;
    userClass.pModule = &m_module;
    userClass.token = userTypeDef;
    m_module.classes[userTypeDef] = &userClass;

    EXPECT_EQ(WalkWithResult(E_FAIL), E_FAIL);
    ExpectWalkedNames({"this"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&userThisValue));
    // The callback of the walk released the value of "this" that the walker reported.
    EXPECT_EQ(userThisValue.m_refCount, 1U);

    ASSERT_EQ(GetStub().findThisProxyFieldValueRequests.size(), 1U);
    EXPECT_EQ(GetStub().enclosingClassRequests.size(), 1U);
    EXPECT_TRUE(GetStub().generatedClassFieldsRequests.empty());
    EXPECT_EQ(userClass.m_refCount, 1U);
    ExpectFrameRequests(1);
    ExpectNoHeldReferences();
}

// The walker recognizes a lambda method by the name of the method and of its display class, and walks the fields of
// the display class object that "this" refers to, the same way as the fields of a state machine object.
TEST_F(WalkerStackVarsTest, WalksFieldsOfLambdaMethod)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pDisplayClassTypeName);
    SetUpMethod(typeDef, pLambdaMethodName, MethodSig().Build());

    FakeValue displayClassValue;
    FakeValue userThisValue;
    SetUpArgument(0, displayClassValue);
    m_frame.argumentsEnum.count = 1;
    GetStub().pThisProxyFieldValue = &userThisValue;
    GetStub().userThisTypeDef = userTypeDef;
    FakeClass userClass;
    userClass.pModule = &m_module;
    userClass.token = userTypeDef;
    m_module.classes[userTypeDef] = &userClass;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this"});
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&userThisValue));

    ASSERT_EQ(GetStub().generatedClassFieldsRequests.size(), 1U);
    EXPECT_EQ(GetStub().generatedClassFieldsRequests.at(0).pInputValue,
              static_cast<ICorDebugValue *>(&displayClassValue));
    EXPECT_EQ(userClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walker offers the local variables and the local constants of an async method before it walks the fields of the
// state machine object, so the walk of the fields knows the names of the variables that were already offered.
TEST_F(WalkerStackVarsTest, WalksGeneratedClassFieldsAfterLocalsAndConstants)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pStateMachineTypeName);
    SetUpMethod(typeDef, pMoveNextMethodName, MethodSig().Build());

    FakeValue stateMachineValue;
    FakeValue userThisValue;
    FakeValue sumValue;
    FakeValue totalValue;
    SetUpArgument(0, stateMachineValue);
    m_frame.argumentsEnum.count = 1;
    SetUpLocal(0, pSumLocalName, sumValue);
    m_frame.localsEnum.count = 1;
    AddConstant(pTotalConstantName, {sigInt32});
    GetStub().pLiteralValue = &totalValue;
    GetStub().pThisProxyFieldValue = &userThisValue;
    GetStub().userThisTypeDef = userTypeDef;
    FakeClass userClass;
    userClass.pModule = &m_module;
    userClass.token = userTypeDef;
    m_module.classes[userTypeDef] = &userClass;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this", "sum", "total"});

    ASSERT_EQ(GetStub().generatedClassFieldsRequests.size(), 1U);
    const auto &usedNames = GetStub().generatedClassFieldsRequests.at(0).usedNames;
    EXPECT_EQ(usedNames.count(WSTRING(pSumLocalName)), 1U);
    EXPECT_EQ(usedNames.count(WSTRING(pTotalConstantName)), 1U);
    EXPECT_EQ(userThisValue.m_refCount, 1U);
    EXPECT_EQ(userClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A generated class object without a "this" proxy field reports no "this", and the walker walks the fields of the
// object and resolves no user code class.
TEST_F(WalkerStackVarsTest, SkipsThisWhenThisProxyFieldMissing)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pStateMachineTypeName);
    SetUpMethod(typeDef, pMoveNextMethodName, MethodSig().Build());

    FakeValue stateMachineValue;
    SetUpArgument(0, stateMachineValue);
    m_frame.argumentsEnum.count = 1;
    GetStub().pThisProxyFieldValue = nullptr;

    ASSERT_EQ(Walk(), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_EQ(GetStub().findThisProxyFieldValueRequests.size(), 1U);
    EXPECT_TRUE(GetStub().enclosingClassRequests.empty());
    EXPECT_TRUE(m_module.requestedClassTokens.empty());
    ASSERT_EQ(GetStub().generatedClassFieldsRequests.size(), 1U);
    ExpectNoHeldReferences();
}

// A failed walk of the fields of the state machine object fails the walk of the variables of the frame, and the
// walker walks no primary constructor parameter field after it.
TEST_F(WalkerStackVarsTest, FailsWhenStateMachineFieldsWalkFails)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pStateMachineTypeName);
    SetUpMethod(typeDef, pMoveNextMethodName, MethodSig().Build());

    FakeValue stateMachineValue;
    FakeValue userThisValue;
    SetUpArgument(0, stateMachineValue);
    m_frame.argumentsEnum.count = 1;
    GetStub().pThisProxyFieldValue = &userThisValue;
    GetStub().userThisTypeDef = userTypeDef;
    FakeClass userClass;
    userClass.pModule = &m_module;
    userClass.token = userTypeDef;
    m_module.classes[userTypeDef] = &userClass;
    GetStub().walkGeneratedClassFieldsResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    ExpectWalkedNames({"this"});
    // The walker dereferences the value of "this" before it walks the primary constructor parameter fields, so the
    // absence of a dereference request shows that the walker stopped at the failed walk of the fields.
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    EXPECT_EQ(userThisValue.m_refCount, 1U);
    EXPECT_EQ(userClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A failed lookup of the "this" proxy field of a generated class fails the walk of the variables of the frame.
TEST_F(WalkerStackVarsTest, FailsWhenThisProxyFieldLookupFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pStateMachineTypeName);
    SetUpMethod(typeDef, pMoveNextMethodName, MethodSig().Build());

    FakeValue stateMachineValue;
    SetUpArgument(0, stateMachineValue);
    m_frame.argumentsEnum.count = 1;
    GetStub().findThisProxyFieldValueResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(GetStub().generatedClassFieldsRequests.empty());
    ExpectNoHeldReferences();
}

// A failed lookup of the class of the user code that encloses a generated class fails the walk of the variables of
// the frame.
TEST_F(WalkerStackVarsTest, FailsWhenEnclosingClassLookupFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pStateMachineTypeName);
    SetUpMethod(typeDef, pMoveNextMethodName, MethodSig().Build());

    FakeValue stateMachineValue;
    FakeValue userThisValue;
    SetUpArgument(0, stateMachineValue);
    m_frame.argumentsEnum.count = 1;
    GetStub().pThisProxyFieldValue = &userThisValue;
    GetStub().getEnclosingClassResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_module.requestedClassTokens.empty());
    ExpectNoHeldReferences();
}

// A user code class that the module does not declare fails the walk of the variables of the frame.
TEST_F(WalkerStackVarsTest, FailsWhenUserClassUnavailable)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pStateMachineTypeName);
    SetUpMethod(typeDef, pMoveNextMethodName, MethodSig().Build());

    FakeValue stateMachineValue;
    FakeValue userThisValue;
    SetUpArgument(0, stateMachineValue);
    m_frame.argumentsEnum.count = 1;
    GetStub().pThisProxyFieldValue = &userThisValue;
    GetStub().userThisTypeDef = userTypeDef;

    EXPECT_EQ(Walk(), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    const std::vector<mdTypeDef> expectedClassTokens{userTypeDef};
    EXPECT_EQ(m_module.requestedClassTokens, expectedClassTokens);
    EXPECT_EQ(userThisValue.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walker walks the primary constructor parameter fields of the class of "this" only when the enclosing class of
// the generated class is a type definition, since only a type definition declares fields.
TEST_F(WalkerStackVarsTest, SkipsPrimaryConstructorFieldsForOtherToken)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pStateMachineTypeName);
    SetUpMethod(typeDef, pMoveNextMethodName, MethodSig().Build());

    FakeValue stateMachineValue;
    FakeValue userThisValue;
    SetUpArgument(0, stateMachineValue);
    m_frame.argumentsEnum.count = 1;
    GetStub().pThisProxyFieldValue = &userThisValue;

    // The class of the user code is reported by a token of the TypeRef table, which declares no fields.
    const mdToken userTypeToken = TokenFromRid(1U, mdtTypeRef);
    GetStub().userThisTypeDef = userTypeToken;
    FakeClass userClass;
    userClass.pModule = &m_module;
    userClass.token = userTypeToken;
    m_module.classes[userTypeToken] = &userClass;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this"});
    // The walker dereferences the value of "this" before it walks the primary constructor parameter fields, so the
    // absence of a dereference request shows that the walker skipped the fields.
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    EXPECT_EQ(userThisValue.m_refCount, 1U);
    EXPECT_EQ(userClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walker stops the walk when the walk of the fields of a generated class object reports the fast exit, and does
// not walk the primary constructor parameter fields after it.
TEST_F(WalkerStackVarsTest, StopsWalkWhenGeneratedClassFieldsExit)
{
    const mdTypeDef userTypeDef = m_metaDataImport.AddTypeDef(pUserTypeName);
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pStateMachineTypeName);
    SetUpMethod(typeDef, pMoveNextMethodName, MethodSig().Build());

    FakeValue stateMachineValue;
    FakeValue userThisValue;
    SetUpArgument(0, stateMachineValue);
    m_frame.argumentsEnum.count = 1;
    GetStub().pThisProxyFieldValue = &userThisValue;
    GetStub().userThisTypeDef = userTypeDef;
    FakeClass userClass;
    userClass.pModule = &m_module;
    userClass.token = userTypeDef;
    m_module.classes[userTypeDef] = &userClass;
    GetStub().walkGeneratedClassFieldsResult = S_CAN_EXIT;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this"});
    EXPECT_TRUE(GetStub().dereferenceRequests.empty());
    EXPECT_EQ(stateMachineValue.m_refCount, 1U);
    EXPECT_EQ(userThisValue.m_refCount, 1U);
    EXPECT_EQ(userClass.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// -----------------------------------------------------------------------------
// WalkStackVars() primary constructor parameter fields
// -----------------------------------------------------------------------------

// A class with a primary constructor declares the parameters of the constructor as the backing fields of the class,
// so the walker offers the primary constructor parameter fields of the class of "this" after the local constants of
// the method, with the names of the parameters. The static fields, the literal fields, the fields of a normal name
// and the fields of a compiler generated name of another kind are not primary constructor parameter fields.
TEST_F(WalkerStackVarsTest, WalksPrimaryConstructorParameterFields)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    const mdFieldDef titleFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pTitleFieldName, publicInstanceFieldAttributes, {sigString});
    m_metaDataImport.AddFieldDef(typeDef, pStaticFieldName, publicStaticFieldAttributes, {sigString});
    m_metaDataImport.AddFieldDef(typeDef, pLiteralFieldName, publicLiteralFieldAttributes, {sigString});
    m_metaDataImport.AddFieldDef(typeDef, pNormalFieldName, publicInstanceFieldAttributes, {sigString});
    m_metaDataImport.AddFieldDef(typeDef, pHoistedLocalName, publicInstanceFieldAttributes, {sigInt32});
    const mdFieldDef ageFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pAgeFieldName, publicInstanceFieldAttributes, {sigInt32});

    FakeValue thisValue;
    FakeValue titleFieldValue;
    FakeValue ageFieldValue;
    SetUpArgument(0, thisValue);
    m_frame.argumentsEnum.count = 1;
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, titleFieldDef), &titleFieldValue);
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, ageFieldDef), &ageFieldValue);

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this", "title", "age"});

    ASSERT_EQ(m_walked.size(), 3U);
    EXPECT_EQ(m_walked.at(1).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&titleFieldValue));
    EXPECT_EQ(m_walked.at(2).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(2).pValue, static_cast<ICorDebugValue *>(&ageFieldValue));

    // The walker reads the value of every primary constructor parameter field of the value of "this" and dereferences
    // that value again for every field, since the callback of a field can neuter the value.
    ASSERT_EQ(thisValue.objectValue.getFieldValueRequests.size(), 2U);
    EXPECT_EQ(thisValue.objectValue.getFieldValueRequests.at(0).classToken, typeDef);
    EXPECT_EQ(thisValue.objectValue.getFieldValueRequests.at(0).fieldDef, titleFieldDef);
    EXPECT_EQ(thisValue.objectValue.getFieldValueRequests.at(1).classToken, typeDef);
    EXPECT_EQ(thisValue.objectValue.getFieldValueRequests.at(1).fieldDef, ageFieldDef);
    ASSERT_EQ(GetStub().dereferenceRequests.size(), 3U);
    for (const ICorDebugValue *pDereferencedValue : GetStub().dereferenceRequests)
    {
        EXPECT_EQ(pDereferencedValue, static_cast<ICorDebugValue *>(&thisValue));
    }
    EXPECT_EQ(titleFieldValue.m_refCount, 1U);
    EXPECT_EQ(ageFieldValue.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A primary constructor parameter field whose name is already used by an argument of the method is skipped, so the
// walk offers the name of the parameter of the constructor once.
TEST_F(WalkerStackVarsTest, SkipsPrimaryConstructorFieldWithUsedName)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    const mdMethodDef methodDef = SetUpMethod(typeDef, pRunMethodName, MethodSig().Param({sigString}).Build());
    m_metaDataImport.AddParamDef(methodDef, 1, 0, pTitleParameterName);

    m_metaDataImport.AddFieldDef(typeDef, pTitleFieldName, publicInstanceFieldAttributes, {sigString});
    const mdFieldDef ageFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pAgeFieldName, publicInstanceFieldAttributes, {sigInt32});

    FakeValue thisValue;
    FakeValue titleArgumentValue;
    FakeValue ageFieldValue;
    SetUpArgument(0, thisValue);
    SetUpArgument(1, titleArgumentValue);
    m_frame.argumentsEnum.count = 2;
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, ageFieldDef), &ageFieldValue);

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this", "title", "age"});
    ASSERT_EQ(m_walked.size(), 3U);
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&titleArgumentValue));
    EXPECT_EQ(m_walked.at(2).pValue, static_cast<ICorDebugValue *>(&ageFieldValue));

    // The walker requests the value of the field of the age parameter only, since it skips the field of the title
    // parameter before it reads its value.
    ASSERT_EQ(thisValue.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(thisValue.objectValue.getFieldValueRequests.at(0).fieldDef, ageFieldDef);
    ExpectNoHeldReferences();
}

// Two primary constructor parameter fields of the same parameter name are offered once: the walker keeps the name of
// every offered parameter in the set of the used names.
TEST_F(WalkerStackVarsTest, DeduplicatesPrimaryConstructorParameterFields)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    const mdFieldDef titleFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pTitleFieldName, publicInstanceFieldAttributes, {sigString});
    m_metaDataImport.AddFieldDef(typeDef, pRepeatedTitleFieldName, publicInstanceFieldAttributes, {sigString});

    FakeValue thisValue;
    FakeValue titleFieldValue;
    SetUpArgument(0, thisValue);
    m_frame.argumentsEnum.count = 1;
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, titleFieldDef), &titleFieldValue);

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this", "title"});
    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&titleFieldValue));
    ASSERT_EQ(thisValue.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(thisValue.objectValue.getFieldValueRequests.at(0).fieldDef, titleFieldDef);
    ExpectNoHeldReferences();
}

// A primary constructor parameter field whose name is already used by a local constant of the method is skipped: the
// walker keeps the names of the constants in the set of the used names as well.
TEST_F(WalkerStackVarsTest, SkipsPrimaryConstructorFieldWithConstantName)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());
    m_metaDataImport.AddFieldDef(typeDef, pTitleFieldName, publicInstanceFieldAttributes, {sigString});
    const mdFieldDef ageFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pAgeFieldName, publicInstanceFieldAttributes, {sigInt32});

    FakeValue thisValue;
    FakeValue titleConstantValue;
    FakeValue ageFieldValue;
    SetUpArgument(0, thisValue);
    m_frame.argumentsEnum.count = 1;
    AddConstant(pTitleParameterName, {sigString});
    GetStub().pLiteralValue = &titleConstantValue;
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, ageFieldDef), &ageFieldValue);

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this", "title", "age"});
    ASSERT_EQ(m_walked.size(), 3U);
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&titleConstantValue));
    EXPECT_EQ(m_walked.at(2).pValue, static_cast<ICorDebugValue *>(&ageFieldValue));

    // The walker requests the value of the field of the age parameter only, since it skips the field of the title
    // parameter before it reads its value.
    ASSERT_EQ(thisValue.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(thisValue.objectValue.getFieldValueRequests.at(0).fieldDef, ageFieldDef);
    ExpectNoHeldReferences();
}

// A primary constructor parameter field whose name is already used by a field that the walk of a display class of the
// method offered is skipped: the walk of the display class fields keeps the names of the fields it offered as well.
TEST_F(WalkerStackVarsTest, SkipsPrimaryConstructorFieldWithDisplayClassFieldName)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    m_metaDataImport.AddFieldDef(typeDef, pTitleFieldName, publicInstanceFieldAttributes, {sigString});
    const mdFieldDef ageFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pAgeFieldName, publicInstanceFieldAttributes, {sigInt32});

    FakeValue thisValue;
    FakeValue displayClassValue;
    FakeValue ageFieldValue;
    SetUpArgument(0, thisValue);
    m_frame.argumentsEnum.count = 1;
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, ageFieldDef), &ageFieldValue);
    // The display class local of the method holds a hoisted local variable of the name of the parameter of the
    // constructor.
    SetUpLocal(0, pDisplayClassLocalName, displayClassValue);
    m_frame.localsEnum.count = 1;
    GetStub().reportedFieldNames.emplace_back(pTitleParameterName);

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this", "age"});

    // The walker requests the value of the field of the age parameter only, since it skips the field of the title
    // parameter before it reads its value.
    ASSERT_EQ(thisValue.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(thisValue.objectValue.getFieldValueRequests.at(0).fieldDef, ageFieldDef);
    EXPECT_EQ(displayClassValue.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A "this" reference that resolves to a null reference has no fields, so the walker offers no primary constructor
// parameter field.
TEST_F(WalkerStackVarsTest, SkipsPrimaryConstructorFieldsOfNullThis)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    const mdFieldDef titleFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pTitleFieldName, publicInstanceFieldAttributes, {sigString});

    FakeValue thisValue;
    FakeValue titleFieldValue;
    SetUpArgument(0, thisValue);
    m_frame.argumentsEnum.count = 1;
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, titleFieldDef), &titleFieldValue);
    GetStub().dereferenceResults.emplace(static_cast<ICorDebugValue *>(&thisValue),
                                         WalkerStackVarsStub::DereferenceResult{S_OK, true, nullptr});

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this"});
    EXPECT_TRUE(thisValue.objectValue.getFieldValueRequests.empty());
    ExpectNoHeldReferences();
}

// A failed dereference of the value of "this" fails the walk of the primary constructor parameter fields, since the
// walker cannot read the fields of the value.
TEST_F(WalkerStackVarsTest, FailsWhenThisDereferenceFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());
    m_metaDataImport.AddFieldDef(typeDef, pTitleFieldName, publicInstanceFieldAttributes, {sigString});

    FakeValue thisValue;
    SetUpArgument(0, thisValue);
    m_frame.argumentsEnum.count = 1;
    GetStub().dereferenceResults.emplace(static_cast<ICorDebugValue *>(&thisValue),
                                         WalkerStackVarsStub::DereferenceResult{E_FAIL, false, nullptr});

    EXPECT_EQ(Walk(), E_FAIL);
    ExpectWalkedNames({"this"});
    EXPECT_TRUE(thisValue.objectValue.getFieldValueRequests.empty());
    EXPECT_EQ(thisValue.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A failed enumeration of the primary constructor parameter fields fails the walk of the variables of the frame.
TEST_F(WalkerStackVarsTest, FailsWhenPrimaryConstructorFieldsUnreadable)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());
    m_metaDataImport.AddFieldDef(typeDef, pTitleFieldName, publicInstanceFieldAttributes, {sigString});

    FakeValue thisValue;
    SetUpArgument(0, thisValue);
    m_frame.argumentsEnum.count = 1;
    m_metaDataImport.enumFieldsResult = E_FAIL;

    EXPECT_EQ(Walk(), E_FAIL);
    ExpectWalkedNames({"this"});
    ExpectNoHeldReferences();
}

// A primary constructor parameter field whose metadata the module does not report is skipped, and the walk reports
// success.
TEST_F(WalkerStackVarsTest, SkipsPrimaryConstructorFieldsWhenFieldPropsFail)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());
    m_metaDataImport.AddFieldDef(typeDef, pTitleFieldName, publicInstanceFieldAttributes, {sigString});

    FakeValue thisValue;
    SetUpArgument(0, thisValue);
    m_frame.argumentsEnum.count = 1;
    m_metaDataImport.getFieldPropsResult = E_FAIL;

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this"});
    EXPECT_TRUE(thisValue.objectValue.getFieldValueRequests.empty());
    ExpectNoHeldReferences();
}

// A failed read of the value of a primary constructor parameter field is reported to the caller, which keeps the walk
// going.
TEST_F(WalkerStackVarsTest, ReportsFailedPrimaryConstructorFieldValue)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());
    const mdFieldDef titleFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pTitleFieldName, publicInstanceFieldAttributes, {sigString});
    const mdFieldDef ageFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pAgeFieldName, publicInstanceFieldAttributes, {sigInt32});

    FakeValue thisValue;
    SetUpArgument(0, thisValue);
    m_frame.argumentsEnum.count = 1;
    // The object value of "this" reports no value for the fields, the same way as a field that the debuggee cannot
    // read fails the request.
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, titleFieldDef), nullptr);
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, ageFieldDef), nullptr);

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this", "title", "age"});
    ASSERT_EQ(m_walked.size(), 3U);
    EXPECT_EQ(m_walked.at(1).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(1).pValue, nullptr);
    EXPECT_EQ(m_walked.at(2).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(2).pValue, nullptr);
    EXPECT_EQ(thisValue.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// The walker dereferences the value of "this" again for every primary constructor parameter field, since the
// callback of a field can neuter the value: a failed dereference fails the resolution of the value of the field, and
// the walk keeps going.
TEST_F(WalkerStackVarsTest, ReportsFailedFieldValueWhenDereferenceFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());
    const mdFieldDef titleFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pTitleFieldName, publicInstanceFieldAttributes, {sigString});
    const mdFieldDef ageFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pAgeFieldName, publicInstanceFieldAttributes, {sigInt32});

    FakeValue thisValue;
    FakeValue titleFieldValue;
    FakeValue ageFieldValue;
    SetUpArgument(0, thisValue);
    m_frame.argumentsEnum.count = 1;
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, titleFieldDef), &titleFieldValue);
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, ageFieldDef), &ageFieldValue);

    // The callback of the field of the title parameter neuters the value of "this".
    const auto neuterThis = [&thisValue](const std::string &name) -> HRESULT
    {
        if (name == "title")
        {
            GetStub().dereferenceResults[static_cast<ICorDebugValue *>(&thisValue)] =
                WalkerStackVarsStub::DereferenceResult{E_FAIL, false, nullptr};
        }
        return S_OK;
    };

    ASSERT_EQ(WalkWithCallback(neuterThis), S_OK);
    ExpectWalkedNames({"this", "title", "age"});

    ASSERT_EQ(m_walked.size(), 3U);
    EXPECT_EQ(m_walked.at(1).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&titleFieldValue));
    EXPECT_EQ(m_walked.at(2).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(2).pValue, nullptr);

    // The walker requests no value of the field of the age parameter, since the dereference of the value of "this"
    // failed before it reads the field.
    ASSERT_EQ(thisValue.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(thisValue.objectValue.getFieldValueRequests.at(0).fieldDef, titleFieldDef);
    ExpectNoHeldReferences();
}

// A value of "this" that is not an object value has no readable fields: the resolution of every primary constructor
// parameter field fails, and the walk keeps going.
TEST_F(WalkerStackVarsTest, ReportsFailedFieldValueWhenObjectValueUnavailable)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());
    const mdFieldDef titleFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pTitleFieldName, publicInstanceFieldAttributes, {sigString});
    const mdFieldDef ageFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pAgeFieldName, publicInstanceFieldAttributes, {sigInt32});

    FakeValue thisValue;
    FakeValue titleFieldValue;
    FakeValue ageFieldValue;
    SetUpArgument(0, thisValue);
    m_frame.argumentsEnum.count = 1;
    thisValue.supportObjectValue = false;
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, titleFieldDef), &titleFieldValue);
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, ageFieldDef), &ageFieldValue);

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this", "title", "age"});

    ASSERT_EQ(m_walked.size(), 3U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&thisValue));
    EXPECT_EQ(m_walked.at(1).getValueResult, E_NOINTERFACE);
    EXPECT_EQ(m_walked.at(1).pValue, nullptr);
    EXPECT_EQ(m_walked.at(2).getValueResult, E_NOINTERFACE);
    EXPECT_EQ(m_walked.at(2).pValue, nullptr);

    // The walker dereferences the value of "this" for every field, but reads no field of a value that reports no
    // object value interface.
    ASSERT_EQ(GetStub().dereferenceRequests.size(), 3U);
    EXPECT_TRUE(thisValue.objectValue.getFieldValueRequests.empty());
    ExpectNoHeldReferences();
}

// The walker stops the walk when the callback of a primary constructor parameter field reports the fast exit, and
// reports success to the caller.
TEST_F(WalkerStackVarsTest, StopsWalkWhenPrimaryConstructorCallbackExits)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());
    const mdFieldDef titleFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pTitleFieldName, publicInstanceFieldAttributes, {sigString});
    const mdFieldDef ageFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pAgeFieldName, publicInstanceFieldAttributes, {sigInt32});

    FakeValue thisValue;
    FakeValue titleFieldValue;
    SetUpArgument(0, thisValue);
    m_frame.argumentsEnum.count = 1;
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, titleFieldDef), &titleFieldValue);
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, ageFieldDef), &titleFieldValue);

    ASSERT_EQ(WalkWithExit("title"), S_OK);
    ExpectWalkedNames({"this", "title"});
    // The callback of the field of the title parameter resolves the value of the field before it reports the fast
    // exit, and the walker never reads the value of the field of the age parameter.
    ASSERT_EQ(thisValue.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(thisValue.objectValue.getFieldValueRequests.at(0).fieldDef, titleFieldDef);
    EXPECT_EQ(titleFieldValue.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A failed callback of a primary constructor parameter field fails the walk, and the walker reports the result of the
// callback to the caller.
TEST_F(WalkerStackVarsTest, FailsWhenPrimaryConstructorCallbackFails)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());
    const mdFieldDef titleFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pTitleFieldName, publicInstanceFieldAttributes, {sigString});
    const mdFieldDef ageFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, pAgeFieldName, publicInstanceFieldAttributes, {sigInt32});

    FakeValue thisValue;
    FakeValue titleFieldValue;
    FakeValue ageFieldValue;
    SetUpArgument(0, thisValue);
    m_frame.argumentsEnum.count = 1;
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, titleFieldDef), &titleFieldValue);
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, ageFieldDef), &ageFieldValue);

    const auto failTitle = [](const std::string &name) -> HRESULT
    {
        return (name == "title") ? E_FAIL : S_OK;
    };

    EXPECT_EQ(WalkWithCallback(failTitle), E_FAIL);
    ExpectWalkedNames({"this", "title"});
    // The walker never reads the value of the field of the age parameter after the failed callback.
    ASSERT_EQ(thisValue.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(thisValue.objectValue.getFieldValueRequests.at(0).fieldDef, titleFieldDef);
    EXPECT_EQ(titleFieldValue.m_refCount, 1U);
    ExpectNoHeldReferences();
}

// A primary constructor parameter of a non-ASCII name is offered in its UTF-8 encoding, the same way as the
// arguments and the locals of the frame.
TEST_F(WalkerStackVarsTest, WalksPrimaryConstructorFieldWithNonAsciiName)
{
    const mdTypeDef typeDef = m_metaDataImport.AddTypeDef(pBookTypeName);
    SetUpMethod(typeDef, pRunMethodName, MethodSig().Build());

    // The field of the parameter `Сумма` of the primary constructor.
    const mdFieldDef sumFieldDef =
        m_metaDataImport.AddFieldDef(typeDef, W("<Сумма>P"), publicInstanceFieldAttributes, {sigInt32});

    FakeValue thisValue;
    FakeValue sumFieldValue;
    SetUpArgument(0, thisValue);
    m_frame.argumentsEnum.count = 1;
    thisValue.objectValue.fieldValues.emplace(std::make_pair(typeDef, sumFieldDef), &sumFieldValue);

    ASSERT_EQ(Walk(), S_OK);
    ExpectWalkedNames({"this", "Сумма"});
    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&sumFieldValue));
    ExpectNoHeldReferences();
}

} // unnamed namespace
