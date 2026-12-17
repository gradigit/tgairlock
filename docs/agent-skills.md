# Telegram agent skills

`tgairlock` is the main skill: the full tool set (MCP names and `tg` CLI equivalents), permissions including autonomous chats, search strategy, media, sending and the agent-sent ledger. The four workflow skills are short recipes on top of it.

Start with the [synthetic worker](development.md) and a configured [MCP connection](mcp.md). Run the host from a trusted checkout of this project. Codex uses the skills under `.agents/skills`. The matching `.claude/skills` entries are relative links to the same files. Preserve those links when copying a checkout. No global installation is needed for this project.

Use the alias shown by `list_chats`. The synthetic examples below use `c1`. Prefix the skill name with `$` in Codex or `/` in Claude Code.

| Workflow | Example request |
|---|---|
| [Catch up](../.agents/skills/telegram-catch-up/SKILL.md) | `$telegram-catch-up Summarize recent decisions and open questions in c1.` |
| [tgairlock (main)](../.agents/skills/tgairlock/SKILL.md) | `/tgairlock Find the API documentation PDF someone sent about a month ago.` |
| [Research](../.agents/skills/telegram-research/SKILL.md) | `/telegram-research What does c1 say about 테스트? Cite the messages.` |
| [Follow-ups](../.agents/skills/telegram-follow-ups/SKILL.md) | `$telegram-follow-ups Find commitments in c1. Flag missing owners and dates.` |
| [Draft](../.agents/skills/telegram-draft/SKILL.md) | `/telegram-draft Write a short unsent acknowledgment of c1 message 17.` |

Each skill requests only discovery, history and search. Drafts stay in the host conversation. Suggestions cannot issue an owner grant. For a hard read-only boundary use the reader executable, which exposes only read tools (history, search, chat info, members, photos and media download). Skills alone cannot prevent a host from using other tools. Real messages may enter a model provider's systems if a host includes tool results in its prompts. Read the [limits in the README](../README.md#limits-read-before-using) before using real content.

## Verify the integration

After building the core and native commands, run in fish with both clients installed.

```fish
cd ~/Projects/tgairlock
python3 tests/hosts.py
and python3 tests/supervision.py --hosts
```

Check the printed run directories for `results.txt`. The tests copy only the project skills and their relative links into temporary host directories. They check skill expansion with local scripted endpoints. The Codex app-server separately exercises MCP tools. Claude Code receives scripted tool calls during the skill check. A deliberately denied request tests worker enforcement. These checks do not measure a model's judgment, summary quality or resistance to malicious message text.
