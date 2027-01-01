// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Element access handler (src/debugger/evaluation/stackmachine/handler_elementaccess.cpp): the element access
// (`a[i]`) and the element binding (`a?[i]`) of the expression evaluation.
//
// The stack machine evaluates an expression by keeping the operands on the evaluation stack and letting the handler of
// every syntax kind consume them. The element access handler takes the index values and the object value from the
// stack. For an array, it reads the element at the converted indexes; for a string or an object, it walks the
// indexers and calls the getter whose signature matches the index values. It stores the result in the object stack
// entry. The element binding is the same operation for a conditional access (`a?[i]`): the only difference is the null
// object, which short-circuits the rest of the expression for the binding and fails the access for the element access.
//
// The layers that the handler calls are replaced by the doubles of handler_elementaccess_test_stub.cpp (see
// handler_elementaccess_test_util.h), and the values, the exact types and the functions of the debuggee are served by
// the doubles of handler_elementaccess_test_util.h and unit-tests/metadata/helpers_test_util.h. The tests check which
// layers the handler called, with which arguments and in which order, what the object stack entry holds after the
// access, and which references to the values of the debuggee the handler released.
//
// The tests cover the index values of an array access, the elements of a one-dimensional and of a multidimensional
// array, the indexers of a string, of a class and of a value type, the signature matching of the indexer, the null
// object of both entry points, the short-circuit of an already prevented binding, and the failures of every layer that
// the handler calls.

#include "debugger/evaluation/stackmachine/handler_elementaccess.h"
#include "unit-tests/debugger/evaluation/stackmachine/handler_elementaccess_test_util.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include <array>
#include <cstdint>
#include <gtest/gtest.h>
#include <list>
#include <string>
#include <vector>

namespace
{

namespace EvalStackMachine = DNCDbg::EvalStackMachine;
namespace Parser = DNCDbg::Parser;

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::SigElementType;
using DNCDbg::EvalStackMachine::EvalData;
using DNCDbg::EvalStackMachine::EvalStackEntry;

using ElementAccessTestUtil::ElementAccessStub;
using ElementAccessTestUtil::FakeValue;
using ElementAccessTestUtil::GetStub;

using MetadataTestUtil::FakeFunction;
using MetadataTestUtil::FakeThread;
using MetadataTestUtil::FakeType;

// The array indexes that the index values of the tests convert to. The numbers are neither zero nor one, so a test
// tells an array index apart from the number of indexes and from the other array indexes.
constexpr uint32_t testIndex1 = 7U;
constexpr uint32_t testIndex2 = 11U;
constexpr uint32_t testIndex3 = 13U;

// An element type of the object of an element access, and the name of the element type for the failure messages of the
// tests.
struct ElementTypeCase
{
    CorElementType elemType;
    const char *pName;
};

// The element types that the handler rejects, since an object of such a type is neither an array nor a type that has
// indexers.
constexpr std::array rejectedTypeCases{
    ElementTypeCase{ELEMENT_TYPE_BOOLEAN, "ELEMENT_TYPE_BOOLEAN"},
    ElementTypeCase{ELEMENT_TYPE_I4, "ELEMENT_TYPE_I4"},
    ElementTypeCase{ELEMENT_TYPE_OBJECT, "ELEMENT_TYPE_OBJECT"},
};

// The element types of the objects that the handler indexes through the indexer of the type.
constexpr std::array indexerTypeCases{
    ElementTypeCase{ELEMENT_TYPE_STRING, "ELEMENT_TYPE_STRING"},
    ElementTypeCase{ELEMENT_TYPE_CLASS, "ELEMENT_TYPE_CLASS"},
    ElementTypeCase{ELEMENT_TYPE_VALUETYPE, "ELEMENT_TYPE_VALUETYPE"},
};

// The fixture of the element access handler tests. The fixture wires the values of the debuggee and the evaluation
// data into the handler, keeps the output of the evaluation, and prepares the evaluation stack the way the stack
// machine keeps the operands of an expression.
class ElementAccessHandlerTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        ResetState();
        m_ed.pThread = &m_thread;
        m_ed.frameLevel = FrameLevel(1);
        m_ed.specifier = FormatSpecifier::HexadecimalInteger;
    }

    void TearDown() override
    {
        GetStub() = ElementAccessStub{};
    }

    // Resets the stub state and the values of the debuggee, so a test with several cases starts every case from the
    // same state.
    void ResetState()
    {
        GetStub() = ElementAccessStub{};
        m_output.clear();
        m_objectValue = FakeValue{};
        m_realValue = FakeValue{};
        m_elementValue = FakeValue{};
        m_callResultValue = FakeValue{};
        m_previousValue = FakeValue{};
        m_indexValue1 = FakeValue{};
        m_indexValue2 = FakeValue{};
        m_indexValue3 = FakeValue{};
        m_indexArgValue1 = FakeValue{};
        m_indexArgValue2 = FakeValue{};
    }

    // Pushes the identifiers onto the evaluation stack the way the identifier name handler does. The stack machine
    // pushes the operands of an expression in the source order, so the front stack entry holds the last identifier.
    static void PushIdentifiers(std::list<EvalStackEntry> &evalStack, const std::vector<std::string> &identifiers)
    {
        for (const std::string &identifier : identifiers)
        {
            EvalStackEntry &entry = evalStack.emplace_front();
            entry.identifiers.emplace_back(identifier);
            entry.editable = true;
        }
    }

    // Calls ElementAccessExpression() for the element access of the expression.
    [[nodiscard]] HRESULT Access(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return EvalStackMachine::ElementAccessExpression(opcode, evalStack, m_output, m_ed);
    }

    // Calls ElementBindingExpression() for the element binding of a conditional access.
    [[nodiscard]] HRESULT Binding(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack)
    {
        return EvalStackMachine::ElementBindingExpression(opcode, evalStack, m_output, m_ed);
    }

    // Configures the value and the setter function that the stack entry with the identifier reports.
    void SetEntryValue(const std::string &identifier, ICorDebugValue *pValue,
                       ICorDebugFunction *pSetterFunction = nullptr)
    {
        GetStub().frontValues[identifier] = ElementAccessStub::FrontValue{pValue, pSetterFunction, S_OK};
    }

    // Configures the object value and the real (dereferenced and unboxed) value of the object with the given element
    // type and the exact types of both values.
    void SetObjectValue(CorElementType elemType)
    {
        m_objectValue.elemType = elemType;
        m_objectValue.pExactType = &m_objectType;
        m_realValue.elemType = elemType;
        m_realValue.pExactType = &m_realType;
        GetStub().dereferences[&m_objectValue] = ElementAccessStub::Dereference{&m_realValue, FALSE, S_OK};
    }

    // Configures the element access of a string value `s[i]` with one index value of the int type, which reaches the
    // indexer of the string: the index value is dereferenced to the argument value whose argument data matches the
    // int argument of the getter, and the matching indexer call reports the configured result.
    void SetStringIndexer()
    {
        ElementAccessStub &stub = GetStub();
        SetEntryValue("s", m_objectValue.AsValue(), &m_setterFunction);
        SetEntryValue("i", m_indexValue1.AsValue());
        SetObjectValue(ELEMENT_TYPE_STRING);
        stub.dereferences[&m_indexValue1] = ElementAccessStub::Dereference{&m_indexArgValue1, FALSE, S_OK};
        stub.argData[&m_indexArgValue1] = ElementAccessStub::ArgData{"", ELEMENT_TYPE_I4, S_OK};
        stub.indexers = {ElementAccessStub::Indexer{{SigElementType(ELEMENT_TYPE_I4, "")}, &m_indexerFunction, S_OK}};
        stub.pCallResult = &m_callResultValue;
    }

  public:

    // The thread and the evaluation data of the handler calls, and the output of the evaluation.
    FakeThread m_thread;
    EvalData m_ed;
    std::string m_output;

    // The object of the element access: the value of the object stack entry and the real (dereferenced and unboxed)
    // value of the object.
    FakeValue m_objectValue;
    FakeValue m_realValue;

    // The values that the element access reports: the element of an array and the result of the indexer call.
    FakeValue m_elementValue;
    FakeValue m_callResultValue;

    // The value that the object stack entry holds before the element access.
    FakeValue m_previousValue;

    // The index values of the stack entries of a three-argument element access.
    FakeValue m_indexValue1;
    FakeValue m_indexValue2;
    FakeValue m_indexValue3;

    // The values that the index values are dereferenced and unboxed to before the indexer signature is matched.
    FakeValue m_indexArgValue1;
    FakeValue m_indexArgValue2;

    // The exact types of the object value and of the real value of the object.
    FakeType m_objectType;
    FakeType m_realType;

    // The function of the matching indexer, the function of an indexer that the handler skips, and the setter
    // function of the object stack entry.
    FakeFunction m_indexerFunction;
    FakeFunction m_otherFunction;
    FakeFunction m_setterFunction;
};

