#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "cpplog_backend.h"

// Backend of the global logger in cpplog_custom_global_tests.
struct cpplog_test_backend {
    static constexpr bool log_config = false;
    static constexpr cpplog::level min_level = cpplog::level::debug;

    std::vector<std::string> lines;
    void write(std::string_view line) { lines.emplace_back(line); }
};
