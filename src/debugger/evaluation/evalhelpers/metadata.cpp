// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/frames.h" // NOLINT(misc-include-cleaner) - unit tests related nolint
#include "debuginfo/debuginfo.h"
#include "metadata/enumerations.h"
#include "metadata/helpers.h"
#include "metadata/metadataname.h"
#include "metadata/modules.h"
#include "utils/hresult.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <gsl/span>
#include <iterator>
#include <limits>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace DNCDbg::EvalMetadataHelpers
{

namespace
{

// Helper function to create a parameterized type from a class token.
// `genericTypes` contains borrowed pointers, which must stay valid for the duration of the call.
HRESULT CreateParameterizedType(ICorDebugModule *pTypeModule, mdTypeDef typeToken,
                                std::vector<ICorDebugType *> &genericTypes, ICorDebugType **ppType)
{
    HRESULT hr = S_OK;

    ToRelease<ICorDebugClass> trClass;
    IfFailRet(pTypeModule->GetClassFromToken(typeToken, &trClass));

    ToRelease<ICorDebugClass2> trClass2;
    IfFailRet(trClass->QueryInterface(IID_ICorDebugClass2, reinterpret_cast<void **>(&trClass2)));

    ToRelease<IMetaDataImport> trMDImport;
    IfFailRet(pTypeModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

    mdToken tkExtends = mdTokenNil;
    IfFailRet(trMDImport->GetTypeDefProps(typeToken, nullptr, 0, nullptr, nullptr, &tkExtends));

    std::string metadataTypeName;
    IfFailRet(MetadataHelpers::GetFQMDTypeNameByToken(tkExtends, trMDImport, metadataTypeName));

    const bool isValueType = metadataTypeName == "System.ValueType" || metadataTypeName == "System.Enum";
    const CorElementType elemType = isValueType ? ELEMENT_TYPE_VALUETYPE : ELEMENT_TYPE_CLASS;

#ifdef BIT64
    assert(genericTypes.size() <= static_cast<size_t>(std::numeric_limits<uint32_t>::max()));
#endif

    ToRelease<ICorDebugType> trType;
    IfFailRet(trClass2->GetParameterizedType(elemType, static_cast<uint32_t>(genericTypes.size()), genericTypes.data(),
                                             &trType));

    *ppType = trType.Detach();
    return S_OK;
}

std::vector<std::string> GatherGenericFQDisplayParameters(const std::vector<std::string> &identifiers, int indexEnd)
{
    std::vector<std::string> result;
    if (indexEnd > 0)
    {
        result.reserve(static_cast<size_t>(indexEnd));
    }

    // The "metadata" name is only needed as an output of the conversion, so its buffer is reused for every identifier.
    std::string metadataTypeName;
    for (int i = 0; i < indexEnd; i++)
    {
        std::vector<std::string> genericFQDisplayTypeNames =
            MetadataHelpers::ConvertDisplayToMetadataName(identifiers.at(i), metadataTypeName);
        result.insert(result.end(), std::make_move_iterator(genericFQDisplayTypeNames.begin()),
                      std::make_move_iterator(genericFQDisplayTypeNames.end()));
    }
    return result;
}

// Replace the first identifier with the target namespace of a matching
// `using <alias> = <namespace>;` alias (ImportsKind::AliasNamespace), if any.
// Only applies when no identifiers have been consumed yet (nextIdentifier == 0),
// since the alias can only substitute the leading namespace component.
void ApplyNamespaceAlias(std::vector<std::string> &identifiers, int nextIdentifier,
                         const PDB::ImportsAndAliases &pdbImports)
{
    if (nextIdentifier != 0)
    {
        return;
    }

    const auto aliasNamespace = pdbImports.find(PDB::ImportsKind::AliasNamespace);
    if (aliasNamespace == pdbImports.cend())
    {
        return;
    }

    for (const auto &entry : aliasNamespace->second)
    {
        if (entry.alias == identifiers.at(0))
        {
            identifiers.at(0) = entry.targetNamespace;
            break;
        }
    }
}

// Replace the first identifier with the target type of a matching
// `using <alias> = <type>;` alias (ImportsKind::AliasType), if any.
// Only applies when no identifiers have been consumed yet (nextIdentifier == 0),
// since the alias can only substitute the leading type component.
void ApplyTypeAlias(std::vector<std::string> &identifiers, int nextIdentifier, const PDB::ImportsAndAliases &pdbImports)
{
    if (nextIdentifier != 0)
    {
        return;
    }

    const auto aliasType = pdbImports.find(PDB::ImportsKind::AliasType);
    if (aliasType == pdbImports.cend())
    {
        return;
    }

    for (const auto &entry : aliasType->second)
    {
        if (entry.alias != identifiers.at(0))
        {
            continue;
        }

        // Skip entries whose target type display name could not be resolved.
        if (entry.displayName.empty())
        {
            continue;
        }

        const std::vector<std::string> typeIdentifiers = MetadataHelpers::SplitFQDisplayTypeName(entry.displayName);

        identifiers.erase(identifiers.begin());
        identifiers.insert(identifiers.begin(), typeIdentifiers.cbegin(), typeIdentifiers.cend());
        break;
    }
}

mdTypeDef GetTypeTokenForName(IMetaDataImport *pMDImport, mdTypeDef tkEnclosingClass, const WCHAR *pName)
{
    mdTypeDef typeToken = mdTypeDefNil;
    pMDImport->FindTypeDefByName(pName, tkEnclosingClass, &typeToken);
    return typeToken;
}

// Converts the "display" identifiers into the UTF-16 "metadata" names. The conversion is done once per lookup,
// so the same names are reused for every module instead of being converted again for each of them.
std::vector<WSTRING> ToMetadataIdentifiers(const std::vector<std::string> &identifiers)
{
    std::vector<WSTRING> metadataIdentifiers;
    metadataIdentifiers.reserve(identifiers.size());

    std::string metadataName;
    for (const auto &identifier : identifiers)
    {
        MetadataHelpers::ConvertDisplayToMetadataName(identifier, metadataName);
        metadataIdentifiers.emplace_back(ToUtf16(metadataName));
    }
    return metadataIdentifiers;
}

HRESULT FindTypeInModule(ICorDebugModule *pModule, const std::vector<WSTRING> &metadataIdentifiers, int &nextIdentifier,
                         mdTypeDef &typeToken)
{
    HRESULT hr = S_OK;

    ToRelease<IMetaDataImport> trMDImport;
    IfFailRet(pModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

    // The sum of the identifier lengths is an upper bound for any prefix of the name, so the buffer is
    // reserved once and rebuilt for every prefix without reallocations.
    size_t maxNameLength = 0;
    for (const auto &metadataName : metadataIdentifiers)
    {
        maxNameLength += metadataName.size() + 1; // + 1 for the '.' separator
    }
    WSTRING currentTypeName;
    currentTypeName.reserve(maxNameLength);

    // Search for type in module
    assert(metadataIdentifiers.size() <= static_cast<size_t>(std::numeric_limits<int>::max()));
    const int identifiersCount = static_cast<int>(metadataIdentifiers.size());
    for (int i = nextIdentifier; i < identifiersCount; i++)
    {
        if (!currentTypeName.empty())
        {
            currentTypeName += '.';
        }
        currentTypeName += metadataIdentifiers.at(i);

        typeToken = GetTypeTokenForName(trMDImport, mdTypeDefNil, currentTypeName.c_str());
        if (typeToken != mdTypeDefNil)
        {
            nextIdentifier = i + 1;
            break;
        }
    }

    if (typeToken == mdTypeDefNil) // type not found, continue search in next module
    {
        return E_FAIL;
    }

    // Resolve nested class
    for (int j = nextIdentifier; j < identifiersCount; j++)
    {
        const mdTypeDef classToken = GetTypeTokenForName(trMDImport, typeToken, metadataIdentifiers.at(j).c_str());
        if (classToken == mdTypeDefNil)
        {
            break;
        }
        typeToken = classToken;
        nextIdentifier = j + 1;
    }

    return S_OK;
}

// Search all modules for a type token matching `identifiers`. If the type is not
// found, retry the search with each imported namespace prefixed onto the first
// identifier (e.g. resolving `Console` into `System.Console` via `using System;`).
// On success, outputs the found module, type token, and number of consumed
// identifiers. Returns E_FAIL when the type cannot be resolved.
HRESULT FindTypeTokenInAllModules(ICorDebugThread *pThread, std::vector<std::string> &identifiers,
                                  const PDB::ImportsAndAliases &pdbImports, ToRelease<ICorDebugModule> &trTypeModule,
                                  int &nextIdentifier, mdTypeDef &typeToken)
{
    if (identifiers.empty())
    {
        return E_INVALIDARG;
    }

    HRESULT hr = S_OK;

    ApplyNamespaceAlias(identifiers, nextIdentifier, pdbImports);
    ApplyTypeAlias(identifiers, nextIdentifier, pdbImports);

    const std::vector<WSTRING> metadataIdentifiers = ToMetadataIdentifiers(identifiers);
    IfFailRet(Modules::ForEachModule(pThread, [&](ICorDebugModule *pModule) -> HRESULT
    {
        int tmpNextIdentifier = nextIdentifier;
        if (SUCCEEDED(FindTypeInModule(pModule, metadataIdentifiers, tmpNextIdentifier, typeToken)))
        {
            pModule->AddRef();
            trTypeModule = pModule;
            nextIdentifier = tmpNextIdentifier;
            assert(typeToken != mdTypeDefNil);
            return S_CAN_EXIT; // Fast exit from the loop.
        }

        return S_OK; // Return success to continue walking.
    }));

    if (typeToken != mdTypeDefNil)
    {
        return S_OK;
    }

    if (nextIdentifier != 0)
    {
        return E_FAIL;
    }

    const auto importNamespace = pdbImports.find(PDB::ImportsKind::ImportNamespace);
    if (importNamespace == pdbImports.cend())
    {
        return E_FAIL;
    }

    // The copy is made once, since only the first identifier is replaced for each imported namespace.
    std::vector<std::string> testIdentifiers = identifiers;
    for (const auto &importName : importNamespace->second)
    {
        // Prefix the imported namespace onto the first identifier.
        testIdentifiers.at(0) = importName.targetNamespace;
        testIdentifiers.at(0) += '.';
        testIdentifiers.at(0) += identifiers.at(0);
        const std::vector<WSTRING> testMetadataIdentifiers = ToMetadataIdentifiers(testIdentifiers);

        IfFailRet(Modules::ForEachModule(pThread, [&](ICorDebugModule *pModule) -> HRESULT
        {
            nextIdentifier = 0;
            if (SUCCEEDED(FindTypeInModule(pModule, testMetadataIdentifiers, nextIdentifier, typeToken)))
            {
                pModule->AddRef();
                trTypeModule = pModule;
                assert(typeToken != mdTypeDefNil);
                return S_CAN_EXIT; // Fast exit from the loop.
            }

            return S_OK; // Return success to continue walking.
        }));

        if (typeToken != mdTypeDefNil)
        {
            break;
        }
    }

    return typeToken != mdTypeDefNil ? S_OK : E_FAIL;
}

HRESULT ResolveTypeParameters(const std::vector<std::string> &params, ICorDebugThread *pThread,
                              const PDB::ImportsAndAliases &pdbImports, std::vector<ToRelease<ICorDebugType>> &trTypes)
{
    HRESULT hr = S_OK;

    // Resolved types by type name.
    std::unordered_map<std::string, ToRelease<ICorDebugType>> resolvedTypes;
    resolvedTypes.reserve(params.size());

    // Type names that are resolved but not created yet (waiting for their generic arguments).
    // Used to detect circular type dependencies instead of relying on an iteration limit.
    std::unordered_set<std::string> inProgress;
    inProgress.reserve(params.size());

    // Work stack frame (LIFO). Since a generic type cannot be created before all its generic
    // arguments are created, each frame is resolved first, its generic arguments are pushed on
    // top of it, and the type itself is created when the frame is visited again.
    struct Frame
    {
        std::string typeName;                    // "display" name of the type to create
        ToRelease<ICorDebugModule> trTypeModule; // module the type token belongs to
        mdTypeDef typeToken{mdTypeDefNil};       // type token, mdTypeDefNil until resolved
        std::vector<std::string> nestedParams;   // "display" names of the generic arguments
        std::vector<int> ranks;                  // array ranks of the type itself
        size_t nextParam{0};                     // index of the next generic argument to process
        bool resolved{false};                    // whether the type itself is resolved
    };
    std::vector<Frame> frames;

    // Note, the work stack is LIFO, push in reverse order to process `params` in original order.
    frames.reserve(params.size());
    for (auto it = params.crbegin(); it != params.crend(); ++it)
    {
        frames.emplace_back().typeName = *it;
    }

    // Each type name is resolved only once, since it is guarded by the `inProgress` and `resolvedTypes` checks,
    // and each generic argument is pushed only for a resolved frame. Therefore, the total number of iterations
    // is bounded by the number of generic arguments and the nesting depth.
    while (!frames.empty())
    {
        // Note, the reference is not used after a frame is pushed, since the push may reallocate the storage.
        const size_t frameIndex = frames.size() - 1;
        Frame &frame = frames.at(frameIndex);

        // Skip if already resolved (the same type name can be used as a generic argument
        // in several places, for example Dictionary<List<int>, List<int>>).
        if (resolvedTypes.find(frame.typeName) != resolvedTypes.cend())
        {
            frames.pop_back();
            continue;
        }

        if (!frame.resolved)
        {
            // Resolve the type itself: the module, the type token and the generic argument names.
            // It is done only once per type name, the result is reused when the frame is visited again.
            std::vector<std::string> classIdentifiers =
                MetadataHelpers::SplitFQDisplayTypeName(frame.typeName, &frame.ranks);
            if (classIdentifiers.empty())
            {
                return E_FAIL;
            }

            int nextClassIdentifier = 0;
            IfFailRet(FindTypeTokenInAllModules(pThread, classIdentifiers, pdbImports, frame.trTypeModule,
                                                nextClassIdentifier, frame.typeToken));

            frame.nestedParams = GatherGenericFQDisplayParameters(classIdentifiers, nextClassIdentifier);
            frame.resolved = true;
            inProgress.emplace(frame.typeName);
            continue;
        }

        // Push the next not-yet-resolved generic argument on top of this frame, so it is created first.
        bool haveNestedFrame = false;
        while (frame.nextParam < frame.nestedParams.size())
        {
            const std::string &nestedParam = frame.nestedParams.at(frame.nextParam);
            frame.nextParam++;

            if (resolvedTypes.find(nestedParam) != resolvedTypes.cend())
            {
                continue;
            }
            if (inProgress.find(nestedParam) != inProgress.cend())
            {
                return E_FAIL; // Circular type dependency.
            }

            // Note, the new frame is prepared before the push, since the push may reallocate the storage
            // and `nestedParam` points into the current frame.
            Frame nestedFrame;
            nestedFrame.typeName = nestedParam;
            frames.push_back(std::move(nestedFrame));
            haveNestedFrame = true;
            break;
        }

        if (haveNestedFrame)
        {
            continue;
        }

        // Collect resolved nested types (borrowed pointers, since `resolvedTypes` keeps them alive).
        std::vector<ICorDebugType *> genericTypes;
        genericTypes.reserve(frame.nestedParams.size());
        for (const auto &nestedParam : frame.nestedParams)
        {
            const auto findType = resolvedTypes.find(nestedParam);
            if (findType == resolvedTypes.cend())
            {
                return E_FAIL;
            }
            genericTypes.push_back(findType->second.GetPtr());
        }

        // Create the type.
        ToRelease<ICorDebugType> trType;
        IfFailRet(CreateParameterizedType(frame.trTypeModule, frame.typeToken, genericTypes, &trType));

        // Handle array types.
        if (!frame.ranks.empty())
        {
            ToRelease<ICorDebugAppDomain> trAppDomain;
            ToRelease<ICorDebugAppDomain2> trAppDomain2;
            IfFailRet(pThread->GetAppDomain(&trAppDomain));
            IfFailRet(trAppDomain->QueryInterface(IID_ICorDebugAppDomain2, reinterpret_cast<void **>(&trAppDomain2)));

            for (auto irank = frame.ranks.crbegin(); irank != frame.ranks.crend(); ++irank)
            {
                const ToRelease<ICorDebugType> trElementType = ToRelease<ICorDebugType>(trType.Detach());
                IfFailRet(trAppDomain2->GetArrayOrPointerType(*irank > 1 ? ELEMENT_TYPE_ARRAY : ELEMENT_TYPE_SZARRAY,
                                                              static_cast<ULONG>(*irank), trElementType, &trType));
            }
        }

        inProgress.erase(frame.typeName);
        resolvedTypes.emplace(std::move(frame.typeName), std::move(trType));
        frames.pop_back();
    }

    // Copy resolved types to output in original order.
    // The same type can be a generic argument several times (for example Dictionary<int, int>), so each output
    // entry takes its own reference instead of moving the map entry, which would leave a null behind.
    trTypes.reserve(trTypes.size() + params.size());
    for (const auto &param : params)
    {
        const auto it = resolvedTypes.find(param);
        if (it != resolvedTypes.cend())
        {
            ICorDebugType *pType = it->second.GetPtr();
            pType->AddRef();
            trTypes.emplace_back(pType);
        }
    }

    return S_OK;
}

mdMethodDef GetMethodToken(IMetaDataImport *pMDImport, mdTypeDef typeDef, const WCHAR *pMethodName)
{
    mdMethodDef methodDef = mdMethodDefNil;
    MetadataEnumerations::ForEachMethodWithName(pMDImport, pMethodName, typeDef,
                                                [&](mdMethodDef foundMethodDef) -> HRESULT
    {
        methodDef = foundMethodDef;
        return S_CAN_EXIT; // Stop the enumeration after the first match.
    });
    return methodDef;
}

// C# predefined type name to its CorElementType, sorted by name for std::lower_bound().
using PrimitiveTypeNamePair = std::pair<std::string_view, CorElementType>;

constexpr std::array primitives{
    // clang-format off
    PrimitiveTypeNamePair{"bool",   ELEMENT_TYPE_BOOLEAN},
    PrimitiveTypeNamePair{"byte",   ELEMENT_TYPE_U1},
    PrimitiveTypeNamePair{"char",   ELEMENT_TYPE_CHAR},
    PrimitiveTypeNamePair{"double", ELEMENT_TYPE_R8},
    PrimitiveTypeNamePair{"float",  ELEMENT_TYPE_R4},
    PrimitiveTypeNamePair{"int",    ELEMENT_TYPE_I4},
    PrimitiveTypeNamePair{"long",   ELEMENT_TYPE_I8},
    PrimitiveTypeNamePair{"nint",   ELEMENT_TYPE_I},
    PrimitiveTypeNamePair{"nuint",  ELEMENT_TYPE_U},
    PrimitiveTypeNamePair{"object", ELEMENT_TYPE_OBJECT},
    PrimitiveTypeNamePair{"sbyte",  ELEMENT_TYPE_I1},
    PrimitiveTypeNamePair{"short",  ELEMENT_TYPE_I2},
    PrimitiveTypeNamePair{"string", ELEMENT_TYPE_STRING},
    PrimitiveTypeNamePair{"uint",   ELEMENT_TYPE_U4},
    PrimitiveTypeNamePair{"ulong",  ELEMENT_TYPE_U8},
    PrimitiveTypeNamePair{"ushort", ELEMENT_TYPE_U2},
    PrimitiveTypeNamePair{"void",   ELEMENT_TYPE_VOID}
    // clang-format on
};

// Checks at compile time that the table is sorted, as std::lower_bound() requires.
template <typename Table>
constexpr bool IsPrimitiveTypeNameTableSorted(const Table &table)
{
    std::string_view previous;
    for (const PrimitiveTypeNamePair &entry : table)
    {
        if (entry.first < previous)
        {
            return false;
        }
        previous = entry.first;
    }

    return true;
}

static_assert(IsPrimitiveTypeNameTableSorted(primitives),
              "The predefined type name table must be sorted by the C# type name.");

} // unnamed namespace

// ToRelease wraps a single raw COM pointer, so an array of ToRelease can be passed to COM as an array of raw pointers.
static_assert(sizeof(ToRelease<ICorDebugType>) == sizeof(ICorDebugType *), "ToRelease must wrap a single raw pointer.");

// Enumerates the type parameters of the type, if any.
void EnumerateTypeParameters(ICorDebugType *pType, std::vector<ToRelease<ICorDebugType>> &trTypeParams)
{
    ToRelease<ICorDebugTypeEnum> trTypeEnum;
    if (FAILED(pType->EnumerateTypeParameters(&trTypeEnum)))
    {
        return;
    }

    ULONG count = 0;
    if (FAILED(trTypeEnum->GetCount(&count)) || count == 0)
    {
        return;
    }

    // Note, the count is known in advance, so the storage is allocated once and the type parameters are fetched
    // into it in a single call. The ToRelease layout is verified by the static_assert above.
    const size_t firstIndex = trTypeParams.size();
    trTypeParams.resize(firstIndex + count);
    ULONG fetched = 0;
    trTypeEnum->Next(count, reinterpret_cast<ICorDebugType **>(trTypeParams.data() + firstIndex), &fetched);

    // Drop the unfilled tail, if the enumeration returned fewer type parameters than reported.
    trTypeParams.resize(firstIndex + fetched);
}

HRESULT FindThisProxyFieldValue(IMetaDataImport *pMDImport, ICorDebugClass *pClass, mdTypeDef typeDef,
                                ICorDebugValue *pInputValue, ICorDebugValue **ppResultValue)
{
    HRESULT hr = S_OK;

    // Walks the chain of nested display classes iteratively.
    // The first level uses borrowed pointers; deeper levels are owned by the ToRelease holders declared
    // below, which stay alive for the whole loop, so every pointer used in an iteration remains valid.
    ICorDebugClass *pCurrentClass = pClass;
    ICorDebugValue *pCurrentInputValue = pInputValue;
    mdTypeDef currentTypeDef = typeDef;
    ToRelease<ICorDebugValue> trDisplayClassValue;
    ToRelease<ICorDebugClass> trDisplayClass;

    while (true)
    {
        BOOL isNull = FALSE;
        ToRelease<ICorDebugValue> trValue;
        IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(pCurrentInputValue, &trValue, &isNull));
        if (isNull == TRUE)
        {
            return E_INVALIDARG;
        }

        // Data for the next (nested display class) level, filled by the field callback.
        bool haveNextLevel = false;
        mdTypeDef nextTypeDef = mdTypeDefNil;
        ToRelease<ICorDebugValue> trNextValue;
        ToRelease<ICorDebugClass> trNextClass;

        IfFailRet(MetadataEnumerations::ForEachField(pMDImport, currentTypeDef, [&](mdFieldDef fieldDef) -> HRESULT
        {
            const auto readFieldName = [&](WCHAR *pBuffer, ULONG size, ULONG *pNeeded) -> HRESULT
            {
                return pMDImport->GetFieldProps(fieldDef, nullptr, pBuffer, size, pNeeded, nullptr, nullptr, nullptr,
                                                nullptr, nullptr, nullptr);
            };
            WSTRING mdName;
            IfFailRet(MetadataName::ReadWString(readFieldName, mdName));

            const auto getValue = [&](ICorDebugValue **ppFieldValue) -> HRESULT
            {
                ToRelease<ICorDebugObjectValue> trObjValue;
                IfFailRet(trValue->QueryInterface(IID_ICorDebugObjectValue, reinterpret_cast<void **>(&trObjValue)));
                IfFailRet(trObjValue->GetFieldValue(pCurrentClass, fieldDef, ppFieldValue));
                return S_OK;
            };

            const MetadataHelpers::GeneratedNameKind generatedNameKind =
                MetadataHelpers::GetLocalOrFieldNameKind(mdName);
            if (generatedNameKind == MetadataHelpers::GeneratedNameKind::ThisProxyField)
            {
                IfFailRet(getValue(ppResultValue));
                return S_CAN_EXIT; // Fast exit from the loop.
            }
            else if (generatedNameKind == MetadataHelpers::GeneratedNameKind::DisplayClassLocalOrField)
            {
                IfFailRet(getValue(&trNextValue));

                ToRelease<ICorDebugValue2> trValue2;
                IfFailRet(trNextValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trValue2)));
                ToRelease<ICorDebugType> trType;
                IfFailRet(trValue2->GetExactType(&trType));
                IfFailRet(trType->GetClass(&trNextClass));
                IfFailRet(trNextClass->GetToken(&nextTypeDef));

                haveNextLevel = true;
                return S_CAN_EXIT; // Fast exit from the loop to continue with the nested level.
            }

            return S_OK; // Return success to continue walking.
        }));

        if (!haveNextLevel)
        {
            // Either the result was stored in *ppResultValue, or there is no nested display class to inspect.
            return S_OK;
        }

        // Move to the nested display class; the previous level's values are released by the move assignments below.
        trDisplayClassValue = std::move(trNextValue);
        trDisplayClass = std::move(trNextClass);
        pCurrentInputValue = trDisplayClassValue;
        pCurrentClass = trDisplayClass;
        currentTypeDef = nextTypeDef;
    }
}

