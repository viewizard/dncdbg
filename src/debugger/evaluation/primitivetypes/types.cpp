// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/primitivetypes/types.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include <array>
#include <cassert>
#include <charconv>
#include <cstddef>
#include <system_error>
#include <type_traits>

namespace DNCDbg::PrimitiveTypes
{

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

HRESULT GetPrimitiveData(ICorDebugValue *pValue, PrimitiveValue &primValue)
{
    HRESULT hr = S_OK;

    CorElementType elemType = ELEMENT_TYPE_MAX;
    IfFailRet(pValue->GetType(&elemType));

    if (!IsPrimitiveType(elemType))
    {
        return E_INVALIDARG;
    }

    ToRelease<ICorDebugGenericValue> trGenValue;
    IfFailRet(pValue->QueryInterface(IID_ICorDebugGenericValue, reinterpret_cast<void **>(&trGenValue)));

    if (elemType == ELEMENT_TYPE_BOOLEAN)
    {
        uint8_t boolValue = 0;
        IfFailRet(trGenValue->GetValue(&boolValue));
        primValue.emplace<bool>(boolValue != 0);
        return S_OK;
    }

    const auto readValue = [&](auto typeDummy) -> HRESULT
    {
        using T = decltype(typeDummy);

        T value{};
        IfFailRet(trGenValue->GetValue(&value));

        primValue.emplace<T>(value);
        return S_OK;
    };

    switch (elemType)
    {
        case ELEMENT_TYPE_CHAR:
            return readValue(WCHAR{0});
        case ELEMENT_TYPE_U1:
            return readValue(uint8_t{0});
        case ELEMENT_TYPE_I1:
            return readValue(int8_t{0});
        case ELEMENT_TYPE_U2:
            return readValue(uint16_t{0});
        case ELEMENT_TYPE_I2:
            return readValue(int16_t{0});
        case ELEMENT_TYPE_U4:
            return readValue(uint32_t{0});
        case ELEMENT_TYPE_I4:
            return readValue(int32_t{0});
        case ELEMENT_TYPE_U8:
            return readValue(uint64_t{0});
        case ELEMENT_TYPE_I8:
            return readValue(int64_t{0});
        case ELEMENT_TYPE_R4:
            return readValue(float{0});
        case ELEMENT_TYPE_R8:
            return readValue(double{0});
        default:
            return E_INVALIDARG;
    }
}

CorElementType GetCorElementType(const PrimitiveValue &primValue) noexcept
{
    return std::visit([](const auto &arg) -> CorElementType
    {
        using T = std::decay_t<decltype(arg)>;

        if constexpr (std::is_same_v<T, bool>)
        {
            return ELEMENT_TYPE_BOOLEAN;
        }
        else if constexpr (std::is_same_v<T, WCHAR>)
        {
            return ELEMENT_TYPE_CHAR;
        }
        else if constexpr (std::is_same_v<T, uint8_t>)
        {
            return ELEMENT_TYPE_U1;
        }
        else if constexpr (std::is_same_v<T, int8_t>)
        {
            return ELEMENT_TYPE_I1;
        }
        else if constexpr (std::is_same_v<T, uint16_t>)
        {
            return ELEMENT_TYPE_U2;
        }
        else if constexpr (std::is_same_v<T, int16_t>)
        {
            return ELEMENT_TYPE_I2;
        }
        else if constexpr (std::is_same_v<T, uint32_t>)
        {
            return ELEMENT_TYPE_U4;
        }
        else if constexpr (std::is_same_v<T, int32_t>)
        {
            return ELEMENT_TYPE_I4;
        }
        else if constexpr (std::is_same_v<T, uint64_t>)
        {
            return ELEMENT_TYPE_U8;
        }
        else if constexpr (std::is_same_v<T, int64_t>)
        {
            return ELEMENT_TYPE_I8;
        }
        else if constexpr (std::is_same_v<T, float>)
        {
            return ELEMENT_TYPE_R4;
        }
        else if constexpr (std::is_same_v<T, double>)
        {
            return ELEMENT_TYPE_R8;
        }
        else
        {
            return ELEMENT_TYPE_MAX;
        }
    }, primValue);
}

std::string_view GetManagedTypeName(const PrimitiveValue &primValue) noexcept
{
    return std::visit([](const auto &arg) -> std::string_view
    {
        using T = std::decay_t<decltype(arg)>;

        if constexpr (std::is_same_v<T, bool>)
        {
            return "bool";
        }
        else if constexpr (std::is_same_v<T, WCHAR>)
        {
            return "char";
        }
        else if constexpr (std::is_same_v<T, uint8_t>)
        {
            return "byte";
        }
        else if constexpr (std::is_same_v<T, int8_t>)
        {
            return "sbyte";
        }
        else if constexpr (std::is_same_v<T, uint16_t>)
        {
            return "ushort";
        }
        else if constexpr (std::is_same_v<T, int16_t>)
        {
            return "short";
        }
        else if constexpr (std::is_same_v<T, uint32_t>)
        {
            return "uint";
        }
        else if constexpr (std::is_same_v<T, int32_t>)
        {
            return "int";
        }
        else if constexpr (std::is_same_v<T, uint64_t>)
        {
            return "ulong";
        }
        else if constexpr (std::is_same_v<T, int64_t>)
        {
            return "long";
        }
        else if constexpr (std::is_same_v<T, float>)
        {
            return "float";
        }
        else if constexpr (std::is_same_v<T, double>)
        {
            return "double";
        }
        else
        {
            return "Unknown Type";
        }
    }, primValue);
}

std::string ToString(const PrimitiveValue &primValue)
{
    return std::visit([](const auto &arg) -> std::string
    {
        using T = std::decay_t<decltype(arg)>;

        if constexpr (std::is_same_v<T, std::monostate>)
        {
            assert(false && "value not properly initialized.");
            return {};
        }
        else if constexpr (std::is_same_v<T, bool>)
        {
            return arg ? "True" : "False";
        }
        else if constexpr (std::is_same_v<T, WCHAR>)
        {
            const std::array<WCHAR, 2> chars{arg, WCHAR{0}};
            return ToUtf8(chars.data());
        }
        else
        {
            constexpr size_t maxTextLength = 48;
            std::array<char, maxTextLength> buffer{};

            const auto [pEnd, ec] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), arg);

            if (ec == std::errc{})
            {
                return std::string(buffer.data(), pEnd);
            }

            return std::to_string(arg);
        }
    }, primValue);
}

