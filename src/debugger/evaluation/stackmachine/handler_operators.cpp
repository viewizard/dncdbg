// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/stackmachine/handler_operators.h"
#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/primitivetypes/types.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/valueprint.h" // NOLINT(misc-include-cleaner) - unit tests related nolint
#include "metadata/helpers.h"
#include "utils/function_ref.h"
#include "utils/hresult.h"
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>
#include <utility>
#include <vector>

namespace DNCDbg::EvalStackMachine
{

namespace
{

// Error message texts and fragments.
constexpr std::string_view operatorErrorPrefix = "error: Operator '";
constexpr std::string_view binaryOperandsInfix = "' cannot be applied to operands of type '";
constexpr std::string_view unaryOperandInfix = "' cannot be applied to operand of type '";
constexpr std::string_view operandsSeparator = "' and '";
constexpr std::string_view convertErrorPrefix = "error: Cannot implicitly convert type '";
constexpr std::string_view convertErrorSuffix = "' to 'bool'";
constexpr std::string_view coalesceErrorPrefix = "error CS0019: Operator ?? cannot be applied to operands of type '";

// Assembles an error message from the parts, reserving the output buffer only once.
void SetErrorOutput(std::string &output, std::initializer_list<std::string_view> parts)
{
    size_t size = 0;
    for (const std::string_view part : parts)
    {
        size += part.size();
    }

    output.clear();
    output.reserve(size);
    for (const std::string_view part : parts)
    {
        output.append(part);
    }
}

// The user-defined operator method name and the operator symbol used in error messages.
struct OperatorNames
{
    std::string_view methodName; // For example, "op_Addition". Empty if the syntax kind has no operator method.
    std::string_view symbol;     // For example, "+".
};

// https://docs.microsoft.com/en-us/dotnet/csharp/language-reference/operators/operator-overloading
constexpr OperatorNames GetBinaryOperatorNames(Parser::SyntaxKind kind) noexcept
{
    switch (kind)
    {
        case Parser::SyntaxKind::AddExpression:
            return {"op_Addition", "+"};
        case Parser::SyntaxKind::SubtractExpression:
            return {"op_Subtraction", "-"};
        case Parser::SyntaxKind::MultiplyExpression:
            return {"op_Multiply", "*"};
        case Parser::SyntaxKind::DivideExpression:
            return {"op_Division", "/"};
        case Parser::SyntaxKind::ModuloExpression:
            return {"op_Modulus", "%"};
        case Parser::SyntaxKind::RightShiftExpression:
            return {"op_RightShift", ">>"};
        case Parser::SyntaxKind::UnsignedRightShiftExpression:
            return {"op_UnsignedRightShift", ">>>"};
        case Parser::SyntaxKind::LeftShiftExpression:
            return {"op_LeftShift", "<<"};
        case Parser::SyntaxKind::LogicalAndExpression:
            return {"op_LogicalAnd", "&&"};
        case Parser::SyntaxKind::LogicalOrExpression:
            return {"op_LogicalOr", "||"};
        case Parser::SyntaxKind::ExclusiveOrExpression:
            return {"op_ExclusiveOr", "^"};
        case Parser::SyntaxKind::BitwiseAndExpression:
            return {"op_BitwiseAnd", "&"};
        case Parser::SyntaxKind::BitwiseOrExpression:
            return {"op_BitwiseOr", "|"};
        case Parser::SyntaxKind::EqualsExpression:
            return {"op_Equality", "=="};
        case Parser::SyntaxKind::NotEqualsExpression:
            return {"op_Inequality", "!="};
        case Parser::SyntaxKind::LessThanExpression:
            return {"op_LessThan", "<"};
        case Parser::SyntaxKind::GreaterThanExpression:
            return {"op_GreaterThan", ">"};
        case Parser::SyntaxKind::LessThanOrEqualExpression:
            return {"op_LessThanOrEqual", "<="};
        case Parser::SyntaxKind::GreaterThanOrEqualExpression:
            return {"op_GreaterThanOrEqual", ">="};
        default:
            return {};
    }
}

constexpr OperatorNames GetUnaryOperatorNames(Parser::SyntaxKind kind) noexcept
{
    switch (kind)
    {
        case Parser::SyntaxKind::LogicalNotExpression:
            return {"op_LogicalNot", "!"};
        case Parser::SyntaxKind::BitwiseNotExpression:
            return {"op_OnesComplement", "~"};
        case Parser::SyntaxKind::UnaryPlusExpression:
            return {"op_UnaryPlus", "+"};
        case Parser::SyntaxKind::UnaryMinusExpression:
            return {"op_UnaryNegation", "-"};
        default:
            return {};
    }
}

HRESULT CallUnaryOperator(std::string_view opName, ICorDebugValue *pValue, ICorDebugValue **ppResultValue,
                          const EvalData &ed)
{
    HRESULT hr = S_OK;
    std::string metadataTypeName;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    IfFailRet(GetArgData(pValue, metadataTypeName, elemType));

    ToRelease<ICorDebugFunction> trFunc;
    IfFailRet(Walkers::WalkMethods(pValue, true,
                                   [&](bool isStatic, const std::string &methodName, Walkers::ReturnElementType &,
                                       std::vector<SigElementType> &methodArgs, uint32_t /*methodGenParamCount*/,
                                       const Walkers::GetFunctionCallback &getFunction) -> HRESULT
    {
        if (!isStatic ||
            methodArgs.size() != 1 ||
            opName != methodName ||
            elemType != methodArgs.at(0).elemType ||
            metadataTypeName != methodArgs.at(0).metadataTypeName)
        {
            return S_OK; // Return success to continue walking.
        }

        IfFailRet(getFunction(&trFunc));

        return S_CAN_EXIT; // Fast exit from the loop.
    }));

    if (trFunc == nullptr)
    {
        return E_FAIL;
    }

    return EvalExec::CallFunction(ed.pThread, trFunc, nullptr, nullptr, &pValue, 1, ed.specifier, ppResultValue);
}

HRESULT CallBinaryOperator(std::string_view opName, ICorDebugValue *pValue, ICorDebugValue *pType1Value,
                           ICorDebugValue *pType2Value, ICorDebugValue **ppResultValue, const EvalData &ed)
{
    HRESULT hr = S_OK;
    std::string typeName1;
    CorElementType elemType1 = ELEMENT_TYPE_MAX;
    IfFailRet(GetArgData(pType1Value, typeName1, elemType1));
    std::string typeName2;
    CorElementType elemType2 = ELEMENT_TYPE_MAX;
    IfFailRet(GetArgData(pType2Value, typeName2, elemType2));
    // https://docs.microsoft.com/en-us/dotnet/csharp/language-reference/operators/operator-overloading
    // A unary operator has one input parameter. A binary operator has two input parameters. In each case,
    // at least one parameter must have type T or T? where T is the type that contains the operator declaration.
    // The base value is one of the operands, so its data is reused instead of being looked up again.
    std::string baseTypeName;
    std::string_view typeName;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    if (pValue == pType1Value)
    {
        typeName = typeName1;
        elemType = elemType1;
    }
    else if (pValue == pType2Value)
    {
        typeName = typeName2;
        elemType = elemType2;
    }
    else
    {
        IfFailRet(GetArgData(pValue, baseTypeName, elemType));
        typeName = baseTypeName;
    }

    if ((elemType != elemType1 || typeName != typeName1) && (elemType != elemType2 || typeName != typeName2))
    {
        return E_INVALIDARG;
    }

    // Each attempt starts from the original operands, so a cast made by a failed attempt is never passed on.
    const auto callOperator =
        [&](const FunctionRef<HRESULT(std::vector<SigElementType> &, std::array<ICorDebugValue *, 2> &)> &cb) -> HRESULT
    {
        ToRelease<ICorDebugFunction> trFunc;
        std::array<ICorDebugValue *, 2> argsValue{pType1Value, pType2Value};
        IfFailRet(Walkers::WalkMethods(pValue, true,
                                       [&](bool isStatic, const std::string &methodName, Walkers::ReturnElementType &,
                                           std::vector<SigElementType> &methodArgs, uint32_t /*methodGenParamCount*/,
                                           const Walkers::GetFunctionCallback &getFunction) -> HRESULT
        {
            if (!isStatic || methodArgs.size() != 2 || opName != methodName || FAILED(cb(methodArgs, argsValue)))
            {
                return S_OK; // Return success to continue walking.
            }

            IfFailRet(getFunction(&trFunc));

            return S_CAN_EXIT; // Fast exit from the loop, since we already found trFunc.
        }));

        if (trFunc == nullptr)
        {
            return E_INVALIDARG;
        }

        return EvalExec::CallFunction(ed.pThread, trFunc, nullptr, nullptr, argsValue.data(), 2, ed.specifier,
                                      ppResultValue);
    };

    // Try to execute the operator for the exact same type as the provided values.
    if (SUCCEEDED(
            callOperator([&](std::vector<SigElementType> &methodArgs, std::array<ICorDebugValue *, 2> & /*argsValue*/)
    {
        return elemType1 != methodArgs.at(0).elemType ||
                       typeName1 != methodArgs.at(0).metadataTypeName ||
                       elemType2 != methodArgs.at(1).elemType ||
                       typeName2 != methodArgs.at(1).metadataTypeName
                   ? E_FAIL
                   : S_OK;
    })))
    {
        return S_OK;
    }

    ToRelease<ICorDebugValue> trTypeValue;
    // Try to execute the operator with an implicit cast for the second value.
    // Make sure we don't cast the "base" struct/class value for this case,
    // since "... at least one parameter must have type T...".
    if (elemType == elemType1 &&
        typeName == typeName1 &&
        SUCCEEDED(callOperator([&](std::vector<SigElementType> &methodArgs, std::array<ICorDebugValue *, 2> &argsValue)
    {
        if (elemType1 != methodArgs.at(0).elemType || typeName1 != methodArgs.at(0).metadataTypeName)
        {
            return E_FAIL;
        }

        ToRelease<ICorDebugValue> trResultValue;
        if (FAILED(CallCastOperator("op_Implicit", pType1Value, methodArgs.at(1).elemType,
                                    methodArgs.at(1).metadataTypeName, pType2Value, &trResultValue, ed)) &&
            FAILED(CallCastOperator("op_Implicit", pType2Value, methodArgs.at(1).elemType,
                                    methodArgs.at(1).metadataTypeName, pType2Value, &trResultValue, ed)))
        {
            return E_FAIL;
        }

        trTypeValue.Free();
        IfFailRet(GetRealValueWithType(trResultValue, &trTypeValue));
        // The cast value is passed to CallFunction through argsValue, so the original operands stay unchanged.
        argsValue.at(1) = trTypeValue.GetPtr();

        return S_OK;
    })))
    {
        return S_OK;
    }

    // Try to execute the operator with an implicit cast for the first value.
    return callOperator([&](std::vector<SigElementType> &methodArgs, std::array<ICorDebugValue *, 2> &argsValue)
    {
        if (elemType2 != methodArgs.at(1).elemType || typeName2 != methodArgs.at(1).metadataTypeName)
        {
            return E_FAIL;
        }

        ToRelease<ICorDebugValue> trResultValue;
        if (FAILED(CallCastOperator("op_Implicit", pType1Value, methodArgs.at(0).elemType,
                                    methodArgs.at(0).metadataTypeName, pType1Value, &trResultValue, ed)) &&
            FAILED(CallCastOperator("op_Implicit", pType2Value, methodArgs.at(0).elemType,
                                    methodArgs.at(0).metadataTypeName, pType1Value, &trResultValue, ed)))
        {
            return E_FAIL;
        }

        trTypeValue.Free();
        IfFailRet(GetRealValueWithType(trResultValue, &trTypeValue));
        // The cast value is passed to CallFunction through argsValue, so the original operands stay unchanged.
        argsValue.at(0) = trTypeValue.GetPtr();

        return S_OK;
    });
}

// Gets the text of a string or primitive operand. A null string is left empty.
HRESULT GetOperandString(ICorDebugValue *pValue, CorElementType elemType, std::string &strValue)
{
    HRESULT hr = S_OK;
    if (elemType == ELEMENT_TYPE_STRING)
    {
        ToRelease<ICorDebugValue> trStrValue;
        BOOL isNull = FALSE;
        IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(pValue, &trStrValue, &isNull));
        if (isNull == TRUE)
        {
            return S_OK;
        }
        return PrintStringValue(trStrValue, strValue);
    }

