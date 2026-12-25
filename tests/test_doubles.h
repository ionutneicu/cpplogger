#pragma once

#include <string>
#include <vector>

#include <gmock/gmock.h>

#include "cpplog.h"

namespace cpplog::test {

// Owning copy of a log_record (the record's views die with the sink call).
struct recorded_line {
    level severity;
    std::string file;
    std::uint_least32_t line;
    std::string message;
};

// Stateful Fake: a sink is storage, so tests inspect what it holds afterwards.
struct FakeSink {
    static constexpr bool log_config = false;
    std::vector<recorded_line> lines;

    void write(const log_record& record)
    {
        lines.push_back({record.severity, record.where.file_name(), record.where.line(), std::string{record.message}});
    }
};

// For interaction-only checks: a line must never reach the sink, or lines
// must arrive in a given order.
struct MockSink {
    static constexpr bool log_config = false;
    MOCK_METHOD(void, write, (const log_record& record));
};

} // namespace cpplog::test
