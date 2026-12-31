// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/breakpoints/breakpoints_source.h"
#include "debugger/breakpoints/internal_helpers.h"
#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/evalhelpers/textwitheval.h"
#include "debugger/frames.h" // NOLINT(misc-include-cleaner) - unit tests related nolint
#include "debugger/threads.h"
#include "debuginfo/debuginfo.h"
#include "debuginfo/pdb.h"
#include "debuginfo/sourcereference.h"
#include "metadata/helpers.h"
#include "metadata/modules.h"
#include "protocol/dap_events.h"
#include "utils/hresult.h"
#include "utils/int_to_string.h"
#include "utils/logger.h"
#include "utils/torelease.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <list>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace DNCDbg::SourceBreakpoints
{

namespace
{

using LineColumn = std::pair<int32_t, int32_t>;

// Hash functor for the (line, column) key used in unordered containers.
struct LineColumnHash
{
    size_t operator()(const LineColumn &key) const noexcept
    {
        size_t hash = BreakpointHelpers::HashCombine(0, std::hash<int32_t>{}(key.first));
        hash = BreakpointHelpers::HashCombine(hash, std::hash<int32_t>{}(key.second));
        return hash;
    }
};

std::mutex &GetBreakpointsMutex()
{
    static std::mutex breakpointsMutex;
    return breakpointsMutex;
}

// Resolved location of a source breakpoint. The location identity (module address, method token and IL offset)
// is stored next to the breakpoint object, so the breakpoint callback matches the hit breakpoint with integer
// comparisons instead of several debugger API calls for each resolved location.
struct ResolvedSourceBreakpoint
{
    ToRelease<ICorDebugFunctionBreakpoint> trFuncBreakpoint;
    CORDB_ADDRESS nativeAddress{0};
    CORDB_ADDRESS modAddress{0};
    mdMethodDef methodToken{mdMethodDefNil};
    uint32_t ilOffset{0};

    ResolvedSourceBreakpoint(ICorDebugFunctionBreakpoint *pFuncBreakpoint, CORDB_ADDRESS nativeAddress_,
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

    ResolvedSourceBreakpoint(ResolvedSourceBreakpoint &&) = default;
    ResolvedSourceBreakpoint(const ResolvedSourceBreakpoint &) = delete;
    ResolvedSourceBreakpoint &operator=(ResolvedSourceBreakpoint &&) = default;
    ResolvedSourceBreakpoint &operator=(const ResolvedSourceBreakpoint &) = delete;
    ~ResolvedSourceBreakpoint() = default;
};

struct ManagedSourceBreakpoint
{
    uint32_t id{0};
    int32_t lineNum{0};
    int32_t columnNum{0};
    int32_t endLine{0};
    int32_t endColumn{0};
    uint32_t hitCount{0};
    HitCondition hitCondition;
    std::string condition;
    std::string logMessage;
    // Parsed logMessage string, each entry is a pair: <text, isExpression>.
    std::vector<std::pair<std::string, bool>> logMessageParts;
    // Bit mask of the special tokens that occur in the expression parts of the parsed logMessage
    // (see GetSpecialTokensMask() and SpecialToken).
    uint32_t specialTokensMask{0};
    // In case of a code line in a constructor, we could resolve multiple methods for the breakpoint.
    // For example, `MyType obj = new MyType(1);` will be added to all class constructors.
    std::vector<ResolvedSourceBreakpoint> resolvedBreakpoints;

    [[nodiscard]] bool IsVerified() const
    {
        return !resolvedBreakpoints.empty();
    }

    ManagedSourceBreakpoint() = default;
    ~ManagedSourceBreakpoint();

    void ToBreakpoint(Breakpoint &breakpoint, const std::string &sourceFile, int32_t sourceReference,
                      const std::string *pAlgorithm = nullptr, const std::string *pChecksum = nullptr) const;

    ManagedSourceBreakpoint(ManagedSourceBreakpoint &&) = default;
    ManagedSourceBreakpoint(const ManagedSourceBreakpoint &) = delete;
    ManagedSourceBreakpoint &operator=(ManagedSourceBreakpoint &&) = default;
    ManagedSourceBreakpoint &operator=(const ManagedSourceBreakpoint &) = delete;
};

ManagedSourceBreakpoint::~ManagedSourceBreakpoint()
{
    for (ResolvedSourceBreakpoint &resolvedBreakpoint : resolvedBreakpoints)
    {
        BreakpointHelpers::DeactivateManagedBreakpoint(resolvedBreakpoint.trFuncBreakpoint);
    }
}

void ManagedSourceBreakpoint::ToBreakpoint(Breakpoint &breakpoint, const std::string &sourceFile,
                                           int32_t sourceReference, const std::string *pAlgorithm,
                                           const std::string *pChecksum) const
{
    breakpoint.id = this->id;
    breakpoint.verified = this->IsVerified();
    breakpoint.source = Source(sourceFile, sourceReference);
    if (pAlgorithm != nullptr && pChecksum != nullptr && !(*pAlgorithm).empty() && !(*pChecksum).empty())
    {
        breakpoint.source.checksums.emplace_back(*pAlgorithm, *pChecksum);
    }
    breakpoint.line = this->lineNum;
    breakpoint.column = this->columnNum;
    breakpoint.endLine = this->endLine;
    breakpoint.endColumn = this->endColumn;
}

struct ManagedSourceBreakpointMapping
{
    SourceBreakpoint breakpoint{0, 0};
    uint32_t id{0};
    PDB::GlobalFileIndex resolvedGlobalFileIndex{};
    int32_t sourceReference{0};
    std::vector<Checksum> checksums;
    int32_t resolvedLineNum{0};   // if 0 - no resolved breakpoint available in GetSourceResolvedBreakpoints()
    int32_t resolvedColumnNum{0}; // if 0 - no resolved breakpoint available in GetSourceResolvedBreakpoints()

    void Reset()
    {
        resolvedGlobalFileIndex = PDB::GlobalFileIndex{};
        resolvedLineNum = 0;
        resolvedColumnNum = 0;
    }

    ManagedSourceBreakpointMapping() = default;
    ManagedSourceBreakpointMapping(ManagedSourceBreakpointMapping &&) = default;
    ManagedSourceBreakpointMapping(const ManagedSourceBreakpointMapping &) = delete;
    ManagedSourceBreakpointMapping &operator=(ManagedSourceBreakpointMapping &&) = delete;
    ManagedSourceBreakpointMapping &operator=(const ManagedSourceBreakpointMapping &) = delete;

    ~ManagedSourceBreakpointMapping() = default;
};

// Resolved source breakpoints:
// Mapped for fast search, the mapping data is in the container below:
// resolved global source path index -> resolved (line, column) pair -> all ManagedSourceBreakpoint objects resolved to
// this line:column.
using ResolvedBreakpointsInFile = std::unordered_map<LineColumn, std::list<ManagedSourceBreakpoint>, LineColumnHash>;
using ResolvedBreakpoints =
    std::unordered_map<PDB::GlobalFileIndex, ResolvedBreakpointsInFile, PDB::GlobalFileIndexHash>;

ResolvedBreakpoints &GetSourceResolvedBreakpoints()
{
    static ResolvedBreakpoints sourceResolvedBreakpoints;
    return sourceResolvedBreakpoints;
}

// Mapping for the input SourceBreakpoint array (input from protocol) to ManagedSourceBreakpoint or unresolved
// breakpoint. Note, unlike FunctionBreakpoints, for a resolved breakpoint the source path and/or line number could have
// changed. In this way we can connect new input data with previous data and properly add/remove resolved and unresolved
// breakpoints. The container has a structure for fast comparison of the current breakpoint data with the new breakpoint
// data from the protocol: path to source -> list of ManagedSourceBreakpointMapping that includes SourceBreakpoint (from
// protocol) and resolution-related data.
using SourceBreakpointMappingById = std::unordered_map<std::string, std::list<ManagedSourceBreakpointMapping>>;

SourceBreakpointMappingById &GetSourceBreakpointMapping()
{
    static SourceBreakpointMappingById sourceBreakpointMapping;
    return sourceBreakpointMapping;
}

// [in] pModule - optional, provide filter by module during resolve
// [in,out] bp - breakpoint data for resolve
HRESULT ResolveSourceBreakpoint(ICorDebugModule *pModule, const ManagedSourceBreakpoint &bp, const Source &source,
                                std::vector<PDB::ResolvedBreakpoint> &resolvedPoints,
                                PDB::GlobalFileIndex &globalFileIndex)
{
    if (source.path.empty() || bp.lineNum <= 0 || bp.endLine <= 0)
    {
        return E_INVALIDARG;
    }

    HRESULT hr = S_OK;
    CORDB_ADDRESS modAddress = 0;

    if (pModule != nullptr)
    {
        IfFailRet(pModule->GetBaseAddress(&modAddress));
    }

    IfFailRet(
        DebugInfo::ResolveBreakpoint(modAddress, source, bp.lineNum, bp.columnNum, &globalFileIndex, resolvedPoints));
    if (resolvedPoints.empty())
    {
        return E_FAIL;
    }

    return S_OK;
}

HRESULT ActivateSourceBreakpoint(ManagedSourceBreakpoint &bp, const std::string &sourcePath,
                                 const std::vector<PDB::ResolvedBreakpoint> &resolvedPoints)
{
    HRESULT hr = S_OK;
    CORDB_ADDRESS modAddress = 0;
    CORDB_ADDRESS modAddressTrack = 0;
    bp.resolvedBreakpoints.reserve(resolvedPoints.size());
    for (const auto &resolvedBP : resolvedPoints)
    {
        // Note, we might have a situation with the same source path in different modules.
        // DAP and the internal debugger routine don't support this case.
        IfFailRet(resolvedBP.trModule->GetBaseAddress(&modAddressTrack));
        if ((modAddress != 0U) && (modAddress != modAddressTrack))
        {
            LOGW(log << "During breakpoint resolve, multiple modules with same source file path were detected.");
            LOGW(log << "File name: " << sourcePath);
            LOGW(log << "Breakpoint activated in module: "
                     << Modules::GetModuleFilePath(resolvedPoints.at(0).trModule));
            LOGW(log << "Ignored module: " << Modules::GetModuleFilePath(resolvedBP.trModule));
            continue;
        }

        IfFailRet(BreakpointHelpers::SkipBreakpoint(resolvedBP.trModule, resolvedBP.methodToken));
        if (hr == S_SKIP)
        {
            continue;
        }

        modAddress = modAddressTrack;
        ToRelease<ICorDebugFunctionBreakpoint> trFuncBreakpoint;
        IfFailRet(BreakpointHelpers::ActivateManagedBreakpoint(modAddress, resolvedBP.methodToken, resolvedBP.ilOffset,
                                                               resolvedBP.trModule, &trFuncBreakpoint));
        CORDB_ADDRESS nativeAddress = 0;
        BreakpointHelpers::GetBreakpointNativeAddress(trFuncBreakpoint, nativeAddress);
        bp.resolvedBreakpoints.emplace_back(trFuncBreakpoint.Detach(), nativeAddress, modAddress,
                                            resolvedBP.methodToken, resolvedBP.ilOffset);
    }

    if (modAddress == 0)
    {
        return E_FAIL;
    }

    // No reason to leave extra space here, since a breakpoint could be set up for 1 module only (no more breakpoints
    // will be added).
    bp.resolvedBreakpoints.shrink_to_fit();

    // The same for multiple breakpoint resolution for one module.
    bp.lineNum = resolvedPoints.at(0).startLine;
    bp.columnNum = resolvedPoints.at(0).startColumn;
    bp.endLine = resolvedPoints.at(0).endLine;
    bp.endColumn = resolvedPoints.at(0).endColumn;

    return S_OK;
}

// Special tokens supported in the expression parts of a logpoint message (see ExpandLogMessageTokens()).
constexpr std::string_view filePosToken = "$FILEPOS";
constexpr std::string_view functionToken = "$FUNCTION";
constexpr std::string_view addressToken = "$ADDRESS";
constexpr std::string_view tidToken = "$TID";
constexpr std::string_view pidToken = "$PID";
constexpr std::string_view threadNameToken = "$TNAME";
constexpr std::string_view callerToken = "$CALLER";
constexpr std::string_view callstackToken = "$CALLSTACK";
constexpr std::string_view tickToken = "$TICK";
constexpr std::string_view hitCountToken = "$HITCOUNT";

// The special tokens are identified by an index, so the set of tokens used by a logpoint message
// is stored as a bit mask (see ManagedSourceBreakpoint::specialTokensMask).
enum class SpecialToken : uint8_t
{
    FilePos,
    Function,
    Address,
    Tid,
    Pid,
    ThreadName,
    Caller,
    Callstack,
    Tick,
    HitCount,
    Size
};

constexpr uint32_t ToTokenMask(SpecialToken token) noexcept
{
    return 1U << static_cast<uint32_t>(token);
}

// All special tokens are listed here, in the SpecialToken order, so that the expression parts of
// a logpoint message can be checked for them.
constexpr std::array specialTokens{filePosToken,    functionToken, addressToken,   tidToken,  pidToken,
                                   threadNameToken, callerToken,   callstackToken, tickToken, hitCountToken};

static_assert(specialTokens.size() == static_cast<size_t>(SpecialToken::Size),
              "The special token table must cover all SpecialToken values.");

// Returns the bit mask of the special tokens that occur in the expression parts (the text between
// curly braces) of the parsed logpoint message. All tokens are searched in a single pass, and the
// mask is stored in the breakpoint, so the message is scanned only once, when it is parsed.
uint32_t GetSpecialTokensMask(const std::vector<std::pair<std::string, bool>> &logMessageParts)
{
    constexpr uint32_t allTokensMask = ToTokenMask(SpecialToken::Size) - 1U;

    uint32_t mask = 0;
    for (const auto &[text, isExpression] : logMessageParts)
    {
        if (!isExpression)
        {
            continue;
        }

        // Every special token starts with '$', so the text is scanned only at the '$' positions
        // instead of once per token.
        const std::string_view view = text;
        for (size_t pos = view.find('$'); pos != std::string_view::npos && mask != allTokensMask;
             pos = view.find('$', pos + 1))
        {
            for (size_t index = 0; index < specialTokens.size(); ++index)
            {
                const uint32_t tokenMask = 1U << static_cast<uint32_t>(index);
                if ((mask & tokenMask) != 0U)
                {
                    continue; // the token was already found
                }

                if (view.substr(pos, specialTokens.at(index).size()) == specialTokens.at(index))
                {
                    mask |= tokenMask;
                }
            }
        }

        if (mask == allTokensMask)
        {
            break; // all tokens are found, there is no need to scan the remaining parts
        }
    }

    return mask;
}

// Message reported when the condition of a breakpoint fails to evaluate.
constexpr std::string_view conditionEvaluationErrorMessage =
    "Breakpoint error: The condition for a breakpoint failed to evaluate and will be removed. The condition was '";

// Maximum length of a decimal line or column number (the optional sign and the digits of int32_t),
// see AppendInteger().
constexpr size_t sourceLocationNumberMaxChars = static_cast<size_t>(std::numeric_limits<int32_t>::digits10) + 2;

// The ':' separator and the line number appended to the source file path in the $FILEPOS token.
constexpr size_t filePosSuffixMaxChars = 1 + sourceLocationNumberMaxChars;

// Two ':' separators, the line and column numbers, and the trailing newline that are appended to the
// condition evaluation error message.
constexpr size_t conditionErrorLocationMaxChars = 2 + (2 * sourceLocationNumberMaxChars) + 1;

// Fixed parts of the condition evaluation error message, placed between the condition, the returned error
// and the source location.
constexpr std::string_view conditionErrorDetailsPrefix = "'. The error returned was '";
constexpr std::string_view conditionErrorLocationPrefix = "'. - ";

// Wraps the text in a C# verbatim string literal (@"..."), so the evaluated value matches the text as is.
// Embedded double quotes are doubled, as the literal syntax requires.
std::string ToVerbatimStringLiteral(const std::string &text)
{
    const auto quotesCount = static_cast<size_t>(std::count(text.cbegin(), text.cend(), '"'));

    std::string result;
    result.reserve(text.size() + quotesCount + 3);
    result += "@\"";
    for (const char c : text)
    {
        if (c == '"')
        {
            result += "\"\"";
            continue;
        }

        result.push_back(c);
    }

    result += '"';
    return result;
}

// Returns the text with every special token occurrence replaced by its value.
// Tokens are expanded from left to right, so the substituted values themselves are never
// expanded again.
std::string ExpandSpecialTokens(const std::string &text,
                                const std::vector<std::pair<std::string_view, std::string>> &tokenValues)
{
    std::string result;
    // The expanded text is usually longer than the source text, because the tokens are replaced by values,
    // but the source size is still a good starting point that avoids the initial reallocations.
    result.reserve(text.size());

    // Every special token starts with '$', so the text is scanned only at the '$' positions.
    // Copying is done by ranges: [copyFrom, pos) is copied as is, the matched token is replaced by its value.
    const std::string_view view = text;
    size_t copyFrom = 0;
    size_t pos = view.find('$');
    while (pos != std::string_view::npos)
    {
        const std::pair<std::string_view, std::string> *pMatch = nullptr;
        for (const auto &tokenValue : tokenValues)
        {
            if (view.substr(pos, tokenValue.first.size()) == tokenValue.first)
            {
                pMatch = &tokenValue;
                break;
            }
        }

        if (pMatch == nullptr)
        {
            pos = view.find('$', pos + 1);
            continue;
        }

        result.append(view.data() + copyFrom, pos - copyFrom);
        result.append(pMatch->second);
        copyFrom = pos + pMatch->first.size();
        pos = view.find('$', copyFrom);
    }

    result.append(view.data() + copyFrom, view.size() - copyFrom);
    return result;
}

// Returns the fully qualified display name of the method executed by the frame (the user code, if the frame
// belongs to an async or compiler-generated state machine). Returns a placeholder if the name cannot be resolved.
std::string GetDisplayMethodName(ICorDebugFrame *pFrame)
{
    std::string displayMethodName;
    if (FAILED(EvalMetadataHelpers::GetFQDisplayRealCodeMethodName(pFrame, displayMethodName)))
    {
        displayMethodName = "[Unnamed managed method in optimized code]";
    }

    return displayMethodName;
}

// Returns the fully qualified display name of the method that called the frame (the user code, if the
// caller frame belongs to an async or compiler-generated state machine). Returns a placeholder if the
// caller cannot be resolved.
std::string GetCallerDisplayMethodName(ICorDebugFrame *pFrame)
{
    ToRelease<ICorDebugFrame> trCallerFrame;
    if (FAILED(pFrame->GetCaller(&trCallerFrame)) || trCallerFrame == nullptr)
    {
        return "[Unknown Frame]";
    }

    return GetDisplayMethodName(trCallerFrame);
}

// Returns the call stack of the thread as newline-separated frame names, starting from the current
// frame. Returns a placeholder if the stack cannot be retrieved.
std::string GetCallStack(ICorDebugThread *pThread)
{
    std::vector<StackFrame> stackFrames;
    const ThreadId threadId(Threads::GetId(pThread));

    if (FAILED(GetStackFrames(pThread, threadId, FrameLevel(0), 0, stackFrames)) || stackFrames.empty())
    {
        return "[Unknown Stack]";
    }

    size_t stackSize = stackFrames.size() - 1; // newline separators
    for (const auto &frame : stackFrames)
    {
        stackSize += frame.name.size();
    }

    std::string strStack;
    strStack.reserve(stackSize);
    for (const auto &frame : stackFrames)
    {
        if (!strStack.empty())
        {
            strStack += '\n';
        }

        strStack += frame.name;
    }

    return strStack;
}

// Returns the number of milliseconds elapsed since the steady clock epoch.
std::string GetTickCountMs()
{
    const auto now = std::chrono::steady_clock::now();
    const auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch());
    return IntegerToString(duration.count());
}

// Expands the special tokens of the current breakpoint hit in the expression parts of the parsed
// logpoint message. Text parts are copied as is. The result is stored in expandedLogMessageParts.
void ExpandLogMessageTokens(const ManagedSourceBreakpoint &b, ICorDebugThread *pThread, ICorDebugFrame *pFrame,
                            const std::string &sourceFilePath, CORDB_ADDRESS nativeAddress,
                            std::vector<std::pair<std::string, bool>> &expandedLogMessageParts)
{
    const uint32_t tokensMask = b.specialTokensMask;

    // Only the tokens that actually occur in the message are resolved, since the values of the $FUNCTION,
    // $TNAME, $CALLER and $CALLSTACK tokens are relatively expensive to obtain.
    // $TID and $PID are replaced with pseudo-variables, which the evaluator resolves to the actual IDs.
    // The vector is sized for the tokens used by the message, so no memory is wasted.
    size_t tokenCount = 0;
    for (uint32_t mask = tokensMask; mask != 0U; mask &= mask - 1U)
    {
        ++tokenCount;
    }

    std::vector<std::pair<std::string_view, std::string>> tokenValues;
    tokenValues.reserve(tokenCount);

    if ((tokensMask & ToTokenMask(SpecialToken::FilePos)) != 0U)
    {
        std::string filePos;
        filePos.reserve(sourceFilePath.size() + filePosSuffixMaxChars);
        filePos += sourceFilePath;
        filePos += ':';
        AppendInteger(filePos, b.lineNum);
        tokenValues.emplace_back(filePosToken, ToVerbatimStringLiteral(filePos));
    }
    if ((tokensMask & ToTokenMask(SpecialToken::Address)) != 0U)
    {
        tokenValues.emplace_back(addressToken, ToVerbatimStringLiteral(MetadataHelpers::AddrToString(nativeAddress)));
    }
    if ((tokensMask & ToTokenMask(SpecialToken::Tid)) != 0U)
    {
        tokenValues.emplace_back(tidToken, "$tid");
    }
    if ((tokensMask & ToTokenMask(SpecialToken::Pid)) != 0U)
    {
        tokenValues.emplace_back(pidToken, "$pid");
    }
    if ((tokensMask & ToTokenMask(SpecialToken::HitCount)) != 0U)
    {
        tokenValues.emplace_back(hitCountToken, IntegerToString(b.hitCount));
    }
    if ((tokensMask & ToTokenMask(SpecialToken::Function)) != 0U)
    {
        tokenValues.emplace_back(functionToken, ToVerbatimStringLiteral(GetDisplayMethodName(pFrame)));
    }
    if ((tokensMask & ToTokenMask(SpecialToken::ThreadName)) != 0U)
    {
        tokenValues.emplace_back(threadNameToken, ToVerbatimStringLiteral(Threads::GetThreadName(pThread)));
    }
    if ((tokensMask & ToTokenMask(SpecialToken::Caller)) != 0U)
    {
        tokenValues.emplace_back(callerToken, ToVerbatimStringLiteral(GetCallerDisplayMethodName(pFrame)));
    }
    if ((tokensMask & ToTokenMask(SpecialToken::Callstack)) != 0U)
    {
        tokenValues.emplace_back(callstackToken, ToVerbatimStringLiteral(GetCallStack(pThread)));
    }
    if ((tokensMask & ToTokenMask(SpecialToken::Tick)) != 0U)
    {
        tokenValues.emplace_back(tickToken, GetTickCountMs());
    }

    expandedLogMessageParts.reserve(b.logMessageParts.size());
    for (const auto &[text, isExpression] : b.logMessageParts)
    {
        if (isExpression)
        {
            expandedLogMessageParts.emplace_back(ExpandSpecialTokens(text, tokenValues), true);
            continue;
        }

        expandedLogMessageParts.emplace_back(text, false);
    }
}

} // unnamed namespace

HRESULT CheckBreakpointHit(ICorDebugThread *pThread, ICorDebugBreakpoint *pBreakpoint,
                           std::vector<uint32_t> &hitBreakpointIds)
{
    const std::scoped_lock lock(GetBreakpointsMutex());

    ResolvedBreakpoints &sourceResolvedBreakpoints = GetSourceResolvedBreakpoints();
    if (sourceResolvedBreakpoints.empty())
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

    ToRelease<ICorDebugFrame> trFrame;
    IfFailRet(pThread->GetActiveFrame(&trFrame));
    if (trFrame == nullptr)
    {
        return E_FAIL;
    }

    PDB::SequencePoint sp;
    PDB::GlobalFileIndex globalFileIndex;
    IfFailRet(DebugInfo::GetSequencePointByFrame(trFrame, sp, &globalFileIndex));

    const auto fileIt = sourceResolvedBreakpoints.find(globalFileIndex);
    if (fileIt == sourceResolvedBreakpoints.cend())
    {
        return E_FAIL;
    }

    ResolvedBreakpointsInFile &breakpointsInSource = fileIt->second;
    const auto lineIt = breakpointsInSource.find(LineColumn(sp.startLine, sp.startColumn));
    if (lineIt == breakpointsInSource.cend())
    {
        return S_FALSE; // Stopped at a break, but no breakpoints.
    }

    std::list<ManagedSourceBreakpoint> &bList = lineIt->second;
    if (bList.empty())
    {
        return S_FALSE; // Stopped at a break, but no breakpoints.
    }

    bool hitNativeAddressResolved = false;
    bool hitNativeAddressAvailable = false;
    CORDB_ADDRESS hitNativeAddress = 0;

    bool sourceInfoResolved = false;
    std::string sourceFilePath;
    std::string algorithm;
    std::string checksum;
    int32_t sourceReference = 0;
    const auto resolveSourceInfo = [&]() -> void
    {
        if (sourceInfoResolved)
        {
            return;
        }

        sourceInfoResolved = true;
        DebugInfo::GetSourceFile(globalFileIndex, sourceFilePath, algorithm, checksum);
        sourceReference = 0;
        SourceReference::GetSourceReference(globalFileIndex, sourceReference, sourceFilePath);
    };

    // Only one source breakpoint is active per line:column pair; iterate the breakpoints to find all
    // matching active source breakpoints and add them to hitBreakpointIds.
    std::string output;
    for (ManagedSourceBreakpoint &b : bList)
    {
        for (ResolvedSourceBreakpoint &resolvedBreakpoint : b.resolvedBreakpoints)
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
                resolveSourceInfo();

                Breakpoint breakpoint;
                b.ToBreakpoint(breakpoint, sourceFilePath, sourceReference, &algorithm, &checksum);
                breakpoint.instructionReference = MetadataHelpers::AddrToString(resolvedBreakpoint.nativeAddress);
                DAP::EmitBreakpointEvent({BreakpointEventReason::Changed, std::move(breakpoint)});
            }

            if (!b.condition.empty())
            {
                output.clear();
                if (FAILED(hr = BreakpointHelpers::IsEnableByCondition(pThread, b.condition, output)) || hr == S_FALSE)
                {
                    continue;
                }

                if (!output.empty())
                {
                    resolveSourceInfo();

                    Breakpoint breakpoint;
                    b.ToBreakpoint(breakpoint, sourceFilePath, sourceReference, &algorithm, &checksum);
                    breakpoint.instructionReference = MetadataHelpers::AddrToString(resolvedBreakpoint.nativeAddress);
                    breakpoint.message.reserve(conditionEvaluationErrorMessage.size() +
                                               b.condition.size() +
                                               conditionErrorDetailsPrefix.size() +
                                               output.size() +
                                               conditionErrorLocationPrefix.size() +
                                               sourceFilePath.size() +
                                               conditionErrorLocationMaxChars);
                    breakpoint.message.assign(conditionEvaluationErrorMessage);
                    breakpoint.message += b.condition;
                    breakpoint.message += conditionErrorDetailsPrefix;
                    breakpoint.message += output;
                    breakpoint.message += conditionErrorLocationPrefix;
                    breakpoint.message += sourceFilePath;
                    breakpoint.message += ':';
                    AppendInteger(breakpoint.message, b.lineNum);
                    breakpoint.message += ':';
                    AppendInteger(breakpoint.message, b.columnNum);
                    breakpoint.message += '\n';
                    DAP::EmitOutputEvent({OutputCategory::StdErr, breakpoint.message});
                    DAP::EmitBreakpointEvent({BreakpointEventReason::Changed, std::move(breakpoint)});
                    b.condition.clear();
                }
            }

            ++b.hitCount;

            if (!BreakpointHelpers::IsEnableByHitCondition(b.hitCount, b.hitCondition))
            {
                continue;
            }

            if (!b.logMessage.empty())
            {
                if (b.logMessageParts.empty())
                {
                    EvalTextHelpers::CreateTextWithEvalParts(b.logMessage, b.logMessageParts);
                    EvalTextHelpers::ApplyInterpolationFormats(b.logMessageParts);
                    b.specialTokensMask = GetSpecialTokensMask(b.logMessageParts);
                }

                resolveSourceInfo();

                std::string message;
                if (b.specialTokensMask != 0U)
                {
                    std::vector<std::pair<std::string, bool>> expandedLogMessageParts;
                    ExpandLogMessageTokens(b, pThread, trFrame, sourceFilePath, resolvedBreakpoint.nativeAddress,
                                           expandedLogMessageParts);
                    EvalTextHelpers::BuildTextWithEval(pThread, nullptr, expandedLogMessageParts, message);
                }
                else
                {
                    EvalTextHelpers::BuildTextWithEval(pThread, nullptr, b.logMessageParts, message);
                }

                message += '\n';
                OutputEvent event(OutputCategory::Console, std::move(message));
                event.source = Source(sourceFilePath, sourceReference);
                if (!algorithm.empty() && !checksum.empty())
                {
                    event.source.checksums.emplace_back(algorithm, checksum);
                }
                event.line = b.lineNum;
                event.column = b.columnNum;
                DAP::EmitOutputEvent(event);
                continue;
            }

            hitBreakpointIds.emplace_back(b.id);
        }
    }

    return hitBreakpointIds.empty() ? S_FALSE : S_OK; // S_FALSE - stopped at a break, but the breakpoint was not found.
}

