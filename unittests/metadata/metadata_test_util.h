// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNITTESTS_METADATA_METADATA_TEST_UTIL_H
#define UNITTESTS_METADATA_METADATA_TEST_UTIL_H

// Test double of the metadata import API (IMetaDataImport), used by the metadata tests.
//
// The metadata layer reads the names of types and members and the custom attributes of the metadata tokens
// through IMetaDataImport. The double below serves those names and attributes from the data that a test adds
// with the Add*() methods, so a test builds the metadata it needs and checks how the metadata layer interprets
// it. The double is not a metadata reader: it serves flat type definitions (a type definition is never nested)
// and type references without resolution scopes or signatures.
//
// The interface methods that the metadata layer does not use return E_NOTIMPL, the same way as the other
// doubles. IsValidToken() returns a flag instead of an HRESULT and considers every non-nil token valid.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "utils/utf.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <utility>
#include <vector>

namespace MetadataTestUtil
{

using DNCDbg::WSTRING;

// The interface ID of IUnknown. The corguids library that the project links does not provide the IID_IUnknown
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL, and that source is not
// compiled into the tests), so the QueryInterface() double compares the requested interface ID with this value
// itself.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// Metadata import of a fake module. The double serves the names of type references, type definitions, member
// references and methods, and the custom attributes of the tokens. The names and the attributes are added by the
// tests (see the Add*() methods). The member variables of the double are public, so a test reads the requests of
// the code under test and makes selected calls fail.
class FakeMetaDataImport final : public IMetaDataImport
{
  public:

    // A named member of a type: the token of the owning type and the name of the member.
    struct Member
    {
        mdToken parent{mdTokenNil};
        WSTRING name;
    };

    // A custom attribute of an object: the token of the object the attribute is applied to, the token of the
    // attribute type (the constructor of the attribute) and the blob of the attribute.
    struct Attribute
    {
        mdToken objectToken{mdTokenNil};
        mdToken typeToken{mdTokenNil};
        std::vector<uint8_t> blob;
    };

    // An open enumeration: the pending tokens and the position of the next token to return. The handle of an
    // enumeration is the address of its state, and CloseEnum() removes the state.
    struct Enumeration
    {
        std::vector<mdCustomAttribute> tokens;
        size_t next{0};
    };

    // Adds a type reference with the given name and returns its token.
    mdTypeRef AddTypeRef(const WSTRING &name)
    {
        const mdTypeRef token = MakeToken(m_typeRefNames.size() + 1, mdtTypeRef);
        m_typeRefNames.emplace(token, name);
        return token;
    }

    // Adds a type definition with the given name and returns its token. The type definition is not nested.
    mdTypeDef AddTypeDef(const WSTRING &name)
    {
        const mdTypeDef token = MakeToken(m_typeDefNames.size() + 1, mdtTypeDef);
        m_typeDefNames.emplace(token, name);
        return token;
    }

    // Adds a member reference with the given name to the type with token `parentType` (for example, the ".ctor"
    // constructor of an attribute type) and returns its token.
    mdMemberRef AddMemberRef(mdToken parentType, const WSTRING &name)
    {
        const mdMemberRef token = MakeToken(m_memberRefs.size() + 1, mdtMemberRef);
        m_memberRefs.emplace(token, Member{parentType, name});
        return token;
    }

    // Adds a method definition with the given name to the type definition with token `parentType` and returns
    // its token.
    mdMethodDef AddMethodDef(mdTypeDef parentType, const WSTRING &name)
    {
        const mdMethodDef token = MakeToken(m_methodDefs.size() + 1, mdtMethodDef);
        m_methodDefs.emplace(token, Member{parentType, name});
        return token;
    }

