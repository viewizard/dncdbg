// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the function breakpoints tests
// (src/debugger/breakpoints/breakpoints_function.cpp).
//
// The function breakpoints layer skips the methods that are not user code through the breakpoint helpers, reads the
// first user code IL offset of a method through the debug info layer, activates and deactivates the resolved
// breakpoints and evaluates the breakpoint conditions through the breakpoint helpers, and reads the display names
// and the native addresses of the code through the metadata helpers. The doubles below replace those layers: they
// record the requests of the layer under test in FunctionBreakpointsStub (see breakpoints_function_test_util.h) and
// return the results stored there, so a test describes the compiled module and checks which methods the layer
// resolved and which breakpoints it activated.
//
// The layers that are doubled below are doubled by the other test suites as well, so the function breakpoints layer
// and the doubles below are compiled with the names renamed for the function breakpoints tests (see
// unit-tests/CMakeLists.txt), which lets the real function breakpoints layer and the doubles below be linked into the
// test executable together with the doubles of the other test suites.
//
// The breakpoints that the activation double reports are created and owned by the stub. Like the registry of the
// real implementation, the stub keeps a reference to every breakpoint that it returns, so the layer under test owns
// a reference of its own, which it releases when the breakpoint is deactivated.

#include "debugger/breakpoints/internal_helpers.h"
#include "debuginfo/debuginfo.h"
#include "metadata/helpers.h"
#include "unit-tests/debugger/breakpoints/breakpoints_function_test_util.h"
#include "utils/torelease.h"
#include <cstddef>
#include <string>
#include <string_view>

