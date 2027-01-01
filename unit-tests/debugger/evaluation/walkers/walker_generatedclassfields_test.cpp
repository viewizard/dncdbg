// Copyright (c) 2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Generated class fields walking of the walkers
// (src/debugger/evaluation/walkers/walker_generatedclassfields.cpp).
//
// WalkGeneratedClassFields() offers the fields of the compiler generated display class (closure) of a stack frame to
// the callback of the caller: each field is offered with its UTF-8 name and a callback that resolves the value of the
// field, so the caller resolves the values of only the fields it shows. The walker enumerates the fields of the
// display class in the metadata of the module in batches, skips the static and literal fields, skips the fields whose
// names cannot be read, and keeps the names of the offered fields in the set of the caller, so a field is never
// offered twice.
//
// The compiler generated fields of a display class are handled by their kind:
// - the field of a nested display class is walked next, before the remaining fields of the display class that
//   declares it, so the variables of every display class nest in the same order as the compiler captures them;
// - a hoisted local field is offered under its parsed name, and the walker skips the hoisted local variables that are
//   out of scope at the IL offset of the frame and the fields whose parsed name the caller already reported as used;
// - any other generated field (the "this" proxy field, the primary constructor parameter fields and the fields of the
//   synthesized locals) is ignored.
//
// The metadata of the debuggee is served by MetadataTestUtil::FakeMetaDataImport and the managed debugging API by the
// doubles of unit-tests/metadata/helpers_test_util.h. A display class is a MetadataTestUtil::FakeValue that reports
// its exact type, and the walker reads the fields of the display class through the object value interface of the
// value. The value of a nested display class is the value of the field that declares it, the same way as the
// debugging API reports the value of a field. The helpers that the walker calls are replaced by the doubles of
// walker_generatedclassfields_test_stub.cpp, so the tests configure the results of the dereference of the display
// class values and the scope of the hoisted local variables.
//
// The walker keeps no state between the walks, so the tests check after a walk that the walker released the
// references that it took to the display class values and closed the field enumerations.
//
// The generated class fields walker and its tests are compiled with the names of the doubled layers renamed (see
// unit-tests/CMakeLists.txt), so the tests share the test executable with the tests of the other debugger layers, whose
// stubs double the walkers.

#include "debugger/evaluation/walkers/walkers.h"
#include "unit-tests/debugger/evaluation/walkers/walker_generatedclassfields_test_util.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{

namespace Walkers = DNCDbg::Walkers;

using DNCDbg::S_CAN_EXIT;
using DNCDbg::ToRelease;
using DNCDbg::ToUtf16;
using DNCDbg::WSTRING;

using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeType;
using MetadataTestUtil::FakeValue;

using WalkerGeneratedClassFieldsTestUtil::GetStub;
using WalkerGeneratedClassFieldsTestUtil::WalkerGeneratedClassFieldsStub;

// -----------------------------------------------------------------------------
// Test data
// -----------------------------------------------------------------------------

// The names that the tests declare in the metadata of the module: the type of the debuggee, the method of the lambda
// whose display classes the frame executes and the types of the display classes of the tests.
constexpr auto *pUserTypeName = W("Ns.Worker");
constexpr auto *pLambdaMethodName = W("<Run>b__0_0");
constexpr auto *pDisplayClassTypeName = W("Ns.Worker+<>c");
constexpr auto *pNestedDisplayClassTypeName = W("Ns.Worker+<>c__DisplayClass0_0");
constexpr auto *pDeepDisplayClassTypeName = W("Ns.Worker+<>c__DisplayClass0_1");

// The names of the fields of the display classes of the tests: the captured variables of the lambdas and the fields
// that the walker must skip, since they cannot hold the state of a closure.
constexpr auto *pTitleFieldName = W("title");
constexpr auto *pCountFieldName = W("count");
constexpr auto *pStaticFieldName = W("cache");
constexpr auto *pLiteralFieldName = W("serial");

// The names of the compiler generated fields of the tests: the fields of the kinds that the walker walks and the
// fields of the kinds that the walker ignores.
constexpr auto *pDisplayClassFieldName = W("<>8__1");
constexpr auto *pSecondDisplayClassFieldName = W("<>8__2");
constexpr auto *pHoistedLocalFieldName = W("<sum>5__1");
constexpr auto *pSecondHoistedLocalFieldName = W("<total>5__2");
// Another hoisted local field that parses to the same local name as the first hoisted local field.
constexpr auto *pRepeatedSumHoistedLocalFieldName = W("<sum>5__2");
constexpr auto *pSlotlessHoistedLocalFieldName = W("<sum>5__");
constexpr auto *pNonNumericSlotHoistedLocalFieldName = W("<total>5__X");
constexpr auto *pNonAsciiHoistedLocalFieldName = W("<Сумма>5__1");
constexpr auto *pThisProxyFieldName = W("<>4__this");
constexpr auto *pPrimaryConstructorFieldName = W("<title>P");
constexpr auto *pAwaiterFieldName = W("<>u__1");
constexpr auto *pCachedLambdaFieldName = W("<>9");

// The names of the hoisted local variables that the walker derives from the hoisted local fields of the tests: the
// walker offers the parsed name of the field, not the synthesized name of the field.
constexpr auto *pSumLocalName = W("sum");
constexpr auto *pTotalLocalName = W("total");
constexpr auto *pNonAsciiLocalName = W("Сумма");

// The attributes of the method and of the fields of the tests: the public instance method, the public instance field,
// the public static field and the public literal field.
constexpr DWORD publicInstanceMethodAttributes = mdPublic;
constexpr DWORD publicInstanceFieldAttributes = fdPublic;
constexpr DWORD publicStaticFieldAttributes = fdPublic | fdStatic;
constexpr DWORD publicLiteralFieldAttributes = fdPublic | fdLiteral;

// The IL offset of the frame whose display class the walker walks.
constexpr uint32_t currentIlOffset = 0x0E;

// The count of the fields that the walker fetches per enumeration call (displayClassFieldBatchSize of the walker).
constexpr size_t walkFieldBatchSize = 8;

// The count of the fields of the display class that span several batches of the field enumeration and the count of
// the enumeration calls that the walk needs to cover them: the walker asks for one batch more to find the end of
// the enumeration.
constexpr size_t batchedFieldCount = 20;
constexpr size_t batchedFieldBatchCount = 4;

// The size of the stack buffer that the metadata name reader uses for a name: a longer name is read into a heap
// buffer of the reported size.
constexpr size_t stackNameChars = 128;

// -----------------------------------------------------------------------------
// Test fixture
// -----------------------------------------------------------------------------

// A field that the walk offered to the callback: the name of the field and the result of the getValue callback.
struct WalkedField
{
    std::string name;
    HRESULT getValueResult{S_OK};
    ICorDebugValue *pValue{nullptr};
};

// Display class of a fake debuggee: the value of the display class object, its exact type and its class, bound to the
// type definition of the metadata of the module. The value reports the exact type through the ICorDebugValue2
// interface, the type reports the class and the class reports the type definition token, the same way as the managed
// debugging API reports the display class of a value.
struct FakeDisplayClass
{
    FakeValue value;
    FakeType type;
    FakeClass typeClass;
    mdTypeDef typeDef{mdTypeDefNil};
};

