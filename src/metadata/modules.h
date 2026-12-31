// Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef METADATA_MODULES_H
#define METADATA_MODULES_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/protocol.h"
#include "utils/function_ref.h"
#include <memory>
#include <string>
#include <vector>

namespace DNCDbg::Modules
{

using ModuleCallback = FunctionRef<HRESULT(ICorDebugModule *)>;

HRESULT GetModuleMvid(ICorDebugModule *pModule, std::string &mvid);
std::string GetModuleFilePath(ICorDebugModule *pModule);
void LoadModuleMetadata(ICorDebugModule *pModule, Module &module);

Module &GetNewModuleRef();
HRESULT RemoveModule(ICorDebugModule *pModule, Module &removedModule);
void GetModules(int startModule, int moduleCount, std::vector<Module> &modules, size_t &totalModules);

// Calls `cb` for each module in the thread's application domain. The walk stops when `cb` returns
// a failure code or when an enumeration fails, and that failure code is returned to the caller. The walk
// also stops when `cb` returns S_CAN_EXIT, which makes the function return S_OK.
HRESULT ForEachModule(ICorDebugThread *pThread, ModuleCallback cb);

HRESULT GetModuleWithName(ICorDebugThread *pThread, const std::string &moduleFileName, ICorDebugModule **ppModule);

// Cleans up the Modules internal state. See CleanupDebugSession() in manageddebugger.cpp.
void Cleanup();

} // namespace DNCDbg::Modules

#endif // METADATA_MODULES_H
