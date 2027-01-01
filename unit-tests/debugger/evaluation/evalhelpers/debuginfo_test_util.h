// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_DEBUGINFO_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_DEBUGINFO_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the eval debug info helper tests
// (src/debugger/evaluation/evalhelpers/debuginfo.cpp).
//
// The eval debug info helpers resolve the imports and the aliases of the code point of a stack frame: they look up
// the frame of a thread, read the function, the module, the method token and the instruction pointer of the frame,
// take the imports and the aliases of the code point from the debug info layer, and resolve the display names of
// the type imports and the type aliases through the metadata helpers. The doubles below serve the debuggee and the
// layers that the helpers call:
// - FakeThread is the thread of the stopped debuggee: it reports the active frame of the thread, from which the real
//   frames layer resolves the frame of the code point;
// - FakeFrame is the IL frame of the thread: it reports the function, the instruction pointer and the mapping
//   result of the instruction pointer, and reports a frame without the IL frame interface through
//   QueryInterface();
// - FakeFunction is the function of the frame: it reports the module and the method token of the function;
// - FakeModule is the module of the function: it reports the metadata import of the module;
// - EvalDebugInfoStub holds the requests of the helpers to the layers that they call and the results that the
//   doubles of those layers report (see debuginfo_test_stub.cpp).
//
// The layers below the helpers - the debug info layer, the metadata helpers and the signature parser - are replaced
// by the doubles of debuginfo_test_stub.cpp, which record the requests in EvalDebugInfoStub and return the results
// stored there, so a test configures the results it needs and checks which layers the helpers called, with which
// arguments and in which order. The metadata of the module is served by MetadataTestUtil::FakeMetaDataImport, so a
// test describes the type specifications of the module directly.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the
// member variables of a double are public, so a test sets up the debuggee directly and checks what the helpers
// requested. The doubles keep the reference count of the object, but they are never destroyed by a release of the
// last reference, so a test can keep using them. The interface methods that the helpers do not use return
// E_NOTIMPL.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "debuginfo/pdb.h"
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace EvalDebugInfoTestUtil
{

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL), so the QueryInterface()
// doubles compare the requested interface ID with this value themselves.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// The state of the test doubles of the eval debug info helper tests. The doubles of the debug info layer, the
// metadata helpers and the signature parser record the requests of the helpers here and return the results stored
// here, so a test configures the results it needs and checks which layers the helpers called, with which arguments
// and in which order.
struct EvalDebugInfoStub
{
    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The imports that DebugInfo::GetImportsAndAliases() reports. Like the real debug info layer, a failed call
    // reports no imports, since the output is cleared before the debug info layer reads the PDB.
    DNCDbg::PDB::ImportsAndAliases imports;
    HRESULT getImportsAndAliasesResult{S_OK};

    // The display names that MetadataHelpers::GetFQDisplayNameForToken() reports, keyed by the metadata token of
    // the entry. A token that is not in the map clears the display name and fails the call, the same way as a
    // metadata token whose target type cannot be resolved.
    std::map<mdToken, std::string> displayNames;

    // The generic type arguments appended by ParseElementType() and the results of the calls, in call order: the
    // i-th call appends the i-th entry of the arguments list and returns the i-th entry of the results list, and a
    // list shorter than the number of calls appends no arguments and reports S_OK. The parser leaves the element type
    // in the output of the caller, so the double fills it with non-default fields and records whether the fields were
    // cleared at entry.
    std::vector<std::vector<std::string>> parseElementTypeArgs;
    std::vector<HRESULT> parseElementTypeResults;

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // A request of DebugInfo::GetImportsAndAliases().
    struct GetImportsAndAliasesRequest
    {
        ICorDebugModule *pModule{nullptr};
        mdMethodDef methodToken{mdMethodDefNil};
        uint32_t ilOffset{0};
    };

    // The requests of DebugInfo::GetImportsAndAliases(), in call order.
    std::vector<GetImportsAndAliasesRequest> getImportsAndAliasesRequests;

    // A request of ParseElementType(). `argsBefore` is the number of the generic type arguments that the output
    // vector of the caller holds at entry, which checks that the helpers clear the storage of a previous entry.
    // `elementTypeWasCleared` reports whether the element type of the caller was in the default state at entry,
    // which checks that the helpers reset the fields left over from the previous entry.
    struct ParseElementTypeRequest
    {
        IMetaDataImport *pMDImport{nullptr};
        std::vector<uint8_t> signature;
        DWORD flags{0};
        bool addElementTypeName{false};
        bool hasArgs{false};
        size_t argsBefore{0};
        bool elementTypeWasCleared{false};
    };

    // The requests of ParseElementType(), in call order.
    std::vector<ParseElementTypeRequest> parseElementTypeRequests;

    // A request of MetadataHelpers::GetFQDisplayNameForToken(). The arguments are the generic type arguments that
    // the helpers passed for the entry, copied before the call.
    struct DisplayNameRequest
    {
        mdToken token{mdTokenNil};
        IMetaDataImport *pMDImport{nullptr};
        bool hasArgs{false};
        std::vector<std::string> args;
    };

    // The requests of MetadataHelpers::GetFQDisplayNameForToken(), in call order.
    std::vector<DisplayNameRequest> displayNameRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the helpers call the layers
// that the doubles replace through their free functions.
EvalDebugInfoStub &GetStub();

// Thread of a fake debuggee. The real frames layer reads the active frame of the stopped thread to resolve the frame
// that the eval debug info helpers request, so the thread reports the active frame that the test configured.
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

