// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/evalhelpers/typeproxy.h"
#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "metadata/attributes.h"
#include "metadata/enumerations.h"
#include "metadata/helpers.h"
#include "metadata/modules.h"
#include "metadata/sigparse.h"
#include "utils/filesystem.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <algorithm>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace DNCDbg::TypeProxy
{

namespace
{

std::mutex &GetDebuggerTypeProxyMutex()
{
    static std::mutex debuggerTypeProxyMutex;
    return debuggerTypeProxyMutex;
}

struct DebuggerTypeProxyCache
{
    CORDB_ADDRESS proxyTypeModAddress{0};
    mdMethodDef methodDef{mdMethodDefNil};
    uint32_t enclosingTypesParamCount{0};

    // The constructor token is set only for types with a proxy, so a default entry means
    // that the type was checked and has no proxy.
    [[nodiscard]] bool HasProxy() const
    {
        return methodDef != mdMethodDefNil;
    }
};

// The presence of a type in the cache means that the type has already been checked for the
// DebuggerTypeProxyAttribute. The entry holds the proxy data when the type has a proxy.
using TypeProxyCache = std::unordered_map<CORDB_ADDRESS, std::unordered_map<mdTypeDef, DebuggerTypeProxyCache>>;

TypeProxyCache &GetDebuggerTypeProxyCache()
{
    static TypeProxyCache debuggerTypeProxyCache;
    return debuggerTypeProxyCache;
}

using TypeProxyModuleCache = std::unordered_map<CORDB_ADDRESS, ToRelease<ICorDebugModule>>;

TypeProxyModuleCache &GetDebuggerTypeProxyModuleCache()
{
    static TypeProxyModuleCache debuggerTypeProxyModuleCache;
    return debuggerTypeProxyModuleCache;
}

// Removes the leading and trailing whitespace from a std::string_view.
std::string_view TrimString(std::string_view str)
{
    const auto first = str.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos)
    {
        return {};
    }
    const auto last = str.find_last_not_of(" \t\r\n");
    return str.substr(first, (last - first + 1));
}

void ParseTypeName(std::string_view proxyTypeName, std::vector<std::string_view> &typeNameParts,
                   std::string &assemblyName)
{
    // 1. Separate the full type info from the assembly metadata using the first comma.
    const auto firstComma = proxyTypeName.find(',');
    const std::string_view typePart = TrimString(proxyTypeName.substr(0, firstComma));
    const std::string_view remainder =
        (firstComma != std::string_view::npos) ? proxyTypeName.substr(firstComma + 1) : std::string_view{};

    // 2. Extract the assembly name if it exists.
    if (!remainder.empty())
    {
        const auto nextComma = remainder.find(',');
        const std::string_view assemblyPart = TrimString(remainder.substr(0, nextComma));

        // The assembly name cannot start with an assembly property, such as "Version=", "Culture=" or
        // "PublicKeyToken=".
        if (!assemblyPart.empty() &&
            assemblyPart.rfind("Version=", 0) != 0 &&
            assemblyPart.rfind("Culture=", 0) != 0 &&
            assemblyPart.rfind("PublicKeyToken=", 0) != 0)
        {
            assemblyName.assign(assemblyPart);
        }
    }

    // 3. Split the type part by the '+' delimiter (nested classes).
    // The parts are views into `proxyTypeName`, so their parsing does not allocate.
    // The counting pass is a cheap linear scan, and it lets the vector be allocated once for the exact size.
    const auto nestedCount = static_cast<size_t>(std::count(typePart.cbegin(), typePart.cend(), '+'));
    const size_t typePartCount = typePart.empty() ? size_t{0} : size_t{1};
    typeNameParts.reserve(typeNameParts.size() + nestedCount + typePartCount);

    size_t start = 0;
    while (start < typePart.size())
    {
        const auto plusPos = typePart.find('+', start);
        typeNameParts.emplace_back(TrimString(typePart.substr(start, plusPos - start)));

        if (plusPos == std::string_view::npos)
        {
            break;
        }
        start = plusPos + 1;
    }
}

void GetParameterMetadataTypeNames(IMetaDataImport *pMDImport, mdTypeDef currentTypeDef,
                                   std::unordered_set<std::string> &parameterMetadataTypeNames)
{
    // Add the class name itself.
    std::string metadataTypeName;
    if (SUCCEEDED(MetadataHelpers::GetFQMDTypeNameByToken(currentTypeDef, pMDImport, metadataTypeName)))
    {
        parameterMetadataTypeNames.emplace(std::move(metadataTypeName));
    }

    // Add all interface names.
    MetadataEnumerations::ForEachInterfaceImpl(pMDImport, currentTypeDef, [&](mdInterfaceImpl ifaceImpl) -> HRESULT
    {
        mdToken tkIface = mdTokenNil;
        if (FAILED(pMDImport->GetInterfaceImplProps(ifaceImpl, nullptr, &tkIface)))
        {
            return S_OK;
        }

        std::string ifaceTypeName;
        if (FAILED(MetadataHelpers::GetFQMDTypeNameByToken(tkIface, pMDImport, ifaceTypeName)))
        {
            return S_OK;
        }

        parameterMetadataTypeNames.emplace(std::move(ifaceTypeName));
        return S_OK;
    });
}

HRESULT GetConstructorFunction(ICorDebugModule *pModule, IMetaDataImport *pMDImport, mdTypeDef typeDef,
                               const std::unordered_set<std::string> &parameterMetadataTypeNames,
                               mdMethodDef &constrMethodDef, ICorDebugFunction **ppConstrFunction)
{
    constrMethodDef = mdMethodDefNil;

    HRESULT hr = S_OK;
    // Reused across candidates; ParseMethodSig() clears both outputs on entry.
    SigElementType returnElementType;
    std::vector<SigElementType> argElementTypes;
    MetadataEnumerations::ForEachMethodWithName(pMDImport, W(".ctor"), typeDef,
                                                [&](mdMethodDef enumMethodDef) -> HRESULT
    {
        DWORD methodAttr = 0;
        PCCOR_SIGNATURE pSig = nullptr;
        ULONG cbSig = 0;
        if (FAILED(pMDImport->GetMethodProps(enumMethodDef, nullptr, nullptr, 0, nullptr, &methodAttr, &pSig, &cbSig,
                                             nullptr, nullptr)))
        {
            return S_OK;
        }

        if ((methodAttr & mdMemberAccessMask) != mdPublic ||
            (methodAttr & mdStatic) != 0U ||
            (methodAttr & mdRTSpecialName) == 0U)
        {
            return S_OK;
        }

        if (FAILED(ParseMethodSig(pMDImport, enumMethodDef, pSig, pSig + cbSig, returnElementType, argElementTypes)))
        {
            return S_OK;
        }

        if (argElementTypes.size() != 1 || parameterMetadataTypeNames.find(argElementTypes.front().metadataTypeName) ==
                                               parameterMetadataTypeNames.cend())
        {
            return S_OK;
        }

        constrMethodDef = enumMethodDef;
        return S_CAN_EXIT; // Stop the enumeration after the first match.
    });

    if (constrMethodDef == mdMethodDefNil)
    {
        return E_FAIL;
    }

    IfFailRet(pModule->GetFunctionFromToken(constrMethodDef, ppConstrFunction));
    return S_OK;
}

HRESULT GetConstructorTypeParams(ICorDebugThread *pThread, ICorDebugType *pType, uint32_t enclosingTypesParamCount,
                                 std::vector<ToRelease<ICorDebugType>> &trTypeParams)
{
    // System.Object is used as the type argument for the type parameters of the enclosing classes.
    ToRelease<ICorDebugType> trObjectType;
    if (enclosingTypesParamCount != 0)
    {
        HRESULT hr = S_OK;
        ToRelease<ICorDebugValue> trNullObjectValue;
        ToRelease<ICorDebugEval> trEval;
        IfFailRet(pThread->CreateEval(&trEval));
        IfFailRet(trEval->CreateValue(ELEMENT_TYPE_CLASS, nullptr, &trNullObjectValue));
        ToRelease<ICorDebugValue2> trNullObjectValue2;
        IfFailRet(
            trNullObjectValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trNullObjectValue2)));
        IfFailRet(trNullObjectValue2->GetExactType(&trObjectType));
    }

    ToRelease<ICorDebugTypeEnum> trTypeEnum;
    const bool hasTypeEnum = SUCCEEDED(pType->EnumerateTypeParameters(&trTypeEnum));
    ULONG proxyTypeParamCount = 0;
    if (hasTypeEnum && FAILED(trTypeEnum->GetCount(&proxyTypeParamCount)))
    {
        // A failed count query only skips the reservation, and the enumeration below still runs.
        proxyTypeParamCount = 0;
    }

    // The final size is known upfront in the common case, so the result vector is allocated once,
    // without reallocation.
    trTypeParams.reserve(trTypeParams.size() + enclosingTypesParamCount + proxyTypeParamCount);

    for (uint32_t i = 0; i < enclosingTypesParamCount; i++)
    {
        trObjectType->AddRef();
        trTypeParams.emplace_back(trObjectType.GetPtr());
    }

    // Add the proxy class type parameters directly, without an intermediate collection.
    if (hasTypeEnum)
    {
        ICorDebugType *pCurType = nullptr;
        ULONG fetched = 0;
        while (SUCCEEDED(trTypeEnum->Next(1, &pCurType, &fetched)) && fetched == 1)
        {
            trTypeParams.emplace_back(pCurType);
        }
    }

    return S_OK;
}

