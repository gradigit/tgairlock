# tgk

**Telegram keeper: a Telegram CLI and MCP server that lets AI agents use your real account, only as far as you allow.**

tgk sits between AI agents (Claude Code, Codex or any MCP client) and your personal Telegram account, on macOS or Linux. Agents get MCP tools and a CLI to read, search and act in Telegram. You decide which chats they see, what they may do in each one, and whether anything leaves without your approval. Approvals are signed with a key agents cannot use: Touch ID on a Mac, a touch on a FIDO2 security key on Linux.

> tgk is an independent, unofficial project. It is not affiliated with or endorsed by Telegram. It uses the Telegram API through [TDLib](https://github.com/tdlib/td).

## Why

Most Telegram MCP servers compete on how much of Telegram they expose. tgk is built around one question: how do you hand an agent your *real* account without handing it everything?

- **Agents never hold your Telegram login.** The Telegram session lives with a worker that runs as a separate OS user. Agents talk to it over a local socket.
- **You choose the chats.** Agents only see chats you added, with a history window per chat. Saved Messages, secret chats and the service account stay out unless you opt in (Saved Messages is read-only even then).
- **Per-chat sending modes:** read only, send after your approval, or autonomous up to an hourly limit. Agents cannot change these.
- **Approvals bound to exact content.** The control panel shows the exact text, file bytes, target and destination; your signature (Touch ID, or a security-key touch on Linux) covers that content and a one-time nonce. Anything that changes cancels the approval.
- **Graded agent permissions.** Off, Ask me or Allowed for changing the chat list, history windows, sending, editing, deleting, forwarding, scheduling, joining chats and creating groups. Agents can ask; you approve in the control panel.
- **A ledger of what agents sent**, so you can tell agent messages from your own.
- **Emergency stop** in the control panel and from the terminal.

## What agents can do

| Area | Tools |
|---|---|
| Read | `list_chats`, `get_messages`, `search_messages`, `get_chat_info`, `list_members`, `get_photo`, `download_media` |
| Search | `search`: ranked full-text search (BM25, trigram, so Korean, Chinese and Japanese work without spaces) across chats, file names and senders, with filters; `deep` also asks Telegram's server |
| Push | `wait_for_messages` (and `tgk watch`): wait for new messages with a cursor that survives restarts |
| Act (as proposals) | `propose_action`: send, reply, any free reaction, edit or delete your own messages, forward between allowed chats, stickers, scheduled messages, photos, documents, video, voice, audio and GIFs |
| Stickers | `list_sticker_sets`, `get_stickers`, `search_stickers`, `view_sticker` |
| Settings (by permission) | `admin_*`: add or remove chats, history windows, sending modes, join channels, create groups |
| Audit | `list_sent`, `get_action`, `cancel_action` |

Every MCP tool is also available from the `tgk` command line. History is kept locally in SQLite per chat (in the worker's private folder) for fast search.

## Limits (read before using)

- **macOS on Apple Silicon or Linux with systemd.** The macOS control panel needs macOS 14 or later. On Linux the owner uses a terminal tool and a FIDO2 security key ([Linux setup](docs/setup-linux.md)); the Linux build passes the same test suites but has not yet been run against a live Telegram account.
- **Agents that run as your user can still read whatever your user can.** That includes the official Telegram app's local data if it is logged in on the same Mac, and your browser. tgk controls the path agents are given; it is not a sandbox for agent processes. For a hard boundary, run agents as a separate non-admin user ([operator guide](docs/operator-guide.md#run-agents-as-a-separate-macos-user)).
- Agents running as your user can show Touch ID prompts, and on Linux can alter what the owner terminal displays. Never approve a prompt you did not start; on Linux, run agents as a separate user or sign on another machine.
- Agents running as your user can also change your checkout and its `build/` folder, including `script/deploy.sh`. The next time you deploy (with `sudo`), you would install their worker, which holds your Telegram session. Run agents as a separate user if they work on your machine unattended.
- Local history is not encrypted beyond the worker-only folder permissions and disk encryption (FileVault, LUKS).
- Setup is heavier than most MCP servers: a second OS user, a system service and `sudo` steps.
- One Telegram account per worker; no HTTP transport.

## Install

The [setup guide](docs/setup.md) walks through everything with exact commands; on Linux follow the [Linux setup guide](docs/setup-linux.md). In outline, on a Mac:

1. **Build** with Homebrew's `cmake`, `simdjson`, `uv`, `openssl@3` and `gperf`, running the tests on the way (`check.sh`, `native/build.sh`, then the control panel).
2. **Create a `tgworker` macOS user** that will own the Telegram session, and install the worker root-owned in `/usr/local/libexec/tgk`.
3. **Create your owner key** in the Secure Enclave (Touch ID).
4. **Log in once** in a terminal: your account ID, an API ID and hash from [my.telegram.org](https://my.telegram.org), a first chat, a new database key, then the Telegram login code.
5. **Install the service** and open the control panel to add chats and choose what agents may do.
6. **Connect your agent:**

```fish
claude mcp add --scope user tgk -- /usr/local/libexec/tgk/tgk-mcp /Users/Shared/tgk/main.sock --service-uid (id -u tgworker)
```

To try it first without a Telegram account, run the synthetic simulation in [development and simulation](docs/development.md).

## Documentation

- [Setup guide](docs/setup.md): install, control panel, connecting agents, updating, troubleshooting, uninstalling
- [Linux setup guide](docs/setup-linux.md): systemd service, security-key owner key, owner terminal
- [Operator guide](docs/operator-guide.md): every mode and option, separate agent user, test network
- [Development and simulation](docs/development.md): build, test and try it without an account
- [MCP and CLI reference](docs/mcp.md)
- [Agent skills](docs/agent-skills.md)
- [System design](docs/design.md) and [verification checklist](docs/pilot-checks.md)

## Status

In daily use on the author's real account. Offline tests (`check.sh`, `native/build.sh`) cover the policy, approvals and every action; the [operator guide](docs/operator-guide.md#production-account-mode) lists what has and has not been exercised live. Expect rough edges.

## License

[MIT](LICENSE). TDLib is downloaded at build time under its own license (Boost Software License 1.0).
