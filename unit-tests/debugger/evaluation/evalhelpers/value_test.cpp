// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Evaluation value helpers (src/debugger/evaluation/evalhelpers/value.cpp): the dereferencing and unboxing of a
// value, the fields of System.Nullable<T>, the `Value` property of a dictionary item, the element of an array and the
// enumeration check of a type and of a value.
//
// The helpers work on the values of the debuggee: they follow the references and unbox the boxed values until a null
// reference or an object value is reached, read the `value` and `hasValue` fields of System.Nullable<T>, walk the
// members of a dictionary item to find its `Value` property, read the element of an array at the given indexes, and
// check whether the base type of a type, or the exact type of a value, is System.Enum. The values of the debuggee
// are served by the doubles of value_test_util.h, the types, the classes and the modules by the doubles of
// unit-tests/metadata/helpers_test_util.h, and the metadata of the modules by MetadataTestUtil::FakeMetaDataImport, so
// the tests describe the value graph and the metadata that a real debuggee provides for the code under test.
//
// The system types layer, which reports the class of System.Enum, and the walkers, which offer the members of a
// dictionary item, are replaced by the doubles of value_test_stub.cpp (see value_test_util.h), so a test configures
// the class of System.Enum and the members of the item, and checks which layers the helpers called, with which
// arguments and in which order. The helpers release every reference that they take for the values and the types of
// the debuggee, so the tests check the reference counts of the doubles as well.
//
// The helpers and the doubles of their tests are compiled with the system types, the walkers and the evaluation
// value helper namespaces renamed (see unit-tests/CMakeLists.txt), which lets the real helpers and the doubles of
// their tests be linked into the test executable together with the doubles of the other test suites.

#include "debugger/evaluation/evalhelpers/value.h"
#include "unit-tests/debugger/evaluation/evalhelpers/value_test_util.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <utility>
#include <vector>

namespace
{

namespace EvalValueHelpers = DNCDbg::EvalValueHelpers;
namespace SystemTypes = DNCDbg::SystemTypes;

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::ToRelease;

using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeModule;
using MetadataTestUtil::FakeThread;
using MetadataTestUtil::FakeType;

using ValueTestUtil::FakeArrayValue;
using ValueTestUtil::FakeBoxValue;
using ValueTestUtil::FakeGenericValue;
using ValueTestUtil::FakeObjectValue;
using ValueTestUtil::FakeReferenceValue;
using ValueTestUtil::GetStub;
using ValueTestUtil::ValueStub;

// The base addresses of the modules of the tests: the module that declares the types of the metadata, and the module
// that the enumeration check uses to reject a base type of another module.
constexpr CORDB_ADDRESS moduleBaseAddress = 0x10000000;
constexpr CORDB_ADDRESS otherModuleBaseAddress = 0x20000000;

// The full names of the metadata types of the tests: System.Enum, the enum type under test and the type of the
// System.Nullable<T> tests.
constexpr auto *pSystemEnumTypeName = W("System.Enum");
constexpr auto *pEnumTypeName = W("Ns.MyEnum");
constexpr auto *pNullableTypeName = W("System.Nullable`1");

// The names of the fields of System.Nullable<T>, the same names that the metadata of System.Private.CoreLib declares.
constexpr auto *pValueFieldName = W("value");
constexpr auto *pHasValueFieldName = W("hasValue");

// The index of the array element that the array element tests read. The index is neither zero nor one, so the tests
// tell the index from the count of the indexes.
constexpr uint32_t testElementIndex = 7;

// An element type that the enumeration check rejects before it reads the class of System.Enum, and the name of the
// element type for the failure messages of the tests.
struct RejectedElementTypeCase
{
    CorElementType elemType;
    const char *pName;
};

// The element types of the CorElementType enumeration that the enumeration check rejects, in the ascending order of
// the element type values, including the values that the enumeration does not define. The class and the value type
// are accepted, since they can have System.Enum as the base type, so the table has no slot for them.
constexpr std::array rejectedElementTypeCases{
    RejectedElementTypeCase{ELEMENT_TYPE_END, "ELEMENT_TYPE_END"},
    RejectedElementTypeCase{ELEMENT_TYPE_VOID, "ELEMENT_TYPE_VOID"},
    RejectedElementTypeCase{ELEMENT_TYPE_BOOLEAN, "ELEMENT_TYPE_BOOLEAN"},
    RejectedElementTypeCase{ELEMENT_TYPE_CHAR, "ELEMENT_TYPE_CHAR"},
    RejectedElementTypeCase{ELEMENT_TYPE_I1, "ELEMENT_TYPE_I1"},
    RejectedElementTypeCase{ELEMENT_TYPE_U1, "ELEMENT_TYPE_U1"},
    RejectedElementTypeCase{ELEMENT_TYPE_I2, "ELEMENT_TYPE_I2"},
    RejectedElementTypeCase{ELEMENT_TYPE_U2, "ELEMENT_TYPE_U2"},
    RejectedElementTypeCase{ELEMENT_TYPE_I4, "ELEMENT_TYPE_I4"},
    RejectedElementTypeCase{ELEMENT_TYPE_U4, "ELEMENT_TYPE_U4"},
    RejectedElementTypeCase{ELEMENT_TYPE_I8, "ELEMENT_TYPE_I8"},
    RejectedElementTypeCase{ELEMENT_TYPE_U8, "ELEMENT_TYPE_U8"},
    RejectedElementTypeCase{ELEMENT_TYPE_R4, "ELEMENT_TYPE_R4"},
    RejectedElementTypeCase{ELEMENT_TYPE_R8, "ELEMENT_TYPE_R8"},
    RejectedElementTypeCase{ELEMENT_TYPE_STRING, "ELEMENT_TYPE_STRING"},
    RejectedElementTypeCase{ELEMENT_TYPE_PTR, "ELEMENT_TYPE_PTR"},
    RejectedElementTypeCase{ELEMENT_TYPE_BYREF, "ELEMENT_TYPE_BYREF"},
    RejectedElementTypeCase{ELEMENT_TYPE_VAR, "ELEMENT_TYPE_VAR"},
    RejectedElementTypeCase{ELEMENT_TYPE_ARRAY, "ELEMENT_TYPE_ARRAY"},
    RejectedElementTypeCase{ELEMENT_TYPE_GENERICINST, "ELEMENT_TYPE_GENERICINST"},
    RejectedElementTypeCase{ELEMENT_TYPE_TYPEDBYREF, "ELEMENT_TYPE_TYPEDBYREF"},
    RejectedElementTypeCase{static_cast<CorElementType>(0x17), "undefined element type 0x17"},
    RejectedElementTypeCase{ELEMENT_TYPE_I, "ELEMENT_TYPE_I"},
    RejectedElementTypeCase{ELEMENT_TYPE_U, "ELEMENT_TYPE_U"},
    RejectedElementTypeCase{static_cast<CorElementType>(0x1a), "undefined element type 0x1a"},
    RejectedElementTypeCase{ELEMENT_TYPE_FNPTR, "ELEMENT_TYPE_FNPTR"},
    RejectedElementTypeCase{ELEMENT_TYPE_OBJECT, "ELEMENT_TYPE_OBJECT"},
    RejectedElementTypeCase{ELEMENT_TYPE_SZARRAY, "ELEMENT_TYPE_SZARRAY"},
    RejectedElementTypeCase{ELEMENT_TYPE_MVAR, "ELEMENT_TYPE_MVAR"},
    RejectedElementTypeCase{ELEMENT_TYPE_CMOD_REQD, "ELEMENT_TYPE_CMOD_REQD"},
    RejectedElementTypeCase{ELEMENT_TYPE_CMOD_OPT, "ELEMENT_TYPE_CMOD_OPT"},
    RejectedElementTypeCase{ELEMENT_TYPE_INTERNAL, "ELEMENT_TYPE_INTERNAL"},
};

// Checks at compile time that the table of the tests lists every element type value of the enumeration, except the
// class and the value type, exactly once and in the ascending order, so the tests cover the whole early rejection
// of the enumeration check.
constexpr bool IsRejectedElementTypeCasesAligned()
{
    size_t nextElementType = 0;
    for (const RejectedElementTypeCase &testCase : rejectedElementTypeCases)
    {
        while (nextElementType == static_cast<size_t>(ELEMENT_TYPE_VALUETYPE) ||
               nextElementType == static_cast<size_t>(ELEMENT_TYPE_CLASS))
        {
            ++nextElementType;
        }

        if (static_cast<size_t>(testCase.elemType) != nextElementType)
        {
            return false;
        }

        ++nextElementType;
    }

    return nextElementType == static_cast<size_t>(ELEMENT_TYPE_MAX);
}

static_assert(IsRejectedElementTypeCasesAligned(),
              "The rejected element type table of the tests must list the element type values except the class and "
              "the value type in the ascending order.");

// The results of a GetNullableValue() call: the result of the call, the `value` field and the `hasValue` field.
struct NullableResult
{
    HRESULT hr{E_FAIL};
    ToRelease<ICorDebugValue> trValue;
    ToRelease<ICorDebugValue> trHasValue;
};

// Runs GetNullableValue() for the value and returns the results of the call.
[[nodiscard]] NullableResult GetNullable(ICorDebugValue *pValue)
{
    NullableResult result;
    result.hr = EvalValueHelpers::GetNullableValue(pValue, &result.trValue, &result.trHasValue);
    return result;
}

// The fixture of the evaluation value helper tests. The fixture builds the type graph of the enumeration check and
// the type of the System.Nullable<T> tests: the enum type under test, which extends System.Enum, the class of
// System.Enum that the system types layer reports, the class of the base type of the enum type, the class and the
// type of System.Nullable<T>, and the metadata of the module that declares the type definitions.
//
// The classes of System.Enum that the system types layer reports and that the base type of the enum type reports are
// separate doubles, so a test fails the metadata requests of either one.
class EvalValueHelpersLayerTest : public ::testing::Test
{
  protected:

    // The tokens of the `value` and `hasValue` fields that DeclareNullableFields() declares in the metadata.
    struct NullableFieldDefs
    {
        mdFieldDef valueFieldDef{mdFieldDefNil};
        mdFieldDef hasValueFieldDef{mdFieldDefNil};
    };

