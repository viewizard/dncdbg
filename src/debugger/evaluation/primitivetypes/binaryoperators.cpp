// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/primitivetypes/types.h"
#include "utils/hresult.h"
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <type_traits>

namespace DNCDbg::PrimitiveTypes
{

namespace
{

constexpr uint64_t bitWidth4Byte = 32;
constexpr uint64_t bitWidth8Byte = 64;

// Error message texts and fragments.
constexpr std::string_view errorPrefix = "error: Operator '";
constexpr std::string_view operandsErrorInfix = "' cannot be applied to operands of type '";
constexpr std::string_view ambiguousErrorInfix = "' is ambiguous on operands of type '";
constexpr std::string_view operandsSeparator = "' and '";
constexpr std::string_view convertErrorPrefix = "error: Cannot implicitly convert type '";
constexpr std::string_view convertErrorSuffix = "' to 'bool'";
constexpr std::string_view divideByZeroError = "error: Attempted to divide by zero.";
constexpr std::string_view overflowError = "error: Arithmetic operation resulted in an overflow.";

void FillOperandsErrorOutput(std::string_view opName, std::string_view infix, const PrimitiveValue &leftValue,
                             const PrimitiveValue &rightValue, std::string &output)
{
    const std::string_view leftTypeName = GetManagedTypeName(leftValue);
    const std::string_view rightTypeName = GetManagedTypeName(rightValue);

    output.clear();
    output.reserve(errorPrefix.size() +
                   opName.size() +
                   infix.size() +
                   leftTypeName.size() +
                   operandsSeparator.size() +
                   rightTypeName.size() +
                   1);
    output.append(errorPrefix);
    output.append(opName);
    output.append(infix);
    output.append(leftTypeName);
    output.append(operandsSeparator);
    output.append(rightTypeName);
    output.push_back('\'');
}

void FillErrorOutput(std::string_view opName, const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                     std::string &output)
{
    FillOperandsErrorOutput(opName, operandsErrorInfix, leftValue, rightValue, output);
}

void FillAmbiguousErrorOutput(std::string_view opName, const PrimitiveValue &leftValue,
                              const PrimitiveValue &rightValue, std::string &output)
{
    FillOperandsErrorOutput(opName, ambiguousErrorInfix, leftValue, rightValue, output);
}

void FillConvertErrorOutput(const PrimitiveValue &primValue, std::string &output)
{
    const std::string_view typeName = GetManagedTypeName(primValue);

    output.clear();
    output.reserve(convertErrorPrefix.size() + typeName.size() + convertErrorSuffix.size());
    output.append(convertErrorPrefix);
    output.append(typeName);
    output.append(convertErrorSuffix);
}

// Helper template to convert PrimitiveValue to target numeric type.
template <typename TargetType>
TargetType ConvertToNumeric(const PrimitiveValue &value)
{
    return std::visit([](const auto &arg) -> TargetType
    {
        using T = std::decay_t<decltype(arg)>;

        if constexpr (std::is_same_v<T, std::monostate> || std::is_same_v<T, bool>)
        {
            assert(false && "value not properly initialized or not supported.");
            return TargetType{};
        }
        else
        {
            return static_cast<TargetType>(arg); // NOLINT(bugprone-signed-char-misuse,cert-str34-c)
        }
    }, value);
}

// Converts an unsigned bit pattern to T with two's complement meaning (same as C# unchecked conversion),
// without implementation-defined conversions.
template <typename T>
constexpr T FromUnsigned(std::make_unsigned_t<T> value)
{
    using UnsignedT = std::make_unsigned_t<T>;
    if constexpr (std::is_unsigned_v<T>)
    {
        return value;
    }
    else if (value <= static_cast<UnsignedT>(std::numeric_limits<T>::max()))
    {
        return static_cast<T>(value);
    }
    else
    {
        // value is in (max, 2^N): value - 2^N == -(~value) - 1, where ~value fits in T.
        return static_cast<T>(-static_cast<T>(static_cast<UnsignedT>(~value)) - 1);
    }
}

// Wrap-around integer arithmetic (C# unchecked semantics). Signed overflow is undefined behavior in C++,
// so the operation is performed on the unsigned counterpart of T.
template <typename T>
constexpr T WrapAdd(T left, T right)
{
    using UnsignedT = std::make_unsigned_t<T>;
    return FromUnsigned<T>(static_cast<UnsignedT>(static_cast<UnsignedT>(left) + static_cast<UnsignedT>(right)));
}

template <typename T>
constexpr T WrapSub(T left, T right)
{
    using UnsignedT = std::make_unsigned_t<T>;
    return FromUnsigned<T>(static_cast<UnsignedT>(static_cast<UnsignedT>(left) - static_cast<UnsignedT>(right)));
}

template <typename T>
constexpr T WrapMul(T left, T right)
{
    using UnsignedT = std::make_unsigned_t<T>;
    return FromUnsigned<T>(static_cast<UnsignedT>(static_cast<UnsignedT>(left) * static_cast<UnsignedT>(right)));
}

// C# integer division: division by zero and MinValue / -1 raise exceptions (reported here as errors).
template <typename T>
constexpr std::optional<T> SafeDivide(T left, T right)
{
    if (right == 0)
    {
        return std::nullopt;
    }
    if constexpr (std::is_signed_v<T>)
    {
        if (right == -1 && left == std::numeric_limits<T>::min())
        {
            return std::nullopt;
        }
    }
    return left / right;
}

// C# integer remainder: division by zero and MinValue % -1 raise exceptions (reported here as errors).
template <typename T>
constexpr std::optional<T> SafeModulo(T left, T right)
{
    if (right == 0)
    {
        return std::nullopt;
    }
    if constexpr (std::is_signed_v<T>)
    {
        if (right == -1 && left == std::numeric_limits<T>::min())
        {
            return std::nullopt;
        }
    }
    return left % right;
}

// C# floating-point division: IEEE 754 division by zero yields an infinity or a NaN value without an error,
// while division by zero is undefined behavior in C++, so a zero divisor is handled explicitly.
template <typename T>
T IeeeDivide(T left, T right)
{
    if (right != T{0})
    {
        return left / right;
    }

    if (left == T{0} || std::isnan(left))
    {
        return std::numeric_limits<T>::quiet_NaN();
    }

    // A non-zero dividend divided by a zero divisor is an infinity with the sign of the dividend, inverted by a
    // negative zero divisor.
    const T signedInfinity = std::copysign(std::numeric_limits<T>::infinity(), left);
    return std::signbit(right) ? -signedInfinity : signedInfinity;
}

// Integer arithmetic; a nullopt result is an error (division by zero or overflow).
template <typename T, typename IntOp>
HRESULT IntegerArithmeticImpl(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                              PrimitiveValue &outputValue, std::string &output, IntOp intOp)
{
    const T rightNumeric = ConvertToNumeric<T>(rightValue);
    const std::optional<T> result = intOp(ConvertToNumeric<T>(leftValue), rightNumeric);
    if (!result)
    {
        output.assign(rightNumeric == 0 ? divideByZeroError : overflowError);
        return E_INVALIDARG;
    }
    outputValue.emplace<T>(*result);
    return S_OK;
}

// Helper template for arithmetic operations (Add, Subtract, Multiply, Divide, Modulo)
template <typename FloatOp, typename IntOp>
HRESULT ArithmeticExpressionImpl(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                                 PrimitiveValue &outputValue, std::string &output, std::string_view opName,
                                 FloatOp floatOp, IntOp intOp)
{
    HRESULT hr = S_OK;

    if (std::holds_alternative<bool>(leftValue) ||
        std::holds_alternative<bool>(rightValue) ||
        (std::holds_alternative<uint64_t>(leftValue) && (std::holds_alternative<int8_t>(rightValue) ||
                                                         std::holds_alternative<int16_t>(rightValue) ||
                                                         std::holds_alternative<int32_t>(rightValue) ||
                                                         std::holds_alternative<int64_t>(rightValue))) ||
        (std::holds_alternative<uint64_t>(rightValue) && (std::holds_alternative<int8_t>(leftValue) ||
                                                          std::holds_alternative<int16_t>(leftValue) ||
                                                          std::holds_alternative<int32_t>(leftValue) ||
                                                          std::holds_alternative<int64_t>(leftValue))))
    {
        FillErrorOutput(opName, leftValue, rightValue, output);
        hr = E_INVALIDARG;
    }
    else if (std::holds_alternative<double>(leftValue) || std::holds_alternative<double>(rightValue))
    {
        outputValue.emplace<double>(floatOp(ConvertToNumeric<double>(leftValue), ConvertToNumeric<double>(rightValue)));
    }
    else if (std::holds_alternative<float>(leftValue) || std::holds_alternative<float>(rightValue))
    {
        outputValue.emplace<float>(floatOp(ConvertToNumeric<float>(leftValue), ConvertToNumeric<float>(rightValue)));
    }
    else if (std::holds_alternative<int64_t>(leftValue) ||
             std::holds_alternative<int64_t>(rightValue) ||
             (std::holds_alternative<uint32_t>(leftValue) && (std::holds_alternative<int8_t>(rightValue) ||
                                                              std::holds_alternative<int16_t>(rightValue) ||
                                                              std::holds_alternative<int32_t>(rightValue))) ||
             (std::holds_alternative<uint32_t>(rightValue) && (std::holds_alternative<int8_t>(leftValue) ||
                                                               std::holds_alternative<int16_t>(leftValue) ||
                                                               std::holds_alternative<int32_t>(leftValue))))
    {
        hr = IntegerArithmeticImpl<int64_t>(leftValue, rightValue, outputValue, output, intOp);
    }
    else if (std::holds_alternative<uint64_t>(leftValue) || std::holds_alternative<uint64_t>(rightValue))
    {
        hr = IntegerArithmeticImpl<uint64_t>(leftValue, rightValue, outputValue, output, intOp);
    }
    else if (std::holds_alternative<uint32_t>(leftValue) || std::holds_alternative<uint32_t>(rightValue))
    {
        hr = IntegerArithmeticImpl<uint32_t>(leftValue, rightValue, outputValue, output, intOp);
    }
    else
    {
        hr = IntegerArithmeticImpl<int32_t>(leftValue, rightValue, outputValue, output, intOp);
    }

    return hr;
}

HRESULT AddExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue, PrimitiveValue &outputValue,
                      std::string &output)
{
    return ArithmeticExpressionImpl(leftValue, rightValue, outputValue, output, "+",
                                    [](const auto &left, const auto &right) { return left + right; },
                                    [](const auto &left, const auto &right) { return WrapAdd(left, right); });
}

HRESULT SubtractExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                           PrimitiveValue &outputValue, std::string &output)
{
    return ArithmeticExpressionImpl(leftValue, rightValue, outputValue, output, "-",
                                    [](const auto &left, const auto &right) { return left - right; },
                                    [](const auto &left, const auto &right) { return WrapSub(left, right); });
}

