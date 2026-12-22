#pragma once

#include <cstdint>
#include <variant>

namespace me {

using OrderId = std::uint64_t;
using Price = std::int64_t;  // Integer cents. Floating point would make price comparison unsafe.
using Quantity = std::uint32_t;

enum class Side : std::uint8_t { Buy, Sell };

enum class OrderType : std::uint8_t {
    Limit,   // Rests on the book if it does not fully fill.
    Market,  // Fills at any price; the remainder is cancelled.
    Ioc,     // Immediate-or-cancel: fills up to its limit price, then cancels.
    Fok,     // Fill-or-kill: fills completely at once, or cancels without trading.
};

struct NewOrder {
    OrderId id{};
    Side side{Side::Buy};
    OrderType type{OrderType::Limit};
    Price price{};  // Ignored for market orders.
    Quantity quantity{};
};

struct CancelOrder {
    OrderId id{};
};

// Changes a resting order. `quantity` is the new open quantity.
struct ReplaceOrder {
    OrderId id{};      // The order being replaced.
    OrderId new_id{};  // Its ID from now on; may equal `id`.
    Price price{};
    Quantity quantity{};
};

using Command = std::variant<NewOrder, CancelOrder, ReplaceOrder>;

enum class EventType : std::uint8_t { Accepted, Trade, Cancelled, Rejected, Replaced };

enum class RejectReason : std::uint8_t { None, DuplicateId, InvalidQuantity, InvalidPrice, UnknownOrder };

struct Event {
    EventType type{};
    OrderId order_id{};    // For trades, the incoming (aggressor) order.
    OrderId resting_id{};  // Trades: the resting order. Replaces: the previous ID.
    Side side{Side::Buy};  // Side of order_id.
    Price price{};         // Trades execute at the resting order's price.
    Quantity quantity{};   // Traded, accepted or cancelled quantity.
    RejectReason reason{RejectReason::None};

    bool operator==(const Event&) const = default;
};

}  // namespace me
