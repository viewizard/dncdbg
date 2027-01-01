// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_STEPPERS_STEPPER_ASYNC_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_STEPPERS_STEPPER_ASYNC_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the async stepper tests.
//
// The async stepper sets up the stepping of async methods through the managed debugging API: it reads the active
// frame and its IL offset, resolves the await blocks and the last user code IL offset of the method through the
// async info layer, creates the function breakpoints at the yield and resume offsets of an await block, evaluates
// `SetNotificationForWaitCompletion()` and `get_ObjectIdForDebugger()` calls on the async method builder through
// the evaluation layer, and falls back to the simple stepper when the async stepping is not applicable. The doubles
// below serve the debuggee to the async stepper under test, so a test builds the debuggee it needs:
// - FakeThread reports the active frame and the process of the thread;
// - FakeFrame is the IL frame of a method: its function, its instruction pointer and its `this` argument;
// - FakeFunction, FakeModule, FakeClass and FakeCode serve the function of a frame and of a method token, the
//   module of the function (the base address and the metadata import of the module), the class of a type and the
//   IL code with the function breakpoints that the async stepper creates and activates;
// - FakeType, FakeValue and FakeHandleValue serve the type graph of the state machine object and of the async
//   method builder: the `<>t__builder` field value of the state machine, the exact type of a value and the async
//   ID handle of the builder;
// - FakeProcess is the process of the thread, which the async stepper passes to the simple stepper.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the
// member variables of a double are public, so a test sets up the debuggee directly and checks what the async
// stepper requested. The doubles keep the reference count of the object, but they are never destroyed by a release
// of the last reference, so a test can keep using them. The interface methods that the async stepper does not use
// return E_NOTIMPL.
//
// The metadata of the modules is served by MetadataTestUtil::FakeMetaDataImport, so a test describes the state
// machine type, its `<>t__builder` field and the methods of the async method builder directly. The async info layer,
// the simple stepper, the evaluation layer, the evaluation helpers, the evaluation metadata helpers and the threads
// layer are replaced by the doubles of stepper_async_test_stub.cpp, which record the requests in StepperAsyncStub
// and return the results stored there.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "debuginfo/pdb.h"
#include "types/types.h"
#include "utils/utf.h"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <vector>

namespace StepperAsyncTestUtil
{

using DNCDbg::WSTRING;

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL), so the QueryInterface() doubles
// compare the requested interface ID with this value themselves.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// The state of the test doubles of the async stepper tests. The doubles of the async info layer, the simple
// stepper, the evaluation layer, the evaluation helpers and the threads layer record the requests of the async
// stepper here and return the results stored here, so a test sets up the data it needs and checks which layers the
// async stepper called.
struct StepperAsyncStub
{
    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The results of the async info layer. By default the method under test is a normal (not async) method, and
    // the method has no await block after the given IL offset.
    bool isMethodHaveAwaitResult{false};
    bool findNextAwaitInfoResult{false};
    DNCDbg::PDB::AsyncAwaitInfoBlock nextAwaitInfo;
    bool findLastIlOffsetAwaitInfoResult{false};
    uint32_t lastIlOffset{0};

    // The results of the simple stepper.
    HRESULT simpleStepSetupResult{S_OK};
    HRESULT simpleStepDisableAllResult{S_OK};

    // The result of EvalValueHelpers::DereferenceAndUnboxValue() and the values that the helper reports for
    // particular input values. An input value that the map does not have is reported as its own dereferenced value,
    // and a value whose result is a failure is reported with that failure instead of a value.
    HRESULT dereferenceAndUnboxValueResult{S_OK};
    struct DereferenceResult
    {
        ICorDebugValue *pValue{nullptr};
        bool isNull{false};
        HRESULT result{S_OK};
    };
    std::map<ICorDebugValue *, DereferenceResult> dereferencedValues;

