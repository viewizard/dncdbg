// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef DEBUGGER_EVALUATION_EVALHELPERS_EVALEXEC_H
#define DEBUGGER_EVALUATION_EVALHELPERS_EVALEXEC_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "metadata/sigparse.h"
#include "types/types.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include <string>
#include <vector>

namespace DNCDbg::EvalExec
{

HRESULT CallFunction(ICorDebugThread *pThread, ICorDebugFunction *pFunc, ICorDebugType *pArgType,
                     std::vector<ToRelease<ICorDebugType>> *pTrMethodGenericTypes, ICorDebugValue **ppArgsValue,
                     uint32_t argsValueCount, FormatSpecifier specifier, ICorDebugValue **ppEvalResult);

HRESULT CallOverriddenToString(ICorDebugThread *pThread, ICorDebugValue *pInputValue, FormatSpecifier specifier,
                               std::string &output);

HRESULT CallConstructor(ICorDebugThread *pThread, ICorDebugFunction *pConstrFunc,
                        std::vector<ToRelease<ICorDebugType>> &trTypeParams, ICorDebugValue **ppArgsValue,
                        uint32_t argsValueCount, ICorDebugValue **ppEvalResult);

HRESULT CallStaticConstructor(ICorDebugThread *pThread, ICorDebugType *pType, FormatSpecifier specifier);

HRESULT CreateArray(ICorDebugThread *pThread, ICorDebugType *pElementType, std::vector<uint32_t> &dimensions,
                    ICorDebugValue **ppEvalResult);

HRESULT CreateBooleanValue(ICorDebugThread *pThread, ICorDebugValue **ppValue, bool setToTrue);

HRESULT CreateLiteralFieldValue(ICorDebugThread *pThread, const SigConstant &sigConstant, UVCP_CONSTANT pRawValue,
                                ULONG rawValueLength, ICorDebugValue **ppLiteralValue,
                                std::string &realDisplayTypeName);

HRESULT CreateLiteralLocalValue(ICorDebugThread *pThread, const SigConstant &sigConstant,
                                ICorDebugValue **ppLiteralValue, std::string &realDisplayTypeName);

HRESULT CreateNullValue(ICorDebugThread *pThread, ICorDebugValue **ppValue);

HRESULT CreateStaticFieldDefaultValue(ICorDebugThread *pThread, const SigElementType &sigElementType,
                                      ICorDebugValue **ppResultValue, std::string &realDisplayTypeName);

HRESULT CreateString(ICorDebugThread *pThread, const std::string &value, ICorDebugValue **ppNewString);

HRESULT CreateValueType(ICorDebugThread *pThread, ICorDebugClass *pValueTypeClass, void *pValueData,
                        ICorDebugValue **ppValue);

// Cleans up the EvalExec internal state. See Cleanup() in evaluation.cpp.
void Cleanup();

} // namespace DNCDbg::EvalExec

#endif // DEBUGGER_EVALUATION_EVALHELPERS_EVALEXEC_H