HRESULT GetFirstUserCodeEnclosingClass(IMetaDataImport *pMDImport, mdTypeDef typeDef, mdTypeDef &userTypeDef)
{
    HRESULT hr = S_OK;

    const auto readTypeName = [&](WCHAR *pBuffer, ULONG size, ULONG *pNeeded) -> HRESULT
    {
        return pMDImport->GetTypeDefProps(typeDef, pBuffer, size, pNeeded, nullptr, nullptr);
    };

    while (true)
    {
        WSTRING mdName;
        IfFailRet(MetadataName::ReadWString(readTypeName, mdName));

        if (!MetadataHelpers::IsSynthesizedLocalName(mdName))
        {
            userTypeDef = typeDef;
            break;
        }

        IfFailRet(pMDImport->GetNestedClassProps(typeDef, &typeDef));
    }

    return S_OK;
}

HRESULT GetFQDisplayTypeName(ICorDebugThread *pThread, FrameLevel frameLevel, std::string &displayTypeName,
                             bool &haveThis)
{
    HRESULT hr = S_OK;
    ToRelease<ICorDebugFrame> trFrame;
    IfFailRet(GetFrameAt(pThread, frameLevel, &trFrame));
    if (trFrame == nullptr)
    {
        return E_FAIL;
    }

    ToRelease<ICorDebugFunction> trFunction;
    IfFailRet(trFrame->GetFunction(&trFunction));

    ToRelease<ICorDebugModule> trModule;
    IfFailRet(trFunction->GetModule(&trModule));

    ToRelease<IMetaDataImport> trMDImport;
    IfFailRet(trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

    mdMethodDef methodDef = mdMethodDefNil;
    IfFailRet(trFunction->GetToken(&methodDef));

    // The method name, its attributes and the token of the declaring type are read in one metadata call.
    mdTypeDef typeDef = mdTypeDefNil;
    DWORD methodAttr = 0;
    const auto readMethodName = [&](WCHAR *pBuffer, ULONG size, ULONG *pNeeded) -> HRESULT
    {
        return trMDImport->GetMethodProps(methodDef, &typeDef, pBuffer, size, pNeeded, &methodAttr, nullptr, nullptr,
                                          nullptr, nullptr);
    };
    WSTRING methodName;
    IfFailRet(MetadataName::ReadWString(readMethodName, methodName));

    // We are inside a method of this class; if typeDef is not a TypeDef token, something has definitely gone wrong.
    if (TypeFromToken(typeDef) != mdtTypeDef)
    {
        return E_FAIL;
    }

    std::vector<std::string> argsStorage;
    MetadataHelpers::GetGenericArgs(trFrame, argsStorage);
    gsl::span<std::string> args(argsStorage);

    haveThis = ((methodAttr & mdStatic) == 0);
    // In case of a static method, this is definitely not an async/lambda case.
    if (!haveThis)
    {
        return MetadataHelpers::GetFQDisplayNameForToken(typeDef, trMDImport, displayTypeName, &args);
    }

    MetadataHelpers::GeneratedCodeKind generatedCodeKind = MetadataHelpers::GeneratedCodeKind::Normal;
    IfFailRet(MetadataHelpers::GetGeneratedCodeKind(trMDImport, methodName, typeDef, generatedCodeKind));
    if (generatedCodeKind == MetadataHelpers::GeneratedCodeKind::Normal)
    {
        return MetadataHelpers::GetFQDisplayNameForToken(typeDef, trMDImport, displayTypeName, &args);
    }

    ToRelease<ICorDebugClass> trClass;
    IfFailRet(trFunction->GetClass(&trClass));

    ToRelease<ICorDebugILFrame> trILFrame;
    IfFailRet(trFrame->QueryInterface(IID_ICorDebugILFrame, reinterpret_cast<void **>(&trILFrame)));
    ToRelease<ICorDebugValue> trCurrentThis;
    IfFailRet(trILFrame->GetArgument(0, &trCurrentThis));

    // Check whether we have a real "this" value (it should be stored in ThisProxyField).
    ToRelease<ICorDebugValue> trUserThis;
    IfFailRet(FindThisProxyFieldValue(trMDImport, trClass, typeDef, trCurrentThis, &trUserThis));
    haveThis = (trUserThis != nullptr);

    // Find the first user code enclosing class, since the compiler adds async/lambda as a nested class.
    mdTypeDef userTypeDef = mdTypeDefNil;
    IfFailRet(GetFirstUserCodeEnclosingClass(trMDImport, typeDef, userTypeDef));

    return MetadataHelpers::GetFQDisplayNameForToken(userTypeDef, trMDImport, displayTypeName, &args);
}

HRESULT GetFQDisplayRealCodeMethodName(ICorDebugFrame *pFrame, std::string &displayName)
{
    HRESULT hr = S_OK;

    ToRelease<ICorDebugFunction> trFunction;
    IfFailRet(pFrame->GetFunction(&trFunction));
    ToRelease<ICorDebugModule> trModule;
    IfFailRet(trFunction->GetModule(&trModule));
    mdMethodDef methodToken = mdMethodDefNil;
    IfFailRet(trFunction->GetToken(&methodToken));

    mdMethodDef methodDef = mdMethodDefNil;
    bool asyncMethod = true;
    if (FAILED(DebugInfo::GetStateMachineKickoffMethod(trModule, methodToken, methodDef)) &&
        FAILED(MetadataHelpers::GetStateMachineKickoffMethod(trModule, methodToken, methodDef)))
    {
        methodDef = methodToken;
        asyncMethod = false;
    }

    std::string displayTypeName;
    std::string displayMethodName;
    IfFailRet(MetadataHelpers::GetDisplayTypeAndMethodName(pFrame, methodDef, displayTypeName, displayMethodName));

    // The result is assembled in place: the type name buffer is reused, so the name is not copied.
    std::string result = std::move(displayTypeName);
    if (!result.empty())
    {
        result += '.';
    }
    result.append(displayMethodName);
    result += '(';

    const auto addMethodParameters = [&]() -> HRESULT
    {
        ToRelease<IMetaDataImport> trMDImport;
        IfFailRet(trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));
        ToRelease<ICorDebugILFrame> trILFrame;
        IfFailRet(pFrame->QueryInterface(IID_ICorDebugILFrame, reinterpret_cast<void **>(&trILFrame)));

        DWORD methodAttr = 0;
        PCCOR_SIGNATURE pSig = nullptr;
        ULONG cbSig = 0;
        IfFailRet(trMDImport->GetMethodProps(methodDef, nullptr, nullptr, 0, nullptr, &methodAttr, &pSig, &cbSig,
                                             nullptr, nullptr));

        SigElementType returnElementType;
        std::vector<SigElementType> argElementTypes;
        // Ignore failed return code here; we need everything we can parse from the sig.
        ParseMethodSig(trMDImport, methodDef, pSig, pSig + cbSig, returnElementType, argElementTypes, true);

        ULONG cArguments = 0;
        std::unordered_map<std::string, ToRelease<ICorDebugValue>> asyncMethodParams;
        if (!asyncMethod)
        {
            ToRelease<ICorDebugValueEnum> trArgumentEnum;
            IfFailRet(trILFrame->EnumerateArguments(&trArgumentEnum));
            IfFailRet(trArgumentEnum->GetCount(&cArguments));
            // Decrement argument count to exclude `this` for instance methods. A frame that reports no arguments
            // keeps the zero count, since there is no `this` reference to exclude.
            if ((methodAttr & mdStatic) == 0 && cArguments > 0)
            {
                cArguments--;
            }
        }
        else
        {
            ToRelease<ICorDebugValue> trCurrentThis;
            if (SUCCEEDED(trILFrame->GetArgument(0, &trCurrentThis)))
            {
                std::unordered_set<WSTRING> usedNames;
                Walkers::WalkGeneratedClassFields(
                    trMDImport, trCurrentThis, 0, usedNames, methodDef, trModule,
                    [&](const std::string &name, const Walkers::GetValueCallback &getValue) -> HRESULT
                {
                    ToRelease<ICorDebugValue> trValue;
                    if (FAILED(getValue(&trValue, nullptr)))
                    {
                        return S_OK;
                    }

                    asyncMethodParams.emplace(name, std::move(trValue));
                    cArguments++;
                    return S_OK;
                });
            }
        }

        // Note, the separator is added only in front of a printed parameter, since the metadata
        // lookups below can skip a parameter.
        bool firstParam = true;

        for (ULONG i = 0; i < cArguments; i++)
        {
            // https://docs.microsoft.com/en-us/dotnet/framework/unmanaged-api/metadata/imetadataimport-getparamformethodindex-method
            // The ordinal position in the parameter list where the requested parameter occurs. Parameters are numbered
            // starting from one, with the method's return value in position zero. Note,
            // IMetaDataImport::GetParamForMethodIndex() doesn't include "this", but ICorDebugILFrame::GetArgument()
            // does. This is why we have different logic here.
            const ULONG idx = i + 1;
            mdParamDef paramDef = mdParamDefNil;
            if (FAILED(trMDImport->GetParamForMethodIndex(methodDef, idx, &paramDef)))
            {
                continue;
            }

            const auto readParamName = [&](WCHAR *pBuffer, ULONG size, ULONG *pNeeded) -> HRESULT
            {
                return trMDImport->GetParamProps(paramDef, nullptr, nullptr, pBuffer, size, pNeeded, nullptr, nullptr,
                                                 nullptr, nullptr);
            };
            std::string paramName;
            if (FAILED(MetadataName::ReadUtf8(readParamName, paramName)))
            {
                continue;
            }

            if (!firstParam)
            {
                result += ", ";
            }
            firstParam = false;

            if (argElementTypes.size() > i && !argElementTypes.at(i).parameterModifier.empty())
            {
                result.append(argElementTypes.at(i).parameterModifier);
                result += ' ';
            }

            const auto asyncParam = asyncMethodParams.find(paramName);

            std::string displayTypeName;
            ToRelease<ICorDebugValue> trValue;
            if ((asyncMethod &&
                 asyncParam != asyncMethodParams.cend() &&
                 SUCCEEDED(MetadataHelpers::GetFQDisplayTypeName(asyncParam->second, displayTypeName))) ||
                (!asyncMethod &&
                 SUCCEEDED(trILFrame->GetArgument((methodAttr & mdStatic) == 0 ? i + 1 : i, &trValue)) &&
                 SUCCEEDED(MetadataHelpers::GetFQDisplayTypeName(trValue, displayTypeName))))
            {
                result.append(displayTypeName);
                result += ' ';
            }
            else if (argElementTypes.size() > i &&
                     !argElementTypes.at(i).metadataTypeName.empty() &&
                     // TODO: replace with proper type and method generic parameters
                     argElementTypes.at(i).genericElemType != ELEMENT_TYPE_VAR &&
                     argElementTypes.at(i).genericElemType != ELEMENT_TYPE_MVAR)
            {
                result.append(
                    MetadataHelpers::ConvertMetadataToDisplayName(argElementTypes.at(i).metadataTypeName, nullptr));
                result += ' ';
            }
            // else
            //    in case of failure, ignore the parameter type and print only the parameter name

            result.append(paramName);
        }
        return S_OK;
    };
    addMethodParameters();

    result += ')';
    displayName = std::move(result);
    return S_OK;
}

