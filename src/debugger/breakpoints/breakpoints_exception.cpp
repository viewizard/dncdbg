// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/breakpoints/breakpoints_exception.h"
#include "config/config.h"
#include "debugger/breakpoints/internal_helpers.h"
#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/valueprint.h" // NOLINT(misc-include-cleaner) - unit tests related nolint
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
#include <utility>

namespace DNCDbg::ExceptionBreakpoints
{

namespace
{

size_t CalculateExceptionBreakpointHash(const ExceptionBreakpoint &expb) noexcept
{
    try
    {
        size_t hash = 0;

        // Hash categoryHint (enum value)
        hash = BreakpointHelpers::HashCombine(hash, static_cast<size_t>(expb.categoryHint));

        // Note, the number of exception type conditions is hashed as well, since the same exception types form
        // different breakpoints as exception type conditions and as wildcard conditions: an exception type condition
        // matches the exception type exactly, while a wildcard condition matches it as a prefix.
        hash = BreakpointHelpers::HashCombine(hash, expb.conditions.size());

        // Hash all conditions in a deterministic order
        // Note, unordered_set iteration order is not guaranteed, so we need to sort
        // for consistent hash values across different runs.
        std::vector<const std::string *> sortedConditions;
        sortedConditions.reserve(expb.conditions.size());
        for (const auto &condition : expb.conditions)
        {
            sortedConditions.emplace_back(&condition);
        }
        std::sort(sortedConditions.begin(), sortedConditions.end(),
                  [](const std::string *pLhs, const std::string *pRhs) { return *pLhs < *pRhs; });

        const std::hash<std::string> stringHasher;
        hash = std::accumulate(sortedConditions.cbegin(), sortedConditions.cend(), hash,
                               [&stringHasher](size_t h, const std::string *pCondition)
        { return BreakpointHelpers::HashCombine(h, stringHasher(*pCondition)); });

        // Hash all wildcard conditions in a deterministic order
        // Note, wildcardConditions preserves the token order of the condition string and
        // may contain duplicates, so it is sorted and deduplicated here for consistent
        // hash values across different runs.
        sortedConditions.clear();
        sortedConditions.reserve(expb.wildcardConditions.size());
        for (const auto &wildcardCondition : expb.wildcardConditions)
        {
            sortedConditions.emplace_back(&wildcardCondition);
        }
        std::sort(sortedConditions.begin(), sortedConditions.end(),
                  [](const std::string *pLhs, const std::string *pRhs) { return *pLhs < *pRhs; });
        sortedConditions.erase(std::unique(sortedConditions.begin(), sortedConditions.end(),
                                           [](const std::string *pLhs, const std::string *pRhs)
        { return *pLhs == *pRhs; }),
                               sortedConditions.end());

        hash = std::accumulate(sortedConditions.cbegin(), sortedConditions.cend(), hash,
                               [&stringHasher](size_t h, const std::string *pCondition)
        { return BreakpointHelpers::HashCombine(h, stringHasher(*pCondition)); });

        return hash;
    }
    catch (...)
    {
        // If memory allocation fails, return a hash based only on categoryHint.
        // This maintains the noexcept guarantee while providing a deterministic fallback.
        size_t fallbackHash = 0;
        fallbackHash = BreakpointHelpers::HashCombine(fallbackHash, static_cast<size_t>(expb.categoryHint));
        return fallbackHash;
    }
}

void GetExceptionShortDescription(ExceptionBreakMode breakMode, const std::string &excType,
                                  const std::string &excModule, std::string &result)
{
    constexpr std::string_view thrownPrefix = "Exception thrown: '";
    constexpr std::string_view thrownInfix = "' in ";
    constexpr std::string_view userUnhandledPrefix = "An exception of type '";
    constexpr std::string_view occurredInfix = "' occurred in ";
    constexpr std::string_view userUnhandledSuffix = " but was not handled in user code";
    constexpr std::string_view unhandledPrefix = "An unhandled exception of type '";

    result.clear();

    switch (breakMode)
    {
        case ExceptionBreakMode::Throw:
            result.reserve(thrownPrefix.size() + excType.size() + thrownInfix.size() + excModule.size());
            result.append(thrownPrefix);
            result.append(excType);
            result.append(thrownInfix);
            result.append(excModule);
            break;

        case ExceptionBreakMode::UserUnhandled:
            result.reserve(userUnhandledPrefix.size() +
                           excType.size() +
                           occurredInfix.size() +
                           excModule.size() +
                           userUnhandledSuffix.size());
            result.append(userUnhandledPrefix);
            result.append(excType);
            result.append(occurredInfix);
            result.append(excModule);
            result.append(userUnhandledSuffix);
            break;

        case ExceptionBreakMode::Unhandled:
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
        case ExceptionBreakMode::Throw:
            result = "always";
            break;

        case ExceptionBreakMode::UserUnhandled:
            result = "userUnhandled";
            break;

        case ExceptionBreakMode::Unhandled:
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
    HRESULT hr = S_OK;
    static const std::string moduleFileName("System.Private.CoreLib.dll");
    static const WSTRING typeName(W("System.Runtime.ExceptionServices.ExceptionDispatchInfo"));
    static const WSTRING methodName(W("Throw"));
    ToRelease<ICorDebugFunction> trFunction;
    IfFailRet(EvalMetadataHelpers::FindFunctionInModule(pThread, moduleFileName, typeName, methodName, &trFunction));

    ToRelease<ICorDebugModule> trModule;
    IfFailRet(trFunction->GetModule(&trModule));

    if (FAILED(hr = trModule->GetBaseAddress(&modAddress)) || FAILED(hr = trFunction->GetToken(&methodDef)))
    {
        modAddress = 0;
        methodDef = mdMethodDefNil;
        return hr;
    }

    return S_OK;
}

HRESULT GetExceptionDetails(ICorDebugThread *pThread, ICorDebugValue *pExceptionValue, ExceptionDetails *pDetails)
{
    constexpr std::string_view descriptionMark = "**";
    constexpr std::string_view formattedMessageOpen = " '";
    constexpr std::string_view messageClose = "'";

    pExceptionValue->AddRef();
    ToRelease<ICorDebugValue> trExceptionValue(pExceptionValue);

    const uint32_t innerExceptionWalkLimit = Config::GetInnerExceptionWalkLimit();
    uint32_t innerExceptionCount = 0;

    while (pDetails != nullptr)
    {
        // The inner exception is collected for the next node of the chain, so the holder is local to the iteration:
        // the value of the previous node is moved into the walk and is not used again.
        ToRelease<ICorDebugValue> trInnerExceptionValue;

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
                                 const Walkers::GetValueCallback &getValue, Walkers::SetterData *,
                                 std::string *) -> HRESULT
        {
            const std::string_view memberNameView(memberName);
            const auto getMemberValue = [&](std::string_view name, bool expectString,
                                            ToRelease<ICorDebugValue> &trValue) -> bool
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
                if (FAILED(trValue->QueryInterface(IID_ICorDebugReferenceValue,
                                                   reinterpret_cast<void **>(&trReferenceValue))) ||
                    FAILED(trReferenceValue->IsNull(&isNull)) ||
                    isNull == TRUE)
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
                trInnerExceptionValue = std::move(trMemberValue);
            }

            return S_OK; // Return success to continue walking.
        });

