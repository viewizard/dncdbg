// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Just My Code setup of the metadata layer (src/metadata/jmc.cpp).
//
// DisableJMCByAttributes() turns off the JMC status of the non-user code of a module. The overload without method
// tokens walks the type definitions of the module and, for a type without the non-user code attributes, the methods
// of the type. The overload with method tokens checks only the given methods and the classes that declare them, and
// reads the class attributes once per class. A class marked as non-user code is disabled as a whole, so its methods
// are not disabled one by one. DebuggerNonUserCode and DebuggerStepThrough mark types and methods as non-user code,
// while DebuggerHidden marks methods only.
//
// The metadata is served by MetadataTestUtil::FakeMetaDataImport. The module is MetadataTestUtil::FakeModule, which
// resolves the tokens of its methods and types to MetadataTestUtil::FakeFunction and MetadataTestUtil::FakeClass.

#include "metadata/attributes.h"
#include "metadata/jmc.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <algorithm>
#include <cstddef>
#include <gtest/gtest.h>
#include <map>
#include <unordered_set>
#include <vector>

namespace
{

using DNCDbg::DebuggerAttribute;
using DNCDbg::DisableJMCByAttributes;
using DNCDbg::WSTRING;
using MetadataTestUtil::FakeClass;
using MetadataTestUtil::FakeFunction;
using MetadataTestUtil::FakeMetaDataImport;
using MetadataTestUtil::FakeModule;

// -----------------------------------------------------------------------------
// Test helpers
// -----------------------------------------------------------------------------

// Adds a type reference with the name of an attribute type and a member reference for its ".ctor" constructor to
// the metadata import, and returns the token of the constructor. The constructor token is the attribute type token
// that a custom attribute stores.
mdMemberRef AddAttributeCtor(FakeMetaDataImport &metadataImport, const WSTRING &attributeTypeName)
{
    const mdTypeRef attrTypeToken = metadataImport.AddTypeRef(attributeTypeName);
    return metadataImport.AddMemberRef(attrTypeToken, W(".ctor"));
}

// Adds the custom attribute with the type name `attributeTypeName` to the token `objectToken`. The JMC setup reads
// the attributes by name only, so the blob of the attribute is empty.
void AddAttribute(FakeMetaDataImport &metadataImport, mdToken objectToken, const WSTRING &attributeTypeName)
{
    metadataImport.AddCustomAttribute(objectToken, AddAttributeCtor(metadataImport, attributeTypeName), {});
}

// Returns the number of attribute lookups that `metadataImport` made for the token `token`.
size_t CountAttributeLookups(const FakeMetaDataImport &metadataImport, mdToken token)
{
    const std::vector<mdToken> &objects = metadataImport.requestedAttributeObjects;
    return static_cast<size_t>(std::count(objects.cbegin(), objects.cend(), token));
}

// Module of a fake debuggee with the metadata import that serves its metadata. The metadata is added to
// `metadataImport`; the objects that the module resolves by token are linked with LinkClass() and LinkFunction(),
// the same way as the debugging API resolves the tokens of a loaded module.
struct JmcTestModule
{
    JmcTestModule()
    {
        module.pMetaDataImport = &metadataImport;
    }

    // Links the type definition `typeDef` to a fake class of the module and returns the class.
    FakeClass &LinkClass(mdTypeDef typeDef)
    {
        FakeClass &typeClass = classes[typeDef];
        typeClass.pModule = &module;
        typeClass.token = typeDef;
        module.classes[typeDef] = &typeClass;
        return typeClass;
    }

    // Links the method definition `methodDef` to a fake function of the module and returns the function.
    FakeFunction &LinkFunction(mdMethodDef methodDef)
    {
        FakeFunction &function = functions[methodDef];
        function.pModule = &module;
        module.functions[methodDef] = &function;
        return function;
    }

    FakeMetaDataImport metadataImport;
    FakeModule module;

    // The classes and the functions linked to the module, keyed by the token of the type definition or the method
    // definition. The objects are stored in maps, so the pointers that the module holds stay valid when the test
    // links more objects.
    std::map<mdTypeDef, FakeClass> classes;
    std::map<mdMethodDef, FakeFunction> functions;
};

// -----------------------------------------------------------------------------
// DisableJMCByAttributes() for the whole module
// -----------------------------------------------------------------------------

TEST(DisableJMCByAttributesTest, FailsWhenModuleHasNoMetadata)
{
    JmcTestModule testModule;
    testModule.module.pMetaDataImport = nullptr;

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), E_NOINTERFACE);
    EXPECT_TRUE(testModule.module.requestedClassTokens.empty());
    EXPECT_TRUE(testModule.module.requestedFunctionTokens.empty());
}

