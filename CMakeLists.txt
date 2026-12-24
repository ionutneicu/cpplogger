cmake_minimum_required(VERSION 3.20)
project(cpplogger VERSION 0.2.0 LANGUAGES CXX)

# Sanitizers must be set before any target is created: add_compile_options()
# only affects targets defined after it, and everything linked into the test
# binary has to be instrumented (TSan especially). One build dir per set:
#   cmake -B build-asan -DSANITIZER=address,undefined
#   cmake -B build-tsan -DSANITIZER=thread
set(SANITIZER "" CACHE STRING "Sanitizer set: address,undefined | thread | empty for none")
if(SANITIZER)
    add_compile_options(-fsanitize=${SANITIZER} -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=${SANITIZER})
endif()

# This branch needs C++20. Say so at configure time, with the way out, instead
# of failing later on a cryptic compile error.
set(CPPLOG_OLDER_BRANCH_HINT "For C++11/14/17 compilers use the cpp-11 branch: git checkout cpp-11")
if(NOT "cxx_std_20" IN_LIST CMAKE_CXX_COMPILE_FEATURES)
    message(FATAL_ERROR "cpplogger needs a C++20 compiler; ${CMAKE_CXX_COMPILER_ID} "
        "${CMAKE_CXX_COMPILER_VERSION} has no C++20 mode.\n${CPPLOG_OLDER_BRANCH_HINT}")
endif()
include(CheckCXXSourceCompiles)
set(CMAKE_CXX_STANDARD 20)   # honored by try_compile (CMP0067); targets use cxx_std_20
set(CMAKE_REQUIRED_QUIET ON)
check_cxx_source_compiles("#include \"${CMAKE_CURRENT_SOURCE_DIR}/src/cpplog_requirements.h\"
int main() { return 0; }" CPPLOG_HAVE_CXX20_LIBRARY)
unset(CMAKE_REQUIRED_QUIET)
unset(CMAKE_CXX_STANDARD)
if(NOT CPPLOG_HAVE_CXX20_LIBRARY)
    message(FATAL_ERROR "cpplogger needs a C++20 standard library with <concepts>, <source_location> "
        "and <format> (GCC 13+, Clang 17+, MSVC 19.29+); ${CMAKE_CXX_COMPILER_ID} "
        "${CMAKE_CXX_COMPILER_VERSION} does not provide them.\n${CPPLOG_OLDER_BRANCH_HINT}")
endif()

option(BUILD_SHARED_LIBS "Build cpplog as a shared library" ON)
option(CPPLOG_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(CPPLOG_BUILD_EXAMPLES "Build the examples" ${PROJECT_IS_TOP_LEVEL})

function(cpplog_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 $<$<BOOL:${CPPLOG_WARNINGS_AS_ERRORS}>:/WX>)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion
            $<$<BOOL:${CPPLOG_WARNINGS_AS_ERRORS}>:-Werror>)
    endif()
endfunction()

add_library(cpplog src/cpplog.cpp)
add_library(cpplog::cpplog ALIAS cpplog)
target_include_directories(cpplog PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>)
target_compile_features(cpplog PUBLIC cxx_std_20)
set_target_properties(cpplog PROPERTIES CXX_EXTENSIONS OFF)
cpplog_enable_warnings(cpplog)

if(CPPLOG_BUILD_EXAMPLES)
    add_executable(cpplog_example examples/example_main.cpp)
    target_link_libraries(cpplog_example PRIVATE cpplog::cpplog)
    cpplog_enable_warnings(cpplog_example)
endif()

option(CPPLOG_BUILD_TESTS "Build the GoogleTest suite (fetches GoogleTest)" ${PROJECT_IS_TOP_LEVEL})
if(CPPLOG_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