    void SetUp() override
    {
        GetStub() = ValueStub{};

        // The metadata of the module declares System.Enum, the enum type under test and the type of the Nullable
        // tests.
        m_systemEnumTypeDef = m_metaDataImport.AddTypeDef(pSystemEnumTypeName);
        m_enumTypeDef = m_metaDataImport.AddTypeDef(pEnumTypeName, m_systemEnumTypeDef);
        m_nullableTypeDef = m_metaDataImport.AddTypeDef(pNullableTypeName);

        m_module.pMetaDataImport = &m_metaDataImport;
        m_module.baseAddress = moduleBaseAddress;
        m_otherModule.baseAddress = otherModuleBaseAddress;

        // The class of System.Enum that the system types layer reports and the class of the base type of the enum
        // type under test.
        m_systemEnumClass.pModule = &m_module;
        m_systemEnumClass.token = m_systemEnumTypeDef;
        m_baseClass.pModule = &m_module;
        m_baseClass.token = m_systemEnumTypeDef;
        GetStub().pClass = &m_systemEnumClass;

        // The base type of the enum type under test is System.Enum, so the enum type is an enumeration.
        m_baseType.elemType = ELEMENT_TYPE_VALUETYPE;
        m_baseType.pClass = &m_baseClass;

        m_enumType.elemType = ELEMENT_TYPE_VALUETYPE;
        m_enumType.pBase = &m_baseType;
        m_enumValue.pExactType = &m_enumType;

        // The type of the Nullable tests is System.Nullable<T>.
        m_nullableClass.pModule = &m_module;
        m_nullableClass.token = m_nullableTypeDef;
        m_nullableType.elemType = ELEMENT_TYPE_VALUETYPE;
        m_nullableType.pClass = &m_nullableClass;
        m_nullableValue.pExactType = &m_nullableType;
    }

    void TearDown() override
    {
        GetStub() = ValueStub{};
    }

    // Declares the `value` and `hasValue` fields of System.Nullable<T> in the metadata of the fixture in the given
    // order and makes the nullable value report the inner value and the `hasValue` value of the fixture for the
    // declared fields. Returns the tokens of the declared fields.
    NullableFieldDefs DeclareNullableFields(bool hasValueFirst)
    {
        const auto addField = [&](const WCHAR *pFieldName, ICorDebugValue *pFieldValue) -> mdFieldDef
        {
            const mdFieldDef fieldDef = m_metaDataImport.AddFieldDef(m_nullableTypeDef, pFieldName);
            m_nullableValue.fieldValues.emplace(std::make_pair(m_nullableTypeDef, fieldDef), pFieldValue);
            return fieldDef;
        };

        NullableFieldDefs fieldDefs;
        if (hasValueFirst)
        {
            fieldDefs.hasValueFieldDef = addField(pHasValueFieldName, m_hasValueValue.AsValue());
            fieldDefs.valueFieldDef = addField(pValueFieldName, m_innerValue.AsValue());
        }
        else
        {
            fieldDefs.valueFieldDef = addField(pValueFieldName, m_innerValue.AsValue());
            fieldDefs.hasValueFieldDef = addField(pHasValueFieldName, m_hasValueValue.AsValue());
        }

        return fieldDefs;
    }

  public:

    // The module of the tests, which declares the types of the metadata, and the module of another base address,
    // which the enumeration check uses to reject a base type of another module. The metadata import of the module
    // is served by the metadata double of the tests.
    FakeModule m_module;
    FakeModule m_otherModule;
    FakeMetaDataImport m_metaDataImport;

    // The type definition tokens of System.Enum, the enum type under test and System.Nullable<T>.
    mdTypeDef m_systemEnumTypeDef{mdTypeDefNil};
    mdTypeDef m_enumTypeDef{mdTypeDefNil};
    mdTypeDef m_nullableTypeDef{mdTypeDefNil};

    // The class of System.Enum that the system types layer reports and the class of the base type of the enum type
    // under test.
    FakeClass m_systemEnumClass;
    FakeClass m_baseClass;

    // The base type of the enum type under test and the enum type under test.
    FakeType m_baseType;
    FakeType m_enumType;

    // The value of the enum type under test.
    FakeObjectValue m_enumValue;

    // The class and the type of System.Nullable<T>, and the value of the type.
    FakeClass m_nullableClass;
    FakeType m_nullableType;
    FakeObjectValue m_nullableValue;

