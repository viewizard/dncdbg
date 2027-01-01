// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_METADATA_METADATA_TEST_UTIL_H
#define UNIT_TESTS_METADATA_METADATA_TEST_UTIL_H

// Test doubles of the metadata import API (IMetaDataImport, IMetaDataImport2 and IMetaDataAssemblyImport), used by the
// metadata and debugger tests.
//
// The metadata layer reads the names of types and members, the custom attributes of the metadata tokens, the
// members declared by the types, the accessors of the properties, the attributes, signatures and constant values of
// the fields, the generic parameters declared by the types and methods, and the parameters of the methods through
// the metadata import API.
// The doubles below serve that metadata from the data that a test adds with the Add*() methods, so a test builds the
// metadata it needs and checks how the metadata layer interprets it. The doubles are not metadata readers: type
// definitions are served with or without an enclosing type, type references without resolution scopes, type
// specifications with the signature bytes the test provides, and enumerated tokens in token order, the same way as
// the tables of a real module.
//
// FakeMetaDataImportBase holds the implementation that both doubles share. FakeMetaDataImport implements
// IMetaDataImport, and FakeMetaDataImport2 implements IMetaDataImport2, which adds the generic parameter
// enumeration to IMetaDataImport.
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
// symbol (the project defines it in src/debugger/manageddebugger.cpp for FEATURE_PAL), so the QueryInterface() double
// compares the requested interface ID with this value itself.
inline constexpr GUID unknownIid{0x00000000U, 0x0000U, 0x0000U, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// Metadata import of a fake module, the implementation that the IMetaDataImport and IMetaDataImport2 doubles
// share. The double serves the names of type references, type definitions, member references and methods, the
// custom attributes of the tokens, the members declared by the types, the accessors of the properties and the
// parameters of the methods. The metadata is added by the tests (see the Add*() methods). The member variables of
// the double are public, so a test reads the requests of the code under test and makes selected calls fail.
// `ImportInterface` is the interface that the double implements: IMetaDataImport or IMetaDataImport2.
template <typename ImportInterface>
class FakeMetaDataImportBase : public ImportInterface
{
  public:

    // A named member of the metadata: a member reference, a method definition of a type definition, or a generic
    // parameter of a type definition or a method. `parent` is the token of the type definition or the method that
    // declares the member. `flags` are the attributes of a method definition (for example, mdStatic), which
    // GetMethodProps() reports. `signature` are the signature bytes of a method definition, which GetMethodProps()
    // reports, or empty for the members that have no signature.
    struct Member
    {
        mdToken parent{mdTokenNil};
        WSTRING name;
        DWORD flags{0};
        std::vector<uint8_t> signature;
    };

    // A field of the metadata: the type definition that declares the field, the name of the field, the field
    // attributes (for example, fdStatic, fdLiteral or fdHasDefault), the signature bytes of the field and the
    // constant value of the field, which the metadata API serves from the Constant table.
    struct Field
    {
        mdTypeDef parent{mdTypeDefNil};
        WSTRING name;
        DWORD flags{0};
        std::vector<uint8_t> signature;
        std::vector<uint8_t> constant;
    };

    // A property of a type definition: the type definition that declares the property, the name of the property and
    // the tokens of the accessor methods of the property. GetPropertyProps() reports the name and the accessor
    // tokens of the property.
    struct Property
    {
        mdTypeDef parent{mdTypeDefNil};
        WSTRING name;
        mdMethodDef setter{mdMethodDefNil};
        mdMethodDef getter{mdMethodDefNil};
    };

    // An interface implementation of a type definition: the token of the type definition that implements the
    // interface and the token of the interface type (a type definition, a type reference or a type specification).
    struct InterfaceImpl
    {
        mdToken parent{mdTokenNil};
        mdToken interfaceType{mdTokenNil};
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
        std::vector<mdToken> tokens;
        size_t next{0};
    };

    // A row of the Param table: a parameter of a method. `parent` is the token of the method that declares the
    // parameter, `sequence` is the 1-based sequence number of the parameter (sequence 0 holds the return value),
    // `flags` are the parameter attributes (pdIn, pdOut) and `name` is the parameter name.
    struct Param
    {
        mdMethodDef parent{mdMethodDefNil};
        ULONG sequence{0};
        DWORD flags{0};
        WSTRING name;
    };

    // The double is a base class of the metadata import doubles, so its destructor is virtual. The double is not
    // copyable or movable: the handle of an enumeration is the address of its state inside the double.
    FakeMetaDataImportBase() = default;
    FakeMetaDataImportBase(FakeMetaDataImportBase &&) = delete;
    FakeMetaDataImportBase(const FakeMetaDataImportBase &) = delete;
    FakeMetaDataImportBase &operator=(FakeMetaDataImportBase &&) = delete;
    FakeMetaDataImportBase &operator=(const FakeMetaDataImportBase &) = delete;
    virtual ~FakeMetaDataImportBase() = default;

    // Adds a type reference with the given name and returns its token.
    mdTypeRef AddTypeRef(const WSTRING &name)
    {
        const mdTypeRef token = MakeToken(m_typeRefNames.size() + 1, mdtTypeRef);
        m_typeRefNames.emplace(token, name);
        return token;
    }

    // Adds a type definition with the given name and the token of the type it extends (mdTokenNil for the types
    // without a base type) and returns its token. The type definition is not nested.
    mdTypeDef AddTypeDef(const WSTRING &name, mdToken extends = mdTokenNil)
    {
        const mdTypeDef token = MakeToken(m_typeDefNames.size() + 1, mdtTypeDef);
        m_typeDefNames.emplace(token, name);
        m_typeDefExtends.emplace(token, extends);
        return token;
    }

    // Adds a type definition with the given name nested inside the type definition with token `enclosingType` and
    // returns its token. The name is the simple type name, as the metadata API reports nested type definitions.
    // `extends` is the token of the type the type definition extends (mdTokenNil for the types without a base type).
    mdTypeDef AddNestedTypeDef(const WSTRING &name, mdTypeDef enclosingType, mdToken extends = mdTokenNil)
    {
        const mdTypeDef token = MakeToken(m_typeDefNames.size() + 1, mdtTypeDef);
        m_typeDefNames.emplace(token, name);
        m_enclosingTypes.emplace(token, enclosingType);
        m_typeDefExtends.emplace(token, extends);
        return token;
    }

    // Adds a type specification with the given signature bytes and returns its token.
    mdTypeSpec AddTypeSpec(std::vector<uint8_t> signature)
    {
        const mdTypeSpec token = MakeToken(m_typeSpecs.size() + 1, mdtTypeSpec);
        m_typeSpecs.emplace(token, std::move(signature));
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

    // Adds a method definition with the given name, method attributes (for example, mdStatic) and signature bytes to
    // the type definition with token `parentType` and returns its token.
    mdMethodDef AddMethodDef(mdTypeDef parentType, const WSTRING &name, DWORD flags = 0,
                             std::vector<uint8_t> signature = {})
    {
        const mdMethodDef token = MakeToken(m_methodDefs.size() + 1, mdtMethodDef);
        m_methodDefs.emplace(token, Member{parentType, name, flags, std::move(signature)});
        return token;
    }

    // Adds a field with the given name, attributes, signature bytes and constant value to the type definition with
    // token `parentType` and returns its token. A field without a constant value reports no value through
    // GetFieldProps(), the same way as a field that the Constant table of a real module does not hold.
    mdFieldDef AddFieldDef(mdTypeDef parentType, const WSTRING &name, DWORD flags = 0,
                           std::vector<uint8_t> signature = {}, std::vector<uint8_t> constant = {})
    {
        const mdFieldDef token = MakeToken(m_fieldDefs.size() + 1, mdtFieldDef);
        m_fieldDefs.emplace(token, Field{parentType, name, flags, std::move(signature), std::move(constant)});
        return token;
    }

    // Adds a property with the given name and accessor methods to the type definition with token `parentType` and
    // returns its token. `setter` and `getter` are the tokens of the method definitions of the property accessors,
    // or the nil token for a property without the accessor.
    mdProperty AddPropertyDef(mdTypeDef parentType, const WSTRING &name, mdMethodDef setter = mdMethodDefNil,
                              mdMethodDef getter = mdMethodDefNil)
    {
        const mdProperty token = MakeToken(m_propertyDefs.size() + 1, mdtProperty);
        m_propertyDefs.emplace(token, Property{parentType, name, setter, getter});
        return token;
    }

    // Adds an implementation of the interface type `interfaceType` to the type definition with token `parentType`
    // and returns the token of the implementation.
    mdInterfaceImpl AddInterfaceImpl(mdTypeDef parentType, mdToken interfaceType)
    {
        const mdInterfaceImpl token = MakeToken(m_interfaceImpls.size() + 1, mdtInterfaceImpl);
        m_interfaceImpls.emplace(token, InterfaceImpl{parentType, interfaceType});
        return token;
    }

    // Adds a generic parameter with the given name to the type definition or method with token `owner` and returns
    // its token.
    mdGenericParam AddGenericParam(mdToken owner, const WSTRING &name)
    {
        const mdGenericParam token = MakeToken(m_genericParams.size() + 1, mdtGenericParam);
        m_genericParams.emplace(token, Member{owner, name});
        return token;
    }

    // Adds a parameter to the Param table of the method with token `methodDef` and returns its token. `sequence` is
    // the 1-based sequence number of the parameter, `flags` are the parameter attributes (pdIn, pdOut) and `name` is
    // the parameter name.
    mdParamDef AddParamDef(mdMethodDef methodDef, ULONG sequence, DWORD flags, const WSTRING &name = WSTRING())
    {
        const mdParamDef token = MakeToken(m_params.size() + 1, mdtParamDef);
        m_params.emplace(token, Param{methodDef, sequence, flags, name});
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
    // Names, attributes, parameters and enumerations requested by the code under test
    // -------------------------------------------------------------------------

    // The names passed to GetCustomAttributeByName(), in call order.
    std::vector<WSTRING> requestedAttributeNames;

    // The object tokens passed to GetCustomAttributeByName(), in call order.
    std::vector<mdToken> requestedAttributeObjects;

    // The custom attribute tokens passed to GetCustomAttributeProps(), in call order.
    std::vector<mdCustomAttribute> requestedCustomAttributes;

    // The parameter sequence numbers passed to GetParamForMethodIndex(), in call order.
    std::vector<ULONG> requestedParamSequences;

    // The parameter tokens passed to GetParamProps(), in call order.
    std::vector<mdParamDef> requestedParams;

    // The batch sizes passed to the enumeration functions, in call order.
    std::vector<ULONG> requestedEnumBatchSizes;

    // -------------------------------------------------------------------------
    // Results returned by the double
    // -------------------------------------------------------------------------

    // A test changes only the result it needs: by default every call succeeds.
    HRESULT enumTypeDefsResult{S_OK};
    HRESULT enumInterfaceImplsResult{S_OK};
    HRESULT enumMethodsResult{S_OK};
    HRESULT enumMethodsWithNameResult{S_OK};
    HRESULT enumFieldsResult{S_OK};
    HRESULT enumFieldsWithNameResult{S_OK};
    HRESULT enumPropertiesResult{S_OK};
    HRESULT enumCustomAttributesResult{S_OK};
    HRESULT enumGenericParamsResult{S_OK};
    HRESULT getCustomAttributePropsResult{S_OK};
    HRESULT getFieldPropsResult{S_OK};
    HRESULT getInterfaceImplPropsResult{S_OK};
    HRESULT getMemberPropsResult{S_OK};
    HRESULT getNestedClassPropsResult{S_OK};
    HRESULT getParamForMethodIndexResult{S_OK};
    HRESULT getParamPropsResult{S_OK};
    HRESULT getPropertyPropsResult{S_OK};
    HRESULT getScopePropsResult{S_OK};
    HRESULT getTypeDefPropsResult{S_OK};
    HRESULT getTypeRefPropsResult{S_OK};
    HRESULT getTypeSpecFromTokenResult{S_OK};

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
        { return static_cast<const void *>(&enumeration) == hEnum; });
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

    HRESULT STDMETHODCALLTYPE EnumTypeDefs(HCORENUM *phEnum, mdTypeDef *rTypeDefs, ULONG cMax,
                                           ULONG *pcTypeDefs) override
    {
        return ServeEnumeration(enumTypeDefsResult, phEnum, rTypeDefs, cMax, pcTypeDefs, [&]
        {
            std::vector<mdToken> tokens;
            tokens.reserve(m_typeDefNames.size());
            for (const auto &entry : m_typeDefNames)
            {
                tokens.push_back(entry.first);
            }
            return tokens;
        });
    }

    HRESULT STDMETHODCALLTYPE EnumInterfaceImpls(HCORENUM *phEnum, mdTypeDef td, mdInterfaceImpl *rImpls, ULONG cMax,
                                                 ULONG *pcImpls) override
    {
        return ServeEnumeration(enumInterfaceImplsResult, phEnum, rImpls, cMax, pcImpls,
                                [&] { return CollectOwnedTokens(m_interfaceImpls, td); });
    }

    HRESULT STDMETHODCALLTYPE EnumTypeRefs(HCORENUM * /*phEnum*/, mdTypeRef * /*rTypeRefs*/, ULONG /*cMax*/,
                                           ULONG * /*pcTypeRefs*/) override
    {
        return E_NOTIMPL;
    }

    // Mirrors IMetaDataImport::FindTypeDefByName(): the double resolves the name of the type definition inside the
    // enclosing type definition (the nil token for a type definition that is not nested). The name of a nested type
    // definition is its simple name, the same way as the metadata API reports it.
    HRESULT STDMETHODCALLTYPE FindTypeDefByName(LPCWSTR szTypeDef, mdToken tkEnclosingClass, mdTypeDef *ptd) override
    {
        if (szTypeDef == nullptr || ptd == nullptr)
        {
            return E_INVALIDARG;
        }

        *ptd = mdTypeDefNil;
        for (const auto &entry : m_typeDefNames)
        {
            const auto findIt = m_enclosingTypes.find(entry.first);
            const mdToken enclosingType = (findIt != m_enclosingTypes.cend()) ? findIt->second : mdTypeDefNil;
            if (enclosingType == tkEnclosingClass && entry.second == szTypeDef)
            {
                *ptd = entry.first;
                return S_OK;
            }
        }

        return E_FAIL; // The metadata of the double does not declare the type definition.
    }

    // Mirrors IMetaDataImport::GetScopeProps(): the double serves the MVID of the metadata scope. The scope name
    // is always empty, so a call reports the length of an empty string, including the null terminator.
    HRESULT STDMETHODCALLTYPE GetScopeProps(LPWSTR szName, ULONG cchName, ULONG *pchName, GUID *pmvid) override
    {
        if (FAILED(getScopePropsResult))
        {
            return getScopePropsResult;
        }

        if (pmvid != nullptr)
        {
            *pmvid = mvid;
        }

        if (pchName != nullptr)
        {
            *pchName = 1;
        }

        if (szName != nullptr && cchName > 0)
        {
            szName[0] = 0;
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetModuleFromScope(mdModule * /*pmd*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetTypeDefProps(mdTypeDef td, LPWSTR szTypeDef, ULONG cchTypeDef, ULONG *pchTypeDef,
                                              DWORD *pdwTypeDefFlags, mdToken *ptkExtends) override
    {
        if (FAILED(getTypeDefPropsResult))
        {
            return getTypeDefPropsResult;
        }

        const auto findIt = m_typeDefNames.find(td);
        if (findIt == m_typeDefNames.cend())
        {
            return E_INVALIDARG;
        }

        if (pdwTypeDefFlags != nullptr)
        {
            // A nested type definition is reported as a nested type with public visibility, so IsTdNested() is true.
            *pdwTypeDefFlags = (m_enclosingTypes.find(td) != m_enclosingTypes.cend()) ? tdNestedPublic : 0;
        }

        if (ptkExtends != nullptr)
        {
            const auto extendsIt = m_typeDefExtends.find(td);
            *ptkExtends = (extendsIt != m_typeDefExtends.cend()) ? extendsIt->second : mdTokenNil;
        }

        return WriteName(findIt->second, szTypeDef, cchTypeDef, pchTypeDef);
    }

    // Mirrors IMetaDataImport::GetInterfaceImplProps(): the double reports the type definition that implements the
    // interface and the type of the implemented interface, which the tests add with AddInterfaceImpl().
    HRESULT STDMETHODCALLTYPE GetInterfaceImplProps(mdInterfaceImpl iiImpl, mdTypeDef *pClass,
                                                    mdToken *ptkIface) override
    {
        if (FAILED(getInterfaceImplPropsResult))
        {
            return getInterfaceImplPropsResult;
        }

        const auto findIt = m_interfaceImpls.find(iiImpl);
        if (findIt == m_interfaceImpls.cend())
        {
            return E_INVALIDARG;
        }

        if (pClass != nullptr)
        {
            *pClass = findIt->second.parent;
        }
        if (ptkIface != nullptr)
        {
            *ptkIface = findIt->second.interfaceType;
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetTypeRefProps(mdTypeRef tr, mdToken * /*ptkResolutionScope*/, LPWSTR szName,
                                              ULONG cchName, ULONG *pchName) override
    {
        if (FAILED(getTypeRefPropsResult))
        {
            return getTypeRefPropsResult;
        }

        const auto findIt = m_typeRefNames.find(tr);
        if (findIt == m_typeRefNames.cend())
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

    HRESULT STDMETHODCALLTYPE EnumMembers(HCORENUM * /*phEnum*/, mdTypeDef /*cl*/, mdToken * /*rMembers*/,
                                          ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMembersWithName(HCORENUM * /*phEnum*/, mdTypeDef /*cl*/, LPCWSTR /*szName*/,
                                                  mdToken * /*rMembers*/, ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMethods(HCORENUM *phEnum, mdTypeDef cl, mdMethodDef *rMethods, ULONG cMax,
                                          ULONG *pcTokens) override
    {
        return ServeEnumeration(enumMethodsResult, phEnum, rMethods, cMax, pcTokens,
                                [&] { return CollectOwnedTokens(m_methodDefs, cl); });
    }

    HRESULT STDMETHODCALLTYPE EnumMethodsWithName(HCORENUM *phEnum, mdTypeDef cl, LPCWSTR szName, mdMethodDef *rMethods,
                                                  ULONG cMax, ULONG *pcTokens) override
    {
        if (szName == nullptr)
        {
            return E_INVALIDARG;
        }

        return ServeEnumeration(enumMethodsWithNameResult, phEnum, rMethods, cMax, pcTokens,
                                [&] { return CollectNamedMembers(m_methodDefs, cl, szName); });
    }

    HRESULT STDMETHODCALLTYPE EnumFields(HCORENUM *phEnum, mdTypeDef cl, mdFieldDef *rFields, ULONG cMax,
                                         ULONG *pcTokens) override
    {
        return ServeEnumeration(enumFieldsResult, phEnum, rFields, cMax, pcTokens,
                                [&] { return CollectOwnedTokens(m_fieldDefs, cl); });
    }

    HRESULT STDMETHODCALLTYPE EnumFieldsWithName(HCORENUM *phEnum, mdTypeDef cl, LPCWSTR szName, mdFieldDef *rFields,
                                                 ULONG cMax, ULONG *pcTokens) override
    {
        if (szName == nullptr)
        {
            return E_INVALIDARG;
        }

        return ServeEnumeration(enumFieldsWithNameResult, phEnum, rFields, cMax, pcTokens,
                                [&] { return CollectNamedMembers(m_fieldDefs, cl, szName); });
    }

    HRESULT STDMETHODCALLTYPE EnumParams(HCORENUM * /*phEnum*/, mdMethodDef /*mb*/, mdParamDef * /*rParams*/,
                                         ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMemberRefs(HCORENUM * /*phEnum*/, mdToken /*tkParent*/, mdMemberRef * /*rMemberRefs*/,
                                             ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMethodImpls(HCORENUM * /*phEnum*/, mdTypeDef /*td*/, mdToken * /*rMethodBody*/,
                                              mdToken * /*rMethodDecl*/, ULONG /*cMax*/, ULONG * /*pcTokens*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumPermissionSets(HCORENUM * /*phEnum*/, mdToken /*tk*/, DWORD /*dwActions*/,
                                                 mdPermission * /*rPermission*/, ULONG /*cMax*/,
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

    // Mirrors IMetaDataImport::GetMethodProps(): the double serves the declaring type, the name, the attributes and
    // the signature bytes of the method definitions it tracks.
    HRESULT STDMETHODCALLTYPE GetMethodProps(mdMethodDef mb, mdTypeDef *pClass, LPWSTR szMethod, ULONG cchMethod,
                                             ULONG *pchMethod, DWORD *pdwAttr, PCCOR_SIGNATURE *ppvSigBlob,
                                             ULONG *pcbSigBlob, ULONG * /*pulCodeRVA*/,
                                             DWORD * /*pdwImplFlags*/) override
    {
        const auto findIt = m_methodDefs.find(mb);
        if (findIt == m_methodDefs.cend())
        {
            return E_INVALIDARG;
        }

        if (pClass != nullptr)
        {
            *pClass = findIt->second.parent;
        }

        if (pdwAttr != nullptr)
        {
            *pdwAttr = findIt->second.flags;
        }

        if (ppvSigBlob != nullptr)
        {
            *ppvSigBlob = findIt->second.signature.data();
        }
        if (pcbSigBlob != nullptr)
        {
            *pcbSigBlob = static_cast<ULONG>(findIt->second.signature.size());
        }

        return WriteName(findIt->second.name, szMethod, cchMethod, pchMethod);
    }

    HRESULT STDMETHODCALLTYPE GetMemberRefProps(mdMemberRef mr, mdToken *ptk, LPWSTR szMember, ULONG cchMember,
                                                ULONG *pchMember, PCCOR_SIGNATURE * /*ppvSigBlob*/,
                                                ULONG * /*pbSig*/) override
    {
        const auto findIt = m_memberRefs.find(mr);
        if (findIt == m_memberRefs.cend())
        {
            return E_INVALIDARG;
        }

        if (ptk != nullptr)
        {
            *ptk = findIt->second.parent;
        }

        return WriteName(findIt->second.name, szMember, cchMember, pchMember);
    }

    HRESULT STDMETHODCALLTYPE EnumProperties(HCORENUM *phEnum, mdTypeDef td, mdProperty *rProperties, ULONG cMax,
                                             ULONG *pcProperties) override
    {
        return ServeEnumeration(enumPropertiesResult, phEnum, rProperties, cMax, pcProperties,
                                [&] { return CollectOwnedTokens(m_propertyDefs, td); });
    }

    HRESULT STDMETHODCALLTYPE EnumEvents(HCORENUM * /*phEnum*/, mdTypeDef /*td*/, mdEvent * /*rEvents*/, ULONG /*cMax*/,
                                         ULONG * /*pcEvents*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetEventProps(mdEvent /*ev*/, mdTypeDef * /*pClass*/, LPCWSTR /*szEvent*/,
                                            ULONG /*cchEvent*/, ULONG * /*pchEvent*/, DWORD * /*pdwEventFlags*/,
                                            mdToken * /*ptkEventType*/, mdMethodDef * /*pmdAddOn*/,
                                            mdMethodDef * /*pmdRemoveOn*/, mdMethodDef * /*pmdFire*/,
                                            mdMethodDef * /*rmdOtherMethod*/, ULONG /*cMax*/,
                                            ULONG * /*pcOtherMethod*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMethodSemantics(HCORENUM * /*phEnum*/, mdMethodDef /*mb*/, mdToken * /*rEventProp*/,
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
                                             COR_FIELD_OFFSET * /*rFieldOffset*/, ULONG /*cMax*/,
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

    HRESULT STDMETHODCALLTYPE EnumModuleRefs(HCORENUM * /*phEnum*/, mdModuleRef * /*rModuleRefs*/, ULONG /*cMax*/,
                                             ULONG * /*pcModuleRefs*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetTypeSpecFromToken(mdTypeSpec typespec, PCCOR_SIGNATURE *ppvSig, ULONG *pcbSig) override
    {
        if (FAILED(getTypeSpecFromTokenResult))
        {
            return getTypeSpecFromTokenResult;
        }

        const auto findIt = m_typeSpecs.find(typespec);
        if (findIt == m_typeSpecs.cend())
        {
            return E_INVALIDARG;
        }

        if (ppvSig != nullptr)
        {
            *ppvSig = findIt->second.data();
        }
        if (pcbSig != nullptr)
        {
            *pcbSig = static_cast<ULONG>(findIt->second.size());
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNameFromToken(mdToken /*tk*/, MDUTF8CSTR * /*pszUtf8NamePtr*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumUnresolvedMethods(HCORENUM * /*phEnum*/, mdToken * /*rMethods*/, ULONG /*cMax*/,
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

    HRESULT STDMETHODCALLTYPE EnumSignatures(HCORENUM * /*phEnum*/, mdSignature * /*rSignatures*/, ULONG /*cMax*/,
                                             ULONG * /*pcSignatures*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumTypeSpecs(HCORENUM * /*phEnum*/, mdTypeSpec * /*rTypeSpecs*/, ULONG /*cMax*/,
                                            ULONG * /*pcTypeSpecs*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumUserStrings(HCORENUM * /*phEnum*/, mdString * /*rStrings*/, ULONG /*cMax*/,
                                              ULONG * /*pcStrings*/) override
    {
        return E_NOTIMPL;
    }

    // Serves the Param rows that a test adds with AddParamDef(): the row is looked up by the token of the method
    // and by the 1-based sequence number of the parameter.
    HRESULT STDMETHODCALLTYPE GetParamForMethodIndex(mdMethodDef md, ULONG ulParamSeq, mdParamDef *ppd) override
    {
        if (ppd == nullptr)
        {
            return E_INVALIDARG;
        }

        requestedParamSequences.push_back(ulParamSeq);

        if (FAILED(getParamForMethodIndexResult))
        {
            return getParamForMethodIndexResult;
        }

        for (const auto &entry : m_params)
        {
            if (entry.second.parent == md && entry.second.sequence == ulParamSeq)
            {
                *ppd = entry.first;
                return S_OK;
            }
        }

        *ppd = mdParamDefNil;
        return E_INVALIDARG;
    }

    // The double ignores `tkType`: the attributes of a token are enumerated without a type filter.
    HRESULT STDMETHODCALLTYPE EnumCustomAttributes(HCORENUM *phEnum, mdToken tk, mdToken /*tkType*/,
                                                   mdCustomAttribute *rCustomAttributes, ULONG cMax,
                                                   ULONG *pcCustomAttributes) override
    {
        return ServeEnumeration(enumCustomAttributesResult, phEnum, rCustomAttributes, cMax, pcCustomAttributes, [&]
        {
            std::vector<mdToken> tokens;
            tokens.reserve(m_attributes.size());
            for (const auto &entry : m_attributes)
            {
                if (entry.second.objectToken == tk)
                {
                    tokens.push_back(entry.first);
                }
            }
            return tokens;
        });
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
        if (findIt == m_attributes.cend())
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

    HRESULT STDMETHODCALLTYPE GetMemberProps(mdToken mb, mdTypeDef *pClass, LPWSTR szMember, ULONG cchMember,
                                             ULONG *pchMember, DWORD * /*pdwAttr*/, PCCOR_SIGNATURE * /*ppvSigBlob*/,
                                             ULONG * /*pcbSigBlob*/, ULONG * /*pulCodeRVA*/, DWORD * /*pdwImplFlags*/,
                                             DWORD * /*pdwCPlusTypeFlag*/, UVCP_CONSTANT * /*ppValue*/,
                                             ULONG * /*pcchValue*/) override
    {
        if (FAILED(getMemberPropsResult))
        {
            return getMemberPropsResult;
        }

        // The double serves the fields and methods it tracks; other member tables are not tracked.
        mdToken parent = mdTokenNil;
        const WSTRING *pName = nullptr;
        if (TypeFromToken(mb) == mdtFieldDef)
        {
            const auto findIt = m_fieldDefs.find(mb);
            if (findIt != m_fieldDefs.cend())
            {
                parent = findIt->second.parent;
                pName = &findIt->second.name;
            }
        }
        else if (TypeFromToken(mb) == mdtMethodDef)
        {
            const auto findIt = m_methodDefs.find(mb);
            if (findIt != m_methodDefs.cend())
            {
                parent = findIt->second.parent;
                pName = &findIt->second.name;
            }
        }

        if (pName == nullptr)
        {
            return E_INVALIDARG;
        }

        if (pClass != nullptr)
        {
            *pClass = parent;
        }

        return WriteName(*pName, szMember, cchMember, pchMember);
    }

    // Mirrors IMetaDataImport::GetFieldProps(): the double serves the name, the attributes, the signature bytes and
    // the constant value of the fields it tracks. A field without a constant value reports a null constant, the same
    // way as a field that the Constant table of a real module does not hold.
    HRESULT STDMETHODCALLTYPE GetFieldProps(mdFieldDef mb, mdTypeDef *pClass, LPWSTR szField, ULONG cchField,
                                            ULONG *pchField, DWORD *pdwAttr, PCCOR_SIGNATURE *ppvSigBlob,
                                            ULONG *pcbSigBlob, DWORD * /*pdwCPlusTypeFlag*/, UVCP_CONSTANT *ppValue,
                                            ULONG *pcchValue) override
    {
        if (FAILED(getFieldPropsResult))
        {
            return getFieldPropsResult;
        }

        const auto findIt = m_fieldDefs.find(mb);
        if (findIt == m_fieldDefs.cend())
        {
            return E_INVALIDARG;
        }

        const Field &field = findIt->second;
        if (pClass != nullptr)
        {
            *pClass = field.parent;
        }
        if (pdwAttr != nullptr)
        {
            *pdwAttr = field.flags;
        }
        if (ppvSigBlob != nullptr)
        {
            *ppvSigBlob = field.signature.data();
        }
        if (pcbSigBlob != nullptr)
        {
            *pcbSigBlob = static_cast<ULONG>(field.signature.size());
        }
        if (ppValue != nullptr)
        {
            *ppValue = field.constant.empty() ? nullptr : field.constant.data();
        }
        if (pcchValue != nullptr)
        {
            *pcchValue = static_cast<ULONG>(field.constant.size());
        }

        return WriteName(field.name, szField, cchField, pchField);
    }

    // Mirrors IMetaDataImport::GetPropertyProps(): the double reports the name, the setter and the getter of the
    // properties it tracks, and reports zero flags, no signature and no default value. The metadata API declares the
    // property name parameter as read-only (LPCWSTR) even though it is an output buffer, so the name is written
    // through a cast of the caller's buffer.
    HRESULT STDMETHODCALLTYPE GetPropertyProps(mdProperty prop, mdTypeDef *pClass, LPCWSTR szProperty,
                                               ULONG cchProperty, ULONG *pchProperty, DWORD *pdwPropFlags,
                                               PCCOR_SIGNATURE *ppvSig, ULONG *pbSig, DWORD *pdwCPlusTypeFlag,
                                               UVCP_CONSTANT *ppDefaultValue, ULONG *pcchDefaultValue,
                                               mdMethodDef *pmdSetter, mdMethodDef *pmdGetter,
                                               mdMethodDef *rmdOtherMethod, ULONG cMax, ULONG *pcOtherMethod) override
    {
        if (FAILED(getPropertyPropsResult))
        {
            return getPropertyPropsResult;
        }

        const auto findIt = m_propertyDefs.find(prop);
        if (findIt == m_propertyDefs.cend())
        {
            return E_INVALIDARG;
        }

        const Property &property = findIt->second;
        if (pClass != nullptr)
        {
            *pClass = property.parent;
        }
        if (pdwPropFlags != nullptr)
        {
            *pdwPropFlags = 0;
        }
        if (ppvSig != nullptr)
        {
            *ppvSig = nullptr;
        }
        if (pbSig != nullptr)
        {
            *pbSig = 0;
        }
        if (pdwCPlusTypeFlag != nullptr)
        {
            *pdwCPlusTypeFlag = 0;
        }
        if (ppDefaultValue != nullptr)
        {
            *ppDefaultValue = nullptr;
        }
        if (pcchDefaultValue != nullptr)
        {
            *pcchDefaultValue = 0;
        }
        if (pmdSetter != nullptr)
        {
            *pmdSetter = property.setter;
        }
        if (pmdGetter != nullptr)
        {
            *pmdGetter = property.getter;
        }
        if (rmdOtherMethod != nullptr && cMax > 0)
        {
            *rmdOtherMethod = mdMethodDefNil;
        }
        if (pcOtherMethod != nullptr)
        {
            *pcOtherMethod = 0;
        }

        // The metadata API declares the output buffer that receives the name as LPCWSTR.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast) - the API declares the output buffer as LPCWSTR
        return WriteName(property.name, const_cast<WCHAR *>(szProperty), cchProperty, pchProperty);
    }

    HRESULT STDMETHODCALLTYPE GetParamProps(mdParamDef tk, mdMethodDef *pmd, ULONG *pulSequence, LPWSTR szName,
                                            ULONG cchName, ULONG *pchName, DWORD *pdwAttr, DWORD * /*pdwCPlusTypeFlag*/,
                                            UVCP_CONSTANT * /*ppValue*/, ULONG * /*pcchValue*/) override
    {
        requestedParams.push_back(tk);

        if (FAILED(getParamPropsResult))
        {
            return getParamPropsResult;
        }

        const auto findIt = m_params.find(tk);
        if (findIt == m_params.cend())
        {
            return E_INVALIDARG;
        }

        const Param &param = findIt->second;
        if (pmd != nullptr)
        {
            *pmd = param.parent;
        }
        if (pulSequence != nullptr)
        {
            *pulSequence = param.sequence;
        }
        if (pdwAttr != nullptr)
        {
            *pdwAttr = param.flags;
        }

        return WriteName(param.name, szName, cchName, pchName);
    }

    HRESULT STDMETHODCALLTYPE GetCustomAttributeByName(mdToken tkObj, LPCWSTR szName, const void **ppData,
                                                       ULONG *pcbData) override
    {
        if (szName == nullptr)
        {
            return E_INVALIDARG;
        }

        requestedAttributeObjects.push_back(tkObj);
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

    HRESULT STDMETHODCALLTYPE GetNestedClassProps(mdTypeDef tdNestedClass, mdTypeDef *ptdEnclosingClass) override
    {
        if (FAILED(getNestedClassPropsResult))
        {
            return getNestedClassPropsResult;
        }

        if (ptdEnclosingClass == nullptr)
        {
            return E_INVALIDARG;
        }

        if (m_typeDefNames.find(tdNestedClass) == m_typeDefNames.cend())
        {
            return E_INVALIDARG;
        }

        const auto findIt = m_enclosingTypes.find(tdNestedClass);
        if (findIt == m_enclosingTypes.cend())
        {
            return E_FAIL; // The type definition is not nested.
        }

        *ptdEnclosingClass = findIt->second;
        return S_OK;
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
    // Metadata served by the double
    // -------------------------------------------------------------------------

    // The MVID of the metadata scope, served by GetScopeProps().
    GUID mvid{};

    // The names of the types and members served by the double. The enclosing type of each nested type definition is
    // stored in the enclosing type map, which also marks the type definition as nested.
    std::map<mdTypeRef, WSTRING> m_typeRefNames;
    std::map<mdTypeDef, WSTRING> m_typeDefNames;
    // The tokens of the types that the type definitions extend, which GetTypeDefProps() reports.
    std::map<mdTypeDef, mdToken> m_typeDefExtends;
    std::map<mdTypeDef, mdTypeDef> m_enclosingTypes;
    std::map<mdMemberRef, Member> m_memberRefs;
    std::map<mdMethodDef, Member> m_methodDefs;

    // The signatures of the type specifications served by the double, keyed by the specification token.
    std::map<mdTypeSpec, std::vector<uint8_t>> m_typeSpecs;

    // The fields, properties, interface implementations, generic parameters and method parameters served by the
    // double. The token of an item is assigned in the order the items are added, so iterating the map returns the
    // items in token order, the same way as the tables of a real module.
    std::map<mdFieldDef, Field> m_fieldDefs;
    std::map<mdProperty, Property> m_propertyDefs;
    std::map<mdInterfaceImpl, InterfaceImpl> m_interfaceImpls;
    std::map<mdGenericParam, Member> m_genericParams;
    std::map<mdParamDef, Param> m_params;

    // The custom attributes served by the double. The token of an attribute is assigned in the order the
    // attributes are added, so iterating the map returns the attributes in the order they were added.
    std::map<mdCustomAttribute, Attribute> m_attributes;

    // The open enumerations. The states are kept in a std::deque, because the handle of an enumeration is the
    // address of its state and the other states must not move when an enumeration is added or closed.
    std::deque<Enumeration> m_enumerations;

    // The number of references to the object.
    ULONG m_refCount{1};

  protected:

    // Serves an enumeration call: validates the arguments, records the requested batch size, honors the injected
    // result `enumResult` and, on the first call (a nil handle), creates the enumeration from the tokens that
    // `collectFn` returns. Returns S_OK when the batch has items and S_FALSE when the enumeration is exhausted, the
    // same way as the metadata API.
    template <typename CollectFn>
    [[nodiscard]] HRESULT ServeEnumeration(HRESULT enumResult, HCORENUM *phEnum, mdToken *pTokens, ULONG cMax,
                                           ULONG *pCount, const CollectFn &collectFn)
    {
        if (phEnum == nullptr || pCount == nullptr)
        {
            return E_INVALIDARG;
        }

        requestedEnumBatchSizes.push_back(cMax);

        if (FAILED(enumResult))
        {
            return enumResult;
        }

        if (*phEnum == nullptr)
        {
            *phEnum = CreateEnumeration(collectFn());
        }

        *pCount = NextBatch(*phEnum, pTokens, cMax);
        return (*pCount != 0) ? S_OK : S_FALSE;
    }

    // Returns the tokens of the entries in `entries` that belong to the token `parentToken`, in token order. The
    // entries are keyed by their token and store the token of their owner in the `parent` member.
    template <typename EntryToken, typename Entry>
    [[nodiscard]] static std::vector<mdToken> CollectOwnedTokens(const std::map<EntryToken, Entry> &entries,
                                                                 mdToken parentToken)
    {
        std::vector<mdToken> tokens;
        tokens.reserve(entries.size());
        for (const auto &entry : entries)
        {
            if (entry.second.parent == parentToken)
            {
                tokens.push_back(entry.first);
            }
        }
        return tokens;
    }

    // Returns the tokens of the members (methods, fields) in `members` that belong to the type definition with
    // token `parentType` and have the name `pName`, in token order.
    template <typename EntryToken, typename Entry>
    [[nodiscard]] static std::vector<mdToken> CollectNamedMembers(const std::map<EntryToken, Entry> &members,
                                                                  mdTypeDef parentType, const WCHAR *pName)
    {
        std::vector<mdToken> tokens;
        tokens.reserve(members.size());
        for (const auto &entry : members)
        {
            if (entry.second.parent == parentType && entry.second.name == pName)
            {
                tokens.push_back(entry.first);
            }
        }
        return tokens;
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

  private:

    // Makes a metadata token of the given table type (`mdtTypeRef`, ...) and row number.
    [[nodiscard]] static mdToken MakeToken(size_t rid, ULONG32 table)
    {
        return static_cast<mdToken>(TokenFromRid(static_cast<ULONG32>(rid), table));
    }

    // Returns the name of the type with the given token, or nullptr when the double does not serve the type.
    [[nodiscard]] const WSTRING *FindTypeName(mdToken token) const
    {
        if (TypeFromToken(token) == mdtTypeRef)
        {
            const auto findIt = m_typeRefNames.find(token);
            if (findIt != m_typeRefNames.cend())
            {
                return &findIt->second;
            }
        }
        else if (TypeFromToken(token) == mdtTypeDef)
        {
            const auto findIt = m_typeDefNames.find(token);
            if (findIt != m_typeDefNames.cend())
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
            if (findIt == m_memberRefs.cend())
            {
                return nullptr;
            }
            return FindTypeName(findIt->second.parent);
        }
        if (TypeFromToken(typeToken) == mdtMethodDef)
        {
            const auto findIt = m_methodDefs.find(typeToken);
            if (findIt == m_methodDefs.cend())
            {
                return nullptr;
            }
            return FindTypeName(findIt->second.parent);
        }

        return FindTypeName(typeToken);
    }

    // Creates an enumeration that returns the given tokens, and returns its handle.
    HCORENUM CreateEnumeration(std::vector<mdToken> &&tokens)
    {
        m_enumerations.push_back(Enumeration{std::move(tokens), 0});
        return &m_enumerations.back();
    }

    // Stores the next batch of the tokens of the enumeration in `pTokens` and returns the number of tokens stored.
    [[nodiscard]] static ULONG NextBatch(HCORENUM hEnum, mdToken *pTokens, ULONG maxCount)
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

// The explicit instantiation definitions instantiate every virtual member function of the template on all compilers,
// so that the doubles compile the same way with Clang, GCC and MSVC (see
// portability-template-virtual-member-function).
template class FakeMetaDataImportBase<IMetaDataImport>;
template class FakeMetaDataImportBase<IMetaDataImport2>;

// Metadata import of a fake module that implements IMetaDataImport.
using FakeMetaDataImport = FakeMetaDataImportBase<IMetaDataImport>;

// Metadata import of a fake module that implements IMetaDataImport2, which extends IMetaDataImport with generic
// parameters. The metadata layer enumerates the generic parameters of a type or a method and reads their names
// through IMetaDataImport2, so the double implements both interfaces.
class FakeMetaDataImport2 final : public FakeMetaDataImportBase<IMetaDataImport2>
{
  public:

    // Result of GetGenericParamProps() that a test can force to fail.
    HRESULT getGenericParamPropsResult{S_OK};

    // IUnknown

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
    {
        if (ppvObject != nullptr && riid == IID_IMetaDataImport2)
        {
            *ppvObject = static_cast<IMetaDataImport2 *>(this);
            AddRef();
            return S_OK;
        }

        return FakeMetaDataImportBase<IMetaDataImport2>::QueryInterface(riid, ppvObject);
    }

    // IMetaDataImport2

    HRESULT STDMETHODCALLTYPE EnumGenericParams(HCORENUM *phEnum, mdToken tk, mdGenericParam *rGenericParams,
                                                ULONG cMax, ULONG *pcGenericParams) override
    {
        return ServeEnumeration(enumGenericParamsResult, phEnum, rGenericParams, cMax, pcGenericParams,
                                [&] { return CollectOwnedTokens(m_genericParams, tk); });
    }

    HRESULT STDMETHODCALLTYPE GetGenericParamProps(mdGenericParam gp, ULONG * /*pulParamSeq*/,
                                                   DWORD * /*pdwParamFlags*/, mdToken * /*ptOwner*/,
                                                   DWORD * /*reserved*/, LPWSTR wzname, ULONG cchName,
                                                   ULONG *pchName) override
    {
        if (FAILED(getGenericParamPropsResult))
        {
            return getGenericParamPropsResult;
        }

        const auto findIt = m_genericParams.find(gp);
        if (findIt == m_genericParams.cend())
        {
            return E_INVALIDARG;
        }

        return WriteName(findIt->second.name, wzname, cchName, pchName);
    }

    HRESULT STDMETHODCALLTYPE GetMethodSpecProps(mdMethodSpec /*mi*/, mdToken * /*tkParent*/,
                                                 PCCOR_SIGNATURE * /*ppvSigBlob*/, ULONG * /*pcbSigBlob*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumGenericParamConstraints(HCORENUM * /*phEnum*/, mdGenericParam /*tk*/,
                                                          mdGenericParamConstraint * /*rGenericParamConstraints*/,
                                                          ULONG /*cMax*/,
                                                          ULONG * /*pcGenericParamConstraints*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetGenericParamConstraintProps(mdGenericParamConstraint /*gpc*/,
                                                             mdGenericParam * /*ptGenericParam*/,
                                                             mdToken * /*ptkConstraintType*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetPEKind(DWORD * /*pdwPEKind*/, DWORD * /*pdwMachine*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetVersionString(LPWSTR /*pwzBuf*/, DWORD /*ccBufSize*/, DWORD * /*pccBufSize*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumMethodSpecs(HCORENUM * /*phEnum*/, mdToken /*tk*/, mdMethodSpec * /*rMethodSpecs*/,
                                              ULONG /*cMax*/, ULONG * /*pcMethodSpecs*/) override
    {
        return E_NOTIMPL;
    }
};

// Assembly metadata import of a fake module. The metadata layer reads the metadata of an assembly only to find the
// assembly level DebuggerDisplayAttribute or DebuggerTypeProxyAttribute that names the type it applies to, so the
// double serves the token of the assembly of the metadata scope through GetAssemblyFromScope() and the rest of the
// interface is not implemented. The custom attributes of the assembly are registered in the metadata import of the
// module (see FakeMetaDataImportBase::AddCustomAttribute()).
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

        if (riid == unknownIid || riid == IID_IMetaDataAssemblyImport)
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
    mdAssembly assemblyToken{static_cast<mdAssembly>(TokenFromRid(1U, mdtAssembly))};

    // Result of GetAssemblyFromScope() that a test can force to fail.
    HRESULT getAssemblyFromScopeResult{S_OK};

    // The number of references to the object.
    ULONG m_refCount{1};
};

} // namespace MetadataTestUtil

#endif // UNIT_TESTS_METADATA_METADATA_TEST_UTIL_H