HRESULT MultiplyExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                           PrimitiveValue &outputValue, std::string &output)
{
    return ArithmeticExpressionImpl(leftValue, rightValue, outputValue, output, "*",
                                    [](const auto &left, const auto &right) { return left * right; },
                                    [](const auto &left, const auto &right) { return WrapMul(left, right); });
}

HRESULT DivideExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue, PrimitiveValue &outputValue,
                         std::string &output)
{
    return ArithmeticExpressionImpl(leftValue, rightValue, outputValue, output, "/",
                                    [](const auto &left, const auto &right) { return IeeeDivide(left, right); },
                                    [](const auto &left, const auto &right) { return SafeDivide(left, right); });
}

HRESULT ModuloExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue, PrimitiveValue &outputValue,
                         std::string &output)
{
    return ArithmeticExpressionImpl(leftValue, rightValue, outputValue, output, "%",
                                    [](const auto &left, const auto &right) { return std::fmod(left, right); },
                                    [](const auto &left, const auto &right) { return SafeModulo(left, right); });
}

// Helper template for shift operations (Left, Right, Unsigned right)
template <typename ShiftOp>
HRESULT ShiftExpressionImpl(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                            PrimitiveValue &outputValue, std::string &output, std::string_view opName, ShiftOp shiftOp)
{
    HRESULT hr = S_OK;

    if (std::holds_alternative<bool>(leftValue) ||
        std::holds_alternative<bool>(rightValue) ||
        std::holds_alternative<double>(leftValue) ||
        std::holds_alternative<double>(rightValue) ||
        std::holds_alternative<float>(leftValue) ||
        std::holds_alternative<float>(rightValue) ||
        std::holds_alternative<uint32_t>(rightValue) ||
        std::holds_alternative<uint64_t>(rightValue) ||
        std::holds_alternative<int64_t>(rightValue))
    {
        FillErrorOutput(opName, leftValue, rightValue, output);
        hr = E_INVALIDARG;
    }
    else if (std::holds_alternative<int64_t>(leftValue))
    {
        outputValue.emplace<int64_t>(
            shiftOp(ConvertToNumeric<int64_t>(leftValue), ConvertToNumeric<uint64_t>(rightValue) % bitWidth8Byte));
    }
    else if (std::holds_alternative<uint64_t>(leftValue))
    {
        outputValue.emplace<uint64_t>(
            shiftOp(ConvertToNumeric<uint64_t>(leftValue), ConvertToNumeric<uint64_t>(rightValue) % bitWidth8Byte));
    }
    else if (std::holds_alternative<uint32_t>(leftValue))
    {
        outputValue.emplace<uint32_t>(
            shiftOp(ConvertToNumeric<uint32_t>(leftValue), ConvertToNumeric<uint64_t>(rightValue) % bitWidth4Byte));
    }
    else
    {
        outputValue.emplace<int32_t>(
            shiftOp(ConvertToNumeric<int32_t>(leftValue), ConvertToNumeric<uint64_t>(rightValue) % bitWidth4Byte));
    }

    return hr;
}

