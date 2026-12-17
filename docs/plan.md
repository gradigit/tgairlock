# Implementation plan · 2026-12-13

> Historical: written while the project was designed (2026-12). The [README](../README.md) and [operator guide](operator-guide.md) describe the current tool.

[System design](design.md) defines the contract. Each milestone ends with reproducible checks. Use synthetic fixtures until the real-data gate. No real client conversations or live sends are authorized by this plan.

## M0 · Prove policy before connecting Telegram

1. Create CMake presets for native Release, Debug and sanitizers. Add CTest targets for core policy, local IPC and fake Telegram transport. Keep TDLib outside the policy module.
2. Define immutable principal, peer, topic, operation, policy revision, grant and decision types. Implement a pure decision function taking explicit time and returning deny, require instruction, require confirmation or ready with required checks. Missing inputs deny. Implement a one-use grant ledger with transactional tests.
3. Add fixtures for two principals, duplicated titles, overlapping message IDs, allowed and forbidden topics, self, service and secret peers. Generate the preset × operation matrix including compound actions. Add a fake dispatcher that records calls.
4. First demo uses a synthetic support chat. An eligible 👍 runs once, a reply waits for an owner instruction, an attached PDF additionally waits for approval, and changing one byte invalidates it.

Exit when all matrix cases pass, concurrent replay produces one fake call, and hidden, read-only and revoked cases produce zero. Include forged user claims, expired grants, alternate account and unknown policy versions.

## M1 · Validate local trust and transport

Build the always-on C++ worker, reader, minimal SwiftUI owner control and warm stdio adapter. Prototype the dedicated service identities and installation in an isolated test environment. Verify file ownership, peer identity, authenticated owner UI, state key unlock, login/logout, upgrades, restart and uninstall without touching existing Telegram data. Measure cross-user versus same-user IPC with identical requests.

Run from actual Claude Code and Codex shell contexts. Attempt principal substitution, access to policy/session files, owner endpoint calls and replay of copied grants. Record whether the hosts can attest a user instruction and whether desktop automation is isolated. If agent identity cannot be established, verify shared minimum rights. If owner presence cannot be established, leave sends disabled.

Exit when both hosts can read authorized fake history, excluded markers never appear, and a daemon restart invalidates stale grants without breaking reconnect. Separately document any desktop access outside the service.

## M2 · Build the read path and decide storage

Integrate pinned native TDLib with a dedicated test account after separate login authorization. Keep a fixture backend for CI. Exercise catch-up, duplicate updates, edits, deletion, partial sync, migration, revocation during pagination, sleep and resume. Verify no unintended read acknowledgments or draft changes from a second test client.

Compare TDLib alone, TDLib with bounded cache and a scoped SQLite projection on identical queries. Keep the projection only for demonstrated latency, scoping or search-quality needs. Measure index size and update lag. Evaluate Korean spacing, mixed Korean/English, ticker punctuation, exact identifiers and substring matching against hand-labeled fixtures. Compare unicode and trigram indexing, including short queries. Require correct scoped results before optimizing.

Exit when denied markers are absent from pages, snippets, counts, logs and caches even during concurrent revocation. Report stale and missing history explicitly. Verify the chosen retention and key-storage behavior.

## M3 · Directed and confirmed sends

Implement text, replies, free reactions, formatting, photos and documents. Add trusted task grants, immutable staging, approval previews, durable outbox, receipts and emergency stop. Test simulated timeout and crash immediately before dispatch, after dispatch and before receipt persistence. Reject modified links, attachment swaps, wrong topics, paid-only actions, prior revision grants and replay. Confirm no blind retries.

Exit first against the fake transport. Live proof requires separate authorization for synthetic recipients and verification from another account of sender, destination, formatting, attachment digest and message count. Do not enable automation yet.

## M4 · Controlled automation and usability

Enable a single opt-in acknowledgment rule in a test chat. Exercise duplicate updates, reconnection backlog, self messages, prompt injection, two-agent loops, rate limits, quota exhaustion and kill switch. Expand to scoped proactive replies only after those checks pass. Add CLI parity and skills for catch-up, research, follow-ups and drafting. Skills may suggest actions but cannot issue grants.

Exit when a seeded event sequence matches the expected recipients and exact counts, with no unapproved transfer between conversations. Verify the rendered owner experience and audit trail.

## M5 · Pilot decision

Review [Telegram API terms](https://core.telegram.org/api/terms), [content licensing](https://telegram.org/tos/content-licensing), participant authorization, provider handling and company retention requirements before real conversations reach a model. Resolve applicability rather than assuming account login grants permission. Start with a named low-sensitivity allowlist and outbound stop engaged. Require owner-selected rights and a verified revocation drill before enabling any real dispatch. Document rollback, session revocation, staged-file cleanup and uncertain sends.

## Measurement protocol

[Existing benchmarks](../research/bench/README.md) are synthetic baselines. Separate local processing, host tool round trip, model time and Telegram acknowledgment. Use release builds and record machine, OS, power state, dataset, versions and configuration. Compare at least three trials, 10,000 warm requests per history path, and separate 10 ms, 1 s and post-wake samples. Report p50, p95, p99, worst case, counts, failures, RSS, idle CPU and storage. Test one and four clients with concurrent updates. Verify response equivalence against reference output. Keep failures in the report.

| Candidate local budget | p50 | p99 |
|---|---:|---:|
| Permission lookup without IPC | 1 µs | 5 µs |
| Warm MCP through authenticated reader, 20 messages around 3 KB | 50 µs | 250 µs |
| Scoped search, 100K messages | 200 µs | 1 ms |
| Scoped search, 1M messages | 1 ms | 5 ms |

These are investigation targets for warm sequential local calls. Profile misses before adding complexity. Never skip checks, weaken durability or spin continuously to meet them. Store sanitized run summaries in timestamped research directories. Keep raw private data out of diagnostics.