TEST(DisableJMCByAttributesTest, SucceedsWithoutTypeDefinitions)
{
    JmcTestModule testModule;

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), S_OK);
    EXPECT_TRUE(testModule.metadataImport.requestedAttributeNames.empty());
    EXPECT_TRUE(testModule.metadataImport.m_enumerations.empty());
    EXPECT_TRUE(testModule.module.requestedClassTokens.empty());
    EXPECT_TRUE(testModule.module.requestedFunctionTokens.empty());
}

TEST(DisableJMCByAttributesTest, DisablesNothingForUserCode)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.UserCode"));
    const mdMethodDef methodDef = testModule.metadataImport.AddMethodDef(typeDef, W("Run"));
    const FakeClass &typeClass = testModule.LinkClass(typeDef);
    const FakeFunction &function = testModule.LinkFunction(methodDef);

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), S_OK);

    // The class attributes are checked first, then the attributes of the method, in the order in which the JMC setup
    // checks them.
    const std::vector<mdToken> expectedObjects{typeDef, typeDef, methodDef, methodDef, methodDef};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeObjects, expectedObjects);
    const std::vector<WSTRING> expectedNames{DebuggerAttribute::GetNonUserCode(), DebuggerAttribute::GetStepThrough(),
                                             DebuggerAttribute::GetNonUserCode(), DebuggerAttribute::GetStepThrough(),
                                             DebuggerAttribute::GetHidden()};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeNames, expectedNames);
    EXPECT_TRUE(typeClass.class2.setJMCStatusCalls.empty());
    EXPECT_TRUE(function.function2.setJMCStatusCalls.empty());
    EXPECT_TRUE(testModule.module.requestedClassTokens.empty());
    EXPECT_TRUE(testModule.module.requestedFunctionTokens.empty());
    EXPECT_TRUE(testModule.metadataImport.m_enumerations.empty());
}

TEST(DisableJMCByAttributesTest, DisablesClassWithNonUserCodeAttribute)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Generated"));
    const mdMethodDef methodDef = testModule.metadataImport.AddMethodDef(typeDef, W("Run"));
    AddAttribute(testModule.metadataImport, typeDef, DebuggerAttribute::GetNonUserCode());
    const FakeClass &typeClass = testModule.LinkClass(typeDef);
    const FakeFunction &function = testModule.LinkFunction(methodDef);

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), S_OK);

    // The attribute lookup stops at the first non-user code attribute, and the methods of the class are not examined
    // at all, because disabling the class covers them.
    const std::vector<mdToken> expectedObjects{typeDef};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeObjects, expectedObjects);
    const std::vector<BOOL> expectedCalls{FALSE};
    EXPECT_EQ(typeClass.class2.setJMCStatusCalls, expectedCalls);
    EXPECT_TRUE(function.function2.setJMCStatusCalls.empty());
    const std::vector<mdTypeDef> expectedClassTokens{typeDef};
    EXPECT_EQ(testModule.module.requestedClassTokens, expectedClassTokens);
    EXPECT_TRUE(testModule.module.requestedFunctionTokens.empty());
    EXPECT_TRUE(testModule.metadataImport.m_enumerations.empty());
}

TEST(DisableJMCByAttributesTest, DisablesClassWithStepThroughAttribute)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.StepThrough"));
    const mdMethodDef methodDef = testModule.metadataImport.AddMethodDef(typeDef, W("Run"));
    AddAttribute(testModule.metadataImport, typeDef, DebuggerAttribute::GetStepThrough());
    const FakeClass &typeClass = testModule.LinkClass(typeDef);
    const FakeFunction &function = testModule.LinkFunction(methodDef);

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), S_OK);

    const std::vector<mdToken> expectedObjects{typeDef, typeDef};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeObjects, expectedObjects);
    const std::vector<WSTRING> expectedNames{DebuggerAttribute::GetNonUserCode(), DebuggerAttribute::GetStepThrough()};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeNames, expectedNames);
    const std::vector<BOOL> expectedCalls{FALSE};
    EXPECT_EQ(typeClass.class2.setJMCStatusCalls, expectedCalls);
    EXPECT_TRUE(function.function2.setJMCStatusCalls.empty());
    EXPECT_TRUE(testModule.module.requestedFunctionTokens.empty());
}

