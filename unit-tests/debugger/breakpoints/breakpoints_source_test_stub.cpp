// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the source breakpoints tests
// (src/debugger/breakpoints/breakpoints_source.cpp).
//
// The source breakpoints layer skips the methods that are not user code through the breakpoint helpers, resolves the
// source locations of the breakpoints through the debug info layer, activates and deactivates the resolved
// breakpoints and evaluates the breakpoint conditions through the breakpoint helpers, reads the native addresses
// through the metadata helpers, resolves the source references through the source reference layer, names the methods
// and builds the logpoint messages through the evaluation helpers, and describes the hit through the threads and
// frames layers. The doubles below replace those layers: they record the requests of the layer under test in
// SourceBreakpointsStub (see breakpoints_source_test_util.h) and return the results stored there, so a test describes
// the loaded modules and checks which locations the layer resolved, which breakpoints it activated and which
// logpoint messages it built.
//
// The layers that are doubled below are doubled by the other test suites as well, so the source breakpoints layer and
// the doubles below are compiled with the names renamed for the source breakpoints tests (see
// unit-tests/CMakeLists.txt), which lets the real source breakpoints layer and the doubles below be linked into the
// test executable together with the doubles of the other test suites.
//
// The breakpoints that the activation double reports are created and owned by the stub. Like the registry of the
// real implementation, the stub keeps a reference to every breakpoint that it returns, so the layer under test owns
// a reference of its own, which it releases when the breakpoint is deactivated.

#include "debugger/breakpoints/internal_helpers.h"
#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/evalhelpers/textwitheval.h"
#include "debugger/frames.h" // NOLINT(misc-include-cleaner)
#include "debugger/threads.h"
#include "debuginfo/debuginfo.h"
#include "debuginfo/sourcereference.h"
#include "metadata/helpers.h"
#include "unit-tests/debugger/breakpoints/breakpoints_source_test_util.h"
#include "utils/torelease.h"
#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace BreakpointsSourceTestUtil
{

SourceBreakpointsStub &GetStub()
{
    static SourceBreakpointsStub sourceBreakpointsStub;
    return sourceBreakpointsStub;
}

} // namespace BreakpointsSourceTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the breakpoint helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::BreakpointHelpers
{

using BreakpointsSourceTestUtil::FakeFunctionBreakpoint;
using BreakpointsSourceTestUtil::GetStub;
using BreakpointsSourceTestUtil::SourceBreakpointsStub;

// Reports the methods that the test configured as non-user code, the way the real function rejects a method that
// Just My Code does not stop at.
HRESULT SkipBreakpoint(ICorDebugModule *pModule, mdMethodDef methodToken)
{
    SourceBreakpointsStub &stub = GetStub();
    stub.skipRequests.push_back(SourceBreakpointsStub::SkipRequest{pModule, methodToken});

    const auto findIt = stub.skipResults.find({pModule, methodToken});
    if (findIt == stub.skipResults.cend())
    {
        return S_OK;
    }

    return findIt->second;
}

// Reports the native address that the test configured for the resolved breakpoints, the way the real function
// reports the native address of the code that the runtime compiled for the code point of the breakpoint.
HRESULT GetBreakpointNativeAddress(ICorDebugFunctionBreakpoint *pBreakpoint, CORDB_ADDRESS &nativeAddress)
{
    SourceBreakpointsStub &stub = GetStub();
    stub.getBreakpointNativeAddressRequests.push_back(pBreakpoint);

    nativeAddress = stub.resolvedNativeAddress;
    return S_OK;
}

// Registers a breakpoint of a fake debuggee at the code point of the request: the double records the request and
// reports a breakpoint of the stub unless the test forces the call to fail.
HRESULT ActivateManagedBreakpoint(CORDB_ADDRESS modAddress, uint32_t methodToken, uint32_t ilOffset,
                                  ICorDebugModule *pModule, ICorDebugFunctionBreakpoint **ppFuncBreakpoint)
{
    SourceBreakpointsStub &stub = GetStub();
    const size_t requestIndex = stub.activateRequests.size();
    stub.activateRequests.push_back(
        SourceBreakpointsStub::ActivationRequest{modAddress, methodToken, ilOffset, pModule});

    if (requestIndex < stub.activateResults.size())
    {
        const HRESULT result = stub.activateResults.at(requestIndex);
        if (FAILED(result))
        {
            return result;
        }
    }

    if (ppFuncBreakpoint == nullptr)
    {
        return E_INVALIDARG;
    }

    stub.activatedBreakpoints.emplace_back();
    FakeFunctionBreakpoint &breakpoint = stub.activatedBreakpoints.back();
    breakpoint.AddRef();
    *ppFuncBreakpoint = &breakpoint;
    return S_OK;
}

// Records the request and releases the reference of the caller, the way the real function drops the breakpoint from
// the registry once the caller releases its reference. The breakpoint object itself belongs to the stub, which
// keeps its own reference until the test ends.
HRESULT DeactivateManagedBreakpoint(ToRelease<ICorDebugFunctionBreakpoint> &trFuncBreakpoint)
{
    SourceBreakpointsStub &stub = GetStub();
    stub.deactivateRequests.push_back(trFuncBreakpoint.GetPtr());

    trFuncBreakpoint.Free();
    return S_OK;
}

// Reports the result and the error text that the test configured for the condition. A condition without an entry is
// met and reports no output.
HRESULT IsEnableByCondition(ICorDebugThread *pThread, const std::string &condition, std::string &output)
{
    SourceBreakpointsStub &stub = GetStub();
    stub.conditionRequests.push_back(SourceBreakpointsStub::ConditionRequest{pThread, condition});

    const auto findIt = stub.conditionResults.find(condition);
    if (findIt == stub.conditionResults.cend())
    {
        return S_OK;
    }

    output = findIt->second.output;
    return findIt->second.result;
}

// Reports whether the test configured the hit count as enabled. A hit count without an entry is enabled.
bool IsEnableByHitCondition(uint32_t hitCount, const HitCondition &hitCondition)
{
    SourceBreakpointsStub &stub = GetStub();
    stub.hitConditionRequests.push_back(SourceBreakpointsStub::HitConditionRequest{hitCount, hitCondition});

    const auto findIt = stub.hitConditionEnabled.find(hitCount);
    return (findIt == stub.hitConditionEnabled.cend()) || findIt->second;
}

} // namespace DNCDbg::BreakpointHelpers