HRESULT DetectDebuggerTypeProxyAttribute(ICorDebugType *pType, std::string &proxyTypeName, mdTypeDef &proxyAttrTypeDef,
                                         ToRelease<ICorDebugModule> &trProxyAttrModule)
{
    pType->AddRef();
    ToRelease<ICorDebugType> trTestType(pType);
    while (true)
    {
        trProxyAttrModule.Free();
        ToRelease<ICorDebugClass> trClass;
        mdTypeDef attrTypeDef = mdTypeDefNil;
        ToRelease<IMetaDataImport> trMDImport;
        if (FAILED(trTestType->GetClass(&trClass)) ||
            FAILED(trClass->GetModule(&trProxyAttrModule)) ||
            FAILED(trClass->GetToken(&attrTypeDef)) ||
            FAILED(trProxyAttrModule->GetMetaDataInterface(IID_IMetaDataImport,
                                                           reinterpret_cast<IUnknown **>(&trMDImport))))
        {
            break;
        }

        if (HasDebuggerAttribute(trMDImport, attrTypeDef, DebuggerAttribute::TypeProxy, proxyTypeName))
        {
            proxyAttrTypeDef = attrTypeDef;
            break;
        }

        ToRelease<IMetaDataAssemblyImport> trAssemblyImport;
        mdAssembly assemblyToken = mdAssemblyNil;
        if (SUCCEEDED(trProxyAttrModule->GetMetaDataInterface(IID_IMetaDataAssemblyImport,
                                                              reinterpret_cast<IUnknown **>(&trAssemblyImport))) &&
            SUCCEEDED(trAssemblyImport->GetAssemblyFromScope(&assemblyToken)))
        {
            std::string detectTypeName;
            if (SUCCEEDED(MetadataHelpers::GetFQMDTypeNameByToken(attrTypeDef, trMDImport, detectTypeName)) &&
                HasAssemblyDebuggerAttribute(trMDImport, assemblyToken, DebuggerAttribute::TypeProxy, detectTypeName,
                                             proxyTypeName))
            {
                proxyAttrTypeDef = attrTypeDef;
                break;
            }
        }

        ToRelease<ICorDebugType> trBaseType;
        if (FAILED(trTestType->GetBase(&trBaseType)) || trBaseType == nullptr)
        {
            break;
        }
        // Move instead of Detach(), so the previous type is released by the move assignment itself.
        trTestType = std::move(trBaseType);
    }

    return (proxyAttrTypeDef != mdTypeDefNil && !proxyTypeName.empty() && trProxyAttrModule != nullptr) ? S_OK : E_FAIL;
}