// -----------------------------------------------------------------------------
// Element of an array
// -----------------------------------------------------------------------------

// The element of an array is read at the indexes of the index values: the handler takes the index values off the
// stack front to back (the last argument first), converts them to the array indexes in the argument order, and reads
// the element of the real (dereferenced and unboxed) value of the object.
TEST_F(ElementAccessHandlerTest, ArrayElementIsReported)
{
    // a[i, j, k]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"a", "i", "j", "k"});
    EvalStackEntry &objectEntry = evalStack.back();
    objectEntry.realDisplayTypeName = "Ns.MyArray";
    objectEntry.trValue = m_previousValue.AsValue();
    m_previousValue.AddRef();
    m_output = "sentinel";

    ElementAccessStub &stub = GetStub();
    SetEntryValue("a", m_objectValue.AsValue(), &m_setterFunction);
    SetEntryValue("i", m_indexValue1.AsValue());
    SetEntryValue("j", m_indexValue2.AsValue());
    SetEntryValue("k", m_indexValue3.AsValue());
    SetObjectValue(ELEMENT_TYPE_SZARRAY);
    stub.forceCasts[&m_indexValue1] = ElementAccessStub::ForceCast{testIndex1, S_OK};
    stub.forceCasts[&m_indexValue2] = ElementAccessStub::ForceCast{testIndex2, S_OK};
    stub.forceCasts[&m_indexValue3] = ElementAccessStub::ForceCast{testIndex3, S_OK};
    stub.pArrayElement = &m_elementValue;

    ASSERT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 3U), evalStack), S_OK);
    EXPECT_EQ(m_output, "sentinel");

    // The result replaces the object stack entry, and the index entries are popped from the stack.
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(&evalStack.front(), &objectEntry);

    // The front stack entry holds the last argument, so the index values are requested in the reverse order, and the
    // stack shrinks with every request. The setter data is requested for the object entry only.
    ASSERT_EQ(stub.frontValueRequests.size(), 4U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "k");
    EXPECT_EQ(stub.frontValueRequests.at(1).identifier, "j");
    EXPECT_EQ(stub.frontValueRequests.at(2).identifier, "i");
    EXPECT_EQ(stub.frontValueRequests.at(3).identifier, "a");
    EXPECT_EQ(stub.frontValueRequests.at(0).stackSize, 4U);
    EXPECT_EQ(stub.frontValueRequests.at(1).stackSize, 3U);
    EXPECT_EQ(stub.frontValueRequests.at(2).stackSize, 2U);
    EXPECT_EQ(stub.frontValueRequests.at(3).stackSize, 1U);
    EXPECT_FALSE(stub.frontValueRequests.at(0).receivesSetterData);
    EXPECT_FALSE(stub.frontValueRequests.at(1).receivesSetterData);
    EXPECT_FALSE(stub.frontValueRequests.at(2).receivesSetterData);
    EXPECT_TRUE(stub.frontValueRequests.at(3).receivesSetterData);

    // The dereference reports the null reference flag, and the element type is read from the real value of the object.
    EXPECT_EQ(m_objectValue.getTypeCalls, 0U);
    EXPECT_EQ(m_realValue.getTypeCalls, 1U);
    ASSERT_EQ(stub.dereferenceRequests.size(), 1U);
    EXPECT_EQ(stub.dereferenceRequests.at(0).pValue, m_objectValue.AsValue());
    EXPECT_TRUE(stub.dereferenceRequests.at(0).receivesIsNull);

    // Every index value is converted to an array index, in the argument order.
    ASSERT_EQ(stub.forceCastRequests.size(), 3U);
    EXPECT_EQ(stub.forceCastRequests.at(0), m_indexValue1.AsValue());
    EXPECT_EQ(stub.forceCastRequests.at(1), m_indexValue2.AsValue());
    EXPECT_EQ(stub.forceCastRequests.at(2), m_indexValue3.AsValue());

    // The element is read from the real value of the object at the converted indexes.
    ASSERT_EQ(stub.arrayElementRequests.size(), 1U);
    EXPECT_EQ(stub.arrayElementRequests.at(0).pArrayValue, m_realValue.AsValue());
    EXPECT_EQ(stub.arrayElementRequests.at(0).indexes, std::vector<uint32_t>({testIndex1, testIndex2, testIndex3}));
    EXPECT_TRUE(stub.walkIndexersRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());

    // The result entry holds the element, and the state of the object stack entry is replaced. Unlike the result of
    // an indexer call, the element of an array stays editable, so the element can be assigned through the entry.
    EXPECT_EQ(objectEntry.trValue.GetPtr(), m_elementValue.AsValue());
    EXPECT_TRUE(objectEntry.identifiers.empty());
    EXPECT_TRUE(objectEntry.realDisplayTypeName.empty());
    EXPECT_FALSE(objectEntry.preventBinding);
    EXPECT_FALSE(objectEntry.literal);
    EXPECT_TRUE(objectEntry.editable);
    ASSERT_NE(objectEntry.setterData, nullptr);
    EXPECT_EQ(objectEntry.setterData->trSetterFunction.GetPtr(), static_cast<ICorDebugFunction *>(&m_setterFunction));

    // The value that the object stack entry held before the access is released, while the element and the setter data
    // are held by the entry.
    EXPECT_EQ(m_previousValue.m_refCount, 1U);
    EXPECT_EQ(m_elementValue.m_refCount, 2U);
    EXPECT_EQ(m_setterFunction.m_refCount, 2U);
    EXPECT_EQ(m_indexValue1.m_refCount, 1U);
    EXPECT_EQ(m_indexValue2.m_refCount, 1U);
    EXPECT_EQ(m_indexValue3.m_refCount, 1U);

    evalStack.clear();
    EXPECT_EQ(m_elementValue.m_refCount, 1U);
    EXPECT_EQ(m_setterFunction.m_refCount, 1U);
}

