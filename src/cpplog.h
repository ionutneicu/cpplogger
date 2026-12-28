#pragma once

#include "cpplog_backend.h"
#include "cpplog_record.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <iostream>
#include <iterator>
#include <mutex>
#include <optional>
#include <ostream>
#include <source_location>
#include <span>
#include <streambuf>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

// The global logger's backend is chosen at compile time. To use your own type,
// define both of these the same way for the whole program, for example
//   -DCPPLOG_BACKEND=my_file -DCPPLOG_BACKEND_HEADER='"my_file.h"'
// The type must be default constructible, and its header must include
// cpplog_backend.h if it needs cpplog's types, not this file.
#ifdef CPPLOG_BACKEND_HEADER
#include CPPLOG_BACKEND_HEADER
#endif

namespace cpplog {

namespace detail {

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

    [[nodiscard]] std::string_view finish() noexcept { return m_text.finish(); }

private:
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

} // namespace detail

// Collects one statement (`log.line(l) << a << b;`) on the stack and hands it
// to the logger when the statement ends. Each statement owns its buffer, so a
// value whose operator<< logs on the same thread cannot mix two lines. Nothing
// is formatted when the level is filtered out.
template <typename Logger>
class [[nodiscard]] log_line {
public:
    log_line(Logger& logger, level severity, std::source_location where)
        : m_logger(logger), m_severity(severity), m_where(where)
    {
        if (m_logger.enabled(m_severity)) {
            m_time = std::chrono::system_clock::now();
            m_stream.emplace();
        }
    }

    log_line(const log_line&) = delete;
    log_line& operator=(const log_line&) = delete;

    ~log_line()
    {
        if (!m_stream)
            return;
        try {
            m_logger.write(log_record{m_severity, m_where, m_stream->finish(), m_time});
        } catch (...) {
            // A destructor must not throw; a failing backend loses this one line.
        }
    }

    template <typename T>
    log_line& operator<<(const T& value)
    {
        if (m_stream)
            m_stream->write(value);
        return *this;
    }

private:
    Logger& m_logger;
    level m_severity;
    std::source_location m_where;
    std::chrono::system_clock::time_point m_time;
    std::optional<detail::message_stream<Logger::traits::max_line_length>> m_stream;
};

namespace detail {

// What a LOG_* macro calls with its arguments. Without a format string it
// starts a `<<` statement; with one it logs the line. The logger, when given,
// was already picked by the macro.
template <typename Logger>
class log_call {
public:
    log_call(Logger& logger, level severity, std::source_location where) noexcept
        : m_logger(logger), m_severity(severity), m_where(where)
    {}

    log_line<Logger> operator()() const { return {m_logger, m_severity, m_where}; }
    log_line<Logger> operator()(Logger&) const { return {m_logger, m_severity, m_where}; }

    template <typename... Args>
    void operator()(std::format_string<decoded_t<Args>&...> format, const Args&... args) const noexcept
    {
        m_logger.log(m_severity, m_where, format, args...);
    }

    template <typename... Args>
    void operator()(Logger&, std::format_string<decoded_t<Args>&...> format, const Args&... args) const noexcept
    {
        m_logger.log(m_severity, m_where, format, args...);
    }

private:
    Logger& m_logger;
    level m_severity;
    std::source_location m_where;
};

} // namespace detail

// A logger composed with its backend by value (production) or by lvalue
// reference (tests bind a Fake or a StrictMock without copying it), chosen
// through CTAD. Calls into the backend are serialized by an internal mutex.
template <typename B>
    requires Backend<std::remove_reference_t<B>>
class logger {
public:
    using backend_type = std::remove_reference_t<B>;
    using traits = effective_traits<B>;

    static_assert(traits::valid, "cpplog: an option of this backend has the wrong type, is not static constexpr, or is "
                                 "out of range; see cpplog::backend_traits for the expected types");
    static_assert(!traits::valid || !traits::async,
                  "cpplog: async = true needs the consumer thread, which is not implemented yet (issue #3)");

    template <typename T>
        requires std::constructible_from<B, T>
    explicit logger(T&& backend, level threshold = level::verbose,
                    std::source_location where = std::source_location::current())
        : m_backend(std::forward<T>(backend)), m_threshold(threshold), m_created_at(where)
    {}

    logger(const logger&) = delete;
    logger& operator=(const logger&) = delete;

    ~logger()
    {
        try {
            if (m_unflushed > 0)
                flush();
        } catch (...) {
            // A destructor must not throw.
        }
    }

    void set_level(level threshold) noexcept { m_threshold.store(threshold, std::memory_order_relaxed); }
    [[nodiscard]] level get_level() const noexcept { return m_threshold.load(std::memory_order_relaxed); }