// The fixture of the generated class fields walker tests. The fixture serves the metadata of the module of the
// debuggee, binds the display classes of the tests to the type definitions of that metadata and walks the fields of
// the display classes with the callback of the test. The fixture clears the state of the test doubles before and
// after every test, so the results that a test configures and the objects that a test wires together do not outlive
// it.
class WalkerGeneratedClassFieldsTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = WalkerGeneratedClassFieldsStub{};

        m_module.pMetaDataImport = &m_metaDataImport;
        m_methodDef = m_metaDataImport.AddMethodDef(m_metaDataImport.AddTypeDef(pUserTypeName), pLambdaMethodName,
                                                    publicInstanceMethodAttributes, {});
    }

    void TearDown() override
    {
        GetStub() = WalkerGeneratedClassFieldsStub{};
    }

    // Binds `displayClass` to the type definition `typeDef` of the metadata of the module.
    void SetUpDisplayClass(FakeDisplayClass &displayClass, mdTypeDef typeDef)
    {
        displayClass.typeDef = typeDef;
        displayClass.value.value2.pExactType = &displayClass.type;
        displayClass.type.pClass = &displayClass.typeClass;
        displayClass.typeClass.token = typeDef;
    }

    // Adds a type definition with the name `pTypeName` to the metadata of the module and binds `displayClass` to it.
    void SetUpDisplayClass(FakeDisplayClass &displayClass, const WCHAR *pTypeName)
    {
        SetUpDisplayClass(displayClass, m_metaDataImport.AddTypeDef(pTypeName));
    }

    // Adds a field with the name `pName` and the attributes `flags` to the display class `displayClass` and returns
    // the token of the field.
    mdFieldDef AddField(const FakeDisplayClass &displayClass, const WCHAR *pName,
                        DWORD flags = publicInstanceFieldAttributes)
    {
        return m_metaDataImport.AddFieldDef(displayClass.typeDef, pName, flags);
    }

    // Reports `pValue` as the value of the field `fieldDef` of the display class `displayClass`.
    void SetUpFieldValue(FakeDisplayClass &displayClass, mdFieldDef fieldDef, ICorDebugValue *pValue)
    {
        displayClass.value.objectValue.fieldValues[{displayClass.typeDef, fieldDef}] = pValue;
    }

    // Expects that the walk released the references that it took to the display class `displayClass`: the value, the
    // interfaces of the value, the exact type of the value and the class of the type.
    void ExpectNoHeldReferencesOf(const FakeDisplayClass &displayClass)
    {
        EXPECT_EQ(displayClass.value.m_refCount, 1U);
        EXPECT_EQ(displayClass.value.value2.m_refCount, 1U);
        EXPECT_EQ(displayClass.value.objectValue.m_refCount, 1U);
        EXPECT_EQ(displayClass.type.m_refCount, 1U);
        EXPECT_EQ(displayClass.typeClass.m_refCount, 1U);
    }

    // Expects that the walk kept no reference to the metadata import and closed the field enumerations.
    void ExpectNoHeldMetadataReferences()
    {
        EXPECT_EQ(m_metaDataImport.m_refCount, 1U);
        EXPECT_TRUE(m_metaDataImport.m_enumerations.empty());
    }

    // Records the field that the walk offered to the callback: the arguments of the callback and the result of the
    // getValue callback. The walker reports no fallback type name for a field, so the callback of the test passes no
    // name buffer.
    void RecordField(const std::string &name, const Walkers::GetValueCallback &getValue)
    {
        WalkedField field;
        field.name = name;

        ToRelease<ICorDebugValue> trValue;
        field.getValueResult = getValue(&trValue, nullptr);
        // The values of the fields are owned by the test, so the recorded pointer stays valid after the callback
        // released the reference that it took.
        field.pValue = trValue.GetPtr();

        m_walked.push_back(std::move(field));
    }

    // Walks the generated class fields of the display class object `pInputValue` and records the offered fields in
    // `m_walked`. The callback of the walk reports the result of `callbackResultFn` for every field that the walk
    // offers.
    template <typename ResultFn>
    HRESULT WalkWithCallback(ICorDebugValue *pInputValue, const ResultFn &callbackResultFn)
    {
        m_walked.clear();

        const auto cb = [&](const std::string &name, const Walkers::GetValueCallback &getValue) -> HRESULT
        {
            RecordField(name, getValue);
            return callbackResultFn(name);
        };

        return Walkers::WalkGeneratedClassFields(&m_metaDataImport, pInputValue, currentIlOffset, m_usedNames,
                                                 m_methodDef, &m_module, cb);
    }

    // Walks the generated class fields and records the offered fields in `m_walked`, the callback of the walk
    // reporting `callbackResult` for every field.
    HRESULT WalkWithResult(ICorDebugValue *pInputValue, HRESULT callbackResult)
    {
        return WalkWithCallback(pInputValue, [callbackResult](const std::string &) { return callbackResult; });
    }

    // Walks the generated class fields and records the offered fields in `m_walked`, the callback of the walk
    // reporting the fast exit for the field with the name `exitName` and success for the other fields.
    HRESULT WalkWithExit(ICorDebugValue *pInputValue, const std::string &exitName)
    {
        const auto callbackResultFn = [&exitName](const std::string &name)
        {
            return (name == exitName) ? S_CAN_EXIT : S_OK;
        };
        return WalkWithCallback(pInputValue, callbackResultFn);
    }

    // Walks the generated class fields and records the offered fields in `m_walked`, the callback of the walk
    // reporting S_OK for every field.
    HRESULT Walk(ICorDebugValue *pInputValue)
    {
        return WalkWithResult(pInputValue, S_OK);
    }

    // Expects that the walk offered the fields with the given names, in the given order.
    void ExpectWalkedNames(const std::vector<std::string> &names)
    {
        std::vector<std::string> walkedNames;
        walkedNames.reserve(m_walked.size());
        for (const WalkedField &field : m_walked)
        {
            walkedNames.push_back(field.name);
        }
        EXPECT_EQ(walkedNames, names);
    }

  public:

    // The metadata import, the module and the method of the fake debuggee.
    FakeMetaDataImport m_metaDataImport;
    FakeModule m_module;
    mdMethodDef m_methodDef{mdMethodDefNil};

    // The names that the caller of the walk reported as used: the tests pre-fill the set and check the names that the
    // walk added to it.
    std::unordered_set<WSTRING> m_usedNames;

    // The fields that the walk offered to the callback, in the order the walk offered them.
    std::vector<WalkedField> m_walked;
};

// -----------------------------------------------------------------------------
// WalkGeneratedClassFields() display class lookup
// -----------------------------------------------------------------------------

// A null value has no display class, so the walk offers nothing and reports success without reading the metadata.
TEST_F(WalkerGeneratedClassFieldsTest, OffersNothingForNullInputValue)
{
    ASSERT_EQ(Walk(nullptr), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_usedNames.empty());
    EXPECT_TRUE(m_metaDataImport.requestedEnumBatchSizes.empty());
    ExpectNoHeldMetadataReferences();
}

