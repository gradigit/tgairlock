# Concurrent MCP reads during edits · 2026-12-13

[Harness](../tests/concurrent_reads.py) · macOS 27.2.1 arm64 · release binaries · same UID · synthetic messages

One independent Python process per client times a complete stdio request and response from a warm MCP adapter. Each trial makes 10,000 calls per client. The coordinator alternates edits and deletions roughly every 5 ms. A valid response is one of two byte-for-byte reference frames, with 19 or 20 messages. Both reference frames are checked against the expected text and structured JSON. Every client must observe both states. The second run also demands the exact current state from every client after explicit update barriers between trials. Both runs check denial after revocation.

| Run | Clients | Trial | p50 range µs | p99 range µs | Worst µs |
|---|---:|---:|---:|---:|---:|
| Native build concurrent | 1 | 1–3 | 25.5–30.0 | 105.5–203.0 | 7092.5 |
| Native build concurrent | 4 | 1–3 | 57.5–59.1 | 197.9–256.1 | 2607.6 |
| After build | 1 | 1–3 | 21.5–25.5 | 43.2–57.3 | 576.7 |
| After build | 4 | 1 | 45.4–45.9 | 107.7–119.5 | 1020.1 |
| After build | 4 | 2 | 44.5–45.1 | 164.3–166.3 | 2222.0 |
| After build | 4 | 3 | 52.8–53.0 | 146.9–157.2 | 1379.8 |

Both runs passed response checks across 150,000 timed calls each. The four-client median exceeded 50 µs in the last post-build trial and every concurrent-build trial. The 250 µs p99 target was exceeded for two clients in the third concurrent-build trial. System load was uncontrolled. The difference cannot establish causation. These timings exclude model, network and Telegram work. They do not verify cross-user performance, identical 20-row payloads, sleep recovery or power consumption.

Reproduce from a built checkout using fish.

```fish
cd ~/Projects/tgairlock
uv run --no-project --with ninja sh check.sh
python3 tests/concurrent_reads.py
```

The harness prints its local results directory. Original run suffixes were `concurrent-20261213-062922` and `concurrent-20261213-062943`.

## Native reader and bridge follow-up · 2026-12-13

The [latency harness](../tests/latency.py) now runs a second set through the native reader in offline replay. Its 5,497-byte response contains 20 visible rows, both MCP output formats and partial coverage. The harness checks exact results, then applies an edit, deletion and revocation. The benchmark uses the release bridge, one local UID and synthetic TDLib updates. No network or model work is timed.

Each range below spans three 10,000-call trials. The 10 ms idle column is the median of a separate 100-call sample. Conditions varied, especially after builds.

| Configuration | Warm p50 µs | Warm p99 µs | Idle p50 µs |
|---|---:|---:|---:|
| Native initial | 67.9–80.2 | 231.3–1103.1 | 145.8 |
| Native cached | 38.0–42.7 | 132.3–155.0 | 129.7 |
| Native cached with new bridge | 28.6–29.4 | 75.3–84.9 | 105.0 |
| Simulator with new bridge | 37.8–39.1 | 102.8–162.0 | 88.8 |

To isolate the cache change, the same new bridge ran the original replay reader, the cached reader twice, then the original reader again. Across six warm trials per version, the original p50 ranged from 31.8 to 32.3 µs and the cached p50 from 26.6 to 28.1 µs. The p99 ranges overlapped. The cached version had an individual 1,410 µs outlier. This comparison supports a median improvement from caching. It cannot attribute the full difference in the earlier runs to either change.

The four-client [concurrency harness](../tests/concurrent_reads.py) still targets the simulator with edits and deletions. Before the changes, client medians ranged from 62.4 to 70.5 µs with p99 from 224.4 to 316.3 µs. Afterwards medians were 66.8–69.0 µs with p99 from 192.6 to 266.4 µs. All four clients exceeded 50 µs median in all three trials and exceeded 250 µs p99 in the last trial. All client response and revocation checks passed. The single-client native result cannot establish four-client, cross-user or wake performance.

Local run directories under `build/runs` include `latency-20261213-071120`, `latency-20261213-071149`, `latency-20261213-071320`, `ab-native-20261213-071340`, `concurrent-20261213-071036` and `concurrent-20261213-071325`.

