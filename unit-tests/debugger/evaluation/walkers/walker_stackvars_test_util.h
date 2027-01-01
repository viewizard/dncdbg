// Copyright (c) 2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_WALKERS_WALKER_STACKVARS_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_WALKERS_WALKER_STACKVARS_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the stack variables walker tests
// (src/debugger/evaluation/walkers/walker_stackvars.cpp).
//
// WalkStackVars() offers the variables of a stack frame to the callback of the caller, in the order: "this", the
// arguments, the local variables, the local constants, the fields of a compiler generated class and the primary
// constructor parameter fields of the class of "this". The walker reads the frame through the managed debugging API
// and calls the helpers that the doubles of walker_stackvars_test_stub.cpp replace. The doubles below serve the
// frame to the walker, so a test builds the frame it needs:
// - FakeFrame is an IL frame: it reports the function that executes in the frame, the IL offset where the execution
//   stopped with the mapping result of that offset, the counts of the locals and of the arguments, and the values of
//   the arguments and of the locals; the ICorDebugILFrame interface is reported through QueryInterface() when the
//   test enables it;
// - FakeValueEnum is the enumeration of the locals or of the arguments, which the walker asks for the count only.
//
// The types, the classes, the functions, the modules, the metadata and the threads are served by the doubles of
// unit-tests/metadata/helpers_test_util.h and unit-tests/metadata/metadata_test_util.h, which the other test suites
// share.
//
// The helpers that the walker calls are replaced by the doubles of walker_stackvars_test_stub.cpp: they record the
// calls of the walker in WalkerStackVarsStub (see below) and return the results stored there, so a test configures
// the results it needs and checks which helpers the walker called, with which arguments and in which order.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the
// member variables of a double are public, so a test sets up the debuggee directly and checks what the walker
// requested. The doubles keep the reference count of the object, but they are never destroyed by a release of the
// last reference, so a test can keep using them. The interface methods that the walker does not use return E_NOTIMPL;
// a method that reports a value that the test did not configure fails, the same way as the managed debugging API
// fails a request that the debuggee cannot satisfy.
//
// The stack variables walker and the doubles of its tests are compiled with the names of the doubled layers renamed
// (see unit-tests/CMakeLists.txt), so this header is included by the renamed translation units of the stack variables
// walker tests only.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "debuginfo/pdb.h"
#include "types/types.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include "utils/utf.h"
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <unordered_set>
#include <vector>

namespace WalkerStackVarsTestUtil
{

// The state of the test doubles of the stack variables walker tests. The doubles of the helpers that the walker
// calls record the calls here and return the results stored here, so a test configures the results it needs and
// checks which helpers the walker called, with which arguments and in which order.
struct WalkerStackVarsStub
{
    // The result of EvalValueHelpers::DereferenceAndUnboxValue() for a value: the result code, whether the walk
    // stopped at a null reference and the value to report, or nullptr to report the input value, which makes the
    // call a pass-through.
    struct DereferenceResult
    {
        HRESULT result{S_OK};
        bool isNull{false};
        ICorDebugValue *pValue{nullptr};
    };

    // The request of GetFrameAt(): the thread and the frame level of the request.
    struct GetFrameAtRequest
    {
        ICorDebugThread *pThread{nullptr};
        DNCDbg::FrameLevel level{};
    };

    // The request of EvalMetadataHelpers::FindThisProxyFieldValue(): the metadata import, the class, the type
    // definition token and the value of the generated class object, all of the frame.
    struct FindThisProxyFieldValueRequest
    {
        IMetaDataImport *pMDImport{nullptr};
        ICorDebugClass *pClass{nullptr};
        mdTypeDef typeDef{mdTypeDefNil};
        ICorDebugValue *pInputValue{nullptr};
    };

    // The request of EvalMetadataHelpers::GetFirstUserCodeEnclosingClass(): the metadata import and the type
    // definition token of the generated class.
    struct EnclosingClassRequest
    {
        IMetaDataImport *pMDImport{nullptr};
        mdTypeDef typeDef{mdTypeDefNil};
    };

    // The request of EvalExec::CreateLiteralLocalValue(): the thread and the element type of the constant, which the
    // walker parsed from the signature of the constant.
    struct LiteralLocalRequest
    {
        ICorDebugThread *pThread{nullptr};
        CorElementType elemType{ELEMENT_TYPE_MAX};
        std::string metadataTypeName;
    };

    // The result of DebugInfo::GetFrameNamedLocalVariable() for a local variable: the result code and the name of
    // the local variable.
    struct LocalVariableResult
    {
        HRESULT result{S_OK};
        DNCDbg::WSTRING name;
    };

    // The request of DebugInfo::GetFrameNamedLocalVariable(): the module, the method, the IL offset and the index of
    // the local variable.
    struct LocalVariableRequest
    {
        ICorDebugModule *pModule{nullptr};
        mdMethodDef methodDef{mdMethodDefNil};
        uint32_t ilOffset{0};
        uint32_t localIndex{0};
    };

