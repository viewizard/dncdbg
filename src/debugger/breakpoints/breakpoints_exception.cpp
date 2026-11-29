// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/breakpoints/breakpoints_exception.h"
#include "config/config.h"
#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/valueprint.h"
#include "metadata/helpers.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include <algorithm>
#include <cassert>
#include <functional>
#include <memory>
#include <mutex>
#include <numeric>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace dncdbg::ExceptionBreakpoints
{

namespace
{

size_t HashCombine(size_t seed, size_t value) noexcept
{
    // Combine two hash values (based on boost::hash_combine).
    // The golden ratio constant provides a good bit distribution for hash combining,
    // so the hash values stay evenly spread.
    static constexpr size_t hashGoldenRatio = 0x9e3779b9; // Approximately 2^32 / phi (phi ≈ 1.6180339887...).
    static constexpr size_t hashShiftBits = 6;

    return seed ^ (value + hashGoldenRatio + (seed << hashShiftBits) + (seed >> hashShiftBits));
}

size_t CalculateExceptionBreakpointHash(const ExceptionBreakpoint &expb) noexcept
{
    try
    {
        size_t hash = 0;

        // Hash categoryHint (enum value)
        hash = HashCombine(hash, static_cast<size_t>(expb.categoryHint));

        // Hash all conditions in a deterministic order
        // Note: unordered_set iteration order is not guaranteed, so we need to sort
        // for consistent hash values across different runs.
        std::vector<const std::string *> sortedConditions;
        sortedConditions.reserve(expb.conditions.size());
        for (const auto &condition : expb.conditions)
        {
            sortedConditions.emplace_back(&condition);
        }
        std::sort(sortedConditions.begin(), sortedConditions.end(),
                  [](const std::string *lhs, const std::string *rhs)
                  {
                      return *lhs < *rhs;
                  });

        const std::hash<std::string> stringHasher;
        hash = std::accumulate(sortedConditions.cbegin(), sortedConditions.cend(), hash,
                               [&stringHasher](size_t h, const std::string *condition)
                               {
                                   return HashCombine(h, stringHasher(*condition));
                               });

        // Hash all wildcard conditions in a deterministic order
        // Note: wildcardConditions preserves the token order of the condition string and
        // may contain duplicates, so it is sorted and deduplicated here for consistent
        // hash values across different runs
        sortedConditions.clear();
        sortedConditions.reserve(expb.wildcardConditions.size());
        for (const auto &wildcardCondition : expb.wildcardConditions)
        {
            sortedConditions.emplace_back(&wildcardCondition);
        }
        std::sort(sortedConditions.begin(), sortedConditions.end(),
                  [](const std::string *lhs, const std::string *rhs)
                  {
                      return *lhs < *rhs;
                  });
        sortedConditions.erase(std::unique(sortedConditions.begin(), sortedConditions.end(),
                                           [](const std::string *lhs, const std::string *rhs)
                                           {
                                               return *lhs == *rhs;
                                           }),
                               sortedConditions.end());

        hash = std::accumulate(sortedConditions.cbegin(), sortedConditions.cend(), hash,
                               [&stringHasher](size_t h, const std::string *condition)
                               {
                                   return HashCombine(h, stringHasher(*condition));
                               });

        return hash;
    }
    catch (...)
    {
        // If memory allocation fails, return a hash based only on categoryHint.
        // This maintains the noexcept guarantee while providing a deterministic fallback.
        size_t fallbackHash = 0;
        fallbackHash = HashCombine(fallbackHash, static_cast<size_t>(expb.categoryHint));
        return fallbackHash;
    }
}

void GetExceptionShortDescription(ExceptionBreakMode breakMode, const std::string &excType, const std::string &excModule, std::string &result)
{
    static constexpr std::string_view thrownPrefix = "Exception thrown: '";
    static constexpr std::string_view thrownInfix = "' in ";
    static constexpr std::string_view userUnhandledPrefix = "An exception of type '";
    static constexpr std::string_view occurredInfix = "' occurred in ";
    static constexpr std::string_view userUnhandledSuffix = " but was not handled in user code";
    static constexpr std::string_view unhandledPrefix = "An unhandled exception of type '";

    result.clear();

    switch (breakMode)
    {
    case ExceptionBreakMode::THROW:
        result.reserve(thrownPrefix.size() + excType.size() + thrownInfix.size() + excModule.size());
        result.append(thrownPrefix);
        result.append(excType);
        result.append(thrownInfix);
        result.append(excModule);
        break;

    case ExceptionBreakMode::USER_UNHANDLED:
        result.reserve(userUnhandledPrefix.size() + excType.size() + occurredInfix.size() +
                       excModule.size() + userUnhandledSuffix.size());
        result.append(userUnhandledPrefix);
        result.append(excType);
        result.append(occurredInfix);
        result.append(excModule);
        result.append(userUnhandledSuffix);
        break;

    case ExceptionBreakMode::UNHANDLED:
        result.reserve(unhandledPrefix.size() + excType.size() + occurredInfix.size() + excModule.size());
        result.append(unhandledPrefix);
        result.append(excType);
        result.append(occurredInfix);
        result.append(excModule);
        break;

    default:
        assert(false);
        break;
    }
}

void GetExceptionBreakModeName(ExceptionBreakMode breakMode, std::string &result)
{
    switch (breakMode)
    {
    case ExceptionBreakMode::THROW:
        result = "always";
        break;

    case ExceptionBreakMode::USER_UNHANDLED:
        result = "userUnhandled";
        break;

    case ExceptionBreakMode::UNHANDLED:
        result = "unhandled";
        break;

    default:
        assert(false);
        result = "";
        break;
    }
}

HRESULT FindExceptionDispatchInfoThrow(ICorDebugThread *pThread, CORDB_ADDRESS &modAddress, mdMethodDef &methodDef)
{
    HRESULT Status = S_OK;
    static const std::string moduleFileName("System.Private.CoreLib.dll");
    static const WSTRING typeName(W("System.Runtime.ExceptionServices.ExceptionDispatchInfo"));
    static const WSTRING methodName(W("Throw"));
    ToRelease<ICorDebugFunction> trFunction;
    IfFailRet(EvalMetadataHelpers::FindFunctionInModule(pThread, moduleFileName, typeName, methodName, &trFunction));

    ToRelease<ICorDebugModule> trModule;
    IfFailRet(trFunction->GetModule(&trModule));

    if (FAILED(Status = trModule->GetBaseAddress(&modAddress)) ||
        FAILED(Status = trFunction->GetToken(&methodDef)))
    {
        modAddress = 0;
        methodDef = mdMethodDefNil;
        return Status;
    }

    return S_OK;
}

HRESULT GetExceptionDetails(ICorDebugThread *pThread, ICorDebugValue *pExceptionValue, ExceptionDetails *pDetails)
{
    static constexpr std::string_view descriptionMark = "**";
    static constexpr std::string_view formattedMessageOpen = " '";
    static constexpr std::string_view messageClose = "'";

    ToRelease<ICorDebugValue> trInnerExceptionValue;
    pExceptionValue->AddRef();
    ToRelease<ICorDebugValue> trExceptionValue(pExceptionValue);

    const uint32_t innerExceptionWalkLimit = Config::GetInnerExceptionWalkLimit();
    uint32_t innerExceptionCount = 0;

    while (pDetails != nullptr)
    {
        if (FAILED(MetadataHelpers::GetFQDisplayTypeName(trExceptionValue, pDetails->fullTypeName)))
        {
            pDetails->fullTypeName = "<unknown exception>";
        }

        const auto lastDotPosition = pDetails->fullTypeName.find_last_of('.');
        if (lastDotPosition < pDetails->fullTypeName.size())
        {
            pDetails->typeName.assign(pDetails->fullTypeName, lastDotPosition + 1, std::string::npos);
        }
        else
        {
            pDetails->typeName = pDetails->fullTypeName;
        }

        pDetails->evaluateName = "$exception";

        Walkers::WalkMembers(trExceptionValue, pThread, FrameLevel{0}, false, FormatSpecifier::ForceEvaluation,
            [&](ICorDebugType *, bool, const std::string &memberName,
                const Walkers::GetValueCallback &getValue, Walkers::SetterData *, std::string *) -> HRESULT
            {
                const std::string_view memberNameView(memberName);
                const auto getMemberValue =
                    [&](std::string_view name, bool expectString, ToRelease<ICorDebugValue> &trValue) -> bool
                    {
                        if (memberNameView != name)
                        {
                            return false;
                        }

                        if (FAILED(getValue(&trValue, nullptr)) || trValue == nullptr)
                        {
                            trValue.Free();
                            return false;
                        }

                        BOOL isNull = TRUE;
                        ToRelease<ICorDebugReferenceValue> trReferenceValue;
                        if (FAILED(trValue->QueryInterface(IID_ICorDebugReferenceValue, reinterpret_cast<void **>(&trReferenceValue))) ||
                            FAILED(trReferenceValue->IsNull(&isNull)) || isNull == TRUE)
                        {
                            trValue.Free();
                            return false;
                        }

                        if (expectString)
                        {
                            ToRelease<ICorDebugValue> trDereferencedValue;
                            if (FAILED(EvalValueHelpers::DereferenceAndUnboxValue(trValue, &trDereferencedValue, nullptr)))
                            {
                                trValue.Free();
                                return false;
                            }

                            CorElementType corElemType = ELEMENT_TYPE_MAX;
                            if (FAILED(trDereferencedValue->GetType(&corElemType)) || corElemType != ELEMENT_TYPE_STRING)
                            {
                                trValue.Free();
                                return false;
                            }
                        }

                        return true;
                    };

                ToRelease<ICorDebugValue> trMemberValue;
                if (getMemberValue("_message", true, trMemberValue))
                {
                    PrintValue(pThread, trMemberValue, FormatSpecifier::StringWithNoQuotes, pDetails->message);
                }
                else if (getMemberValue("StackTrace", true, trMemberValue))
                {
                    PrintValue(pThread, trMemberValue, FormatSpecifier::StringWithNoQuotes, pDetails->stackTrace);
                }
                else if (getMemberValue("Source", true, trMemberValue))
                {
                    PrintValue(pThread, trMemberValue, FormatSpecifier::StringWithNoQuotes, pDetails->source);
                }
                else if (getMemberValue("InnerException", false, trMemberValue))
                {
                    trInnerExceptionValue = trMemberValue.Detach();
                }

                return S_OK; // Return success to continue walking.
            });

        pDetails->formattedDescription.clear();
        pDetails->formattedDescription.reserve(descriptionMark.size() + pDetails->fullTypeName.size() +
                                               descriptionMark.size() + formattedMessageOpen.size() +
                                               pDetails->message.size() + messageClose.size());
        pDetails->formattedDescription.append(descriptionMark);
        pDetails->formattedDescription.append(pDetails->fullTypeName);
        pDetails->formattedDescription.append(descriptionMark);
        if (!pDetails->message.empty())
        {
            pDetails->formattedDescription.append(formattedMessageOpen);
            pDetails->formattedDescription.append(pDetails->message);
            pDetails->formattedDescription.append(messageClose);
        }

        // Append the next inner exception only while the walk stays below the limit, so the last
        // node in the chain is always fully populated and no empty inner exception is left behind.
        if (trInnerExceptionValue != nullptr &&
            innerExceptionCount < innerExceptionWalkLimit)
        {
            pDetails->innerException = std::make_unique<ExceptionDetails>();
            pDetails = pDetails->innerException.get();
            trExceptionValue = trInnerExceptionValue.Detach();
            innerExceptionCount++;
        }
        else
        {
            pDetails = nullptr;
        }
    }

    return S_OK;
}

CORDB_ADDRESS &GetPrivateCoreLibModAddress()
{
    static CORDB_ADDRESS privateCoreLibModAddress{0};
    return privateCoreLibModAddress;
}

mdMethodDef &GetExceptionDispatchInfoThrowMethodDef()
{
    static mdMethodDef exceptionDispatchInfoThrowMethodDef{mdMethodDefNil};
    return exceptionDispatchInfoThrowMethodDef;
}

std::mutex &GetThreadsExceptionMutex()
{
    static std::mutex threadsExceptionMutex;
    return threadsExceptionMutex;
}

std::unordered_map<DWORD, ExceptionCallbackType> &GetThreadsExceptionCallbackType()
{
    static std::unordered_map<DWORD, ExceptionCallbackType> threadsExceptionCallbackType;
    return threadsExceptionCallbackType;
}

// Note: Exception callbacks are called with different exception callback types,
// and we need to know the exception type related to the current stop event.
std::unordered_map<DWORD, ExceptionBreakMode> &GetThreadsExceptionBreakMode()
{
    static std::unordered_map<DWORD, ExceptionBreakMode> threadsExceptionBreakMode;
    return threadsExceptionBreakMode;
}

std::mutex &GetBreakpointsMutex()
{
    static std::mutex breakpointsMutex;
    return breakpointsMutex;
}

struct ManagedExceptionBreakpoint
{
    uint32_t id{0};
    ExceptionCategory categoryHint{ExceptionCategory::ANY};
    std::unordered_set<std::string> conditions; // Note, only exception type related conditions are allowed for now.
    std::vector<std::string> wildcardConditions; // Note, wildcard conditions are stored without the trailing '*' and matched as a prefix of the exception type name.

    ManagedExceptionBreakpoint() = default;
    void ToBreakpoint(Breakpoint &breakpoint) const;

    ManagedExceptionBreakpoint(ManagedExceptionBreakpoint &&) = default;
    ManagedExceptionBreakpoint(const ManagedExceptionBreakpoint &) = delete;
    ManagedExceptionBreakpoint &operator=(ManagedExceptionBreakpoint &&) = default;
    ManagedExceptionBreakpoint &operator=(const ManagedExceptionBreakpoint &) = delete;
    ~ManagedExceptionBreakpoint() = default;
};

void ManagedExceptionBreakpoint::ToBreakpoint(Breakpoint &breakpoint) const
{
    breakpoint.id = this->id;
    breakpoint.verified = true;
}

// Note, ExceptionBreakpointFilter::Size is used as the container size.
std::vector<std::unordered_multimap<size_t, ManagedExceptionBreakpoint>> &GetExceptionBreakpoints()
{
    static std::vector<std::unordered_multimap<size_t, ManagedExceptionBreakpoint>> exceptionBreakpoints(
        static_cast<size_t>(ExceptionBreakpointFilter::Size));
    return exceptionBreakpoints;
}

bool IsTopFrameExceptionDispatchInfoThrow(ICorDebugThread *pThread)
{
    if ((GetPrivateCoreLibModAddress() == 0 || GetExceptionDispatchInfoThrowMethodDef() == mdMethodDefNil) &&
        FAILED(FindExceptionDispatchInfoThrow(pThread, GetPrivateCoreLibModAddress(), GetExceptionDispatchInfoThrowMethodDef())))
    {
        return false;
    }

    ToRelease<ICorDebugFrame> trFrame;
    ToRelease<ICorDebugFunction> trFunction;
    ToRelease<ICorDebugModule> trModule;
    CORDB_ADDRESS modAddress = 0;
    mdMethodDef methodDef = mdMethodDefNil;

    return SUCCEEDED(pThread->GetActiveFrame(&trFrame)) &&
           trFrame != nullptr &&
           SUCCEEDED(trFrame->GetFunction(&trFunction)) &&
           SUCCEEDED(trFunction->GetModule(&trModule)) &&
           SUCCEEDED(trModule->GetBaseAddress(&modAddress)) &&
           SUCCEEDED(trFunction->GetToken(&methodDef)) &&
           GetPrivateCoreLibModAddress() == modAddress &&
           GetExceptionDispatchInfoThrowMethodDef() == methodDef;
}

// Return:
// true - covered by filter, need to emit exception event
// false - not covered by filter, ignore exception
bool CoveredByFilter(ExceptionBreakpointFilter filterId, const std::string &excType, ExceptionCategory excCategory)
{
    assert(excCategory != ExceptionCategory::ANY); // caller must know category: CLR = Exception() callback, MDA = MDANotification() callback
    const std::scoped_lock lock(GetBreakpointsMutex());

    // Note, in the case of an unhandled exception, the event is emitted by default.
    bool covered = (filterId == ExceptionBreakpointFilter::UNHANDLED);
    const auto &exceptionBreakpoints = GetExceptionBreakpoints().at(static_cast<size_t>(filterId));

    // Note, no breakpoints for this filter means nothing to scan and no negation string to build.
    if (exceptionBreakpoints.empty())
    {
        return covered;
    }

    // Note, built lazily below, since wildcard-only configurations do not need it.
    std::string negativeExcType;
    bool negativeExcTypeBuilt = false;

    // Check wildcard conditions first.
    for (const auto &expb : exceptionBreakpoints)
    {
        if (expb.second.categoryHint != excCategory &&
            expb.second.categoryHint != ExceptionCategory::ANY)
        {
            continue;
        }

        for (const auto &wildcardCondition : expb.second.wildcardConditions)
        {
            // Note, a lone '*' wildcard (stored as an empty string) matches any exception type.
            if (wildcardCondition.empty())
            {
                covered = true;
                continue;
            }

            // Negated wildcard ("!<prefix>*") match: do not break on this exception type.
            // Note, negation takes priority over a positive match, regardless of the container iteration order.
            if (wildcardCondition.front() == '!' &&
                excType.compare(0, wildcardCondition.size() - 1, wildcardCondition, 1, std::string::npos) == 0)
            {
                return false;
            }

            // Positive (non-negated) wildcard match: break on this exception type.
            if (excType.rfind(wildcardCondition, 0) == 0)
            {
                covered = true;
            }
        }
    }

    for (const auto &expb : exceptionBreakpoints)
    {
        if (expb.second.categoryHint != excCategory &&
            expb.second.categoryHint != ExceptionCategory::ANY)
        {
            continue;
        }

        // Note, a breakpoint with no condition covers all exception types.
        // Note, a breakpoint with only wildcard conditions is not handled here,
        // since such a breakpoint covers only exception types matched by its wildcards.
        if (expb.second.conditions.empty())
        {
            if (expb.second.wildcardConditions.empty())
            {
                covered = true;
            }
            continue;
        }

        if (!negativeExcTypeBuilt)
        {
            negativeExcType = '!' + excType;
            negativeExcTypeBuilt = true;
        }

        // Negated condition ("!<exception type>") match: do not break on this exception type.
        // Note, negation takes priority over a positive match, regardless of the container iteration order.
        if (expb.second.conditions.find(negativeExcType) != expb.second.conditions.cend())
        {
            return false;
        }

        // Positive (non-negated) condition match: break on this exception type.
        if (expb.second.conditions.find(excType) != expb.second.conditions.cend())
        {
            covered = true;
        }
    }

    return covered;
}

} // unnamed namespace

HRESULT SetExceptionBreakpoints(const std::vector<ExceptionBreakpoint> &exceptionBreakpoints,
                                std::vector<Breakpoint> &breakpoints, const FunctionRef<uint32_t()> &getId)
{
    const std::scoped_lock lock(GetBreakpointsMutex());

    std::vector<size_t> expHashes;
    expHashes.reserve(exceptionBreakpoints.size());
    for (const auto &expb : exceptionBreakpoints)
    {
        expHashes.emplace_back(CalculateExceptionBreakpointHash(expb));
    }

    // Remove old breakpoints
    std::vector<std::unordered_set<size_t>> expBreakpoints(static_cast<size_t>(ExceptionBreakpointFilter::Size));
    for (size_t index = 0; index < exceptionBreakpoints.size(); ++index)
    {
        expBreakpoints.at(static_cast<size_t>(exceptionBreakpoints.at(index).filterId)).insert(expHashes.at(index));
    }
    for (size_t filter = 0; filter < static_cast<size_t>(ExceptionBreakpointFilter::Size); ++filter)
    {
        auto &exceptionBreakpointsByFilter = GetExceptionBreakpoints().at(filter);
        const auto &expectedHashes = expBreakpoints.at(filter);
        for (auto it = exceptionBreakpointsByFilter.begin(); it != exceptionBreakpointsByFilter.end();)
        {
            if (expectedHashes.find(it->first) == expectedHashes.cend())
            {
                it = exceptionBreakpointsByFilter.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    if (exceptionBreakpoints.empty())
    {
        return S_OK;
    }

    breakpoints.reserve(breakpoints.size() + exceptionBreakpoints.size());

    // Export exception breakpoints
    for (size_t index = 0; index < exceptionBreakpoints.size(); ++index)
    {
        const ExceptionBreakpoint &expb = exceptionBreakpoints.at(index);
        const size_t expHash = expHashes.at(index);

        Breakpoint breakpoint;

        auto &exceptionBreakpointsByFilter = GetExceptionBreakpoints().at(static_cast<size_t>(expb.filterId));
        const auto b = exceptionBreakpointsByFilter.find(expHash);
        if (b == exceptionBreakpointsByFilter.cend())
        {
            // New breakpoint
            ManagedExceptionBreakpoint bp;
            bp.id = getId();
            bp.categoryHint = expb.categoryHint;
            bp.conditions = expb.conditions;
            bp.wildcardConditions = expb.wildcardConditions;

            bp.ToBreakpoint(breakpoint);
            exceptionBreakpointsByFilter.emplace(expHash, std::move(bp));
        }
        else
        {
            const ManagedExceptionBreakpoint &bp = b->second;
            bp.ToBreakpoint(breakpoint);
        }

        breakpoints.push_back(std::move(breakpoint));
    }

    return S_OK;
}

HRESULT GetExceptionInfo(ICorDebugThread *pThread, ExceptionInfo &exceptionInfo)
{
    HRESULT Status = S_OK;
    ToRelease<ICorDebugValue> trExceptionValue;
    IfFailRet(pThread->GetCurrentException(&trExceptionValue));
    if (trExceptionValue == nullptr)
    {
        return E_FAIL;
    }

    DWORD tid = 0;
    IfFailRet(pThread->GetID(&tid));

    ExceptionBreakMode breakMode = ExceptionBreakMode::NEVER;
    {
        const std::scoped_lock lock(GetThreadsExceptionMutex());
        const auto &threadsExceptionBreakMode = GetThreadsExceptionBreakMode();
        const auto findBreakMode = threadsExceptionBreakMode.find(tid);
        if (findBreakMode == threadsExceptionBreakMode.cend() || findBreakMode->second == ExceptionBreakMode::NEVER)
        {
            return E_FAIL;
        }
        breakMode = findBreakMode->second;
    }

    IfFailRet(GetExceptionDetails(pThread, trExceptionValue, &exceptionInfo.details));

    std::string excModule;
    if (exceptionInfo.details.source.empty())
    {
        excModule = "<unknown module>";
    }
    else
    {
        static constexpr std::string_view moduleExtension = ".dll";
        excModule.reserve(exceptionInfo.details.source.size() + moduleExtension.size());
        excModule = exceptionInfo.details.source;
        excModule.append(moduleExtension);
    }

    GetExceptionShortDescription(breakMode, exceptionInfo.details.fullTypeName, excModule, exceptionInfo.description);

    if (!exceptionInfo.details.message.empty())
    {
        static constexpr std::string_view messagePrefix = ": '";
        static constexpr std::string_view messageClose = "'";
        exceptionInfo.description.reserve(exceptionInfo.description.size() + messagePrefix.size() +
                                          exceptionInfo.details.message.size() + messageClose.size());
        exceptionInfo.description.append(messagePrefix);
        exceptionInfo.description.append(exceptionInfo.details.message);
        exceptionInfo.description.append(messageClose);
    }

    if (exceptionInfo.details.innerException != nullptr)
    {
        // Walk the InnerException chain down to the innermost exception.
        const ExceptionDetails *innermost = exceptionInfo.details.innerException.get();
        while (innermost->innerException != nullptr)
        {
            innermost = innermost->innerException.get();
        }

        static constexpr std::string_view innerFound = "\n Inner exceptions found, see $exception in variables window for more details.";
        static constexpr std::string_view innermostPrefix = "\n Innermost exception: ";
        exceptionInfo.description.reserve(exceptionInfo.description.size() + innerFound.size() +
                                          innermostPrefix.size() + innermost->fullTypeName.size());
        exceptionInfo.description.append(innerFound);
        exceptionInfo.description.append(innermostPrefix);
        exceptionInfo.description.append(innermost->fullTypeName);
    }

    GetExceptionBreakModeName(breakMode, exceptionInfo.breakMode);
    // CLR only for now, MDA not implemented
    // TODO: need to store info about the category too (not only BreakMode) during Exception() (CLR) and MDANotification() (MDA) callbacks.
    static constexpr std::string_view idClrPrefix = "CLR/";
    exceptionInfo.exceptionId.reserve(idClrPrefix.size() + exceptionInfo.details.fullTypeName.size());
    exceptionInfo.exceptionId = idClrPrefix;
    exceptionInfo.exceptionId.append(exceptionInfo.details.fullTypeName);

    return S_OK;
}

/*
    Implemented exception callback logic by dwEventType (CorDebugExceptionCallbackType):

                  DEBUG_EXCEPTION_FIRST_CHANCE -> DEBUG_EXCEPTION_CATCH_HANDLER_FOUND
    enabled  JMC: throw                           none (reset thread status)
    disabled JMC: throw                           none (reset thread status)

    * case with ICorDebugProcess8::EnableExceptionCallbacksOutsideOfMyCode(FALSE), not used in our debugger, but must be included
                  DEBUG_EXCEPTION_USER_FIRST_CHANCE -> DEBUG_EXCEPTION_CATCH_HANDLER_FOUND
    enabled  JMC: throw                                [outside JMC] user-unhandled (reset thread status)
                                                       [inside  JMC] none (reset thread status)
    disabled JMC: throw                                none (reset thread status)

                  DEBUG_EXCEPTION_FIRST_CHANCE -> DEBUG_EXCEPTION_USER_FIRST_CHANCE -> DEBUG_EXCEPTION_CATCH_HANDLER_FOUND
    enabled  JMC: throw                           none                                 [outside JMC] user-unhandled (reset thread status)
                                                                                        [inside  JMC] none (reset thread status)
    disabled JMC: throw                           none                                 none (reset thread status)

    * fatal exception from runtime itself
                  DEBUG_EXCEPTION_UNHANDLED
    enabled  JMC: unhandled (reset thread status)
    disabled JMC: unhandled (reset thread status)

                  DEBUG_EXCEPTION_FIRST_CHANCE -> DEBUG_EXCEPTION_UNHANDLED
    enabled  JMC: throw                           unhandled (reset thread status)
    disabled JMC: throw                           unhandled (reset thread status)

    * case with ICorDebugProcess8::EnableExceptionCallbacksOutsideOfMyCode(FALSE), not used in our debugger, but must be included
                  DEBUG_EXCEPTION_USER_FIRST_CHANCE -> DEBUG_EXCEPTION_UNHANDLED
    enabled  JMC: throw                                unhandled (reset thread status)
    disabled JMC: throw                                unhandled (reset thread status)

                  DEBUG_EXCEPTION_FIRST_CHANCE -> DEBUG_EXCEPTION_USER_FIRST_CHANCE -> DEBUG_EXCEPTION_UNHANDLED
    enabled  JMC: throw                           none                                 unhandled (reset thread status)
    disabled JMC: throw                           none                                 unhandled (reset thread status)

    Reset exception thread status not only for `catch` but for `unhandled` too, since we may have not fatal unhandled exceptions,
    for example, System.AppDomainUnloadedException (https://docs.microsoft.com/en-us/dotnet/api/system.appdomainunloadedexception).

    More related info:
    https://github.com/OmniSharp/omnisharp-vscode/blob/master/debugger.md#exception-settings
    https://docs.microsoft.com/en-us/visualstudio/debugger/managing-exceptions-with-the-debugger
*/
HRESULT ManagedCallbackException(ICorDebugThread *pThread, ExceptionCallbackType eventType)
{
    HRESULT Status = S_OK;
    DWORD tid = 0;
    IfFailRet(pThread->GetID(&tid));

    ToRelease<ICorDebugValue> trExceptionValue;
    IfFailRet(pThread->GetCurrentException(&trExceptionValue));
    if (trExceptionValue == nullptr)
    {
        return E_FAIL;
    }

    const bool justMyCode = Config::GetJustMyCode();
    std::string displayExcTypeName;
    if (eventType == ExceptionCallbackType::FIRST_CHANCE ||
        eventType == ExceptionCallbackType::USER_FIRST_CHANCE ||
        eventType == ExceptionCallbackType::UNHANDLED ||
        (eventType == ExceptionCallbackType::CATCH_HANDLER_FOUND && justMyCode))
    {
        if (FAILED(MetadataHelpers::GetFQDisplayTypeName(trExceptionValue, displayExcTypeName)))
        {
            displayExcTypeName = "<unknown exception>";
        }
    }

    const std::scoped_lock lock(GetThreadsExceptionMutex());

    std::unordered_map<DWORD, ExceptionCallbackType> &threadsExceptionCallbackType = GetThreadsExceptionCallbackType();
    std::unordered_map<DWORD, ExceptionBreakMode> &threadsExceptionBreakMode = GetThreadsExceptionBreakMode();

    switch (eventType)
    {
        case ExceptionCallbackType::FIRST_CHANCE:
        {
            // Prevent debugger from breaking on internal async state machine rethrow when user code leaves an exception unhandled.
            if (IsTopFrameExceptionDispatchInfoThrow(pThread))
            {
                threadsExceptionCallbackType.insert_or_assign(tid, ExceptionCallbackType::FIRST_CHANCE);

                return S_IGNORE;
            }

            // Important, reset previous stage for this thread.
            const auto itBreakMode = threadsExceptionBreakMode.try_emplace(tid, ExceptionBreakMode::NEVER).first;
            itBreakMode->second = ExceptionBreakMode::NEVER;

            threadsExceptionCallbackType.insert_or_assign(tid, ExceptionCallbackType::FIRST_CHANCE);

            if (!CoveredByFilter(ExceptionBreakpointFilter::THROW, displayExcTypeName, ExceptionCategory::CLR) &&
                !CoveredByFilter(ExceptionBreakpointFilter::THROW_USER_UNHANDLED, displayExcTypeName, ExceptionCategory::CLR))
            {
                return S_IGNORE;
            }

            itBreakMode->second = ExceptionBreakMode::THROW;
            break;
        }

        case ExceptionCallbackType::USER_FIRST_CHANCE:
        {
            // In case we already "THROW" at FIRST CHANCE, don't emit "THROW" event again.
            const auto [itCallbackType, inserted] = threadsExceptionCallbackType.try_emplace(tid, ExceptionCallbackType::USER_FIRST_CHANCE);
            if (!inserted)
            {
                itCallbackType->second = ExceptionCallbackType::USER_FIRST_CHANCE;
                return S_IGNORE;
            }

            if (!CoveredByFilter(ExceptionBreakpointFilter::THROW, displayExcTypeName, ExceptionCategory::CLR) &&
                !CoveredByFilter(ExceptionBreakpointFilter::THROW_USER_UNHANDLED, displayExcTypeName, ExceptionCategory::CLR))
            {
                return S_IGNORE;
            }

            threadsExceptionBreakMode.insert_or_assign(tid, ExceptionBreakMode::THROW);
            break;
        }

        case ExceptionCallbackType::CATCH_HANDLER_FOUND:
        {
            assert(threadsExceptionCallbackType.find(tid) != threadsExceptionCallbackType.cend());

            if (!justMyCode ||
                threadsExceptionCallbackType.at(tid) == ExceptionCallbackType::FIRST_CHANCE)
            {
                threadsExceptionCallbackType.erase(tid);
                return S_IGNORE;
            }

            if (!CoveredByFilter(ExceptionBreakpointFilter::USER_UNHANDLED, displayExcTypeName, ExceptionCategory::CLR) &&
                !CoveredByFilter(ExceptionBreakpointFilter::THROW_USER_UNHANDLED, displayExcTypeName, ExceptionCategory::CLR))
            {
                threadsExceptionCallbackType.erase(tid);
                return S_IGNORE;
            }

            threadsExceptionCallbackType.erase(tid);

            threadsExceptionBreakMode.insert_or_assign(tid, ExceptionBreakMode::USER_UNHANDLED);
            break;
        }

        case ExceptionCallbackType::USER_CATCH_HANDLER_FOUND:
        {
            assert(threadsExceptionCallbackType.find(tid) != threadsExceptionCallbackType.cend());
            assert(threadsExceptionCallbackType.at(tid) == ExceptionCallbackType::USER_FIRST_CHANCE);

            threadsExceptionCallbackType.erase(tid);
            return S_IGNORE;
        }

        case ExceptionCallbackType::UNHANDLED:
        {
            threadsExceptionCallbackType.erase(tid);

            if (!CoveredByFilter(ExceptionBreakpointFilter::UNHANDLED, displayExcTypeName, ExceptionCategory::CLR))
            {
                return S_IGNORE;
            }

            threadsExceptionBreakMode.insert_or_assign(tid, ExceptionBreakMode::UNHANDLED);
            break;
        }

        default:
            assert(false);
            return E_INVALIDARG;
    }

    return S_OK;
}

HRESULT ManagedCallbackExitThread(ICorDebugThread *pThread)
{
    HRESULT Status = S_OK;
    DWORD tid = 0;
    IfFailRet(pThread->GetID(&tid));

    const std::scoped_lock lock(GetThreadsExceptionMutex());
    GetThreadsExceptionBreakMode().erase(tid);
    GetThreadsExceptionCallbackType().erase(tid);

    return S_OK;
}

void Initialize()
{
    {
        const std::scoped_lock lock(GetThreadsExceptionMutex());

        GetThreadsExceptionBreakMode().clear();
        GetThreadsExceptionCallbackType().clear();
        GetPrivateCoreLibModAddress() = 0;
        GetExceptionDispatchInfoThrowMethodDef() = mdMethodDefNil;
    }

    const std::scoped_lock lock(GetBreakpointsMutex());

    for (auto &entry : GetExceptionBreakpoints())
    {
        entry.clear();
    }
}

void Cleanup()
{
    // Don't clear GetExceptionBreakpoints() here: it stores data provided from the protocol,
    // which must survive `restart`. Reset only the per-thread exception state, which is
    // runtime data of the stopped process.
    const std::scoped_lock lock(GetThreadsExceptionMutex());
    GetThreadsExceptionBreakMode().clear();
    GetThreadsExceptionCallbackType().clear();
    GetPrivateCoreLibModAddress() = 0;
    GetExceptionDispatchInfoThrowMethodDef() = mdMethodDefNil;
}

} // namespace dncdbg::ExceptionBreakpoints