    // False for levels below the min_level option, whatever set_level() says.
    [[nodiscard]] static constexpr bool compiled_in(level severity) noexcept { return severity >= traits::min_level; }
    [[nodiscard]] bool enabled(level severity) const noexcept
    {
        return compiled_in(severity) && severity >= get_level();
    }

    [[nodiscard]] log_line<logger> line(level severity, std::source_location where = std::source_location::current())
    {
        return {*this, severity, where};
    }

    // Used by the LOG_* macros: `log.at(level)("x = {}", x)`.
    [[nodiscard]] detail::log_call<logger> at(level severity,
                                              std::source_location where = std::source_location::current()) noexcept
    {
        return {*this, severity, where};
    }

    // Logs one line from a format string, which is checked at compile time.
    // Allocates nothing itself and never throws: a failing backend loses the
    // line.
    template <typename... Args>
    void log(level severity, std::source_location where, std::format_string<detail::decoded_t<Args>&...> format,
             const Args&... args) noexcept
    {
        static_assert(detail::min_payload_size<Args...> <= payload_capacity,
                      "cpplog: these arguments do not fit in one record; raise max_line_length");
        if (!enabled(severity))
            return;
        std::array<std::byte, payload_capacity> payload;
        const std::string_view text = format.get();
        detail::record_header header{.format_arguments = &detail::format_payload<Args...>,
                                     .format = text.data(),
                                     .where = where,
                                     .time = std::chrono::system_clock::now(),
                                     .format_size = static_cast<std::uint32_t>(text.size()),
                                     .payload_size = 0,
                                     .severity = severity,
                                     .cut = false};
        const encoded result = detail::encode_payload(payload, args...);
        header.payload_size = static_cast<std::uint32_t>(result.size);
        header.cut = result.cut;
        try {
            write(header, std::span<const std::byte>{payload}.first(result.size));
        } catch (...) {
            // Logging must not break the caller.
        }
    }

    void write(const log_record& record)
    {
        std::lock_guard lock{m_mutex};
        if constexpr (traits::log_config) {
            if (!m_config_logged && enabled(level::verbose)) {
                m_config_logged = true;
                std::array<char, traits::max_line_length> buffer;
                detail::text_buffer text{buffer};
                format_config(detail::text_buffer::iterator{text});
                deliver(log_record{level::verbose, m_created_at, text.finish(), record.time});
            }
        }
        deliver(record);
    }

    void flush()
    {
        std::lock_guard lock{m_mutex};
        flush_backend();
    }

    // Runs `fn(backend)` under the same lock the writers take.
    template <typename F>
    decltype(auto) with_backend(F&& fn)
    {
        std::lock_guard lock{m_mutex};
        return std::forward<F>(fn)(m_backend);
    }

    // The options in effect. A misspelled option (`batch_sise`) cannot be
    // detected, but it shows here with its default value.
    [[nodiscard]] static std::string describe_config()
    {
        std::string text;
        format_config(std::back_inserter(text));
        return text;
    }

private:
    // Without a consumer thread a record never leaves the caller's stack, so
    // it can hold as much as the longest line.
    static constexpr std::size_t payload_capacity = traits::max_line_length;

    template <typename Out>
    static void format_config(Out out)
    {
        std::format_to(out,
                       "cpplog config: async={} format_on_consumer={} batch_size={} flush_interval={}us "
                       "queue_capacity={} max_producers={} record_size={} max_line_length={} on_full={} min_level={}",
                       traits::async, traits::format_on_consumer, traits::batch_size,
                       std::chrono::duration_cast<std::chrono::microseconds>(traits::flush_interval).count(),
                       traits::queue_capacity, traits::max_producers, traits::record_size, traits::max_line_length,
                       to_string(traits::on_full), to_string(traits::min_level));
    }

    void write(const detail::record_header& header, std::span<const std::byte> payload)
    {
        std::array<char, traits::max_line_length> buffer;
        detail::text_buffer message{buffer};
        detail::format_message(header, payload, message);
        write(log_record{header.severity, header.where, message.finish(), header.time});
    }

    void deliver(const log_record& record)
    {
        if constexpr (BatchBackend<backend_type> || LineBackend<backend_type>) {
            std::array<char, traits::max_line_length> buffer;
            const std::string_view text = detail::format_line(buffer, record);
            if constexpr (BatchBackend<backend_type>)
                m_backend.write(std::span<const std::string_view>{&text, 1});
            else
                m_backend.write(text);
        } else {
            m_backend.write(record);
        }
        if constexpr (HasFlush<backend_type>) {
            if (++m_unflushed >= traits::batch_size)
                flush_backend();
        }
    }

