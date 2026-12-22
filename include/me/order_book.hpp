#pragma once

#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

#include "me/types.hpp"

namespace me {

// Single-instrument limit order book with price-time priority.
//
// Not thread-safe by design: exactly one thread owns a book. See Engine for
// how commands from another thread reach it.
class OrderBook {
public:
    // Applies a command and appends the resulting events to `out`.
    void apply(const Command& command, std::vector<Event>& out);

    void submit(const NewOrder& order, std::vector<Event>& out);
    void cancel(OrderId id, std::vector<Event>& out);

    // Lowering the quantity at the same price keeps time priority. Any other
    // change sends the order to the back of the queue, and it may trade.
    void replace(const ReplaceOrder& request, std::vector<Event>& out);

    [[nodiscard]] std::optional<Price> best_bid() const;
    [[nodiscard]] std::optional<Price> best_ask() const;
    [[nodiscard]] std::uint64_t quantity_at(Side side, Price price) const;
    [[nodiscard]] std::optional<Side> side_of(OrderId id) const {
        const auto it = index_.find(id);
        if (it == index_.end()) return std::nullopt;
        return it->second.side;
    }
    [[nodiscard]] std::size_t open_orders() const { return index_.size(); }

private:
    struct RestingOrder {
        OrderId id;
        Quantity remaining;
    };

    struct Level {
        std::list<RestingOrder> orders;  // Front is oldest, so it trades first.
        std::uint64_t total{};
    };

    // Both maps are ordered so that begin() is the best price.
    using Bids = std::map<Price, Level, std::greater<>>;
    using Asks = std::map<Price, Level, std::less<>>;

    // Where a resting order lives. std::list iterators stay valid when other
    // elements are erased, which is what makes this index safe to keep.
    struct Location {
        Side side;
        Price price;
        std::list<RestingOrder>::iterator position;
    };

    // Matches an already validated order, then rests or cancels the remainder.
    void execute(const NewOrder& order, std::vector<Event>& out);

    // Whether `opposite` holds enough acceptable quantity to fill all of `order`.
    template <typename Levels>
    static bool can_fill(const NewOrder& order, const Levels& opposite);

    template <typename Levels>
    Quantity match(const NewOrder& order, Levels& opposite, std::vector<Event>& out);

    template <typename Levels>
    void rest(const NewOrder& order, Quantity remaining, Levels& own);

    template <typename Levels>
    Quantity remove(const Location& location, Levels& levels);

    Bids bids_;
    Asks asks_;
    std::unordered_map<OrderId, Location> index_;
};

}  // namespace me
