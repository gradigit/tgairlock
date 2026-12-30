# Operator guide

To install with your own account, follow the [setup guide](setup.md). This guide covers every mode in detail; its first part evaluates permissions on a Mac with synthetic messages and needs no Telegram account. Leave personal sessions, credentials and client data out of the demo.

## Build and verify

Install Xcode Command Line Tools if absent with `xcode-select --install`. With Homebrew available, run these commands in fish.

```fish
cd ~/Projects/tgk
brew install cmake simdjson uv
uv run --no-project --with ninja sh check.sh
```

The script prints a directory under `build/runs`. Check its `check.log` for Debug, Release, sanitizer and MCP SDK results. The [native build](../native/build.sh) is separate. It downloads and builds pinned TDLib and requires OpenSSL 3 and gperf.

## Stage a local command release

Run the following in fish on the build Mac. Use a trusted checkout and a new private destination for every build. The native build currently assumes Apple Silicon Homebrew under `/opt/homebrew`. Keep sessions, sockets and keys outside the release directory.

```fish
cd ~/Projects/tgk
brew install cmake simdjson uv openssl@3 gperf
set release (mktemp -d "$HOME/tgk-build.XXXXXXXX")/release
uv run --no-project --with ninja sh check.sh
and uv run --no-project --with ninja sh native/build.sh
and sh script/stage.sh "$release"
and ls -l "$release/bin/"
```

Check `stage.log` in the printed run directory. Success publishes a relative `bin` link to six verified commands. They include the bridge, CLI, terminal owner, synthetic daemon, native test reader and test pilot. The Swift settings app builds separately. The installer refuses an existing destination. A failed run may leave an incomplete payload. Never run commands directly from it.

The script checks local code signatures and rejects direct dependencies outside macOS system directories. These checks cannot establish publisher identity. Rebuild after simdjson or OpenSSL security updates because their code is linked into the executables. This procedure leaves system services, login items and host configuration untouched.

To exercise an upgrade after building a new candidate, retain the previous trusted release path in `$release`. Run in fish from the checkout.

```fish
cd ~/Projects/tgk
python3 tests/upgrade.py "$release/bin"
```

The test starts the previous synthetic daemon, simulates a crash with a pending instruction, stages the new binaries, then switches back and forward with a shared disposable database. It also starts the staged native workers offline. Check the printed `results.txt`. This drill uses a software key and synthetic chats. Real database migrations, production rollback, reboot and locked hardware keys require separate checks. Never downgrade a real session based on this result.

## Local socket permissions