    // The values of the `value` and `hasValue` fields of the nullable value.
    FakeObjectValue m_innerValue;
    FakeGenericValue m_hasValueValue;
};

// -----------------------------------------------------------------------------
// Dereferencing and unboxing
// -----------------------------------------------------------------------------

// A value that is neither a reference nor a box is reported as is, with an added reference and the null reference
// flag cleared, even when the caller passes a set flag.
TEST_F(EvalValueHelpersLayerTest, ValueWithoutReferenceOrBoxIsReportedAsIs)
{
    BOOL isNull = TRUE;
    ToRelease<ICorDebugValue> trOutputValue;

    ASSERT_EQ(EvalValueHelpers::DereferenceAndUnboxValue(m_enumValue.AsValue(), &trOutputValue, &isNull), S_OK);
    EXPECT_EQ(trOutputValue.GetPtr(), m_enumValue.AsValue());
    EXPECT_EQ(isNull, FALSE);

    // The helper returns a reference of its own to the value, so the value survives the call.
    EXPECT_EQ(m_enumValue.m_refCount, 2U);
    trOutputValue.Free();
    EXPECT_EQ(m_enumValue.m_refCount, 1U);
}

// The null reference flag is optional: a walk without the flag reports the same value.
TEST_F(EvalValueHelpersLayerTest, ValueWithoutReferenceOrBoxIsReportedWithoutNullFlag)
{
    ToRelease<ICorDebugValue> trOutputValue;

    ASSERT_EQ(EvalValueHelpers::DereferenceAndUnboxValue(m_enumValue.AsValue(), &trOutputValue), S_OK);
    EXPECT_EQ(trOutputValue.GetPtr(), m_enumValue.AsValue());
    EXPECT_EQ(m_enumValue.m_refCount, 2U);
}

// A null reference stops the walk: the reference itself is reported, since the walk does not unbox a null reference,
// and the flag reports the null reference.
TEST_F(EvalValueHelpersLayerTest, NullReferenceIsReportedWithNullFlag)
{
    FakeReferenceValue referenceValue;
    referenceValue.isNull = TRUE;
    referenceValue.pDereferencedValue = m_enumValue.AsValue();

    BOOL isNull = FALSE;
    ToRelease<ICorDebugValue> trOutputValue;

    ASSERT_EQ(EvalValueHelpers::DereferenceAndUnboxValue(referenceValue.AsValue(), &trOutputValue, &isNull), S_OK);
    EXPECT_EQ(trOutputValue.GetPtr(), referenceValue.AsValue());
    EXPECT_EQ(isNull, TRUE);

    // The null reference is not dereferenced, and the value that it would refer to is not touched.
    EXPECT_EQ(referenceValue.isNullCalls, 1U);
    EXPECT_EQ(referenceValue.dereferenceCalls, 0U);
    EXPECT_EQ(referenceValue.m_refCount, 2U);
    EXPECT_EQ(m_enumValue.m_refCount, 1U);

    trOutputValue.Free();
    EXPECT_EQ(referenceValue.m_refCount, 1U);
}

// The null reference flag is optional: a walk without the flag reports a null reference the same way.
TEST_F(EvalValueHelpersLayerTest, NullReferenceIsReportedWithoutNullFlag)
{
    FakeReferenceValue referenceValue;
    referenceValue.isNull = TRUE;

    ToRelease<ICorDebugValue> trOutputValue;

    ASSERT_EQ(EvalValueHelpers::DereferenceAndUnboxValue(referenceValue.AsValue(), &trOutputValue), S_OK);
    EXPECT_EQ(trOutputValue.GetPtr(), referenceValue.AsValue());
    EXPECT_EQ(referenceValue.isNullCalls, 1U);
    EXPECT_EQ(referenceValue.dereferenceCalls, 0U);
}

// A non-null reference is followed to the value that it refers to, and the reference itself is released by the call.
TEST_F(EvalValueHelpersLayerTest, ReferenceIsDereferenced)
{
    FakeReferenceValue referenceValue;
    referenceValue.pDereferencedValue = m_enumValue.AsValue();

    BOOL isNull = TRUE;
    ToRelease<ICorDebugValue> trOutputValue;

    ASSERT_EQ(EvalValueHelpers::DereferenceAndUnboxValue(referenceValue.AsValue(), &trOutputValue, &isNull), S_OK);
    EXPECT_EQ(trOutputValue.GetPtr(), m_enumValue.AsValue());
    EXPECT_EQ(isNull, FALSE);

    EXPECT_EQ(referenceValue.isNullCalls, 1U);
    EXPECT_EQ(referenceValue.dereferenceCalls, 1U);
    EXPECT_EQ(referenceValue.m_refCount, 1U);
    EXPECT_EQ(m_enumValue.m_refCount, 2U);
}

// A chain of references is followed to the value at its end, and every reference of the chain is released.
TEST_F(EvalValueHelpersLayerTest, ChainOfReferencesIsDereferenced)
{
    FakeReferenceValue outerReferenceValue;
    FakeReferenceValue innerReferenceValue;
    innerReferenceValue.pDereferencedValue = m_enumValue.AsValue();
    outerReferenceValue.pDereferencedValue = innerReferenceValue.AsValue();

    BOOL isNull = FALSE;
    ToRelease<ICorDebugValue> trOutputValue;

    ASSERT_EQ(EvalValueHelpers::DereferenceAndUnboxValue(outerReferenceValue.AsValue(), &trOutputValue, &isNull), S_OK);
    EXPECT_EQ(trOutputValue.GetPtr(), m_enumValue.AsValue());
    EXPECT_EQ(isNull, FALSE);

    EXPECT_EQ(outerReferenceValue.dereferenceCalls, 1U);
    EXPECT_EQ(innerReferenceValue.dereferenceCalls, 1U);
    EXPECT_EQ(outerReferenceValue.m_refCount, 1U);
    EXPECT_EQ(innerReferenceValue.m_refCount, 1U);
    EXPECT_EQ(m_enumValue.m_refCount, 2U);
}

// A null reference in the middle of a chain stops the walk, so the null reference is reported instead of the value
// that the previous reference referred to.
TEST_F(EvalValueHelpersLayerTest, NullReferenceInChainStopsTheWalk)
{
    FakeReferenceValue outerReferenceValue;
    FakeReferenceValue innerReferenceValue;
    innerReferenceValue.isNull = TRUE;
    outerReferenceValue.pDereferencedValue = innerReferenceValue.AsValue();

    BOOL isNull = FALSE;
    ToRelease<ICorDebugValue> trOutputValue;

    ASSERT_EQ(EvalValueHelpers::DereferenceAndUnboxValue(outerReferenceValue.AsValue(), &trOutputValue, &isNull), S_OK);
    EXPECT_EQ(trOutputValue.GetPtr(), innerReferenceValue.AsValue());
    EXPECT_EQ(isNull, TRUE);
    EXPECT_EQ(innerReferenceValue.isNullCalls, 1U);
    EXPECT_EQ(innerReferenceValue.dereferenceCalls, 0U);
}

// A boxed value is unboxed to the object value that the box holds, and the box is released by the call.
TEST_F(EvalValueHelpersLayerTest, BoxedValueIsUnboxed)
{
    FakeBoxValue boxValue;
    boxValue.pObjectValue = m_enumValue.AsObjectValue();

    BOOL isNull = TRUE;
    ToRelease<ICorDebugValue> trOutputValue;

    ASSERT_EQ(EvalValueHelpers::DereferenceAndUnboxValue(boxValue.AsValue(), &trOutputValue, &isNull), S_OK);
    EXPECT_EQ(trOutputValue.GetPtr(), m_enumValue.AsValue());
    EXPECT_EQ(isNull, FALSE);

    EXPECT_EQ(boxValue.getObjectCalls, 1U);
    EXPECT_EQ(boxValue.m_refCount, 1U);
    EXPECT_EQ(m_enumValue.valueInterfaceCalls, 1U);
    EXPECT_EQ(m_enumValue.m_refCount, 2U);
}

// A reference to a boxed value is dereferenced and unboxed in one walk.
TEST_F(EvalValueHelpersLayerTest, ReferenceToBoxedValueIsDereferencedAndUnboxed)
{
    FakeReferenceValue referenceValue;
    FakeBoxValue boxValue;
    boxValue.pObjectValue = m_enumValue.AsObjectValue();
    referenceValue.pDereferencedValue = boxValue.AsValue();

    BOOL isNull = FALSE;
    ToRelease<ICorDebugValue> trOutputValue;

    ASSERT_EQ(EvalValueHelpers::DereferenceAndUnboxValue(referenceValue.AsValue(), &trOutputValue, &isNull), S_OK);
    EXPECT_EQ(trOutputValue.GetPtr(), m_enumValue.AsValue());
    EXPECT_EQ(isNull, FALSE);

    EXPECT_EQ(referenceValue.dereferenceCalls, 1U);
    EXPECT_EQ(boxValue.getObjectCalls, 1U);
    EXPECT_EQ(referenceValue.m_refCount, 1U);
    EXPECT_EQ(boxValue.m_refCount, 1U);
    EXPECT_EQ(m_enumValue.valueInterfaceCalls, 1U);
    EXPECT_EQ(m_enumValue.m_refCount, 2U);
}

// A failed null check fails the walk and reports no value, and the null reference flag stays cleared.
TEST_F(EvalValueHelpersLayerTest, NullCheckFailureFails)
{
    FakeReferenceValue referenceValue;
    referenceValue.pDereferencedValue = m_enumValue.AsValue();
    referenceValue.isNullResult = E_FAIL;

    BOOL isNull = TRUE;
    ICorDebugValue *pOutputValue = m_enumValue.AsValue();

    EXPECT_EQ(EvalValueHelpers::DereferenceAndUnboxValue(referenceValue.AsValue(), &pOutputValue, &isNull), E_FAIL);
    EXPECT_EQ(pOutputValue, nullptr);
    EXPECT_EQ(isNull, FALSE);
    EXPECT_EQ(referenceValue.dereferenceCalls, 0U);
    EXPECT_EQ(referenceValue.m_refCount, 1U);
}

// A failed dereference fails the walk and reports no value.
TEST_F(EvalValueHelpersLayerTest, DereferenceFailureFails)
{
    FakeReferenceValue referenceValue;
    referenceValue.pDereferencedValue = m_enumValue.AsValue();
    referenceValue.dereferenceResult = E_FAIL;

    BOOL isNull = TRUE;
    ToRelease<ICorDebugValue> trOutputValue;

    EXPECT_EQ(EvalValueHelpers::DereferenceAndUnboxValue(referenceValue.AsValue(), &trOutputValue, &isNull), E_FAIL);
    EXPECT_EQ(trOutputValue.GetPtr(), nullptr);
    EXPECT_EQ(isNull, FALSE);
    EXPECT_EQ(referenceValue.m_refCount, 1U);
    EXPECT_EQ(m_enumValue.m_refCount, 1U);
}

// A reference that the debuggee cannot resolve to a value fails the walk instead of reporting a null value.
TEST_F(EvalValueHelpersLayerTest, ReferenceWithoutValueFails)
{
    // The reference reports that it is not null, but the debuggee has no value for it.
    FakeReferenceValue referenceValue;

    BOOL isNull = TRUE;
    ToRelease<ICorDebugValue> trOutputValue;

    EXPECT_EQ(EvalValueHelpers::DereferenceAndUnboxValue(referenceValue.AsValue(), &trOutputValue, &isNull), E_FAIL);
    EXPECT_EQ(trOutputValue.GetPtr(), nullptr);
    EXPECT_EQ(isNull, FALSE);
    EXPECT_EQ(referenceValue.dereferenceCalls, 1U);
    EXPECT_EQ(referenceValue.m_refCount, 1U);
}

// A failed unboxing fails the walk and reports no value.
TEST_F(EvalValueHelpersLayerTest, UnboxFailureFails)
{
    FakeBoxValue boxValue;
    boxValue.pObjectValue = m_enumValue.AsObjectValue();
    boxValue.getObjectResult = E_FAIL;

    BOOL isNull = TRUE;
    ToRelease<ICorDebugValue> trOutputValue;

    EXPECT_EQ(EvalValueHelpers::DereferenceAndUnboxValue(boxValue.AsValue(), &trOutputValue, &isNull), E_FAIL);
    EXPECT_EQ(trOutputValue.GetPtr(), nullptr);
    EXPECT_EQ(isNull, FALSE);
    EXPECT_EQ(boxValue.m_refCount, 1U);
    EXPECT_EQ(m_enumValue.m_refCount, 1U);
}

// A box that the debuggee cannot resolve to an object value fails the walk instead of continuing with a null value.
TEST_F(EvalValueHelpersLayerTest, BoxWithoutObjectValueFails)
{
    FakeBoxValue boxValue;

    BOOL isNull = TRUE;
    ToRelease<ICorDebugValue> trOutputValue;

    EXPECT_EQ(EvalValueHelpers::DereferenceAndUnboxValue(boxValue.AsValue(), &trOutputValue, &isNull), E_FAIL);
    EXPECT_EQ(trOutputValue.GetPtr(), nullptr);
    EXPECT_EQ(isNull, FALSE);
    EXPECT_EQ(boxValue.getObjectCalls, 1U);
    EXPECT_EQ(boxValue.m_refCount, 1U);
}

// A reference that refers to a box without an object value fails the walk after the box is unboxed.
TEST_F(EvalValueHelpersLayerTest, ReferenceToBoxWithoutObjectValueFails)
{
    FakeReferenceValue referenceValue;
    FakeBoxValue boxValue;
    referenceValue.pDereferencedValue = boxValue.AsValue();

    BOOL isNull = TRUE;
    ToRelease<ICorDebugValue> trOutputValue;

    EXPECT_EQ(EvalValueHelpers::DereferenceAndUnboxValue(referenceValue.AsValue(), &trOutputValue, &isNull), E_FAIL);
    EXPECT_EQ(trOutputValue.GetPtr(), nullptr);
    EXPECT_EQ(isNull, FALSE);
    EXPECT_EQ(referenceValue.dereferenceCalls, 1U);
    EXPECT_EQ(boxValue.getObjectCalls, 1U);
    EXPECT_EQ(referenceValue.m_refCount, 1U);
    EXPECT_EQ(boxValue.m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// Fields of System.Nullable<T>
// -----------------------------------------------------------------------------

// The `value` and `hasValue` fields of System.Nullable<T> are reported, and the fields are read from the class of
// the exact type of the value.
TEST_F(EvalValueHelpersLayerTest, NullableFieldsAreReported)
{
    const NullableFieldDefs fieldDefs = DeclareNullableFields(true);

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    ASSERT_EQ(result.hr, S_OK);
    EXPECT_EQ(result.trValue.GetPtr(), m_innerValue.AsValue());
    EXPECT_EQ(result.trHasValue.GetPtr(), m_hasValueValue.AsValue());

    // The fields are read in the declaration order of the metadata, and the walk stops as soon as both fields are
    // found.
    ASSERT_EQ(m_nullableValue.getFieldValueRequests.size(), 2U);
    EXPECT_EQ(m_nullableValue.getFieldValueRequests.at(0).classToken, m_nullableTypeDef);
    EXPECT_EQ(m_nullableValue.getFieldValueRequests.at(0).fieldDef, fieldDefs.hasValueFieldDef);
    EXPECT_EQ(m_nullableValue.getFieldValueRequests.at(1).classToken, m_nullableTypeDef);
    EXPECT_EQ(m_nullableValue.getFieldValueRequests.at(1).fieldDef, fieldDefs.valueFieldDef);

    // The references of the type graph are released by the call, while the reported fields hold their own
    // references.
    EXPECT_EQ(m_metaDataImport.m_refCount, 1U);
    EXPECT_EQ(m_module.m_refCount, 1U);
    EXPECT_EQ(m_nullableClass.m_refCount, 1U);
    EXPECT_EQ(m_nullableType.m_refCount, 1U);
    EXPECT_EQ(m_nullableValue.m_refCount, 1U);
    EXPECT_EQ(m_innerValue.m_refCount, 2U);
    EXPECT_EQ(m_hasValueValue.m_refCount, 2U);
}

// The fields are found in any declaration order, so the `value` field may precede the `hasValue` field in the
// metadata.
TEST_F(EvalValueHelpersLayerTest, NullableFieldsAreFoundInAnyOrder)
{
    const NullableFieldDefs fieldDefs = DeclareNullableFields(false);

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    ASSERT_EQ(result.hr, S_OK);
    EXPECT_EQ(result.trValue.GetPtr(), m_innerValue.AsValue());
    EXPECT_EQ(result.trHasValue.GetPtr(), m_hasValueValue.AsValue());

    ASSERT_EQ(m_nullableValue.getFieldValueRequests.size(), 2U);
    EXPECT_EQ(m_nullableValue.getFieldValueRequests.at(0).fieldDef, fieldDefs.valueFieldDef);
    EXPECT_EQ(m_nullableValue.getFieldValueRequests.at(1).fieldDef, fieldDefs.hasValueFieldDef);
}

// The fields of a type are matched by their full, case-sensitive names, so a field of the type whose name only
// extends a field name of System.Nullable<T>, or differs in case, is ignored.
TEST_F(EvalValueHelpersLayerTest, OtherFieldsOfNullableTypeAreIgnored)
{
    m_metaDataImport.AddFieldDef(m_nullableTypeDef, W("other"));
    m_metaDataImport.AddFieldDef(m_nullableTypeDef, W("Value"));
    m_metaDataImport.AddFieldDef(m_nullableTypeDef, W("HasValue"));
    m_metaDataImport.AddFieldDef(m_nullableTypeDef, W("value2"));
    const NullableFieldDefs fieldDefs = DeclareNullableFields(true);

    // The field that follows the fields of System.Nullable<T> is not read, since the walk stops once both fields
    // are found.
    const mdFieldDef extraFieldDef = m_metaDataImport.AddFieldDef(m_nullableTypeDef, W("hasValue2"));

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    ASSERT_EQ(result.hr, S_OK);
    EXPECT_EQ(result.trValue.GetPtr(), m_innerValue.AsValue());
    EXPECT_EQ(result.trHasValue.GetPtr(), m_hasValueValue.AsValue());

    ASSERT_EQ(m_nullableValue.getFieldValueRequests.size(), 2U);
    EXPECT_EQ(m_nullableValue.getFieldValueRequests.at(0).fieldDef, fieldDefs.hasValueFieldDef);
    EXPECT_EQ(m_nullableValue.getFieldValueRequests.at(1).fieldDef, fieldDefs.valueFieldDef);
    for (const FakeObjectValue::FieldValueRequest &request : m_nullableValue.getFieldValueRequests)
    {
        EXPECT_NE(request.fieldDef, extraFieldDef);
    }
}

// A type that declares the `value` field twice fails the call, since System.Nullable<T> declares the field once.
// The duplicated field is not read and fails the call before the `hasValue` field is read.
TEST_F(EvalValueHelpersLayerTest, DuplicateValueFieldFails)
{
    const mdFieldDef valueFieldDef = m_metaDataImport.AddFieldDef(m_nullableTypeDef, pValueFieldName);
    m_nullableValue.fieldValues.emplace(std::make_pair(m_nullableTypeDef, valueFieldDef), m_innerValue.AsValue());
    const mdFieldDef duplicateValueFieldDef = m_metaDataImport.AddFieldDef(m_nullableTypeDef, pValueFieldName);
    m_nullableValue.fieldValues.emplace(std::make_pair(m_nullableTypeDef, duplicateValueFieldDef),
                                        m_innerValue.AsValue());
    const mdFieldDef hasValueFieldDef = m_metaDataImport.AddFieldDef(m_nullableTypeDef, pHasValueFieldName);
    m_nullableValue.fieldValues.emplace(std::make_pair(m_nullableTypeDef, hasValueFieldDef), m_hasValueValue.AsValue());

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_EQ(m_innerValue.m_refCount, 1U);
    EXPECT_EQ(m_hasValueValue.m_refCount, 1U);

    ASSERT_EQ(m_nullableValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(m_nullableValue.getFieldValueRequests.at(0).fieldDef, valueFieldDef);
}

// A type that declares the `hasValue` field twice fails the call, since System.Nullable<T> declares the field once.
// The duplicated field is not read and fails the call before the `value` field is read.
TEST_F(EvalValueHelpersLayerTest, DuplicateHasValueFieldFails)
{
    const mdFieldDef hasValueFieldDef = m_metaDataImport.AddFieldDef(m_nullableTypeDef, pHasValueFieldName);
    m_nullableValue.fieldValues.emplace(std::make_pair(m_nullableTypeDef, hasValueFieldDef), m_hasValueValue.AsValue());
    const mdFieldDef duplicateHasValueFieldDef = m_metaDataImport.AddFieldDef(m_nullableTypeDef, pHasValueFieldName);
    m_nullableValue.fieldValues.emplace(std::make_pair(m_nullableTypeDef, duplicateHasValueFieldDef),
                                        m_hasValueValue.AsValue());
    const mdFieldDef valueFieldDef = m_metaDataImport.AddFieldDef(m_nullableTypeDef, pValueFieldName);
    m_nullableValue.fieldValues.emplace(std::make_pair(m_nullableTypeDef, valueFieldDef), m_innerValue.AsValue());

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_EQ(m_hasValueValue.m_refCount, 1U);
    EXPECT_EQ(m_innerValue.m_refCount, 1U);

    ASSERT_EQ(m_nullableValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(m_nullableValue.getFieldValueRequests.at(0).fieldDef, hasValueFieldDef);
}

// A type without the fields of System.Nullable<T> fails the call without reading any field value.
TEST_F(EvalValueHelpersLayerTest, TypeWithoutNullableFieldsFails)
{
    m_metaDataImport.AddFieldDef(m_nullableTypeDef, W("other"));

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_TRUE(m_nullableValue.getFieldValueRequests.empty());
}

// A type without the fields of System.Nullable<T> resets the outputs on entry, so a failed call does not report the
// fields of an earlier call.
TEST_F(EvalValueHelpersLayerTest, NullableFieldsAreResetOnFailure)
{
    ICorDebugValue *pValueValue = m_innerValue.AsValue();
    ICorDebugValue *pHasValueValue = m_hasValueValue.AsValue();

    EXPECT_EQ(EvalValueHelpers::GetNullableValue(m_nullableValue.AsValue(), &pValueValue, &pHasValueValue), E_FAIL);
    EXPECT_EQ(pValueValue, nullptr);
    EXPECT_EQ(pHasValueValue, nullptr);
    EXPECT_EQ(m_innerValue.m_refCount, 1U);
    EXPECT_EQ(m_hasValueValue.m_refCount, 1U);
}

// A type that declares the `value` field only fails the call, and the field value that was read is released instead
// of being reported to the caller.
TEST_F(EvalValueHelpersLayerTest, ValueFieldWithoutHasValueFieldFails)
{
    const mdFieldDef valueFieldDef = m_metaDataImport.AddFieldDef(m_nullableTypeDef, pValueFieldName);
    m_nullableValue.fieldValues.emplace(std::make_pair(m_nullableTypeDef, valueFieldDef), m_innerValue.AsValue());

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_EQ(m_innerValue.m_refCount, 1U);
    ASSERT_EQ(m_nullableValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(m_nullableValue.getFieldValueRequests.at(0).fieldDef, valueFieldDef);
}

// A type that declares the `hasValue` field only fails the call, and the field value that was read is released
// instead of being reported to the caller.
TEST_F(EvalValueHelpersLayerTest, HasValueFieldWithoutValueFieldFails)
{
    const mdFieldDef hasValueFieldDef = m_metaDataImport.AddFieldDef(m_nullableTypeDef, pHasValueFieldName);
    m_nullableValue.fieldValues.emplace(std::make_pair(m_nullableTypeDef, hasValueFieldDef), m_hasValueValue.AsValue());

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_EQ(m_hasValueValue.m_refCount, 1U);
    ASSERT_EQ(m_nullableValue.getFieldValueRequests.size(), 1U);
    EXPECT_EQ(m_nullableValue.getFieldValueRequests.at(0).fieldDef, hasValueFieldDef);
}

// A field value that the debuggee cannot read fails the call, even when the metadata declares both fields, and the
// field value that was read before the failure is released.
TEST_F(EvalValueHelpersLayerTest, MissingFieldValueFails)
{
    const NullableFieldDefs fieldDefs = DeclareNullableFields(true);
    m_nullableValue.fieldValues.erase(std::make_pair(m_nullableTypeDef, fieldDefs.valueFieldDef));

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_EQ(m_innerValue.m_refCount, 1U);
    EXPECT_EQ(m_hasValueValue.m_refCount, 1U);
    EXPECT_EQ(m_nullableValue.getFieldValueRequests.size(), 2U);
}

// A failed enumeration of the fields of the type fails the call with the error of the enumeration.
TEST_F(EvalValueHelpersLayerTest, FieldEnumerationFailureFails)
{
    DeclareNullableFields(true);
    m_metaDataImport.enumFieldsResult = E_UNEXPECTED;

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_UNEXPECTED);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_TRUE(m_nullableValue.getFieldValueRequests.empty());
}

// A field name that the debuggee cannot read fails the call with the error of the read.
TEST_F(EvalValueHelpersLayerTest, FieldNameReadFailureFails)
{
    DeclareNullableFields(true);
    m_metaDataImport.getFieldPropsResult = E_UNEXPECTED;

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_UNEXPECTED);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
}

// A failed read of a field value fails the call and releases the fields that were read before it.
TEST_F(EvalValueHelpersLayerTest, FieldValueReadFailureFails)
{
    DeclareNullableFields(true);
    m_nullableValue.getFieldValueResult = E_FAIL;

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_EQ(m_innerValue.m_refCount, 1U);
    EXPECT_EQ(m_hasValueValue.m_refCount, 1U);
    EXPECT_EQ(m_nullableValue.getFieldValueRequests.size(), 1U);
}

// A boxed System.Nullable<T> is unboxed before the fields are read.
TEST_F(EvalValueHelpersLayerTest, BoxedNullableIsUnboxed)
{
    DeclareNullableFields(true);
    FakeBoxValue boxValue;
    boxValue.pObjectValue = m_nullableValue.AsObjectValue();

    const NullableResult result = GetNullable(boxValue.AsValue());
    ASSERT_EQ(result.hr, S_OK);
    EXPECT_EQ(result.trValue.GetPtr(), m_innerValue.AsValue());
    EXPECT_EQ(result.trHasValue.GetPtr(), m_hasValueValue.AsValue());
    EXPECT_EQ(boxValue.getObjectCalls, 1U);
    EXPECT_EQ(m_nullableValue.getExactTypeCalls, 1U);
}

// A referenced System.Nullable<T> is dereferenced before the fields are read.
TEST_F(EvalValueHelpersLayerTest, ReferencedNullableIsDereferenced)
{
    DeclareNullableFields(true);
    FakeReferenceValue referenceValue;
    referenceValue.pDereferencedValue = m_nullableValue.AsValue();

    const NullableResult result = GetNullable(referenceValue.AsValue());
    ASSERT_EQ(result.hr, S_OK);
    EXPECT_EQ(result.trValue.GetPtr(), m_innerValue.AsValue());
    EXPECT_EQ(result.trHasValue.GetPtr(), m_hasValueValue.AsValue());
    EXPECT_EQ(referenceValue.dereferenceCalls, 1U);
    EXPECT_EQ(m_nullableValue.getExactTypeCalls, 1U);
}

// A null reference reports no fields of System.Nullable<T>, since the reference does not report the exact type of a
// value.
TEST_F(EvalValueHelpersLayerTest, NullReferenceIsNotNullable)
{
    DeclareNullableFields(true);
    FakeReferenceValue referenceValue;
    referenceValue.isNull = TRUE;

    const NullableResult result = GetNullable(referenceValue.AsValue());
    EXPECT_EQ(result.hr, E_NOINTERFACE);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_EQ(referenceValue.dereferenceCalls, 0U);
    EXPECT_EQ(m_nullableValue.getExactTypeCalls, 0U);
    EXPECT_TRUE(m_nullableValue.getFieldValueRequests.empty());
}

// A failed dereference fails the call before the fields of System.Nullable<T> are read.
TEST_F(EvalValueHelpersLayerTest, NullableDereferenceFailureFails)
{
    DeclareNullableFields(true);
    FakeReferenceValue referenceValue;
    referenceValue.pDereferencedValue = m_nullableValue.AsValue();
    referenceValue.dereferenceResult = E_FAIL;

    const NullableResult result = GetNullable(referenceValue.AsValue());
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_EQ(m_nullableValue.getExactTypeCalls, 0U);
    EXPECT_TRUE(m_nullableValue.getFieldValueRequests.empty());
}

// A value without the value type interface reports no fields of System.Nullable<T>.
TEST_F(EvalValueHelpersLayerTest, NullableWithoutValue2Fails)
{
    DeclareNullableFields(true);
    m_nullableValue.supportValue2 = false;

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_NOINTERFACE);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_TRUE(m_nullableValue.getFieldValueRequests.empty());
}

// A value without an object value interface reports no fields of System.Nullable<T>.
TEST_F(EvalValueHelpersLayerTest, NullableWithoutObjectValueFails)
{
    DeclareNullableFields(true);
    m_nullableValue.supportObjectValue = false;

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_NOINTERFACE);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_TRUE(m_nullableValue.getFieldValueRequests.empty());
}

// A value whose exact type the debugger cannot read reports no fields of System.Nullable<T>.
TEST_F(EvalValueHelpersLayerTest, NullableExactTypeFailureFails)
{
    DeclareNullableFields(true);
    m_nullableValue.getExactTypeResult = E_FAIL;

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_TRUE(m_nullableValue.getFieldValueRequests.empty());
}

// A value without an exact type reports no fields of System.Nullable<T>.
TEST_F(EvalValueHelpersLayerTest, NullableWithoutExactTypeFails)
{
    DeclareNullableFields(true);
    m_nullableValue.pExactType = nullptr;

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_EQ(m_nullableValue.getExactTypeCalls, 1U);
    EXPECT_TRUE(m_nullableValue.getFieldValueRequests.empty());
}

// A type without a class reports no fields of System.Nullable<T>.
TEST_F(EvalValueHelpersLayerTest, NullableTypeWithoutClassFails)
{
    DeclareNullableFields(true);
    m_nullableType.pClass = nullptr;

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_TRUE(m_nullableValue.getFieldValueRequests.empty());
}

// A class without a module reports no fields of System.Nullable<T>.
TEST_F(EvalValueHelpersLayerTest, NullableClassWithoutModuleFails)
{
    DeclareNullableFields(true);
    m_nullableClass.pModule = nullptr;

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_TRUE(m_nullableValue.getFieldValueRequests.empty());
}

// A failed module read of the class reports no fields of System.Nullable<T>.
TEST_F(EvalValueHelpersLayerTest, NullableModuleFailureFails)
{
    DeclareNullableFields(true);
    m_nullableClass.getModuleResult = E_FAIL;

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_TRUE(m_nullableValue.getFieldValueRequests.empty());
}

// A failed type definition token read of the class reports no fields of System.Nullable<T>.
TEST_F(EvalValueHelpersLayerTest, NullableClassTokenFailureFails)
{
    DeclareNullableFields(true);
    m_nullableClass.getTokenResult = E_FAIL;

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
    EXPECT_TRUE(m_nullableValue.getFieldValueRequests.empty());
}

// A module without metadata reports no fields of System.Nullable<T>.
TEST_F(EvalValueHelpersLayerTest, NullableModuleWithoutMetadataFails)
{
    DeclareNullableFields(true);
    m_module.pMetaDataImport = nullptr;

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_NOINTERFACE);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
}

// A failed metadata interface read of the module reports no fields of System.Nullable<T>.
TEST_F(EvalValueHelpersLayerTest, NullableMetadataInterfaceFailureFails)
{
    DeclareNullableFields(true);
    m_module.metaDataInterfaceResult = E_FAIL;

    const NullableResult result = GetNullable(m_nullableValue.AsValue());
    EXPECT_EQ(result.hr, E_FAIL);
    EXPECT_EQ(result.trValue.GetPtr(), nullptr);
    EXPECT_EQ(result.trHasValue.GetPtr(), nullptr);
}

// -----------------------------------------------------------------------------
// The hasValue field of System.Nullable<T>
// -----------------------------------------------------------------------------

// A `hasValue` byte of one reports that the nullable value has a value, and the inner value is reported as well.
TEST_F(EvalValueHelpersLayerTest, NullableWithHasValueIsTrue)
{
    DeclareNullableFields(true);
    m_hasValueValue.size = sizeof(uint8_t);
    m_hasValueValue.bytes = {1};

    ToRelease<ICorDebugValue> trValue;
    bool hasValue = false;
    ASSERT_EQ(EvalValueHelpers::GetNullableValue(m_nullableValue.AsValue(), &trValue, hasValue), S_OK);
    EXPECT_TRUE(hasValue);
    EXPECT_EQ(trValue.GetPtr(), m_innerValue.AsValue());
    EXPECT_EQ(m_hasValueValue.getSizeCalls, 1U);
    EXPECT_EQ(m_hasValueValue.getValueCalls, 1U);
    EXPECT_EQ(m_hasValueValue.m_refCount, 1U);
    EXPECT_EQ(m_innerValue.m_refCount, 2U);
}

// A `hasValue` byte of zero reports that the nullable value has no value, while the inner value is still reported.
TEST_F(EvalValueHelpersLayerTest, NullableWithHasValueIsFalse)
{
    DeclareNullableFields(true);
    m_hasValueValue.size = sizeof(uint8_t);
    m_hasValueValue.bytes = {0};

    ToRelease<ICorDebugValue> trValue;
    bool hasValue = true;
    ASSERT_EQ(EvalValueHelpers::GetNullableValue(m_nullableValue.AsValue(), &trValue, hasValue), S_OK);
    EXPECT_FALSE(hasValue);
    EXPECT_EQ(trValue.GetPtr(), m_innerValue.AsValue());
}

// A bool that the debuggee stores as a byte other than zero reports true, the same way as the value printer reports
// a bool value.
TEST_F(EvalValueHelpersLayerTest, NonZeroHasValueByteIsTrue)
{
    DeclareNullableFields(true);
    m_hasValueValue.size = sizeof(uint8_t);

    constexpr std::array hasValueBytes{uint8_t{2}, uint8_t{0x7F}, uint8_t{0xFF}};
    for (const uint8_t hasValueByte : hasValueBytes)
    {
        m_hasValueValue.bytes = {hasValueByte};

        ToRelease<ICorDebugValue> trValue;
        bool hasValue = false;
        ASSERT_EQ(EvalValueHelpers::GetNullableValue(m_nullableValue.AsValue(), &trValue, hasValue), S_OK)
            << static_cast<uint32_t>(hasValueByte);
        EXPECT_TRUE(hasValue) << static_cast<uint32_t>(hasValueByte);
        EXPECT_EQ(trValue.GetPtr(), m_innerValue.AsValue()) << static_cast<uint32_t>(hasValueByte);
    }
}

// A boxed System.Nullable<T> reports the `hasValue` field of the unboxed value.
TEST_F(EvalValueHelpersLayerTest, BoxedNullableWithHasValueIsTrue)
{
    DeclareNullableFields(true);
    m_hasValueValue.size = sizeof(uint8_t);
    m_hasValueValue.bytes = {1};
    FakeBoxValue boxValue;
    boxValue.pObjectValue = m_nullableValue.AsObjectValue();

    ToRelease<ICorDebugValue> trValue;
    bool hasValue = false;
    ASSERT_EQ(EvalValueHelpers::GetNullableValue(boxValue.AsValue(), &trValue, hasValue), S_OK);
    EXPECT_TRUE(hasValue);
    EXPECT_EQ(trValue.GetPtr(), m_innerValue.AsValue());
    EXPECT_EQ(boxValue.getObjectCalls, 1U);
}

// The outputs are reset on entry, so a failed call reports neither the `hasValue` flag nor the inner value of an
// earlier call, and the field value that was read before the failure is released.
TEST_F(EvalValueHelpersLayerTest, HasValueOutputsAreResetOnFailure)
{
    const mdFieldDef valueFieldDef = m_metaDataImport.AddFieldDef(m_nullableTypeDef, pValueFieldName);
    m_nullableValue.fieldValues.emplace(std::make_pair(m_nullableTypeDef, valueFieldDef), m_innerValue.AsValue());
    m_hasValueValue.size = sizeof(uint8_t);
    m_hasValueValue.bytes = {1};

    // The type declares the `value` field only, so the call fails before the `hasValue` field is read.
    ICorDebugValue *pValue = m_innerValue.AsValue();
    bool hasValue = true;
    EXPECT_EQ(EvalValueHelpers::GetNullableValue(m_nullableValue.AsValue(), &pValue, hasValue), E_FAIL);
    EXPECT_FALSE(hasValue);
    EXPECT_EQ(pValue, nullptr);
    EXPECT_EQ(m_innerValue.m_refCount, 1U);
    EXPECT_EQ(m_hasValueValue.getValueCalls, 0U);
}

// A `hasValue` field whose size is not the size of a bool fails the call without reading the field value.
TEST_F(EvalValueHelpersLayerTest, HasValueFieldSizeMismatchFails)
{
    DeclareNullableFields(true);
    m_hasValueValue.size = sizeof(uint16_t);
    m_hasValueValue.bytes = {1, 0};

    ToRelease<ICorDebugValue> trValue;
    bool hasValue = true;
    EXPECT_EQ(EvalValueHelpers::GetNullableValue(m_nullableValue.AsValue(), &trValue, hasValue), E_FAIL);
    EXPECT_FALSE(hasValue);
    EXPECT_EQ(trValue.GetPtr(), nullptr);
    EXPECT_EQ(m_hasValueValue.getSizeCalls, 1U);
    EXPECT_EQ(m_hasValueValue.getValueCalls, 0U);
    EXPECT_EQ(m_innerValue.m_refCount, 1U);
}

// A failed size read of the `hasValue` field fails the call.
TEST_F(EvalValueHelpersLayerTest, HasValueSizeFailureFails)
{
    DeclareNullableFields(true);
    m_hasValueValue.size = sizeof(uint8_t);
    m_hasValueValue.bytes = {1};
    m_hasValueValue.getSizeResult = E_FAIL;

    ToRelease<ICorDebugValue> trValue;
    bool hasValue = true;
    EXPECT_EQ(EvalValueHelpers::GetNullableValue(m_nullableValue.AsValue(), &trValue, hasValue), E_FAIL);
    EXPECT_FALSE(hasValue);
    EXPECT_EQ(trValue.GetPtr(), nullptr);
    EXPECT_EQ(m_hasValueValue.getSizeCalls, 1U);
    EXPECT_EQ(m_hasValueValue.getValueCalls, 0U);
}

// A failed value read of the `hasValue` field fails the call.
TEST_F(EvalValueHelpersLayerTest, HasValueReadFailureFails)
{
    DeclareNullableFields(true);
    m_hasValueValue.size = sizeof(uint8_t);
    m_hasValueValue.bytes = {1};
    m_hasValueValue.getValueResult = E_FAIL;

    ToRelease<ICorDebugValue> trValue;
    bool hasValue = true;
    EXPECT_EQ(EvalValueHelpers::GetNullableValue(m_nullableValue.AsValue(), &trValue, hasValue), E_FAIL);
    EXPECT_FALSE(hasValue);
    EXPECT_EQ(trValue.GetPtr(), nullptr);
    EXPECT_EQ(m_hasValueValue.getSizeCalls, 1U);
    EXPECT_EQ(m_hasValueValue.getValueCalls, 1U);
}

// A `hasValue` field that is not a generic value fails the call, and the inner value that was read before the
// failure is released.
TEST_F(EvalValueHelpersLayerTest, HasValueFieldWithoutGenericValueFails)
{
    const NullableFieldDefs fieldDefs = DeclareNullableFields(true);
    m_nullableValue.fieldValues.at(std::make_pair(m_nullableTypeDef, fieldDefs.hasValueFieldDef)) =
        m_innerValue.AsValue();

    ToRelease<ICorDebugValue> trValue;
    bool hasValue = true;
    EXPECT_EQ(EvalValueHelpers::GetNullableValue(m_nullableValue.AsValue(), &trValue, hasValue), E_NOINTERFACE);
    EXPECT_FALSE(hasValue);
    EXPECT_EQ(trValue.GetPtr(), nullptr);
    EXPECT_EQ(m_hasValueValue.m_refCount, 1U);
    EXPECT_EQ(m_innerValue.m_refCount, 1U);
}

// -----------------------------------------------------------------------------
// Dictionary items
// -----------------------------------------------------------------------------

// The value of the `Value` property of a dictionary item is reported, and the walk stops as soon as the property is
// found.
TEST_F(EvalValueHelpersLayerTest, DictionaryItemValueIsReported)
{
    FakeObjectValue dictionaryItem;
    FakeObjectValue itemValue;
    GetStub().members.push_back(ValueStub::FakeMember{"Key", false, nullptr, m_enumValue.AsValue()});
    GetStub().members.push_back(ValueStub::FakeMember{"Value", false, nullptr, itemValue.AsValue()});

    FakeThread thread;
    ToRelease<ICorDebugValue> trItemValue;

    ASSERT_EQ(EvalValueHelpers::GetDictionaryItemValue(&thread, dictionaryItem.AsValue(), FormatSpecifier::None,
                                                       &trItemValue),
              S_OK);
    EXPECT_EQ(trItemValue.GetPtr(), itemValue.AsValue());
    EXPECT_EQ(itemValue.m_refCount, 2U);

    // The members are walked without setter data and at the first frame level, since a dictionary item has no
    // frame of its own.
    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);
    const ValueStub::WalkMembersCall &call = GetStub().walkMembersCalls.at(0);
    EXPECT_EQ(call.pInputValue, dictionaryItem.AsValue());
    EXPECT_EQ(call.pThread, static_cast<ICorDebugThread *>(&thread));
    EXPECT_EQ(call.frameLevel, FrameLevel{0});
    EXPECT_FALSE(call.provideSetterData);
    EXPECT_EQ(call.specifier, FormatSpecifier::None);

