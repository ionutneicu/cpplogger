#pragma once

#include "cpplog_backend.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <format>
#include <functional>
#include <iostream>
#include <mutex>
#include <optional>
#include <source_location>
#include <span>
#include <sstream>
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

// Writes "[LEVEL][file(line)]: message\n" into `buffer` and returns the part
// used. A line that does not fit is cut and ends in "...\n".
inline std::string_view format_line(std::span<char> buffer, const log_record& record)
{
    constexpr std::string_view cut_mark = "...\n";
    const auto capacity = static_cast<std::ptrdiff_t>(buffer.size());
    const auto result = std::format_to_n(buffer.data(), capacity, "[{}][{}({})]: {}\n", to_string(record.severity),
                                         record.where.file_name(), record.where.line(), record.message);
    if (result.size <= capacity)
        return {buffer.data(), static_cast<std::size_t>(result.size)};
    std::ranges::copy(cut_mark, buffer.data() + (buffer.size() - cut_mark.size()));
    return {buffer.data(), buffer.size()};
}

} // namespace detail

// Collects one statement (`log.line(l) << a << b;`) and hands it to the logger
// when the statement ends. Each statement owns its buffer, so a value whose
// operator<< logs on the same thread cannot mix two lines. Nothing is
// formatted when the level is filtered out.
template <typename Logger>
class [[nodiscard]] log_line {
public:
    log_line(Logger& logger, level severity, std::source_location where)
        : m_logger(logger), m_severity(severity), m_where(where)
    {
        if (m_logger.enabled(m_severity))
            m_stream.emplace();
    }

    log_line(const log_line&) = delete;
    log_line& operator=(const log_line&) = delete;

    ~log_line()
    {
        if (!m_stream)
            return;
        try {
            m_logger.write(log_record{m_severity, m_where, m_stream->view()});
        } catch (...) {
            // A destructor must not throw; a failing backend loses this one line.
        }
    }

    template <typename T>
    log_line& operator<<(const T& value)
    {
        if (m_stream)
            *m_stream << value;
        return *this;
    }

private:
    Logger& m_logger;
    level m_severity;
    std::source_location m_where;
    std::optional<std::ostringstream> m_stream;
};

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

    void write(const log_record& record)
    {
        std::lock_guard lock{m_mutex};
        if constexpr (traits::log_config) {
            if (!m_config_logged && enabled(level::verbose)) {
                m_config_logged = true;
                const std::string config = describe_config();
                deliver(log_record{level::verbose, m_created_at, config});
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
        return std::format("cpplog config: async={} format_on_consumer={} batch_size={} flush_interval={}us "
                           "queue_capacity={} max_producers={} record_size={} max_line_length={} on_full={} min_level={}",
                           traits::async, traits::format_on_consumer, traits::batch_size,
                           std::chrono::duration_cast<std::chrono::microseconds>(traits::flush_interval).count(),
                           traits::queue_capacity, traits::max_producers, traits::record_size, traits::max_line_length,
                           to_string(traits::on_full), to_string(traits::min_level));
    }

private:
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

// LOG_WARN() logs to the global logger, LOG_WARN(log) to `log`.
inline global_logger_type& select_logger() { return global_logger(); }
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

    // Writes "[LEVEL][file(line)]: message" to std::cout.
    static void default_backend(const cpplog::log_record& record) { cpplog::callback_backend{}.write(record); }
#endif
};

// CPPLOG_WARN(log) << a << b;   or, for the global logger,   CPPLOG_WARN() << a;
// The arguments of a filtered-out line are not evaluated, and levels below the
// backend's min_level generate no code. The switch keeps a macro used as the
// body of an unbraced if/else from capturing the else.
#define CPPLOG_DETAIL_LOG(severity, ...)                                                                            \
    switch (0)                                                                                                      \
    case 0:                                                                                                         \
    default:                                                                                                        \
        if constexpr (!std::remove_reference_t<decltype(::cpplog::detail::select_logger(__VA_ARGS__))>::compiled_in( \
                          severity)) {                                                                              \
        } else if (auto& cpplog_detail_logger = ::cpplog::detail::select_logger(__VA_ARGS__);                       \
                   !cpplog_detail_logger.enabled(severity)) {                                                       \
        } else                                                                                                      \
            cpplog_detail_logger.line(severity)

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
