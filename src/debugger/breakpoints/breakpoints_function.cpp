// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/breakpoints/breakpoints_function.h"
#include "debugger/breakpoints/internal_helpers.h"
#include "debuginfo/debuginfo.h"
#include "metadata/enumerations.h"
#include "metadata/helpers.h"
#include "metadata/metadataname.h"
#include "protocol/dap_events.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace DNCDbg::FunctionBreakpoints
{

namespace
{

// Resolved location of a function breakpoint. The location identity (module address, method token and IL offset)
// is stored next to the breakpoint object, so the breakpoint callback matches the hit breakpoint with integer
// comparisons instead of multiple debugger API calls per resolved location.
struct ResolvedFunctionBreakpoint
{
    ToRelease<ICorDebugFunctionBreakpoint> trFuncBreakpoint;
    CORDB_ADDRESS nativeAddress{0};
    CORDB_ADDRESS modAddress{0};
    mdMethodDef methodToken{mdMethodDefNil};
    uint32_t ilOffset{0};

    ResolvedFunctionBreakpoint(ICorDebugFunctionBreakpoint *pFuncBreakpoint, CORDB_ADDRESS nativeAddress_,
                               CORDB_ADDRESS modAddress_, mdMethodDef methodToken_, uint32_t ilOffset_) noexcept
        : trFuncBreakpoint(pFuncBreakpoint),
          nativeAddress(nativeAddress_),
          modAddress(modAddress_),
          methodToken(methodToken_),
          ilOffset(ilOffset_)
    {
    }

    [[nodiscard]] bool IsSameLocation(CORDB_ADDRESS modAddress_, mdMethodDef methodToken_,
                                      uint32_t ilOffset_) const noexcept
    {
        return modAddress == modAddress_ && methodToken == methodToken_ && ilOffset == ilOffset_;
    }

    ResolvedFunctionBreakpoint(ResolvedFunctionBreakpoint &&) = default;
    ResolvedFunctionBreakpoint(const ResolvedFunctionBreakpoint &) = delete;
    ResolvedFunctionBreakpoint &operator=(ResolvedFunctionBreakpoint &&) = default;
    ResolvedFunctionBreakpoint &operator=(const ResolvedFunctionBreakpoint &) = delete;
    ~ResolvedFunctionBreakpoint() = default;
};

struct ManagedFunctionBreakpoint
{
    uint32_t id{0};
    std::string name;
    // Parameter list filter, for example "(int)". Set once, when the breakpoint is created from the protocol data.
    std::string params;
    uint32_t hitCount{0};
    HitCondition hitCondition;
    std::string condition;
    std::vector<ResolvedFunctionBreakpoint> resolvedBreakpoints;

    [[nodiscard]] bool IsVerified() const
    {
        return !resolvedBreakpoints.empty();
    }

    void Reset();

    ManagedFunctionBreakpoint() = default;
    ~ManagedFunctionBreakpoint();

    void ToBreakpoint(Breakpoint &breakpoint) const;

    ManagedFunctionBreakpoint(ManagedFunctionBreakpoint &&) = default;
    ManagedFunctionBreakpoint(const ManagedFunctionBreakpoint &) = delete;
    ManagedFunctionBreakpoint &operator=(ManagedFunctionBreakpoint &&) = default;
    ManagedFunctionBreakpoint &operator=(const ManagedFunctionBreakpoint &) = delete;
};

ManagedFunctionBreakpoint::~ManagedFunctionBreakpoint()
{
    for (ResolvedFunctionBreakpoint &resolvedBreakpoint : resolvedBreakpoints)
    {
        BreakpointHelpers::DeactivateManagedBreakpoint(resolvedBreakpoint.trFuncBreakpoint);
    }
}

void ManagedFunctionBreakpoint::Reset()
{
    hitCount = 0;

    // The breakpoints must be deactivated and removed from the shared registry, not just released.
    for (ResolvedFunctionBreakpoint &resolvedBreakpoint : resolvedBreakpoints)
    {
        BreakpointHelpers::DeactivateManagedBreakpoint(resolvedBreakpoint.trFuncBreakpoint);
    }

    // Release the storage as well, since the breakpoints will be resolved from scratch in the next debug session.
    resolvedBreakpoints.clear();
    resolvedBreakpoints.shrink_to_fit();
}

void ManagedFunctionBreakpoint::ToBreakpoint(Breakpoint &breakpoint) const
{
    breakpoint.id = this->id;
    breakpoint.verified = this->IsVerified();
}

std::mutex &GetBreakpointsMutex()
{
    static std::mutex breakpointsMutex;
    return breakpointsMutex;
}

std::unordered_map<std::string, ManagedFunctionBreakpoint> &GetFuncBreakpoints()
{
    static std::unordered_map<std::string, ManagedFunctionBreakpoint> funcBreakpoints;
    return funcBreakpoints;
}

// Number of function breakpoints that filter on the parameter list. It is maintained together with the
// breakpoints container (see SetFunctionBreakpoints()) and guarded by GetBreakpointsMutex().
// Note, the parameter list filter is set once, when the breakpoint is created, and it never changes later.
size_t &GetParamsFilteredBreakpointsCount()
{
    static size_t paramsFilteredBreakpointsCount{0};
    return paramsFilteredBreakpointsCount;
}

using ResolvedFBP = std::vector<std::pair<ICorDebugModule *, mdMethodDef>>;
using ResolveFunctionBreakpointCallback = FunctionRef<HRESULT(ICorDebugModule *, mdMethodDef &)>;

HRESULT AddFunctionBreakpoint(const ResolvedFBP &fbpResolved, ManagedFunctionBreakpoint &fbp)
{
    HRESULT hr = S_OK;

    // Note, there is no explicit reserve() call here: it would reallocate to the exact size on every module load,
    // while the default growth policy keeps the amortized cost of appending constant.
    for (const auto &[pModule, methodToken] : fbpResolved)
    {
        IfFailRet(BreakpointHelpers::SkipBreakpoint(pModule, methodToken));
        if (hr == S_SKIP)
        {
            // The same name could be resolved into multiple methods, so a skipped (non-user code) method
            // must not prevent breakpoints from being set for the other matches.
            continue;
        }

        uint32_t ilOffset = 0;
        if (FAILED(DebugInfo::GetNextUserCodeILOffset(pModule, methodToken, 0, ilOffset)))
        {
            continue; // no user code in the method, try the remaining matches
        }

        CORDB_ADDRESS modAddress = 0;
        IfFailRet(pModule->GetBaseAddress(&modAddress));
        ToRelease<ICorDebugFunctionBreakpoint> trFuncBreakpoint;
        IfFailRet(BreakpointHelpers::ActivateManagedBreakpoint(modAddress, methodToken, ilOffset, pModule,
                                                               &trFuncBreakpoint));
        CORDB_ADDRESS nativeAddress = 0;
        BreakpointHelpers::GetBreakpointNativeAddress(trFuncBreakpoint, nativeAddress);
        fbp.resolvedBreakpoints.emplace_back(trFuncBreakpoint.Detach(), nativeAddress, modAddress, methodToken,
                                             ilOffset);
    }

    return S_OK;
}

// Enumerates all methods of the module in a single metadata pass. The callback receives the metadata import
// interface, which is required to read the generic parameters, the declaring type token, the method name and the
// method token. The declaring type display name is not composed here, since it is needed only for the types
// that could contain the target function.
using ForEachMethodCallback = FunctionRef<bool(IMetaDataImport2 *, mdTypeDef, std::string_view, mdMethodDef &)>;

HRESULT ForEachMethod(ICorDebugModule *pModule, const ForEachMethodCallback &functor)
{
    HRESULT hr = S_OK;
    ToRelease<IMetaDataImport> trMDImport;
    IfFailRet(pModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));
    ToRelease<IMetaDataImport2> trMDImport2;
    IfFailRet(trMDImport->QueryInterface(IID_IMetaDataImport2, reinterpret_cast<void **>(&trMDImport2)));

    std::string funcName;

    IfFailRet(MetadataEnumerations::ForEachTypeDef(trMDImport, [&](mdTypeDef typeDef) -> HRESULT
    {
        IfFailRet(MetadataEnumerations::ForEachMethod(trMDImport, typeDef, [&](mdMethodDef methodDef) -> HRESULT
        {
            const auto readMethodName = [&](WCHAR *pBuffer, ULONG size, ULONG *pNeeded) -> HRESULT
            {
                return trMDImport->GetMethodProps(methodDef, nullptr, pBuffer, size, pNeeded, nullptr, nullptr, nullptr,
                                                  nullptr, nullptr);
            };
            if (FAILED(MetadataName::ReadUtf8(readMethodName, funcName)))
            {
                return S_OK;
            }

            if (!functor(trMDImport2, typeDef, funcName, methodDef))
            {
                return E_FAIL;
            }
            return S_OK;
        }));

        return S_OK;
    }));

    return S_OK;
}

std::vector<std::string_view> SplitOnTokens(std::string_view view, const char delim)
{
    std::vector<std::string_view> res;
    res.reserve(static_cast<size_t>(std::count(view.cbegin(), view.cend(), delim)) + 1);

    size_t prev = 0;
    while (true)
    {
        const size_t pos = view.find(delim, prev);
        if (pos == std::string_view::npos)
        {
            res.emplace_back(view.substr(prev));
            break;
        }

        res.emplace_back(view.substr(prev, pos - prev));
        prev = pos + 1;
    }

    return res;
}

bool IsTargetFunction(std::string_view fullName, const std::vector<std::string_view> &targetName)
{
    // Function names are matched component by component: the requested target function name must match
    // the trailing components of the actual function name, either fully or partially. For example:
    //
    // "MethodA" matches
    // Program.ClassA.MethodA
    // Program.ClassB.MethodA
    // Program.ClassA.InnerClass.MethodA
    //
    // "ClassA.MethodB" matches
    // Program.ClassA.MethodB
    // Program.ClassB.ClassA.MethodB

    size_t end = fullName.size();
    for (auto it = targetName.crbegin(); it != targetName.crend(); ++it)
    {
        if (end == 0)
        {
            return false; // no more components in the full name
        }

        const size_t dotPos = fullName.rfind('.', end - 1);
        const size_t start = (dotPos == std::string_view::npos) ? 0 : dotPos + 1;
        if (fullName.substr(start, end - start) != *it)
        {
            return false;
        }

        end = (dotPos == std::string_view::npos) ? 0 : dotPos;
    }

    return true;
}

HRESULT ResolveMethodInModule(ICorDebugModule *pModule, const std::string &funcName,
                              const ResolveFunctionBreakpointCallback &cb)
{
    const std::vector<std::string_view> splitName = SplitOnTokens(funcName, '.');

    const std::string_view targetMethodName = splitName.back();

    // The declaring type display name is composed lazily, once per type, since it is needed only for the
    // types that contain a method whose name matches the target method name.
    mdTypeDef displayTypeNameTypeDef = mdTypeDefNil;
    std::string displayTypeName;

    std::string fullName;
    std::string genName;

    const auto functor = [&](IMetaDataImport2 *pMDImport2, mdTypeDef typeDef, std::string_view methodName,
                             mdMethodDef &methodDef) -> bool
    {
        const bool sameMethodName =
            targetMethodName.size() >= methodName.size() &&
            targetMethodName.compare(0, methodName.size(), methodName) == 0 &&
            (targetMethodName.size() == methodName.size() || targetMethodName.at(methodName.size()) == '<');
        if (!sameMethodName)
        {
            return true; // Continue with the remaining functions.
        }

        if (displayTypeNameTypeDef != typeDef)
        {
            if (FAILED(MetadataHelpers::GetFQDisplayNameForToken(typeDef, pMDImport2, displayTypeName, nullptr)))
            {
                return false; // Abort the operation.
            }
            displayTypeNameTypeDef = typeDef;
        }

        // Compose the fully-qualified name and append the generic type parameters, if any.
        // Note, generic parameters are kept in the "<p1,p2>" form, the same as in the input name.
        fullName.clear();
        fullName.reserve(displayTypeName.size() + 1 + methodName.size());
        fullName.append(displayTypeName);
        fullName.push_back('.');
        fullName.append(methodName);

        bool haveGenericParams = false;
        MetadataEnumerations::ForEachGenericParam(pMDImport2, methodDef, [&](mdGenericParam genParam) -> HRESULT
        {
            const auto readGenericParamName = [&](WCHAR *pBuffer, ULONG size, ULONG *pNeeded) -> HRESULT
            {
                return pMDImport2->GetGenericParamProps(genParam, nullptr, nullptr, nullptr, nullptr, pBuffer, size,
                                                        pNeeded);
            };
            if (FAILED(MetadataName::ReadUtf8(readGenericParamName, genName)))
            {
                return S_OK;
            }

            // The '<' is emitted only before the first generic parameter, and ',' separates the rest.
            fullName += haveGenericParams ? ',' : '<';
            haveGenericParams = true;
            fullName += genName;
            return S_OK;
        });
        if (haveGenericParams)
        {
            fullName.push_back('>');
        }

        // The target function has been found.
        if (IsTargetFunction(fullName, splitName))
        {
            if (FAILED(cb(pModule, methodDef)))
            {
                return false; // Abort the operation.
            }
        }

        return true; // Continue with the remaining functions.
    };

    return ForEachMethod(pModule, functor);
}

HRESULT ResolveFunctionBreakpointInAny(const std::string &funcName, const ResolveFunctionBreakpointCallback &cb)
{
    return DebugInfo::GetEachPDBInfo([&](const PDBInfo &pdbInfo) -> HRESULT
    {
        ResolveMethodInModule(pdbInfo.m_trModule, funcName, cb);
        return S_OK;
    });
}

HRESULT ResolveFunctionBreakpointInModule(ICorDebugModule *pModule, ManagedFunctionBreakpoint &fbp)
{
    HRESULT hr = S_OK;
    ResolvedFBP fbpResolved;

    IfFailRet(ResolveMethodInModule(pModule, fbp.name,
                                    [&](ICorDebugModule *pModule, mdMethodDef &methodToken) -> HRESULT
    {
        fbpResolved.emplace_back(pModule, methodToken);
        return S_OK;
    }));

    return AddFunctionBreakpoint(fbpResolved, fbp);
}

HRESULT ResolveFunctionBreakpoint(ManagedFunctionBreakpoint &fbp)
{
    HRESULT hr = S_OK;
    ResolvedFBP fbpResolved;

    IfFailRet(ResolveFunctionBreakpointInAny(fbp.name,
                                             [&](ICorDebugModule *pModule, mdMethodDef &methodToken) -> HRESULT
    {
        fbpResolved.emplace_back(pModule, methodToken);
        return S_OK;
    }));

    return AddFunctionBreakpoint(fbpResolved, fbp);
}

} // unnamed namespace