    // The members after the `Value` property are not offered, since the walk stops at the property.
    EXPECT_EQ(call.callbackCalls, 2U);
    EXPECT_EQ(call.getValueCalls, 1U);
}

// The first `Value` member of a walk is the value of the dictionary item, so the walk stops at it.
TEST_F(EvalValueHelpersLayerTest, FirstValueMemberIsReported)
{
    FakeObjectValue dictionaryItem;
    FakeObjectValue firstItemValue;
    FakeObjectValue secondItemValue;
    GetStub().members.push_back(ValueStub::FakeMember{"Value", false, nullptr, firstItemValue.AsValue()});
    GetStub().members.push_back(ValueStub::FakeMember{"Value", false, nullptr, secondItemValue.AsValue()});

    ToRelease<ICorDebugValue> trItemValue;

    ASSERT_EQ(EvalValueHelpers::GetDictionaryItemValue(nullptr, dictionaryItem.AsValue(), FormatSpecifier::None,
                                                       &trItemValue),
              S_OK);
    EXPECT_EQ(trItemValue.GetPtr(), firstItemValue.AsValue());
    EXPECT_EQ(secondItemValue.m_refCount, 1U);

    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);
    EXPECT_EQ(GetStub().walkMembersCalls.at(0).callbackCalls, 1U);
    EXPECT_EQ(GetStub().walkMembersCalls.at(0).getValueCalls, 1U);
}

