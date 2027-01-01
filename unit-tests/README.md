# Unit tests

The unit tests are written with [GoogleTest](https://github.com/google/googletest) and cover individual components of the debugger. They are separate from the end-to-end debugging tests in [test-suite](../test-suite/README.md).

# How to build and run unit tests locally

Unit tests are disabled by default. Enable them with the `DNCDBG_UNIT_TESTS` CMake option when configuring the build. See the platform build guides for the full build steps:
- [Windows OS build.](../docs/build_windows.md)
- [Linux OS build.](../docs/build_linux.md)
- [macOS build.](../docs/build_macos.md)

- Configure with unit tests enabled, then build only the unit test executable (from the build directory):
```
    $ cmake .. -DDNCDBG_UNIT_TESTS=ON
    $ cmake --build . --target dncdbg_unit_tests --parallel <number-of-jobs>
```
The parallel job count is platform-specific; use the same form as in the platform build guides above (for example, `$(nproc --all)` on Linux, `$(sysctl -n hw.ncpu)` on macOS, and `$env:NUMBER_OF_PROCESSORS` on Windows).

- Building the `dncdbg_unit_tests` target does not run the tests. Start the executable manually (or run `ctest` from the build directory):
```
    $ ./unit-tests/dncdbg_unit_tests
```

- To list the available tests, use `--gtest_list_tests`:
```
    $ ./unit-tests/dncdbg_unit_tests --gtest_list_tests
```

- To run a subset of tests, use the standard GoogleTest filter option. Always quote the filter: zsh and other shells expand `*` as a file glob otherwise. Parameterized tests get an instantiation prefix (for example, `Signals/KqueueCallbackSignalTest`), so a wildcard may be needed to match them:
```
    $ ./unit-tests/dncdbg_unit_tests --gtest_filter='<TestSuite>.<TestName>'
    or
    $ ./unit-tests/dncdbg_unit_tests --gtest_filter='*<TestSuite>*'
```

- On Windows, the build is a multi-config Visual Studio build, so pass the configuration to the build command and run the `.exe` from the configuration subfolder (`Release` or `Debug`, matching the build type). Use PowerShell syntax:
```
    C:\Users\localuser\dncdbg\build> cmake --build . --target dncdbg_unit_tests --parallel $env:NUMBER_OF_PROCESSORS --config Release
    C:\Users\localuser\dncdbg\build> .\unit-tests\Release\dncdbg_unit_tests.exe
    or
    C:\Users\localuser\dncdbg\build> .\unit-tests\Release\dncdbg_unit_tests.exe --gtest_filter='*<TestSuite>*'
```
The exact output folder depends on the Visual Studio generator; check the build output if the path differs.

The test files listed in [CMakeLists.txt](CMakeLists.txt) are compiled into `dncdbg_unit_tests`, and the tests inside them are registered automatically by the `TEST` and `TEST_F` macros. Platform-specific tests are compiled only on the platform they target (Windows, macOS, or Linux), so the set of tests differs between systems.

# Per-test timeout

GoogleTest has no per-test timeout, so the test executable provides its own `main()` in [gtest_main.cpp](gtest_main.cpp) instead of linking GoogleTest's `gtest_main`. A watchdog thread limits every individual test execution (the `TEST` or `TEST_F` body together with the fixture constructor, `SetUp()`, `TearDown()` and the fixture destructor) to 10 seconds. When a test exceeds the limit, the watchdog prints a `FAILED` line with the test name to stderr and terminates the test executable with a non-zero exit code, so a hanging test does not block the whole test run. The tests that would have run after the hung test are not executed; run the affected test alone with `--gtest_filter` to investigate.

# How to add a new unit test

- create a test source file in a subdirectory of `unit-tests/` that mirrors the location of the code under test in `src/` (or `third-party/` for bundled libraries), named `<component>_test.cpp`. Check the existing files in `unit-tests/` and the list in [CMakeLists.txt](CMakeLists.txt) to see the current layout;

- include the header of the code under test and `<gtest/gtest.h>`, then write tests with `TEST` or `TEST_F` (for tests that share a fixture), for example:
```
    #include "utils/example.h"
    #include <gtest/gtest.h>

    namespace
    {

    TEST(ExampleTest, ReturnsExpectedValue)
    {
        EXPECT_EQ(dncdbg::Example(1), 2);
    }

    } // unnamed namespace
```

- headers of the test helpers from `unit-tests/` are included relative to the project root, for example `#include "unit-tests/utils/filesystem_test_util.h"`, the same way the headers from `src/` are included relative to `src/` (for example `#include "utils/filesystem.h"`);

- add the source file to `DNCDBG_UNIT_TEST_SOURCES` in [CMakeLists.txt](CMakeLists.txt). If the test or the code under test is specific to one platform, add it in the matching `if(WIN32)`, `elseif(APPLE)`, or `elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")` block instead;

- if the code under test is not already compiled into `dncdbg_unit_tests`, add its source file (from `${PROJECT_SOURCE_DIR}/src` or `${PROJECT_SOURCE_DIR}/third-party`) to the same list, following the existing entries;

- rebuild with `-DDNCDBG_UNIT_TESTS=ON` and run `dncdbg_unit_tests` to confirm the new test passes.