    // The result of EvalExec::CallFunction() and the value it reports as the evaluation result, which is reported
    // as nullptr when the caller does not expect a result or the value is not set. The result code is reported even
    // when it is a success code without a result (CORDBG_S_FUNC_EVAL_HAS_NO_RESULT), the same way as the evaluation
    // layer reports a function without a result.
    HRESULT callFunctionResult{S_OK};
    ICorDebugValue *pCallFunctionResultValue{nullptr};

    // The result of EvalExec::CreateBooleanValue() and the value it reports.
    HRESULT createBooleanValueResult{S_OK};
    ICorDebugValue *pBooleanValue{nullptr};

    // The result of EvalMetadataHelpers::FindFunctionInModule() and the function it reports.
    HRESULT findFunctionInModuleResult{S_OK};
    ICorDebugFunction *pModuleFunction{nullptr};

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // A request of the async info layer, which is made for the module address and the method token of the method
    // under test.
    struct MethodRequest
    {
        CORDB_ADDRESS modAddress{0};
        mdMethodDef methodToken{mdMethodDefNil};
    };

    // A request of AsyncInfo::FindNextAwaitInfo(), which also reports the IL offset the search starts from.
    struct FindNextAwaitInfoRequest
    {
        CORDB_ADDRESS modAddress{0};
        mdMethodDef methodToken{mdMethodDefNil};
        uint32_t ipOffset{0};
    };

    // The requests of the async info layer, in call order.
    std::vector<MethodRequest> isMethodHaveAwaitRequests;
    std::vector<FindNextAwaitInfoRequest> findNextAwaitInfoRequests;
    std::vector<MethodRequest> findLastIlOffsetAwaitInfoRequests;

    // A request of SimpleStepper::SetupStep().
    struct SimpleStepSetupCall
    {
        ICorDebugThread *pThread{nullptr};
        DNCDbg::StepType stepType{DNCDbg::StepType::StepOver};
    };

    // The requests of the simple stepper, in call order.
    std::vector<SimpleStepSetupCall> simpleStepSetupCalls;
    std::vector<ICorDebugProcess *> simpleStepDisableAllCalls;

    // The values passed to EvalValueHelpers::DereferenceAndUnboxValue(), in call order.
    std::vector<ICorDebugValue *> dereferenceAndUnboxValueRequests;

    // A request of EvalExec::CallFunction(), with a copy of the argument values of the call.
    struct CallFunctionCall
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugFunction *pFunction{nullptr};
        ICorDebugType *pArgType{nullptr};
        DNCDbg::FormatSpecifier specifier{DNCDbg::FormatSpecifier::None};
        std::vector<ICorDebugValue *> args;
    };

    // The requests of EvalExec::CallFunction(), in call order.
    std::vector<CallFunctionCall> callFunctionCalls;

    // A request of EvalExec::CreateBooleanValue().
    struct CreateBooleanValueCall
    {
        ICorDebugThread *pThread{nullptr};
        bool setToTrue{false};
    };

    // The requests of EvalExec::CreateBooleanValue(), in call order.
    std::vector<CreateBooleanValueCall> createBooleanValueCalls;

    // A request of EvalMetadataHelpers::FindFunctionInModule().
    struct FindFunctionInModuleRequest
    {
        ICorDebugThread *pThread{nullptr};
        std::string moduleFileName;
        WSTRING typeName;
        WSTRING methodName;
    };

    // The requests of EvalMetadataHelpers::FindFunctionInModule(), in call order.
    std::vector<FindFunctionInModuleRequest> findFunctionInModuleRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the async stepper calls the
// layers below it through their free functions.
StepperAsyncStub &GetStub();