// A static `Value` member is not the value of a dictionary item, so the instance member that follows it is
// reported.
TEST_F(EvalValueHelpersLayerTest, StaticValueMemberIsSkipped)
{
    FakeObjectValue dictionaryItem;
    FakeObjectValue staticValue;
    FakeObjectValue itemValue;
    GetStub().members.push_back(ValueStub::FakeMember{"Value", true, nullptr, staticValue.AsValue()});
    GetStub().members.push_back(ValueStub::FakeMember{"Value", false, nullptr, itemValue.AsValue()});

    ToRelease<ICorDebugValue> trItemValue;

    ASSERT_EQ(EvalValueHelpers::GetDictionaryItemValue(nullptr, dictionaryItem.AsValue(), FormatSpecifier::None,
                                                       &trItemValue),
              S_OK);
    EXPECT_EQ(trItemValue.GetPtr(), itemValue.AsValue());
    EXPECT_EQ(staticValue.m_refCount, 1U);

    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);
    EXPECT_EQ(GetStub().walkMembersCalls.at(0).callbackCalls, 2U);
    EXPECT_EQ(GetStub().walkMembersCalls.at(0).getValueCalls, 1U);
}

// A dictionary item type with only a static `Value` member reports no item value.
TEST_F(EvalValueHelpersLayerTest, StaticValueMemberWithoutInstanceMemberFails)
{
    FakeObjectValue dictionaryItem;
    FakeObjectValue staticValue;
    GetStub().members.push_back(ValueStub::FakeMember{"Value", true, nullptr, staticValue.AsValue()});

    ToRelease<ICorDebugValue> trItemValue;

    EXPECT_EQ(EvalValueHelpers::GetDictionaryItemValue(nullptr, dictionaryItem.AsValue(), FormatSpecifier::None,
                                                       &trItemValue),
              E_FAIL);
    EXPECT_EQ(trItemValue.GetPtr(), nullptr);
    EXPECT_EQ(staticValue.m_refCount, 1U);

    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);
    EXPECT_EQ(GetStub().walkMembersCalls.at(0).callbackCalls, 1U);
    EXPECT_EQ(GetStub().walkMembersCalls.at(0).getValueCalls, 0U);
}

