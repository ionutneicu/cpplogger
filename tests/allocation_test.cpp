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

template <typename F>
void expect_no_allocation(F&& log)
{
    const std::size_t bytes = bytes_in_use();
    const std::size_t count = g_allocations;
    log();
    const std::size_t count_after = g_allocations;
    const std::size_t bytes_after = bytes_in_use();
    EXPECT_EQ(count_after - count, 0u);
    EXPECT_EQ(bytes_after, bytes);
}

struct streamable {
    friend std::ostream& operator<<(std::ostream& os, streamable) { return os << "user type " << 1.25; }
};

template <typename Logger>
void log_everything(Logger& log)
{
    static const std::string long_text(5000, 'x');
    LOG_WARN(log, "static text");
    LOG_WARN(log, "{} {:.3f} {} {}", 42, 2.5, true, 'c');
    LOG_WARN(log, "{} {}", std::string_view{"view"}, long_text);
    LOG_WARN(log) << "int " << 42 << " double " << 2.5 << ' ' << streamable{};
    LOG_WARN(log) << long_text << 1.5 << long_text;
    LOG_DEBUG(log, "{}", long_text);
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
    log_everything(log); // initializes long_text
    cpplog::logger fresh{backend};

    expect_no_allocation([&] { log_everything(fresh); });
    EXPECT_GT(backend.bytes, 0u);
}

TEST(AllocationTest, NothingOnANewThread)
{
    line_counter backend;
    cpplog::logger log{backend};
    log_everything(log);

    std::jthread{[&] { expect_no_allocation([&] { log_everything(log); }); }}.join();
}

TEST(AllocationTest, NothingThroughTheGlobalCallback)
{
    std::size_t bytes = 0;
    cpplog::set_backend([&bytes](std::string_view line) { bytes += line.size(); });

    expect_no_allocation([] {
        LOG_WARN("x = {}", 1);
        LOG_WARN() << "x = " << 1;
    });

    cpplog::set_backend({});
    EXPECT_GT(bytes, 0u);
}

} // namespace
