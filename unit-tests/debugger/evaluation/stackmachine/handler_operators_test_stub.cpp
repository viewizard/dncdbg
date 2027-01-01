// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the operator handler tests (src/debugger/evaluation/stackmachine/handler_operators.cpp).
//
// The operator handlers take the operands from the evaluation stack through the stack machine helpers, read the real
// value and the element type of the operands, the argument data of the values, the methods of the types through the
// walkers, the text of the string values through the value printer, and the primitive data of the operands through
// the primitive types layer. The handler of a binary operator also looks for an implicit conversion of an operand
// through the stack machine helpers, computes the result of the primitive operands through the primitive types
// layer, creates the result string through the evaluation exec helpers and creates the result of a string
// comparison through the primitive types layer. The handler of a unary operator computes the result of the primitive
// operand through the primitive types layer. The handler of the `sizeof` operator reads the size of the value,
// creates the value of a structure type through the evaluation exec helpers and creates the result through the
// primitive types layer.
//
// The doubles below replace those layers: they record the calls of the handlers in OperatorsStub (see
// handler_operators_test_util.h) and return the results stored there, so a test configures the operands of the stack
// entries, the element types and the real values of the operands, the argument data, the methods that the walks
// offer, the conversions and the results of the calls, and checks which layers the handlers called, with which
// arguments and in which order. The values of the stack entries are served by the doubles of
// handler_operators_test_util.h and unit-tests/metadata/helpers_test_util.h.
//
// The layers that are doubled below are doubled by the other test suites as well, so the operator handlers and the
// doubles below are compiled with the names of those layers renamed for the operator handler tests (see
// unit-tests/CMakeLists.txt), which lets the real handlers and these doubles be linked into the test executable
// together with the doubles of the other test suites. The metadata helpers (MetadataHelpers) are not renamed: the
// name helpers that the handlers call are the real ones.

