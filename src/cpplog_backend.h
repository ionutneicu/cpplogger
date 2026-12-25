#pragma once

// What a backend is and how it is configured. Include this header (not
// cpplog.h) from a header that defines the global logger's backend, see
// CPPLOG_BACKEND in cpplog.h.

#include "cpplog_requirements.h"

#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <source_location>
#include <span>
#include <string_view>
#include <type_traits>

namespace cpplog {

enum class level : std::uint8_t { verbose, debug, warn, error };

[[nodiscard]] constexpr std::string_view to_string(level severity) noexcept
{
    switch (severity) {
    case level::verbose: return "VERBOSE";
    case level::debug:   return "DEBUG";
    case level::warn:    return "WARN";
    case level::error:   return "ERROR";
    }
    return "UNKNOWN";
}

// What happens to a record when the queue to the consumer thread is full.
enum class full_policy : std::uint8_t { drop, block };

[[nodiscard]] constexpr std::string_view to_string(full_policy policy) noexcept
{
    switch (policy) {
    case full_policy::drop:  return "drop";
    case full_policy::block: return "block";
    }
    return "unknown";
}

// One log line before formatting. The views are valid only for the duration
// of the backend call: copy them if the backend keeps the record.
struct log_record {
    level severity;
    std::source_location where;
    std::string_view message;
    std::chrono::system_clock::time_point time{}; // when the LOG call was made
};

// The three shapes of write(). Formatted lines end in '\n' and, like records,
// are valid only during the call.
template <typename B>
concept BatchBackend = requires(B& b, std::span<const std::string_view> lines) { b.write(lines); };
template <typename B>
concept LineBackend = requires(B& b, std::string_view line) { b.write(line); };
template <typename B>
concept RecordBackend = requires(B& b, const log_record& record) { b.write(record); };

// Any type with one of them. A type with several gets the first that fits, in
// the order above.
template <typename B>
concept Backend = BatchBackend<B> || LineBackend<B> || RecordBackend<B>;

// Optional hook, called after every `batch_size` lines, from logger::flush()
// and when the logger is destroyed with lines pending.
template <typename B>
concept HasFlush = requires(B& b) { b.flush(); };

template <typename B>
struct backend_traits;

namespace detail {

template <typename T>
inline constexpr bool is_flag = std::same_as<T, bool>;
template <typename T>
inline constexpr bool is_size = std::integral<T> && !std::same_as<T, bool>;
template <typename T>
inline constexpr bool is_interval = std::convertible_to<T, std::chrono::nanoseconds>;
template <typename T>
inline constexpr bool is_policy = std::same_as<T, full_policy>;
template <typename T>
inline constexpr bool is_level = std::same_as<T, level>;

// Defines one option: whether T declares it, whether that declaration is
// usable, and its value looked up in several types, first match wins.
// C++20 cannot loop over member names, hence the macro.
#define CPPLOG_DETAIL_OPTION(name, type, fallback, type_check, value_check)                        \
    struct name##_option {                                                                         \
        template <typename T>                                                                      \
        static consteval bool usable()                                                             \
        {                                                                                          \
            if constexpr (!requires { T::name; })                                                  \
                return true;                                                                       \
            else if constexpr (!type_check<std::remove_cvref_t<decltype(T::name)>>)                \
                return false;                                                                      \
            else if constexpr (!requires {                                                         \
                                   typename std::bool_constant<(static_cast<void>(T::name), true)>; \
                               })                                                                  \
                return false; /* not a compile-time constant */                                    \
            else {                                                                                 \
                [[maybe_unused]] constexpr auto value = T::name;                                   \
                return value_check;                                                                \
            }                                                                                      \
        }                                                                                          \
        template <typename T, typename... Rest>                                                    \
        static consteval type get()                                                                \
        {                                                                                          \
            if constexpr (requires { T::name; } && usable<T>())                                    \
                return static_cast<type>(T::name);                                                 \
            else if constexpr (sizeof...(Rest) > 0)                                                \
                return get<Rest...>();                                                             \
            else                                                                                   \
                return fallback;                                                                   \
        }                                                                                          \
    };

CPPLOG_DETAIL_OPTION(async, bool, false, is_flag, true)
CPPLOG_DETAIL_OPTION(format_on_consumer, bool, true, is_flag, true)
CPPLOG_DETAIL_OPTION(batch_size, std::size_t, 1, is_size, value > 0)
CPPLOG_DETAIL_OPTION(flush_interval, std::chrono::nanoseconds, std::chrono::milliseconds{50}, is_interval,
                     value > value.zero())
CPPLOG_DETAIL_OPTION(queue_capacity, std::size_t, 64 * 1024, is_size, value > 0)
CPPLOG_DETAIL_OPTION(max_producers, std::size_t, 16, is_size, value > 0)
CPPLOG_DETAIL_OPTION(record_size, std::size_t, 256, is_size, value > 0)
CPPLOG_DETAIL_OPTION(max_line_length, std::size_t, 1024, is_size, value >= 64)
CPPLOG_DETAIL_OPTION(on_full, full_policy, full_policy::drop, is_policy, true)
CPPLOG_DETAIL_OPTION(min_level, level, level::verbose, is_level, true)
CPPLOG_DETAIL_OPTION(log_config, bool, true, is_flag, true)

#undef CPPLOG_DETAIL_OPTION

} // namespace detail

