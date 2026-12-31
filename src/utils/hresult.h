// Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UTILS_HRESULT_H
#define UTILS_HRESULT_H

#ifdef FEATURE_PAL
#include <pal_mstypes.h>
#else
#include <winerror.h>
#endif

namespace DNCDbg
{

// clang-format off
#ifndef IfFailRet
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define IfFailRet(EXPR) do { hr = (EXPR); if (FAILED(hr)) { return (hr); } } while (0)
#endif
// clang-format on

inline constexpr HRESULT S_CAN_EXIT = 0x00777001L;
inline constexpr HRESULT S_USE_SIMPLE_STEPPER = 0x00777003L;
inline constexpr HRESULT S_IGNORE = 0x00777004L;
inline constexpr HRESULT S_SKIP = 0x00777005L;

} // namespace DNCDbg

#endif // UTILS_HRESULT_H
