// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef FEATURE_PAL

#if (defined(__APPLE__) && defined(__MACH__))
#include <crt_externs.h>
#endif

#include "utils/dynlibs.h"
#include "utils/logger.h"
#include <dlfcn.h>
#include <iostream>

namespace DNCDbg
{

namespace
{

// Returns the message of the last dynamic loader error. dlerror() does not have to provide a message
// for every failure, and a null pointer must not be passed to the output streams, so the fallback
// text is used when the message is missing.
[[nodiscard]] const char *LastLoaderError()
{
    const char *const pError = ::dlerror();
    return (pError != nullptr) ? pError : "unknown error";
}

} // unnamed namespace

// This function loads the specified library and returns a handle (which then
// can be passed to DLSym and DLClose functions).
// In case of error, the function returns nullptr.
DLHandle DLOpen(const char *pPath)
{
    // A null path specifies no library, but dlopen() treats it as a reference to the main program, and on Linux
    // an empty path matches the main program as well, since the name of the main program is an empty string, so
    // the path is checked here instead of passing it to the OS loader.
    if (pPath == nullptr || pPath[0] == '\0')
    {
        return nullptr;
    }

    void *const pLibrary = ::dlopen(pPath, RTLD_GLOBAL | RTLD_NOW);
    if (pLibrary == nullptr)
    {
        const char *const pError = LastLoaderError();
        std::cerr << "dlopen() error: " << pError << "\n";
        LOGE(log << "dlopen() error: " << pError);
    }
    return reinterpret_cast<DLHandle>(pLibrary);
}

// This function resolves the symbol address within the library specified by handle,
// and returns its address; in case of error, the function returns nullptr.
void *DLSym(DLHandle handle, const char *pSymbolName)
{
    // A null handle is not a library returned by DLOpen(), and some platforms treat it as the default search scope,
    // so it is rejected here. A null symbol name names no symbol, so it is rejected here as well.
    if (handle == nullptr || pSymbolName == nullptr)
    {
        return nullptr;
    }

    ::dlerror(); // Clear any existing error

    void *const pSymbol = ::dlsym(handle, pSymbolName);

    const char *const pError = ::dlerror();
    if (pError != nullptr)
    {
        std::cerr << "dlsym() error: " << pError << "\n";
        LOGE(log << "dlsym() error: " << pError);
    }

    return pSymbol;
}

// This function unloads the previously loaded library specified by handle.
// In case of error, this function returns `false`.
bool DLClose(DLHandle handle)
{
    // A null handle references no library, but dlclose() dereferences it, so the handle is checked
    // here instead of passing it to the OS loader.
    if (handle == nullptr)
    {
        return false;
    }

    const int result = ::dlclose(handle);
    if (result != 0)
    {
        const char *const pError = LastLoaderError();
        std::cerr << "dlclose() error: " << pError << "\n";
        LOGE(log << "dlclose() error: " << pError);
    }

    return (result == 0);
}

} // namespace DNCDbg

#endif // FEATURE_PAL