// Type of a fake debuggee. The async stepper resolves the class and the metadata token of the state machine type
// and of the async method builder type, so the type reports its element type and its class.
class FakeType final : public ICorDebugType
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugType)
        {
            *ppvObject = static_cast<ICorDebugType *>(this);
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

    // ICorDebugType

    HRESULT STDMETHODCALLTYPE GetType(CorElementType *pType) override
    {
        if (FAILED(getTypeResult))
        {
            return getTypeResult;
        }

        if (pType == nullptr)
        {
            return E_INVALIDARG;
        }

        *pType = elemType;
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

    HRESULT STDMETHODCALLTYPE EnumerateTypeParameters(ICorDebugTypeEnum ** /*ppTyParEnum*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFirstTypeParameter(ICorDebugType ** /*value*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetBase(ICorDebugType ** /*pBase*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetStaticFieldValue(mdFieldDef /*fieldDef*/, ICorDebugFrame * /*pFrame*/,
                                                  ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetRank(ULONG32 * /*pnRank*/) override
    {
        return E_NOTIMPL;
    }

    // The element type of the type, reported by GetType().
    CorElementType elemType{ELEMENT_TYPE_CLASS};

    // The class of the type, reported by GetClass().
    ICorDebugClass *pClass{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getTypeResult{S_OK};
    HRESULT getClassResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Class of a fake module. The async stepper reads the module and the metadata token of the class that declares the
// state machine type, the async method builder type and the async ID property getter of the builder.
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

    // The module of the class, reported by GetModule().
    ICorDebugModule *pModule{nullptr};

    // The type definition token of the class, reported by GetToken().
    mdTypeDef token{mdTypeDefNil};

    // Results of the methods that a test can force to fail.
    HRESULT getModuleResult{S_OK};
    HRESULT getTokenResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function breakpoint of a fake debuggee. The async stepper creates the breakpoint at the yield offset and the
// breakpoint at the resume offset of an await block, activates and deactivates them, so the double records the
// activation requests and the state of the breakpoint.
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

        if (riid == unknownIid || riid == IID_ICorDebugFunctionBreakpoint)
        {
            *ppvObject = static_cast<ICorDebugFunctionBreakpoint *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugBreakpoint)
        {
            *ppvObject = static_cast<ICorDebugBreakpoint *>(this);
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

    // Like the managed debugging API, a failed request leaves the state of the breakpoint unchanged.
    HRESULT STDMETHODCALLTYPE Activate(BOOL bActive) override
    {
        activateRequests.push_back(bActive);

        if (FAILED(activateResult))
        {
            return activateResult;
        }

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

    HRESULT STDMETHODCALLTYPE GetFunction(ICorDebugFunction ** /*ppFunction*/) override
    {
        return E_NOTIMPL;
    }

    // GetOffset() reports the IL offset at which the code object created the breakpoint.
    HRESULT STDMETHODCALLTYPE GetOffset(ULONG32 *pnOffset) override
    {
        if (pnOffset == nullptr)
        {
            return E_INVALIDARG;
        }

        *pnOffset = ilOffset;
        return S_OK;
    }

    // The IL offset of the breakpoint, reported by GetOffset().
    uint32_t ilOffset{0};

    // Whether the breakpoint is active, reported by IsActive() and changed by Activate().
    bool isActive{false};

    // Result of Activate() that a test can force to fail.
    HRESULT activateResult{S_OK};

    // The flags of the Activate() calls, in call order.
    std::vector<BOOL> activateRequests;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// IL code of a fake function. The code creates the function breakpoints that the async stepper asks for, so the
// double keeps every breakpoint it created and reports the requested IL offsets, the same way as the managed
// debugging API keeps the breakpoints of a code object.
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

    HRESULT STDMETHODCALLTYPE GetAddress(CORDB_ADDRESS * /*pStart*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 * /*pcBytes*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ULONG32 offset, ICorDebugFunctionBreakpoint **ppBreakpoint) override
    {
        createBreakpointOffsets.push_back(offset);

        if (ppBreakpoint == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppBreakpoint = nullptr;
        if (FAILED(createBreakpointResult))
        {
            return createBreakpointResult;
        }

        breakpoints.emplace_back();
        FakeFunctionBreakpoint &breakpoint = breakpoints.back();
        breakpoint.ilOffset = offset;
        breakpoint.activateResult = activateBreakpointResult;

        *ppBreakpoint = &breakpoint;
        breakpoint.AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCode(ULONG32 /*startOffset*/, ULONG32 /*endOffset*/, ULONG32 /*cBufferAlloc*/,
                                      BYTE * /*buffer*/, ULONG32 * /*pcBufferSize*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetVersionNumber(ULONG32 * /*nVersion*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetILToNativeMapping(ULONG32 /*cMap*/, ULONG32 * /*pcMap*/,
                                                   COR_DEBUG_IL_TO_NATIVE_MAP * /*map*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetEnCRemapSequencePoints(ULONG32 /*cMap*/, ULONG32 * /*pcMap*/,
                                                        ULONG32 * /*offsets*/) override
    {
        return E_NOTIMPL;
    }

    // The breakpoints that the code created, in creation order. The code owns the breakpoints, so a test keeps
    // inspecting them after the async stepper releases its own references.
    std::deque<FakeFunctionBreakpoint> breakpoints;

    // The IL offsets passed to CreateBreakpoint(), in call order.
    std::vector<uint32_t> createBreakpointOffsets;

    // Results of CreateBreakpoint() and of the activation of the created breakpoints that a test can force to fail.
    HRESULT createBreakpointResult{S_OK};
    HRESULT activateBreakpointResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function (method) of a fake module. The function serves the module, the method token and the IL code of the
// method, which the async stepper uses to create the yield and resume breakpoints of an await block and to resolve
// the async method builder of the method.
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

    HRESULT STDMETHODCALLTYPE GetClass(ICorDebugClass ** /*ppClass*/) override
    {
        return E_NOTIMPL;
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

    HRESULT STDMETHODCALLTYPE GetILCode(ICorDebugCode **ppCode) override
    {
        if (FAILED(getILCodeResult))
        {
            return getILCodeResult;
        }

        if (ppCode == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pILCode == nullptr)
        {
            return E_FAIL;
        }

        *ppCode = pILCode;
        pILCode->AddRef();
        return S_OK;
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

    // The IL code of the function, reported by GetILCode().
    ICorDebugCode *pILCode{nullptr};

    // The method token of the function, reported by GetToken().
    mdMethodDef token{mdMethodDefNil};

    // Results of the methods that a test can force to fail.
    HRESULT getModuleResult{S_OK};
    HRESULT getTokenResult{S_OK};
    HRESULT getILCodeResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Module of a fake debuggee. The module reports the base address and the metadata import of the module and serves
// the functions of the methods that the tests added, which the async stepper resolves by the method token.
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

    // Like the managed debugging API, the module serves the functions of the methods that it has.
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

    // The async stepper reads the metadata import interface of the module only, so a module without a metadata
    // import has no metadata to serve.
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

// Value of a fake debuggee. The async stepper reads the exact type of the state machine object and of the async
// method builder, reads the `<>t__builder` field of the state machine object and compares the addresses of the async
// IDs of the two await block breakpoints, so the value reports the exact type, the object fields and the address of
// the value. The `supports*` flags select the interfaces that QueryInterface() reports as supported, so a test
// builds the value kind it needs: a state machine object value (ICorDebugObjectValue) and a value with an exact
// type (ICorDebugValue2).
class FakeValue final : public ICorDebugObjectValue, public ICorDebugValue2
{
  public:

    // Returns the ICorDebugValue interface of the object. The double implements ICorDebugObjectValue, which derives
    // from ICorDebugValue, so the pointer is taken through the object value interface.
    [[nodiscard]] ICorDebugValue *AsValue() noexcept
    {
        return static_cast<ICorDebugValue *>(static_cast<ICorDebugObjectValue *>(this));
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugValue)
        {
            *ppvObject = AsValue();
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugObjectValue && supportsObjectValue)
        {
            *ppvObject = static_cast<ICorDebugObjectValue *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugValue2 && supportsValue2)
        {
            *ppvObject = static_cast<ICorDebugValue2 *>(this);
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

    HRESULT STDMETHODCALLTYPE GetAddress(CORDB_ADDRESS *pAddress) override
    {
        if (FAILED(getAddressResult))
        {
            return getAddressResult;
        }

        if (pAddress == nullptr)
        {
            return E_INVALIDARG;
        }

        *pAddress = address;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ICorDebugValueBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugObjectValue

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

    // Like the managed debugging API, the double serves the field value of the object that the test configured and
    // records the class and the field definition token that the caller requested.
    HRESULT STDMETHODCALLTYPE GetFieldValue(ICorDebugClass *pObjectClass, mdFieldDef fieldDef,
                                            ICorDebugValue **ppValue) override
    {
        getFieldValueRequests.push_back(FieldValueRequest{pObjectClass, fieldDef});

        if (FAILED(getFieldValueResult))
        {
            return getFieldValueResult;
        }

        if (ppValue == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pFieldValue == nullptr)
        {
            *ppValue = nullptr;
            return E_FAIL;
        }

        *ppValue = pFieldValue;
        pFieldValue->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetVirtualMethod(mdMemberRef /*memberRef*/, ICorDebugFunction ** /*ppFunction*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetContext(ICorDebugContext ** /*ppContext*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsValueClass(BOOL * /*pbIsValueClass*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetManagedCopy(IUnknown ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetFromManagedCopy(IUnknown * /*pObject*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugValue2

    HRESULT STDMETHODCALLTYPE GetExactType(ICorDebugType **ppType) override
    {
        if (FAILED(getExactTypeResult))
        {
            return getExactTypeResult;
        }

        if (ppType == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pExactType == nullptr)
        {
            return E_FAIL;
        }

        *ppType = pExactType;
        pExactType->AddRef();
        return S_OK;
    }

    // A request of GetFieldValue(): the class and the field definition token of the requested field.
    struct FieldValueRequest
    {
        ICorDebugClass *pClass{nullptr};
        mdFieldDef fieldDef{mdFieldDefNil};
    };

    // The exact type of the value, reported by GetExactType().
    ICorDebugType *pExactType{nullptr};

    // The class of the object value, reported by GetClass().
    ICorDebugClass *pClass{nullptr};

    // The field value of the object, reported by GetFieldValue(), or nullptr for an object without the field value.
    ICorDebugValue *pFieldValue{nullptr};

    // The address of the value, reported by GetAddress().
    CORDB_ADDRESS address{0};

    // Whether QueryInterface() reports the object value and the value with an exact type interfaces.
    bool supportsObjectValue{true};
    bool supportsValue2{true};

    // Results of the methods that a test can force to fail.
    HRESULT getAddressResult{S_OK};
    HRESULT getClassResult{S_OK};
    HRESULT getFieldValueResult{S_OK};
    HRESULT getExactTypeResult{S_OK};

    // The requests of GetFieldValue(), in call order.
    std::vector<FieldValueRequest> getFieldValueRequests;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Handle value of a fake debuggee. The async stepper asks for the handle of the async ID value that the property
// getter of the builder returns, keeps the handle as the async ID of the await block and dereferences the handle at
// the resume offset of the await block, so the double reports the handle type and the value of the handle.
class FakeHandleValue final : public ICorDebugHandleValue
{
  public:

    // Returns the ICorDebugValue interface of the object. The double implements ICorDebugHandleValue, which derives
    // from ICorDebugValue, so the pointer is taken through the handle value interface.
    [[nodiscard]] ICorDebugValue *AsValue() noexcept
    {
        return static_cast<ICorDebugValue *>(static_cast<ICorDebugHandleValue *>(this));
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugValue)
        {
            *ppvObject = AsValue();
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugHandleValue)
        {
            *ppvObject = static_cast<ICorDebugHandleValue *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugReferenceValue)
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

    // ICorDebugReferenceValue

    HRESULT STDMETHODCALLTYPE IsNull(BOOL * /*pbNull*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetValue(CORDB_ADDRESS * /*pValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetValue(CORDB_ADDRESS /*value*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Dereference(ICorDebugValue **ppValue) override
    {
        if (FAILED(dereferenceResult))
        {
            return dereferenceResult;
        }

        if (ppValue == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pDereferencedValue == nullptr)
        {
            *ppValue = nullptr;
            return E_FAIL;
        }

        *ppValue = pDereferencedValue;
        pDereferencedValue->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DereferenceStrong(ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugHandleValue

    HRESULT STDMETHODCALLTYPE GetHandleType(CorDebugHandleType *pType) override
    {
        if (FAILED(getHandleTypeResult))
        {
            return getHandleTypeResult;
        }

        if (pType == nullptr)
        {
            return E_INVALIDARG;
        }

        *pType = handleType;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Dispose() override
    {
        return E_NOTIMPL;
    }

    // The kind of the handle, reported by GetHandleType().
    CorDebugHandleType handleType{CorDebugHandleType::HANDLE_PINNED};

    // The value of the handle, reported by Dereference(), or nullptr for a handle without a value.
    ICorDebugValue *pDereferencedValue{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getHandleTypeResult{S_OK};
    HRESULT dereferenceResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Frame of a fake debuggee. The async stepper reads the function and the method token of the active frame, the IL
// offset of the frame and the `this` argument of an instance method, so the frame reports them and records the
// requested argument indexes.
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
        ++getIPCalls;

        if (FAILED(getIPResult))
        {
            return getIPResult;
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

    // The async stepper reads the `this` argument of an instance method, so the double serves the argument value
    // that the test configured. An argument without a value is reported as a null value.
    HRESULT STDMETHODCALLTYPE GetArgument(DWORD dwIndex, ICorDebugValue **ppValue) override
    {
        getArgumentIndexes.push_back(dwIndex);

        if (FAILED(getArgumentResult))
        {
            return getArgumentResult;
        }

        if (ppValue == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppValue = nullptr;
        if (pArgument == nullptr)
        {
            return S_OK;
        }

        *ppValue = pArgument;
        pArgument->AddRef();
        return S_OK;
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

    // The method token of the function of the frame, reported by GetFunctionToken().
    mdMethodDef functionToken{mdMethodDefNil};

    // The `this` argument of the frame, reported by GetArgument(), or nullptr for a frame without the argument value.
    ICorDebugValue *pArgument{nullptr};

    // The IL offset of the instruction pointer of the frame and the mapping result of the instruction pointer, which
    // GetIP() reports.
    uint32_t ipOffset{0};
    CorDebugMappingResult mappingResult{MAPPING_EXACT};

    // Whether QueryInterface() reports the IL frame interface of the frame.
    bool supportsILFrame{true};

    // Results of the methods that a test can force to fail.
    HRESULT getFunctionResult{S_OK};
    HRESULT getFunctionTokenResult{S_OK};
    HRESULT getIPResult{S_OK};
    HRESULT getArgumentResult{S_OK};

    // The argument indexes passed to GetArgument(), in call order.
    std::vector<DWORD> getArgumentIndexes;

    // The number of GetIP() calls.
    size_t getIPCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of a fake debuggee. The async stepper reads the active frame of the thread, compares the thread ID with the
// thread of the async step and passes the process of the thread to the simple stepper, so the thread reports them
// and records the requests.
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

    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess **ppProcess) override
    {
        ++getProcessCalls;

        if (FAILED(getProcessResult))
        {
            return getProcessResult;
        }

        if (ppProcess == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pProcess == nullptr)
        {
            return E_FAIL;
        }

        *ppProcess = pProcess;
        pProcess->AddRef();
        return S_OK;
    }

    // Like the managed debugging API, a failed request leaves the output of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetID(DWORD *pdwThreadId) override
    {
        ++getIdCalls;

        if (FAILED(getIdResult))
        {
            return getIdResult;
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

    // Like the managed debugging API, a thread without an active frame reports a null frame.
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

        if (pActiveFrame == nullptr)
        {
            return S_OK;
        }

        *ppFrame = pActiveFrame;
        pActiveFrame->AddRef();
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

    // The active frame of the thread, reported by GetActiveFrame(), or nullptr for a thread without an active frame.
    ICorDebugFrame *pActiveFrame{nullptr};

    // The process of the thread, reported by GetProcess().
    ICorDebugProcess *pProcess{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getProcessResult{S_OK};
    HRESULT getIdResult{S_OK};
    HRESULT getActiveFrameResult{S_OK};

    // The number of GetProcess(), GetID() and GetActiveFrame() calls.
    size_t getProcessCalls{0};
    size_t getIdCalls{0};
    size_t getActiveFrameCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Process of a fake debuggee. The async stepper passes the process of the thread to the simple stepper only, so the
// process of the tests serves no method of the managed debugging API.
class FakeProcess final : public ICorDebugProcess
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugProcess)
        {
            *ppvObject = static_cast<ICorDebugProcess *>(this);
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

    // ICorDebugController

    HRESULT STDMETHODCALLTYPE Stop(DWORD /*dwTimeoutIgnored*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Continue(BOOL /*fIsOutOfBand*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsRunning(BOOL * /*pbRunning*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE HasQueuedCallbacks(ICorDebugThread * /*pThread*/, BOOL * /*pbQueued*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateThreads(ICorDebugThreadEnum ** /*ppThreads*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetAllThreadsDebugState(CorDebugThreadState /*state*/,
                                                      ICorDebugThread * /*pExceptThisThread*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Detach() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Terminate(UINT /*exitCode*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CanCommitChanges(ULONG /*cSnapshots*/, ICorDebugEditAndContinueSnapshot ** /*pSnapshots*/,
                                               ICorDebugErrorInfoEnum ** /*pError*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CommitChanges(ULONG /*cSnapshots*/, ICorDebugEditAndContinueSnapshot ** /*pSnapshots*/,
                                            ICorDebugErrorInfoEnum ** /*pError*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugProcess

    HRESULT STDMETHODCALLTYPE GetID(DWORD * /*pdwProcessId*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetHandle(HPROCESS * /*phProcessHandle*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetThread(DWORD /*dwThreadId*/, ICorDebugThread ** /*ppThread*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateObjects(ICorDebugObjectEnum ** /*ppObjects*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsTransitionStub(CORDB_ADDRESS /*address*/, BOOL * /*pbTransitionStub*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsOSSuspended(DWORD /*threadID*/, BOOL * /*pbSuspended*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetThreadContext(DWORD /*threadID*/, ULONG32 /*contextSize*/, BYTE * /*context*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetThreadContext(DWORD /*threadID*/, ULONG32 /*contextSize*/, BYTE * /*context*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ReadMemory(CORDB_ADDRESS /*address*/, DWORD /*size*/, BYTE * /*buffer*/,
                                         SIZE_T * /*read*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE WriteMemory(CORDB_ADDRESS /*address*/, DWORD /*size*/, BYTE * /*buffer*/,
                                          SIZE_T * /*written*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ClearCurrentException(DWORD /*threadID*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnableLogMessages(BOOL /*fOnOff*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ModifyLogSwitch(WCHAR * /*pLogSwitchName*/, LONG /*lLevel*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumerateAppDomains(ICorDebugAppDomainEnum ** /*ppAppDomains*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ThreadForFiberCookie(DWORD /*fiberCookie*/, ICorDebugThread ** /*ppThread*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetHelperThreadID(DWORD * /*pThreadID*/) override
    {
        return E_NOTIMPL;
    }

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace StepperAsyncTestUtil

#endif // UNIT_TESTS_DEBUGGER_STEPPERS_STEPPER_ASYNC_TEST_UTIL_H
