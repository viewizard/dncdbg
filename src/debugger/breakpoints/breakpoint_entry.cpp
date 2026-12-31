// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/breakpoints/breakpoint_entry.h"
#include "config/config.h"
#include "debugger/breakpoints/internal_helpers.h"
#include "debuginfo/debuginfo.h"
#include "metadata/enumerations.h"
#include "metadata/metadataname.h"
#include "metadata/modules.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <cstddef>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _MSC_VER
#include <palclr.h>
#endif

namespace DNCDbg::EntryBreakpoint
{

namespace
{

std::mutex &GetEntryMutex()
{
    static std::mutex entryMutex;
    return entryMutex;
}

ToRelease<ICorDebugFunctionBreakpoint> &GetFuncBreakpoint()
{
    static ToRelease<ICorDebugFunctionBreakpoint> trFuncBreakpoint;
    return trFuncBreakpoint;
}

mdMethodDef GetEntryPointTokenFromFile(const std::string &path)
{
#ifdef _WIN32
    const WSTRING wPath = ToUtf16(path);
    std::ifstream file(wPath.c_str(), std::ios::binary);
#else
    std::ifstream file(path, std::ios::binary);
#endif // _WIN32
    if (!file.is_open())
    {
        return mdMethodDefNil;
    }

    IMAGE_DOS_HEADER dosHeader{};
    if (!file.read(reinterpret_cast<char *>(&dosHeader), sizeof(dosHeader)))
    {
        return mdMethodDefNil;
    }

    // Offsets are kept in std::streamoff, which is wide enough to add any 32-bit header value to a stream position
    // without wrapping around. A negative e_lfanew is rejected before it is used as an offset.
    const LONG rawPeOffset = VAL32(dosHeader.e_lfanew);
    if (rawPeOffset < 0)
    {
        return mdMethodDefNil;
    }
    const auto peOffset = static_cast<std::streamoff>(rawPeOffset);

    // Read only the file header and the optional header magic. The rest of the optional header is not needed,
    // so the full IMAGE_NT_HEADERS structure is never read.
    IMAGE_FILE_HEADER fileHeader{};
    WORD optionalHeaderMagic = 0;
    if (!file.seekg(peOffset + static_cast<std::streamoff>(sizeof(DWORD)), std::ios::beg) ||
        !file.read(reinterpret_cast<char *>(&fileHeader), sizeof(fileHeader)) ||
        !file.read(reinterpret_cast<char *>(&optionalHeaderMagic), sizeof(optionalHeaderMagic)))
    {
        return mdMethodDefNil;
    }

    // Only the PE32 and PE32+ optional headers are supported: the other optional header formats place the data
    // directories at a different offset, so the entry point token lookup rejects them.
    const bool isPe32 = optionalHeaderMagic == VAL16(IMAGE_NT_OPTIONAL_HDR32_MAGIC);
    if (!isPe32 && optionalHeaderMagic != VAL16(IMAGE_NT_OPTIONAL_HDR64_MAGIC))
    {
        return mdMethodDefNil;
    }

    // Locate the COM descriptor data directory entry (the PE32 and PE32+ optional header layouts differ).
    const std::streamoff optionalHeaderOffset =
        peOffset + static_cast<std::streamoff>(sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER));
    const std::streamoff dataDirectoryOffset =
        isPe32 ? static_cast<std::streamoff>(offsetof(IMAGE_OPTIONAL_HEADER32, DataDirectory))
               : static_cast<std::streamoff>(offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory));
    const std::streamoff comDataDirectoryOffset =
        dataDirectoryOffset + (static_cast<std::streamoff>(IMAGE_DIRECTORY_ENTRY_COMHEADER) *
                               static_cast<std::streamoff>(sizeof(IMAGE_DATA_DIRECTORY)));
    const auto sizeOfOptionalHeader = static_cast<std::streamoff>(VAL16(fileHeader.SizeOfOptionalHeader));
    if (comDataDirectoryOffset > sizeOfOptionalHeader ||
        sizeOfOptionalHeader - comDataDirectoryOffset < static_cast<std::streamoff>(sizeof(ULONG)))
    {
        return mdMethodDefNil;
    }

    ULONG rawCorRVA = 0;
    if (!file.seekg(optionalHeaderOffset + comDataDirectoryOffset, std::ios::beg) ||
        !file.read(reinterpret_cast<char *>(&rawCorRVA), sizeof(rawCorRVA)))
    {
        return mdMethodDefNil;
    }
    const ULONG corRVA = VAL32(rawCorRVA);

    if (!file.seekg(optionalHeaderOffset + sizeOfOptionalHeader, std::ios::beg))
    {
        return mdMethodDefNil;
    }