HRESULT GetDebuggerTypeProxyValueImpl(ICorDebugThread *pThread, ICorDebugModule *pModule, ICorDebugModule *pAttrModule,
                                      ICorDebugValue *pFrontValue, ICorDebugType *pType, mdTypeDef currentTypeDef,
                                      mdTypeDef proxyAttrTypeDef, const std::string &proxyTypeName,
                                      ICorDebugValue **ppTypeProxyValue)
{
    HRESULT hr = S_OK;

    std::vector<std::string_view> proxyTypeNameParts;
    std::string assemblyName;
    ParseTypeName(proxyTypeName, proxyTypeNameParts, assemblyName);

    pAttrModule->AddRef();
    ToRelease<ICorDebugModule> trProxyTypeModule(pAttrModule);
    if (!assemblyName.empty())
    {
        std::vector<WCHAR> wModName;
        std::string moduleName;
        IfFailRet(Modules::ForEachModule(pThread, [&](ICorDebugModule *pTestModule) -> HRESULT
        {
            uint32_t nameLen = 0;
            if (FAILED(pTestModule->GetName(0, &nameLen, nullptr)) || nameLen == 0)
            {
                return S_OK;
            }

            if (wModName.size() < nameLen)
            {
                wModName.resize(nameLen);
            }

            if (FAILED(pTestModule->GetName(nameLen, nullptr, wModName.data())))
            {
                return S_OK;
            }

            moduleName = ToUtf8(wModName.data());
            if (RemoveExtension(GetBasename(moduleName)) != assemblyName)
            {
                return S_OK;
            }

            trProxyTypeModule.Free();
            pTestModule->AddRef();
            trProxyTypeModule = pTestModule;
            return S_CAN_EXIT; // Stop the enumeration after the first match.
        }));
    }

    ToRelease<IMetaDataImport> trMDImport;
    IfFailRet(trProxyTypeModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

    mdTypeDef typeDef = mdTypeDefNil;
    // A simple name is the name of a class nested in the type that declares the attribute, so it is looked up in the
    // scope of that type, without walking the name parts.
    if (proxyTypeNameParts.size() == 1 &&
        assemblyName.empty() &&
        proxyTypeNameParts.front().find('.') == std::string_view::npos)
    {
        const WSTRING wProxyTypeName = ToUtf16(proxyTypeNameParts.front());
        IfFailRet(trMDImport->FindTypeDefByName(wProxyTypeName.c_str(), proxyAttrTypeDef, &typeDef));
    }

    if (typeDef == mdTypeDefNil)
    {
        mdToken enclosingClass = mdTypeDefNil;
        for (const std::string_view namePart : proxyTypeNameParts)
        {
            const WSTRING wNamePart = ToUtf16(namePart);
            IfFailRet(trMDImport->FindTypeDefByName(wNamePart.c_str(), enclosingClass, &typeDef));
            enclosingClass = typeDef;
        }
    }

    // Get the fully-qualified proxy type name, which names the resolved type and its enclosing types.
    std::string fullProxyTypeName;
    IfFailRet(MetadataHelpers::GetFQMDTypeNameByToken(typeDef, trMDImport, fullProxyTypeName));
    proxyTypeNameParts.clear();
    std::string ignoredAssemblyName; // Assembly name is not needed for the resolved type.
    ParseTypeName(fullProxyTypeName, proxyTypeNameParts, ignoredAssemblyName);

    // proxyAttrTypeDef is a token in the metadata of the module of the type that the attribute was read for, which is
    // not always the module of the proxy type, so the names of the constructor argument candidates are collected from
    // the metadata of the attribute module.
    ToRelease<IMetaDataImport> trAttrMDImport;
    IfFailRet(pAttrModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trAttrMDImport)));

    std::unordered_set<std::string> parameterMetadataTypeNames;
    GetParameterMetadataTypeNames(trAttrMDImport, proxyAttrTypeDef, parameterMetadataTypeNames);

    mdMethodDef constrMethodDef = mdMethodDefNil;
    ToRelease<ICorDebugFunction> trConstrFunction;
    IfFailRet(GetConstructorFunction(trProxyTypeModule, trMDImport, typeDef, parameterMetadataTypeNames,
                                     constrMethodDef, &trConstrFunction));

    // The cache is keyed by the module addresses, so the addresses are read before the constructor of the proxy class
    // is called: a module without a base address fails the call without running the constructor.
    CORDB_ADDRESS modAddress = 0;
    IfFailRet(pModule->GetBaseAddress(&modAddress));
    CORDB_ADDRESS proxyTypeModAddress = 0;
    IfFailRet(trProxyTypeModule->GetBaseAddress(&proxyTypeModAddress));

    // Type parameters of the enclosing classes are passed before the proxy class ones.
    uint32_t enclosingTypesParamCount = 0;
    for (size_t i = 0; i + 1 < proxyTypeNameParts.size(); i++)
    {
        enclosingTypesParamCount += MetadataHelpers::ParseTotalGenericArity(proxyTypeNameParts.at(i));
    }

    std::vector<ToRelease<ICorDebugType>> trTypeParams;
    IfFailRet(GetConstructorTypeParams(pThread, pType, enclosingTypesParamCount, trTypeParams));
    IfFailRet(EvalExec::CallConstructor(pThread, trConstrFunction, trTypeParams, &pFrontValue, 1, ppTypeProxyValue));

    const std::scoped_lock lock(GetDebuggerTypeProxyMutex());

    // The type was marked as checked before the detection, so the default entry is replaced with the cache data.
    GetDebuggerTypeProxyCache()
        .try_emplace(modAddress)
        .first->second.insert_or_assign(
            currentTypeDef, DebuggerTypeProxyCache{proxyTypeModAddress, constrMethodDef, enclosingTypesParamCount});

    TypeProxyModuleCache &debuggerTypeProxyModuleCache = GetDebuggerTypeProxyModuleCache();

    if (debuggerTypeProxyModuleCache.find(proxyTypeModAddress) == debuggerTypeProxyModuleCache.cend())
    {
        debuggerTypeProxyModuleCache.emplace(proxyTypeModAddress, trProxyTypeModule.Detach());
    }

    return S_OK;
}

