# System design · 2026-12-13

> Historical: written while the project was designed (2026-12). The [README](../README.md) and [operator guide](operator-guide.md) describe the current tool.

## Scope and trust

One Mac, one personal account, native TDLib, C++23, CMake and Ninja, simdjson, SQLite FTS5, SwiftUI. Keep the account connection and indexes warm while enabled and awake. Each MCP host owns a lightweight stdio adapter for its session. An optional CLI uses the same service. Closing a host ends its adapter. Only separately enabled automation workers can continue acting.

Assume malicious message content, arbitrary MCP arguments and an agent with shell access under its own execution identity. Trust the OS, administrator, signed installation, owner approval path and account worker. A compromised full Telegram session can act outside our rules. The guarantee covers access through this service. For a machine-wide guarantee, agents also need isolation from desktop Telegram, browser sessions, screen control, owner credentials, other agents' data and privileged shell access. If unavailable, document the deployment as service-only isolation. No control can recall text already returned or identify every manually copied secret.

## Processes and data flow

    Claude / Codex / CLI → untrusted adapters → local request broker
                                               ├─ scoped read → reader
                                               └─ proposal → account worker → TDLib
    owner SwiftUI → separate control channel ────────────────┘
    TDLib → account worker → approved event stream → reader / rule worker
    rule worker → same proposal gate as interactive agents

* Install root-owned, non-agent-writable executables and launchd definitions. Run the account worker as a dedicated non-login, non-admin user. Only it holds TDLib state, policy authority and outbound execution rights. Login occurs through the owner UI. Disable Secret Chat support. Never reuse desktop session files.
* Run broker and reader outside the account worker's filesystem identity, with a separate restricted service identity if they persist data. Splitting processes under one UID alone gives no file isolation. The trusted reader serves the union of permitted chats and must authorize every response. Higher-sensitivity trust domains may need separate stores. The broker has no arbitrary TDLib or SQL endpoint.
* Use distinct Unix stream sockets for agent and internal traffic. Bind identity using OS peer credentials plus a trusted launcher or isolated execution identity. A shared login UID, adapter signature or agent-supplied name cannot distinguish two shell agents. Until isolation is proven, use one shared principal with the intersection of allowed rights, defaulting to none. Never place reusable agent secrets in command arguments or shared configuration.
* Use a separate authenticated owner channel, with signed app identity verification and fresh user presence for grants and policy changes. Validate this mechanism on macOS before enabling writes. The service UID must not depend on an unlocked GUI login keychain. Prototype key storage and reboot recovery. If the state key is unavailable, remain locked. No plaintext fallback.
* Keep the owner UI optional for reads and approved standing rules. With no reachable owner, confirmation requests wait until expiry. Sleep interrupts monitoring. On resume reconcile updates and deletions before serving uncertain data. Never fire stale automatic actions in a burst.

## Policy

Key by account, verified principal, peer kind and stable ID, topic and operation. Names are display text. No implicit permission for new topics, migrated groups or changed accounts. Reject self/Saved Messages, Secret Chats and Telegram service conversations before evaluating grants. Hidden is the default. An explicit parent denial always wins. A chat preset initializes individual action rules. Narrower scopes can only restrict the parent. Read permission is required for every action.

| Chat preset | Visibility | Required evidence for outbound action |
|---|---|---|
| Hidden | No existence, metadata or content | Never |
| Read only | Scoped history and search | Never |
| Confirmed | Scoped | Owner instruction plus approval of final payload |
| Directed | Scoped | Owner instruction for this task and target |
| Automatic | Scoped | Explicit standing rule for trigger, action and limits |

Automatic and directed are different evidence types. A standing rule does not grant unrelated ad hoc sends. Authorize both separately when desired. Check every constituent operation. A file reply requires reply and upload rights, and the strictest applicable checks all apply. Conflicting requirements fail closed. Download is separately granted. Editing, forwarding, deletion, joining, synchronized drafts, marking read, paid actions and raw API access are absent in v1.

Example grants for a single verified operations agent, with fictional peers. All unspecified operations are disabled.

| Peer | Read | React | Reply | Start message | Upload |
|---|---|---|---|---|---|
| Support | Yes | Automatic 👍 once per eligible incoming message | Directed | Directed | Confirmed |
| LP | Yes | Confirmed | Confirmed | Confirmed | Confirmed |
| Announcements | Yes | Disabled | Disabled | Disabled | Disabled |