HRESULT CheckBreakpointHit(ICorDebugThread *pThread, ICorDebugBreakpoint *pBreakpoint,
                           std::vector<uint32_t> &hitBreakpointIds)
{
    const std::scoped_lock lock(GetBreakpointsMutex());

    if (GetFuncBreakpoints().empty())
    {
        return S_FALSE; // Stopped at a break, but no breakpoints.
    }

    HRESULT hr = S_OK;
    ToRelease<ICorDebugFunctionBreakpoint> trFunctionBreakpoint;
    IfFailRet(
        pBreakpoint->QueryInterface(IID_ICorDebugFunctionBreakpoint, reinterpret_cast<void **>(&trFunctionBreakpoint)));

    uint32_t hitIlOffset = 0;
    IfFailRet(trFunctionBreakpoint->GetOffset(&hitIlOffset));

    ToRelease<ICorDebugFunction> trHitFunction;
    IfFailRet(trFunctionBreakpoint->GetFunction(&trHitFunction));

    mdMethodDef hitMethodToken = mdMethodDefNil;
    IfFailRet(trHitFunction->GetToken(&hitMethodToken));

    ToRelease<ICorDebugModule> trHitModule;
    IfFailRet(trHitFunction->GetModule(&trHitModule));

    CORDB_ADDRESS hitModAddress = 0;
    IfFailRet(trHitModule->GetBaseAddress(&hitModAddress));

    // The native address is required only when a resolved breakpoint reports a different one, so it is
    // resolved lazily and only once per hit.
    bool hitNativeAddressResolved = false;
    bool hitNativeAddressAvailable = false;
    CORDB_ADDRESS hitNativeAddress = 0;

    // The parameter types are required only by breakpoints that filter on the parameter list, so the
    // (relatively expensive) frame and argument enumeration is skipped when no such breakpoint exists.
    // Note, since IsEnableByCondition() during eval execution could neuter the frame, all frame-related
    // calculations must be done before entering the loop below.
    std::string params;
    if (GetParamsFilteredBreakpointsCount() != 0)
    {
        ToRelease<ICorDebugFrame> trFrame;
        IfFailRet(pThread->GetActiveFrame(&trFrame));
        if (trFrame == nullptr)
        {
            return E_FAIL;
        }

        ToRelease<ICorDebugILFrame> trILFrame;
        IfFailRet(trFrame->QueryInterface(IID_ICorDebugILFrame, reinterpret_cast<void **>(&trILFrame)));

        ToRelease<ICorDebugValueEnum> trParamEnum;
        IfFailRet(trILFrame->EnumerateArguments(&trParamEnum));
        ULONG cParams = 0;
        IfFailRet(trParamEnum->GetCount(&cParams));

        params += '(';
        std::string displayTypeName;
        for (ULONG i = 0; i < cParams; ++i)
        {
            ToRelease<ICorDebugValue> trValue;
            ULONG cArgsFetched = 0;
            if (FAILED(trParamEnum->Next(1, &trValue, &cArgsFetched)) || cArgsFetched == 0 || trValue == nullptr)
            {
                break; // the enumerator is exhausted or failed
            }

            displayTypeName.clear();
            IfFailRet(MetadataHelpers::GetFQDisplayTypeName(trValue, displayTypeName));
            if (i > 0)
            {
                params += ',';
            }
            params += displayTypeName;
        }
        params += ')';
    }

    for (auto &functionBreakpoints : GetFuncBreakpoints())
    {
        ManagedFunctionBreakpoint &fbp = functionBreakpoints.second;

        if (!fbp.params.empty() && params != fbp.params)
        {
            continue;
        }

        for (ResolvedFunctionBreakpoint &resolvedBreakpoint : fbp.resolvedBreakpoints)
        {
            if (!resolvedBreakpoint.IsSameLocation(hitModAddress, hitMethodToken, hitIlOffset))
            {
                continue;
            }

            if (!hitNativeAddressResolved)
            {
                hitNativeAddressResolved = true;
                hitNativeAddressAvailable =
                    SUCCEEDED(MetadataHelpers::GetNativeAddress(trHitFunction, hitIlOffset, hitNativeAddress));
            }

            if (hitNativeAddressAvailable && hitNativeAddress != resolvedBreakpoint.nativeAddress)
            {
                resolvedBreakpoint.nativeAddress = hitNativeAddress;
                Breakpoint breakpoint;
                fbp.ToBreakpoint(breakpoint);
                breakpoint.instructionReference = MetadataHelpers::AddrToString(resolvedBreakpoint.nativeAddress);
                DAP::EmitBreakpointEvent({BreakpointEventReason::Changed, breakpoint});
            }

            if (!fbp.condition.empty())
            {
                std::string output;
                if (FAILED(hr = BreakpointHelpers::IsEnableByCondition(pThread, fbp.condition, output)) ||
                    hr == S_FALSE)
                {
                    continue;
                }

                if (!output.empty())
                {
                    Breakpoint breakpoint;
                    fbp.ToBreakpoint(breakpoint);
                    breakpoint.instructionReference = MetadataHelpers::AddrToString(resolvedBreakpoint.nativeAddress);
                    breakpoint.message =
                        "Breakpoint error: The condition for a breakpoint failed to evaluate. The condition was '";
                    breakpoint.message += fbp.condition;
                    breakpoint.message += "'. The error returned was '";
                    breakpoint.message += output;
                    breakpoint.message += "'. - ";
                    breakpoint.message += fbp.name;
                    // The parameter list filter already carries its parentheses, for example "(int)", so only an
                    // empty filter needs them added.
                    breakpoint.message += fbp.params.empty() ? "()" : fbp.params;
                    breakpoint.message += '\n';
                    DAP::EmitOutputEvent({OutputCategory::StdErr, breakpoint.message});
                    DAP::EmitBreakpointEvent({BreakpointEventReason::Changed, breakpoint});
                    fbp.condition.clear();
                }
            }

            ++fbp.hitCount;

            if (!BreakpointHelpers::IsEnableByHitCondition(fbp.hitCount, fbp.hitCondition))
            {
                continue;
            }

            hitBreakpointIds.emplace_back(fbp.id);
        }
    }

    return hitBreakpointIds.empty() ? S_FALSE : S_OK; // S_FALSE - stopped at a break, but the breakpoint was not found.
}

