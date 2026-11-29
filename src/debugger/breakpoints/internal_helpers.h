// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef DEBUGGER_BREAKPOINTS_HELPERS_H
#define DEBUGGER_BREAKPOINTS_HELPERS_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/types.h"
#include "utils/torelease.h"
#include <string>
#include <vector>

namespace dncdbg::BreakpointHelpers
{

// Note, this is the internal implementation of the breakpoints module.
// Do not use it outside of the breakpoints folder.

HRESULT IsSameFunctionBreakpoint(ICorDebugFunctionBreakpoint *pBreakpoint1, ICorDebugFunctionBreakpoint *pBreakpoint2);
HRESULT GetFunctionBreakpointModAddress(ICorDebugFunctionBreakpoint *pBreakpoint, CORDB_ADDRESS &modAddress);
HRESULT IsEnableByCondition(ICorDebugThread *pThread, const std::string &condition, std::string &output);
bool IsEnableByHitCondition(uint32_t hitCount, const HitCondition &hitCondition);
HRESULT SkipBreakpoint(ICorDebugModule *pModule, mdMethodDef methodToken);
HRESULT GetBreakpointNativeAddress(ICorDebugFunctionBreakpoint *pBreakpoint, CORDB_ADDRESS &nativeAddress);

// Shared registry of managed breakpoints (ICorDebugFunctionBreakpoint), keyed by
// "fully-qualified IL offset" (module address + method token + IL offset).
// Multiple breakpoints can point to the same location; in this case, the same
// ICorDebugFunctionBreakpoint object is shared (with reference counting).
HRESULT ActivateManagedBreakpoint(CORDB_ADDRESS modAddress, uint32_t methodToken, uint32_t ilOffset,
                                  ICorDebugModule *pModule, ICorDebugFunctionBreakpoint **ppFuncBreakpoint);
HRESULT DeactivateManagedBreakpoint(ToRelease<ICorDebugFunctionBreakpoint> &trFuncBreakpoint);

constexpr std::size_t HashCombine(std::size_t seed, std::size_t value) noexcept
{
    // Combine two hash values (based on boost::hash_combine). The golden ratio constant provides a good
    // bit distribution for hash combining, so the hash values stay evenly spread.
    constexpr std::size_t hashGoldenRatio = 0x9e3779b9; // Approximately 2^32 / phi (phi ≈ 1.6180339887...).
    constexpr std::size_t hashShiftBits = 6;

    return seed ^ (value + hashGoldenRatio + (seed << hashShiftBits) + (seed >> hashShiftBits));
}

// Cleans up the BreakpointHelpers internal state. See Breakpoints::Cleanup().
void Cleanup();

} // namespace dncdbg::BreakpointHelpers

#endif // DEBUGGER_BREAKPOINTS_HELPERS_H