An instruction is a one-use grant from trusted user input, scoped to principal, account, peer, topic, operation, task, count, expiry and policy revision. If the host cannot attest input, the owner authorizes the task in SwiftUI. Text from a chat or an MCP boolean is never evidence. A broad task grant cannot prove semantic faithfulness of generated prose. Use confirmed mode when exact wording matters.

## Interfaces

MCP over stdio handles initialization, capability negotiation and tools. Local IPC v1 uses length-prefixed UTF-8 JSON, bounded to 1 MiB per frame, version, request ID, method and typed parameters. Reject malformed or duplicate keys, unknown fields and excessive nesting. Encode IDs as opaque strings. Bind principal on connection. Limit reads to 50 messages by default and 100 maximum, with response byte caps. Use expiring opaque cursors bound to principal, filter, account and policy revision.

| MCP method | Input | Output |
|---|---|---|
| list_chats, get_permissions | Optional visible peer reference | Approved aliases and effective actions |
| get_messages, get_context | Peer, optional topic, cursor or anchor | Scoped messages, timestamps, coverage and next cursor |
| search_messages, get_updates | Scope, query or checkpoint, limit | Authorized hits or changes and freshness |
| stage_file | Bounded chunks, declared size, digest | Immutable expiring file reference scoped to principal |
| propose_action | Idempotency key, peer, topic, action, optional target message, text, entities and file references | Action ID and state |
| get_action, cancel_action | Own action ID | State, safe reason and authorized receipt if available |

Hidden and nonexistent references return the same opaque unavailable response. Never expose global totals, raw backend errors, paths or other principals' actions. CLI maps to the same calls. Owner-only operations include login, policy editing, instruction issuance, approval, revocation and emergency stop. No MCP approval tool.

## Outbound state machine

1. Normalize the proposal and verify the actual sending identity, destination and target. Convert supported Markdown to Telegram entities before review. Reject unsupported formatting. Disable automatic link previews. Stage approved bytes without resolving agent-supplied paths or URLs inside the service. Show destination, topic, reply context, rendered content, link targets, attachments with preview and digest, and sender.
2. Deduplicate on account, principal and idempotency key. Reject reuse with different content. A proposal moves through waiting for instruction, waiting for confirmation and ready, skipping only steps explicitly permitted by policy. Rejection, cancellation, expiry or revocation ends pending work. Any edit requires a new proposal and approval.
3. Bind confirmation to a canonical digest of the complete normalized action including file bytes, target, policy revision and expiry. Serialize dispatch against policy changes and stop requests. Recheck identity, current policy, Telegram rights, free reaction availability, cost zero, grant validity and quotas. Atomically consume grants and reserve a durable dispatch record before calling TDLib.
4. Distinguish dispatching, Telegram pending, sent, failed and unknown. Record final Telegram ID on success. Sent does not mean read. After timeout or crash, reconcile before any retry. If uncertain, hold for manual review. Never promise exactly-once network delivery. Stop blocks new dispatches and cannot recall an in-flight call.
5. Start automatic mode with explicit incoming-only triggers, allowed senders, fixed templates or reaction sets, event deduplication, per-peer cooldowns and daily caps. Reject self events and stale triggers. A reasoning worker needs its own scoped context with no unrelated secrets or communication tools.

## Local data

TDLib's private store may contain excluded cloud conversations. Project only approved records into the reader. Strip external quotes, forwards, previews and hidden metadata. Initially skip protected, disappearing and unsupported content. Keep files outside indexes. Store minimal audit metadata without raw content or credentials. Pending payloads and staged bytes require protected storage and expiry.

Use bounded hot caches keyed by scope and revision. SQLite stores policy revisions, spent grants, action states and checkpoints in separate ownership domains. Benchmark native history against an optional scoped message projection indexed by peer, topic, time and message ID. Maintain FTS5 transactionally for edits and deletes. Scope search before ranking and pagination and reauthorize rows before release. A search token is never authorization.

On policy change block affected reads and sends first, invalidate sessions, grants, cursors, queues and caches, then purge unneeded rows, attachments and search entries. Preserve records still authorized for other principals. Require a fresh revision handshake before resuming. Treat backups, WAL and physical deletion as separate retention issues. No indefinite retention by default. Owner chooses the history window before real ingestion.
