# Decisions

Newest last. Each entry says what was decided, why, and what it replaced. Decisions still open are
in the GitHub issues (the table in #1).

## 2026-12-16: C++20 cleanup of the original logger

**Starting point.** `main` had three files (about 170 lines) of C++11, no tests, and did not
configure on CMake 4. Bugs found: every line reported `cpplog.h` as its location (`__FILE__` /
`__LINE__` as default arguments), a data race on the level and on the backend, and nested logging
on one thread mixing two lines. An older `cpp20` branch existed with one commit that switched to
`std::source_location`.

1. **Branch `cpp-20` from `main`**, small focused commits, guided by the two shared C++ skills
   (see [cpp-skills.md](cpp-skills.md)). Ionut approved the plan, including the API breaks, before
   the rewrite.
2. **Core became `basic_logger<Sink>`**, constrained by a `Sink` concept, with a forwarding
   constructor and deduction guides, so a sink passed by value is owned and an lvalue (a test Fake
   or `StrictMock`) is bound by reference.
3. **The global `logger::warn()` kept a type-erased `std::function` sink**, because
   `set_backend()` chooses the sink at runtime. The composition skill says to keep runtime
   polymorphism when the choice really is made at runtime. (Superseded by the backend-traits
   design in #5 once implemented.)
4. **Not applied, on purpose:** `family_of`, relational concepts and a `std::variant` factory
   (there is one role, the sink, and no families or configs to choose between); the `sys::`
   virtual clock and a `UNIT_TEST_BUILD` library variant (the logger had no timed waits, sleeps or
   timeouts, so they would have been empty ceremony). Both skills say not to force a pattern where
   it does not fit. The virtual clock becomes relevant with the consumer thread (#3).
5. **Each statement owned its own `std::ostringstream`**, created only if the level is enabled.
   That fixed nested logging but allocates per line; the low-latency design (#2) replaces it.
6. **A throwing sink loses only that line**: the line's destructor catches, because a destructor
   must not throw.
7. **The global logger is a function-local static**, so logging from another translation unit's
   static initializers is safe.
8. **`BUILD_SHARED_LIBS` defaults to ON**, to keep the old shared-library default.
9. **The `category` field was dropped from `log_record`**: it was always the level name.
10. **GoogleTest 1.17.0 through `FetchContent`, pinned by SHA256.** There is no system GoogleTest
    on the development machine.
11. **API breaks accepted:** `verbose()` and friends take `std::source_location`; backends take
    `const log_record&`; levels are `enum class cpplog::level` (the `*_LEVEL` names remain); the
    `m_*` statics are private (use `logger::get_level()`); the example target is `cpplog_example`.
12. **Commit identity:** repo-local `git config user.name/user.email` (Ionut's choice), every commit
    ends with a `Co-Authored-By: Claude ...` trailer, and nothing is pushed without asking.

## 2026-12-16 to 2026-12-24: branches

13. **`cpp20` was merged into `cpp-20` and deleted.** The merge used the `ours` strategy: `cpp-20`
    already did everything `cpp20` did, so the tree did not change and the old commit stays in
    history.
14. **The C++11 code lives on `cpp-11`** (forked from the old `main`). It is C++11, not C++17:
    the old `CMakeLists.txt` set `CMAKE_CXX_STANDARD 11` and it compiled with `-std=c++11`.
    Naming is `cpp-NN` for every version.
15. **`main` was removed; `cpp-20` is the default branch.** Ionut asked whether `main` could be a
    symlink to the C++20 branch. Git's symbolic refs exist only in a local clone and GitHub does
    not support them, so the options were: make `cpp-20` the default and delete `main` (chosen),
    keep `main` and delete `cpp-20`, or mirror one to the other with an Action.
16. **Pre-C++20 toolchains are pointed at `cpp-11`**: CMake stops at configure time, and
    `cpplog.h` includes `cpplog_requirements.h`, which `#error`s with the same message for builds
    outside CMake. Only verified with GCC 15 (#10 covers other compilers).

## 2026-12-24: low-latency direction

17. **Goal (Ionut):** every `LOG` call has the lowest latency on both branches. No allocation
    outside the stack in producer threads, `thread_local` and preallocated state, formatting and
    writing optionally moved to one consumer thread over a multi-producer/single-consumer
    structure, chosen at compile time, a runtime error when the consumer cannot keep up, a quick
    API (a callback with defaults) and an advanced one, and benchmarks.
18. **Review on GitHub before implementing.** The design was filed as issue #1, then split into
    sub-issues because it was too large (the benchmark alone is a project). No GitHub Project
    board. A Claude Project was requested but needs Remote Control on the session first.
19. **Configuration comes from the backend type, not CMake options.** Ionut asked for a backend
    struct with `async`, `batch_size` and an entry point. That became: any type satisfying a
    `Backend` concept, options as traits with defaults, set as static members or through a
    `backend_traits<T>` specialization (#5). It replaced the earlier `CPPLOG_MODE` /
    `CPPLOG_FULL_POLICY` proposal.
20. **Correction recorded:** a misspelled trait such as `batch_sise` cannot be detected in
    C++20/23 (listing a type's members needs C++26 reflection). It silently gets the default.
    Mitigations are in #5.
21. **Ionut's producer/consumer model:** `log << "x = " << x` sends the static text as a pointer
    and `x` as a decayed copy; the consumer formats into a monotonic arena, batches, and calls the
    entry point with all formatted lines. The problems found with it (literal detection,
    non-trivially-copyable types, record vs line size, `dlclose`, crashes) are in #2; the batch
    entry point and arena sizing in #3; the ring buffer in #9.
22. **Order of work:** `cpp-20` first, one PR per sub-issue, then the `cpp-11` port (#8).

## 2026-12-25: answers to the "Decisions needed" table in #1

Ionut accepted all of these.

23. **#2:** `LOG_WARN(log, "x = {}", x)` is the fast path and `<<` stays. User types are trivially
    copyable or have a `codec<T>`. Every line has a timestamp.
24. **#9:** one ring per producer thread, variable-length records written in place, 16 rings of
    64 KiB. `queue_capacity` is therefore in bytes, not slots.
25. **#3:** backends take a batch of lines, or one line for convenience. `max_line_length` is 1024.
26. **#4:** `drop` by default; `block` and level-aware shedding are options. An exhausted ring pool
    drops and reports.
27. **#5:** `LOG_*` macros, with `logger::warn()` kept; the global logger is header-only.
28. **#14** after the low-latency design lands; **#11** is fixed by the port, not separately; **#13**
    moves the headers to `include/cpplog/`.

## 2026-12-25: implementing #5

29. **`basic_logger<Sink>` became `cpplog::logger<Backend>`.** That name was taken by the static
    facade, which moved to `::logger` so that `logger::warn()` keeps compiling.
30. **`async = true` is a compile error until #3**, so nobody gets a synchronous logger by surprise.
    The quick callback backend stays synchronous until then too.
31. **A `backend_traits` specialization may set only some options.** The logger reads
    `effective_traits`: specialization, then the type's own members, then the defaults.
32. **The first line reports the options in effect**, as #5 proposed against misspelled options. It
    can be turned off (`log_config = false`), and the quick callback backend never writes it because
    its options cannot be changed.
33. **`CPPLOG_*` macros next to `LOG_*`**: `<syslog.h>` defines `LOG_DEBUG`.

## 2026-12-25: implementing #2

34. **Synchronous loggers use the same record as asynchronous ones will**: arguments are encoded on
    the caller's stack, then decoded and formatted. The same types are accepted in both modes, and
    #9 only has to move the bytes. Without `async` the record may hold `max_line_length` bytes, so
    strings are not cut at `record_size`.
35. **The format string is a `std::format_string`, not a macro-concatenated literal.** Its
    constructor is `consteval`, so it only accepts constants, whose storage is static. It is checked
    against the types `codec::decode()` returns, because those are what gets formatted.
36. **`<<` formats at once into a stack buffer.** Strings, characters and integers are appended
    directly; the first value of another type creates a `std::ostream` over the same buffer, so
    manipulators keep working.
37. **Timestamps are UTC in ISO 8601 with microseconds**, written by hand: `std::format` allocates for
    a `time_point`, and local time needs the time zone database.
38. **A formatter that throws does not lose the line**: it becomes `[cpplog: formatting failed]` and
    the format string. A LOG call with a format string never throws.
39. **With Microsoft's standard library `<<` may allocate**: its `std::ostream` allocates a locale, so
    only strings, characters and integers, which bypass the stream, are free of it. Format strings
    are the allocation-free path on every platform. In MSVC Debug builds every `std::string`
    allocates for checked iterators, so CI runs the allocation tests there in Release.

## 2026-12-28: what may be a format argument (#18)

40. **Structs are not logged directly (Ionut).** Format arguments are numbers, `bool`, `char`,
    `void*`, strings and enums; any other type needs a `cpplog::codec`. This replaces "trivially copyable"
    in entry 23, which let a struct with a pointer through without copying the target.
41. **String arguments are always copied**, `std::string_view` and literals included, because no string
    type tells whether its characters are static. A marker for constants (`"idle"_lit`), stored as a
    pointer, is left until #6 shows that it would pay.
42. **An enum must say how it prints (Ionut)**, with an `operator<<` or a `std::formatter`, checked at
    compile time for format strings and for `<<`. One is enough for both. An unscoped enum would
    otherwise print as a number without any warning.
43. **Format strings stay compile-time only (Ionut).** Run-time text is logged as a value,
    `LOG_WARN("{}", text)`. Whether run-time formats make sense will be evaluated later.
