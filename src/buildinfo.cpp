// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.
//
// Note, this file should be compiled with the following C preprocessor macros defined:
//
//   * VERSION -- the version to display (a short string, like x.y.z);
//
//   * BUILD_TYPE -- Debug, Release, etc.;
//
//   * DNCDBG_VCS_INFO -- VCS revision hash (Git revision, tag name, etc.);
//     for CMake builds provided by the generated buildinfo_vcs.h header;
//
//   * OS_NAME -- should contain the name of the OS the project was built for;
//
//   * CPU_ARCH -- should contain the name of the CPU architecture;
//
// All macros listed above must not be enclosed in double quotes and should
// typically be provided by the build system (CMake, etc.)

#include "buildinfo.h"

// (Re)written by the `buildinfo` target on every build; guarded so this file
// stays parseable (clangd, standalone) before the generator has ever run.
#if __has_include("buildinfo_vcs.h")
#include "buildinfo_vcs.h"
#endif

#ifndef DNCDBG_VCS_INFO
#define DNCDBG_VCS_INFO not detected
#endif

#define STRINGIFY_(v) #v           // NOLINT(cppcoreguidelines-macro-usage)
#define STRINGIFY(v) STRINGIFY_(v) // NOLINT(cppcoreguidelines-macro-usage)

namespace BuildInfo
{
// NOLINTBEGIN(bugprone-throwing-static-initialization,cert-err58-cpp)
const std::string_view version = "1.4.3";
const std::string_view buildType = STRINGIFY(BUILD_TYPE);

const std::string_view dncdbgVcsInfo = STRINGIFY(DNCDBG_VCS_INFO);

const std::string_view osName = STRINGIFY(OS_NAME);
const std::string_view cpuArch = STRINGIFY(CPU_ARCH);

const std::string_view date = __DATE__;
const std::string_view time = __TIME__;
// NOLINTEND(bugprone-throwing-static-initialization,cert-err58-cpp)
} // namespace BuildInfo