HRESULT ManagedCallbackLoadModule(ICorDebugModule *pModule)
{
    const std::scoped_lock lock(GetBreakpointsMutex());

    for (auto &functionBreakpoints : GetFuncBreakpoints())
    {
        ManagedFunctionBreakpoint &fb = functionBreakpoints.second;

        const size_t resolvedCountBefore = fb.resolvedBreakpoints.size();

        // If the activation of a match fails, the locations activated before the failure stay resolved, so the
        // breakpoint is reported with them regardless of the result of the resolution.
        ResolveFunctionBreakpointInModule(pModule, fb);
        if (fb.resolvedBreakpoints.size() == resolvedCountBefore)
        {
            continue; // the module has no matching functions for this breakpoint, nothing to report
        }

        Breakpoint breakpoint;
        fb.ToBreakpoint(breakpoint);
        DAP::EmitBreakpointEvent({BreakpointEventReason::Changed, breakpoint});
    }

    return S_OK;
}

HRESULT ManagedCallbackUnloadModule(ICorDebugModule *pModule)
{
    const std::scoped_lock lock(GetBreakpointsMutex());

    HRESULT hr = S_OK;
    CORDB_ADDRESS modAddress = 0;
    IfFailRet(pModule->GetBaseAddress(&modAddress));

    for (auto &functionBreakpoints : GetFuncBreakpoints())
    {
        ManagedFunctionBreakpoint &fb = functionBreakpoints.second;

        if (!fb.IsVerified())
        {
            continue;
        }

        const auto removeIt = std::remove_if(fb.resolvedBreakpoints.begin(), fb.resolvedBreakpoints.end(),
                                             [&](ResolvedFunctionBreakpoint &resolvedBreakpoint) -> bool
        {
            if (resolvedBreakpoint.modAddress != modAddress)
            {
                return false;
            }

            BreakpointHelpers::DeactivateManagedBreakpoint(resolvedBreakpoint.trFuncBreakpoint);
            return true;
        });
        fb.resolvedBreakpoints.erase(removeIt, fb.resolvedBreakpoints.end());

        if (!fb.IsVerified())
        {
            fb.hitCount = 0;

            Breakpoint breakpoint;
            breakpoint.id = fb.id;
            breakpoint.verified = false;
            breakpoint.message = "Breakpoint reset at module unload.";
            DAP::EmitBreakpointEvent({BreakpointEventReason::Changed, breakpoint});
        }
    }

    return S_OK;
}

