// Unit tests: logger with its backend replaced by a Fake or a StrictMock.
#include <source_location>
#include <stdexcept>
#include <type_traits>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "cpplog.h"
#include "test_doubles.h"

namespace cpplog::test {
namespace {

using ::testing::AllOf;
using ::testing::Field;
using ::testing::InSequence;
using ::testing::StrictMock;

static_assert(Backend<FakeSink>);
static_assert(Backend<StrictMock<MockSink>>);
static_assert(!Backend<int>);
static_assert(to_string(level::warn) == "WARN");

// CTAD: an rvalue sink is owned, an lvalue sink is bound by reference.
static_assert(std::is_same_v<decltype(logger{FakeSink{}}), logger<FakeSink>>);
static_assert(std::is_same_v<decltype(logger{std::declval<FakeSink&>()}), logger<FakeSink&>>);
static_assert(std::is_same_v<decltype(logger{std::declval<StrictMock<MockSink>&>(), level::warn}),
                             logger<StrictMock<MockSink>&>>);

// Counts how often it is formatted; optionally logs while being formatted.
template <typename Logger>
struct probe {
    int* formatted;
    Logger* nested = nullptr;

    friend std::ostream& operator<<(std::ostream& os, const probe& p)
    {
        ++*p.formatted;
        if (p.nested)
            p.nested->line(level::warn) << "inner";
        return os << "outer";
    }
};

TEST(LoggerTest, WritesMessageWithCallerLocation)
{
    FakeSink sink;
    logger sut{sink};

    const auto line = std::source_location::current().line() + 1;
    sut.line(level::warn) << "x = " << 42 << ' ' << 1.5;

    ASSERT_EQ(sink.lines.size(), 1u);
    EXPECT_EQ(sink.lines[0].severity, level::warn);
    EXPECT_EQ(sink.lines[0].message, "x = 42 1.5");
    EXPECT_EQ(sink.lines[0].line, line);
    EXPECT_THAT(sink.lines[0].file, ::testing::EndsWith("logger_test.cpp"));
}

TEST(LoggerTest, DropsLinesBelowThreshold)
{
    FakeSink sink;
    logger sut{sink, level::warn};

    sut.line(level::verbose) << "v";
    sut.line(level::debug) << "d";
    sut.line(level::warn) << "w";
    sut.line(level::error) << "e";

    ASSERT_EQ(sink.lines.size(), 2u);
    EXPECT_EQ(sink.lines[0].message, "w");
    EXPECT_EQ(sink.lines[1].message, "e");
}

TEST(LoggerTest, SetLevelChangesThreshold)
{
    FakeSink sink;
    logger sut{sink, level::error};
    EXPECT_FALSE(sut.enabled(level::warn));

    sut.set_level(level::verbose);

    EXPECT_EQ(sut.get_level(), level::verbose);
    sut.line(level::verbose) << "now visible";
    ASSERT_EQ(sink.lines.size(), 1u);
}

TEST(LoggerTest, DoesNotFormatFilteredValues)
{
    FakeSink sink;
    logger sut{sink, level::error};
    int formatted = 0;

    sut.line(level::debug) << probe<decltype(sut)>{&formatted};

    EXPECT_EQ(formatted, 0);
    EXPECT_TRUE(sink.lines.empty());
}

TEST(LoggerTest, NestedLoggingKeepsLinesSeparate)
{
    FakeSink sink;
    logger sut{sink};
    int formatted = 0;

    sut.line(level::warn) << "before " << probe<decltype(sut)>{&formatted, &sut} << " after";

    ASSERT_EQ(sink.lines.size(), 2u);
    EXPECT_EQ(sink.lines[0].message, "inner");
    EXPECT_EQ(sink.lines[1].message, "before outer after");
}

TEST(LoggerTest, EmptyStatementStillProducesALine)
{
    FakeSink sink;
    logger sut{sink};

    { auto line = sut.line(level::error); }

    ASSERT_EQ(sink.lines.size(), 1u);
    EXPECT_EQ(sink.lines[0].message, "");
}

TEST(LoggerTest, OwnsAnRvalueSink)
{
    logger sut{FakeSink{}};

    sut.line(level::debug) << "kept";

    sut.with_backend([](FakeSink& owned) {
        ASSERT_EQ(owned.lines.size(), 1u);
        EXPECT_EQ(owned.lines[0].message, "kept");
    });
}

TEST(LoggerTest, ThrowingSinkLosesOnlyThatLine)
{
    struct throwing_sink {
        void write(const log_record&) { throw std::runtime_error{"disk full"}; }
    };
    logger sut{throwing_sink{}};

    EXPECT_NO_THROW(sut.line(level::error) << "lost");
}

TEST(LoggerTest, FilteredLinesNeverReachTheSink)
{
    StrictMock<MockSink> sink; // any write() fails the test
    logger sut{sink, level::error};

    sut.line(level::verbose) << "v";
    sut.line(level::debug) << "d";
    sut.line(level::warn) << "w";
}

TEST(LoggerTest, DeliversLinesInStatementOrder)
{
    StrictMock<MockSink> sink;
    logger sut{sink};

    InSequence seq;
    EXPECT_CALL(sink, write(AllOf(Field(&log_record::severity, level::warn),
                                  Field(&log_record::message, std::string_view{"first"}))));
    EXPECT_CALL(sink, write(AllOf(Field(&log_record::severity, level::error),
                                  Field(&log_record::message, std::string_view{"second"}))));

    sut.line(level::warn) << "first";
    sut.line(level::error) << "second";
}

} // namespace
} // namespace cpplog::test