// -----------------------------------------------------------------------------
// Test doubles of the debug info layer
// -----------------------------------------------------------------------------

namespace DNCDbg::DebugInfo
{

using BreakpointsSourceTestUtil::GetStub;
using BreakpointsSourceTestUtil::SourceBreakpointsStub;

// Reports the locations that the test configured for the requested source line, the way the real function resolves a
// source line in the PDB of the loaded modules. The modules of the locations are reported with a reference added, so
// the resolved breakpoints own the modules the same way as the locations of the real function.
HRESULT ResolveBreakpoint(CORDB_ADDRESS modAddress, const Source &source, int32_t sourceLine, int32_t sourceColumn,
                          PDB::GlobalFileIndex *pGlobalFileIndex, std::vector<PDB::ResolvedBreakpoint> &resolvedPoints)
{
    SourceBreakpointsStub &stub = GetStub();
    stub.resolveRequests.push_back(
        SourceBreakpointsStub::ResolveRequest{modAddress, source.path, source.checksums, sourceLine, sourceColumn});

    const auto findIt = stub.resolutions.find({source.path, sourceLine, sourceColumn});
    if (findIt == stub.resolutions.cend())
    {
        return E_FAIL;
    }

    const SourceBreakpointsStub::SourceResolution &resolution = findIt->second;
    if (FAILED(resolution.result))
    {
        return resolution.result;
    }

    if (pGlobalFileIndex != nullptr)
    {
        *pGlobalFileIndex = resolution.globalFileIndex;
    }

    for (const SourceBreakpointsStub::ResolvedLocation &location : resolution.locations)
    {
        resolvedPoints.emplace_back(location.methodToken, location.startLine, location.startColumn, location.endLine,
                                    location.endColumn, location.ilOffset);
        if (location.pModule != nullptr)
        {
            location.pModule->AddRef();
        }

        resolvedPoints.back().trModule = location.pModule;
    }

    return S_OK;
}

// Reports the sequence point that the test configured for the frame, the way the real function reads the sequence
// point of the code that the frame executes from the PDB of the module.
HRESULT GetSequencePointByFrame(ICorDebugFrame *pFrame, PDB::SequencePoint &sequencePoint,
                                PDB::GlobalFileIndex *pGlobalFileIndex)
{
    SourceBreakpointsStub &stub = GetStub();
    stub.sequencePointRequests.push_back(pFrame);

    const auto findIt = stub.sequencePoints.find(pFrame);
    if (findIt == stub.sequencePoints.cend())
    {
        return E_FAIL;
    }

    const SourceBreakpointsStub::FrameSequencePoint &frameSequencePoint = findIt->second;
    if (FAILED(frameSequencePoint.result))
    {
        return frameSequencePoint.result;
    }

    sequencePoint = frameSequencePoint.sequencePoint;
    if (pGlobalFileIndex != nullptr)
    {
        *pGlobalFileIndex = frameSequencePoint.globalFileIndex;
    }

    return S_OK;
}

// Reports the source file that the test configured for the global file index, the way the real function reads the
// path and the checksum of the source file from the PDB. A file index without an entry has no source file, which
// leaves the output of the caller empty.
HRESULT GetSourceFile(const PDB::GlobalFileIndex &globalFileIndex, std::string &sourceFilePath, std::string &algorithm,
                      std::string &checksum)
{
    SourceBreakpointsStub &stub = GetStub();
    stub.sourceFileRequests.push_back(globalFileIndex);

    const auto findIt = std::find_if(stub.sourceFiles.cbegin(), stub.sourceFiles.cend(),
                                     [&](const SourceBreakpointsStub::SourceFileEntry &entry)
    { return entry.globalFileIndex == globalFileIndex; });
    if (findIt == stub.sourceFiles.cend())
    {
        sourceFilePath.clear();
        algorithm.clear();
        checksum.clear();
        return E_FAIL;
    }

    sourceFilePath = findIt->sourceFilePath;
    algorithm = findIt->algorithm;
    checksum = findIt->checksum;
    return S_OK;
}

} // namespace DNCDbg::DebugInfo

