# C++20 matching engine

A Linux limit order book with two entry points. The command-line engine runs matching on a dedicated thread. The optional TCP gateway uses the same book and saves orders and execution reports in PostgreSQL before replying.

**Recovery test.** In a seeded run, the gateway processed 1,000 synthetic order requests across four forced process restarts. All 1,713 execution reports matched an uninterrupted command-line run after stripping transport headers. [Read the test](tests/gateway_test.py) or [walk through a client incident](docs/client-support.md).

Built with AI assistance. This single-instrument simulator is for local experiments.

## Run the in-memory engine

On Debian or Ubuntu, install a C++20 compiler, CMake 3.20 or newer and GoogleTest. CMake can fetch GoogleTest if it is missing. A build with `-DBUILD_TESTING=OFF` needs no test framework.

```bash
sudo apt install build-essential cmake git libgtest-dev
cmake -S . -B build
cmake --build build -j2
ctest --test-dir build --output-on-failure
./build/matching_engine < examples/session.txt
./build/engine_bench
```

The CLI accepts one order per line, using pipes in place of FIX delimiters. It adds framing when a line begins with `35=`. The parser passes commands to the matching thread using a bounded single-producer, single-consumer queue. Only the matching thread changes the book.

## Try the TCP gateway

Use Linux, Python 3.9+ and a local PostgreSQL instance. The following test command uses Debian's `pg_virtualenv` to create and remove a disposable cluster. Run it as a regular user. If you already have a dedicated test cluster, use its libpq environment variables and omit `pg_virtualenv`. The database role needs permission to create test databases.

```bash
sudo apt install postgresql postgresql-client postgresql-common libpq-dev python3
cmake -S . -B build-db -DBUILD_GATEWAY=ON -DTEST_GATEWAY_DB=ON -DCMAKE_BUILD_TYPE=Debug
cmake --build build-db -j2
pg_virtualenv ctest --test-dir build-db -V --output-on-failure
```

To see the reconnect example, start a fresh temporary cluster and gateway in one terminal.

```bash
pg_virtualenv bash -ec 'createdb engine_demo && PGDATABASE=engine_demo ./build-db/fix_gateway 9876'
```

In another terminal run `python3 examples/fix_client.py 9876`. The client posts a 100-share offer, reconnects, requests its original report, buys 40 shares and cancels the remaining 60. Stop the server with Ctrl+C. Start a fresh cluster to repeat this exact example.

For persistent runs, set `PGDATABASE` to a dedicated local database and run `./build-db/fix_gateway 9876`. The server creates schema `me_demo`, takes a PostgreSQL advisory lock and prints the next sequence numbers after recovery. Restart it with the same database to retain orders. Use port 0 to choose a free port.

## How the book works

- **Price-time priority.** The best price trades first. At the same price, the oldest order goes first. The resting order sets the trade price.
- **Order types.** Limit, market, immediate-or-cancel, fill-or-kill, cancel and limit replace.
- **Replacements.** Reducing size at the same price preserves priority. Increasing size or changing price re-enters the order. This can cause an immediate trade.
- **Data structures.** Two ordered maps store price levels in integer cents. Each level has a FIFO list. A hash table maps order IDs to list iterators.

| Operation | Cost |
|---|---|
| Read best bid or ask | O(1) |
| Insert at a price level | O(log price levels) |
| Cancel | O(1) average ID lookup plus O(log price levels) to find the level |
| Match one resting order | O(1) average |
| Check fill-or-kill liquidity | O(price levels scanned) |

## What survives a crash

The gateway has one event loop and one order book owner. It calls the book synchronously so that every commit corresponds to a single command. The original threaded CLI remains available for in-memory workloads.

1. The gateway validates a complete FIX frame and checks the incoming sequence.
2. The book produces events. One PostgreSQL transaction stores the command, its reports and the next sequence numbers.
3. After the commit, the gateway sends reports. A failed database operation stops the process. A failed socket write leaves committed reports available for replay.
4. On restart, the server rebuilds the book from the ordered journal and compares regenerated event bodies with the saved reports. It refuses to serve if they disagree.

See the [session profile and recovery guide](docs/client-support.md) for duplicate handling, replay, failure modes and debugging commands.

## Tests and measurements

- **40 GoogleTest cases** include a 100,000-command comparison against a simple reference model, concurrent delivery, FIX parsing, fragmentation, checksums and replay headers.
- **14 Python integration tests** open real loopback TCP connections and use separate PostgreSQL databases. CTest lists this group as one test. Cases include an interrupted transaction, duplicate delivery, a missing acknowledgment, a corrupt journal and restart recovery.
- [Verification notes](docs/client-support.md#verification) describe the sanitizer, Valgrind and GDB checks.

## Performance

The original in-memory benchmark used an AMD Ryzen 5 5600X, GCC 13 and an Ubuntu 24.04 Docker container on Windows. Each run replayed two million prepared commands. These ranges cover five runs and exclude FIX parsing, networking and database writes.

| Measured path | Commands per second |
|---|---|
| Order book alone | 8.4M to 9.3M |
| Queue and matching thread | 6.4M to 6.7M |

The single-thread median was 80 to 90 ns and the 99th percentile was 520 to 610 ns, including timer overhead. The durable gateway performs a database transaction per request and has different performance characteristics.

## Scope

The server binds to IPv4 loopback and serves one active client. It implements a documented subset of FIX 4.2 with simplified reports, numeric order IDs, one instrument and no TLS or authentication. Use synthetic data only. A replace quantity means the new open quantity. A closed order ID can be reused. Recovery replays the full history in memory. There is no broker connection, live trading or automated failover.
