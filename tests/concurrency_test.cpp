#include <gtest/gtest.h>

#include <thread>
#include <vector>

#include "me/engine.hpp"
#include "me/spsc_queue.hpp"

namespace me {
namespace {

TEST(SpscQueue, ReportsFullAndEmpty) {
    SpscQueue<int, 2> queue;
    int value = 0;
    EXPECT_FALSE(queue.try_pop(value));
    EXPECT_TRUE(queue.try_push(1));
    EXPECT_TRUE(queue.try_push(2));
    EXPECT_FALSE(queue.try_push(3));
    EXPECT_TRUE(queue.try_pop(value));
    EXPECT_EQ(value, 1);
    EXPECT_TRUE(queue.try_push(3));
}

TEST(SpscQueue, KeepsOrderAcrossThreads) {
    constexpr int kCount = 200'000;
    SpscQueue<int, 64> queue;  // Small, so both the full and empty paths run often.
    std::thread producer([&queue] {
        for (int i = 0; i < kCount; ++i) {
            while (!queue.try_push(i)) std::this_thread::yield();
        }
    });
    int mismatches = 0;
    for (int expected = 0; expected < kCount; ++expected) {
        int value = -1;
        while (!queue.try_pop(value)) std::this_thread::yield();
        mismatches += value != expected;
    }
    producer.join();
    EXPECT_EQ(mismatches, 0);
}

TEST(Engine, ThreadedResultMatchesDirectBook) {
    std::vector<Command> commands;
    for (OrderId id = 1; id <= 100'000; ++id) {
        if (id % 5 == 0) {
            commands.emplace_back(CancelOrder{id - 3});
        } else {
            commands.emplace_back(NewOrder{id, id % 2 ? Side::Buy : Side::Sell, OrderType::Limit,
                                           static_cast<Price>(10000 + (id * 7919) % 21), static_cast<Quantity>(1 + id % 40)});
        }
    }
    OrderBook book;
    std::vector<Event> expected;
    for (const Command& command : commands) book.apply(command, expected);

    std::vector<Event> actual;
    Engine engine([&actual](const Event& event) { actual.push_back(event); });
    for (const Command& command : commands) engine.submit(command);
    engine.stop();

    EXPECT_EQ(actual, expected);
    EXPECT_EQ(engine.book().open_orders(), book.open_orders());
}

TEST(Engine, StopIsIdempotent) {
    int events = 0;
    Engine engine([&events](const Event&) { ++events; });
    engine.submit(NewOrder{1, Side::Buy, OrderType::Limit, 100, 1});
    engine.stop();
    engine.stop();
    EXPECT_EQ(events, 1);
}

}  // namespace
}  // namespace me
