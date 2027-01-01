// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_VARIABLES_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_VARIABLES_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the variables tests.
//
// The variables layer reports the scopes of a frame, the variables of a scope, the members of a value and the results
// of the expression evaluation, and assigns the new values to the variables and to the properties of the debuggee.
// It resolves the thread of the process and the current exception of the thread through the managed debugging API,
// walks the stack variables and the members of a value through the walkers, evaluates and assigns the values through
// the expression evaluation and the evaluation helpers, builds the display text of a DebuggerDisplayAttribute
// through the display text builder, prints the values through the value printer and resolves the type names through
// the metadata layer. The doubles below serve that debuggee to the variables layer under test, so a test builds the
// objects it needs:
// - FakeValue reports the element type, the size, the address, the exact type, the raw bytes and the reference
//   address of a value, and the interfaces that the variables layer requests through QueryInterface()
//   (ICorDebugValue2, ICorDebugGenericValue, ICorDebugReferenceValue and ICorDebugHeapValue2), and pins the value
//   through a FakeHandleValue;
// - FakeHandleValue is the pinned handle that ICorDebugHeapValue2::CreateHandle() reports for a heap value;
// - FakeThread reports the current exception of the thread;
// - FakeProcess reports the thread of a thread ID, so the frame of a variables reference resolves to the thread of
//   the debuggee.
//
// The metadata type names are served by the real metadata layer, which is driven by the doubles of
// unit-tests/metadata/ (see metadata_test_util.h and helpers_test_util.h): the exact type of a value is a
// MetadataTestUtil::FakeType that belongs to a MetadataTestUtil::FakeClass and a MetadataTestUtil::FakeModule, whose
// metadata import is a MetadataTestUtil::FakeMetaDataImport.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the
// member variables of a double are public, so a test sets up the debuggee directly and checks what the variables
// layer requested. The doubles keep the reference count of the object, but they are never destroyed by a release of
// the last reference, so a test can keep using them. The interface methods that the variables layer does not use
// return E_NOTIMPL.
//
// The walkers, the format specifier parser, the expression evaluation, the evaluation helpers, the display text
// builder and the value printer are replaced by the doubles of variables_test_stub.cpp, which record the requests of
// the variables layer in VariablesStub and return the results stored there.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/types.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include "unit-tests/metadata/metadata_test_util.h"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

namespace VariablesTestUtil
{

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;

using MetadataTestUtil::FakeType;
using MetadataTestUtil::unknownIid;

// The state of the test doubles of the variables tests. The doubles of the walkers, the format specifier parser, the
// expression evaluation, the evaluation helpers, the display text builder and the value printer record the requests
// of the variables layer here and return the results stored here, so a test sets up the debuggee and checks which
// layers the variables layer called.
struct VariablesStub
{
    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // A member that the member walk offers to the callback, i.e. a field or a property of a value. The member is a
    // field unless `isProperty` is set, since a field has no setter data.
    struct Member
    {
        // The name of the member.
        std::string name;

        // The value that the getValue callback reports, or nullptr for a member whose value is not available.
        ICorDebugValue *pValue{nullptr};

        // The result of the getValue callback, reported before the value is set.
        HRESULT getValueResult{S_OK};

        // The fallback display type name that the getValue callback reports for the value.
        std::string realDisplayTypeName;

        // Whether the member is static.
        bool isStatic{false};

        // The type that declares the member, reported as the type of the owner of the member, or nullptr for a
        // member without an owner type.
        ICorDebugType *pOwnerType{nullptr};

        // The text with `{expression}` parts of the DebuggerDisplayAttribute of the member, or an empty text for a
        // member without the attribute.
        std::string customDisplayTextWithEval;

        // Whether the walk reports setter data for the member, i.e. the member is a property. A field has no setter
        // data, so the variables layer assigns the value of the field itself.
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

    // The member lists of the values of the debuggee. The container is std::deque, so a reference to a member list
    // stays valid when the lists of the other values are added.
    std::deque<MemberList> memberLists;

    // A variable that the stack walk offers to the callback, i.e. a local variable or an argument.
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

    // Results of Walkers::WalkMembers() and Walkers::WalkStackVars(), reported before the callback is called.
    HRESULT walkMembersResult{S_OK};
    HRESULT walkStackVarsResult{S_OK};

    // The results of EvalFormatSpecifiers::ParseFormatSpecifier(). The parser reports `parsedExpression` as the
    // expression and `parsedSpecifier` as the flags of the format specifiers, and reports the whole text passed to it
    // as the expression when `parsedExpression` is empty.
    std::string parsedExpression;
    FormatSpecifier parsedSpecifier{FormatSpecifier::None};

