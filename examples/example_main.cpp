#include <cstdio>
#include <string_view>

#include "cpplog.h"

// A backend of your own: any type with a write(). Options are static members.
struct stderr_backend {
    static constexpr std::size_t batch_size = 2; // flush() after every 2 lines

    void write(std::string_view line) { std::fwrite(line.data(), 1, line.size(), stderr); }
    void flush() { std::fflush(stderr); }
};

int main()
{
    // Optional: the default level is verbose.
    cpplog::set_level(cpplog::level::debug);

    // Optional: by default, lines go to std::cout.
    cpplog::set_backend([](std::string_view line) { std::fwrite(line.data(), 1, line.size(), stdout); });

    for (int i = 0; i < 3; ++i) {
        LOG_VERBOSE("filtered out, never evaluated: i = {}", i);
        LOG_DEBUG("i = {}", i);
        LOG_WARN() << "i = " << i;
    }

    // A second logger with its own backend and level.
    cpplog::logger errors{stderr_backend{}};
    LOG_ERROR(errors, "something failed: {}", "disk full");
}