## Bridge liveness and concurrent native replay · 2026-12-13

The previous bridge used zero-timeout `poll` before every negotiated request. On an idle connected Unix stream socket, three alternating trials of 100,000 checks each measured 6.31–6.69 µs average per poll and 0.18–0.19 µs per one-byte nonblocking peek. The [new bridge](../src/bridge.cpp) checks that the socket is still connected and empty. It repeats the handshake only before transmitting a request. The [cut-response test](../tests/restart.py) accepts an outbound proposal, sends a partial reply and closes the connection while keeping the listener available. The bridge must exit without reconnecting or returning partial output.

The [concurrency harness](../tests/concurrent_reads.py) now accepts `--native`. It starts a separate native replay reader and toggles the visible text of one message between two versions. Each of four clients reads 20 messages 10,000 times per trial. All must see both versions, agree after barriers, and lose access after revocation. The simulator still alternates edits and deletions with 19 or 20 rows. The two workloads measure different update paths.

| Configuration | Four-client p50 range µs | Four-client p99 range µs | Client trials over either target |
|---|---:|---:|---:|
| Simulator before bridge change | 37.0–44.3 | 106.0–124.9 | 0/12 |
| Simulator after bridge change | 29.5–32.0 | 70.2–81.1 | 0/12 |
| Simulator repeat | 44.9–46.3 | 88.6–228.7 | 0/12 |
| Native replay after bridge change | 46.3–49.0 | 205.4–281.9 | 4/12 |

The baseline was already faster than the earlier same-day run. These are sequential samples on an active Mac. They cannot establish a stable end-to-end speedup under arbitrary load. See local logs under `build/runs` for `bridge-20261213-071439`, `concurrent-20261213-071439`, `concurrent-20261213-071517`, `concurrent-20261213-071623` and `concurrent-native-20261213-071620`.

### SQLite statement reuse

The history projection now keeps the upsert and row-count statements per connection and clears their bindings between operations. The [direct benchmark](../tests/history_latency.cpp) runs 10,000 edit cycles per trial on 20 records. Each cycle removes a body, restores the edited text and reads the complete page. It verifies both the expected text and absence of its predecessor. The measured interval excludes assertion checks on the returned page. Compile from the repo root in fish with Xcode Command Line Tools installed.

```fish
cd ~/Projects/tgairlock
mkdir -p build/release
and clang++ -std=c++23 -O3 -DNDEBUG -Isrc -Itests tests/history_latency.cpp src/history.cpp src/policy.cpp -lsqlite3 -o build/release/history_latency
and build/release/history_latency
```

The output columns are p50, p95, p99 and maximum in µs. The old implementation from `293f435a` and the new one ran in before/after/after/before order for three trials each time. Old medians ranged from 144.5 to 172.2 µs. New medians ranged from 101.3 to 109.3 µs. Both versions suffered long stalls on this busy Mac. See `build/runs/bridge-20261213-071439/history.txt`.

| Final workload | p50 range µs | p95 range µs | p99 range µs | Worst µs | Client trials over either target |
|---|---:|---:|---:|---:|---:|
| Native, one client, no edits | 26.2–36.2 | 55.9–81.0 | 90.4–230.0 | 79,110.8 | 0/3 |
| Native, one client, edits | 29.0–33.5 | 57.1–75.6 | 115.1–250.6 | 3,357.0 | 1/3 |
| Native, four clients, edits | 49.7–52.5 | 95.0–180.3 | 290.6–709.2 | 41,188.3 | 12/12 |
| Simulator, four clients, edits and deletes | 47.3–51.5 | 94.3–148.7 | 266.7–426.2 | 11,423.5 | 12/12 |

After 10 ms idle gaps, native p50 was 100.7 µs and p99 was 179.1 µs across 100 requests. All response equivalence and revocation checks passed. Final logs are `concurrent-native-20261213-071815`, `concurrent-20261213-071819` and `latency-20261213-071822` under `build/runs`. System load varied and the direct test still includes scheduling time. The result supports faster median local edits. Sustained four-client performance remains unverified, especially under load.