TEST(DisableJMCByAttributesTest, ClassWithHiddenAttributeIsNotDisabled)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Hidden"));
    const mdMethodDef methodDef = testModule.metadataImport.AddMethodDef(typeDef, W("Run"));
    AddAttribute(testModule.metadataImport, typeDef, DebuggerAttribute::GetHidden());
    const FakeClass &typeClass = testModule.LinkClass(typeDef);
    const FakeFunction &function = testModule.LinkFunction(methodDef);

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), S_OK);

    // DebuggerHidden is not a class-level non-user code attribute, so the class is not disabled and the method of the
    // class is examined as usual.
    const std::vector<mdToken> expectedObjects{typeDef, typeDef, methodDef, methodDef, methodDef};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeObjects, expectedObjects);
    EXPECT_TRUE(typeClass.class2.setJMCStatusCalls.empty());
    EXPECT_TRUE(function.function2.setJMCStatusCalls.empty());
    EXPECT_TRUE(testModule.module.requestedClassTokens.empty());
    EXPECT_TRUE(testModule.module.requestedFunctionTokens.empty());
}

TEST(DisableJMCByAttributesTest, DisablesMethodWithNonUserCodeAttribute)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = testModule.metadataImport.AddMethodDef(typeDef, W("Run"));
    AddAttribute(testModule.metadataImport, methodDef, DebuggerAttribute::GetNonUserCode());
    const FakeClass &typeClass = testModule.LinkClass(typeDef);
    const FakeFunction &function = testModule.LinkFunction(methodDef);

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), S_OK);

    // The class has no non-user code attributes, so the method attributes are checked next, and the lookup of the
    // method stops at the first attribute that the method has.
    const std::vector<mdToken> expectedObjects{typeDef, typeDef, methodDef};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeObjects, expectedObjects);
    const std::vector<WSTRING> expectedNames{DebuggerAttribute::GetNonUserCode(), DebuggerAttribute::GetStepThrough(),
                                             DebuggerAttribute::GetNonUserCode()};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeNames, expectedNames);
    const std::vector<BOOL> expectedCalls{FALSE};
    EXPECT_EQ(function.function2.setJMCStatusCalls, expectedCalls);
    EXPECT_TRUE(typeClass.class2.setJMCStatusCalls.empty());
    const std::vector<mdMethodDef> expectedFunctionTokens{methodDef};
    EXPECT_EQ(testModule.module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_TRUE(testModule.module.requestedClassTokens.empty());
}

TEST(DisableJMCByAttributesTest, DisablesMethodWithStepThroughAttribute)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = testModule.metadataImport.AddMethodDef(typeDef, W("Run"));
    AddAttribute(testModule.metadataImport, methodDef, DebuggerAttribute::GetStepThrough());
    const FakeFunction &function = testModule.LinkFunction(methodDef);

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), S_OK);

    const std::vector<mdToken> expectedObjects{typeDef, typeDef, methodDef, methodDef};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeObjects, expectedObjects);
    const std::vector<BOOL> expectedCalls{FALSE};
    EXPECT_EQ(function.function2.setJMCStatusCalls, expectedCalls);
}

TEST(DisableJMCByAttributesTest, DisablesMethodWithHiddenAttribute)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = testModule.metadataImport.AddMethodDef(typeDef, W("Run"));
    AddAttribute(testModule.metadataImport, methodDef, DebuggerAttribute::GetHidden());
    const FakeFunction &function = testModule.LinkFunction(methodDef);

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), S_OK);

    const std::vector<mdToken> expectedObjects{typeDef, typeDef, methodDef, methodDef, methodDef};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeObjects, expectedObjects);
    const std::vector<WSTRING> expectedNames{DebuggerAttribute::GetNonUserCode(), DebuggerAttribute::GetStepThrough(),
                                             DebuggerAttribute::GetNonUserCode(), DebuggerAttribute::GetStepThrough(),
                                             DebuggerAttribute::GetHidden()};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeNames, expectedNames);
    const std::vector<BOOL> expectedCalls{FALSE};
    EXPECT_EQ(function.function2.setJMCStatusCalls, expectedCalls);
}

TEST(DisableJMCByAttributesTest, DisablesEveryNonUserCodeMethodOfTheType)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef firstMethod = testModule.metadataImport.AddMethodDef(typeDef, W("First"));
    const mdMethodDef secondMethod = testModule.metadataImport.AddMethodDef(typeDef, W("Second"));
    const mdMethodDef userMethod = testModule.metadataImport.AddMethodDef(typeDef, W("User"));
    AddAttribute(testModule.metadataImport, firstMethod, DebuggerAttribute::GetHidden());
    AddAttribute(testModule.metadataImport, secondMethod, DebuggerAttribute::GetStepThrough());
    const FakeFunction &firstFunction = testModule.LinkFunction(firstMethod);
    const FakeFunction &secondFunction = testModule.LinkFunction(secondMethod);
    const FakeFunction &userFunction = testModule.LinkFunction(userMethod);

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), S_OK);

    const std::vector<BOOL> expectedCalls{FALSE};
    EXPECT_EQ(firstFunction.function2.setJMCStatusCalls, expectedCalls);
    EXPECT_EQ(secondFunction.function2.setJMCStatusCalls, expectedCalls);
    EXPECT_TRUE(userFunction.function2.setJMCStatusCalls.empty());
    // The functions of the non-user code methods are requested in the order in which the methods are enumerated, and
    // the function of the user code method is not requested at all.
    const std::vector<mdMethodDef> expectedFunctionTokens{firstMethod, secondMethod};
    EXPECT_EQ(testModule.module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_TRUE(testModule.metadataImport.m_enumerations.empty());
}