// A null reference has no display class either, so the walk offers nothing and reports success without reading the
// metadata.
TEST_F(WalkerGeneratedClassFieldsTest, OffersNothingForNullReference)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    AddField(displayClass, pTitleFieldName);
    GetStub().dereferenceResults[&displayClass.value].isNull = true;

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_usedNames.empty());
    EXPECT_TRUE(m_metaDataImport.requestedEnumBatchSizes.empty());
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// The walk reports the failure of the dereference of the display class value before it reads the metadata.
TEST_F(WalkerGeneratedClassFieldsTest, ReportsDereferenceFailure)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    AddField(displayClass, pTitleFieldName);
    GetStub().dereferenceResult = E_FAIL;

    EXPECT_EQ(Walk(&displayClass.value), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_metaDataImport.requestedEnumBatchSizes.empty());
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A display class value that does not report the ICorDebugValue2 interface fails the walk before any field is
// offered, since the walker cannot read the exact type of the value.
TEST_F(WalkerGeneratedClassFieldsTest, ReportsMissingValue2Interface)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    AddField(displayClass, pTitleFieldName);
    displayClass.value.supportValue2 = false;

    EXPECT_EQ(Walk(&displayClass.value), E_NOINTERFACE);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_metaDataImport.requestedEnumBatchSizes.empty());
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// The walk reports the failure of the exact type lookup of the display class value.
TEST_F(WalkerGeneratedClassFieldsTest, ReportsExactTypeFailure)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    AddField(displayClass, pTitleFieldName);
    displayClass.value.value2.getExactTypeResult = E_FAIL;

    EXPECT_EQ(Walk(&displayClass.value), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_metaDataImport.requestedEnumBatchSizes.empty());
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A display class type that does not report its class fails the walk before any field is offered.
TEST_F(WalkerGeneratedClassFieldsTest, ReportsClassLookupFailure)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    AddField(displayClass, pTitleFieldName);
    displayClass.type.getClassResult = E_FAIL;

    EXPECT_EQ(Walk(&displayClass.value), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_metaDataImport.requestedEnumBatchSizes.empty());
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A display class whose class does not report its type definition token fails the walk before any field is offered.
TEST_F(WalkerGeneratedClassFieldsTest, ReportsTypeTokenFailure)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    AddField(displayClass, pTitleFieldName);
    displayClass.typeClass.getTokenResult = E_FAIL;

    EXPECT_EQ(Walk(&displayClass.value), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_metaDataImport.requestedEnumBatchSizes.empty());
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// The walker dereferences the input value before it reads the exact type of the display class and the values of its
// fields, the same way as the debugging API reports a reference value that must be dereferenced to reach the display
// class object: an input value that reports neither the ICorDebugValue2 nor the ICorDebugObjectValue interface is
// walked through the display class object that the dereference reports.
TEST_F(WalkerGeneratedClassFieldsTest, UsesDereferencedDisplayClassValue)
{
    FakeValue referenceValue;
    referenceValue.supportValue2 = false;
    referenceValue.supportObjectValue = false;

    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    const mdFieldDef titleField = AddField(displayClass, pTitleFieldName);

    FakeValue titleValue;
    SetUpFieldValue(displayClass, titleField, &titleValue);
    GetStub().dereferenceResults[&referenceValue].pValue = &displayClass.value;

    ASSERT_EQ(Walk(&referenceValue), S_OK);
    ExpectWalkedNames({"title"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&titleValue));

    // The walker dereferences the input value once for the class of the display class and once for the field.
    const std::vector<ICorDebugValue *> expectedDereferenceRequests{&referenceValue, &referenceValue};
    EXPECT_EQ(GetStub().dereferenceRequests, expectedDereferenceRequests);

    EXPECT_EQ(m_usedNames.count(WSTRING(pTitleFieldName)), 1U);
    EXPECT_EQ(m_usedNames.size(), 1U);
    EXPECT_EQ(referenceValue.m_refCount, 1U);
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// -----------------------------------------------------------------------------
// WalkGeneratedClassFields() field enumeration
// -----------------------------------------------------------------------------

// The walk offers the instance fields of the display class in metadata token order, resolves the value of every
// field through the getValue callback of the caller and keeps the names of the offered fields in the set of the
// caller.
TEST_F(WalkerGeneratedClassFieldsTest, OffersInstanceFields)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    const mdFieldDef titleField = AddField(displayClass, pTitleFieldName);
    const mdFieldDef countField = AddField(displayClass, pCountFieldName);

    FakeValue titleValue;
    FakeValue countValue;
    SetUpFieldValue(displayClass, titleField, &titleValue);
    SetUpFieldValue(displayClass, countField, &countValue);

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    ExpectWalkedNames({"title", "count"});

    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&titleValue));
    EXPECT_EQ(m_walked.at(1).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&countValue));

    // The callback of the walk released the values of the fields that it resolved.
    EXPECT_EQ(titleValue.m_refCount, 1U);
    EXPECT_EQ(countValue.m_refCount, 1U);

    // The walker requests the values of the offered fields from the object value of the display class.
    ASSERT_EQ(displayClass.value.objectValue.getFieldValueRequests.size(), 2U);
    EXPECT_EQ(displayClass.value.objectValue.getFieldValueRequests.at(0).classToken, displayClass.typeDef);
    EXPECT_EQ(displayClass.value.objectValue.getFieldValueRequests.at(0).fieldDef, titleField);
    EXPECT_EQ(displayClass.value.objectValue.getFieldValueRequests.at(1).classToken, displayClass.typeDef);
    EXPECT_EQ(displayClass.value.objectValue.getFieldValueRequests.at(1).fieldDef, countField);

    // The walker dereferences the display class value again for every field value, since a previous eval call of the
    // callback can neuter the value: the walk dereferences the value once for the class and once per offered field.
    const std::vector<ICorDebugValue *> expectedDereferenceRequests{&displayClass.value, &displayClass.value,
                                                                    &displayClass.value};
    EXPECT_EQ(GetStub().dereferenceRequests, expectedDereferenceRequests);

    EXPECT_EQ(m_usedNames.count(WSTRING(pTitleFieldName)), 1U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pCountFieldName)), 1U);
    EXPECT_EQ(m_usedNames.size(), 2U);
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A display class without fields offers nothing, so the callback of the walk is never called.
TEST_F(WalkerGeneratedClassFieldsTest, OffersNothingForDisplayClassWithoutFields)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_usedNames.empty());
    EXPECT_TRUE(displayClass.value.objectValue.getFieldValueRequests.empty());
    // The walker enumerates the display class to find that it declares no fields.
    EXPECT_EQ(m_metaDataImport.requestedEnumBatchSizes.size(), 1U);
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// The static and literal fields of a display class cannot hold the state of a closure, so the walker skips them and
// requests the values of the other fields only.
TEST_F(WalkerGeneratedClassFieldsTest, SkipsStaticAndLiteralFields)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    AddField(displayClass, pStaticFieldName, publicStaticFieldAttributes);
    AddField(displayClass, pLiteralFieldName, publicLiteralFieldAttributes);
    const mdFieldDef titleField = AddField(displayClass, pTitleFieldName);

    FakeValue titleValue;
    SetUpFieldValue(displayClass, titleField, &titleValue);

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    ExpectWalkedNames({"title"});

    ASSERT_EQ(displayClass.value.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(displayClass.value.objectValue.getFieldValueRequests.at(0).fieldDef, titleField);
    EXPECT_EQ(m_usedNames.size(), 1U);
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// The field attributes are checked before the generated-name handling, so a static field whose name the compiler
// synthesizes for a hoisted local is skipped: the walk neither checks the scope of the hoisted local nor offers the
// field.
TEST_F(WalkerGeneratedClassFieldsTest, SkipsStaticFieldWithHoistedLocalName)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    AddField(displayClass, pHoistedLocalFieldName, publicStaticFieldAttributes);
    const mdFieldDef titleField = AddField(displayClass, pTitleFieldName);

    FakeValue titleValue;
    SetUpFieldValue(displayClass, titleField, &titleValue);

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    ExpectWalkedNames({"title"});

    ASSERT_EQ(displayClass.value.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(displayClass.value.objectValue.getFieldValueRequests.at(0).fieldDef, titleField);
    EXPECT_TRUE(GetStub().hoistedLocalScopeRequests.empty());
    EXPECT_EQ(m_usedNames.count(WSTRING(pSumLocalName)), 0U);
    EXPECT_EQ(m_usedNames.size(), 1U);
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A field whose name and attributes cannot be read is skipped, and the walk reports success: the metadata of the
// test fails every read of the field properties.
TEST_F(WalkerGeneratedClassFieldsTest, SkipsFieldsWhenFieldPropsFails)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    const mdFieldDef titleField = AddField(displayClass, pTitleFieldName);

    FakeValue titleValue;
    SetUpFieldValue(displayClass, titleField, &titleValue);
    m_metaDataImport.getFieldPropsResult = E_FAIL;

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_usedNames.empty());
    EXPECT_TRUE(displayClass.value.objectValue.getFieldValueRequests.empty());
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A field name that does not fit into the stack buffer of the metadata name reader is read into a heap buffer, so
// the walk offers the long name in full.
TEST_F(WalkerGeneratedClassFieldsTest, OffersFieldWithLongName)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    WSTRING longName(stackNameChars + 1, W('a'));
    longName += W("end");
    const mdFieldDef longField =
        m_metaDataImport.AddFieldDef(displayClass.typeDef, longName, publicInstanceFieldAttributes);

    FakeValue longValue;
    SetUpFieldValue(displayClass, longField, &longValue);

    std::string expectedName(stackNameChars + 1, 'a');
    expectedName += "end";

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    ExpectWalkedNames({expectedName});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&longValue));
    EXPECT_EQ(m_usedNames.count(longName), 1U);
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A field whose name the caller already reported as used is skipped, and the walk continues with the other fields;
// the walk marks the names of the fields that it offers as used.
TEST_F(WalkerGeneratedClassFieldsTest, SkipsFieldWithUsedName)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    AddField(displayClass, pTitleFieldName);
    const mdFieldDef countField = AddField(displayClass, pCountFieldName);

    FakeValue countValue;
    SetUpFieldValue(displayClass, countField, &countValue);
    // The caller reported the title field before, the same way as the stack variables walker reports the local
    // variable that holds the display class object.
    m_usedNames.insert(WSTRING(pTitleFieldName));

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    ExpectWalkedNames({"count"});

    // The walker resolves the value of the offered field only.
    ASSERT_EQ(displayClass.value.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(displayClass.value.objectValue.getFieldValueRequests.at(0).fieldDef, countField);

    EXPECT_EQ(m_usedNames.count(WSTRING(pTitleFieldName)), 1U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pCountFieldName)), 1U);
    EXPECT_EQ(m_usedNames.size(), 2U);
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// The walker enumerates the fields of the display class in batches and offers every field of the display class, in
// metadata token order, including the fields of the batches after the first one.
TEST_F(WalkerGeneratedClassFieldsTest, EnumeratesFieldsInBatches)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);

    std::vector<std::string> expectedNames;
    expectedNames.reserve(batchedFieldCount);
    for (size_t i = 0; i < batchedFieldCount; ++i)
    {
        const std::string name = "field" + std::to_string(i);
        const WSTRING wName = ToUtf16(name);
        m_metaDataImport.AddFieldDef(displayClass.typeDef, wName, publicInstanceFieldAttributes);
        expectedNames.push_back(name);
    }

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    ExpectWalkedNames(expectedNames);

    // The walker fetches the fields in batches of `walkFieldBatchSize` and asks for one batch more to find the end of
    // the enumeration.
    const std::vector<ULONG> expectedBatchSizes(batchedFieldBatchCount, static_cast<ULONG>(walkFieldBatchSize));
    EXPECT_EQ(m_metaDataImport.requestedEnumBatchSizes, expectedBatchSizes);
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A failed enumeration of the fields fails the walk before any field is offered, and the walker leaves no
// enumeration open.
TEST_F(WalkerGeneratedClassFieldsTest, ReportsFieldEnumerationFailure)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    AddField(displayClass, pTitleFieldName);
    m_metaDataImport.enumFieldsResult = E_FAIL;

    EXPECT_EQ(Walk(&displayClass.value), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_usedNames.empty());
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// The walk stops when the callback of a field reports the fast exit and reports the fast exit to the caller: the
// walker offers no field after it and marks no name of the exiting field as used.
TEST_F(WalkerGeneratedClassFieldsTest, StopsWalkWhenCallbackReportsFastExit)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    const mdFieldDef titleField = AddField(displayClass, pTitleFieldName);
    AddField(displayClass, pCountFieldName);

    FakeValue titleValue;
    SetUpFieldValue(displayClass, titleField, &titleValue);

    ASSERT_EQ(WalkWithExit(&displayClass.value, "title"), S_CAN_EXIT);
    ExpectWalkedNames({"title"});
    EXPECT_TRUE(m_usedNames.empty());
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// The walk stops when the callback of a hoisted local field reports the fast exit, the same way as for a field with
// a name that the compiler does not synthesize.
TEST_F(WalkerGeneratedClassFieldsTest, StopsWalkWhenHoistedLocalCallbackReportsFastExit)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    const mdFieldDef sumField = AddField(displayClass, pHoistedLocalFieldName);
    AddField(displayClass, pCountFieldName);

    FakeValue sumValue;
    SetUpFieldValue(displayClass, sumField, &sumValue);

    ASSERT_EQ(WalkWithExit(&displayClass.value, "sum"), S_CAN_EXIT);
    ExpectWalkedNames({"sum"});
    EXPECT_TRUE(m_usedNames.empty());
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A failed callback of a field fails the walk, and the walker reports the result of the callback to the caller: the
// walker offers no field after it.
TEST_F(WalkerGeneratedClassFieldsTest, ReportsCallbackFailure)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    const mdFieldDef titleField = AddField(displayClass, pTitleFieldName);
    AddField(displayClass, pCountFieldName);

    FakeValue titleValue;
    SetUpFieldValue(displayClass, titleField, &titleValue);

    EXPECT_EQ(WalkWithResult(&displayClass.value, E_FAIL), E_FAIL);
    ExpectWalkedNames({"title"});
    EXPECT_TRUE(m_usedNames.empty());
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A failed callback of a hoisted local field fails the walk the same way as a failed callback of a field with a name
// that the compiler does not synthesize: the walker offers no field after it and marks no name as used.
TEST_F(WalkerGeneratedClassFieldsTest, ReportsHoistedLocalCallbackFailure)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    const mdFieldDef sumField = AddField(displayClass, pHoistedLocalFieldName);
    AddField(displayClass, pCountFieldName);

    FakeValue sumValue;
    SetUpFieldValue(displayClass, sumField, &sumValue);

    EXPECT_EQ(WalkWithResult(&displayClass.value, E_FAIL), E_FAIL);
    ExpectWalkedNames({"sum"});
    EXPECT_TRUE(m_usedNames.empty());
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A callback that reports a success code other than S_OK neither stops the walk nor fails it: the walker offers the
// other fields and reports success.
TEST_F(WalkerGeneratedClassFieldsTest, ContinuesWalkWhenCallbackReportsNonOkSuccess)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    const mdFieldDef titleField = AddField(displayClass, pTitleFieldName);
    const mdFieldDef countField = AddField(displayClass, pCountFieldName);

    FakeValue titleValue;
    FakeValue countValue;
    SetUpFieldValue(displayClass, titleField, &titleValue);
    SetUpFieldValue(displayClass, countField, &countValue);

    ASSERT_EQ(WalkWithResult(&displayClass.value, S_FALSE), S_OK);
    ExpectWalkedNames({"title", "count"});
    EXPECT_EQ(m_usedNames.count(WSTRING(pTitleFieldName)), 1U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pCountFieldName)), 1U);
    EXPECT_EQ(m_usedNames.size(), 2U);
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A field whose value the object value interface cannot report is still offered: the caller receives the failure
// from the getValue callback of the field, and the walk continues with the other fields.
TEST_F(WalkerGeneratedClassFieldsTest, ReportsFieldValueFailureThroughGetValueCallback)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    AddField(displayClass, pTitleFieldName);
    const mdFieldDef countField = AddField(displayClass, pCountFieldName);

    FakeValue countValue;
    SetUpFieldValue(displayClass, countField, &countValue);

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    ExpectWalkedNames({"title", "count"});

    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).getValueResult, E_FAIL);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_EQ(m_walked.at(1).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&countValue));
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A display class value that does not report the ICorDebugObjectValue interface has no readable field values: the
// walk still offers every field, and the caller receives the interface failure from the getValue callback of every
// field.
TEST_F(WalkerGeneratedClassFieldsTest, ReportsMissingObjectValueInterfaceThroughGetValueCallback)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    AddField(displayClass, pTitleFieldName);
    AddField(displayClass, pCountFieldName);
    displayClass.value.supportObjectValue = false;

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    ExpectWalkedNames({"title", "count"});

    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).getValueResult, E_NOINTERFACE);
    EXPECT_EQ(m_walked.at(0).pValue, nullptr);
    EXPECT_EQ(m_walked.at(1).getValueResult, E_NOINTERFACE);
    EXPECT_EQ(m_walked.at(1).pValue, nullptr);

    // The walker resolved no field value, since the object value interface of the display class value is missing.
    EXPECT_TRUE(displayClass.value.objectValue.getFieldValueRequests.empty());

    EXPECT_EQ(m_usedNames.count(WSTRING(pTitleFieldName)), 1U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pCountFieldName)), 1U);
    EXPECT_EQ(m_usedNames.size(), 2U);
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// The walker dereferences the display class value again for every field, since an eval call of the callback can
// replace the object that the value reports: a field that follows a callback that replaced the object reports the
// value of the new object.
TEST_F(WalkerGeneratedClassFieldsTest, DereferencesDisplayClassValueForEveryField)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    const mdFieldDef titleField = AddField(displayClass, pTitleFieldName);
    const mdFieldDef countField = AddField(displayClass, pCountFieldName);

    // The object that the value of the display class reports after the callback of the title field replaced it. The
    // object is an instance of the same display class, the same way as a new instance of the closure replaces a
    // closure that an eval call neutered.
    FakeDisplayClass replacementClass;
    SetUpDisplayClass(replacementClass, displayClass.typeDef);

    FakeValue titleValue;
    // The value of the count field of the object that the callback replaces: the walk must report the value of the
    // field of the replacement object instead.
    FakeValue countValue;
    FakeValue replacementCountValue;
    SetUpFieldValue(displayClass, titleField, &titleValue);
    SetUpFieldValue(displayClass, countField, &countValue);
    SetUpFieldValue(replacementClass, countField, &replacementCountValue);
    // Until the callback replaces the object, the value of the display class reports its own object.
    GetStub().dereferenceResults[&displayClass.value].pValue = &displayClass.value;

    const auto callbackResultFn = [&displayClass, &replacementClass](const std::string &name)
    {
        if (name == "title")
        {
            GetStub().dereferenceResults[&displayClass.value].pValue = &replacementClass.value;
        }
        return S_OK;
    };

    ASSERT_EQ(WalkWithCallback(&displayClass.value, callbackResultFn), S_OK);
    ExpectWalkedNames({"title", "count"});

    ASSERT_EQ(m_walked.size(), 2U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&titleValue));
    EXPECT_EQ(m_walked.at(1).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&replacementCountValue));

    // The walker dereferences the input value once for the class of the display class and once for every field.
    const std::vector<ICorDebugValue *> expectedDereferenceRequests{&displayClass.value, &displayClass.value,
                                                                    &displayClass.value};
    EXPECT_EQ(GetStub().dereferenceRequests, expectedDereferenceRequests);

    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldReferencesOf(replacementClass);
    ExpectNoHeldMetadataReferences();
}

