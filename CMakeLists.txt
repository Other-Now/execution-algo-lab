cmake_minimum_required(VERSION 3.20)
project(execution_sim CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET 14.0)
endif()

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

if(NOT MSVC)
    set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG")
endif()

option(EXSIM_BUILD_TESTS "Build unit tests (needs Catch2)" ON)
option(EXSIM_ASAN "Build with Address/UB sanitizers" OFF)
option(EXSIM_WERROR "Treat warnings as errors" OFF)

# Path to the sibling itch-orderbook checkout this sim reuses for ITCH decode
# primitives (messages.hpp, endian.hpp, mmap_file.hpp) -- see
# include/exsim/replay/feed.hpp for exactly what's reused vs. new.
set(ITCH_ORDERBOOK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../itch-orderbook"
    CACHE PATH "Path to the itch-orderbook checkout (its include/ is used directly)")

if(NOT EXISTS "${ITCH_ORDERBOOK_DIR}/include/itch/protocol/messages.hpp")
    message(FATAL_ERROR "itch-orderbook not found at ${ITCH_ORDERBOOK_DIR} -- "
                        "set -DITCH_ORDERBOOK_DIR=/path/to/itch-orderbook")
endif()

# MSVC doesn't speak -W/-f flags, and its CRT deprecates the std::fopen/fprintf
# the report writers use. The GCC/Clang branch is the project's primary toolchain
# and keeps exactly the flags it has always had.
if(MSVC)
    add_compile_options(/W4 /permissive- /D_CRT_SECURE_NO_WARNINGS /utf-8)
    if(EXSIM_WERROR)
        add_compile_options(/WX)
    endif()
    if(EXSIM_ASAN)
        add_compile_options(/fsanitize=address)  # MSVC has no UBSan
    endif()
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
    if(EXSIM_WERROR)
        add_compile_options(-Werror)
    endif()
    if(EXSIM_ASAN)
        add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -g)
        add_link_options(-fsanitize=address,undefined)
    endif()
endif()

# Header-only core library.
add_library(exsim INTERFACE)
target_include_directories(exsim INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${ITCH_ORDERBOOK_DIR}/include)
target_compile_features(exsim INTERFACE cxx_std_20)

# CLI: run one algo against one replay file, print + optionally CSV the TCA report.
add_executable(exsim_run src/main.cpp)
target_link_libraries(exsim_run PRIVATE exsim)

# Synthetic ITCH sample generator (no external data needed).
add_executable(exsim_gen tools/gen_sample.cpp)
target_link_libraries(exsim_gen PRIVATE exsim)

# Experiment drivers (efficient frontier, size sweep, participation sweep, signal value).
add_executable(exsim_frontier bench/frontier.cpp)
target_link_libraries(exsim_frontier PRIVATE exsim)

add_executable(exsim_experiments bench/experiments.cpp)
target_link_libraries(exsim_experiments PRIVATE exsim)

# Real-data studies (LOBSTER): impact calibration, signal statistics, TCA panel.
# They need data/lobster/ -- see tools/fetch_lobster.py -- and exit cleanly when
# it's absent, so CI can build them without downloading anything.
foreach(study calibrate_impact signal_study tca_panel)
    add_executable(exsim_${study} bench/${study}.cpp)
    target_link_libraries(exsim_${study} PRIVATE exsim)
endforeach()

if(EXSIM_BUILD_TESTS)
    find_package(Catch2 3 QUIET)

    # No system Catch2 (the usual case on Windows, and on any machine without
    # brew/apt): fetch it rather than silently shipping an untested build. Opt out
    # with -DEXSIM_FETCH_CATCH2=OFF for offline builds.
    option(EXSIM_FETCH_CATCH2 "Download Catch2 when it isn't installed" ON)
    if(NOT Catch2_FOUND AND EXSIM_FETCH_CATCH2)
        include(FetchContent)
        FetchContent_Declare(Catch2
            GIT_REPOSITORY https://github.com/catchorg/Catch2.git
            GIT_TAG v3.7.1
            GIT_SHALLOW TRUE)
        message(STATUS "Catch2 not installed -- fetching v3.7.1")
        FetchContent_MakeAvailable(Catch2)
        set(Catch2_FOUND TRUE)
    endif()

    if(Catch2_FOUND)
        enable_testing()
        add_executable(exsim_tests
            tests/test_impact.cpp
            tests/test_almgren_chriss.cpp
            tests/test_fill.cpp
            tests/test_book.cpp
            tests/test_tca.cpp
            tests/test_signals.cpp
            tests/test_simulator.cpp
            tests/test_lobster.cpp
            tests/test_volume_curve.cpp
            tests/test_calibration.cpp
            tests/test_liquidity_seeking.cpp)
        target_link_libraries(exsim_tests PRIVATE exsim Catch2::Catch2WithMain)
        add_test(NAME exsim_tests COMMAND exsim_tests)
    else()
        message(STATUS "Catch2 not found -- skipping tests (brew install catch2)")
    endif()
endif()