namespace BreakpointsFunctionTestUtil
{

FunctionBreakpointsStub &GetStub()
{
    static FunctionBreakpointsStub functionBreakpointsStub;
    return functionBreakpointsStub;
}

} // namespace BreakpointsFunctionTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the breakpoint helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::BreakpointHelpers
{

using BreakpointsFunctionTestUtil::FakeFunctionBreakpoint;
using BreakpointsFunctionTestUtil::FunctionBreakpointsStub;
using BreakpointsFunctionTestUtil::GetStub;

// Reports the methods that the test configured as non-user code, the way the real function rejects a method that
// Just My Code does not stop at.
HRESULT SkipBreakpoint(ICorDebugModule *pModule, mdMethodDef methodToken)
{
    FunctionBreakpointsStub &stub = GetStub();
    stub.skipRequests.push_back(FunctionBreakpointsStub::SkipRequest{pModule, methodToken});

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
    FunctionBreakpointsStub &stub = GetStub();
    stub.getBreakpointNativeAddressRequests.push_back(pBreakpoint);

    nativeAddress = stub.resolvedNativeAddress;
    return S_OK;
}

// Registers a breakpoint of a fake debuggee at the code point of the request: the double records the request and
// reports a breakpoint of the stub unless the test forces the call to fail.
HRESULT ActivateManagedBreakpoint(CORDB_ADDRESS modAddress, uint32_t methodToken, uint32_t ilOffset,
                                  ICorDebugModule *pModule, ICorDebugFunctionBreakpoint **ppFuncBreakpoint)
{
    FunctionBreakpointsStub &stub = GetStub();
    stub.activateRequests.push_back(
        FunctionBreakpointsStub::ActivationRequest{modAddress, methodToken, ilOffset, pModule});

    if (FAILED(stub.activateResult))
    {
        return stub.activateResult;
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
    FunctionBreakpointsStub &stub = GetStub();
    stub.deactivateRequests.push_back(trFuncBreakpoint.GetPtr());

    trFuncBreakpoint.Free();
    return S_OK;
}

// Reports the result and the error text that the test configured for the condition. A condition without an entry is
// met and reports no output.
HRESULT IsEnableByCondition(ICorDebugThread *pThread, const std::string &condition, std::string &output)
{
    FunctionBreakpointsStub &stub = GetStub();
    stub.conditionRequests.push_back(FunctionBreakpointsStub::ConditionRequest{pThread, condition});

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
    FunctionBreakpointsStub &stub = GetStub();
    stub.hitConditionRequests.push_back(FunctionBreakpointsStub::HitConditionRequest{hitCount, hitCondition});

    const auto findIt = stub.hitConditionEnabled.find(hitCount);
    return (findIt == stub.hitConditionEnabled.cend()) || findIt->second;
}

} // namespace DNCDbg::BreakpointHelpers

// -----------------------------------------------------------------------------
// Test doubles of the debug info layer
// -----------------------------------------------------------------------------

namespace DNCDbg::DebugInfo
{

using BreakpointsFunctionTestUtil::FunctionBreakpointsStub;
using BreakpointsFunctionTestUtil::GetStub;

// Reports the loaded PDBs of the modules that the test configured. Like the real function, the double walks every
// module with loaded symbols and stops the walk when the callback fails.
HRESULT GetEachPDBInfo(PDBInfoCallback cb)
{
    FunctionBreakpointsStub &stub = GetStub();

    for (ICorDebugModule *pModule : stub.modulesWithSymbols)
    {
        PDBInfo pdbInfo;
        if (pModule != nullptr)
        {
            pModule->AddRef();
        }

        pdbInfo.m_trModule = pModule;
        if (FAILED(cb(pdbInfo)))
        {
            return E_FAIL;
        }
    }

    return S_OK;
}

// Reports the first user code IL offset that the test configured for the method, the way the real function reads the
// first sequence point of the method from the PDB. A method without an entry has no user code, and a test can force
// the call to fail as well.
HRESULT GetNextUserCodeILOffset(ICorDebugModule *pModule, mdMethodDef methodToken, uint32_t ilOffset,
                                uint32_t &ilNextOffset)
{
    FunctionBreakpointsStub &stub = GetStub();
    stub.userCodeRequests.push_back(FunctionBreakpointsStub::UserCodeRequest{pModule, methodToken, ilOffset});

    const auto findIt = stub.userCode.find({pModule, methodToken});
    if (findIt == stub.userCode.cend())
    {
        return E_FAIL;
    }

    if (FAILED(findIt->second.result))
    {
        return findIt->second.result;
    }

    ilNextOffset = findIt->second.ilOffset;
    return S_OK;
}

} // namespace DNCDbg::DebugInfo

// -----------------------------------------------------------------------------
// Test doubles of the metadata helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::MetadataHelpers
{

using BreakpointsFunctionTestUtil::FunctionBreakpointsStub;
using BreakpointsFunctionTestUtil::GetStub;

// Reports the display name of the type definition that the test configured. Like the real helper, the call fails for
// a type whose display name the metadata cannot provide, which leaves the output of the caller unchanged.
HRESULT GetFQDisplayNameForToken(mdToken token, IMetaDataImport *pMDImport, std::string &displayName,
                                 gsl::span<std::string> * /*pArgs*/)
{
    FunctionBreakpointsStub &stub = GetStub();
    stub.displayNameRequests.push_back(FunctionBreakpointsStub::DisplayNameRequest{token, pMDImport});

    const auto findIt = stub.displayNames.find({pMDImport, token});
    if (findIt == stub.displayNames.cend())
    {
        return E_FAIL;
    }

    displayName = findIt->second;
    return S_OK;
}

// Reports the display type name of the argument that the test configured. Like the real helper, the call fails for a
// value whose type has no metadata, which leaves the output of the caller unchanged.
HRESULT GetFQDisplayTypeName(ICorDebugValue *pValue, std::string &displayTypeName)
{
    FunctionBreakpointsStub &stub = GetStub();
    stub.displayTypeNameRequests.push_back(pValue);

    if (FAILED(stub.getFQDisplayTypeNameResult))
    {
        return stub.getFQDisplayTypeNameResult;
    }

    const auto findIt = stub.displayTypeNames.find(pValue);
    if (findIt == stub.displayTypeNames.cend())
    {
        return E_FAIL;
    }

    displayTypeName = findIt->second;
    return S_OK;
}

// Reports the native address that the test configured for the code point. Like the real helper, the call fails for a
// code point without a native address, which leaves the address of the caller unchanged.
HRESULT GetNativeAddress(ICorDebugFunction *pFunction, uint32_t ilOffset, CORDB_ADDRESS &nativeAddress)
{
    FunctionBreakpointsStub &stub = GetStub();
    stub.nativeAddressRequests.push_back(FunctionBreakpointsStub::NativeAddressRequest{pFunction, ilOffset});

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

// Formats an address the way the real helper does, which the breakpoint events report as the instruction reference.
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
