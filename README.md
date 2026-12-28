# cpplogger

[![CI](https://github.com/ionutneicu/cpplogger/actions/workflows/ci.yml/badge.svg?branch=cpp-20)](https://github.com/ionutneicu/cpplogger/actions/workflows/ci.yml)

A simple C++20 logging module

  Copyright 2024 Ionut Neicu
  This is a simple yet usable log class written in C++20 ( for C++11, use the cpp-11 branch )

  Features:
     - simple
     - lightweight
     - std::format-like access, checked at compile time
           LOG_WARN("some text {}", variable);
     - C++ ostream-like access
           LOG_WARN() << "some text " << variable << ... ;
     - no std::endl needed after every line ;)
     - reports the caller's file and line (std::source_location)
     - supports multithreading: lines never interleave, level and backend can change while threads log
     - arguments of filtered-out lines are not evaluated
     - a LOG call allocates nothing on the heap
     - header-only, configured at compile time through the backend type
     - extensible with other backends ( see examples )
     - Keep It Simple and Youre Ain't Gonna Need It ;) - easy to customize

## Quick use

```cpp
#include "cpplog.h"

cpplog::set_level(cpplog::level::warn);         // optional, default is verbose
cpplog::set_backend([](std::string_view line) { // optional, default prints to std::cout
    std::fwrite(line.data(), 1, line.size(), stderr);
});

LOG_WARN("x = {}", x);
LOG_WARN() << "x = " << x;   // the same line
```

This prints `2026-12-25T21:56:59.123456Z [WARN][main.cpp(12)]: x = 42`. The time is UTC, taken when the
LOG call is made.

The callback takes one formatted line (`std::string_view`, ending in a newline), a batch of
them (`std::span<const std::string_view>`), or a `cpplog::log_record` (`severity`, `where`,
`message`, `time`) to format itself. What it receives is valid only during the call.

`<syslog.h>` also defines `LOG_DEBUG`. In files that include both, define
`CPPLOG_NO_SHORT_MACROS` before including `cpplog.h` and use `CPPLOG_WARN()` and friends.

## What can be logged

`LOG_WARN("{}", x)` copies `x` into a fixed-size record on the stack, so it accepts:

- strings (`std::string`, `std::string_view`, `const char*`, `char[N]`): their characters are copied;
- numbers, `bool`, `char` and `void*`: their value is copied;
- enums with an `operator<<(std::ostream&, E)` or a `std::formatter`: their value is copied;
- any other type, structs included, with a `cpplog::codec` specialization, which says how to copy it into the record.
  See `cpplog_record.h`.

Anything else does not compile. `LOG_WARN() << x` accepts every type with an `operator<<`, and formats it
at once. The rule for enums holds there too, even for one that would print as a number. A message longer than
`max_line_length` is cut and ends in `...`.

Arguments are copied during the call, so changing them afterwards does not change the line. See
[docs/argument-lifetime.md](docs/argument-lifetime.md) for each kind of argument, sync and async.

A LOG call itself never allocates. Your backend, `operator<<`, `std::formatter` or codec still can, and with
Microsoft's standard library so does `<<` with anything but strings, characters and integers, and
printing an enum through its `operator<<`.

## Your own backend

Any type with a `write()` taking one of those three arguments is a backend. Its options are
`static constexpr` members, checked at compile time:

```cpp
struct my_file {
    static constexpr std::size_t batch_size = 100;
    void write(std::string_view line);
    void flush();                                     // optional
};

cpplog::logger app_log{my_file{}};                    // owns the backend
cpplog::logger test_log{fake, cpplog::level::debug};  // an lvalue is bound by reference
LOG_WARN(app_log, "x = {}", x);
```

For a type you cannot change, specialize `cpplog::backend_traits` with only the options you
want to set:

```cpp
template <> struct cpplog::backend_traits<vendor::writer> {
    static constexpr std::size_t batch_size = 100;
};
```

| Option | Default | Meaning |
| :--- | :--- | :--- |
| `batch_size` | `1` | call `flush()` after this many lines |
| `max_line_length` | `1024` | longest formatted line; longer ones are cut and end in `...` |
| `min_level` | `level::verbose` | lower levels are compiled out |
| `log_config` | `true` | write the options in effect as the first (verbose) line |
| `async` | `false` | write from a consumer thread; **not implemented yet**, `true` does not compile |
| `format_on_consumer`, `flush_interval`, `queue_capacity`, `max_producers`, `record_size`, `on_full` | see `cpplog_backend.h` | only used with `async` |

A misspelled option cannot be detected, so it silently keeps its default. The first line shows
the options in effect, and `static_assert(cpplog::backend_traits<my_file>::batch_size == 100);`
pins one.

Backends run one at a time under the logger's mutex, so a backend must not log to its own logger.

To make `LOG_WARN()` without a logger use your type, name it for the whole program:
`-DCPPLOG_BACKEND=my_file -DCPPLOG_BACKEND_HEADER='"my_file.h"'`. That header includes
`cpplog_backend.h` if it needs cpplog's types, and the type must be default constructible.

## Building and testing

Requires CMake 3.20+ (3.21+ for the presets) and a C++20 compiler with `<format>` (GCC 13+, Clang 17+).

    cmake --preset dev  && cmake --build --preset dev  && ctest --preset dev
    cmake --preset asan && cmake --build --preset asan && ctest --preset asan
    cmake --preset tsan && cmake --build --preset tsan && ctest --preset tsan

Options: `CPPLOG_BUILD_TESTS` (fetches GoogleTest), `CPPLOG_BUILD_EXAMPLES`,
`CPPLOG_WARNINGS_AS_ERRORS`, `SANITIZER`. The library is header-only: link `cpplog::cpplog`, or add `src/`
to the include path.

## Migrating from the C++11 version

- `verbose()`/`debug()`/`warn()`/`error()` take a `std::source_location` instead of file and line.
- Backends take `const cpplog::log_record&` instead of five arguments.
- Levels are `cpplog::level`; `logger::WARN_LEVEL` and the other names still work.
- `logger::m_current_level` and the other `m_*` members are private; use `logger::get_level()`.

## Project context

Past decisions, how the shared C++ skills are used here, development setup and the current
handover are in [docs/](docs/README.md). Planned work is tracked in GitHub issue #1.
- `logger::warn()` and `logger::set_backend()` still work. Prefer `LOG_WARN(...)`, which does not evaluate
  the arguments of filtered-out lines.
- `cpplog::logger` is now the logger class itself. The old static interface is `::logger`, so write
  `logger::warn()`, not `cpplog::logger::warn()`.
