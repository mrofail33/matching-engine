#pragma once

#include <atomic>
#include <functional>
#include <thread>

#include "me/order_book.hpp"
#include "me/spsc_queue.hpp"

namespace me {

// Runs an OrderBook on its own thread, fed through a lock-free queue.
//
// submit() must always be called from the same thread. The handler runs on the
// matching thread and must not throw.
class Engine {
public:
    using Handler = std::function<void(const Event&)>;

    explicit Engine(Handler handler);
    ~Engine();

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Blocks (yielding) while the queue is full, so no command is dropped.
    void submit(const Command& command);

    // Processes everything already submitted, then joins. Safe to call twice.
    void stop();

    // Only valid after stop().
    [[nodiscard]] const OrderBook& book() const { return book_; }

private:
    void run();

    OrderBook book_;
    Handler handler_;
    SpscQueue<Command, 1 << 16> queue_;
    std::atomic<bool> stopping_{false};
    std::thread worker_;  // Declared last: it starts after everything it uses exists.
};

}  // namespace me
