#include <format>
#include <iostream>

#include "cpplog.h"

int main()
{
    // Optional: the default level is verbose.
    logger::set_level(logger::DEBUG_LEVEL);

    // Optional: the default backend prints to std::cout. This one sends
    // errors to std::cerr and everything else to std::cout.
    logger::set_backend([](const cpplog::log_record& record) {
        auto& out = record.severity >= cpplog::level::error ? std::cerr : std::cout;
        out << std::format("[{}][{}({})]: {}\n", cpplog::to_string(record.severity), record.where.file_name(),
                           record.where.line(), record.message);
    });

    for (int i = 0; i < 3; ++i) {
        logger::verbose() << "filtered out, never formatted: i = " << i;
        logger::debug() << "i = " << i;
        logger::warn() << "i = " << i;
        logger::error() << "i = " << i;
    }
}