// -----------------------------------------------------------------------------
// WalkGeneratedClassFields() compiler generated fields
// -----------------------------------------------------------------------------

// The "this" proxy field of a display class is not a variable of the frame, so the walker ignores it and does not
// read its value.
TEST_F(WalkerGeneratedClassFieldsTest, IgnoresThisProxyField)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    AddField(displayClass, pThisProxyFieldName);

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_usedNames.empty());
    EXPECT_TRUE(displayClass.value.objectValue.getFieldValueRequests.empty());
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A primary constructor parameter field is not a variable of the display class, so the walker ignores it.
TEST_F(WalkerGeneratedClassFieldsTest, IgnoresPrimaryConstructorParameterField)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    AddField(displayClass, pPrimaryConstructorFieldName);

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_usedNames.empty());
    EXPECT_TRUE(displayClass.value.objectValue.getFieldValueRequests.empty());
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// The awaiter field of an async state machine and the lambda cache field of a display class are compiler generated
// fields of other kinds, so the walker ignores them.
TEST_F(WalkerGeneratedClassFieldsTest, IgnoresSynthesizedLocalFields)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    AddField(displayClass, pAwaiterFieldName);
    AddField(displayClass, pCachedLambdaFieldName);

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_usedNames.empty());
    EXPECT_TRUE(displayClass.value.objectValue.getFieldValueRequests.empty());
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A hoisted local field is offered under its parsed name, and the walker checks the scope of the hoisted local
// variable at the IL offset of the frame before it offers the variable.
TEST_F(WalkerGeneratedClassFieldsTest, OffersHoistedLocalField)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    const mdFieldDef sumField = AddField(displayClass, pHoistedLocalFieldName);

    FakeValue sumValue;
    SetUpFieldValue(displayClass, sumField, &sumValue);

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    ExpectWalkedNames({"sum"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&sumValue));

    // The walker checks the scope of the hoisted local variable with the index parsed from the field name: the
    // suffix __1 of the name is the index 0 of the hoisted local variable of the method.
    const std::vector<WalkerGeneratedClassFieldsStub::HoistedLocalScopeRequest> &scopeRequests =
        GetStub().hoistedLocalScopeRequests;
    ASSERT_EQ(scopeRequests.size(), 1U);
    EXPECT_EQ(scopeRequests.at(0).pModule, static_cast<ICorDebugModule *>(&m_module));
    EXPECT_EQ(scopeRequests.at(0).methodDef, m_methodDef);
    EXPECT_EQ(scopeRequests.at(0).ilOffset, currentIlOffset);
    EXPECT_EQ(scopeRequests.at(0).hoistedLocalIndex, 0U);

    EXPECT_EQ(m_usedNames.count(WSTRING(pSumLocalName)), 1U);
    EXPECT_EQ(m_usedNames.size(), 1U);
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A hoisted local variable of a non-ASCII name is offered in its UTF-8 encoding, the same way as a field with a name
// that the compiler does not synthesize.
TEST_F(WalkerGeneratedClassFieldsTest, OffersHoistedLocalFieldWithNonAsciiName)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    const mdFieldDef sumField = AddField(displayClass, pNonAsciiHoistedLocalFieldName);

    FakeValue sumValue;
    SetUpFieldValue(displayClass, sumField, &sumValue);

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    ExpectWalkedNames({"Сумма"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&sumValue));

    // The walker keeps the parsed local name in the set of the used names of the caller, in its native UTF-16
    // encoding and not in the UTF-8 encoding that it offers to the callback.
    EXPECT_EQ(m_usedNames.count(WSTRING(pNonAsciiLocalName)), 1U);
    EXPECT_EQ(m_usedNames.size(), 1U);
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// The walker can check the scope of a hoisted local variable only when the field name carries the slot index of the
// variable, so a hoisted local field without the slot index is offered without the scope check.
TEST_F(WalkerGeneratedClassFieldsTest, OffersHoistedLocalFieldsWithoutSlotIndex)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    // The first name has no digits after the suffix separator and the second one has a character that is not a
    // digit, so the walker cannot parse the index of the hoisted local variable.
    AddField(displayClass, pSlotlessHoistedLocalFieldName);
    AddField(displayClass, pNonNumericSlotHoistedLocalFieldName);

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    ExpectWalkedNames({"sum", "total"});
    EXPECT_TRUE(GetStub().hoistedLocalScopeRequests.empty());
    EXPECT_EQ(m_usedNames.count(WSTRING(pSumLocalName)), 1U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pTotalLocalName)), 1U);
    EXPECT_EQ(m_usedNames.size(), 2U);
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A hoisted local variable that is out of scope at the IL offset of the frame is skipped, and the walk continues
// with the other fields of the display class.
TEST_F(WalkerGeneratedClassFieldsTest, SkipsOutOfScopeHoistedLocalField)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    AddField(displayClass, pHoistedLocalFieldName);
    const mdFieldDef totalField = AddField(displayClass, pSecondHoistedLocalFieldName);

    FakeValue totalValue;
    SetUpFieldValue(displayClass, totalField, &totalValue);
    // The hoisted local variable of the index 0 is out of scope and the hoisted local variable of the index 1 is in
    // scope.
    GetStub().hoistedLocalScopeResults[0] = false;

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    ExpectWalkedNames({"total"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&totalValue));

    // The walker resolves the value of the offered field only.
    ASSERT_EQ(displayClass.value.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(displayClass.value.objectValue.getFieldValueRequests.at(0).fieldDef, totalField);

    // The walker checks the scope of both hoisted local variables, the skipped one included.
    const std::vector<WalkerGeneratedClassFieldsStub::HoistedLocalScopeRequest> &scopeRequests =
        GetStub().hoistedLocalScopeRequests;
    ASSERT_EQ(scopeRequests.size(), 2U);
    EXPECT_EQ(scopeRequests.at(0).hoistedLocalIndex, 0U);
    EXPECT_EQ(scopeRequests.at(1).hoistedLocalIndex, 1U);

    EXPECT_EQ(m_usedNames.count(WSTRING(pSumLocalName)), 0U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pTotalLocalName)), 1U);
    EXPECT_EQ(m_usedNames.size(), 1U);
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// The walker compares the parsed name of a hoisted local field with the names that the caller reported as used, not
// the synthesized name of the field.
TEST_F(WalkerGeneratedClassFieldsTest, MatchesUsedNamesByParsedHoistedLocalName)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    const mdFieldDef sumField = AddField(displayClass, pHoistedLocalFieldName);
    AddField(displayClass, pSecondHoistedLocalFieldName);
    // The caller reported the synthesized name of the first field and the local name of the second one.
    m_usedNames.insert(WSTRING(pHoistedLocalFieldName));
    m_usedNames.insert(WSTRING(pTotalLocalName));

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    ExpectWalkedNames({"sum"});

    // The walker resolves the value of the offered field only.
    ASSERT_EQ(displayClass.value.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(displayClass.value.objectValue.getFieldValueRequests.at(0).fieldDef, sumField);

    EXPECT_EQ(m_usedNames.count(WSTRING(pSumLocalName)), 1U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pHoistedLocalFieldName)), 1U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pTotalLocalName)), 1U);
    EXPECT_EQ(m_usedNames.size(), 3U);
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// A display class can hold several hoisted local fields that parse to the same local name, the same way as two
// scopes of the method can declare a local variable of the same name: the walk offers the variable of the first
// field only, since it keeps the names of the offered variables in the set of the caller.
TEST_F(WalkerGeneratedClassFieldsTest, SkipsHoistedLocalFieldWithUsedLocalName)
{
    FakeDisplayClass displayClass;
    SetUpDisplayClass(displayClass, pDisplayClassTypeName);
    const mdFieldDef sumField = AddField(displayClass, pHoistedLocalFieldName);
    AddField(displayClass, pRepeatedSumHoistedLocalFieldName);

    FakeValue sumValue;
    SetUpFieldValue(displayClass, sumField, &sumValue);

    ASSERT_EQ(Walk(&displayClass.value), S_OK);
    ExpectWalkedNames({"sum"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&sumValue));

    // The walker resolves the value of the offered field only.
    ASSERT_EQ(displayClass.value.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(displayClass.value.objectValue.getFieldValueRequests.at(0).fieldDef, sumField);

    // The walker checks the scope of both hoisted local variables before it compares their parsed names with the
    // names that the caller reported as used.
    const std::vector<WalkerGeneratedClassFieldsStub::HoistedLocalScopeRequest> &scopeRequests =
        GetStub().hoistedLocalScopeRequests;
    ASSERT_EQ(scopeRequests.size(), 2U);
    EXPECT_EQ(scopeRequests.at(0).hoistedLocalIndex, 0U);
    EXPECT_EQ(scopeRequests.at(1).hoistedLocalIndex, 1U);

    EXPECT_EQ(m_usedNames.count(WSTRING(pSumLocalName)), 1U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pHoistedLocalFieldName)), 0U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pRepeatedSumHoistedLocalFieldName)), 0U);
    EXPECT_EQ(m_usedNames.size(), 1U);
    ExpectNoHeldReferencesOf(displayClass);
    ExpectNoHeldMetadataReferences();
}