// Left shift (C# `<<`). The shift count must be less than the bit width of T (the caller masks it).
template <typename T>
constexpr T LeftShift(T value, uint64_t shift)
{
    using UnsignedT = std::make_unsigned_t<T>;
    return FromUnsigned<T>(static_cast<UnsignedT>(static_cast<UnsignedT>(value) << shift));
}

HRESULT LeftShiftExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                            PrimitiveValue &outputValue, std::string &output)
{
    return ShiftExpressionImpl(leftValue, rightValue, outputValue, output, "<<",
                               [](const auto &left, uint64_t right) { return LeftShift(left, right); });
}

// Arithmetic right shift (C# `>>`): the sign bit is shifted in. Computed on the unsigned counterpart of T,
// so no signed bitwise operations or undefined behavior are involved.
template <typename T>
constexpr T ArithmeticRightShift(T value, uint64_t shift)
{
    using UnsignedT = std::make_unsigned_t<T>;
    const auto shifted = static_cast<UnsignedT>(static_cast<UnsignedT>(value) >> shift);
    if constexpr (std::is_signed_v<T>)
    {
        if (value < 0)
        {
            // Fill the vacated high bits with ones: the complement of the shifted all-ones mask.
            const auto signFill = static_cast<UnsignedT>(~(std::numeric_limits<UnsignedT>::max() >> shift));
            return FromUnsigned<T>(static_cast<UnsignedT>(shifted | signFill));
        }
    }
    return FromUnsigned<T>(shifted);
}