#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/primitivetypes/types.h"
#include "debugger/evaluation/stackmachine/internal_helpers.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/valueprint.h" // NOLINT(misc-include-cleaner)
#include "unit-tests/debugger/evaluation/stackmachine/handler_operators_test_util.h"
#include "utils/hresult.h"
#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace OperatorsTestUtil
{

OperatorsStub &GetStub()
{
    static OperatorsStub stub;
    return stub;
}

// Joins the identifiers with '.', which is the key that the tests use to configure the results of the stack machine
// helpers for an identifier list, and the key that the doubles below look the configured values and types of the
// stack entries up with.
std::string JoinIdentifiers(const std::vector<std::string> &identifiers)
{
    std::string key;
    for (const std::string &identifier : identifiers)
    {
        if (!key.empty())
        {
            key.push_back('.');
        }
        key += identifier;
    }

    return key;
}

} // namespace OperatorsTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the stack machine helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalStackMachine
{

using OperatorsTestUtil::GetStub;
using OperatorsTestUtil::JoinIdentifiers;
using OperatorsTestUtil::OperatorsStub;

// Records the request and reports the value of the front stack entry. The value is looked up by the identifiers of
// the entry, joined with '.', and an entry that holds no identifier reports its own value (for example the value of
// a literal or the result of an expression). A request without a configured value fails, the same way as the
// resolver fails a name that the debuggee does not declare, and a failed request writes the configured message into
// the output.
HRESULT GetFrontStackEntryValue(std::list<EvalStackEntry> &evalStack, const EvalData & /*ed*/,
                                ICorDebugValue **ppResultValue,
                                // NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
                                std::unique_ptr<Walkers::SetterData> *pResultSetterData, std::string &output)
{
    OperatorsStub &stub = GetStub();
    const EvalStackEntry &entry = evalStack.front();
    const std::string identifier = JoinIdentifiers(entry.identifiers);

    OperatorsStub::FrontValueRequest request;
    request.identifier = identifier;
    request.stackSize = evalStack.size();
    request.receivesSetterData = (pResultSetterData != nullptr);
    stub.frontValueRequests.push_back(std::move(request));

    if (ppResultValue != nullptr)
    {
        *ppResultValue = nullptr;
    }

    const auto findIt = stub.frontValues.find(identifier);
    if (findIt == stub.frontValues.cend())
    {
        // The entry of a literal or of the result of an expression holds its value, so the value is reported without
        // any identifier lookup.
        if (entry.trValue != nullptr)
        {
            if (ppResultValue != nullptr)
            {
                entry.trValue->AddRef();
                *ppResultValue = entry.trValue.GetPtr();
            }

            return S_OK;
        }

        if (!stub.frontValueMessage.empty())
        {
            output = stub.frontValueMessage;
        }

        return E_FAIL;
    }

    const OperatorsStub::FrontValue &frontValue = findIt->second;
    if (FAILED(frontValue.hr))
    {
        if (!stub.frontValueMessage.empty())
        {
            output = stub.frontValueMessage;
        }

        return frontValue.hr;
    }

    if (ppResultValue != nullptr && frontValue.pValue != nullptr)
    {
        frontValue.pValue->AddRef();
        *ppResultValue = frontValue.pValue;
    }

    return S_OK;
}

// Records the request and reports the type of the front stack entry. The type is looked up by the identifiers of the
// entry, joined with '.'. A request without a configured type fails, the same way as the resolver fails to resolve a
// name that the debuggee does not declare, and a failed request writes the configured message into the output.
HRESULT GetFrontStackEntryType(std::list<EvalStackEntry> &evalStack, const EvalData & /*ed*/,
                               ICorDebugType **ppResultType, std::string &output)
{
    OperatorsStub &stub = GetStub();
    const std::string identifier = JoinIdentifiers(evalStack.front().identifiers);

    OperatorsStub::FrontTypeRequest request;
    request.identifier = identifier;
    request.stackSize = evalStack.size();
    stub.frontTypeRequests.push_back(std::move(request));

    if (ppResultType == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppResultType = nullptr;

    const auto findIt = stub.frontTypes.find(identifier);
    if (findIt == stub.frontTypes.cend())
    {
        if (!stub.frontTypeMessage.empty())
        {
            output = stub.frontTypeMessage;
        }

        return E_FAIL;
    }

    const OperatorsStub::FrontType &frontType = findIt->second;
    if (FAILED(frontType.hr))
    {
        if (!stub.frontTypeMessage.empty())
        {
            output = stub.frontTypeMessage;
        }

        return frontType.hr;
    }

    if (frontType.pType != nullptr)
    {
        frontType.pType->AddRef();
        *ppResultType = frontType.pType;
    }

    return S_OK;
}

// Records the request and reports the configured real value and the configured element type of the value. A call
// for a value without a configured real value fails, the same way as the dereference of a value that the debuggee
// cannot read fails.
HRESULT GetRealValueWithType(ICorDebugValue *pValue, ICorDebugValue **ppResultValue, CorElementType *pElemType)
{
    OperatorsStub &stub = GetStub();

    OperatorsStub::RealValueRequest request;
    request.pValue = pValue;
    request.receivesElemType = (pElemType != nullptr);
    stub.realValueRequests.push_back(request);

    if (ppResultValue != nullptr)
    {
        *ppResultValue = nullptr;
    }

    const auto findIt = stub.realValues.find(pValue);
    if (findIt == stub.realValues.cend())
    {
        return E_FAIL;
    }

    const OperatorsStub::RealValue &realValue = findIt->second;
    if (FAILED(realValue.hr))
    {
        return realValue.hr;
    }

    if (ppResultValue != nullptr && realValue.pValue != nullptr)
    {
        realValue.pValue->AddRef();
        *ppResultValue = realValue.pValue;
    }

    if (pElemType != nullptr)
    {
        *pElemType = realValue.elemType;
    }

    return S_OK;
}

// Records the request and reports the configured argument data of the value. A call for a value without configured
// argument data fails, the same way as the metadata lookup of a type without a name fails.
HRESULT GetArgData(ICorDebugValue *pTypeValue, std::string &metadataTypeName, CorElementType &elemType)
{
    OperatorsStub &stub = GetStub();
    stub.argDataRequests.push_back(pTypeValue);

    const auto findIt = stub.argData.find(pTypeValue);
    if (findIt == stub.argData.cend())
    {
        return E_FAIL;
    }

    const OperatorsStub::ArgData &argData = findIt->second;
    if (FAILED(argData.hr))
    {
        return argData.hr;
    }

    metadataTypeName = argData.metadataTypeName;
    elemType = argData.elemType;
    return S_OK;
}

// Records the request and reports the configured result of the conversion. The conversion is looked up by the value
// whose methods are walked (the type that declares the conversion), by the target type of the conversion and by the
// converted value, so a test tells the conversions that the handler tries apart.
HRESULT CallCastOperator(std::string_view opName, ICorDebugValue *pValue, CorElementType elemRetType,
                         std::string_view typeRetName, ICorDebugValue *pTypeValue, ICorDebugValue **ppResultValue,
                         const EvalData & /*ed*/)
{
    OperatorsStub &stub = GetStub();

    OperatorsStub::CastRequest request;
    request.opName = std::string(opName);
    request.pValue = pValue;
    request.elemRetType = elemRetType;
    request.typeRetName = std::string(typeRetName);
    request.pTypeValue = pTypeValue;
    stub.castRequests.push_back(std::move(request));

    if (ppResultValue != nullptr)
    {
        *ppResultValue = nullptr;
    }

    const auto findIt =
        stub.casts.find(OperatorsStub::CastKey{pValue, elemRetType, std::string(typeRetName), pTypeValue});
    if (findIt == stub.casts.cend())
    {
        return E_FAIL;
    }

    const OperatorsStub::Cast &cast = findIt->second;
    if (FAILED(cast.hr))
    {
        return cast.hr;
    }

    if (ppResultValue != nullptr && cast.pResult != nullptr)
    {
        cast.pResult->AddRef();
        *ppResultValue = cast.pResult;
    }

    return S_OK;
}

} // namespace DNCDbg::EvalStackMachine

// -----------------------------------------------------------------------------
// Test doubles of the evaluation value helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalValueHelpers
{

using OperatorsTestUtil::GetStub;
using OperatorsTestUtil::OperatorsStub;

// Records the request, resets the outputs and reports the configured dereferenced value and null reference flag. A
// call for a value without a configured dereference fails, the same way as the dereference of a value that the
// debuggee cannot read fails.
HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull)
{
    OperatorsStub &stub = GetStub();
    stub.dereferenceRequests.push_back(pValue);

    if (ppOutputValue != nullptr)
    {
        *ppOutputValue = nullptr;
    }

    if (pIsNull != nullptr)
    {
        *pIsNull = FALSE;
    }

    const auto findIt = stub.dereferences.find(pValue);
    if (findIt == stub.dereferences.cend())
    {
        return E_FAIL;
    }

    const OperatorsStub::Dereference &dereference = findIt->second;
    if (FAILED(dereference.hr))
    {
        return dereference.hr;
    }

    if (pIsNull != nullptr)
    {
        *pIsNull = dereference.isNull;
    }

    if (ppOutputValue != nullptr && dereference.pValue != nullptr)
    {
        dereference.pValue->AddRef();
        *ppOutputValue = dereference.pValue;
    }

    return S_OK;
}

} // namespace DNCDbg::EvalValueHelpers