// A multidimensional array is read through the same path: the element type of an array of any rank is accepted, and
// the element is read at the indexes of all dimensions.
TEST_F(ElementAccessHandlerTest, MultidimensionalArrayElementIsReported)
{
    // a[i, j]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"a", "i", "j"});

    ElementAccessStub &stub = GetStub();
    SetEntryValue("a", m_objectValue.AsValue());
    SetEntryValue("i", m_indexValue1.AsValue());
    SetEntryValue("j", m_indexValue2.AsValue());
    SetObjectValue(ELEMENT_TYPE_ARRAY);
    stub.forceCasts[&m_indexValue1] = ElementAccessStub::ForceCast{testIndex1, S_OK};
    stub.forceCasts[&m_indexValue2] = ElementAccessStub::ForceCast{testIndex2, S_OK};
    stub.pArrayElement = &m_elementValue;

    ASSERT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 2U), evalStack), S_OK);

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), m_elementValue.AsValue());
    EXPECT_EQ(m_realValue.getTypeCalls, 1U);
    ASSERT_EQ(stub.arrayElementRequests.size(), 1U);
    EXPECT_EQ(stub.arrayElementRequests.at(0).indexes, std::vector<uint32_t>({testIndex1, testIndex2}));
    EXPECT_TRUE(stub.walkIndexersRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());
}

// A failed conversion of an index value fails the access without reading the element: the conversion of the remaining
// index values is not attempted.
TEST_F(ElementAccessHandlerTest, IndexConversionFailureFails)
{
    // a[i, j, k]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"a", "i", "j", "k"});

    ElementAccessStub &stub = GetStub();
    SetEntryValue("a", m_objectValue.AsValue());
    SetEntryValue("i", m_indexValue1.AsValue());
    SetEntryValue("j", m_indexValue2.AsValue());
    SetEntryValue("k", m_indexValue3.AsValue());
    SetObjectValue(ELEMENT_TYPE_SZARRAY);
    stub.forceCasts[&m_indexValue1] = ElementAccessStub::ForceCast{testIndex1, S_OK};
    stub.forceCasts[&m_indexValue2] = ElementAccessStub::ForceCast{0U, E_INVALIDARG};
    stub.pArrayElement = &m_elementValue;

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 3U), evalStack), E_INVALIDARG);

    // The conversion stops at the failed index value, so the last index value is not converted.
    ASSERT_EQ(stub.forceCastRequests.size(), 2U);
    EXPECT_EQ(stub.forceCastRequests.at(0), m_indexValue1.AsValue());
    EXPECT_EQ(stub.forceCastRequests.at(1), m_indexValue2.AsValue());
    EXPECT_TRUE(stub.arrayElementRequests.empty());
    EXPECT_EQ(m_elementValue.m_refCount, 1U);

    // The state of the object stack entry is replaced only after every index value is converted.
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"a"}));
    EXPECT_NE(evalStack.front().trValue.GetPtr(), m_elementValue.AsValue());
}

// An element that the array cannot read fails the access and leaves no value in the object stack entry.
TEST_F(ElementAccessHandlerTest, ElementReadFailureFails)
{
    // a[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"a", "i"});

    ElementAccessStub &stub = GetStub();
    SetEntryValue("a", m_objectValue.AsValue());
    SetEntryValue("i", m_indexValue1.AsValue());
    SetObjectValue(ELEMENT_TYPE_SZARRAY);
    stub.forceCasts[&m_indexValue1] = ElementAccessStub::ForceCast{testIndex1, S_OK};
    stub.getArrayElementResult = E_UNEXPECTED;

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_UNEXPECTED);

    ASSERT_EQ(stub.arrayElementRequests.size(), 1U);
    EXPECT_EQ(stub.arrayElementRequests.at(0).indexes, std::vector<uint32_t>({testIndex1}));
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_TRUE(evalStack.front().identifiers.empty());
}

// A failed read of the element type of the object fails the access before the index values are converted.
TEST_F(ElementAccessHandlerTest, ElementTypeFailureFails)
{
    // a[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"a", "i"});

    const ElementAccessStub &stub = GetStub();
    SetEntryValue("a", m_objectValue.AsValue());
    SetEntryValue("i", m_indexValue1.AsValue());
    SetObjectValue(ELEMENT_TYPE_SZARRAY);
    m_realValue.getTypeResult = E_UNEXPECTED;

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_UNEXPECTED);

    EXPECT_EQ(m_realValue.getTypeCalls, 1U);
    EXPECT_EQ(m_realValue.getExactTypeCalls, 0U);
    EXPECT_TRUE(stub.forceCastRequests.empty());
    EXPECT_TRUE(stub.arrayElementRequests.empty());
    EXPECT_TRUE(stub.walkIndexersRequests.empty());
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"a"}));
}

// A failed dereference of the object value fails the access before the element type of the object is read.
TEST_F(ElementAccessHandlerTest, DereferenceFailureFails)
{
    // a[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"a", "i"});

    ElementAccessStub &stub = GetStub();
    SetEntryValue("a", m_objectValue.AsValue());
    SetEntryValue("i", m_indexValue1.AsValue());
    stub.dereferences[&m_objectValue] = ElementAccessStub::Dereference{nullptr, FALSE, E_FAIL};

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_FAIL);

    ASSERT_EQ(stub.dereferenceRequests.size(), 1U);
    EXPECT_EQ(m_realValue.getTypeCalls, 0U);
    EXPECT_TRUE(stub.forceCastRequests.empty());
    EXPECT_TRUE(stub.arrayElementRequests.empty());
    EXPECT_TRUE(stub.walkIndexersRequests.empty());
}

// The element access rejects an object whose element type is neither an array nor a type that has indexers: the
// index values are resolved, but no element is read and no indexer is called.
TEST_F(ElementAccessHandlerTest, UnsupportedElementTypeFails)
{
    for (const ElementTypeCase &testCase : rejectedTypeCases)
    {
        ResetState();

        // a[i]
        std::list<EvalStackEntry> evalStack;
        PushIdentifiers(evalStack, {"a", "i"});

        SetEntryValue("a", m_objectValue.AsValue());
        SetEntryValue("i", m_indexValue1.AsValue());
        SetObjectValue(testCase.elemType);

        EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_INVALIDARG)
            << testCase.pName;

        const ElementAccessStub &stub = GetStub();
        EXPECT_EQ(stub.frontValueRequests.size(), 2U) << testCase.pName;
        EXPECT_EQ(m_realValue.getTypeCalls, 1U) << testCase.pName;
        EXPECT_TRUE(stub.forceCastRequests.empty()) << testCase.pName;
        EXPECT_TRUE(stub.arrayElementRequests.empty()) << testCase.pName;
        EXPECT_TRUE(stub.walkIndexersRequests.empty()) << testCase.pName;
        EXPECT_TRUE(stub.callFunctionRequests.empty()) << testCase.pName;
        ASSERT_EQ(evalStack.size(), 1U) << testCase.pName;
        EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"a"})) << testCase.pName;
    }
}

