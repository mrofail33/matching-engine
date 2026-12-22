# Matching Engine

A limit order book and matching engine in C++20 for Linux. Orders arrive as FIX 4.2 messages, cross a lock-free queue to a dedicated matching thread, and come back as execution reports.

Built with AI assistance.

## Run it

```bash
sudo apt install build-essential cmake git
cmake -S . -B build && cmake --build build -j
ctest --test-dir build --output-on-failure
./build/matching_engine < examples/session.txt
./build/engine_bench
```

On Windows, start Docker Desktop and open a Linux shell in this folder, then run the commands above without `sudo` (run `apt update` first):

```powershell
docker run --rm -it -v "${PWD}:/app" -w /app ubuntu:24.04 bash
```

## How it works

```
FIX text -> parser -> SPSC queue -> matching thread (OrderBook) -> execution reports
            (input thread)          (sole owner of the book)
```

- **Price-time priority.** Best price trades first; at the same price, the oldest order trades first. Trades execute at the resting order's price.
- **Order types.** Limit, market, immediate-or-cancel and fill-or-kill, plus cancel and replace requests.
- **Replace rules.** Lowering the quantity at the same price keeps an order's place in line. Changing the price or raising the quantity sends it to the back, and it may trade immediately.
- **Prices are integer cents**, so comparisons are exact.
- **One thread owns the book.** The book needs no locks; only the queue is shared.

| Operation | Cost |
|---|---|
| Best bid or ask | O(1) |
| Add an order | O(log price levels) |
| Cancel an order | O(1) lookup, plus O(log price levels) to find its level |
| Each fill | O(1) average |
| Fill-or-kill check | O(price levels scanned) |

## Tests

30 tests, including one that replays 100,000 random commands of every type (20 seeds) against a slow, simple reference book and compares every event. The suite also passes under AddressSanitizer, UndefinedBehaviorSanitizer and ThreadSanitizer:

```bash
cmake -S . -B build-tsan -DSANITIZE=thread && cmake --build build-tsan -j && ctest --test-dir build-tsan
```

If ThreadSanitizer stops with "unexpected memory mapping", run `sudo sysctl vm.mmap_rnd_bits=28` first. Some newer kernels need it with GCC 13.

## Performance

Range over five benchmark runs on a Ryzen 5 5600X, in an Ubuntu 24.04 Docker container on Windows (GCC 13, Release build). Each run replays 2 million commands. Your numbers will differ.

| | Commands per second |
|---|---|
| Order book alone | 8.4M to 9.3M |
| Through the queue and matching thread | 6.4M to 6.7M |

On one thread, a command took 80 to 90 ns at the median and 520 to 610 ns at the 99th percentile, including timer overhead. FIX parsing is not part of these figures.

## Limits

In a replace, the quantity is the new open quantity, not the FIX total including earlier fills. One instrument, no persistence, no network layer, and no FIX session handling (logon, heartbeats, resends). Order IDs must be numeric, and an ID can be reused once its order is closed. Execution reports carry a simplified set of fields.
