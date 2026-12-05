# =============================================================================
# Unit tests (GoogleTest)
# =============================================================================

# The sources under test are compiled directly into the test executable, so
# they are listed here the same way as in src/CMakeLists.txt.
set(DNCDBG_UNIT_TEST_SOURCES
    ${PROJECT_SOURCE_DIR}/src/debuginfo/sourcefilemap.cpp
    ${PROJECT_SOURCE_DIR}/src/utils/logger.cpp
    debuginfo/sourcefilemap_test.cpp
    third-party/base64_test.cpp
    third-party/json_test.cpp
    third-party/miniz_test.cpp
    utils/utftoupper_test.cpp
)

# Exactly one platform implementation of ToUppercase() is compiled in.
if(WIN32)
    list(APPEND DNCDBG_UNIT_TEST_SOURCES
        ${PROJECT_SOURCE_DIR}/src/utils/utftoupper_win32.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/winexit.cpp
        utils/winexit_test.cpp
    )
elseif(APPLE)
    list(APPEND DNCDBG_UNIT_TEST_SOURCES ${PROJECT_SOURCE_DIR}/src/utils/utftoupper_macos.mm)
else()
    list(APPEND DNCDBG_UNIT_TEST_SOURCES ${PROJECT_SOURCE_DIR}/src/utils/utftoupper_unix.cpp)
endif()

add_executable(dncdbg_unittests ${DNCDBG_UNIT_TEST_SOURCES})

target_include_directories(dncdbg_unittests PRIVATE
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/third-party
)

if(WIN32)
    # Fix issue with std::numeric_limits<T>::max() and std::max()
    target_compile_definitions(dncdbg_unittests PRIVATE NOMINMAX)
endif()

if(MSVC)
    # The test sources contain non-ASCII string literals. Compile them as UTF-8
    # (src/CMakeLists.txt sets this only for its own targets).
    target_compile_options(dncdbg_unittests PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:/execution-charset:utf-8>)
endif()

if(APPLE)
    find_library(CORE_FOUNDATION_FRAMEWORK CoreFoundation REQUIRED)
    target_link_libraries(dncdbg_unittests PRIVATE
        ${CORE_FOUNDATION_FRAMEWORK}
    )
endif()

target_link_libraries(dncdbg_unittests PRIVATE
    miniz
    GTest::gtest_main
)

add_test(NAME dncdbg_unittests COMMAND dncdbg_unittests)

# Run the unit tests automatically as part of the default (ALL) build. The
# executable is run directly rather than through ctest: ctest started inside a
# make build connects to make's jobserver and breaks parallel (-jN) builds.
# If any test fails, the test executable returns a non-zero exit code and the
# build fails.
add_custom_target(dncdbg_unittests_run ALL
    COMMAND dncdbg_unittests
    COMMENT "Running dncdbg unit tests..."
    VERBATIM
)
add_dependencies(dncdbg_unittests_run dncdbg_unittests)

# Run the tests only after the main project is built, not in the middle of the
# build. The dependencies make the target wait for these targets to finish.
add_dependencies(dncdbg_unittests_run dncdbg dbgshim)