// The members are matched by the exact name of the `Value` property, so the other names, including the names that
// differ in case, are not the value of a dictionary item.
TEST_F(EvalValueHelpersLayerTest, OtherMemberNamesAreNotDictionaryItemValue)
{
    FakeObjectValue dictionaryItem;
    for (const char *pMemberName : {"value", "Value ", " Value", "Value2", "Key", "VALue"})
    {
        GetStub().members.push_back(ValueStub::FakeMember{pMemberName, false, nullptr, m_enumValue.AsValue()});
    }

    ToRelease<ICorDebugValue> trItemValue;

    EXPECT_EQ(EvalValueHelpers::GetDictionaryItemValue(nullptr, dictionaryItem.AsValue(), FormatSpecifier::None,
                                                       &trItemValue),
              E_FAIL);
    EXPECT_EQ(trItemValue.GetPtr(), nullptr);

    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);
    EXPECT_EQ(GetStub().walkMembersCalls.at(0).callbackCalls, 6U);
    EXPECT_EQ(GetStub().walkMembersCalls.at(0).getValueCalls, 0U);
}

// A `Value` member whose value the walk cannot report fails the call.
TEST_F(EvalValueHelpersLayerTest, ValueMemberWithoutValueFails)
{
    FakeObjectValue dictionaryItem;
    GetStub().members.push_back(ValueStub::FakeMember{"Value", false, nullptr, nullptr});

    ToRelease<ICorDebugValue> trItemValue;

    EXPECT_EQ(EvalValueHelpers::GetDictionaryItemValue(nullptr, dictionaryItem.AsValue(), FormatSpecifier::None,
                                                       &trItemValue),
              E_FAIL);
    EXPECT_EQ(trItemValue.GetPtr(), nullptr);

    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);
    EXPECT_EQ(GetStub().walkMembersCalls.at(0).getValueCalls, 1U);
}

// A failed value read of the `Value` member fails the call with the error of the read.
TEST_F(EvalValueHelpersLayerTest, ValueMemberReadFailureFails)
{
    FakeObjectValue dictionaryItem;
    ValueStub::FakeMember member{"Value", false, nullptr, m_enumValue.AsValue()};
    member.getValueResult = E_FAIL;
    GetStub().members.push_back(member);

    ToRelease<ICorDebugValue> trItemValue;

    EXPECT_EQ(EvalValueHelpers::GetDictionaryItemValue(nullptr, dictionaryItem.AsValue(), FormatSpecifier::None,
                                                       &trItemValue),
              E_FAIL);
    EXPECT_EQ(trItemValue.GetPtr(), nullptr);
    EXPECT_EQ(m_enumValue.m_refCount, 1U);

    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);
    EXPECT_EQ(GetStub().walkMembersCalls.at(0).getValueCalls, 1U);
}

// A failed member walk fails the call before any member is offered.
TEST_F(EvalValueHelpersLayerTest, MemberWalkFailureFails)
{
    FakeObjectValue dictionaryItem;
    GetStub().members.push_back(ValueStub::FakeMember{"Value", false, nullptr, m_enumValue.AsValue()});
    GetStub().walkMembersResult = E_FAIL;

    ToRelease<ICorDebugValue> trItemValue;

    EXPECT_EQ(EvalValueHelpers::GetDictionaryItemValue(nullptr, dictionaryItem.AsValue(), FormatSpecifier::None,
                                                       &trItemValue),
              E_FAIL);
    EXPECT_EQ(trItemValue.GetPtr(), nullptr);
    EXPECT_EQ(m_enumValue.m_refCount, 1U);

    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);
    EXPECT_EQ(GetStub().walkMembersCalls.at(0).callbackCalls, 0U);
    EXPECT_EQ(GetStub().walkMembersCalls.at(0).getValueCalls, 0U);
}

