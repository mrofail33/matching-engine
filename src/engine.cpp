#include "me/engine.hpp"

#include <utility>
#include <vector>

namespace me {

Engine::Engine(Handler handler) : handler_(std::move(handler)), worker_([this] { run(); }) {}

Engine::~Engine() { stop(); }

void Engine::submit(const Command& command) {
    while (!queue_.try_push(command)) std::this_thread::yield();
}

void Engine::stop() {
    stopping_.store(true, std::memory_order_release);
    if (worker_.joinable()) worker_.join();
}

void Engine::run() {
    std::vector<Event> events;
    Command command;
    const auto process = [&] {
        events.clear();
        book_.apply(command, events);
        for (const Event& event : events) handler_(event);
    };
    while (true) {
        if (queue_.try_pop(command)) {
            process();
        } else if (stopping_.load(std::memory_order_acquire)) {
            // The producer may have pushed between the failed pop and the flag
            // check, so drain once more before leaving.
            while (queue_.try_pop(command)) process();
            return;
        } else {
            std::this_thread::yield();
        }
    }
}

}  // namespace me
