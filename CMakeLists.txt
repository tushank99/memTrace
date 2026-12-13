cmake_minimum_required(VERSION 3.16)
project(memtrace VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(MEMTRACE_BUILD_TESTS "Build GoogleTest unit tests" ON)
option(MEMTRACE_ENABLE_SANITIZERS "Enable ASan/UBSan in non-MSVC Debug builds" OFF)
set(MEMTRACE_SANITIZER "OFF" CACHE STRING "Sanitizer mode: OFF, ASAN_UBSAN, or TSAN")

find_package(Threads REQUIRED)

add_library(memtrace_core STATIC
    cpp/src/line_parser.cpp
    cpp/src/chunk_reader.cpp
    cpp/src/time_index.cpp
)

target_include_directories(memtrace_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/cpp/include
)

target_link_libraries(memtrace_core
    PUBLIC
        Threads::Threads
)

if(MEMTRACE_ENABLE_SANITIZERS AND MEMTRACE_SANITIZER STREQUAL "OFF")
    set(MEMTRACE_SANITIZER "ASAN_UBSAN")
endif()

if(MSVC)
    target_compile_options(memtrace_core PRIVATE /W4 /permissive-)
else()
    target_compile_options(memtrace_core PRIVATE -Wall -Wextra -Wpedantic)
    if(MEMTRACE_SANITIZER STREQUAL "ASAN_UBSAN")
        target_compile_options(memtrace_core PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(memtrace_core PUBLIC -fsanitize=address,undefined)
    elseif(MEMTRACE_SANITIZER STREQUAL "TSAN")
        target_compile_options(memtrace_core PUBLIC -fsanitize=thread -fno-omit-frame-pointer)
        target_link_options(memtrace_core PUBLIC -fsanitize=thread)
    endif()
endif()

add_executable(memtrace_parser
    cpp/src/main.cpp
)
target_link_libraries(memtrace_parser PRIVATE memtrace_core)

add_executable(memtrace_query
    cpp/src/query_main.cpp
)
target_link_libraries(memtrace_query PRIVATE memtrace_core)

add_executable(memtrace_bench_index
    cpp/src/bench_index_main.cpp
)
target_link_libraries(memtrace_bench_index PRIVATE memtrace_core)

foreach(tgt memtrace_parser memtrace_query memtrace_bench_index)
    if(MSVC)
        target_compile_options(${tgt} PRIVATE /W4 /permissive-)
    else()
        target_compile_options(${tgt} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()

if(MEMTRACE_BUILD_TESTS)
    include(FetchContent)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.14.0
    )
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)

    enable_testing()
    add_executable(memtrace_tests
        cpp/tests/parser_test.cpp
    )
    target_link_libraries(memtrace_tests
        PRIVATE
            memtrace_core
            GTest::gtest_main
    )
    if(MSVC)
        target_compile_options(memtrace_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(memtrace_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(MEMTRACE_SANITIZER STREQUAL "TSAN")
        add_test(NAME memtrace_tests COMMAND memtrace_tests)
    else()
        include(GoogleTest)
        gtest_discover_tests(memtrace_tests)
    endif()
endif()
