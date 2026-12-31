// Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef DEBUGGER_FRAMES_H
#define DEBUGGER_FRAMES_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/protocol.h"
#include <vector>

namespace DNCDbg
{

HRESULT GetFrameAt(ICorDebugThread *pThread, FrameLevel level, ICorDebugFrame **ppFrame);
HRESULT GetStackFrames(ICorDebugThread *pThread, ThreadId threadId, FrameLevel startFrame, unsigned maxFrames,
                       std::vector<StackFrame> &stackFrames);
HRESULT GetFirstStackFrameWithSource(ICorDebugThread *pThread, ThreadId threadId, StackFrame &stackFrame);

} // namespace DNCDbg

#endif // DEBUGGER_FRAMES_H