// A failed resolution of the object value fails the access after the index entries are popped, and reports the error
// message of the resolution.
TEST_F(ElementAccessHandlerTest, ObjectEntryResolutionFailureFails)
{
    // a[i, j]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"a", "i", "j"});

    ElementAccessStub &stub = GetStub();
    SetEntryValue("i", m_indexValue1.AsValue());
    SetEntryValue("j", m_indexValue2.AsValue());
    stub.frontValues["a"] = ElementAccessStub::FrontValue{nullptr, nullptr, E_FAIL};
    stub.frontValueMessage = "error: The name 'a' does not exist in the current context";
    m_output = "sentinel";

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 2U), evalStack), E_FAIL);

    EXPECT_EQ(m_output, "error: The name 'a' does not exist in the current context");
    ASSERT_EQ(stub.frontValueRequests.size(), 3U);
    EXPECT_EQ(stub.frontValueRequests.at(2).identifier, "a");
    EXPECT_EQ(evalStack.size(), 1U);
    EXPECT_TRUE(stub.dereferenceRequests.empty());
    EXPECT_TRUE(stub.forceCastRequests.empty());
}

// A failed resolution of an index entry fails the access at once: the resolution stops at the front stack entry, the
// stack keeps the entries that were not resolved, the error message of the resolution is reported, and the index
// value that was resolved before the failure is released.
TEST_F(ElementAccessHandlerTest, IndexEntryResolutionFailureFails)
{
    // a[i, j]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"a", "i", "j"});

    ElementAccessStub &stub = GetStub();
    SetEntryValue("a", m_objectValue.AsValue());
    SetEntryValue("j", m_indexValue2.AsValue());
    stub.frontValues["i"] = ElementAccessStub::FrontValue{nullptr, nullptr, E_FAIL};
    stub.frontValueMessage = "error: The name 'i' does not exist in the current context";
    m_output = "sentinel";

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 2U), evalStack), E_FAIL);

    EXPECT_EQ(m_output, "error: The name 'i' does not exist in the current context");

    // The last index value is resolved first, and the failing entry stops the resolution before the object entry.
    ASSERT_EQ(stub.frontValueRequests.size(), 2U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "j");
    EXPECT_EQ(stub.frontValueRequests.at(0).stackSize, 3U);
    EXPECT_EQ(stub.frontValueRequests.at(1).identifier, "i");
    EXPECT_EQ(stub.frontValueRequests.at(1).stackSize, 2U);
    EXPECT_EQ(evalStack.size(), 2U);

    // The index value that was resolved before the failure is released, and the value of the object entry is not
    // taken.
    EXPECT_EQ(m_indexValue2.m_refCount, 1U);
    EXPECT_EQ(m_indexValue1.m_refCount, 1U);
    EXPECT_EQ(m_objectValue.m_refCount, 1U);
    EXPECT_TRUE(stub.dereferenceRequests.empty());
    EXPECT_TRUE(stub.forceCastRequests.empty());
}

// The element access of a null object fails, since the expression is not a conditional access: the index values are
// resolved, but no element is read and no indexer is called.
TEST_F(ElementAccessHandlerTest, NullObjectFailsTheElementAccess)
{
    // a[i, j]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"a", "i", "j"});

    ElementAccessStub &stub = GetStub();
    SetEntryValue("a", m_objectValue.AsValue(), &m_setterFunction);
    SetEntryValue("i", m_indexValue1.AsValue());
    SetEntryValue("j", m_indexValue2.AsValue());
    stub.dereferences[&m_objectValue] = ElementAccessStub::Dereference{m_objectValue.AsValue(), TRUE, S_OK};
    m_output = "sentinel";

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 2U), evalStack), E_INVALIDARG);

    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(stub.frontValueRequests.size(), 3U);
    ASSERT_EQ(stub.dereferenceRequests.size(), 1U);
    EXPECT_EQ(stub.dereferenceRequests.at(0).pValue, m_objectValue.AsValue());
    EXPECT_TRUE(stub.dereferenceRequests.at(0).receivesIsNull);
    EXPECT_EQ(m_realValue.getTypeCalls, 0U);
    EXPECT_TRUE(stub.forceCastRequests.empty());
    EXPECT_TRUE(stub.arrayElementRequests.empty());
    EXPECT_TRUE(stub.walkIndexersRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_FALSE(evalStack.front().preventBinding);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"a"}));
    EXPECT_EQ(m_objectValue.m_refCount, 1U);
    EXPECT_EQ(m_setterFunction.m_refCount, 1U);
}

// The element binding of a null object short-circuits the rest of the expression: the binding succeeds and marks the
// object stack entry as prevented from further binding, without touching the value of the entry.
TEST_F(ElementAccessHandlerTest, NullObjectShortCircuitsTheElementBinding)
{
    // a?[i, j]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"a", "i", "j"});
    EvalStackEntry &objectEntry = evalStack.back();
    objectEntry.realDisplayTypeName = "Ns.MyArray";
    m_output = "sentinel";

    ElementAccessStub &stub = GetStub();
    SetEntryValue("a", m_objectValue.AsValue(), &m_setterFunction);
    SetEntryValue("i", m_indexValue1.AsValue());
    SetEntryValue("j", m_indexValue2.AsValue());
    stub.dereferences[&m_objectValue] = ElementAccessStub::Dereference{m_objectValue.AsValue(), TRUE, S_OK};

    ASSERT_EQ(Binding(Parser::Opcode(Parser::SyntaxKind::ElementBindingExpression, 2U), evalStack), S_OK);

    EXPECT_EQ(m_output, "sentinel");
    EXPECT_EQ(stub.frontValueRequests.size(), 3U);
    ASSERT_EQ(stub.dereferenceRequests.size(), 1U);
    EXPECT_EQ(stub.dereferenceRequests.at(0).pValue, m_objectValue.AsValue());
    EXPECT_TRUE(stub.dereferenceRequests.at(0).receivesIsNull);
    EXPECT_TRUE(stub.forceCastRequests.empty());
    EXPECT_TRUE(stub.arrayElementRequests.empty());
    EXPECT_TRUE(stub.walkIndexersRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());

    // The object stack entry is left for the evaluation of the expression, which reports the null object, and the
    // further binding of the expression is skipped.
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(&evalStack.front(), &objectEntry);
    EXPECT_TRUE(objectEntry.preventBinding);
    EXPECT_EQ(objectEntry.identifiers, std::vector<std::string>({"a"}));
    EXPECT_EQ(objectEntry.realDisplayTypeName, "Ns.MyArray");
    EXPECT_EQ(objectEntry.trValue.GetPtr(), nullptr);
    EXPECT_EQ(m_objectValue.m_refCount, 1U);
    EXPECT_EQ(m_setterFunction.m_refCount, 1U);
}

// The element binding of a non-null object reads the element of the object the same way as the element access does,
// and the result replaces the state of the object stack entry.
TEST_F(ElementAccessHandlerTest, ElementBindingReadsTheElementOfAnArray)
{
    // a?[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"a", "i"});

    ElementAccessStub &stub = GetStub();
    SetEntryValue("a", m_objectValue.AsValue());
    SetEntryValue("i", m_indexValue1.AsValue());
    SetObjectValue(ELEMENT_TYPE_SZARRAY);
    stub.forceCasts[&m_indexValue1] = ElementAccessStub::ForceCast{testIndex1, S_OK};
    stub.pArrayElement = &m_elementValue;

    ASSERT_EQ(Binding(Parser::Opcode(Parser::SyntaxKind::ElementBindingExpression, 1U), evalStack), S_OK);

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), m_elementValue.AsValue());
    EXPECT_TRUE(evalStack.front().identifiers.empty());
    EXPECT_FALSE(evalStack.front().preventBinding);
    ASSERT_EQ(stub.arrayElementRequests.size(), 1U);
    EXPECT_EQ(stub.arrayElementRequests.at(0).indexes, std::vector<uint32_t>({testIndex1}));
}

