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
