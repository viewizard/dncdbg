// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_TEXTWITHEVAL_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_TEXTWITHEVAL_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the text with eval tests
// (src/debugger/evaluation/evalhelpers/textwitheval.cpp).
//
// The helpers split the text with `{expression}` parts of a DebuggerDisplayAttribute or of a logpoint message into
// literal text and expression parts, rewrite the C# interpolation format strings of the expression parts into
// ToString() calls and build the final text by evaluating the expression parts through the stack machine and
// printing their values through the value printer. The helpers pass to those layers the stopped thread of the
// debuggee and, for a DebuggerDisplayAttribute, the value that the expression is evaluated for, so the doubles below
// serve the debuggee:
// - FakeThread is the thread of the stopped debuggee, whose pointer the helpers pass to the stack machine and to the
//   value printer;
// - FakeValue is a value of the debuggee: it keeps the reference count of the value, so a test checks that the
//   builder releases the result value that the evaluation reported;
// - TextWithEvalStub holds the requests of the helpers to the layers that they call and the results that the doubles
//   of those layers report (see textwitheval_test_stub.cpp).
//
// The stack machine and the value printer are replaced by the doubles of textwitheval_test_stub.cpp, which record the
// requests in TextWithEvalStub and return the results stored there. The format specifier parser is real, so the
// tests check the expression and the format specifiers that the builder passes to the evaluation and to the value
// printer for an expression with a format specifier suffix.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the
// member variables of a double are public, so a test sets up the debuggee directly and checks what the helpers
// requested. The doubles keep the reference count of the object, but they are never destroyed by a release of the
// last reference, so a test can keep using them. The interface methods that the helpers do not use return E_NOTIMPL.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/types.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <map>
#include <string>
#include <vector>

namespace TextWithEvalTestUtil
{

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using MetadataTestUtil::unknownIid;

// The state of the test doubles of the text with eval tests. The doubles of the stack machine and of the value
// printer record the requests of the helpers here and return the results stored here, so a test configures the
// results it needs and checks which expressions the helpers evaluated and which values they printed.
struct TextWithEvalStub
{
    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The result of a call of EvalStackMachine::EvaluateExpression(): the result of the evaluation, the error text
    // that the evaluation appends to the output of the caller when it fails and the result value that the evaluation
    // reports when it succeeds.
    struct EvaluateExpressionResult
    {
        HRESULT result{S_OK};
        std::string errorText;
        ICorDebugValue *pResultValue{nullptr};
    };

    // The results of EvalStackMachine::EvaluateExpression(), one per call in call order. The last configured result
    // is repeated when the builder evaluates more expressions than the test configured, and a call without a
    // configured result succeeds without a result value and an error text.
    std::vector<EvaluateExpressionResult> evaluateExpressionResults;

    // The text that PrintValue() reports for a value. A value without a configured text cannot be printed, so the
    // call fails, the same way as for a value whose text the value printer cannot format.
    std::map<ICorDebugValue *, std::string> printedValues;

    // The result of PrintValue() that a test can force to fail.
    HRESULT printValueResult{S_OK};

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The arguments of EvalStackMachine::EvaluateExpression(), in call order. The flags of the optional outputs tell
    // whether the builder passed an output for the real display type name, for the editable state and for the setter
    // data.
    struct EvaluateExpressionCall
    {
        ICorDebugThread *pThread{nullptr};
        FrameLevel frameLevel{0};
        std::string expression;
        FormatSpecifier specifier{FormatSpecifier::None};
        ICorDebugValue *pForcedThisValue{nullptr};
        bool hasRealDisplayTypeName{false};
        bool hasEditableFlag{false};
        bool hasSetterData{false};
    };

    std::vector<EvaluateExpressionCall> evaluateExpressionCalls;

    // The arguments of PrintValue(), in call order.
    struct PrintValueCall
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugValue *pValue{nullptr};
        FormatSpecifier specifier{FormatSpecifier::None};
    };

    std::vector<PrintValueCall> printValueCalls;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the helpers call the stack
// machine and the value printer through their free functions.
TextWithEvalStub &GetStub();

// Value of a fake debuggee. The helpers own the result value that the stack machine reports only for the time of the
// print of the value, so the double keeps the reference count of the value, which lets a test check that the builder
// releases the value that the evaluation reported.
class FakeValue final : public ICorDebugValue
{
  public:

    // Returns the ICorDebugValue interface of the object.
    [[nodiscard]] ICorDebugValue *AsValue() noexcept
    {
        return static_cast<ICorDebugValue *>(this);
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

// Thread of a fake debuggee. The helpers only pass the thread of the stopped debuggee to the stack machine and to the
// value printer, and the doubles of the tests replace both layers, so the double only implements the interface of the
// object.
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

    HRESULT STDMETHODCALLTYPE GetActiveFrame(ICorDebugFrame ** /*ppFrame*/) override
    {
        return E_NOTIMPL;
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

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace TextWithEvalTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_TEXTWITHEVAL_TEST_UTIL_H
