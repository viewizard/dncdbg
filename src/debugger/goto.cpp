// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/goto.h"
#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debuginfo/debuginfo.h"
#include "debuginfo/pdbreader.h"
#include "metadata/helpers.h"
#include "utils/hresult.h"
#include "utils/int_to_string.h"
#include "utils/logger.h"
#include <atomic>
#include <utility>

namespace DNCDbg::Goto
{

namespace
{

std::atomic<uint32_t> &GetGotoTargetId()
{
    // Goto targets are requested from the protocol command handler threads, so the counter is atomic.
    // The value is used as a unique identifier only, never as a synchronization point, hence the relaxed order.
    static std::atomic<uint32_t> gotoTargetId{0};
    return gotoTargetId;
}

} // unnamed namespace

HRESULT GetTarget(const Source &source, int32_t line, int32_t column, std::vector<GotoTarget> &targets,
                  std::vector<TargetInternal> &intTargets, std::string &output)
{
    HRESULT hr = S_OK;

    output.clear();

    // Reuse breakpoint related logic in order to find MethodToken and Module.
    std::vector<PDB::ResolvedBreakpoint> resolvedPoints;
    IfFailRet(DebugInfo::ResolveBreakpoint(0, source, line, column, nullptr, resolvedPoints));

    // DebugInfo::ResolveBreakpoint() resolves the source position against a single PDB, so all resolved points
    // belong to the same module. The module base address is requested once and re-requested only if the module
    // actually changes, which saves a COM call for every extra method resolved on the same source line.
    const ICorDebugModule *pModule = nullptr;
    CORDB_ADDRESS modAddress = 0;

    // The number of resolved points is an upper bound for the number of targets, so reserve it once
    // and never reallocate the containers while they are being filled in.
    targets.reserve(targets.size() + resolvedPoints.size());
    intTargets.reserve(intTargets.size() + resolvedPoints.size());

    // Reused by all loop iterations: PDBReader::GetGotoTarget() resets the sequence point before filling it in.
    PDB::SequencePoint sequencePoint;
    // The reason reported by PDBReader::GetGotoTarget() when the position has no executable code.
    std::string reason;

    for (const auto &bp : resolvedPoints)
    {
        ICorDebugModule *pPointModule = bp.trModule.GetPtr();
        if (pPointModule == nullptr)
        {
            continue;
        }

        if (pPointModule != pModule)
        {
            CORDB_ADDRESS pointModAddress = 0;
            if (FAILED(pPointModule->GetBaseAddress(&pointModAddress)))
            {
                continue;
            }
            pModule = pPointModule;
            modAddress = pointModAddress;
        }

        // A method without executable code at the requested position is skipped, and its reason is kept for the
        // case when the position resolves to no target. The rest of the resolved points are still checked, since
        // they belong to other methods.
        reason.clear();
        if (FAILED(DebugInfo::GetPDBInfo(modAddress, [&](const PDBInfo &pdbInfo) -> HRESULT {
            return PDBReader::GetGotoTarget(pdbInfo.m_pdbHandle, bp.methodToken, line, column, sequencePoint, reason);
        })))
        {
            // Only the first reported reason is kept, since a method without sequence points reports none.
            if (output.empty() && !reason.empty())
            {
                output.swap(reason);
            }
            continue;
        }

        const uint32_t targetId = GetGotoTargetId().fetch_add(1U, std::memory_order_relaxed) + 1U;

        std::string label;
        if (FAILED(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(bp.trModule, bp.methodToken, label)))
        {
            label = IntegerToString(targetId);
        }

        std::string instructionPointerReference;
        ToRelease<ICorDebugFunction> trFunction;
        if (FAILED(bp.trModule->GetFunctionFromToken(bp.methodToken, &trFunction)))
        {
            // The instruction pointer reference is optional for the protocol, so the target is still reported.
            LOGW(log << "ICorDebugModule::GetFunctionFromToken() failed, module base address=0x" << std::hex
                     << modAddress << ", method token=0x" << bp.methodToken);
        }
        else
        {
            CORDB_ADDRESS nativeAddress = 0;
            // Mapping data could be unavailable (e.g., lightweight/dynamic methods), in this case no instruction
            // pointer reference is reported for the target.
            MetadataHelpers::GetNativeAddress(trFunction, sequencePoint.ilOffset, nativeAddress);
            if (nativeAddress != 0)
            {
                instructionPointerReference = MetadataHelpers::AddrToString(nativeAddress);
            }
        }

        targets.push_back(GotoTarget{targetId, std::move(label), sequencePoint.startLine, sequencePoint.startColumn,
                                     sequencePoint.endLine, sequencePoint.endColumn,
                                     std::move(instructionPointerReference)});
        intTargets.push_back(TargetInternal{targetId, modAddress, bp.methodToken, sequencePoint.ilOffset});
    }

    if (targets.empty())
    {
        return E_FAIL;
    }

    // The reason of a skipped method is reported to the caller only when the source position could not be resolved.
    output.clear();
    return S_OK;
}

void Initialize()
{
    GetGotoTargetId().store(0U, std::memory_order_relaxed);
}

void Cleanup()
{
    // Don't reset GetGotoTargetId here: goto target IDs must remain unique across `restart`;
    // Initialize() resets the counter when a new debug session starts.
}

} // namespace DNCDbg::Goto
