cmake_minimum_required(VERSION 3.14)
project(IndiStatArb LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ---------------------------------------------------------------------------
# cppkiteconnect (shared with Mult_Freq — use the repo-level installation)
# ---------------------------------------------------------------------------
set(KITECONNECT_ROOT "${CMAKE_SOURCE_DIR}/../cppkiteconnect")
set(KITECONNECT_INCLUDE "${KITECONNECT_ROOT}/include")

if(NOT EXISTS "${KITECONNECT_INCLUDE}/kitepp.hpp")
    message(FATAL_ERROR
        "cppkiteconnect headers not found at ${KITECONNECT_INCLUDE}.\n"
        "Expected: /home/jp/projects/Algo/cppkiteconnect/include/kitepp.hpp")
endif()

# ---------------------------------------------------------------------------
# System dependencies (same as Mult_Freq)
# ---------------------------------------------------------------------------
find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)

find_library(UWS_LIB uWS REQUIRED)
find_path(UWS_INCLUDE "uWS/uWS.h" REQUIRED)

find_library(UV_LIB uv)
find_path(UV_INCLUDE "uv.h")

# ---------------------------------------------------------------------------
# Main executable
# ---------------------------------------------------------------------------
set(SOURCES
    src/main.cpp
    src/log.cpp
    src/config.cpp
    src/spread_calc.cpp
    src/tick_feed.cpp
    src/arb_engine.cpp
    src/order_manager.cpp
    src/position_tracker.cpp
    src/risk_manager.cpp
    src/portfolio_manager.cpp
)

add_executable(statarb ${SOURCES})

target_include_directories(statarb PRIVATE
    include
    ${KITECONNECT_INCLUDE}
    ${UWS_INCLUDE}
)

target_link_libraries(statarb PRIVATE
    Threads::Threads
    OpenSSL::SSL
    OpenSSL::Crypto
    ZLIB::ZLIB
    ${UWS_LIB}
)

if(UV_LIB AND UV_INCLUDE)
    target_include_directories(statarb PRIVATE ${UV_INCLUDE})
    target_link_libraries(statarb PRIVATE ${UV_LIB})
endif()

# -O3: aggressive inlining and auto-vectorisation.
# -march=native: SIMD (SSE4/AVX) for the Welford math hot path on build host.
# -funroll-loops: unroll the per-pair tick dispatch and ring-buffer math.
# -flto=auto: link-time optimisation across translation units (inlines across .cpp).
# -Wshadow / -Wnull-dereference: catch common logic bugs.
target_compile_options(statarb PRIVATE
    -O3 -march=native -funroll-loops -flto=auto
    -Wall -Wextra -Wshadow -Wnull-dereference
    -Wno-unused-parameter
)
target_link_options(statarb PRIVATE -flto=auto)

# ---------------------------------------------------------------------------
# Unit tests (GoogleTest)
# ---------------------------------------------------------------------------
find_package(GTest QUIET)

if(GTest_FOUND)
    enable_testing()

    add_executable(statarb_tests
        tests/test_spread_calc.cpp
        tests/test_arb_engine.cpp
        tests/test_position_tracker.cpp
        tests/test_risk_manager.cpp
        tests/test_config.cpp
        # Production sources under test (no main.cpp, no tick_feed, no order_manager)
        src/log.cpp
        src/config.cpp
        src/spread_calc.cpp
        src/arb_engine.cpp
        src/position_tracker.cpp
        src/risk_manager.cpp
    )

    target_include_directories(statarb_tests PRIVATE
        include
        ${KITECONNECT_INCLUDE}
        ${UWS_INCLUDE}
    )

    target_link_libraries(statarb_tests PRIVATE
        GTest::GTest
        GTest::Main
        Threads::Threads
        OpenSSL::SSL
        OpenSSL::Crypto
        ZLIB::ZLIB
        ${UWS_LIB}
    )

    if(UV_LIB AND UV_INCLUDE)
        target_include_directories(statarb_tests PRIVATE ${UV_INCLUDE})
        target_link_libraries(statarb_tests PRIVATE ${UV_LIB})
    endif()

    target_compile_options(statarb_tests PRIVATE
        -O1 -Wall -Wextra -Wno-unused-parameter
    )

    add_test(NAME statarb_unit_tests COMMAND statarb_tests)
    message(STATUS "GoogleTest found — unit tests enabled")
else()
    message(STATUS "GoogleTest not found — skipping unit tests")
endif()

# ---------------------------------------------------------------------------
# auth helper
# ---------------------------------------------------------------------------
if(EXISTS "${CMAKE_SOURCE_DIR}/auth.cpp")
    add_executable(auth auth.cpp src/log.cpp src/config.cpp)
    target_include_directories(auth PRIVATE include ${KITECONNECT_INCLUDE} ${UWS_INCLUDE})
    target_link_libraries(auth PRIVATE Threads::Threads OpenSSL::SSL OpenSSL::Crypto ZLIB::ZLIB ${UWS_LIB})
    if(UV_LIB AND UV_INCLUDE)
        target_include_directories(auth PRIVATE ${UV_INCLUDE})
        target_link_libraries(auth PRIVATE ${UV_LIB})
    endif()
    target_compile_options(auth PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
endif()