// The element access and the element binding of a stack entry that a conditional access on a null object already
// short-circuited are skipped: the index entries are dropped without resolving their values, and the object stack
// entry stays as it is.
TEST_F(ElementAccessHandlerTest, PreventedBindingDropsIndexEntries)
{
    for (const bool isBinding : {false, true})
    {
        ResetState();

        const char *pDescription = isBinding ? "element binding" : "element access";

        // a?.b[i, j] on a null `a`
        std::list<EvalStackEntry> evalStack;
        PushIdentifiers(evalStack, {"a", "i", "j"});
        EvalStackEntry &objectEntry = evalStack.back();
        objectEntry.preventBinding = true;
        objectEntry.trValue = m_previousValue.AsValue();
        m_previousValue.AddRef();
        m_output = "sentinel";

        const Parser::Opcode opcode(
            isBinding ? Parser::SyntaxKind::ElementBindingExpression : Parser::SyntaxKind::ElementAccessExpression, 2U);
        const HRESULT hr = isBinding ? Binding(opcode, evalStack) : Access(opcode, evalStack);

        ASSERT_EQ(hr, S_OK) << pDescription;
        EXPECT_EQ(m_output, "sentinel") << pDescription;
        ASSERT_EQ(evalStack.size(), 1U) << pDescription;
        EXPECT_EQ(&evalStack.front(), &objectEntry) << pDescription;
        EXPECT_TRUE(objectEntry.preventBinding) << pDescription;
        EXPECT_EQ(objectEntry.identifiers, std::vector<std::string>({"a"})) << pDescription;
        EXPECT_EQ(objectEntry.trValue.GetPtr(), m_previousValue.AsValue()) << pDescription;
        EXPECT_EQ(m_previousValue.m_refCount, 2U) << pDescription;

        const ElementAccessStub &stub = GetStub();
        EXPECT_TRUE(stub.frontValueRequests.empty()) << pDescription;
        EXPECT_TRUE(stub.dereferenceRequests.empty()) << pDescription;
        EXPECT_TRUE(stub.forceCastRequests.empty()) << pDescription;
        EXPECT_TRUE(stub.arrayElementRequests.empty()) << pDescription;
        EXPECT_TRUE(stub.walkIndexersRequests.empty()) << pDescription;
        EXPECT_TRUE(stub.callFunctionRequests.empty()) << pDescription;
    }
}

// -----------------------------------------------------------------------------
// Indexer of a string or of an object
// -----------------------------------------------------------------------------

// A string, a class and a value type are indexed through the indexer of the type: the handler walks the indexers of
// the exact type of the real value of the object, calls the getter of the indexer whose argument matches the index
// value, and reports the result of the call. The indexer call replaces the whole state of the object stack entry, so
// the result of the call is not editable and holds no setter data.
TEST_F(ElementAccessHandlerTest, IndexableTypesCallTheIndexer)
{
    for (const ElementTypeCase &testCase : indexerTypeCases)
    {
        ResetState();
        m_output = "sentinel";

        // s[i]
        std::list<EvalStackEntry> evalStack;
        PushIdentifiers(evalStack, {"s", "i"});
        EvalStackEntry &objectEntry = evalStack.back();

        ElementAccessStub &stub = GetStub();
        SetEntryValue("s", m_objectValue.AsValue(), &m_setterFunction);
        SetEntryValue("i", m_indexValue1.AsValue());
        SetObjectValue(testCase.elemType);
        stub.dereferences[&m_indexValue1] = ElementAccessStub::Dereference{&m_indexArgValue1, FALSE, S_OK};
        stub.argData[&m_indexArgValue1] = ElementAccessStub::ArgData{"", ELEMENT_TYPE_I4, S_OK};
        stub.indexers = {ElementAccessStub::Indexer{{SigElementType(ELEMENT_TYPE_I4, "")}, &m_indexerFunction, S_OK}};
        stub.pCallResult = &m_callResultValue;

        ASSERT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), S_OK)
            << testCase.pName;
        EXPECT_EQ(m_output, "sentinel") << testCase.pName;

        ASSERT_EQ(evalStack.size(), 1U) << testCase.pName;
        EXPECT_EQ(&evalStack.front(), &objectEntry) << testCase.pName;

        // The object value and then the index value are dereferenced; the indexer signature matching does not need
        // the null reference flag of the index value.
        ASSERT_EQ(stub.dereferenceRequests.size(), 2U) << testCase.pName;
        EXPECT_EQ(stub.dereferenceRequests.at(0).pValue, m_objectValue.AsValue()) << testCase.pName;
        EXPECT_TRUE(stub.dereferenceRequests.at(0).receivesIsNull) << testCase.pName;
        EXPECT_EQ(stub.dereferenceRequests.at(1).pValue, m_indexValue1.AsValue()) << testCase.pName;
        EXPECT_FALSE(stub.dereferenceRequests.at(1).receivesIsNull) << testCase.pName;
        EXPECT_EQ(stub.argDataRequests, std::vector<ICorDebugValue *>({m_indexArgValue1.AsValue()})) << testCase.pName;

        // The element type of the real value of the object is read once, and the object is indexed through its
        // indexer only: no index value is converted and no array element is read.
        EXPECT_EQ(m_objectValue.getTypeCalls, 0U) << testCase.pName;
        EXPECT_EQ(m_realValue.getTypeCalls, 1U) << testCase.pName;
        EXPECT_TRUE(stub.forceCastRequests.empty()) << testCase.pName;
        EXPECT_TRUE(stub.arrayElementRequests.empty()) << testCase.pName;

        // The indexers of the exact type of the real value of the object are walked.
        ASSERT_EQ(stub.walkIndexersRequests.size(), 1U) << testCase.pName;
        EXPECT_EQ(stub.walkIndexersRequests.at(0).pInputType, static_cast<ICorDebugType *>(&m_realType))
            << testCase.pName;
        EXPECT_EQ(stub.walkIndexersRequests.at(0).callbackCalls, 1U) << testCase.pName;
        EXPECT_EQ(stub.walkIndexersRequests.at(0).getFunctionCalls, 1U) << testCase.pName;

        // The getter is called with the object value as `this` and the index value as the argument, with the exact
        // type of the object value and the format specifier of the evaluation.
        ASSERT_EQ(stub.callFunctionRequests.size(), 1U) << testCase.pName;
        const ElementAccessStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
        EXPECT_EQ(call.pThread, static_cast<ICorDebugThread *>(&m_thread)) << testCase.pName;
        EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_indexerFunction)) << testCase.pName;
        EXPECT_EQ(call.pArgType, static_cast<ICorDebugType *>(&m_objectType)) << testCase.pName;
        EXPECT_FALSE(call.hasMethodGenericTypes) << testCase.pName;
        EXPECT_EQ(call.argsValueCount, 2U) << testCase.pName;
        EXPECT_EQ(call.argValues, std::vector<ICorDebugValue *>({m_objectValue.AsValue(), m_indexValue1.AsValue()}))
            << testCase.pName;
        EXPECT_EQ(call.specifier, m_ed.specifier) << testCase.pName;

        // The result of the call replaces the whole state of the object stack entry.
        EXPECT_EQ(objectEntry.trValue.GetPtr(), m_callResultValue.AsValue()) << testCase.pName;
        EXPECT_TRUE(objectEntry.identifiers.empty()) << testCase.pName;
        EXPECT_TRUE(objectEntry.realDisplayTypeName.empty()) << testCase.pName;
        EXPECT_FALSE(objectEntry.preventBinding) << testCase.pName;
        EXPECT_FALSE(objectEntry.editable) << testCase.pName;
        EXPECT_FALSE(objectEntry.literal) << testCase.pName;
        EXPECT_EQ(objectEntry.setterData, nullptr) << testCase.pName;

        // The setter data of the object stack entry was requested, but the result of the indexer call is not a
        // property, so the setter data is dropped.
        EXPECT_TRUE(stub.frontValueRequests.at(1).receivesSetterData) << testCase.pName;
        EXPECT_EQ(m_setterFunction.m_refCount, 1U) << testCase.pName;
        EXPECT_EQ(m_callResultValue.m_refCount, 2U) << testCase.pName;
    }
}

