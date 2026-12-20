#include "xiascreen/buffer/spsc_ring_buffer.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <thread>

namespace works::dreamteam::xiascreen::buffer {
namespace {

TEST(SpscRingBufferTest, RespectsBoundedCapacityAndFifoOrdering) {
    SpscRingBuffer<int, 4> ring;
    EXPECT_TRUE(ring.empty());
    EXPECT_EQ(ring.max_items(), 3U);

    EXPECT_TRUE(ring.try_push(10));
    EXPECT_TRUE(ring.try_push(20));
    EXPECT_TRUE(ring.try_push(30));
    EXPECT_FALSE(ring.try_push(40)); // full

    EXPECT_EQ(ring.try_pop(), 10);
    EXPECT_TRUE(ring.try_push(40)); // wrapped around
    EXPECT_EQ(ring.try_pop(), 20);
    EXPECT_EQ(ring.try_pop(), 30);
    EXPECT_EQ(ring.try_pop(), 40);
    EXPECT_FALSE(ring.try_pop().has_value());
}

TEST(SpscRingBufferTest, ConcurrentProducerConsumerPreservesOrder) {
    constexpr std::uint64_t kCount = 50000;
    SpscRingBuffer<std::uint64_t, 256> ring;

    std::jthread producer([&] {
        for (std::uint64_t i = 0; i < kCount; ++i) {
            while (!ring.try_push(i)) {
                std::this_thread::yield();
            }
        }
    });

    std::uint64_t expected = 0;
    while (expected < kCount) {
        if (const auto item = ring.try_pop(); item.has_value()) {
            ASSERT_EQ(*item, expected);
            ++expected;
        } else {
            std::this_thread::yield();
        }
    }
}

} // namespace
} // namespace works::dreamteam::xiascreen::buffer
