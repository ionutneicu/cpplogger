#include "cpplog.h"

#include <format>
#include <iostream>
#include <utility>

namespace cpplog {

logger::global_logger& logger::instance()
{
    static global_logger instance{function_sink{&logger::default_backend}};
    return instance;
}

void logger::set_backend(backend_t backend)
{
    if (!backend)
        backend = &logger::default_backend;
    instance().with_sink([&](function_sink& sink) { sink.backend = std::move(backend); });
}

void logger::default_backend(const log_record& record)
{
    // Flushed per line, as before, so output survives a crash right after it.
    std::cout << std::format("[{}][{}({})]: {}\n", to_string(record.severity), record.where.file_name(),
                             record.where.line(), record.message)
              << std::flush;
}

} // namespace cpplog