// The item output is reset to nullptr on entry, so a failed call does not report the value of an earlier call.
TEST_F(EvalValueHelpersLayerTest, DictionaryItemOutputIsResetOnFailure)
{
    FakeObjectValue dictionaryItem;
    GetStub().members.push_back(ValueStub::FakeMember{"Key", false, nullptr, m_enumValue.AsValue()});

    ICorDebugValue *pItemValue = m_enumValue.AsValue();

    EXPECT_EQ(
        EvalValueHelpers::GetDictionaryItemValue(nullptr, dictionaryItem.AsValue(), FormatSpecifier::None, &pItemValue),
        E_FAIL);
    EXPECT_EQ(pItemValue, nullptr);
    EXPECT_EQ(m_enumValue.m_refCount, 1U);
}

// A value without members reports no dictionary item value.
TEST_F(EvalValueHelpersLayerTest, ValueWithoutMembersFails)
{
    FakeObjectValue dictionaryItem;

    ToRelease<ICorDebugValue> trItemValue;

    EXPECT_EQ(EvalValueHelpers::GetDictionaryItemValue(nullptr, dictionaryItem.AsValue(), FormatSpecifier::None,
                                                       &trItemValue),
              E_FAIL);
    EXPECT_EQ(trItemValue.GetPtr(), nullptr);

    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);
    EXPECT_EQ(GetStub().walkMembersCalls.at(0).callbackCalls, 0U);
}

// The format specifier of the call is passed to the member walk, which applies it to the members that it offers.
TEST_F(EvalValueHelpersLayerTest, FormatSpecifierIsPassedToTheMemberWalk)
{
    FakeObjectValue dictionaryItem;
    constexpr FormatSpecifier testSpecifier =
        FormatSpecifier::DisplaysHiddenMembers | FormatSpecifier::DisplaysInRawMode;

    ToRelease<ICorDebugValue> trItemValue;

    EXPECT_EQ(EvalValueHelpers::GetDictionaryItemValue(nullptr, dictionaryItem.AsValue(), testSpecifier, &trItemValue),
              E_FAIL);
    ASSERT_EQ(GetStub().walkMembersCalls.size(), 1U);
    EXPECT_EQ(GetStub().walkMembersCalls.at(0).specifier, testSpecifier);
}

// -----------------------------------------------------------------------------
// Array elements
// -----------------------------------------------------------------------------

// The element at the given index of a one-dimensional array is reported, and the indexes are passed to the array
// value as they are.
TEST_F(EvalValueHelpersLayerTest, ArrayElementIsReported)
{
    FakeArrayValue arrayValue;
    arrayValue.rank = 1;
    arrayValue.pElementValue = m_enumValue.AsValue();

    std::vector<uint32_t> indexes{testElementIndex};
    ToRelease<ICorDebugValue> trElementValue;

    ASSERT_EQ(EvalValueHelpers::GetArrayElement(arrayValue.AsValue(), indexes, &trElementValue), S_OK);
    EXPECT_EQ(trElementValue.GetPtr(), m_enumValue.AsValue());
    EXPECT_EQ(indexes, std::vector<uint32_t>({testElementIndex}));
    EXPECT_EQ(arrayValue.getRankCalls, 1U);
    EXPECT_EQ(arrayValue.m_refCount, 1U);
    EXPECT_EQ(m_enumValue.m_refCount, 2U);

    ASSERT_EQ(arrayValue.getElementRequests.size(), 1U);
    EXPECT_EQ(arrayValue.getElementRequests.at(0).indexes, std::vector<uint32_t>({testElementIndex}));
}

// The element of a multidimensional array is addressed by one index per rank, in the order of the call.
TEST_F(EvalValueHelpersLayerTest, MultidimensionalArrayElementIsReported)
{
    FakeArrayValue arrayValue;
    arrayValue.rank = 3;
    arrayValue.pElementValue = m_enumValue.AsValue();

    std::vector<uint32_t> indexes{4, 0, 2};
    ToRelease<ICorDebugValue> trElementValue;

    ASSERT_EQ(EvalValueHelpers::GetArrayElement(arrayValue.AsValue(), indexes, &trElementValue), S_OK);
    EXPECT_EQ(trElementValue.GetPtr(), m_enumValue.AsValue());

    ASSERT_EQ(arrayValue.getElementRequests.size(), 1U);
    EXPECT_EQ(arrayValue.getElementRequests.at(0).indexes, indexes);
}

// An element access without indexes fails before the value is queried.
TEST_F(EvalValueHelpersLayerTest, EmptyIndexesFail)
{
    FakeArrayValue arrayValue;
    arrayValue.rank = 1;
    arrayValue.pElementValue = m_enumValue.AsValue();

    std::vector<uint32_t> indexes;
    ToRelease<ICorDebugValue> trElementValue;

    EXPECT_EQ(EvalValueHelpers::GetArrayElement(arrayValue.AsValue(), indexes, &trElementValue), E_FAIL);
    EXPECT_EQ(trElementValue.GetPtr(), nullptr);
    EXPECT_EQ(arrayValue.getRankCalls, 0U);
    EXPECT_TRUE(arrayValue.getElementRequests.empty());
    EXPECT_EQ(arrayValue.m_refCount, 1U);
}

// The element output is reset to nullptr on entry, so a failed call does not report the value of an earlier call.
TEST_F(EvalValueHelpersLayerTest, ArrayElementOutputIsResetOnFailure)
{
    FakeArrayValue arrayValue;
    arrayValue.rank = 1;
    arrayValue.pElementValue = m_enumValue.AsValue();

    // The call fails before the array value is queried, since the index list is empty.
    std::vector<uint32_t> indexes;
    ICorDebugValue *pOutputValue = m_enumValue.AsValue();

    EXPECT_EQ(EvalValueHelpers::GetArrayElement(arrayValue.AsValue(), indexes, &pOutputValue), E_FAIL);
    EXPECT_EQ(pOutputValue, nullptr);
    EXPECT_EQ(arrayValue.getRankCalls, 0U);
    EXPECT_EQ(m_enumValue.m_refCount, 1U);
}

// An index count that does not match the rank of the array fails the call without reading an element.
TEST_F(EvalValueHelpersLayerTest, IndexCountMismatchFails)
{
    FakeArrayValue arrayValue;
    arrayValue.rank = 2;
    arrayValue.pElementValue = m_enumValue.AsValue();

    // One index for an array of rank 2.
    std::vector<uint32_t> indexes{1};
    ToRelease<ICorDebugValue> trElementValue;

    EXPECT_EQ(EvalValueHelpers::GetArrayElement(arrayValue.AsValue(), indexes, &trElementValue), E_FAIL);
    EXPECT_EQ(trElementValue.GetPtr(), nullptr);
    EXPECT_EQ(arrayValue.getRankCalls, 1U);
    EXPECT_TRUE(arrayValue.getElementRequests.empty());

    // Two indexes for an array of rank 1.
    arrayValue.rank = 1;
    indexes = {1, 2};

    EXPECT_EQ(EvalValueHelpers::GetArrayElement(arrayValue.AsValue(), indexes, &trElementValue), E_FAIL);
    EXPECT_EQ(trElementValue.GetPtr(), nullptr);
    EXPECT_EQ(arrayValue.getRankCalls, 2U);
    EXPECT_TRUE(arrayValue.getElementRequests.empty());
}

// A failed rank read fails the call without reading an element.
TEST_F(EvalValueHelpersLayerTest, ArrayRankFailureFails)
{
    FakeArrayValue arrayValue;
    arrayValue.rank = 1;
    arrayValue.pElementValue = m_enumValue.AsValue();
    arrayValue.getRankResult = E_FAIL;

    std::vector<uint32_t> indexes{0};
    ToRelease<ICorDebugValue> trElementValue;

    EXPECT_EQ(EvalValueHelpers::GetArrayElement(arrayValue.AsValue(), indexes, &trElementValue), E_FAIL);
    EXPECT_EQ(trElementValue.GetPtr(), nullptr);
    EXPECT_TRUE(arrayValue.getElementRequests.empty());
    EXPECT_EQ(m_enumValue.m_refCount, 1U);
}

// A value that is not an array fails the call.
TEST_F(EvalValueHelpersLayerTest, ValueWithoutArrayInterfaceFails)
{
    std::vector<uint32_t> indexes{0};
    ToRelease<ICorDebugValue> trElementValue;

    EXPECT_EQ(EvalValueHelpers::GetArrayElement(m_enumValue.AsValue(), indexes, &trElementValue), E_NOINTERFACE);
    EXPECT_EQ(trElementValue.GetPtr(), nullptr);
    EXPECT_EQ(m_enumValue.m_refCount, 1U);
}

// An element that the debuggee cannot read fails the call.
TEST_F(EvalValueHelpersLayerTest, ArrayElementFailureFails)
{
    FakeArrayValue arrayValue;
    arrayValue.rank = 1;
    arrayValue.pElementValue = m_enumValue.AsValue();
    arrayValue.getElementResult = E_FAIL;

    std::vector<uint32_t> indexes{3};
    ToRelease<ICorDebugValue> trElementValue;

    EXPECT_EQ(EvalValueHelpers::GetArrayElement(arrayValue.AsValue(), indexes, &trElementValue), E_FAIL);
    EXPECT_EQ(trElementValue.GetPtr(), nullptr);
    ASSERT_EQ(arrayValue.getElementRequests.size(), 1U);
    EXPECT_EQ(arrayValue.getElementRequests.at(0).indexes, indexes);
    EXPECT_EQ(m_enumValue.m_refCount, 1U);
}

// An array without an element value at the index fails the call.
TEST_F(EvalValueHelpersLayerTest, ArrayElementWithoutValueFails)
{
    FakeArrayValue arrayValue;
    arrayValue.rank = 1;

    std::vector<uint32_t> indexes{3};
    ToRelease<ICorDebugValue> trElementValue;

    EXPECT_EQ(EvalValueHelpers::GetArrayElement(arrayValue.AsValue(), indexes, &trElementValue), E_FAIL);
    EXPECT_EQ(trElementValue.GetPtr(), nullptr);
    ASSERT_EQ(arrayValue.getElementRequests.size(), 1U);
    EXPECT_EQ(arrayValue.getElementRequests.at(0).indexes, indexes);
}

// -----------------------------------------------------------------------------
// Enumeration check of a type
// -----------------------------------------------------------------------------

