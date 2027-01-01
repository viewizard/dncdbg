// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_HANDLER_OPERATORS_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_HANDLER_OPERATORS_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the operator handler tests
// (src/debugger/evaluation/stackmachine/handler_operators.cpp).
//
// The stack machine evaluates an expression by keeping the operands on the evaluation stack and letting the handler of
// every syntax kind consume them. The operator handlers consume the operands of the binary operators (`a + b`), of
// the unary operators (`-a`), of the coalesce operator (`a ?? b`) and of the `sizeof` operator, and store the result
// in the stack entry of the operand that is left on the stack.
//
// The binary operator handler reads the real value and the element type of both operands and, when an operand is a
// class or a structure, looks for the user-defined operator of the type: first for the operands of the exact types,
// then for a converted second operand, and then for a converted first operand. When no user-defined operator is
// found, the handler tries to convert the class or the structure operand into a primitive type or into a string, and
// otherwise reports the operator as not applicable to the operands. Two string operands are concatenated or compared
// by their contents, while the other operators on the primitive operands are computed by the primitive types layer.
// The unary operator handler calls the user-defined operator of a class or of a structure and computes the result of
// the primitive operand through the primitive types layer. The coalesce operator handler replaces the left stack
// entry with the right operand when the left operand is a null string or a null reference of the same class type.
// The `sizeof` operator handler reports the size of the value of a predefined type, of the object a class reference
// points to, or of a value of a structure type that the type lookup resolves.
//
// The stack machine helpers, the evaluation exec helpers, the evaluation value helpers, the primitive types layer,
// the walkers and the value printer that the handlers call are replaced by the doubles of
// handler_operators_test_stub.cpp: they record the calls of the handlers in OperatorsStub and return the results
// stored there, so a test configures the operands of the stack entries, the element type and the real value of every
// operand, the argument data of the operands, the methods that the walks offer, the conversions and the results of
// the calls, and checks which layers the handlers called, with which arguments and in which order. The value or the
// type of a stack entry is looked up by the identifier of the entry; a stack entry that holds no identifier (a
// literal or the result of an expression) reports the value stored in the entry itself. A failed lookup writes the
// configured message into the output of the evaluation, the same way as the resolver reports a name that the
// debuggee does not declare.
//
// The types, the functions and the threads of the debuggee are served by the doubles of
// unit-tests/metadata/helpers_test_util.h, which the other test suites share. The metadata helpers (MetadataHelpers)
// are the real ones: the display and the metadata names of the types in the error messages and in the coalesce type
// check are resolved through them, so the tests check the real messages. The exact types of the fake values of the
// tests are built from the fake types of the shared doubles, which are wired to a fake class, a fake module and a
// fake metadata import.
//
// The handlers and the doubles of their tests are compiled with the stack machine, the evaluation exec helpers, the
// evaluation value helpers, the primitive types layer, the walkers and the value printer renamed (see
// unit-tests/CMakeLists.txt), which lets the real handlers and the doubles of their tests be linked into the test
// executable together with the doubles of the other test suites.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the member
// variables of a double are public, so a test sets up the debuggee directly and checks what the handlers requested.
// The doubles keep the reference count of the object, but they are never destroyed by a release of the last
// reference, so a test can keep using them. The interface methods that the handlers and the tests do not use return
// E_NOTIMPL; a method that reports a value that the test did not configure fails, the same way as the managed
// debugging API fails a request that the debuggee cannot satisfy.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "debugger/evaluation/primitivetypes/types.h"
#include "metadata/sigparse.h"
#include "types/types.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace OperatorsTestUtil
{

using DNCDbg::FormatSpecifier;
using DNCDbg::SigElementType;
using DNCDbg::Parser::SyntaxKind;
using DNCDbg::PrimitiveTypes::PrimitiveValue;

// Joins the identifiers with '.', which is the key of the values and of the types of the stack entries and of the
// recorded stack machine helper requests.
std::string JoinIdentifiers(const std::vector<std::string> &identifiers);

// The state of the test doubles of the operator handler tests. The doubles of the layers that the handlers call
// record the calls of the handlers here and return the results stored here, so a test configures the results it
// needs and checks which layers the handlers called, with which arguments and in which order.
struct OperatorsStub
{
    // The value that GetFrontStackEntryValue() reports for a stack entry and the result that the request can fail
    // with.
    struct FrontValue
    {
        ICorDebugValue *pValue{nullptr};
        HRESULT hr{S_OK};
    };

    // The type that GetFrontStackEntryType() reports for a stack entry and the result that the request can fail with.
    struct FrontType
    {
        ICorDebugType *pType{nullptr};
        HRESULT hr{S_OK};
    };

    // The real value that GetRealValueWithType() reports for a value, the element type of the real value and the
    // result that the request can fail with.
    struct RealValue
    {
        ICorDebugValue *pValue{nullptr};
        CorElementType elemType{ELEMENT_TYPE_MAX};
        HRESULT hr{S_OK};
    };

    // The managed type name and the element type that GetArgData() reports for a value, and the result that the
    // request can fail with.
    struct ArgData
    {
        std::string metadataTypeName;
        CorElementType elemType{ELEMENT_TYPE_MAX};
        HRESULT hr{S_OK};
    };

    // The value that DereferenceAndUnboxValue() reports for a value, the null reference flag of the dereference and
    // the result that the request can fail with.
    struct Dereference
    {
        ICorDebugValue *pValue{nullptr};
        BOOL isNull{FALSE};
        HRESULT hr{S_OK};
    };

    // The text that PrintStringValue() reports for a value and the result that the request can fail with.
    struct StringPrint
    {
        std::string text;
        HRESULT hr{S_OK};
    };

    // The value that CallCastOperator() reports for a conversion and the result that the request can fail with. The
    // conversions are keyed by the value whose methods are walked (the type that declares the conversion), by the
    // element type and the metadata name of the type that the value is converted to, and by the converted value.
    using CastKey = std::tuple<ICorDebugValue *, CorElementType, std::string, ICorDebugValue *>;
    struct Cast
    {
        ICorDebugValue *pResult{nullptr};
        HRESULT hr{S_OK};
    };

    // A method that WalkMethods() offers to the handler: whether the method is static, its metadata name, the
    // arguments of its signature, the return type of its signature, the number of its generic parameters and the
    // function that the getFunction callback reports. A method that names its declaring value is offered only to the
    // walk of that value, while a method without a declaring value is offered to every walk.
    struct Method
    {
        bool isStatic{true};
        std::string methodName;
        std::vector<SigElementType> methodArgs;
        SigElementType returnElementType;
        uint32_t genericParamCount{0};
        ICorDebugFunction *pFunction{nullptr};
        ICorDebugValue *pDeclaringValue{nullptr};
    };

    // A request of GetFrontStackEntryValue(): the identifier of the front stack entry, the size of the stack at the
    // time of the request and whether the caller asked for the setter data of the entry.
    struct FrontValueRequest
    {
        std::string identifier;
        size_t stackSize{0};
        bool receivesSetterData{false};
    };

    // A request of GetFrontStackEntryType(): the identifier of the front stack entry and the size of the stack at the
    // time of the request.
    struct FrontTypeRequest
    {
        std::string identifier;
        size_t stackSize{0};
    };

    // A request of GetRealValueWithType(): the value whose real value was requested and whether the caller asked for
    // the element type of the real value.
    struct RealValueRequest
    {
        ICorDebugValue *pValue{nullptr};
        bool receivesElemType{false};
    };

    // A request of GetPrimitiveData(): the value whose primitive data was requested and the primitive value that the
    // request reported.
    struct PrimitiveDataRequest
    {
        ICorDebugValue *pValue{nullptr};
        PrimitiveValue value;
    };

    // A request of the element type overload of PrimitiveTypes::CreateICorValue(): the thread, the element type and
    // the value data that the caller passed, if any. The bytes of the value data are copied only when the test
    // configures their size (see valueDataSize).
    struct ValueDataCreationRequest
    {
        ICorDebugThread *pThread{nullptr};
        CorElementType elemType{ELEMENT_TYPE_MAX};
        bool hasValueData{false};
        std::vector<uint8_t> valueData;
    };

    // A request of the primitive value overload of PrimitiveTypes::CreateICorValue(): the thread and the primitive
    // value that the caller passed.
    struct PrimitiveValueCreationRequest
    {
        ICorDebugThread *pThread{nullptr};
        PrimitiveValue value;
    };

    // A request of EvalExec::CreateString(): the thread and the string that the caller asked for.
    struct StringCreationRequest
    {
        ICorDebugThread *pThread{nullptr};
        std::string value;
    };

    // A request of EvalExec::CreateValueType(): the thread, the class of the created value and whether the caller
    // passed the value data.
    struct ValueTypeCreationRequest
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugClass *pClass{nullptr};
        bool hasValueData{false};
    };

    // A request of EvalExec::CallFunction(): the thread, the function, the argument values and the format specifier
    // of the evaluation.
    struct CallFunctionRequest
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugFunction *pFunction{nullptr};
        std::vector<ICorDebugValue *> argValues;
        uint32_t argsValueCount{0};
        FormatSpecifier specifier{FormatSpecifier::None};
    };

    // A request of CallCastOperator(): the name of the conversion operator, the value whose methods are walked, the
    // element type and the metadata name of the type that the value is converted to, and the converted value.
    struct CastRequest
    {
        std::string opName;
        ICorDebugValue *pValue{nullptr};
        CorElementType elemRetType{ELEMENT_TYPE_MAX};
        std::string typeRetName;
        ICorDebugValue *pTypeValue{nullptr};
    };

    // A request of WalkMethods(): the walked value, the walk parameters of the request, and the number of methods
    // that the callback was offered and the number of getFunction calls that it made.
    struct WalkMethodsRequest
    {
        ICorDebugValue *pInputValue{nullptr};
        bool walkBaseType{false};
        size_t callbackCalls{0};
        size_t getFunctionCalls{0};
    };

    // A request of PrimitiveTypes::CalculateBinary(): the syntax kind of the operator, the thread and the operands.
    struct BinaryCalculationRequest
    {
        SyntaxKind kind{SyntaxKind::IdentifierName};
        ICorDebugThread *pThread{nullptr};
        ICorDebugValue *pInputValue1{nullptr};
        ICorDebugValue *pInputValue2{nullptr};
    };

    // A request of PrimitiveTypes::CalculateUnary(): the syntax kind of the operator, the thread and the operand.
    struct UnaryCalculationRequest
    {
        SyntaxKind kind{SyntaxKind::IdentifierName};
        ICorDebugThread *pThread{nullptr};
        ICorDebugValue *pInputValue{nullptr};
    };

    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The values of the stack entries that GetFrontStackEntryValue() reports, keyed by the identifiers of the entry
    // joined with '.'.
    std::map<std::string, FrontValue> frontValues;

    // The message that a failed GetFrontStackEntryValue() writes into the output of the evaluation, or an empty
    // string for a failure without a message.
    std::string frontValueMessage;

    // The types of the stack entries that GetFrontStackEntryType() reports, keyed by the identifiers of the entry
    // joined with '.'.
    std::map<std::string, FrontType> frontTypes;

    // The message that a failed GetFrontStackEntryType() writes into the output of the evaluation, or an empty string
    // for a failure without a message.
    std::string frontTypeMessage;

    // The real values that GetRealValueWithType() reports, keyed by the value whose real value is requested.
    std::map<ICorDebugValue *, RealValue> realValues;

    // The argument data that GetArgData() reports, keyed by the value.
    std::map<ICorDebugValue *, ArgData> argData;

    // The results that DereferenceAndUnboxValue() reports, keyed by the value to dereference.
    std::map<ICorDebugValue *, Dereference> dereferences;

    // The texts that PrintStringValue() reports, keyed by the value of the string.
    std::map<ICorDebugValue *, StringPrint> stringPrints;

    // The conversions that CallCastOperator() reports, keyed by the value that declares the conversion, the target
    // type of the conversion and the converted value.
    std::map<CastKey, Cast> casts;

    // The methods that WalkMethods() offers to the handler, in the order the walk visits them, and the result that
    // the walk can fail with.
    std::vector<Method> methods;
    HRESULT walkMethodsResult{S_OK};

    // The primitive data that GetPrimitiveData() reports, keyed by the value.
    std::map<ICorDebugValue *, PrimitiveValue> primitiveValues;

    // The texts that ToString() reports for the primitive values, keyed by the primitive value.
    std::map<PrimitiveValue, std::string> primitiveTexts;

    // The value that the creation of the primitive values reports, and the result that the creation can fail with.
    ICorDebugValue *pPrimitiveValue{nullptr};
    HRESULT createICorValueResult{S_OK};

    // The value that EvalExec::CreateString() reports and the result that the creation can fail with.
    ICorDebugValue *pStringValue{nullptr};
    HRESULT createStringResult{S_OK};

    // The value that EvalExec::CreateValueType() reports and the result that the creation can fail with.
    ICorDebugValue *pValueTypeValue{nullptr};
    HRESULT createValueTypeResult{S_OK};

    // The value that EvalExec::CallFunction() reports and the result that the call can fail with.
    ICorDebugValue *pCallResult{nullptr};
    HRESULT callFunctionResult{S_OK};

    // The value that CalculateBinary() reports, the result that the calculation can fail with and the message that a
    // failed calculation writes into the output of the evaluation.
    ICorDebugValue *pBinaryResult{nullptr};
    HRESULT calculateBinaryResult{S_OK};
    std::string calculateBinaryMessage;

    // The value that CalculateUnary() reports, the result that the calculation can fail with and the message that a
    // failed calculation writes into the output of the evaluation.
    ICorDebugValue *pUnaryResult{nullptr};
    HRESULT calculateUnaryResult{S_OK};
    std::string calculateUnaryMessage;

    // The number of bytes of the value data that the element type overload of CreateICorValue() copies into its
    // request, or 0 to record only the presence of the value data.
    size_t valueDataSize{0};

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The requests of GetFrontStackEntryValue(), in call order.
    std::vector<FrontValueRequest> frontValueRequests;

    // The requests of GetFrontStackEntryType(), in call order.
    std::vector<FrontTypeRequest> frontTypeRequests;

    // The requests of GetRealValueWithType(), in call order.
    std::vector<RealValueRequest> realValueRequests;

    // The values whose argument data GetArgData() requested, in call order.
    std::vector<ICorDebugValue *> argDataRequests;

    // The values whose dereference DereferenceAndUnboxValue() requested, in call order.
    std::vector<ICorDebugValue *> dereferenceRequests;

    // The values whose printed text PrintStringValue() requested, in call order.
    std::vector<ICorDebugValue *> printStringValueRequests;

    // The requests of GetPrimitiveData(), in call order.
    std::vector<PrimitiveDataRequest> primitiveDataRequests;

    // The primitive values whose text ToString() requested, in call order.
    std::vector<PrimitiveValue> toStringRequests;

    // The requests of the element type overload of CreateICorValue(), in call order.
    std::vector<ValueDataCreationRequest> valueDataCreationRequests;

    // The requests of the primitive value overload of CreateICorValue(), in call order.
    std::vector<PrimitiveValueCreationRequest> primitiveValueCreationRequests;

    // The requests of CreateString(), in call order.
    std::vector<StringCreationRequest> createStringRequests;

    // The requests of CreateValueType(), in call order.
    std::vector<ValueTypeCreationRequest> createValueTypeRequests;

    // The calls of CallFunction(), in call order.
    std::vector<CallFunctionRequest> callFunctionRequests;

    // The requests of CallCastOperator(), in call order.
    std::vector<CastRequest> castRequests;

    // The walks of WalkMethods(), in call order.
    std::vector<WalkMethodsRequest> walkMethodsRequests;

    // The requests of CalculateBinary(), in call order.
    std::vector<BinaryCalculationRequest> binaryCalculationRequests;

    // The requests of CalculateUnary(), in call order.
    std::vector<UnaryCalculationRequest> unaryCalculationRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the handlers call the layers