// -----------------------------------------------------------------------------
// Test doubles of the walkers
// -----------------------------------------------------------------------------

namespace DNCDbg::Walkers
{

using OperatorsTestUtil::GetStub;
using OperatorsTestUtil::OperatorsStub;

// Offers the configured methods of the walked value to the callback one by one. A method that names its declaring
// value is offered only to the walk of that value. The double stops the walk when the callback returns S_CAN_EXIT
// and reports success in that case, the same way as the real walker stops on the fast exit of its loop. Only a
// failed callback fails the walk, and a failed result of the stub fails the walk before the first method is offered.
HRESULT WalkMethods(ICorDebugValue *pInputTypeValue, bool walkBaseType, const WalkMethodsCallback &cb)
{
    OperatorsStub &stub = GetStub();

    OperatorsStub::WalkMethodsRequest request;
    request.pInputValue = pInputTypeValue;
    request.walkBaseType = walkBaseType;

    if (FAILED(stub.walkMethodsResult))
    {
        stub.walkMethodsRequests.push_back(request);
        return stub.walkMethodsResult;
    }

    for (const OperatorsStub::Method &method : stub.methods)
    {
        if (method.pDeclaringValue != nullptr && method.pDeclaringValue != pInputTypeValue)
        {
            continue;
        }

        ++request.callbackCalls;

        const auto getFunction = [&method, &request](ICorDebugFunction **ppFunction) -> HRESULT
        {
            ++request.getFunctionCalls;

            if (ppFunction == nullptr)
            {
                return E_INVALIDARG;
            }

            *ppFunction = nullptr;
            if (method.pFunction == nullptr)
            {
                return E_FAIL;
            }

            method.pFunction->AddRef();
            *ppFunction = method.pFunction;
            return S_OK;
        };

        // The callback takes the arguments of the signature by non-const reference (the handler replaces the generic
        // parameters of a signature with the arguments of a call), so the double passes a copy of the configured
        // arguments, which keeps the configured methods intact for the later calls.
        std::vector<SigElementType> methodArgs = method.methodArgs;
        ReturnElementType returnElementType = method.returnElementType;
        const HRESULT hrCallback = cb(method.isStatic, method.methodName, returnElementType, methodArgs,
                                      method.genericParamCount, getFunction);
        if (FAILED(hrCallback))
        {
            stub.walkMethodsRequests.push_back(request);
            return hrCallback;
        }

        if (hrCallback == S_CAN_EXIT)
        {
            break;
        }
    }

    stub.walkMethodsRequests.push_back(request);
    return S_OK;
}

} // namespace DNCDbg::Walkers

