// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/walkers/walkers.h"
#include "metadata/attributes.h"
#include "metadata/enumerations.h"
#include "metadata/helpers.h"
#include "metadata/metadataname.h"
#include "metadata/sigparse.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include <algorithm>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dncdbg::Walkers
{

namespace
{

// The `this` parameter of an extension method, parsed once when the module is loaded. Only its element type
// and metadata type name are kept, so a walk can reject a non-matching method without parsing its signature.
struct ExtensionMethodInfo
{
    mdMethodDef methodDef{mdTokenNil};
    CorElementType thisElemType{ELEMENT_TYPE_MAX};
    std::string thisTypeName;

    ExtensionMethodInfo(mdMethodDef methodDef_, CorElementType thisElemType_, std::string thisTypeName_)
        : methodDef(methodDef_),
          thisElemType(thisElemType_),
          thisTypeName(std::move(thisTypeName_))
    {
    }
};

struct ModuleExtensionMethods
{
    ToRelease<ICorDebugModule> trModule;
    // Cached together with the module, so that a lookup does not have to fetch the metadata
    // interface from the module for each walk.
    ToRelease<IMetaDataImport> trMDImport;
    std::vector<ExtensionMethodInfo> methods;
};

using ExtensionMethodsCache = std::unordered_map<CORDB_ADDRESS, ModuleExtensionMethods>;

std::mutex &GetExtensionMethodsMutex()
{
    static std::mutex extensionMethodsMutex;
    return extensionMethodsMutex;
}

ExtensionMethodsCache &GetExtensionMethodsCache()
{
    static ExtensionMethodsCache extensionMethodsCache;
    return extensionMethodsCache;
}

// Orders type names by their characters, as required by std::lower_bound() and std::binary_search() on a sorted
// list of type names. The comparator is called with both `std::string` and `std::string_view` operands,
// so both sides are templated.
struct NameLess
{
    template <typename Lhs, typename Rhs>
    bool operator()(const Lhs &lhs, const Rhs &rhs) const
    {
        return std::string_view(lhs) < std::string_view(rhs);
    }
};

// Inserts `name` into the sorted `names` list, skipping duplicates. The number of names is small
// (the type itself, its base types and their interfaces), so a sorted vector is both faster and
// more memory efficient than a hash set: no node allocations, no hashing, cache-friendly lookups.
void AddTypeName(std::vector<std::string> &names, std::string_view name)
{
    const auto pos = std::lower_bound(names.cbegin(), names.cend(), name, NameLess{});
    if (pos == names.cend() || std::string_view(*pos) != name)
    {
        names.emplace(pos, name);
    }
}

[[nodiscard]] bool HasTypeName(const std::vector<std::string> &names, std::string_view name)
{
    return std::binary_search(names.cbegin(), names.cend(), name, NameLess{});
}

// Checks the cached `this` parameter of an extension method against the input element type.
// Class-like types and arrays match by the metadata type name, strings by the element type or the name,
// and all other types by the element type only.
[[nodiscard]] bool IsThisParamMatch(const ExtensionMethodInfo &method, CorElementType elemType,
                                    const std::vector<std::string> &ifaceTypeNames)
{
    if (elemType == ELEMENT_TYPE_CLASS || elemType == ELEMENT_TYPE_VALUETYPE ||
        elemType == ELEMENT_TYPE_SZARRAY || elemType == ELEMENT_TYPE_ARRAY)
    {
        return HasTypeName(ifaceTypeNames, method.thisTypeName);
    }
    if (elemType == ELEMENT_TYPE_STRING)
    {
        return method.thisElemType == elemType || HasTypeName(ifaceTypeNames, method.thisTypeName);
    }
    return method.thisElemType == elemType;
}

// Collects the "metadata" type name and the "metadata" names of all implemented interfaces,
// including the interfaces inherited from base types. This is required for extension method
// resolution on types whose interfaces are declared on a base class (e.g. CastICollectionIterator<int>,
// whose IEnumerable<TResult> is implemented by the base Iterator<TResult>).
// Note, `names` stays sorted (see AddTypeName()).
HRESULT FillClassAndInterfaceNames(ICorDebugType *pInputType, std::vector<std::string> &names)
{
    HRESULT hr = S_OK;

    ToRelease<ICorDebugType> trCurrentType(pInputType);
    trCurrentType->AddRef();
    while (trCurrentType != nullptr)
    {
        ToRelease<ICorDebugClass> trClass;
        IfFailRet(trCurrentType->GetClass(&trClass));
        ToRelease<ICorDebugModule> trModule;
        IfFailRet(trClass->GetModule(&trModule));
        mdTypeDef typeDef = mdTypeDefNil;
        IfFailRet(trClass->GetToken(&typeDef));
        ToRelease<IMetaDataImport> trMDImport;
        IfFailRet(trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));
        std::string typeName;
        IfFailRet(MetadataHelpers::GetFQMDTypeNameByToken(typeDef, trMDImport, typeName));

        AddTypeName(names, typeName);

        MetadataEnumerations::ForEachInterfaceImpl(trMDImport, typeDef,
            [&](mdInterfaceImpl ifaceImpl) -> HRESULT
            {
                mdToken tkIface = mdTokenNil;
                if (FAILED(trMDImport->GetInterfaceImplProps(ifaceImpl, nullptr, &tkIface)))
                {
                    return S_OK;
                }

                std::string ifaceTypeName;
                if (FAILED(MetadataHelpers::GetFQMDTypeNameByToken(tkIface, trMDImport, ifaceTypeName)))
                {
                    return S_OK;
                }

                AddTypeName(names, ifaceTypeName);
                return S_OK;
            });

        ToRelease<ICorDebugType> trBaseType;
        if (FAILED(trCurrentType->GetBase(&trBaseType)) || trBaseType == nullptr)
        {
            break;
        }
        trCurrentType = trBaseType.Detach();
    }
    return S_OK;
}

HRESULT FillModuleExtensionMethodsCache(ICorDebugModule *pModule)
{
    // https://learn.microsoft.com/en-us/dotnet/api/system.runtime.compilerservices.extensionattribute
    // Indicates that a method is an extension method, or that a class or assembly contains extension methods.
    static const WSTRING extensionAttribute(W("System.Runtime.CompilerServices.ExtensionAttribute"));
    HRESULT hr = S_OK;

    CORDB_ADDRESS modAddress = 0;
    IfFailRet(pModule->GetBaseAddress(&modAddress));

    // The module load callback can be delivered more than once for the same module, so skip the
    // type enumeration for a module that is already cached.
    {
        const std::scoped_lock lock(GetExtensionMethodsMutex());
        if (GetExtensionMethodsCache().count(modAddress) != 0)
        {
            return S_OK;
        }
    }

    ToRelease<IMetaDataImport> trMDImport;
    IfFailRet(pModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

    ToRelease<IMetaDataAssemblyImport> trAssemblyImport;
    mdAssembly assemblyToken = mdAssemblyNil;
    if (SUCCEEDED(pModule->GetMetaDataInterface(IID_IMetaDataAssemblyImport, reinterpret_cast<IUnknown **>(&trAssemblyImport))) &&
        SUCCEEDED(trAssemblyImport->GetAssemblyFromScope(&assemblyToken)) &&
        !HasAttribute(trMDImport, assemblyToken, extensionAttribute))
    {
        return S_OK;
    }

    std::vector<ExtensionMethodInfo> moduleMethods;
    // Reused between methods: ParseMethodSig() clears them on entry.
    SigElementType returnElementType;
    std::vector<SigElementType> argElementTypes;
    IfFailRet(MetadataEnumerations::ForEachTypeDef(trMDImport,
        [&](mdTypeDef typeDef) -> HRESULT
        {
            if (!HasAttribute(trMDImport, typeDef, extensionAttribute))
            {
                return S_OK;
            }

            IfFailRet(MetadataEnumerations::ForEachMethod(trMDImport, typeDef,
                [&](mdMethodDef methodDef) -> HRESULT
                {
                    DWORD methodAttr = 0;
                    PCCOR_SIGNATURE pSig = nullptr;
                    ULONG cbSig = 0;
                    if (FAILED(trMDImport->GetMethodProps(methodDef, nullptr, nullptr, 0, nullptr,
                                                          &methodAttr, &pSig, &cbSig, nullptr, nullptr)) ||
                        (methodAttr & (mdMemberAccessMask | mdStatic)) != (mdPublic | mdStatic) || // NOLINT(bugprone-signed-bitwise)
                        !HasAttribute(trMDImport, methodDef, extensionAttribute) ||
                        pSig == nullptr || cbSig == 0)
                    {
                        return S_OK;
                    }

                    // Extension methods explicitly provide `this` as the first parameter.
                    if (FAILED(ParseMethodSig(trMDImport, methodDef, pSig, pSig + cbSig, returnElementType,
                                              argElementTypes, false)) ||
                        argElementTypes.empty())
                    {
                        return S_OK;
                    }

                    SigElementType &thisArg = argElementTypes.at(0);
                    moduleMethods.emplace_back(methodDef, thisArg.elemType, std::move(thisArg.metadataTypeName));
                    return S_OK;
                }));

            return S_OK;
        }));

    if (moduleMethods.empty())
    {
        return S_OK;
    }

    moduleMethods.shrink_to_fit();

    const std::scoped_lock lock(GetExtensionMethodsMutex());

    // The module could be loaded (or unloaded and loaded again) while the metadata was enumerated,
    // so an entry that already exists wins and no module reference is taken for it.
    auto [cacheEntry, inserted] = GetExtensionMethodsCache().try_emplace(modAddress);
    if (!inserted)
    {
        return S_OK;
    }

    pModule->AddRef();
    cacheEntry->second.trModule = pModule;
    cacheEntry->second.trMDImport = std::move(trMDImport);
    cacheEntry->second.methods = std::move(moduleMethods);

    return S_OK;
}

} // unnamed namespace

HRESULT WalkExtensionMethods(ICorDebugType *pInputType, CorElementType elemType, const WalkMethodsCallback &cb)
{
    HRESULT hr = S_OK;

    // Sorted "metadata" type names that the `this` parameter of an extension method can match.
    std::vector<std::string> ifaceTypeNames;

    if (elemType == ELEMENT_TYPE_CLASS || elemType == ELEMENT_TYPE_VALUETYPE)
    {
        IfFailRet(FillClassAndInterfaceNames(pInputType, ifaceTypeNames));
    }
    else if (elemType == ELEMENT_TYPE_SZARRAY)
    {
        // Note, arrays use a metadata type name check, not elemType.
        std::string typeName;
        IfFailRet(MetadataHelpers::GetFQMDTypeNameByICorType(pInputType, typeName));
        AddTypeName(ifaceTypeNames, typeName);

        // Base Class Library collection interfaces for arrays.
        for (const char *ifaceName : {
                    "System.Collections.Generic.IList`1",
                    "System.Collections.Generic.ICollection`1",
                    "System.Collections.Generic.IEnumerable`1",
                    "System.Collections.Generic.IReadOnlyList`1",
                    "System.Collections.Generic.IReadOnlyCollection`1",
                    "System.Collections.IList",
                    "System.Collections.ICollection",
                    "System.Collections.IEnumerable"
                })
        {
            AddTypeName(ifaceTypeNames, ifaceName);
        }
    }
    else if (elemType == ELEMENT_TYPE_ARRAY)
    {
        // Note, arrays use a metadata type name check, not elemType.
        std::string typeName;
        IfFailRet(MetadataHelpers::GetFQMDTypeNameByICorType(pInputType, typeName));
        AddTypeName(ifaceTypeNames, typeName);

        // Base Class Library collection interfaces for arrays.
        for (const char *ifaceName : {
                    "System.Collections.IList",
                    "System.Collections.ICollection",
                    "System.Collections.IEnumerable"
                })
        {
            AddTypeName(ifaceTypeNames, ifaceName);
        }
    }
    else if (elemType == ELEMENT_TYPE_STRING)
    {
        // Note, strings don't need a metadata type name, since they use elemType for the check.

        // Base Class Library collection interfaces for strings.
        for (const char *ifaceName : {
                    "System.Collections.Generic.IEnumerable`1",
                    "System.Collections.IEnumerable"
                })
        {
            AddTypeName(ifaceTypeNames, ifaceName);
        }
    }

    const std::scoped_lock lock(GetExtensionMethodsMutex());

    // Reused between methods: ParseMethodSig() clears them on entry, so the buffers stay
    // allocated while only the methods that can match pay for the parsed data.
    SigElementType returnElementType;
    std::vector<SigElementType> argElementTypes;

    for (const auto &cacheEntry : GetExtensionMethodsCache())
    {
        const ModuleExtensionMethods &extensionMethods = cacheEntry.second;
        IMetaDataImport *pMDImport = extensionMethods.trMDImport.GetPtr();
        ICorDebugModule *pModule = extensionMethods.trModule.GetPtr();

        for (const ExtensionMethodInfo &method : extensionMethods.methods)
        {
            // The `this` parameter was parsed on module load, so the methods that can't match
            // are rejected here without a metadata call or a signature parse.
            if (!IsThisParamMatch(method, elemType, ifaceTypeNames))
            {
                continue;
            }

            PCCOR_SIGNATURE pSig = nullptr;
            ULONG cbSig = 0;
            if (FAILED(pMDImport->GetMethodProps(method.methodDef, nullptr, nullptr, 0, nullptr, nullptr,
                                                 &pSig, &cbSig, nullptr, nullptr)) ||
                pSig == nullptr || cbSig == 0)
            {
                continue;
            }

            uint32_t methodGenParamCount = 0;
            if (FAILED(ParseMethodSig(pMDImport, method.methodDef, pSig, pSig + cbSig, returnElementType,
                                      argElementTypes, false, &methodGenParamCount)) ||
                argElementTypes.empty())
            {
                continue;
            }

            const auto readMethodName = [&](WCHAR *buf, ULONG size, ULONG *pNeeded) -> HRESULT
            {
                return pMDImport->GetMethodProps(method.methodDef, nullptr, buf, size, pNeeded,
                                                 nullptr, nullptr, nullptr, nullptr, nullptr);
            };
            std::string funcName;
            if (FAILED(MetadataName::ReadUtf8(readMethodName, funcName)))
            {
                continue;
            }

            const auto getFunction = [&](ICorDebugFunction **ppResultFunction) -> HRESULT
            {
                return pModule->GetFunctionFromToken(method.methodDef, ppResultFunction);
            };

            // Pass `false` as isStatic - extension methods require `this` as their first parameter.
            // Note, extension methods explicitly provide `this` as the first argument in argElementTypes.
            IfFailRet(cb(false, funcName, returnElementType, argElementTypes, methodGenParamCount, getFunction));
            if (hr == S_CAN_EXIT)
            {
                return S_OK;
            }
        }
    }

    return S_OK;
}

HRESULT ManagedCallbackLoadModule(ICorDebugModule *pModule)
{
    return FillModuleExtensionMethodsCache(pModule);
}

HRESULT ManagedCallbackUnloadModule(ICorDebugModule *pModule)
{
    HRESULT hr = S_OK;
    CORDB_ADDRESS modAddress = 0;
    IfFailRet(pModule->GetBaseAddress(&modAddress));

    // The removed entry is destroyed after the lock is released, so COM references are not released under it.
    ExtensionMethodsCache::node_type removedEntry;
    {
        const std::scoped_lock lock(GetExtensionMethodsMutex());
        removedEntry = GetExtensionMethodsCache().extract(modAddress);
    }

    return S_OK;
}

// Cleans up the Walkers internal state. See Cleanup() in evaluation.cpp.
void WalkExtensionMethodsCleanup()
{
    // The removed entries are destroyed after the lock is released, so COM references are not released under it.
    ExtensionMethodsCache removedEntries;
    {
        const std::scoped_lock lock(GetExtensionMethodsMutex());
        GetExtensionMethodsCache().swap(removedEntries);
    }
}

} // namespace dncdbg::Walkers