    // Adds a custom attribute to the object with token `objectToken`. `typeToken` is the token of the attribute
    // type, i.e. the constructor of the attribute (a member reference or a method definition), and `blob` is the
    // value of the attribute. Returns the token of the added custom attribute.
    mdCustomAttribute AddCustomAttribute(mdToken objectToken, mdToken typeToken, std::vector<uint8_t> blob)
    {
        const mdCustomAttribute token = MakeToken(m_attributes.size() + 1, mdtCustomAttribute);
        m_attributes.emplace(token, Attribute{objectToken, typeToken, std::move(blob)});
        return token;
    }

    // -------------------------------------------------------------------------
    // Names and attributes requested by the code under test
    // -------------------------------------------------------------------------

    // The names passed to GetCustomAttributeByName(), in call order.
    std::vector<WSTRING> requestedAttributeNames;

    // The custom attribute tokens passed to GetCustomAttributeProps(), in call order.
    std::vector<mdCustomAttribute> requestedCustomAttributes;

    // -------------------------------------------------------------------------
    // Results returned by the double
    // -------------------------------------------------------------------------

    // A test changes only the result it needs: by default every call succeeds.
    HRESULT enumCustomAttributesResult{S_OK};
    HRESULT getCustomAttributePropsResult{S_OK};

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject == nullptr)
        {
            return E_INVALIDARG;
        }