TEST(DisableJMCByAttributesTest, SkipsClassThatModuleCannotResolve)
{
    JmcTestModule testModule;
    const mdTypeDef unresolvedTypeDef = testModule.metadataImport.AddTypeDef(W("Ns.Unresolved"));
    AddAttribute(testModule.metadataImport, unresolvedTypeDef, DebuggerAttribute::GetNonUserCode());
    const mdTypeDef resolvedTypeDef = testModule.metadataImport.AddTypeDef(W("Ns.Resolved"));
    AddAttribute(testModule.metadataImport, resolvedTypeDef, DebuggerAttribute::GetNonUserCode());
    const FakeClass &resolvedClass = testModule.LinkClass(resolvedTypeDef);

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), S_OK);

    // The class of the first type definition is not loaded, so its JMC status cannot be set, and the JMC setup
    // continues with the next token.
    const std::vector<mdTypeDef> expectedClassTokens{unresolvedTypeDef, resolvedTypeDef};
    EXPECT_EQ(testModule.module.requestedClassTokens, expectedClassTokens);
    const std::vector<BOOL> expectedCalls{FALSE};
    EXPECT_EQ(resolvedClass.class2.setJMCStatusCalls, expectedCalls);
}

TEST(DisableJMCByAttributesTest, SkipsClassWithoutClass2Interface)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Generated"));
    AddAttribute(testModule.metadataImport, typeDef, DebuggerAttribute::GetNonUserCode());
    FakeClass &typeClass = testModule.LinkClass(typeDef);
    typeClass.supportClass2 = false;

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), S_OK);
    const std::vector<mdTypeDef> expectedClassTokens{typeDef};
    EXPECT_EQ(testModule.module.requestedClassTokens, expectedClassTokens);
    EXPECT_TRUE(typeClass.class2.setJMCStatusCalls.empty());
}

TEST(DisableJMCByAttributesTest, SkipsFunctionThatModuleCannotResolve)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef unresolvedMethod = testModule.metadataImport.AddMethodDef(typeDef, W("Unresolved"));
    const mdMethodDef resolvedMethod = testModule.metadataImport.AddMethodDef(typeDef, W("Resolved"));
    AddAttribute(testModule.metadataImport, unresolvedMethod, DebuggerAttribute::GetNonUserCode());
    AddAttribute(testModule.metadataImport, resolvedMethod, DebuggerAttribute::GetNonUserCode());
    const FakeFunction &resolvedFunction = testModule.LinkFunction(resolvedMethod);

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), S_OK);

    // The function of the first method is not loaded, so its JMC status cannot be set, and the JMC setup continues
    // with the next token.
    const std::vector<mdMethodDef> expectedFunctionTokens{unresolvedMethod, resolvedMethod};
    EXPECT_EQ(testModule.module.requestedFunctionTokens, expectedFunctionTokens);
    const std::vector<BOOL> expectedCalls{FALSE};
    EXPECT_EQ(resolvedFunction.function2.setJMCStatusCalls, expectedCalls);
}

TEST(DisableJMCByAttributesTest, SkipsFunctionWithoutFunction2Interface)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = testModule.metadataImport.AddMethodDef(typeDef, W("Run"));
    AddAttribute(testModule.metadataImport, methodDef, DebuggerAttribute::GetNonUserCode());
    FakeFunction &function = testModule.LinkFunction(methodDef);
    function.supportFunction2 = false;

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), S_OK);
    const std::vector<mdMethodDef> expectedFunctionTokens{methodDef};
    EXPECT_EQ(testModule.module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_TRUE(function.function2.setJMCStatusCalls.empty());
}

TEST(DisableJMCByAttributesTest, ContinuesWhenSettingJMCStatusFails)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef firstMethod = testModule.metadataImport.AddMethodDef(typeDef, W("First"));
    const mdMethodDef secondMethod = testModule.metadataImport.AddMethodDef(typeDef, W("Second"));
    AddAttribute(testModule.metadataImport, firstMethod, DebuggerAttribute::GetHidden());
    AddAttribute(testModule.metadataImport, secondMethod, DebuggerAttribute::GetHidden());
    FakeFunction &firstFunction = testModule.LinkFunction(firstMethod);
    const FakeFunction &secondFunction = testModule.LinkFunction(secondMethod);
    firstFunction.function2.setJMCStatusResult = E_FAIL;

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), S_OK);

    // The JMC status of the second function is set even though the debugging API failed to set the status of the
    // first one.
    const std::vector<BOOL> expectedCalls{FALSE};
    EXPECT_EQ(firstFunction.function2.setJMCStatusCalls, expectedCalls);
    EXPECT_EQ(secondFunction.function2.setJMCStatusCalls, expectedCalls);
}

