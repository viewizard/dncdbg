# =============================================================================
# Third-party dependencies (SYSTEM to suppress warnings and clang-tidy checks)
# =============================================================================

if(NOT WIN32)
    include_directories(SYSTEM
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/pal/inc
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/pal/inc/rt
    )
endif()

include_directories(SYSTEM
    ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/pal/prebuilt/inc
    ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/inc
    ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/debug/inc
    ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/native
    ${PROJECT_SOURCE_DIR}/third-party/dnmd/src/inc
    ${PROJECT_SOURCE_DIR}/third-party
)

# =============================================================================
# Source files
# =============================================================================

include_directories(${PROJECT_SOURCE_DIR}/src)

set(DNCDBG_SOURCES
    config/config.cpp
    debugger/breakpoints/breakpoint_break.cpp
    debugger/breakpoints/breakpoint_entry.cpp
    debugger/breakpoints/breakpoints_exception.cpp
    debugger/breakpoints/breakpoints_function.cpp
    debugger/breakpoints/breakpoints_source.cpp
    debugger/breakpoints/breakpoints.cpp
    debugger/breakpoints/internal_helpers.cpp
    debugger/evaluation/evalhelpers/debuginfo.cpp
    debugger/evaluation/evalhelpers/evalexec.cpp
    debugger/evaluation/evalhelpers/evalresolver.cpp
    debugger/evaluation/evalhelpers/evalwaiter.cpp
    debugger/evaluation/evalhelpers/formatspecifier.cpp
    debugger/evaluation/evalhelpers/metadata.cpp
    debugger/evaluation/evalhelpers/systemtypes.cpp
    debugger/evaluation/evalhelpers/textwitheval.cpp
    debugger/evaluation/evalhelpers/typeproxy.cpp
    debugger/evaluation/evalhelpers/value.cpp
    debugger/evaluation/primitivetypes/binaryoperators.cpp
    debugger/evaluation/primitivetypes/cast.cpp
    debugger/evaluation/primitivetypes/types.cpp
    debugger/evaluation/primitivetypes/unaryoperators.cpp
    debugger/evaluation/stackmachine/handler_elementaccess.cpp
    debugger/evaluation/stackmachine/handler_invocation.cpp
    debugger/evaluation/stackmachine/handler_literals.cpp
    debugger/evaluation/stackmachine/handler_names.cpp
    debugger/evaluation/stackmachine/handler_operators.cpp
    debugger/evaluation/stackmachine/internal_helpers.cpp
    debugger/evaluation/stackmachine/run.cpp
    debugger/evaluation/stackmachine/stackmachine.cpp
    debugger/evaluation/walkers/walker_extensionmethods.cpp
    debugger/evaluation/walkers/walker_generatedclassfields.cpp
    debugger/evaluation/walkers/walker_indexers.cpp
    debugger/evaluation/walkers/walker_members.cpp
    debugger/evaluation/walkers/walker_methods.cpp
    debugger/evaluation/walkers/walker_stackvars.cpp
    debugger/evaluation/evaluation.cpp
    debugger/steppers/stepper_async.cpp
    debugger/steppers/stepper_simple.cpp
    debugger/steppers/steppers.cpp
    debugger/callbacksqueue.cpp
    debugger/frames.cpp
    debugger/goto.cpp
    debugger/managedcallback.cpp
    debugger/manageddebugger.cpp
    debugger/threads.cpp
    debugger/valueprint.cpp
    debugger/variables.cpp
    debuginfo/asyncinfo.cpp
    debuginfo/debuginfo.cpp
    debuginfo/debugsources.cpp
    debuginfo/pdbreader.cpp
    debuginfo/sourcefilemap.cpp
    debuginfo/sourcereference.cpp
    expressionparser/helpers.cpp
    expressionparser/parser.cpp
    metadata/attributes.cpp
    metadata/helpers.cpp
    metadata/jmc.cpp
    metadata/modules.cpp
    metadata/sigparse.cpp
    protocol/dap.cpp
    protocol/dap_commands.cpp
    protocol/dap_events.cpp
    protocol/internal_helpers.cpp
    protocol/to_json.cpp
    types/protocol.cpp
    types/types.cpp
    utils/diagnostic_client.cpp
    utils/diagnostic_ipc.cpp
    utils/diagnostic_ipc_unix.cpp
    utils/diagnostic_ipc_win32.cpp
    utils/downloader_unix.cpp
    utils/downloader_win32.cpp
    utils/dynlibs_unix.cpp
    utils/dynlibs_win32.cpp
    utils/filesystem_unix.cpp
    utils/filesystem_win32.cpp
    utils/filesystem.cpp
    utils/ioredirect_unix.cpp
    utils/ioredirect_win32.cpp
    utils/ioredirect.cpp
    utils/kqueue.cpp
    utils/launch_helpers.cpp
    utils/logger.cpp
    utils/memorybuffer_unix.cpp
    utils/memorybuffer_win32.cpp
    utils/platform_unix.cpp
    utils/platform_win32.cpp
    utils/print.cpp
    utils/remote_console_unix.cpp
    utils/remote_console_win32.cpp
    utils/remote_console.cpp
    utils/remote_server_unix.cpp
    utils/remote_server_win32.cpp
    utils/remote_server.cpp
    utils/utf.cpp
    utils/utftoupper_unix.cpp
    utils/utftoupper_win32.cpp
    utils/waitpid.cpp
    utils/winexit.cpp
    buildinfo.cpp
    main.cpp
)