// that the doubles replace through their free functions.
OperatorsStub &GetStub();

// Value of a fake debuggee. The operator handlers read the element type of a value, the size of a value and the exact
// type of a value through the value type interface and, for the coalesce operator, check the value for a null
// reference through the reference value interface. The double implements both interfaces, and the `support*` flags
// select the interfaces that QueryInterface() reports as supported.
class FakeValue final : public ICorDebugReferenceValue, public ICorDebugValue2
{
  public:

    // Returns the ICorDebugValue interface of the object. The reference value interface derives from the value
    // interface, so the pointer is taken through it.
    [[nodiscard]] ICorDebugValue *AsValue() noexcept
    {
        return static_cast<ICorDebugValue *>(static_cast<ICorDebugReferenceValue *>(this));
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == MetadataTestUtil::unknownIid || riid == IID_ICorDebugValue)
        {
            *ppvObject = AsValue();
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugReferenceValue && supportReferenceValue)
        {
            *ppvObject = static_cast<ICorDebugReferenceValue *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugValue2 && supportValue2)
        {
            *ppvObject = static_cast<ICorDebugValue2 *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugValue

    // Counts the request and reports the configured element type of the value.
    HRESULT STDMETHODCALLTYPE GetType(CorElementType *pType) override
    {
        ++getTypeCalls;

        if (pType == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getTypeResult))
        {
            return getTypeResult;
        }

        *pType = elemType;
        return S_OK;
    }

