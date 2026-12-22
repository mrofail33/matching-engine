#pragma once

#include <chrono>
#include <functional>

#include "me/journal.hpp"

namespace me {

// Connection-local liveness, database-scoped sequence numbers and order book.
class Session {
public:
    using Clock = std::chrono::steady_clock;
    using Send = std::function<void(const std::string&)>;
    Session(Journal& journal, State& state, OrderBook& book, Send send);
    bool receive(const std::string& frame);
    bool tick(Clock::time_point now);

private:
    void publish(std::string body, wire::Seq next_in);
    void replay(wire::Seq begin, wire::Seq end);
    void order(const wire::Message& msg, const std::string& frame);

    Journal& journal_;
    State& state_;
    OrderBook& book_;
    Send send_;
    bool logged_in_ = false;
    std::chrono::milliseconds interval_{5000};
    Clock::time_point received_ = Clock::now();
    Clock::time_point sent_ = received_;
    Clock::time_point probe_at_{};
    std::string probe_;
};
}  // namespace me