HRESULT ManagedCallbackLoadModule(ICorDebugModule *pModule)
{
    const std::scoped_lock lock(GetBreakpointsMutex());

    ResolvedBreakpoints &sourceResolvedBreakpoints = GetSourceResolvedBreakpoints();
    SourceBreakpointMappingById &sourceBreakpointMapping = GetSourceBreakpointMapping();

    std::vector<PDB::ResolvedBreakpoint> resolvedPoints;

    for (auto &[initialPathToSource, initialBreakpoints] : sourceBreakpointMapping)
    {
        for (auto &initialBreakpoint : initialBreakpoints)
        {
            if (initialBreakpoint.resolvedLineNum != 0)
            {
                continue;
            }

            ManagedSourceBreakpoint bp;
            bp.id = initialBreakpoint.id;
            bp.lineNum = initialBreakpoint.breakpoint.line;
            bp.columnNum = initialBreakpoint.breakpoint.column;
            bp.endLine = initialBreakpoint.breakpoint.line;
            bp.endColumn = initialBreakpoint.breakpoint.column;
            PDB::GlobalFileIndex resolvedGlobalFileIndex;
            resolvedPoints.clear();
            Source source(initialPathToSource, initialBreakpoint.sourceReference);
            source.checksums = initialBreakpoint.checksums;

            if (FAILED(ResolveSourceBreakpoint(pModule, bp, source, resolvedPoints, resolvedGlobalFileIndex)) ||
                FAILED(ActivateSourceBreakpoint(bp, initialPathToSource, resolvedPoints)))
            {
                continue;
            }

            bp.condition = initialBreakpoint.breakpoint.condition;
            bp.hitCondition = initialBreakpoint.breakpoint.hitCondition;
            bp.logMessage = initialBreakpoint.breakpoint.logMessage;

            std::string resolvedPath;
            std::string algorithm;
            std::string checksum;
            DebugInfo::GetSourceFile(resolvedGlobalFileIndex, resolvedPath, algorithm, checksum);
            int32_t sourceReference = 0;
            SourceReference::GetSourceReference(resolvedGlobalFileIndex, sourceReference, resolvedPath);

            Breakpoint breakpoint;
            bp.ToBreakpoint(breakpoint, resolvedPath, sourceReference, &algorithm, &checksum);
            DAP::EmitBreakpointEvent({BreakpointEventReason::Changed, std::move(breakpoint)});

            initialBreakpoint.resolvedGlobalFileIndex = resolvedGlobalFileIndex;
            initialBreakpoint.resolvedLineNum = bp.lineNum;
            initialBreakpoint.resolvedColumnNum = bp.columnNum;

            sourceResolvedBreakpoints[resolvedGlobalFileIndex]
                                     [{initialBreakpoint.resolvedLineNum, initialBreakpoint.resolvedColumnNum}]
                                         .push_back(std::move(bp));
        }
    }

    return S_OK;
}

