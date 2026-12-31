// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "metadata/enumerations.h"
#include "metadata/metadataname.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <cstddef>
#include <string>
#include <utility>

namespace DNCDbg::EvalValueHelpers
{

namespace
{

// Field names of System.Nullable<T> as constexpr views, so no length is computed for each metadata field.
constexpr WSTRING_VIEW nullableValueFieldName = W("value");
constexpr WSTRING_VIEW nullableHasValueFieldName = W("hasValue");

} // unnamed namespace

// From strike.cpp
HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull)
{
    *ppOutputValue = nullptr;
    if (pIsNull != nullptr)
    {
        *pIsNull = FALSE;
    }

    pValue->AddRef();
    ToRelease<ICorDebugValue> trCurrentValue(pValue);
    HRESULT hr = S_OK;

    while (true)
    {
        ToRelease<ICorDebugReferenceValue> trReferenceValue;
        if (SUCCEEDED(trCurrentValue->QueryInterface(IID_ICorDebugReferenceValue,
                                                     reinterpret_cast<void **>(&trReferenceValue))))
        {
            BOOL isNull = FALSE;
            IfFailRet(trReferenceValue->IsNull(&isNull));
            if (isNull == TRUE)
            {
                if (pIsNull != nullptr)
                {
                    *pIsNull = TRUE;
                }
                break; // unboxed until null reference
            }

            ToRelease<ICorDebugValue> trDereferencedValue;
            IfFailRet(trReferenceValue->Dereference(&trDereferencedValue));
            if (trDereferencedValue == nullptr)
            {
                return E_FAIL;
            }

            trCurrentValue = std::move(trDereferencedValue);
            continue;
        }

        ToRelease<ICorDebugBoxValue> trBoxedValue;
        if (SUCCEEDED(trCurrentValue->QueryInterface(IID_ICorDebugBoxValue, reinterpret_cast<void **>(&trBoxedValue))))
        {
            ToRelease<ICorDebugObjectValue> trUnboxedValue;
            IfFailRet(trBoxedValue->GetObject(&trUnboxedValue));
            if (trUnboxedValue == nullptr)
            {
                return E_FAIL;
            }

            // ToRelease does not take over a pointer of another type, so the value interface of the object value is
            // requested by QueryInterface(), which takes a reference of its own.
            trCurrentValue.Free();
            IfFailRet(trUnboxedValue->QueryInterface(IID_ICorDebugValue, reinterpret_cast<void **>(&trCurrentValue)));
            continue;
        }

        break; // unboxed until object
    }

    *ppOutputValue = trCurrentValue.Detach();
    return S_OK;
}

