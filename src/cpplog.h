#pragma once

#include "cpplog_requirements.h"

#include <atomic>
#include <concepts>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <source_location>
#include <sstream>
#include <string_view>
#include <type_traits>
#include <utility>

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

// One finished log line. The views are valid only for the duration of the
// sink call: copy them if the sink keeps the record.
struct log_record {
    level severity;
    std::source_location where;
    std::string_view message;
};

template <typename S>
concept Sink = requires(S& sink, const log_record& record) {
    sink.write(record);
};

// Collects one statement (`log << a << b;`) and hands it to the logger when the
// statement ends. Each statement owns its buffer, so a value whose operator<<
// logs on the same thread cannot mix two lines. Nothing is formatted when the
// level is filtered out.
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
            // A destructor must not throw; a failing sink loses this one line.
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

// A logger composed with its sink by value (production) or by lvalue reference
// (tests bind a Fake or a StrictMock without copying it), chosen through CTAD.
// Calls into the sink are serialized by an internal mutex.
template <typename S>
    requires Sink<std::remove_reference_t<S>>
class basic_logger {
public:
    template <typename T>
        requires std::constructible_from<S, T>
    explicit basic_logger(T&& sink, level threshold = level::verbose)
        : m_sink(std::forward<T>(sink)), m_threshold(threshold)
    {}

    basic_logger(const basic_logger&) = delete;
    basic_logger& operator=(const basic_logger&) = delete;

    void set_level(level threshold) noexcept { m_threshold.store(threshold, std::memory_order_relaxed); }
    [[nodiscard]] level get_level() const noexcept { return m_threshold.load(std::memory_order_relaxed); }
    [[nodiscard]] bool enabled(level severity) const noexcept { return severity >= get_level(); }

    [[nodiscard]] log_line<basic_logger> line(level severity,
                                              std::source_location where = std::source_location::current())
    {
        return {*this, severity, where};
    }

    void write(const log_record& record)
    {
        std::lock_guard lock{m_mutex};
        m_sink.write(record);
    }

    // Runs `fn(sink)` under the same lock the writers take.
    template <typename F>
    decltype(auto) with_sink(F&& fn)
    {
        std::lock_guard lock{m_mutex};
        return std::forward<F>(fn)(m_sink);
    }

private:
    S m_sink;
    std::atomic<level> m_threshold;
    std::mutex m_mutex;
};

// Rvalues deduce a value type; lvalues deduce a reference.
template <typename T>
basic_logger(T&&) -> basic_logger<T>;
template <typename T>
basic_logger(T&&, level) -> basic_logger<T>;

// The process-wide logger's sink is picked at runtime (logger::set_backend),
// so it is type-erased here on purpose.
struct function_sink {
    std::function<void(const log_record&)> backend;
    void write(const log_record& record) const { backend(record); }
};

// Process-wide facade: logger::warn() << "x = " << x;
struct logger {
    using level = cpplog::level;
    using backend_t = std::function<void(const log_record&)>;

    static constexpr level VERBOSE_LEVEL = level::verbose;
    static constexpr level DEBUG_LEVEL = level::debug;
    static constexpr level WARN_LEVEL = level::warn;
    static constexpr level ERROR_LEVEL = level::error;

    using global_logger = basic_logger<function_sink>;
    using line_type = log_line<global_logger>;

    [[nodiscard]] static line_type verbose(std::source_location where = std::source_location::current())
    {
        return {instance(), level::verbose, where};
    }

    [[nodiscard]] static line_type debug(std::source_location where = std::source_location::current())
    {
        return {instance(), level::debug, where};
    }

    [[nodiscard]] static line_type warn(std::source_location where = std::source_location::current())
    {
        return {instance(), level::warn, where};
    }

    [[nodiscard]] static line_type error(std::source_location where = std::source_location::current())
    {
        return {instance(), level::error, where};
    }

    static void set_level(level threshold) noexcept { instance().set_level(threshold); }
    [[nodiscard]] static level get_level() noexcept { return instance().get_level(); }

    // An empty backend restores default_backend. Safe to call while other
    // threads are logging.
    static void set_backend(backend_t backend);

    // Writes "[LEVEL][file(line)]: message" to std::cout.
    static void default_backend(const log_record& record);

private:
    // Constructed on first use, so logging from another translation unit's
    // static initializers is safe.
    static global_logger& instance();
};

} // namespace cpplog

using cpplog::logger;
