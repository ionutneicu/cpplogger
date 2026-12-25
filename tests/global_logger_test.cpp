// Component tests: the process-wide logger facade with real logger,
// log_line and callback_backend; only the output backend is replaced.
#include <atomic>
#include <format>
#include <iostream>
#include <latch>
#include <map>
#include <source_location>
#include <sstream>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "cpplog.h"
#include "test_doubles.h"

namespace cpplog::test {
namespace {

class GlobalLoggerTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ::logger::set_level(level::verbose);
        ::logger::set_backend([this](const log_record& record) { m_sink.write(record); });
    }

    void TearDown() override
    {
        ::logger::set_backend({});
        ::logger::set_level(level::verbose);
    }

    // Written only under the logger's lock; read after worker threads joined.
    FakeSink m_sink;
};

TEST_F(GlobalLoggerTest, FacadeRoutesEachLevelToBackend)
{
    ::logger::verbose() << "v";
    ::logger::debug() << "d";
    ::logger::warn() << "w";
    ::logger::error() << "e";

    ASSERT_EQ(m_sink.lines.size(), 4u);
    EXPECT_EQ(m_sink.lines[0].severity, level::verbose);
    EXPECT_EQ(m_sink.lines[1].severity, level::debug);
    EXPECT_EQ(m_sink.lines[2].severity, level::warn);
    EXPECT_EQ(m_sink.lines[3].severity, level::error);
}

TEST_F(GlobalLoggerTest, ReportsCallerLocationNotHeader)
{
    const auto line = std::source_location::current().line() + 1;
    ::logger::warn() << "here";

    ASSERT_EQ(m_sink.lines.size(), 1u);
    EXPECT_EQ(m_sink.lines[0].line, line);
    EXPECT_THAT(m_sink.lines[0].file, ::testing::EndsWith("global_logger_test.cpp"));
}

TEST_F(GlobalLoggerTest, LegacyLevelNamesStillFilter)
{
    ::logger::set_level(::logger::WARN_LEVEL);
    EXPECT_EQ(::logger::get_level(), level::warn);

    ::logger::debug() << "dropped";
    ::logger::error() << "kept";

    ASSERT_EQ(m_sink.lines.size(), 1u);
    EXPECT_EQ(m_sink.lines[0].message, "kept");
}

TEST_F(GlobalLoggerTest, ConcurrentWritersNeverInterleaveLines)
{
    constexpr int threads = 8;
    constexpr int per_thread = 200;
    std::latch start{threads};

    {
        std::vector<std::jthread> workers;
        for (int t = 0; t < threads; ++t) {
            workers.emplace_back([&start, t] {
                start.arrive_and_wait(); // all threads hit the logger together
                for (int i = 0; i < per_thread; ++i)
                    ::logger::warn() << "t=" << t << " i=" << i;
            });
        }
    }

    ASSERT_EQ(m_sink.lines.size(), static_cast<std::size_t>(threads * per_thread));
    std::map<int, int> next_index;
    for (const auto& line : m_sink.lines) {
        int t = -1;
        int i = -1;
        std::istringstream in{line.message};
        char sep = 0;
        in.ignore(2) >> t >> sep;
        in.ignore(1) >> i;
        ASSERT_EQ(line.message, std::format("t={} i={}", t, i));
        EXPECT_EQ(i, next_index[t]++) << "lines from one thread arrive in order";
    }
}

TEST_F(GlobalLoggerTest, SetLevelAndSetBackendRaceWithWriters)
{
    constexpr int writers = 4;
    std::latch start{writers + 1};
    std::atomic<int> delivered{0};

    {
        std::vector<std::jthread> workers;
        for (int t = 0; t < writers; ++t) {
            workers.emplace_back([&start] {
                start.arrive_and_wait();
                for (int i = 0; i < 500; ++i)
                    ::logger::debug() << "i=" << i;
            });
        }
        workers.emplace_back([&start, &delivered] {
            start.arrive_and_wait();
            for (int i = 0; i < 200; ++i) {
                ::logger::set_level(i % 2 ? level::error : level::verbose);
                ::logger::set_backend([&delivered](const log_record&) { ++delivered; });
            }
            ::logger::set_level(level::verbose);
        });
    }

    // What got through depends on timing; the point is that TSan sees no race.
    EXPECT_LE(m_sink.lines.size() + static_cast<std::size_t>(delivered.load()), 2000u);
}

TEST(DefaultBackendTest, PrintsLevelLocationAndMessage)
{
    std::ostringstream captured;
    auto* const old = std::cout.rdbuf(captured.rdbuf());

    const auto where = std::source_location::current();
    ::logger::default_backend(log_record{level::error, where, "boom"});

    std::cout.rdbuf(old);
    EXPECT_EQ(captured.str(), std::format("1970-01-01T00:00:00.000000Z [ERROR][{}({})]: boom\n", where.file_name(), where.line()));
}

} // namespace
} // namespace cpplog::test
