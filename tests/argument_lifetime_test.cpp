// What a LOG call copies, and when. The rules are in docs/argument-lifetime.md.
//
// Every rule is tested three ways: with a synchronous logger, and with the
// record formatted on another thread, as an asynchronous logger does, after
// and during a change to the original.
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <format>
#include <functional>
#include <latch>
#include <memory>
#include <ostream>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "cpplog.h"
#include "test_doubles.h"

namespace cpplog::test {
namespace {

struct coordinates { // plain values, printable, but no codec
    int x;
    int y;
};
struct document { // owns memory
    std::string title;
};
enum class color { red };            // no operator<<
enum plain_enum { plain_value };     // no operator<<, but converts to int
enum small_plain_enum : char { small_value };

enum class direction { left, right }; // a std::formatter

enum class state { idle, busy };
std::ostream& operator<<(std::ostream& os, state s) { return os << (s == state::idle ? "idle" : "busy"); }

enum old_state { old_idle = 7, old_busy };
std::ostream& operator<<(std::ostream& os, old_state s) { return os << (s == old_idle ? "old idle" : "old busy"); }

std::atomic<std::thread::id> g_caller;

enum class thread_probe { here }; // prints the thread it is formatted on
std::ostream& operator<<(std::ostream& os, thread_probe)
{
    return os << (std::this_thread::get_id() == g_caller.load() ? "same" : "other");
}

} // namespace
} // namespace cpplog::test

template <>
struct std::formatter<cpplog::test::coordinates> : std::formatter<int> {
    auto format(const cpplog::test::coordinates& c, std::format_context& context) const
    {
        return std::format_to(context.out(), "({}, {})", c.x, c.y);
    }
};
template <>
struct std::formatter<cpplog::test::direction> : std::formatter<std::string_view> {
    auto format(cpplog::test::direction d, std::format_context& context) const
    {
        const std::string_view text = d == cpplog::test::direction::left ? "left" : "right";
        return std::formatter<std::string_view>::format(text, context);
    }
};
template <>
struct cpplog::codec<cpplog::test::document> {
    static constexpr std::size_t min_size = 1;
    static encoded encode(const cpplog::test::document& value, std::span<std::byte> room) noexcept
    {
        const std::size_t size = std::min(value.title.size(), room.size());
        std::memcpy(room.data(), value.title.data(), size);
        return {size, size < value.title.size()};
    }
    static std::string_view decode(std::span<const std::byte> bytes)
    {
        return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
    }
};

namespace cpplog::test {
namespace {

// Each mode logs one line, calls `change`, and returns the message the backend
// got (or would get).

struct Synchronous {
    static constexpr bool same_thread = true;

    template <typename Change, typename... Args>
    static std::string log(std::format_string<detail::decoded_t<Args>&...> format, Change change, const Args&... args)
    {
        FakeSink sink;
        logger log{sink};
        log.log(level::warn, std::source_location::current(), format, args...);
        change();
        return sink.lines.at(0).message;
    }
};

// What the caller leaves behind for another thread: a header and bytes.
struct handed_over {
    detail::record_header header;
    std::array<std::byte, 256> bytes;

    template <typename... Args>
    static handed_over from(std::format_string<detail::decoded_t<Args>&...> format, const Args&... args)
    {
        const std::string_view text = format.get();
        handed_over record{.header = {.format_arguments = &detail::format_payload<Args...>,
                                      .format = text.data(),
                                      .where = std::source_location::current(),
                                      .time = {},
                                      .format_size = static_cast<std::uint32_t>(text.size()),
                                      .payload_size = 0,
                                      .severity = level::warn,
                                      .cut = false},
                           .bytes = {}};
        const encoded payload = detail::encode_payload(record.bytes, args...);
        record.header.payload_size = static_cast<std::uint32_t>(payload.size);
        record.header.cut = payload.cut;
        return record;
    }

    [[nodiscard]] std::string message() const
    {
        std::array<char, 512> buffer;
        detail::text_buffer out{buffer};
        detail::format_message(header, std::span{bytes}.first(header.payload_size), out);
        return std::string{out.finish()};
    }
};

struct OtherThreadAfterTheChange {
    static constexpr bool same_thread = false;

