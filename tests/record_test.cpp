// Unit tests: what a LOG call copies, how it is formatted, and what is cut.
#include <array>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <format>
#include <iomanip>
#include <limits>
#include <map>
#include <memory>
#include <ostream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "cpplog.h"
#include "test_doubles.h"

namespace cpplog::test {
namespace {

struct point { // with a formatter and a codec below
    int x;
    int y;
};
struct unprintable {
    int x;
};
struct throws_when_formatted { // with a codec below
    bool fail = true;
};
struct name { // owns memory, with a codec below
    std::string text;
};
struct streamable {
    int x;
    friend std::ostream& operator<<(std::ostream& os, const streamable& s) { return os << '<' << s.x << '>'; }
};

} // namespace
} // namespace cpplog::test

template <>
struct std::formatter<cpplog::test::point> : std::formatter<int> {
    auto format(const cpplog::test::point& p, std::format_context& context) const
    {
        return std::format_to(context.out(), "({}, {})", p.x, p.y);
    }
};
template <>
struct std::formatter<cpplog::test::throws_when_formatted> : std::formatter<int> {
    auto format(cpplog::test::throws_when_formatted value, std::format_context& context) const
    {
        std::format_to(context.out(), "partial");
        if (value.fail)
            throw std::runtime_error{"no"};
        return context.out();
    }
};
template <>
struct cpplog::codec<cpplog::test::point> {
    static constexpr std::size_t min_size = sizeof(cpplog::test::point);
    static encoded encode(const cpplog::test::point& value, std::span<std::byte> room) noexcept
    {
        std::memcpy(room.data(), &value, sizeof(value));
        return {sizeof(value)};
    }
    static cpplog::test::point decode(std::span<const std::byte> bytes)
    {
        cpplog::test::point value{};
        std::memcpy(&value, bytes.data(), sizeof(value));
        return value;
    }
};
template <>
struct cpplog::codec<cpplog::test::throws_when_formatted> {
    static constexpr std::size_t min_size = 0;
    static encoded encode(const cpplog::test::throws_when_formatted&, std::span<std::byte>) noexcept { return {0}; }
    static cpplog::test::throws_when_formatted decode(std::span<const std::byte>) { return {}; }
};
template <>
struct cpplog::codec<cpplog::test::name> {
    static constexpr std::size_t min_size = 1;
    static encoded encode(const cpplog::test::name& value, std::span<std::byte> room) noexcept
    {
        const std::size_t size = std::min(value.text.size(), room.size());
        std::memcpy(room.data(), value.text.data(), size);
        return {size, size < value.text.size()};
    }
    static std::string_view decode(std::span<const std::byte> bytes)
    {
        return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
    }
};

namespace cpplog::test {
namespace {

using namespace std::chrono_literals;
using ::testing::EndsWith;

static_assert(detail::CopiedAsBytes<int> && detail::CopiedAsBytes<double>);
static_assert(detail::StringLike<std::string> && detail::StringLike<char[4]> && detail::StringLike<const char*>);
static_assert(!detail::CopiedAsBytes<std::string_view>, "copying the view would leave it dangling");
static_assert(detail::HasCodec<name> && detail::HasCodec<point>);
template <typename T>
concept Loggable = detail::HasCodec<T> || detail::StringLike<T> || detail::CopiedAsBytes<T>;
static_assert(!Loggable<unprintable>);
static_assert(!Loggable<std::unique_ptr<int>>);
static_assert(!Loggable<std::map<int, int>>);

struct SmallSink : FakeSink {
    static constexpr std::size_t max_line_length = 64;
};

class RecordTest : public ::testing::Test {
protected:
    const std::string& last() const { return m_sink.lines.at(m_sink.lines.size() - 1).message; }

