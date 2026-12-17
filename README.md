# tgairlock

**Let AI agents use your real Telegram account, only as far as you allow.**

tgairlock sits between AI agents (Claude Code, Codex or any MCP client) and your personal Telegram account on a Mac. Agents get MCP tools and a CLI to read, search and act in Telegram. You decide which chats they see, what they may do in each one, and whether anything leaves without your approval. Approvals are signed with a Touch ID protected key on your Mac.

> tgairlock is an independent, unofficial project. It is not affiliated with or endorsed by Telegram. It uses the Telegram API through [TDLib](https://github.com/tdlib/td).

## Why

Most Telegram MCP servers compete on how much of Telegram they expose. tgairlock is built around one question: how do you hand an agent your *real* account without handing it everything?

- **Agents never hold your Telegram login.** The Telegram session lives with a worker that runs as a separate macOS user. Agents talk to it over a local socket.
- **You choose the chats.** Agents only see chats you added, with a history window per chat. Saved Messages, secret chats and the service account stay out unless you opt in (Saved Messages is read-only even then).
- **Per-chat sending modes:** read only, send after your approval, or autonomous up to an hourly limit. Agents cannot change these.
- **Approvals bound to exact content.** The control panel shows the exact text, file bytes, target and destination; your Touch ID signature covers that content and a one-time nonce. Anything that changes cancels the approval.
- **Graded agent permissions.** Off, Ask me or Allowed for changing the chat list, history windows, sending, editing, deleting, forwarding, scheduling, joining chats and creating groups. Agents can ask; you approve in the control panel.
- **A ledger of what agents sent**, so you can tell agent messages from your own.
- **Emergency stop** in the control panel and from the terminal.

## What agents can do

| Area | Tools |
|---|---|
| Read | `list_chats`, `get_messages`, `search_messages`, `get_chat_info`, `list_members`, `get_photo`, `download_media` |
| Search | `search`: ranked full-text search (BM25, trigram, so Korean, Chinese and Japanese work without spaces) across chats, file names and senders, with filters; `deep` also asks Telegram's server |
| Push | `wait_for_messages` (and `tg watch`): wait for new messages with a cursor that survives restarts |
| Act (as proposals) | `propose_action`: send, reply, any free reaction, edit or delete your own messages, forward between allowed chats, stickers, scheduled messages, photos, documents, video, voice, audio and GIFs |
| Stickers | `list_sticker_sets`, `get_stickers`, `search_stickers`, `view_sticker` |
| Settings (by permission) | `admin_*`: add or remove chats, history windows, sending modes, join channels, create groups |
| Audit | `list_sent`, `get_action`, `cancel_action` |

Every MCP tool is also available from the `tg` command line. History is kept locally in SQLite per chat (in the worker's private folder) for fast search.

## Limits (read before using)

- **macOS on Apple Silicon only** (the native build uses Homebrew under `/opt/homebrew`). The control panel needs macOS 14 or later.
- **Agents that run as your macOS user can still read whatever your user can.** That includes the official Telegram app's local data if it is logged in on the same Mac, and your browser. tgairlock controls the path agents are given; it is not a sandbox for agent processes. For a hard boundary, run agents as a separate non-admin user ([operator guide](docs/operator-guide.md#run-agents-as-a-separate-macos-user)).
- Agents running as your user can show Touch ID prompts. Never approve a prompt you did not start.
- Local history is not encrypted beyond the worker-only folder permissions and FileVault.
- Setup is heavier than most MCP servers: a second macOS user, a launchd service and one `sudo` step.
- One Telegram account per worker; no HTTP transport.

## Build

Install Xcode Command Line Tools (`xcode-select --install`) and Homebrew, then in fish:

```fish
brew install cmake simdjson uv openssl@3 gperf
git clone https://github.com/gradigit/tgairlock ~/Projects/tgairlock
cd ~/Projects/tgairlock
uv run --no-project --with ninja sh check.sh          # core build and tests
uv run --no-project --with ninja sh native/build.sh   # TDLib worker and offline tests (long the first time)
./script/build_and_run.sh --build-only                # control panel app
```

Try it without any Telegram account first: the [operator guide](docs/operator-guide.md) walks through a synthetic simulation.

## Set up with your account

The [operator guide](docs/operator-guide.md#production-account-mode) has the full procedure. In short:

1. Create the worker user and its socket folder, install the worker, and create your owner key (Touch ID protected):

```fish
sudo sysadminctl -addUser tgworker -fullName "tgairlock worker" -password -
sudo mkdir -m 0710 /Users/Shared/tgairlock
and sudo chown tgworker:staff /Users/Shared/tgairlock
sudo install -d -o root -g wheel -m 755 /usr/local/libexec/tgairlock
and sudo install -o root -g wheel -m 755 build/native/td_pilot build/release/tgairlock build/release/tg /usr/local/libexec/tgairlock/
mkdir -m 700 ~/.tgairlock-owner
and ./build/release/tg-enroll ~/.tgairlock-owner/owner.key > ~/.tgairlock-owner/owner.pub
```

2. Start the worker once in a terminal to log in to Telegram. Have your account ID, the API ID and hash from [my.telegram.org](https://my.telegram.org) and the ID of a first chat ready; answer `yes` to saving secrets, then press Control-C once it shows `Visible test scopes: 1`:

```fish
sudo -u tgworker /usr/local/libexec/tgairlock/td_pilot --prod-send-list /Users/Shared/tgairlock/main.sock --client-uid (id -u) --owner-uid (id -u) --owner-key (cat ~/.tgairlock-owner/owner.pub)
```

3. Install the service and open the control panel, where you add chats and choose what agents may do:

```fish
./script/install_service.sh tgworker /Users/Shared/tgairlock/main.sock ~/.tgairlock-owner/owner.pub
and ./script/deploy.sh
```

4. Connect your agent:

```fish
claude mcp add --scope user tgairlock -- /usr/local/libexec/tgairlock/tgairlock /Users/Shared/tgairlock/main.sock --service-uid (id -u tgworker)
```

Copy `.agents/skills/tgairlock` into your agent's skills folder so it knows how to use the tools well.

## Documentation

- [Operator guide](docs/operator-guide.md): simulation, production setup, deploys, stop and recovery
- [Development and simulation](docs/development.md): build, test and try it without an account
- [MCP and CLI reference](docs/mcp.md)
- [Agent skills](docs/agent-skills.md)
- [System design](docs/design.md) and [verification checklist](docs/pilot-checks.md)

## Status

In daily use on the author's real account. Offline tests (`check.sh`, `native/build.sh`) cover the policy, approvals and every action; the [operator guide](docs/operator-guide.md#production-account-mode) lists what has and has not been exercised live. Expect rough edges.

## License

[MIT](LICENSE). TDLib is downloaded at build time under its own license (Boost Software License 1.0).