    // The results and the outputs of EvalStackMachine::EvaluateExpression(): the value reported as the evaluation
    // result, the real display type name (reported only to the callers that ask for it), the text of the evaluation
    // output, the `editable` flag and, for a property result, the setter data.
    HRESULT evaluateExpressionResult{S_OK};
    ICorDebugValue *pEvaluateResultValue{nullptr};
    std::string evaluateRealDisplayTypeName;
    std::string evaluateOutput;
    bool evaluateResultEditable{false};
    bool evaluateResultIsProperty{false};
    ICorDebugValue *pEvaluateSetterValue{nullptr};
    ICorDebugType *pEvaluateSetterPropertyType{nullptr};
    ICorDebugFunction *pEvaluateSetterFunction{nullptr};

    // The result of EvalStackMachine::SetValueByExpression().
    HRESULT setValueByExpressionResult{S_OK};

    // The result of EvalExec::CallFunction().
    HRESULT callFunctionResult{S_OK};

    // The results and the outputs of EvalValueHelpers::DereferenceAndUnboxValue(): the value reported as the
    // dereferenced and unboxed value (the input value when `pDereferencedValue` is nullptr), the null flag and the
    // result.
    HRESULT dereferenceAndUnboxValueResult{S_OK};
    ICorDebugValue *pDereferencedValue{nullptr};
    BOOL dereferencedValueIsNull{FALSE};

    // The results and the outputs of EvalValueHelpers::GetNullableValue(): the `value` field, the `hasValue` field
    // and the flag for the requests that read the flag instead of the field, and the result. Both fields are
    // optional: a request reports a field only when a test sets it.
    HRESULT getNullableValueResult{S_OK};
    ICorDebugValue *pNullableValue{nullptr};
    ICorDebugValue *pNullableHasValue{nullptr};
    bool nullableHasValue{false};

    // The text that EvalTextHelpers::BuildTextWithEval() appends to the output of the variables layer.
    std::string debuggerDisplayText;

    // The results of PrintValue(): the display text of a value and the result. A failed print leaves the output of
    // the caller unchanged.
    HRESULT printValueResult{S_OK};
    std::string valueText;

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The arguments of Walkers::WalkMembers(), in call order, and the member names that the walk offered to the
    // callback. Like the real walker, the double stops the walk when the callback reports S_CAN_EXIT, so the offered
    // names are the members that the walk visited.
    struct WalkMembersCall
    {
        ICorDebugValue *pInputValue{nullptr};
        ICorDebugThread *pThread{nullptr};
        FrameLevel frameLevel{0};
        bool provideSetterData{false};
        FormatSpecifier specifier{FormatSpecifier::None};
        std::vector<std::string> offeredNames;
    };
    std::vector<WalkMembersCall> walkMembersCalls;

    // The arguments of Walkers::WalkStackVars(), in call order, and the variable names that the walk offered to the
    // callback.
    struct WalkStackVarsCall
    {
        ICorDebugThread *pThread{nullptr};
        FrameLevel frameLevel{0};
        std::vector<std::string> offeredNames;
    };
    std::vector<WalkStackVarsCall> walkStackVarsCalls;

    // The number of calls to the getValue callback of Walkers::WalkMembers() and Walkers::WalkStackVars().
    size_t getMemberValueCalls{0};
    size_t getStackValueCalls{0};

    // The texts passed to EvalFormatSpecifiers::ParseFormatSpecifier(), in call order.
    std::vector<std::string> parseFormatSpecifierRequests;

    // The arguments of EvalStackMachine::EvaluateExpression(), in call order.
    struct EvaluateExpressionCall
    {
        ICorDebugThread *pThread{nullptr};
        FrameLevel frameLevel{0};
        std::string expression;
        FormatSpecifier specifier{FormatSpecifier::None};
        bool hasRealDisplayTypeName{false};
        bool hasEditableFlag{false};
        bool hasSetterData{false};
    };
    std::vector<EvaluateExpressionCall> evaluateExpressionCalls;

    // The arguments of EvalStackMachine::SetValueByExpression(), in call order.
    struct SetValueByExpressionCall
    {
        ICorDebugThread *pThread{nullptr};
        FrameLevel frameLevel{0};
        ICorDebugValue *pValue{nullptr};
        std::string expression;
    };
    std::vector<SetValueByExpressionCall> setValueByExpressionCalls;