    PrimitiveTypes::PrimitiveValue primValue;
    IfFailRet(PrimitiveTypes::GetPrimitiveData(pValue, primValue));
    strValue = PrimitiveTypes::ToString(primValue);
    return S_OK;
}

} // unnamed namespace

HRESULT BinaryOperator(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                       const EvalData &ed)
{
    assert(evalStack.size() > 1); // Both operands must be on the stack.
    HRESULT hr = S_OK;
    ToRelease<ICorDebugValue> trValue2;
    IfFailRet(GetFrontStackEntryValue(evalStack, ed, &trValue2, nullptr, output));
    evalStack.pop_front();
    ToRelease<ICorDebugValue> trRealValue2;
    CorElementType elemType2 = ELEMENT_TYPE_MAX;
    IfFailRet(GetRealValueWithType(trValue2, &trRealValue2, &elemType2));

    ToRelease<ICorDebugValue> trValue1;
    IfFailRet(GetFrontStackEntryValue(evalStack, ed, &trValue1, nullptr, output));
    // The result replaces the left operand, so the entry itself is reused for it.
    EvalStackEntry &resultEntry = evalStack.front();
    resultEntry.ResetEntry();
    ToRelease<ICorDebugValue> trRealValue1;
    CorElementType elemType1 = ELEMENT_TYPE_MAX;
    IfFailRet(GetRealValueWithType(trValue1, &trRealValue1, &elemType1));

    const Parser::SyntaxKind kind = opcode.kind;
    const OperatorNames opNames = GetBinaryOperatorNames(kind);
    if (opNames.methodName.empty())
    {
        return E_FAIL;
    }

    const auto fillErrorOutput = [&]
    {
        std::string typeName1 = "unknown";
        MetadataHelpers::GetFQDisplayTypeName(trRealValue1, typeName1);
        std::string typeName2 = "unknown";
        MetadataHelpers::GetFQDisplayTypeName(trRealValue2, typeName2);

        SetErrorOutput(output, {operatorErrorPrefix, opNames.symbol, binaryOperandsInfix, typeName1, operandsSeparator,
                                typeName2, "'"});
    };

    if (elemType1 == ELEMENT_TYPE_VALUETYPE ||
        elemType2 == ELEMENT_TYPE_VALUETYPE ||
        elemType1 == ELEMENT_TYPE_CLASS ||
        elemType2 == ELEMENT_TYPE_CLASS)
    {
        if (((elemType1 == ELEMENT_TYPE_VALUETYPE || elemType1 == ELEMENT_TYPE_CLASS) &&
             SUCCEEDED(CallBinaryOperator(opNames.methodName, trRealValue1, trRealValue1, trRealValue2,
                                          &resultEntry.trValue, ed))) ||
            ((elemType2 == ELEMENT_TYPE_VALUETYPE || elemType2 == ELEMENT_TYPE_CLASS) &&
             SUCCEEDED(CallBinaryOperator(opNames.methodName, trRealValue2, trRealValue1, trRealValue2,
                                          &resultEntry.trValue, ed))))
        {
            return S_OK;
        }

        std::string typeRetName;
        CorElementType elemRetType = ELEMENT_TYPE_MAX;
        ToRelease<ICorDebugValue> trResultValue;
        // Try to implicitly cast a struct/class object into a primitive type or string.
        if ((PrimitiveTypes::IsPrimitiveType(elemType2) ||
             elemType2 == ELEMENT_TYPE_STRING) && // The first operand is ELEMENT_TYPE_VALUETYPE or ELEMENT_TYPE_CLASS
            SUCCEEDED(GetArgData(trRealValue2, typeRetName, elemRetType)) &&
            SUCCEEDED(CallCastOperator("op_Implicit", trRealValue1, elemRetType, typeRetName, trRealValue1,
                                       &trResultValue, ed)))
        {
            trRealValue1.Free();
            IfFailRet(GetRealValueWithType(trResultValue, &trRealValue1, &elemType1));
            // Fall through to the string and primitive types handling below.
        }
        else if ((PrimitiveTypes::IsPrimitiveType(elemType1) ||
                  elemType1 ==
                      ELEMENT_TYPE_STRING) && // The second operand is ELEMENT_TYPE_VALUETYPE or ELEMENT_TYPE_CLASS
                 SUCCEEDED(GetArgData(trRealValue1, typeRetName, elemRetType)) &&
                 SUCCEEDED(CallCastOperator("op_Implicit", trRealValue2, elemRetType, typeRetName, trRealValue2,
                                            &trResultValue, ed)))
        {
            trRealValue2.Free();
            IfFailRet(GetRealValueWithType(trResultValue, &trRealValue2, &elemType2));
            // Fall through to the string and primitive types handling below.
        }
        else
        {
            fillErrorOutput();
            return E_INVALIDARG;
        }
    }

    if ((elemType1 == ELEMENT_TYPE_STRING &&
         (elemType2 == ELEMENT_TYPE_STRING || PrimitiveTypes::IsPrimitiveType(elemType2))) ||
        (elemType2 == ELEMENT_TYPE_STRING &&
         (elemType1 == ELEMENT_TYPE_STRING || PrimitiveTypes::IsPrimitiveType(elemType1))))
    {
        // Only string equality and concatenation need the string contents, so other operators skip the debugger reads.
        const bool isStringEquality =
            (elemType1 == ELEMENT_TYPE_STRING && elemType2 == ELEMENT_TYPE_STRING) &&
            (kind == Parser::SyntaxKind::EqualsExpression || kind == Parser::SyntaxKind::NotEqualsExpression);
        if (isStringEquality || kind == Parser::SyntaxKind::AddExpression)
        {
            std::string string1;
            IfFailRet(GetOperandString(trRealValue1, elemType1, string1));
            std::string string2;
            IfFailRet(GetOperandString(trRealValue2, elemType2, string2));

            if (isStringEquality)
            {
                PrimitiveTypes::PrimitiveValue result =
                    kind == Parser::SyntaxKind::EqualsExpression ? string1 == string2 : string1 != string2;
                return PrimitiveTypes::CreateICorValue(ed.pThread, result, &resultEntry.trValue);
            }

            // Reserve the exact result size, so the append doesn't reallocate.
            string1.reserve(string1.size() + string2.size());
            string1 += string2;
            return EvalExec::CreateString(ed.pThread, string1, &resultEntry.trValue);
        }

        if (elemType1 != ELEMENT_TYPE_BOOLEAN &&
            (kind == Parser::SyntaxKind::LogicalAndExpression || kind == Parser::SyntaxKind::LogicalOrExpression))
        {
            std::string displayTypeName = "unknown";
            MetadataHelpers::GetFQDisplayTypeName(trRealValue1, displayTypeName);

            SetErrorOutput(output, {convertErrorPrefix, displayTypeName, convertErrorSuffix});
            return E_INVALIDARG;
        }

        fillErrorOutput();
        return E_INVALIDARG;
    }

    if (!PrimitiveTypes::IsPrimitiveType(elemType1) || !PrimitiveTypes::IsPrimitiveType(elemType2))
    {
        fillErrorOutput();
        return E_INVALIDARG;
    }

    return PrimitiveTypes::CalculateBinary(kind, ed.pThread, trRealValue1, trRealValue2, &resultEntry.trValue, output);
}

