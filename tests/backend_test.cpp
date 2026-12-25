// Unit tests: the Backend concept, its options, and how a logger calls each
// shape of backend.
#include <chrono>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "cpplog.h"

namespace cpplog::test {

namespace {

using namespace std::chrono_literals;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::InSequence;
using ::testing::StartsWith;
using ::testing::StrictMock;

struct line_writer {
    void write(std::string_view) {}
};
struct batch_writer {
    void write(std::span<const std::string_view>) {}
};
struct record_writer {
    void write(const log_record&) {}
};
struct no_write {
    void flush() {}
};
struct wrong_write {
    void write(int*) {}
};

static_assert(LineBackend<line_writer> && !BatchBackend<line_writer> && !RecordBackend<line_writer>);
static_assert(BatchBackend<batch_writer> && !LineBackend<batch_writer> && !RecordBackend<batch_writer>);
static_assert(RecordBackend<record_writer> && !LineBackend<record_writer> && !BatchBackend<record_writer>);
static_assert(!Backend<no_write>);
static_assert(!Backend<wrong_write>);

// Every option has its documented default.
using defaults = effective_traits<line_writer>;
static_assert(defaults::valid);
static_assert(!defaults::async);
static_assert(defaults::format_on_consumer);
static_assert(defaults::batch_size == 1);
static_assert(defaults::flush_interval == 50ms);
static_assert(defaults::queue_capacity == 64 * 1024);
static_assert(defaults::max_producers == 16);
static_assert(defaults::record_size == 256);
static_assert(defaults::max_line_length == 1024);
static_assert(defaults::on_full == full_policy::drop);
static_assert(defaults::min_level == level::verbose);

struct with_members : line_writer {
    static constexpr bool async = true;
    static constexpr int batch_size = 100;
    static constexpr auto flush_interval = 2s;
    static constexpr full_policy on_full = full_policy::block;
};
static_assert(effective_traits<with_members>::valid);
static_assert(effective_traits<with_members>::async);
static_assert(effective_traits<with_members>::batch_size == 100);
static_assert(effective_traits<with_members>::flush_interval == 2s);
static_assert(effective_traits<with_members>::on_full == full_policy::block);
static_assert(effective_traits<with_members>::max_producers == 16);
static_assert(effective_traits<with_members&>::batch_size == 100, "a backend bound by reference keeps its options");
static_assert(backend_traits<with_members>::batch_size == 100, "users can pin values through backend_traits");

// Has an option of its own and gets others from a specialization below.
struct vendor_writer : line_writer {
    static constexpr std::size_t batch_size = 7;
    static constexpr std::size_t record_size = 512;
};

struct wrong_flag : line_writer {
    static constexpr int async = 1;
};
struct wrong_interval : line_writer {
    static constexpr int flush_interval = 50;
};
struct zero_batch : line_writer {
    static constexpr std::size_t batch_size = 0;
};
struct negative_batch : line_writer {
    static constexpr int batch_size = -1;
};
struct runtime_batch : line_writer {
    std::size_t batch_size = 10;
};
struct wrong_specialization : line_writer {};

} // namespace
} // namespace cpplog::test

template <>
struct cpplog::backend_traits<cpplog::test::vendor_writer> {
    static constexpr bool async = true;
    static constexpr std::size_t batch_size = 20;
};
template <>
struct cpplog::backend_traits<cpplog::test::wrong_specialization> {
    static constexpr int min_level = 2;
};