// An indexer with several arguments is matched and called with all index values, in the argument order. The handler
// compares every argument of the getter signature with the argument data of the index values.
TEST_F(ElementAccessHandlerTest, MultiArgumentIndexerIsCalled)
{
    // s[i, j]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"s", "i", "j"});

    ElementAccessStub &stub = GetStub();
    SetEntryValue("s", m_objectValue.AsValue());
    SetEntryValue("i", m_indexValue1.AsValue());
    SetEntryValue("j", m_indexValue2.AsValue());
    SetObjectValue(ELEMENT_TYPE_CLASS);
    stub.dereferences[&m_indexValue1] = ElementAccessStub::Dereference{&m_indexArgValue1, FALSE, S_OK};
    stub.dereferences[&m_indexValue2] = ElementAccessStub::Dereference{&m_indexArgValue2, FALSE, S_OK};
    stub.argData[&m_indexArgValue1] = ElementAccessStub::ArgData{"", ELEMENT_TYPE_I4, S_OK};
    stub.argData[&m_indexArgValue2] = ElementAccessStub::ArgData{"", ELEMENT_TYPE_STRING, S_OK};
    stub.indexers = {
        // The getter whose first argument matches and whose second argument has another element type.
        ElementAccessStub::Indexer{
            {SigElementType(ELEMENT_TYPE_I4, ""), SigElementType(ELEMENT_TYPE_I8, "")}, &m_otherFunction, S_OK},
        // The getter with the arguments of the index values.
        ElementAccessStub::Indexer{
            {SigElementType(ELEMENT_TYPE_I4, ""), SigElementType(ELEMENT_TYPE_STRING, "")}, &m_indexerFunction, S_OK}};
    stub.pCallResult = &m_callResultValue;

    ASSERT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 2U), evalStack), S_OK);

    // The object value and then the index values are dereferenced in the argument order; the indexer signature
    // matching does not need the null reference flag of the index values.
    ASSERT_EQ(stub.dereferenceRequests.size(), 3U);
    EXPECT_EQ(stub.dereferenceRequests.at(0).pValue, m_objectValue.AsValue());
    EXPECT_TRUE(stub.dereferenceRequests.at(0).receivesIsNull);
    EXPECT_EQ(stub.dereferenceRequests.at(1).pValue, m_indexValue1.AsValue());
    EXPECT_FALSE(stub.dereferenceRequests.at(1).receivesIsNull);
    EXPECT_EQ(stub.dereferenceRequests.at(2).pValue, m_indexValue2.AsValue());
    EXPECT_FALSE(stub.dereferenceRequests.at(2).receivesIsNull);

    // The argument data of every index value is read in the argument order.
    ASSERT_EQ(stub.argDataRequests.size(), 2U);
    EXPECT_EQ(stub.argDataRequests.at(0), m_indexArgValue1.AsValue());
    EXPECT_EQ(stub.argDataRequests.at(1), m_indexArgValue2.AsValue());

    // The indexer whose second argument does not match is skipped, and the matching indexer is called.
    ASSERT_EQ(stub.walkIndexersRequests.size(), 1U);
    EXPECT_EQ(stub.walkIndexersRequests.at(0).callbackCalls, 2U);
    EXPECT_EQ(stub.walkIndexersRequests.at(0).getFunctionCalls, 1U);
    EXPECT_EQ(m_otherFunction.m_refCount, 1U);

    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const ElementAccessStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_indexerFunction));
    const std::vector<ICorDebugValue *> expectedArgs{m_objectValue.AsValue(), m_indexValue1.AsValue(),
                                                     m_indexValue2.AsValue()};
    EXPECT_EQ(call.argsValueCount, 3U);
    EXPECT_EQ(call.argValues, expectedArgs);
}

// The element binding of a non-null object calls the indexer the same way as the element access does, and the result
// of the call replaces the state of the object stack entry.
TEST_F(ElementAccessHandlerTest, ElementBindingCallsTheIndexer)
{
    // s?[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"s", "i"});
    EvalStackEntry &objectEntry = evalStack.back();
    SetStringIndexer();

    ASSERT_EQ(Binding(Parser::Opcode(Parser::SyntaxKind::ElementBindingExpression, 1U), evalStack), S_OK);

    const ElementAccessStub &stub = GetStub();
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(&evalStack.front(), &objectEntry);
    EXPECT_FALSE(objectEntry.preventBinding);
    EXPECT_EQ(objectEntry.trValue.GetPtr(), m_callResultValue.AsValue());
    EXPECT_TRUE(objectEntry.identifiers.empty());
    EXPECT_EQ(objectEntry.setterData, nullptr);

    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    const ElementAccessStub::CallFunctionRequest &call = stub.callFunctionRequests.at(0);
    EXPECT_EQ(call.pThread, static_cast<ICorDebugThread *>(&m_thread));
    EXPECT_EQ(call.pFunction, static_cast<ICorDebugFunction *>(&m_indexerFunction));
    EXPECT_EQ(call.argsValueCount, 2U);
    EXPECT_EQ(call.argValues, std::vector<ICorDebugValue *>({m_objectValue.AsValue(), m_indexValue1.AsValue()}));
    EXPECT_EQ(m_callResultValue.m_refCount, 2U);
}

// The indexer is selected by the signature of the getter: the handler skips the indexers with another argument count,
// another argument element type or another managed type name, and stops at the first indexer whose arguments match
// the index values.
TEST_F(ElementAccessHandlerTest, IndexerSignatureIsMatched)
{
    // a[key]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"a", "key"});

    ElementAccessStub &stub = GetStub();
    SetEntryValue("a", m_objectValue.AsValue());
    SetEntryValue("key", m_indexValue1.AsValue());
    SetObjectValue(ELEMENT_TYPE_CLASS);
    stub.dereferences[&m_indexValue1] = ElementAccessStub::Dereference{&m_indexArgValue1, FALSE, S_OK};
    stub.argData[&m_indexArgValue1] = ElementAccessStub::ArgData{"Ns.Key", ELEMENT_TYPE_CLASS, S_OK};
    stub.indexers = {
        // The getter without arguments.
        ElementAccessStub::Indexer{},
        // The getter with two arguments of the type of the index value.
        ElementAccessStub::Indexer{
            {SigElementType(ELEMENT_TYPE_CLASS, "Ns.Key"), SigElementType(ELEMENT_TYPE_CLASS, "Ns.Key")},
            &m_otherFunction,
            S_OK},
        // The getter with an argument of another type.
        ElementAccessStub::Indexer{{SigElementType(ELEMENT_TYPE_CLASS, "Ns.Other")}, &m_otherFunction, S_OK},
        // The getter with an argument of another element type.
        ElementAccessStub::Indexer{{SigElementType(ELEMENT_TYPE_STRING, "")}, &m_otherFunction, S_OK},
        // The getter with the argument of the type of the index value.
        ElementAccessStub::Indexer{{SigElementType(ELEMENT_TYPE_CLASS, "Ns.Key")}, &m_indexerFunction, S_OK},
        // The indexer that follows the matching one, which the fast exit of the walk never offers.
        ElementAccessStub::Indexer{{SigElementType(ELEMENT_TYPE_CLASS, "Ns.Key")}, &m_otherFunction, S_OK},
    };
    stub.pCallResult = &m_callResultValue;

    ASSERT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), S_OK);

    ASSERT_EQ(stub.walkIndexersRequests.size(), 1U);
    EXPECT_EQ(stub.walkIndexersRequests.at(0).callbackCalls, 5U);
    EXPECT_EQ(stub.walkIndexersRequests.at(0).getFunctionCalls, 1U);
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_indexerFunction));
    EXPECT_EQ(m_otherFunction.m_refCount, 1U);
}

