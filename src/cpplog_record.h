#pragma once

// How the arguments of LOG_WARN("x = {}", x) travel from the caller to the
// code that formats them: encoded into a fixed-size record, without heap
// allocation, and decoded from it. Specialize cpplog::codec for your types.
// What is copied and when: docs/argument-lifetime.md.

#include "cpplog_backend.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <ostream>
#include <source_location>
#include <span>
#include <streambuf>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace cpplog {

// What a codec's encode() did.
struct encoded {
    std::size_t size; // bytes written
    bool cut = false; // the value did not fit whole; the line is marked "..."
};

// How a value is copied into a record. Numbers, bool, char, void pointers,
// strings, and enums with an operator<< or a std::formatter, need no codec. Any
// other type, every struct included, does not compile without one, because
// copying its bytes would not copy what its members point to. For such a type
// specialize it:
//
//   template <> struct cpplog::codec<my_type> {
//       static constexpr std::size_t min_size = 8;   // room encode() always gets
//       static cpplog::encoded encode(const my_type&, std::span<std::byte> room) noexcept;
//       static printable decode(std::span<const std::byte> bytes);
//   };
//
// decode() gets the bytes encode() wrote, possibly on another thread and after
// the original value is gone. It returns any type std::format can print, and
// the format string is checked against that type.
template <typename T>
struct codec;

namespace detail {

template <typename T>
concept Formattable = std::is_default_constructible_v<std::formatter<std::remove_cvref_t<T>, char>>;

// Character arrays and pointers are C strings, as in std::format.
template <typename T>
concept StringLike = std::convertible_to<const T&, std::string_view> || std::same_as<std::decay_t<T>, char*> ||
                     std::same_as<std::decay_t<T>, const char*>;

template <typename T>
concept HasCodec = requires(const T& value, std::span<std::byte> room, std::span<const std::byte> bytes) {
    requires(codec<T>::min_size >= 0);
    { codec<T>::encode(value, room) } noexcept -> std::same_as<encoded>;
    { codec<T>::decode(bytes) } -> Formattable;
};

// Values that refer to nothing else, so a copy of their bytes is a snapshot.
// Other pointers are left out: a formatter for them would read the target late.
template <typename T>
concept PlainValue = std::is_arithmetic_v<T> || std::is_null_pointer_v<T> || std::same_as<T, void*> ||
                     std::same_as<T, const void*>;

// Stands in for a std::ostream, but only for functions that take one by
// reference: the members that print an int are not found.
struct ostream_stand_in {
    operator std::ostream&() const;
};

// An enum with its own operator<<. An unscoped enum converts to int, so for it
// `stream << value` compiles without one and would print a bare number.
template <typename T>
concept StreamedEnum =
    std::is_enum_v<T> &&
    ((!std::is_convertible_v<T, std::underlying_type_t<T>> &&
      requires(std::ostream& stream, const T& value) { { stream << value } -> std::convertible_to<std::ostream&>; }) ||
     requires(const ostream_stand_in& stream, const T& value) { { stream << value } -> std::convertible_to<std::ostream&>; });

// An enum the program says how to print, with an operator<< or a
// std::formatter. Either one serves both format strings and `<<`; with both,
// each uses its own.
template <typename T>
concept PrintableEnum = StreamedEnum<T> || (std::is_enum_v<T> && Formattable<T>);

template <typename T>
concept CopiedAsBytes = !HasCodec<T> && (PlainValue<T> || std::is_enum_v<T>) && Formattable<T>;

using length_prefix = std::uint32_t;

template <typename T>
std::string_view view_of(const T& text) noexcept
{
    if constexpr (std::is_array_v<T>)
        return {text, static_cast<std::size_t>(std::find(std::begin(text), std::end(text), '\0') - std::begin(text))};
    else if constexpr (std::is_pointer_v<T>)
        return text ? std::string_view{text} : std::string_view{"(null)"};
    else
        return text;
}

// One argument of (decayed) type T in the payload: how much room it needs at
// least, how to write it and how to read it back.
template <typename T>
struct argument {
    static_assert(!std::is_enum_v<T>,
                  "cpplog: logging an enum needs an operator<<(std::ostream&, E) or a std::formatter for it");
    static_assert(std::is_enum_v<T> || HasCodec<T> || StringLike<T> || CopiedAsBytes<T>,
                  "cpplog: this type cannot be logged with a format string. It must be a number, bool, char, void "
                  "pointer, string, or printable enum, or have a cpplog::codec specialization with a noexcept "
                  "encode()");
    static constexpr std::size_t min_size = 0;
    static encoded write(const T&, std::span<std::byte>) noexcept { return {0}; }
    static int read(std::span<const std::byte>&) { return 0; }
};

template <CopiedAsBytes T>
struct argument<T> {
    static constexpr std::size_t min_size = sizeof(T);

