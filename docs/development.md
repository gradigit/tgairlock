# Development and simulation

Build, simulate and test without a Telegram account. The daemon `tgairlockd` serves synthetic chats; `tgairlock` is the stdio MCP adapter and `tg` the command line client.

## Headless CLI and MCP

With Xcode command line tools, CMake 3.25+, simdjson and uv installed, use fish in the project root. Start the synthetic daemon in one terminal.

```fish
uv run --no-project --with ninja sh check.sh
mkdir -p build/demo
chmod 700 build/demo
./build/release/tgairlockd --synthetic "$PWD/build/demo/service.sock"
```

Use a second terminal in the same project root.

```fish
set sock "$PWD/build/demo/service.sock"
./build/release/tg --socket "$sock" chats
./build/release/tg --socket "$sock" history c1 --limit 20
printf '%s' '테스트' | ./build/release/tg --socket "$sock" search-in c1
printf '%s' 'Example draft' | ./build/release/tg --socket "$sock" propose c1 203 --reply-to 17
./build/release/tg --socket "$sock" status c1 203
./build/release/tg --socket "$sock" cancel c1 203
```

Configure an MCP host to launch the absolute path of build/release/tgairlock with the same absolute socket path as its only argument. Stop the demo daemon with Ctrl-C. Reusing this directory retains action keys and policy changes. Choose a fresh positive decimal action ID for new proposals. Use --file PATH on propose to stage a regular file from the calling client's filesystem. The service receives bytes only. Request text and search terms are read verbatim from stdin. Output is JSON. Exit status 1 means a transport or protocol failure, 2 invalid usage and 3 unavailable or denied.

## Formatting text and captions

Pass the same value to CLI `--format` or MCP `propose_action.format`. The example makes 보고서 bold and Q4 inline code.

```fish
printf '%s' '👍보고서 Q4' | ./build/release/tg --socket "$sock" propose c1 204 --format 'bold:1:3,code:5:2'
```

Each comma-separated entry is `style:start:length`. Count Unicode code points from zero, including spaces and combining marks. Use bold, italic, underline, strike or code. Supply up to 64 sorted, non-overlapping ranges. Omit the argument for plain text. Formatting is part of the approved payload. A format change needs a new action ID and its own authorization. TDLib receives explicit UTF-16 entities. No Markdown parser or hidden link destination is involved.

## Operator terminal

For a signed simulation, start this in place of the standalone daemon. Use a fresh private directory for each independent simulation.

```fish
cd ~/Projects/tgairlock
set demo (mktemp -d /tmp/tgairlock.XXXXXXXX)
echo "$demo/service.sock"
./build/release/tg-owner --simulation "$demo/service.sock"
```

Connect tg or tgairlock to the printed socket from another terminal. Enter `list` to refresh. Check the account, principal, peer, topic, operation, target and payload. Non-ASCII bytes are escaped. The initial summary includes 64 attachment bytes and a digest. Enter `preview ID OFFSET` to fetch up to 4096 bytes in hex starting at a zero-based byte offset. Use synthetic inputs only. Copy the full item ID into `instruct ID`, `confirm ID` or `reject ID`. Type `yes` to sign. Check the returned accepted field. Refresh after 60 seconds. Use `policy c1 1 10000` to make c1 read-only at revision 1. The five positions govern visibility, sends, replies, reactions and uploads. Values 0 through 4 mean hidden or disabled, read-only, confirmed, directed and automatic. The terminal can configure automatic text and reaction modes. Only the replay harness supplies events in the simulation. The signed `stop` persists. Use `quit` to end the session.

The terminal requests a temporary Secure Enclave key with user presence and has no software fallback. Automated tests use a different executable with a software key. The daemon trusts the launching parent to supply the public key. That tests message integrity within a simulation and does not establish operator identity across restarts. Protected installation, separate identities and independent key enrollment remain required before using real data.

## Automatic actions in offline QA

The simulation starts with automatic actions disabled. The owner command `policy c1 1 44440` at revision 1 enables automatic sends, replies and reactions, and disables uploads. The replay harness uses sender 42 in the allowed topic. Its exact test triggers are `/like` for 👍, `/ack` for a reply of “Received.” and `/status` for a new message of “Available.” These are test fixtures. No network worker has these enabled. MCP and CLI cannot supply trusted triggers or use automatic mode to propose arbitrary text.