namespace cpplog::test {
namespace {

static_assert(effective_traits<vendor_writer>::valid);
static_assert(effective_traits<vendor_writer>::async, "set by the specialization");
static_assert(effective_traits<vendor_writer>::batch_size == 20, "the specialization wins over the member");
static_assert(effective_traits<vendor_writer>::record_size == 512, "the member still counts");
static_assert(effective_traits<vendor_writer>::max_producers == 16, "the default still counts");

static_assert(!effective_traits<wrong_flag>::valid);
static_assert(!effective_traits<wrong_interval>::valid);
static_assert(!effective_traits<zero_batch>::valid);
static_assert(!effective_traits<negative_batch>::valid);
static_assert(!effective_traits<runtime_batch>::valid);
static_assert(!effective_traits<wrong_specialization>::valid);

struct fake_lines {
    static constexpr bool log_config = false;
    static constexpr std::size_t max_line_length = 128;
    std::vector<std::string> lines;
    void write(std::string_view line) { lines.emplace_back(line); }
};

struct fake_batches {
    static constexpr bool log_config = false;
    std::vector<std::string> lines;
    void write(std::span<const std::string_view> batch) { lines.insert(lines.end(), batch.begin(), batch.end()); }
};

TEST(BackendTest, LineBackendGetsOneFormattedLine)
{
    fake_lines backend;
    logger sut{backend};

    sut.line(level::warn) << "x = " << 42;

    ASSERT_EQ(backend.lines.size(), 1u);
    EXPECT_THAT(backend.lines[0], StartsWith("[WARN]["));
    EXPECT_THAT(backend.lines[0], EndsWith(")]: x = 42\n"));
}

TEST(BackendTest, BatchBackendGetsFormattedLines)
{
    fake_batches backend;
    logger sut{backend};

    sut.line(level::warn) << "a";
    sut.line(level::warn) << "b";

    EXPECT_THAT(backend.lines, ElementsAre(EndsWith("a\n"), EndsWith("b\n")));
}

TEST(BackendTest, LineLongerThanMaxLineLengthIsCutAndMarked)
{
    fake_lines backend;
    logger sut{backend};

    sut.line(level::warn) << std::string(500, 'x');

    ASSERT_EQ(backend.lines.size(), 1u);
    EXPECT_EQ(backend.lines[0].size(), 128u);
    EXPECT_THAT(backend.lines[0], EndsWith("...\n"));
}

TEST(BackendTest, LineOfExactlyMaxLineLengthIsNotCut)
{
    fake_lines backend;
    logger sut{backend};
    const log_record empty{level::warn, std::source_location::current(), ""};
    sut.write(empty);
    ASSERT_EQ(backend.lines.size(), 1u);
    ASSERT_LT(backend.lines[0].size(), 128u);
    const std::string message(128 - backend.lines[0].size(), 'x');

    sut.write(log_record{level::warn, empty.where, message});
    sut.write(log_record{level::warn, empty.where, message + 'x'});

    ASSERT_EQ(backend.lines.size(), 3u);
    EXPECT_THAT(backend.lines[1], EndsWith("xxxx\n"));
    EXPECT_EQ(backend.lines[1].size(), 128u);
    EXPECT_THAT(backend.lines[2], EndsWith("...\n"));
}

struct mock_flushing {
    static constexpr bool log_config = false;
    static constexpr std::size_t batch_size = 2;
    MOCK_METHOD(void, write, (std::string_view));
    MOCK_METHOD(void, flush, ());
};

TEST(BackendTest, FlushesAfterEachBatchAndOnDestruction)
{
    StrictMock<mock_flushing> backend;
    InSequence seq;
    EXPECT_CALL(backend, write).Times(2);
    EXPECT_CALL(backend, flush);
    EXPECT_CALL(backend, write).Times(1);
    EXPECT_CALL(backend, flush);

    logger sut{backend};
    for (int i = 0; i < 3; ++i)
        sut.line(level::warn) << i;
}

TEST(BackendTest, ExplicitFlushLeavesNothingForTheDestructor)
{
    StrictMock<mock_flushing> backend;
    InSequence seq;
    EXPECT_CALL(backend, write);
    EXPECT_CALL(backend, flush).Times(1);

    logger sut{backend};
    sut.line(level::warn) << "one";
    sut.flush();
}

struct reporting_lines {
    static constexpr std::size_t batch_size = 3;
    std::vector<std::string> lines;
    void write(std::string_view line) { lines.emplace_back(line); }
};

TEST(BackendTest, FirstLineReportsTheOptionsInEffect)
{
    reporting_lines backend;
    logger sut{backend};

    sut.line(level::warn) << "first";
    sut.line(level::warn) << "second";

    ASSERT_EQ(backend.lines.size(), 3u);
    EXPECT_THAT(backend.lines[0], StartsWith("[VERBOSE]["));
    EXPECT_THAT(backend.lines[0], HasSubstr("backend_test.cpp"));
    EXPECT_THAT(backend.lines[0], HasSubstr(" batch_size=3 flush_interval=50000us "));
    EXPECT_THAT(backend.lines[1], EndsWith("first\n"));
}

TEST(BackendTest, OptionsAreNotReportedAboveVerbose)
{
    reporting_lines backend;
    logger sut{backend, level::debug};

    sut.line(level::warn) << "only";

    EXPECT_THAT(backend.lines, ElementsAre(EndsWith("only\n")));
}

} // namespace
} // namespace cpplog::test