    // The request of DebugInfo::GetLocalConstants(): the module, the method and the IL offset of the frame.
    struct LocalConstantsRequest
    {
        ICorDebugModule *pModule{nullptr};
        mdMethodDef methodDef{mdMethodDefNil};
        uint32_t ilOffset{0};
    };

    // The request of Walkers::WalkGeneratedClassFields(): the metadata import, the value whose fields the walk
    // walks, the IL offset, the method, the module and the names that the walker reported as used.
    struct GeneratedClassFieldsRequest
    {
        IMetaDataImport *pMDImport{nullptr};
        ICorDebugValue *pInputValue{nullptr};
        uint32_t currentIlOffset{0};
        mdMethodDef methodDef{mdMethodDefNil};
        ICorDebugModule *pModule{nullptr};
        std::unordered_set<DNCDbg::WSTRING> usedNames;
    };

    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The result of GetFrameAt() and the frame it reports: a request without a configured frame succeeds with a null
    // frame, which the walker treats as a failed lookup.
    HRESULT getFrameAtResult{S_OK};
    ICorDebugFrame *pFrame{nullptr};

    // The result of EvalValueHelpers::DereferenceAndUnboxValue() and the results of the individual values: a value
    // without an entry is reported as its own dereferenced and unboxed value.
    HRESULT dereferenceResult{S_OK};
    std::map<ICorDebugValue *, DereferenceResult> dereferenceResults;

    // The result of EvalMetadataHelpers::GetFQDisplayRealCodeTypeName() and the display type name it reports.
    HRESULT getDisplayTypeNameResult{S_OK};
    std::string displayTypeName;

    // The result of EvalMetadataHelpers::FindThisProxyFieldValue() and the value of the "this" proxy field, or
    // nullptr when the generated class of the frame has no "this" proxy field.
    HRESULT findThisProxyFieldValueResult{S_OK};
    ICorDebugValue *pThisProxyFieldValue{nullptr};

    // The result of EvalMetadataHelpers::GetFirstUserCodeEnclosingClass() and the type definition token it reports.
    HRESULT getEnclosingClassResult{S_OK};
    mdTypeDef userThisTypeDef{mdTypeDefNil};

    // The result of EvalExec::CreateLiteralLocalValue(), the value and the display type name it reports.
    HRESULT createLiteralLocalValueResult{S_OK};
    ICorDebugValue *pLiteralValue{nullptr};
    std::string literalDisplayTypeName;

    // The results of DebugInfo::GetFrameNamedLocalVariable(), keyed by the index of the local variable: a local
    // variable without an entry is reported as a failed lookup, the same way as a PDB that does not name the local
    // variable fails the request.
    std::map<uint32_t, LocalVariableResult> localVariables;

    // The result of DebugInfo::GetLocalConstants() and the constants it reports.
    HRESULT getLocalConstantsResult{S_OK};
    std::vector<DNCDbg::PDB::LocalConstant> localConstants;

    // The result of Walkers::WalkGeneratedClassFields() and the names of the fields that the walk reports to the
    // caller: the names are marked as used, the same way as the real walk does when it offers a field.
    HRESULT walkGeneratedClassFieldsResult{S_OK};
    std::vector<DNCDbg::WSTRING> reportedFieldNames;

    // -------------------------------------------------------------------------
    // Requests of the doubled helpers, in call order
    // -------------------------------------------------------------------------

    std::vector<GetFrameAtRequest> getFrameAtRequests;
    std::vector<ICorDebugValue *> dereferenceRequests;
    std::vector<ICorDebugFrame *> displayTypeNameRequests;
    std::vector<FindThisProxyFieldValueRequest> findThisProxyFieldValueRequests;
    std::vector<EnclosingClassRequest> enclosingClassRequests;
    std::vector<LiteralLocalRequest> literalLocalRequests;
    std::vector<LocalVariableRequest> localVariableRequests;
    std::vector<LocalConstantsRequest> localConstantsRequests;
    std::vector<GeneratedClassFieldsRequest> generatedClassFieldsRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the helpers call the layers
// that the doubles replace through their free functions.
WalkerStackVarsStub &GetStub();

// Enumeration of the local variables or of the arguments of a fake stack frame. The walker asks the enumeration
// for the count only, so the enumeration serves the configured count.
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

    // Mirrors ICorDebugEnum::GetCount(): reports the configured count of the variables of the frame.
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

        *pcelt = count;
        return S_OK;
    }

    // ICorDebugValueEnum

    HRESULT STDMETHODCALLTYPE Next(ULONG /*celt*/, ICorDebugValue ** /*values*/, ULONG * /*pceltFetched*/) override
    {
        return E_NOTIMPL;
    }

    // The count that GetCount() reports.
    ULONG count{0};