    template <typename Change, typename... Args>
    static std::string log(std::format_string<detail::decoded_t<Args>&...> format, Change change, const Args&... args)
    {
        const handed_over record = handed_over::from<Args...>(format, args...);
        change();
        std::string message;
        std::jthread{[&] { message = record.message(); }}.join();
        return message;
    }
};

// Reading an original here is a data race, which TSan reports.
struct OtherThreadDuringTheChange {
    static constexpr bool same_thread = false;

    template <typename Change, typename... Args>
    static std::string log(std::format_string<detail::decoded_t<Args>&...> format, Change change, const Args&... args)
    {
        const handed_over record = handed_over::from<Args...>(format, args...);
        std::string message;
        std::latch together{2};
        std::jthread consumer{[&] {
            together.arrive_and_wait();
            message = record.message();
        }};
        together.arrive_and_wait();
        change();
        consumer.join();
        return message;
    }
};

template <typename Mode>
class ArgumentLifetimeTest : public ::testing::Test {};
using Modes = ::testing::Types<Synchronous, OtherThreadAfterTheChange, OtherThreadDuringTheChange>;
TYPED_TEST_SUITE(ArgumentLifetimeTest, Modes);

constexpr auto no_change = [] {};

// Keeps the other tests honest: each mode formats where it says it does.
TYPED_TEST(ArgumentLifetimeTest, FormatsOnTheExpectedThread)
{
    g_caller = std::this_thread::get_id();
    EXPECT_EQ(TypeParam::log("{}", no_change, thread_probe::here), TypeParam::same_thread ? "same" : "other");
}

TYPED_TEST(ArgumentLifetimeTest, ReferenceIsCapturedByValue)
{
    int value = 1;
    int& reference = value;
    const int& const_reference = value;

    EXPECT_EQ(TypeParam::log("{} {}", [&] { value = 2; }, reference, const_reference), "1 1");
    EXPECT_EQ(value, 2);
}

TYPED_TEST(ArgumentLifetimeTest, ScalarsAreCapturedByValue)
{
    double real = 1.5;
    bool flag = true;
    char letter = 'a';
    const auto change = [&] {
        real = 0;
        flag = false;
        letter = 'z';
    };

    EXPECT_EQ(TypeParam::log("{} {} {}", change, real, flag, letter), "1.5 true a");
}

TYPED_TEST(ArgumentLifetimeTest, EnumIsCapturedByValue)
{
    state current = state::idle;
    old_state old = old_idle;
    direction where = direction::left;
    const auto change = [&] {
        where = direction::right;
        current = state::busy;
        old = old_busy;
    };
    EXPECT_EQ(TypeParam::log("{}, {}, {}", change, current, old, where), "idle, old idle, left");
    EXPECT_EQ(TypeParam::log("[{:>6}] [{:-<6}]", no_change, state::idle, state::busy), "[  idle] [busy--]");
}

TYPED_TEST(ArgumentLifetimeTest, StructMembersAreLoggedOneByOne)
{
    coordinates point{1, 2};
    EXPECT_EQ(TypeParam::log("({}, {})", [&] { point = {8, 9}; }, point.x, point.y), "(1, 2)");
}

TYPED_TEST(ArgumentLifetimeTest, AtomicIsReadWhenTheCallIsMade)
{
    std::atomic<int> counter{5};
    EXPECT_EQ(TypeParam::log("{}", [&] { counter = 6; }, counter.load()), "5");
}

TYPED_TEST(ArgumentLifetimeTest, FreedObjectWasCaptured)
{
    auto number = std::make_unique<int>(7);
    auto text = std::make_unique<std::string>("long enough to live on the heap, not in the object");
    const std::string expected = "7 " + *text;
    const auto change = [&] {
        number.reset();
        text.reset();
    };

    EXPECT_EQ(TypeParam::log("{} {}", change, *number, *text), expected);
}

TYPED_TEST(ArgumentLifetimeTest, StringCharactersAreCopied)
{
    std::string text = "before";
    EXPECT_EQ(TypeParam::log("{}", [&] { text.replace(0, 6, "AFTER!"); }, text), "before");
}

TYPED_TEST(ArgumentLifetimeTest, StringViewDoesNotDangle)
{
    auto owner = std::make_unique<std::string>("the characters a view points to");
    const std::string_view view = *owner;
    EXPECT_EQ(TypeParam::log("{}", [&] { owner.reset(); }, view), "the characters a view points to");
}

TYPED_TEST(ArgumentLifetimeTest, CharArrayIsCopied)
{
    char buffer[16] = "before";
    EXPECT_EQ(TypeParam::log("{}", [&] { std::memcpy(buffer, "AFTER!", 7); }, buffer), "before");
}

TYPED_TEST(ArgumentLifetimeTest, CharPointerTargetIsCopied)
{
    auto buffer = std::make_unique<char[]>(16);
    std::memcpy(buffer.get(), "before", 7);
    const char* pointer = buffer.get();
    EXPECT_EQ(TypeParam::log("{}", [&] { buffer.reset(); }, pointer), "before");
}

TYPED_TEST(ArgumentLifetimeTest, LiteralAndStaticStringArguments)
{
    static const std::string static_string = "static";
    static const char static_array[] = "array";
    EXPECT_EQ(TypeParam::log("{} {} {}", no_change, "literal", static_string, static_array), "literal static array");
}

TYPED_TEST(ArgumentLifetimeTest, CodecCopiesWhatATypeOwns)
{
    auto owner = std::make_unique<document>("a title that is long enough to be on the heap");
    EXPECT_EQ(TypeParam::log("{}", [&] { owner.reset(); }, *owner), "a title that is long enough to be on the heap");
}

TYPED_TEST(ArgumentLifetimeTest, VoidPointerIsAnAddress)
{
    int target = 1;
    const void* address = &target;
    const std::string expected = std::format("{}", address);
    EXPECT_EQ(TypeParam::log("{}", [&] { target = 2; }, address), expected);
}

TEST(FormatStringTest, OnlyItsPointerTravels)
{
    static constexpr char format[] = "no arguments";
    const handed_over record = handed_over::from<>(format);

    EXPECT_EQ(static_cast<const void*>(record.header.format), static_cast<const void*>(format));
    EXPECT_EQ(record.header.payload_size, 0u);
}

TEST(FormatStringTest, StaticStringArgumentsAreCopiedAllTheSame)
{
    static const std::string text = "static";
    const handed_over record = handed_over::from<std::string>("{}", text);

    EXPECT_EQ(record.header.payload_size, sizeof(std::uint32_t) + text.size());
}

TEST(StreamStatementTest, EnumNeedsOnlyOneWayToPrint)
{
    FakeSink sink;
    logger log{sink};

    LOG_WARN(log) << state::busy << ' ' << direction::right << ' ' << old_busy << ' ' << direction::left;

    EXPECT_EQ(sink.lines.at(0).message, "busy right old busy left");
}

TEST(StreamStatementTest, EachValueIsFormattedAtOnce)
{
    FakeSink sink;
    logger log{sink};
    int value = 1;
    std::string text = "before";
    old_state current = old_idle;
    {
        auto line = log.line(level::warn);
        line << value << ' ' << text << ' ' << 1.5 << ' ' << current;
        value = 2;
        current = old_busy;
        text = "AFTER!";
    }

    EXPECT_EQ(sink.lines.at(0).message, "1 before 1.5 old idle");
}

// Types that cannot be captured safely do not compile.
template <typename T>
concept Loggable = detail::StreamedEnum<T> || detail::HasCodec<T> || detail::StringLike<T> || detail::CopiedAsBytes<T>;
static_assert(Loggable<int> && Loggable<state> && Loggable<document> && Loggable<const void*>);
static_assert(!Loggable<coordinates>, "structs need a codec, even printable ones without pointers");
static_assert(!Loggable<std::vector<int>>);
static_assert(!Loggable<std::unique_ptr<int>>);
static_assert(!Loggable<std::shared_ptr<int>>);
static_assert(!Loggable<std::atomic<int>>, "log atomic.load()");
static_assert(!Loggable<int*>);
static_assert(!Loggable<color> && !detail::PrintableEnum<color>, "an enum needs an operator<< or a formatter");
static_assert(Loggable<direction> && detail::PrintableEnum<direction>);
static_assert(!Loggable<plain_enum> && !detail::PrintableEnum<plain_enum>, "even if it would print as a number");
static_assert(!Loggable<small_plain_enum> && !detail::PrintableEnum<small_plain_enum>);
static_assert(Loggable<old_state>);
static_assert(!Loggable<std::byte>, "its operator<< shifts bits");
static_assert(!Loggable<std::reference_wrapper<int>>, "it would be read later");

} // namespace
} // namespace cpplog::test
