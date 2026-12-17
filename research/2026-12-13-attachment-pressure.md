# Attachment queue pressure · 2026-12-13

The [release workload](../tests/attachment_budget.cpp) submits 24 drafts, each containing 10 MiB of synthetic bytes. It alternates between two in-memory outboxes in one process. No proposals are delivered. The baseline used and the candidate used the shared [attachment reservations](../src/attachment_budget.hpp). Five paired runs used the same standalone driver, built with C++23 and -O3 against each revision's release libraries. The checked-in test also asserts the candidate admission count and the original approval fingerprints.

| Pair | Before peak RSS, bytes | After peak RSS, bytes | Before first 12, ms | After first 12, ms |
|---|---:|---:|---:|---:|
| 1 | 276938752 | 150667264 | 173 | 159 |
| 2 | 276889600 | 150667264 | 170 | 160 |
| 3 | 276955136 | 150716416 | 169 | 169 |
| 4 | 276955136 | 150700032 | 175 | 165 |
| 5 | 276889600 | 150667264 | 170 | 161 |

The baseline accepted all 24. The candidate accepted 12 and refused 12, leaving 8 MiB of its 128 MiB queue allowance. Median peak RSS over the entire workload fell from 264.11 to 143.69 MiB. This mostly measures admission control. The timing covers only the first 12 successful submissions in each run. Builds ran concurrently and the ranges overlap. The sample cannot establish a latency improvement. The two synthetic approval fingerprints matched across versions.

Repeat the candidate measurement from fish on macOS after the [build prerequisites](../docs/operator-guide.md).

```fish
cd ~/Projects/tgairlock
uv run --no-project --with ninja sh check.sh
and /usr/bin/time -l ./build/release/attachment_budget_test --pressure
```

RSS includes the driver and allocator. This workload omits MCP framing, TDLib, disk staging and the Swift app. The separate [pilot pressure case](../tests/pilot.py) exercises the real stdio adapter, two topics and a signed policy change against an offline worker. Neither exercise sets a ceiling on total process memory.
