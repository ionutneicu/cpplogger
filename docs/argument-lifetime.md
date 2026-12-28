# How log arguments travel from the LOG call to the sink

In `LOG_WARN("x = {}", x)`, only the format string travels as a pointer. Every argument is copied
during the call, with its reference removed, so later changes to `x` do not affect the line. The rule
is the same for sync and async logging, and for every C++ version.

| | Synchronous | Asynchronous (`async = true`) |
| :--- | :--- | :--- |
| **`cpp-20`** | available | the record is ready and tested; the logger needs [#9] and [#3] |
| **`cpp-17`** | planned, [#14] | planned, [#14] |
| **`cpp-11`** | planned, [#8] | planned, [#8] |

Tests: [argument_lifetime_test.cpp](../tests/argument_lifetime_test.cpp), tracked in [#18].

## What is stored for each kind of argument

| Argument | Stored in the record | Bytes |
| :--- | :--- | :--- |
| Format string | pointer and length, in the header | 0 in the payload |
| `int`, `double`, `bool`, `char` | the value | `sizeof(T)` |
| `T&`, `const T&` | the value it refers to at the time of the call | as for `T` |
| Enum with an `operator<<` or a `std::formatter` | the value | `sizeof(T)` |
| `std::string`, `std::string_view` | the characters | 4 + length |
| `const char*` | the characters up to the null terminator, or `(null)` | 4 + length |
| `char[N]`, including literals such as `"text"` | the characters up to the null terminator, at most N | 4 + length |
| `const void*` | the address, not what it points to | `sizeof(void*)` |
| Struct or class with a `cpplog::codec` | what its `encode()` writes | 4 + size |
| Any other struct or class, containers, smart pointers, `std::atomic`, `int*`, enums with no way to print them | does not compile | |

**Format string.** It is a compile-time constant (`std::format_string` enforces this), so nothing can
change or free it after the call and a pointer is enough.

**Constant arguments** are still copied. The logger receives a literal or a `static const` string as
the same type as a local one, so it cannot tell that it never changes. To log static text without a
copy, put it in the format string: `LOG_WARN("state = idle")`.

**`std::string`.** The caller can change or destroy it right after the call, so the logger copies its
characters into the record, without building a `std::string`. The formatter gets a
`std::string_view` of that copy, which nobody modifies. A view of the caller's string would not be
enough: it points at the caller's characters, so it would show a later change, or dangle.

**Structs** are rejected, even printable ones, because copying their bytes does not copy what their
members point to. Log the members, `LOG_WARN("({}, {})", p.x, p.y)`, or write a [codec](#codecs).

**Enums** need an `operator<<(std::ostream&, E)` or a `std::formatter`, so a log never shows a bare
number by accident. Either one works for `LOG_WARN("{}", e)` and `LOG_WARN() << e`; if there are both,
each uses its own. The text must depend only on the value. Text from `operator<<` is cut at 128
characters. To log the number, use a `static_cast`.

**`LOG_WARN() << x`** formats each value at once, on the calling thread, in both modes.

## Synchronous logging

`async = false`, the default. Everything happens before the LOG call returns:

1. The level is checked. The arguments of a filtered-out line are not evaluated.
2. The arguments are copied into a record on the caller's stack, up to `max_line_length` bytes.
3. The record is formatted into a stack buffer.
4. The backend's `write()` is called under the logger's mutex, with views into that buffer.

**The copy is not needed for safety here:** the caller waits, so its variables cannot go away before
the line is formatted. It is made so that sync and async share one code path, accept the same types
and print the same text. Turning `async` on later then breaks no LOG call. The cost is one extra copy
per argument, on the stack. If the benchmarks in [#6] show that it matters, this mode can format the
arguments directly, with the same type rules.

## Asynchronous logging

`async = true`. The call returns after step 3:

1. The level is checked, as above.
2. The arguments are copied into the calling thread's ring buffer, up to `record_size` bytes ([#9]).
3. One atomic store publishes the record. **From here on the originals may change or be destroyed.**
4. The consumer thread ([#3]) formats the record, reading strings in place, and calls `write()`.

Until [#9] and [#3] land, `async = true` does not compile. The tests hand a record to another thread
directly, and change or free the originals before and during the formatting.

- **Long strings are cut sooner**, at `record_size` (256 bytes, header included) instead of
  `max_line_length` (1024). Cut lines end in `...`.
- **Flush before `dlclose`.** The format string and the formatting code live in the library that made
  the call.

## In both modes

- Another thread changing an argument *during* the call is a data race, as with any other read. Lock
  the value, or log `atomic.load()`.
- The views a backend receives are valid only during `write()`.

## Codecs

A `cpplog::codec` says what to copy for a struct, or for any type that owns memory. If it copies only
a pointer, the target is read later, when it may have changed or been freed.

```cpp
struct name { std::string text; };

template <> struct cpplog::codec<name> {
    static constexpr std::size_t min_size = 1;   // room encode() always gets

    // Calling thread: copy what the line needs.
    static encoded encode(const name& value, std::span<std::byte> room) noexcept
    {
        const std::size_t size = std::min(value.text.size(), room.size());
        std::memcpy(room.data(), value.text.data(), size);
        return {size, size < value.text.size()};  // true: the value was cut
    }

    // Formatting side: the original may be gone by now.
    static std::string_view decode(std::span<const std::byte> bytes)
    {
        return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
    }
};
```

## Differences between C++ versions

The rules are the same; how they are enforced is not. `cpp-17` and `cpp-11` are plans so far.

| | `cpp-20` | `cpp-17` ([#14]) | `cpp-11` ([#8]) |
| :--- | :--- | :--- | :--- |
| Format string is a constant | `std::format_string`, checked by the compiler | the macro accepts only a literal (`"" fmt ""`) | as `cpp-17` |
| Format string matches the arguments | checked at compile time | open: no `std::format` | open |
| Which types are accepted | concepts | `static_assert` with `std::void_t` detection | `static_assert` with a hand-written trait |
| How an enum prints | `operator<<` or `std::formatter` | `operator<<` | `operator<<` |
| Formatting | `std::format` | own, over `std::to_chars` | own; `snprintf` for floating point |

## See also

- [README: what can be logged](../README.md#what-can-be-logged)
- [decisions.md](decisions.md), entries 34 to 42: why the record works this way
- [src/cpplog_record.h](../src/cpplog_record.h): the implementation
- [#2]: the LOG call and the record

[#2]: https://github.com/ionutneicu/cpplogger/issues/2
[#3]: https://github.com/ionutneicu/cpplogger/issues/3
[#6]: https://github.com/ionutneicu/cpplogger/issues/6
[#8]: https://github.com/ionutneicu/cpplogger/issues/8
[#9]: https://github.com/ionutneicu/cpplogger/issues/9
[#14]: https://github.com/ionutneicu/cpplogger/issues/14
[#18]: https://github.com/ionutneicu/cpplogger/issues/18