    void flush_backend()
    {
        m_unflushed = 0;
        if constexpr (HasFlush<backend_type>)
            m_backend.flush();
    }

    B m_backend;
    std::atomic<level> m_threshold;
    std::source_location m_created_at;
    std::mutex m_mutex;
    std::size_t m_unflushed = 0;
    bool m_config_logged = false;
};

// Rvalues deduce a value type; lvalues deduce a reference.
template <typename T>
logger(T&&) -> logger<T>;
template <typename T>
logger(T&&, level) -> logger<T>;

// Prints formatted lines to std::cout, flushed per line so that output
// survives a crash right after it.
inline void write_to_stdout(std::string_view line)
{
    std::cout << line << std::flush;
}

// The quick API's backend: a callback chosen at runtime, so it is type-erased
// here on purpose. The callback takes one formatted line, a batch of them, or
// a log_record.
class callback_backend {
public:
    using line_callback = std::function<void(std::string_view)>;
    using batch_callback = std::function<void(std::span<const std::string_view>)>;
    using record_callback = std::function<void(const log_record&)>;

    // Nothing to report: users cannot set this type's options.
    static constexpr bool log_config = false;

    callback_backend() = default;

    template <typename F>
        requires(!std::same_as<std::remove_cvref_t<F>, callback_backend>) &&
                (std::constructible_from<batch_callback, F> || std::constructible_from<line_callback, F> ||
                 std::constructible_from<record_callback, F>)
    explicit callback_backend(F&& callback)
    {
        if constexpr (std::constructible_from<batch_callback, F>)
            set<batch_callback>(std::forward<F>(callback));
        else if constexpr (std::constructible_from<line_callback, F>)
            set<line_callback>(std::forward<F>(callback));
        else
            set<record_callback>(std::forward<F>(callback));
    }

    void write(const log_record& record) const
    {
        if (const auto* on_record = std::get_if<record_callback>(&m_callback)) {
            (*on_record)(record);
            return;
        }
        std::array<char, backend_traits<callback_backend>::max_line_length> buffer;
        const std::string_view text = detail::format_line(buffer, record);
        if (const auto* on_batch = std::get_if<batch_callback>(&m_callback))
            (*on_batch)(std::span<const std::string_view>{&text, 1});
        else
            std::get<line_callback>(m_callback)(text);
    }

private:
    // An empty callback keeps the default, write_to_stdout.
    template <typename Callback, typename F>
    void set(F&& callback)
    {
        if (Callback wrapped{std::forward<F>(callback)})
            m_callback = std::move(wrapped);
    }

    std::variant<line_callback, batch_callback, record_callback> m_callback{line_callback{&write_to_stdout}};
};

#ifdef CPPLOG_BACKEND
using global_backend = CPPLOG_BACKEND;
#else
using global_backend = callback_backend;
#endif
using global_logger_type = logger<global_backend>;

// The process-wide logger behind LOG_WARN() and ::logger. Constructed on first
// use, so logging from another translation unit's static initializers is safe.
// Default visibility keeps it one object across shared libraries that are
// built with -fvisibility=hidden (each Windows DLL still has its own).
#if defined(__GNUC__)
[[gnu::visibility("default")]]
#endif
inline global_logger_type& global_logger()
{
    static global_logger_type instance{global_backend{}};
    return instance;
}

inline void set_level(level threshold) noexcept { global_logger().set_level(threshold); }
[[nodiscard]] inline level get_level() noexcept { return global_logger().get_level(); }

#ifndef CPPLOG_BACKEND
// Replaces the global logger's callback; `{}` or nullptr restores the default.
// Safe to call while other threads are logging. Not available with
// CPPLOG_BACKEND, where the backend is fixed at compile time.
inline void set_backend(callback_backend::record_callback callback)
{
    callback_backend next{std::move(callback)};
    global_logger().with_backend([&](callback_backend& backend) { std::swap(backend, next); });
}

template <typename F>
    requires std::constructible_from<callback_backend, F>
void set_backend(F&& callback)
{
    callback_backend next{std::forward<F>(callback)};
    global_logger().with_backend([&](callback_backend& backend) { std::swap(backend, next); });
}
#endif

namespace detail {

// Picks the logger from a macro's first argument: LOG_WARN() and
// LOG_WARN("...") use the global logger, LOG_WARN(log) and LOG_WARN(log, "...")
// use `log`.
inline global_logger_type& select_logger() { return global_logger(); }
template <std::size_t N>
global_logger_type& select_logger(const char (&)[N])
{
    return global_logger();
}
template <typename B>
logger<B>& select_logger(logger<B>& chosen)
{
    return chosen;
}

} // namespace detail

} // namespace cpplog