HRESULT RightShiftExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                             PrimitiveValue &outputValue, std::string &output)
{
    return ShiftExpressionImpl(leftValue, rightValue, outputValue, output, ">>",
                               [](const auto &left, uint64_t right) { return ArithmeticRightShift(left, right); });
}

// Logical right shift (C# `>>>`).
template <typename T>
constexpr T LogicalRightShift(T value, uint64_t shift)
{
    using UnsignedT = std::make_unsigned_t<T>;
    return FromUnsigned<T>(static_cast<UnsignedT>(static_cast<UnsignedT>(value) >> shift));
}

HRESULT UnsignedRightShiftExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                                     PrimitiveValue &outputValue, std::string &output)
{
    return ShiftExpressionImpl(leftValue, rightValue, outputValue, output, ">>>",
                               [](const auto &left, uint64_t right) { return LogicalRightShift(left, right); });
}

// Helper template for bitwise operations (AND, OR, XOR)
template <typename BoolOp, typename BitwiseOp>
HRESULT BitwiseExpressionImpl(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                              PrimitiveValue &outputValue, std::string &output, std::string_view opName, BoolOp boolOp,
                              BitwiseOp bitwiseOp)
{
    HRESULT hr = S_OK;

    if (std::holds_alternative<bool>(leftValue) && std::holds_alternative<bool>(rightValue))
    {
        outputValue.emplace<bool>(boolOp(std::get<bool>(leftValue), std::get<bool>(rightValue)));
    }
    else if (std::holds_alternative<bool>(leftValue) ||
             std::holds_alternative<bool>(rightValue) ||
             std::holds_alternative<double>(leftValue) ||
             std::holds_alternative<double>(rightValue) ||
             std::holds_alternative<float>(leftValue) ||
             std::holds_alternative<float>(rightValue) ||
             (std::holds_alternative<uint64_t>(leftValue) && (std::holds_alternative<int8_t>(rightValue) ||
                                                              std::holds_alternative<int16_t>(rightValue) ||
                                                              std::holds_alternative<int32_t>(rightValue) ||
                                                              std::holds_alternative<int64_t>(rightValue))) ||
             (std::holds_alternative<uint64_t>(rightValue) && (std::holds_alternative<int8_t>(leftValue) ||
                                                               std::holds_alternative<int16_t>(leftValue) ||
                                                               std::holds_alternative<int32_t>(leftValue) ||
                                                               std::holds_alternative<int64_t>(leftValue))))
    {
        FillErrorOutput(opName, leftValue, rightValue, output);
        hr = E_INVALIDARG;
    }
    else if (std::holds_alternative<int64_t>(leftValue) ||
             std::holds_alternative<int64_t>(rightValue) ||
             (std::holds_alternative<uint32_t>(leftValue) && (std::holds_alternative<int8_t>(rightValue) ||
                                                              std::holds_alternative<int16_t>(rightValue) ||
                                                              std::holds_alternative<int32_t>(rightValue))) ||
             (std::holds_alternative<uint32_t>(rightValue) && (std::holds_alternative<int8_t>(leftValue) ||
                                                               std::holds_alternative<int16_t>(leftValue) ||
                                                               std::holds_alternative<int32_t>(leftValue))))
    {
        outputValue.emplace<int64_t>(
            bitwiseOp(ConvertToNumeric<int64_t>(leftValue), ConvertToNumeric<int64_t>(rightValue)));
    }
    else if (std::holds_alternative<uint64_t>(leftValue) || std::holds_alternative<uint64_t>(rightValue))
    {
        outputValue.emplace<uint64_t>(
            bitwiseOp(ConvertToNumeric<uint64_t>(leftValue), ConvertToNumeric<uint64_t>(rightValue)));
    }
    else if (std::holds_alternative<uint32_t>(leftValue) || std::holds_alternative<uint32_t>(rightValue))
    {
        outputValue.emplace<uint32_t>(
            bitwiseOp(ConvertToNumeric<uint32_t>(leftValue), ConvertToNumeric<uint32_t>(rightValue)));
    }
    else
    {
        outputValue.emplace<int32_t>(
            bitwiseOp(ConvertToNumeric<int32_t>(leftValue), ConvertToNumeric<int32_t>(rightValue)));
    }

    return hr;
}

