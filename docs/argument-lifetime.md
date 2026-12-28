# How log arguments travel from the LOG call to the sink

In `LOG_WARN("x = {}", x)`, only the format string travels as a pointer. Every argument is copied
during the call, with its reference removed, so nothing that happens to `x` afterwards can change the
line. The rule is the same for synchronous and asynchronous logging, and for every C++ version.

Tested by [tests/argument_lifetime_test.cpp](../tests/argument_lifetime_test.cpp), tracked in
[#18](https://github.com/ionutneicu/cpplogger/issues/18).

| | Synchronous | Asynchronous (`async = true`) |
| :--- | :--- | :--- |
| **`cpp-20`** | available | the record is ready and tested; the logger needs #9 and #3 |
| **`cpp-17`** | planned, #14 | planned, #14 |
| **`cpp-11`** | planned, #8 | planned, #8 |

## What is stored for each kind of argument

The type decides, not the value.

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

**Why structs are rejected**, even printable ones. Copying a struct's bytes does not copy what its
members point to, and the type does not say whether it has such members. Log the members instead,
`LOG_WARN("({}, {})", p.x, p.y)`, or write a codec, which makes the copy explicit.

**Enums must say how they print**, with an `operator<<(std::ostream&, E)` or a `std::formatter`. Either
one serves both `LOG_WARN("{}", e)` and `LOG_WARN() << e`; if there are both, each uses its own. An enum
with neither does not compile, even an unscoped one that converts to `int`, so a log never shows a
bare number by accident. The value is copied during the call and printed when the line is formatted,
so the text must depend only on the value. Text from `operator<<` takes string options such as
`{:>8}` and is cut at 128 characters. To log the number on purpose, use a `static_cast`.

**Why only the format string is not copied.** It is constant and lives as long as the program:
`std::format_string` accepts only a compile-time constant, so the compiler proves it. Nothing can
change or free it after the call, and a pointer is enough.

For an argument there is no such proof, even if it is a literal or a `static const` string: it arrives
as `const char*`, `const char (&)[N]` or `const std::string&`, exactly like a local one that is about
to change. `const` there means only that the logger will not modify it. So every argument is copied.
To log static text without a copy, put it in the format string: `LOG_WARN("state = idle")`.

**How a `std::string` is frozen.** The caller owns it and can change or destroy it right after the
call, wherever the standard library keeps its characters. So the logger:

1. reads it through a `std::string_view`, which builds no `std::string` and allocates nothing;
2. copies the characters into the record;
3. gives the formatter a `std::string_view` of **that copy**, which nobody modifies.

The copy in step 2 is what freezes it. A `std::string_view` of the caller's string is read-only, but
it still points at the caller's characters, so it would show a later change, or dangle. A
`static const std::string` would keep its first value for every later call, and could allocate.

**`LOG_WARN() << x`** formats each value at once, on the calling thread. Only finished text travels
further, in both modes, and the caller pays for the formatting.

## Synchronous logging

`async = false`, the default. The whole trip happens before the LOG call returns:

1. The level is checked. The arguments of a filtered-out line are not evaluated.
2. The arguments are copied into a record on the caller's stack, up to `max_line_length` bytes.
3. The record is decoded and formatted into a stack buffer.
4. The backend's `write()` is called under the logger's mutex, with views into that buffer.

The copy in step 2 is not needed for safety here. It is made so that both modes accept the same
types and print the same text.

## Asynchronous logging

`async = true`. The call returns after step 3, and the line is formatted later:

1. The level is checked, as above.
2. The arguments are copied into a record in the calling thread's ring buffer, up to `record_size`
   bytes (#9).
3. One atomic store publishes the record. **From here on the originals may change or be destroyed.**
4. The consumer thread (#3) decodes the record. The header points to a function generated for exactly
   these argument types. Strings are read in place, without another copy.
5. It formats the line and calls `write()`.

Until #9 and #3 land, `async = true` does not compile. The tests cover steps 2, 4 and 5 by handing a
record to another thread directly, and change or free the originals before and during the formatting.

Two things to know in this mode:

- **Long strings are cut sooner**, at `record_size` (256 bytes, header included) instead of
  `max_line_length` (1024). Cut lines end in `...`.
- **Flush before `dlclose`.** The format string and the decoding function live in the library that
  made the call.

In both modes, another thread changing an argument *during* the call is a data race, as with any
other read. Lock the value, or log `atomic.load()`.

In both modes, too, the views a backend receives are valid only during `write()`.

## Structs and types that own memory: `cpplog::codec`

The codec decides what is captured. If it copies a pointer, the target is again read late.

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

The rules above do not change. How they are enforced does. `cpp-17` and `cpp-11` are plans until their
issues are done.

| | `cpp-20` | `cpp-17` (#14) | `cpp-11` (#8) |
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
- [#2](https://github.com/ionutneicu/cpplogger/issues/2), [#9](https://github.com/ionutneicu/cpplogger/issues/9),
  [#3](https://github.com/ionutneicu/cpplogger/issues/3): producer, ring buffers and consumer
- [#14](https://github.com/ionutneicu/cpplogger/issues/14), [#8](https://github.com/ionutneicu/cpplogger/issues/8):
  the `cpp-17` and `cpp-11` versions