SigElementType GetSigElementTypeByDisplayTypeName(ICorDebugThread *pThread, const std::string &displayTypeName,
                                                  const PDB::ImportsAndAliases &pdbImports)
{
    const std::string_view displayTypeNameView(displayTypeName);
    const auto found =
        std::lower_bound(primitives.cbegin(), primitives.cend(), displayTypeNameView,
                         [](const PrimitiveTypeNamePair &entry, std::string_view name) { return entry.first < name; });
    if (found != primitives.cend() && found->first == displayTypeNameView)
    {
        SigElementType sigElemType;
        sigElemType.elemType = found->second;
        return sigElemType;
    }

    // The "decimal" type has no CorElementType, so it is resolved as a regular type.
    const std::string_view parseDisplayTypeName =
        displayTypeName == "decimal" ? std::string_view("System.Decimal") : displayTypeNameView;
    std::vector<std::string> identifiers = MetadataHelpers::SplitFQDisplayTypeName(parseDisplayTypeName);

    SigElementType sigElemType;
    int nextIdentifier = 0;
    ToRelease<ICorDebugType> trType;
    if (SUCCEEDED(FindType(identifiers, nextIdentifier, pThread, nullptr, pdbImports, &trType)) &&
        SUCCEEDED(trType->GetType(&sigElemType.elemType)) &&
        SUCCEEDED(MetadataHelpers::GetFQMDTypeNameByICorType(trType, sigElemType.metadataTypeName)))
    {
        return sigElemType;
    }

    sigElemType.elemType = ELEMENT_TYPE_CLASS;
    sigElemType.metadataTypeName = displayTypeName;
    return sigElemType;
}

