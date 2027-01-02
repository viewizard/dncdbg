// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef _WIN32

#include "utils/dynlibs.h"
#include <windows.h>

namespace DNCDbg
{

// This function loads the specified library and returns a handle (which then
// can be passed to DLSym and DLClose functions).
// In case of error, the function returns nullptr.
DLHandle DLOpen(const char *pPath)
{
    // A null path specifies no library and an empty path names no file, so the path is checked here instead of
    // passing it to the OS loader.
    if (pPath == nullptr || pPath[0] == '\0')
    {
        return nullptr;
    }

    return reinterpret_cast<DLHandle>(::LoadLibraryExA(pPath, nullptr, 0));
}

// This function resolves the symbol address within the library specified by handle,
// and returns its address; in case of error, the function returns nullptr.
void *DLSym(DLHandle handle, const char *pSymbolName)
{
    // A null handle references no module, and a null symbol name names no export; GetProcAddress() does not
    // define the behavior for either argument, so they are checked here instead of passing them to the OS loader.
    if (handle == nullptr || pSymbolName == nullptr)
    {
        return nullptr;
    }

    return reinterpret_cast<void *>(::GetProcAddress(reinterpret_cast<HMODULE>(handle), pSymbolName));
}

// This function unloads the previously loaded library specified by handle.
// In case of error, this function returns `false`.
bool DLClose(DLHandle handle)
{
    // A null handle references no module, but FreeLibrary() does not define the behavior for one, so the
    // handle is checked here instead of passing it to the OS loader.
    if (handle == nullptr)
    {
        return false;
    }

    return ::FreeLibrary(reinterpret_cast<HMODULE>(handle)) != FALSE;
}

} // namespace DNCDbg

#endif // _WIN32