HRESULT GetNullableValue(ICorDebugValue *pValue, ICorDebugValue **ppValueValue, ICorDebugValue **ppHasValueValue)
{
    *ppValueValue = nullptr;
    *ppHasValueValue = nullptr;

    HRESULT hr = S_OK;

    // The metadata walk and the field reads must refer to the same object value, so unbox it first.
    ToRelease<ICorDebugValue> trUnboxedValue;
    IfFailRet(DereferenceAndUnboxValue(pValue, &trUnboxedValue));

    ToRelease<ICorDebugValue2> trValue2;
    IfFailRet(trUnboxedValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trValue2)));
    ToRelease<ICorDebugType> trType;
    IfFailRet(trValue2->GetExactType(&trType));
    if (trType == nullptr)
    {
        return E_FAIL;
    }

    ToRelease<ICorDebugClass> trClass;
    IfFailRet(trType->GetClass(&trClass));
    if (trClass == nullptr)
    {
        return E_FAIL;
    }

    ToRelease<ICorDebugModule> trModule;
    IfFailRet(trClass->GetModule(&trModule));
    mdTypeDef currentTypeDef = mdTypeDefNil;
    IfFailRet(trClass->GetToken(&currentTypeDef));
    ToRelease<IMetaDataImport> trMDImport;
    IfFailRet(trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

    ToRelease<ICorDebugObjectValue> trObjValue;
    IfFailRet(trUnboxedValue->QueryInterface(IID_ICorDebugObjectValue, reinterpret_cast<void **>(&trObjValue)));

    ToRelease<ICorDebugValue> trValueValue;
    ToRelease<ICorDebugValue> trHasValueValue;
    IfFailRet(MetadataEnumerations::ForEachField(trMDImport, currentTypeDef, [&](mdFieldDef fieldDef) -> HRESULT
    {
        const auto readFieldName = [&](WCHAR *pBuffer, ULONG size, ULONG *pNeeded) -> HRESULT
        {
            return trMDImport->GetFieldProps(fieldDef, nullptr, pBuffer, size, pNeeded, nullptr, nullptr, nullptr,
                                             nullptr, nullptr, nullptr);
        };

        // The field name is compared right after the metadata read, so the common case needs a single metadata
        // call and no heap allocation per field.
        bool isValueField = false;
        bool isHasValueField = false;
        IfFailRet(MetadataName::ReadName(readFieldName, [&](const WCHAR *pName, size_t length)
        {
            const WSTRING_VIEW fieldName(pName, length);
            isValueField = (fieldName == nullableValueFieldName);
            isHasValueField = (fieldName == nullableHasValueFieldName);
        }));

        // System.Nullable<T> declares each field once, so a field name declared more than once fails the call.
        // https://github.com/dotnet/runtime/blob/adba54da2298de9c715922b506bfe17a974a3650/src/libraries/System.Private.CoreLib/src/System/Nullable.cs#L24
        if (isValueField)
        {
            if (trValueValue != nullptr)
            {
                return E_FAIL;
            }

            IfFailRet(trObjValue->GetFieldValue(trClass, fieldDef, &trValueValue));
        }

        // https://github.com/dotnet/runtime/blob/adba54da2298de9c715922b506bfe17a974a3650/src/libraries/System.Private.CoreLib/src/System/Nullable.cs#L23
        if (isHasValueField)
        {
            if (trHasValueValue != nullptr)
            {
                return E_FAIL;
            }

            IfFailRet(trObjValue->GetFieldValue(trClass, fieldDef, &trHasValueValue));
        }

        if (trValueValue != nullptr && trHasValueValue != nullptr)
        {
            return S_CAN_EXIT; // Fast exit from the loop, since both fields are found.
        }

        return S_OK; // Return success to continue walking.
    }));

    if (trValueValue == nullptr || trHasValueValue == nullptr)
    {
        return E_FAIL;
    }

    *ppValueValue = trValueValue.Detach();
    *ppHasValueValue = trHasValueValue.Detach();

    return S_OK;
}

HRESULT GetNullableValue(ICorDebugValue *pValue, ICorDebugValue **ppValueValue, bool &hasValue)
{
    *ppValueValue = nullptr;
    hasValue = false;

    HRESULT hr = S_OK;

    ToRelease<ICorDebugValue> trValueValue;
    ToRelease<ICorDebugValue> trHasValueValue;
    IfFailRet(GetNullableValue(pValue, &trValueValue, &trHasValueValue));

    // The `hasValue` field is a bool, so its value is always a generic value: no reference or box to unwrap.
    ToRelease<ICorDebugGenericValue> trGenericValue;
    IfFailRet(trHasValueValue->QueryInterface(IID_ICorDebugGenericValue, reinterpret_cast<void **>(&trGenericValue)));

    uint8_t boolHasValue = 0;
    uint32_t cbSize = 0;
    IfFailRet(trGenericValue->GetSize(&cbSize));
    if (cbSize != sizeof(boolHasValue))
    {
        return E_FAIL;
    }

    IfFailRet(trGenericValue->GetValue(&boolHasValue));

    // Any non-zero byte is true, the same way the value printer treats a bool value.
    hasValue = (boolHasValue != 0);
    *ppValueValue = trValueValue.Detach();

    return S_OK;
}

