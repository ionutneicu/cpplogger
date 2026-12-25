// Unit tests: the LOG_* macros, and the quick callback API behind them.
#include <source_location>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "cpplog.h"
#include "test_doubles.h"

namespace cpplog::test {
namespace {

using ::testing::ElementsAre;
using ::testing::EndsWith;

struct WarnAndUpSink : FakeSink {
    static constexpr level min_level = level::warn;
};

TEST(MacroTest, RoutesEachLevelWithCallerLocation)
{
    FakeSink sink;
    logger sut{sink};

    const auto line = std::source_location::current().line() + 1;
    LOG_VERBOSE(sut) << "v" << 1;
    LOG_DEBUG(sut) << "d";
    LOG_WARN(sut) << "w";
    LOG_ERROR(sut) << "e";

    ASSERT_EQ(sink.lines.size(), 4u);
    EXPECT_EQ(sink.lines[0].message, "v1");
    EXPECT_EQ(sink.lines[0].line, line);
    EXPECT_THAT(sink.lines[0].file, EndsWith("macro_test.cpp"));
    EXPECT_EQ(sink.lines[0].severity, level::verbose);
    EXPECT_EQ(sink.lines[1].severity, level::debug);
    EXPECT_EQ(sink.lines[2].severity, level::warn);
    EXPECT_EQ(sink.lines[3].severity, level::error);
}

TEST(MacroTest, DoesNotEvaluateArgumentsOfFilteredLines)
{
    FakeSink sink;
    logger sut{sink, level::error};
    int evaluated = 0;

    LOG_WARN(sut) << ++evaluated;
    EXPECT_EQ(evaluated, 0);

    LOG_ERROR(sut) << ++evaluated;
    EXPECT_EQ(evaluated, 1);
}

TEST(MacroTest, MinLevelWinsOverSetLevel)
{
    WarnAndUpSink sink;
    logger sut{sink, level::verbose};
    static_assert(!decltype(sut)::compiled_in(level::debug));
    static_assert(decltype(sut)::compiled_in(level::warn));
    int evaluated = 0;

    LOG_DEBUG(sut) << ++evaluated;
    sut.line(level::debug) << "also dropped";
    LOG_WARN(sut) << "kept";

    EXPECT_EQ(evaluated, 0);
    ASSERT_EQ(sink.lines.size(), 1u);
    EXPECT_EQ(sink.lines[0].message, "kept");
}

TEST(MacroTest, WorksAsTheBodyOfAnUnbracedIfElse)
{
    FakeSink sink;
    logger sut{sink, level::warn};
    bool else_taken = false;

    for (const bool condition : {true, false}) {
        if (condition)
            LOG_DEBUG(sut) << "filtered";
        else
            else_taken = true;
        EXPECT_EQ(else_taken, !condition);
    }
}

class QuickApiTest : public ::testing::Test {
protected:
    void TearDown() override
    {
        set_backend({});
        set_level(level::verbose);
    }
};

TEST_F(QuickApiTest, LineCallback)
{
    std::vector<std::string> lines;
    set_backend([&](std::string_view line) { lines.emplace_back(line); });
    set_level(level::warn);

    LOG_DEBUG() << "filtered";
    LOG_WARN() << "x = " << 1;

    EXPECT_THAT(lines, ElementsAre(EndsWith("x = 1\n")));
}

TEST_F(QuickApiTest, BatchCallback)
{
    std::vector<std::string> lines;
    set_backend([&](std::span<const std::string_view> batch) { lines.insert(lines.end(), batch.begin(), batch.end()); });

    LOG_WARN() << "x";

    EXPECT_THAT(lines, ElementsAre(EndsWith("x\n")));
}

TEST_F(QuickApiTest, RecordCallback)
{
    FakeSink sink;
    set_backend([&](const log_record& record) { sink.write(record); });

    LOG_ERROR() << "x";

    ASSERT_EQ(sink.lines.size(), 1u);
    EXPECT_EQ(sink.lines[0].message, "x");
}

TEST_F(QuickApiTest, EmptyCallbackRestoresStdout)
{
    std::vector<std::string> lines;
    std::ostringstream captured;
    auto* const old = std::cout.rdbuf(captured.rdbuf());

    const auto collect = [&](std::string_view line) { lines.emplace_back(line); };
    set_backend(collect);
    set_backend({});
    LOG_WARN() << "1";
    set_backend(collect);
    set_backend(nullptr);
    LOG_WARN() << "2";
    set_backend(collect);
    set_backend(callback_backend::line_callback{});
    LOG_WARN() << "3";

    std::cout.rdbuf(old);
    EXPECT_TRUE(lines.empty());
    EXPECT_THAT(captured.str(), ::testing::ContainsRegex("1\n.*2\n.*3\n"));
}

} // namespace
} // namespace cpplog::test
