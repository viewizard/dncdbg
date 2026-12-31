// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef DEBUGGER_EVALUATION_EVALHELPERS_TYPEPROXY_H
#define DEBUGGER_EVALUATION_EVALHELPERS_TYPEPROXY_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

namespace DNCDbg::TypeProxy
{

// Creates the value of the proxy class that the DebuggerTypeProxyAttribute of the type of the given value or of its
// base type specifies.
// The attribute lookup result and the proxy constructor are cached per module and type,
// so a type that has already been checked is not checked again.
HRESULT GetDebuggerTypeProxyValue(ICorDebugThread *pThread, ICorDebugModule *pModule, ICorDebugValue *pFrontValue,
                                  ICorDebugType *pType, mdTypeDef currentTypeDef, ICorDebugValue **ppTypeProxyValue);

// Should be called by ICorDebugManagedCallback.
HRESULT ManagedCallbackUnloadModule(ICorDebugModule *pModule);

// Cleans up the TypeProxy internal state. See Cleanup() in evaluation.cpp.
void Cleanup();

} // namespace DNCDbg::TypeProxy

#endif // DEBUGGER_EVALUATION_EVALHELPERS_TYPEPROXY_H