    // Counts the request and reports the configured active frame of the thread. Like the managed debugging API, a
    // thread without an active frame reports a null frame.
    HRESULT STDMETHODCALLTYPE GetActiveFrame(ICorDebugFrame **ppFrame) override
    {
        ++getActiveFrameCalls;

        if (ppFrame == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppFrame = nullptr;
        if (FAILED(getActiveFrameResult))
        {
            return getActiveFrameResult;
        }

        if (pActiveFrame != nullptr)
        {
            pActiveFrame->AddRef();
            *ppFrame = pActiveFrame;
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

    // The active frame of the thread, reported by GetActiveFrame(), or nullptr for a thread without an active frame.
    ICorDebugFrame *pActiveFrame{nullptr};

    // Result of GetActiveFrame() that a test can force to fail.
    HRESULT getActiveFrameResult{S_OK};

    // The number of GetActiveFrame() calls.
    size_t getActiveFrameCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// IL frame of a fake debuggee. The eval debug info helpers read the function of the frame, the instruction pointer
// of the frame and the mapping result of the instruction pointer, so the frame reports the function and the
// instruction pointer that the test configured. The `supportsILFrame` flag selects whether QueryInterface() reports
// the IL frame interface, so a test builds a frame that is not an IL frame.
class FakeFrame final : public ICorDebugILFrame
{
  public:

    // Returns the ICorDebugFrame interface of the object. Every frame interface derives from ICorDebugFrame, so the
    // pointer is taken through the IL frame interface.
    [[nodiscard]] ICorDebugFrame *AsFrame() noexcept
    {
        return static_cast<ICorDebugFrame *>(static_cast<ICorDebugILFrame *>(this));
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugFrame)
        {
            *ppvObject = AsFrame();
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

    // Reports the configured function of the frame.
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

        if (pFunction == nullptr)
        {
            return E_FAIL;
        }

        *ppFunction = pFunction;
        pFunction->AddRef();
        return S_OK;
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

    // Counts the request and reports the configured instruction pointer and its mapping result.
    HRESULT STDMETHODCALLTYPE GetIP(ULONG32 *pnOffset, CorDebugMappingResult *pMappingResult) override
    {
        ++getIpCalls;

        if (FAILED(getIpResult))
        {
            return getIpResult;
        }

        if (pnOffset == nullptr || pMappingResult == nullptr)
        {
            return E_INVALIDARG;
        }

        *pnOffset = ipOffset;
        *pMappingResult = mappingResult;
        return S_OK;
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

    HRESULT STDMETHODCALLTYPE EnumerateArguments(ICorDebugValueEnum ** /*ppValueEnum*/) override
    {
        return E_NOTIMPL;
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

    // The function of the frame, reported by GetFunction().
    ICorDebugFunction *pFunction{nullptr};

    // The IL offset of the instruction pointer of the frame and the mapping result of the instruction pointer, which
    // GetIP() reports.
    uint32_t ipOffset{0};
    CorDebugMappingResult mappingResult{MAPPING_EXACT};

    // Whether QueryInterface() reports the IL frame interface of the frame.
    bool supportsILFrame{true};

    // Results of the methods that a test can force to fail.
    HRESULT getFunctionResult{S_OK};
    HRESULT getIpResult{S_OK};

    // The number of GetIP() calls.
    size_t getIpCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function of a fake debuggee. The eval debug info helpers read the module and the method token of the function, so
// the function reports the module and the method token that the test configured.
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

    // Counts the request and reports the configured module of the function.
    HRESULT STDMETHODCALLTYPE GetModule(ICorDebugModule **ppModule) override
    {
        ++getModuleCalls;

        if (FAILED(getModuleResult))
        {
            return getModuleResult;
        }

        if (ppModule == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pModule == nullptr)
        {
            return E_FAIL;
        }

        *ppModule = pModule;
        pModule->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetClass(ICorDebugClass ** /*ppClass*/) override
    {
        return E_NOTIMPL;
    }

    // Reports the configured method token of the function.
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

        *pMethodDef = token;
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

    // The module of the function, reported by GetModule().
    ICorDebugModule *pModule{nullptr};

    // The method token of the function, reported by GetToken().
    mdMethodDef token{mdMethodDefNil};

    // Results of the methods that a test can force to fail.
    HRESULT getModuleResult{S_OK};
    HRESULT getTokenResult{S_OK};

    // The number of GetModule() calls.
    size_t getModuleCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Module of a fake debuggee. The eval debug info helpers read the metadata import interface of the module to
// resolve the display names of the type imports and the type aliases, so the module reports the metadata import
// that the test configured. The metadata import is served by MetadataTestUtil::FakeMetaDataImport.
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

    HRESULT STDMETHODCALLTYPE GetBaseAddress(CORDB_ADDRESS * /*pAddress*/) override
    {
        return E_NOTIMPL;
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

    // Counts the request and reports the configured metadata import of the module.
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

    // The metadata import of the module, reported by GetMetaDataInterface(), or nullptr when the module has no
    // metadata.
    IMetaDataImport *pMetaDataImport{nullptr};

    // Result of the method that a test can force to fail.
    HRESULT getMetaDataInterfaceResult{S_OK};

    // The number of GetMetaDataInterface() calls.
    size_t getMetaDataInterfaceCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace EvalDebugInfoTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_DEBUGINFO_TEST_UTIL_H