TEST(DisableJMCByAttributesTest, FailsWhenTypeDefinitionEnumerationFails)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Generated"));
    AddAttribute(testModule.metadataImport, typeDef, DebuggerAttribute::GetNonUserCode());
    const FakeClass &typeClass = testModule.LinkClass(typeDef);
    testModule.metadataImport.enumTypeDefsResult = E_FAIL;

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), E_FAIL);
    EXPECT_TRUE(typeClass.class2.setJMCStatusCalls.empty());
    EXPECT_TRUE(testModule.module.requestedClassTokens.empty());
    EXPECT_TRUE(testModule.module.requestedFunctionTokens.empty());
}

TEST(DisableJMCByAttributesTest, FailsWhenMethodEnumerationFails)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = testModule.metadataImport.AddMethodDef(typeDef, W("Run"));
    AddAttribute(testModule.metadataImport, methodDef, DebuggerAttribute::GetHidden());
    const FakeClass &typeClass = testModule.LinkClass(typeDef);
    const FakeFunction &function = testModule.LinkFunction(methodDef);
    testModule.metadataImport.enumMethodsResult = E_FAIL;

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), E_FAIL);
    EXPECT_TRUE(typeClass.class2.setJMCStatusCalls.empty());
    EXPECT_TRUE(function.function2.setJMCStatusCalls.empty());
    EXPECT_TRUE(testModule.module.requestedClassTokens.empty());
    EXPECT_TRUE(testModule.module.requestedFunctionTokens.empty());
    EXPECT_TRUE(testModule.metadataImport.m_enumerations.empty());
}

TEST(DisableJMCByAttributesTest, DisablesClassesAndMethodsInTokenOrder)
{
    JmcTestModule testModule;
    // A class marked as non-user code, a user code class with a non-user code method, and a class marked with
    // DebuggerStepThrough.
    const mdTypeDef generatedTypeDef = testModule.metadataImport.AddTypeDef(W("Ns.Generated"));
    const mdMethodDef generatedMethodDef = testModule.metadataImport.AddMethodDef(generatedTypeDef, W("Run"));
    AddAttribute(testModule.metadataImport, generatedTypeDef, DebuggerAttribute::GetNonUserCode());
    const FakeClass &generatedClass = testModule.LinkClass(generatedTypeDef);
    const FakeFunction &generatedFunction = testModule.LinkFunction(generatedMethodDef);

    const mdTypeDef userTypeDef = testModule.metadataImport.AddTypeDef(W("Ns.User"));
    const mdMethodDef userMethodDef = testModule.metadataImport.AddMethodDef(userTypeDef, W("Run"));
    const mdMethodDef hiddenMethodDef = testModule.metadataImport.AddMethodDef(userTypeDef, W("Hidden"));
    AddAttribute(testModule.metadataImport, hiddenMethodDef, DebuggerAttribute::GetHidden());
    const FakeClass &userClass = testModule.LinkClass(userTypeDef);
    const FakeFunction &userFunction = testModule.LinkFunction(userMethodDef);
    const FakeFunction &hiddenFunction = testModule.LinkFunction(hiddenMethodDef);

    const mdTypeDef stepThroughTypeDef = testModule.metadataImport.AddTypeDef(W("Ns.StepThrough"));
    AddAttribute(testModule.metadataImport, stepThroughTypeDef, DebuggerAttribute::GetStepThrough());
    const FakeClass &stepThroughClass = testModule.LinkClass(stepThroughTypeDef);

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module), S_OK);

    const std::vector<BOOL> expectedCalls{FALSE};
    EXPECT_EQ(generatedClass.class2.setJMCStatusCalls, expectedCalls);
    EXPECT_TRUE(generatedFunction.function2.setJMCStatusCalls.empty());
    EXPECT_TRUE(userClass.class2.setJMCStatusCalls.empty());
    EXPECT_TRUE(userFunction.function2.setJMCStatusCalls.empty());
    EXPECT_EQ(hiddenFunction.function2.setJMCStatusCalls, expectedCalls);
    EXPECT_EQ(stepThroughClass.class2.setJMCStatusCalls, expectedCalls);

    // The classes and the methods are disabled in the order in which their tokens were collected: the class of the
    // first type definition, the method of the second type definition and the class of the third type definition.
    const std::vector<mdTypeDef> expectedClassTokens{generatedTypeDef, stepThroughTypeDef};
    EXPECT_EQ(testModule.module.requestedClassTokens, expectedClassTokens);
    const std::vector<mdMethodDef> expectedFunctionTokens{hiddenMethodDef};
    EXPECT_EQ(testModule.module.requestedFunctionTokens, expectedFunctionTokens);
}