HRESULT GetCachedDebuggerTypeProxyValue(ICorDebugThread *pThread, ICorDebugModule *pModule, ICorDebugValue *pFrontValue,
                                        ICorDebugType *pType, mdTypeDef currentTypeDef, bool &typeChecked,
                                        ICorDebugValue **ppTypeProxyValue)
{
    typeChecked = false;

    HRESULT hr = S_OK;
    CORDB_ADDRESS modAddress = 0;
    IfFailRet(pModule->GetBaseAddress(&modAddress));

    // The cache data and the module reference are taken under the lock, so the debugger calls
    // below are made without holding it.
    DebuggerTypeProxyCache proxyCache;
    ToRelease<ICorDebugModule> trProxyTypeModule;
    {
        const std::scoped_lock lock(GetDebuggerTypeProxyMutex());

        TypeProxyCache &debuggerTypeProxyCache = GetDebuggerTypeProxyCache();

        const auto findCacheByModule = debuggerTypeProxyCache.find(modAddress);
        if (findCacheByModule == debuggerTypeProxyCache.cend())
        {
            // The type is checked for the first time; mark it as checked for the next call.
            debuggerTypeProxyCache.try_emplace(modAddress).first->second.try_emplace(currentTypeDef);
            return E_FAIL;
        }

        const auto findCacheByType = findCacheByModule->second.find(currentTypeDef);
        if (findCacheByType == findCacheByModule->second.cend())
        {
            findCacheByModule->second.try_emplace(currentTypeDef);
            return E_FAIL;
        }

        // The type has already been checked; the entry tells whether it has a proxy.
        typeChecked = true;

        proxyCache = findCacheByType->second;
        if (!proxyCache.HasProxy())
        {
            return E_FAIL;
        }

        TypeProxyModuleCache &debuggerTypeProxyModuleCache = GetDebuggerTypeProxyModuleCache();
        const auto findProxyTypeModule = debuggerTypeProxyModuleCache.find(proxyCache.proxyTypeModAddress);
        if (findProxyTypeModule == debuggerTypeProxyModuleCache.cend())
        {
            // The module holding the proxy type has already been unloaded.
            return E_FAIL;
        }

        findProxyTypeModule->second->AddRef();
        trProxyTypeModule = findProxyTypeModule->second.GetPtr();
    }

    ToRelease<ICorDebugFunction> trConstrFunction;
    IfFailRet(trProxyTypeModule->GetFunctionFromToken(proxyCache.methodDef, &trConstrFunction));

    std::vector<ToRelease<ICorDebugType>> trTypeParams;
    IfFailRet(GetConstructorTypeParams(pThread, pType, proxyCache.enclosingTypesParamCount, trTypeParams));

    IfFailRet(EvalExec::CallConstructor(pThread, trConstrFunction, trTypeParams, &pFrontValue, 1, ppTypeProxyValue));

    return S_OK;
}

} // unnamed namespace

