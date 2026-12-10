// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <array>

namespace dncdbg::SystemTypes
{

namespace
{

constexpr size_t systemTypeCount = static_cast<size_t>(SystemType::size);
constexpr size_t elementTypeCount = static_cast<size_t>(ELEMENT_TYPE_MAX);

struct SystemTypeNameEntry
{
    SystemType systemType;
    const WCHAR *name;
};

// Full type names as they are stored in the System.Private.CoreLib metadata. The table is indexed by
// `SystemType` value, so the entries are kept in the enum order and the compile-time check below
// validates it. Keeping the table compile-time constant avoids hashing, heap allocations and the
// dynamic initialization of a lookup container.
constexpr std::array<SystemTypeNameEntry, systemTypeCount> systemTypeNames{{
    {SystemType::Void,    W("System.Void")},
    {SystemType::Boolean, W("System.Boolean")},
    {SystemType::Char,    W("System.Char")},
    {SystemType::SByte,   W("System.SByte")},
    {SystemType::Byte,    W("System.Byte")},
    {SystemType::Int16,   W("System.Int16")},
    {SystemType::UInt16,  W("System.UInt16")},
    {SystemType::Int32,   W("System.Int32")},
    {SystemType::UInt32,  W("System.UInt32")},
    {SystemType::Int64,   W("System.Int64")},
    {SystemType::UInt64,  W("System.UInt64")},
    {SystemType::Single,  W("System.Single")},
    {SystemType::Double,  W("System.Double")},
    {SystemType::IntPtr,  W("System.IntPtr")},
    {SystemType::UIntPtr, W("System.UIntPtr")},
    {SystemType::Decimal, W("System.Decimal")},
    {SystemType::Array,   W("System.Array")},
    {SystemType::Enum,    W("System.Enum")},
    {SystemType::String,  W("System.String")},
}};

// Checks at compile time that `systemTypeNames` can be indexed by `SystemType` value.
constexpr bool IsSystemTypeNamesTableOrdered()
{
    for (size_t i = 0; i < systemTypeNames.size(); i++)
    {
        if (static_cast<size_t>(systemTypeNames.at(i).systemType) != i)
        {
            return false;
        }
    }

    return true;
}

static_assert(IsSystemTypeNamesTableOrdered(), "The system type names table must follow the SystemType order.");

struct ElementTypeEntry
{
    CorElementType elemType;
    SystemType systemType;
};

// Built-in element types that have a system type counterpart. The table is used at compile time to
// fill the lookup table below.
constexpr std::array<ElementTypeEntry, 18> elementTypeEntries{{
    {ELEMENT_TYPE_VOID,    SystemType::Void},
    {ELEMENT_TYPE_BOOLEAN, SystemType::Boolean},
    {ELEMENT_TYPE_CHAR,    SystemType::Char},
    {ELEMENT_TYPE_I1,      SystemType::SByte},
    {ELEMENT_TYPE_U1,      SystemType::Byte},
    {ELEMENT_TYPE_I2,      SystemType::Int16},
    {ELEMENT_TYPE_U2,      SystemType::UInt16},
    {ELEMENT_TYPE_I4,      SystemType::Int32},
    {ELEMENT_TYPE_U4,      SystemType::UInt32},
    {ELEMENT_TYPE_I8,      SystemType::Int64},
    {ELEMENT_TYPE_U8,      SystemType::UInt64},
    {ELEMENT_TYPE_R4,      SystemType::Single},
    {ELEMENT_TYPE_R8,      SystemType::Double},
    {ELEMENT_TYPE_I,       SystemType::IntPtr},
    {ELEMENT_TYPE_U,       SystemType::UIntPtr},
    {ELEMENT_TYPE_ARRAY,   SystemType::Array},
    {ELEMENT_TYPE_SZARRAY, SystemType::Array},
    {ELEMENT_TYPE_STRING,  SystemType::String},
}};

// Maps a built-in element type to the corresponding system type. `SystemType::size` marks an element
// type that has no system type counterpart. Building the table at compile time turns the lookup into
// a single load, without hashing, heap allocations or the dynamic initialization of a container.
constexpr std::array<SystemType, elementTypeCount> MakeElementToSystemTypes()
{
    std::array<SystemType, elementTypeCount> elementToSystemTypes{};

    for (SystemType &systemType : elementToSystemTypes)
    {
        systemType = SystemType::size;
    }

    for (const ElementTypeEntry &entry : elementTypeEntries)
    {
        elementToSystemTypes.at(static_cast<size_t>(entry.elemType)) = entry.systemType;
    }

    return elementToSystemTypes;
}

constexpr std::array<SystemType, elementTypeCount> elementToSystemTypes = MakeElementToSystemTypes();

constexpr size_t CountMappedElementTypes()
{
    size_t mappedCount = 0;

    for (const SystemType systemType : elementToSystemTypes)
    {
        if (systemType != SystemType::size)
        {
            mappedCount++;
        }
    }

    return mappedCount;
}

// A duplicate element type in `elementTypeEntries` would silently override an earlier entry, so the
// check verifies that every entry maps to its own lookup slot.
static_assert(CountMappedElementTypes() == elementTypeEntries.size(),
              "The element type table must cover all built-in element types without duplicates.");

// A zero-valued slot (ELEMENT_TYPE_END) left in `elementTypeEntries` would map to SystemType::Void, so
// the check verifies that ELEMENT_TYPE_END is not mapped to a system type.
static_assert(elementToSystemTypes.at(static_cast<size_t>(ELEMENT_TYPE_END)) == SystemType::size,
              "ELEMENT_TYPE_END must not be mapped to a system type.");

// Cached ICorDebugClass for each SystemType value. A null slot means that the class is not available:
// either System.Private.CoreLib is not loaded yet or the type was not found in its metadata.
struct SystemTypesCache
{
    std::array<ToRelease<ICorDebugClass>, systemTypeCount> classes;
    bool isLoaded{false};
};

SystemTypesCache &GetSystemTypesCache()
{
    static SystemTypesCache systemTypesCache;
    return systemTypesCache;
}

} // unnamed namespace

HRESULT GetClass(SystemType systemType, ICorDebugClass **ppClass)
{
    if (ppClass == nullptr)
    {
        return E_INVALIDARG;
    }

    const auto typeIndex = static_cast<size_t>(systemType);
    const auto &classes = GetSystemTypesCache().classes;

    if (typeIndex >= classes.size())
    {
        return E_INVALIDARG;
    }

    ICorDebugClass *const pClass = classes.at(typeIndex).GetPtr();
    if (pClass == nullptr)
    {
        return CORDBG_E_CLASS_NOT_LOADED;
    }

    pClass->AddRef();
    *ppClass = pClass;

    return S_OK;
}

HRESULT GetClass(CorElementType elemType, ICorDebugClass **ppClass)
{
    const auto typeIndex = static_cast<size_t>(elemType);
    if (typeIndex >= elementToSystemTypes.size())
    {
        return E_INVALIDARG;
    }

    const SystemType systemType = elementToSystemTypes.at(typeIndex);
    if (systemType == SystemType::size)
    {
        return E_INVALIDARG;
    }

    return GetClass(systemType, ppClass);
}

HRESULT ManagedCallbackLoadModule(ICorDebugModule *pModule)
{
    if (pModule == nullptr)
    {
        return E_INVALIDARG;
    }

    SystemTypesCache &cache = GetSystemTypesCache();
    if (cache.isLoaded)
    {
        // The module load callback can be reported more than once. The classes are already cached by
        // the first call, so caching them again would duplicate them.
        return S_OK;
    }

    HRESULT hr = S_OK;
    ToRelease<IMetaDataImport> trMDImport;
    IfFailRet(pModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

    for (size_t i = 0; i < systemTypeNames.size(); i++)
    {
        mdTypeDef typeDef = mdTypeDefNil;
        if (FAILED(trMDImport->FindTypeDefByName(systemTypeNames.at(i).name, mdTypeDefNil, &typeDef)))
        {
            // The type is not available in this CoreLib build; the cache slot stays null and
            // GetClass() reports CORDBG_E_CLASS_NOT_LOADED for it.
            continue;
        }

        pModule->GetClassFromToken(typeDef, &cache.classes.at(i));
    }

    cache.isLoaded = true;

    return S_OK;
}

void Cleanup()
{
    SystemTypesCache &cache = GetSystemTypesCache();

    for (ToRelease<ICorDebugClass> &trClass : cache.classes)
    {
        trClass.Free();
    }

    cache.isLoaded = false;
}

} // namespace dncdbg::SystemTypes