    const ULONG numberOfSections = VAL16(fileHeader.NumberOfSections);
    if (numberOfSections == 0)
    {
        return mdMethodDefNil;
    }

    // Read the whole section table with a single stream call instead of one call per section.
    // The table is allocated on the heap because it can hold up to 65535 entries (40 bytes each), which is too large
    // for the stack.
    std::vector<IMAGE_SECTION_HEADER> sectionHeaders(numberOfSections);
    if (!file.read(reinterpret_cast<char *>(sectionHeaders.data()),
                   static_cast<std::streamsize>(numberOfSections * sizeof(IMAGE_SECTION_HEADER))))
    {
        return mdMethodDefNil;
    }

    for (const auto &sectionHeader : sectionHeaders)
    {
        const ULONG sectionVirtualAddress = VAL32(sectionHeader.VirtualAddress);
        const ULONG sectionRawDataSize = VAL32(sectionHeader.SizeOfRawData);
        if (corRVA < sectionVirtualAddress || (corRVA - sectionVirtualAddress) >= sectionRawDataSize)
        {
            continue;
        }

        // The COR20 header is located at corRVA within the raw data of this section.
        const std::streamoff corHeaderOffset = static_cast<std::streamoff>(corRVA - sectionVirtualAddress) +
                                               static_cast<std::streamoff>(VAL32(sectionHeader.PointerToRawData));
        IMAGE_COR20_HEADER corHeader{};
        if (!file.seekg(corHeaderOffset, std::ios::beg) ||
            !file.read(reinterpret_cast<char *>(&corHeader), sizeof(corHeader)) ||
            (VAL32(corHeader.Flags) & COMIMAGE_FLAGS_NATIVE_ENTRYPOINT) != 0U)
        {
            return mdMethodDefNil;
        }

        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
        return static_cast<mdMethodDef>(VAL32(corHeader.EntryPointToken));
    }

    return mdMethodDefNil;
}

// Try to set up a proper entry breakpoint method token and IL offset for the async Main method.
// [in] pModule - module with async Main method;
// [in] pMDImport - metadata import interface for pModule;
// [in] mdMainClass - class token with Main method in module pModule;
// [out] entryPointToken - corrected method token;
// [out] entryPointOffset - corrected IL offset of the first user code line.
HRESULT TrySetupAsyncEntryBreakpoint(ICorDebugModule *pModule, IMetaDataImport *pMDImport, mdTypeDef mdMainClass,
                                     mdMethodDef &entryPointToken, uint32_t &entryPointOffset)
{
    // In case of an async method, the compiler uses `Namespace.ClassName.<Main>()` as the entry method, which calls
    // `Namespace.ClassName.Main()`, which creates `Namespace.ClassName.<Main>d__0` and starts the state machine
    // routine. In this case, the "real entry method" with user code from the initial `Main()` method will be in:
    // Namespace.ClassName.<Main>d__0.MoveNext()
    // Note, the number in the "<Main>d__0" class name could be different.
    // Note, `Namespace.ClassName` could be different (see the `-main` compiler option).
    // Note, the `Namespace.ClassName.<Main>d__0` type has the same enclosing class as the
    // `Namespace.ClassName.<Main>()` method.
    HRESULT hr = S_OK;
    mdMethodDef resultToken = mdMethodDefNil;
    IfFailRet(MetadataEnumerations::ForEachTypeDef(pMDImport, [&](mdTypeDef typeDef) -> HRESULT
    {
        mdTypeDef mdEnclosingClass = mdTypeDefNil;
        if (FAILED(pMDImport->GetNestedClassProps(typeDef, &mdEnclosingClass)) || mdEnclosingClass != mdMainClass)
        {
            return S_OK;
        }

        const auto readTypeName = [&](WCHAR *pBuffer, ULONG size, ULONG *pNeeded) -> HRESULT
        {
            // The type flags are not needed, so they are not fetched.
            return pMDImport->GetTypeDefProps(typeDef, pBuffer, size, pNeeded, nullptr, nullptr);
        };
        std::string className;
        IfFailRet(MetadataName::ReadUtf8(readTypeName, className));
        // The compiler-generated state machine type name starts with "<Main>d__".
        constexpr std::string_view stateMachinePrefix = "<Main>d__";
        if (std::string_view(className).substr(0, stateMachinePrefix.size()) != stateMachinePrefix)
        {
            return S_OK;
        }

        IfFailRet(MetadataEnumerations::ForEachMethodWithName(pMDImport, W("MoveNext"), typeDef,
                                                              [&](mdMethodDef methodDef) -> HRESULT
        {
            resultToken = methodDef;
            return S_CAN_EXIT;
        }));

        // Stop the enumeration once the entry token is found.
        return resultToken == mdMethodDefNil ? S_OK : S_CAN_EXIT;
    }));

    if (resultToken == mdMethodDefNil)
    {
        return E_FAIL;
    }

    // Note, in case of an async `MoveNext` method, user code does not start from 0 IL offset.
    uint32_t ilNextOffset = 0;
    IfFailRet(DebugInfo::GetNextUserCodeILOffset(pModule, resultToken, 0, ilNextOffset));

    entryPointToken = resultToken;
    entryPointOffset = ilNextOffset;
    return S_OK;
}

} // unnamed namespace

