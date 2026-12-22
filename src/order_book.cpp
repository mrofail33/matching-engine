#include "me/order_book.hpp"

#include <algorithm>
#include <iterator>

namespace me {
namespace {

bool acceptable(const NewOrder& order, Price price) {
    if (order.type == OrderType::Market) return true;
    return order.side == Side::Buy ? price <= order.price : price >= order.price;
}

}  // namespace

void OrderBook::apply(const Command& command, std::vector<Event>& out) {
    if (const auto* order = std::get_if<NewOrder>(&command)) {
        submit(*order, out);
    } else if (const auto* request = std::get_if<ReplaceOrder>(&command)) {
        replace(*request, out);
    } else {
        cancel(std::get<CancelOrder>(command).id, out);
    }
}

void OrderBook::submit(const NewOrder& order, std::vector<Event>& out) {
    auto reject = [&](RejectReason reason) {
        out.push_back({.type = EventType::Rejected, .order_id = order.id, .side = order.side,
                       .price = order.price, .quantity = order.quantity, .reason = reason});
    };
    if (order.quantity == 0) return reject(RejectReason::InvalidQuantity);
    if (order.type != OrderType::Market && order.price <= 0) return reject(RejectReason::InvalidPrice);
    if (index_.contains(order.id)) return reject(RejectReason::DuplicateId);

    out.push_back({.type = EventType::Accepted, .order_id = order.id, .side = order.side,
                   .price = order.price, .quantity = order.quantity});
    execute(order, out);
}

void OrderBook::execute(const NewOrder& order, std::vector<Event>& out) {
    Quantity remaining = order.quantity;
    const bool killed = order.type == OrderType::Fok &&
                        !(order.side == Side::Buy ? can_fill(order, asks_) : can_fill(order, bids_));
    if (!killed) {
        remaining = order.side == Side::Buy ? match(order, asks_, out) : match(order, bids_, out);
    }
    if (remaining == 0) return;

    if (order.type == OrderType::Limit) {
        if (order.side == Side::Buy) {
            rest(order, remaining, bids_);
        } else {
            rest(order, remaining, asks_);
        }
    } else {
        out.push_back({.type = EventType::Cancelled, .order_id = order.id, .side = order.side,
                       .price = order.price, .quantity = remaining});
    }
}

void OrderBook::cancel(OrderId id, std::vector<Event>& out) {
    const auto it = index_.find(id);
    if (it == index_.end()) {
        out.push_back({.type = EventType::Rejected, .order_id = id, .reason = RejectReason::UnknownOrder});
        return;
    }
    const Location location = it->second;
    const Quantity remaining =
        location.side == Side::Buy ? remove(location, bids_) : remove(location, asks_);
    index_.erase(it);
    out.push_back({.type = EventType::Cancelled, .order_id = id, .side = location.side,
                   .price = location.price, .quantity = remaining});
}

void OrderBook::replace(const ReplaceOrder& request, std::vector<Event>& out) {
    auto reject = [&](RejectReason reason) {
        out.push_back({.type = EventType::Rejected, .order_id = request.new_id, .resting_id = request.id,
                       .price = request.price, .quantity = request.quantity, .reason = reason});
    };
    // Validate everything first, so a rejected replace leaves the order untouched.
    const auto it = index_.find(request.id);
    if (it == index_.end()) return reject(RejectReason::UnknownOrder);
    if (request.quantity == 0) return reject(RejectReason::InvalidQuantity);
    if (request.price <= 0) return reject(RejectReason::InvalidPrice);
    if (request.new_id != request.id && index_.contains(request.new_id)) return reject(RejectReason::DuplicateId);

    const Location location = it->second;
    out.push_back({.type = EventType::Replaced, .order_id = request.new_id, .resting_id = request.id,
                   .side = location.side, .price = request.price, .quantity = request.quantity});
    index_.erase(it);

    RestingOrder& resting = *location.position;
    if (request.price == location.price && request.quantity <= resting.remaining) {
        Level& level = location.side == Side::Buy ? bids_.at(location.price) : asks_.at(location.price);
        level.total -= resting.remaining - request.quantity;
        resting = {request.new_id, request.quantity};
        index_.emplace(request.new_id, location);
        return;
    }
    if (location.side == Side::Buy) {
        remove(location, bids_);
    } else {
        remove(location, asks_);
    }
    execute({request.new_id, location.side, OrderType::Limit, request.price, request.quantity}, out);
}

template <typename Levels>
bool OrderBook::can_fill(const NewOrder& order, const Levels& opposite) {
    std::uint64_t available = 0;
    for (const auto& [price, level] : opposite) {
        if (!acceptable(order, price)) break;
        available += level.total;
        if (available >= order.quantity) return true;
    }
    return false;
}

template <typename Levels>
Quantity OrderBook::match(const NewOrder& order, Levels& opposite, std::vector<Event>& out) {
    Quantity remaining = order.quantity;

    while (remaining > 0 && !opposite.empty()) {
        const auto best = opposite.begin();
        const Price price = best->first;
        Level& level = best->second;

        if (!acceptable(order, price)) break;

        while (remaining > 0 && !level.orders.empty()) {
            RestingOrder& resting = level.orders.front();
            const Quantity traded = std::min(remaining, resting.remaining);
            remaining -= traded;
            resting.remaining -= traded;
            level.total -= traded;
            out.push_back({.type = EventType::Trade, .order_id = order.id, .resting_id = resting.id,
                           .side = order.side, .price = price, .quantity = traded});
            if (resting.remaining == 0) {
                index_.erase(resting.id);
                level.orders.pop_front();
            }
        }
        if (level.orders.empty()) opposite.erase(best);
    }
    return remaining;
}

template <typename Levels>
void OrderBook::rest(const NewOrder& order, Quantity remaining, Levels& own) {
    Level& level = own[order.price];
    level.orders.push_back({order.id, remaining});
    level.total += remaining;
    index_.emplace(order.id, Location{order.side, order.price, std::prev(level.orders.end())});
}

template <typename Levels>
Quantity OrderBook::remove(const Location& location, Levels& levels) {
    const auto it = levels.find(location.price);
    const Quantity remaining = location.position->remaining;
    it->second.total -= remaining;
    it->second.orders.erase(location.position);
    if (it->second.orders.empty()) levels.erase(it);
    return remaining;
}

std::optional<Price> OrderBook::best_bid() const {
    if (bids_.empty()) return std::nullopt;
    return bids_.begin()->first;
}

std::optional<Price> OrderBook::best_ask() const {
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->first;
}

std::uint64_t OrderBook::quantity_at(Side side, Price price) const {
    const auto total = [price](const auto& levels) -> std::uint64_t {
        const auto it = levels.find(price);
        return it == levels.end() ? 0 : it->second.total;
    };
    return side == Side::Buy ? total(bids_) : total(asks_);
}

}  // namespace me
