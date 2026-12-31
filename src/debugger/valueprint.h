// Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef DEBUGGER_VALUEPRINT_H
#define DEBUGGER_VALUEPRINT_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/types.h"
#include <string>

namespace DNCDbg
{

HRESULT PrintValue(ICorDebugThread *pThread, ICorDebugValue *pInputValue, FormatSpecifier specifier,
                   std::string &output);
HRESULT PrintStringValue(ICorDebugValue *pValue, std::string &output);

} // namespace DNCDbg

#endif // DEBUGGER_VALUEPRINT_H
