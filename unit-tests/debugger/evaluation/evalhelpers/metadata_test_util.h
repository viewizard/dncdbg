// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_METADATA_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_METADATA_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the eval metadata helper tests
// (src/debugger/evaluation/evalhelpers/metadata.cpp).
//
// The eval metadata helpers resolve the types, the display names and the methods of the code that the debugger
// evaluates: they resolve the type of the frame and of its method, follow the generated fields of the compiler
// generated classes to the user code, look up the types by their identifier paths in the metadata of the modules,
// and build the display names of the resolved types and methods. The helpers call the layers below them - the
// frames layer, the modules layer, the walkers, the evaluation value helpers and the debug info layer - and read
// the metadata and the managed debugging API of the debuggee.
//
// The doubles below serve the debuggee, and the doubles of metadata_test_stub.cpp replace the layers below the
// helpers: they record the requests of the helpers in EvalMetadataHelpersStub and return the results stored there,
// so a test configures the results it needs and checks which layers the helpers called, with which arguments and in
// which order. The metadata layer (the metadata import API, the managed debugging API of the types, the values, the
// methods and the modules) is served by the doubles of unit-tests/metadata/metadata_test_util.h and
// unit-tests/metadata/helpers_test_util.h, which the helpers tests of the metadata layer share.
//
// FakeFrame is the IL frame of the fake debuggee: the eval metadata helpers read the function of the frame, the
// arguments of the method and the generic type arguments of the frame, and the metadata layer reads the generic
// argument names of the frame through the IL frame 2 interface.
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

