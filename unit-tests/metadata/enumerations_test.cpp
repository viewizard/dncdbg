// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Metadata enumeration drivers of the metadata layer (src/metadata/enumerations.h).
//
// The drivers walk the tokens of a metadata enumeration in batches: every call of the metadata API fills a batch
// of a fixed size, and the enumeration ends when a call returns no tokens. The callback of a driver receives every
// token of the enumeration until it fails or returns S_CAN_EXIT. The metadata is served by
// MetadataTestUtil::FakeMetaDataImport and MetadataTestUtil::FakeMetaDataImport2, which enumerate the tokens that
// a test adds in token order, the same way as the tables of a real module.

#include "metadata/enumerations.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <cstddef>
#include <gtest/gtest.h>
#include <vector>

namespace
{

using DNCDbg::S_CAN_EXIT;
using DNCDbg::MetadataEnumerations::enumBatchSize;
using DNCDbg::MetadataEnumerations::enumSmallBatchSize;
using DNCDbg::MetadataEnumerations::ForEachField;
using DNCDbg::MetadataEnumerations::ForEachGenericParam;
using DNCDbg::MetadataEnumerations::ForEachInterfaceImpl;
using DNCDbg::MetadataEnumerations::ForEachMethod;
using DNCDbg::MetadataEnumerations::ForEachMethodWithName;
using DNCDbg::MetadataEnumerations::ForEachProperty;
using DNCDbg::MetadataEnumerations::ForEachTypeDef;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeMetaDataImport2;

// -----------------------------------------------------------------------------
// Helpers
// -----------------------------------------------------------------------------

// Adds `count` type definitions to `metadataImport` and returns their tokens.
std::vector<mdTypeDef> AddTypeDefs(FakeMetaDataImport &metadataImport, size_t count)
{
    std::vector<mdTypeDef> typeDefs;
    typeDefs.reserve(count);
    for (size_t i = 0; i < count; ++i)
    {
        typeDefs.push_back(metadataImport.AddTypeDef(W("Ns.Type")));
    }
    return typeDefs;
}

// Adds `count` methods named "MoveNext" to the type definition with token `typeDef` and returns their tokens.
std::vector<mdMethodDef> AddMoveNextMethods(FakeMetaDataImport &metadataImport, mdTypeDef typeDef, size_t count)
{
    std::vector<mdMethodDef> methods;
    methods.reserve(count);
    for (size_t i = 0; i < count; ++i)
    {
        methods.push_back(metadataImport.AddMethodDef(typeDef, W("MoveNext")));
    }
    return methods;
}

// Adds `count` implementations of the interface type `interfaceType` to the type definition with token `typeDef`
// and returns their tokens.
std::vector<mdInterfaceImpl> AddInterfaceImpls(FakeMetaDataImport &metadataImport, mdTypeDef typeDef,
                                               mdToken interfaceType, size_t count)
{
    std::vector<mdInterfaceImpl> interfaceImpls;
    interfaceImpls.reserve(count);
    for (size_t i = 0; i < count; ++i)
    {
        interfaceImpls.push_back(metadataImport.AddInterfaceImpl(typeDef, interfaceType));
    }
    return interfaceImpls;
}

// Adds `count` generic parameters to the token `owner` and returns their tokens.
std::vector<mdGenericParam> AddGenericParams(FakeMetaDataImport2 &metadataImport, mdToken owner, size_t count)
{
    std::vector<mdGenericParam> genericParams;
    genericParams.reserve(count);
    for (size_t i = 0; i < count; ++i)
    {
        genericParams.push_back(metadataImport.AddGenericParam(owner, W("T")));
    }
    return genericParams;
}

// Checks the batch sizes requested by the enumeration of `itemCount` items: every call asks for a full batch of
// `batchSize` items, including the call that reports the end of the enumeration.
void ExpectEnumBatchSizes(size_t itemCount, ULONG batchSize, const std::vector<ULONG> &requestedBatchSizes)
{
    const size_t expectedCalls = (itemCount + batchSize - 1) / batchSize + 1;
    const std::vector<ULONG> expectedBatchSizes(expectedCalls, batchSize);
    EXPECT_EQ(requestedBatchSizes, expectedBatchSizes);
}

// -----------------------------------------------------------------------------
// ForEachTypeDef()
// -----------------------------------------------------------------------------

TEST(ForEachTypeDefTest, EnumeratesTypeDefinitionsInTokenOrder)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef first = metadataImport.AddTypeDef(W("Ns.First"));
    const mdTypeDef second = metadataImport.AddTypeDef(W("Ns.Second"));
    const mdTypeDef third = metadataImport.AddTypeDef(W("Ns.Third"));

