// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/primitivetypes/types.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include <limits>
#include <type_traits>

namespace DNCDbg::PrimitiveTypes
{

namespace
{

// https://docs.microsoft.com/en-us/dotnet/csharp/language-reference/language-specification/conversions#implicit-numeric-conversions
template <typename From, typename To>
constexpr bool IsImplicitCastable()
{
    if constexpr (std::is_same_v<From, To>)
    {
        return true;
    }

    if constexpr (std::is_same_v<From, std::monostate> || std::is_same_v<To, std::monostate>)
    {
        return false;
    }

    if constexpr (std::is_same_v<From, bool> || std::is_same_v<To, bool>)
    {
        return false;
    }

    if constexpr (std::is_same_v<From, WCHAR>)
    {
        return std::is_same_v<To, uint16_t> ||
               std::is_same_v<To, int32_t> ||
               std::is_same_v<To, uint32_t> ||
               std::is_same_v<To, int64_t> ||
               std::is_same_v<To, uint64_t> ||
               std::is_same_v<To, float> ||
               std::is_same_v<To, double>;
    }
    if constexpr (std::is_same_v<To, WCHAR>)
    {
        return false;
    }

    if constexpr (std::is_integral_v<From> && std::is_integral_v<To>)
    {
        if constexpr (std::is_signed_v<From> && std::is_unsigned_v<To>)
        {
            return false;
        }

        if constexpr (std::is_unsigned_v<From> && std::is_signed_v<To>)
        {
            return sizeof(To) > sizeof(From);
        }

        return sizeof(To) >= sizeof(From);
    }

    if constexpr (std::is_integral_v<From> && std::is_floating_point_v<To>)
    {
        return true;
    }

    if constexpr (std::is_floating_point_v<From> && std::is_integral_v<To>)
    {
        return false;
    }

    if constexpr (std::is_floating_point_v<From> && std::is_floating_point_v<To>)
    {
        return sizeof(To) >= sizeof(From);
    }

    return false;
}

} // unnamed namespace

HRESULT ForceCastToUint(ICorDebugValue *pInputValue, uint32_t &number)
{
    HRESULT hr = S_OK;

    BOOL isNull = FALSE;
    ToRelease<ICorDebugValue> trValue;
    IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(pInputValue, &trValue, &isNull));
    if (isNull == TRUE)
    {
        return E_INVALIDARG;
    }

    PrimitiveValue primValue;
    IfFailRet(GetPrimitiveData(trValue, primValue));

    return std::visit([&](const auto &arg) -> HRESULT
    {
        using T = std::decay_t<decltype(arg)>;

        if constexpr (std::is_same_v<T, std::monostate> || std::is_same_v<T, bool> || std::is_floating_point_v<T>)
        {
            return E_INVALIDARG;
        }
        else
        {
            if constexpr (std::is_signed_v<T>)
            {
                if (arg < 0)
                {
                    return E_INVALIDARG;
                }
            }

            if constexpr (sizeof(T) > sizeof(uint32_t))
            {
                if (arg > static_cast<T>(std::numeric_limits<uint32_t>::max()))
                {
                    return E_INVALIDARG;
                }
            }

            number = static_cast<uint32_t>(arg); // NOLINT(bugprone-signed-char-misuse,cert-str34-c)
            return S_OK;
        }
    }, primValue);
}