The worker rejects outgoing, self, unlisted, future and 30-second-old events. File-backed outboxes in one worker directory share a [per-chat quota](operator-guide.md#automatic-action-storage). A chat gets one automatic attempt per 60 seconds and ten per rolling 24 hours across topics and principals, including uncertain attempts. A separate reservation prevents two agents acting on the same incoming message. Policy changes and restarts preserve these limits. A native feed test drives the TDLib update through to a constructed reaction request without submitting it.

## Optional Swift settings and review app

Standalone --synthetic accepts proposals without an owner channel. The separate Review simulation can receive proposals on its own socket, display the payload and grant or reject simulated actions. Open Settings with Command-comma. Choose per-group and topic permissions for visibility, messages, replies, [reactions](mcp.md#propose-a-reaction) and uploads. Custom access exposes automatic rules, including the test reaction. The sheet lists their trigger, exact output and limits. Saving a change cancels pending actions for that group and invalidates stale policy revisions. Policies survive daemon restarts in a retained state directory. Closing Review deletes its temporary simulation directory.

## Separate-user IPC simulation

The isolated fixture accepts `tgairlockd --isolated-simulation SOCKET CLIENT_UID`. It requires distinct non-root service and client users, a service-owned socket directory with mode 0710 and the service’s effective group, and group traversal for the client. Use a dedicated group and protected parent directories. The socket is 0660 and each client UID has a separate 0700 state directory. The service checks the kernel peer UID before reading frames. The only visible fixture is read-only. The clients accept `tgairlock SOCKET --service-uid SERVICE_UID` and `tg --socket SOCKET --service-uid SERVICE_UID chats`. Without an explicit UID each pins its own effective UID. The bridge repeats this check on reconnect.

The native reader supports the same separation with `td_reader MODE SOCKET --client-uid CLIENT_UID`. The [two-user drill](operator-guide.md#two-user-reader-drill) uses synthetic data. Automated non-root QA verifies refusals on both ends and successful same-user pinning. A positive two-user run and protected installation are still pending. Two agents running under the same client UID share its rights. This fixture never reads Telegram credentials.

## M0 and M1 verification

With Xcode command line tools, CMake 3.25+ simdjson and uv installed, run from the project root in fish.

```fish
uv run --no-project --with ninja sh check.sh
```

This prints a timestamped directory under build/runs with check.log for Debug, Release and AddressSanitizer plus UndefinedBehaviorSanitizer. Run ./build/debug/fake_telegram after the checks for the synthetic demo.

The pure evaluator consumes trusted snapshots. The in-memory ledger assumes one instance per scope for the process lifetime. No authenticated agent identity or live account connection yet. Automatic mode is tested offline with three fixed rules. The synthetic-only daemon checks the connecting UID. This does not isolate clients under one UID. Do not expose real account data through this development configuration.

The suite launches the native stdio adapter and daemon on private disposable sockets with four independent MCP sessions. A separate Python MCP SDK 1.30.0 test exercises the Release binaries. The synthetic server exposes list_chats, get_messages and search_messages with a scoped SQLite index, plus propose_action, get_action and cancel_action with simulated receipts. No config is written to agent hosts. The tests stop their own processes.

Next M1 gates are cross-user IPC and installation, owner control authentication and Claude tool invocation. The in-process synthetic reader must be replaced by a separately protected source before any live connection.

See the [Telegram agent skills](agent-skills.md) for catch-up, research, follow-ups and unsent drafts in Codex and Claude Code.

### Optional Mac integration tests

After [building the core and native commands](operator-guide.md#stage-a-local-command-release), run in fish from a GUI login with Claude Code and Codex installed.

```fish
cd ~/Projects/tgairlock
python3 tests/hosts.py
python3 tests/supervision.py --hosts
```

The first test uses the release build. The second stages the commands privately and registers a temporary launchd job. It checks recovery after termination with a pending draft and after forced exit with a revoked chat. Omit `--hosts` for a standalone bridge and CLI run without Claude or Codex. Check the printed run directories for `results.txt` and confirmation of job and file cleanup.

Host checks use disposable configuration and synthetic chats. A loopback server supplies scripted tool requests to the installed Claude Code CLI with a dummy key. Claude Code runs in a fresh process at each checkpoint. Codex keeps one ephemeral thread. Both call history and search before and after each restart. See host recovery results. These same-user simulations use a software owner key and synthetic data. The bridge restores a completed handshake after detecting a closed channel before a request. It never retries a tool call after transmission.

### History and native integration

Each enabled scope currently has an in-memory SQLite projection. Literal search uses FTS5 trigrams for queries of three or more Unicode code points and substring matching for shorter input. Results are ordered by descending message ID. Pass the returned opaque cursor with the same query, chat and limit to request another page. A change invalidates outstanding cursors. Pages expire after two minutes and each scope retains at most 128 cursor records. The single-page cache is capped at 64 KiB per scope. The native reader accepts a 1–31 day window based on the original send date. Each projection keeps at most 1,024 message IDs, including deletion and exclusion markers. Expiry invalidates cached responses and cursors before reads and runs during idle polling. This limit covers the in-memory projection only. It does not guarantee secure erasure, limit the TDLib session store or recover source gaps.

On macOS the separate native build requires Apple development tools including gperf and Homebrew OpenSSL 3. On Linux it uses the distribution's OpenSSL 3 and the packages in the [Linux setup guide](setup-linux.md#1-build); the same `check.sh` and `native/build.sh` run there, with the `tgairlock-owner` terminal standing in for the Swift owner fixture. [linux/Dockerfile](../linux/Dockerfile) is a ready build and test image, and [linux/install-test](../linux/install-test/) runs `script/linux/install.sh` and the hardened unit under systemd. From the project root in fish, run

```fish
uv run --no-project --with ninja sh native/build.sh
python3 tests/latency.py
python3 tests/concurrent_reads.py
python3 tests/concurrent_reads.py --native
```

The native script checks the archive digest for the pinned TDLib revision and builds offline executable probes. The update mapper accepts fully classified chats and synthetic TDLib objects. Partial edits hide the previous body until a full refresh. Its source sequence numbers must reflect ordering upstream. A full account worker still needs to supply those updates and resolve gaps. The synthetic MCP does not load credentials.

The latency test runs both the simulator and the native offline reader. It measures a real local MCP round trip with a pre-encoded Python request, including text and structured output, without client JSON decoding, model inference or Telegram network traffic. It prints the results directory. Run without concurrent builds for a quieter baseline. See the native and concurrent results.

### Synthetic actions

Use a dedicated private directory per daemon. The synthetic service keeps synthetic-actions.sqlite next to its socket. Plain text proposals are restricted to the visible fixture. Use a unique decimal action_id, a chat ID, operation send or reply, text and a target for replies. The same key with changed content is rejected. Owner commands use separate inherited streams in review modes. No owner controls appear in tool discovery.

The outbox binds the complete payload and destination to a SHA-256 fingerprint. It stores scope, key, digest, state and receipt metadata. Proposal bytes and owner grants stay in memory. Outstanding approvals expire after five minutes or restart. A crash after a dispatch reservation leaves an unknown outcome. It never triggers a blind retry. Uncertain actions with no temporary receipt require independent review. Emergency stop persists across restarts. These are synthetic fixtures only. Do not use real messages in this unencrypted development store.

### tgairlock Control Panel for macOS

Run from the project root in fish. The first command builds an ad hoc signed local app and runs an isolated rejection test. The second opens a new simulation with an empty queue.

```fish
./script/build_and_run.sh --verify
./script/build_and_run.sh
```

Each run prints its build directory. The app starts its own synthetic daemon. Point the debug MCP adapter at the socket shown in that window. Requests from other workers will not appear there. Closing the app stops this worker and removes that simulation's directory, including emergency-stop state. A new simulation starts with fresh state.

The owner process alone receives the inherited review pipes. A change of message, recipient, attachment or revision changes the fingerprint. The app asks macOS for user authentication before each positive decision. A simulated reply requires one instruction. A simulated new message requires an instruction followed by a separate confirmation. Rejection and emergency stop need no authentication. The verification mode exercises only synthetic rejection through the view model. It does not click controls or authenticate.

This development app has no production signing identity, protected installation or independent enforcement of device authentication in the worker. A process controlling the parent can issue decisions. Never connect this simulation to real credentials.

### Native account reader

The native build also compiles build/native/td_reader and runs tests/native_reader.py. This separate executable shares the MCP protocol implementation with the simulation but excludes outbound tools. Offline replay injects typed TDLib events under the same account and message checks as the native request loop. The tests exercise the actual stdio adapter, Unix socket, TDLib objects and SQLite projection. They do not authenticate or exercise a Telegram server.

The [Swift owner controls](operator-guide.md#revoke-reader-access-from-swift) can revoke one entry or all read access while the worker runs.

An optional [test-network permission check](operator-guide.md#test-network-text-permissions) asks whether the configured chat permits free text messages. The result appears once in the owner terminal. The reader exposes no send tools.

The experimental account loop targets Telegram's test DC exclusively. It supports one explicitly configured account and up to 16 [read-only chats or topics](operator-guide.md#multiple-test-chats) per process. The expected user ID must match getMe before chat lookup. Disconnects discard projections. Reconnection rechecks identity, chat classification and protection before returning a bounded history snapshot. Reported coverage stays partial. Known deleted IDs are fenced across reconnects in the same process. Exhausting the deletion budget revokes the feed. A restart loses these in-memory records.

The test-DC reader is an internal, read-only development tool. It requires a foreground terminal for every login field. It refuses stdin pipes, disables terminal echo and core dumps, and directs TDLib logging to an empty stream. Never provide credentials via command arguments, environment variables, MCP or chat. A dedicated operator must supply the expected numeric test account, signed chat ID, topic (zero for none), history window in days, API ID and lowercase hexadecimal API hash. Use an independently generated 32-byte random database key encoded as 64 lowercase hexadecimal digits. Retain the key in an operator-controlled secret store for restarts. The length check does not measure randomness.

The reader creates a private directory next to the socket with the suffix `.td`. An owner-only marker binds the directory to the test account and API ID. This prevents accidental reuse of unrelated directories. It cannot defend against a malicious process under the same user. Authorization and verified read availability are reported separately. Test authentication does not enable sends. There is no production account mode, protected launcher or unattended key provisioning. The MCP parser and test client currently share a process. Do not use this build for confidential traffic.

Offline QA runs `tests/login.py` from the native build script against a separate executable with no TDLib dependency. It uses generated markers in a pseudo-terminal. The reader itself is also checked for refusal of noninteractive login before opening a socket. No login or network verification is implied.

### Attachment simulation

Use stage_file on the same MCP connection as propose_action. Begin with chat, name (a basename only), total size in bytes, lowercase sha256, offset zero and a lowercase hex chunk. Subsequent chunks repeat the metadata and include the file token and exact next byte offset. A connection holds one upload, replaced when a new one starts. The limits are 256 KiB decoded per chunk, 10 MiB per document and five minutes of token validity. Expired tokens cannot attach bytes. A background sweep runs once per second to release expired uploads and proposals, including on idle connections. Changing permissions discards staged bytes for the affected scope. Emergency stop clears all staged uploads. This releases allocations without guaranteeing secure memory erasure.

Pass the complete token as `file` on a proposal with a caption. Omit `media` for a document or set `"media":"photo"` for an inline photo. The CLI accepts either `--file PATH` or `--photo PATH`. Switching modes requires a new action ID and fresh authorization.

Photo proposals accept static PNG and common 8-bit baseline or progressive JPEG headers with lowercase `.png`, `.jpg` or `.jpeg` extensions. Local limits are 10,000,000 bytes, positive dimensions adding up to at most 10,000 pixels and a maximum aspect ratio of 20 to 1. The worker checks container structure without decoding pixels, verifying image integrity or stripping metadata. Remove sensitive metadata before staging. Treat the digest as proof of the original input only. Telegram may recompress a photo.

Application data is copied into the proposal and the fingerprint includes the filename and bytes. The simulated support policy requires both an instruction and confirmation for a document reply. The review app shows byte count, SHA-256 and a paged hex and printable ASCII view of the exact proposal bytes. The owner can inspect the entire file without executing document parsers. This view does not render PDFs or images. Preview access ends when the proposal leaves the queue.

The offline native dispatch test maps an approved snapshot into TDLib photo, document, reply and reaction requests. The worker removes temporary files when it releases a request. On startup it also recovers abandoned uploads in the same private directory. The native preflight checks typed TDLib results for account, destination, permissions and cost. The response collector checks client identity, request IDs and expiry. A logged-out TDLib client verifies the first denial. Tests supply successful responses offline. Pilot uploads have only been tested offline. Production still needs an isolated worker account, a stable private staging root and a verified source of fresh Telegram results.

### Native delivery QA

The native build runs a dedicated daemon fixture with the real stdio MCP adapter. It exercises proposal, instruction, exact confirmation, typed TDLib send requests, pending state, uncertain timeouts, delayed final receipts, failure and daemon crash recovery. An inherited test pipe feeds synthetic updates. The fixture has no network client. It is a separate binary from the normal daemon.

The native replay worker allows one cancellable permission check at a time. Once checks pass, the delivery worker tracks at most 32 in-flight actions per client. A pending message has no public receipt. It must match the submission identifier, outgoing direction, chat and topic. A matching final success replaces the temporary reference with the Telegram message ID. A successful reaction records its target ID. Uncertainty after 120 seconds retains staged bytes until completion or client shutdown. The worker never automatically resubmits. A policy change hides the previous actions from agents while still allowing the worker to reconcile their receipts. After a crash the in-memory correlation is lost and unresolved sends stay unknown pending independent review.
