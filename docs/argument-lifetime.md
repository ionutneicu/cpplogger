# What happens to the values you log

There are two ways to log, and they treat your values differently:

- **Synchronous (sync)**, the default: `LOG_WARN` returns after the line is written. Your code waits,
  so your variables cannot change in the meantime.
- **Asynchronous (async)**: `LOG_WARN` only notes down what to write and returns. Another thread
  writes the line later. Your code does not wait, so by then your variables may have changed, or may
  not exist any more.

```cpp
std::string user = "ana";
LOG_WARN("user = {}", user);
user = "bob";                  // async: the line may not be written yet
```

The log must say `ana` in both cases. For sync that comes for free. For async, the values have to be
**copied during the call**. Most of this document is about that copy.

## The three steps, and who does them

Every line goes through up to three steps:

1. **Copy** the values, not references to them, so that later changes do not matter.
2. **Format** the line: turn the values into text.
3. **Persist** it: pass the text to your backend, which writes it. Lines can be grouped into batches,
   with one flush per batch.

The first step always belongs to the thread that logs, because only there the values are sure to
exist. The others can move to another thread, the *consumer*. That gives these options:

| | Your thread | Consumer thread | Status |
| :--- | :--- | :--- | :--- |
| **Sync** | copy, format, persist | none | works, the default |
| **Async, consumer formats** | copy | format, persist | planned, the default for async |
| **Async, producer formats** | format | persist | planned, `format_on_consumer = false` |

- **Sync** is the simplest, but your code waits for the file or the console.
- **Consumer formats** should give the shortest LOG call. One thread formats for everybody, so it may
  fall behind when many threads log.
- **Producer formats** makes the LOG call longer, but shares the work between the threads. The values
  need no copy, because they become text before the call returns. Only the text is passed on.