// -----------------------------------------------------------------------------
// Test doubles of the metadata helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::MetadataHelpers
{

using BreakpointsSourceTestUtil::GetStub;
using BreakpointsSourceTestUtil::SourceBreakpointsStub;

// Reports the native address that the test configured for the code point. Like the real helper, the call fails for a
// code point without a native address, which leaves the address of the caller unchanged.
HRESULT GetNativeAddress(ICorDebugFunction *pFunction, uint32_t ilOffset, CORDB_ADDRESS &nativeAddress)
{
    SourceBreakpointsStub &stub = GetStub();
    stub.nativeAddressRequests.push_back(SourceBreakpointsStub::NativeAddressRequest{pFunction, ilOffset});

    const auto findIt = stub.nativeAddresses.find({pFunction, ilOffset});
    if (findIt == stub.nativeAddresses.cend())
    {
        return E_FAIL;
    }

    if (FAILED(findIt->second.result))
    {
        return findIt->second.result;
    }

    nativeAddress = findIt->second.nativeAddress;
    return S_OK;
}

// Formats an address the way the real helper does, which the breakpoint events and the expanded $ADDRESS token of a
// logpoint message report.
std::string AddrToString(CORDB_ADDRESS corAddr)
{
    constexpr size_t addrDigits = 16;  // CORDB_ADDRESS is ULONG64 for all arches.
    constexpr size_t prefixLength = 2; // "0x"
    constexpr size_t bitsPerDigit = 4;
    constexpr CORDB_ADDRESS digitMask = 0xF;
    constexpr std::string_view hexDigits = "0123456789abcdef";

    std::string strAddr = "0x";
    strAddr.resize(prefixLength + addrDigits, '0');
    // Fill in the digits starting from the least significant one, so the value is zero-padded to 16 digits.
    for (size_t pos = strAddr.size(); pos-- > prefixLength;)
    {
        strAddr.at(pos) = hexDigits.at(static_cast<size_t>(corAddr & digitMask));
        corAddr >>= bitsPerDigit;
    }

    return strAddr;
}

} // namespace DNCDbg::MetadataHelpers