    static encoded write(const T& value, std::span<std::byte> room) noexcept
    {
        std::memcpy(room.data(), std::addressof(value), sizeof(T));
        return {sizeof(T)};
    }

    static T read(std::span<const std::byte>& bytes) noexcept
    {
        std::array<std::byte, sizeof(T)> raw;
        std::memcpy(raw.data(), bytes.data(), sizeof(T));
        bytes = bytes.subspan(sizeof(T));
        return std::bit_cast<T>(raw);
    }
};

inline void write_length(std::span<std::byte> room, std::size_t length) noexcept
{
    const auto prefix = static_cast<length_prefix>(length);
    std::memcpy(room.data(), &prefix, sizeof(prefix));
}

inline std::span<const std::byte> read_prefixed(std::span<const std::byte>& bytes) noexcept
{
    length_prefix length = 0;
    std::memcpy(&length, bytes.data(), sizeof(length));
    const auto content = bytes.subspan(sizeof(length), length);
    bytes = bytes.subspan(sizeof(length) + length);
    return content;
}

template <typename T>
    requires(StringLike<T> && !HasCodec<T>)
struct argument<T> {
    static constexpr std::size_t min_size = sizeof(length_prefix);

    static encoded write(const T& value, std::span<std::byte> room) noexcept
    {
        const std::string_view text = view_of(value);
        const std::size_t length = std::min(text.size(), room.size() - sizeof(length_prefix));
        write_length(room, length);
        if (length > 0)
            std::memcpy(room.data() + sizeof(length_prefix), text.data(), length);
        return {sizeof(length_prefix) + length, length < text.size()};
    }

    static std::string_view read(std::span<const std::byte>& bytes) noexcept
    {
        const auto content = read_prefixed(bytes);
        return {reinterpret_cast<const char*>(content.data()), content.size()};
    }
};

template <HasCodec T>
struct argument<T> {
    static constexpr std::size_t min_size = sizeof(length_prefix) + codec<T>::min_size;

    static encoded write(const T& value, std::span<std::byte> room) noexcept
    {
        const auto content = room.subspan(sizeof(length_prefix));
        const encoded result = codec<T>::encode(value, content);
        const std::size_t length = std::min(result.size, content.size());
        write_length(room, length);
        return {sizeof(length_prefix) + length, result.cut || length < result.size};
    }

    static auto read(std::span<const std::byte>& bytes) { return codec<T>::decode(read_prefixed(bytes)); }
};

// Keeps arrays as arrays: a char buffer need not end in '\0'.
template <typename T>
using argument_of = argument<std::remove_cvref_t<T>>;
template <typename T>
using decoded_t = std::remove_cvref_t<decltype(argument_of<T>::read(std::declval<std::span<const std::byte>&>()))>;

// Text of limited length. What does not fit is dropped and, in the end, the
// last characters become "...".
class text_buffer {
public:
    explicit text_buffer(std::span<char> storage) noexcept : m_storage(storage) {}

    void put(char c) noexcept
    {
        if (m_size < m_storage.size())
            m_storage[m_size++] = c;
        else
            m_cut = true;
    }

    void append(std::string_view text) noexcept
    {
        const std::size_t fits = std::min(text.size(), m_storage.size() - m_size);
        std::copy_n(text.data(), fits, m_storage.data() + m_size);
        m_size += fits;
        m_cut = m_cut || fits < text.size();
    }

    void clear() noexcept
    {
        m_size = 0;
        m_cut = false;
    }

    void mark_cut() noexcept { m_cut = true; }

    // The text, ending in "..." if something is missing.
    [[nodiscard]] std::string_view finish() noexcept
    {
        constexpr std::string_view mark = "...";
        if (m_cut) {
            m_size = std::min(m_size, m_storage.size() - mark.size());
            std::ranges::copy(mark, m_storage.data() + m_size);
            m_size += mark.size();
            m_cut = false;
        }
        return {m_storage.data(), m_size};
    }

    // For std::vformat_to.
    class iterator {
    public:
        using difference_type = std::ptrdiff_t;
        iterator() = default;
        explicit iterator(text_buffer& target) noexcept : m_target(&target) {}
        iterator& operator*() noexcept { return *this; }
        iterator& operator++() noexcept { return *this; }
        iterator operator++(int) noexcept { return *this; }
        iterator& operator=(char c) noexcept
        {
            m_target->put(c);
            return *this;
        }

