// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINTS_SOURCE_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINTS_SOURCE_TEST_UTIL_H

// Test doubles and helpers of the source breakpoints tests
// (src/debugger/breakpoints/breakpoints_source.cpp).
//
// The source breakpoints layer keeps the source breakpoints provided by the protocol, resolves the source locations
// of the breakpoints in the loaded modules, activates the resolved breakpoints through the breakpoint helpers, and
// matches the breakpoint of a hit with the resolved locations. For that, the layer asks the debug info layer for the
// locations of a source line and for the sequence point of the active frame, the native addresses of the code
// points, the source references, the display method names of the frames and the thread names of the expanded logpoint
// messages, and it reports the changes through the DAP events. The doubles of this file serve that data to the layer
// under test:
// - FakeModule reports the base address of the module;
// - FakeFunction reports the module and the method token, which make up the code point of the hit together with the
//   IL offset of the breakpoint;
// - FakeFunctionBreakpoint reports the function and the IL offset of the hit code point;
// - FakeFrame reports the caller frame, which the layer reads to expand the $CALLER token of a logpoint message;
// - FakeThread reports the active frame and the thread ID of the hit;
// - SourceBreakpointsStub holds the requests of the layer under test to the layers that it calls and the results
//   that the doubles of those layers report (see breakpoints_source_test_stub.cpp).
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the member
// variables of a double are public, so a test sets up the debuggee directly and checks what the source breakpoints
// layer requested. The doubles keep the reference count of the object, but a release of the last reference never
// destroys the object, so a test keeps using the objects it created. The interface methods that the source
// breakpoints layer does not use return E_NOTIMPL.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "debuginfo/pdb.h"
#include "types/protocol.h"
#include "types/types.h"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace BreakpointsSourceTestUtil
{

using DNCDbg::Checksum;
using DNCDbg::HitCondition;
using DNCDbg::PDB::GlobalFileIndex;
using DNCDbg::PDB::SequencePoint;

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL), so the QueryInterface() doubles
// compare the requested interface ID with this value themselves.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// Module of a fake debuggee. The source breakpoints layer reads the base address of the module, which identifies the
// module of a resolved location and of a module that the debugger loads or unloads.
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
        ++getBaseAddressCalls;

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

    HRESULT STDMETHODCALLTYPE GetMetaDataInterface(REFIID /*riid*/, IUnknown ** /*ppObj*/) override
    {
        return E_NOTIMPL;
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

    // Result of GetBaseAddress() that a test can force to fail.
    HRESULT getBaseAddressResult{S_OK};

    // The number of GetBaseAddress() calls.
    size_t getBaseAddressCalls{0};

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

// Function breakpoint of a fake debuggee. The source breakpoints layer inspects the breakpoint of a hit: it reads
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

    // The source breakpoints layer activates and deactivates the resolved breakpoints through the breakpoint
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

// Frame of a fake debuggee. The source breakpoints layer reads the caller frame to expand the $CALLER token of a
// logpoint message, and it passes the frame to the debug info layer and to the evaluation helpers, which are doubled
// by the tests, so the frame serves the caller frame only.
class FakeFrame final : public ICorDebugFrame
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

    // Like the managed debugging API for the outermost frame of a stack, a frame without a caller reports a null
    // frame.
    HRESULT STDMETHODCALLTYPE GetCaller(ICorDebugFrame **ppFrame) override
    {
        ++getCallerCalls;

        if (FAILED(getCallerResult))
        {
            return getCallerResult;
        }

        if (ppFrame == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppFrame = pCaller;
        if (pCaller != nullptr)
        {
            pCaller->AddRef();
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCallee(ICorDebugFrame ** /*ppFrame*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateStepper(ICorDebugStepper ** /*ppStepper*/) override
    {
        return E_NOTIMPL;
    }

    // The caller of the frame, reported by GetCaller(), or nullptr when the frame is the outermost frame.
    ICorDebugFrame *pCaller{nullptr};

    // Result of GetCaller() that a test can force to fail.
    HRESULT getCallerResult{S_OK};

    // The number of GetCaller() calls.
    size_t getCallerCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of a fake debuggee. The source breakpoints layer reads the active frame of the hit and the ID of the thread,
// so the thread reports both and records the requests for the active frame.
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

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetID(DWORD *pdwThreadId) override
    {
        if (FAILED(getIDResult))
        {
            return getIDResult;
        }

        if (pdwThreadId == nullptr)
        {
            return E_INVALIDARG;
        }

        *pdwThreadId = threadId;
        return S_OK;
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

    // The thread ID reported by GetID(). The default is a non-zero value, the way the managed debugging API reports
    // the ID of a running thread.
    DWORD threadId{1};

    // Results of the methods that a test can force to fail.
    HRESULT getActiveFrameResult{S_OK};
    HRESULT getIDResult{S_OK};

    // The number of GetActiveFrame() calls.
    size_t getActiveFrameCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// -----------------------------------------------------------------------------
// Layer doubles
// -----------------------------------------------------------------------------

// The state of the doubles of the layers that the source breakpoints layer calls: the breakpoint helpers that skip
// the non-user code methods, activate, deactivate and report the resolved breakpoints and evaluate the breakpoint
// conditions, the debug info layer that resolves a source line and reports the sequence point of a frame, the
// metadata helpers that report and format the native addresses, the source reference layer, the
// evaluation helpers that name the methods and build the logpoint messages, and the threads and frames layers that
// describe the hit. The doubles record the requests of the layer under test and return the results stored here, so
// a test sets up the layers and checks which locations the layer under test resolved, which breakpoints it
// activated and which logpoint messages it built. The stub is reset before and after every test, and the layer
// under test releases the breakpoints that the stub created before the reset (see breakpoints_source_test_stub.cpp).
struct SourceBreakpointsStub
{
    // A request of SkipBreakpoint().
    struct SkipRequest
    {
        ICorDebugModule *pModule{nullptr};
        mdMethodDef methodToken{mdMethodDefNil};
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

    // A source location that the debug info layer resolves for a requested source line. The location carries the
    // code point (the module, the method token and the IL offset) that the layer activates and matches the hits
    // with, and the sequence point that the layer reports for the breakpoint.
    struct ResolvedLocation
    {
        ICorDebugModule *pModule{nullptr};
        mdMethodDef methodToken{mdMethodDefNil};
        uint32_t ilOffset{0};
        int32_t startLine{0};
        int32_t startColumn{0};
        int32_t endLine{0};
        int32_t endColumn{0};
    };

    // The locations that the debug info layer resolves for a requested source line of a source file.
    struct SourceResolution
    {
        // A failed result forces the resolution to fail, the way the debug info layer fails for a module without
        // loaded symbols or for a source file without a PDB.
        HRESULT result{S_OK};
        GlobalFileIndex globalFileIndex;
        std::vector<ResolvedLocation> locations;
    };

    // A request of ResolveBreakpoint().
    struct ResolveRequest
    {
        // The address of the module to resolve the source line in, or 0 when the layer resolves the source line in
        // every loaded module.
        CORDB_ADDRESS modAddress{0};
        std::string sourcePath;
        std::vector<Checksum> checksums;
        int32_t line{0};
        int32_t column{0};
    };

    // The sequence point of the active frame of a hit, reported by the GetSequencePointByFrame() double.
    struct FrameSequencePoint
    {
        HRESULT result{S_OK};
        SequencePoint sequencePoint;
        GlobalFileIndex globalFileIndex;
    };

    // A source file that the GetSourceFile() double reports for a global file index.
    struct SourceFileEntry
    {
        GlobalFileIndex globalFileIndex;
        std::string sourceFilePath;
        std::string algorithm;
        std::string checksum;
    };

    // A source reference that the GetSourceReference() double reports for a global file index.
    struct SourceReferenceEntry
    {
        GlobalFileIndex globalFileIndex;
        int32_t sourceReference{0};
        // An entry without a path keeps the path that the caller read from the PDB, which lets a test check the path
        // of the source without duplicating it.
        std::string sourceFilePath;
    };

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

    // The call stack of a thread, reported by the GetStackFrames() double.
    struct StackFrames
    {
        HRESULT result{S_OK};
        // The names of the frames of the stack, starting from the current frame.
        std::vector<std::string> frameNames;
    };

    // A request of BuildTextWithEval().
    struct BuildTextRequest
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugValue *pForcedThisValue{nullptr};
        std::vector<std::pair<std::string, bool>> parts;
    };

    // The requests of SkipBreakpoint(), in call order.
    std::vector<SkipRequest> skipRequests;
    // The results of SkipBreakpoint(), keyed by the module and the token of the method. A method without an entry is
    // user code, which the layer stops at.
    std::map<std::pair<ICorDebugModule *, mdMethodDef>, HRESULT> skipResults;

    // The requests of ActivateManagedBreakpoint(), in call order.
    std::vector<ActivationRequest> activateRequests;
    // The results of ActivateManagedBreakpoint(), in call order: a request without an entry succeeds, and a failed
    // result forces the request to fail, which leaves the locations activated before the failure active.
    std::vector<HRESULT> activateResults;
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

    // The requests of ResolveBreakpoint(), in call order.
    std::vector<ResolveRequest> resolveRequests;
    // The resolution of the requested source lines, keyed by the source path, the line and the column. A source line
    // without an entry has no resolved locations, the way a source line that the PDB of the module does not cover
    // cannot be resolved.
    std::map<std::tuple<std::string, int32_t, int32_t>, SourceResolution> resolutions;

    // The requests of GetSequencePointByFrame(), in call order.
    std::vector<ICorDebugFrame *> sequencePointRequests;
    // The sequence points of the active frames of the hits, keyed by the frame. A frame without an entry has no
    // sequence point, the way the debug info layer fails for a frame that belongs to code without a PDB.
    std::map<ICorDebugFrame *, FrameSequencePoint> sequencePoints;

    // The requests of GetSourceFile(), in call order.
    std::vector<GlobalFileIndex> sourceFileRequests;
    // The source files that GetSourceFile() reports. A file index without an entry is reported with an empty path,
    // the way the debug info layer cannot name a source file that the PDB does not describe.
    std::vector<SourceFileEntry> sourceFiles;

    // The requests of GetSourceReference(), in call order.
    std::vector<GlobalFileIndex> sourceReferenceRequests;
    // The source references that GetSourceReference() reports. A file index without an entry keeps the output of
    // the caller, the way the source reference layer fails for a source file without a reference.
    std::vector<SourceReferenceEntry> sourceReferenceEntries;

    // The requests of GetNativeAddress(), in call order.
    std::vector<NativeAddressRequest> nativeAddressRequests;
    // The native addresses of the hit code points, keyed by the function and the IL offset of the code point. A code
    // point without an entry has no native address, the way the real helper fails for code that the runtime has not
    // compiled to native code yet.
    std::map<std::pair<ICorDebugFunction *, uint32_t>, NativeAddress> nativeAddresses;

    // The requests of GetFQDisplayRealCodeMethodName(), in call order.
    std::vector<ICorDebugFrame *> displayMethodNameRequests;
    // The display method names of the frames that GetFQDisplayRealCodeMethodName() reports, keyed by the frame. A
    // frame without an entry cannot be named, the way the real helper fails for a frame of code without metadata.
    std::map<ICorDebugFrame *, std::string> displayMethodNames;

    // The calls of the text helpers of the logpoint messages, in call order: "create_parts" for
    // CreateTextWithEvalParts(), "apply_formats" for ApplyInterpolationFormats() and "build_text" for
    // BuildTextWithEval().
    std::vector<std::string> textHelperCalls;
    // The requests of BuildTextWithEval(), in call order.
    std::vector<BuildTextRequest> buildTextRequests;
    // The text that BuildTextWithEval() reports for the expression parts of a logpoint message, keyed by the text
    // of the expression. An expression without an entry is reported as the expression text in curly braces, which
    // lets a test check the expanded expression of a logpoint message.
    std::map<std::string, std::string> evaluatedValues;

    // The requests of GetThreadName(), in call order.
    std::vector<ICorDebugThread *> threadNameRequests;
    // The thread names that GetThreadName() reports, keyed by the thread. A thread without an entry has no name, the
    // way the threads layer reports a thread without a name.
    std::map<ICorDebugThread *, std::string> threadNames;

    // The requests of GetStackFrames(), in call order.
    std::vector<ICorDebugThread *> stackFramesRequests;
    // The call stacks of the threads that GetStackFrames() reports, keyed by the thread. A thread without an entry
    // has no stack, the way the frames layer fails for a thread without frames.
    std::map<ICorDebugThread *, StackFrames> stackFrames;
};

// Returns the state of the doubles of the layers that the source breakpoints layer calls.
SourceBreakpointsStub &GetStub();

} // namespace BreakpointsSourceTestUtil

#endif // UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINTS_SOURCE_TEST_UTIL_H