HRESULT BitwiseAndExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                             PrimitiveValue &outputValue, std::string &output)
{
    return BitwiseExpressionImpl(leftValue, rightValue, outputValue, output, "&", [](bool left, bool right)
    { return left && right; }, [](const auto &left, const auto &right)
    {
        return left & right; // NOLINT(bugprone-signed-bitwise)
    });
}

HRESULT BitwiseOrExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                            PrimitiveValue &outputValue, std::string &output)
{
    return BitwiseExpressionImpl(leftValue, rightValue, outputValue, output, "|", [](bool left, bool right)
    { return left || right; }, [](const auto &left, const auto &right)
    {
        return left | right; // NOLINT(bugprone-signed-bitwise)
    });
}

HRESULT ExclusiveOrExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                              PrimitiveValue &outputValue, std::string &output)
{
    return BitwiseExpressionImpl(leftValue, rightValue, outputValue, output, "^", [](bool left, bool right)
    { return left ^ right; }, [](const auto &left, const auto &right)
    {
        return left ^ right; // NOLINT(bugprone-signed-bitwise)
    });
}

// Helper template for logical operations (AND, OR)
template <typename LogicalOp>
HRESULT LogicalExpressionImpl(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                              PrimitiveValue &outputValue, std::string &output, std::string_view opName, LogicalOp op)
{
    HRESULT hr = S_OK;

    if (std::holds_alternative<bool>(leftValue) && std::holds_alternative<bool>(rightValue))
    {
        outputValue.emplace<bool>(op(std::get<bool>(leftValue), std::get<bool>(rightValue)));
    }
    else if (std::holds_alternative<bool>(leftValue))
    {
        FillErrorOutput(opName, leftValue, rightValue, output);
        hr = E_INVALIDARG;
    }
    else
    {
        FillConvertErrorOutput(leftValue, output);
        hr = E_INVALIDARG;
    }

    return hr;
}

