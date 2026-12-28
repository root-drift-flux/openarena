cmake_minimum_required(VERSION 3.16)

project(openarena VERSION 2.1.1 LANGUAGES C)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(OPENARENA_BUILD_TESTS_DEFAULT ON)
else()
    set(OPENARENA_BUILD_TESTS_DEFAULT OFF)
endif()

option(OPENARENA_BUILD_TESTS "Build the openarena test suite" ${OPENARENA_BUILD_TESTS_DEFAULT})
option(OPENARENA_BUILD_STRESS "Build the randomized stress test" OFF)
option(OPENARENA_BUILD_BENCHMARKS "Build the benchmark runner" OFF)
option(OPENARENA_BUILD_FUZZER "Build the libFuzzer harness (requires Clang)" OFF)
option(OPENARENA_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

function(openarena_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
        if(OPENARENA_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
        if(OPENARENA_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

add_library(openarena STATIC openarena.c)
add_library(openarena::openarena ALIAS openarena)
target_compile_features(openarena PUBLIC c_std_11)
target_include_directories(openarena
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
set_target_properties(openarena PROPERTIES
    PUBLIC_HEADER "${CMAKE_CURRENT_SOURCE_DIR}/openarena.h"
    POSITION_INDEPENDENT_CODE ON
)
openarena_enable_warnings(openarena)

if(OPENARENA_BUILD_TESTS)
    enable_testing()

    add_executable(test_openarena tests/test_openarena.c)
    target_compile_features(test_openarena PRIVATE c_std_11)
    target_link_libraries(test_openarena PRIVATE openarena)
    openarena_enable_warnings(test_openarena)
    add_test(NAME openarena_unit COMMAND test_openarena)

    if(OPENARENA_BUILD_STRESS)
        add_executable(stress_openarena tests/stress_openarena.c)
        target_compile_features(stress_openarena PRIVATE c_std_11)
        target_link_libraries(stress_openarena PRIVATE openarena)
        openarena_enable_warnings(stress_openarena)
        add_test(NAME openarena_stress COMMAND stress_openarena)
    endif()
endif()

if(OPENARENA_BUILD_BENCHMARKS)
    add_executable(openarena_bench bench/bench_openarena.c)
    target_compile_features(openarena_bench PRIVATE c_std_11)
    target_link_libraries(openarena_bench PRIVATE openarena)
    openarena_enable_warnings(openarena_bench)
    if(OPENARENA_BUILD_TESTS)
        add_test(NAME openarena_bench_smoke COMMAND openarena_bench 1)
    endif()
endif()

if(OPENARENA_BUILD_FUZZER)
    if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "OPENARENA_BUILD_FUZZER requires Clang")
    endif()
    add_executable(fuzz_openarena fuzz/fuzz_openarena.c openarena.c)
    target_compile_features(fuzz_openarena PRIVATE c_std_11)
    target_include_directories(fuzz_openarena PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(fuzz_openarena PRIVATE
        -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer
    )
    target_link_options(fuzz_openarena PRIVATE
        -fsanitize=fuzzer,address,undefined
    )
    openarena_enable_warnings(fuzz_openarena)
endif()

install(TARGETS openarena
    EXPORT openarenaTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

set(OPENARENA_CMAKE_INSTALL_DIR "${CMAKE_INSTALL_LIBDIR}/cmake/openarena")

install(EXPORT openarenaTargets
    FILE openarenaTargets.cmake
    NAMESPACE openarena::
    DESTINATION ${OPENARENA_CMAKE_INSTALL_DIR}
)

configure_package_config_file(
    cmake/openarenaConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/openarenaConfig.cmake"
    INSTALL_DESTINATION ${OPENARENA_CMAKE_INSTALL_DIR}
)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/openarenaConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/openarenaConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/openarenaConfigVersion.cmake"
    DESTINATION ${OPENARENA_CMAKE_INSTALL_DIR}
)
