// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef DEBUGGER_EVALUATION_EVALHELPERS_VALUE_H
#define DEBUGGER_EVALUATION_EVALHELPERS_VALUE_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/types.h"
#include <cstdint>
#include <vector>

namespace dncdbg::EvalValueHelpers
{

// From strike.cpp
// Follow references and unbox values until a null reference or an object value is reached.
// When `pIsNull` is non-null, it receives TRUE if the walk was stopped by a null reference.
HRESULT DereferenceAndUnboxValue(ICorDebugValue *pValue, ICorDebugValue **ppOutputValue, BOOL *pIsNull = nullptr);

// Get the `value` and `hasValue` fields of System.Nullable<T>. Both output values are reset to nullptr
// on entry; the call fails unless both fields are found.
HRESULT GetNullableValue(ICorDebugValue *pValue, ICorDebugValue **ppValueValue, ICorDebugValue **ppHasValueValue);
// Same as above, but the `hasValue` field is read into `hasValue` instead of being returned.
HRESULT GetNullableValue(ICorDebugValue *pValue, ICorDebugValue **ppValueValue, bool &hasValue);

// Get the `Value` property of a dictionary item (System.Collections.Generic.KeyValuePair`2).
// `ppItemValue` is reset to nullptr on entry.
HRESULT GetDictionaryItemValue(ICorDebugThread *pThread, ICorDebugValue *pValue,
                               FormatSpecifier specifier, ICorDebugValue **ppItemValue);

// Get the array element at `indexes`, which must hold one index per array rank.
// The indexes are not modified: the non-const reference is required by ICorDebugArrayValue::GetElement().
HRESULT GetArrayElement(ICorDebugValue *pInputValue, std::vector<uint32_t> &indexes, ICorDebugValue **ppResultValue);

// Check whether the base type is System.Enum.
[[nodiscard]] bool IsEnumeration(ICorDebugType *pInputType);
[[nodiscard]] bool IsEnumeration(ICorDebugValue *pInputValue);

} // namespace dncdbg::EvalValueHelpers

#endif // DEBUGGER_EVALUATION_EVALHELPERS_VALUE_H
