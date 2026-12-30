# Set up tgk with your Telegram account

This guide installs tgk on an Apple Silicon Mac, connects it to your Telegram account and to your agents, and covers updating, troubleshooting and uninstalling. All commands are for the fish shell; in zsh or bash replace `(command)` with `$(command)` and `; and` with `&&`.

Read the [limits in the README](../README.md#limits-read-before-using) first. In short: tgk controls the path agents are given to Telegram, but an agent running as your macOS user can still read whatever your user can.

## What you need

- An Apple Silicon Mac with macOS 14 or later, Xcode Command Line Tools (`xcode-select --install`) and [Homebrew](https://brew.sh).
- Your Telegram account's numeric user ID. Telegram Desktop shows it in your profile after Settings > Advanced > Experimental settings > Show Peer IDs.
- An API ID and API hash from [my.telegram.org](https://my.telegram.org) > API development tools. Telegram's terms do not allow "Telegram" in the app title; use something like "tgk (personal)".
- The ID of one chat agents may read to begin with. Groups are negative and supergroups start with `-100` (for example `-1001234567890`); Telegram Web shows the ID after `#` in the address bar. This first chat can never be removed later, so pick one you will keep.
- A new database key that encrypts Telegram's local database. Generate it once and keep it in your password manager: `openssl rand -hex 32`.

## 1. Build

```fish
brew install cmake simdjson uv openssl@3 gperf
git clone https://github.com/gradigit/tgk ~/Projects/tgk
cd ~/Projects/tgk
uv run --no-project --with ninja sh check.sh
and uv run --no-project --with ninja sh native/build.sh
and ./script/build_and_run.sh --build-only
```

`check.sh` and `native/build.sh` build and run the tests; each prints a folder under `build/runs` with the full log. The first `native/build.sh` downloads and compiles TDLib, which takes a while. `build_and_run.sh --build-only` builds the control panel app pinned to the worker you just built.

## 2. Create the worker user and install

The worker owns your Telegram session. It runs as its own macOS user, `tgworker`, so agents never hold your login. `sysadminctl` asks for a password for `tgworker`; you never need it again, but keep it.

```fish
cd ~/Projects/tgk
sudo sysadminctl -addUser tgworker -fullName "tgk worker" -password -
sudo mkdir -m 0710 /Users/Shared/tgk
and sudo chown tgworker:staff /Users/Shared/tgk
sudo install -d -o root -g wheel -m 755 /usr/local/libexec/tgk
and sudo install -o root -g wheel -m 755 build/native/td_pilot build/release/tgk-mcp build/release/tgk /usr/local/libexec/tgk/
```

The socket folder must stay exactly as created: owned by `tgworker`, group `staff`, mode `0710`. The worker refuses to start otherwise.

## 3. Create your owner key

Every approval and every settings change is signed with this key. It lives in your Mac's Secure Enclave and only signs after Touch ID with an enrolled fingerprint.

```fish
cd ~/Projects/tgk
mkdir -m 700 ~/.tgk-owner
and ./build/release/tg-enroll ~/.tgk-owner/owner.key > ~/.tgk-owner/owner.pub
```

## 4. First start: log in to Telegram

Run the worker once in a terminal. It asks, in order:

1. your account's user ID, and how many chats to start with (answer `1`),
2. for that chat: a short name agents will use (`team-chat`), its chat ID, the forum topic (`0` for none) and how many days of history agents may read (`0` for all),
3. the API ID, then `LIVE SEND` typed exactly to allow sending after your approval,
4. the API hash and your new database key (hidden),
5. whether to save the API hash and database key for unattended restarts: answer `yes`,
6. your phone number, the login code Telegram sends you, and your two-step verification password if you have one.

```fish
sudo -u tgworker /usr/local/libexec/tgk/td_pilot --prod-send-list /Users/Shared/tgk/main.sock --client-uid (id -u) --owner-uid (id -u) --owner-key (cat ~/.tgk-owner/owner.pub)
```

When it prints `Visible test scopes: 1`, press Control-C. A wrong answer, code or password can be retried; if a configuration answer was wrong, stop and start again.

## 5. Install the service and open the control panel

```fish
cd ~/Projects/tgk
./script/install_service.sh tgworker /Users/Shared/tgk/main.sock ~/.tgk-owner/owner.pub
and ./script/deploy.sh
```

The worker now runs as the launchd service `local.tgk.worker`, starts at boot and restarts after a crash. `deploy.sh` waits until it is ready and opens the control panel. Open it again later with:

```fish
cd ~/Projects/tgk; and ./script/open_review.sh /Users/Shared/tgk/main.sock ~/.tgk-owner/owner.key (id -u tgworker)
```

## 6. Choose chats and permissions

In the control panel:

- **Add chat** (sidebar or toolbar) lists your Telegram chats. Tick the ones agents may read, choose the history window and **what agents can do there**: read only, send after your approval, or autonomous up to an hourly limit. Saving restarts the worker for a few seconds.
- **Each chat's page** shows its members and lets you change what agents can do, the history window, or remove the chat.
- **Change several chats** sets the same sending level for many chats at once.
- **Settings** (gear, Command-comma) has **What agents can change**: whether agents may themselves change the chat list, history windows, sending, and whether they may edit, delete, forward, schedule, join chats or create groups. Each is Off, Ask me (a card in Approvals waits for you) or Allowed. Everything starts Off. Settings also has the Saved Messages switch (read-only), the owner key and the emergency stop.
- **Approvals** shows every proposal waiting for you with the exact text, file, target message and destination. Approving or rejecting needs Touch ID.
- **Stop sending** (toolbar) cancels everything waiting and stops all sending, including autonomous messages, until you resume. Agents can still read.

## 7. Connect your agents

Claude Code:

```fish
claude mcp add --scope user tgk -- /usr/local/libexec/tgk/tgk-mcp /Users/Shared/tgk/main.sock --service-uid (id -u tgworker)
mkdir -p ~/.claude/skills
and cp -R ~/Projects/tgk/.agents/skills/tgk ~/.claude/skills/
```

Codex:

```fish
codex mcp add tgk -- /usr/local/libexec/tgk/tgk-mcp /Users/Shared/tgk/main.sock --service-uid (id -u tgworker)
```

The skill teaches agents the tools, search strategy and sending rules; for Codex, use it from a checkout of this repository (`.agents/skills`). Every tool is also on the command line:

```fish
/usr/local/libexec/tgk/tgk --socket /Users/Shared/tgk/main.sock --service-uid (id -u tgworker) chats
```

See the [MCP and CLI reference](mcp.md) for all tools.

## Update

```fish
cd ~/Projects/tgk
git pull
and uv run --no-project --with ninja sh native/build.sh
and ./script/build_and_run.sh --build-only
and ./script/deploy.sh
```

`deploy.sh` installs the new worker (one `sudo`), restarts the service and reopens the control panel. It refuses if the app was not built against that worker; rebuild with `build_and_run.sh --build-only`. Read what changed (`git log -p`) before deploying: the worker holds your Telegram session.

## Troubleshooting

- **Worker log:** `tail -50 /Library/Logs/tgk-worker.log`.
- **Diagnostic events:** `/Library/Logs/tgk/events.jsonl`, one JSON object per line with a UTC time: every agent tool call (tool, chat, duration, outcome), owner command, proposal and send, Telegram error, connection change, slow step and a health line every minute. No message text. For example, the last errors: `grep -E '"outcome":"(tool_error|error|rpc_error)"|tdlib_error' /Library/Logs/tgk/events.jsonl | tail`. TDLib's own warnings are in `/Library/Logs/tgk/tdlib.log`, the control panel's in `log show --last 1h --predicate 'subsystem == "local.tgk.review"'`, and the MCP bridge's in your MCP client's log for the server. See [Diagnostics](operator-guide.md#diagnostics).
- **Is it running?** `launchctl print system/local.tgk.worker | grep -m1 'state ='`.
- **Agents see no chats:** check with the `tgk ... chats` command above. Right after a start, chats appear one by one while history loads.
- **"Telegram needs an interactive login"** in the log: the session was logged out (for example terminated from another device). Run `./script/stop.sh`, then the step 4 command again: it keeps your chats and saved secrets and asks only for your phone, the login code and your password. Press Control-C when it is ready, then `./script/stop.sh start`.
- **The control panel says Disconnected:** click Reconnect. After a chat list change the worker restarts and the panel reconnects by itself.
- **Emergency stop without the control panel:** `./script/stop.sh` unloads the service (needs your password); `./script/stop.sh start` starts it again.

## Uninstall

Stop and remove the service, the worker's data (your Telegram session, saved history and secrets), the worker user and your owner key, then terminate the session in Telegram (Settings > Devices).

```fish
cd ~/Projects/tgk
./script/stop.sh
sudo rm /Library/LaunchDaemons/local.tgk.worker.plist
sudo rm -r /usr/local/libexec/tgk /Users/Shared/tgk
sudo sysadminctl -deleteUser tgworker
rm -r ~/.tgk-owner ~/.config/tgk
claude mcp remove --scope user tgk
```

## More

- [Run agents as a separate macOS user](operator-guide.md#run-agents-as-a-separate-macos-user) for a hard boundary between agents and your account.
- [Operator guide](operator-guide.md) for the simulation, the test network and every option.