HRESULT LogicalAndExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                             PrimitiveValue &outputValue, std::string &output)
{
    return LogicalExpressionImpl(leftValue, rightValue, outputValue, output, "&&",
                                 [](bool left, bool right) { return left && right; });
}

HRESULT LogicalOrExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                            PrimitiveValue &outputValue, std::string &output)
{
    return LogicalExpressionImpl(leftValue, rightValue, outputValue, output, "||",
                                 [](bool left, bool right) { return left || right; });
}

// Helper template for equality operations (Equals, NotEquals)
template <typename CompareOp>
HRESULT EqualityExpressionImpl(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                               PrimitiveValue &outputValue, std::string &output, std::string_view opName,
                               CompareOp compareOp)
{
    HRESULT hr = S_OK;

    if (std::holds_alternative<bool>(leftValue) && std::holds_alternative<bool>(rightValue))
    {
        outputValue.emplace<bool>(compareOp(std::get<bool>(leftValue), std::get<bool>(rightValue)));
    }
    else if (std::holds_alternative<bool>(leftValue) || std::holds_alternative<bool>(rightValue))
    {
        FillErrorOutput(opName, leftValue, rightValue, output);
        hr = E_INVALIDARG;
    }
    else if ((std::holds_alternative<uint64_t>(leftValue) && (std::holds_alternative<int8_t>(rightValue) ||
                                                              std::holds_alternative<int16_t>(rightValue) ||
                                                              std::holds_alternative<int32_t>(rightValue) ||
                                                              std::holds_alternative<int64_t>(rightValue))) ||
             (std::holds_alternative<uint64_t>(rightValue) && (std::holds_alternative<int8_t>(leftValue) ||
                                                               std::holds_alternative<int16_t>(leftValue) ||
                                                               std::holds_alternative<int32_t>(leftValue) ||
                                                               std::holds_alternative<int64_t>(leftValue))))
    {
        FillAmbiguousErrorOutput(opName, leftValue, rightValue, output);
        hr = E_INVALIDARG;
    }
    else if (std::holds_alternative<double>(leftValue) || std::holds_alternative<double>(rightValue))
    {
        outputValue.emplace<bool>(compareOp(ConvertToNumeric<double>(leftValue), ConvertToNumeric<double>(rightValue)));
    }
    else if (std::holds_alternative<float>(leftValue) || std::holds_alternative<float>(rightValue))
    {
        outputValue.emplace<bool>(compareOp(ConvertToNumeric<float>(leftValue), ConvertToNumeric<float>(rightValue)));
    }
    else if (std::holds_alternative<uint64_t>(leftValue) || std::holds_alternative<uint64_t>(rightValue))
    {
        outputValue.emplace<bool>(
            compareOp(ConvertToNumeric<uint64_t>(leftValue), ConvertToNumeric<uint64_t>(rightValue)));
    }
    else
    {
        outputValue.emplace<bool>(
            compareOp(ConvertToNumeric<int64_t>(leftValue), ConvertToNumeric<int64_t>(rightValue)));
    }

    return hr;
}