// Process-wide facade from before the LOG_* macros: logger::warn() << x;
// Unlike the macros it evaluates the arguments of filtered-out lines.
struct logger {
    using level = cpplog::level;
    using global_logger = cpplog::global_logger_type;
    using line_type = cpplog::log_line<global_logger>;

    static constexpr level VERBOSE_LEVEL = level::verbose;
    static constexpr level DEBUG_LEVEL = level::debug;
    static constexpr level WARN_LEVEL = level::warn;
    static constexpr level ERROR_LEVEL = level::error;

    [[nodiscard]] static line_type verbose(std::source_location where = std::source_location::current())
    {
        return {cpplog::global_logger(), level::verbose, where};
    }

    [[nodiscard]] static line_type debug(std::source_location where = std::source_location::current())
    {
        return {cpplog::global_logger(), level::debug, where};
    }

    [[nodiscard]] static line_type warn(std::source_location where = std::source_location::current())
    {
        return {cpplog::global_logger(), level::warn, where};
    }

    [[nodiscard]] static line_type error(std::source_location where = std::source_location::current())
    {
        return {cpplog::global_logger(), level::error, where};
    }

    static void set_level(level threshold) noexcept { cpplog::set_level(threshold); }
    [[nodiscard]] static level get_level() noexcept { return cpplog::get_level(); }

#ifndef CPPLOG_BACKEND
    using backend_t = cpplog::callback_backend::record_callback;

    // An empty backend restores default_backend.
    static void set_backend(backend_t backend) { cpplog::set_backend(std::move(backend)); }

    // Writes "TIME [LEVEL][file(line)]: message" to std::cout.
    static void default_backend(const cpplog::log_record& record) { cpplog::callback_backend{}.write(record); }
#endif
};

// CPPLOG_WARN("x = {}", x);        global logger, std::format syntax
// CPPLOG_WARN(log, "x = {}", x);   another logger
// CPPLOG_WARN() << "x = " << x;    CPPLOG_WARN(log) << "x = " << x;
//
// The arguments of a filtered-out line are not evaluated, and levels below the
// backend's min_level generate no code. The switch keeps a macro used as the
// body of an unbraced if/else from capturing the else. EXPAND is for MSVC's
// traditional preprocessor, which passes __VA_ARGS__ on as one argument.
#define CPPLOG_DETAIL_EXPAND(x) x
#define CPPLOG_DETAIL_FIRST_OF(first, ...) first
#define CPPLOG_DETAIL_SELECT(...) \
    ::cpplog::detail::select_logger(CPPLOG_DETAIL_EXPAND(CPPLOG_DETAIL_FIRST_OF(__VA_ARGS__, 0)))
#define CPPLOG_DETAIL_LOG(severity, ...)                                                                          \
    switch (0)                                                                                                    \
    case 0:                                                                                                       \
    default:                                                                                                      \
        if constexpr (!std::remove_reference_t<decltype(CPPLOG_DETAIL_SELECT(__VA_ARGS__))>::compiled_in(severity)) { \
        } else if (auto& cpplog_detail_logger = CPPLOG_DETAIL_SELECT(__VA_ARGS__);                                \
                   !cpplog_detail_logger.enabled(severity)) {                                                     \
        } else                                                                                                    \
            cpplog_detail_logger.at(severity)(__VA_ARGS__)

#define CPPLOG_VERBOSE(...) CPPLOG_DETAIL_LOG(::cpplog::level::verbose, __VA_ARGS__)
#define CPPLOG_DEBUG(...) CPPLOG_DETAIL_LOG(::cpplog::level::debug, __VA_ARGS__)
#define CPPLOG_WARN(...) CPPLOG_DETAIL_LOG(::cpplog::level::warn, __VA_ARGS__)
#define CPPLOG_ERROR(...) CPPLOG_DETAIL_LOG(::cpplog::level::error, __VA_ARGS__)

// Short names. <syslog.h> also defines LOG_DEBUG: define CPPLOG_NO_SHORT_MACROS
// in files that include both, and use the CPPLOG_* names there.
#ifndef CPPLOG_NO_SHORT_MACROS
#define LOG_VERBOSE(...) CPPLOG_VERBOSE(__VA_ARGS__)
#define LOG_DEBUG(...) CPPLOG_DEBUG(__VA_ARGS__)
#define LOG_WARN(...) CPPLOG_WARN(__VA_ARGS__)
#define LOG_ERROR(...) CPPLOG_ERROR(__VA_ARGS__)
#endif