if(APPLE)
    list(APPEND DNCDBG_SOURCES
        utils/utftoupper_macos.mm
        utils/downloader_macos.mm
    )
endif()

# =============================================================================
# Static analysis tools
# =============================================================================

# clang-tidy for dncdbg build only
if(CLANG_TIDY)
    set(CMAKE_CXX_CLANG_TIDY "clang-tidy")
    set(CMAKE_OBJCXX_CLANG_TIDY "clang-tidy")
endif()

# cppcheck for dncdbg build only
if(CPPCHECK)
    set(CMAKE_CXX_CPPCHECK
        cppcheck
        --enable=all
        --check-level=exhaustive
        --quiet
        --suppress=preprocessorErrorDirective
        --suppress=constParameterReference
        --suppress=missingIncludeSystem
        --suppress=unusedFunction
        --suppress=unmatchedSuppression
        --suppress=*:*third-party/*
    )
endif()

# =============================================================================
# Platform-specific compile definitions
# =============================================================================

if(WIN32)
    # Fix issue with std::numeric_limits<T>::max() and std::max()
    add_compile_definitions(NOMINMAX)
endif()

if(MSVC)
    # Force MSVC to use UTF-8 execution charset, preventing C4566 warnings for non-ASCII characters.
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/execution-charset:utf-8>)
endif()

if(UNIX AND NOT APPLE)
    # Build with old ICU version
    add_compile_definitions(U_HAVE_INT64_T=1)
    add_compile_definitions(U_HAVE_UINT64_T=1)
endif()

# By default, build with case-insensitive file name collision for all OSes.
# Note, test-suite will count on this build option.
if(CASE_SENSITIVE_FILENAME_COLLISION)
    message(STATUS "Added compile option: CASE_SENSITIVE_FILENAME_COLLISION")
    add_compile_definitions(CASE_SENSITIVE_FILENAME_COLLISION)
else()
    message(STATUS "Added compile option: CASE_INSENSITIVE_FILENAME_COLLISION")
    add_compile_definitions(CASE_INSENSITIVE_FILENAME_COLLISION)
endif()

# =============================================================================
# Build info (rebuilds every time to capture version and build timestamp)
# =============================================================================

# DNCDBG_VCS_INFO must be captured at build time, not configure time (compile
# definitions would keep the hash of the configure that produced the build system).
set(DNCDBG_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(DNCDBG_BUILDINFO_VCS_H "${DNCDBG_GENERATED_DIR}/buildinfo_vcs.h")
include_directories(${DNCDBG_GENERATED_DIR})

# Generate the header at configure time too, so it exists for clangd/clang-tidy
# and the first build before the `buildinfo` target below runs.
execute_process(
    COMMAND ${CMAKE_COMMAND}
        -DSRC_DIR=${PROJECT_SOURCE_DIR}
        -DOUTPUT_FILE=${DNCDBG_BUILDINFO_VCS_H}
        -P ${PROJECT_SOURCE_DIR}/cmake/buildinfovcs.cmake
)

# Re-run configure when the git state changes, so the header is regenerated
# on the first build after a new commit as well.
set(DNCDBG_GIT_DIR "${PROJECT_SOURCE_DIR}/.git")
if(EXISTS "${DNCDBG_GIT_DIR}/HEAD")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DNCDBG_GIT_DIR}/HEAD")
    file(READ "${DNCDBG_GIT_DIR}/HEAD" dncdbg_git_head)
    if(dncdbg_git_head MATCHES "^ref:[ \t]*([^ \t\r\n]+)")
        if(EXISTS "${DNCDBG_GIT_DIR}/${CMAKE_MATCH_1}")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DNCDBG_GIT_DIR}/${CMAKE_MATCH_1}")
        endif()
    endif()
endif()

set(BUILDINFO_COMPILE_DEFINITIONS
    BUILD_TYPE=${CMAKE_BUILD_TYPE}
    OS_NAME=${CMAKE_SYSTEM_NAME}
    CPU_ARCH=${CLR_CMAKE_TARGET_ARCH}
)

set_source_files_properties(buildinfo.cpp
    PROPERTIES COMPILE_DEFINITIONS "${BUILDINFO_COMPILE_DEFINITIONS}"
)

# Re-reads the VCS revision and rewrites the header on every build, refreshing
# the hash and buildinfo.cpp __DATE__/__TIME__ (never quote the -D values here).
add_custom_target(buildinfo ALL
    COMMAND ${CMAKE_COMMAND}
        -DSRC_DIR=${PROJECT_SOURCE_DIR}
        -DOUTPUT_FILE=${DNCDBG_BUILDINFO_VCS_H}
        -P ${PROJECT_SOURCE_DIR}/cmake/buildinfovcs.cmake
    COMMENT "Generating buildinfo_vcs.h with the current VCS revision..."
    VERBATIM
)

# =============================================================================
# Executable target
# =============================================================================

add_executable_clr(dncdbg ${DNCDBG_SOURCES})

# buildinfo_vcs.h must be (re)generated before buildinfo.cpp is compiled.
add_dependencies(dncdbg buildinfo)

# Define "DEBUG" only when the configuration is "Debug"
target_compile_definitions(dncdbg PRIVATE
    $<$<CONFIG:Debug>:DEBUG>
)

# Define "DEBUG_INTERNAL_TESTS" only when the configuration is "Debug"
target_compile_definitions(dncdbg PRIVATE
    $<$<CONFIG:Debug>:DEBUG_INTERNAL_TESTS>
)

# =============================================================================
# Link libraries
# =============================================================================

if(WIN32)
    target_link_libraries(dncdbg PRIVATE
        corguids
        winhttp
        wsock32
        ws2_32
        dnmd_pdb
        miniz
        tree-sitter-csharp
    )
else()
    find_package(Iconv REQUIRED)
    if(APPLE)
        # iconv.h is in the default SDK include path, so the include directory
        # from the Iconv::Iconv imported target is unnecessary and harmful:
        # it adds "-isystem <SDK>/usr/include", which is searched before the
        # C++ standard library headers, breaking libc++ wrapper headers like
        # <cerrno> ("didn't find libc++'s <errno.h> header" errors) with
        # non-Apple (e.g. Homebrew) LLVM. Keep the library link (iconv is not
        # part of libSystem on all macOS versions) but drop the include dir.
        set_target_properties(Iconv::Iconv PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "")
        find_library(CORE_FOUNDATION_FRAMEWORK CoreFoundation REQUIRED)
        find_library(FOUNDATION_FRAMEWORK Foundation REQUIRED)
        target_link_libraries(dncdbg PRIVATE
            corguids
            dl
            pthread
            dnmd_pdb
            miniz
            Iconv::Iconv
            tree-sitter-csharp
            ${CORE_FOUNDATION_FRAMEWORK}
            ${FOUNDATION_FRAMEWORK}
        )
    else()
        # Only the libcurl headers are needed at build time; the library itself
        # is loaded dynamically at run time (see utils/downloader_unix.cpp).
        find_path(CURL_INCLUDE_DIR curl/curl.h)
        if(NOT CURL_INCLUDE_DIR)
            message(FATAL_ERROR "curl/curl.h not found: install the libcurl development package (e.g. libcurl4-openssl-dev)")
        endif()
        target_include_directories(dncdbg SYSTEM PRIVATE ${CURL_INCLUDE_DIR})
        target_link_libraries(dncdbg PRIVATE
            corguids
            dl
            pthread
            dnmd_pdb
            miniz
            Iconv::Iconv
            tree-sitter-csharp
        )
    endif()
endif()

if(APPLE)
    set(ENTITLEMENTS_FILE "${PROJECT_SOURCE_DIR}/entitlements.plist")
    add_custom_command(
        TARGET dncdbg POST_BUILD
        COMMAND codesign --force --sign - --entitlements "${ENTITLEMENTS_FILE}" $<TARGET_FILE:dncdbg>
        COMMENT "Signing dncdbg with the macOS debugger entitlement..."
        VERBATIM
    )
endif()

install_clr(TARGETS dncdbg DESTINATIONS .)
