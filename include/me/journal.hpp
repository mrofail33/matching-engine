#pragma once

#include <memory>
#include <vector>

#include "me/order_book.hpp"
#include "me/wire.hpp"

namespace me {
struct State {
    wire::Seq incoming = 1;
    wire::Seq outgoing = 1;
    wire::Seq commands = 0;
    wire::Seq reports = 0;
};

// One application session per database. Replaying the ordered command journal
// rebuilds FIFO queues and partially filled orders, including the order ID index.
class Journal {
public:
    Journal();
    ~Journal();
    State restore(OrderBook& book);
    void commit(const State& state, wire::Seq sequence, const std::string& command,
                const std::vector<wire::Packet>& replies);
    std::vector<wire::Packet> history(wire::Seq first, wire::Seq last);

private:
    struct Database;
    std::unique_ptr<Database> db_;
};
}  // namespace me
