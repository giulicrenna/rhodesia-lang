cmake_minimum_required(VERSION 3.16)
project(Rhodesia VERSION 0.1.2 LANGUAGES CXX)

# ============================================================================
# Compiler Configuration
# ============================================================================
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Default to Release for single-config generators if no build type is provided.
# This avoids accidentally benchmarking/debugging an unoptimized binary.
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
    message(STATUS "No CMAKE_BUILD_TYPE specified, defaulting to Release")
endif()

# OFF for binaries that run on other machines, such as the installer's
option(RHODESIA_NATIVE "Optimize for the CPU of this machine" ON)

# Compiler warnings
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Wpedantic)
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        add_compile_options(-O3)
        if(RHODESIA_NATIVE)
            add_compile_options(-march=native)
        endif()
    endif()
endif()

# Link statically against libstdc++ / libgcc so the resulting .exe does
# NOT need Strawberry's bin (libgcc_s_seh-1.dll, libstdc++-6.dll) at
# runtime. UCRT (api-ms-win-crt-*) is always present on Windows 10+.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    add_link_options(-static-libgcc -static-libstdc++)
endif()

# On Windows (MinGW/Strawberry), libwinpthread-1.dll is still linked
# dynamically. Copy the runtime DLLs from the compiler's bin directory
# next to the executable so it can run without Strawberry in PATH.
# (Declared here so the target exists; custom commands attached below.)

# ============================================================================
# Dependencies
# ============================================================================

# Find Eigen3
find_package(Eigen3 3.3 REQUIRED NO_MODULE)
if(Eigen3_FOUND)
    message(STATUS "Found Eigen3: ${EIGEN3_INCLUDE_DIR}")
else()
    message(FATAL_ERROR "Eigen3 not found. Install with: sudo apt install libeigen3-dev")
endif()

# ============================================================================
# Main Executable
# ============================================================================
add_executable(rhodesia
    src/main.cpp
)

# Include directories
target_include_directories(rhodesia PRIVATE
    ${PROJECT_SOURCE_DIR}/include
)

# Link libraries
find_package(Threads REQUIRED)
target_link_libraries(rhodesia PRIVATE
    Eigen3::Eigen
    Threads::Threads
)

option(RHODESIA_SIMD "Vectorized matrix operations" ON)
if(NOT RHODESIA_SIMD)
    target_compile_definitions(rhodesia PRIVATE EIGEN_DONT_ALIGN)
elseif(MINGW)
    # GCC does not keep the Win64 stack 32-byte aligned for AVX spills (GCC bug
    # 54412), so the assembler has to emit unaligned moves.
    target_compile_options(rhodesia PRIVATE -Wa,-muse-unaligned-vector-move)
endif()

# The VM dispatches through a jump table (include/VM.hpp). GCC merges those jumps
# into one unless it may duplicate a block this large after each instruction;
# the passes turned off here undo part of it or bloat the duplicated block.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(rhodesia PRIVATE --param=max-goto-duplication-insns=100
        -fno-gcse -fno-crossjumping -fno-tree-slp-vectorize)
endif()

# Eigen parallelizes large matrix products when OpenMP is enabled.
option(RHODESIA_OPENMP "Multithreaded matrix products" ON)
if(RHODESIA_OPENMP)
    find_package(OpenMP)
    if(OpenMP_CXX_FOUND AND MINGW)
        # Static, because the Windows installer ships rhodesia.exe without DLLs.
        # The imported target would link the libgomp import library instead.
        target_compile_options(rhodesia PRIVATE -fopenmp)
        target_link_options(rhodesia PRIVATE -fopenmp -static)
    elseif(OpenMP_CXX_FOUND)
        target_link_libraries(rhodesia PRIVATE OpenMP::OpenMP_CXX)
    endif()
endif()

# BSD sockets are part of glibc on Linux; no extra library needed.
# On Windows (MSVC / MinGW / Strawberry) we link Winsock 2.
if(WIN32)
    target_link_libraries(rhodesia PRIVATE ws2_32)
endif()

# ============================================================================
# Tests: ctest --test-dir build
# ============================================================================
enable_testing()
file(GLOB TEST_CASES ${PROJECT_SOURCE_DIR}/tests/*/*.rho)
foreach(case ${TEST_CASES})
    file(RELATIVE_PATH case_name ${PROJECT_SOURCE_DIR}/tests ${case})
    foreach(backend vm evaluator)
        add_test(NAME ${case_name}.${backend}
            COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:rhodesia> -DCASE=${case}
                    -DBACKEND=${backend} -P ${PROJECT_SOURCE_DIR}/tests/run_case.cmake)
        # The server test listens on a fixed port
        set_tests_properties(${case_name}.${backend} PROPERTIES RESOURCE_LOCK port TIMEOUT 60)
    endforeach()
endforeach()

# ============================================================================
# Installation
# ============================================================================
install(TARGETS rhodesia
    RUNTIME DESTINATION bin
)

# ============================================================================
# CPack for packaging
# ============================================================================
set(CPACK_PACKAGE_NAME "rhodesia")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "A strongly-typed language for Data Science")
include(CPack)

# ============================================================================
# On Windows (MinGW/Strawberry), libwinpthread-1.dll is still linked
# dynamically. Copy the runtime DLLs from the compiler's bin directory
# next to the executable so it can run without Strawberry in PATH.
# ============================================================================
if(WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    find_program(GCC_PATH gcc.exe PATH_SUFFIXES c/bin REQUIRED)
    get_filename_component(GCC_BIN_DIR "${GCC_PATH}" DIRECTORY)
    set(RUNTIME_DLLS
        libwinpthread-1.dll
        libgcc_s_seh-1.dll
        libstdc++-6.dll
    )
    foreach(dll ${RUNTIME_DLLS})
        if(EXISTS "${GCC_BIN_DIR}/${dll}")
            add_custom_command(TARGET rhodesia POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${GCC_BIN_DIR}/${dll}"
                    "$<TARGET_FILE_DIR:rhodesia>/${dll}"
                COMMENT "Copiando ${dll} junto al ejecutable"
            )
        endif()
    endforeach()
endif()

# ============================================================================
# Status Message
# ============================================================================
message(STATUS "")
message(STATUS "========================================")
message(STATUS "  Rhodesia Configuration Summary")
message(STATUS "========================================")
message(STATUS "  Version:      ${PROJECT_VERSION}")
message(STATUS "  C++ Standard: ${CMAKE_CXX_STANDARD}")
message(STATUS "  Build Type:   ${CMAKE_BUILD_TYPE}")
message(STATUS "  Eigen3:       Found")
message(STATUS "========================================")
message(STATUS "")