// Two display classes of the same method can hold hoisted local fields that parse to the same local name, the same
// way as two scopes of the method can declare local variables of the same name. The walks share the set of the used
// names with the caller, so the walk of the second display class offers no variable of the name that the first walk
// already reported.
TEST_F(WalkerGeneratedClassFieldsTest, SkipsHoistedLocalFieldUsedByPreviousWalk)
{
    FakeDisplayClass firstClass;
    SetUpDisplayClass(firstClass, pNestedDisplayClassTypeName);
    const mdFieldDef firstSumField = AddField(firstClass, pHoistedLocalFieldName);

    FakeDisplayClass secondClass;
    SetUpDisplayClass(secondClass, pDeepDisplayClassTypeName);
    const mdFieldDef secondSumField = AddField(secondClass, pHoistedLocalFieldName);

    FakeValue firstSumValue;
    FakeValue secondSumValue;
    SetUpFieldValue(firstClass, firstSumField, &firstSumValue);
    SetUpFieldValue(secondClass, secondSumField, &secondSumValue);

    ASSERT_EQ(Walk(&firstClass.value), S_OK);
    ExpectWalkedNames({"sum"});

    ASSERT_EQ(Walk(&secondClass.value), S_OK);
    EXPECT_TRUE(m_walked.empty());

    // The walk checked the scope of both hoisted local variables, the skipped one included, and resolved the value
    // of the offered field only.
    const std::vector<WalkerGeneratedClassFieldsStub::HoistedLocalScopeRequest> &scopeRequests =
        GetStub().hoistedLocalScopeRequests;
    ASSERT_EQ(scopeRequests.size(), 2U);
    EXPECT_EQ(scopeRequests.at(0).pModule, static_cast<ICorDebugModule *>(&m_module));
    EXPECT_EQ(scopeRequests.at(0).methodDef, m_methodDef);
    EXPECT_EQ(scopeRequests.at(0).ilOffset, currentIlOffset);
    EXPECT_EQ(scopeRequests.at(0).hoistedLocalIndex, 0U);
    EXPECT_EQ(scopeRequests.at(1).hoistedLocalIndex, 0U);
    ASSERT_EQ(firstClass.value.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(firstClass.value.objectValue.getFieldValueRequests.at(0).fieldDef, firstSumField);
    EXPECT_TRUE(secondClass.value.objectValue.getFieldValueRequests.empty());

    EXPECT_EQ(m_usedNames.size(), 1U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pSumLocalName)), 1U);

    ExpectNoHeldReferencesOf(firstClass);
    ExpectNoHeldReferencesOf(secondClass);
    ExpectNoHeldMetadataReferences();
}

