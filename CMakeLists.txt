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

include(CTest)
option(BUILD_GATEWAY "Build the Linux FIX demo with PostgreSQL recovery" OFF)
option(TEST_GATEWAY_DB "Run the TCP tests in disposable local PostgreSQL databases" OFF)

add_library(fix_wire src/wire.cpp)
target_link_libraries(fix_wire PUBLIC engine)
target_compile_options(fix_wire PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)

if(BUILD_GATEWAY)
  find_package(PostgreSQL REQUIRED)
  add_executable(fix_gateway src/gateway.cpp src/journal.cpp src/session.cpp)
  target_compile_options(fix_gateway PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
  target_link_libraries(fix_gateway PRIVATE fix_wire PostgreSQL::PostgreSQL)
endif()

if(BUILD_TESTING)
  find_package(GTest QUIET)
  if(NOT GTest_FOUND)
    include(FetchContent)
    FetchContent_Declare(googletest
      GIT_REPOSITORY https://github.com/google/googletest.git
      GIT_TAG v1.15.2)
    FetchContent_MakeAvailable(googletest)
  endif()
  add_executable(engine_tests tests/order_book_test.cpp tests/fix_test.cpp
    tests/concurrency_test.cpp tests/wire_test.cpp)
  target_link_libraries(engine_tests PRIVATE fix_wire GTest::gtest_main)
  include(GoogleTest)
  gtest_discover_tests(engine_tests DISCOVERY_MODE PRE_TEST)
  if(TEST_GATEWAY_DB)
    if(NOT BUILD_GATEWAY)
      message(FATAL_ERROR "TEST_GATEWAY_DB requires BUILD_GATEWAY")
    endif()
    find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
    add_test(NAME gateway_integration
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/gateway_test.py $<TARGET_FILE:fix_gateway>)
    set_tests_properties(gateway_integration PROPERTIES TIMEOUT 120 LABELS integration)
  endif()
endif()
