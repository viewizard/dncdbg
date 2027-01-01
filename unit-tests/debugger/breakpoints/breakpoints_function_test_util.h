// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINTS_FUNCTION_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINTS_FUNCTION_TEST_UTIL_H

// Test doubles and helpers of the function breakpoints tests
// (src/debugger/breakpoints/breakpoints_function.cpp).
//
// The function breakpoints layer keeps the function breakpoints provided by the protocol, resolves the methods that
// the breakpoints name in the loaded modules, activates the resolved breakpoints through the breakpoint helpers, and
// matches the breakpoint of a hit with the resolved locations. For that, the layer enumerates the type definitions,
// the methods and the generic parameters of the metadata of a module, walks the loaded PDBs, reads the first user
// code IL offset of a method, compares the condition and the hit condition of the breakpoint, reads the parameter
// list of the code point, and reports the changes through the DAP events. The doubles of this file serve that data
// to the layer under test:
// - FakeFunctionBreakpoint is the breakpoint that the debugger reports to the layer: a function breakpoint reports
//   the function and the IL offset of the hit code point;
// - FakeFunction reports the module and the method token, which make up the code point of the hit together with
//   the IL offset of the breakpoint;
// - FakeModule reports the base address and the metadata import of the module;
// - FakeThread, FakeFrame, FakeValueEnum and FakeValue are the active frame of the hit code point and the arguments
//   of the frame, which the layer reads to compare the parameter list of a breakpoint that filters on it;
// - FunctionBreakpointsStub holds the requests of the layer under test to the layers that it calls and the results
//   that the doubles of those layers report (see breakpoints_function_test_stub.cpp).
//
// The metadata of the fake modules is MetadataTestUtil::FakeMetaDataImport2 (see metadata_test_util.h), so a test
// describes the type definitions, the methods and the generic parameters of a compiled module directly. The DAP
// events that the layer emits are written to the protocol stream by the real protocol layer, which the tests
// capture (see protocol_test_util.h).
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the member
// variables of a double are public, so a test sets up the debuggee directly and checks what the function breakpoints
// layer requested. The doubles keep the reference count of the object, but a release of the last reference never
// destroys the object, so a test keeps using the objects it created. The interface methods that the function
// breakpoints layer does not use return E_NOTIMPL.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/types.h"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace BreakpointsFunctionTestUtil
{

using DNCDbg::HitCondition;

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL), so the QueryInterface() doubles
// compare the requested interface ID with this value themselves.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// Argument of the active frame of a fake debuggee. The function breakpoints layer reads the display type name of an
// argument to compare the parameter list of a breakpoint that filters on it; the metadata helpers double answers that
// request by the identity of the value, so the value has no behavior of its own.
class FakeValue final : public ICorDebugValue
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugValue)
        {
            *ppvObject = static_cast<ICorDebugValue *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugValue

    HRESULT STDMETHODCALLTYPE GetType(CorElementType * /*pType*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 * /*pSize*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetAddress(CORDB_ADDRESS * /*pAddress*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ICorDebugValueBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Enumerator of the arguments of the active frame of a fake debuggee. Like the real enumerator, Next() offers the
// values one by one, so a test checks which arguments the function breakpoints layer read.
class FakeValueEnum final : public ICorDebugValueEnum
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugValueEnum)
        {
            *ppvObject = static_cast<ICorDebugValueEnum *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugEnum

    HRESULT STDMETHODCALLTYPE Clone(ICorDebugEnum ** /*ppEnum*/) override
    {
        return E_NOTIMPL;
    }

    // The enumerator reports the number of the arguments that it holds, the way the arguments of a frame are counted
    // before they are read one by one.
    HRESULT STDMETHODCALLTYPE GetCount(ULONG *pcelt) override
    {
        ++getCountCalls;

        if (FAILED(getCountResult))
        {
            return getCountResult;
        }

        if (pcelt == nullptr)
        {
            return E_INVALIDARG;
        }

        *pcelt = static_cast<ULONG>(values.size());
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Reset() override
    {
        return E_NOTIMPL;
    }

    // Like the managed debugging API, the call reports the values at the position of the enumerator, adds a
    // reference to every value that it reports, and leaves the output of the caller unchanged when it fails.
    HRESULT STDMETHODCALLTYPE Next(ULONG celt, ICorDebugValue **ppValues, ULONG *pceltFetched) override
    {
        ++nextCalls;

        if (ppValues == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(nextResult))
        {
            return nextResult;
        }

        ULONG fetched = 0;
        while (fetched < celt && nextIndex < values.size())
        {
            ICorDebugValue *pValue = values.at(nextIndex);
            if (pValue != nullptr)
            {
                pValue->AddRef();
            }

            ppValues[fetched] = pValue;
            ++fetched;
            ++nextIndex;
        }

        if (pceltFetched != nullptr)
        {
            *pceltFetched = fetched;
        }

        return (fetched == celt) ? S_OK : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE Skip(ULONG /*celt*/) override
    {
        return E_NOTIMPL;
    }

    // The values that the enumerator offers, in the order the arguments of the frame are declared in.
    std::vector<ICorDebugValue *> values;

    // The position of the next value that Next() reports.
    size_t nextIndex{0};

    // Results of the methods that a test can force to fail.
    HRESULT getCountResult{S_OK};
    HRESULT nextResult{S_OK};

    // The numbers of the GetCount() and Next() calls.
    size_t getCountCalls{0};
    size_t nextCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Module of a fake debuggee. The function breakpoints layer reads the base address of the module, which identifies
// the module of a resolved location, and enumerates the methods of the module through the metadata import interface
// of the module.
class FakeModule final : public ICorDebugModule
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugModule)
        {
            *ppvObject = static_cast<ICorDebugModule *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugModule

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess ** /*ppProcess*/) override
    {
        return E_NOTIMPL;
    }

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetBaseAddress(CORDB_ADDRESS *pAddress) override
    {
        if (FAILED(getBaseAddressResult))
        {
            return getBaseAddressResult;
        }

        if (pAddress == nullptr)
        {
            return E_INVALIDARG;
        }

        *pAddress = baseAddress;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetAssembly(ICorDebugAssembly ** /*ppAssembly*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetName(ULONG32 /*cchName*/, ULONG32 * /*pcchName*/, WCHAR * /*szName*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnableJITDebugging(BOOL /*bTrackJITInfo*/, BOOL /*bAllowJitOpts*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnableClassLoadCallbacks(BOOL /*bClassLoadCallbacks*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFunctionFromToken(mdMethodDef /*methodDef*/,
                                                   ICorDebugFunction ** /*ppFunction*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFunctionFromRVA(CORDB_ADDRESS /*rva*/, ICorDebugFunction ** /*ppFunction*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetClassFromToken(mdTypeDef /*typeDef*/, ICorDebugClass ** /*ppClass*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ICorDebugModuleBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetEditAndContinueSnapshot(ICorDebugEditAndContinueSnapshot ** /*ppSnapshot*/) override
    {
        return E_NOTIMPL;
    }

    // Only the metadata import interface is served, so a module without metadata reports no metadata at all.
    HRESULT STDMETHODCALLTYPE GetMetaDataInterface(REFIID riid, IUnknown **ppObj) override
    {
        ++getMetaDataInterfaceCalls;

        if (FAILED(getMetaDataInterfaceResult))
        {
            return getMetaDataInterfaceResult;
        }

        if (ppObj == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pMetaDataImport == nullptr || riid != IID_IMetaDataImport)
        {
            *ppObj = nullptr;
            return E_NOINTERFACE;
        }

        *ppObj = static_cast<IUnknown *>(pMetaDataImport);
        pMetaDataImport->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetToken(mdModule * /*pToken*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsDynamic(BOOL * /*pDynamic*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetGlobalVariableValue(mdFieldDef /*fieldDef*/, ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 * /*pcBytes*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsInMemory(BOOL * /*pInMemory*/) override
    {
        return E_NOTIMPL;
    }

    // The base address of the module, reported by GetBaseAddress().
    CORDB_ADDRESS baseAddress{0};

    // The metadata import that GetMetaDataInterface() reports, or nullptr when the module has no metadata.
    IMetaDataImport *pMetaDataImport{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getBaseAddressResult{S_OK};
    HRESULT getMetaDataInterfaceResult{S_OK};

    // The number of GetMetaDataInterface() calls.
    size_t getMetaDataInterfaceCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function (method) of a fake module. The function reports the module and the method token that identify the code
// point of a hit breakpoint together with the IL offset of the breakpoint.
class FakeFunction final : public ICorDebugFunction
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugFunction)
        {
            *ppvObject = static_cast<ICorDebugFunction *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugFunction

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetModule(ICorDebugModule **ppModule) override
    {
        if (FAILED(getModuleResult))
        {
            return getModuleResult;
        }

        if (ppModule == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppModule = pModule;
        if (pModule != nullptr)
        {
            pModule->AddRef();
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetClass(ICorDebugClass ** /*ppClass*/) override
    {
        return E_NOTIMPL;
    }

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetToken(mdMethodDef *pMethodDef) override
    {
        if (FAILED(getTokenResult))
        {
            return getTokenResult;
        }

        if (pMethodDef == nullptr)
        {
            return E_INVALIDARG;
        }

        *pMethodDef = methodDef;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetILCode(ICorDebugCode ** /*ppCode*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetNativeCode(ICorDebugCode ** /*ppCode*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ICorDebugFunctionBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetLocalVarSigToken(mdSignature * /*pmdSig*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCurrentVersionNumber(ULONG32 * /*pnCurrentVersion*/) override
    {
        return E_NOTIMPL;
    }

    // The module of the method, reported by GetModule(), or nullptr when the method has no module.
    FakeModule *pModule{nullptr};

    // The token of the method, reported by GetToken().
    mdMethodDef methodDef{mdMethodDefNil};

    // Results of the methods that a test can force to fail.
    HRESULT getModuleResult{S_OK};
    HRESULT getTokenResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function breakpoint of a fake debuggee. The function breakpoints layer inspects the breakpoint of a hit: it reads
// the function and the IL offset of the hit code point, and it rejects a breakpoint that is not a function
// breakpoint.
class FakeFunctionBreakpoint final : public ICorDebugFunctionBreakpoint
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugBreakpoint)
        {
            *ppvObject = static_cast<ICorDebugBreakpoint *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugFunctionBreakpoint && supportFunctionBreakpoint)
        {
            *ppvObject = static_cast<ICorDebugFunctionBreakpoint *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugBreakpoint

    // The function breakpoints layer activates and deactivates the resolved breakpoints through the breakpoint
    // helpers, so the double only reports the state that the caller set.
    HRESULT STDMETHODCALLTYPE Activate(BOOL bActive) override
    {
        isActive = (bActive != FALSE);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE IsActive(BOOL *pbActive) override
    {
        if (pbActive == nullptr)
        {
            return E_INVALIDARG;
        }

        *pbActive = isActive ? TRUE : FALSE;
        return S_OK;
    }

    // ICorDebugFunctionBreakpoint

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetFunction(ICorDebugFunction **ppFunction) override
    {
        if (FAILED(getFunctionResult))
        {
            return getFunctionResult;
        }

        if (ppFunction == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppFunction = pFunction;
        if (pFunction != nullptr)
        {
            pFunction->AddRef();
        }

        return S_OK;
    }

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetOffset(ULONG32 *pnOffset) override
    {
        ++getOffsetCalls;

        if (FAILED(getOffsetResult))
        {
            return getOffsetResult;
        }

        if (pnOffset == nullptr)
        {
            return E_INVALIDARG;
        }

        *pnOffset = ilOffset;
        return S_OK;
    }

    // Whether QueryInterface() reports ICorDebugFunctionBreakpoint as a supported interface, i.e. whether the
    // breakpoint is a function breakpoint.
    bool supportFunctionBreakpoint{true};

    // Whether the breakpoint is active, reported by IsActive().
    bool isActive{false};

    // The function of the hit code point, reported by GetFunction(), and the IL offset reported by GetOffset().
    FakeFunction *pFunction{nullptr};
    uint32_t ilOffset{0};

    // Results of the methods that a test can force to fail.
    HRESULT getFunctionResult{S_OK};
    HRESULT getOffsetResult{S_OK};

    // The number of GetOffset() calls.
    size_t getOffsetCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Frame of a fake debuggee. The function breakpoints layer reads the arguments of an IL frame to compose the
// parameter list of the hit code point, which it compares with the parameter list filter of a breakpoint, so the
// frame serves the enumerator of its arguments and tells an IL frame from a native frame by the interface that
// QueryInterface() reports.
class FakeFrame final : public ICorDebugILFrame
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugFrame)
        {
            *ppvObject = static_cast<ICorDebugFrame *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugILFrame && supportsILFrame)
        {
            *ppvObject = static_cast<ICorDebugILFrame *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugFrame

    HRESULT STDMETHODCALLTYPE GetChain(ICorDebugChain ** /*ppChain*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCode(ICorDebugCode ** /*ppCode*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFunction(ICorDebugFunction ** /*ppFunction*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFunctionToken(mdMethodDef * /*pToken*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetStackRange(CORDB_ADDRESS * /*pStart*/, CORDB_ADDRESS * /*pEnd*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCaller(ICorDebugFrame ** /*ppFrame*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCallee(ICorDebugFrame ** /*ppFrame*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateStepper(ICorDebugStepper ** /*ppStepper*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugILFrame

    HRESULT STDMETHODCALLTYPE GetIP(ULONG32 * /*pnOffset*/, CorDebugMappingResult * /*pMappingResult*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetIP(ULONG32 /*nOffset*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateLocalVariables(ICorDebugValueEnum ** /*ppValueEnum*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetLocalVariable(DWORD /*dwIndex*/, ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE EnumerateArguments(ICorDebugValueEnum **ppValueEnum) override
    {
        ++enumerateArgumentsCalls;

        if (FAILED(enumerateArgumentsResult))
        {
            return enumerateArgumentsResult;
        }

        if (ppValueEnum == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppValueEnum = pArgumentEnum;
        if (pArgumentEnum != nullptr)
        {
            pArgumentEnum->AddRef();
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetArgument(DWORD /*dwIndex*/, ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetStackDepth(ULONG32 * /*pDepth*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetStackValue(DWORD /*dwIndex*/, ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CanSetIP(ULONG32 /*nOffset*/) override
    {
        return E_NOTIMPL;
    }

    // Whether QueryInterface() reports the IL frame interface of the frame: a frame without the interface is a
    // native frame, which has no arguments.
    bool supportsILFrame{true};

    // The enumerator of the arguments of the frame, reported by EnumerateArguments(), or nullptr when the frame has
    // no arguments to enumerate.
    FakeValueEnum *pArgumentEnum{nullptr};

    // Result of EnumerateArguments() that a test can force to fail.
    HRESULT enumerateArgumentsResult{S_OK};

    // The number of EnumerateArguments() calls.
    size_t enumerateArgumentsCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of a fake debuggee. The thread reports the active frame that the function breakpoints layer reads the
// arguments of the hit code point from, and records the requests, so a test checks when the layer asks the thread
// for its active frame.
class FakeThread final : public ICorDebugThread
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugThread)
        {
            *ppvObject = static_cast<ICorDebugThread *>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++m_refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (m_refCount > 0)
        {
            --m_refCount;
        }

        return m_refCount;
    }

    // ICorDebugThread

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess ** /*ppProcess*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetID(DWORD * /*pdwThreadId*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetHandle(HTHREAD * /*phThreadHandle*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetAppDomain(ICorDebugAppDomain ** /*ppAppDomain*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetDebugState(CorDebugThreadState /*state*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetDebugState(CorDebugThreadState * /*pState*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetUserState(CorDebugUserState * /*pState*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCurrentException(ICorDebugValue ** /*ppExceptionObject*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ClearCurrentException() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateStepper(ICorDebugStepper ** /*ppStepper*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateChains(ICorDebugChainEnum ** /*ppChains*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetActiveChain(ICorDebugChain ** /*ppChain*/) override
    {
        return E_NOTIMPL;
    }

    // Like the managed debugging API for a thread that runs native code, a thread without an active frame reports a
    // null frame.
    HRESULT STDMETHODCALLTYPE GetActiveFrame(ICorDebugFrame **ppFrame) override
    {
        ++getActiveFrameCalls;

        if (FAILED(getActiveFrameResult))
        {
            return getActiveFrameResult;
        }

        if (ppFrame == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppFrame = pActiveFrame;
        if (pActiveFrame != nullptr)
        {
            pActiveFrame->AddRef();
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetRegisterSet(ICorDebugRegisterSet ** /*ppRegisters*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateEval(ICorDebugEval ** /*ppEval*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    // The active frame of the thread, reported by GetActiveFrame(), or nullptr when the thread has no active frame.
    ICorDebugFrame *pActiveFrame{nullptr};

    // Result of GetActiveFrame() that a test can force to fail.
    HRESULT getActiveFrameResult{S_OK};

    // The number of GetActiveFrame() calls.
    size_t getActiveFrameCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// -----------------------------------------------------------------------------
// Layer doubles
// -----------------------------------------------------------------------------

// The state of the doubles of the layers that the function breakpoints layer calls: the breakpoint helpers that
// skip the non-user code methods, activate, deactivate and report the resolved breakpoints and evaluate the
// breakpoint conditions, the debug info layer that walks the loaded PDBs and reports the user code of a method, and
// the metadata helpers that resolve the display names and the native addresses. The doubles record the requests of
// the layer under test and return the results stored here, so a test sets up the layers and checks which methods the
// layer under test resolved and which breakpoints it activated. The stub is reset before and after every test, and
// the layer under test releases the breakpoints that the stub created before the reset (see
// breakpoints_function_test_stub.cpp).
struct FunctionBreakpointsStub
{
    // A request of SkipBreakpoint().
    struct SkipRequest
    {
        ICorDebugModule *pModule{nullptr};
        mdMethodDef methodToken{mdMethodDefNil};
    };

    // A request of GetNextUserCodeILOffset().
    struct UserCodeRequest
    {
        ICorDebugModule *pModule{nullptr};
        mdMethodDef methodToken{mdMethodDefNil};
        uint32_t ilOffset{0};
    };

    // The user code of a method, reported by the GetNextUserCodeILOffset() double.
    struct MethodUserCode
    {
        HRESULT result{S_OK};
        uint32_t ilOffset{0};
    };

    // A request of ActivateManagedBreakpoint().
    struct ActivationRequest
    {
        CORDB_ADDRESS modAddress{0};
        uint32_t methodToken{0};
        uint32_t ilOffset{0};
        ICorDebugModule *pModule{nullptr};
    };

    // A request of IsEnableByCondition().
    struct ConditionRequest
    {
        ICorDebugThread *pThread{nullptr};
        std::string condition;
    };

    // The result of an evaluation of a breakpoint condition, reported by the IsEnableByCondition() double.
    struct ConditionResult
    {
        // S_OK for a condition that is met, S_FALSE for a condition that is not met, and a failed result for a
        // condition that cannot be evaluated.
        HRESULT result{S_OK};
        // The error text that the evaluation reports for a condition that fails to evaluate.
        std::string output;
    };

    // A request of IsEnableByHitCondition().
    struct HitConditionRequest
    {
        uint32_t hitCount{0};
        HitCondition hitCondition;
    };

    // The requests of SkipBreakpoint(), in call order.
    std::vector<SkipRequest> skipRequests;
    // The results of SkipBreakpoint(), keyed by the module and the token of the method. A method without an entry is
    // user code, which the layer stops at.
    std::map<std::pair<ICorDebugModule *, mdMethodDef>, HRESULT> skipResults;

    // The requests of GetNextUserCodeILOffset(), in call order.
    std::vector<UserCodeRequest> userCodeRequests;
    // The user code of the methods of the fake modules, keyed by the module and the token of the method. A method
    // without an entry has no user code, the way a method whose PDB has no sequence points cannot be resolved.
    std::map<std::pair<ICorDebugModule *, mdMethodDef>, MethodUserCode> userCode;

    // The requests of ActivateManagedBreakpoint(), in call order.
    std::vector<ActivationRequest> activateRequests;
    // The result of ActivateManagedBreakpoint() that a test can force to fail.
    HRESULT activateResult{S_OK};
    // The breakpoints that ActivateManagedBreakpoint() returned, in call order. Like the registry of the real
    // implementation, the stub keeps a reference to every breakpoint, so the layer under test owns a reference of
    // its own, which it releases when the breakpoint is deactivated.
    std::deque<FakeFunctionBreakpoint> activatedBreakpoints;

    // The native address that GetBreakpointNativeAddress() reports for the resolved breakpoints.
    CORDB_ADDRESS resolvedNativeAddress{0};
    // The requests of GetBreakpointNativeAddress(), in call order.
    std::vector<ICorDebugFunctionBreakpoint *> getBreakpointNativeAddressRequests;

    // The breakpoints passed to DeactivateManagedBreakpoint(), in call order. A deactivated breakpoint is removed
    // from the registry of the real implementation, which drops the reference of the layer under test.
    std::vector<ICorDebugFunctionBreakpoint *> deactivateRequests;

    // The requests of IsEnableByCondition(), in call order.
    std::vector<ConditionRequest> conditionRequests;
    // The results of IsEnableByCondition(), keyed by the condition. A condition without an entry is met and reports
    // no output.
    std::map<std::string, ConditionResult> conditionResults;

    // The requests of IsEnableByHitCondition(), in call order.
    std::vector<HitConditionRequest> hitConditionRequests;
    // Whether IsEnableByHitCondition() reports the hit enabled, keyed by the hit count. A hit count without an entry
    // is enabled.
    std::map<uint32_t, bool> hitConditionEnabled;

    // The modules with loaded PDBs, which GetEachPDBInfo() walks.
    std::vector<ICorDebugModule *> modulesWithSymbols;

    // A request of GetFQDisplayNameForToken().
    struct DisplayNameRequest
    {
        mdToken token{mdTokenNil};
        IMetaDataImport *pMDImport{nullptr};
    };

    // The requests of GetFQDisplayNameForToken(), in call order.
    std::vector<DisplayNameRequest> displayNameRequests;
    // The display names of the type definitions, keyed by the metadata import and the token of the type. A type
    // without an entry cannot be named, the way the real helper fails for a type without metadata.
    std::map<std::pair<IMetaDataImport *, mdToken>, std::string> displayNames;

    // The display type names of the arguments of the active frames, keyed by the value, which GetFQDisplayTypeName()
    // reports. A value without an entry cannot be resolved, the way the real helper fails for a value whose type has
    // no metadata.
    std::map<ICorDebugValue *, std::string> displayTypeNames;
    // The requests of GetFQDisplayTypeName(), in call order.
    std::vector<ICorDebugValue *> displayTypeNameRequests;
    // The result of GetFQDisplayTypeName() that a test can force to fail.
    HRESULT getFQDisplayTypeNameResult{S_OK};

    // A request of GetNativeAddress().
    struct NativeAddressRequest
    {
        ICorDebugFunction *pFunction{nullptr};
        uint32_t ilOffset{0};
    };

    // The native address of a code point, reported by the GetNativeAddress() double.
    struct NativeAddress
    {
        HRESULT result{S_OK};
        CORDB_ADDRESS nativeAddress{0};
    };

    // The requests of GetNativeAddress(), in call order.
    std::vector<NativeAddressRequest> nativeAddressRequests;
    // The native addresses of the hit code points, keyed by the function and the IL offset of the code point. A code
    // point without an entry has no native address, the way the real helper fails for code that the runtime has not
    // compiled to native code yet.
    std::map<std::pair<ICorDebugFunction *, uint32_t>, NativeAddress> nativeAddresses;
};

// Returns the state of the doubles of the layers that the function breakpoints layer calls.
FunctionBreakpointsStub &GetStub();

} // namespace BreakpointsFunctionTestUtil

#endif // UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINTS_FUNCTION_TEST_UTIL_H