        pDetails->formattedDescription.clear();
        pDetails->formattedDescription.reserve(descriptionMark.size() +
                                               pDetails->fullTypeName.size() +
                                               descriptionMark.size() +
                                               formattedMessageOpen.size() +
                                               pDetails->message.size() +
                                               messageClose.size());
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
        if (trInnerExceptionValue != nullptr && innerExceptionCount < innerExceptionWalkLimit)
        {
            pDetails->innerException = std::make_unique<ExceptionDetails>();
            pDetails = pDetails->innerException.get();
            trExceptionValue = std::move(trInnerExceptionValue);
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

// Note, exception callbacks are called with different exception callback types,
// and we need to know the break mode of the exception that the current stop event reports.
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
    ExceptionCategory categoryHint{ExceptionCategory::Any};
    std::unordered_set<std::string> conditions;  // Note, only exception type related conditions are allowed for now.
    std::vector<std::string> wildcardConditions; // Note, wildcard conditions are stored without the trailing '*' and
                                                 // matched as a prefix of the exception type name.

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
        FAILED(FindExceptionDispatchInfoThrow(pThread, GetPrivateCoreLibModAddress(),
                                              GetExceptionDispatchInfoThrowMethodDef())))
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
    // Caller must know category: CLR = Exception() callback, MDA = MDANotification() callback.
    assert(excCategory != ExceptionCategory::Any);
    const std::scoped_lock lock(GetBreakpointsMutex());

