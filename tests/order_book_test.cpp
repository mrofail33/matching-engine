#include "me/order_book.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <random>

namespace me {
namespace {

NewOrder limit(OrderId id, Side side, Price price, Quantity quantity) {
    return {id, side, OrderType::Limit, price, quantity};
}

class OrderBookTest : public ::testing::Test {
protected:
    std::vector<Event> submit(const NewOrder& order) {
        std::vector<Event> events;
        book.submit(order, events);
        return events;
    }
    std::vector<Event> cancel(OrderId id) {
        std::vector<Event> events;
        book.cancel(id, events);
        return events;
    }
    OrderBook book;
};

TEST_F(OrderBookTest, NonCrossingOrdersRest) {
    submit(limit(1, Side::Buy, 9900, 10));
    submit(limit(2, Side::Sell, 10100, 20));
    EXPECT_EQ(book.best_bid(), 9900);
    EXPECT_EQ(book.best_ask(), 10100);
    EXPECT_EQ(book.open_orders(), 2U);
}

TEST_F(OrderBookTest, TradesAtRestingPrice) {
    submit(limit(1, Side::Sell, 10000, 10));
    const auto events = submit(limit(2, Side::Buy, 10500, 10));
    ASSERT_EQ(events.size(), 2U);
    EXPECT_EQ(events[1].type, EventType::Trade);
    EXPECT_EQ(events[1].price, 10000);
    EXPECT_EQ(book.open_orders(), 0U);
}

TEST_F(OrderBookTest, BetterPriceTradesFirst) {
    submit(limit(1, Side::Sell, 10100, 10));
    submit(limit(2, Side::Sell, 10000, 10));
    EXPECT_EQ(submit(limit(3, Side::Buy, 10100, 10))[1].resting_id, 2U);
}

TEST_F(OrderBookTest, EarlierOrderTradesFirstAtSamePrice) {
    submit(limit(1, Side::Buy, 10000, 10));
    submit(limit(2, Side::Buy, 10000, 10));
    EXPECT_EQ(submit(limit(3, Side::Sell, 10000, 10))[1].resting_id, 1U);
}

TEST_F(OrderBookTest, PartialFillKeepsTimePriority) {
    submit(limit(1, Side::Buy, 10000, 10));
    submit(limit(2, Side::Buy, 10000, 10));
    submit(limit(3, Side::Sell, 10000, 4));
    const auto events = submit(limit(4, Side::Sell, 10000, 8));
    ASSERT_EQ(events.size(), 3U);
    EXPECT_EQ(events[1].resting_id, 1U);
    EXPECT_EQ(events[1].quantity, 6U);
    EXPECT_EQ(events[2].resting_id, 2U);
    EXPECT_EQ(events[2].quantity, 2U);
    EXPECT_EQ(book.quantity_at(Side::Buy, 10000), 8U);
}

TEST_F(OrderBookTest, UnfilledRemainderRests) {
    submit(limit(1, Side::Sell, 10000, 5));
    submit(limit(2, Side::Buy, 10000, 12));
    EXPECT_EQ(book.quantity_at(Side::Buy, 10000), 7U);
    EXPECT_FALSE(book.best_ask().has_value());
}

TEST_F(OrderBookTest, MarketOrderSweepsThenCancelsRemainder) {
    submit(limit(1, Side::Sell, 10000, 5));
    submit(limit(2, Side::Sell, 20000, 5));
    const auto events = submit({3, Side::Buy, OrderType::Market, 0, 12});
    ASSERT_EQ(events.size(), 4U);
    EXPECT_EQ(events[2].price, 20000);
    EXPECT_EQ(events[3].type, EventType::Cancelled);
    EXPECT_EQ(events[3].quantity, 2U);
    EXPECT_EQ(book.open_orders(), 0U);
}

TEST_F(OrderBookTest, IocRespectsLimitAndNeverRests) {
    submit(limit(1, Side::Sell, 10000, 5));
    submit(limit(2, Side::Sell, 10100, 5));
    const auto events = submit({3, Side::Buy, OrderType::Ioc, 10000, 10});
    ASSERT_EQ(events.size(), 3U);
    EXPECT_EQ(events[2].type, EventType::Cancelled);
    EXPECT_EQ(events[2].quantity, 5U);
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_EQ(book.best_ask(), 10100);
}

TEST_F(OrderBookTest, CancelRemovesOrderAndEmptyLevel) {
    submit(limit(1, Side::Buy, 10000, 10));
    EXPECT_EQ(cancel(1)[0].quantity, 10U);
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_EQ(cancel(1)[0].reason, RejectReason::UnknownOrder);
}

TEST_F(OrderBookTest, FilledOrderCannotBeCancelled) {
    submit(limit(1, Side::Buy, 10000, 10));
    submit(limit(2, Side::Sell, 10000, 10));
    EXPECT_EQ(cancel(1)[0].reason, RejectReason::UnknownOrder);
}

TEST_F(OrderBookTest, RejectsInvalidOrders) {
    submit(limit(1, Side::Buy, 10000, 10));
    EXPECT_EQ(submit(limit(1, Side::Buy, 10000, 10))[0].reason, RejectReason::DuplicateId);
    EXPECT_EQ(submit(limit(2, Side::Buy, 10000, 0))[0].reason, RejectReason::InvalidQuantity);
    EXPECT_EQ(submit(limit(3, Side::Buy, 0, 10))[0].reason, RejectReason::InvalidPrice);
    EXPECT_EQ(book.open_orders(), 1U);
}

// A deliberately slow book: one vector in arrival order, scanned every time.
// Simple enough to trust, so it serves as the reference for the real one.
class ReferenceBook {
public:
    std::vector<Event> apply(const Command& command) {
        std::vector<Event> out;
        if (const auto* c = std::get_if<CancelOrder>(&command)) {
            const auto it = find(c->id);
            if (it == orders_.end()) {
                out.push_back({.type = EventType::Rejected, .order_id = c->id, .reason = RejectReason::UnknownOrder});
            } else {
                out.push_back({.type = EventType::Cancelled, .order_id = it->id, .side = it->side,
                               .price = it->price, .quantity = it->quantity});
                orders_.erase(it);
            }
            return out;
        }
        NewOrder order = std::get<NewOrder>(command);
        out.push_back({.type = EventType::Accepted, .order_id = order.id, .side = order.side,
                       .price = order.price, .quantity = order.quantity});
        while (order.quantity > 0) {
            auto best = orders_.end();
            for (auto it = orders_.begin(); it != orders_.end(); ++it) {
                if (it->side == order.side) continue;
                const bool buy = order.side == Side::Buy;
                if (order.type != OrderType::Market && (buy ? it->price > order.price : it->price < order.price)) continue;
                if (best == orders_.end() || (buy ? it->price < best->price : it->price > best->price)) best = it;
            }
            if (best == orders_.end()) break;
            const Quantity traded = std::min(order.quantity, best->quantity);
            out.push_back({.type = EventType::Trade, .order_id = order.id, .resting_id = best->id,
                           .side = order.side, .price = best->price, .quantity = traded});
            order.quantity -= traded;
            best->quantity -= traded;
            if (best->quantity == 0) orders_.erase(best);
        }
        if (order.quantity > 0) {
            if (order.type == OrderType::Limit) {
                orders_.push_back(order);
            } else {
                out.push_back({.type = EventType::Cancelled, .order_id = order.id, .side = order.side,
                               .price = order.price, .quantity = order.quantity});
            }
        }
        return out;
    }
    [[nodiscard]] std::size_t size() const { return orders_.size(); }

private:
    std::vector<NewOrder>::iterator find(OrderId id) {
        return std::find_if(orders_.begin(), orders_.end(), [id](const NewOrder& o) { return o.id == id; });
    }
    std::vector<NewOrder> orders_;
};

TEST(OrderBookRandomized, MatchesReferenceModel) {
    constexpr int kSeeds = 20;
    constexpr OrderId kCommands = 5000;
    for (int seed = 0; seed < kSeeds; ++seed) {
        std::mt19937 rng(static_cast<unsigned>(seed));
        const auto pick = [&rng](int low, int high) { return std::uniform_int_distribution<int>(low, high)(rng); };
        OrderBook book;
        ReferenceBook reference;
        for (OrderId id = 1; id <= kCommands; ++id) {
            Command command;
            const int kind = pick(1, 100);
            if (kind <= 30) {
                command = CancelOrder{static_cast<OrderId>(pick(1, static_cast<int>(id)))};
            } else {
                const auto type = kind <= 85 ? OrderType::Limit : kind <= 93 ? OrderType::Ioc : OrderType::Market;
                command = NewOrder{id, pick(0, 1) ? Side::Buy : Side::Sell, type,
                                   type == OrderType::Market ? 0 : pick(9990, 10010),
                                   static_cast<Quantity>(pick(1, 50))};
            }
            std::vector<Event> events;
            book.apply(command, events);
            ASSERT_EQ(events, reference.apply(command)) << "seed " << seed << ", command " << id;
            ASSERT_EQ(book.open_orders(), reference.size());
        }
    }
}

}  // namespace
}  // namespace me