        if (riid == unknownIid || riid == IID_IMetaDataImport)
        {
            *ppvObject = static_cast<IMetaDataImport *>(this);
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

    // IMetaDataImport

    void STDMETHODCALLTYPE CloseEnum(HCORENUM hEnum) override
    {
        const auto findIt =
            std::find_if(m_enumerations.begin(), m_enumerations.end(), [&](const Enumeration &enumeration)
        {
            return static_cast<const void *>(&enumeration) == hEnum;
        });
        if (findIt != m_enumerations.end())
        {
            m_enumerations.erase(findIt);
        }
    }

    HRESULT STDMETHODCALLTYPE CountEnum(HCORENUM /*hEnum*/, ULONG * /*pulCount*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ResetEnum(HCORENUM /*hEnum*/, ULONG /*ulPos*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumTypeDefs(HCORENUM * /*phEnum*/, mdTypeDef /*rTypeDefs*/[], ULONG /*cMax*/,
                                           ULONG * /*pcTypeDefs*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumInterfaceImpls(HCORENUM * /*phEnum*/, mdTypeDef /*td*/, mdInterfaceImpl /*rImpls*/[],
                                                 ULONG /*cMax*/, ULONG * /*pcImpls*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumTypeRefs(HCORENUM * /*phEnum*/, mdTypeRef /*rTypeRefs*/[], ULONG /*cMax*/,
                                           ULONG * /*pcTypeRefs*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE FindTypeDefByName(LPCWSTR /*szTypeDef*/, mdToken /*tkEnclosingClass*/,
                                                mdTypeDef * /*ptd*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetScopeProps(LPWSTR /*szName*/, ULONG /*cchName*/, ULONG * /*pchName*/,
                                            GUID * /*pmvid*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetModuleFromScope(mdModule * /*pmd*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetTypeDefProps(mdTypeDef td, LPWSTR szTypeDef, ULONG cchTypeDef, ULONG *pchTypeDef,
                                              DWORD *pdwTypeDefFlags, mdToken * /*ptkExtends*/) override
    {
        const auto findIt = m_typeDefNames.find(td);
        if (findIt == m_typeDefNames.end())
        {
            return E_INVALIDARG;
        }

        if (pdwTypeDefFlags != nullptr)
        {
            *pdwTypeDefFlags = 0; // The double serves type definitions without visibility flags.
        }

        return WriteName(findIt->second, szTypeDef, cchTypeDef, pchTypeDef);
    }

    HRESULT STDMETHODCALLTYPE GetInterfaceImplProps(mdInterfaceImpl /*iiImpl*/, mdTypeDef * /*pClass*/,
                                                    mdToken * /*ptkIface*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetTypeRefProps(mdTypeRef tr, mdToken * /*ptkResolutionScope*/, LPWSTR szName,
                                              ULONG cchName, ULONG *pchName) override
    {
        const auto findIt = m_typeRefNames.find(tr);
        if (findIt == m_typeRefNames.end())
        {
            return E_INVALIDARG;
        }

        return WriteName(findIt->second, szName, cchName, pchName);
    }

    HRESULT STDMETHODCALLTYPE ResolveTypeRef(mdTypeRef /*tr*/, REFIID /*riid*/, IUnknown ** /*ppIScope*/,
                                             mdTypeDef * /*ptd*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMembers(HCORENUM * /*phEnum*/, mdTypeDef /*cl*/, mdToken /*rMembers*/[],
                                          ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMembersWithName(HCORENUM * /*phEnum*/, mdTypeDef /*cl*/, LPCWSTR /*szName*/,
                                                  mdToken /*rMembers*/[], ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMethods(HCORENUM * /*phEnum*/, mdTypeDef /*cl*/, mdMethodDef /*rMethods*/[],
                                          ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMethodsWithName(HCORENUM * /*phEnum*/, mdTypeDef /*cl*/, LPCWSTR /*szName*/,
                                                  mdMethodDef /*rMethods*/[], ULONG /*cMax*/,
                                                  ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumFields(HCORENUM * /*phEnum*/, mdTypeDef /*cl*/, mdFieldDef /*rFields*/[],
                                         ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumFieldsWithName(HCORENUM * /*phEnum*/, mdTypeDef /*cl*/, LPCWSTR /*szName*/,
                                                 mdFieldDef /*rFields*/[], ULONG /*cMax*/,
                                                 ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumParams(HCORENUM * /*phEnum*/, mdMethodDef /*mb*/, mdParamDef /*rParams*/[],
                                         ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMemberRefs(HCORENUM * /*phEnum*/, mdToken /*tkParent*/, mdMemberRef /*rMemberRefs*/[],
                                             ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMethodImpls(HCORENUM * /*phEnum*/, mdTypeDef /*td*/, mdToken /*rMethodBody*/[],
                                              mdToken /*rMethodDecl*/[], ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumPermissionSets(HCORENUM * /*phEnum*/, mdToken /*tk*/, DWORD /*dwActions*/,
                                                 mdPermission /*rPermission*/[], ULONG /*cMax*/,
                                                 ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE FindMember(mdTypeDef /*td*/, LPCWSTR /*szName*/, PCCOR_SIGNATURE /*pvSigBlob*/,
                                         ULONG /*cbSigBlob*/, mdToken * /*pmb*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE FindMethod(mdTypeDef /*td*/, LPCWSTR /*szName*/, PCCOR_SIGNATURE /*pvSigBlob*/,
                                         ULONG /*cbSigBlob*/, mdMethodDef * /*pmb*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE FindField(mdTypeDef /*td*/, LPCWSTR /*szName*/, PCCOR_SIGNATURE /*pvSigBlob*/,
                                        ULONG /*cbSigBlob*/, mdFieldDef * /*pmb*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE FindMemberRef(mdTypeRef /*td*/, LPCWSTR /*szName*/, PCCOR_SIGNATURE /*pvSigBlob*/,
                                            ULONG /*cbSigBlob*/, mdMemberRef * /*pmr*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetMethodProps(mdMethodDef mb, mdTypeDef *pClass, LPWSTR szMethod, ULONG cchMethod,
                                             ULONG *pchMethod, DWORD * /*pdwAttr*/, PCCOR_SIGNATURE * /*ppvSigBlob*/,
                                             ULONG * /*pcbSigBlob*/, ULONG * /*pulCodeRVA*/,
                                             DWORD * /*pdwImplFlags*/) override
    {
        const auto findIt = m_methodDefs.find(mb);
        if (findIt == m_methodDefs.end())
        {
            return E_INVALIDARG;
        }

        if (pClass != nullptr)
        {
            *pClass = findIt->second.parent;
        }

        return WriteName(findIt->second.name, szMethod, cchMethod, pchMethod);
    }

    HRESULT STDMETHODCALLTYPE GetMemberRefProps(mdMemberRef mr, mdToken *ptk, LPWSTR szMember, ULONG cchMember,
                                                ULONG *pchMember, PCCOR_SIGNATURE * /*ppvSigBlob*/,
                                                ULONG * /*pbSig*/) override
    {
        const auto findIt = m_memberRefs.find(mr);
        if (findIt == m_memberRefs.end())
        {
            return E_INVALIDARG;
        }

        if (ptk != nullptr)
        {
            *ptk = findIt->second.parent;
        }

        return WriteName(findIt->second.name, szMember, cchMember, pchMember);
    }

    HRESULT STDMETHODCALLTYPE EnumProperties(HCORENUM * /*phEnum*/, mdTypeDef /*td*/, mdProperty /*rProperties*/[],
                                             ULONG /*cMax*/, ULONG * /*pcProperties*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumEvents(HCORENUM * /*phEnum*/, mdTypeDef /*td*/, mdEvent /*rEvents*/[], ULONG /*cMax*/,
                                         ULONG * /*pcEvents*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetEventProps(mdEvent /*ev*/, mdTypeDef * /*pClass*/, LPCWSTR /*szEvent*/,
                                            ULONG /*cchEvent*/, ULONG * /*pchEvent*/, DWORD * /*pdwEventFlags*/,
                                            mdToken * /*ptkEventType*/, mdMethodDef * /*pmdAddOn*/,
                                            mdMethodDef * /*pmdRemoveOn*/, mdMethodDef * /*pmdFire*/,
                                            mdMethodDef /*rmdOtherMethod*/[], ULONG /*cMax*/,
                                            ULONG * /*pcOtherMethod*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMethodSemantics(HCORENUM * /*phEnum*/, mdMethodDef /*mb*/, mdToken /*rEventProp*/[],
                                                  ULONG /*cMax*/, ULONG * /*pcEventProp*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetMethodSemantics(mdMethodDef /*mb*/, mdToken /*tkEventProp*/,
                                                 DWORD * /*pdwSemanticsFlags*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetClassLayout(mdTypeDef /*td*/, DWORD * /*pdwPackSize*/,
                                             COR_FIELD_OFFSET /*rFieldOffset*/[], ULONG /*cMax*/,
                                             ULONG * /*pcFieldOffset*/, ULONG * /*pulClassSize*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFieldMarshal(mdToken /*tk*/, PCCOR_SIGNATURE * /*ppvNativeType*/,
                                              ULONG * /*pcbNativeType*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetRVA(mdToken /*tk*/, ULONG * /*pulCodeRVA*/, DWORD * /*pdwImplFlags*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetPermissionSetProps(mdPermission /*pm*/, DWORD * /*pdwAction*/,
                                                    void const ** /*ppvPermission*/, ULONG * /*pcbPermission*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetSigFromToken(mdSignature /*mdSig*/, PCCOR_SIGNATURE * /*ppvSig*/,
                                              ULONG * /*pcbSig*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetModuleRefProps(mdModuleRef /*mur*/, LPWSTR /*szName*/, ULONG /*cchName*/,
                                                ULONG * /*pchName*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumModuleRefs(HCORENUM * /*phEnum*/, mdModuleRef /*rModuleRefs*/[], ULONG /*cMax*/,
                                             ULONG * /*pcModuleRefs*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetTypeSpecFromToken(mdTypeSpec /*typespec*/, PCCOR_SIGNATURE * /*ppvSig*/,
                                                   ULONG * /*pcbSig*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetNameFromToken(mdToken /*tk*/, MDUTF8CSTR * /*pszUtf8NamePtr*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumUnresolvedMethods(HCORENUM * /*phEnum*/, mdToken /*rMethods*/[], ULONG /*cMax*/,
                                                    ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetUserString(mdString /*stk*/, LPWSTR /*szString*/, ULONG /*cchString*/,
                                            ULONG * /*pchString*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetPinvokeMap(mdToken /*tk*/, DWORD * /*pdwMappingFlags*/, LPWSTR /*szImportName*/,
                                            ULONG /*cchImportName*/, ULONG * /*pchImportName*/,
                                            mdModuleRef * /*pmrImportDLL*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumSignatures(HCORENUM * /*phEnum*/, mdSignature /*rSignatures*/[], ULONG /*cMax*/,
                                             ULONG * /*pcSignatures*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumTypeSpecs(HCORENUM * /*phEnum*/, mdTypeSpec /*rTypeSpecs*/[], ULONG /*cMax*/,
                                            ULONG * /*pcTypeSpecs*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumUserStrings(HCORENUM * /*phEnum*/, mdString /*rStrings*/[], ULONG /*cMax*/,
                                              ULONG * /*pcStrings*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetParamForMethodIndex(mdMethodDef /*md*/, ULONG /*ulParamSeq*/,
                                                     mdParamDef * /*ppd*/) override
    {
        return E_NOTIMPL;
    }

    // The double ignores `tkType`: the attributes of a token are enumerated without a type filter.
    HRESULT STDMETHODCALLTYPE EnumCustomAttributes(HCORENUM *phEnum, mdToken tk, mdToken /*tkType*/,
                                                   mdCustomAttribute rCustomAttributes[], ULONG cMax,
                                                   ULONG *pcCustomAttributes) override
    {
        if (phEnum == nullptr || pcCustomAttributes == nullptr)
        {
            return E_INVALIDARG;
        }

        if (FAILED(enumCustomAttributesResult))
        {
            return enumCustomAttributesResult;
        }

        if (*phEnum == nullptr)
        {
            std::vector<mdCustomAttribute> tokens;
            tokens.reserve(m_attributes.size());
            for (const auto &entry : m_attributes)
            {
                if (entry.second.objectToken == tk)
                {
                    tokens.push_back(entry.first);
                }
            }
            *phEnum = CreateEnumeration(std::move(tokens));
        }

        *pcCustomAttributes = NextBatch(*phEnum, rCustomAttributes, cMax);
        return (*pcCustomAttributes != 0) ? S_OK : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE GetCustomAttributeProps(mdCustomAttribute cv, mdToken *ptkObj, mdToken *ptkType,
                                                      void const **ppBlob, ULONG *pcbSize) override
    {
        requestedCustomAttributes.push_back(cv);

        if (FAILED(getCustomAttributePropsResult))
        {
            return getCustomAttributePropsResult;
        }

        const auto findIt = m_attributes.find(cv);
        if (findIt == m_attributes.end())
        {
            return E_INVALIDARG;
        }

        const Attribute &attribute = findIt->second;
        if (ptkObj != nullptr)
        {
            *ptkObj = attribute.objectToken;
        }
        if (ptkType != nullptr)
        {
            *ptkType = attribute.typeToken;
        }
        if (ppBlob != nullptr)
        {
            *ppBlob = attribute.blob.data();
        }
        if (pcbSize != nullptr)
        {
            *pcbSize = static_cast<ULONG>(attribute.blob.size());
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE FindTypeRef(mdToken /*tkResolutionScope*/, LPCWSTR /*szName*/,
                                          mdTypeRef * /*ptr*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetMemberProps(mdToken /*mb*/, mdTypeDef * /*pClass*/, LPWSTR /*szMember*/,
                                             ULONG /*cchMember*/, ULONG * /*pchMember*/, DWORD * /*pdwAttr*/,
                                             PCCOR_SIGNATURE * /*ppvSigBlob*/, ULONG * /*pcbSigBlob*/,
                                             ULONG * /*pulCodeRVA*/, DWORD * /*pdwImplFlags*/,
                                             DWORD * /*pdwCPlusTypeFlag*/, UVCP_CONSTANT * /*ppValue*/,
                                             ULONG * /*pcchValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetFieldProps(mdFieldDef /*mb*/, mdTypeDef * /*pClass*/, LPWSTR /*szField*/,
                                            ULONG /*cchField*/, ULONG * /*pchField*/, DWORD * /*pdwAttr*/,
                                            PCCOR_SIGNATURE * /*ppvSigBlob*/, ULONG * /*pcbSigBlob*/,
                                            DWORD * /*pdwCPlusTypeFlag*/, UVCP_CONSTANT * /*ppValue*/,
                                            ULONG * /*pcchValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyProps(mdProperty /*prop*/, mdTypeDef * /*pClass*/, LPCWSTR /*szProperty*/,
                                               ULONG /*cchProperty*/, ULONG * /*pchProperty*/, DWORD * /*pdwPropFlags*/,
                                               PCCOR_SIGNATURE * /*ppvSig*/, ULONG * /*pbSig*/,
                                               DWORD * /*pdwCPlusTypeFlag*/, UVCP_CONSTANT * /*ppDefaultValue*/,
                                               ULONG * /*pcchDefaultValue*/, mdMethodDef * /*pmdSetter*/,
                                               mdMethodDef * /*pmdGetter*/, mdMethodDef /*rmdOtherMethod*/[],
                                               ULONG /*cMax*/, ULONG * /*pcOtherMethod*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetParamProps(mdParamDef /*tk*/, mdMethodDef * /*pmd*/, ULONG * /*pulSequence*/,
                                            LPWSTR /*szName*/, ULONG /*cchName*/, ULONG * /*pchName*/,
                                            DWORD * /*pdwAttr*/, DWORD * /*pdwCPlusTypeFlag*/,
                                            UVCP_CONSTANT * /*ppValue*/, ULONG * /*pcchValue*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCustomAttributeByName(mdToken tkObj, LPCWSTR szName, const void **ppData,
                                                       ULONG *pcbData) override
    {
        if (szName == nullptr)
        {
            return E_INVALIDARG;
        }

        requestedAttributeNames.emplace_back(szName);

        for (const auto &entry : m_attributes)
        {
            if (entry.second.objectToken != tkObj)
            {
                continue;
            }

            const WSTRING *pTypeName = FindAttributeTypeName(entry.second.typeToken);
            if (pTypeName == nullptr || *pTypeName != szName)
            {
                continue;
            }

            if (ppData != nullptr)
            {
                *ppData = entry.second.blob.data();
            }
            if (pcbData != nullptr)
            {
                *pcbData = static_cast<ULONG>(entry.second.blob.size());
            }

            return S_OK;
        }

        return S_FALSE;
    }

    BOOL STDMETHODCALLTYPE IsValidToken(mdToken tk) override
    {
        // The double does not track the tokens it serves, so every token except the nil token is reported as valid.
        return IsNilToken(tk) ? FALSE : TRUE;
    }

    HRESULT STDMETHODCALLTYPE GetNestedClassProps(mdTypeDef /*tdNestedClass*/,
                                                  mdTypeDef * /*ptdEnclosingClass*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetNativeCallConvFromSig(void const * /*pvSig*/, ULONG /*cbSig*/,
                                                       ULONG * /*pCallConv*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE IsGlobal(mdToken /*pd*/, int * /*pbGlobal*/) override
    {
        return E_NOTIMPL;
    }

    // -------------------------------------------------------------------------
    // Names and attributes served by the double
    // -------------------------------------------------------------------------

    // The names of the types and members served by the double.
    std::map<mdTypeRef, WSTRING> m_typeRefNames;
    std::map<mdTypeDef, WSTRING> m_typeDefNames;
    std::map<mdMemberRef, Member> m_memberRefs;
    std::map<mdMethodDef, Member> m_methodDefs;

    // The custom attributes served by the double. The token of an attribute is assigned in the order the
    // attributes are added, so iterating the map returns the attributes in the order they were added.
    std::map<mdCustomAttribute, Attribute> m_attributes;

    // The open enumerations. The states are kept in a std::deque, because the handle of an enumeration is the
    // address of its state and the other states must not move when an enumeration is added or closed.
    std::deque<Enumeration> m_enumerations;

    // The number of references to the object.
    ULONG m_refCount{1};

  private:

    // Makes a metadata token of the given table type (`mdtTypeRef`, ...) and row number.
    [[nodiscard]] static mdToken MakeToken(size_t rid, ULONG32 table)
    {
        return static_cast<mdToken>(TokenFromRid(static_cast<ULONG32>(rid), table));
    }

    // Writes `name` into the caller's buffer the same way as the metadata API does: the stored name is truncated
    // to fit the buffer and null-terminated, and the required length (including the null terminator) is always
    // reported through `pNeeded`.
    [[nodiscard]] static HRESULT WriteName(const WSTRING &name, WCHAR *pBuffer, ULONG bufferSize, ULONG *pNeeded)
    {
        const ULONG requiredSize = static_cast<ULONG>(name.size()) + 1;
        if (pNeeded != nullptr)
        {
            *pNeeded = requiredSize;
        }

        if (pBuffer == nullptr || bufferSize == 0)
        {
            return S_OK;
        }

        const size_t copySize = std::min<size_t>(name.size(), bufferSize - 1);
        std::copy_n(name.data(), copySize, pBuffer);
        pBuffer[copySize] = 0;

        return S_OK;
    }

    // Returns the name of the type with the given token, or nullptr when the double does not serve the type.
    [[nodiscard]] const WSTRING *FindTypeName(mdToken token) const
    {
        if (TypeFromToken(token) == mdtTypeRef)
        {
            const auto findIt = m_typeRefNames.find(token);
            if (findIt != m_typeRefNames.end())
            {
                return &findIt->second;
            }
        }
        else if (TypeFromToken(token) == mdtTypeDef)
        {
            const auto findIt = m_typeDefNames.find(token);
            if (findIt != m_typeDefNames.end())
            {
                return &findIt->second;
            }
        }

        return nullptr;
    }

    // Returns the name of the type of a custom attribute, or nullptr when the double does not serve the type. A
    // member reference or a method definition (the constructor of the attribute) resolves to the type that
    // declares it.
    [[nodiscard]] const WSTRING *FindAttributeTypeName(mdToken typeToken) const
    {
        if (TypeFromToken(typeToken) == mdtMemberRef)
        {
            const auto findIt = m_memberRefs.find(typeToken);
            if (findIt == m_memberRefs.end())
            {
                return nullptr;
            }
            return FindTypeName(findIt->second.parent);
        }
        if (TypeFromToken(typeToken) == mdtMethodDef)
        {
            const auto findIt = m_methodDefs.find(typeToken);
            if (findIt == m_methodDefs.end())
            {
                return nullptr;
            }
            return FindTypeName(findIt->second.parent);
        }

        return FindTypeName(typeToken);
    }

    // Creates an enumeration that returns the given tokens, and returns its handle.
    HCORENUM CreateEnumeration(std::vector<mdCustomAttribute> &&tokens)
    {
        m_enumerations.push_back(Enumeration{std::move(tokens), 0});
        return &m_enumerations.back();
    }

    // Stores the next batch of the tokens of the enumeration in `pTokens` and returns the number of tokens stored.
    [[nodiscard]] static ULONG NextBatch(HCORENUM hEnum, mdCustomAttribute *pTokens, ULONG maxCount)
    {
        Enumeration &enumeration = *static_cast<Enumeration *>(hEnum);
        ULONG count = 0;
        while (count < maxCount && enumeration.next < enumeration.tokens.size())
        {
            if (pTokens != nullptr)
            {
                pTokens[count] = enumeration.tokens.at(enumeration.next);
            }
            ++count;
            ++enumeration.next;
        }

        return count;
    }
};

} // namespace MetadataTestUtil

#endif // UNITTESTS_METADATA_METADATA_TEST_UTIL_H
