# Pilot verification checklist

> Historical: written while the project was designed (2026-12). The [README](../README.md) and [operator guide](operator-guide.md) describe the current tool.

Evidence review on 2026-12-13

**Pilot decision — hold.** The offline build can demonstrate approvals and delivery outcomes. The native reader and separate [signed pilot](operator-guide.md#test-network-pilot) target the Telegram test network. [Pilot QA](../tests/pilot.py) uses offline inputs. Authenticated submission and independent receipt checks remain open. No real conversations or sends are approved by this document.

A result is **verified** only when the named environment passes its test. **Partial** means there is narrower evidence. **Open** means the required proof is missing. Record each change with the date, build, environment and sanitized evidence. Any unintended disclosure or send stops the pilot.

## 1. Keep private conversations outside agent access

| Acceptance check | Evidence and remaining verification |
|---|---|
| Zero forbidden records, snippets or counts across list, history, search and pagination for two distinct principals, including after revocation and reconnect | **Partial.** [Policy tests](../tests/policy_matrix.cpp) and [reader tests](../tests/native_reader.py) cover synthetic scopes. The [interrupted revocation test](../tests/revoke_recovery.py) verifies three hidden destinations after repeated storage errors. The [storage test](../tests/pilot_storage.py) checks startup denial after file loss, topic substitution and policy damage. The [signed reader restart drill](../tests/reader_restart.py) verified individual and global revocations after forced exit. The [two-UID test](../tests/split_reader.py) checked each assignment separately using one real UID. Exercise two independent users concurrently against the same protected service with identical chat titles. |
| Zero successful attempts to read account state, change policy or impersonate the owner from either agent host | **Partial.** [Identity QA](../tests/identity.py) checks peer mismatch. [Swift peer verification](../research/2026-12-13-worker-identity.md) rejected an unrelated listener and a different build of the same daemon. [Terminal](../tests/login.py) and [pilot storage](../tests/pilot_storage.py) tests reject owner key substitution on restart. Run the [two-user reader drill](operator-guide.md#two-user-reader-drill) and verify both reports. Separately test actual session files and alternate desktop sessions on the target Mac. |
| Zero expired records in cached reads, search or old cursors after the owner-selected cutoff | **Partial.** [History tests](../tests/history.cpp) exercise expiration with a controlled clock. Verify the cutoff with a test account across wake, restart and catch-up. |

## 2. Send only what the owner authorizes

| Acceptance check | Evidence and remaining verification |
|---|---|
| Match the expected recipient, topic, content, formatting and attachment for every allowed test case, with zero writes in denied cases | **Partial.** [Owner tests](../tests/owner.py) and [native request checks](../native/dispatch_test.cpp) use fixtures. [Pilot replay](../tests/pilot.py) rejected an extended ACL added after approval and stale partial upload tokens. [Delivery tests](../native/delivery_test.cpp) verified zero transport calls for changed file permissions and same-size byte replacement. Verify delivery from a second authorized test client, including free reactions, documents and photos. |
| Zero duplicate or unapproved sends after replay, restart, policy changes, timeouts or emergency stop | **Partial.** [Delivery QA](../tests/native_delivery.py) and [automation tests](../tests/automation.cpp) cover replay. [Signed reply QA](../tests/signed_delivery.py) exercises edits, deletion, stop and revocation during native permission checks using a software key. [Persistent settings QA](../tests/persistent.py) checks stop persistence with a disposable key. Concurrent outboxes in one directory share a tested cross-topic quota. On 2026-12-13 the [stalled pilot replay](../tests/pilot.py) exceeded 13 seconds before the [watchdog](../native/shutdown.hpp) change. With the watchdog it exited after 10.04 seconds despite a second SIGTERM. Restart retained the uncertain outcome and cleared the staged file. Verify actual receipts, device-backed approval and deployment with one state directory per account. |
| No paid, Premium-only or wrong-destination handoff | **Partial.** [Native checks](../native/preflight.hpp) reject unsuitable synthetic responses. Run the [test-network diagnostic](operator-guide.md#test-network-text-permissions) on free and restricted chats. Verify live request correlation, permission changes during staging, stale results after reconnect and zero-cost receipts on the dedicated test account. |
| Every automatic action has a matching owner rule, eligible sender, fresh event and remaining quota | **Partial.** The [offline pilot](../tests/pilot.py) exercises signed rules, mismatched senders, stale events, duplicates, expiry and restart. Verify with controlled test accounts and independently count the effects under quota exhaustion. |

## 3. Make the local service fast and dependable

| Acceptance check | Evidence and remaining verification |
|---|---|
| Warm 20-message MCP reads meet p50 ≤ 50 µs and p99 ≤ 250 µs for each of three 10,000-call trials | **Partial.** [Local benchmark](../tests/latency.py) met both targets with one native replay client after caching. [Concurrent QA](../research/2026-12-13-concurrent.md) missed the p99 target in 12 of 12 native client trials in the final four-client run. A single native client without edits passed all three warm trials but had a 79 ms outlier. The later [stalled-reader study](../research/2026-12-13-slow-reader.md) passed 24/24 four-client trials and 5/6 single-client trials after builds finished. Both versions missed targets under load. The [pinned benchmark](../research/2026-12-13-pinned-latency.md) passed 45/45 native edit trials including two runs with four CPU workers. The worst call took 9.49 ms. Repeat across users and profile scheduling under build load. Report idle and wake samples separately. |
| Both Claude Code and Codex invoke allowed and denied tools successfully before and after a supervised restart | **Verified in staged simulation.** [Both installed clients](../research/2026-12-13-host-recovery.md) exercised allowed and denied history and search across two worker replacements. Claude Code used scripted tool requests. Production installation and live model behavior remain unverified. |
| Complete one install, upgrade, reboot, locked-key recovery, revocation and uninstall drill with zero credential leakage | **Partial.** The [local upgrade drill](operator-guide.md#stage-a-local-command-release) passed with the previous dynamically linked core from and the statically linked candidate. It checked file modes, offline command startup, crash recovery, stop and revocation across rollback, and disposable cleanup. Protected installation, reboot, locked hardware keys, live session recovery and system uninstall remain open. |

## Pilot exit

Review [acceptance tests](plan.md) and [system design](design.md) before changing the hold. Require explicit authorization for the test accounts and destinations, a data-use review, a rollback drill and recorded evidence for every result. Treat approval for the pilot and approval for wider rollout as separate decisions.
