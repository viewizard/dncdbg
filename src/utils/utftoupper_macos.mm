// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#if (defined(__APPLE__) && defined(__MACH__))

#include "utils/utftoupper.h"
#include "utils/logger.h"
#include <algorithm>
#include <CoreFoundation/CoreFoundation.h>
#include <string>
#include <string_view>

namespace dncdbg
{

std::string ToUppercase(std::string_view input)
{
    if (input.empty())
    {
        return {};
    }

    // Fast path: pure-ASCII input (the common case for source file paths) is
    // uppercased directly, without creating any CoreFoundation objects.
    static constexpr unsigned char asciiLimit = 0x80;
    const bool isAscii = std::all_of(input.cbegin(), input.cend(),
        [](char ch)
        {
            return static_cast<unsigned char>(ch) < asciiLimit;
        });

    if (isAscii)
    {
        std::string result(input);
        for (char &ch : result)
        {
            if (ch >= 'a' && ch <= 'z')
            {
                ch = static_cast<char>(ch - ('a' - 'A'));
            }
        }

        return result;
    }

    // Step 1: Wrap the UTF-8 input in a CFString without copying it.
    // kCFAllocatorNull tells CoreFoundation not to free the bytes. The string
    // is released before this function returns, so the input data outlives it.
    CFStringRef cfStr = CFStringCreateWithBytesNoCopy(kCFAllocatorDefault, reinterpret_cast<const UInt8 *>(input.data()),
                                                      static_cast<CFIndex>(input.size()), kCFStringEncodingUTF8, false,
                                                      kCFAllocatorNull);

    if (cfStr == nullptr)
    {
        LOGE(log << "CFStringCreateWithBytesNoCopy failed for UTF-8 input");
        return std::string{input};
    }

    // Step 2: Create a mutable copy for in-place modification
    CFMutableStringRef cfMutableStr = CFStringCreateMutableCopy(kCFAllocatorDefault, 0, cfStr);
    CFRelease(cfStr);

    if (cfMutableStr == nullptr)
    {
        LOGE(log << "CFStringCreateMutableCopy failed");
        return std::string{input};
    }

    // Step 3: Convert to uppercase using current locale
    CFLocaleRef locale = CFLocaleCopyCurrent();
    CFStringUppercase(cfMutableStr, locale);

    if (locale != nullptr)
    {
        CFRelease(locale);
    }

    // Step 4: Convert back to UTF-8. The first pass only queries the exact
    // number of bytes required (buffer == nullptr), so the result is allocated
    // without slack, unlike CFStringGetMaximumSizeForEncoding(), which returns
    // a worst-case upper bound.
    const CFIndex length = CFStringGetLength(cfMutableStr);
    const CFRange range = CFRangeMake(0, length);
    CFIndex bytesNeeded = 0;
    const CFIndex charsCounted = CFStringGetBytes(cfMutableStr, range, kCFStringEncodingUTF8, 0, false, nullptr, 0,
                                                  &bytesNeeded);

    if (charsCounted != length || bytesNeeded <= 0)
    {
        LOGE(log << "CFStringGetBytes failed to determine UTF-8 size");
        CFRelease(cfMutableStr);
        return std::string{input};
    }

    std::string result(static_cast<std::size_t>(bytesNeeded), '\0');
    CFIndex bytesUsed = 0;
    const CFIndex bytesResult = CFStringGetBytes(cfMutableStr, range, kCFStringEncodingUTF8, 0, false,
                                                 reinterpret_cast<UInt8 *>(result.data()), bytesNeeded, &bytesUsed);

    CFRelease(cfMutableStr);

    if (bytesResult != length || bytesUsed != bytesNeeded)
    {
        LOGE(log << "CFStringGetBytes failed to convert back to UTF-8");
        return std::string{input};
    }

    return result;
}

} // namespace dncdbg

#endif // (defined(__APPLE__) && defined(__MACH__))