HRESULT ManagedCallbackUnloadModule(ICorDebugModule *pModule)
{
    const std::scoped_lock lock(GetBreakpointsMutex());

    HRESULT hr = S_OK;
    CORDB_ADDRESS modAddress = 0;
    IfFailRet(pModule->GetBaseAddress(&modAddress));

    ResolvedBreakpoints &sourceResolvedBreakpoints = GetSourceResolvedBreakpoints();
    SourceBreakpointMappingById &sourceBreakpointMapping = GetSourceBreakpointMapping();

    std::unordered_set<uint32_t> removedIds;

    for (auto fit = sourceResolvedBreakpoints.begin(); fit != sourceResolvedBreakpoints.end();)
    {
        ResolvedBreakpointsInFile &fileResolvedBreakpoints = fit->second;

        for (auto lit = fileResolvedBreakpoints.begin(); lit != fileResolvedBreakpoints.end();)
        {
            std::list<ManagedSourceBreakpoint> &lineResolvedBreakpoints = lit->second;

            for (auto it = lineResolvedBreakpoints.begin(); it != lineResolvedBreakpoints.end();)
            {
                ManagedSourceBreakpoint &managedSourceBreakpoint = *it;

                assert(!managedSourceBreakpoint.resolvedBreakpoints.empty());

                // Check only the first element, see ActivateSourceBreakpoint() code:
                // the debugger doesn't support breakpoints with the same source name in different modules.
                if (managedSourceBreakpoint.resolvedBreakpoints.at(0).modAddress != modAddress)
                {
                    ++it;
                }
                else
                {
                    removedIds.emplace(managedSourceBreakpoint.id);
                    it = lineResolvedBreakpoints.erase(it);
                }
            }

            if (lineResolvedBreakpoints.empty())
            {
                lit = fileResolvedBreakpoints.erase(lit);
            }
            else
            {
                ++lit;
            }
        }

        if (fileResolvedBreakpoints.empty())
        {
            fit = sourceResolvedBreakpoints.erase(fit);
        }
        else
        {
            ++fit;
        }
    }

    // Reset removed resolved breakpoints.
    for (auto &sourceBreakpoints : sourceBreakpointMapping)
    {
        for (auto &bp : sourceBreakpoints.second)
        {
            if (removedIds.find(bp.id) != removedIds.cend())
            {
                bp.Reset();

                Breakpoint breakpoint;
                breakpoint.id = bp.id;
                breakpoint.verified = false;
                breakpoint.message = "Breakpoint reset at module unload.";
                DAP::EmitBreakpointEvent({BreakpointEventReason::Changed, std::move(breakpoint)});
            }
        }
    }

    return S_OK;
}

