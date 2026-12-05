
cmake_minimum_required(VERSION 3.16)

project(EvolvingCNetworkLibrary
    VERSION 1.0.0
    DESCRIPTION "Linux C++ Reactor Network Library"
    LANGUAGES CXX
)

# ============================================================
# C++ Standard
# ============================================================

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 默认使用 Debug，避免用户未指定构建类型时产生不明确配置。
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING
        "Build type: Debug or Release"
        FORCE
    )
endif()

# ============================================================
# Build Options
# ============================================================

option(NETWORK_ENABLE_ASAN
    "Enable AddressSanitizer"
    OFF
)

option(NETWORK_ENABLE_UBSAN
    "Enable UndefinedBehaviorSanitizer"
    OFF
)

option(NETWORK_BUILD_BENCHMARKS
    "Build benchmark executables"
    ON
)

# ============================================================
# Dependencies
# ============================================================

find_package(Threads REQUIRED)

# ============================================================
# Common Build Options
# ============================================================

add_library(project_options INTERFACE)

target_compile_features(project_options
    INTERFACE
        cxx_std_17
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(project_options
        INTERFACE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

# ============================================================
# Sanitizers
# ============================================================

set(NETWORK_SANITIZERS "")

if(NETWORK_ENABLE_ASAN)
    list(APPEND NETWORK_SANITIZERS address)
endif()

if(NETWORK_ENABLE_UBSAN)
    list(APPEND NETWORK_SANITIZERS undefined)
endif()

if(NETWORK_SANITIZERS)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        message(FATAL_ERROR
            "ASan/UBSan currently supports GCC and Clang only"
        )
    endif()

    list(JOIN NETWORK_SANITIZERS "," NETWORK_SANITIZER_FLAGS)

    message(STATUS
        "Enabled sanitizers: ${NETWORK_SANITIZER_FLAGS}"
    )

    target_compile_options(project_options
        INTERFACE
            -fsanitize=${NETWORK_SANITIZER_FLAGS}
            -fno-omit-frame-pointer
    )

    target_link_options(project_options
        INTERFACE
            -fsanitize=${NETWORK_SANITIZER_FLAGS}
            -fno-omit-frame-pointer
    )
endif()

# ============================================================
# Network Library
# ============================================================

file(GLOB_RECURSE NETWORK_LIBRARY_SOURCES
    CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/src/*.cpp"
)

# main.cpp belongs to the server executable, not the library.
list(FILTER NETWORK_LIBRARY_SOURCES
    EXCLUDE
    REGEX "/main\\.cpp$"
)

add_library(network_lib
    ${NETWORK_LIBRARY_SOURCES}
)

target_include_directories(network_lib
    PUBLIC
        "${PROJECT_SOURCE_DIR}/include"
)

target_link_libraries(network_lib
    PUBLIC
        Threads::Threads
        project_options
)

# ============================================================
# Server Executable
# ============================================================

add_executable(main
    src/main.cpp
)

target_link_libraries(main
    PRIVATE
        network_lib
)

# ============================================================
# Benchmark
# ============================================================

if(NETWORK_BUILD_BENCHMARKS)
    add_subdirectory(benchmark)
endif()

# ============================================================
# Tests
# ============================================================

include(CTest)

if(BUILD_TESTING)
    enable_testing()
    add_subdirectory(test)
endif()

# ============================================================
# Build Summary
# ============================================================

message(STATUS "======================================")
message(STATUS "Project: ${PROJECT_NAME}")
message(STATUS "C++ Standard: C++${CMAKE_CXX_STANDARD}")
message(STATUS "Build Type: ${CMAKE_BUILD_TYPE}")
message(STATUS "Build Tests: ${BUILD_TESTING}")
message(STATUS "Build Benchmarks: ${NETWORK_BUILD_BENCHMARKS}")
message(STATUS "ASan: ${NETWORK_ENABLE_ASAN}")
message(STATUS "UBSan: ${NETWORK_ENABLE_UBSAN}")
message(STATUS "======================================")