    private:
        text_buffer* m_target = nullptr;
    };

private:
    std::span<char> m_storage;
    std::size_t m_size = 0;
    bool m_cut = false;
};

// The text of a `log << a << b` statement, built without heap allocation.
// Strings, characters and integers are appended directly. The first value of
// any other type (or a manipulator, such as std::hex) creates a std::ostream
// over the same buffer, which then handles the rest.
template <std::size_t Capacity>
class message_stream : private std::streambuf {
public:
    message_stream() = default;
    message_stream(const message_stream&) = delete;
    message_stream& operator=(const message_stream&) = delete;

    template <typename T>
    void write(const T& value)
    {
        static_assert(!std::is_enum_v<T> || PrintableEnum<T>,
                      "cpplog: logging an enum needs an operator<<(std::ostream&, E) or a std::formatter for it");
        if constexpr (std::is_enum_v<T> && !StreamedEnum<T> && PrintableEnum<T>) {
            std::format_to(text_buffer::iterator{m_text}, "{}", value);
        } else {
            append_or_stream(value);
        }
    }

    [[nodiscard]] std::string_view finish() noexcept { return m_text.finish(); }

private:
    template <typename T>
    void append_or_stream(const T& value)
    {
        if (!m_stream) {
            if constexpr (StringLike<T>) {
                m_text.append(view_of(value));
                return;
            } else if constexpr (std::same_as<T, char>) {
                m_text.put(value);
                return;
            } else if constexpr (plain_integer<T>) {
                std::array<char, 24> digits;
                const auto end = std::to_chars(digits.data(), digits.data() + digits.size(), value).ptr;
                m_text.append({digits.data(), static_cast<std::size_t>(end - digits.data())});
                return;
            } else {
                m_stream.emplace(static_cast<std::streambuf*>(this));
            }
        }
        *m_stream << value;
    }

    // The integers a stream prints as numbers.
    template <typename T>
    static constexpr bool plain_integer =
        std::same_as<T, short> || std::same_as<T, unsigned short> || std::same_as<T, int> ||
        std::same_as<T, unsigned> || std::same_as<T, long> || std::same_as<T, unsigned long> ||
        std::same_as<T, long long> || std::same_as<T, unsigned long long>;

    int_type overflow(int_type c) override
    {
        if (!traits_type::eq_int_type(c, traits_type::eof()))
            m_text.put(traits_type::to_char_type(c));
        return traits_type::not_eof(c);
    }

    // Always reports success: a cut line is marked, it is not a stream error.
    std::streamsize xsputn(const char* text, std::streamsize size) override
    {
        m_text.append({text, static_cast<std::size_t>(size)});
        return size;
    }

    std::array<char, Capacity> m_storage;
    text_buffer m_text{m_storage};
    std::optional<std::ostream> m_stream;
};

// An enum without a std::formatter, as the formatting side sees it: its
// operator<< writes the text, which takes the format options of a string, such
// as {:>8}.
template <StreamedEnum E>
struct printed_enum {
    E value;
    static constexpr std::size_t max_size = 128;
};

template <StreamedEnum E>
    requires(!HasCodec<E> && !Formattable<E>)
struct argument<E> {
    static constexpr std::size_t min_size = sizeof(E);

    static encoded write(const E& value, std::span<std::byte> room) noexcept
    {
        std::memcpy(room.data(), &value, sizeof(E));
        return {sizeof(E)};
    }

    static printed_enum<E> read(std::span<const std::byte>& bytes) noexcept
    {
        printed_enum<E> result{};
        std::memcpy(&result.value, bytes.data(), sizeof(E));
        bytes = bytes.subspan(sizeof(E));
        return result;
    }
};

} // namespace detail
} // namespace cpplog

template <typename E>
struct std::formatter<cpplog::detail::printed_enum<E>> : std::formatter<std::string_view> {
    auto format(const cpplog::detail::printed_enum<E>& printed, std::format_context& context) const
    {
        cpplog::detail::message_stream<cpplog::detail::printed_enum<E>::max_size> text;
        text.write(printed.value);
        return std::formatter<std::string_view>::format(text.finish(), context);
    }
};

