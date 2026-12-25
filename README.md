# cpplogger

[![CI](https://github.com/ionutneicu/cpplogger/actions/workflows/ci.yml/badge.svg?branch=cpp-20)](https://github.com/ionutneicu/cpplogger/actions/workflows/ci.yml)

A simple C++20 logging module

  Copyright 2024 Ionut Neicu
  This is a simple yet usable log class written in C++20 ( for C++11, use the cpp-11 branch )

  Features:
     - simple
     - lightweight
     - C++ ostream-like access
           logger::verbose() << "some text " << variable << ... ;
     - no std::endl needed after every line ;)
     - reports the caller's file and line (std::source_location)
     - supports multithreading: lines never interleave, level and backend can change while threads log
     - filtered-out lines are not formatted
     - extensible with other backends ( see examples )
     - Keep It Simple and Youre Ain't Gonna Need It ;) - easy to customize

## Usage

```cpp
#include "cpplog.h"

logger::set_level(logger::WARN_LEVEL);          // optional, default is verbose
logger::set_backend([](const cpplog::log_record& r) {  // optional, default prints to std::cout
    std::cerr << cpplog::to_string(r.severity) << ' ' << r.where.file_name() << ':'
              << r.where.line() << ' ' << r.message << '\n';
});

logger::warn() << "x = " << x;
```

A backend receives a `cpplog::log_record` (`severity`, `where`, `message`). Its views
are valid only during the call. Backends run one at a time under the logger's mutex,
so a backend must not log itself.

For a logger with its own sink type instead of the global one, use `cpplog::basic_logger`
with any type that has `write(const cpplog::log_record&)`:

```cpp
struct my_sink { void write(const cpplog::log_record& r); };

cpplog::basic_logger log{my_sink{}, cpplog::level::debug};  // owns the sink
log.line(cpplog::level::warn) << "x = " << x;
```

## Building and testing

Requires CMake 3.20+ (3.21+ for the presets) and a C++20 compiler with `<format>` (GCC 13+, Clang 17+).

    cmake --preset dev  && cmake --build --preset dev  && ctest --preset dev
    cmake --preset asan && cmake --build --preset asan && ctest --preset asan
    cmake --preset tsan && cmake --build --preset tsan && ctest --preset tsan

Options: `CPPLOG_BUILD_TESTS` (fetches GoogleTest), `CPPLOG_BUILD_EXAMPLES`,
`CPPLOG_WARNINGS_AS_ERRORS`, `SANITIZER`, `BUILD_SHARED_LIBS` (default ON).

## Migrating from the C++11 version

- `verbose()`/`debug()`/`warn()`/`error()` take a `std::source_location` instead of file and line.
- Backends take `const cpplog::log_record&` instead of five arguments.
- Levels are `cpplog::level`; `logger::WARN_LEVEL` and the other names still work.
- `logger::m_current_level` and the other `m_*` members are private; use `logger::get_level()`.

## Project context

Past decisions, how the shared C++ skills are used here, development setup and the current
handover are in [docs/](docs/README.md). Planned work is tracked in GitHub issue #1.
