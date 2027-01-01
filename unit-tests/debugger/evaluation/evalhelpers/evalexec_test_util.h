// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_EVALEXEC_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_EVALEXEC_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the eval exec helper tests
// (src/debugger/evaluation/evalhelpers/evalexec.cpp).
//
// The eval exec helpers run the function evaluations of the expression evaluation and build the values that the
// evaluation produces: they call the functions, the constructors and the static constructors of the debuggee, create
// the arrays, the strings, the null references, the default values of the static fields and the literal values of the
// fields and the local constants, and replace the text of a value with the text of its overridden ToString()
// method. The helpers run the evaluations through the eval waiter, resolve the type parameters and the types through
// the evaluation metadata helpers, the metadata helpers and the modules layer, create the primitive values through
// the primitive types layer, resolve the system types through the system types layer, find the ToString() method
// through the walkers, dereference the values through the evaluation value helpers, and print the strings through
// the value printer. The doubles below serve the debuggee and the managed debugging API that the helpers call:
// - FakeThread is the thread of the stopped debuggee: it reports the active frame of the thread and creates the
//   eval object that the helpers run the evaluations with;
// - FakeFrame is the active frame of the thread: it reports the function of the frame;
// - FakeFunction is the function of the frame: it reports the module and the method token of the function;
// - FakeModule is the module of the function: it reports the class of a type token and the metadata import of the
//   module;
// - FakeClass is the class of the module: it reports the parameterized type of the class, which the helpers use to
//   build the System.Array type of an array default value;
// - FakeType is the type of the debuggee: it reports the element type and the class of the type;
// - FakeEval is the eval object: it records the requests that build the values and run the calls, and reports the
//   value that the value creation requests produce;
// - FakeValue is the value of the debuggee: it receives the raw bytes that the helpers write through
//   ICorDebugGenericValue::SetValue(), so a test checks the value that the helpers built, and reports the exact type
//   of the value that an overridden ToString() call starts from;
// - EvalExecStub holds the requests of the helpers to the layers that they call and the results that the doubles of
//   those layers report (see evalexec_test_stub.cpp).
//
// The layers below the helpers - the eval waiter, the evaluation metadata helpers, the evaluation value helpers, the
// metadata helpers, the modules layer, the walkers, the system types layer, the primitive types layer and the value
// printer - are replaced by the doubles of evalexec_test_stub.cpp, which record the requests in EvalExecStub and
// return the results stored there, so a test configures the results it needs and checks which layers the helpers
// called, with which arguments and in which order. The metadata of the module is served by
// EvalExecTestUtil::FakeMetaDataImport, which extends MetadataTestUtil::FakeMetaDataImport with the type definition
// lookup by name, so a test describes the type references and the type definitions of the module directly.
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