// -----------------------------------------------------------------------------
// WalkGeneratedClassFields() nested display classes
// -----------------------------------------------------------------------------

// The fields of a nested display class are offered right after the field that declares the nested display class,
// before the remaining fields of the display class that declares it, and the walker reads the values of the nested
// fields from the nested object value.
TEST_F(WalkerGeneratedClassFieldsTest, WalksNestedDisplayClassFields)
{
    FakeDisplayClass outerClass;
    SetUpDisplayClass(outerClass, pDisplayClassTypeName);
    const mdFieldDef titleField = AddField(outerClass, pTitleFieldName);
    const mdFieldDef nestedField = AddField(outerClass, pDisplayClassFieldName);
    const mdFieldDef countField = AddField(outerClass, pCountFieldName);

    FakeDisplayClass nestedClass;
    SetUpDisplayClass(nestedClass, pNestedDisplayClassTypeName);
    const mdFieldDef sumField = AddField(nestedClass, pHoistedLocalFieldName);

    FakeValue titleValue;
    FakeValue sumValue;
    FakeValue countValue;
    SetUpFieldValue(outerClass, titleField, &titleValue);
    SetUpFieldValue(outerClass, nestedField, &nestedClass.value);
    SetUpFieldValue(outerClass, countField, &countValue);
    SetUpFieldValue(nestedClass, sumField, &sumValue);

    ASSERT_EQ(Walk(&outerClass.value), S_OK);
    ExpectWalkedNames({"title", "sum", "count"});

    ASSERT_EQ(m_walked.size(), 3U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&titleValue));
    EXPECT_EQ(m_walked.at(1).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&sumValue));
    EXPECT_EQ(m_walked.at(2).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(2).pValue, static_cast<ICorDebugValue *>(&countValue));

    // The walker reads the nested display class value from the outer object value, and the field of the nested
    // display class from the nested object value.
    ASSERT_EQ(outerClass.value.objectValue.getFieldValueRequests.size(), 3U);
    EXPECT_EQ(outerClass.value.objectValue.getFieldValueRequests.at(0).fieldDef, titleField);
    EXPECT_EQ(outerClass.value.objectValue.getFieldValueRequests.at(1).classToken, outerClass.typeDef);
    EXPECT_EQ(outerClass.value.objectValue.getFieldValueRequests.at(1).fieldDef, nestedField);
    EXPECT_EQ(outerClass.value.objectValue.getFieldValueRequests.at(2).fieldDef, countField);
    ASSERT_EQ(nestedClass.value.objectValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(nestedClass.value.objectValue.getFieldValueRequests.at(0).classToken, nestedClass.typeDef);
    EXPECT_EQ(nestedClass.value.objectValue.getFieldValueRequests.at(0).fieldDef, sumField);

    // The hoisted local variable of the nested display class belongs to the method of the frame, so the walker checks
    // its scope with the same module, method and IL offset.
    const std::vector<WalkerGeneratedClassFieldsStub::HoistedLocalScopeRequest> &scopeRequests =
        GetStub().hoistedLocalScopeRequests;
    ASSERT_EQ(scopeRequests.size(), 1U);
    EXPECT_EQ(scopeRequests.at(0).pModule, static_cast<ICorDebugModule *>(&m_module));
    EXPECT_EQ(scopeRequests.at(0).methodDef, m_methodDef);
    EXPECT_EQ(scopeRequests.at(0).ilOffset, currentIlOffset);
    EXPECT_EQ(scopeRequests.at(0).hoistedLocalIndex, 0U);

    // The field that declares a nested display class is not a variable of the frame, so the walk marks the names of
    // the fields of both display classes as used, but not the name of the nested display class field.
    EXPECT_EQ(m_usedNames.count(WSTRING(pTitleFieldName)), 1U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pSumLocalName)), 1U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pCountFieldName)), 1U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pDisplayClassFieldName)), 0U);
    EXPECT_EQ(m_usedNames.size(), 3U);

    ExpectNoHeldReferencesOf(outerClass);
    ExpectNoHeldReferencesOf(nestedClass);
    ExpectNoHeldMetadataReferences();
}

// A display class can be nested in a nested display class: the walker offers the fields of the deepest display class
// right after the field that declares it, before the remaining fields of the display classes that enclose it.
TEST_F(WalkerGeneratedClassFieldsTest, WalksDeeplyNestedDisplayClassFields)
{
    FakeDisplayClass outerClass;
    SetUpDisplayClass(outerClass, pDisplayClassTypeName);
    const mdFieldDef titleField = AddField(outerClass, pTitleFieldName);
    const mdFieldDef nestedField = AddField(outerClass, pDisplayClassFieldName);

    FakeDisplayClass middleClass;
    SetUpDisplayClass(middleClass, pNestedDisplayClassTypeName);
    const mdFieldDef countField = AddField(middleClass, pCountFieldName);
    const mdFieldDef deepField = AddField(middleClass, pSecondDisplayClassFieldName);

    FakeDisplayClass innerClass;
    SetUpDisplayClass(innerClass, pDeepDisplayClassTypeName);
    const mdFieldDef sumField = AddField(innerClass, pHoistedLocalFieldName);

    FakeValue titleValue;
    FakeValue countValue;
    FakeValue sumValue;
    SetUpFieldValue(outerClass, titleField, &titleValue);
    SetUpFieldValue(outerClass, nestedField, &middleClass.value);
    SetUpFieldValue(middleClass, countField, &countValue);
    SetUpFieldValue(middleClass, deepField, &innerClass.value);
    SetUpFieldValue(innerClass, sumField, &sumValue);

    ASSERT_EQ(Walk(&outerClass.value), S_OK);
    ExpectWalkedNames({"title", "count", "sum"});

    ASSERT_EQ(m_walked.size(), 3U);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&titleValue));
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&countValue));
    EXPECT_EQ(m_walked.at(2).pValue, static_cast<ICorDebugValue *>(&sumValue));

    EXPECT_EQ(m_usedNames.count(WSTRING(pTitleFieldName)), 1U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pCountFieldName)), 1U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pSumLocalName)), 1U);
    EXPECT_EQ(m_usedNames.size(), 3U);

    ExpectNoHeldReferencesOf(outerClass);
    ExpectNoHeldReferencesOf(middleClass);
    ExpectNoHeldReferencesOf(innerClass);
    ExpectNoHeldMetadataReferences();
}

// A display class can declare several nested display classes: the walker walks every one of them after its own
// field and continues with the remaining fields of the display class that declares them.
TEST_F(WalkerGeneratedClassFieldsTest, WalksSiblingDisplayClasses)
{
    FakeDisplayClass outerClass;
    SetUpDisplayClass(outerClass, pDisplayClassTypeName);
    const mdFieldDef firstNestedField = AddField(outerClass, pDisplayClassFieldName);
    const mdFieldDef secondNestedField = AddField(outerClass, pSecondDisplayClassFieldName);
    const mdFieldDef titleField = AddField(outerClass, pTitleFieldName);

    FakeDisplayClass firstClass;
    SetUpDisplayClass(firstClass, pNestedDisplayClassTypeName);
    const mdFieldDef countField = AddField(firstClass, pCountFieldName);

    FakeDisplayClass secondClass;
    SetUpDisplayClass(secondClass, pDeepDisplayClassTypeName);
    const mdFieldDef sumField = AddField(secondClass, pHoistedLocalFieldName);

    FakeValue countValue;
    FakeValue sumValue;
    FakeValue titleValue;
    SetUpFieldValue(outerClass, firstNestedField, &firstClass.value);
    SetUpFieldValue(outerClass, secondNestedField, &secondClass.value);
    SetUpFieldValue(outerClass, titleField, &titleValue);
    SetUpFieldValue(firstClass, countField, &countValue);
    SetUpFieldValue(secondClass, sumField, &sumValue);

    ASSERT_EQ(Walk(&outerClass.value), S_OK);
    ExpectWalkedNames({"count", "sum", "title"});

    ASSERT_EQ(m_walked.size(), 3U);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&countValue));
    EXPECT_EQ(m_walked.at(1).pValue, static_cast<ICorDebugValue *>(&sumValue));
    EXPECT_EQ(m_walked.at(2).pValue, static_cast<ICorDebugValue *>(&titleValue));

    ExpectNoHeldReferencesOf(outerClass);
    ExpectNoHeldReferencesOf(firstClass);
    ExpectNoHeldReferencesOf(secondClass);
    ExpectNoHeldMetadataReferences();
}