// -----------------------------------------------------------------------------
// DisableJMCByAttributes() for the given method tokens
// -----------------------------------------------------------------------------

TEST(DisableJMCByAttributesForMethodsTest, FailsWhenModuleHasNoMetadata)
{
    JmcTestModule testModule;
    testModule.module.pMetaDataImport = nullptr;
    const std::unordered_set<mdMethodDef> methodTokens;

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module, methodTokens), E_NOINTERFACE);
    EXPECT_TRUE(testModule.module.requestedClassTokens.empty());
    EXPECT_TRUE(testModule.module.requestedFunctionTokens.empty());
}

TEST(DisableJMCByAttributesForMethodsTest, SucceedsWithoutMethodTokens)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = testModule.metadataImport.AddMethodDef(typeDef, W("Run"));
    AddAttribute(testModule.metadataImport, methodDef, DebuggerAttribute::GetNonUserCode());
    const FakeFunction &function = testModule.LinkFunction(methodDef);
    const std::unordered_set<mdMethodDef> methodTokens;

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module, methodTokens), S_OK);
    EXPECT_TRUE(testModule.metadataImport.requestedAttributeNames.empty());
    EXPECT_TRUE(function.function2.setJMCStatusCalls.empty());
    EXPECT_TRUE(testModule.module.requestedClassTokens.empty());
    EXPECT_TRUE(testModule.module.requestedFunctionTokens.empty());
}

TEST(DisableJMCByAttributesForMethodsTest, DisablesMethodWithNonUserCodeAttribute)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = testModule.metadataImport.AddMethodDef(typeDef, W("Run"));
    AddAttribute(testModule.metadataImport, methodDef, DebuggerAttribute::GetNonUserCode());
    const FakeClass &typeClass = testModule.LinkClass(typeDef);
    const FakeFunction &function = testModule.LinkFunction(methodDef);
    const std::unordered_set<mdMethodDef> methodTokens{methodDef};

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module, methodTokens), S_OK);

    // The class attributes are checked before the method attributes, and the lookup of the method stops at the first
    // attribute that the method has.
    const std::vector<mdToken> expectedObjects{typeDef, typeDef, methodDef};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeObjects, expectedObjects);
    const std::vector<WSTRING> expectedNames{DebuggerAttribute::GetNonUserCode(), DebuggerAttribute::GetStepThrough(),
                                             DebuggerAttribute::GetNonUserCode()};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeNames, expectedNames);
    const std::vector<BOOL> expectedCalls{FALSE};
    EXPECT_EQ(function.function2.setJMCStatusCalls, expectedCalls);
    EXPECT_TRUE(typeClass.class2.setJMCStatusCalls.empty());
    const std::vector<mdMethodDef> expectedFunctionTokens{methodDef};
    EXPECT_EQ(testModule.module.requestedFunctionTokens, expectedFunctionTokens);
    EXPECT_TRUE(testModule.module.requestedClassTokens.empty());
}

TEST(DisableJMCByAttributesForMethodsTest, DisablesMethodWithStepThroughAttribute)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = testModule.metadataImport.AddMethodDef(typeDef, W("Run"));
    AddAttribute(testModule.metadataImport, methodDef, DebuggerAttribute::GetStepThrough());
    const FakeFunction &function = testModule.LinkFunction(methodDef);
    const std::unordered_set<mdMethodDef> methodTokens{methodDef};

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module, methodTokens), S_OK);

    const std::vector<mdToken> expectedObjects{typeDef, typeDef, methodDef, methodDef};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeObjects, expectedObjects);
    const std::vector<BOOL> expectedCalls{FALSE};
    EXPECT_EQ(function.function2.setJMCStatusCalls, expectedCalls);
}

TEST(DisableJMCByAttributesForMethodsTest, DisablesMethodWithHiddenAttribute)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef methodDef = testModule.metadataImport.AddMethodDef(typeDef, W("Run"));
    AddAttribute(testModule.metadataImport, methodDef, DebuggerAttribute::GetHidden());
    const FakeFunction &function = testModule.LinkFunction(methodDef);
    const std::unordered_set<mdMethodDef> methodTokens{methodDef};

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module, methodTokens), S_OK);

    const std::vector<mdToken> expectedObjects{typeDef, typeDef, methodDef, methodDef, methodDef};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeObjects, expectedObjects);
    const std::vector<WSTRING> expectedNames{DebuggerAttribute::GetNonUserCode(), DebuggerAttribute::GetStepThrough(),
                                             DebuggerAttribute::GetNonUserCode(), DebuggerAttribute::GetStepThrough(),
                                             DebuggerAttribute::GetHidden()};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeNames, expectedNames);
    const std::vector<BOOL> expectedCalls{FALSE};
    EXPECT_EQ(function.function2.setJMCStatusCalls, expectedCalls);
    EXPECT_TRUE(testModule.module.requestedClassTokens.empty());
}

