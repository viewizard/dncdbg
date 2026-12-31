// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UTILS_PRINT_H
#define UTILS_PRINT_H

#ifdef FEATURE_PAL
#include <pal_mstypes.h>
#else
#include <wtypes.h>
#endif
#include <string>

namespace DNCDbg
{

std::string PrintGUID(const GUID &guid);
std::string PrintFloat(float value);
std::string PrintDouble(double value);

// Format an HRESULT as a zero-padded hexadecimal string, e.g. "0x80070057".
std::string FormatHexErrorCode(HRESULT status);

} // namespace DNCDbg

#endif // UTILS_PRINT_H