HRESULT GetDebuggerTypeProxyValue(ICorDebugThread *pThread, ICorDebugModule *pModule, ICorDebugValue *pFrontValue,
                                  ICorDebugType *pType, mdTypeDef currentTypeDef, ICorDebugValue **ppTypeProxyValue)
{
    bool typeChecked = false;
    if (SUCCEEDED(GetCachedDebuggerTypeProxyValue(pThread, pModule, pFrontValue, pType, currentTypeDef, typeChecked,
                                                  ppTypeProxyValue)))
    {
        return S_OK;
    }

    if (typeChecked)
    {
        return E_FAIL;
    }

    std::string proxyTypeName;
    mdTypeDef proxyAttrTypeDef = mdTypeDefNil;
    ToRelease<ICorDebugModule> trProxyAttrModule;
    if (FAILED(DetectDebuggerTypeProxyAttribute(pType, proxyTypeName, proxyAttrTypeDef, trProxyAttrModule)))
    {
        return E_FAIL;
    }

    if (SUCCEEDED(GetDebuggerTypeProxyValueImpl(pThread, pModule, trProxyAttrModule, pFrontValue, pType, currentTypeDef,
                                                proxyAttrTypeDef, proxyTypeName, ppTypeProxyValue)))
    {
        return S_OK;
    }

    // The thread state may be invalid; reset the checked status and try again next time.
    CORDB_ADDRESS modAddress = 0;
    if (SUCCEEDED(pModule->GetBaseAddress(&modAddress)))
    {
        const std::scoped_lock lock(GetDebuggerTypeProxyMutex());
        TypeProxyCache &debuggerTypeProxyCache = GetDebuggerTypeProxyCache();
        const auto findCacheByModule = debuggerTypeProxyCache.find(modAddress);
        if (findCacheByModule != debuggerTypeProxyCache.cend())
        {
            findCacheByModule->second.erase(currentTypeDef);
        }
    }

    return E_FAIL;
}

HRESULT ManagedCallbackUnloadModule(ICorDebugModule *pModule)
{
    HRESULT hr = S_OK;
    CORDB_ADDRESS modAddress = 0;
    IfFailRet(pModule->GetBaseAddress(&modAddress));

    const std::scoped_lock lock(GetDebuggerTypeProxyMutex());

    GetDebuggerTypeProxyCache().erase(modAddress);
    GetDebuggerTypeProxyModuleCache().erase(modAddress);

    return S_OK;
}

void Cleanup()
{
    const std::scoped_lock lock(GetDebuggerTypeProxyMutex());

    GetDebuggerTypeProxyCache().clear();
    GetDebuggerTypeProxyModuleCache().clear();
}

} // namespace DNCDbg::TypeProxy