    // The arguments of EvalExec::CallFunction(), in call order.
    struct CallFunctionCall
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugFunction *pFunction{nullptr};
        ICorDebugType *pArgType{nullptr};
        std::vector<ICorDebugValue *> args;
        FormatSpecifier specifier{FormatSpecifier::None};
    };
    std::vector<CallFunctionCall> callFunctionCalls;

    // The values passed to EvalValueHelpers::DereferenceAndUnboxValue(), in call order.
    std::vector<ICorDebugValue *> dereferenceAndUnboxValueRequests;

    // The values passed to the two overloads of EvalValueHelpers::GetNullableValue(), in call order.
    std::vector<ICorDebugValue *> getNullableValueRequests;
    std::vector<ICorDebugValue *> getNullableHasValueFieldRequests;

    // The texts with `{expression}` parts passed to EvalTextHelpers::CreateTextWithEvalParts(), in call order.
    std::vector<std::string> createTextWithEvalPartsRequests;

    // The arguments of EvalTextHelpers::BuildTextWithEval(), in call order.
    struct BuildTextWithEvalCall
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugValue *pForcedThisValue{nullptr};
        std::vector<std::pair<std::string, bool>> textWithEvalParts;
    };
    std::vector<BuildTextWithEvalCall> buildTextWithEvalCalls;

    // The arguments of PrintValue(), in call order.
    struct PrintValueCall
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugValue *pValue{nullptr};
        FormatSpecifier specifier{FormatSpecifier::None};
    };
    std::vector<PrintValueCall> printValueCalls;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the variables layer calls the
// layers that walk, evaluate, print and build the text through their free functions.
VariablesStub &GetStub();

// -----------------------------------------------------------------------------
// Doubles of the managed debugging API
// -----------------------------------------------------------------------------

// Pin handle of a fake debuggee. ICorDebugHeapValue2::CreateHandle() reports the handle for a heap value, which the
// variables layer keeps as the value of a variables reference, so the value survives the continue-break cycles of
// the debuggee. Like the managed debugging API, the handle is a reference value and reports the element type and the
// exact type of the value that it pins.
class FakeHandleValue final : public ICorDebugHandleValue, public ICorDebugValue2
{
  public:

    // Returns the ICorDebugValue interface of the object. Every value interface derives from ICorDebugValue, so the
    // pointer is taken through the handle value interface.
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
            *ppvObject = static_cast<ICorDebugReferenceValue *>(static_cast<ICorDebugHandleValue *>(this));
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

