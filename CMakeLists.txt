cmake_minimum_required(VERSION 3.22)
project(arbitrage_engine VERSION 0.1.0 LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Language standard
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ---------------------------------------------------------------------------
# Platform detection — sets ARBITRAGE_PLATFORM_LINUX on Linux (including WSL2)
# ---------------------------------------------------------------------------
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(ARBITRAGE_PLATFORM_LINUX TRUE)
    message(STATUS "Platform: Linux (WSL2 or native) — full hot-path features enabled")
else()
    set(ARBITRAGE_PLATFORM_LINUX FALSE)
    message(STATUS "Platform: ${CMAKE_SYSTEM_NAME} — platform stubs will be used; hot-path features disabled")
endif()

# ---------------------------------------------------------------------------
# Compiler flags shared across all targets
# ---------------------------------------------------------------------------
add_library(arbitrage_compile_options INTERFACE)

target_compile_options(arbitrage_compile_options INTERFACE
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
    -Wshadow
    -Wno-unused-parameter   # parameters named for documentation are intentional
    -fno-exceptions         # hot path: no exception machinery
)

# Platform-specific compile definitions
if(ARBITRAGE_PLATFORM_LINUX)
    target_compile_definitions(arbitrage_compile_options INTERFACE
        ARBITRAGE_PLATFORM_LINUX
    )
endif()

# ---------------------------------------------------------------------------
# Include paths
# ---------------------------------------------------------------------------
target_include_directories(arbitrage_compile_options INTERFACE
    ${CMAKE_SOURCE_DIR}/engine
)

# ---------------------------------------------------------------------------
# Release build flags (applied when CMAKE_BUILD_TYPE=Release)
# ---------------------------------------------------------------------------
add_library(arbitrage_release_options INTERFACE)
target_compile_options(arbitrage_release_options INTERFACE
    $<$<CONFIG:Release>:-O3>
    $<$<CONFIG:Release>:-march=native>
    $<$<CONFIG:Release>:-fno-rtti>
    $<$<CONFIG:Release>:-DNDEBUG>
)

# ---------------------------------------------------------------------------
# Sanitizer build flags (separate target — never mixed with Release)
# ---------------------------------------------------------------------------
add_library(arbitrage_sanitizer_options INTERFACE)
target_compile_options(arbitrage_sanitizer_options INTERFACE
    -O1
    -g
    -fsanitize=address,undefined
    -fno-omit-frame-pointer
)
target_link_options(arbitrage_sanitizer_options INTERFACE
    -fsanitize=address,undefined
)

# ---------------------------------------------------------------------------
# Threads (pthreads on Linux, native on Windows)
# ---------------------------------------------------------------------------
find_package(Threads REQUIRED)

# ---------------------------------------------------------------------------
# Target: engine_harness_validation  (Release build)
# ---------------------------------------------------------------------------
add_executable(engine_harness_validation
    engine/validation/HarnessValidation.cpp
)

target_link_libraries(engine_harness_validation PRIVATE
    arbitrage_compile_options
    arbitrage_release_options
    Threads::Threads
)

# ---------------------------------------------------------------------------
# Target: engine_harness_sanitized  (ASan + UBSan build)
# ---------------------------------------------------------------------------
add_executable(engine_harness_sanitized
    engine/validation/HarnessValidation.cpp
)

target_link_libraries(engine_harness_sanitized PRIVATE
    arbitrage_compile_options
    arbitrage_sanitizer_options
    Threads::Threads
)

# ---------------------------------------------------------------------------
# Default build type guard
# ---------------------------------------------------------------------------
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    message(STATUS "No build type specified — defaulting to Release")
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