HRESULT UnaryOperator(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                      const EvalData &ed)
{
    assert(!evalStack.empty()); // The operand must be on the stack.
    HRESULT hr = S_OK;
    ToRelease<ICorDebugValue> trValue;
    IfFailRet(GetFrontStackEntryValue(evalStack, ed, &trValue, nullptr, output));
    // The result replaces the operand, so the entry itself is reused for it.
    EvalStackEntry &resultEntry = evalStack.front();
    resultEntry.ResetEntry(EvalStackEntry::ResetLiteralStatus::No);
    ToRelease<ICorDebugValue> trRealValue;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    IfFailRet(GetRealValueWithType(trValue, &trRealValue, &elemType));

    const OperatorNames opNames = GetUnaryOperatorNames(opcode.kind);
    if (opNames.methodName.empty())
    {
        return E_FAIL;
    }

    const auto fillErrorOutput = [&]
    {
        std::string displayTypeName = "unknown";
        MetadataHelpers::GetFQDisplayTypeName(trRealValue, displayTypeName);

        SetErrorOutput(output, {operatorErrorPrefix, opNames.symbol, unaryOperandInfix, displayTypeName, "'"});
    };

    if (elemType == ELEMENT_TYPE_VALUETYPE || elemType == ELEMENT_TYPE_CLASS)
    {
        if (SUCCEEDED(CallUnaryOperator(opNames.methodName, trRealValue, &resultEntry.trValue, ed)))
        {
            return S_OK;
        }

        fillErrorOutput();
        return E_INVALIDARG;
    }

    if (!PrimitiveTypes::IsPrimitiveType(elemType))
    {
        fillErrorOutput();
        return E_INVALIDARG;
    }

    return PrimitiveTypes::CalculateUnary(opcode.kind, ed.pThread, trRealValue, &resultEntry.trValue, output);
}