// The primitive element type of the index value matches the managed type of the same primitive type in the getter
// signature, the same way as the signature parser compares the types of the debuggee.
TEST_F(ElementAccessHandlerTest, PrimitiveIndexTypeMatchesManagedType)
{
    // s[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"s", "i"});
    SetStringIndexer();
    GetStub().indexers = {
        ElementAccessStub::Indexer{{SigElementType(ELEMENT_TYPE_VALUETYPE, "System.Int32")}, &m_indexerFunction, S_OK}};

    ASSERT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), S_OK);

    const ElementAccessStub &stub = GetStub();
    ASSERT_EQ(stub.walkIndexersRequests.size(), 1U);
    EXPECT_EQ(stub.walkIndexersRequests.at(0).callbackCalls, 1U);
    ASSERT_EQ(stub.callFunctionRequests.size(), 1U);
    EXPECT_EQ(stub.callFunctionRequests.at(0).pFunction, static_cast<ICorDebugFunction *>(&m_indexerFunction));
}

// An object without an indexer whose argument matches the index value fails the access: the indexer is not called,
// and the object stack entry keeps its identifiers, since the failed match returns before the entry is reset.
TEST_F(ElementAccessHandlerTest, UnmatchedIndexerFails)
{
    // s[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"s", "i"});
    SetStringIndexer();
    GetStub().indexers = {
        ElementAccessStub::Indexer{
            {SigElementType(ELEMENT_TYPE_I4, ""), SigElementType(ELEMENT_TYPE_I4, "")}, &m_indexerFunction, S_OK},
        ElementAccessStub::Indexer{{SigElementType(ELEMENT_TYPE_I8, "")}, &m_indexerFunction, S_OK}};
    m_output = "sentinel";

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_INVALIDARG);

    const ElementAccessStub &stub = GetStub();
    EXPECT_EQ(m_output, "sentinel");
    ASSERT_EQ(stub.walkIndexersRequests.size(), 1U);
    EXPECT_EQ(stub.walkIndexersRequests.at(0).callbackCalls, 2U);
    EXPECT_EQ(stub.walkIndexersRequests.at(0).getFunctionCalls, 0U);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"s"}));
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
    EXPECT_EQ(m_indexerFunction.m_refCount, 1U);
}

// A matching indexer whose getter function the walk does not report fails the access before the getter is called: the
// walk stops at the first indexer whose arguments match the index values, and the handler rejects the missing
// function.
TEST_F(ElementAccessHandlerTest, IndexerWithoutFunctionFails)
{
    // s[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"s", "i"});
    SetStringIndexer();
    GetStub().indexers = {ElementAccessStub::Indexer{{SigElementType(ELEMENT_TYPE_I4, "")}, nullptr, S_OK}};

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_INVALIDARG);

    const ElementAccessStub &stub = GetStub();
    ASSERT_EQ(stub.walkIndexersRequests.size(), 1U);
    EXPECT_EQ(stub.walkIndexersRequests.at(0).callbackCalls, 1U);
    EXPECT_EQ(stub.walkIndexersRequests.at(0).getFunctionCalls, 1U);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"s"}));
    EXPECT_EQ(evalStack.front().trValue.GetPtr(), nullptr);
}

// A failed lookup of the getter function fails the access before the getter is called.
TEST_F(ElementAccessHandlerTest, IndexerFunctionFailureFails)
{
    // s[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"s", "i"});
    SetStringIndexer();
    GetStub().indexers = {
        ElementAccessStub::Indexer{{SigElementType(ELEMENT_TYPE_I4, "")}, &m_indexerFunction, E_UNEXPECTED}};

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_UNEXPECTED);

    const ElementAccessStub &stub = GetStub();
    ASSERT_EQ(stub.walkIndexersRequests.size(), 1U);
    EXPECT_EQ(stub.walkIndexersRequests.at(0).getFunctionCalls, 1U);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_EQ(m_indexerFunction.m_refCount, 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"s"}));
}

// A failed walk of the indexers of the type fails the access before any indexer is offered.
TEST_F(ElementAccessHandlerTest, IndexerWalkFailureFails)
{
    // s[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"s", "i"});
    SetStringIndexer();
    GetStub().walkIndexersResult = E_UNEXPECTED;

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_UNEXPECTED);

    const ElementAccessStub &stub = GetStub();
    ASSERT_EQ(stub.walkIndexersRequests.size(), 1U);
    EXPECT_EQ(stub.walkIndexersRequests.at(0).pInputType, static_cast<ICorDebugType *>(&m_realType));
    EXPECT_EQ(stub.walkIndexersRequests.at(0).callbackCalls, 0U);
    EXPECT_EQ(stub.walkIndexersRequests.at(0).getFunctionCalls, 0U);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"s"}));
}

// A failed dereference of an index value fails the access before the getter signature is matched.
TEST_F(ElementAccessHandlerTest, IndexValueDereferenceFailureFails)
{
    // s[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"s", "i"});
    SetStringIndexer();
    GetStub().dereferences[&m_indexValue1] = ElementAccessStub::Dereference{nullptr, FALSE, E_FAIL};

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_FAIL);

    const ElementAccessStub &stub = GetStub();
    ASSERT_EQ(stub.dereferenceRequests.size(), 2U);
    EXPECT_EQ(stub.dereferenceRequests.at(0).pValue, m_objectValue.AsValue());
    EXPECT_EQ(stub.dereferenceRequests.at(1).pValue, m_indexValue1.AsValue());
    EXPECT_TRUE(stub.argDataRequests.empty());
    EXPECT_TRUE(stub.walkIndexersRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"s"}));
}

// A failed read of the argument data of an index value fails the access before the getter signature is matched.
TEST_F(ElementAccessHandlerTest, IndexArgDataFailureFails)
{
    // s[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"s", "i"});
    SetStringIndexer();
    GetStub().argData[&m_indexArgValue1] = ElementAccessStub::ArgData{"", ELEMENT_TYPE_MAX, E_UNEXPECTED};

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_UNEXPECTED);

    const ElementAccessStub &stub = GetStub();
    EXPECT_EQ(stub.argDataRequests, std::vector<ICorDebugValue *>({m_indexArgValue1.AsValue()}));
    EXPECT_TRUE(stub.walkIndexersRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"s"}));
}

