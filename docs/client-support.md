# Client support and recovery guide

These are reproducible simulations using the local matching engine. The examples describe this project's behavior.

## A client disconnected before receiving an acknowledgment

**Client question**

> Did you receive my order? I saw the connection close before the confirmation arrived.

**Suggested reply**

> I can check the order ID and the last confirmation you received. Please hold off on sending a new order while I look up the original. If it was accepted, I can replay the confirmation without submitting the order again.

**Check the journal**

Use the dedicated demo database. Query the original inbound sequence and compare its order ID with the client's request. In this example the order was message 2.

```sql
SELECT seq, replace(frame, chr(1), '|') AS original_order, first_out, report_count
FROM me_demo.commands WHERE seq = 2;

SELECT seq, sent_at, replace(body, chr(1), '|') AS report
FROM me_demo.outbox WHERE seq = 2;

SELECT next_in, next_out, commands, reports FROM me_demo.session_state;
```

The outbox stores reports before the socket write. Presence in the outbox proves a commit, not delivery. If the original report was sequence 2, log back in using the expected next inbound number and send a ResendRequest with `7=2|16=2`. The replay carries its original sequence and timestamp, with `43=Y` and a fresh sending time and checksum. Check the report type and status before confirming the outcome.

If the order is absent, check the original session sequence and any rejection. A missing database row alone cannot tell you whether the client sent a complete request. A new submission with a new sequence is a new business action.

## An order at the same price traded ahead of mine

Replay the sample with `./build/matching_engine < examples/priority.txt`. Two sell orders, 101 and 102, arrive at $50. The first becomes 103 after a size change. Buy order 104 then requests 50 shares.

| Replacement size | First sell order to fill | Reason |
|---|---|---|
| 150 | 102 | Increasing size moves 103 to the end of the queue |
| 100 | 103 | Keeping size preserves its position |
| 75 | 103 | Reducing size preserves its position |

Edit only tag 38 on the third line and start with an empty book each time. The simulator uses tag 375 as a local convention for the resting ID. Its reports are simplified and cannot be treated as a full trading venue's FIX dictionary.

## Session profile

Use SOH delimiters on TCP. The [example client](../examples/fix_client.py) calculates `BodyLength` and `CheckSum` independently. The receiver accepts partial reads and coalesced messages, with a 16 KiB body limit and printable ASCII fields. This profile disallows duplicate tags and repeating groups.

| Action | Supported behavior |
|---|---|
| Identify a session | Sender `CLIENT`, target `ENGINE`, positive tag 34 and UTC tag 52. Use seconds or milliseconds. |
| Log on | Send type A with 98=0, heartbeat 108 between 1 and 120 seconds and the exact expected sequence. On mismatch the logout gives the expected sequence. Automatic sequence resets are disabled. |
| Submit orders | Use D, F or G with numeric IDs. Tag 55 may be absent or DEMO. A replace uses the new remaining quantity. Tag 59 supports 0, 3 and 4 for limit orders. |
| Detect a dead peer | Send a heartbeat after one idle outbound interval. After 1.5 intervals without input send a TestRequest. The peer must echo tag 112 in a heartbeat within one further interval. |
| Close | A type 5 logout receives a logout response. After an unexpected disconnect the gateway accepts a new client and preserves counters. |
| Handle gaps | High inbound sequences trigger a resend request from the missing number to 0. Resend the complete suffix, including the high message. The gateway does not buffer it. |
| Suppress duplicates | A lower sequence with 43=Y and a valid 122 is ignored. An unflagged lower sequence ends the session. |
| Recover outbound reports | A type 2 request specifies inclusive tags 7 and 16. Zero means through the last sent sequence. Administrative ranges receive type 4 gap fills. Replaying a report does not change the next outbound number. |
| Accept a gap fill | Type 4 requires 43=Y, 122, 123=Y and a strictly higher 36, with at most 10,000 positions skipped in one step. |

This is a local subset. It does not implement session resets, dictionary-wide validation, time synchronization, trading-day rollover, multi-client permissions or exchange certification. The gateway requires a matching sequence on reconnect. Only one writer can use a database. Use the [FIX Trading Community session specification](https://www.fixtrading.org/wp-content/uploads/download-manager-files/FIX_Session_Layer_June_2020.pdf) for the broader protocol.

## Verification

Local Linux checks used GCC 14, PostgreSQL 16, GoogleTest 1.15.2 and synthetic data.

- The release and address/undefined-behavior sanitizer runs each passed 40 C++ cases and 14 integration cases. Local leak checks used Valgrind because the environment restricts LeakSanitizer's process tracing.
- The restart test uses seed 481, five batches of 200 requests and four forced gateway exits. All 1,713 normalized reports matched the uninterrupted CLI. The comparison removes session fields, keeps application tags and separately checks sequence continuity.
- A test constraint forced failure on the second report of a two-report transaction. The client received neither report. After restart the original sell order still had all 100 shares.
- The one-second heartbeat test exposed integer truncation when calculating a half interval. Storing the interval in milliseconds restored the heartbeat before the test request. The regression test checks the response and a subsequent timeout.
- Valgrind Memcheck 3.24 reported zero errors and zero bytes in use at exit on the C++ tests, CLI example, gateway demo and gateway restart.
- GDB 16.3 inspection of an offline diagnostic snapshot showed order 101 replaced by 103 at 150 shares, followed by a 50-share fill on resting order 102. Direct process tracing was unavailable in that environment.

### Repeat the checks

Use a debug build for the debugger. The GDB command below assumes a local machine where debugging a child process is permitted.

```bash
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug -DBUILD_GATEWAY=ON -DTEST_GATEWAY_DB=ON
cmake --build build-debug -j2
gdb -q -batch -x examples/priority.gdb ./build-debug/matching_engine
valgrind --error-exitcode=99 --leak-check=full ./build-debug/engine_tests
pg_virtualenv python3 tests/gateway_test.py ./build-debug/fix_gateway
cmake -S . -B build-san -DCMAKE_BUILD_TYPE=Debug -DBUILD_GATEWAY=ON -DTEST_GATEWAY_DB=ON -DSANITIZE=address,undefined
cmake --build build-san -j2
pg_virtualenv ctest --test-dir build-san --output-on-failure
```

To check memory during a live session, run the gateway under Valgrind in the first terminal of the README demo, then stop it with Ctrl+C after logout. Keep the PostgreSQL cluster running to inspect the same database or repeat startup.