HRESULT CoalesceExpression(const Parser::Opcode & /*opcode*/, std::list<EvalStackEntry> &evalStack, std::string &output,
                           const EvalData &ed)
{
    assert(evalStack.size() > 1); // Both operands must be on the stack.
    HRESULT hr = S_OK;
    ToRelease<ICorDebugValue> trRightOpValue;
    IfFailRet(GetFrontStackEntryValue(evalStack, ed, &trRightOpValue, nullptr, output));
    ToRelease<ICorDebugValue> trRealValueRightOp;
    CorElementType elemTypeRightOp = ELEMENT_TYPE_MAX;
    IfFailRet(GetRealValueWithType(trRightOpValue, &trRealValueRightOp, &elemTypeRightOp));
    // The right operand is moved out, since its stack entry is removed from the stack.
    EvalStackEntry rightOperand = std::move(evalStack.front());
    evalStack.pop_front();

    ToRelease<ICorDebugValue> trLeftOpValue;
    IfFailRet(GetFrontStackEntryValue(evalStack, ed, &trLeftOpValue, nullptr, output));
    ToRelease<ICorDebugValue> trRealValueLeftOp;
    CorElementType elemTypeLeftOp = ELEMENT_TYPE_MAX;
    IfFailRet(GetRealValueWithType(trLeftOpValue, &trRealValueLeftOp, &elemTypeLeftOp));

    // TODO: implement nullable type support.

    // TODO: add an implementation for `object ?? other`.
    std::string metadataTypeNameLeft;
    std::string metadataTypeNameRight;
    const bool isSameStringType = (elemTypeLeftOp == ELEMENT_TYPE_STRING && elemTypeRightOp == ELEMENT_TYPE_STRING);
    const bool isSameClassType =
        (elemTypeLeftOp == ELEMENT_TYPE_CLASS && elemTypeRightOp == ELEMENT_TYPE_CLASS) &&
        SUCCEEDED(MetadataHelpers::GetFQMDTypeNameByICorValue(trRealValueLeftOp, metadataTypeNameLeft)) &&
        SUCCEEDED(MetadataHelpers::GetFQMDTypeNameByICorValue(trRealValueRightOp, metadataTypeNameRight)) &&
        metadataTypeNameLeft == metadataTypeNameRight;
    if (isSameStringType || isSameClassType)
    {
        ToRelease<ICorDebugReferenceValue> trRefValue;
        IfFailRet(trLeftOpValue->QueryInterface(IID_ICorDebugReferenceValue, reinterpret_cast<void **>(&trRefValue)));
        BOOL isNull = FALSE;
        IfFailRet(trRefValue->IsNull(&isNull));

        if (isNull == TRUE)
        {
            // The left operand is replaced in place, so no stack entry is removed and inserted again.
            evalStack.front() = std::move(rightOperand);
        }
        return S_OK;
    }

    // TODO: add handling for parent-child class relationships.
    std::string typeNameLeft;
    std::string typeNameRight;
    IfFailRet(MetadataHelpers::GetFQDisplayTypeName(trRealValueLeftOp, typeNameLeft));
    IfFailRet(MetadataHelpers::GetFQDisplayTypeName(trRealValueRightOp, typeNameRight));

    SetErrorOutput(output, {coalesceErrorPrefix, typeNameLeft, operandsSeparator, typeNameRight, "'"});
    return E_INVALIDARG;
}