HRESULT EqualsExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue, PrimitiveValue &outputValue,
                         std::string &output)
{
    return EqualityExpressionImpl(leftValue, rightValue, outputValue, output,
                                  "==", [](const auto &left, const auto &right) { return left == right; });
}

HRESULT NotEqualsExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                            PrimitiveValue &outputValue, std::string &output)
{
    return EqualityExpressionImpl(leftValue, rightValue, outputValue, output,
                                  "!=", [](const auto &left, const auto &right) { return left != right; });
}

// Helper template for comparison operations (<, >, <=, >=)
template <typename CompareOp>
HRESULT ComparisonExpressionImpl(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                                 PrimitiveValue &outputValue, std::string &output, std::string_view opName,
                                 CompareOp compareOp)
{
    HRESULT hr = S_OK;

    if (std::holds_alternative<bool>(leftValue) || std::holds_alternative<bool>(rightValue))
    {
        FillErrorOutput(opName, leftValue, rightValue, output);
        hr = E_INVALIDARG;
    }
    else if ((std::holds_alternative<uint64_t>(leftValue) && (std::holds_alternative<int8_t>(rightValue) ||
                                                              std::holds_alternative<int16_t>(rightValue) ||
                                                              std::holds_alternative<int32_t>(rightValue) ||
                                                              std::holds_alternative<int64_t>(rightValue))) ||
             (std::holds_alternative<uint64_t>(rightValue) && (std::holds_alternative<int8_t>(leftValue) ||
                                                               std::holds_alternative<int16_t>(leftValue) ||
                                                               std::holds_alternative<int32_t>(leftValue) ||
                                                               std::holds_alternative<int64_t>(leftValue))))
    {
        FillAmbiguousErrorOutput(opName, leftValue, rightValue, output);
        hr = E_INVALIDARG;
    }
    else if (std::holds_alternative<double>(leftValue) || std::holds_alternative<double>(rightValue))
    {
        outputValue.emplace<bool>(compareOp(ConvertToNumeric<double>(leftValue), ConvertToNumeric<double>(rightValue)));
    }
    else if (std::holds_alternative<float>(leftValue) || std::holds_alternative<float>(rightValue))
    {
        outputValue.emplace<bool>(compareOp(ConvertToNumeric<float>(leftValue), ConvertToNumeric<float>(rightValue)));
    }
    else if (std::holds_alternative<uint64_t>(leftValue) || std::holds_alternative<uint64_t>(rightValue))
    {
        outputValue.emplace<bool>(
            compareOp(ConvertToNumeric<uint64_t>(leftValue), ConvertToNumeric<uint64_t>(rightValue)));
    }
    else
    {
        outputValue.emplace<bool>(
            compareOp(ConvertToNumeric<int64_t>(leftValue), ConvertToNumeric<int64_t>(rightValue)));
    }

    return hr;
}

