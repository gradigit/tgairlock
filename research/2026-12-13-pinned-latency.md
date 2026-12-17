# Warm MCP reads with worker verification

2026-12-13 · macOS 27.2.1 arm64 · release binaries · same UID · synthetic data

The [stdio probe](../tests/read_probe.py) prepares a fresh numeric request ID before timing each write, flush and complete response line. It checks the echoed ID and compares the remaining bytes against validated responses after timing. The bridge verifies the [worker hash](../tests/worker_identity.py) when opening the connection. Startup, host inference, Telegram network calls and cold reconnects are outside the timed interval.

Run from fish after the [build](../docs/operator-guide.md#build-and-verify).

```fish
cd ~/Projects/tgairlock
python3 tests/latency.py
python3 tests/concurrent_reads.py
python3 tests/concurrent_reads.py --native
```

[Steady reads](../tests/latency.py) and [concurrent edits](../tests/concurrent_reads.py) use three trials of 10,000 reads per client. Pass requires every warm trial to meet p50 ≤ 50 µs and p99 ≤ 250 µs. The scripts record all timing misses before exiting unsuccessfully. The edits harness also checks both responses at synchronization points and denial after revocation. The simulator alternates between 19 and 20 rows in this harness. Native replay always returns 20.

| Run time | Worker | Clients | p50 µs | p99 µs | Max µs | Passed |
|---|---|---:|---:|---:|---:|---:|
| 090733 | Simulator steady | 1 | 14.71–15.38 | 25.54–38.71 | 337.88 | 3/3 |
| 090733 | Native steady | 1 | 14.50–14.71 | 22.58–23.08 | 92.38 | 3/3 |
| 090737 | Simulator edits | 1 | 11.92–12.13 | 22.29–26.17 | 174.08 | 3/3 |
| 090737 | Simulator edits | 4 | 24.50–30.71 | 65.00–71.63 | 1064.33 | 12/12 |
| 090739 | Native edits | 1 | 11.88–12.58 | 20.75–30.08 | 322.63 | 3/3 |
| 090739 | Native edits | 4 | 23.46–27.71 | 64.67–70.46 | 767.75 | 12/12 |
| 090750 | Native edits under load | 1 | 27.63–28.29 | 46.75–63.46 | 3519.38 | 3/3 |
| 090750 | Native edits under load | 4 | 31.25–32.42 | 66.75–199.42 | 7971.42 | 12/12 |
| 090753 | Native edits under load | 1 | 27.25–28.50 | 51.50–55.29 | 575.79 | 3/3 |
| 090753 | Native edits under load | 4 | 31.63–33.83 | 76.13–220.38 | 9487.13 | 12/12 |

For the two loaded runs, four separate Python processes continuously polled the monotonic clock. All four remained alive through both runs and were terminated afterward. This does not reproduce every [previous build workload](2026-12-13-slow-reader.md). No runtime optimization was made in this measurement change.

After 10 ms sleeps, 100 steady calls had median/max 76.04/194.58 µs on the simulator and 65.21/125.67 µs on native replay. These short pauses do not exercise machine sleep or wake.
