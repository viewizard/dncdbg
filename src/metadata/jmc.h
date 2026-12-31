// Copyright (c) 2022-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef METADATA_JMC_H
#define METADATA_JMC_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include <unordered_set>

namespace DNCDbg
{

HRESULT DisableJMCByAttributes(ICorDebugModule *pModule);
HRESULT DisableJMCByAttributes(ICorDebugModule *pModule, const std::unordered_set<mdMethodDef> &methodTokens);

} // namespace DNCDbg

#endif // METADATA_JMC_H