    // Like the managed debugging API, a failed request leaves the output of the caller unchanged.
    HRESULT STDMETHODCALLTYPE GetType(CorElementType *pType) override
    {
        ++getTypeCalls;

        if (pType == nullptr)
        {
            return E_INVALIDARG;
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

    HRESULT STDMETHODCALLTYPE Dereference(ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE DereferenceStrong(ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugHandleValue

    HRESULT STDMETHODCALLTYPE GetHandleType(CorDebugHandleType * /*pType*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Dispose() override
    {
        return E_NOTIMPL;
    }

    // ICorDebugValue2

    HRESULT STDMETHODCALLTYPE GetExactType(ICorDebugType **ppType) override
    {
        ++getExactTypeCalls;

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

    // -------------------------------------------------------------------------
    // Handle served by the double
    // -------------------------------------------------------------------------

    // The kind of the handle, and the element type and the exact type of the value that it pins. The heap value
    // reports them to the handle when it creates it.
    CorDebugHandleType handleType{CorDebugHandleType::HANDLE_STRONG};
    CorElementType elemType{ELEMENT_TYPE_CLASS};
    FakeType *pExactType{nullptr};

    // Whether QueryInterface() reports the exact type of the value.
    bool supportValue2{true};

    // The number of GetType() and GetExactType() calls.
    size_t getTypeCalls{0};
    size_t getExactTypeCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Value of a fake debuggee. The value implements every value interface that the variables layer reads, and the
// `support*` flags select the interfaces that QueryInterface() reports as supported, so a test builds the value kind
// it needs: a value with an exact type (ICorDebugValue2), a value whose raw bytes the variables layer zeroes when it
// assigns null to System.Nullable<T> (ICorDebugGenericValue), a reference value, whose address is the memory
// reference of the value and which can be set to null (ICorDebugReferenceValue), and a heap value, which the
// variables layer pins through a handle (ICorDebugHeapValue2). Every interface derives from ICorDebugValue, so the
// pointer to the value itself is taken through the generic value interface.
class FakeValue final : public ICorDebugGenericValue,
                        public ICorDebugReferenceValue,
                        public ICorDebugValue2,
                        public ICorDebugHeapValue2
{
  public:

    // Returns the ICorDebugValue interface of the object. Every value interface derives from ICorDebugValue, so the
    // pointer is taken through the generic value interface.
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

        if (riid == IID_ICorDebugValue2 && supportValue2)
        {
            *ppvObject = static_cast<ICorDebugValue2 *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugGenericValue && supportGenericValue)
        {
            *ppvObject = static_cast<ICorDebugGenericValue *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugReferenceValue && supportReferenceValue)
        {
            *ppvObject = static_cast<ICorDebugReferenceValue *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugHeapValue2 && supportHeapValue2)
        {
            *ppvObject = static_cast<ICorDebugHeapValue2 *>(this);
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

    // Like the managed debugging API, a failed request leaves the output of the caller unchanged.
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

    // The size of the value, which the variables layer reads to zero the storage of the `value` field of
    // System.Nullable<T>.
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

        *pSize = size;
        return S_OK;
    }

    // The address of the value, which is the memory reference of a value that is not a reference value.
    HRESULT STDMETHODCALLTYPE GetAddress(CORDB_ADDRESS *pAddress) override
    {
        ++getAddressCalls;

        if (pAddress == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getAddressResult))
        {
            return getAddressResult;
        }

        *pAddress = address;
        return S_OK;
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

    // Copies the bytes that the variables layer writes into the storage of the value. The variables layer zeroes the
    // `value` field of System.Nullable<T> when it assigns null to the value, so the double keeps the bytes written by
    // the last call.
    HRESULT STDMETHODCALLTYPE SetValue(void *pFrom) override
    {
        ++setGenericValueCalls;

        if (pFrom == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(setGenericValueResult))
        {
            return setGenericValueResult;
        }

        const auto *pBytes = static_cast<const uint8_t *>(pFrom);
        writtenBytes.assign(pBytes, pBytes + size);
        return S_OK;
    }

    // ICorDebugReferenceValue

    HRESULT STDMETHODCALLTYPE IsNull(BOOL * /*pbNull*/) override
    {
        return E_NOTIMPL;
    }

    // The address of the reference value, which is the memory reference of the value.
    HRESULT STDMETHODCALLTYPE GetValue(CORDB_ADDRESS *pValue) override
    {
        ++getReferenceValueCalls;

        if (pValue == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getReferenceValueResult))
        {
            return getReferenceValueResult;
        }

        *pValue = referenceValue;
        return S_OK;
    }

    // The variables layer sets a reference value to null when it assigns null to the value, so the double records the
    // address of the last successful call.
    HRESULT STDMETHODCALLTYPE SetValue(CORDB_ADDRESS value) override
    {
        ++setReferenceValueCalls;

        if (FAILED(setReferenceValueResult))
        {
            return setReferenceValueResult;
        }

        setReferenceValueArg = value;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Dereference(ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE DereferenceStrong(ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugValue2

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

    // ICorDebugHeapValue2

    // Creates the pinned handle of the heap value. Like the managed debugging API, the handle reports the type of the
    // value that it pins, since a pinned handle is the value itself, kept alive across the continue-break cycles.
    HRESULT STDMETHODCALLTYPE CreateHandle(CorDebugHandleType type, ICorDebugHandleValue **ppHandle) override
    {
        ++createHandleCalls;

        if (ppHandle == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppHandle = nullptr;
        if (FAILED(createHandleResult))
        {
            return createHandleResult;
        }

        if (pHandleValue == nullptr)
        {
            return E_FAIL;
        }

        createdHandleTypes.push_back(type);
        pHandleValue->handleType = type;
        pHandleValue->elemType = elemType;
        pHandleValue->pExactType = pExactType;
        pHandleValue->AddRef();
        *ppHandle = pHandleValue;
        return S_OK;
    }

    // -------------------------------------------------------------------------
    // Value served by the double
    // -------------------------------------------------------------------------

    // The element type reported by GetType() and the size reported by GetSize().
    CorElementType elemType{ELEMENT_TYPE_MAX};
    uint32_t size{0};

    // The exact type of the value, reported by GetExactType(), or nullptr for a value without an exact type.
    FakeType *pExactType{nullptr};

    // The address of the value, reported by GetAddress(), and the address of the reference value, reported by
    // ICorDebugReferenceValue::GetValue(). Either one is the memory reference of the value.
    CORDB_ADDRESS address{0};
    CORDB_ADDRESS referenceValue{0};

    // The handle that CreateHandle() reports for the heap value, or nullptr for a value that cannot be pinned.
    FakeHandleValue *pHandleValue{nullptr};

    // The interfaces that QueryInterface() reports as supported.
    bool supportValue2{true};
    bool supportGenericValue{true};
    bool supportReferenceValue{true};
    bool supportHeapValue2{true};

    // -------------------------------------------------------------------------
    // Calls recorded by the double
    // -------------------------------------------------------------------------

    // The number of GetType(), GetSize() and GetAddress() calls.
    size_t getTypeCalls{0};
    size_t getSizeCalls{0};
    size_t getAddressCalls{0};

    // The number of GetExactType(), ICorDebugGenericValue::SetValue(), ICorDebugReferenceValue::GetValue() and
    // ICorDebugReferenceValue::SetValue() calls.
    size_t getExactTypeCalls{0};
    size_t setGenericValueCalls{0};
    size_t getReferenceValueCalls{0};
    size_t setReferenceValueCalls{0};

    // The number of CreateHandle() calls and the kinds of the created handles, in call order.
    size_t createHandleCalls{0};
    std::vector<CorDebugHandleType> createdHandleTypes;

    // The bytes written by the last successful ICorDebugGenericValue::SetValue() call, and the address of the last
    // successful ICorDebugReferenceValue::SetValue() call.
    std::vector<uint8_t> writtenBytes;
    CORDB_ADDRESS setReferenceValueArg{0};

    // -------------------------------------------------------------------------
    // Results of the calls that a test can force to fail
    // -------------------------------------------------------------------------

    HRESULT getTypeResult{S_OK};
    HRESULT getSizeResult{S_OK};
    HRESULT getAddressResult{S_OK};
    HRESULT getExactTypeResult{S_OK};
    HRESULT setGenericValueResult{S_OK};
    HRESULT getReferenceValueResult{S_OK};
    HRESULT setReferenceValueResult{S_OK};
    HRESULT createHandleResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Thread of a fake debuggee. The variables layer reads the current exception of the thread, which is reported as the
// `$exception` variable of the scope of the frame, so the double serves the exception value that the test
// configured and records the requests.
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

    // Like the managed debugging API, a thread without a thrown exception reports a null exception value.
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

        *ppExceptionObject = pException;
        if (pException != nullptr)
        {
            pException->AddRef();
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

    HRESULT STDMETHODCALLTYPE CreateEval(ICorDebugEval ** /*ppEval*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetObject(ICorDebugValue ** /*ppObject*/) override
    {
        return E_NOTIMPL;
    }

    // The exception that the thread has thrown, reported by GetCurrentException(), or nullptr for a thread without a
    // thrown exception.
    ICorDebugValue *pException{nullptr};

    // Result of GetCurrentException() that a test can force to fail, the same way as a thread that the debugger
    // cannot read.
    HRESULT getCurrentExceptionResult{S_OK};

    // The number of GetCurrentException() calls.
    size_t getCurrentExceptionCalls{0};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Process of a fake debuggee. The variables layer resolves the thread of a frame through the thread lookup of the
// process, so the double reports the thread that the test configured and records the requested thread IDs.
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

    // Like the managed debugging API, a thread that the process does not have fails the request and reports a null
    // thread.
    HRESULT STDMETHODCALLTYPE GetThread(DWORD dwThreadId, ICorDebugThread **ppThread) override
    {
        getThreadRequests.push_back(dwThreadId);

        if (ppThread == nullptr)
        {
            return E_INVALIDARG;
        }

        *ppThread = nullptr;
        if (FAILED(getThreadResult))
        {
            return getThreadResult;
        }

        *ppThread = pThread;
        if (pThread != nullptr)
        {
            pThread->AddRef();
        }

        return S_OK;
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

    // The thread that the process reports for the thread lookup, or nullptr for a process in which the thread does
    // not exist.
    ICorDebugThread *pThread{nullptr};

    // Result of GetThread() that a test can force to fail, the same way as a lookup of a thread that has already
    // exited.
    HRESULT getThreadResult{S_OK};

    // The thread IDs passed to GetThread(), in call order.
    std::vector<DWORD> getThreadRequests;

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace VariablesTestUtil

#endif // UNIT_TESTS_DEBUGGER_VARIABLES_TEST_UTIL_H
