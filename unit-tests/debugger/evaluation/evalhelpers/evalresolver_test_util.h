// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_EVALRESOLVER_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_EVALRESOLVER_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the eval resolver tests
// (src/debugger/evaluation/evalhelpers/evalresolver.cpp).
//
// The eval resolver resolves the identifiers of an expression against the frame of the stopped thread: the stack
// variables, "this" and its members, the pseudo-variables ($exception, $pid, $tid), and the static members of the
// nested classes of the current class and of the types that the metadata layer resolves. It takes the frames through
// the frames layer, the imports and the aliases through the eval debug info helpers, the display type name of the
// current frame, the modules and the types through the evaluation metadata helpers, the identifiers of the display
// type names through the metadata helpers, and walks the stack variables and the members of the values and of the
// types through the walkers.
//
// The doubles below serve the debuggee and the managed debugging API that the resolver calls:
// - FakeThread is the thread of the stopped debuggee: it reports the current exception, the process and the thread
//   ID, and creates the eval object that the values of the pseudo-variables are created with;
// - FakeProcess is the process of the thread: it reports the process ID;
// - FakeEval is the eval object of the thread: it records the value creation requests and reports the created value;
// - FakeValue is the value of the debuggee: it receives the raw bytes that the resolver writes through
//   ICorDebugGenericValue::SetValue(), so a test checks the value of a pseudo-variable that the resolver built;
// - FakeType is the type of the debuggee, which a test passes as the type that a lookup reports and as the type
//   whose static members are walked;
// - FakeFunction and FakeFrame are the setter function and the frame of the debuggee;
// - FakeModule is the module of the debuggee, which a test configures as the module of the type lookups.
//
// The layers below the resolver - the frames layer, the eval debug info helpers, the evaluation metadata helpers, the
// metadata helpers and the walkers - are replaced by the doubles of evalresolver_test_stub.cpp, which record the
// requests in EvalResolverStub and return the results stored there, so a test configures the results it needs and
// checks which layers the resolver called, with which arguments and in which order. The FindType() double resolves
// the identifier paths that a test adds to the stub. The FindTypeModule() double can replace the identifiers that it
// is given, the same way as the real helper expands the aliases and the imports of the debuggee.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the member
// variables of a double are public, so a test sets up the debuggee directly and checks what the resolver requested.
// The doubles keep the reference count of the object, but they are never destroyed by a release of the last
// reference, so a test can keep using them. The interface methods that the resolver does not use return E_NOTIMPL.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "debuginfo/pdb.h"
#include "types/types.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace EvalResolverTestUtil
{

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;

using MetadataTestUtil::unknownIid;

// -----------------------------------------------------------------------------
// Stub state
// -----------------------------------------------------------------------------

// The state of the test doubles of the eval resolver tests. The doubles of the layers that the resolver calls record
// the requests of the resolver here and return the results stored here, so a test configures the results it needs
// and checks which layers the resolver called, with which arguments and in which order.
struct EvalResolverStub
{
    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The result of GetFrameAt() and the frame that the frames layer reports. A request without a configured frame
    // reports a null frame, which the resolver treats as a failed lookup.
    HRESULT getFrameAtResult{S_OK};
    ICorDebugFrame *pFoundFrame{nullptr};

    // The imports and the aliases that GetImportsAndAliases() reports for the code point of the frame.
    DNCDbg::PDB::ImportsAndAliases imports;

    // The result of GetFQDisplayRealCodeTypeName() and the display type name that the helper reports for the frame.
    // Like the real helper, the name is cleared before the result is checked, so a failed call reports an empty name.
    HRESULT realCodeTypeNameResult{S_OK};
    std::string realCodeTypeName;

    // The identifiers that SplitFQDisplayTypeName() reports for the display type name.
    std::vector<std::string> classIdentifiers;

    // The result of FindTypeModule(), the module that the lookup reports and the identifiers that replace the ones
    // passed to the lookup, the same way as the real helper expands the aliases of the imports. An empty replacement
    // list keeps the identifiers of the caller.
    HRESULT findTypeModuleResult{S_OK};
    ICorDebugModule *pModule{nullptr};
    std::vector<std::string> findTypeModuleReplacedIdentifiers;

    // A response of FindType() for an identifier path.
    struct FindTypeResponse
    {
        // The number of leading identifiers of the path that the type covers, reported as the next identifier of the
        // caller.
        int consumedIdentifiers{0};

        // The type that the lookup reports.
        ICorDebugType *pType{nullptr};
    };

    // The result of FindType() for the identifier paths that are not in `findTypes`.
    HRESULT findTypeDefaultResult{E_FAIL};

    // The responses of FindType(), keyed by the identifier path that the lookup is given.
    std::map<std::vector<std::string>, FindTypeResponse> findTypes;

    // The result of WalkStackVars().
    HRESULT walkStackVarsResult{S_OK};

    // A variable that the stack walk offers to the callback, i.e. a local variable, an argument or "this".
    struct StackVariable
    {
        // The name of the variable.
        std::string name;

        // The value that the getValue callback reports, or nullptr for a variable whose value is not available.
        ICorDebugValue *pValue{nullptr};

        // The result of the getValue callback, reported before the value is set.
        HRESULT getValueResult{S_OK};

        // The fallback display type name that the getValue callback reports for the value.
        std::string fallbackTypeName;
    };

    // The variables that the stack walk offers to the callback, in the order the walk offers them.
    std::vector<StackVariable> stackVariables;

    // The results of WalkMembers() and WalkStaticMembers(), reported before the callback is called.
    HRESULT walkMembersResult{S_OK};
    HRESULT walkStaticMembersResult{S_OK};

    // A member that the member walk or the static member walk offers to the callback, i.e. a field or a property.
    struct Member
    {
        // The name of the member.
        std::string name;

        // The value that the getValue callback reports, or nullptr for a member whose value is not available.
        ICorDebugValue *pValue{nullptr};

        // The result of the getValue callback, reported before the value is set.
        HRESULT getValueResult{S_OK};

        // The fallback display type name that the getValue callback reports for the value.
        std::string fallbackTypeName;

        // Whether the member is static. The static member walk offers only static members, so the flag changes the
        // members that the member walk offers.
        bool isStatic{false};

        // The type that declares the member, reported as the first argument of the callback.
        ICorDebugType *pDeclaringType{nullptr};

        // Whether the walk reports setter data for the member, i.e. the member is a property. A field has no setter
        // data.
        bool isProperty{false};

        // The instance value, the property type and the setter function of the setter data of a property. A static
        // property has no instance value, and a property without a setter has no setter function.
        ICorDebugValue *pThisValue{nullptr};
        ICorDebugType *pPropertyType{nullptr};
        ICorDebugFunction *pSetterFunction{nullptr};
    };

    // The members that the member walk offers for a value. A value without a member list has no members.
    struct MemberList
    {
        // The value whose members the list describes.
        ICorDebugValue *pValue{nullptr};

        // The members, in the order the walk offers them to the callback.
        std::vector<Member> members;
    };

    // The member lists of the values of the debuggee.
    std::vector<MemberList> memberLists;

    // The static members that the static member walk offers for a type. A type without a static member list has no
    // static members.
    struct StaticMemberList
    {
        // The type whose static members the list describes.
        ICorDebugType *pType{nullptr};

        // The static members, in the order the walk offers them to the callback.
        std::vector<Member> members;
    };

    // The static member lists of the types of the debuggee.
    std::vector<StaticMemberList> staticMemberLists;

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The arguments of GetFrameAt(), in call order.
    struct GetFrameAtRequest
    {
        ICorDebugThread *pThread{nullptr};
        FrameLevel frameLevel{0};
    };

    // The requests of GetFrameAt(), in call order.
    std::vector<GetFrameAtRequest> getFrameAtRequests;

    // The arguments of GetImportsAndAliases(), in call order.
    struct ImportsRequest
    {
        ICorDebugThread *pThread{nullptr};
        FrameLevel frameLevel{0};
    };

    // The requests of GetImportsAndAliases(), in call order.
    std::vector<ImportsRequest> importsRequests;

    // The frames passed to GetFQDisplayRealCodeTypeName(), in call order.
    std::vector<ICorDebugFrame *> realCodeTypeNameRequests;

    // A request of SplitFQDisplayTypeName(). `receivesRanks` reports whether the caller asked for the array ranks of
    // the display type name.
    struct SplitTypeNameRequest
    {
        std::string displayTypeName;
        bool receivesRanks{false};
    };

    // The requests of SplitFQDisplayTypeName(), in call order.
    std::vector<SplitTypeNameRequest> splitTypeNameRequests;

    // A request of FindTypeModule(). `importsEmpty` reports whether the caller passed an empty imports and aliases
    // list.
    struct FindTypeModuleRequest
    {
        std::vector<std::string> identifiers;
        ICorDebugThread *pThread{nullptr};
        bool importsEmpty{false};
    };

    // The requests of FindTypeModule(), in call order.
    std::vector<FindTypeModuleRequest> findTypeModuleRequests;

    // A request of FindType(). `nextIdentifier` is the identifier that the caller starts the lookup from, and
    // `importsEmpty` reports whether the caller passed an empty imports and aliases list.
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

    // The arguments of WalkStackVars(), in call order, the names that the walk offered to the callback and the number
    // of the getValue calls of the walk.
    struct WalkStackVarsCall
    {
        ICorDebugThread *pThread{nullptr};
        FrameLevel frameLevel{0};
        std::vector<std::string> offeredNames;
        size_t getValueCalls{0};
    };

    // The requests of WalkStackVars(), in call order.
    std::vector<WalkStackVarsCall> walkStackVarsCalls;

    // The arguments of WalkMembers(), in call order, the names that the walk offered to the callback and the number of
    // the getValue calls of the walk.
    struct WalkMembersCall
    {
        ICorDebugValue *pInputValue{nullptr};
        ICorDebugThread *pThread{nullptr};
        FrameLevel frameLevel{0};
        bool provideSetterData{false};
        FormatSpecifier specifier{FormatSpecifier::None};
        std::vector<std::string> offeredNames;
        size_t getValueCalls{0};
    };

    // The requests of WalkMembers(), in call order.
    std::vector<WalkMembersCall> walkMembersCalls;

    // The arguments of WalkStaticMembers(), in call order, the names that the walk offered to the callback and the
    // number of the getValue calls of the walk.
    struct WalkStaticMembersCall
    {
        ICorDebugType *pInputType{nullptr};
        ICorDebugThread *pThread{nullptr};
        FrameLevel frameLevel{0};
        bool provideSetterData{false};
        FormatSpecifier specifier{FormatSpecifier::None};
        std::vector<std::string> offeredNames;
        size_t getValueCalls{0};
    };

    // The requests of WalkStaticMembers(), in call order.
    std::vector<WalkStaticMembersCall> walkStaticMembersCalls;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the resolver calls the layers
// that the doubles replace through their free functions.
EvalResolverStub &GetStub();

// -----------------------------------------------------------------------------
// Doubles of the managed debugging API
// -----------------------------------------------------------------------------

// Value of a fake debuggee. The eval resolver fills the value of the $pid and $tid pseudo-variables through the
// generic value interface, and only passes and releases the rest of the values. The `supportGenericValue` flag
// selects whether QueryInterface() reports the generic value interface, so a test builds a value that the resolver
// cannot fill. The generic value interface derives from ICorDebugValue, so the pointer to the value itself is taken
// through the generic value interface.
class FakeValue final : public ICorDebugGenericValue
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

        if (riid == IID_ICorDebugGenericValue && supportGenericValue)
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

    // Counts the request, copies the bytes that the caller writes into `setValueData` and reports the configured
    // result. Like the managed debugging API, the copy is the size of the value, so a test configures `valueSize` for
    // the value kind.
    HRESULT STDMETHODCALLTYPE SetValue(void *pFrom) override
    {
        ++setValueCalls;

        if (pFrom == nullptr)
        {
            return E_INVALIDARG;
        }

        const auto *pBytes = static_cast<const uint8_t *>(pFrom);
        setValueData.assign(pBytes, pBytes + valueSize);
        return setValueResult;
    }

    // The element type of the value, reported by GetType().
    CorElementType elemType{ELEMENT_TYPE_CLASS};

    // The size of the value in bytes, reported by GetSize(). It is also the number of bytes that SetValue() copies,
    // since the managed debugging API copies the whole value.
    uint32_t valueSize{0};

    // Whether QueryInterface() reports the interface that writes the raw bytes of the value.
    bool supportGenericValue{true};

    // The result of SetValue(), reported after the bytes are copied.
    HRESULT setValueResult{S_OK};

    // The number of SetValue() and GetSize() calls.
    size_t setValueCalls{0};
    size_t getSizeCalls{0};

    // The bytes that SetValue() received, `valueSize` bytes long.
    std::vector<uint8_t> setValueData;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Eval object of a fake debuggee. The eval resolver creates the values of the $pid and $tid pseudo-variables through
// the eval object of the stopped thread, so the double records the creation requests and reports the configured
// value, or fails when no value is configured, the same way as an eval that cannot create the value.
class FakeEval final : public ICorDebugEval
{
  public:

    // A request of ICorDebugEval::CreateValue().
    struct CreateValueRequest
    {
        CorElementType elemType{ELEMENT_TYPE_MAX};
        ICorDebugClass *pClass{nullptr};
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

    HRESULT STDMETHODCALLTYPE NewString(LPCWSTR /*string*/) override
    {
        return E_NOTIMPL;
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

    // The value that CreateValue() reports, or nullptr for an eval that cannot create the value.
    ICorDebugValue *pCreatedValue{nullptr};

    // The requests of CreateValue(), in call order.
    std::vector<CreateValueRequest> createValueRequests;

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Type of a fake debuggee. The eval resolver passes the type that a lookup reports to the walkers and to the result
// of the caller, so the double identifies the types of a test, and the walkers doubles match the static members of
// the type by its address.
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

    HRESULT STDMETHODCALLTYPE GetType(CorElementType * /*ty*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetClass(ICorDebugClass ** /*ppClass*/) override
    {
        return E_NOTIMPL;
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

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Function of a fake debuggee. A test configures the function as the setter function of a property, so the double
// keeps the reference count of the setter data of the member walk.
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

    HRESULT STDMETHODCALLTYPE GetModule(ICorDebugModule ** /*ppModule*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetClass(ICorDebugClass ** /*ppClass*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetToken(mdMethodDef * /*pMethodDef*/) override
    {
        return E_NOTIMPL;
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

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Frame of a fake debuggee. The eval resolver takes the frame through the frames layer and asks the evaluation
// metadata helpers for the display type name of the frame, so the double only identifies the frame that the frames
// layer reports and that the evaluation metadata helper receives.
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

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Module of a fake debuggee. The eval resolver passes the module that the type lookup reports to the nested type
// lookups, so the double only identifies the module that the tests configure as the module of the lookups.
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

    HRESULT STDMETHODCALLTYPE
    GetEditAndContinueSnapshot(ICorDebugEditAndContinueSnapshot ** /*ppEditAndContinueSnapshot*/) override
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

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Process of a fake debuggee. The eval resolver reads the process ID of the process of the thread for the $pid
// pseudo-variable, so the double reports the process ID that the test configured.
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

    // Counts the request and reports the configured process ID.
    HRESULT STDMETHODCALLTYPE GetID(DWORD *pdwProcessId) override
    {
        ++getIdCalls;

        if (pdwProcessId == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getIdResult))
        {
            return getIdResult;
        }

        *pdwProcessId = processId;
        return S_OK;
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

    // The process ID reported by GetID().
    DWORD processId{0};

    // Result of GetID() that a test can force to fail.
    HRESULT getIdResult{S_OK};

    // The number of GetID() calls.
    size_t getIdCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of a fake debuggee. The eval resolver reads the current exception and the thread ID of the thread for the
// $exception and $tid pseudo-variables, takes the process of the thread for the $pid pseudo-variable and creates the
// eval object that the values of the pseudo-variables are created with, so the thread reports the objects that the
// test configured.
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

    // Counts the request and reports the configured process of the thread.
    HRESULT STDMETHODCALLTYPE GetProcess(ICorDebugProcess **ppProcess) override
    {
        ++getProcessCalls;

        if (ppProcess == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppProcess = nullptr;
        if (FAILED(getProcessResult))
        {
            return getProcessResult;
        }

        if (pProcess == nullptr)
        {
            return E_FAIL;
        }

        pProcess->AddRef();
        *ppProcess = pProcess;
        return S_OK;
    }

    // Counts the request and reports the configured thread ID.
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

    // Counts the request and reports the configured current exception. Like the managed debugging API, a thread
    // without a thrown exception reports a null exception value.
    HRESULT STDMETHODCALLTYPE GetCurrentException(ICorDebugValue **ppExceptionObject) override
    {
        ++getCurrentExceptionCalls;

        if (ppExceptionObject == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppExceptionObject = nullptr;
        if (FAILED(getCurrentExceptionResult))
        {
            return getCurrentExceptionResult;
        }

        if (pException != nullptr)
        {
            pException->AddRef();
            *ppExceptionObject = pException;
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

    HRESULT STDMETHODCALLTYPE GetActiveFrame(ICorDebugFrame ** /*ppFrame*/) override
    {
        return E_NOTIMPL;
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

        pEval->AddRef();
        *ppEval = pEval;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    // The process of the thread, reported by GetProcess().
    ICorDebugProcess *pProcess{nullptr};

    // The eval object of the thread, reported by CreateEval().
    ICorDebugEval *pEval{nullptr};

    // The exception that the thread has thrown, reported by GetCurrentException(), or nullptr for a thread without a
    // thrown exception.
    ICorDebugValue *pException{nullptr};

    // The thread ID reported by GetID().
    DWORD threadId{0};

    // Results of the methods that a test can force to fail.
    HRESULT getProcessResult{S_OK};
    HRESULT getIdResult{S_OK};
    HRESULT getCurrentExceptionResult{S_OK};
    HRESULT createEvalResult{S_OK};

    // The number of GetProcess(), GetID(), GetCurrentException() and CreateEval() calls.
    size_t getProcessCalls{0};
    size_t getIdCalls{0};
    size_t getCurrentExceptionCalls{0};
    size_t createEvalCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace EvalResolverTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_EVALHELPERS_EVALRESOLVER_TEST_UTIL_H