HRESULT SetFunctionBreakpoints(bool haveProcess, const std::vector<FunctionBreakpoint> &functionBreakpoints,
                               std::vector<Breakpoint> &breakpoints, const FunctionRef<uint32_t()> &getId)
{
    const std::scoped_lock lock(GetBreakpointsMutex());

    breakpoints.reserve(breakpoints.size() + functionBreakpoints.size());

    std::vector<std::string> fullFuncNames;
    fullFuncNames.reserve(functionBreakpoints.size());
    for (const auto &fb : functionBreakpoints)
    {
        std::string fullFuncName;
        fullFuncName.reserve(fb.func.size() + fb.params.size());
        fullFuncName += fb.func;
        fullFuncName += fb.params;
        fullFuncNames.emplace_back(std::move(fullFuncName));
    }

    // Remove old breakpoints
    {
        std::unordered_set<std::string_view> funcBreakpointFuncs;
        funcBreakpointFuncs.reserve(fullFuncNames.size());
        for (const std::string &fullFuncName : fullFuncNames)
        {
            funcBreakpointFuncs.emplace(fullFuncName);
        }

        auto &funcBreakpoints = GetFuncBreakpoints();
        for (auto it = funcBreakpoints.begin(); it != funcBreakpoints.end();)
        {
            if (funcBreakpointFuncs.find(it->first) == funcBreakpointFuncs.cend())
            {
                Breakpoint breakpoint;
                it->second.ToBreakpoint(breakpoint);
                const BreakpointEvent event(BreakpointEventReason::Removed, breakpoint);
                DAP::EmitBreakpointEvent(event);

                if (!it->second.params.empty())
                {
                    assert(GetParamsFilteredBreakpointsCount() > 0);
                    --GetParamsFilteredBreakpointsCount();
                }

                it = funcBreakpoints.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    if (functionBreakpoints.empty())
    {
        return S_OK;
    }

    // Note, DAP requires that "sourceBreakpoints" and "functionBreakpoints" must have the same indexes for the same
    // breakpoints.

    for (size_t index = 0; index < functionBreakpoints.size(); ++index)
    {
        const FunctionBreakpoint &fb = functionBreakpoints.at(index);
        const std::string &fullFuncName = fullFuncNames.at(index);
        Breakpoint breakpoint;

        const auto b = GetFuncBreakpoints().find(fullFuncName);
        if (b == GetFuncBreakpoints().cend())
        {
            // New function breakpoint
            ManagedFunctionBreakpoint fbp;
            fbp.id = getId();
            fbp.name = fb.func;
            fbp.params = fb.params;
            fbp.condition = fb.condition;
            fbp.hitCondition = fb.hitCondition;

            if (haveProcess)
            {
                ResolveFunctionBreakpoint(fbp);
            }

            fbp.ToBreakpoint(breakpoint);

            if (!fbp.params.empty())
            {
                ++GetParamsFilteredBreakpointsCount();
            }

            GetFuncBreakpoints().emplace(std::move(fullFuncNames.at(index)), std::move(fbp));
        }
        else
        {
            ManagedFunctionBreakpoint &fbp = b->second;

            const bool changedCondition = fbp.condition != fb.condition;
            const bool changedHitCondition = fbp.hitCondition != fb.hitCondition;
            fbp.condition = fb.condition;
            fbp.hitCondition = fb.hitCondition;
            fbp.ToBreakpoint(breakpoint);
            if (changedCondition || changedHitCondition)
            {
                std::string changed;

                if (changedCondition)
                {
                    changed = "condition";
                }
                if (changedHitCondition)
                {
                    if (changedCondition)
                    {
                        changed += ", ";
                    }
                    changed += "hitCondition";
                }

                breakpoint.message = "Breakpoint ";
                breakpoint.message += changed;
                breakpoint.message += " changed.";
                const BreakpointEvent event(BreakpointEventReason::Changed, breakpoint);
                DAP::EmitBreakpointEvent(event);
                breakpoint.message.clear();
            }
        }

        breakpoints.push_back(std::move(breakpoint));
    }

    return S_OK;
}

#ifdef DEBUG_INTERNAL_TESTS
size_t GetBreakpointsCount()
{
    const std::scoped_lock lock(GetBreakpointsMutex());

    size_t count = 0;

    for (const auto &functionBreakpoints : GetFuncBreakpoints())
    {
        count += functionBreakpoints.second.resolvedBreakpoints.size();
    }

    return count;
}
#endif // DEBUG_INTERNAL_TESTS

void Initialize()
{
    const std::scoped_lock lock(GetBreakpointsMutex());

    GetFuncBreakpoints().clear();
    GetParamsFilteredBreakpointsCount() = 0;
}

void Cleanup()
{
    const std::scoped_lock lock(GetBreakpointsMutex());

    // Reset only the parts changed by the process.
    for (auto &functionBreakpoints : GetFuncBreakpoints())
    {
        functionBreakpoints.second.Reset();
    }
}

} // namespace DNCDbg::FunctionBreakpoints