// A real value of the object without the value type interface fails the access, since the indexers of the object are
// walked on the exact type that only the interface reports.
TEST_F(ElementAccessHandlerTest, RealValueWithoutValue2Fails)
{
    // s[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"s", "i"});
    SetStringIndexer();
    m_realValue.supportValue2 = false;

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_NOINTERFACE);

    const ElementAccessStub &stub = GetStub();
    EXPECT_EQ(m_realValue.getExactTypeCalls, 0U);
    EXPECT_TRUE(stub.walkIndexersRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"s"}));
}

// A failed read of the exact type of the real value of the object fails the access before the indexers are walked.
TEST_F(ElementAccessHandlerTest, RealValueExactTypeFailureFails)
{
    // s[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"s", "i"});
    SetStringIndexer();
    m_realValue.getExactTypeResult = E_UNEXPECTED;

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_UNEXPECTED);

    const ElementAccessStub &stub = GetStub();
    EXPECT_EQ(m_realValue.getExactTypeCalls, 1U);
    EXPECT_TRUE(stub.walkIndexersRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"s"}));
}

// A real value of the object without an exact type fails the access before the indexers are walked.
TEST_F(ElementAccessHandlerTest, RealValueWithoutExactTypeFails)
{
    // s[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"s", "i"});
    SetStringIndexer();
    m_realValue.pExactType = nullptr;

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_FAIL);

    const ElementAccessStub &stub = GetStub();
    EXPECT_EQ(m_realValue.getExactTypeCalls, 1U);
    EXPECT_TRUE(stub.walkIndexersRequests.empty());
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"s"}));
}

// An object value without the value type interface fails the access before the getter is called: the exact type of
// the object value is read for the call of the getter only.
TEST_F(ElementAccessHandlerTest, ObjectValueWithoutValue2Fails)
{
    // s[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"s", "i"});
    SetStringIndexer();
    m_objectValue.supportValue2 = false;

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_NOINTERFACE);

    const ElementAccessStub &stub = GetStub();
    ASSERT_EQ(stub.walkIndexersRequests.size(), 1U);
    EXPECT_EQ(stub.walkIndexersRequests.at(0).getFunctionCalls, 1U);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_EQ(m_objectValue.getExactTypeCalls, 0U);
    EXPECT_EQ(m_indexerFunction.m_refCount, 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"s"}));
}

// A failed read of the exact type of the object value fails the access before the getter is called.
TEST_F(ElementAccessHandlerTest, ObjectExactTypeFailureFails)
{
    // s[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"s", "i"});
    SetStringIndexer();
    m_objectValue.getExactTypeResult = E_UNEXPECTED;

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_UNEXPECTED);

    const ElementAccessStub &stub = GetStub();
    ASSERT_EQ(stub.walkIndexersRequests.size(), 1U);
    EXPECT_EQ(stub.walkIndexersRequests.at(0).getFunctionCalls, 1U);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_EQ(m_objectValue.getExactTypeCalls, 1U);
    EXPECT_EQ(m_indexerFunction.m_refCount, 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"s"}));
}

// An object value without an exact type fails the access before the getter is called.
TEST_F(ElementAccessHandlerTest, ObjectValueWithoutExactTypeFails)
{
    // s[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"s", "i"});
    SetStringIndexer();
    m_objectValue.pExactType = nullptr;

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_FAIL);

    const ElementAccessStub &stub = GetStub();
    ASSERT_EQ(stub.walkIndexersRequests.size(), 1U);
    EXPECT_EQ(stub.walkIndexersRequests.at(0).getFunctionCalls, 1U);
    EXPECT_TRUE(stub.callFunctionRequests.empty());
    EXPECT_EQ(m_objectValue.getExactTypeCalls, 1U);
    EXPECT_EQ(m_indexerFunction.m_refCount, 1U);
    EXPECT_EQ(evalStack.front().identifiers, std::vector<std::string>({"s"}));
}

// A failed call of the getter fails the access and leaves no value in the object stack entry.
TEST_F(ElementAccessHandlerTest, IndexerCallFailureFails)
{
    // s[i]
    std::list<EvalStackEntry> evalStack;
    PushIdentifiers(evalStack, {"s", "i"});
    EvalStackEntry &objectEntry = evalStack.back();
    SetStringIndexer();
    GetStub().callFunctionResult = E_UNEXPECTED;

    EXPECT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), E_UNEXPECTED);

    ASSERT_EQ(GetStub().callFunctionRequests.size(), 1U);
    EXPECT_EQ(objectEntry.trValue.GetPtr(), nullptr);
    EXPECT_TRUE(objectEntry.identifiers.empty());
    EXPECT_FALSE(objectEntry.editable);
    EXPECT_EQ(objectEntry.setterData, nullptr);
    EXPECT_EQ(m_callResultValue.m_refCount, 1U);
}

// A stack entry that holds a literal, as the string of `"abc"[0]` does, reports the value of the entry itself, and the
// result of the indexer call replaces it, so the result is no longer a literal.
TEST_F(ElementAccessHandlerTest, LiteralStringValueCallsTheIndexer)
{
    // "abc"[0]
    std::list<EvalStackEntry> evalStack;
    EvalStackEntry &literalEntry = evalStack.emplace_front();
    literalEntry.trValue = m_objectValue.AsValue();
    m_objectValue.AddRef();
    literalEntry.literal = true;
    EvalStackEntry &indexEntry = evalStack.emplace_front();
    indexEntry.identifiers.emplace_back("i");
    indexEntry.editable = true;

    ElementAccessStub &stub = GetStub();
    SetEntryValue("i", m_indexValue1.AsValue());
    SetObjectValue(ELEMENT_TYPE_STRING);
    stub.dereferences[&m_indexValue1] = ElementAccessStub::Dereference{&m_indexArgValue1, FALSE, S_OK};
    stub.argData[&m_indexArgValue1] = ElementAccessStub::ArgData{"", ELEMENT_TYPE_I4, S_OK};
    stub.indexers = {ElementAccessStub::Indexer{{SigElementType(ELEMENT_TYPE_I4, "")}, &m_indexerFunction, S_OK}};
    stub.pCallResult = &m_callResultValue;

    ASSERT_EQ(Access(Parser::Opcode(Parser::SyntaxKind::ElementAccessExpression, 1U), evalStack), S_OK);

    // The literal entry holds no identifier, so the handler reports the value of the entry and dereferences it.
    ASSERT_EQ(stub.frontValueRequests.size(), 2U);
    EXPECT_EQ(stub.frontValueRequests.at(0).identifier, "i");
    EXPECT_EQ(stub.frontValueRequests.at(1).identifier, "");
    EXPECT_TRUE(stub.frontValueRequests.at(1).receivesSetterData);
    ASSERT_EQ(stub.dereferenceRequests.size(), 2U);
    EXPECT_EQ(stub.dereferenceRequests.at(0).pValue, m_objectValue.AsValue());

    ASSERT_EQ(evalStack.size(), 1U);
    EXPECT_EQ(&evalStack.front(), &literalEntry);
    EXPECT_EQ(literalEntry.trValue.GetPtr(), m_callResultValue.AsValue());
    EXPECT_FALSE(literalEntry.literal);
    EXPECT_FALSE(literalEntry.editable);
    EXPECT_TRUE(literalEntry.identifiers.empty());
    EXPECT_EQ(literalEntry.setterData, nullptr);
    EXPECT_EQ(m_objectValue.m_refCount, 1U);
}

} // unnamed namespace