HRESULT LessThanExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                           PrimitiveValue &outputValue, std::string &output)
{
    return ComparisonExpressionImpl(leftValue, rightValue, outputValue, output, "<",
                                    [](const auto &left, const auto &right) { return left < right; });
}

HRESULT GreaterThanExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                              PrimitiveValue &outputValue, std::string &output)
{
    return ComparisonExpressionImpl(leftValue, rightValue, outputValue, output, ">",
                                    [](const auto &left, const auto &right) { return left > right; });
}

HRESULT LessThanOrEqualExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                                  PrimitiveValue &outputValue, std::string &output)
{
    return ComparisonExpressionImpl(leftValue, rightValue, outputValue, output,
                                    "<=", [](const auto &left, const auto &right) { return left <= right; });
}

HRESULT GreaterThanOrEqualExpression(const PrimitiveValue &leftValue, const PrimitiveValue &rightValue,
                                     PrimitiveValue &outputValue, std::string &output)
{
    return ComparisonExpressionImpl(leftValue, rightValue, outputValue, output,
                                    ">=", [](const auto &left, const auto &right) { return left >= right; });
}

} // unnamed namespace

HRESULT CalculateBinary(Parser::SyntaxKind kind, ICorDebugThread *pThread, ICorDebugValue *pInputValue1,
                        ICorDebugValue *pInputValue2, ICorDebugValue **ppResultValue, std::string &output)
{
    HRESULT hr = S_OK;
    PrimitiveValue leftValue;
    IfFailRet(GetPrimitiveData(pInputValue1, leftValue));
    PrimitiveValue rightValue;
    IfFailRet(GetPrimitiveData(pInputValue2, rightValue));

    PrimitiveValue outputValue;

    switch (kind)
    {
        case Parser::SyntaxKind::AddExpression:
            IfFailRet(AddExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::SubtractExpression:
            IfFailRet(SubtractExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::MultiplyExpression:
            IfFailRet(MultiplyExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::DivideExpression:
            IfFailRet(DivideExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::ModuloExpression:
            IfFailRet(ModuloExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::LeftShiftExpression:
            IfFailRet(LeftShiftExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::RightShiftExpression:
            IfFailRet(RightShiftExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::UnsignedRightShiftExpression:
            IfFailRet(UnsignedRightShiftExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::BitwiseAndExpression:
            IfFailRet(BitwiseAndExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::BitwiseOrExpression:
            IfFailRet(BitwiseOrExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::ExclusiveOrExpression:
            IfFailRet(ExclusiveOrExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::LogicalAndExpression:
            IfFailRet(LogicalAndExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::LogicalOrExpression:
            IfFailRet(LogicalOrExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::EqualsExpression:
            IfFailRet(EqualsExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::NotEqualsExpression:
            IfFailRet(NotEqualsExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::LessThanExpression:
            IfFailRet(LessThanExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::GreaterThanExpression:
            IfFailRet(GreaterThanExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::LessThanOrEqualExpression:
            IfFailRet(LessThanOrEqualExpression(leftValue, rightValue, outputValue, output));
            break;
        case Parser::SyntaxKind::GreaterThanOrEqualExpression:
            IfFailRet(GreaterThanOrEqualExpression(leftValue, rightValue, outputValue, output));
            break;
        default:
            output = "Unknown binary operator.";
            return E_INVALIDARG;
    }

    return CreateICorValue(pThread, outputValue, ppResultValue);
}

} // namespace DNCDbg::PrimitiveTypes