HRESULT ManagedCallbackLoadModule(ICorDebugModule *pModule)
{
    const std::scoped_lock lock(GetEntryMutex());

    ToRelease<ICorDebugFunctionBreakpoint> &trEntryBreakpoint = GetFuncBreakpoint();
    if (!Config::GetStopAtEntry() || trEntryBreakpoint != nullptr)
    {
        return S_FALSE;
    }

    HRESULT hr = S_OK;
    mdMethodDef entryPointToken = GetEntryPointTokenFromFile(Modules::GetModuleFilePath(pModule));
    // Note, for some reason, in CoreCLR 6.0 System.Private.CoreLib.dll has token "0" as the entry point RVA.
    if (entryPointToken == mdMethodDefNil || TypeFromToken(entryPointToken) != mdtMethodDef)
    {
        return S_FALSE;
    }

    uint32_t entryPointOffset = 0;
    const auto setupAsyncEntryBreakpoint = [&]() -> HRESULT
    {
        ToRelease<IMetaDataImport> trMDImport;
        IfFailRet(pModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));
        mdTypeDef mdMainClass = mdTypeDefNil;
        const auto readMethodName = [&](WCHAR *pBuffer, ULONG size, ULONG *pNeeded) -> HRESULT
        {
            return trMDImport->GetMethodProps(entryPointToken, &mdMainClass, pBuffer, size, pNeeded, nullptr, nullptr,
                                              nullptr, nullptr, nullptr);
        };
        std::string funcName;
        IfFailRet(MetadataName::ReadUtf8(readMethodName, funcName));
        // The `Main` method is the entry point of a C# application. (Libraries and services do not require a Main
        // method as an entry point.)
        // https://docs.microsoft.com/en-us/dotnet/csharp/programming-guide/main-and-command-args/
        // In case of an async method as the entry method, GetEntryPointTokenFromFile() should return the
        // compiler-generated method `<Main>`, plus, this should be a method without user code.
        if (funcName == "<Main>")
        {
            TrySetupAsyncEntryBreakpoint(pModule, trMDImport, mdMainClass, entryPointToken, entryPointOffset);
        }
        return S_OK;
    };
    // If we can't set up the entry point correctly for an async method, leave it "as is".
    setupAsyncEntryBreakpoint();

    CORDB_ADDRESS modAddress = 0;
    IfFailRet(pModule->GetBaseAddress(&modAddress));
    ToRelease<ICorDebugFunctionBreakpoint> trFuncBreakpoint;
    IfFailRet(BreakpointHelpers::ActivateManagedBreakpoint(modAddress, entryPointToken, entryPointOffset, pModule,
                                                           &trFuncBreakpoint));
    trEntryBreakpoint = std::move(trFuncBreakpoint);

    return S_OK;
}

HRESULT CheckBreakpointHit(ICorDebugBreakpoint *pBreakpoint)
{
    const std::scoped_lock lock(GetEntryMutex());

    ToRelease<ICorDebugFunctionBreakpoint> &trEntryBreakpoint = GetFuncBreakpoint();
    if (!Config::GetStopAtEntry() || trEntryBreakpoint == nullptr)
    {
        return S_FALSE;
    }

    HRESULT hr = S_OK;
    ToRelease<ICorDebugFunctionBreakpoint> trFunctionBreakpoint;
    IfFailRet(
        pBreakpoint->QueryInterface(IID_ICorDebugFunctionBreakpoint, reinterpret_cast<void **>(&trFunctionBreakpoint)));
    IfFailRet(BreakpointHelpers::IsSameFunctionBreakpoint(trFunctionBreakpoint, trEntryBreakpoint));
    if (hr == S_FALSE)
    {
        return S_FALSE;
    }

    // The hit is reported even when the deactivation fails: the debugger must stop at the entry point, and the
    // entry breakpoint stays set, so the next hit of the entry breakpoint retries the deactivation.
    BreakpointHelpers::DeactivateManagedBreakpoint(trEntryBreakpoint);
    return S_OK;
}

void Cleanup()
{
    const std::scoped_lock lock(GetEntryMutex());
    GetFuncBreakpoint().Free();
}

} // namespace DNCDbg::EntryBreakpoint
