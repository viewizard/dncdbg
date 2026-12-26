// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNITTESTS_DEBUGGER_FRAMES_TEST_UTIL_H
#define UNITTESTS_DEBUGGER_FRAMES_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the frames tests.
//
// The frames layer walks the managed stack of a thread through the managed debugging API: it enumerates the
// chains and the frames of the thread, tells the managed, native, internal and runtime-unwindable frames apart by
// the interfaces they support, resolves the method names and the source locations of the managed frames through
// the evaluation helpers and the debug info layer, and reads the call stack of an unhandled exception object.
// The doubles below serve that debuggee to the frames layer of the tests, so a test builds the stack it needs:
// - FakeThread reports the active frame, the chains of the thread and the current exception value;
// - FakeChain serves the frames of a chain and reports whether the chain is managed;
// - FakeFrame is a frame of a chain: the frame interfaces that it supports, its function, its instruction
//   pointer and, for an internal frame, the type of the frame;
// - FakeFunction, FakeModule, FakeClass and FakeCode serve the function of a frame, the module of the function
//   (the base address and the metadata import of the module), the class of the function and the native code with
//   the JIT IL-to-native mapping;
// - FakeValue is the exception object value, which enumerates the call stack of the exception.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the
// member variables of a double are public, so a test sets up the debuggee directly and checks what the frames
// layer requested. The doubles keep the reference count of the object, but they are never destroyed by a release
// of the last reference, so a test can keep using them. The interface methods that the frames layer does not use
// return E_NOTIMPL.
//
// The method names come from the doubles of the evaluation helpers (see frames_test_stub.cpp), which record the
// requests in FramesStub and return the results stored there. The source locations come from the real debug info
// layer, which the debuginfo test stub drives: a test registers the module symbols and the PDB reader data it
// needs through DebugInfoTestUtil.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "debuginfo/pdb.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace FramesTestUtil
{

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL, and that source is not
// compiled into the tests), so the QueryInterface() doubles compare the requested interface ID with this value
// themselves.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// The state of the test doubles of the frames tests. The doubles of the evaluation helpers and of the source
// reference layer record the requests of the frames layer here and return the results stored here, so a test sets
// up the results it needs and checks which methods the frames layer resolved.
struct FramesStub
{
    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The display method names that EvalMetadataHelpers::GetFQDisplayRealCodeMethodName() reports, keyed by the
    // method token. A token that is not in the map fails the call, the same way as a method whose name cannot be
    // resolved.
    std::map<mdMethodDef, std::string> displayMethodNames;

    // The result of EvalValueHelpers::DereferenceAndUnboxValue().
    HRESULT dereferenceAndUnboxValueResult{S_OK};

    // The value that EvalValueHelpers::DereferenceAndUnboxValue() reports as the dereferenced and unboxed value,
    // or nullptr to report the input value, which makes the call a pass-through.
    ICorDebugValue *pDereferencedValue{nullptr};

    // The source references that SourceReference::GetSourceReference() reports, keyed by the global file index
    // of the source file: the source reference of the file and the path that replaces the path the caller read
    // from the PDB (for example, the SourceLink URL). An empty path keeps the path of the caller. A global file
    // index that is not in the list fails the call, the same way as a source file that the source reference store
    // does not have.
    struct SourceReferenceEntry
    {
        DNCDbg::PDB::GlobalFileIndex globalIndex;
        int32_t sourceReference{0};
        std::string sourceFilePath;
    };
    std::vector<SourceReferenceEntry> sourceReferenceEntries;

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The method tokens passed to the name resolution doubles, in call order.
    std::vector<mdMethodDef> displayMethodNameRequests;

    // The values passed to EvalValueHelpers::DereferenceAndUnboxValue(), in call order.
    std::vector<ICorDebugValue *> dereferenceAndUnboxValueRequests;

    // The global file indices passed to SourceReference::GetSourceReference(), in call order.
    std::vector<DNCDbg::PDB::GlobalFileIndex> getSourceReferenceRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the frames layer calls the
// evaluation helpers through their free functions.
FramesStub &GetStub();

// A frame of the call stack of an exception object: the module that the frame belongs to (or nullptr, like a
// frame that belongs to no module), the native instruction pointer, the token of the method and the flag that
// marks the last frame of the original thread of a rethrown exception.
struct ExceptionCallStackFrame
{
    ICorDebugModule *pModule{nullptr};
    CORDB_ADDRESS ip{0};
    mdMethodDef methodDef{mdMethodDefNil};
    bool isLastForeignExceptionFrame{false};
};

// Enumerator of the call stack frames of a fake exception object. The value prepares the enumerator with its
// frames, and the code under test fetches the frames one at a time, the same way as the managed debugging API
// serves the enumeration. Like the managed debugging API, every frame that the enumerator reports holds a
// reference to its module, which the caller releases.
class FakeExceptionObjectCallStackEnum final : public ICorDebugExceptionObjectCallStackEnum
{
  public:

    // Sets the frames to enumerate and rewinds the position.
    void Prepare(const std::vector<ExceptionCallStackFrame> &frames)
    {
        m_frames = frames;
        m_nextIndex = 0;
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugExceptionObjectCallStackEnum)
        {
            *ppvObject = static_cast<ICorDebugExceptionObjectCallStackEnum *>(this);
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

    HRESULT STDMETHODCALLTYPE Skip(ULONG /*celt*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Reset() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Clone(ICorDebugEnum ** /*ppEnum*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCount(ULONG * /*pcelt*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugExceptionObjectCallStackEnum

    // Like the managed debugging API, the call returns S_OK when it reports all the requested frames and S_FALSE
    // when the enumeration is exhausted before that.
    HRESULT STDMETHODCALLTYPE Next(ULONG celt, CorDebugExceptionObjectStackFrame values[], ULONG *pceltFetched) override
    {
        if (values == nullptr || pceltFetched == nullptr || celt == 0)
        {
            return E_INVALIDARG;
        }

        *pceltFetched = 0;
        if (FAILED(nextResult))
        {
            return nextResult;
        }

        ULONG fetched = 0;
        while (fetched < celt && m_nextIndex < m_frames.size())
        {
            const ExceptionCallStackFrame &frame = m_frames.at(m_nextIndex);
            CorDebugExceptionObjectStackFrame &stackFrame = values[fetched];
            stackFrame.pModule = frame.pModule;
            if (stackFrame.pModule != nullptr)
            {
                stackFrame.pModule->AddRef();
            }
            stackFrame.ip = frame.ip;
            stackFrame.methodDef = frame.methodDef;
            stackFrame.isLastForeignExceptionFrame = frame.isLastForeignExceptionFrame ? TRUE : FALSE;
            ++fetched;
            ++m_nextIndex;
        }

        *pceltFetched = fetched;
        return (fetched == celt) ? S_OK : S_FALSE;
    }

    // Result of the method that a test can force to fail.
    HRESULT nextResult{S_OK};

    // The frames to enumerate and the position of the next frame to report.
    std::vector<ExceptionCallStackFrame> m_frames;
    size_t m_nextIndex{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Native code of a fake function: the address of the code and the JIT IL-to-native mapping of the code, which
// the frames layer uses to resolve the IL offset of the native address of a rethrown exception frame.
class FakeCode final : public ICorDebugCode
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugCode)
        {
            *ppvObject = static_cast<ICorDebugCode *>(this);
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

    // ICorDebugCode

    HRESULT STDMETHODCALLTYPE IsIL(BOOL * /*pbIL*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFunction(ICorDebugFunction ** /*ppFunction*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetAddress(CORDB_ADDRESS *pStart) override
    {
        if (FAILED(getAddressResult))
        {
            return getAddressResult;
        }

        if (pStart == nullptr)
        {
            return E_INVALIDARG;
        }

        *pStart = address;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 * /*pcBytes*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ULONG32 /*offset*/,
                                               ICorDebugFunctionBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCode(ULONG32 /*startOffset*/, ULONG32 /*endOffset*/, ULONG32 /*cBufferAlloc*/,
                                      BYTE /*buffer*/[], ULONG32 * /*pcBufferSize*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetVersionNumber(ULONG32 * /*nVersion*/) override
    {
        return E_NOTIMPL;
    }

    // Like the managed debugging API, the call reports the full number of the mapping entries in `pcMap` and
    // copies as many of them as fit into the caller's buffer, so a call with a null buffer is the way to query
    // the number of entries.
    HRESULT STDMETHODCALLTYPE GetILToNativeMapping(ULONG32 cMap, ULONG32 *pcMap,
                                                   COR_DEBUG_IL_TO_NATIVE_MAP map[]) override
    {
        if (pcMap == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getILToNativeMappingResult))
        {
            return getILToNativeMappingResult;
        }

        *pcMap = static_cast<ULONG32>(ilToNativeMap.size());
        if (map != nullptr)
        {
            const size_t copyCount = std::min<size_t>(cMap, ilToNativeMap.size());
            std::copy_n(ilToNativeMap.cbegin(), copyCount, map);
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetEnCRemapSequencePoints(ULONG32 /*cMap*/, ULONG32 * /*pcMap*/,
                                                        ULONG32 /*offsets*/[]) override
    {
        return E_NOTIMPL;
    }

    // The address of the native code, reported by GetAddress().
    CORDB_ADDRESS address{0};

    // The IL-to-native mapping of the code, reported by GetILToNativeMapping() in the order it was set by the
    // test.
    std::vector<COR_DEBUG_IL_TO_NATIVE_MAP> ilToNativeMap;

    // Results of the methods that a test can force to fail.
    HRESULT getAddressResult{S_OK};
    HRESULT getILToNativeMappingResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Class of a fake module. The frames layer reads the token of the class that declares a method to check the
// StackTraceHiddenAttribute of the class.
class FakeClass final : public ICorDebugClass
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugClass)
        {
            *ppvObject = static_cast<ICorDebugClass *>(this);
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

    // ICorDebugClass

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

        if (pModule == nullptr)
        {
            return E_FAIL;
        }

        *ppModule = pModule;
        pModule->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetToken(mdTypeDef *pTypeDef) override
    {
        if (FAILED(getTokenResult))
        {
            return getTokenResult;
        }

        if (pTypeDef == nullptr)
        {
            return E_INVALIDARG;
        }

        *pTypeDef = token;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetStaticFieldValue(mdFieldDef /*fieldDef*/, ICorDebugFrame * /*pFrame*/,
                                                  ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    // The module that declares the class, reported by GetModule(), and the type definition token of the class,
    // reported by GetToken().
    ICorDebugModule *pModule{nullptr};
    mdTypeDef token{mdTypeDefNil};

    // Results of the methods that a test can force to fail.
    HRESULT getModuleResult{S_OK};
    HRESULT getTokenResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Module of a fake debuggee. The module serves the base address that the debug info layer uses to identify the
// symbols of the module, the metadata import of the module, which serves the MVID of the module and the custom
// attributes of the methods and the classes, and the function of a method token, which the frames layer resolves
// to get the IL offset of a native address.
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

    HRESULT STDMETHODCALLTYPE GetName(ULONG32 /*cchName*/, ULONG32 * /*pcchName*/, WCHAR /*szName*/[]) override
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

    HRESULT STDMETHODCALLTYPE GetFunctionFromToken(mdMethodDef methodDef, ICorDebugFunction **ppFunction) override
    {
        if (FAILED(getFunctionFromTokenResult))
        {
            return getFunctionFromTokenResult;
        }

        if (ppFunction == nullptr)
        {
            return E_INVALIDARG;
        }

        // Like the managed debugging API, the module serves the functions of the methods that it has.
        const auto findIt = functions.find(methodDef);
        if (findIt == functions.cend())
        {
            *ppFunction = nullptr;
            return E_FAIL;
        }

        *ppFunction = findIt->second;
        (*ppFunction)->AddRef();
        return S_OK;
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

    HRESULT STDMETHODCALLTYPE GetMetaDataInterface(REFIID riid, IUnknown **ppObj) override
    {
        if (FAILED(getMetaDataInterfaceResult))
        {
            return getMetaDataInterfaceResult;
        }

        if (ppObj == nullptr)
        {
            return E_INVALIDARG;
        }

        // A module without a metadata import has no metadata to return, and only the metadata import interface is
        // served.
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

    // The metadata import of the module, reported by GetMetaDataInterface(), or nullptr when the module has no
    // metadata.
    IMetaDataImport *pMetaDataImport{nullptr};

    // The functions of the module, keyed by the method token, reported by GetFunctionFromToken().
    std::map<mdMethodDef, ICorDebugFunction *> functions;

    // Results of the methods that a test can force to fail.
    HRESULT getBaseAddressResult{S_OK};
    HRESULT getFunctionFromTokenResult{S_OK};
    HRESULT getMetaDataInterfaceResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function (method) of a fake module. The function serves the module, the class and the method token of the
// method, which the frames layer uses to resolve the method name, the source location and the
// StackTraceHiddenAttribute of the method. The function also serves the native code that the frames layer computes
// the native instruction pointer from, and the Just My Code status of the method (ICorDebugFunction2), which the
// frames layer reads when Just My Code is enabled.
class FakeFunction final : public ICorDebugFunction, public ICorDebugFunction2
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

        if (riid == IID_ICorDebugFunction2 && supportsFunction2)
        {
            *ppvObject = static_cast<ICorDebugFunction2 *>(this);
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

        if (pModule == nullptr)
        {
            return E_FAIL;
        }

        *ppModule = pModule;
        pModule->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetClass(ICorDebugClass **ppClass) override
    {
        if (FAILED(getClassResult))
        {
            return getClassResult;
        }

        if (ppClass == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pClass == nullptr)
        {
            return E_FAIL;
        }

        *ppClass = pClass;
        pClass->AddRef();
        return S_OK;
    }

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

    HRESULT STDMETHODCALLTYPE GetNativeCode(ICorDebugCode **ppCode) override
    {
        if (FAILED(getNativeCodeResult))
        {
            return getNativeCodeResult;
        }

        if (ppCode == nullptr)
        {
            return E_INVALIDARG;
        }

        // A method that is not compiled yet has no native code.
        if (pNativeCode == nullptr)
        {
            *ppCode = nullptr;
            return E_FAIL;
        }

        *ppCode = pNativeCode;
        pNativeCode->AddRef();
        return S_OK;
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

    // ICorDebugFunction2

    HRESULT STDMETHODCALLTYPE SetJMCStatus(BOOL /*bIsJustMyCode*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetJMCStatus(BOOL *pbIsJustMyCode) override
    {
        if (FAILED(getJMCStatusResult))
        {
            return getJMCStatusResult;
        }

        if (pbIsJustMyCode == nullptr)
        {
            return E_INVALIDARG;
        }

        *pbIsJustMyCode = jmcStatus;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumerateNativeCode(ICorDebugCodeEnum ** /*ppCodeEnum*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetVersionNumber(ULONG32 * /*pnVersion*/) override
    {
        return E_NOTIMPL;
    }

    // The module, the class and the native code of the function, reported by GetModule(), GetClass() and
    // GetNativeCode(), and the method token of the function, reported by GetToken().
    FakeModule *pModule{nullptr};
    FakeClass *pClass{nullptr};
    FakeCode *pNativeCode{nullptr};
    mdMethodDef token{mdMethodDefNil};

    // Whether QueryInterface() reports the Just My Code interface of the function, and the status that
    // GetJMCStatus() reports.
    bool supportsFunction2{true};
    BOOL jmcStatus{TRUE};

    // Results of the methods that a test can force to fail.
    HRESULT getModuleResult{S_OK};
    HRESULT getClassResult{S_OK};
    HRESULT getTokenResult{S_OK};
    HRESULT getNativeCodeResult{S_OK};
    HRESULT getJMCStatusResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// The kinds of frames that the frames layer tells apart by the frame interfaces that a frame supports.
enum class FrameKind : uint8_t
{
    Managed, // IL frame and native frame, i.e. a managed frame compiled by the JIT
    Native,  // frame of the runtime itself, without an IL frame interface
    Internal,
    RuntimeUnwindable,
    Unknown
};

// Frame of a fake chain. The frame implements every frame interface of the managed debugging API, and the
// `supports*` flags select the interfaces that QueryInterface() reports as supported, so a test builds the frame
// kind that the frames layer distinguishes (see SetKind()).
class FakeFrame final : public ICorDebugILFrame,
                        public ICorDebugNativeFrame,
                        public ICorDebugInternalFrame,
                        public ICorDebugRuntimeUnwindableFrame
{
  public:

    // Sets the frame interfaces that QueryInterface() reports as supported for the given frame kind.
    void SetKind(FrameKind kind) noexcept
    {
        supportsILFrame = (kind == FrameKind::Managed);
        supportsNativeFrame = (kind == FrameKind::Managed || kind == FrameKind::Native);
        supportsInternalFrame = (kind == FrameKind::Internal);
        supportsRuntimeUnwindableFrame = (kind == FrameKind::RuntimeUnwindable);
    }

    // Returns the ICorDebugFrame interface of the object. Every frame interface derives from ICorDebugFrame, so
    // the pointer is taken through the IL frame interface.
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

        if (riid == IID_ICorDebugNativeFrame && supportsNativeFrame)
        {
            *ppvObject = static_cast<ICorDebugNativeFrame *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugInternalFrame && supportsInternalFrame)
        {
            *ppvObject = static_cast<ICorDebugInternalFrame *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugRuntimeUnwindableFrame && supportsRuntimeUnwindableFrame)
        {
            *ppvObject = static_cast<ICorDebugRuntimeUnwindableFrame *>(this);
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

        // A native or an internal frame executes no managed method, so it has no function.
        if (pFunction == nullptr)
        {
            *ppFunction = nullptr;
            return E_FAIL;
        }

        *ppFunction = pFunction;
        pFunction->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetFunctionToken(mdMethodDef *pToken) override
    {
        if (FAILED(getFunctionTokenResult))
        {
            return getFunctionTokenResult;
        }

        if (pToken == nullptr)
        {
            return E_INVALIDARG;
        }

        *pToken = functionToken;
        return S_OK;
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

    HRESULT STDMETHODCALLTYPE GetIP(ULONG32 *pnOffset, CorDebugMappingResult *pMappingResult) override
    {
        if (FAILED(getIpResult))
        {
            return getIpResult;
        }

        if (pnOffset == nullptr || pMappingResult == nullptr)
        {
            return E_INVALIDARG;
        }

        *pnOffset = ilOffset;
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

    // ICorDebugNativeFrame

    HRESULT STDMETHODCALLTYPE GetIP(ULONG32 *pnOffset) override
    {
        if (FAILED(getNativeIpResult))
        {
            return getNativeIpResult;
        }

        if (pnOffset == nullptr)
        {
            return E_INVALIDARG;
        }

        *pnOffset = nativeOffset;
        return S_OK;
    }

    // Note, SetIP() and CanSetIP() are declared by both ICorDebugILFrame and ICorDebugNativeFrame with the same
    // signature, so the overrides of the IL frame above override both declarations.

    HRESULT STDMETHODCALLTYPE GetRegisterSet(ICorDebugRegisterSet ** /*ppRegisters*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetLocalRegisterValue(CorDebugRegister /*reg*/, ULONG /*cbSigBlob*/,
                                                    PCCOR_SIGNATURE /*pvSigBlob*/,
                                                    ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetLocalDoubleRegisterValue(CorDebugRegister /*highWordReg*/,
                                                          CorDebugRegister /*lowWordReg*/, ULONG /*cbSigBlob*/,
                                                          PCCOR_SIGNATURE /*pvSigBlob*/,
                                                          ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetLocalMemoryValue(CORDB_ADDRESS /*address*/, ULONG /*cbSigBlob*/,
                                                  PCCOR_SIGNATURE /*pvSigBlob*/, ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetLocalRegisterMemoryValue(CorDebugRegister /*highWordReg*/,
                                                          CORDB_ADDRESS /*lowWordAddress*/, ULONG /*cbSigBlob*/,
                                                          PCCOR_SIGNATURE /*pvSigBlob*/,
                                                          ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetLocalMemoryRegisterValue(CORDB_ADDRESS /*highWordAddress*/,
                                                          CorDebugRegister /*lowWordRegister*/, ULONG /*cbSigBlob*/,
                                                          PCCOR_SIGNATURE /*pvSigBlob*/,
                                                          ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugInternalFrame

    HRESULT STDMETHODCALLTYPE GetFrameType(CorDebugInternalFrameType *pType) override
    {
        if (FAILED(getFrameTypeResult))
        {
            return getFrameTypeResult;
        }

        if (pType == nullptr)
        {
            return E_INVALIDARG;
        }

        *pType = internalFrameType;
        return S_OK;
    }

    // The frame interfaces that QueryInterface() reports as supported.
    bool supportsILFrame{true};
    bool supportsNativeFrame{true};
    bool supportsInternalFrame{false};
    bool supportsRuntimeUnwindableFrame{false};

    // The function that the frame executes, reported by GetFunction(), and the method token reported by
    // GetFunctionToken().
    FakeFunction *pFunction{nullptr};
    mdMethodDef functionToken{mdMethodDefNil};

    // The IL offset and the mapping result of the instruction pointer of the IL frame, reported by
    // ICorDebugILFrame::GetIP().
    uint32_t ilOffset{0};
    CorDebugMappingResult mappingResult{MAPPING_EXACT};

    // The native offset of the instruction pointer of the native frame, reported by ICorDebugNativeFrame::GetIP().
    uint32_t nativeOffset{0};

    // The type of the internal frame, reported by GetFrameType().
    CorDebugInternalFrameType internalFrameType{STUBFRAME_NONE};

    // Results of the methods that a test can force to fail.
    HRESULT getFunctionResult{S_OK};
    HRESULT getFunctionTokenResult{S_OK};
    HRESULT getIpResult{S_OK};
    HRESULT getNativeIpResult{S_OK};
    HRESULT getFrameTypeResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Enumerator of the frames of a fake chain. The chain prepares the enumerator with its frames, and the code under
// test fetches the frames one at a time, the same way as the managed debugging API serves the enumeration.
class FakeFrameEnum final : public ICorDebugFrameEnum
{
  public:

    // Sets the frames to enumerate and rewinds the position.
    void Prepare(const std::vector<FakeFrame *> &frames)
    {
        m_frames = frames;
        m_nextIndex = 0;
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugFrameEnum)
        {
            *ppvObject = static_cast<ICorDebugFrameEnum *>(this);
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

    HRESULT STDMETHODCALLTYPE Skip(ULONG /*celt*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Reset() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Clone(ICorDebugEnum ** /*ppEnum*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCount(ULONG * /*pcelt*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugFrameEnum

    // Like the managed debugging API, the call returns S_OK when it reports all the requested frames and S_FALSE
    // when the enumeration is exhausted before that.
    HRESULT STDMETHODCALLTYPE Next(ULONG celt, ICorDebugFrame *frames[], ULONG *pceltFetched) override
    {
        if (frames == nullptr || pceltFetched == nullptr || celt == 0)
        {
            return E_INVALIDARG;
        }

        *pceltFetched = 0;
        if (FAILED(nextResult))
        {
            return nextResult;
        }

        ULONG fetched = 0;
        while (fetched < celt && m_nextIndex < m_frames.size())
        {
            // A null entry of the frames reports a null frame, which a chain of the runtime can report as well.
            FakeFrame *pFakeFrame = m_frames.at(m_nextIndex);
            ICorDebugFrame *pFrame = (pFakeFrame != nullptr) ? pFakeFrame->AsFrame() : nullptr;
            if (pFrame != nullptr)
            {
                pFrame->AddRef();
            }

            frames[fetched] = pFrame;
            ++fetched;
            ++m_nextIndex;
        }

        *pceltFetched = fetched;
        return (fetched == celt) ? S_OK : S_FALSE;
    }

    // Result of the method that a test can force to fail.
    HRESULT nextResult{S_OK};

    // The frames to enumerate and the position of the next frame to report.
    std::vector<FakeFrame *> m_frames;
    size_t m_nextIndex{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Chain of a fake thread. A managed chain serves its frames through the frame enumerator, in the order the frames
// were added: the active (most recent) frame first, the same way as the managed debugging API enumerates the
// frames of a chain. An unmanaged chain has no frames.
class FakeChain final : public ICorDebugChain
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugChain)
        {
            *ppvObject = static_cast<ICorDebugChain *>(this);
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

    // ICorDebugChain

    HRESULT STDMETHODCALLTYPE GetThread(ICorDebugThread ** /*ppThread*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetStackRange(CORDB_ADDRESS * /*pStart*/, CORDB_ADDRESS * /*pEnd*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetContext(ICorDebugContext ** /*ppContext*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCaller(ICorDebugChain ** /*ppChain*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCallee(ICorDebugChain ** /*ppChain*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetPrevious(ICorDebugChain ** /*ppChain*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetNext(ICorDebugChain ** /*ppChain*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsManaged(BOOL *pManaged) override
    {
        if (FAILED(isManagedResult))
        {
            return isManagedResult;
        }

        if (pManaged == nullptr)
        {
            return E_INVALIDARG;
        }

        *pManaged = isManaged ? TRUE : FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumerateFrames(ICorDebugFrameEnum **ppFrames) override
    {
        if (FAILED(enumerateFramesResult))
        {
            return enumerateFramesResult;
        }

        if (ppFrames == nullptr)
        {
            return E_INVALIDARG;
        }

        frameEnum.Prepare(frames);
        *ppFrames = &frameEnum;
        frameEnum.AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetActiveFrame(ICorDebugFrame ** /*ppFrame*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetRegisterSet(ICorDebugRegisterSet ** /*ppRegisters*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetReason(CorDebugChainReason * /*pReason*/) override
    {
        return E_NOTIMPL;
    }

    // The frames of the chain, in the order they are enumerated: the active (most recent) frame first.
    std::vector<FakeFrame *> frames;

    // Whether the chain is a managed chain, as reported by IsManaged().
    bool isManaged{true};

    // Results of the methods that a test can force to fail.
    HRESULT isManagedResult{S_OK};
    HRESULT enumerateFramesResult{S_OK};

    // The enumerator that EnumerateFrames() reports.
    FakeFrameEnum frameEnum;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Enumerator of the chains of a fake thread. The thread prepares the enumerator with its chains, and the code
// under test fetches the chains one at a time, the same way as the managed debugging API serves the enumeration.
class FakeChainEnum final : public ICorDebugChainEnum
{
  public:

    // Sets the chains to enumerate and rewinds the position.
    void Prepare(const std::vector<FakeChain *> &chains)
    {
        m_chains = chains;
        m_nextIndex = 0;
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugChainEnum)
        {
            *ppvObject = static_cast<ICorDebugChainEnum *>(this);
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

    HRESULT STDMETHODCALLTYPE Skip(ULONG /*celt*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Reset() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Clone(ICorDebugEnum ** /*ppEnum*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCount(ULONG * /*pcelt*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugChainEnum

    // Like the managed debugging API, the call returns S_OK when it reports all the requested chains and S_FALSE
    // when the enumeration is exhausted before that.
    HRESULT STDMETHODCALLTYPE Next(ULONG celt, ICorDebugChain *chains[], ULONG *pceltFetched) override
    {
        if (chains == nullptr || pceltFetched == nullptr || celt == 0)
        {
            return E_INVALIDARG;
        }

        *pceltFetched = 0;
        if (FAILED(nextResult))
        {
            return nextResult;
        }

        ULONG fetched = 0;
        while (fetched < celt && m_nextIndex < m_chains.size())
        {
            // A null entry of the chains reports a null chain, which a thread of the runtime can report as well.
            ICorDebugChain *pChain = m_chains.at(m_nextIndex);
            if (pChain != nullptr)
            {
                pChain->AddRef();
            }

            chains[fetched] = pChain;
            ++fetched;
            ++m_nextIndex;
        }

        *pceltFetched = fetched;
        return (fetched == celt) ? S_OK : S_FALSE;
    }

    // Result of the method that a test can force to fail.
    HRESULT nextResult{S_OK};

    // The chains to enumerate and the position of the next chain to report.
    std::vector<FakeChain *> m_chains;
    size_t m_nextIndex{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Value of a fake debuggee: the object value of the current exception of a thread. The value exposes the call
// stack of the exception through the exception object value interface when the `supportsExceptionObject` flag is
// set, so a test builds an exception value that does not report a call stack as well.
class FakeValue final : public ICorDebugValue, public ICorDebugExceptionObjectValue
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

        if (riid == IID_ICorDebugExceptionObjectValue && supportsExceptionObject)
        {
            *ppvObject = static_cast<ICorDebugExceptionObjectValue *>(this);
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

    // ICorDebugExceptionObjectValue

    HRESULT STDMETHODCALLTYPE
    EnumerateExceptionCallStack(ICorDebugExceptionObjectCallStackEnum **ppCallStackEnum) override
    {
        if (FAILED(enumerateExceptionCallStackResult))
        {
            return enumerateExceptionCallStackResult;
        }

        if (ppCallStackEnum == nullptr)
        {
            return E_INVALIDARG;
        }

        callStackEnum.Prepare(exceptionCallStack);
        *ppCallStackEnum = &callStackEnum;
        callStackEnum.AddRef();
        return S_OK;
    }

    // Whether QueryInterface() reports the exception object value interface of the value.
    bool supportsExceptionObject{true};

    // The call stack of the exception, in the order the enumerator of the call stack reports it: the frames of
    // the original thread of a rethrown exception first.
    std::vector<ExceptionCallStackFrame> exceptionCallStack;

    // Result of the method that a test can force to fail.
    HRESULT enumerateExceptionCallStackResult{S_OK};

    // The enumerator that EnumerateExceptionCallStack() reports.
    FakeExceptionObjectCallStackEnum callStackEnum;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of a fake debuggee. The thread serves the active frame, the chains and the current exception value that
// the frames layer walks, and the unhandled exception state of the thread (ICorDebugThread4), which the frames
// layer reads before it reports the call stack of the exception.
class FakeThread final : public ICorDebugThread, public ICorDebugThread4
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

        if (riid == IID_ICorDebugThread4 && supportsThread4)
        {
            *ppvObject = static_cast<ICorDebugThread4 *>(this);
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

    HRESULT STDMETHODCALLTYPE GetCurrentException(ICorDebugValue **ppExceptionObject) override
    {
        if (FAILED(getCurrentExceptionResult))
        {
            return getCurrentExceptionResult;
        }

        if (ppExceptionObject == nullptr)
        {
            return E_INVALIDARG;
        }

        // A thread that is not processing an exception has no current exception value.
        *ppExceptionObject = pCurrentException;
        if (pCurrentException != nullptr)
        {
            pCurrentException->AddRef();
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE ClearCurrentException() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateStepper(ICorDebugStepper ** /*ppStepper*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateChains(ICorDebugChainEnum **ppChains) override
    {
        if (FAILED(enumerateChainsResult))
        {
            return enumerateChainsResult;
        }

        if (ppChains == nullptr)
        {
            return E_INVALIDARG;
        }

        chainEnum.Prepare(chains);
        *ppChains = &chainEnum;
        chainEnum.AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetActiveChain(ICorDebugChain ** /*ppChain*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetActiveFrame(ICorDebugFrame **ppFrame) override
    {
        if (FAILED(getActiveFrameResult))
        {
            return getActiveFrameResult;
        }

        if (ppFrame == nullptr)
        {
            return E_INVALIDARG;
        }

        // A thread without an active frame reports a null frame, like a thread that runs native code.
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

    // ICorDebugThread4

    // Like the managed debugging API, the call returns S_OK for an unhandled exception that completed the first
    // pass of the exception handling and S_FALSE for any other state of the thread.
    HRESULT STDMETHODCALLTYPE HasUnhandledException() override
    {
        return hasUnhandledExceptionResult;
    }

    HRESULT STDMETHODCALLTYPE GetBlockingObjects(ICorDebugBlockingObjectEnum ** /*ppBlockingObjectEnum*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCurrentCustomDebuggerNotification(ICorDebugValue ** /*ppNotificationObject*/) override
    {
        return E_NOTIMPL;
    }

    // Whether QueryInterface() reports the ICorDebugThread4 interface of the thread.
    bool supportsThread4{true};

    // The chains of the thread, in the order they are enumerated: the active chain first.
    std::vector<FakeChain *> chains;

    // The active frame of the thread, reported by GetActiveFrame(), and the current exception value of the
    // thread, reported by GetCurrentException().
    ICorDebugFrame *pActiveFrame{nullptr};
    ICorDebugValue *pCurrentException{nullptr};

    // Results of the methods that a test can force to fail. The default result of HasUnhandledException() reports
    // a thread without an exception.
    HRESULT getActiveFrameResult{S_OK};
    HRESULT enumerateChainsResult{S_OK};
    HRESULT getCurrentExceptionResult{S_OK};
    HRESULT hasUnhandledExceptionResult{S_FALSE};

    // The enumerator that EnumerateChains() reports.
    FakeChainEnum chainEnum;

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace FramesTestUtil

#endif // UNITTESTS_DEBUGGER_FRAMES_TEST_UTIL_H