// A display class can declare several nested display classes of the same type: the walker enumerates the fields of
// every nested display class on its own, and offers a variable name once, since the walk shares the set of the used
// names with the caller.
TEST_F(WalkerGeneratedClassFieldsTest, WalksNestedDisplayClassesOfTheSameType)
{
    FakeDisplayClass outerClass;
    SetUpDisplayClass(outerClass, pDisplayClassTypeName);
    const mdFieldDef firstNestedField = AddField(outerClass, pDisplayClassFieldName);
    const mdFieldDef secondNestedField = AddField(outerClass, pSecondDisplayClassFieldName);

    const mdTypeDef nestedTypeDef = m_metaDataImport.AddTypeDef(pNestedDisplayClassTypeName);
    const mdFieldDef countField =
        m_metaDataImport.AddFieldDef(nestedTypeDef, pCountFieldName, publicInstanceFieldAttributes);

    FakeDisplayClass firstClass;
    SetUpDisplayClass(firstClass, nestedTypeDef);
    FakeDisplayClass secondClass;
    SetUpDisplayClass(secondClass, nestedTypeDef);

    FakeValue firstCountValue;
    FakeValue secondCountValue;
    SetUpFieldValue(firstClass, countField, &firstCountValue);
    SetUpFieldValue(secondClass, countField, &secondCountValue);
    SetUpFieldValue(outerClass, firstNestedField, &firstClass.value);
    SetUpFieldValue(outerClass, secondNestedField, &secondClass.value);

    ASSERT_EQ(Walk(&outerClass.value), S_OK);

    // The walk offers the variable of the first nested display class and skips the variable of the same name of the
    // second one.
    ExpectWalkedNames({"count"});
    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&firstCountValue));

    // The walker enumerated the outer display class and both nested display classes, each on its own: the walk asks
    // for one batch more for every display class to find the end of its enumeration.
    EXPECT_EQ(m_metaDataImport.requestedEnumBatchSizes.size(), 6U);
    // The walker does not resolve the value of the field that it skipped.
    EXPECT_TRUE(secondClass.value.objectValue.getFieldValueRequests.empty());
    EXPECT_EQ(m_usedNames.count(WSTRING(pCountFieldName)), 1U);
    EXPECT_EQ(m_usedNames.size(), 1U);

    ExpectNoHeldReferencesOf(outerClass);
    ExpectNoHeldReferencesOf(firstClass);
    ExpectNoHeldReferencesOf(secondClass);
    ExpectNoHeldMetadataReferences();
}

// A nested display class can declare more fields than one batch of the field enumeration: the walker enumerates the
// fields of the nested display class in batches the same way as the fields of the display class of the frame, and
// continues with the remaining fields of the display class that declares it.
TEST_F(WalkerGeneratedClassFieldsTest, EnumeratesNestedDisplayClassFieldsInBatches)
{
    FakeDisplayClass outerClass;
    SetUpDisplayClass(outerClass, pDisplayClassTypeName);
    const mdFieldDef nestedField = AddField(outerClass, pDisplayClassFieldName);
    const mdFieldDef titleField = AddField(outerClass, pTitleFieldName);

    FakeDisplayClass nestedClass;
    SetUpDisplayClass(nestedClass, pNestedDisplayClassTypeName);

    std::vector<std::string> expectedNames;
    expectedNames.reserve(batchedFieldCount + 1);
    for (size_t i = 0; i < batchedFieldCount; ++i)
    {
        const std::string name = "field" + std::to_string(i);
        const WSTRING wName = ToUtf16(name);
        m_metaDataImport.AddFieldDef(nestedClass.typeDef, wName, publicInstanceFieldAttributes);
        expectedNames.push_back(name);
    }
    expectedNames.emplace_back("title");

    FakeValue titleValue;
    SetUpFieldValue(outerClass, nestedField, &nestedClass.value);
    SetUpFieldValue(outerClass, titleField, &titleValue);

    ASSERT_EQ(Walk(&outerClass.value), S_OK);
    ExpectWalkedNames(expectedNames);

    ASSERT_EQ(m_walked.size(), batchedFieldCount + 1);
    EXPECT_EQ(m_walked.at(batchedFieldCount).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(batchedFieldCount).pValue, static_cast<ICorDebugValue *>(&titleValue));

    // The walker enumerates the outer display class twice, once for its fields and once to find the end of the
    // enumeration, and the nested display class `batchedFieldBatchCount` times.
    const std::vector<ULONG> expectedBatchSizes(batchedFieldBatchCount + 2, static_cast<ULONG>(walkFieldBatchSize));
    EXPECT_EQ(m_metaDataImport.requestedEnumBatchSizes, expectedBatchSizes);
    ExpectNoHeldReferencesOf(outerClass);
    ExpectNoHeldReferencesOf(nestedClass);
    ExpectNoHeldMetadataReferences();
}

// A nested display class that is a null reference has no fields to walk, so the walker skips it and continues with
// the other fields of the display class that declares it.
TEST_F(WalkerGeneratedClassFieldsTest, OffersNothingForNullNestedDisplayClass)
{
    FakeDisplayClass outerClass;
    SetUpDisplayClass(outerClass, pDisplayClassTypeName);
    const mdFieldDef nestedField = AddField(outerClass, pDisplayClassFieldName);
    const mdFieldDef titleField = AddField(outerClass, pTitleFieldName);

    FakeDisplayClass nestedClass;
    SetUpDisplayClass(nestedClass, pNestedDisplayClassTypeName);
    AddField(nestedClass, pHoistedLocalFieldName);

    FakeValue titleValue;
    SetUpFieldValue(outerClass, nestedField, &nestedClass.value);
    SetUpFieldValue(outerClass, titleField, &titleValue);
    GetStub().dereferenceResults[&nestedClass.value].isNull = true;

    ASSERT_EQ(Walk(&outerClass.value), S_OK);
    ExpectWalkedNames({"title"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&titleValue));

    // The walker enumerated the outer display class only, since the nested display class is a null reference.
    EXPECT_EQ(m_metaDataImport.requestedEnumBatchSizes.size(), 2U);
    EXPECT_TRUE(GetStub().hoistedLocalScopeRequests.empty());
    EXPECT_EQ(m_usedNames.count(WSTRING(pSumLocalName)), 0U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pTitleFieldName)), 1U);
    EXPECT_EQ(m_usedNames.size(), 1U);

    ExpectNoHeldReferencesOf(outerClass);
    ExpectNoHeldReferencesOf(nestedClass);
    ExpectNoHeldMetadataReferences();
}

// A nested display class without fields offers nothing, so the walker continues with the remaining fields of the
// display class that declares it.
TEST_F(WalkerGeneratedClassFieldsTest, OffersNothingForNestedDisplayClassWithoutFields)
{
    FakeDisplayClass outerClass;
    SetUpDisplayClass(outerClass, pDisplayClassTypeName);
    const mdFieldDef nestedField = AddField(outerClass, pDisplayClassFieldName);
    const mdFieldDef titleField = AddField(outerClass, pTitleFieldName);

    FakeDisplayClass nestedClass;
    SetUpDisplayClass(nestedClass, pNestedDisplayClassTypeName);

    FakeValue titleValue;
    SetUpFieldValue(outerClass, nestedField, &nestedClass.value);
    SetUpFieldValue(outerClass, titleField, &titleValue);

    ASSERT_EQ(Walk(&outerClass.value), S_OK);
    ExpectWalkedNames({"title"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&titleValue));

    // The walker enumerated the outer display class twice and the nested display class once, since the walk of the
    // nested display class asks for one batch to find that it declares no fields.
    EXPECT_EQ(m_metaDataImport.requestedEnumBatchSizes.size(), 3U);
    EXPECT_EQ(m_usedNames.count(WSTRING(pTitleFieldName)), 1U);
    EXPECT_EQ(m_usedNames.size(), 1U);

    ExpectNoHeldReferencesOf(outerClass);
    ExpectNoHeldReferencesOf(nestedClass);
    ExpectNoHeldMetadataReferences();
}