// A value type whose base type is System.Enum is an enumeration, and the check asks the system types layer for the
// class of System.Enum.
TEST_F(EvalValueHelpersLayerTest, EnumerationValueTypeIsRecognized)
{
    EXPECT_TRUE(EvalValueHelpers::IsEnumeration(&m_enumType));
    EXPECT_EQ(GetStub().getClassRequests, std::vector<SystemTypes::SystemType>({SystemTypes::SystemType::Enum}));

    // The check releases every reference that it takes for the type graph of the debuggee.
    EXPECT_EQ(m_systemEnumClass.m_refCount, 1U);
    EXPECT_EQ(m_baseClass.m_refCount, 1U);
    EXPECT_EQ(m_module.m_refCount, 1U);
    EXPECT_EQ(m_baseType.m_refCount, 1U);
    EXPECT_EQ(m_enumType.m_refCount, 1U);
}

// The check accepts the class element type and the value type, so a class type with System.Enum as the base type is
// an enumeration as well.
TEST_F(EvalValueHelpersLayerTest, EnumerationClassTypeIsRecognized)
{
    m_enumType.elemType = ELEMENT_TYPE_CLASS;

    EXPECT_TRUE(EvalValueHelpers::IsEnumeration(&m_enumType));
    EXPECT_EQ(GetStub().getClassRequests, std::vector<SystemTypes::SystemType>({SystemTypes::SystemType::Enum}));
}

// Element types other than the class and the value type cannot have System.Enum as the base type, so the check
// rejects them without reading the class of System.Enum or the base type.
TEST_F(EvalValueHelpersLayerTest, ElementTypeWithoutBaseTypeIsRejectedWithoutClassLookup)
{
    for (const RejectedElementTypeCase &testCase : rejectedElementTypeCases)
    {
        m_enumType.elemType = testCase.elemType;
        EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType)) << testCase.pName;
    }

    EXPECT_TRUE(GetStub().getClassRequests.empty());
    EXPECT_EQ(m_baseType.m_refCount, 1U);
}

// A type whose element type the debugger cannot read is rejected without reading the class of System.Enum.
TEST_F(EvalValueHelpersLayerTest, ElementTypeReadFailureIsRejected)
{
    m_enumType.getTypeResult = E_FAIL;

    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType));
    EXPECT_TRUE(GetStub().getClassRequests.empty());
}

// A failed class lookup of System.Enum rejects the type.
TEST_F(EvalValueHelpersLayerTest, EnumClassFailureIsRejected)
{
    GetStub().getClassResult = E_FAIL;

    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType));
}

// A class lookup without a class of System.Enum rejects the type.
TEST_F(EvalValueHelpersLayerTest, EnumClassWithoutClassIsRejected)
{
    GetStub().pClass = nullptr;

    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType));
}

// The type needs a base type, so a type without a base type is not an enumeration.
TEST_F(EvalValueHelpersLayerTest, TypeWithoutBaseTypeIsRejected)
{
    m_enumType.pBase = nullptr;

    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType));
}

// A failed base type read rejects the type.
TEST_F(EvalValueHelpersLayerTest, BaseTypeFailureIsRejected)
{
    m_enumType.getBaseResult = E_FAIL;

    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType));
}

// A base type without a class rejects the type.
TEST_F(EvalValueHelpersLayerTest, BaseTypeWithoutClassIsRejected)
{
    m_baseType.pClass = nullptr;

    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType));
}

// A failed class read of the base type rejects the type.
TEST_F(EvalValueHelpersLayerTest, BaseTypeClassFailureIsRejected)
{
    m_baseType.getClassResult = E_FAIL;

    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType));
}

// A base class without a module rejects the type.
TEST_F(EvalValueHelpersLayerTest, BaseClassWithoutModuleIsRejected)
{
    m_baseClass.pModule = nullptr;

    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType));
}

// A class of System.Enum without a module rejects the type.
TEST_F(EvalValueHelpersLayerTest, EnumClassWithoutModuleIsRejected)
{
    m_systemEnumClass.pModule = nullptr;

    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType));
}

// A failed module read of either class rejects the type.
TEST_F(EvalValueHelpersLayerTest, ModuleRequestFailureIsRejected)
{
    m_baseClass.getModuleResult = E_FAIL;
    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType));

    m_baseClass.getModuleResult = S_OK;
    m_systemEnumClass.getModuleResult = E_FAIL;
    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType));
}

// A failed base address read of the module rejects the type.
TEST_F(EvalValueHelpersLayerTest, ModuleAddressFailureIsRejected)
{
    m_module.getBaseAddressResult = E_FAIL;

    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType));
}

// A failed type definition token read of either class rejects the type.
TEST_F(EvalValueHelpersLayerTest, ClassTokenFailureIsRejected)
{
    m_baseClass.getTokenResult = E_FAIL;
    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType));

    m_baseClass.getTokenResult = S_OK;
    m_systemEnumClass.getTokenResult = E_FAIL;
    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType));
}

// A base type whose class is declared by another module is not System.Enum, even when the type definition token
// matches.
TEST_F(EvalValueHelpersLayerTest, BaseTypeOfAnotherModuleIsRejected)
{
    m_baseClass.pModule = &m_otherModule;

    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType));
}

// A base type whose class has another type definition token is not System.Enum, even when the module matches.
TEST_F(EvalValueHelpersLayerTest, BaseTypeOfAnotherTypeIsRejected)
{
    m_baseClass.token = m_enumTypeDef;

    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(&m_enumType));
}

// -----------------------------------------------------------------------------
// Enumeration check of a value
// -----------------------------------------------------------------------------

// A value whose exact type is an enumeration is an enumeration, and the value and its exact type are released by the
// check.
TEST_F(EvalValueHelpersLayerTest, EnumerationValueIsRecognized)
{
    EXPECT_TRUE(EvalValueHelpers::IsEnumeration(m_enumValue.AsValue()));
    EXPECT_EQ(m_enumValue.getExactTypeCalls, 1U);
    EXPECT_EQ(GetStub().getClassRequests, std::vector<SystemTypes::SystemType>({SystemTypes::SystemType::Enum}));
    EXPECT_EQ(m_enumValue.m_refCount, 1U);
    EXPECT_EQ(m_enumType.m_refCount, 1U);
}

// A value whose exact type is not an enumeration is not an enumeration, even when the type has a base type.
TEST_F(EvalValueHelpersLayerTest, ValueOfNonEnumerationTypeIsRejected)
{
    FakeClass objectClass;
    objectClass.token = m_metaDataImport.AddTypeDef(W("System.Object"));
    objectClass.pModule = &m_module;

    // The base type of a structure is System.Object, which is not System.Enum.
    FakeType objectType;
    objectType.elemType = ELEMENT_TYPE_CLASS;
    objectType.pClass = &objectClass;

    FakeType structType;
    structType.elemType = ELEMENT_TYPE_VALUETYPE;
    structType.pBase = &objectType;

    FakeObjectValue structValue;
    structValue.pExactType = &structType;

    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(structValue.AsValue()));
    EXPECT_EQ(structValue.getExactTypeCalls, 1U);
    EXPECT_EQ(GetStub().getClassRequests, std::vector<SystemTypes::SystemType>({SystemTypes::SystemType::Enum}));
}

// A value of a primitive type is not an enumeration, and the check rejects it without reading the class of
// System.Enum.
TEST_F(EvalValueHelpersLayerTest, ValueOfPrimitiveTypeIsRejected)
{
    FakeType intType;
    intType.elemType = ELEMENT_TYPE_I4;

    FakeObjectValue intValue;
    intValue.pExactType = &intType;

    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(intValue.AsValue()));
    EXPECT_EQ(intValue.getExactTypeCalls, 1U);
    EXPECT_TRUE(GetStub().getClassRequests.empty());
}

// A null reference is not an enumeration, and the check stops at the null reference.
TEST_F(EvalValueHelpersLayerTest, NullReferenceValueIsNotEnumeration)
{
    FakeReferenceValue referenceValue;
    referenceValue.isNull = TRUE;

    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(referenceValue.AsValue()));
    EXPECT_EQ(referenceValue.isNullCalls, 1U);
    EXPECT_EQ(referenceValue.dereferenceCalls, 0U);
    EXPECT_TRUE(GetStub().getClassRequests.empty());
}

// A boxed enumeration is unboxed and checked through the exact type of the unboxed value.
TEST_F(EvalValueHelpersLayerTest, BoxedEnumerationValueIsRecognized)
{
    FakeBoxValue boxValue;
    boxValue.pObjectValue = m_enumValue.AsObjectValue();

    EXPECT_TRUE(EvalValueHelpers::IsEnumeration(boxValue.AsValue()));
    EXPECT_EQ(boxValue.getObjectCalls, 1U);
    EXPECT_EQ(m_enumValue.getExactTypeCalls, 1U);
    EXPECT_EQ(GetStub().getClassRequests, std::vector<SystemTypes::SystemType>({SystemTypes::SystemType::Enum}));
}

// A referenced enumeration is dereferenced and checked through the exact type of the value.
TEST_F(EvalValueHelpersLayerTest, ReferencedEnumerationValueIsRecognized)
{
    FakeReferenceValue referenceValue;
    referenceValue.pDereferencedValue = m_enumValue.AsValue();

    EXPECT_TRUE(EvalValueHelpers::IsEnumeration(referenceValue.AsValue()));
    EXPECT_EQ(referenceValue.dereferenceCalls, 1U);
    EXPECT_EQ(m_enumValue.getExactTypeCalls, 1U);
}

// A value that the debugger cannot dereference or unbox is not an enumeration.
TEST_F(EvalValueHelpersLayerTest, UnresolvedValueIsNotEnumeration)
{
    FakeReferenceValue referenceValue;
    referenceValue.isNullResult = E_FAIL;
    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(referenceValue.AsValue()));

    FakeBoxValue boxValue;
    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(boxValue.AsValue()));

    EXPECT_EQ(m_enumValue.getExactTypeCalls, 0U);
    EXPECT_TRUE(GetStub().getClassRequests.empty());
}

// A value without the value type interface is not an enumeration.
TEST_F(EvalValueHelpersLayerTest, ValueWithoutValue2IsNotEnumeration)
{
    m_enumValue.supportValue2 = false;

    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(m_enumValue.AsValue()));
    EXPECT_TRUE(GetStub().getClassRequests.empty());
}

// A value whose exact type the debugger cannot read is not an enumeration.
TEST_F(EvalValueHelpersLayerTest, ExactTypeFailureIsNotEnumeration)
{
    m_enumValue.getExactTypeResult = E_FAIL;
    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(m_enumValue.AsValue()));

    m_enumValue.getExactTypeResult = S_OK;
    m_enumValue.pExactType = nullptr;
    EXPECT_FALSE(EvalValueHelpers::IsEnumeration(m_enumValue.AsValue()));

    EXPECT_EQ(m_enumValue.getExactTypeCalls, 2U);
    EXPECT_TRUE(GetStub().getClassRequests.empty());
}

} // unnamed namespace
