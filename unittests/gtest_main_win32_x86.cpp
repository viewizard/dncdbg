// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Replacement for GTest::gtest_main on 32-bit Windows.
//
// The entry point of the googletest gtest_main library is compiled with the googletest target's own
// calling convention, which does not match the rest of the project on x86. This file is compiled with
// the project's flags and declares main() explicitly as __cdecl, so the CRT always calls it correctly.
// googletest sources are not modified: this file is linked against GTest::gtest instead of
// GTest::gtest_main (see unittests/CMakeLists.txt).

#include <gtest/gtest.h>

int __cdecl main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