    // Result of the method that a test can force to fail.
    HRESULT getCountResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// IL frame of a fake debuggee. The frame executes the function `pFunction`, reports the IL offset where the
// execution stopped with the mapping result of that offset, the counts of the locals and of the arguments, and the
// values of the arguments and of the locals, which the walker reads to report the variables of the frame.
class FakeFrame final : public ICorDebugILFrame
{
  public:

    // An argument or a local variable of the frame: the result of the request of the value and the value itself. The
    // values are owned by the test.
    struct Variable
    {
        HRESULT result{S_OK};
        ICorDebugValue *pValue{nullptr};
    };

    FakeFrame() = default;
    ~FakeFrame() = default;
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

    // Reports the configured function that the frame executes.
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

    // Reports the configured IL offset where the execution stopped and the mapping result of that offset.
    HRESULT STDMETHODCALLTYPE GetIP(ULONG32 *pnOffset, CorDebugMappingResult *pMappingResult) override
    {
        if (FAILED(getIPResult))
        {
            return getIPResult;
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

    // Reports the enumeration of the local variables of the frame. Like the debugging API, the call returns a
    // reference to the enumeration of the frame.
    HRESULT STDMETHODCALLTYPE EnumerateLocalVariables(ICorDebugValueEnum **ppValueEnum) override
    {
        ++enumerateLocalVariablesCalls;

        if (FAILED(enumerateLocalVariablesResult))
        {
            return enumerateLocalVariablesResult;
        }

        if (ppValueEnum == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppValueEnum = static_cast<ICorDebugValueEnum *>(&localsEnum);
        localsEnum.AddRef();
        return S_OK;
    }

    // Records the requested index and reports the configured value of the local variable of that index.
    HRESULT STDMETHODCALLTYPE GetLocalVariable(DWORD dwIndex, ICorDebugValue **ppValue) override
    {
        requestedLocals.push_back(dwIndex);
        return ServeVariable(locals, dwIndex, ppValue, getLocalVariableResult);
    }

    // Reports the enumeration of the arguments of the frame. Like the debugging API, the call returns a reference to
    // the enumeration of the frame.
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

        *ppValueEnum = static_cast<ICorDebugValueEnum *>(&argumentsEnum);
        argumentsEnum.AddRef();
        return S_OK;
    }

    // Records the requested index and reports the configured value of the argument of that index. The argument 0 of
    // an instance method is the "this" reference, the same way as the debugging API reports the arguments of a method.
    HRESULT STDMETHODCALLTYPE GetArgument(DWORD dwIndex, ICorDebugValue **ppValue) override
    {
        requestedArguments.push_back(dwIndex);
        return ServeVariable(arguments, dwIndex, ppValue, getArgumentResult);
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

    // The function that the frame executes, the IL offset where the execution stopped and the mapping result of that
    // offset.
    MetadataTestUtil::FakeFunction *pFunction{nullptr};
    ULONG32 ilOffset{0};
    CorDebugMappingResult mappingResult{MAPPING_EXACT};

    // The arguments of the method, keyed by the index of the argument, and the local variables, keyed by the index of
    // the local variable.
    std::map<DWORD, Variable> arguments;
    std::map<DWORD, Variable> locals;

    // The enumerations of the local variables and of the arguments of the frame.
    FakeValueEnum localsEnum;
    FakeValueEnum argumentsEnum;

    // Whether QueryInterface() returns the IL frame interface of the frame.
    bool supportILFrame{true};

    // The indexes passed to GetArgument() and GetLocalVariable(), in call order.
    std::vector<DWORD> requestedArguments;
    std::vector<DWORD> requestedLocals;

    // The number of EnumerateLocalVariables() and EnumerateArguments() calls.
    size_t enumerateLocalVariablesCalls{0};
    size_t enumerateArgumentsCalls{0};

    // Results of the methods that a test can force to fail.
    HRESULT getFunctionResult{S_OK};
    HRESULT getIPResult{S_OK};
    HRESULT enumerateLocalVariablesResult{S_OK};
    HRESULT enumerateArgumentsResult{S_OK};
    HRESULT getArgumentResult{S_OK};
    HRESULT getLocalVariableResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};

  private:

    // Serves a request of the value of an argument or of a local variable: reports the configured result and value
    // of the index, or a failed lookup when the test did not configure the index.
    [[nodiscard]] static HRESULT ServeVariable(const std::map<DWORD, Variable> &variables, DWORD index,
                                               ICorDebugValue **ppValue, HRESULT failResult)
    {
        if (ppValue == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppValue = nullptr;
        if (FAILED(failResult))
        {
            return failResult;
        }

        const auto findIt = variables.find(index);
        if (findIt == variables.cend())
        {
            return E_FAIL;
        }

        if (FAILED(findIt->second.result))
        {
            return findIt->second.result;
        }

        if (findIt->second.pValue == nullptr)
        {
            return E_FAIL;
        }

        findIt->second.pValue->AddRef();
        *ppValue = findIt->second.pValue;
        return S_OK;
    }
};

} // namespace WalkerStackVarsTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_WALKERS_WALKER_STACKVARS_TEST_UTIL_H