// -----------------------------------------------------------------------------
// Test doubles of the value printer
// -----------------------------------------------------------------------------

namespace DNCDbg
{

using OperatorsTestUtil::GetStub;
using OperatorsTestUtil::OperatorsStub;

// Records the request and reports the configured text of the string value. A call for a value without a configured
// text fails, the same way as the value printer fails a request for a value that the debuggee cannot read.
HRESULT PrintStringValue(ICorDebugValue *pValue, std::string &output)
{
    OperatorsStub &stub = GetStub();
    stub.printStringValueRequests.push_back(pValue);

    const auto findIt = stub.stringPrints.find(pValue);
    if (findIt == stub.stringPrints.cend())
    {
        return E_FAIL;
    }

    const OperatorsStub::StringPrint &stringPrint = findIt->second;
    if (FAILED(stringPrint.hr))
    {
        return stringPrint.hr;
    }

    output = stringPrint.text;
    return S_OK;
}

} // namespace DNCDbg

// -----------------------------------------------------------------------------
// Test doubles of the evaluation exec helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalExec
{

using OperatorsTestUtil::GetStub;
using OperatorsTestUtil::OperatorsStub;

// Records the call and reports the configured result of the method call. A call without a configured result reports
// no value, the same way as a call of a method without a result value.
HRESULT CallFunction(ICorDebugThread *pThread, ICorDebugFunction *pFunc, ICorDebugType * /*pArgType*/,
                     std::vector<ToRelease<ICorDebugType>> * /*pTrMethodGenericTypes*/,
                     // NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
                     ICorDebugValue **ppArgsValue, uint32_t argsValueCount, FormatSpecifier specifier,
                     ICorDebugValue **ppEvalResult)
{
    OperatorsStub &stub = GetStub();

    OperatorsStub::CallFunctionRequest request;
    request.pThread = pThread;
    request.pFunction = pFunc;
    request.argsValueCount = argsValueCount;
    request.argValues.reserve(argsValueCount);
    for (uint32_t i = 0; i < argsValueCount; ++i)
    {
        request.argValues.push_back(ppArgsValue != nullptr ? ppArgsValue[i] : nullptr);
    }
    request.specifier = specifier;
    stub.callFunctionRequests.push_back(std::move(request));

    if (ppEvalResult != nullptr)
    {
        *ppEvalResult = nullptr;
    }

    if (FAILED(stub.callFunctionResult))
    {
        return stub.callFunctionResult;
    }

    if (ppEvalResult != nullptr && stub.pCallResult != nullptr)
    {
        stub.pCallResult->AddRef();
        *ppEvalResult = stub.pCallResult;
    }

    return S_OK;
}

// Records the call, resets the output and reports the configured created string.
HRESULT CreateString(ICorDebugThread *pThread, const std::string &value, ICorDebugValue **ppNewString)
{
    OperatorsStub &stub = GetStub();

    OperatorsStub::StringCreationRequest request;
    request.pThread = pThread;
    request.value = value;
    stub.createStringRequests.push_back(std::move(request));

    if (ppNewString != nullptr)
    {
        *ppNewString = nullptr;
    }

    if (FAILED(stub.createStringResult))
    {
        return stub.createStringResult;
    }

    if (ppNewString != nullptr && stub.pStringValue != nullptr)
    {
        stub.pStringValue->AddRef();
        *ppNewString = stub.pStringValue;
    }

    return S_OK;
}

// Records the call, resets the output and reports the configured created value.
HRESULT CreateValueType(ICorDebugThread *pThread, ICorDebugClass *pValueTypeClass,
                        // NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
                        void *pValueData, ICorDebugValue **ppValue)
{
    OperatorsStub &stub = GetStub();

    OperatorsStub::ValueTypeCreationRequest request;
    request.pThread = pThread;
    request.pClass = pValueTypeClass;
    request.hasValueData = (pValueData != nullptr);
    stub.createValueTypeRequests.push_back(request);

    if (ppValue != nullptr)
    {
        *ppValue = nullptr;
    }

    if (FAILED(stub.createValueTypeResult))
    {
        return stub.createValueTypeResult;
    }

    if (ppValue != nullptr && stub.pValueTypeValue != nullptr)
    {
        stub.pValueTypeValue->AddRef();
        *ppValue = stub.pValueTypeValue;
    }

    return S_OK;
}

} // namespace DNCDbg::EvalExec

