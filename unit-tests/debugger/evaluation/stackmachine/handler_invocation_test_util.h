// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_HANDLER_INVOCATION_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_HANDLER_INVOCATION_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the method invocation and object
// creation handler tests (src/debugger/evaluation/stackmachine/handler_invocation.cpp).
//
// The invocation handler evaluates the method invocation (`a.Calc(1)`) and the object creation (`new Point(1, 2)`)
// of an expression. It takes the argument values and the entry that the call is bound to from the evaluation stack,
// resolves the identifiers of that entry into a value or into a type, walks the methods of the resolved type for the
// method whose name, generic arity and arguments match the call, and calls the found method or constructor through
// the evaluation exec helpers. The handler works on the values and the exact types of the debuggee and boxes a value
// of a built-in value type before it walks the methods, so the values of the debuggee are served by the FakeValue
// double below: a test sets up the element type, the exact type and the bytes of a value and checks what the handler
// read from the value.
//
// The stack machine helpers, the evaluation debug info helpers, the evaluation metadata helpers, the eval resolver,
// the walkers, the evaluation exec helpers, the system types layer and the evaluation value helpers that the handler
// calls are replaced by the doubles of handler_invocation_test_stub.cpp: they record the calls of the handler in
// InvocationStub and return the results stored there, so a test configures the value or the type of the stack
// entries, the resolution results of the identifier lists, the methods that the walks offer and the results of the
// calls, and checks which layers the handler called, with which arguments and in which order.
//
// The value or the type of a stack entry is looked up by the identifier of the entry. A failed lookup writes the
// configured message into the output of the evaluation, the same way as the resolver reports a name that the
// debuggee does not declare. The identifier lists that the handler passes to the resolver are keyed by the
// identifiers joined with '.' (see JoinIdentifiers()), for example `this` or `Ns.MyClass`. The imports and the
// aliases of the current frame are configured as a whole, since the handler collects them from the debug info layer
// with a single call.
//
// The types, the functions and the threads of the debuggee are served by the doubles of
// unit-tests/metadata/helpers_test_util.h, which the other test suites share.
//
// The handler and the doubles of its tests are compiled with the stack machine, the evaluation debug info helpers,
// the evaluation metadata helpers, the eval resolver, the evaluation exec helpers, the system types layer and the
// evaluation value helpers renamed (see unit-tests/CMakeLists.txt), which lets the real handler and the doubles of
// its tests be linked into the test executable together with the doubles of the other test suites. The metadata
// helpers (MetadataHelpers) are not renamed: the name helpers that the handler calls are the real ones.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the member
// variables of a double are public, so a test sets up the debuggee directly and checks what the handler requested.
// The doubles keep the reference count of the object, but they are never destroyed by a release of the last
// reference, so a test can keep using them. The interface methods that the handler and the tests do not use return
// E_NOTIMPL; a method that reports a value that the test did not configure fails, the same way as the managed
// debugging API fails a request that the debuggee cannot satisfy.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "debuginfo/pdb.h"
#include "metadata/sigparse.h"
#include "types/types.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace InvocationTestUtil
{

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::SigElementType;
using DNCDbg::SystemTypes::SystemType;

// Joins the identifiers with '.', which is the key of the resolution results and of the recorded resolver requests.
std::string JoinIdentifiers(const std::vector<std::string> &identifiers);

// The state of the test doubles of the method invocation and object creation handler tests. The doubles of the
// layers that the handler calls record the calls of the handler here and return the results stored here, so a test
// configures the results it needs and checks which layers the handler called, with which arguments and in which
// order.
struct InvocationStub
{
    // The value that GetFrontStackEntryValue() reports for a stack entry and the result that the request can fail
    // with.
    struct FrontValue
    {
        ICorDebugValue *pValue{nullptr};
        HRESULT hr{S_OK};
    };

    // The type that GetFrontStackEntryType() reports for a stack entry and the result that the request can fail with.
    struct FrontType
    {
        ICorDebugType *pType{nullptr};
        HRESULT hr{S_OK};
    };

    // The value that DereferenceAndUnboxValue() reports for a value and the result that the request can fail with.
    struct Dereference
    {
        ICorDebugValue *pValue{nullptr};
        HRESULT hr{S_OK};
    };

    // The managed type name and the element type that GetArgData() reports for a value, and the result that the
    // request can fail with. The method matching compares the managed type name and the element type with the
    // arguments of the method signature.
    struct ArgData
    {
        std::string metadataTypeName;
        CorElementType elemType{ELEMENT_TYPE_MAX};
        HRESULT hr{S_OK};
    };

    // The value or the type that ResolveIdentifiers() reports for an identifier list, and the result that the
    // request can fail with. A value means that the identifiers are resolved into an object (an instance lookup), and
    // a type means that they are resolved into a type (a static lookup).
    struct Resolution
    {
        ICorDebugValue *pValue{nullptr};
        ICorDebugType *pType{nullptr};
        HRESULT hr{S_OK};
    };

    // A method that WalkMethods() or WalkExtensionMethods() offers to the handler: whether the method is static, its
    // metadata name, the arguments of its signature, the number of its generic parameters and the function that the
    // getFunction callback reports.
    struct Method
    {
        bool isStatic{false};
        std::string methodName;
        std::vector<SigElementType> methodArgs;
        uint32_t genericParamCount{0};
        ICorDebugFunction *pFunction{nullptr};
    };

    // A request of GetFrontStackEntryValue(): the identifier of the front stack entry, the size of the stack at the
    // time of the request and whether the caller asked for the setter data of the entry.
    struct FrontValueRequest
    {
        std::string identifier;
        size_t stackSize{0};
        bool receivesSetterData{false};
    };

    // A request of GetFrontStackEntryType(): the identifier of the front stack entry and the size of the stack at the
    // time of the request.
    struct FrontTypeRequest
    {
        std::string identifier;
        size_t stackSize{0};
    };

    // A request of ResolveIdentifiers(): the identifiers to resolve, the value that the identifiers are resolved as
    // members of, the format specifier of the evaluation and whether the caller asked for the value and for the type.
    struct ResolveRequest
    {
        std::vector<std::string> identifiers;
        ICorDebugValue *pForcedThisValue{nullptr};
        FormatSpecifier specifier{FormatSpecifier::None};
        bool receivesValue{false};
        bool receivesType{false};
    };

    // A request of GetFQDisplayTypeName() for the current frame: the thread and the frame level of the evaluation.
    struct EnclosingTypeRequest
    {
        ICorDebugThread *pThread{nullptr};
        FrameLevel frameLevel;
    };

    // A request of WalkMethods(): the walked type, the walk parameters of the request, and the number of methods that
    // the callback was offered and the number of getFunction calls that it made.
    struct WalkMethodsRequest
    {
        ICorDebugType *pInputType{nullptr};
        bool walkBaseType{false};
        bool receivesResultType{false};
        size_t callbackCalls{0};
        size_t getFunctionCalls{0};
    };

    // A request of WalkExtensionMethods(): the walked type, the element type of the walked value, and the number of
    // methods that the callback was offered and the number of getFunction calls that it made.
    struct WalkExtensionMethodsRequest
    {
        ICorDebugType *pInputType{nullptr};
        CorElementType elemType{ELEMENT_TYPE_MAX};
        size_t callbackCalls{0};
        size_t getFunctionCalls{0};
    };

    // A request of CallFunction(): the thread, the function and the type of the call, whether the caller passed the
    // method generic types, the passed method generic types, the argument values and the format specifier. The first
    // argument value is the object of an instance call.
    struct CallFunctionRequest
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugFunction *pFunction{nullptr};
        ICorDebugType *pArgType{nullptr};
        bool hasMethodGenericTypes{false};
        std::vector<ICorDebugType *> methodGenericTypes;
        std::vector<ICorDebugValue *> argValues;
        uint32_t argsValueCount{0};
        FormatSpecifier specifier{FormatSpecifier::None};
    };

    // A request of CreateValueType(): the thread, the class of the created value and the value data that the caller
    // passed, if any. The data is copied only when the test configures its size (see valueDataSize), since the double
    // cannot know how many bytes are valid at the passed pointer.
    struct CreateValueTypeRequest
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugClass *pClass{nullptr};
        bool hasValueData{false};
        std::vector<uint8_t> valueData;
    };

    // A request of CallConstructor(): the thread, the constructor, the type arguments of the constructed type and
    // whether the caller passed them, the argument values and their count.
    struct CallConstructorRequest
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugFunction *pFunction{nullptr};
        bool hasTypeParams{false};
        std::vector<ICorDebugType *> typeParams;
        std::vector<ICorDebugValue *> argValues;
        uint32_t argsValueCount{0};
    };

    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The values of the stack entries that GetFrontStackEntryValue() reports, keyed by the identifier of the entry.
    std::map<std::string, FrontValue> frontValues;

    // The message that a failed GetFrontStackEntryValue() writes into the output of the evaluation, or an empty
    // string for a failure without a message.
    std::string frontValueMessage;

    // The types of the stack entries that GetFrontStackEntryType() reports, keyed by the identifier of the entry.
    std::map<std::string, FrontType> frontTypes;

    // The message that a failed GetFrontStackEntryType() writes into the output of the evaluation, or an empty string
    // for a failure without a message.
    std::string frontTypeMessage;

    // The values that DereferenceAndUnboxValue() reports, keyed by the value to dereference.
    std::map<ICorDebugValue *, Dereference> dereferences;

    // The argument data that GetArgData() reports, keyed by the value.
    std::map<ICorDebugValue *, ArgData> argData;

    // The results that ResolveIdentifiers() reports, keyed by the identifiers joined with '.' (see
    // JoinIdentifiers()).
    std::map<std::string, Resolution> resolutions;

    // The imports and the aliases that GetImportsAndAliases() reports for the current frame.
    DNCDbg::PDB::ImportsAndAliases imports;

    // The display type name and the "have this" flag that GetFQDisplayTypeName() reports for the current frame, and
    // the result that the request can fail with.
    std::string enclosingDisplayTypeName;
    bool enclosingHaveThis{false};
    HRESULT getFQDisplayTypeNameResult{S_OK};

    // The element types that GetSigElementTypeByDisplayTypeName() reports, keyed by the display type name. A display
    // type name without a configured element type is reported as a class named by the display type name, the same
    // way as the real helper keeps the name of a type that it cannot resolve.
    std::map<std::string, SigElementType> sigElementTypes;

    // The type parameters that EnumerateTypeParameters() appends to the list of the caller.
    std::vector<ICorDebugType *> typeParameters;

    // The classes that GetClass() reports, keyed by the system type and by the built-in element type of the class.
    std::map<SystemType, ICorDebugClass *> systemClasses;
    std::map<CorElementType, ICorDebugClass *> elementClasses;

    // The methods that WalkMethods() offers to the handler and the methods that WalkExtensionMethods() offers, in
    // the order the walks visit them, and the results that the walks can fail with.
    std::vector<Method> methods;
    HRESULT walkMethodsResult{S_OK};
    std::vector<Method> extensionMethods;
    HRESULT walkExtensionMethodsResult{S_OK};

    // The type that WalkMethods() reports as the type of the matched method, or nullptr to report the walked type
    // itself.
    ICorDebugType *pWalkResultType{nullptr};

    // The results that the calls and the value creation report, and the results that each of them can fail with.
    ICorDebugValue *pCallResult{nullptr};
    HRESULT callFunctionResult{S_OK};
    ICorDebugValue *pCreatedValue{nullptr};
    HRESULT createValueTypeResult{S_OK};
    ICorDebugValue *pConstructorResult{nullptr};
    HRESULT callConstructorResult{S_OK};

    // The number of bytes of the value data that CreateValueType() copies into the recorded request, or zero to not
    // copy the data at all.
    size_t valueDataSize{0};

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The requests of GetFrontStackEntryValue(), in call order.
    std::vector<FrontValueRequest> frontValueRequests;

    // The requests of GetFrontStackEntryType(), in call order.
    std::vector<FrontTypeRequest> frontTypeRequests;

    // The values whose dereference DereferenceAndUnboxValue() requested, in call order.
    std::vector<ICorDebugValue *> dereferenceRequests;

    // The values whose argument data GetArgData() requested, in call order.
    std::vector<ICorDebugValue *> argDataRequests;

    // The requests of ResolveIdentifiers(), in call order.
    std::vector<ResolveRequest> resolveRequests;

    // The frame level of every request of GetImportsAndAliases(), in call order.
    std::vector<FrameLevel> importsRequests;

    // The requests of GetFQDisplayTypeName() for the current frame, in call order.
    std::vector<EnclosingTypeRequest> enclosingTypeRequests;

    // The display type names whose element type GetSigElementTypeByDisplayTypeName() requested, in call order.
    std::vector<std::string> sigElementTypeRequests;

    // The types whose type parameters EnumerateTypeParameters() requested, in call order.
    std::vector<ICorDebugType *> enumerateTypeParametersRequests;

    // The system types and the built-in element types whose class GetClass() requested, in call order.
    std::vector<SystemType> systemClassRequests;
    std::vector<CorElementType> elementClassRequests;

    // The walks of WalkMethods() and WalkExtensionMethods(), in call order.
    std::vector<WalkMethodsRequest> walkMethodsRequests;
    std::vector<WalkExtensionMethodsRequest> walkExtensionMethodsRequests;

    // The calls of CallFunction(), CallConstructor() and CreateValueType(), in call order.
    std::vector<CallFunctionRequest> callFunctionRequests;
    std::vector<CallConstructorRequest> callConstructorRequests;
    std::vector<CreateValueTypeRequest> createValueTypeRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the handler calls the layers