    FakeSink m_sink;
    logger<FakeSink&> m_log{m_sink};
};

TEST_F(RecordTest, FormatsArgumentsInOrder)
{
    LOG_WARN(m_log, "a={} b={:>4} c={:.2f} d={} e={} f={:#x}", 1, 2u, 3.14159, true, 'x', 255);
    EXPECT_EQ(last(), "a=1 b=   2 c=3.14 d=true e=x f=0xff");

    LOG_WARN(m_log, "{1} {0}", "first", "second");
    EXPECT_EQ(last(), "second first");

    LOG_WARN(m_log, "no arguments, {{braces}}");
    EXPECT_EQ(last(), "no arguments, {braces}");
}

TEST_F(RecordTest, AcceptsEveryKindOfString)
{
    const std::string owned = "owned";
    const std::string_view view = "a view";
    const char* pointer = "pointer";
    const char* null = nullptr;
    char unterminated[3] = {'a', 'b', 'c'};
    char buffer[16] = "buffer";

    LOG_WARN(m_log, "{}|{}|{}|{}|{}|{}|{}", owned, view.substr(2), pointer, null, unterminated, buffer, "");

    EXPECT_EQ(last(), "owned|view|pointer|(null)|abc|buffer|");
}

TEST_F(RecordTest, FormatsUserTypes)
{
    LOG_WARN(m_log, "{} {:>5}!", point{1, 2}, name{"bob"});
    EXPECT_EQ(last(), "(1, 2)   bob!");
}

TEST_F(RecordTest, ReportsSeverityAndCaller)
{
    const auto line = std::source_location::current().line() + 1;
    LOG_ERROR(m_log, "here");

    EXPECT_EQ(m_sink.lines.at(0).severity, level::error);
    EXPECT_EQ(m_sink.lines.at(0).line, line);
}

TEST_F(RecordTest, DoesNotEvaluateArgumentsOfFilteredLines)
{
    m_log.set_level(level::error);
    int evaluated = 0;

    LOG_WARN(m_log, "{}", ++evaluated);
    EXPECT_EQ(evaluated, 0);
    LOG_ERROR(m_log, "{}", ++evaluated);
    EXPECT_EQ(evaluated, 1);
}

TEST_F(RecordTest, ThrowingFormatterKeepsTheLine)
{
    LOG_WARN(m_log, "value {}", throws_when_formatted{});
    EXPECT_EQ(last(), "[cpplog: formatting failed] value {}");
}

TEST_F(RecordTest, ThrowingBackendDoesNotReachTheCaller)
{
    struct throwing_sink {
        void write(const log_record&) { throw std::runtime_error{"disk full"}; }
    };
    logger log{throwing_sink{}};
    EXPECT_NO_THROW(LOG_WARN(log, "{}", 1));
}

TEST_F(RecordTest, LongStringIsCutButLaterArgumentsSurvive)
{
    std::array<std::byte, 32> room;
    const std::string text(100, 'x');

    const encoded result = detail::encode_payload(room, text, 7, "tail");

    EXPECT_TRUE(result.cut);
    EXPECT_LE(result.size, room.size());
    std::array<char, 64> buffer;
    detail::text_buffer out{buffer};
    detail::format_payload<std::string, int, char[5]>("{} {} {}", std::span<const std::byte>{room}.first(result.size), out);
    EXPECT_EQ(out.finish(), std::string(32 - 4 - 4 - 4, 'x') + " 7 ");
}

TEST_F(RecordTest, CutMessagesAreMarked)
{
    SmallSink sink;
    logger log{sink};

    LOG_WARN(log, "{}", std::string(100, 'x'));
    LOG_WARN(log) << std::string(100, 'x');
    LOG_WARN(log) << 1.5 << std::string(100, 'x');
    LOG_WARN(log) << std::string(64, 'x');

    ASSERT_EQ(sink.lines.size(), 4u);
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_THAT(sink.lines[i].message, EndsWith("xxx..."));
        EXPECT_LE(sink.lines[i].message.size(), 64u);
    }
    EXPECT_EQ(sink.lines[3].message, std::string(64, 'x'));
}

TEST_F(RecordTest, StreamStatementsPrintLikeAnOstream)
{
    LOG_WARN(m_log) << -1 << ' ' << std::numeric_limits<unsigned long long>::max() << ' ' << true << ' ' << 1.5 << ' '
                    << 0.1 << ' ' << streamable{3} << " end";
    EXPECT_EQ(last(), "-1 18446744073709551615 1 1.5 0.1 <3> end");

    LOG_WARN(m_log) << 255 << ' ' << std::hex << std::setw(4) << std::setfill('0') << 255 << ' ' << 255;
    EXPECT_EQ(last(), "255 00ff ff");

    LOG_WARN(m_log) << std::string{"s"} << std::string_view{"v"} << static_cast<const char*>(nullptr);
    EXPECT_EQ(last(), "sv(null)");
}

TEST(TimestampTest, FormatsUtcWithMicroseconds)
{
    const auto text = [](std::chrono::system_clock::time_point time) {
        const auto chars = detail::format_timestamp(time);
        return std::string(chars.begin(), chars.end());
    };
    using namespace std::chrono;
    const auto day = sys_days{year{2028} / February / 29};

    EXPECT_EQ(text(system_clock::time_point{}), "1970-01-01T00:00:00.000000Z");
    EXPECT_EQ(text(day + 23h + 59min + 58s + 1234us), "2028-02-29T23:59:58.001234Z");
    EXPECT_EQ(text(sys_days{year{1969} / December / 31} + 23h), "1969-12-31T23:00:00.000000Z");
}

TEST(TimestampTest, EveryLineHasTheTimeOfTheCall)
{
    struct time_sink {
        std::vector<std::chrono::system_clock::time_point>& times;
        void write(const log_record& record) { times.push_back(record.time); }
    };
    std::vector<std::chrono::system_clock::time_point> times;
    logger log{time_sink{times}, level::debug};

    LOG_WARN(log, "a");
    LOG_WARN(log) << "b";

    ASSERT_EQ(times.size(), 2u);
    EXPECT_GT(times[0].time_since_epoch().count(), 0);
    EXPECT_GE(times[1], times[0]);
}

} // namespace
} // namespace cpplog::test