HRESULT SizeOfExpression(const Parser::Opcode & /*opcode*/, std::list<EvalStackEntry> &evalStack, std::string &output,
                         const EvalData &ed)
{
    assert(!evalStack.empty()); // The operand must be on the stack.
    HRESULT hr = S_OK;
    // The result replaces the operand, so the entry itself is reused for it.
    EvalStackEntry &resultEntry = evalStack.front();
    uint32_t size = 0;

    if (resultEntry.trValue != nullptr)
    {
        // Predefined type.
        CorElementType elType = ELEMENT_TYPE_MAX;
        IfFailRet(resultEntry.trValue->GetType(&elType));
        if (elType == ELEMENT_TYPE_CLASS)
        {
            // The size of a class instance is the size of the object the value references.
            ToRelease<ICorDebugValue> trValue;
            IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(resultEntry.trValue, &trValue, nullptr));
            IfFailRet(trValue->GetSize(&size));
        }
        else
        {
            IfFailRet(resultEntry.trValue->GetSize(&size));
        }
    }
    else
    {
        ToRelease<ICorDebugType> trType;
        IfFailRet(GetFrontStackEntryType(evalStack, ed, &trType, output));
        if (trType == nullptr)
        {
            // TODO: other cases.
            return E_NOTIMPL;
        }

        CorElementType elType = ELEMENT_TYPE_MAX;
        IfFailRet(trType->GetType(&elType));
        if (elType != ELEMENT_TYPE_VALUETYPE)
        {
            return E_INVALIDARG;
        }

        // User-defined type (structure).
        ToRelease<ICorDebugClass> trClass;
        IfFailRet(trType->GetClass(&trClass));
        ToRelease<ICorDebugValue> trValueRef;
        IfFailRet(EvalExec::CreateValueType(ed.pThread, trClass, nullptr, &trValueRef));
        ToRelease<ICorDebugValue> trValue;
        IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(trValueRef, &trValue, nullptr));
        IfFailRet(trValue->GetSize(&size));
    }

    resultEntry.ResetEntry();
    return PrimitiveTypes::CreateICorValue(ed.pThread, ELEMENT_TYPE_U4, &size, &resultEntry.trValue);
}

} // namespace DNCDbg::EvalStackMachine