// https://docs.microsoft.com/en-us/dotnet/csharp/language-reference/builtin-types/integral-numeric-types#integer-literals
// If the compiler determines the type of an integer literal as int and the value
// represented by the literal is within the range of the destination type, the value
// can be implicitly converted to sbyte, byte, short, ushort, uint, ulong, nint, or nuint.
// In addition, a constant expression of type long can be implicitly converted to ulong,
// provided its value is non-negative (implicit constant expression conversions, ECMA-334).
HRESULT ImplicitCastLiteral(ICorDebugValue *pSrcValue, ICorDebugValue *pDstValue)
{
    HRESULT hr = S_OK;

    CorElementType elemSrcType = ELEMENT_TYPE_MAX;
    IfFailRet(pSrcValue->GetType(&elemSrcType));
    if (elemSrcType != ELEMENT_TYPE_I4 && elemSrcType != ELEMENT_TYPE_I8)
    {
        return E_INVALIDARG;
    }

    CorElementType elemDstType = ELEMENT_TYPE_MAX;
    IfFailRet(pDstValue->GetType(&elemDstType));

    // A long constant expression can be implicitly converted only to ulong (non-negative
    // value), float or double; long -> long is an identity conversion.
    if (elemSrcType == ELEMENT_TYPE_I8 &&
        elemDstType != ELEMENT_TYPE_I8 &&
        elemDstType != ELEMENT_TYPE_U8 &&
        elemDstType != ELEMENT_TYPE_R4 &&
        elemDstType != ELEMENT_TYPE_R8)
    {
        return E_INVALIDARG;
    }

    ToRelease<ICorDebugGenericValue> trSrcGenValue;
    IfFailRet(pSrcValue->QueryInterface(IID_ICorDebugGenericValue, reinterpret_cast<void **>(&trSrcGenValue)));
    ToRelease<ICorDebugGenericValue> trDstGenValue;
    IfFailRet(pDstValue->QueryInterface(IID_ICorDebugGenericValue, reinterpret_cast<void **>(&trDstGenValue)));

    int64_t srcData = 0;
    if (elemSrcType == ELEMENT_TYPE_I4)
    {
        int32_t srcData32 = 0;
        IfFailRet(trSrcGenValue->GetValue(&srcData32));
        srcData = srcData32;
    }
    else
    {
        IfFailRet(trSrcGenValue->GetValue(&srcData));
    }

    const auto checkAndWrite = [&](auto typeDummy) -> HRESULT
    {
        using T = decltype(typeDummy);

        if constexpr (std::is_floating_point_v<T>)
        {
            T casted = static_cast<T>(srcData);
            return trDstGenValue->SetValue(&casted);
        }
        else
        {
            if constexpr (std::is_unsigned_v<T>)
            {
                if (srcData < 0)
                {
                    return E_INVALIDARG;
                }
            }

            if constexpr (sizeof(T) < sizeof(int32_t))
            {
                if (srcData > static_cast<int64_t>(std::numeric_limits<T>::max()) ||
                    srcData < static_cast<int64_t>(std::numeric_limits<T>::min()))
                {
                    return E_INVALIDARG;
                }
            }

            T casted = static_cast<T>(srcData);
            return trDstGenValue->SetValue(&casted);
        }
    };

    switch (elemDstType)
    {
        case ELEMENT_TYPE_I1:
            return checkAndWrite(int8_t{0});
        case ELEMENT_TYPE_U1:
            return checkAndWrite(uint8_t{0});
        case ELEMENT_TYPE_I2:
            return checkAndWrite(int16_t{0});
        case ELEMENT_TYPE_U2:
            return checkAndWrite(uint16_t{0});
        case ELEMENT_TYPE_I4:
            return checkAndWrite(int32_t{0});
        case ELEMENT_TYPE_U4:
            return checkAndWrite(uint32_t{0});
        case ELEMENT_TYPE_I8:
            return checkAndWrite(int64_t{0});
        case ELEMENT_TYPE_U8:
            return checkAndWrite(uint64_t{0});
        case ELEMENT_TYPE_R4:
            return checkAndWrite(float{0});
        case ELEMENT_TYPE_R8:
            return checkAndWrite(double{0});
        default:
            return E_INVALIDARG;
    }
}

HRESULT ImplicitCast(ICorDebugValue *pSrcValue, ICorDebugValue *pDstValue)
{
    HRESULT hr = S_OK;

    CorElementType elemDstType = ELEMENT_TYPE_MAX;
    IfFailRet(pDstValue->GetType(&elemDstType));

    PrimitiveValue primSrcValue;
    IfFailRet(GetPrimitiveData(pSrcValue, primSrcValue));

    ToRelease<ICorDebugGenericValue> trDstGenValue;
    IfFailRet(pDstValue->QueryInterface(IID_ICorDebugGenericValue, reinterpret_cast<void **>(&trDstGenValue)));

    return std::visit([&](const auto &src) -> HRESULT
    {
        using FromType = std::decay_t<decltype(src)>;

        // Each (source, destination) pair is validated at compile time by IsImplicitCastable<>.
        // Pairs that are not implicitly convertible compile to a plain E_INVALIDARG return,
        // so no runtime conversion or COM write is performed for them.
        const auto castAndWrite = [&](auto typeDummy) -> HRESULT
        {
            using ToType = decltype(typeDummy);

            if constexpr (IsImplicitCastable<FromType, ToType>())
            {
                auto castedValue = static_cast<ToType>(src); // NOLINT(bugprone-signed-char-misuse,cert-str34-c)
                return trDstGenValue->SetValue(&castedValue);
            }
            else
            {
                return E_INVALIDARG;
            }
        };

        switch (elemDstType)
        {
            case ELEMENT_TYPE_BOOLEAN:
                return castAndWrite(bool{false});
            case ELEMENT_TYPE_CHAR:
                return castAndWrite(WCHAR{0});
            case ELEMENT_TYPE_I1:
                return castAndWrite(int8_t{0});
            case ELEMENT_TYPE_U1:
                return castAndWrite(uint8_t{0});
            case ELEMENT_TYPE_I2:
                return castAndWrite(int16_t{0});
            case ELEMENT_TYPE_U2:
                return castAndWrite(uint16_t{0});
            case ELEMENT_TYPE_I4:
                return castAndWrite(int32_t{0});
            case ELEMENT_TYPE_U4:
                return castAndWrite(uint32_t{0});
            case ELEMENT_TYPE_I8:
                return castAndWrite(int64_t{0});
            case ELEMENT_TYPE_U8:
                return castAndWrite(uint64_t{0});
            case ELEMENT_TYPE_R4:
                return castAndWrite(float{0});
            case ELEMENT_TYPE_R8:
                return castAndWrite(double{0});
            default:
                return E_INVALIDARG;
        }
    }, primSrcValue);
}

} // namespace DNCDbg::PrimitiveTypes
