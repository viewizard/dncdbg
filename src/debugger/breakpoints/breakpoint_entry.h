// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef DEBUGGER_BREAKPOINTS_BREAKPOINT_ENTRY_H
#define DEBUGGER_BREAKPOINTS_BREAKPOINT_ENTRY_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

namespace DNCDbg::EntryBreakpoint
{

// Important! Must provide succeeded return code:
// S_OK - breakpoint hit
// S_FALSE - no breakpoint hit
HRESULT CheckBreakpointHit(ICorDebugBreakpoint *pBreakpoint);

// Important! Callback-related methods must control the success codes they return.
// Do not let the debugger API return an uncontrolled success code.
// Bad:
//     return pThread->GetID(&threadId);
// Good:
//     IfFailRet(pThread->GetID(&threadId));
//     return S_OK;
HRESULT ManagedCallbackLoadModule(ICorDebugModule *pModule);

// Cleans up the EntryBreakpoint internal state. See Breakpoints::Cleanup().
void Cleanup();

} // namespace DNCDbg::EntryBreakpoint

#endif // DEBUGGER_BREAKPOINTS_BREAKPOINT_ENTRY_H