// -----------------------------------------------------------------------------
// Test doubles of the source reference layer
// -----------------------------------------------------------------------------

namespace DNCDbg::SourceReference
{

using BreakpointsSourceTestUtil::GetStub;
using BreakpointsSourceTestUtil::SourceBreakpointsStub;

// Reports the source reference that the test configured for the global file index, the way the real function reports
// the reference of an embedded source and corrects the path of the source. A file index without an entry keeps the
// output of the caller, the way the real function fails for a source file that has no reference.
HRESULT GetSourceReference(const PDB::GlobalFileIndex &globalIndex, int32_t &sourceReference,
                           std::string &correctSourceFilePath)
{
    SourceBreakpointsStub &stub = GetStub();
    stub.sourceReferenceRequests.push_back(globalIndex);

    const auto findIt = std::find_if(stub.sourceReferenceEntries.cbegin(), stub.sourceReferenceEntries.cend(),
                                     [&](const SourceBreakpointsStub::SourceReferenceEntry &entry)
    { return entry.globalFileIndex == globalIndex; });
    if (findIt == stub.sourceReferenceEntries.cend())
    {
        return E_INVALIDARG;
    }

    sourceReference = findIt->sourceReference;
    // An entry without a path keeps the path that the caller read from the PDB, which lets a test check the path of
    // the source without duplicating it.
    if (!findIt->sourceFilePath.empty())
    {
        correctSourceFilePath = findIt->sourceFilePath;
    }

    return S_OK;
}

} // namespace DNCDbg::SourceReference

// -----------------------------------------------------------------------------
// Test doubles of the evaluation helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalMetadataHelpers
{

using BreakpointsSourceTestUtil::GetStub;
using BreakpointsSourceTestUtil::SourceBreakpointsStub;

// Reports the display name of the method that the test configured for the frame. Like the real helper, the call
// fails for a frame whose method cannot be named, which leaves the output of the caller unchanged.
HRESULT GetFQDisplayRealCodeMethodName(ICorDebugFrame *pFrame, std::string &displayName)
{
    SourceBreakpointsStub &stub = GetStub();
    stub.displayMethodNameRequests.push_back(pFrame);

    const auto findIt = stub.displayMethodNames.find(pFrame);
    if (findIt == stub.displayMethodNames.cend())
    {
        return E_FAIL;
    }

    displayName = findIt->second;
    return S_OK;
}

} // namespace DNCDbg::EvalMetadataHelpers

namespace DNCDbg::EvalTextHelpers
{

using BreakpointsSourceTestUtil::GetStub;
using BreakpointsSourceTestUtil::SourceBreakpointsStub;

namespace
{

// The parts of a logpoint message, the way the stub reports them to the test.
using MessageParts = std::vector<std::pair<std::string, bool>>;

} // unnamed namespace

// Splits a logpoint message into literal text and `{expression}` parts the way the real function does for a message
// without escaped braces: empty literal text is never added, and the expression parts carry the text between the
// curly braces without them.
void CreateTextWithEvalParts(const std::string &textWithEval, MessageParts &textWithEvalParts)
{
    SourceBreakpointsStub &stub = GetStub();
    stub.textHelperCalls.emplace_back("create_parts");

    std::string literal;
    for (size_t pos = 0; pos < textWithEval.size(); ++pos)
    {
        const char c = textWithEval.at(pos);
        if (c != '{')
        {
            literal.push_back(c);
            continue;
        }

        const size_t endPos = textWithEval.find('}', pos + 1);
        if (endPos == std::string::npos)
        {
            literal.push_back(c);
            continue;
        }

        if (!literal.empty())
        {
            textWithEvalParts.emplace_back(literal, false);
            literal.clear();
        }

        textWithEvalParts.emplace_back(textWithEval.substr(pos + 1, endPos - pos - 1), true);
        pos = endPos;
    }

    if (!literal.empty())
    {
        textWithEvalParts.emplace_back(literal, false);
    }
}

// Records the request. The interpolation formats of a logpoint message are the work of the real function, which the
// layer under test calls in the middle of the message building, so the double keeps the parts as is.
void ApplyInterpolationFormats(MessageParts & /*textWithEvalParts*/)
{
    SourceBreakpointsStub &stub = GetStub();
    stub.textHelperCalls.emplace_back("apply_formats");
}

// Appends the literal text of the parts and the evaluated value of the expression parts, and records the parts that
// the layer under test built, so a test checks which expressions the message carries after the expansion of the
// special tokens.
void BuildTextWithEval(ICorDebugThread *pThread, ICorDebugValue *pForcedThisValue,
                       const MessageParts &textWithEvalParts, std::string &output)
{
    SourceBreakpointsStub &stub = GetStub();
    stub.textHelperCalls.emplace_back("build_text");
    stub.buildTextRequests.push_back(
        SourceBreakpointsStub::BuildTextRequest{pThread, pForcedThisValue, textWithEvalParts});

    for (const auto &[text, isExpression] : textWithEvalParts)
    {
        if (!isExpression)
        {
            output += text;
            continue;
        }

        const auto findIt = stub.evaluatedValues.find(text);
        if (findIt != stub.evaluatedValues.cend())
        {
            output += findIt->second;
            continue;
        }

        output += '{';
        output += text;
        output += '}';
    }
}

} // namespace DNCDbg::EvalTextHelpers