#include "unit-tests/metadata/metadata_test_util.h"
#include "utils/utf.h"
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace EvalExecTestUtil
{

using DNCDbg::WSTRING;
using MetadataTestUtil::unknownIid;

// The state of the test doubles of the eval exec helper tests. The doubles of the layers that the helpers call
// record the requests of the helpers here and return the results stored here, so a test configures the results it
// needs and checks which layers the helpers called, with which arguments and in which order.
struct EvalExecStub
{
    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The eval that the eval waiter runs the eval setup callback against. The eval records the requests that the
    // helpers make through the callback, so a test sets it to the eval of its fake thread.
    ICorDebugEval *pEval{nullptr};

    // The result of the eval wait, reported to the caller after the eval setup callback succeeded. Like the real
    // wait, the failure is reported before the value, so a failed wait leaves the output of the caller unchanged.
    HRESULT waitEvalResult{S_OK};

    // The value that the eval wait reports through ppEvalResult, or nullptr for an eval without a result value.
    ICorDebugValue *pEvalResult{nullptr};

    // The result of DereferenceAndUnboxValue() and the value that it reports. The output value is reset to nullptr
    // on entry, the same way as the real helper does it.
    HRESULT dereferenceResult{S_OK};
    ICorDebugValue *pDereferencedValue{nullptr};

    // The type parameters that EnumerateTypeParameters() appends to the list of the caller, in list order.
    std::vector<ICorDebugType *> typeParameters;

    // The results and the outputs of FindFunctionInModule() and FindType(), which the helpers call for the
    // System.GC.SuppressFinalize() method and for the type of a static field default value.
    HRESULT findFunctionResult{S_OK};
    ICorDebugFunction *pFoundFunction{nullptr};
    HRESULT findTypeResult{S_OK};
    ICorDebugType *pFoundType{nullptr};

    // The display name that ConvertMetadataToDisplayName() reports for a metadata type name.
    std::string convertedDisplayName;

    // The total generic arity that ParseTotalGenericArity() reports for a metadata type name, keyed by the metadata
    // type name. A metadata type name that is not in the map is a type without generic parameters.
    std::map<std::string, uint32_t> genericArities;

    // The identifiers that SplitFQDisplayTypeName() reports for a display type name.
    std::vector<std::string> splitTypeName;

    // The modules that ForEachModule() offers to the callback of the caller, in walk order.
    std::vector<ICorDebugModule *> modules;

    // A method that WalkMethods() offers to the callback of the caller.
    struct WalkMethod
    {
        // Whether the method is static.
        bool isStatic{false};

        // The name of the method.
        std::string methodName;

        // The number of parameters of the method, which the walk reports as the size of the parameter list.
        size_t argCount{0};

        // The number of generic parameters of the method.
        uint32_t genericParamCount{0};

        // The function that the getFunction callback of the walk reports, or nullptr for a method whose function
        // cannot be resolved.
        ICorDebugFunction *pFunction{nullptr};
    };

    // The result of WalkMethods() and the methods that it offers to the callback of the caller, in walk order.
    HRESULT walkMethodsResult{S_OK};
    std::vector<WalkMethod> walkMethods;

    // The classes that SystemTypes::GetClass() reports for the system types that the helpers request. The helpers
    // request only System.String and System.Array, so the doubles serve these two types directly.
    ICorDebugClass *pStringClass{nullptr};
    ICorDebugClass *pArrayClass{nullptr};

    // The result of PrimitiveTypes::CreateICorValue() and the value that it reports.
    HRESULT primitiveResult{S_OK};
    ICorDebugValue *pPrimitiveValue{nullptr};

    // The result of PrintStringValue() and the text that it reports for the value.
    HRESULT printStringResult{S_OK};
    std::string printedString;

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // A request of EvalWaiter::WaitEvalResult(). `receivesResult` reports whether the caller asked for the result
    // value of the eval, and `setupResult` is the result of the eval setup callback, which the waiter reports to the
    // caller without completing the eval.
    struct WaitEvalRequest
    {
        ICorDebugThread *pThread{nullptr};
        bool receivesResult{false};
        HRESULT setupResult{S_OK};
    };

    // The requests of EvalWaiter::WaitEvalResult(), in call order.
    std::vector<WaitEvalRequest> waitEvalRequests;

    // A request of DereferenceAndUnboxValue(). `receivesIsNull` reports whether the caller asked for the null
    // reference flag.
    struct DereferenceRequest
    {
        ICorDebugValue *pValue{nullptr};
        bool receivesIsNull{false};
    };

    // The requests of DereferenceAndUnboxValue(), in call order.
    std::vector<DereferenceRequest> dereferenceRequests;

    // The types passed to EnumerateTypeParameters(), in call order.
    std::vector<ICorDebugType *> enumerateTypeParametersRequests;

    // A request of FindFunctionInModule().
    struct FindFunctionRequest
    {
        ICorDebugThread *pThread{nullptr};
        std::string moduleFileName;
        WSTRING typeName;
        WSTRING methodName;
    };

    // The requests of FindFunctionInModule(), in call order.
    std::vector<FindFunctionRequest> findFunctionRequests;

    // A request of FindType(). `importsEmpty` reports whether the caller passed an empty imports and aliases list.
    struct FindTypeRequest
    {
        std::vector<std::string> identifiers;
        int nextIdentifier{0};
        ICorDebugThread *pThread{nullptr};
        ICorDebugModule *pModule{nullptr};
        bool importsEmpty{false};
    };

    // The requests of FindType(), in call order.
    std::vector<FindTypeRequest> findTypeRequests;

    // A request of ConvertMetadataToDisplayName(). The generic type arguments are the arguments that the caller
    // passed, copied before the helper consumes them from the span of the caller.
    struct ConvertMetadataNameRequest
    {
        std::string metadataName;
        bool hasArgs{false};
        std::vector<std::string> args;
    };

    // The requests of ConvertMetadataToDisplayName(), in call order.
    std::vector<ConvertMetadataNameRequest> convertMetadataNameRequests;

    // The metadata type names passed to ParseTotalGenericArity(), in call order.
    std::vector<std::string> parseTotalGenericArityRequests;

    // A request of SplitFQDisplayTypeName(). `receivesRanks` reports whether the caller asked for the array ranks of
    // the display type name.
    struct SplitTypeNameRequest
    {
        std::string displayTypeName;
        bool receivesRanks{false};
    };

    // The requests of SplitFQDisplayTypeName(), in call order.
    std::vector<SplitTypeNameRequest> splitTypeNameRequests;

    // A request of ForEachModule(). `callbackCalls` is the number of modules that the walk offered to the callback,
    // and `callbackResult` is the failure that the callback reported to stop the walk, or S_OK when the walk was not
    // stopped by a failure.
    struct ForEachModuleRequest
    {
        ICorDebugThread *pThread{nullptr};
        size_t callbackCalls{0};
        HRESULT callbackResult{S_OK};
    };

    // The requests of ForEachModule(), in call order.
    std::vector<ForEachModuleRequest> forEachModuleRequests;

    // A request of WalkMethods(). `receivesResultType` reports whether the caller asked for the type that the walk
    // stops at, and `offeredMethods` is the number of methods that the walk offered to the callback.
    struct WalkMethodsRequest
    {
        ICorDebugType *pInputType{nullptr};
        bool walkBaseType{false};
        bool receivesResultType{false};
        size_t offeredMethods{0};
    };

    // The requests of WalkMethods(), in call order.
    std::vector<WalkMethodsRequest> walkMethodsRequests;

    // A request of PrimitiveTypes::CreateICorValue().
    struct PrimitiveRequest
    {
        ICorDebugThread *pThread{nullptr};
        CorElementType elemType{ELEMENT_TYPE_MAX};
        void *pValueData{nullptr};
    };

    // The requests of PrimitiveTypes::CreateICorValue(), in call order.
    std::vector<PrimitiveRequest> primitiveRequests;

    // The values passed to PrintStringValue(), in call order.
    std::vector<ICorDebugValue *> printStringRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the helpers call the layers
// that the doubles replace through their free functions.
EvalExecStub &GetStub();

// -----------------------------------------------------------------------------
// Doubles of the managed debugging API
// -----------------------------------------------------------------------------

// Value of a fake debuggee. The value implements the interfaces that the eval exec helpers read: the generic value
// interface, whose SetValue() receives the raw bytes of the value that the helpers build, and the value interface
// that reports the exact type of the value that an overridden ToString() call starts from. The `supportValue2` flag
// selects whether QueryInterface() reports the exact type interface, so a test builds a value without an exact type.
// The generic value interface derives from ICorDebugValue, so the pointer to the value itself is taken through the
// generic value interface.
class FakeValue final : public ICorDebugGenericValue, public ICorDebugValue2
{
  public:

    // Returns the ICorDebugValue interface of the object. The generic value interface derives from ICorDebugValue, so
    // the pointer is taken through the generic value interface.
    [[nodiscard]] ICorDebugValue *AsValue() noexcept
    {
        return static_cast<ICorDebugValue *>(static_cast<ICorDebugGenericValue *>(this));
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

        if (riid == IID_ICorDebugGenericValue)
        {
            *ppvObject = static_cast<ICorDebugGenericValue *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugValue2 && supportValue2)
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

    // Reports the configured element type of the value.
    HRESULT STDMETHODCALLTYPE GetType(CorElementType *pType) override
    {
        if (pType == nullptr)
        {
            return E_INVALIDARG;
        }

        *pType = elemType;
        return S_OK;
    }

    // Counts the request and reports the configured size of the value in bytes.
    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 *pSize) override
    {
        ++getSizeCalls;

        if (pSize == nullptr)
        {
            return E_INVALIDARG;
        }

        *pSize = valueSize;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetAddress(CORDB_ADDRESS * /*pAddress*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ICorDebugValueBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugGenericValue

    HRESULT STDMETHODCALLTYPE GetValue(void * /*pTo*/) override
    {
        return E_NOTIMPL;
    }

    // Counts the request and copies the bytes that the caller writes into `setValueData`. Like the managed debugging
    // API, the copy is the size of the value, so a test configures `valueSize` for the value kind.
    HRESULT STDMETHODCALLTYPE SetValue(void *pFrom) override
    {
        ++setValueCalls;

        if (pFrom == nullptr)
        {
            return E_INVALIDARG;
        }

        const auto *pBytes = static_cast<const uint8_t *>(pFrom);
        setValueData.assign(pBytes, pBytes + valueSize);
        return S_OK;
    }

    // ICorDebugValue2

    // Counts the request and reports the configured exact type of the value.
    HRESULT STDMETHODCALLTYPE GetExactType(ICorDebugType **ppType) override
    {
        ++getExactTypeCalls;

        if (ppType == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppType = nullptr;
        if (pExactType == nullptr)
        {
            return E_FAIL;
        }

        *ppType = pExactType;
        pExactType->AddRef();
        return S_OK;
    }

    // -------------------------------------------------------------------------
    // Value served by the double
    // -------------------------------------------------------------------------

    // The element type of the value, reported by GetType().
    CorElementType elemType{ELEMENT_TYPE_CLASS};

    // The size of the value in bytes, reported by GetSize(). It is also the number of bytes that SetValue() copies,
    // since the managed debugging API copies the whole value.
    uint32_t valueSize{0};

    // The exact type of the value, reported by GetExactType().
    ICorDebugType *pExactType{nullptr};

    // Whether QueryInterface() reports the interface that reads the exact type of the value.
    bool supportValue2{true};

    // The number of SetValue(), GetSize() and GetExactType() calls.
    size_t setValueCalls{0};
    size_t getSizeCalls{0};
    size_t getExactTypeCalls{0};

    // The bytes that SetValue() received, `valueSize` bytes long.
    std::vector<uint8_t> setValueData;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Eval object of a fake debuggee. The eval implements both managed debugging API interfaces that build the values
// and run the calls of the expression evaluation, and records every request, so a test checks which values and
// calls the helpers requested and with which arguments. The value creation requests report the configured value, or
// fail when no value is configured, the same way as an eval that cannot create the value.
class FakeEval final : public ICorDebugEval, public ICorDebugEval2
{
  public:

    // A request of ICorDebugEval::CreateValue().
    struct CreateValueRequest
    {
        CorElementType elemType{ELEMENT_TYPE_MAX};
        ICorDebugClass *pClass{nullptr};
    };

    // A request of ICorDebugEval2::CallParameterizedFunction(). The type arguments and the arguments are copied
    // from the arrays of the caller, and the `has*Pointer` flags report whether the caller passed the arrays, since
    // the managed debugging API requires a non-null array pointer for the arguments even when there are no
    // arguments.
    struct CallParameterizedFunctionRequest
    {
        ICorDebugFunction *pFunction{nullptr};
        bool hasTypeArgsPointer{false};
        std::vector<ICorDebugType *> typeArgs;
        bool hasArgsPointer{false};
        std::vector<ICorDebugValue *> args;
    };

    // A request of ICorDebugEval2::NewParameterizedObject().
    struct NewParameterizedObjectRequest
    {
        ICorDebugFunction *pConstructor{nullptr};
        bool hasTypeArgsPointer{false};
        std::vector<ICorDebugType *> typeArgs;
        bool hasArgsPointer{false};
        std::vector<ICorDebugValue *> args;
    };

    // A request of ICorDebugEval2::NewParameterizedObjectNoConstructor().
    struct NewParameterizedObjectNoConstructorRequest
    {
        ICorDebugClass *pClass{nullptr};
        bool hasTypeArgsPointer{false};
        std::vector<ICorDebugType *> typeArgs;
    };

    // A request of ICorDebugEval2::NewParameterizedArray().
    struct NewParameterizedArrayRequest
    {
        ICorDebugType *pElementType{nullptr};
        std::vector<uint32_t> dimensions;
        bool hasLowBoundsPointer{false};
    };

    // A request of ICorDebugEval::NewString() or ICorDebugEval2::NewStringWithLength(). `hasLength` reports whether
    // the request came with an explicit string length, and `value` is the text of the request.
    struct NewStringRequest
    {
        WSTRING value;
        bool hasLength{false};
    };

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_ICorDebugEval)
        {
            *ppvObject = static_cast<ICorDebugEval *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugEval2)
        {
            *ppvObject = static_cast<ICorDebugEval2 *>(this);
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

    // ICorDebugEval

    HRESULT STDMETHODCALLTYPE CallFunction(ICorDebugFunction * /*pFunction*/, ULONG32 /*nArgs*/,
                                           ICorDebugValue ** /*ppArgs*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE NewObject(ICorDebugFunction * /*pConstructor*/, ULONG32 /*nArgs*/,
                                        ICorDebugValue ** /*ppArgs*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE NewObjectNoConstructor(ICorDebugClass * /*pClass*/) override
    {
        return E_NOTIMPL;
    }

    // Records the null-terminated string of the call.
    HRESULT STDMETHODCALLTYPE NewString(LPCWSTR string) override
    {
        if (string == nullptr)
        {
            return E_INVALIDARG;
        }

        newStringRequests.push_back(NewStringRequest{WSTRING(string), false});
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE NewArray(CorElementType /*elementType*/, ICorDebugClass * /*pElementClass*/,
                                       ULONG32 /*rank*/, ULONG32 * /*dims*/, ULONG32 * /*lowBounds*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsActive(BOOL * /*pbActive*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Abort() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetResult(ICorDebugValue ** /*ppResult*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetThread(ICorDebugThread ** /*ppThread*/) override
    {
        return E_NOTIMPL;
    }

    // Records the request and reports the configured created value.
    HRESULT STDMETHODCALLTYPE CreateValue(CorElementType elementType, ICorDebugClass *pElementClass,
                                          ICorDebugValue **ppValue) override
    {
        createValueRequests.push_back(CreateValueRequest{elementType, pElementClass});

        if (ppValue == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppValue = nullptr;
        if (pCreatedValue == nullptr)
        {
            return E_FAIL;
        }

        pCreatedValue->AddRef();
        *ppValue = pCreatedValue;
        return S_OK;
    }

    // ICorDebugEval2

    // Records the type arguments, the arguments and the result of the call. Like the managed debugging API, the
    // argument arrays are read only for a non-zero count, since the caller may pass any pointer for an empty array.
    HRESULT STDMETHODCALLTYPE CallParameterizedFunction(ICorDebugFunction *pFunction, ULONG32 nTypeArgs,
                                                        ICorDebugType **ppTypeArgs, ULONG32 nArgs,
                                                        ICorDebugValue **ppArgs) override
    {
        CallParameterizedFunctionRequest request;
        request.pFunction = pFunction;
        request.hasTypeArgsPointer = (ppTypeArgs != nullptr);
        if (ppTypeArgs != nullptr && nTypeArgs > 0)
        {
            request.typeArgs.assign(ppTypeArgs, ppTypeArgs + nTypeArgs);
        }
        request.hasArgsPointer = (ppArgs != nullptr);
        if (ppArgs != nullptr && nArgs > 0)
        {
            request.args.assign(ppArgs, ppArgs + nArgs);
        }
        callParameterizedFunctionRequests.push_back(std::move(request));
        return callParameterizedFunctionResult;
    }

    // Records the request and reports the configured created value.
    HRESULT STDMETHODCALLTYPE CreateValueForType(ICorDebugType *pType, ICorDebugValue **ppValue) override
    {
        createValueForTypeRequests.push_back(pType);

        if (ppValue == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppValue = nullptr;
        if (pCreatedValue == nullptr)
        {
            return E_FAIL;
        }

        pCreatedValue->AddRef();
        *ppValue = pCreatedValue;
        return S_OK;
    }

    // Records the type arguments and the arguments of the call.
    HRESULT STDMETHODCALLTYPE NewParameterizedObject(ICorDebugFunction *pConstructor, ULONG32 nTypeArgs,
                                                     ICorDebugType **ppTypeArgs, ULONG32 nArgs,
                                                     ICorDebugValue **ppArgs) override
    {
        NewParameterizedObjectRequest request;
        request.pConstructor = pConstructor;
        request.hasTypeArgsPointer = (ppTypeArgs != nullptr);
        if (ppTypeArgs != nullptr && nTypeArgs > 0)
        {
            request.typeArgs.assign(ppTypeArgs, ppTypeArgs + nTypeArgs);
        }
        request.hasArgsPointer = (ppArgs != nullptr);
        if (ppArgs != nullptr && nArgs > 0)
        {
            request.args.assign(ppArgs, ppArgs + nArgs);
        }
        newParameterizedObjectRequests.push_back(std::move(request));
        return newParameterizedObjectResult;
    }

    // Records the class and the type arguments of the call.
    HRESULT STDMETHODCALLTYPE NewParameterizedObjectNoConstructor(ICorDebugClass *pClass, ULONG32 nTypeArgs,
                                                                  ICorDebugType **ppTypeArgs) override
    {
        NewParameterizedObjectNoConstructorRequest request;
        request.pClass = pClass;
        request.hasTypeArgsPointer = (ppTypeArgs != nullptr);
        if (ppTypeArgs != nullptr && nTypeArgs > 0)
        {
            request.typeArgs.assign(ppTypeArgs, ppTypeArgs + nTypeArgs);
        }
        newParameterizedObjectNoConstructorRequests.push_back(std::move(request));
        return S_OK;
    }

    // Records the element type and the dimensions of the array.
    HRESULT STDMETHODCALLTYPE NewParameterizedArray(ICorDebugType *pElementType, ULONG32 rank, ULONG32 *dims,
                                                    ULONG32 *lowBounds) override
    {
        NewParameterizedArrayRequest request;
        request.pElementType = pElementType;
        if (dims != nullptr && rank > 0)
        {
            request.dimensions.assign(dims, dims + rank);
        }
        request.hasLowBoundsPointer = (lowBounds != nullptr);
        newParameterizedArrayRequests.push_back(std::move(request));
        return newParameterizedArrayResult;
    }

    // Records the text of the call with its explicit length.
    HRESULT STDMETHODCALLTYPE NewStringWithLength(LPCWSTR string, UINT uiLength) override
    {
        if (string == nullptr)
        {
            return E_INVALIDARG;
        }

        newStringRequests.push_back(NewStringRequest{WSTRING(string, string + uiLength), true});
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE RudeAbort() override
    {
        return E_NOTIMPL;
    }

    // -------------------------------------------------------------------------
    // Results returned by the double
    // -------------------------------------------------------------------------

    // The value that CreateValue() and CreateValueForType() report, or nullptr for an eval that cannot create the
    // value.
    ICorDebugValue *pCreatedValue{nullptr};

    // The result of CallParameterizedFunction(), which stops the eval setup of the caller.
    HRESULT callParameterizedFunctionResult{S_OK};

    // The result of NewParameterizedObject().
    HRESULT newParameterizedObjectResult{S_OK};

    // The result of NewParameterizedArray(), which stops the eval setup of the caller.
    HRESULT newParameterizedArrayResult{S_OK};

    // -------------------------------------------------------------------------
    // Calls recorded by the double
    // -------------------------------------------------------------------------

    // The requests of CreateValue(), in call order.
    std::vector<CreateValueRequest> createValueRequests;

    // The types passed to CreateValueForType(), in call order.
    std::vector<ICorDebugType *> createValueForTypeRequests;

    // The requests of CallParameterizedFunction(), in call order.
    std::vector<CallParameterizedFunctionRequest> callParameterizedFunctionRequests;

    // The requests of NewParameterizedObject(), in call order.
    std::vector<NewParameterizedObjectRequest> newParameterizedObjectRequests;

    // The requests of NewParameterizedObjectNoConstructor(), in call order.
    std::vector<NewParameterizedObjectNoConstructorRequest> newParameterizedObjectNoConstructorRequests;

    // The requests of NewParameterizedArray(), in call order.
    std::vector<NewParameterizedArrayRequest> newParameterizedArrayRequests;

    // The requests of NewString() and NewStringWithLength(), in call order.
    std::vector<NewStringRequest> newStringRequests;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Type of a fake debuggee. The eval exec helpers read the element type and the class of a type, pass the type to the
// eval as the type of a value and as the type parameter of a generic type, and rely on the type parameters that the
// evaluation metadata helpers enumerate for it.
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

    // Counts the request and reports the configured element type of the type.
    HRESULT STDMETHODCALLTYPE GetType(CorElementType *ty) override
    {
        ++getTypeCalls;

        if (ty == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getTypeResult))
        {
            return getTypeResult;
        }

        *ty = elemType;
        return S_OK;
    }

    // Reports the configured class of the type.
    HRESULT STDMETHODCALLTYPE GetClass(ICorDebugClass **ppClass) override
    {
        if (ppClass == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppClass = nullptr;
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

    // Result of GetType() that a test can force to fail.
    HRESULT getTypeResult{S_OK};

    // The number of GetType() calls.
    size_t getTypeCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Class of a fake debuggee. The eval exec helpers pass the class to the eval when they create a value or an object of
// the class, and read the parameterized type of the class when they build the System.Array type of an array default
// value.
class FakeClass final : public ICorDebugClass, public ICorDebugClass2
{
  public:

    // A request of ICorDebugClass2::GetParameterizedType(). The type arguments are copied from the array of the
    // caller, and `hasTypeArgsPointer` reports whether the caller passed the array.
    struct GetParameterizedTypeRequest
    {
        CorElementType elemType{ELEMENT_TYPE_MAX};
        bool hasTypeArgsPointer{false};
        std::vector<ICorDebugType *> typeArgs;
    };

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

        if (riid == IID_ICorDebugClass2 && supportClass2)
        {
            *ppvObject = static_cast<ICorDebugClass2 *>(this);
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

    // Reports the configured module of the class.
    HRESULT STDMETHODCALLTYPE GetModule(ICorDebugModule **ppModule) override
    {
        if (ppModule == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppModule = nullptr;
        if (pModule == nullptr)
        {
            return E_FAIL;
        }

        *ppModule = pModule;
        pModule->AddRef();
        return S_OK;
    }

    // Reports the configured token of the class.
    HRESULT STDMETHODCALLTYPE GetToken(mdTypeDef *pTypeDef) override
    {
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

    // ICorDebugClass2

    // Records the request and reports the configured parameterized type of the class.
    HRESULT STDMETHODCALLTYPE GetParameterizedType(CorElementType elementType, ULONG32 nTypeArgs,
                                                   ICorDebugType **ppTypeArgs, ICorDebugType **ppType) override
    {
        GetParameterizedTypeRequest request;
        request.elemType = elementType;
        request.hasTypeArgsPointer = (ppTypeArgs != nullptr);
        if (ppTypeArgs != nullptr && nTypeArgs > 0)
        {
            request.typeArgs.assign(ppTypeArgs, ppTypeArgs + nTypeArgs);
        }
        getParameterizedTypeRequests.push_back(std::move(request));

        if (ppType == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppType = nullptr;
        if (pParameterizedType == nullptr)
        {
            return E_FAIL;
        }

        *ppType = pParameterizedType;
        pParameterizedType->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetJMCStatus(BOOL /*bIsJustMyCode*/) override
    {
        return E_NOTIMPL;
    }

    // The module of the class, reported by GetModule().
    ICorDebugModule *pModule{nullptr};

    // The token of the class, reported by GetToken().
    mdTypeDef token{mdTypeDefNil};

    // The parameterized type of the class, reported by GetParameterizedType().
    ICorDebugType *pParameterizedType{nullptr};

    // Whether QueryInterface() reports the parameterized type interface of the class.
    bool supportClass2{true};

    // The requests of GetParameterizedType(), in call order.
    std::vector<GetParameterizedTypeRequest> getParameterizedTypeRequests;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Module of a fake debuggee. The eval exec helpers resolve the class of a type token through the module and read the
// metadata import of the module to resolve the names of the type references, so the module reports the class and the
// metadata import that the test configured.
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

    // Records the request and reports the configured class of the module.
    HRESULT STDMETHODCALLTYPE GetClassFromToken(mdTypeDef typeDef, ICorDebugClass **ppClass) override
    {
        classFromTokenRequests.push_back(typeDef);

        if (ppClass == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppClass = nullptr;
        if (FAILED(getClassFromTokenResult))
        {
            return getClassFromTokenResult;
        }

        if (pClass == nullptr)
        {
            return E_FAIL;
        }

        *ppClass = pClass;
        pClass->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ICorDebugModuleBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE
    GetEditAndContinueSnapshot(ICorDebugEditAndContinueSnapshot ** /*ppEditAndContinueSnapshot*/) override
    {
        return E_NOTIMPL;
    }

    // Counts the request and reports the configured metadata import of the module.
    HRESULT STDMETHODCALLTYPE GetMetaDataInterface(REFIID riid, IUnknown **ppObj) override
    {
        ++getMetaDataInterfaceCalls;

        if (ppObj == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppObj = nullptr;
        if (FAILED(getMetaDataInterfaceResult))
        {
            return getMetaDataInterfaceResult;
        }

        if (pMetaDataImport == nullptr || riid != IID_IMetaDataImport)
        {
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

    // The class of a type token, reported by GetClassFromToken().
    ICorDebugClass *pClass{nullptr};

    // The metadata import of the module, reported by GetMetaDataInterface(), or nullptr for a module without
    // metadata.
    IMetaDataImport *pMetaDataImport{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getClassFromTokenResult{S_OK};
    HRESULT getMetaDataInterfaceResult{S_OK};

    // The type tokens passed to GetClassFromToken(), in call order.
    std::vector<mdTypeDef> classFromTokenRequests;

    // The number of GetMetaDataInterface() calls.
    size_t getMetaDataInterfaceCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function of a fake debuggee. The eval exec helpers pass the function to the eval when they call it, and read the
// module of the function to resolve the type token of a literal value.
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

        if (ppModule == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppModule = nullptr;
        if (FAILED(getModuleResult))
        {
            return getModuleResult;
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

    // Result of GetModule() that a test can force to fail.
    HRESULT getModuleResult{S_OK};

    // The number of GetModule() calls.
    size_t getModuleCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Frame of a fake debuggee. The eval exec helpers read the function of the active frame to resolve the module of the
// type token of a literal value, so the frame reports the function that the test configured.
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

    // Reports the configured function of the frame.
    HRESULT STDMETHODCALLTYPE GetFunction(ICorDebugFunction **ppFunction) override
    {
        if (ppFunction == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppFunction = nullptr;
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

    // The function of the frame, reported by GetFunction().
    ICorDebugFunction *pFunction{nullptr};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of a fake debuggee. The eval exec helpers read the active frame of the stopped thread to resolve the module
// of the type token of a literal value, and create the eval object that builds the values and runs the calls, so the
// thread reports the frame and the eval that the test configured.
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

    // Counts the request and reports the configured active frame of the thread.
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

    // Counts the request and reports the configured eval object of the thread.
    HRESULT STDMETHODCALLTYPE CreateEval(ICorDebugEval **ppEval) override
    {
        ++createEvalCalls;

        if (ppEval == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppEval = nullptr;
        if (FAILED(createEvalResult))
        {
            return createEvalResult;
        }

        if (pEval == nullptr)
        {
            return E_FAIL;
        }

        *ppEval = pEval;
        pEval->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    // The active frame of the thread, reported by GetActiveFrame(), or nullptr for a thread without an active frame.
    ICorDebugFrame *pActiveFrame{nullptr};

    // The eval object of the thread, reported by CreateEval().
    ICorDebugEval *pEval{nullptr};

    // Results of the methods that a test can force to fail.
    HRESULT getActiveFrameResult{S_OK};
    HRESULT createEvalResult{S_OK};

    // The number of GetActiveFrame() and CreateEval() calls.
    size_t getActiveFrameCalls{0};
    size_t createEvalCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Metadata import of a fake module. The eval exec helpers resolve the metadata type names of the constant values
// through the metadata import of the module, so the double extends MetadataTestUtil::FakeMetaDataImport with the
// lookup of a type definition by its fully-qualified name. The type references, the type definitions and their names
// are added by the tests.
class FakeMetaDataImport final : public MetadataTestUtil::FakeMetaDataImport
{
  public:

    // Adds a type definition with the given fully-qualified name and returns its token.
    mdTypeDef AddNamedTypeDef(const WSTRING &name)
    {
        const mdTypeDef token = AddTypeDef(name);
        typeDefsByName.emplace(name, token);
        return token;
    }

    // Looks up the type definition by its fully-qualified name, the same way as the metadata API reports a type
    // definition that the metadata of the module declares. The types of other modules are not declared here, so the
    // call fails for them, the same way as the metadata API fails for a type of another module.
    HRESULT STDMETHODCALLTYPE FindTypeDefByName(LPCWSTR szTypeDef, mdToken tkEnclosingClass, mdTypeDef *ptd) override
    {
        if (szTypeDef == nullptr || ptd == nullptr)
        {
            return E_INVALIDARG;
        }

        if (tkEnclosingClass != mdTypeDefNil)
        {
            return E_INVALIDARG;
        }

        if (FAILED(findTypeDefByNameResult))
        {
            return findTypeDefByNameResult;
        }

        const auto findIt = typeDefsByName.find(szTypeDef);
        if (findIt == typeDefsByName.cend())
        {
            return E_FAIL;
        }

        *ptd = findIt->second;
        return S_OK;
    }

    // Result of FindTypeDefByName() that a test can force to fail.
    HRESULT findTypeDefByNameResult{S_OK};

    // The tokens of the type definitions, keyed by their fully-qualified names.
    std::map<WSTRING, mdTypeDef> typeDefsByName;
};

} // namespace EvalExecTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_EVALEXEC_TEST_UTIL_H
