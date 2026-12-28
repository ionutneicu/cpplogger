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
| Trivially copyable struct with a `std::formatter` | the whole object | `sizeof(T)` |
| `std::string`, `std::string_view` | the characters | 4 + length |
| `const char*` | the characters up to the null terminator, or `(null)` | 4 + length |
| `char[N]`, including literals such as `"text"` | the characters up to the null terminator, at most N | 4 + length |
| `const void*` | the address, not what it points to | `sizeof(void*)` |
| Type with a `cpplog::codec` | what its `encode()` writes | 4 + size |
| Containers, smart pointers, `std::atomic`, `int*`, enums without a formatter | does not compile | |

**Why a `static const` string is still copied.** A function cannot tell a literal from a local
buffer: both arrive as `const char (&)[N]` or `const char*`. Keeping only the pointer could leave
another thread reading freed memory. The format string is the exception, because it must be a
compile-time constant. To log static text without a copy, put it in the format string:
`LOG_WARN("state = idle")`.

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

Three things to know in this mode:

- **A struct that holds a pointer or a view is not safe.** Its bytes are copied, but not what it
  points to, so the consumer reads the target late: a changed value, or freed memory. Give the type a
  codec. In synchronous mode the target is read before the call returns.
- **Long strings are cut sooner**, at `record_size` (256 bytes, header included) instead of
  `max_line_length` (1024). Cut lines end in `...`.
- **Flush before `dlclose`.** The format string and the decoding function live in the library that
  made the call.

In both modes, another thread changing an argument *during* the call is a data race, as with any
other read. Lock the value, or log `atomic.load()`.

In both modes, too, the views a backend receives are valid only during `write()`.

## Types that own memory: `cpplog::codec`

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
| Formatting | `std::format` | own, over `std::to_chars` | own; `snprintf` for floating point |

## See also

- [README: what can be logged](../README.md#what-can-be-logged)
- [decisions.md](decisions.md), entries 34 to 39: why the record works this way
- [src/cpplog_record.h](../src/cpplog_record.h): the implementation
- [#2](https://github.com/ionutneicu/cpplogger/issues/2), [#9](https://github.com/ionutneicu/cpplogger/issues/9),
  [#3](https://github.com/ionutneicu/cpplogger/issues/3): producer, ring buffers and consumer
- [#14](https://github.com/ionutneicu/cpplogger/issues/14), [#8](https://github.com/ionutneicu/cpplogger/issues/8):
  the `cpp-17` and `cpp-11` versions
