cmake_minimum_required(VERSION 3.25)
project(obr LANGUAGES CXX VERSION 0.1.0)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(OBR_BUILD_TESTS "Build the Catch2 tests" ON)
option(OBR_SANITIZE "Build with the address and undefined-behaviour sanitizers" OFF)
option(OBR_NATIVE "Compile for the host CPU (-march=native)" OFF)

add_library(obr_core
  cpp/src/book.cpp
  cpp/src/feed.cpp
  cpp/src/lobster.cpp
  cpp/src/memory.cpp
  cpp/src/order_map.cpp
  cpp/src/risk.cpp
  cpp/src/replay.cpp
  cpp/src/histogram.cpp)
target_include_directories(obr_core PUBLIC cpp/include)
target_compile_features(obr_core PUBLIC cxx_std_20)
if(MSVC)
  target_compile_options(obr_core PUBLIC /W4 /permissive-)
else()
  target_compile_options(obr_core PUBLIC -Wall -Wextra -Wpedantic
    # No fused multiply-add: risk values must match across builds and with Python.
    -ffp-contract=off)
  if(OBR_NATIVE)
    target_compile_options(obr_core PUBLIC -march=native)
  endif()
endif()
if(OBR_SANITIZE)
  target_compile_options(obr_core PUBLIC -fsanitize=address,undefined -fno-sanitize-recover=all -g)
  target_link_options(obr_core PUBLIC -fsanitize=address,undefined)
endif()
find_package(Threads REQUIRED)
target_link_libraries(obr_core PUBLIC Threads::Threads)

add_executable(obr-replay cpp/src/main.cpp)
target_link_libraries(obr-replay PRIVATE obr_core)

# Replays the same messages through other book layouts and order tables.
add_executable(obr-layouts cpp/compare/main.cpp)
target_link_libraries(obr-layouts PRIVATE obr_core)

if(OBR_BUILD_TESTS)
  include(FetchContent)
  FetchContent_Declare(Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG v3.7.1
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(Catch2)
  add_executable(obr-tests
    cpp/tests/test_book.cpp
    cpp/tests/test_feed.cpp
    cpp/tests/test_histogram.cpp
    cpp/tests/test_layouts.cpp
    cpp/tests/test_order_map.cpp
    cpp/tests/test_replay.cpp)
  target_include_directories(obr-tests PRIVATE cpp/compare)
  target_link_libraries(obr-tests PRIVATE obr_core Catch2::Catch2WithMain)
  list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
  include(CTest)
  include(Catch)
  catch_discover_tests(obr-tests)
endif()