// that the doubles replace through their free functions.
InvocationStub &GetStub();

// The ICorDebugGenericValue interface of a fake value. The handler reads the bytes of a value of a built-in value
// type through this interface before it boxes the value, so the double serves the configured bytes of the value and
// records the requests. The methods of ICorDebugValue that the double inherits are not used through this interface.
class FakeGenericValue final : public ICorDebugGenericValue
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == MetadataTestUtil::unknownIid || riid == IID_ICorDebugGenericValue)
        {
            *ppvObject = static_cast<ICorDebugGenericValue *>(this);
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

    // ICorDebugGenericValue

    // Counts the request and copies the configured bytes of the value into the buffer of the caller.
    HRESULT STDMETHODCALLTYPE GetValue(void *pTo) override
    {
        ++getValueCalls;

        if (FAILED(getValueResult))
        {
            return getValueResult;
        }

        if (pTo == nullptr || pValueBytes == nullptr)
        {
            return E_INVALIDARG;
        }

        std::copy(pValueBytes->cbegin(), pValueBytes->cend(), static_cast<uint8_t *>(pTo));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetValue(void * /*pFrom*/) override
    {
        return E_NOTIMPL;
    }

    // The bytes of the value that GetValue() copies into the buffer of the caller, owned by the fake value that this
    // interface belongs to.
    const std::vector<uint8_t> *pValueBytes{nullptr};

    // The result that GetValue() can fail with, and the number of GetValue() calls.
    HRESULT getValueResult{S_OK};
    size_t getValueCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Value of a fake debuggee. The invocation handler reads the element type of a value, the exact type of a value
// through the value type interface and, for a value of a built-in value type, the bytes of the value through the
// generic value interface. The double reports the configured element type, the exact type and the bytes and records
// the requests.
class FakeValue final : public ICorDebugValue, public ICorDebugValue2
{
  public:

    FakeValue()
    {
        genericValue.pValueBytes = &valueBytes;
    }

    // The generic value interface points to the bytes of the double, so the double is not copyable or movable.
    virtual ~FakeValue() = default;
    FakeValue(FakeValue &&) = delete;
    FakeValue(const FakeValue &) = delete;
    FakeValue &operator=(FakeValue &&) = delete;
    FakeValue &operator=(const FakeValue &) = delete;

    // Returns the ICorDebugValue interface of the object. The double implements the value interface and the value type
    // interface directly, so the pointer is taken from the object itself.
    [[nodiscard]] ICorDebugValue *AsValue() noexcept
    {
        return static_cast<ICorDebugValue *>(this);
    }

    // Returns the ICorDebugValue2 interface of the object, which reports the exact type of the value.
    [[nodiscard]] ICorDebugValue2 *AsValue2() noexcept
    {
        return static_cast<ICorDebugValue2 *>(this);
    }

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == MetadataTestUtil::unknownIid || riid == IID_ICorDebugValue)
        {
            *ppvObject = AsValue();
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugValue2 && supportValue2)
        {
            *ppvObject = AsValue2();
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugGenericValue && supportGenericValue)
        {
            *ppvObject = static_cast<ICorDebugGenericValue *>(&genericValue);
            genericValue.AddRef();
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

    // Counts the request and reports the configured element type of the value.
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

    // Counts the request and reports the configured size of the value, which is the number of the configured bytes.
    HRESULT STDMETHODCALLTYPE GetSize(ULONG32 *pSize) override
    {
        ++getSizeCalls;

        if (pSize == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getSizeResult))
        {
            return getSizeResult;
        }

        *pSize = static_cast<ULONG32>(valueBytes.size());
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

    // ICorDebugValue2

    // Counts the request and reports the configured exact type of the value. A value without a configured exact type
    // fails the request, the same way as the managed debugging API fails the type request for a value without a type.
    HRESULT STDMETHODCALLTYPE GetExactType(ICorDebugType **ppType) override
    {
        ++getExactTypeCalls;

        if (ppType == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getExactTypeResult))
        {
            return getExactTypeResult;
        }

        if (pExactType == nullptr)
        {
            return E_FAIL;
        }

        *ppType = pExactType;
        pExactType->AddRef();
        return S_OK;
    }

    // The element type of the value, as reported by GetType(), and the exact type of the value, as reported by
    // GetExactType().
    CorElementType elemType{ELEMENT_TYPE_MAX};
    ICorDebugType *pExactType{nullptr};

    // The bytes of the value, as reported by GetSize() and GetValue() of the generic value interface.
    std::vector<uint8_t> valueBytes;

    // Whether QueryInterface() reports the ICorDebugValue2 and the ICorDebugGenericValue interfaces. A test clears the
    // flag to model a value whose exact type or whose bytes the handler cannot read.
    bool supportValue2{true};
    bool supportGenericValue{false};

    // The generic value interface of the value.
    FakeGenericValue genericValue;

    // Results of the methods that a test can force to fail.
    HRESULT getTypeResult{S_OK};
    HRESULT getSizeResult{S_OK};
    HRESULT getExactTypeResult{S_OK};

    // The number of GetType(), GetSize() and GetExactType() calls.
    size_t getTypeCalls{0};
    size_t getSizeCalls{0};
    size_t getExactTypeCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace InvocationTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_HANDLER_INVOCATION_TEST_UTIL_H
