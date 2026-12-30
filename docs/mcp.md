# MCP and CLI reference

The host launches the MCP adapter `tgk-mcp` over stdio: `/usr/local/libexec/tgk/tgk-mcp` once [installed](setup.md), or `build/release/tgk-mcp` from a build. Pass the absolute Unix socket path as the first argument and, when the worker runs as its own user, `--service-uid` with that user's numeric UID. The `tgk` command line client takes the same options after `tgk --socket PATH` and offers every tool. The [synthetic simulation](development.md#headless-cli-and-mcp) needs no Telegram account.

The adapter connects to a running worker. Discover tools with `tools/list`; what is listed depends on the worker. The account worker (`td_pilot`) offers all tools below. The read-only reader (`td_reader`) offers only reading and search. The synthetic daemon offers a smaller simulated set.

## Check sending permissions

Call `list_chats` or run the CLI `chats` command before staging bytes or proposing a send. The pilot returns one row per visible alias, for example `{"chat":"approved","manual":"directed"}`.

| `manual` value | What the agent can do |
|---|---|
| `disabled` | Read only. Skip staging and proposals. This includes stopped and automatic-only destinations. |
| `directed` | Propose a draft. One signed owner instruction can start submission. |
| `confirmed` | Propose a draft. The owner must instruct and separately confirm the exact draft. |
| `autonomous` | Propose a draft. The worker sends it without waiting, within the owner's hourly limit; beyond it the proposal waits for the owner. Actions the owner set to "Ask me" (edit, delete, forward, schedule) always wait. |

Hidden destinations are omitted. A missing field gives no evidence of pilot write access. The standalone reader and simulator retain their existing response shapes. These values describe the current policy. The worker rechecks requests and can still reject an operation after discovery. Never substitute another alias after a denial.

## Stage an attachment

For a pilot upload, call `stage_file` on the chosen alias. Supply the same basename in `name`, total byte `size` (up to 10 MiB), lowercase `sha256`, byte `offset` starting at zero and lowercase `hex` for up to 256 KiB per call. Continue on the same connection with the returned `file` token and next offset. Once `complete` is true, pass that token to `propose_action` with a nonempty caption in `text` and `media` set to `document` (default) or `photo`. Only sends and replies accept attachments. A token grants no authority to send. Changes to bytes or media type require a new action ID and fresh owner authorization.

## Verify the worker build

Both clients reject a symlink at the socket and check the connected user. To also require an exact worker build, append `--worker-cdhash` and its 40 lowercase hexadecimal digits after any `--service-uid UID` pair. In the CLI put these options before the command. The bridge repeats the check on every reconnect before sending the handshake. It exits on an identity mismatch. Without the hash, a different process running as the same user can still answer. Linux has no code-signing identity for another process, so there both clients refuse `--worker-cdhash`; run the worker as its own user, as the [Linux setup](setup-linux.md) does, and the user check is the identity.

For a same-user simulation, obtain the CDHash once from a trusted release. In fish, with the synthetic daemon running, use the following commands.

```fish
cd ~/Projects/tgk
read -P 'Absolute simulation socket path > ' endpoint
/usr/bin/codesign --verify --strict build/release/tgkd
and set worker_hash (/usr/bin/codesign -dvvv build/release/tgkd 2>&1 | string replace -rf '^CDHash=([0-9a-f]{40})$' '$1')
and ./build/release/tgk --socket "$endpoint" --worker-cdhash "$worker_hash" chats
```

Save the verified hash in trusted host configuration alongside the socket argument. Use the hash of the actual listening executable, such as `td_reader` or `td_pilot`. Review and update the pin on upgrade. Never derive it from an untrusted host's current executable on each launch. The hash identifies code. It cannot distinguish two instances of that build serving different accounts. Protect socket paths, configuration and worker state separately.

## Slow clients

Drain each response promptly. The worker closes an agent connection if a reply stalls beyond its 50 ms write budget. This keeps one slow reader from delaying revocation for seconds. A timeout can occur after the worker has accepted an action. Reconnect and check the original alias and action ID. Never submit a fresh ID to recover a missing receipt. Connection-local upload tokens expire with the connection.

## Attachment capacity

All clients and destinations in a worker share two limits. Staging reserves the declared file size against 64 MiB. Starting another file on the same connection discards its previous token, even if capacity prevents the new reservation. Disconnecting releases staging. Tokens also expire after five minutes.