HRESULT CreateICorValue(ICorDebugThread *pThread, CorElementType elemType, void *pValueData, ICorDebugValue **ppValue)
{
    HRESULT hr = S_OK;
    ToRelease<ICorDebugEval> trEval;
    IfFailRet(pThread->CreateEval(&trEval));

    ToRelease<ICorDebugValue> trValue;
    IfFailRet(trEval->CreateValue(elemType, nullptr, &trValue));

    if (pValueData != nullptr)
    {
        ToRelease<ICorDebugGenericValue> trGenValue;
        IfFailRet(trValue->QueryInterface(IID_ICorDebugGenericValue, reinterpret_cast<void **>(&trGenValue)));
        IfFailRet(trGenValue->SetValue(pValueData));
    }

    *ppValue = trValue.Detach();
    return S_OK;
}

HRESULT CreateICorValue(ICorDebugThread *pThread, PrimitiveValue &primValue, ICorDebugValue **ppValue)
{
    if (std::holds_alternative<std::monostate>(primValue))
    {
        assert(false && "primValue not properly initialized.");
        return E_INVALIDARG;
    }

    const bool *pBoolValue = std::get_if<bool>(&primValue);
    if (pBoolValue != nullptr)
    {
        uint8_t boolValue = *pBoolValue ? 1 : 0;
        return CreateICorValue(pThread, ELEMENT_TYPE_BOOLEAN, &boolValue, ppValue);
    }

    const CorElementType elemType = GetCorElementType(primValue);
    return std::visit([&](auto &arg) -> HRESULT { return CreateICorValue(pThread, elemType, &arg, ppValue); },
                      primValue);
}

} // namespace DNCDbg::PrimitiveTypes
