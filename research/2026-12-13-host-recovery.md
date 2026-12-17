# Supervised host reads · 2026-12-13

[Host driver](../tests/hosts.py) · [Claude test endpoint](../tests/claude_calls.py) · [Supervisor](../tests/supervision.py)

The installed Claude Code 2.1.346 CLI exposes a health check through `claude mcp get`. To verify tool execution, the test runs the installed CLI in print mode with a disposable home, explicit MCP configuration and a dummy key. A loopback HTTP server supplies scripted tool requests using the [Messages streaming format](https://platform.claude.com/docs/en/build-with-claude/streaming). It checks the tool names, inputs, correlated result IDs, error flags and returned text. The endpoint supplies no chat responses. The staged bridge and synthetic daemon handle each read. Only history and search tools receive permission.

The run used one Codex CLI 0.177.3 app-server thread and a fresh Claude Code process per checkpoint. Both clients exercised all three calls at each checkpoint.

| Checkpoint | History c1 | History c2 | Korean substring search c1 |
|---|---|---|---|
| Before termination | Allowed | Denied | Allowed |
| After replacement | Allowed | Denied | Allowed |
| After signed revocation, emergency stop and forced exit | Denied | Denied | Denied |

The supervised run recorded 0.164 s and 1.114 s for worker replacement through CLI, direct bridge and owner checks. Those observations exclude host startup and subsequent host calls. They do not establish a latency guarantee. The temporary job unloaded and the disposable release, configuration and state were removed. Reproduce with the [Mac integration checks](../docs/development.md#optional-mac-integration-tests).

The test covers the installed clients' invocation paths. It leaves model tool selection, continued use of an already open Claude session, cross-user deployment and live Telegram unverified.
