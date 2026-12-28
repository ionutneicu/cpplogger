# What happens to the values you log

```cpp
std::string user = "ana";
LOG_WARN("user = {}", user);
user = "bob";                  // must the log say "ana" or "bob"?
```

It must say `ana`, the value at the time of the call. That sounds obvious, but a fast logger does not
write the line at once. It notes down what to write, lets your code continue, and leaves the slow
work to another thread. By then `user` may have changed, or may not exist any more.

So cpplogger follows one rule: **every value is copied during the LOG call.** Whatever you do with
your variables afterwards, the line does not change.

The only thing not copied is the format string, here `"user = {}"`. The logger keeps just a pointer to
it, because it is static const: it is fixed when the program is compiled and stays in memory,
unchanged, while the program runs. The compiler checks this and
[refuses a format string built at run time](#can-the-format-string-be-built-at-run-time).

## Words used here

- **Record**: a small block of bytes that holds one LOG call: the time, the level, the place in the
  source, the pointer to the format string, and the copied values.
- **Backend** (or sink): the code that receives the finished line and writes it, for example to a file
  or the console.
- **Synchronous (sync)**: the line is written before `LOG_WARN` returns.
- **Asynchronous (async)**: `LOG_WARN` returns as soon as the record is ready, and another thread, the
  *consumer*, writes the line later. A backend asks for this with `async = true`.

The rule is the same for both modes and all C++ versions, but not everything is built yet:

| Branch | Sync | Async |
| :--- | :--- | :--- |
| **`cpp-20`** | works | copying works and is tested; the logger still needs [#9] and [#3] |
| **`cpp-17`** | planned, [#14] | planned, [#14] |
| **`cpp-11`** | planned, [#8] | planned, [#8] |

## What is stored for each kind of argument

| You log | The record keeps | Bytes |
| :--- | :--- | :--- |
| Format string | a pointer to it, and its length | none, they fit in the fixed part |
| `int`, `double`, `bool`, `char` | the value | `sizeof(T)` |
| `T&`, `const T&` | the value it refers to at the time of the call | as for `T` |
| Enum with an `operator<<` or a `std::formatter` | the value | `sizeof(T)` |
| `std::string`, `std::string_view` | the characters | 4 + length |
| `const char*` | the characters up to the null terminator, or `(null)` | 4 + length |
| `char[N]`, including literals such as `"text"` | the characters up to the null terminator, at most N | 4 + length |
| `const void*` | the address, not what it points to | `sizeof(void*)` |
| Struct or class with a `cpplog::codec` | what its `encode()` writes | 4 + size |
| Any other struct or class, containers, smart pointers, `std::atomic`, `int*`, enums with no way to print them | does not compile | |

### Why is a constant string copied too?

You may know that a string never changes, but the logger cannot see that. A `static const` string and
a local one that is about to disappear reach it as the same type. Copying is the only safe choice.

If the text is always the same, make it part of the format string and nothing is copied:
`LOG_WARN("state = idle")`.

### Can the format string be built at run time?

No, `LOG_WARN(text)` with a `std::string text` does not compile, in either mode. The logger could copy
it like any other string, but the compiler could no longer check that its `{}` match the values, and
a mistake would show up only when the line is written. Text that came from a user could also contain
`{}` by accident.

Log it as a value instead, and it is copied: `LOG_WARN("{}", text)`.

### How is a `std::string` copied?

The logger copies its characters into the record. It does not create another `std::string`, so it
allocates no memory. When the line is put together, it reads the characters from that copy.

Keeping a `std::string_view` of your string would not be enough. A view is only a pointer and a
length: it still looks at your characters, so it would show a later change, or read freed memory.

### Why can't I log a struct?

A struct may contain pointers. Copying it copies the pointers, not what they point to, and that may be
gone when the line is written. The logger cannot tell which structs are safe, so it accepts none. You
can:

- log the members: `LOG_WARN("({}, {})", p.x, p.y)`;
- write a [codec](#codecs), which tells the logger what to copy;
- use `LOG_WARN() << p` if the struct has an `operator<<`: it becomes text immediately.

### Why does my enum not compile?

The logger wants to know how to print it. Otherwise your log would say `state = 2`, and somebody would
have to look up what 2 means. Give the enum an `operator<<` or a `std::formatter`. One of them is
enough for both `LOG_WARN("{}", e)` and `LOG_WARN() << e`; if you have both, each uses its own.

```cpp
enum class state { idle, busy };

std::ostream& operator<<(std::ostream& os, state s)
{
    return os << (s == state::idle ? "idle" : "busy");
}
```

This function may run later, on another thread, so it should use nothing but the value it is given.
Its text is cut at 128 characters. If you do want the number, ask for it with a `static_cast<int>(e)`.

### What about `LOG_WARN() << x`?

This form turns each value into text immediately, in both modes. Only the text is kept, so there is
nothing left to go wrong. The price is that your thread does the formatting.

## Synchronous logging

This is the default. Everything happens before `LOG_WARN` returns:

1. The level is checked. If the line is filtered out, its arguments are not even evaluated.
2. The values are copied into a record on the stack.
3. The line is put together from the record, also on the stack.
4. The backend writes it. Only one thread at a time gets to do this.

**Do we need the copy here?** Not for safety. Your code waits until the line is written, so the
variables cannot disappear in the meantime. We copy anyway so that both modes run the same code,
accept the same types and print the same text. You can turn `async` on later without changing a
single LOG call. The cost is one extra copy per value. If the benchmarks in [#6] show that it matters,
sync logging can skip it.

## Asynchronous logging

Your thread does only the first three steps, then continues:

1. The level is checked, as above.
2. The values are copied into a record in a ring buffer, a block of memory reserved in advance for
   this thread ([#9]).
3. The record is marked as ready. **From here on you can change or destroy your variables.**

The consumer thread ([#3]) does the rest: it puts the line together and passes it to the backend.

Until [#9] and [#3] are done, `async = true` does not compile. The
[tests](../tests/argument_lifetime_test.cpp) already check the copying: they give a record to another
thread, and change or destroy the original values before and while it is read.

Two things differ from sync logging:

- **Long lines are cut sooner.** A record has 256 bytes by default (`record_size`), which leaves about
  200 characters of text. Sync logging allows 1024 (`max_line_length`). A cut line ends in `...`. If
  your lines are longer, raise `record_size` in your backend.
- **Flush before you unload a library** with `dlclose`. Its format strings are unloaded with it, and
  waiting records still point to them.

## Good to know in both modes

- The copy protects you *after* the call, not *during* it. If another thread changes the value while
  `LOG_WARN` is copying it, that is a data race. Lock it, or for a `std::atomic` log `value.load()`.
- If you write a backend: the text you receive is valid only until `write()` returns. Copy it if you
  need it longer.

## Codecs

A codec is a pair of functions that you write for your own type. `encode()` runs during the LOG call
and copies what the line needs into the record. `decode()` runs later and reads it back. Copy the
data itself, not a pointer to it, or you are back to the original problem.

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

After this, `LOG_WARN("{}", name{"ana"})` works.

## Differences between C++ versions

The rules are the same everywhere, but older versions of C++ have fewer tools to enforce them.
`cpp-17` and `cpp-11` are plans so far.

| | `cpp-20` | `cpp-17` ([#14]) | `cpp-11` ([#8]) |
| :--- | :--- | :--- | :--- |
| Format string is a constant | `std::format_string`, checked by the compiler | the macro accepts only a literal (`"" fmt ""`) | as `cpp-17` |
| Format string matches the arguments | checked at compile time | open: no `std::format` | open |
| Which types are accepted | concepts | `static_assert` with `std::void_t` detection | `static_assert` with a hand-written trait |
| How an enum prints | `operator<<` or `std::formatter` | `operator<<` | `operator<<` |
| Formatting | `std::format` | own, over `std::to_chars` | own; `snprintf` for floating point |

## See also

- [README: what can be logged](../README.md#what-can-be-logged): the short version
- [src/cpplog_record.h](../src/cpplog_record.h): the code that copies the values ([#2])
- [decisions.md](decisions.md), entries 34 to 42: why it works this way
- [#18]: what is still to be tested

[#2]: https://github.com/ionutneicu/cpplogger/issues/2
[#3]: https://github.com/ionutneicu/cpplogger/issues/3
[#6]: https://github.com/ionutneicu/cpplogger/issues/6
[#8]: https://github.com/ionutneicu/cpplogger/issues/8
[#9]: https://github.com/ionutneicu/cpplogger/issues/9
[#14]: https://github.com/ionutneicu/cpplogger/issues/14
[#18]: https://github.com/ionutneicu/cpplogger/issues/18
