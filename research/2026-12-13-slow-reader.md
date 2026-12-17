# Revocation during a stalled MCP response · 2026-12-13

[Stalled-client test](../tests/slow_reader.py) · [worker IPC](../src/ipc.hpp) · [request handler](../src/rpc.hpp) · macOS 27.2.1 arm64 · synthetic data · same UID

The worker holds its shared delivery lock through the last socket write. The owner needs exclusive access to revoke. A per-call send timeout allowed partial writes to extend the stall. The simulator took 3,935.7 ms to acknowledge revocation on the previous build. A trial using only the per-call nonblocking flag still took 1,934.5 ms. The final version makes accepted descriptors nonblocking, waits for read readiness outside the lock and allows 50 ms per entire reply before closing a stalled socket. OS scheduling and request processing can extend observed times.

## Revocation test

One healthy agent first checks a 20-message page. A second client pipelines history requests and stops reading. The test waits for over 4 KiB of queued replies, pauses 20 ms, requests revocation, checks denial on the healthy connection and verifies that the stalled connection closes. The 500 ms regression threshold includes saturation time. Bytes already handed to the kernel cannot be recalled.

An earlier test sent the entire batch with a 50 ms timeout. Two simulator trials hit a broken pipe when the worker evicted the client before the test finished writing. The final test submits one nonblocking batch and verifies how much was queued before starting the revocation timer.

| Final test | Trials | Revocation acknowledgment, ms | Including saturation, ms | Threshold failures |
|---|---:|---:|---:|---:|
| Native baseline | 3 | 3977.3–3979.8 | 4001.9–4003.5 | 3 |
| Native candidate | 10 | 26.0–41.4 | 50.7–73.9 | 0 |
| Simulator candidate | 10 | 29.4–47.0 | 54.4–79.3 | 0 |

## Warm reads with concurrent edits

The [concurrency harness](../tests/concurrent_reads.py) checked two exact possible responses during edits, both states at explicit barriers and denial after revocation. Each run includes three 10,000-call trials per client at one and four clients, 150,000 timed requests in total. The paired runs used the same release bridge and TDLib libraries. Only the native reader was rebuilt from the baseline. Times identify local run directories. Failures count client trials over 50 µs p50 or 250 µs p99. The first three runs were exploratory. The next four ran during other build work and the last four after it completed.

| Time | Reader | Clients | p50 µs | p95 µs | p99 µs | Worst µs | Failures |
|---|---|---:|---:|---:|---:|---:|---:|
| 081319 | Baseline | 1 | 23.3–23.5 | 48.0–57.0 | 106.4–174.7 | 7546.3 | 0/3 |
| 081319 | Baseline | 4 | 48.9–55.5 | 85.4–206.0 | 275.1–567.1 | 13349.7 | 12/12 |
| 081529 | Candidate | 1 | 40.0–50.0 | 339.5–561.6 | 1704.5–2855.3 | 69668.2 | 3/3 |
| 081529 | Candidate | 4 | 51.8–62.0 | 139.8–497.8 | 465.8–2291.7 | 91853.2 | 12/12 |
| 081552 | Candidate | 1 | 49.6–55.4 | 214.8–383.6 | 821.8–1734.8 | 26867.0 | 3/3 |
| 081552 | Candidate | 4 | 62.5–79.3 | 343.3–869.8 | 1131.8–4439.6 | 39234.8 | 12/12 |
| 081710 | Baseline | 1 | 41.5–43.3 | 96.0–133.8 | 480.9–603.8 | 8854.5 | 3/3 |
| 081710 | Baseline | 4 | 54.0–59.9 | 135.5–215.0 | 520.5–659.0 | 13941.5 | 12/12 |
| 081717 | Candidate | 1 | 43.0–44.1 | 175.7–218.5 | 823.0–1108.4 | 13318.8 | 3/3 |
| 081717 | Candidate | 4 | 58.2–67.1 | 218.3–271.2 | 656.3–940.9 | 50465.9 | 12/12 |
| 081724 | Candidate | 1 | 42.3–46.2 | 66.8–99.7 | 352.6–468.7 | 6531.9 | 3/3 |
| 081724 | Candidate | 4 | 52.7–61.1 | 167.5–228.9 | 532.0–706.5 | 24259.3 | 12/12 |
| 081729 | Baseline | 1 | 44.0–46.7 | 93.1–162.8 | 463.8–957.7 | 11626.3 | 3/3 |
| 081729 | Baseline | 4 | 63.3–77.6 | 257.9–448.6 | 837.0–1545.9 | 41685.8 | 12/12 |
| 081909 | Baseline | 1 | 36.7–40.2 | 67.7–157.5 | 355.5–742.1 | 15774.2 | 3/3 |
| 081909 | Baseline | 4 | 47.5–52.8 | 108.0–163.8 | 419.5–581.8 | 25727.8 | 12/12 |
| 081914 | Candidate | 1 | 27.2–44.5 | 64.3–169.2 | 139.2–795.9 | 25568.3 | 1/3 |
| 081914 | Candidate | 4 | 39.2–46.9 | 63.3–72.4 | 81.0–150.3 | 749.3 | 0/12 |
| 081917 | Candidate | 1 | 16.1–18.0 | 18.3–20.8 | 26.9–32.9 | 272.0 | 0/3 |
| 081917 | Candidate | 4 | 32.7–36.0 | 58.2–61.0 | 74.6–81.6 | 274.1 | 0/12 |
| 081919 | Baseline | 1 | 11.2–17.5 | 17.1–20.0 | 23.8–27.5 | 163.8 | 0/3 |
| 081919 | Baseline | 4 | 36.6–41.0 | 61.7–69.1 | 89.2–145.2 | 1070.3 | 0/12 |

All 1,650,000 timed reads passed the response checks. The final two candidate runs met both targets in 24 of 24 four-client trials and five of six single-client trials. The baseline also improved sharply between runs. System load was uncontrolled, so these measurements do not establish a general speedup or sustained compliance. This exercise excludes cross-user IPC, real accounts and post-wake latency.

Repeat from fish after the [prerequisites](../docs/operator-guide.md).

```fish
cd ~/Projects/tgairlock
uv run --no-project --with ninja sh check.sh
and uv run --no-project --with ninja sh native/build.sh
and python3 tests/slow_reader.py build/native/td_reader build/release/tgairlock --native
and python3 tests/concurrent_reads.py --native
```