// -----------------------------------------------------------------------------
// Test doubles of the primitive types layer
// -----------------------------------------------------------------------------

namespace DNCDbg::PrimitiveTypes
{

using OperatorsTestUtil::GetStub;
using OperatorsTestUtil::OperatorsStub;

// Reports whether the element type is one of the built-in C# primitive types. The predicate is a pure function of
// the element type, so the double mirrors the table of the real layer instead of returning a configured result.
bool IsPrimitiveType(CorElementType elemType) noexcept
{
    switch (elemType)
    {
        case ELEMENT_TYPE_BOOLEAN:
        case ELEMENT_TYPE_CHAR:
        case ELEMENT_TYPE_I1:
        case ELEMENT_TYPE_U1:
        case ELEMENT_TYPE_I2:
        case ELEMENT_TYPE_U2:
        case ELEMENT_TYPE_I4:
        case ELEMENT_TYPE_U4:
        case ELEMENT_TYPE_I8:
        case ELEMENT_TYPE_U8:
        case ELEMENT_TYPE_R4:
        case ELEMENT_TYPE_R8:
            return true;
        default:
            return false;
    }
}

// Records the request and reports the configured primitive data of the value. A call for a value without configured
// primitive data fails, the same way as the read of a value that the debuggee cannot read fails.
HRESULT GetPrimitiveData(ICorDebugValue *pValue, PrimitiveValue &primValue)
{
    OperatorsStub &stub = GetStub();

    OperatorsStub::PrimitiveDataRequest request;
    request.pValue = pValue;

    const auto findIt = stub.primitiveValues.find(pValue);
    const bool isFound = (findIt != stub.primitiveValues.cend());
    if (isFound)
    {
        primValue = findIt->second;
        request.value = findIt->second;
    }

    stub.primitiveDataRequests.push_back(request);
    return isFound ? S_OK : E_FAIL;
}

// Records the request and reports the configured text of the primitive value. A primitive value without a configured
// text is reported as an empty text, the same way as a value without a text representation is printed as an empty
// text.
std::string ToString(const PrimitiveValue &primValue)
{
    OperatorsStub &stub = GetStub();
    stub.toStringRequests.push_back(primValue);

    const auto findIt = stub.primitiveTexts.find(primValue);
    if (findIt == stub.primitiveTexts.cend())
    {
        return {};
    }

    return findIt->second;
}

// Records the request, resets the output and reports the configured created value. The bytes of the value data are
// copied only when the test configures their size (see OperatorsStub::valueDataSize).
HRESULT CreateICorValue(ICorDebugThread *pThread, CorElementType elemType,
                        // NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
                        void *pValueData, ICorDebugValue **ppValue)
{
    OperatorsStub &stub = GetStub();

    OperatorsStub::ValueDataCreationRequest request;
    request.pThread = pThread;
    request.elemType = elemType;
    request.hasValueData = (pValueData != nullptr);
    if (pValueData != nullptr && stub.valueDataSize > 0)
    {
        const auto *pData = static_cast<const uint8_t *>(pValueData);
        request.valueData.assign(pData, pData + stub.valueDataSize);
    }
    stub.valueDataCreationRequests.push_back(std::move(request));

    if (ppValue != nullptr)
    {
        *ppValue = nullptr;
    }

    if (FAILED(stub.createICorValueResult))
    {
        return stub.createICorValueResult;
    }

    if (ppValue != nullptr && stub.pPrimitiveValue != nullptr)
    {
        stub.pPrimitiveValue->AddRef();
        *ppValue = stub.pPrimitiveValue;
    }

    return S_OK;
}

// Records the request, resets the output and reports the configured created value. The real layer leaves the primitive
// value of the caller unchanged, so the double records a copy of it.
HRESULT CreateICorValue(ICorDebugThread *pThread,
                        // NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
                        PrimitiveValue &primValue, ICorDebugValue **ppValue)
{
    OperatorsStub &stub = GetStub();

    OperatorsStub::PrimitiveValueCreationRequest request;
    request.pThread = pThread;
    request.value = primValue;
    stub.primitiveValueCreationRequests.push_back(request);

    if (ppValue != nullptr)
    {
        *ppValue = nullptr;
    }

    if (FAILED(stub.createICorValueResult))
    {
        return stub.createICorValueResult;
    }

    if (ppValue != nullptr && stub.pPrimitiveValue != nullptr)
    {
        stub.pPrimitiveValue->AddRef();
        *ppValue = stub.pPrimitiveValue;
    }

    return S_OK;
}

// Records the request, resets the output and reports the configured result value. A failed calculation writes the
// configured message into the output of the evaluation.
HRESULT CalculateUnary(Parser::SyntaxKind kind, ICorDebugThread *pThread, ICorDebugValue *pInputValue,
                       ICorDebugValue **ppResultValue, std::string &output)
{
    OperatorsStub &stub = GetStub();

    OperatorsStub::UnaryCalculationRequest request;
    request.kind = kind;
    request.pThread = pThread;
    request.pInputValue = pInputValue;
    stub.unaryCalculationRequests.push_back(request);

    if (ppResultValue != nullptr)
    {
        *ppResultValue = nullptr;
    }

    if (FAILED(stub.calculateUnaryResult))
    {
        output = stub.calculateUnaryMessage;
        return stub.calculateUnaryResult;
    }

    if (ppResultValue != nullptr && stub.pUnaryResult != nullptr)
    {
        stub.pUnaryResult->AddRef();
        *ppResultValue = stub.pUnaryResult;
    }

    return S_OK;
}

// Records the request, resets the output and reports the configured result value. A failed calculation writes the
// configured message into the output of the evaluation.
HRESULT CalculateBinary(Parser::SyntaxKind kind, ICorDebugThread *pThread, ICorDebugValue *pInputValue1,
                        ICorDebugValue *pInputValue2, ICorDebugValue **ppResultValue, std::string &output)
{
    OperatorsStub &stub = GetStub();

    OperatorsStub::BinaryCalculationRequest request;
    request.kind = kind;
    request.pThread = pThread;
    request.pInputValue1 = pInputValue1;
    request.pInputValue2 = pInputValue2;
    stub.binaryCalculationRequests.push_back(request);

    if (ppResultValue != nullptr)
    {
        *ppResultValue = nullptr;
    }

    if (FAILED(stub.calculateBinaryResult))
    {
        output = stub.calculateBinaryMessage;
        return stub.calculateBinaryResult;
    }

    if (ppResultValue != nullptr && stub.pBinaryResult != nullptr)
    {
        stub.pBinaryResult->AddRef();
        *ppResultValue = stub.pBinaryResult;
    }

    return S_OK;
}

} // namespace DNCDbg::PrimitiveTypes