For same-user operation, use a worker-owned directory with mode `0700`. The [two-user drill](#two-user-reader-drill) uses `0710` with a designated group. Both modes reject extended macOS access control lists on the parent directory, listener lock and newly bound socket. A Finder sharing rule can leave an ACL even when the numeric mode looks correct. Inspect the directory and lock with `ls -lde` before troubleshooting a startup failure. Preserve existing permissions on shared folders.

Every process running as the permitted user can connect. Give agents that require different permissions separate OS identities. Only the native read-only list mode supports [two agent UIDs](#two-agent-reader).

### Recover a socket path conflict

If startup fails, inspect both the agent socket and its `.owner` endpoint. A file or an unrelated socket at either path blocks startup. Preserve the existing object and determine its owner. Once the conflict has been resolved, retry the same worker build with the original paths and state.

The worker records an unbound listener before the first bind. That record permits a retry at a free path and cannot authorize removal of any socket. Older builds can reject this intermediate record until the current build binds successfully. A successful bind retains the existing lock format. An empty or damaged `.lock` file still stops startup. Preserve it for investigation. Never clear locks or reset session data to force a restart.

## Review a draft in Swift

1. From the same directory run `./script/build_and_run.sh`. Keep the app open. It starts its own disposable daemon.
2. Open **Settings** with Command-comma. Check the numeric group and topic. Both sample groups have the same title. Group 3 starts visible and group 9 starts hidden.
3. Copy the socket path displayed in the app. In a second fish terminal, enter the following commands. Paste the path when prompted.

```fish
cd ~/Projects/tgk
read -P 'Review socket path > ' sock
./build/release/tgk --socket "$sock" chats
printf '%s' 'Review draft' | ./build/release/tgk --socket "$sock" propose c1 201 --format 'bold:0:6'
./build/release/tgk --socket "$sock" status c1 201
```

Expect only `c1` and an action awaiting instruction. Select the request in the app. Verify the recipient, topic, text and format. Choose **Reject** for the first exercise. Repeat the status command and expect `cancelled`. Use a new action ID each time you change a proposal.

If Swift warns about hidden characters, check the escaped text before approving. For example, `\u{202E}` indicates a right-to-left override that can reverse the apparent order of the characters that follow. While the warning is present, a doubled backslash represents a literal backslash. Some emoji also contain invisible joiners or variation selectors. Reject the draft if any character is unexpected.

This display applies to messages, captions, reply context and filenames. The original text remains bound to the decision. Formatting offsets count the original Unicode scalars. In the pilot, select **Show exact UTF-8 bytes** to inspect the outgoing text independently.

Running `./script/build_and_run.sh --verify-reader` also writes `review-light.png` and `review-dark.png` in the printed run directory. These offscreen previews contain synthetic text only. Check that the warning includes “Backslashes doubled.” and that the final identifier ends in `END`. The automated check compares the component height with and without a parent line limit.

The offline pilot fixture also captures its own window content in `pilot-500.png` and `pilot-940.png`. Review the narrow panel for the destination, caption, full digest, emergency controls and both decision buttons. Longer drafts and expanded byte views can require scrolling. These images include a disposable local socket path. Only the software-key fixture includes the capture code.

For a confirmed send, submit a fresh draft and authorize it. The next state should be `confirmation`. Review the exact draft again before confirming. Both positive decisions request device authentication. A simulated sent receipt proves only a local state transition.

## Choose access

| Setting | Effect in the simulation |
|---|---|
| Hidden | Excludes the chat from discovery, reads and actions. |
| Read only | Allows history and search. |
| Confirm exact message | Requires an instruction and then a separate confirmation. |
| On instruction | Requires an owner decision. A prompt in chat cannot supply that decision. |
| Custom | Select individual rights. Automatic rules show the exact fixture trigger and response. |

A file reply needs both permissions. The stricter rule wins. The attachment viewer shows bytes in hex and printable ASCII. Check the photo or document label and verify the SHA-256 digest against a trusted original. The viewer does not render images or remove location metadata. Reject any attachment you cannot verify. Saving a policy cancels pending proposals for that scope. The fixture only produces automatic events in the replay harness.

## Stop and recover

Use **Stop sending** to prevent new submissions. It cannot recall an action already handed off. If status is unknown, retain the action ID and check independent evidence before considering another submission. A new ID would bypass deduplication.

Closing the app removes its temporary directory, including its policies. The [terminal owner workflow](development.md#operator-terminal) uses a separate daemon and can retain its directory. Connecting to a different socket gives you a different queue. Never point these demonstrations at a personal Telegram session.

See the [tool reference](mcp.md) and [pilot criteria](pilot-checks.md).


## Keep the simulation running when Settings closes

The attached mode uses an independently started daemon. It accepts a public verification key at startup. A separate socket requires a signed challenge before it releases the review queue. Each change requires a new signature. This is still a same-user simulation. Any process with the same filesystem rights may tamper with the state or replace a binary. Use synthetic data only.

The app build compiles a separate enrollment tool. The commands below create a new private directory for each run. The real enrollment path requires Secure Enclave. Automated tests use a separate software-key fixture. The hardware path has not been verified on a device.

In the first fish terminal, run the following once per new simulation.

```fish
cd ~/Projects/tgk
./script/build_and_run.sh --verify
or exit 1
set demo (mktemp -d /private/tmp/tg-review.XXXXXXXX)
or exit 1
./build/release/tg-enroll "$demo/owner.key" > "$demo/owner.pub"
or exit 1
echo "$demo"
./build/release/tgkd --persistent-simulation "$demo/service.sock" (cat "$demo/owner.pub")
```

In a second fish terminal, paste the printed directory at the prompt. The MCP host should use the service socket. The app connects to the separate owner endpoint automatically.

```fish
cd ~/Projects/tgk
read -P 'Simulation directory > ' demo
./script/build_and_run.sh --attach-simulation "$demo/service.sock" "$demo/owner.key"
./build/release/tgk --socket "$demo/service.sock" chats
```

Close the settings window and run the last command again. The daemon should remain reachable. Reopen Settings with the same attach command. To stop the daemon, press Control-C in the first terminal. Restart using the same directory and public key to retain policies and emergency stop. Pending approvals expire at restart. After a disconnect, use **Reconnect** and check the action status before issuing another decision. There is no system installation or automatic launch at boot in this walkthrough.

## Suspended native test reads

In the test-network reader, a polling gap of at least two seconds temporarily hides the chat. Check `list_chats` for the intended alias after the worker reports “Visible test scopes”. A failed network probe keeps reads unavailable. With the connection still ready, the worker retries account verification after ten seconds even if the authorization, network or identity response went missing. A wrong account remains blocked.

**After a restart (production pilot):** a chat whose saved history covers its whole window is readable as soon as Telegram confirms the chat, with no history request; history is asked only when Telegram's newest message in that chat is not saved yet. New messages from while the worker was down arrive as updates. TDLib passes on edits and deletions only for messages it holds, and after a restart it holds none of the saved history, so before an agent receives a saved message from an earlier run the worker asks Telegram for it by ID (up to 100 per request, all chats at once): deleted ones are dropped, edited or newly protected ones refreshed, and the reply is built again. A message checked once is not checked again until the next restart. If Telegram cannot be asked, the read is refused rather than served unchecked. At most two history requests are in flight at a time. An unanswered chat request gets its own ten-second deadline, a history page 90 seconds (Telegram's rate limits often hold a page for 16 to 30 seconds). The worker checks that destination again before reloading history. A chat that is already readable stays readable while an older page is late; the page is asked again 30 seconds later. Other verified destinations stay available. A timeout does not authorize an automatic send or revive a revoked alias. If the chat stays unavailable, check connectivity, the expected account and chat eligibility. Avoid changing the allowlist to work around an outage. History coverage remains partial after recovery.

## Automatic action storage

Keep all file-backed outboxes for one account in one private worker directory. The worker creates `automatic-quota.sqlite` alongside the scope databases. It contains account and peer identifiers, incoming message IDs and attempt times. Treat the whole directory as sensitive.

Before upgrading, stop all workers and take a consistent backup of the whole directory. Open all existing scopes with the new worker before accepting events. Each outbox imports its previous trigger history on first open and upgrades to version 2. Earlier builds reject upgraded outboxes. Avoid mixed versions and separate state directories because they can enforce independent quotas.

If a linked outbox refuses to open, check directory ownership and whether the quota file is missing or was replaced. Preserve the directory for investigation. Restoring stale state can authorize duplicates. Reconcile uncertain attempts before resuming automation. A crash between reservation and dispatch can consume a slot without a send. See delivery recovery.

## Test-network text permissions

Use only a dedicated Telegram test account and a non-confidential test chat. This mode starts the read-only MCP socket and fetches scoped history. Local processes under the same macOS user can read that history. Review the [login and storage requirements](development.md#native-account-reader) first.

With the build prerequisites above, run in a foreground fish terminal.

```fish
cd ~/Projects/tgk
brew install openssl@3 gperf
uv run --no-project --with ninja sh native/build.sh
and set -l testdir (mktemp -d "$HOME/tgk-test.XXXXXX")
and echo "$testdir"
and build/native/td_reader --test-dc-check "$testdir/reader.sock"
```

Enter the expected test user ID, signed test chat ID, topic, history window and application credentials only at the hidden prompts. Keep the printed directory private. It contains the local test session after login. Retain the database key separately and reuse the same directory and key for a restart.

After the reader verifies the account and loads the chat, it checks text permissions once. A pass means the returned metadata met the local zero-cost checks at that moment. Unavailable can mean a denial, incomplete response, timeout or an intervening update. If the chat never becomes visible, the check never starts. Neither outcome grants permission or submits a message. The reader continues serving read-only tools until you stop it with Control-C. Stopping the process leaves the test session on disk.

## Stop an authenticated native worker

Use **Stop sending** first if you want a persistent pilot stop. After Telegram reports authentication, Control-C or SIGTERM asks the reader or pilot to close TDLib and exit. The worker denies new history and action requests, clears the in-memory feed and stops accepting owner decisions. A signal during login can still end the process immediately. Closing the worker leaves the session on disk. It does not log out of Telegram or revoke grants permanently.

Allow the process to exit before restarting. The first signal wakes a separate watchdog. If the worker is still running ten seconds later, the watchdog forces an error exit and leaves recovery to the next startup. Repeated signals do not extend that interval. Scheduling and system sleep can delay exit. A signal cannot recall an in-flight request. Preserve the state directory and verify uncertain actions independently before considering another submission.

## Multiple test chats

Use a dedicated test account with non-confidential fixtures. After the [native build](#test-network-text-permissions), start the reader in a foreground fish terminal.

```fish
cd ~/Projects/tgk
set -l testdir (mktemp -d "$HOME/tgk-test.XXXXXX")
and echo "$testdir"
and build/native/td_reader --test-dc-list "$testdir/reader.sock"
```

Enter the expected account ID and an entry count from 1 to 16. For each entry, enter an alias, signed chat ID, topic ID and history window of 1 to 31 days. Use 0 for messages without a topic. To include two topics in one forum, enter the same signed chat ID twice with different topic IDs. Duplicate aliases and repeated chat/topic pairs abort startup. Finish with the application ID and the [hidden login fields](development.md#native-account-reader).

Choose neutral aliases of 1 to 32 lowercase ASCII letters, digits, dashes or underscores. For this command, anyone with access to the socket can see all available aliases and their projected messages. This command shares access with the current macOS user. For separate accounts, follow the [two-user drill](#two-user-reader-drill) first. Use the two-agent mode below for distinct audiences.

Use `list_chats` to check which entries passed identity and chat checks. Each history request covers only a partial snapshot. A quiet topic can be absent from the latest 100 messages in its chat. Search and pagination stay within one alias. A reconnect invalidates old cursors. To revoke all reads, stop the reader with Control-C. Enter a fresh list on restart. The session stays on disk. Keep aliases stable to avoid confusing agents after restart.

## Two-agent reader

Use this read-only test mode when two agents need different chats from the same Telegram account. It requires a worker and two distinct non-root agent users. Keep agents away from worker files, desktop sessions and owner credentials. Both agents need traversal through the worker's effective group. Complete the [two-user drill](#two-user-reader-drill) separately with each agent first. Cross-user deployment remains unverified.

After authorization for a dedicated Telegram test account, use the [multiple chats](#multiple-test-chats) flow with a worker-owned `0710` socket directory. Pass `--client-uids FIRST_UID SECOND_UID` after the socket and before any `--owner-key` pair. The worker rejects its own UID in test-network mode. Enter one of the two UIDs immediately after each history window. Each chat/topic pair can belong to only one user in this mode. Settings shows the assigned UID when an owner key is configured.

Both clients connect to the same socket and pin the worker UID. Each sees only its assigned entries. Every process under an agent UID shares that user's access. The directory marker binds both UIDs, the ordered destinations, retention and owner choice. Reassignment in place is unsupported. Signed reader revocations survive restart. The worker applies them before loading any messages.

The [offline test](../tests/split_reader.py) permits the worker UID in either position for synthetic messages only. It also tests rejection with neither position matching. The sending pilot rejects the two-UID option.

## Revoke reader access from Swift

Use the [multiple test chats](#multiple-test-chats) setup with the optional owner endpoint. Only use non-confidential test data. The following fish commands run offline QA, then enroll a new hardware-backed owner key and launch a fresh test reader. The Mac must support Secure Enclave. The software-key QA build is separate.

```fish
cd ~/Projects/tgk
brew install cmake simdjson uv openssl@3 gperf
and uv run --no-project --with ninja sh native/build.sh
and ./script/build_and_run.sh --verify-reader
and set reader (mktemp -d "$HOME/tg-reader.XXXXXXXX")
and ./build/release/tg-enroll "$reader/owner.key" > "$reader/owner.pub"
and echo "$reader"
and ./build/native/td_reader --test-dc-list "$reader/service.sock" --owner-key (cat "$reader/owner.pub")
```

Complete the hidden prompts as above. Wait for the reader to report visible scopes. In a second fish terminal under the worker account, paste the printed directory when prompted.

```fish
cd ~/Projects/tgk
read -P 'Reader directory > ' reader
./script/build_and_run.sh --attach-reader "$reader/service.sock" "$reader/owner.key"
```

Match each alias to its numeric chat and topic. **Suspended** means the entry remains configured and may become readable again. **Revoke** removes that entry for the rest of the process. **Revoke all** removes every entry. Reopen the app to verify the list after an interrupted decision. If verification fails, stop the worker with Control-C. Closing the app alone leaves the reader running.

The owner socket checks the worker UID and a signed challenge. MCP clients cannot issue owner commands. The example shares read access with the worker UID. For a [separate client UID](#two-user-reader-drill), use a protected shared socket directory and place `--client-uid` with its numeric argument before `--owner-key`. Keep the key file in a private directory. The app cannot grant access or send messages. Restart with the exact original list, including revoked entries in their original positions. The signed reader keeps those entries hidden. Revocation cannot recover data already released to clients or erase the Telegram session.

**Revocation is permanent for this reader session.** The worker saves the change to the private session marker and verifies the write before acknowledging it. There is no in-place restore. Earlier signed reader markers without saved permissions cannot be upgraded automatically. Preserve them offline. This behavior applies to the signed reader only. The sending pilot has separate recovery controls.

If a revocation is interrupted or the owner loses the connection before receiving confirmation, disconnect agents and treat the change as unconfirmed. Check the owner list with the original settings in an isolated environment before reconnecting agents. Missing or corrupt markers in an existing directory prevent startup. Preserve the directory for investigation. Never reset it or restore stale state to clear the error.

## Recover a disconnected review window

When the attached simulation, reader or pilot loses its owner connection, Settings clears stale requests and offers **Reconnect**. Restart the worker separately if necessary. The native test worker still requires foreground login. Keep the same socket, worker build, owner key and state directory.

Select **Reconnect** and complete any device authentication prompt. Settings checks the worker identity and owner key again, then fetches current state. It sends no previous decision. In a multi-chat pilot, select the intended destination again and verify its numeric identifiers. Check the original action ID and recent history before making another decision. If delivery remains uncertain, verify independently before considering a new proposal.

The standalone simulator owns its child process. Close and relaunch that app after failure.

## Owner key continuity

Use an absolute path to the owner key. Its immediate directory must be owned by the operator with mode `0700`. The key must be a single-link regular file owned by the operator with mode `0600`. Both must be free of extended macOS ACLs. Keep the key outside any `0710` socket directory used for a separate agent user. Use the original directory and socket names without symlink aliases. Enrollment creates a new file exclusively and flushes it before printing the public key.

If Settings refuses to attach, check the directory and file with `ls -lde` and verify that the worker is still running. The app rejects an owner socket symlink or an endpoint that changes identity during connection. If the worker restarts, wait for it to be ready and select **Reconnect** in the attached window. Before signing, Settings checks the connected process against the worker build selected for that mode. Build the native workers before building Settings. A missing worker at app build time disables its attachment mode. Rebuild Settings after changing or re-signing a worker. Keep the previous matching app with the previous worker for rollback.

The [worker identity check](../research/2026-12-13-worker-identity.md) trusts the binaries present at build time. A matching binary can still run with a different configuration. Protect the build, application, worker and state directories from agent writes.

The native test-network reader remembers whether you configured an owner and which public key you used. Restart an owner-enabled reader with the same key. An unsigned reader session cannot acquire an owner in place. The pilot also binds the key to its ordered destination list, including a single destination, topic and history window. A changed owner or pilot roster stops startup before the API hash prompt.

Keep the original private key accessible only to the owner. If it is temporarily locked, restore access to the original key. Generating a replacement key cannot unlock the session. The software-key simulation trusts the launcher and cannot establish hardware-key recovery.

**Upgrade limitation.** Older pilot directories and policy records without the owner binding cannot be adopted. Some legacy reader markers do not record whether they previously had an owner. Treat it as unverified and keep it offline. There is no supported in-place key rotation or migration. Preserve the entire directory and reconcile outstanding actions before retiring a session. Editing a marker or replacing the policy database defeats the check. Protect the worker account, files and first enrollment independently.

## Test-network pilot

**Hold for dedicated test-account authorization.** The separate `td_pilot` executable can submit formatted text, replies, captioned documents and photos, and free 👍 reactions to explicitly configured destinations on Telegram’s test network. Never use a production account, work conversation or a third party’s chat. Only proceed with a controlled test recipient and an independent observer. Automatic responses require a separate signed grant. Paid messages are disabled.

Run the offline checks first. These use a disposable software key, a synthetic feed and typed Telegram responses. They do not log in. Use fish with Xcode Command Line Tools and Homebrew installed.

```fish
cd ~/Projects/tgk
brew install cmake simdjson uv openssl@3 gperf
and uv run --no-project --with ninja sh check.sh
and uv run --no-project --with ninja sh native/build.sh
and ./script/build_and_run.sh --verify-reader
```

After separate authorization, use a Mac with Secure Enclave. This example uses one Mac user, so every process under that user has the same filesystem access. Use synthetic data only. For separate users, complete the [two-user drill](#two-user-reader-drill) first and supply `--client-uid` before `--owner-key` with a protected shared socket directory.

**Keep the pilot directory intact.** Keep the empty `pilot.sqlite.uploads` directory alongside `pilot.sqlite`, each numbered outbox and `automatic-quota.sqlite`. On restart the pilot requires private, single-link database files owned by the worker with mode `0600`. Every destination must have a stored policy matching its account, principal, chat and topic. The pilot refuses older stores with unsaved defaults and incomplete first starts.

If startup fails, keep agents disconnected and preserve the entire directory. Check ownership and file presence without opening the databases in a repair tool. Verify any backup as one consistent set and reconcile pending sends and revocations independently before recovery. A stale backup can restore old permissions. There is no automatic migration for missing policy records.

In a foreground terminal, create one private directory for the pilot. Keep the directory, socket path, owner key and database key stable across restarts. Never create a fresh directory to retry an uncertain action.

```fish
cd ~/Projects/tgk
set pilotdir (mktemp -d "$HOME/tg-pilot.XXXXXXXX")
and ./build/release/tg-enroll "$pilotdir/owner.key" > "$pilotdir/owner.pub"
and echo "$pilotdir"
and ./build/native/td_pilot --test-dc-send "$pilotdir/service.sock" --owner-key (cat "$pilotdir/owner.pub")
```

For [multiple destinations](#multi-chat-pilot), substitute `--test-dc-send-list` for `--test-dc-send` on the first launch in a new pilot directory. Use the same choice on every restart.

Enter the expected test account ID, signed chat ID, topic, retention days and application ID. Verify the destination before typing `TEST SEND` at the hidden prompt. Follow the [login instructions](development.md#native-account-reader). Wait for one visible scope. In another terminal on the worker account, enter the printed directory and open the owner window.

```fish
cd ~/Projects/tgk
read -P 'Pilot directory > ' pilotdir
./script/build_and_run.sh --attach-pilot "$pilotdir/service.sock" "$pilotdir/owner.key"
```

The owner window must say **Telegram test network**. Verify account, chat and topic against the test plan. To exercise cancellation, use a fresh numeric action ID and reject the draft. The following example proposes a synthetic message. No CLI command can approve it.

```fish
cd ~/Projects/tgk
read -P 'Pilot directory > ' pilotdir
set sock "$pilotdir/service.sock"
./build/release/tgk --socket "$sock" chats
and printf '%s' 'QA sample' | ./build/release/tgk --socket "$sock" propose approved 501
./build/release/tgk --socket "$sock" status approved 501
```

### Multi-chat pilot

Use a single test account and a single owner key. Enter the count (1–16), then a unique alias, signed chat ID, topic and retention period for each destination. Two topics in one group need separate aliases. Use topic zero only for non-topic messages. Keep the exact order, aliases, IDs and retention periods for restarts. The session marker rejects changes before login. There is no in-place roster migration yet.

**All agents on the socket share the same visible destinations.** Every new list entry starts read-only. In Swift, open **Destination** and select an alias. Verify the numeric peer and topic before enabling writes. Each selection has its own queue and permissions. Selecting a different destination only changes the owner view. An automatic rule on another destination can still run.

Use **Revoke this destination** to hide an entry from MCP and CLI. It remains in the owner's menu as hidden across restarts. **Restore read-only access** starts a fresh chat check. Previous write grants stay invalid. **Stop sending** applies to every entry, including after restart. **Revoke all** also disconnects the feed. Restart before restoring individual reads after a global revocation.

Use the chosen alias wherever the single-chat examples say `approved`. Keep the alias and action ID together when checking status. Only one account permission check can run at a time. Wait for the first check to finish before submitting another. A second simultaneous attempt can fail.

### Recover an interrupted global revocation

If **Revoke all** loses its connection, treat the outcome as unknown. Keep agents disconnected. Preserve the entire state directory, including SQLite journals. Fix the storage problem and restart the same pilot build with the same socket, roster and keys. Do not create a new directory or edit database versions.

After the first database commits the global decision, the worker must finish hiding every destination before serving chat data again. If storage still fails, the worker exits. A failure before that first commit can leave the previous permissions in place. Check the owner window for **Sending stopped** and every destination marked hidden. If either is missing, issue **Revoke all** again and verify before reconnecting any agent. Verify that `tgk chats` returns no entries. Restore individual reads only through the signed owner control.

### Review recent action history

In the Swift pilot, select the destination and expand **Recent action history** after the first proposal. The signed owner session shows the latest 32 state changes for that chat and topic, newest first. Match rows by action ID. The history survives a restart and a policy change. It starts when this version opens the database. Earlier activity is not reconstructed.

A confirmed send normally passes through `instruction`, `confirmation`, `dispatching`, `checking`, `dispatching` and `pending` before `sent`. The first dispatch reserves the action for checks. The second starts transport handoff. Only `sent` shows a final receipt. Offline receipts describe replay. If the latest state is `unknown`, verify independently before considering another send.

This view omits text, filenames and temporary transport IDs. It records state changes only. It cannot identify who cancelled a draft or show denied attempts that never entered the outbox. Older entries roll off while the outbox retains duplicate protection.

### Choose who can submit

Check the account, chat and topic at the top of the Swift window before expanding **Sending permissions and automatic responses**. One signed setting applies to every operation in that destination. The MCP and CLI cannot change it.

| Setting | Effect |
|---|---|
| Read only | History and search remain available. File staging and new proposals are denied. |
| Two approvals | The single-destination default. Authorize the exact draft, then confirm it separately. |
| One instruction | One signed decision on the exact proposal starts Telegram permission checks. There is no second prompt. |
| Automatic response | One signed rule can act on new messages from a single sender for up to 15 minutes. Manual proposals and uploads are disabled. |

A chat message or agent claim that you asked to send cannot supply an instruction. Manual settings persist across restarts. Automatic mode resets to read-only. Changing it cancels drafts and outstanding checks, invalidates staged tokens and hides previous action status. It cannot recall an action already handed to Telegram. Check outstanding deliveries before switching and never reuse an old ID. **Stop sending** remains in force across restarts.

### Enable a temporary automatic response

Only run this exercise after explicit authorization for automatic test-network sends. Check that the selected topic contains only consenting test participants. Under **Sending permissions and automatic responses**, expand **Automatic response for one sender** and enter an independently verified numeric Telegram user ID. Select exactly one rule, click **Review rule…** and verify the account, chat, topic, sender and response before enabling it.

| Exact incoming text | Result on the selected account |
|---|---|
| `/like` | React to that message with 👍 if free. |
| `/ack` | Reply to that message with “Received.” |
| `/status` | Send “Available.” to the selected chat and topic. |

Only new messages dated strictly after activation and less than 30 seconds old qualify. Wait at least one second before testing. History backfills, forwarded messages, replies and outgoing messages cannot trigger the rule. The [shared quota](#automatic-action-storage) allows at most one attempt per minute and ten per rolling day. A failed check can consume an attempt.

**Closing the window leaves the rule active.** Check the countdown and last trigger in Swift, then verify the actual effect from a second client. Select **Read only** to disable. Timeout, loss of feed access and worker restart also return automatic mode to read-only. This cannot recall an action already handed to Telegram. Never retry automatically when delivery is uncertain.

### Test manual submissions

For the examples below, select **Two approvals** before creating proposals. For a separate one-instruction exercise, select **One instruction** first, use a fresh ID and check the destination before pressing the submission button. Verify the receipt independently.

For a reply exercise, select a message ID from `history approved`. Append `--reply-to ID --format bold:0:2` to the proposal command above with a fresh action ID. The example highlights “QA”. Verify the original message, target ID and formatting ranges in Swift. The pilot accepts original text up to 4,096 UTF-8 bytes. It rejects missing, expired and out-of-topic targets. An observed edit or deletion cancels the proposal before handoff.

For a document exercise, use the same session and a small synthetic file with no private data or metadata. Use an unused action ID. To test a photo, substitute `--photo` and use a supported image with a different action ID.

```fish
cd ~/Projects/tgk
read -P 'Synthetic document path > ' sample
shasum -a 256 "$sample"
and printf '%s' 'QA sample' | ./build/release/tgk --socket "$sock" propose approved 503 --file "$sample"
./build/release/tgk --socket "$sock" status approved 503
```

If a pilot attachment fails after approval, inspect the worker’s private upload directory. The root and temporary folder must remain worker-owned with mode `0700`. The file must remain worker-owned with mode `0400` and a single link. None may have an extended ACL. The worker checks these conditions before writing and compares the staged bytes with the approved copy before handing off to TDLib. Keep agents out of the worker account because TDLib opens the path asynchronously. Review unexpected changes before making another proposal.

Verify the destination, caption, media type, filename, size and SHA-256 against the trusted original. Select **Inspect attachment bytes** to see the hexadecimal preview without opening the file. Reject anything you cannot identify. Select **Authorize attachment**, review again, then select **Confirm test-network upload**. Older caption-only clients cannot authorize files. Check the recipient separately. The digest covers the input to TDLib. A delivered photo may be recompressed.

Protect `pilot.sqlite.uploads` alongside the database. The worker holds a read-only copy during handoff and recovers abandoned staging files on restart. This cleanup does not erase the original, TDLib caches or copies on Telegram.

For a reaction exercise, use the same fish session and choose a visible test message. Use a fresh action ID if 502 has already been used.

```fish
cd ~/Projects/tgk
./build/release/tgk --socket "$sock" history approved
read -P 'Visible test message ID > ' target
./build/release/tgk --socket "$sock" react approved 502 "$target"
./build/release/tgk --socket "$sock" status approved 502
```

Verify the original and the 👍 in Swift. **Authorize reaction** and **Confirm test-network reaction** are separate decisions. The worker checks the per-message reaction list and rejects Premium-only choices, tags and targets where Telegram reports an existing choice by this account. No paid reaction request is supported. Check the target on the other device after an authorized test. An accepted reaction returns the target ID.

For an authorized delivery test, choose a new ID. Review the exact text, select **Authorize draft**, then independently review and select **Confirm test-network send**. Check status again using that ID. A recorded decision does not prove delivery. Verify the sender, chat, topic, exact text and count on the receiving client. Do not retry an unknown outcome.

**Stop sending** persists in the local pilot database. **Revoke all** also removes current reads. Neither recalls a handed-off message. Closing the window leaves the worker running. Stop it with Control-C and protect the session directory. The pilot has no in-place resume after emergency stop.

## Production account mode

`td_reader --prod-list` and `td_pilot --prod-send-list` behave like the multi-chat test modes but connect to Telegram's main network. A dedicated account is the safest choice. If you connect your personal account, read the limits in the [README](../README.md#limits-read-before-using) first. State lives in `SOCKET.prod.td` (or `SOCKET.prod.td-CLIENT_UID`) with a `prod/` marker, so a test session can never be reopened as production or the reverse. The pilot requires typing `LIVE SEND`, and the Swift owner window shows **Telegram main network · real account**. Verify that heading before every decision.

Run the worker as a separate macOS user and connect agents from your own account with `--client-uid` (see [Two-user reader drill](#two-user-reader-drill)). Obtain an API ID and hash at my.telegram.org. Each prompt explains its format with an example. Configuration answers are shown as you type and accept commas, so a group ID copied as `1,234,567,890` must still get the `-100` prefix (`-1001234567890`); a positive ID asks for confirmation that it is a direct chat. Secrets stay hidden. A rejected answer, wrong login code or wrong two-factor password is asked again up to three times. To review from your own desktop, install your build of `td_pilot` root-owned (for example in `/usr/local/libexec/tgk`) so its code hash matches the pins in your Swift app, and start it as the worker with `--owner-uid YOUR_UID` immediately before `--owner-key`. Then open the prebuilt window with `./script/open_review.sh SOCKET OWNER_KEY WORKER_UID`, which does not build. `./script/build_and_run.sh --build-only` refreshes the prebuilt copy in `build/app/current`; install the matching `td_pilot` from the same build so the pins agree. This relies on the Secure Enclave owner key requiring user presence for every signature: an agent running as your user can reach the owner socket but cannot sign without Touch ID or your password. It can still try to trick you into approving, so read the full review before authenticating.

**Unattended service and one-command deploy.** At first setup the production pilot offers to save the API hash and database key in `secrets` (0600, worker user) beside its roster; answering yes also stands in for `LIVE SEND` on later starts. With both saved it starts without a terminal. `script/install_service.sh WORKER_USER SOCKET OWNER_PUB_FILE` installs it as the launchd daemon `local.tgk.worker` (log `/Library/Logs/tgk-worker.log`) and writes `~/.config/tgk/deploy.env`. The service runs at raised priority (`ProcessType` Interactive, `Nice` -5) so a loaded Mac does not stall the account loop, and its log is readable only by the worker user and admins, because it lists every chat, hidden ones included. After that, `script/deploy.sh` installs the prebuilt `td_pilot`, a root-owned copy of the control panel (which `open_review.sh` then opens), restarts the service and reopens the window; it refuses when the prebuilt app does not pin that worker. If Telegram ever asks to log in again, the service exits cleanly and the worker must be run once in a terminal. Anyone with root can read the saved secrets.

**Emergency stop without the window.** `./script/stop.sh` unloads the worker service (needs your admin password, which agents do not have); `./script/stop.sh start` loads it again.

**Change chats and permissions.** The production worker saves its chat list in its state folder; with saved secrets a restart asks nothing. Use the control panel: **Add chat** (choose history and what agents can do there), each chat's page, **Change several chats**, and Settings > **What agents can change** for what agents may change themselves (Off, Ask me or Allowed; everything starts Off). Chat list changes need Touch ID, are validated as a whole and restart the worker for a few seconds; the panel reconnects by itself. The first chat cannot be removed. Agents never change the permissions, the owner key, stop or revoke. See the [setup guide](setup.md#6-choose-chats-and-permissions).

On a real main-network account the author has run reads, search, approved sends, autonomous sends, the control panel and saved history (2026-12). Agents on a separate macOS user and several newer actions (edit, delete, forward, stickers, schedules) are only covered by offline tests so far.

## Run agents as a separate macOS user

The strongest boundary: agents run as a non-admin user `tgagent`, so they cannot read your home folder (the Telegram app's data, browsers, the owner key), cannot `sudo`, cannot change what you build and deploy, and cannot raise Touch ID prompts in your session. They still use tgk, limited to the chats you allow. This is a fresh worker setup: the worker's state is bound to the agent UID, so you log in to Telegram again and re-add chats. Run every command from your own account in fish, in order.

1. Keep other users out of your home folder, then create the agent user (it asks for a password for `tgagent`; keep it in your password manager). The last command must print that `tgagent` is NOT a member of admin.

```fish
chmod 700 ~
sudo sysadminctl -addUser tgagent -fullName "tgk agents" -password -
id tgagent
dseditgroup -o checkmember -m tgagent admin
```

2. Stop the current worker, install today's build root-owned and make a new fingerprint-only owner key:

```fish
cd ~/Projects/tgk
./script/stop.sh
sudo install -o root -g wheel -m 755 build/native/td_pilot build/release/tgk-mcp build/release/tgk /usr/local/libexec/tgk/
mkdir -m 700 ~/.tgk-owner
./build/release/tg-enroll ~/.tgk-owner/owner.key > ~/.tgk-owner/owner.pub
```

3. First start as the worker, in this terminal. Have ready: your Telegram account ID, the API ID and hash (my.telegram.org), the ID of one chat that will stay first (it can never be removed), a new database key (`openssl rand -hex 32`, saved in your password manager) and your phone. Answer `yes` to saving secrets. When the output shows `Visible test scopes: 1`, press Control-C.

```fish
sudo -u tgworker /usr/local/libexec/tgk/td_pilot --prod-send-list /Users/Shared/tgk/main.sock --client-uid (id -u tgagent) --owner-uid (id -u) --owner-key (cat ~/.tgk-owner/owner.pub)
```

4. Install the service for the agent user and open the control panel, then re-add your chats under Chats → Add and set "What agents can change" again:

```fish
cd ~/Projects/tgk
./script/install_service.sh tgworker /Users/Shared/tgk/main.sock ~/.tgk-owner/owner.pub tgagent
and ./script/deploy.sh
```

5. If you are moving from an earlier setup where agents ran as you, retire the old worker state: move it aside, then in Telegram (Settings → Devices) terminate the older tgk session, the one not logged in today. Once the new setup works, delete the moved folder.

```fish
sudo ls -la /Users/Shared/tgk
sudo mv /Users/Shared/tgk/OLD.sock.prod.td-YOUR_UID /Users/Shared/tgk/retired-old
```

6. Run agents as `tgagent`: open a terminal as that user (`su - tgagent`, or log in to it with fast user switching), install Claude Code there and connect tgk:

```fish
curl -fsSL https://claude.ai/install.sh | bash
claude mcp add --scope user tgk -- /usr/local/libexec/tgk/tgk-mcp /Users/Shared/tgk/main.sock --service-uid (id -u tgworker)
```

Back in your own account, copy the skill:

```fish
cd ~/Projects/tgk
sudo mkdir -p /Users/tgagent/.claude/skills
and sudo cp -R .agents/skills/tgk /Users/tgagent/.claude/skills/
and sudo chown -R tgagent:staff /Users/tgagent/.claude
```

7. Check the separation as `tgagent`: `ls /Users/YOUR_USER` and `ls /Users/Shared/tgk/main.sock.prod.td-*` must be denied, and this must list your chats:

```fish
/usr/local/libexec/tgk/tgk --socket /Users/Shared/tgk/main.sock --service-uid (id -u tgworker) chats
```

From then on, agents that work on this repository use their own clone under `/Users/tgagent`. To take their work, review it and build it from your account:

```fish
cd ~/Projects/tgk
sudo -u tgagent git -C /Users/tgagent/Projects/tgk bundle create /tmp/agent.bundle main
and git fetch /tmp/agent.bundle main:agent-review
and git log -p main..agent-review
```

Agents you still run as yourself can read everything your account can, including the Telegram app's data: run them as `tgagent`, or log the Telegram app out on this Mac.

## Two-user reader drill

Use two distinct non-root macOS accounts with separate trusted checkouts. The worker’s effective group must include the agent for socket traversal. This drill assumes those accounts and group memberships already exist. It never changes membership or uses Telegram credentials. Each checkout needs the core build. The worker also needs the native build.

On the agent account, record the numeric UID from the final command.

```fish
cd ~/Projects/tgk
uv run --no-project --with ninja sh check.sh
and id -u
```

On the worker account, enter that UID when prompted.

```fish
cd ~/Projects/tgk
uv run --no-project --with ninja sh check.sh
and uv run --no-project --with ninja sh native/build.sh
and read -P 'Agent UID: ' agent_uid
and python3 tests/two_users.py worker "$agent_uid"
```

Within five minutes, run the printed agent command from the agent checkout. Check its `results.txt` in the printed directory. Press Return in the worker terminal to stop the disposable reader. The worker report only verifies fixture setup and integrity. The agent report must independently show denied private access, successful CLI and MCP reads and denied hidden chats and writes. The canary represents session directory permissions. It contains no TDLib data.

For a separately authorized test-network session, the native reader accepts `--client-uid CLIENT_UID` after the socket path in both test modes. Use a worker-owned 0710 socket parent with its effective group, protected ancestors and no extended ACLs. The worker creates a 0660 socket and a separate 0700 session directory at `SOCKET.td-CLIENT_UID`. Its private marker binds the account, application and agent UID. An existing same-user session is never adopted. The client must pin the worker using `--service-uid SERVICE_UID`. One UID grants the same read access to every process running as that user. This mode still requires interactive login with a foreground terminal.

## Diagnostics

The worker writes a diagnostic event log so a problem can be traced afterwards. It is on when the folder `/Library/Logs/tgk` (macOS) or `/var/log/tgk` (Linux) exists, belongs to the worker user and is not writable by others; `deploy.sh`, `install_service.sh` and the Linux unit (`LogsDirectory=tgk`) create it. `TGK_LOG_DIR` overrides the folder (tests use it).

- **`events.jsonl`:** one JSON object per line with `t` (UTC, milliseconds) and `ev`. Rotates at 32 MiB, keeping `events.1.jsonl` to `events.4.jsonl`. Events:
  - `start`, `account_loop`, `worker_exit` (exit code or crash signal), `restart`: process lifecycle, with mode, pid, priority and build time.
  - `agent_connect`, `agent_disconnect`, `agent_refused`: agent connections with UID and process ID.
  - `tool`: every agent tool call with tool name, chat alias, total time, time waiting for the delivery lock, reply size and outcome (`ok`, `tool_error`, `refused`, `error`, `rpc_error`).
  - `action`: proposals and cancels (operation, media, flags, text length and a fingerprint), and each change of an action's state an agent observes. `sent`: every message sent, with Telegram's message ID and who approved it.
  - `owner_command`: every signed owner command (its verb, never arguments or signatures), accepted or not, with the error and time; the control panel's read-only polling only when slow or refused. `owner_opened`, `owner_closed`, `owner_refused`, `owner_evicted`: owner connections.
  - `job`: Telegram queries for agent tools (chat info, members, photos, downloads, deep search, stickers, joins) with time and `ok`, `failed` or `timeout`.
  - `tdlib_error` (Telegram's code and message), `connection` (ready, connecting, waiting for network), `authorization`.
  - `visible` (visible chats before and after, and which are not visible), `slow_loop` (a step that held the delivery lock for 250 ms or more), `note` (for example a stall and resynchronization).
  - `stats` every minute: memory, threads, open files, CPU time, load, visible chats, connected agents and owner sessions, and counts of tool calls, errors, owner commands, Telegram errors and updates, queries, timeouts and slow steps, with the longest lock hold and lock wait.
- **What it never contains:** message text, captions, file contents, keys, signatures or command arguments. A text appears only as its length and a fingerprint salted per run, which tells whether two events concern the same text and nothing else. Chat aliases, user IDs and Telegram message IDs are recorded. The folder is readable by admins (macOS) or root (Linux).
- **`tdlib.log`:** TDLib's own warnings and errors (verbosity 2), rotating at 32 MiB to `tdlib.log.old`.
- **Control panel:** the unified log, subsystem `local.tgk.review`: connections, every command it sends (verb, accepted, time, error) and failures. `log show --last 1h --predicate 'subsystem == "local.tgk.review"'`. On Linux, `tgk-owner` logs the same to the system log: `journalctl -t tgk-owner`.
- **MCP bridge (`tgk-mcp`):** every exit and reconnect with its reason on stderr, which MCP clients keep in their server log.
- **Send ledger:** `tgk sent` lists what agents sent, including the text or caption, and whether the owner approved it or it went out autonomously.

Useful queries (fish):

```fish
set e /Library/Logs/tgk/events.jsonl
tail -f $e                                          # live
grep '"ev":"stats"' $e | tail -5                    # health
grep -E 'tool_error|tdlib_error|slow_loop|note' $e | tail -20
grep '"ev":"tool"' $e | python3 -c 'import sys,json,collections as c; t=c.defaultdict(list); [t[(j:=json.loads(l))["name"]].append(j["ms"]) for l in sys.stdin]; [print(k,len(v),"calls, max",max(v),"ms") for k,v in sorted(t.items())]'
```