    std::vector<mdTypeDef> visited;
    const HRESULT hr = ForEachTypeDef(&metadataImport, [&](mdTypeDef typeDef) -> HRESULT
    {
        visited.push_back(typeDef);
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    const std::vector<mdTypeDef> expected{first, second, third};
    EXPECT_EQ(visited, expected);
    ExpectEnumBatchSizes(expected.size(), enumBatchSize, metadataImport.requestedEnumBatchSizes);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

TEST(ForEachTypeDefTest, SucceedsWithoutTypeDefinitions)
{
    FakeMetaDataImport metadataImport;

    bool called = false;
    const HRESULT hr = ForEachTypeDef(&metadataImport, [&](mdTypeDef /*typeDef*/) -> HRESULT
    {
        called = true;
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    EXPECT_FALSE(called);
    // The driver requests a batch even when the module has no type definitions, and the metadata API reports the
    // end of the empty enumeration on that call.
    ExpectEnumBatchSizes(0, enumBatchSize, metadataImport.requestedEnumBatchSizes);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

TEST(ForEachTypeDefTest, ReadsTypeDefinitionsAcrossBatches)
{
    FakeMetaDataImport metadataImport;
    const std::vector<mdTypeDef> typeDefs = AddTypeDefs(metadataImport, enumBatchSize * 2 + 1);

    std::vector<mdTypeDef> visited;
    const HRESULT hr = ForEachTypeDef(&metadataImport, [&](mdTypeDef typeDef) -> HRESULT
    {
        visited.push_back(typeDef);
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    EXPECT_EQ(visited, typeDefs);
    ExpectEnumBatchSizes(typeDefs.size(), enumBatchSize, metadataImport.requestedEnumBatchSizes);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

TEST(ForEachTypeDefTest, EnumeratesExactBatchOfTypeDefinitions)
{
    // The number of type definitions is a multiple of the batch size, so the metadata API reports the end of the
    // enumeration right after a full batch.
    FakeMetaDataImport metadataImport;
    const std::vector<mdTypeDef> typeDefs = AddTypeDefs(metadataImport, enumBatchSize);

    std::vector<mdTypeDef> visited;
    const HRESULT hr = ForEachTypeDef(&metadataImport, [&](mdTypeDef typeDef) -> HRESULT
    {
        visited.push_back(typeDef);
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    EXPECT_EQ(visited, typeDefs);
    ExpectEnumBatchSizes(typeDefs.size(), enumBatchSize, metadataImport.requestedEnumBatchSizes);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

TEST(ForEachTypeDefTest, ContinuesWhenCallbackReturnsSuccessCode)
{
    // A callback that returns a success code other than S_OK does not stop the enumeration, and the driver reports
    // success for the whole enumeration.
    FakeMetaDataImport metadataImport;
    const std::vector<mdTypeDef> typeDefs = AddTypeDefs(metadataImport, 3);

    std::vector<mdTypeDef> visited;
    const HRESULT hr = ForEachTypeDef(&metadataImport, [&](mdTypeDef typeDef) -> HRESULT
    {
        visited.push_back(typeDef);
        return S_FALSE;
    });

    EXPECT_EQ(hr, S_OK);
    EXPECT_EQ(visited, typeDefs);
}

TEST(ForEachTypeDefTest, StopsWhenCallbackReturnsCanExit)
{
    FakeMetaDataImport metadataImport;
    const std::vector<mdTypeDef> typeDefs = AddTypeDefs(metadataImport, 3);

    std::vector<mdTypeDef> visited;
    const HRESULT hr = ForEachTypeDef(&metadataImport, [&](mdTypeDef typeDef) -> HRESULT
    {
        visited.push_back(typeDef);
        return S_CAN_EXIT;
    });

    // The driver reports S_CAN_EXIT to the caller and stops at the token that made the callback exit the
    // enumeration.
    EXPECT_EQ(hr, S_CAN_EXIT);
    const std::vector<mdTypeDef> expected{typeDefs.front()};
    EXPECT_EQ(visited, expected);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

TEST(ForEachTypeDefTest, StopsWhenCallbackReturnsCanExitInLaterBatch)
{
    // The first batch is processed completely and the callback stops the enumeration at the only token of the
    // second batch.
    FakeMetaDataImport metadataImport;
    const std::vector<mdTypeDef> typeDefs = AddTypeDefs(metadataImport, enumBatchSize + 1);
    const mdTypeDef stopTypeDef = typeDefs.back();

    std::vector<mdTypeDef> visited;
    const HRESULT hr = ForEachTypeDef(&metadataImport, [&](mdTypeDef typeDef) -> HRESULT
    {
        visited.push_back(typeDef);
        return typeDef == stopTypeDef ? S_CAN_EXIT : S_OK;
    });

    EXPECT_EQ(hr, S_CAN_EXIT);
    EXPECT_EQ(visited, typeDefs);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

TEST(ForEachTypeDefTest, StopsWhenCallbackFails)
{
    FakeMetaDataImport metadataImport;
    const std::vector<mdTypeDef> typeDefs = AddTypeDefs(metadataImport, 3);

    std::vector<mdTypeDef> visited;
    const HRESULT hr = ForEachTypeDef(&metadataImport, [&](mdTypeDef typeDef) -> HRESULT
    {
        visited.push_back(typeDef);
        return E_FAIL;
    });

    EXPECT_EQ(hr, E_FAIL);
    const std::vector<mdTypeDef> expected{typeDefs.front()};
    EXPECT_EQ(visited, expected);
    // The enumeration is closed as well when the callback stops it with a failure.
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

TEST(ForEachTypeDefTest, FailsWhenEnumerationFails)
{
    FakeMetaDataImport metadataImport;
    AddTypeDefs(metadataImport, 3);
    metadataImport.enumTypeDefsResult = E_FAIL;

    bool called = false;
    const HRESULT hr = ForEachTypeDef(&metadataImport, [&](mdTypeDef /*typeDef*/) -> HRESULT
    {
        called = true;
        return S_OK;
    });

    EXPECT_EQ(hr, E_FAIL);
    EXPECT_FALSE(called);
}

TEST(ForEachTypeDefTest, FailsWhenEnumerationFailsAfterFirstBatch)
{
    // The callback makes the enumeration fail on the next call, after the first batch was read: the driver returns
    // the failure and closes the enumeration that the first batch opened.
    FakeMetaDataImport metadataImport;
    const std::vector<mdTypeDef> typeDefs = AddTypeDefs(metadataImport, 3);

    std::vector<mdTypeDef> visited;
    const HRESULT hr = ForEachTypeDef(&metadataImport, [&](mdTypeDef typeDef) -> HRESULT
    {
        visited.push_back(typeDef);
        metadataImport.enumTypeDefsResult = E_FAIL;
        return S_OK;
    });

    EXPECT_EQ(hr, E_FAIL);
    EXPECT_EQ(visited, typeDefs);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

// -----------------------------------------------------------------------------
// ForEachMethod()
// -----------------------------------------------------------------------------

TEST(ForEachMethodTest, EnumeratesMethodsOfTheType)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdTypeDef otherTypeDef = metadataImport.AddTypeDef(W("Ns.OtherType"));
    const mdMethodDef first = metadataImport.AddMethodDef(typeDef, W("First"));
    const mdMethodDef second = metadataImport.AddMethodDef(typeDef, W("Second"));
    const mdMethodDef other = metadataImport.AddMethodDef(otherTypeDef, W("Other"));

    std::vector<mdMethodDef> visited;
    const HRESULT hr = ForEachMethod(&metadataImport, typeDef, [&](mdMethodDef methodDef) -> HRESULT
    {
        visited.push_back(methodDef);
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    const std::vector<mdMethodDef> expected{first, second};
    EXPECT_EQ(visited, expected);
    ExpectEnumBatchSizes(expected.size(), enumBatchSize, metadataImport.requestedEnumBatchSizes);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());

    // Only the methods of the requested type definition are enumerated.
    visited.clear();
    metadataImport.requestedEnumBatchSizes.clear();
    const HRESULT otherHr = ForEachMethod(&metadataImport, otherTypeDef, [&](mdMethodDef methodDef) -> HRESULT
    {
        visited.push_back(methodDef);
        return S_OK;
    });

    EXPECT_EQ(otherHr, S_OK);
    const std::vector<mdMethodDef> expectedOther{other};
    EXPECT_EQ(visited, expectedOther);
    ExpectEnumBatchSizes(expectedOther.size(), enumBatchSize, metadataImport.requestedEnumBatchSizes);
}

TEST(ForEachMethodTest, SucceedsWithoutMethodsOfTheType)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdTypeDef otherTypeDef = metadataImport.AddTypeDef(W("Ns.OtherType"));
    metadataImport.AddMethodDef(otherTypeDef, W("Other"));

    bool called = false;
    const HRESULT hr = ForEachMethod(&metadataImport, typeDef, [&](mdMethodDef /*methodDef*/) -> HRESULT
    {
        called = true;
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    EXPECT_FALSE(called);
}

// -----------------------------------------------------------------------------
// ForEachMethodWithName()
// -----------------------------------------------------------------------------

TEST(ForEachMethodWithNameTest, EnumeratesMethodsWithTheName)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdTypeDef otherTypeDef = metadataImport.AddTypeDef(W("Ns.OtherType"));
    const mdMethodDef first = metadataImport.AddMethodDef(typeDef, W("MoveNext"));
    metadataImport.AddMethodDef(typeDef, W("Other"));
    const mdMethodDef second = metadataImport.AddMethodDef(typeDef, W("MoveNext"));
    metadataImport.AddMethodDef(otherTypeDef, W("MoveNext"));

    std::vector<mdMethodDef> visited;
    const HRESULT hr =
        ForEachMethodWithName(&metadataImport, W("MoveNext"), typeDef, [&](mdMethodDef methodDef) -> HRESULT
    {
        visited.push_back(methodDef);
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    const std::vector<mdMethodDef> expected{first, second};
    EXPECT_EQ(visited, expected);
    ExpectEnumBatchSizes(expected.size(), enumSmallBatchSize, metadataImport.requestedEnumBatchSizes);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

TEST(ForEachMethodWithNameTest, SucceedsWhenNoMethodHasTheName)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    metadataImport.AddMethodDef(typeDef, W("MoveNext"));

    bool called = false;
    const HRESULT hr =
        ForEachMethodWithName(&metadataImport, W(".ctor"), typeDef, [&](mdMethodDef /*methodDef*/) -> HRESULT
    {
        called = true;
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    EXPECT_FALSE(called);
}

TEST(ForEachMethodWithNameTest, ReadsMethodsAcrossBatches)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const std::vector<mdMethodDef> methods = AddMoveNextMethods(metadataImport, typeDef, enumSmallBatchSize * 2 + 1);

    std::vector<mdMethodDef> visited;
    const HRESULT hr =
        ForEachMethodWithName(&metadataImport, W("MoveNext"), typeDef, [&](mdMethodDef methodDef) -> HRESULT
    {
        visited.push_back(methodDef);
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    EXPECT_EQ(visited, methods);
    ExpectEnumBatchSizes(methods.size(), enumSmallBatchSize, metadataImport.requestedEnumBatchSizes);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

// -----------------------------------------------------------------------------
// ForEachField()
// -----------------------------------------------------------------------------

TEST(ForEachFieldTest, EnumeratesFieldsOfTheType)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdTypeDef otherTypeDef = metadataImport.AddTypeDef(W("Ns.OtherType"));
    const mdFieldDef first = metadataImport.AddFieldDef(typeDef, W("first"));
    const mdFieldDef second = metadataImport.AddFieldDef(typeDef, W("second"));
    metadataImport.AddFieldDef(otherTypeDef, W("other"));

    std::vector<mdFieldDef> visited;
    const HRESULT hr = ForEachField(&metadataImport, typeDef, [&](mdFieldDef fieldDef) -> HRESULT
    {
        visited.push_back(fieldDef);
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    const std::vector<mdFieldDef> expected{first, second};
    EXPECT_EQ(visited, expected);
    ExpectEnumBatchSizes(expected.size(), enumBatchSize, metadataImport.requestedEnumBatchSizes);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

// -----------------------------------------------------------------------------
// ForEachProperty()
// -----------------------------------------------------------------------------

TEST(ForEachPropertyTest, EnumeratesPropertiesOfTheType)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdTypeDef otherTypeDef = metadataImport.AddTypeDef(W("Ns.OtherType"));
    const mdProperty first = metadataImport.AddPropertyDef(typeDef, W("First"));
    const mdProperty second = metadataImport.AddPropertyDef(typeDef, W("Second"));
    metadataImport.AddPropertyDef(otherTypeDef, W("Other"));

    std::vector<mdProperty> visited;
    const HRESULT hr = ForEachProperty(&metadataImport, typeDef, [&](mdProperty propertyDef) -> HRESULT
    {
        visited.push_back(propertyDef);
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    const std::vector<mdProperty> expected{first, second};
    EXPECT_EQ(visited, expected);
    ExpectEnumBatchSizes(expected.size(), enumBatchSize, metadataImport.requestedEnumBatchSizes);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

// -----------------------------------------------------------------------------
// ForEachInterfaceImpl()
// -----------------------------------------------------------------------------

TEST(ForEachInterfaceImplTest, EnumeratesInterfaceImplsOfTheType)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdTypeDef otherTypeDef = metadataImport.AddTypeDef(W("Ns.OtherType"));
    const mdTypeRef disposableType = metadataImport.AddTypeRef(W("System.IDisposable"));
    const mdTypeRef enumerableType = metadataImport.AddTypeRef(W("System.Collections.IEnumerable"));
    const mdInterfaceImpl first = metadataImport.AddInterfaceImpl(typeDef, disposableType);
    const mdInterfaceImpl second = metadataImport.AddInterfaceImpl(typeDef, enumerableType);
    metadataImport.AddInterfaceImpl(otherTypeDef, disposableType);

    std::vector<mdInterfaceImpl> visited;
    const HRESULT hr = ForEachInterfaceImpl(&metadataImport, typeDef, [&](mdInterfaceImpl interfaceImpl) -> HRESULT
    {
        visited.push_back(interfaceImpl);
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    const std::vector<mdInterfaceImpl> expected{first, second};
    EXPECT_EQ(visited, expected);
    ExpectEnumBatchSizes(expected.size(), enumSmallBatchSize, metadataImport.requestedEnumBatchSizes);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

TEST(ForEachInterfaceImplTest, ReadsInterfaceImplsAcrossBatches)
{
    FakeMetaDataImport metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdTypeRef disposableType = metadataImport.AddTypeRef(W("System.IDisposable"));
    const std::vector<mdInterfaceImpl> interfaceImpls =
        AddInterfaceImpls(metadataImport, typeDef, disposableType, enumSmallBatchSize * 2 + 1);

    std::vector<mdInterfaceImpl> visited;
    const HRESULT hr = ForEachInterfaceImpl(&metadataImport, typeDef, [&](mdInterfaceImpl interfaceImpl) -> HRESULT
    {
        visited.push_back(interfaceImpl);
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    EXPECT_EQ(visited, interfaceImpls);
    ExpectEnumBatchSizes(interfaceImpls.size(), enumSmallBatchSize, metadataImport.requestedEnumBatchSizes);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

// -----------------------------------------------------------------------------
// ForEachGenericParam()
// -----------------------------------------------------------------------------

TEST(ForEachGenericParamTest, EnumeratesGenericParamsOfTheType)
{
    FakeMetaDataImport2 metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type`2"));
    const mdTypeDef otherTypeDef = metadataImport.AddTypeDef(W("Ns.OtherType`1"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Method"));
    const mdGenericParam first = metadataImport.AddGenericParam(typeDef, W("TKey"));
    const mdGenericParam second = metadataImport.AddGenericParam(typeDef, W("TValue"));
    metadataImport.AddGenericParam(otherTypeDef, W("TOther"));
    metadataImport.AddGenericParam(methodDef, W("TMethod"));

    std::vector<mdGenericParam> visited;
    const HRESULT hr = ForEachGenericParam(&metadataImport, typeDef, [&](mdGenericParam genericParam) -> HRESULT
    {
        visited.push_back(genericParam);
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    const std::vector<mdGenericParam> expected{first, second};
    EXPECT_EQ(visited, expected);
    ExpectEnumBatchSizes(expected.size(), enumSmallBatchSize, metadataImport.requestedEnumBatchSizes);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

TEST(ForEachGenericParamTest, EnumeratesGenericParamsOfTheMethod)
{
    FakeMetaDataImport2 metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type`1"));
    const mdMethodDef methodDef = metadataImport.AddMethodDef(typeDef, W("Method"));
    const mdMethodDef otherMethodDef = metadataImport.AddMethodDef(typeDef, W("OtherMethod"));
    metadataImport.AddGenericParam(typeDef, W("T"));
    const mdGenericParam first = metadataImport.AddGenericParam(methodDef, W("TFirst"));
    const mdGenericParam second = metadataImport.AddGenericParam(methodDef, W("TSecond"));
    metadataImport.AddGenericParam(otherMethodDef, W("TOther"));

    std::vector<mdGenericParam> visited;
    const HRESULT hr = ForEachGenericParam(&metadataImport, methodDef, [&](mdGenericParam genericParam) -> HRESULT
    {
        visited.push_back(genericParam);
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    const std::vector<mdGenericParam> expected{first, second};
    EXPECT_EQ(visited, expected);
    ExpectEnumBatchSizes(expected.size(), enumSmallBatchSize, metadataImport.requestedEnumBatchSizes);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

TEST(ForEachGenericParamTest, SucceedsWithoutGenericParams)
{
    FakeMetaDataImport2 metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const mdTypeDef otherTypeDef = metadataImport.AddTypeDef(W("Ns.OtherType`1"));
    metadataImport.AddGenericParam(otherTypeDef, W("T"));

    bool called = false;
    const HRESULT hr = ForEachGenericParam(&metadataImport, typeDef, [&](mdGenericParam /*genericParam*/) -> HRESULT
    {
        called = true;
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    EXPECT_FALSE(called);
}

TEST(ForEachGenericParamTest, ReadsGenericParamsAcrossBatches)
{
    FakeMetaDataImport2 metadataImport;
    const mdTypeDef typeDef = metadataImport.AddTypeDef(W("Ns.Type"));
    const std::vector<mdGenericParam> genericParams =
        AddGenericParams(metadataImport, typeDef, enumSmallBatchSize * 2 + 1);

    std::vector<mdGenericParam> visited;
    const HRESULT hr = ForEachGenericParam(&metadataImport, typeDef, [&](mdGenericParam genericParam) -> HRESULT
    {
        visited.push_back(genericParam);
        return S_OK;
    });

    EXPECT_EQ(hr, S_OK);
    EXPECT_EQ(visited, genericParams);
    ExpectEnumBatchSizes(genericParams.size(), enumSmallBatchSize, metadataImport.requestedEnumBatchSizes);
    EXPECT_TRUE(metadataImport.m_enumerations.empty());
}

} // unnamed namespace