These are expectations, not measurements. Benchmarks will decide between the two async options, and
the answer may depend on the machine ([#20]).

A fourth option, a separate thread for each step, is not planned: every line would be handed over
twice, and the program would have one more thread.

## Synchronous logging

```text
your thread
-----------
LOG_WARN("user = {}", user)
  1. check the level         filtered out: stop, the arguments are not even evaluated
  2. copy the values         into a record on the stack
  3. format the line         "user = ana", calls your formatters
  4. write the line          calls your backend, one thread at a time
LOG_WARN returns
user = "bob"                 the line is already written
```

**Sync does not need step 2.** cpplogger does it anyway, so that both modes run the same code, accept
the same types and print the same text. You can turn `async` on later without changing a LOG call.
The cost is one extra copy per value, on the stack. If the benchmarks in [#6] show that it matters,
sync logging can skip it.

## Asynchronous logging

A backend asks for it with `async = true`. This is the flow when the consumer formats:

```text
your thread                                  consumer thread
-----------                                  ---------------
LOG_WARN("user = {}", user)
  1. check the level
  2. copy the values into a record
  3. mark the record as ready  ----------->  4. format the line   "user = ana", calls your formatters
LOG_WARN returns                             5. write the line    calls your backend
user = "bob"                                 the record still says "ana"
```

After step 3 you can change or destroy your variables. The record is in a ring buffer, a block of
memory reserved in advance for your thread ([#9]). The consumer thread ([#3]) reads it from there.

When the producer formats, step 2 becomes "format the line", and the record holds the finished text
instead of the values. The rest is the same.

## What you can plug in

Formatting and writing are separate steps, and you can provide code for each. cpplogger decides when
to call it.

| | Formatter | Backend |
| :--- | :--- | :--- |
| What it does | turns **one value** of your type into text | sends **the finished line** somewhere: a file, the console, the network |
| What you write | enum: an `operator<<` or a `std::formatter`. Struct: a [codec](#codecs) for `{}`, an `operator<<` for `<<` | a function for `cpplog::set_backend`, or a type with a `write()` |
| When you need it | only to log your own types | only if printing to the console is not enough |
| If it throws | with `{}`, the line says `[cpplog: formatting failed]` | the line is lost, your program continues |

cpplogger builds the rest of the line itself: the time, the level and the place in the source. To lay
out the line yourself, write a backend that takes a `cpplog::log_record`. It gets these parts and the
formatted message separately.

## What applies to which mode

| | Sync | Async |
| :--- | :--- | :--- |
| Values are copied into a record | done, but not needed | **needed**, unless the producer formats |
| Structs and pointers need a [codec](#codecs) | same rule, but not needed | **needed**, what they point to may be gone |
| An enum must say how it prints | yes, so that the log is readable | yes, for the same reason |
| The format string is fixed at compile time | yes, so that the compiler can check it | yes, and so that a pointer to it stays valid |
| Longest line, by default | 1024 characters (`max_line_length`) | about 200 characters (`record_size`, 256 bytes) |
| Before unloading a library with `dlclose` | nothing to do | flush: waiting records point to its format strings |

A longer line is cut and ends in `...`. Your backend can raise both limits.

Not everything is built yet:

| Branch | Sync | Async |
| :--- | :--- | :--- |
| **`cpp-20`** | works | copying works and is tested; the logger still needs [#9] and [#3] |
| **`cpp-17`** | planned, [#14] | planned, [#14] |
| **`cpp-11`** | planned, [#8] | planned, [#8] |

Until [#9] and [#3] are done, `async = true` does not compile. The
[tests](../tests/argument_lifetime_test.cpp) already check the copying: they give a record to another
thread, and change or destroy the original values before and while it is read.

## Words used here

- **Record**: a small block of bytes that holds one LOG call: the time, the level, the place in the
  source, a pointer to the format string, and the copied values.
- **Backend** (or sink): the code that receives the finished line and writes it, for example to a file
  or the console.
- **Consumer**: the thread that writes the lines in async mode.

## The format string is not copied

In `LOG_WARN("user = {}", user)`, the logger keeps just a pointer to `"user = {}"`, because it is
static const: it is fixed when the program is compiled and stays in memory, unchanged, while the
program runs. The compiler checks this and
[refuses a format string built at run time](#can-the-format-string-be-built-at-run-time).

## What is stored for each kind of argument

Both modes store the same things. The reasons below are about async, unless they say otherwise.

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

Because of async. A struct may contain pointers. Copying it copies the pointers, not what they point
to, and that may be gone when the line is written. The logger cannot tell which structs are safe, so
it accepts none. You can:

- log the members: `LOG_WARN("({}, {})", p.x, p.y)`;
- write a [codec](#codecs), which tells the logger what to copy;
- use `LOG_WARN() << p` if the struct has an `operator<<`: it becomes text immediately.

### Why does my enum not compile?

This one is for both modes. The logger wants to know how to print it. Otherwise your log would say
`state = 2`, and somebody would have to look up what 2 means. Give the enum an `operator<<` or a
`std::formatter`. One of them is enough for both `LOG_WARN("{}", e)` and `LOG_WARN() << e`; if you
have both, each uses its own.

```cpp
enum class state { idle, busy };

std::ostream& operator<<(std::ostream& os, state s)
{
    return os << (s == state::idle ? "idle" : "busy");
}
```

In async mode this function runs later, on another thread, so it should use nothing but the value it
is given. Its text is cut at 128 characters. If you do want the number, ask for it with a
`static_cast<int>(e)`.

### What about `LOG_WARN() << x`?

This form turns each value into text immediately, in both modes. Only the text is kept, so there is
nothing left to go wrong. The price is that your thread does the formatting.

## Good to know in both modes

- Nothing protects a value *during* the call. If another thread changes the value while
  `LOG_WARN` is reading it, that is a data race. Lock it, or for a `std::atomic` log `value.load()`.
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
- [decisions.md](decisions.md), entries 34 to 43: why it works this way
- [#18]: what is still to be tested

[#2]: https://github.com/ionutneicu/cpplogger/issues/2
[#3]: https://github.com/ionutneicu/cpplogger/issues/3
[#6]: https://github.com/ionutneicu/cpplogger/issues/6
[#8]: https://github.com/ionutneicu/cpplogger/issues/8
[#9]: https://github.com/ionutneicu/cpplogger/issues/9
[#14]: https://github.com/ionutneicu/cpplogger/issues/14
[#18]: https://github.com/ionutneicu/cpplogger/issues/18
[#20]: https://github.com/ionutneicu/cpplogger/issues/20
