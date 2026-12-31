// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef METADATA_METADATANAME_H
#define METADATA_METADATANAME_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "utils/hresult.h"
#include "utils/utf.h"
#include <algorithm>
#include <array>
#include <cstddef>

namespace DNCDbg::MetadataName
{

// Reads a metadata name and passes it to `consume(const WCHAR *pName, size_t length)`, where `length` does not
// include the null terminator. `readFn(WCHAR *pBuffer, ULONG size, ULONG *pNeeded)` must call the metadata API with the
// given buffer and size, and report the required length (including the null terminator) through `pNeeded`.
// Most names fit into the stack buffer, so the common case needs a single metadata call and no heap allocation.
// A longer name is read once more into a heap buffer of the reported size.
template <typename ReadFn, typename ConsumeFn>
HRESULT ReadName(const ReadFn &readFn, const ConsumeFn &consume)
{
    constexpr ULONG stackNameChars = 128;

    HRESULT hr = S_OK;
    std::array<WCHAR, stackNameChars> stackName{};
    ULONG nameLen = 0; // Length including the null terminator.
    IfFailRet(readFn(stackName.data(), stackNameChars, &nameLen));
    if (nameLen <= stackNameChars)
    {
        // The reported length includes the null terminator, which is not part of the name.
        consume(stackName.data(), nameLen > 0 ? nameLen - 1 : 0);
        return S_OK;
    }

    // The name does not fit into the stack buffer, so it is read again into a buffer of the reported size.
    WSTRING heapName(nameLen, '\0');
    ULONG heapNameLen = 0;
    IfFailRet(readFn(heapName.data(), nameLen, &heapNameLen));
    // The reported length includes the null terminator and is clamped to the buffer size, because the name could
    // change between the calls.
    const size_t length = heapNameLen > 0 ? std::min<size_t>(heapNameLen, heapName.size()) - 1 : 0;
    consume(heapName.data(), length);
    return S_OK;
}

// Reads a metadata name into `nameUtf8`. See ReadName() for the `readFn` requirements.
template <typename ReadFn>
HRESULT ReadUtf8(const ReadFn &readFn, std::string &nameUtf8)
{
    return ReadName(readFn, [&nameUtf8](const WCHAR *pName, size_t /*length*/) { nameUtf8 = ToUtf8(pName); });
}

// Reads a metadata name into `name`, keeping the native UTF-16 representation. See ReadName() for the `readFn`
// requirements.
template <typename ReadFn>
HRESULT ReadWString(const ReadFn &readFn, WSTRING &name)
{
    return ReadName(readFn, [&name](const WCHAR *pNameChars, size_t length) { name.assign(pNameChars, length); });
}

} // namespace DNCDbg::MetadataName

#endif // METADATA_METADATANAME_H