    // Counts the request and reports the configured size of the value.
    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 *pSize) override
    {
        ++getSizeCalls;

        if (pSize == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getSizeResult))
        {
            return getSizeResult;
        }

        *pSize = size;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetAddress(CORDB_ADDRESS * /*pAddress*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ICorDebugValueBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugReferenceValue

    // Counts the request and reports the configured null reference flag of the value.
    HRESULT STDMETHODCALLTYPE IsNull(BOOL *pbNull) override
    {
        ++isNullCalls;

        if (pbNull == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(isNullResult))
        {
            return isNullResult;
        }

        *pbNull = isNull ? TRUE : FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetValue(CORDB_ADDRESS * /*pValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetValue(CORDB_ADDRESS /*value*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Dereference(ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE DereferenceStrong(ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugValue2

    // Counts the request and reports the configured exact type of the value. A value without a configured exact type
    // fails the request, the same way as the managed debugging API fails the type request for a value without a type.
    HRESULT STDMETHODCALLTYPE GetExactType(ICorDebugType **ppType) override
    {
        ++getExactTypeCalls;

        if (ppType == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getExactTypeResult))
        {
            return getExactTypeResult;
        }

        if (pExactType == nullptr)
        {
            return E_FAIL;
        }

        *ppType = pExactType;
        pExactType->AddRef();
        return S_OK;
    }

    // The element type of the value, as reported by GetType(), the size of the value, as reported by GetSize(), and
    // the exact type of the value, as reported by GetExactType(), or nullptr for a value without an exact type.
    CorElementType elemType{ELEMENT_TYPE_MAX};
    ULONG32 size{0};
    ICorDebugType *pExactType{nullptr};

    // Whether the value is a null reference, as reported by IsNull().
    bool isNull{false};

    // Whether QueryInterface() reports the reference value interface and the value type interface. A test clears the
    // flag to model a value whose null reference check or whose exact type the handler cannot read.
    bool supportReferenceValue{true};
    bool supportValue2{true};

    // Results of the methods that a test can force to fail.
    HRESULT getTypeResult{S_OK};
    HRESULT getSizeResult{S_OK};
    HRESULT isNullResult{S_OK};
    HRESULT getExactTypeResult{S_OK};

    // The number of GetType(), GetSize(), IsNull() and GetExactType() calls.
    size_t getTypeCalls{0};
    size_t getSizeCalls{0};
    size_t isNullCalls{0};
    size_t getExactTypeCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace OperatorsTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_HANDLER_OPERATORS_TEST_UTIL_H