TEST(DisableJMCByAttributesForMethodsTest, DisablesClassWithNonUserCodeAttributeOnce)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Generated"));
    const mdMethodDef firstMethod = testModule.metadataImport.AddMethodDef(typeDef, W("First"));
    const mdMethodDef secondMethod = testModule.metadataImport.AddMethodDef(typeDef, W("Second"));
    AddAttribute(testModule.metadataImport, typeDef, DebuggerAttribute::GetNonUserCode());
    const FakeClass &typeClass = testModule.LinkClass(typeDef);
    const FakeFunction &firstFunction = testModule.LinkFunction(firstMethod);
    const FakeFunction &secondFunction = testModule.LinkFunction(secondMethod);
    const std::unordered_set<mdMethodDef> methodTokens{firstMethod, secondMethod};

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module, methodTokens), S_OK);

    // The class attributes are read once per class, and the class is disabled once, even though the test passes two
    // methods of the class. The method attributes are not read, because disabling the class covers its methods.
    const std::vector<mdToken> expectedObjects{typeDef};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeObjects, expectedObjects);
    const std::vector<mdTypeDef> expectedClassTokens{typeDef};
    EXPECT_EQ(testModule.module.requestedClassTokens, expectedClassTokens);
    const std::vector<BOOL> expectedCalls{FALSE};
    EXPECT_EQ(typeClass.class2.setJMCStatusCalls, expectedCalls);
    EXPECT_TRUE(firstFunction.function2.setJMCStatusCalls.empty());
    EXPECT_TRUE(secondFunction.function2.setJMCStatusCalls.empty());
    EXPECT_TRUE(testModule.module.requestedFunctionTokens.empty());
}

TEST(DisableJMCByAttributesForMethodsTest, ReadsClassAttributesOncePerClass)
{
    JmcTestModule testModule;
    const mdTypeDef firstTypeDef = testModule.metadataImport.AddTypeDef(W("Ns.First"));
    const mdTypeDef secondTypeDef = testModule.metadataImport.AddTypeDef(W("Ns.Second"));
    const mdMethodDef firstMethod = testModule.metadataImport.AddMethodDef(firstTypeDef, W("First"));
    const mdMethodDef secondMethod = testModule.metadataImport.AddMethodDef(firstTypeDef, W("Second"));
    const mdMethodDef otherMethod = testModule.metadataImport.AddMethodDef(secondTypeDef, W("Other"));
    const std::unordered_set<mdMethodDef> methodTokens{firstMethod, secondMethod, otherMethod};

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module, methodTokens), S_OK);

    // Each class is read once: the two methods of the first class share the cached result of the class lookup.
    EXPECT_EQ(CountAttributeLookups(testModule.metadataImport, firstTypeDef), 2U);
    EXPECT_EQ(CountAttributeLookups(testModule.metadataImport, secondTypeDef), 2U);
    EXPECT_EQ(CountAttributeLookups(testModule.metadataImport, firstMethod), 3U);
    EXPECT_EQ(CountAttributeLookups(testModule.metadataImport, secondMethod), 3U);
    EXPECT_EQ(CountAttributeLookups(testModule.metadataImport, otherMethod), 3U);
    EXPECT_TRUE(testModule.module.requestedClassTokens.empty());
    EXPECT_TRUE(testModule.module.requestedFunctionTokens.empty());
}

TEST(DisableJMCByAttributesForMethodsTest, DisablesOnlyTheGivenMethods)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Type"));
    const mdMethodDef givenMethod = testModule.metadataImport.AddMethodDef(typeDef, W("Given"));
    const mdMethodDef otherMethod = testModule.metadataImport.AddMethodDef(typeDef, W("Other"));
    AddAttribute(testModule.metadataImport, givenMethod, DebuggerAttribute::GetStepThrough());
    AddAttribute(testModule.metadataImport, otherMethod, DebuggerAttribute::GetStepThrough());
    const FakeFunction &givenFunction = testModule.LinkFunction(givenMethod);
    const FakeFunction &otherFunction = testModule.LinkFunction(otherMethod);
    const std::unordered_set<mdMethodDef> methodTokens{givenMethod};

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module, methodTokens), S_OK);

    const std::vector<BOOL> expectedCalls{FALSE};
    EXPECT_EQ(givenFunction.function2.setJMCStatusCalls, expectedCalls);
    EXPECT_TRUE(otherFunction.function2.setJMCStatusCalls.empty());
    const std::vector<mdMethodDef> expectedFunctionTokens{givenMethod};
    EXPECT_EQ(testModule.module.requestedFunctionTokens, expectedFunctionTokens);
    // The attributes of the method that is not in the set are not read.
    const std::vector<mdToken> expectedObjects{typeDef, typeDef, givenMethod, givenMethod};
    EXPECT_EQ(testModule.metadataImport.requestedAttributeObjects, expectedObjects);
}