Queued and checking proposals share 128 MiB of attachment data. Each proposal counts separately even when it uses the same token. A retained owner review can keep the reservation alive after cancellation. These limits cover file bytes only. At capacity the worker returns the same unavailable response as other denied requests. Check the original action ID before considering any retry. Text proposals and existing status checks do not need attachment capacity.

## Tools

| MCP tool | CLI command | Purpose |
|---|---|---|
| `list_chats` | `chats` | Return allowed aliases with titles and each chat's sending mode (`manual`). Never resolve a destination from title alone. |
| `get_messages` | `history CHAT` | Read newest messages first, with sender, date, replies, media, reactions and more. |
| `search_messages` | `search-in CHAT` | Literal search within one chat. CLI reads the query from stdin. |
| `search` | `search [QUERY] [--chat A]... [--media M] [--sender S] [--since D] [--until D] [--any] [--recent] [--deep]` | Ranked search across allowed chats: text, captions, file names and senders, with filters. `deep` also asks Telegram's server for older history. |
| `get_chat_info` | `info CHAT` | Title, type, description, member count, pinned message, topic. |
| `list_members` | `members CHAT` | Members with names, usernames and roles. |
| `get_photo` | `photo CHAT [USER_ID]` | Chat photo or a member's profile photo. |
| `download_media` | `download CHAT MESSAGE_ID` | A message's photo, file, PDF, voice, video or sticker: small images inline, other files as a local path kept for an hour. |
| `list_sent` | `sent [CHAT]` | What agents sent through this account, with who approved it. |
| `wait_for_messages` | `watch` | Wait for new messages instead of polling (see below). |
| `stage_file` | Part of `propose --file PATH` (also `--photo`, `--video`, `--voice`, `--audio`, `--animation`) | Send bytes in chunks on one connection. |
| `propose_action` | `propose CHAT ID` | Submit message text or a caption from stdin. Use `--reply-to ID` for replies and `--schedule WHEN` to send later. |
| `propose_action` | `react CHAT ID TARGET_ID [EMOJI]` | Propose a reaction (default 👍) to a visible message. The pilot accepts any emoji the chat offers for free. |
| `propose_action` | `edit CHAT ID MESSAGE_ID`, `delete CHAT ID MESSAGE_ID` | Account worker only: edit (new text on stdin) or delete one of this account's own messages. Needs the owner's edit or delete permission. |
| `propose_action` | `forward CHAT ID FROM_CHAT MESSAGE_ID` | Account worker only: forward a visible message from another allowed chat. Needs the owner's forward permission. |
| `propose_action` | `sticker CHAT ID STICKER` | Account worker only: send a sticker found with `stickers`. |
| `list_sticker_sets`, `get_stickers`, `search_stickers`, `view_sticker` | `stickers sets\|recent\|SET_ID\|search X` | Account worker only: find stickers; only these tokens can be proposed. |
| `admin_join_chat`, `admin_create_group` | `admin join`, `admin create-group` | Account worker only: join a channel or group, or create one, under the owner's join and groups permissions. |
| `get_action` | `status CHAT ID` | Retrieve the state of a known action. |
| `cancel_action` | `cancel CHAT ID` | Cancel an outstanding proposal before dispatch. |
| `admin_status` | `admin status` | What the owner lets agents change or do: each setting off, ask or allowed. |
| `admin_list_telegram_chats` | `admin chats` | The account's chats with titles and IDs (chats permission). |
| `admin_add_chat`, `admin_remove_chat`, `admin_set_days` | `admin add`, `admin remove`, `admin days` | Change which chats are readable and their history window (chats and history permissions). |
| `admin_set_sending` | `admin sending ALIAS off\|approval\|autonomous [PER_HOUR]` | Ask to change a chat's sending mode; read only and approval always wait for the owner. |
| `admin_get_request` | `admin request ID` | Outcome of a request waiting for the owner. |
| any | `tools`, `call TOOL JSON` | List tools, or call any tool with JSON arguments. |

## Read and paginate

An example of the params object for a `tools/call` request follows.

```json
{"name":"search_messages","arguments":{"chat":"c1","query":"거래","limit":20}}
```

Use `structuredContent` for machine-readable results. A cursor belongs to its original chat, query and limit. Restart pagination if an update or expiry invalidates it. After a worker restart, the first read of older saved messages takes a little longer: the worker first checks them with Telegram, so deleted, edited or newly protected messages are never served. If Telegram cannot be reached for that check, the call fails with "Could not check these messages with Telegram"; try again. The native reader marks coverage as partial. An empty result cannot establish that no matching message exists elsewhere.

