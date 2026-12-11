// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/primitivetypes/types.h"
#include "utils/hresult.h"
#include <cassert>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace dncdbg::PrimitiveTypes
{

namespace
{

// Error message texts and fragments.
constexpr std::string_view errorPrefix = "error: Operator '";
constexpr std::string_view unaryErrorInfix = "' cannot be applied to operand of type '";

void FillErrorOutput(std::string_view opName, const PrimitiveValue &primValue, std::string &output)
{
    const std::string_view typeName = GetManagedTypeName(primValue);

    output.clear();
    output.reserve(errorPrefix.size() + opName.size() + unaryErrorInfix.size() + typeName.size() + 1);
    output.append(errorPrefix);
    output.append(opName);
    output.append(unaryErrorInfix);
    output.append(typeName);
    output.push_back('\'');
}

// C# unchecked negation wraps around, while C++ signed overflow is undefined behavior:
// the minimum value of the type negates to itself, so it is returned without being negated.
template <typename T>
constexpr T WrapNegate(T value)
{
    constexpr T minValue = std::numeric_limits<T>::min();
    return value == minValue ? minValue : static_cast<T>(-value);
}

template <typename OpFunc>
HRESULT ExecuteUnaryExpression(const PrimitiveValue &inputValue, PrimitiveValue &outputValue, std::string &output,
                               std::string_view opName, const OpFunc &opFunc)
{
    return std::visit([&](const auto &arg) -> HRESULT
    {
        using T = std::decay_t<decltype(arg)>;

        if constexpr (std::is_same_v<T, std::monostate>)
        {
            assert(false && "inputValue not properly initialized.");
            FillErrorOutput(opName, inputValue, output);
            return E_INVALIDARG;
        }
        else
        {
            if (opFunc(arg, outputValue))
            {
                return S_OK;
            }

            FillErrorOutput(opName, inputValue, output);
            return E_INVALIDARG;
        }
    }, inputValue);
}

HRESULT LogicalNotExpression(const PrimitiveValue &inputValue, PrimitiveValue &outputValue, std::string &output)
{
    return ExecuteUnaryExpression(inputValue, outputValue, output, "!",
        [](auto arg, PrimitiveValue &result) -> bool
        {
            using T = decltype(arg);
            if constexpr (std::is_same_v<T, bool>)
            {
                result.emplace<bool>(!arg);
                return true;
            }
            return false;
        });
}

HRESULT BitwiseNotExpression(const PrimitiveValue &inputValue, PrimitiveValue &outputValue, std::string &output)
{
    return ExecuteUnaryExpression(inputValue, outputValue, output, "~",
        [](auto arg, PrimitiveValue &result) -> bool
        {
            using T = decltype(arg);

            if constexpr (std::is_same_v<T, uint32_t> || std::is_same_v<T, uint64_t> || std::is_same_v<T, int64_t>)
            {
                result.emplace<T>(~arg); // NOLINT(bugprone-signed-bitwise)
                return true;
            }
            else if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>)
            {
                result.emplace<int32_t>(~static_cast<int32_t>(arg)); // NOLINT(bugprone-signed-bitwise)
                return true;
            }
            return false;
        });
}

HRESULT UnaryMinusExpression(const PrimitiveValue &inputValue, PrimitiveValue &outputValue, std::string &output)
{
    return ExecuteUnaryExpression(inputValue, outputValue, output, "-",
        [](auto arg, PrimitiveValue &result) -> bool
        {
            using T = decltype(arg);

            if constexpr (std::is_same_v<T, int32_t> || std::is_same_v<T, int64_t>)
            {
                result.emplace<T>(WrapNegate(arg));
                return true;
            }
            else if constexpr (std::is_same_v<T, float> || std::is_same_v<T, double>)
            {
                result.emplace<T>(-arg);
                return true;
            }
            else if constexpr (std::is_same_v<T, uint32_t>)
            {
                result.emplace<int64_t>(-static_cast<int64_t>(arg));
                return true;
            }
            else if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool> && !std::is_same_v<T, uint64_t>)
            {
                result.emplace<int32_t>(-static_cast<int32_t>(arg));
                return true;
            }
            return false;
        });
}

HRESULT UnaryPlusExpression(const PrimitiveValue &inputValue, PrimitiveValue &outputValue, std::string &output)
{
    return ExecuteUnaryExpression(inputValue, outputValue, output, "+",
        [](auto arg, PrimitiveValue &result) -> bool
        {
            using T = decltype(arg);

            if constexpr (std::is_same_v<T, int8_t>  || std::is_same_v<T, uint8_t> ||
                          std::is_same_v<T, int16_t> || std::is_same_v<T, uint16_t> ||
                          std::is_same_v<T, WCHAR>)
            {
                result.emplace<int32_t>(static_cast<int32_t>(arg));
                return true;
            }
            else if constexpr (std::is_arithmetic_v<T> && !std::is_same_v<T, bool>)
            {
                result.emplace<T>(arg);
                return true;
            }
            return false;
        });
}

} // unnamed namespace

HRESULT CalculateUnary(Parser::SyntaxKind kind, ICorDebugThread *pThread, ICorDebugValue *pInputValue,
                       ICorDebugValue **ppResultValue, std::string &output)
{
    HRESULT hr = S_OK;
    PrimitiveValue inputValue;
    IfFailRet(GetPrimitiveData(pInputValue, inputValue));

    PrimitiveValue outputValue;

    switch (kind)
    {
        case Parser::SyntaxKind::UnaryPlusExpression:
            IfFailRet(UnaryPlusExpression(inputValue, outputValue, output));
            break;
        case Parser::SyntaxKind::UnaryMinusExpression:
            IfFailRet(UnaryMinusExpression(inputValue, outputValue, output));
            break;
        case Parser::SyntaxKind::BitwiseNotExpression:
            IfFailRet(BitwiseNotExpression(inputValue, outputValue, output));
            break;
        case Parser::SyntaxKind::LogicalNotExpression:
            IfFailRet(LogicalNotExpression(inputValue, outputValue, output));
            break;
        default:
            output = "Unknown unary operator.";
            return E_INVALIDARG;
    }

    return CreateICorValue(pThread, outputValue, ppResultValue);
}

} // namespace dncdbg::PrimitiveTypes
