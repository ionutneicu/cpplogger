include(FetchContent)
FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.17.0.tar.gz
    URL_HASH SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c
    DOWNLOAD_EXTRACT_TIMESTAMP ON)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
# GoogleTest is built static: it is test-only and must not follow BUILD_SHARED_LIBS.
set(_cpplog_shared ${BUILD_SHARED_LIBS})
set(BUILD_SHARED_LIBS OFF)
FetchContent_MakeAvailable(googletest)
set(BUILD_SHARED_LIBS ${_cpplog_shared})

# The logger has no timed waits or sleeps, so there is no sys:: clock and no
# UNIT_TEST_BUILD variant of the library: tests link the production target.
add_executable(cpplog_tests backend_test.cpp logger_test.cpp global_logger_test.cpp macro_test.cpp
    record_test.cpp argument_lifetime_test.cpp)
target_link_libraries(cpplog_tests PRIVATE cpplog::cpplog GTest::gmock_main)
cpplog_enable_warnings(cpplog_tests)

# The global logger's backend is a program-wide, compile-time choice, so a
# custom one needs its own executable.
add_executable(cpplog_custom_global_tests custom_global_backend_test.cpp)
target_compile_definitions(cpplog_custom_global_tests PRIVATE
    CPPLOG_BACKEND=cpplog_test_backend CPPLOG_BACKEND_HEADER="custom_global_backend.h")
target_include_directories(cpplog_custom_global_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(cpplog_custom_global_tests PRIVATE cpplog::cpplog GTest::gmock_main)
cpplog_enable_warnings(cpplog_custom_global_tests)

include(GoogleTest)
gtest_discover_tests(cpplog_tests)
gtest_discover_tests(cpplog_custom_global_tests)

# Replaces the global operator new to count allocations, so it is a separate
# executable and left out of sanitizer builds, whose runtimes replace it too.
if(NOT SANITIZER)
    add_executable(cpplog_allocation_tests allocation_test.cpp)
    target_link_libraries(cpplog_allocation_tests PRIVATE cpplog::cpplog GTest::gmock_main)
    cpplog_enable_warnings(cpplog_allocation_tests)
    gtest_discover_tests(cpplog_allocation_tests)
endif()