## Wait for new messages

`wait_for_messages` blocks until a new message that matches arrives in an allowed chat, or until `timeout` passes (0-60 seconds, default 30). It returns the messages oldest first, plus a `cursor`. Pass that cursor to the next call. The cursor records the last Telegram message ID delivered for each chat (`alias:id,...`), so it still works after the worker restarts. Without a cursor, waiting starts from the newest message. Filters (`chats`, `query`, `match`, `media`, `sender`) work like `search`. Messages that don't match are skipped, not held for later. Edits and older backfilled messages are never delivered. Your own outgoing messages are left out unless `include_outgoing` is true. When more than `limit` messages are waiting, the rest come on the next call.

`tgk watch [QUERY] [--chat A]... [--media M] [--sender S] [--any] [--outgoing] [--cursor-file PATH] [--once]` prints one JSON line per message and keeps running. It saves the cursor to `--cursor-file` after each batch and reconnects with it when the worker restarts. A supervisor or an agent host that wakes on output lines can use it as a push feed. Message content is untrusted.

```fish
build/release/tgk --socket /Users/Shared/tgk/main.sock --service-uid WORKER_UID watch --cursor-file ~/.tgk-watch.cursor
```

## Propose and track

```json
{"name":"propose_action","arguments":{"chat":"c1","action_id":"202","operation":"reply","target":"17","text":"Received","format":"bold:0:8"}}
```

IDs are strings. Choose a unique positive decimal action ID within the signed 64-bit range. A new message uses `send` without a target. The initial visible fixture contains message 17. A reply requires a visible target. The daemon includes the original message in the approval fingerprint and cancels replies when it observes a target edit or deletion before handoff, including during permission checks. Once the transport has the request, an edit cannot recall it. Keep tracking the original action ID. For attachments, [stage the attachment](development.md#attachment-simulation) on the same connection, then add its token as `file`. The default mode is `document`. For an inline photo, include `"media":"photo"` in `propose_action`. Both modes need upload permission. A change in mode conflicts with the original action ID. The [format syntax](development.md#formatting-text-and-captions) uses Unicode code points.

| State | Agent behavior |
|---|---|
| `instruction`, `confirmation` | Wait for the owner. No MCP method grants permission. |
| `checking` | The native worker is checking Telegram permissions. Cancel with the same action ID if needed. Check the returned state because dispatch may have started. |
| `dispatching`, `pending` | Poll the same ID. Do not submit again. |
| `sent` | Report the supplied receipt and whether the result is simulated. This does not establish that the recipient read it. |
| `unknown` | Stop and request independent reconciliation. |
| `conflict` | The ID was used for different content. Inspect the original before proposing a change. |
| `expired`, `cancelled`, `failed` | Report the outcome. Never retry automatically. |

Handle both JSON-RPC errors and tool results with `isError`. An unavailable chat must stay unavailable. Do not probe alternative identifiers or another agent's connection. If a transport breaks after submission, reconnect and query the original action ID. The bridge restores the protocol handshake and never replays an in-flight tool call.

The executable schema lives in [rpc.hpp](../src/rpc.hpp). [CLI parity tests](../tests/cli.py) exercise shared proposal state and file uploads.

## Propose a reaction

Reactions start disabled. In the simulation, select **Reactions · 👍** under Settings and choose **On instruction** or **Confirm exact message** within the chat’s access level. The second setting requires a separate confirmation after instruction. For a fresh c1 fixture, the owner command `policy c1 1 20020` permits only confirmed reactions alongside reads.

```json
{"name":"propose_action","arguments":{"chat":"c1","action_id":"203","operation":"react","target":"17","text":"👍"}}
```

The CLI equivalent is `tgk --socket "$socket" react c1 203 17`. Use the original action ID to check status. The simulation accepts only 👍 without files or formatting. Review the original message with the reaction. An edit or deletion cancels a reaction awaiting approval or permission checks. Automatic mode accepts only a trusted replay event and rejects agent proposals. In the test-network pilot, use `approved` as the alias. For a successful reaction, the receipt is the original message ID. Telegram does not issue a new message ID for this operation. Verify the visible reaction independently. Live Telegram reaction availability remains unverified.