namespace cpplog {
namespace detail {

using format_function = void (*)(std::string_view format, std::span<const std::byte> payload, text_buffer& out);

// Reads the arguments back and formats them. The caller stores a pointer to
// the instance for its argument types in the record, so the formatting side
// needs no other knowledge of them.
template <typename... Args>
void format_payload(std::string_view format, [[maybe_unused]] std::span<const std::byte> payload, text_buffer& out)
{
    // Braces: the arguments are read in order.
    std::tuple<decoded_t<Args>...> values{argument_of<Args>::read(payload)...};
    std::apply([&](auto&... value) { std::vformat_to(text_buffer::iterator{out}, format, std::make_format_args(value...)); },
               values);
}

// One LOG call before formatting: static text by pointer, arguments by value.
// Trivially copyable, so it can be moved between threads as bytes.
struct record_header {
    format_function format_arguments;
    const char* format; // static storage: std::format_string only accepts constants
    std::source_location where;
    std::chrono::system_clock::time_point time;
    std::uint32_t format_size;
    std::uint32_t payload_size;
    level severity;
    bool cut;
};
static_assert(std::is_trivially_copyable_v<record_header>);

template <typename... Args>
inline constexpr std::size_t min_payload_size = (std::size_t{0} + ... + argument_of<Args>::min_size);

// Encodes the arguments into `room`, which must hold min_payload_size bytes.
// Strings are cut to what is left after every other argument's minimum.
template <typename... Args>
encoded encode_payload(std::span<std::byte> room, const Args&... args) noexcept
{
    [[maybe_unused]] std::size_t reserved = min_payload_size<Args...>;
    std::size_t used = 0;
    bool cut = false;
    [[maybe_unused]] const auto encode_one = [&]<typename T>(const T& value) {
        reserved -= argument_of<T>::min_size;
        const encoded result = argument_of<T>::write(value, room.subspan(used, room.size() - used - reserved));
        used += result.size;
        cut = cut || result.cut;
    };
    (encode_one(args), ...);
    return {used, cut};
}

// Formats a record's message into `out`. A formatter that throws loses the
// arguments, not the line.
inline void format_message(const record_header& header, std::span<const std::byte> payload, text_buffer& out)
{
    const std::string_view format{header.format, header.format_size};
    try {
        header.format_arguments(format, payload, out);
    } catch (...) {
        out.clear();
        out.append("[cpplog: formatting failed] ");
        out.append(format);
    }
    if (header.cut)
        out.mark_cut();
}

inline constexpr std::size_t timestamp_size = 27;

// "2026-12-25T21:56:59.123456Z". By hand, because formatting a time_point with
// std::format allocates.
inline std::array<char, timestamp_size> format_timestamp(std::chrono::system_clock::time_point time) noexcept
{
    const auto day = std::chrono::floor<std::chrono::days>(time);
    const std::chrono::year_month_day date{day};
    const std::chrono::hh_mm_ss clock{std::chrono::floor<std::chrono::microseconds>(time - day)};

    std::array<char, timestamp_size> text;
    std::ranges::copy(std::string_view{"0000-00-00T00:00:00.000000Z"}, text.begin());
    const auto put = [&text](std::size_t last, std::size_t digits, std::int64_t value) {
        for (; digits > 0; --digits, value /= 10)
            text[last--] = static_cast<char>('0' + value % 10);
    };
    put(3, 4, std::clamp(static_cast<int>(date.year()), 0, 9999));
    put(6, 2, static_cast<unsigned>(date.month()));
    put(9, 2, static_cast<unsigned>(date.day()));
    put(12, 2, clock.hours().count());
    put(15, 2, clock.minutes().count());
    put(18, 2, clock.seconds().count());
    put(25, 6, clock.subseconds().count());
    return text;
}

// Writes "TIME [LEVEL][file(line)]: message\n" into `buffer` and returns the
// part used. A line that does not fit is cut and ends in "...\n".
inline std::string_view format_line(std::span<char> buffer, const log_record& record)
{
    text_buffer line{buffer.first(buffer.size() - 1)};
    const auto time = format_timestamp(record.time);
    line.append({time.data(), time.size()});
    line.append(" [");
    line.append(to_string(record.severity));
    line.append("][");
    line.append(record.where.file_name());
    line.put('(');
    std::array<char, 10> digits;
    const auto end = std::to_chars(digits.data(), digits.data() + digits.size(), record.where.line()).ptr;
    line.append({digits.data(), static_cast<std::size_t>(end - digits.data())});
    line.append(")]: ");
    line.append(record.message);
    const std::string_view text = line.finish();
    buffer[text.size()] = '\n';
    return {buffer.data(), text.size() + 1};
}

} // namespace detail

} // namespace cpplog