TEST(DisableJMCByAttributesForMethodsTest, SkipsClassThatModuleCannotResolve)
{
    JmcTestModule testModule;
    const mdTypeDef typeDef = testModule.metadataImport.AddTypeDef(W("Ns.Generated"));
    const mdMethodDef methodDef = testModule.metadataImport.AddMethodDef(typeDef, W("Run"));
    AddAttribute(testModule.metadataImport, typeDef, DebuggerAttribute::GetNonUserCode());
    const FakeFunction &function = testModule.LinkFunction(methodDef);
    const std::unordered_set<mdMethodDef> methodTokens{methodDef};

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module, methodTokens), S_OK);

    // The class of the method is not loaded, so its JMC status cannot be set, and the function of the method is not
    // touched either, because disabling the class was expected to cover the method.
    const std::vector<mdTypeDef> expectedClassTokens{typeDef};
    EXPECT_EQ(testModule.module.requestedClassTokens, expectedClassTokens);
    EXPECT_TRUE(function.function2.setJMCStatusCalls.empty());
    EXPECT_TRUE(testModule.module.requestedFunctionTokens.empty());
}

TEST(DisableJMCByAttributesForMethodsTest, FailsForUnknownMethodToken)
{
    JmcTestModule testModule;
    const mdMethodDef unknownMethod = TokenFromRid(1U, mdtMethodDef);
    const std::unordered_set<mdMethodDef> methodTokens{unknownMethod};

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module, methodTokens), E_INVALIDARG);
    EXPECT_TRUE(testModule.metadataImport.requestedAttributeNames.empty());
    EXPECT_TRUE(testModule.module.requestedClassTokens.empty());
    EXPECT_TRUE(testModule.module.requestedFunctionTokens.empty());
}

TEST(DisableJMCByAttributesForMethodsTest, DisablesClassesAndMethodsOfTheGivenMethods)
{
    JmcTestModule testModule;
    const mdTypeDef generatedTypeDef = testModule.metadataImport.AddTypeDef(W("Ns.Generated"));
    const mdMethodDef generatedMethodDef = testModule.metadataImport.AddMethodDef(generatedTypeDef, W("Run"));
    AddAttribute(testModule.metadataImport, generatedTypeDef, DebuggerAttribute::GetStepThrough());
    const FakeClass &generatedClass = testModule.LinkClass(generatedTypeDef);
    const FakeFunction &generatedFunction = testModule.LinkFunction(generatedMethodDef);

    const mdTypeDef userTypeDef = testModule.metadataImport.AddTypeDef(W("Ns.User"));
    const mdMethodDef hiddenMethodDef = testModule.metadataImport.AddMethodDef(userTypeDef, W("Hidden"));
    AddAttribute(testModule.metadataImport, hiddenMethodDef, DebuggerAttribute::GetHidden());
    const FakeClass &userClass = testModule.LinkClass(userTypeDef);
    const FakeFunction &hiddenFunction = testModule.LinkFunction(hiddenMethodDef);

    const std::unordered_set<mdMethodDef> methodTokens{generatedMethodDef, hiddenMethodDef};

    EXPECT_EQ(DisableJMCByAttributes(&testModule.module, methodTokens), S_OK);

    const std::vector<BOOL> expectedCalls{FALSE};
    EXPECT_EQ(generatedClass.class2.setJMCStatusCalls, expectedCalls);
    EXPECT_TRUE(generatedFunction.function2.setJMCStatusCalls.empty());
    EXPECT_TRUE(userClass.class2.setJMCStatusCalls.empty());
    EXPECT_EQ(hiddenFunction.function2.setJMCStatusCalls, expectedCalls);
    // Each object is resolved by its own token, so the disabled objects do not depend on the iteration order of the
    // method token set.
    const std::vector<mdTypeDef> expectedClassTokens{generatedTypeDef};
    EXPECT_EQ(testModule.module.requestedClassTokens, expectedClassTokens);
    const std::vector<mdMethodDef> expectedFunctionTokens{hiddenMethodDef};
    EXPECT_EQ(testModule.module.requestedFunctionTokens, expectedFunctionTokens);
}

} // unnamed namespace