#include "types/types.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace EvalMetadataHelpersTestUtil
{

// The state of the test doubles of the eval metadata helper tests. The doubles of the layers below the helpers
// record the requests of the helpers here and return the results stored here, so a test configures the results it
// needs and checks which layers the helpers called, with which arguments and in which order.
struct EvalMetadataHelpersStub
{
    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The frame that the frames layer reports for the frame level of a thread. A request without a configured frame
    // succeeds with a null frame, which the helpers treat as a failed lookup.
    HRESULT getFrameAtResult{S_OK};
    ICorDebugFrame *pFoundFrame{nullptr};

    // The modules that the modules layer offers to the callback of ForEachModule(), in the order of the list. A
    // failed result fails the walk before the first module is offered.
    HRESULT forEachModuleResult{S_OK};
    std::vector<ICorDebugModule *> modules;

    // The module that the modules layer reports for a module file name, or nullptr for a module that the stub does
    // not have.
    HRESULT getModuleWithNameResult{S_OK};
    ICorDebugModule *pModuleWithName{nullptr};

    // A generated class field that the walkers report to the callback: the name of the field and its value. A field
    // without a value reports a failed getValue callback, the same way as a field whose value cannot be read.
    struct GeneratedClassField
    {
        std::string name;
        ICorDebugValue *pValue{nullptr};
    };

    // The fields that the walkers report to the callback of WalkGeneratedClassFields(), in the order of the list.
    HRESULT walkGeneratedClassFieldsResult{S_OK};
    std::vector<GeneratedClassField> generatedClassFields;

    // The value and the null reference flag that the evaluation value helpers report for a dereferenced value. A
    // value without a configured output value fails the dereference, unless the null reference flag is set.
    HRESULT dereferenceResult{S_OK};
    ICorDebugValue *pDereferencedValue{nullptr};
    BOOL dereferencedIsNull{FALSE};

    // The kickoff method that the debug info layer reports for a MoveNext method of an async state machine. The
    // lookup fails when the result is a failure or when no kickoff method token is configured, the same way as the
    // real layer fails when the state machine data of the method does not name a kickoff method.
    HRESULT debugInfoKickoffResult{S_OK};
    mdMethodDef debugInfoKickoffToken{mdMethodDefNil};

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // A request of the frames layer: the thread and the frame level of the frame.
    struct GetFrameAtRequest
    {
        ICorDebugThread *pThread{nullptr};
        DNCDbg::FrameLevel level;
    };

    // The requests of the frames layer, in call order.
    std::vector<GetFrameAtRequest> getFrameAtRequests;

    // A walk of the modules of the thread: the number of the modules that the callback was offered.
    struct ForEachModuleRequest
    {
        ICorDebugThread *pThread{nullptr};
        size_t callbackCalls{0};
    };

    // The walks of the modules layer, in call order.
    std::vector<ForEachModuleRequest> forEachModuleRequests;

    // A request of the modules layer: the thread and the file name of the module.
    struct GetModuleWithNameRequest
    {
        ICorDebugThread *pThread{nullptr};
        std::string moduleFileName;
    };

    // The requests of the modules layer, in call order.
    std::vector<GetModuleWithNameRequest> getModuleWithNameRequests;

    // A walk of the generated class fields: the value whose fields the walker walks, the IL offset and the method of
    // the walk, the module and the number of the names that the used names set held at entry.
    struct WalkGeneratedClassFieldsRequest
    {
        IMetaDataImport *pMDImport{nullptr};
        ICorDebugValue *pInputValue{nullptr};
        uint32_t currentIlOffset{0};
        mdMethodDef methodDef{mdMethodDefNil};
        ICorDebugModule *pModule{nullptr};
        size_t usedNamesCount{0};
    };

    // The walks of the generated class fields, in call order.
    std::vector<WalkGeneratedClassFieldsRequest> walkGeneratedClassFieldsRequests;

    // A dereference of a value: the value and whether the caller asked for the null reference flag.
    struct DereferenceRequest
    {
        ICorDebugValue *pValue{nullptr};
        bool hasIsNullOutput{false};
    };

    // The dereferences of the evaluation value helpers, in call order.
    std::vector<DereferenceRequest> dereferenceRequests;

    // A request of the debug info layer: the module and the MoveNext method of the async state machine.
    struct KickoffMethodRequest
    {
        ICorDebugModule *pModule{nullptr};
        mdMethodDef moveNextMethodToken{mdMethodDefNil};
    };

    // The requests of the debug info layer, in call order.
    std::vector<KickoffMethodRequest> kickoffMethodRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the helpers call the layers
// that the doubles replace through their free functions.
EvalMetadataHelpersStub &GetStub();

// Enumeration of the arguments of a fake stack frame. The enumeration serves the arguments that the frame reports,
// in the order of the argument list, and follows the enumeration protocol of the debugging API: Next() returns a
// reference to each argument it serves and reports S_FALSE when it has no more arguments.
class FakeValueEnum final : public ICorDebugValueEnum
{
  public:

    FakeValueEnum() = default;
    ~FakeValueEnum() = default;
    FakeValueEnum(FakeValueEnum &&) = delete;
    FakeValueEnum(const FakeValueEnum &) = delete;
    FakeValueEnum &operator=(FakeValueEnum &&) = delete;
    FakeValueEnum &operator=(const FakeValueEnum &) = delete;

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == MetadataTestUtil::unknownIid || riid == IID_ICorDebugValueEnum)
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

    // Mirrors ICorDebugEnum::GetCount(): reports the number of the arguments that the enumeration serves, or the
    // count configured by the test.
    HRESULT STDMETHODCALLTYPE GetCount(ULONG *pcelt) override
    {
        if (FAILED(getCountResult))
        {
            return getCountResult;
        }

        if (pcelt == nullptr)
        {
            return E_INVALIDARG;
        }

        *pcelt = (countOverride != 0) ? countOverride : static_cast<ULONG>(pValues != nullptr ? pValues->size() : 0);
        return S_OK;
    }

    // ICorDebugValueEnum

    HRESULT STDMETHODCALLTYPE Next(ULONG celt, ICorDebugValue **values, ULONG *pceltFetched) override
    {
        if (FAILED(nextResult))
        {
            return nextResult;
        }

        if (pceltFetched == nullptr || (celt != 0 && values == nullptr))
        {
            return E_INVALIDARG;
        }

        *pceltFetched = 0;
        while (*pceltFetched < celt && pValues != nullptr && next < pValues->size())
        {
            ICorDebugValue *pValue = pValues->at(next);
            if (pValue == nullptr)
            {
                return E_FAIL;
            }

            pValue->AddRef();
            values[*pceltFetched] = pValue;
            ++*pceltFetched;
            ++next;
        }

        return (*pceltFetched == celt) ? S_OK : S_FALSE;
    }

    // The arguments that the enumeration serves, owned by the test, and the position of the next argument to return.
    // The position is reset by EnumerateArguments() of the frame.
    std::vector<ICorDebugValue *> *pValues{nullptr};
    size_t next{0};

    // The count that GetCount() reports, or 0 to report the number of the arguments that the enumeration serves.
    ULONG countOverride{0};

    // Results of the methods that a test can force to fail.
    HRESULT getCountResult{S_OK};
    HRESULT nextResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// IL frame of a fake debuggee. The frame executes the function `pFunction` and reports the arguments of the method
// through the IL frame interface; the generic type arguments of the frame, which the metadata layer reads to resolve
// the generic argument names of the frame, are served by the IL frame 2 interface of the frame.
class FakeFrame final : public ICorDebugILFrame
{
  public:

    // The argument enumeration points to the argument list of the frame, so the double is not copyable or movable.
    FakeFrame()
    {
        valueEnum.pValues = &arguments;
    }

    virtual ~FakeFrame() = default;
    FakeFrame(FakeFrame &&) = delete;
    FakeFrame(const FakeFrame &) = delete;
    FakeFrame &operator=(FakeFrame &&) = delete;
    FakeFrame &operator=(const FakeFrame &) = delete;

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == MetadataTestUtil::unknownIid || riid == IID_ICorDebugFrame)
        {
            *ppvObject = static_cast<ICorDebugFrame *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugILFrame && supportILFrame)
        {
            *ppvObject = static_cast<ICorDebugILFrame *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugILFrame2 && supportILFrame2)
        {
            *ppvObject = static_cast<ICorDebugILFrame2 *>(&ilFrame2);
            ilFrame2.AddRef();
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

    // Reports the configured argument enumeration of the frame. Like the debugging API, each call returns an
    // enumeration that starts from the first argument.
    HRESULT STDMETHODCALLTYPE EnumerateArguments(ICorDebugValueEnum **ppValueEnum) override
    {
        if (FAILED(enumerateArgumentsResult))
        {
            return enumerateArgumentsResult;
        }

        if (ppValueEnum == nullptr)
        {
            return E_INVALIDARG;
        }

        valueEnum.next = 0;

        *ppValueEnum = static_cast<ICorDebugValueEnum *>(&valueEnum);
        valueEnum.AddRef();
        return S_OK;
    }

    // Counts the request and reports the configured argument of the method. The argument 0 of an instance method is
    // the "this" reference, the same way as the debugging API reports the arguments of a method.
    HRESULT STDMETHODCALLTYPE GetArgument(DWORD dwIndex, ICorDebugValue **ppValue) override
    {
        requestedArguments.push_back(dwIndex);

        if (FAILED(getArgumentResult))
        {
            return getArgumentResult;
        }

        if (ppValue == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppValue = nullptr;
        if (dwIndex >= arguments.size() || arguments.at(dwIndex) == nullptr)
        {
            return E_FAIL;
        }

        arguments.at(dwIndex)->AddRef();
        *ppValue = arguments.at(dwIndex);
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

    // The function that the frame executes, the IL frame 2 interface of the frame and the arguments of the method,
    // in the order of the argument list.
    MetadataTestUtil::FakeFunction *pFunction{nullptr};
    MetadataTestUtil::FakeILFrame2 ilFrame2;
    std::vector<ICorDebugValue *> arguments;

    // The argument enumeration of the frame, which EnumerateArguments() restarts.
    FakeValueEnum valueEnum;

    // Whether QueryInterface() returns the IL frame and the IL frame 2 interfaces of the frame.
    bool supportILFrame{true};
    bool supportILFrame2{true};

    // The argument indexes passed to GetArgument(), in call order.
    std::vector<DWORD> requestedArguments;

    // Results of the methods that a test can force to fail.
    HRESULT getFunctionResult{S_OK};
    HRESULT enumerateArgumentsResult{S_OK};
    HRESULT getArgumentResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace EvalMetadataHelpersTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_METADATA_TEST_UTIL_H