// The walker dereferences the value of a nested display class before it reads the exact type of the nested display
// class, the same way as for the display class of the frame: a nested display class field that reports a reference
// value is walked through the display class object that the dereference reports.
TEST_F(WalkerGeneratedClassFieldsTest, UsesDereferencedNestedDisplayClassValue)
{
    FakeDisplayClass outerClass;
    SetUpDisplayClass(outerClass, pDisplayClassTypeName);
    const mdFieldDef nestedField = AddField(outerClass, pDisplayClassFieldName);

    FakeValue nestedReferenceValue;
    nestedReferenceValue.supportValue2 = false;
    nestedReferenceValue.supportObjectValue = false;

    FakeDisplayClass nestedClass;
    SetUpDisplayClass(nestedClass, pNestedDisplayClassTypeName);
    const mdFieldDef countField = AddField(nestedClass, pCountFieldName);

    FakeValue countValue;
    SetUpFieldValue(outerClass, nestedField, &nestedReferenceValue);
    SetUpFieldValue(nestedClass, countField, &countValue);
    GetStub().dereferenceResults[&nestedReferenceValue].pValue = &nestedClass.value;

    ASSERT_EQ(Walk(&outerClass.value), S_OK);
    ExpectWalkedNames({"count"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&countValue));

    // The walker dereferences the value of the outer display class once for its class and once for the field that
    // declares the nested display class, and the value of the nested display class once for its class and once for its
    // field.
    const std::vector<ICorDebugValue *> expectedDereferenceRequests{&outerClass.value, &outerClass.value,
                                                                    &nestedReferenceValue, &nestedReferenceValue};
    EXPECT_EQ(GetStub().dereferenceRequests, expectedDereferenceRequests);

    EXPECT_EQ(m_usedNames.count(WSTRING(pCountFieldName)), 1U);
    EXPECT_EQ(m_usedNames.size(), 1U);

    ExpectNoHeldReferencesOf(outerClass);
    ExpectNoHeldReferencesOf(nestedClass);
    EXPECT_EQ(nestedReferenceValue.m_refCount, 1U);
    ExpectNoHeldMetadataReferences();
}

// A nested display class whose value the object value interface of the outer display class cannot report fails the
// walk, and the walker leaves no field enumeration open.
TEST_F(WalkerGeneratedClassFieldsTest, ReportsNestedDisplayClassValueFailure)
{
    FakeDisplayClass outerClass;
    SetUpDisplayClass(outerClass, pDisplayClassTypeName);
    AddField(outerClass, pDisplayClassFieldName);

    FakeDisplayClass nestedClass;
    SetUpDisplayClass(nestedClass, pNestedDisplayClassTypeName);
    AddField(nestedClass, pCountFieldName);

    EXPECT_EQ(Walk(&outerClass.value), E_FAIL);
    EXPECT_TRUE(m_walked.empty());
    EXPECT_TRUE(m_usedNames.empty());
    ExpectNoHeldReferencesOf(outerClass);
    ExpectNoHeldReferencesOf(nestedClass);
    ExpectNoHeldMetadataReferences();
}

// A nested display class value whose class cannot be read fails the walk after the fields that precede the field of
// the nested display class were offered.
TEST_F(WalkerGeneratedClassFieldsTest, ReportsNestedDisplayClassLookupFailure)
{
    FakeDisplayClass outerClass;
    SetUpDisplayClass(outerClass, pDisplayClassTypeName);
    const mdFieldDef titleField = AddField(outerClass, pTitleFieldName);
    const mdFieldDef nestedField = AddField(outerClass, pDisplayClassFieldName);

    FakeDisplayClass nestedClass;
    SetUpDisplayClass(nestedClass, pNestedDisplayClassTypeName);
    nestedClass.type.getClassResult = E_FAIL;

    FakeValue titleValue;
    SetUpFieldValue(outerClass, titleField, &titleValue);
    SetUpFieldValue(outerClass, nestedField, &nestedClass.value);

    EXPECT_EQ(Walk(&outerClass.value), E_FAIL);
    ExpectWalkedNames({"title"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&titleValue));

    ExpectNoHeldReferencesOf(outerClass);
    ExpectNoHeldReferencesOf(nestedClass);
    ExpectNoHeldMetadataReferences();
}

// A nested display class value that the dereference of the walker cannot resolve fails the walk, and the walker
// leaves no field enumeration open.
TEST_F(WalkerGeneratedClassFieldsTest, ReportsNestedDisplayClassDereferenceFailure)
{
    FakeDisplayClass outerClass;
    SetUpDisplayClass(outerClass, pDisplayClassTypeName);
    const mdFieldDef titleField = AddField(outerClass, pTitleFieldName);
    const mdFieldDef nestedField = AddField(outerClass, pDisplayClassFieldName);
    AddField(outerClass, pCountFieldName);

    FakeDisplayClass nestedClass;
    SetUpDisplayClass(nestedClass, pNestedDisplayClassTypeName);
    AddField(nestedClass, pHoistedLocalFieldName);

    FakeValue titleValue;
    SetUpFieldValue(outerClass, titleField, &titleValue);
    SetUpFieldValue(outerClass, nestedField, &nestedClass.value);
    GetStub().dereferenceResults[&nestedClass.value].result = E_FAIL;

    EXPECT_EQ(Walk(&outerClass.value), E_FAIL);
    ExpectWalkedNames({"title"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&titleValue));

    // The walker enumerated the outer display class only, since the nested display class value failed the
    // dereference, and offered no field after the field that declares the nested display class.
    EXPECT_EQ(m_metaDataImport.requestedEnumBatchSizes.size(), 1U);
    EXPECT_TRUE(GetStub().hoistedLocalScopeRequests.empty());
    EXPECT_EQ(m_usedNames.count(WSTRING(pTitleFieldName)), 1U);
    EXPECT_EQ(m_usedNames.size(), 1U);

    ExpectNoHeldReferencesOf(outerClass);
    ExpectNoHeldReferencesOf(nestedClass);
    ExpectNoHeldMetadataReferences();
}

// The fast exit of the callback of a field of a nested display class stops the whole walk, and the walker closes the
// enumerations of every display class that it was walking.
TEST_F(WalkerGeneratedClassFieldsTest, StopsWalkWhenNestedCallbackReportsFastExit)
{
    FakeDisplayClass outerClass;
    SetUpDisplayClass(outerClass, pDisplayClassTypeName);
    const mdFieldDef nestedField = AddField(outerClass, pDisplayClassFieldName);
    AddField(outerClass, pTitleFieldName);

    FakeDisplayClass nestedClass;
    SetUpDisplayClass(nestedClass, pNestedDisplayClassTypeName);
    const mdFieldDef countField = AddField(nestedClass, pCountFieldName);
    AddField(nestedClass, pHoistedLocalFieldName);

    FakeValue countValue;
    SetUpFieldValue(outerClass, nestedField, &nestedClass.value);
    SetUpFieldValue(nestedClass, countField, &countValue);

    ASSERT_EQ(WalkWithExit(&outerClass.value, "count"), S_CAN_EXIT);
    ExpectWalkedNames({"count"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&countValue));
    EXPECT_TRUE(m_usedNames.empty());

    ExpectNoHeldReferencesOf(outerClass);
    ExpectNoHeldReferencesOf(nestedClass);
    ExpectNoHeldMetadataReferences();
}

// A failed callback of a field of a nested display class fails the whole walk, and the walker closes the enumerations
// of every display class that it was walking.
TEST_F(WalkerGeneratedClassFieldsTest, ReportsNestedCallbackFailure)
{
    FakeDisplayClass outerClass;
    SetUpDisplayClass(outerClass, pDisplayClassTypeName);
    const mdFieldDef nestedField = AddField(outerClass, pDisplayClassFieldName);
    AddField(outerClass, pTitleFieldName);

    FakeDisplayClass nestedClass;
    SetUpDisplayClass(nestedClass, pNestedDisplayClassTypeName);
    const mdFieldDef countField = AddField(nestedClass, pCountFieldName);
    AddField(nestedClass, pHoistedLocalFieldName);

    FakeValue countValue;
    SetUpFieldValue(outerClass, nestedField, &nestedClass.value);
    SetUpFieldValue(nestedClass, countField, &countValue);

    EXPECT_EQ(WalkWithResult(&outerClass.value, E_FAIL), E_FAIL);
    ExpectWalkedNames({"count"});

    ASSERT_EQ(m_walked.size(), 1U);
    EXPECT_EQ(m_walked.at(0).getValueResult, S_OK);
    EXPECT_EQ(m_walked.at(0).pValue, static_cast<ICorDebugValue *>(&countValue));
    EXPECT_TRUE(m_usedNames.empty());

    ExpectNoHeldReferencesOf(outerClass);
    ExpectNoHeldReferencesOf(nestedClass);
    ExpectNoHeldMetadataReferences();
}

} // unnamed namespace
