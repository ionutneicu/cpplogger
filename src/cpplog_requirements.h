#pragma once

// Fails early with a readable message on compilers or standard libraries that
// cannot build this branch. CMake compiles this header at configure time too.

#if defined(_MSVC_LANG)
#define CPPLOG_CPLUSPLUS _MSVC_LANG
#else
#define CPPLOG_CPLUSPLUS __cplusplus
#endif

#if CPPLOG_CPLUSPLUS < 202002L
#error "cpplogger needs C++20 (-std=c++20). For C++11/14/17 compilers use the cpp-11 branch: git checkout cpp-11"
#endif

#include <version>

#if !defined(__cpp_concepts) || !defined(__cpp_lib_concepts) || !defined(__cpp_lib_source_location) || \
    !defined(__cpp_lib_format)
#error "cpplogger needs a C++20 standard library with <concepts>, <source_location> and <format> (GCC 13+, Clang 17+, MSVC 19.29+). For older toolchains use the cpp-11 branch: git checkout cpp-11"
#endif

#undef CPPLOG_CPLUSPLUS