HRESULT FindType(std::vector<std::string> &identifiers, int &nextIdentifier, ICorDebugThread *pThread,
                 ICorDebugModule *pModule, const PDB::ImportsAndAliases &pdbImports, ICorDebugType **ppType)
{
    if (identifiers.empty())
    {
        return E_INVALIDARG;
    }

    HRESULT hr = S_OK;

    if (pModule != nullptr)
    {
        pModule->AddRef();
    }
    ToRelease<ICorDebugModule> trTypeModule(pModule);

    mdTypeDef typeToken = mdTypeDefNil;

    if (trTypeModule == nullptr)
    {
        IfFailRet(FindTypeTokenInAllModules(pThread, identifiers, pdbImports, trTypeModule, nextIdentifier, typeToken));
    }
    else
    {
        ApplyNamespaceAlias(identifiers, nextIdentifier, pdbImports);
        ApplyTypeAlias(identifiers, nextIdentifier, pdbImports);

        const std::vector<WSTRING> metadataIdentifiers = ToMetadataIdentifiers(identifiers);
        int tmpNextIdentifier = nextIdentifier;
        if (SUCCEEDED(FindTypeInModule(trTypeModule, metadataIdentifiers, tmpNextIdentifier, typeToken)))
        {
            nextIdentifier = tmpNextIdentifier;
            assert(typeToken != mdTypeDefNil);
        }
        else if (nextIdentifier == 0)
        {
            const auto importNamespace = pdbImports.find(PDB::ImportsKind::ImportNamespace);
            if (importNamespace == pdbImports.cend())
            {
                return E_FAIL;
            }

            // The copy is made once, since only the first identifier is replaced for each imported namespace.
            std::vector<std::string> testIdentifiers = identifiers;
            for (const auto &importName : importNamespace->second)
            {
                // Prefix the imported namespace onto the first identifier.
                testIdentifiers.at(0) = importName.targetNamespace;
                testIdentifiers.at(0) += '.';
                testIdentifiers.at(0) += identifiers.at(0);
                const std::vector<WSTRING> testMetadataIdentifiers = ToMetadataIdentifiers(testIdentifiers);

                nextIdentifier = 0;
                if (SUCCEEDED(FindTypeInModule(trTypeModule, testMetadataIdentifiers, nextIdentifier, typeToken)))
                {
                    assert(typeToken != mdTypeDefNil);
                    break;
                }
            }

            if (typeToken == mdTypeDefNil)
            {
                return E_FAIL;
            }
        }
    }

    if (typeToken == mdTypeDefNil)
    {
        return E_FAIL;
    }

    if (ppType != nullptr)
    {
        const std::vector<std::string> params = GatherGenericFQDisplayParameters(identifiers, nextIdentifier);
        std::vector<ToRelease<ICorDebugType>> trTypes;
        IfFailRet(ResolveTypeParameters(params, pThread, pdbImports, trTypes));

        // Note, `trTypes` keeps the generic argument types alive for the duration of the call.
        std::vector<ICorDebugType *> genericTypes;
        genericTypes.reserve(trTypes.size());
        for (const auto &trParamType : trTypes)
        {
            genericTypes.push_back(trParamType.GetPtr());
        }

        ToRelease<ICorDebugType> trType;
        IfFailRet(CreateParameterizedType(trTypeModule, typeToken, genericTypes, &trType));

        *ppType = trType.Detach();
    }

    return S_OK;
}