    // Note, in the case of an unhandled exception, the event is emitted by default.
    bool covered = (filterId == ExceptionBreakpointFilter::Unhandled);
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
        if (expb.second.categoryHint != excCategory && expb.second.categoryHint != ExceptionCategory::Any)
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
        if (expb.second.categoryHint != excCategory && expb.second.categoryHint != ExceptionCategory::Any)
        {
            continue;
        }

        // Note, a breakpoint without conditions covers all exception types.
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
    HRESULT hr = S_OK;
    ToRelease<ICorDebugValue> trExceptionValue;
    IfFailRet(pThread->GetCurrentException(&trExceptionValue));
    if (trExceptionValue == nullptr)
    {
        return E_FAIL;
    }

    DWORD tid = 0;
    IfFailRet(pThread->GetID(&tid));

    ExceptionBreakMode breakMode = ExceptionBreakMode::Never;
    {
        const std::scoped_lock lock(GetThreadsExceptionMutex());
        const auto &threadsExceptionBreakMode = GetThreadsExceptionBreakMode();
        const auto findBreakMode = threadsExceptionBreakMode.find(tid);
        if (findBreakMode == threadsExceptionBreakMode.cend() || findBreakMode->second == ExceptionBreakMode::Never)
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
        constexpr std::string_view moduleExtension = ".dll";
        excModule.reserve(exceptionInfo.details.source.size() + moduleExtension.size());
        excModule = exceptionInfo.details.source;
        excModule.append(moduleExtension);
    }

    GetExceptionShortDescription(breakMode, exceptionInfo.details.fullTypeName, excModule, exceptionInfo.description);

    if (!exceptionInfo.details.message.empty())
    {
        constexpr std::string_view messagePrefix = ": '";
        constexpr std::string_view messageClose = "'";
        exceptionInfo.description.reserve(exceptionInfo.description.size() +
                                          messagePrefix.size() +
                                          exceptionInfo.details.message.size() +
                                          messageClose.size());
        exceptionInfo.description.append(messagePrefix);
        exceptionInfo.description.append(exceptionInfo.details.message);
        exceptionInfo.description.append(messageClose);
    }

    if (exceptionInfo.details.innerException != nullptr)
    {
        // Walk the InnerException chain down to the innermost exception.
        const ExceptionDetails *pInnermost = exceptionInfo.details.innerException.get();
        while (pInnermost->innerException != nullptr)
        {
            pInnermost = pInnermost->innerException.get();
        }

        constexpr std::string_view innerFound =
            "\n Inner exceptions found, see $exception in variables window for more details.";
        constexpr std::string_view innermostPrefix = "\n Innermost exception: ";
        exceptionInfo.description.reserve(exceptionInfo.description.size() +
                                          innerFound.size() +
                                          innermostPrefix.size() +
                                          pInnermost->fullTypeName.size());
        exceptionInfo.description.append(innerFound);
        exceptionInfo.description.append(innermostPrefix);
        exceptionInfo.description.append(pInnermost->fullTypeName);
    }

    GetExceptionBreakModeName(breakMode, exceptionInfo.breakMode);
    // CLR only for now, MDA not implemented
    // TODO: need to store info about the category too (not only BreakMode) during Exception() (CLR) and
    // MDANotification() (MDA) callbacks.
    constexpr std::string_view idClrPrefix = "CLR/";
    exceptionInfo.exceptionId.reserve(idClrPrefix.size() + exceptionInfo.details.fullTypeName.size());
    exceptionInfo.exceptionId = idClrPrefix;
    exceptionInfo.exceptionId.append(exceptionInfo.details.fullTypeName);

    return S_OK;
}

// clang-format off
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

