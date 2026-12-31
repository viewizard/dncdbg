// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef DEBUGGER_GOTO_H
#define DEBUGGER_GOTO_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/protocol.h"
#include "types/types.h"
#include <string>
#include <vector>

namespace DNCDbg::Goto
{

// Internal data of a goto target, which the debugger uses to set the instruction pointer of the frame.
struct TargetInternal
{
    uint32_t id{0};
    CORDB_ADDRESS modAddress{0};
    mdMethodDef methodToken{0};
    uint32_t ilOffset{0};
};

// Resolve the goto targets for the requested source position.
// `targets` receives the protocol-level targets, `intTargets` receives the internal data required by Goto(),
// `output` receives a human-readable reason when the source position could not be resolved.
HRESULT GetTarget(const Source &source, int32_t line, int32_t column, std::vector<GotoTarget> &targets,
                  std::vector<TargetInternal> &intTargets, std::string &output);

// Initializes the Goto internal state. See InitializeDebugSession() in manageddebugger.cpp.
void Initialize();
// Cleans up the Goto internal state. See CleanupDebugSession() in manageddebugger.cpp.
void Cleanup();

} // namespace DNCDbg::Goto

#endif // DEBUGGER_GOTO_H
