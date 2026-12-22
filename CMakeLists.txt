cmake_minimum_required(VERSION 3.20)
project(matching_engine LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# e.g. -DSANITIZE=thread or -DSANITIZE=address,undefined
set(SANITIZE "" CACHE STRING "Sanitizers to enable")
if(SANITIZE)
  add_compile_options(-fsanitize=${SANITIZE} -fno-omit-frame-pointer -fno-sanitize-recover=all)
  add_link_options(-fsanitize=${SANITIZE})
endif()

find_package(Threads REQUIRED)

add_library(engine src/order_book.cpp src/engine.cpp src/fix.cpp)
target_include_directories(engine PUBLIC include)
target_compile_options(engine PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
target_link_libraries(engine PUBLIC Threads::Threads)

add_executable(matching_engine src/main.cpp)
target_link_libraries(matching_engine PRIVATE engine)

add_executable(engine_bench bench/bench.cpp)
target_link_libraries(engine_bench PRIVATE engine)

include(FetchContent)
FetchContent_Declare(googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG v1.15.2)
FetchContent_MakeAvailable(googletest)

enable_testing()
add_executable(engine_tests tests/order_book_test.cpp tests/fix_test.cpp tests/concurrency_test.cpp)
target_link_libraries(engine_tests PRIVATE engine GTest::gtest_main)
include(GoogleTest)
gtest_discover_tests(engine_tests)
