// A LOG call must not touch the heap. Counts every global operator new and, on
// glibc, checks malloc's own books as well.
#include <atomic>
#include <cstdlib>
#include <functional>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <thread>

#include <gtest/gtest.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "cpplog.h"

namespace {

std::atomic<std::size_t> g_allocations{0};

void* counted(std::size_t size)
{
    ++g_allocations;
    if (void* memory = std::malloc(size ? size : 1))
        return memory;
    throw std::bad_alloc{};
}

} // namespace

void* operator new(std::size_t size) { return counted(size); }
void* operator new[](std::size_t size) { return counted(size); }
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete[](void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }
void operator delete[](void* memory, std::size_t) noexcept { std::free(memory); }

namespace {

std::size_t bytes_in_use()
{
#if defined(__GLIBC__)
    return mallinfo2().uordblks;
#else
    return 0;
#endif
}

// Microsoft's checked iterators, on in Debug builds, allocate for every
// std::string, even an empty one inside std::format. The code still runs then,
// but only a Release build, which CI has too, can count.
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL > 0
constexpr bool can_count = false;
#else
constexpr bool can_count = true;
#endif

template <typename F>
void expect_no_allocation(const char* what, F&& log)
{
    SCOPED_TRACE(what);
    [[maybe_unused]] const std::size_t bytes = bytes_in_use();
    [[maybe_unused]] const std::size_t count = g_allocations;
    log();
    [[maybe_unused]] const std::size_t count_after = g_allocations;
    [[maybe_unused]] const std::size_t bytes_after = bytes_in_use();
    if constexpr (can_count) {
        EXPECT_EQ(count_after - count, 0u);
        EXPECT_EQ(bytes_after, bytes);
    }
}

struct streamable {
    friend std::ostream& operator<<(std::ostream& os, streamable) { return os << "user type " << 1.25; }
};

const std::string long_text(5000, 'x');

enum class state { idle };
std::ostream& operator<<(std::ostream& os, state) { return os << "idle"; }

template <typename Logger>
void expect_no_line_allocates(Logger& log)
{
    expect_no_allocation("static text", [&] { LOG_WARN(log, "static text"); });
    expect_no_allocation("scalars", [&] { LOG_WARN(log, "{} {} {}", 42, true, 'c'); });
    expect_no_allocation("floating point", [&] { LOG_WARN(log, "{} {:.3f}", 2.5, 2.5); });
    expect_no_allocation("strings", [&] { LOG_WARN(log, "{} {}", std::string_view{"view"}, long_text); });
    expect_no_allocation("<< text and integers", [&] { LOG_WARN(log) << "int " << 42 << ' ' << long_text; });
    // Creating a std::ostream allocates inside Microsoft's standard library.
#if !defined(_MSC_VER)
    expect_no_allocation("enum", [&] { LOG_WARN(log, "{}", state::idle); });
    expect_no_allocation("<< other types", [&] { LOG_WARN(log) << 2.5 << ' ' << streamable{} << long_text; });
#endif
}

struct line_counter {
    std::size_t bytes = 0;
    void write(std::string_view line) { bytes += line.size(); }
};
struct batch_counter {
    std::size_t bytes = 0;
    void write(std::span<const std::string_view> lines) { bytes += lines.front().size(); }
};
struct record_counter {
    std::size_t bytes = 0;
    void write(const cpplog::log_record& record) { bytes += record.message.size(); }
};

TEST(AllocationTest, TheCounterWorks)
{
    const std::size_t count = g_allocations;
    const std::string text(1000, 'x');
    EXPECT_EQ(text.size(), 1000u);
    EXPECT_GT(g_allocations, count);
}

template <typename Backend>
class BackendAllocationTest : public ::testing::Test {};
using Backends = ::testing::Types<line_counter, batch_counter, record_counter>;
TYPED_TEST_SUITE(BackendAllocationTest, Backends);

// The very first line included, which also writes the configuration.
TYPED_TEST(BackendAllocationTest, NothingFromTheFirstLineOn)
{
    TypeParam backend;
    cpplog::logger log{backend};

    expect_no_line_allocates(log);
    EXPECT_GT(backend.bytes, 0u);
}

TEST(AllocationTest, NothingOnANewThread)
{
    line_counter backend;
    cpplog::logger log{backend};

    std::jthread{[&] { expect_no_line_allocates(log); }}.join();
}

TEST(AllocationTest, NothingThroughTheGlobalCallback)
{
    std::size_t bytes = 0;
    cpplog::set_backend([&bytes](std::string_view line) { bytes += line.size(); });

    expect_no_allocation("global logger", [] {
        LOG_WARN("x = {}", 1);
        LOG_WARN() << "x = " << 1;
    });

    cpplog::set_backend({});
    EXPECT_GT(bytes, 0u);
}

} // namespace
