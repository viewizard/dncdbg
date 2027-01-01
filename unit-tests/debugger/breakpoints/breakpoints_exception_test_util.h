// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINTS_EXCEPTION_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINTS_EXCEPTION_TEST_UTIL_H

// Test doubles and helpers of the exception breakpoints tests
// (src/debugger/breakpoints/breakpoints_exception.cpp).
//
// The exception breakpoints layer keeps the exception breakpoints provided by the protocol, decides whether an
// exception callback of the managed debugging API reports a stop event, and builds the details of the exception that
// the debuggee stopped at. For that, the layer reads the display type name of the exception object, walks the members
// of the exception object, prints the string members, and resolves the ExceptionDispatchInfo.Throw() method of the
// runtime. The doubles of this file serve that data to the layer under test:
// - FakeThread reports the thread ID, the current exception object and the active frame of the thread;
// - FakeFrame, FakeFunction and FakeModule report the method that the active frame executes, which the layer
//   compares with ExceptionDispatchInfo.Throw() of the runtime;
// - FakeValue is the exception object of a thread or a member of an exception object: its element type, its null
//   state as a reference value, and the interface kinds that QueryInterface() reports as supported;
// - ExceptionStub holds the requests of the layer under test to the layers that it calls and the results that the
//   doubles of those layers report (see breakpoints_exception_test_stub.cpp).
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the member
// variables of a double are public, so a test sets up the debuggee directly and checks what the exception breakpoints
// layer requested. The doubles keep the reference count of the object, but a release of the last reference never
// destroys the object, so a test keeps using the objects it created. The interface methods that the exception
// breakpoints layer does not use return E_NOTIMPL.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/types.h"
#include "utils/utf.h"
#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace BreakpointsExceptionTestUtil
{

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::WSTRING;

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL), so the QueryInterface() doubles
// compare the requested interface ID with this value themselves.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// Value of a fake debuggee: the exception object of a thread or a member of an exception object. The exception
// breakpoints layer reads the element type of the string members, reads the null state of the members that it treats
// as references, and asks for the interfaces that the value supports, so the `support*` flags select the interfaces
// that QueryInterface() reports. The value implements ICorDebugReferenceValue, which derives from ICorDebugValue, so
// the value is its own value interface as well, and a value that does not support ICorDebugReferenceValue is not a
// reference.
class FakeValue final : public ICorDebugReferenceValue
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

        if (riid == IID_ICorDebugReferenceValue && supportReferenceValue)
        {
            *ppvObject = static_cast<ICorDebugReferenceValue *>(this);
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

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetType(CorElementType *pType) override
    {
        ++getTypeCalls;

        if (pType == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getTypeResult))
        {
            return getTypeResult;
        }

        *pType = elemType;
        return S_OK;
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

    // ICorDebugReferenceValue

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE IsNull(BOOL *pbNull) override
    {
        ++isNullCalls;

        if (pbNull == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(isNullResult))
        {
            return isNullResult;
        }

        *pbNull = isNull ? TRUE : FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetValue(CORDB_ADDRESS * /*pValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetValue(CORDB_ADDRESS /*value*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Dereference(ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE DereferenceStrong(ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    // The element type of the value, reported by GetType(). The string members of an exception object are strings,
    // and a member of another type is not a string.
    CorElementType elemType{ELEMENT_TYPE_STRING};

    // Whether IsNull() reports the value as a null reference.
    bool isNull{false};

    // Whether QueryInterface() reports ICorDebugReferenceValue as a supported interface, i.e. whether the value is a
    // reference.
    bool supportReferenceValue{true};

    // Results of the methods that a test can force to fail.
    HRESULT getTypeResult{S_OK};
    HRESULT isNullResult{S_OK};

    // The numbers of the GetType() and IsNull() calls.
    size_t getTypeCalls{0};
    size_t isNullCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Module of a fake debuggee. The exception breakpoints layer resolves the module of the active frame to compare the
// method that the frame executes with ExceptionDispatchInfo.Throw() of the runtime, which the layer identifies by the
// base address of the module and by the token of the method.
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
        if (pAddress == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getBaseAddressResult))
        {
            return getBaseAddressResult;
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

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function (method) of a fake module. The function serves the module of the method and the method token, which
// identify the method that the active frame of a thread executes.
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
        if (ppModule == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getModuleResult))
        {
            return getModuleResult;
        }

        if (pModule == nullptr)
        {
            *ppModule = nullptr;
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

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetToken(mdMethodDef *pMethodDef) override
    {
        if (pMethodDef == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getTokenResult))
        {
            return getTokenResult;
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

// Frame of a fake debuggee. The exception breakpoints layer reads the function of the active frame of a thread to
// detect the internal rethrow of an async state machine, so the frame serves the method that the thread executes.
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

    // Like the managed debugging API, a failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetFunction(ICorDebugFunction **ppFunction) override
    {
        if (ppFunction == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getFunctionResult))
        {
            return getFunctionResult;
        }

        *ppFunction = pFunction;
        if (pFunction != nullptr)
        {
            pFunction->AddRef();
        }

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

    // The function that the frame executes, reported by GetFunction(), or nullptr when the frame has no function.
    FakeFunction *pFunction{nullptr};

    // Result of GetFunction() that a test can force to fail.
    HRESULT getFunctionResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of a fake debuggee. The thread reports the thread ID that a test configured, the current exception object of
// the exception callbacks and the active frame that the layer reads the executed method from, and records the
// requests, so a test checks when the layer asks the thread for its exception object.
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
        ++getIdCalls;

        if (pdwThreadId == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getIdResult))
        {
            return getIdResult;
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

    // Like the managed debugging API, a thread without an exception in progress reports a null exception object. A
    // failed request leaves the output argument of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetCurrentException(ICorDebugValue **ppExceptionObject) override
    {
        ++getCurrentExceptionCalls;

        if (ppExceptionObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getCurrentExceptionResult))
        {
            return getCurrentExceptionResult;
        }

        *ppExceptionObject = pExceptionObject;
        if (pExceptionObject != nullptr)
        {
            pExceptionObject->AddRef();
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
        if (ppFrame == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getActiveFrameResult))
        {
            return getActiveFrameResult;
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

    // The thread ID reported by GetID().
    DWORD threadId{0};

    // The current exception object reported by GetCurrentException(), or nullptr when the thread has no exception in
    // progress.
    ICorDebugValue *pExceptionObject{nullptr};

    // The active frame of the thread, reported by GetActiveFrame(), or nullptr when the thread has no active frame.
    ICorDebugFrame *pActiveFrame{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getIdResult{S_OK};
    HRESULT getCurrentExceptionResult{S_OK};
    HRESULT getActiveFrameResult{S_OK};

    // The numbers of the GetID() and GetCurrentException() calls.
    size_t getIdCalls{0};
    size_t getCurrentExceptionCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// -----------------------------------------------------------------------------
// Layer doubles
// -----------------------------------------------------------------------------

// The state of the doubles of the layers that the exception breakpoints layer calls: the metadata helpers that
// resolve the display type name of an exception object, the walkers that offer the members of an exception object, the
// evaluation helpers that dereference the string members and that resolve ExceptionDispatchInfo.Throw() of the
// runtime, and the value printer that prints the text of a string member. The doubles record the requests of the
// layer under test and return the results stored here, so a test sets up the exception object and checks which
// members the layer read. The stub is reset before and after every test.
struct ExceptionStub
{
    // A member of an exception object that WalkMembers() offers to the layer under test.
    struct Member
    {
        // The name of the member.
        std::string name;
        // The value of the member that the callback of the walk reports, or nullptr when the member has no value.
        ICorDebugValue *pValue{nullptr};
        // The result of the callback of the walk that reads the value of the member.
        HRESULT getValueResult{S_OK};
    };

    // A request of WalkMembers().
    struct WalkMembersCall
    {
        ICorDebugValue *pValue{nullptr};
        ICorDebugThread *pThread{nullptr};
        FrameLevel frameLevel;
        bool provideSetterData{false};
        FormatSpecifier specifier{FormatSpecifier::None};
        // The names of the members that the walk offered to the callback, in call order.
        std::vector<std::string> offeredNames;
    };

    // A request of FindFunctionInModule().
    struct FindFunctionRequest
    {
        ICorDebugThread *pThread{nullptr};
        std::string moduleFileName;
        WSTRING typeName;
        WSTRING methodName;
    };

    // A request of PrintValue().
    struct PrintValueCall
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugValue *pValue{nullptr};
        FormatSpecifier specifier{FormatSpecifier::None};
    };

    // The members of every exception object, keyed by the exception object, which WalkMembers() offers.
    std::map<ICorDebugValue *, std::vector<Member>> members;
    // The requests of WalkMembers(), in call order.
    std::vector<WalkMembersCall> walkMembersCalls;
    // The result of WalkMembers() that a test can force to fail.
    HRESULT walkMembersResult{S_OK};

    // The display type names of the values, keyed by the value, which GetFQDisplayTypeName() reports. A value without
    // an entry cannot be resolved, the way the real helper fails for a value whose type has no metadata.
    std::map<ICorDebugValue *, std::string> displayTypeNames;
    // The requests of GetFQDisplayTypeName(), in call order.
    std::vector<ICorDebugValue *> displayTypeNameRequests;
    // The result of GetFQDisplayTypeName() that a test can force to fail.
    HRESULT getFQDisplayTypeNameResult{S_OK};

    // The value that DereferenceAndUnboxValue() reports for the dereferenced strings. When the test leaves it null,
    // a value is reported as its own dereferenced and unboxed value.
    ICorDebugValue *pDereferencedValue{nullptr};
    // The requests of DereferenceAndUnboxValue(), in call order.
    std::vector<ICorDebugValue *> dereferenceRequests;
    // The result of DereferenceAndUnboxValue() that a test can force to fail.
    HRESULT dereferenceResult{S_OK};

    // The function that FindFunctionInModule() reports: the ExceptionDispatchInfo.Throw() method of the runtime, or
    // nullptr when the runtime method cannot be resolved.
    ICorDebugFunction *pExceptionDispatchInfoThrowFunction{nullptr};
    // The requests of FindFunctionInModule(), in call order.
    std::vector<FindFunctionRequest> findFunctionRequests;
    // The result of FindFunctionInModule() that a test can force to fail.
    HRESULT findFunctionResult{S_OK};

    // The text of the printed values, keyed by the value, which PrintValue() reports. A value without an entry cannot
    // be printed, the way the real value printer fails for a value that it cannot format.
    std::map<ICorDebugValue *, std::string> printedValues;
    // The requests of PrintValue(), in call order.
    std::vector<PrintValueCall> printValueCalls;
    // The result of PrintValue() that a test can force to fail.
    HRESULT printValueResult{S_OK};
};

// Returns the state of the doubles of the layers that the exception breakpoints layer calls.
ExceptionStub &GetStub();

} // namespace BreakpointsExceptionTestUtil

#endif // UNIT_TESTS_DEBUGGER_BREAKPOINTS_BREAKPOINTS_EXCEPTION_TEST_UTIL_H