// -----------------------------------------------------------------------------
// Test doubles of the threads layer
// -----------------------------------------------------------------------------

namespace DNCDbg::Threads
{

using BreakpointsSourceTestUtil::GetStub;
using BreakpointsSourceTestUtil::SourceBreakpointsStub;

// Returns the thread ID of the given thread, the same way the real function does. A thread without an ID is reported
// as an unknown thread, the way the threads layer reports a thread that the debugger no longer knows.
ThreadId GetId(ICorDebugThread *pThread)
{
    if (pThread == nullptr)
    {
        return ThreadId::Invalid;
    }

    DWORD threadId = 0;
    const HRESULT hr = pThread->GetID(&threadId);
    return SUCCEEDED(hr) && threadId != 0 ? ThreadId{threadId} : ThreadId::Invalid;
}

// Reports the thread name that the test configured for the thread. A thread without an entry has no name, the way
// the threads layer reports a thread without a name.
std::string GetThreadName(ICorDebugThread *pThread)
{
    SourceBreakpointsStub &stub = GetStub();
    stub.threadNameRequests.push_back(pThread);

    const auto findIt = stub.threadNames.find(pThread);
    if (findIt == stub.threadNames.cend())
    {
        return {};
    }

    return findIt->second;
}

} // namespace DNCDbg::Threads

// -----------------------------------------------------------------------------
// Test doubles of the frames layer
// -----------------------------------------------------------------------------

namespace DNCDbg
{

using BreakpointsSourceTestUtil::GetStub;
using BreakpointsSourceTestUtil::SourceBreakpointsStub;

// Reports the call stack that the test configured for the thread, the way the real function walks the frames of the
// thread. A thread without an entry has no stack, the way the real function fails for a thread without frames, and
// the names of the frames are reported in the order the frames are walked.
HRESULT GetStackFrames(ICorDebugThread *pThread, ThreadId threadId, FrameLevel /*startFrame*/, unsigned /*maxFrames*/,
                       std::vector<StackFrame> &stackFrames)
{
    SourceBreakpointsStub &stub = GetStub();
    stub.stackFramesRequests.push_back(pThread);

    const auto findIt = stub.stackFrames.find(pThread);
    if (findIt == stub.stackFrames.cend())
    {
        return E_FAIL;
    }

    const SourceBreakpointsStub::StackFrames &threadStackFrames = findIt->second;
    if (FAILED(threadStackFrames.result))
    {
        return threadStackFrames.result;
    }

    uint32_t frameLevel = 0;
    for (const std::string &frameName : threadStackFrames.frameNames)
    {
        stackFrames.emplace_back(threadId, FrameLevel(frameLevel), frameName);
        ++frameLevel;
    }

    return S_OK;
}

} // namespace DNCDbg