    Reset exception thread status not only for `catch` but for `unhandled` too, since we may have non-fatal unhandled exceptions,
    for example, System.AppDomainUnloadedException (https://docs.microsoft.com/en-us/dotnet/api/system.appdomainunloadedexception).

    More related info:
    https://github.com/OmniSharp/omnisharp-vscode/blob/master/debugger.md#exception-settings
    https://docs.microsoft.com/en-us/visualstudio/debugger/managing-exceptions-with-the-debugger
*/
// clang-format on

HRESULT ManagedCallbackException(ICorDebugThread *pThread, ExceptionCallbackType eventType)
{
    HRESULT hr = S_OK;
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
    if (eventType == ExceptionCallbackType::FirstChance ||
        eventType == ExceptionCallbackType::UserFirstChance ||
        eventType == ExceptionCallbackType::Unhandled ||
        (eventType == ExceptionCallbackType::CatchHandlerFound && justMyCode))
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
        case ExceptionCallbackType::FirstChance:
        {
            // Prevent debugger from breaking on internal async state machine rethrow when user code leaves an exception
            // unhandled.
            if (IsTopFrameExceptionDispatchInfoThrow(pThread))
            {
                threadsExceptionCallbackType.insert_or_assign(tid, ExceptionCallbackType::FirstChance);

                return S_IGNORE;
            }

            // Important, reset previous stage for this thread.
            const auto itBreakMode = threadsExceptionBreakMode.try_emplace(tid, ExceptionBreakMode::Never).first;
            itBreakMode->second = ExceptionBreakMode::Never;

            threadsExceptionCallbackType.insert_or_assign(tid, ExceptionCallbackType::FirstChance);

            if (!CoveredByFilter(ExceptionBreakpointFilter::Throw, displayExcTypeName, ExceptionCategory::Clr) &&
                !CoveredByFilter(ExceptionBreakpointFilter::ThrowUserUnhandled, displayExcTypeName,
                                 ExceptionCategory::Clr))
            {
                return S_IGNORE;
            }

            itBreakMode->second = ExceptionBreakMode::Throw;
            break;
        }

        case ExceptionCallbackType::UserFirstChance:
        {
            // If the exception was already reported as "Throw" at first chance, don't emit the "Throw" event again.
            const auto [itCallbackType, inserted] =
                threadsExceptionCallbackType.try_emplace(tid, ExceptionCallbackType::UserFirstChance);
            if (!inserted)
            {
                itCallbackType->second = ExceptionCallbackType::UserFirstChance;
                return S_IGNORE;
            }

            if (!CoveredByFilter(ExceptionBreakpointFilter::Throw, displayExcTypeName, ExceptionCategory::Clr) &&
                !CoveredByFilter(ExceptionBreakpointFilter::ThrowUserUnhandled, displayExcTypeName,
                                 ExceptionCategory::Clr))
            {
                return S_IGNORE;
            }

            threadsExceptionBreakMode.insert_or_assign(tid, ExceptionBreakMode::Throw);
            break;
        }

        case ExceptionCallbackType::CatchHandlerFound:
        {
            assert(threadsExceptionCallbackType.find(tid) != threadsExceptionCallbackType.cend());

            if (!justMyCode || threadsExceptionCallbackType.at(tid) == ExceptionCallbackType::FirstChance)
            {
                threadsExceptionCallbackType.erase(tid);
                return S_IGNORE;
            }

            if (!CoveredByFilter(ExceptionBreakpointFilter::UserUnhandled, displayExcTypeName,
                                 ExceptionCategory::Clr) &&
                !CoveredByFilter(ExceptionBreakpointFilter::ThrowUserUnhandled, displayExcTypeName,
                                 ExceptionCategory::Clr))
            {
                threadsExceptionCallbackType.erase(tid);
                return S_IGNORE;
            }

            threadsExceptionCallbackType.erase(tid);

            threadsExceptionBreakMode.insert_or_assign(tid, ExceptionBreakMode::UserUnhandled);
            break;
        }

        case ExceptionCallbackType::UserCatchHandlerFound:
        {
            assert(threadsExceptionCallbackType.find(tid) != threadsExceptionCallbackType.cend());

            threadsExceptionCallbackType.erase(tid);
            return S_IGNORE;
        }

        case ExceptionCallbackType::Unhandled:
        {
            threadsExceptionCallbackType.erase(tid);

            if (!CoveredByFilter(ExceptionBreakpointFilter::Unhandled, displayExcTypeName, ExceptionCategory::Clr))
            {
                return S_IGNORE;
            }

            threadsExceptionBreakMode.insert_or_assign(tid, ExceptionBreakMode::Unhandled);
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
    HRESULT hr = S_OK;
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

} // namespace DNCDbg::ExceptionBreakpoints