// The options of backend B. By default each is read from a static constexpr
// member of B with the same name, or has the default below when B has none.
//
// Specialize it for a type you cannot change. A specialization may define only
// some options: the rest still come from B or the defaults. To read an option
// use effective_traits, which takes care of that.
template <typename B>
struct backend_traits {
    // Write from a consumer thread instead of the caller's.
    static constexpr bool async = detail::async_option::get<B>();
    // With async: the caller copies raw arguments, the consumer formats them.
    static constexpr bool format_on_consumer = detail::format_on_consumer_option::get<B>();
    // flush() after this many lines...
    static constexpr std::size_t batch_size = detail::batch_size_option::get<B>();
    // ...or, with async, after this long with lines pending.
    static constexpr std::chrono::nanoseconds flush_interval = detail::flush_interval_option::get<B>();
    // With async: bytes in each producer thread's queue, and number of queues.
    static constexpr std::size_t queue_capacity = detail::queue_capacity_option::get<B>();
    static constexpr std::size_t max_producers = detail::max_producers_option::get<B>();
    // With async: bytes for one record. Longer strings in it are cut.
    static constexpr std::size_t record_size = detail::record_size_option::get<B>();
    // Longest formatted line, newline included. Longer ones end in "...".
    static constexpr std::size_t max_line_length = detail::max_line_length_option::get<B>();
    static constexpr full_policy on_full = detail::on_full_option::get<B>();
    // Lower levels are compiled out of the LOG_* macros.
    static constexpr level min_level = detail::min_level_option::get<B>();
    // Write the options in effect as the logger's first (verbose) line.
    static constexpr bool log_config = detail::log_config_option::get<B>();
};

// The options a logger<B> really uses: a backend_traits specialization wins
// over B's own members, which win over the defaults.
template <typename Backend_>
struct effective_traits {
private:
    using B = std::remove_cvref_t<Backend_>;
    using T = backend_traits<B>;

    template <typename Option>
    static consteval bool usable()
    {
        return Option::template usable<B>() && Option::template usable<T>();
    }

public:
    static constexpr bool async = detail::async_option::get<T, B>();
    static constexpr bool format_on_consumer = detail::format_on_consumer_option::get<T, B>();
    static constexpr std::size_t batch_size = detail::batch_size_option::get<T, B>();
    static constexpr std::chrono::nanoseconds flush_interval = detail::flush_interval_option::get<T, B>();
    static constexpr std::size_t queue_capacity = detail::queue_capacity_option::get<T, B>();
    static constexpr std::size_t max_producers = detail::max_producers_option::get<T, B>();
    static constexpr std::size_t record_size = detail::record_size_option::get<T, B>();
    static constexpr std::size_t max_line_length = detail::max_line_length_option::get<T, B>();
    static constexpr full_policy on_full = detail::on_full_option::get<T, B>();
    static constexpr level min_level = detail::min_level_option::get<T, B>();
    static constexpr bool log_config = detail::log_config_option::get<T, B>();

    // False when an option that B or its specialization declares has the
    // wrong type, is not a constant, or is out of range.
    static constexpr bool valid =
        usable<detail::async_option>() && usable<detail::format_on_consumer_option>() &&
        usable<detail::batch_size_option>() && usable<detail::flush_interval_option>() &&
        usable<detail::queue_capacity_option>() && usable<detail::max_producers_option>() &&
        usable<detail::record_size_option>() && usable<detail::max_line_length_option>() &&
        usable<detail::on_full_option>() && usable<detail::min_level_option>() &&
        usable<detail::log_config_option>();
};

} // namespace cpplog