HRESULT FindTypeModule(std::vector<std::string> &identifiers, ICorDebugThread *pThread,
                       const PDB::ImportsAndAliases &pdbImports, ICorDebugModule **ppModule)
{
    HRESULT hr = S_OK;

    ToRelease<ICorDebugModule> trTypeModule;
    mdTypeDef typeToken = mdTypeDefNil;
    int nextIdentifier = 0;
    IfFailRet(FindTypeTokenInAllModules(pThread, identifiers, pdbImports, trTypeModule, nextIdentifier, typeToken));

    if (ppModule != nullptr)
    {
        *ppModule = trTypeModule.Detach();
    }

    return S_OK;
}

HRESULT FindFunctionInModule(ICorDebugThread *pThread, const std::string &moduleFileName, const WSTRING &typeName,
                             const WSTRING &methodName, ICorDebugFunction **ppFunction)
{
    HRESULT hr = S_OK;
    ToRelease<ICorDebugModule> trModule;
    IfFailRet(Modules::GetModuleWithName(pThread, moduleFileName, &trModule));

    ToRelease<IMetaDataImport> trMDImport;
    IfFailRet(trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

    mdTypeDef typeDef = mdTypeDefNil;
    IfFailRet(trMDImport->FindTypeDefByName(typeName.c_str(), mdTypeDefNil, &typeDef));

    const mdMethodDef methodDef = GetMethodToken(trMDImport, typeDef, methodName.c_str());

    if (methodDef == mdMethodDefNil)
    {
        return E_FAIL;
    }

    return trModule->GetFunctionFromToken(methodDef, ppFunction);
}

HRESULT GetFQDisplayRealCodeTypeName(ICorDebugFrame *pFrame, std::string &displayTypeName)
{
    HRESULT hr = S_OK;
    displayTypeName.clear();

    ToRelease<ICorDebugFunction> trFunction;
    IfFailRet(pFrame->GetFunction(&trFunction));
    ToRelease<ICorDebugModule> trModule;
    IfFailRet(trFunction->GetModule(&trModule));
    mdMethodDef methodToken = mdMethodDefNil;
    IfFailRet(trFunction->GetToken(&methodToken));

    mdMethodDef methodDef = mdMethodDefNil;
    if (FAILED(DebugInfo::GetStateMachineKickoffMethod(trModule, methodToken, methodDef)) &&
        FAILED(MetadataHelpers::GetStateMachineKickoffMethod(trModule, methodToken, methodDef)))
    {
        methodDef = methodToken;
    }

    ToRelease<IMetaDataImport> trMDImport;
    IfFailRet(trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

    mdTypeDef typeDef = mdTypeDefNil;
    IfFailRet(trMDImport->GetMethodProps(methodDef, &typeDef, nullptr, 0, nullptr, nullptr, nullptr, nullptr, nullptr,
                                         nullptr));

    if (typeDef == mdTypeDefNil)
    {
        return E_FAIL;
    }

    std::vector<std::string> argsStorage;
    MetadataHelpers::GetGenericArgs(pFrame, argsStorage);
    gsl::span<std::string> args(argsStorage);
    IfFailRet(MetadataHelpers::GetFQDisplayNameForTypeDef(typeDef, trMDImport, displayTypeName, &args));

    return S_OK;
}

HRESULT GetFQDisplayRealCodeMethodName(ICorDebugModule *pModule, mdMethodDef methodToken, std::string &displayName)
{
    HRESULT hr = S_OK;

    mdMethodDef methodDef = mdMethodDefNil;
    if (FAILED(DebugInfo::GetStateMachineKickoffMethod(pModule, methodToken, methodDef)) &&
        FAILED(MetadataHelpers::GetStateMachineKickoffMethod(pModule, methodToken, methodDef)))
    {
        methodDef = methodToken;
    }

    std::string displayTypeName;
    std::string displayMethodName;
    IfFailRet(MetadataHelpers::GetDisplayTypeAndMethodName(pModule, methodDef, displayTypeName, displayMethodName));

    // The result is assembled in place: the type name buffer is reused, so the name is not copied.
    std::string result = std::move(displayTypeName);
    if (!result.empty())
    {
        result += '.';
    }
    result.append(displayMethodName);
    result += '(';

    const auto addMethodParameters = [&]() -> HRESULT
    {
        ToRelease<IMetaDataImport> trMDImport;
        IfFailRet(pModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));
        ToRelease<IMetaDataImport2> trMDImport2;
        IfFailRet(trMDImport->QueryInterface(IID_IMetaDataImport2, reinterpret_cast<void **>(&trMDImport2)));

        mdTypeDef typeDef = mdTypeDefNil;
        PCCOR_SIGNATURE pSig = nullptr;
        ULONG cbSig = 0;
        IfFailRet(trMDImport->GetMethodProps(methodDef, &typeDef, nullptr, 0, nullptr, nullptr, &pSig, &cbSig, nullptr,
                                             nullptr));

        SigElementType returnElementType;
        std::vector<SigElementType> argElementTypes;
        // Ignore failed return code here; we need everything we can parse from the sig.
        ParseMethodSig(trMDImport, methodDef, pSig, pSig + cbSig, returnElementType, argElementTypes, true);

        const std::vector<std::string> typeParameterNames = MetadataHelpers::GetGenericParamNames(trMDImport2, typeDef);
        const std::vector<std::string> methodParameterNames =
            MetadataHelpers::GetGenericParamNames(trMDImport2, methodDef);

        // Without an ICorDebugFrame we cannot resolve the concrete generic argument
        // types, so fill `metadataTypeName` with the generic parameter declaration
        // names (e.g. "T", "TKey") instead of the actual type names.
        for (auto &methodArg : argElementTypes)
        {
            if (methodArg.genericElemType == ELEMENT_TYPE_VAR && methodArg.varNum < typeParameterNames.size())
            {
                methodArg.metadataTypeName = typeParameterNames.at(methodArg.varNum);
            }
            else if (methodArg.genericElemType == ELEMENT_TYPE_MVAR && methodArg.varNum < methodParameterNames.size())
            {
                methodArg.metadataTypeName = methodParameterNames.at(methodArg.varNum);
            }
        }

        const auto cArguments = static_cast<ULONG>(argElementTypes.size());
        bool firstParam = true;
        for (ULONG i = 0; i < cArguments; i++)
        {
            // https://docs.microsoft.com/en-us/dotnet/framework/unmanaged-api/metadata/imetadataimport-getparamformethodindex-method
            // The ordinal position in the parameter list where the requested parameter occurs. Parameters are numbered
            // starting from one, with the method's return value in position zero.
            const ULONG idx = i + 1;
            mdParamDef paramDef = mdParamDefNil;
            if (FAILED(trMDImport->GetParamForMethodIndex(methodDef, idx, &paramDef)))
            {
                continue;
            }

            const auto readParamName = [&](WCHAR *pBuffer, ULONG size, ULONG *pNeeded) -> HRESULT
            {
                return trMDImport->GetParamProps(paramDef, nullptr, nullptr, pBuffer, size, pNeeded, nullptr, nullptr,
                                                 nullptr, nullptr);
            };
            std::string paramName;
            if (FAILED(MetadataName::ReadUtf8(readParamName, paramName)))
            {
                continue;
            }

            if (!firstParam)
            {
                result += ", ";
            }
            firstParam = false;

            if (!argElementTypes.at(i).parameterModifier.empty())
            {
                result.append(argElementTypes.at(i).parameterModifier);
                result += ' ';
            }

            if (!argElementTypes.at(i).metadataTypeName.empty())
            {
                result.append(
                    MetadataHelpers::ConvertMetadataToDisplayName(argElementTypes.at(i).metadataTypeName, nullptr));
                result += ' ';
            }
            // else
            //    in case of failure, ignore the parameter type and print only the parameter name

            result.append(paramName);
        }
        return S_OK;
    };
    addMethodParameters();

    result += ')';
    displayName = std::move(result);
    return S_OK;
}

} // namespace DNCDbg::EvalMetadataHelpers
