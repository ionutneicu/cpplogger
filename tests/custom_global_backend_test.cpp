// The global logger with a backend type named by CPPLOG_BACKEND.
#include <type_traits>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

// First, as a program that uses its own backend elsewhere would have it.
#include "custom_global_backend.h"

#include "cpplog.h"

namespace {

static_assert(std::is_same_v<cpplog::global_backend, cpplog_test_backend>);

TEST(CustomGlobalBackendTest, MacrosAndFacadeUseIt)
{
    LOG_WARN() << "macro";
    logger::error() << "facade";
    LOG_VERBOSE() << "below min_level";
    logger::verbose() << "below min_level";

    cpplog::global_logger().with_backend([](const cpplog_test_backend& backend) {
        EXPECT_THAT(backend.lines, ::testing::ElementsAre(::testing::HasSubstr("macro"), ::testing::HasSubstr("facade")));
    });
}

} // namespace
