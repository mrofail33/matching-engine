// Replays a fixed, seeded command stream. Order: throughput of the book alone,
// throughput through the queue and matching thread, then per-command latency.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <random>
#include <vector>

#include "me/engine.hpp"

namespace {

using Clock = std::chrono::steady_clock;

std::vector<me::Command> make_commands(std::size_t count) {
    std::mt19937_64 rng(42);
    std::uniform_int_distribution<int> percent(1, 100), offset(-5, 50), quantity(1, 100), age(1, 2000);
    std::vector<me::Command> commands;
    commands.reserve(count);
    for (me::OrderId id = 1; id <= count; ++id) {
        const int kind = percent(rng);
        const auto side = percent(rng) <= 50 ? me::Side::Buy : me::Side::Sell;
        if (kind <= 40) {
            const auto back = static_cast<me::OrderId>(age(rng));
            commands.emplace_back(me::CancelOrder{id > back ? id - back : 1});
        } else if (kind <= 90) {
            const me::Price price = side == me::Side::Buy ? 10000 - offset(rng) : 10000 + offset(rng);
            commands.emplace_back(me::NewOrder{id, side, me::OrderType::Limit, price,
                                               static_cast<me::Quantity>(quantity(rng))});
        } else {
            commands.emplace_back(me::NewOrder{id, side, me::OrderType::Market, 0,
                                               static_cast<me::Quantity>(quantity(rng))});
        }
    }
    return commands;
}

double millions_per_second(std::size_t count, Clock::duration elapsed) {
    return static_cast<double>(count) / std::chrono::duration<double>(elapsed).count() / 1e6;
}

double median(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

}  // namespace

int main() {
    constexpr std::size_t kCommands = 2'000'000;
    constexpr int kRuns = 5;
    const auto commands = make_commands(kCommands);

    std::vector<double> direct, threaded;
    std::size_t trades = 0, open_orders = 0;
    for (int run = 0; run < kRuns; ++run) {
        {
            me::OrderBook book;
            std::vector<me::Event> events;
            trades = 0;
            const auto start = Clock::now();
            for (const auto& command : commands) {
                events.clear();
                book.apply(command, events);
                for (const auto& event : events) trades += event.type == me::EventType::Trade;
            }
            direct.push_back(millions_per_second(kCommands, Clock::now() - start));
            open_orders = book.open_orders();
        }
        {
            std::size_t count = 0;
            me::Engine engine([&count](const me::Event& event) { count += event.type == me::EventType::Trade; });
            const auto start = Clock::now();
            for (const auto& command : commands) engine.submit(command);
            engine.stop();
            threaded.push_back(millions_per_second(kCommands, Clock::now() - start));
            if (count != trades) return std::puts("trade counts differ"), 1;
        }
    }

    me::OrderBook book;
    std::vector<me::Event> events;
    std::vector<long long> nanos;
    nanos.reserve(kCommands);
    for (const auto& command : commands) {
        events.clear();
        const auto start = Clock::now();
        book.apply(command, events);
        nanos.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
    }
    std::sort(nanos.begin(), nanos.end());

    std::printf("commands: %zu, trades: %zu, open at end: %zu, median of %d runs\n", kCommands, trades, open_orders, kRuns);
    std::printf("book only:        %.2f M commands/s\n", median(direct));
    std::printf("queue + thread:   %.2f M commands/s\n", median(threaded));
    std::printf("latency p50/p99:  %lld / %lld ns (includes clock overhead)\n", nanos[kCommands / 2], nanos[kCommands * 99 / 100]);
}
