// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNITTESTS_DEBUGGER_VALUEPRINT_TEST_UTIL_H
#define UNITTESTS_DEBUGGER_VALUEPRINT_TEST_UTIL_H

// Test doubles of the managed debugging API (ICorDebug*) and the stub state of the value printer tests.
//
// The value printer formats the value of a variable for the debugger: it dereferences and unboxes the value through
// the evaluation helpers, reads the raw bytes of a primitive value through the generic value interface, prints the
// text of a string value, the dimensions of an array value, the value of the special .NET types (System.Decimal,
// System.Guid, System.Nullable<T> and the enumeration types) and the DebuggerDisplayAttribute of the metadata of a
// type. The doubles below serve that debuggee to the value printer under test, so a test builds the values it needs:
// - FakeValue reports the element type, the size and the raw bytes of a value, and the interfaces that the value
//   printer requests through QueryInterface() (ICorDebugGenericValue, ICorDebugStringValue, ICorDebugArrayValue,
//   ICorDebugReferenceValue and ICorDebugValue2);
// - FakeMetaDataAssemblyImport reports the token of the assembly of the metadata scope, which the custom attributes
//   of an assembly level DebuggerDisplayAttribute are attached to.
//
// The metadata type names, the custom attributes and the constants of the enumeration fields are served by the real
// metadata layer, which is driven by the doubles of unittests/metadata/ (see metadata_test_util.h and
// helpers_test_util.h): the exact type of a value is a MetadataTestUtil::FakeType that belongs to a
// MetadataTestUtil::FakeClass and a MetadataTestUtil::FakeModule, whose metadata import is a
// MetadataTestUtil::FakeMetaDataImport.
//
// The doubles are created and owned by the tests, because the tests wire the objects together explicitly: the
// member variables of a double are public, so a test sets up the debuggee directly and checks what the value
// printer requested. The doubles keep the reference count of the object, but they are never destroyed by a release
// of the last reference, so a test can keep using them. The interface methods that the value printer does not use
// return E_NOTIMPL.
//
// The evaluation helpers, the expression evaluation and the display text builder are replaced by the doubles of
// valueprint_test_stub.cpp, which record the requests of the value printer in ValuePrintStub and return the results
// stored there.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "types/types.h"
#include "unittests/metadata/helpers_test_util.h"
#include "unittests/metadata/metadata_test_util.h"
#include "utils/utf.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace ValuePrintTestUtil
{

using DNCDbg::FormatSpecifier;
using DNCDbg::WSTRING;

// The state of the test doubles of the value printer tests. The doubles of the evaluation helpers, the expression
// evaluation and the display text builder record the requests of the value printer here and return the results
// stored here, so a test sets up the value that the helpers report and checks which layers the value printer called.
struct ValuePrintStub
{
    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The flag reported by EvalValueHelpers::DereferenceAndUnboxValue(). A null reference reports "null" without
    // reading the value itself.
    BOOL dereferencedValueIsNull{FALSE};

    // The value that EvalValueHelpers::DereferenceAndUnboxValue() reports as the dereferenced and unboxed value,
    // or nullptr to report the input value, which makes the call a pass-through.
    ICorDebugValue *pDereferencedValue{nullptr};

    // The value of the `value` field and the `hasValue` field of System.Nullable<T>, reported by
    // EvalValueHelpers::GetNullableValue(). The value printer prints the value of the `value` field when
    // `nullableHasValue` is set and "null" otherwise.
    bool nullableHasValue{false};
    ICorDebugValue *pNullableValue{nullptr};

    // The value that EvalValueHelpers::GetDictionaryItemValue() reports for an item of the debug view of a
    // dictionary, which the value printer prints instead of the item itself.
    ICorDebugValue *pDictionaryItemValue{nullptr};

    // The result of EvalValueHelpers::IsEnumeration(), which tells the value printer to print the name of an
    // enumeration constant.
    bool isEnumeration{false};

    // The text that EvalExec::CallOverriddenToString() reports for the value of a type that overrides ToString().
    std::string toStringValue;

    // The text that EvalTextHelpers::BuildTextWithEval() appends to the output of the value printer.
    std::string debuggerDisplayText;

    // Results of the calls that a test can force to fail. By default the evaluation of an overridden ToString()
    // method fails, the same way as for a type that does not override the method.
    HRESULT dereferenceAndUnboxValueResult{S_OK};
    HRESULT getNullableValueResult{S_OK};
    HRESULT getDictionaryItemValueResult{S_OK};
    HRESULT callOverriddenToStringResult{E_FAIL};

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The values passed to EvalValueHelpers::DereferenceAndUnboxValue(), in call order.
    std::vector<ICorDebugValue *> dereferenceAndUnboxValueRequests;

    // The values passed to EvalValueHelpers::GetNullableValue(), in call order.
    std::vector<ICorDebugValue *> getNullableValueRequests;

    // The values passed to EvalValueHelpers::IsEnumeration(), in call order.
    std::vector<ICorDebugValue *> isEnumerationRequests;

    // The arguments of the calls that the value printer makes for the value of a type that overrides ToString() or
    // for an item of the debug view of a dictionary.
    struct ValueCall
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugValue *pValue{nullptr};
        FormatSpecifier specifier{FormatSpecifier::None};
    };

    // The arguments of EvalValueHelpers::GetDictionaryItemValue(), in call order.
    std::vector<ValueCall> getDictionaryItemValueCalls;

    // The arguments of EvalExec::CallOverriddenToString(), in call order.
    std::vector<ValueCall> callOverriddenToStringCalls;

    // The text with `{expression}` parts passed to EvalTextHelpers::CreateTextWithEvalParts(), in call order.
    std::vector<std::string> createTextWithEvalPartsRequests;

    // The arguments of EvalTextHelpers::BuildTextWithEval(), in call order.
    struct BuildTextWithEvalCall
    {
        ICorDebugThread *pThread{nullptr};
        ICorDebugValue *pForcedThisValue{nullptr};
        std::vector<std::pair<std::string, bool>> textWithEvalParts;
    };

    std::vector<BuildTextWithEvalCall> buildTextWithEvalCalls;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the value printer calls the
// layers that verify the value and build the display text through their free functions.
ValuePrintStub &GetStub();

// Assembly metadata import of a fake module. Only the value printer reads the metadata of an assembly, to find the
// DebuggerDisplayAttribute that targets a type by its name, so the double serves the assembly token of the scope
// through GetAssemblyFromScope() and the rest of the interface is not implemented. The custom attributes of the
// assembly are registered in the metadata import of the module (see MetadataTestUtil::FakeMetaDataImport).
class FakeMetaDataAssemblyImport final : public IMetaDataAssemblyImport
{
  public:

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == MetadataTestUtil::unknownIid || riid == IID_IMetaDataAssemblyImport)
        {
            *ppvObject = static_cast<IMetaDataAssemblyImport *>(this);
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

    // IMetaDataAssemblyImport

    HRESULT STDMETHODCALLTYPE GetAssemblyProps(mdAssembly /*mda*/, const void ** /*ppbPublicKey*/,
                                               ULONG * /*pcbPublicKey*/, ULONG * /*pulHashAlgId*/, LPWSTR /*szName*/,
                                               ULONG /*cchName*/, ULONG * /*pchName*/, ASSEMBLYMETADATA * /*pMetaData*/,
                                               DWORD * /*pdwAssemblyFlags*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetAssemblyRefProps(mdAssemblyRef /*mdar*/, const void ** /*ppbPublicKeyOrToken*/,
                                                  ULONG * /*pcbPublicKeyOrToken*/, LPWSTR /*szName*/, ULONG /*cchName*/,
                                                  ULONG * /*pchName*/, ASSEMBLYMETADATA * /*pMetaData*/,
                                                  const void ** /*ppbHashValue*/, ULONG * /*pcbHashValue*/,
                                                  DWORD * /*pdwAssemblyRefFlags*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFileProps(mdFile /*mdf*/, LPWSTR /*szName*/, ULONG /*cchName*/, ULONG * /*pchName*/,
                                           const void ** /*ppbHashValue*/, ULONG * /*pcbHashValue*/,
                                           DWORD * /*pdwFileFlags*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetExportedTypeProps(mdExportedType /*mdct*/, LPWSTR /*szName*/, ULONG /*cchName*/,
                                                   ULONG * /*pchName*/, mdToken * /*ptkImplementation*/,
                                                   mdTypeDef * /*ptkTypeDef*/,
                                                   DWORD * /*pdwExportedTypeFlags*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetManifestResourceProps(mdManifestResource /*mdmr*/, LPWSTR /*szName*/,
                                                       ULONG /*cchName*/, ULONG * /*pchName*/,
                                                       mdToken * /*ptkImplementation*/, DWORD * /*pdwOffset*/,
                                                       DWORD * /*pdwResourceFlags*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumAssemblyRefs(HCORENUM * /*phEnum*/, mdAssemblyRef * /*rAssemblyRefs*/, ULONG /*cMax*/,
                                               ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumFiles(HCORENUM * /*phEnum*/, mdFile * /*rFiles*/, ULONG /*cMax*/,
                                        ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumExportedTypes(HCORENUM * /*phEnum*/, mdExportedType * /*rExportedTypes*/,
                                                ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumManifestResources(HCORENUM * /*phEnum*/, mdManifestResource * /*rManifestResources*/,
                                                    ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    // Mirrors IMetaDataAssemblyImport::GetAssemblyFromScope(): the double reports the token of the assembly of the
    // metadata scope, which the custom attributes of the assembly are attached to.
    HRESULT STDMETHODCALLTYPE GetAssemblyFromScope(mdAssembly *ptkAssembly) override
    {
        if (ptkAssembly == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getAssemblyFromScopeResult))
        {
            return getAssemblyFromScopeResult;
        }

        *ptkAssembly = assemblyToken;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE FindExportedTypeByName(LPCWSTR /*szName*/, mdToken /*mdtExportedType*/,
                                                     mdExportedType * /*ptkExportedType*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE FindManifestResourceByName(LPCWSTR /*szName*/,
                                                         mdManifestResource * /*ptkManifestResource*/) override
    {
        return E_NOTIMPL;
    }

    void STDMETHODCALLTYPE CloseEnum(HCORENUM /*hEnum*/) override
    {
    }

    HRESULT STDMETHODCALLTYPE FindAssembliesByName(LPCWSTR /*szAppBase*/, LPCWSTR /*szPrivateBin*/,
                                                   LPCWSTR /*szAssemblyName*/, IUnknown ** /*ppIUnk*/, ULONG /*cMax*/,
                                                   ULONG * /*pcAssemblies*/) override
    {
        return E_NOTIMPL;
    }

    // The token of the assembly of the metadata scope, reported by GetAssemblyFromScope().
    mdAssembly assemblyToken{TokenFromRid(1U, mdtAssembly)};

    // Result of GetAssemblyFromScope() that a test can force to fail.
    HRESULT getAssemblyFromScopeResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

// Value of a fake debuggee. The value implements every value interface that the value printer reads, and the
// `support*` flags select the interfaces that QueryInterface() reports as supported, so a test builds the value kind
// it needs: a primitive or a structure value (ICorDebugGenericValue), a string value (ICorDebugStringValue), an
// array value (ICorDebugArrayValue) or a function pointer (ICorDebugReferenceValue). Every interface derives from
// ICorDebugValue, so the pointer to the value itself is taken through the generic value interface.
class FakeValue final : public ICorDebugGenericValue,
                        public ICorDebugStringValue,
                        public ICorDebugArrayValue,
                        public ICorDebugReferenceValue,
                        public ICorDebugValue2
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

        if (riid == MetadataTestUtil::unknownIid || riid == IID_ICorDebugValue)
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

        if (riid == IID_ICorDebugStringValue && supportStringValue)
        {
            *ppvObject = static_cast<ICorDebugStringValue *>(this);
            AddRef();
            return S_OK;
        }

        if (riid == IID_ICorDebugArrayValue && supportArrayValue)
        {
            *ppvObject = static_cast<ICorDebugArrayValue *>(this);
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

    HRESULT STDMETHODCALLTYPE GetAddress(CORDB_ADDRESS * /*pAddress*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateBreakpoint(ICorDebugValueBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugGenericValue

    // Copies the raw bytes of the value into the buffer of the caller. The value printer sizes the buffer from the
    // size that the value reports through GetSize(), so the value writes only the bytes that it holds.
    HRESULT STDMETHODCALLTYPE GetValue(void *pTo) override
    {
        ++getGenericValueCalls;

        if (pTo == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getValueResult))
        {
            return getValueResult;
        }

        const size_t copySize = std::min<size_t>(data.size(), size);
        if (copySize != 0)
        {
            std::memcpy(pTo, data.data(), copySize);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetValue(void * /*pFrom*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugStringValue (through ICorDebugHeapValue)

    HRESULT STDMETHODCALLTYPE IsValid(BOOL * /*pbValid*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateRelocBreakpoint(ICorDebugValueBreakpoint ** /*ppBreakpoint*/) override
    {
        return E_NOTIMPL;
    }

    // Like the managed debugging API, the length does not include the null terminator.
    HRESULT STDMETHODCALLTYPE GetLength(ULONG32 *pcchString) override
    {
        ++getLengthCalls;

        if (pcchString == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getLengthResult))
        {
            return getLengthResult;
        }

        *pcchString = static_cast<ULONG32>(stringValue.size());
        return S_OK;
    }

    // Mirrors ICorDebugStringValue::GetString(): the text is copied into the buffer of the caller, truncated to fit
    // the buffer and null-terminated, and `pcchString` receives the number of characters copied without the null
    // terminator.
    HRESULT STDMETHODCALLTYPE GetString(ULONG32 cchString, ULONG32 *pcchString, WCHAR *szString) override
    {
        ++getStringCalls;
        requestedStringCapacity = cchString;

        if (pcchString == nullptr || szString == nullptr || cchString == 0)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getStringResult))
        {
            return getStringResult;
        }

        const size_t copySize = std::min<size_t>(stringValue.size(), static_cast<size_t>(cchString) - 1);
        std::copy_n(stringValue.data(), copySize, szString);
        szString[copySize] = 0;
        *pcchString = static_cast<ULONG32>(copySize);
        return S_OK;
    }

    // ICorDebugArrayValue (through ICorDebugHeapValue)

    HRESULT STDMETHODCALLTYPE GetElementType(CorElementType * /*pType*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetRank(ULONG32 *pnRank) override
    {
        if (pnRank == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getRankResult))
        {
            return getRankResult;
        }

        *pnRank = rank;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCount(ULONG32 * /*pcnElements*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetDimensions(ULONG32 cdim, ULONG32 *dims) override
    {
        if (dims == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getDimensionsResult))
        {
            return getDimensionsResult;
        }

        const size_t count = std::min<size_t>(cdim, dimensions.size());
        std::copy_n(dimensions.data(), count, dims);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE HasBaseIndicies(BOOL *pbHasBaseIndicies) override
    {
        if (pbHasBaseIndicies == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(hasBaseIndiciesResult))
        {
            return hasBaseIndiciesResult;
        }

        *pbHasBaseIndicies = hasBaseIndices ? TRUE : FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetBaseIndicies(ULONG32 cdim, ULONG32 *indicies) override
    {
        if (indicies == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(getBaseIndiciesResult))
        {
            return getBaseIndiciesResult;
        }

        const size_t count = std::min<size_t>(cdim, baseIndices.size());
        std::copy_n(baseIndices.data(), count, indicies);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetElement(ULONG32 /*cdim*/, ULONG32 * /*indices*/,
                                         ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetElementAtPosition(ULONG32 /*nIndex*/, ICorDebugValue ** /*ppValue*/) override
    {
        return E_NOTIMPL;
    }

    // ICorDebugReferenceValue

    HRESULT STDMETHODCALLTYPE IsNull(BOOL * /*pbNull*/) override
    {
        return E_NOTIMPL;
    }

    // The value printer reads the address of a function pointer through this method.
    HRESULT STDMETHODCALLTYPE GetValue(CORDB_ADDRESS *pValue) override
    {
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

    // ICorDebugValue2

    HRESULT STDMETHODCALLTYPE GetExactType(ICorDebugType **ppType) override
    {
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

    // -------------------------------------------------------------------------
    // Value served by the double
    // -------------------------------------------------------------------------

    // The element type reported by GetType() and the size reported by GetSize().
    CorElementType elemType{ELEMENT_TYPE_MAX};
    uint32_t size{0};

    // The raw bytes of the value, which GetValue() copies into the buffer of the caller.
    std::vector<uint8_t> data;

    // The exact type of the value, reported by GetExactType(), or nullptr for a value without an exact type.
    MetadataTestUtil::FakeType *pExactType{nullptr};

    // The text of the string value, reported by ICorDebugStringValue.
    WSTRING stringValue;

    // The rank of the array value, reported by GetRank(), the size of each dimension, reported by GetDimensions(),
    // and the first index of each dimension, reported by GetBaseIndicies() when `hasBaseIndices` is set.
    uint32_t rank{0};
    std::vector<uint32_t> dimensions;
    std::vector<uint32_t> baseIndices;
    bool hasBaseIndices{false};

    // The address of the function pointer, reported by ICorDebugReferenceValue::GetValue().
    CORDB_ADDRESS referenceValue{0};

    // The interfaces that QueryInterface() reports as supported.
    bool supportValue2{true};
    bool supportGenericValue{true};
    bool supportStringValue{true};
    bool supportArrayValue{true};
    bool supportReferenceValue{true};

    // -------------------------------------------------------------------------
    // Helpers of the tests
    // -------------------------------------------------------------------------

    // Sets the element type, the size and the raw bytes of a scalar value.
    template <typename T>
    void SetScalar(const T &value, CorElementType type)
    {
        elemType = type;
        size = sizeof(T);
        data.resize(sizeof(T));
        std::memcpy(data.data(), &value, sizeof(T));
    }

    // Sets the text of a string value.
    void SetString(const WSTRING &text)
    {
        elemType = ELEMENT_TYPE_STRING;
        stringValue = text;
    }

    // Sets the sizes of the dimensions of an array value. The rank of the array is the number of the dimensions.
    void SetDimensions(std::vector<uint32_t> dims)
    {
        dimensions = std::move(dims);
        rank = static_cast<uint32_t>(dimensions.size());
    }

    // Sets the first index of each dimension of an array value, which makes the array report base indices.
    void SetBaseIndices(std::vector<uint32_t> indices)
    {
        baseIndices = std::move(indices);
        hasBaseIndices = true;
    }

    // -------------------------------------------------------------------------
    // Calls recorded by the double
    // -------------------------------------------------------------------------

    // The number of GetType(), GetSize(), generic value GetValue(), GetLength() and GetString() calls.
    size_t getTypeCalls{0};
    size_t getSizeCalls{0};
    size_t getGenericValueCalls{0};
    size_t getLengthCalls{0};
    size_t getStringCalls{0};

    // The size of the buffer that GetString() was called with, which the value printer must request together with
    // the null terminator.
    ULONG32 requestedStringCapacity{0};

    // -------------------------------------------------------------------------
    // Results of the calls that a test can force to fail
    // -------------------------------------------------------------------------

    HRESULT getTypeResult{S_OK};
    HRESULT getSizeResult{S_OK};
    HRESULT getValueResult{S_OK};
    HRESULT getLengthResult{S_OK};
    HRESULT getStringResult{S_OK};
    HRESULT getRankResult{S_OK};
    HRESULT getDimensionsResult{S_OK};
    HRESULT hasBaseIndiciesResult{S_OK};
    HRESULT getBaseIndiciesResult{S_OK};
    HRESULT getReferenceValueResult{S_OK};
    HRESULT getExactTypeResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace ValuePrintTestUtil

#endif // UNITTESTS_DEBUGGER_VALUEPRINT_TEST_UTIL_H