HRESULT GetDictionaryItemValue(ICorDebugThread *pThread, ICorDebugValue *pValue, FormatSpecifier specifier,
                               ICorDebugValue **ppItemValue)
{
    *ppItemValue = nullptr;

    HRESULT hr = S_OK;

    IfFailRet(Walkers::WalkMembers(pValue, pThread, FrameLevel{0}, false, specifier,
                                   [&](ICorDebugType *, bool isStatic, const std::string &name,
                                       const Walkers::GetValueCallback &getValue, Walkers::SetterData *,
                                       std::string *) -> HRESULT
    {
        if (isStatic || name != "Value")
        {
            return S_OK; // Return success to continue walking.
        }

        IfFailRet(getValue(ppItemValue, nullptr));
        return S_CAN_EXIT; // Fast exit from the loop, since we already found the item value.
    }));

    return (*ppItemValue == nullptr) ? E_FAIL : S_OK;
}

HRESULT GetArrayElement(ICorDebugValue *pInputValue, std::vector<uint32_t> &indexes, ICorDebugValue **ppResultValue)
{
    *ppResultValue = nullptr;

    HRESULT hr = S_OK;

    if (indexes.empty())
    {
        return E_FAIL;
    }

    ToRelease<ICorDebugArrayValue> trArrayVal;
    IfFailRet(pInputValue->QueryInterface(IID_ICorDebugArrayValue, reinterpret_cast<void **>(&trArrayVal)));

    uint32_t nRank = 0;
    IfFailRet(trArrayVal->GetRank(&nRank));

    if (indexes.size() != nRank)
    {
        return E_FAIL;
    }

    // The rank is validated above, so it is passed as the index count directly.
    return trArrayVal->GetElement(nRank, indexes.data(), ppResultValue);
}

bool IsEnumeration(ICorDebugType *pInputType)
{
    // Only class and value types can have System.Enum as the base type, so any other element type
    // (for example, primitive, string, array, pointer or generic parameter) is rejected here
    // without any debugger and metadata calls.
    CorElementType elemType = ELEMENT_TYPE_MAX;
    if (FAILED(pInputType->GetType(&elemType)) ||
        (elemType != ELEMENT_TYPE_VALUETYPE && elemType != ELEMENT_TYPE_CLASS))
    {
        return false;
    }

    mdTypeDef systemEnumTypeDef = mdTypeDefNil;
    CORDB_ADDRESS systemEnumModAddress = 0;
    ToRelease<ICorDebugClass> trEnumClass;
    ToRelease<ICorDebugModule> trEnumModule;
    if (FAILED(SystemTypes::GetClass(SystemTypes::SystemType::Enum, &trEnumClass)) ||
        FAILED(trEnumClass->GetModule(&trEnumModule)) ||
        FAILED(trEnumClass->GetToken(&systemEnumTypeDef)) ||
        FAILED(trEnumModule->GetBaseAddress(&systemEnumModAddress)))
    {
        return false;
    }

    ToRelease<ICorDebugType> trBaseType;
    ToRelease<ICorDebugClass> trBaseClass;
    ToRelease<ICorDebugModule> trModule;
    CORDB_ADDRESS modAddress = 0;
    mdTypeDef typeDef = mdTypeDefNil;
    return SUCCEEDED(pInputType->GetBase(&trBaseType)) &&
           trBaseType != nullptr &&
           SUCCEEDED(trBaseType->GetClass(&trBaseClass)) &&
           trBaseClass != nullptr &&
           SUCCEEDED(trBaseClass->GetModule(&trModule)) &&
           trModule != nullptr &&
           SUCCEEDED(trModule->GetBaseAddress(&modAddress)) &&
           modAddress == systemEnumModAddress &&
           SUCCEEDED(trBaseClass->GetToken(&typeDef)) &&
           typeDef == systemEnumTypeDef;
}

bool IsEnumeration(ICorDebugValue *pInputValue)
{
    BOOL isNull = FALSE;
    ToRelease<ICorDebugValue> trValue;
    if (FAILED(DereferenceAndUnboxValue(pInputValue, &trValue, &isNull)) || isNull == TRUE)
    {
        return false;
    }

    ToRelease<ICorDebugValue2> trValue2;
    if (FAILED(trValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trValue2))))
    {
        return false;
    }

    ToRelease<ICorDebugType> trType;
    if (FAILED(trValue2->GetExactType(&trType)) || trType == nullptr)
    {
        return false;
    }

    return IsEnumeration(trType);
}

} // namespace DNCDbg::EvalValueHelpers