HRESULT SetSourceBreakpoints(bool haveProcess, const Source &source,
                             const std::vector<SourceBreakpoint> &sourceBreakpoints,
                             std::vector<Breakpoint> &breakpoints, const FunctionRef<uint32_t()> &getId)
{
    const std::scoped_lock lock(GetBreakpointsMutex());

    breakpoints.reserve(breakpoints.size() + sourceBreakpoints.size());

    ResolvedBreakpoints &sourceResolvedBreakpoints = GetSourceResolvedBreakpoints();
    SourceBreakpointMappingById &sourceBreakpointMapping = GetSourceBreakpointMapping();

    const auto RemoveResolvedByInitialBreakpoint =
        [&sourceResolvedBreakpoints](ManagedSourceBreakpointMapping &initialBreakpoint)
    {
        // if 0 - no resolved breakpoint available in GetSourceResolvedBreakpoints()
        if (initialBreakpoint.resolvedLineNum == 0)
        {
            return S_OK;
        }

        const auto bMap_it = sourceResolvedBreakpoints.find(initialBreakpoint.resolvedGlobalFileIndex);
        if (bMap_it == sourceResolvedBreakpoints.cend())
        {
            return E_FAIL;
        }

        const auto bList_it =
            bMap_it->second.find(LineColumn(initialBreakpoint.resolvedLineNum, initialBreakpoint.resolvedColumnNum));
        if (bList_it == bMap_it->second.cend())
        {
            return E_FAIL;
        }

        for (auto itList = bList_it->second.begin(); itList != bList_it->second.end();)
        {
            if ((*itList).id == initialBreakpoint.id)
            {
                itList = bList_it->second.erase(itList);
                break;
            }
            else
            {
                ++itList;
            }
        }

        if (bList_it->second.empty())
        {
            bMap_it->second.erase(bList_it);
            if (bMap_it->second.empty())
            {
                sourceResolvedBreakpoints.erase(bMap_it);
            }
        }

        return S_OK;
    };

    HRESULT hr = S_OK;
    if (sourceBreakpoints.empty())
    {
        const auto it = sourceBreakpointMapping.find(source.path);
        if (it != sourceBreakpointMapping.cend())
        {
            for (auto &initialBreakpoint : it->second)
            {
                Breakpoint breakpoint;
                breakpoint.id = initialBreakpoint.id;
                breakpoint.verified = initialBreakpoint.resolvedLineNum != 0;
                const BreakpointEvent event(BreakpointEventReason::Removed, std::move(breakpoint));
                DAP::EmitBreakpointEvent(event);

                IfFailRet(RemoveResolvedByInitialBreakpoint(initialBreakpoint));
            }
            sourceBreakpointMapping.erase(it);
        }
        return S_OK;
    }

    auto &breakpointsInSource = sourceBreakpointMapping[source.path];
    // Note, unlike before column support was added, an IDE may provide multiple breakpoints
    // on one line (with different columns). Key the requested breakpoints by the (line, column) pair
    // to tell them apart. The value is filled below with the mapping of the already known breakpoint,
    // so a nullptr value means that the breakpoint is new.
    // A sorted vector with unique keys is used instead of a hash map: it needs a single allocation
    // and no per-node memory, and binary search is fast enough for the small number of requests.
    using RequestedBreakpoint = std::pair<LineColumn, ManagedSourceBreakpointMapping *>;
    std::vector<RequestedBreakpoint> breakpointsInSourceMap;
    breakpointsInSourceMap.reserve(sourceBreakpoints.size());
    for (const auto &sb : sourceBreakpoints)
    {
        breakpointsInSourceMap.emplace_back(LineColumn(sb.line, sb.column), nullptr);
    }
    std::sort(breakpointsInSourceMap.begin(), breakpointsInSourceMap.end(),
              [](const RequestedBreakpoint &lhs, const RequestedBreakpoint &rhs) { return lhs.first < rhs.first; });
    breakpointsInSourceMap.erase(std::unique(breakpointsInSourceMap.begin(), breakpointsInSourceMap.end(),
                                             [](const RequestedBreakpoint &lhs, const RequestedBreakpoint &rhs)
    { return lhs.first == rhs.first; }),
                                 breakpointsInSourceMap.end());

    const auto findRequested =
        [&breakpointsInSourceMap](const LineColumn &key) -> std::vector<RequestedBreakpoint>::iterator
    {
        const auto it = std::lower_bound(breakpointsInSourceMap.begin(), breakpointsInSourceMap.end(), key,
                                         [](const RequestedBreakpoint &entry, const LineColumn &value)
        { return entry.first < value; });
        return (it != breakpointsInSourceMap.end() && it->first == key) ? it : breakpointsInSourceMap.end();
    };

    // Remove old breakpoints
    for (auto it = breakpointsInSource.begin(); it != breakpointsInSource.end();)
    {
        ManagedSourceBreakpointMapping &initialBreakpoint = *it;
        // Note, we don't remove the breakpoint in case `condition`, `hitCondition` or `logMessage` changed,
        // we only change these fields in the resolved breakpoint.
        const auto mapIt =
            findRequested(LineColumn(initialBreakpoint.breakpoint.line, initialBreakpoint.breakpoint.column));
        if (mapIt == breakpointsInSourceMap.end())
        {
            Breakpoint breakpoint;
            breakpoint.id = initialBreakpoint.id;
            breakpoint.verified = initialBreakpoint.resolvedLineNum != 0;
            const BreakpointEvent event(BreakpointEventReason::Removed, std::move(breakpoint));
            DAP::EmitBreakpointEvent(event);

            IfFailRet(RemoveResolvedByInitialBreakpoint(initialBreakpoint));
            it = breakpointsInSource.erase(it);
        }
        else
        {
            assert(mapIt->second == nullptr);
            mapIt->second = &initialBreakpoint;
            ++it;
        }
    }

    // Note, DAP requires that "sourceBreakpoints" and "functionBreakpoints" must have the same indexes for the same
    // breakpoints.

    std::vector<PDB::ResolvedBreakpoint> resolvedPoints;

    for (const auto &sb : sourceBreakpoints)
    {
        const int32_t line = sb.line;
        const int32_t column = sb.column;
        Breakpoint breakpoint;

        const auto b = findRequested(LineColumn(line, column));
        // The request table is built from the requested locations, so the location is always found.
        assert(b != breakpointsInSourceMap.end());
        if (b->second == nullptr)
        {
            ManagedSourceBreakpointMapping initialBreakpoint;
            initialBreakpoint.breakpoint = sb;
            initialBreakpoint.id = getId();
            initialBreakpoint.sourceReference = source.sourceReference;
            initialBreakpoint.checksums = source.checksums;

            // New breakpoint
            ManagedSourceBreakpoint bp;
            bp.id = initialBreakpoint.id;
            bp.lineNum = line;
            bp.columnNum = column;
            bp.endLine = line;
            bp.endColumn = column;
            PDB::GlobalFileIndex resolvedGlobalFileIndex;
            resolvedPoints.clear();

            if (haveProcess &&
                SUCCEEDED(ResolveSourceBreakpoint(nullptr, bp, source, resolvedPoints, resolvedGlobalFileIndex)) &&
                SUCCEEDED(ActivateSourceBreakpoint(bp, source.path, resolvedPoints)))
            {
                bp.condition = initialBreakpoint.breakpoint.condition;
                bp.hitCondition = initialBreakpoint.breakpoint.hitCondition;
                bp.logMessage = initialBreakpoint.breakpoint.logMessage;

                initialBreakpoint.resolvedGlobalFileIndex = resolvedGlobalFileIndex;
                initialBreakpoint.resolvedLineNum = bp.lineNum;
                initialBreakpoint.resolvedColumnNum = bp.columnNum;

                std::string resolvedPath;
                std::string algorithm;
                std::string checksum;
                DebugInfo::GetSourceFile(resolvedGlobalFileIndex, resolvedPath, algorithm, checksum);
                int32_t sourceReference = 0;
                SourceReference::GetSourceReference(resolvedGlobalFileIndex, sourceReference, resolvedPath);

                bp.ToBreakpoint(breakpoint, resolvedPath, sourceReference, &algorithm, &checksum);
                sourceResolvedBreakpoints[resolvedGlobalFileIndex]
                                         [{initialBreakpoint.resolvedLineNum, initialBreakpoint.resolvedColumnNum}]
                                             .push_back(std::move(bp));
            }
            else
            {
                bp.ToBreakpoint(breakpoint, source.path, source.sourceReference);
                // The locations activated before the failure are deactivated together with the temporary breakpoint,
                // so the breakpoint stays unverified.
                breakpoint.verified = false;
                if (!haveProcess)
                {
                    breakpoint.message = "The breakpoint is pending and will be resolved when debugging starts.";
                }
                else
                {
                    breakpoint.message =
                        "The breakpoint will not currently be hit. No symbols have been loaded for this document.";
                }
            }

            breakpointsInSource.push_back(std::move(initialBreakpoint));
            // Store the new breakpoint in the request table as well, so the repeated requests of the same location
            // report this breakpoint instead of creating another one.
            b->second = &breakpointsInSource.back();
        }
        else
        {
            ManagedSourceBreakpointMapping &initialBreakpoint = *b->second;
            initialBreakpoint.breakpoint.condition = sb.condition;
            initialBreakpoint.breakpoint.hitCondition = sb.hitCondition;
            initialBreakpoint.breakpoint.logMessage = sb.logMessage;

            if (initialBreakpoint.resolvedLineNum != 0)
            {
                const auto bMap_it = sourceResolvedBreakpoints.find(initialBreakpoint.resolvedGlobalFileIndex);
                if (bMap_it == sourceResolvedBreakpoints.cend())
                {
                    return E_FAIL;
                }

                const auto bList_it = bMap_it->second.find(
                    LineColumn(initialBreakpoint.resolvedLineNum, initialBreakpoint.resolvedColumnNum));
                if (bList_it == bMap_it->second.cend())
                {
                    return E_FAIL;
                }

                for (auto &bp : bList_it->second)
                {
                    if (initialBreakpoint.id != bp.id)
                    {
                        continue;
                    }

                    // Existing breakpoint
                    const bool changedCondition = bp.condition != initialBreakpoint.breakpoint.condition;
                    const bool changedHitCondition = bp.hitCondition != initialBreakpoint.breakpoint.hitCondition;
                    const bool changedLogMessage = bp.logMessage != initialBreakpoint.breakpoint.logMessage;
                    bp.condition = initialBreakpoint.breakpoint.condition;
                    bp.hitCondition = initialBreakpoint.breakpoint.hitCondition;
                    bp.logMessage = initialBreakpoint.breakpoint.logMessage;
                    if (changedLogMessage)
                    {
                        bp.logMessageParts.clear();
                        bp.logMessageParts.shrink_to_fit();
                        bp.specialTokensMask = 0;
                    }

                    std::string resolvedPath;
                    std::string algorithm;
                    std::string checksum;
                    DebugInfo::GetSourceFile(initialBreakpoint.resolvedGlobalFileIndex, resolvedPath, algorithm,
                                             checksum);
                    int32_t sourceReference = 0;
                    SourceReference::GetSourceReference(initialBreakpoint.resolvedGlobalFileIndex, sourceReference,
                                                        resolvedPath);

                    bp.ToBreakpoint(breakpoint, resolvedPath, sourceReference, &algorithm, &checksum);
                    if (changedCondition || changedHitCondition || changedLogMessage)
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
                        if (changedLogMessage)
                        {
                            if (changedCondition || changedHitCondition)
                            {
                                changed += ", ";
                            }
                            changed += "logMessage";
                        }

                        breakpoint.message = "Breakpoint ";
                        breakpoint.message += changed;
                        breakpoint.message += " changed.";
                        const BreakpointEvent event(BreakpointEventReason::Changed, breakpoint);
                        DAP::EmitBreakpointEvent(event);
                        breakpoint.message.clear();
                    }
                    break;
                }
            }
            else
            {
                // Was already added, but was not yet resolved.
                ManagedSourceBreakpoint bp;
                bp.id = initialBreakpoint.id;
                bp.lineNum = line;
                bp.columnNum = column;
                bp.endLine = line;
                bp.endColumn = column;
                bp.ToBreakpoint(breakpoint, source.path, source.sourceReference);
                if (!haveProcess)
                {
                    breakpoint.message = "The breakpoint is pending and will be resolved when debugging starts.";
                }
                else
                {
                    breakpoint.message =
                        "The breakpoint will not currently be hit. No symbols have been loaded for this document.";
                }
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

    for (const auto &fileResolvedBreakpoints : GetSourceResolvedBreakpoints())
    {
        for (const auto &lineResolvedBreakpoints : fileResolvedBreakpoints.second)
        {
            for (const auto &managedSourceBreakpoint : lineResolvedBreakpoints.second)
            {
                count += managedSourceBreakpoint.resolvedBreakpoints.size();
            }
        }
    }

    return count;
}
#endif // DEBUG_INTERNAL_TESTS

void Initialize()
{
    const std::scoped_lock lock(GetBreakpointsMutex());

    GetSourceResolvedBreakpoints().clear();
    GetSourceBreakpointMapping().clear();
}

void Cleanup()
{
    const std::scoped_lock lock(GetBreakpointsMutex());

    GetSourceResolvedBreakpoints().clear();
    // Reset the resolved breakpoints state.
    for (auto &sourceBreakpoints : GetSourceBreakpointMapping())
    {
        for (auto &bp : sourceBreakpoints.second)
        {
            bp.Reset();
        }
    }
}

} // namespace DNCDbg::SourceBreakpoints
