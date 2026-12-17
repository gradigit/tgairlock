"""Drive the installed Claude Code MCP client with local scripted tool requests."""

from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import subprocess
import threading

PREFIX = "mcp__tgqa__"
CALLS = [
    ("list_chats", {}),
    ("get_messages", {"chat": "c1"}),
    ("get_messages", {"chat": "c2"}),
    ("search_messages", {"chat": "c1", "query": "스트"}),
]


def stream(model, step):
    usage = dict(input_tokens=1, output_tokens=1)
    yield dict(
        type="message_start",
        message=dict(
            type="message",
            id=f"msg_local_{step}",
            model=model,
            role="assistant",
            content=[],
            stop_reason=None,
            stop_sequence=None,
            usage=usage,
        ),
    )
    if step < len(CALLS):
        name, args = CALLS[step]
        block = dict(
            type="tool_use", id=f"toolu_test_{step}", name=PREFIX + name, input={}
        )
        delta = dict(type="input_json_delta", partial_json=json.dumps(args))
        reason = "tool_use"
    else:
        block = dict(type="text", text="")
        delta = dict(type="text_delta", text="QA complete")
        reason = "end_turn"
    yield dict(type="content_block_start", index=0, content_block=block)
    yield dict(type="content_block_delta", index=0, delta=delta)
    yield dict(type="content_block_stop", index=0)
    yield dict(
        type="message_delta",
        delta=dict(stop_reason=reason, stop_sequence=None),
        usage=usage,
    )
    yield dict(type="message_stop")


def verify_claude(root, env, binary, bridge_args, visible, skill):
    path = root / ".claude/skills" / skill / "SKILL.md"
    body_text = path.read_text().split("---\n", 2)[2].strip()
    results = []
    failures = []

    class Handler(BaseHTTPRequestHandler):
        timeout = 4

        def log_message(self, *args):
            pass

        def do_POST(self):
            if self.path.split("?")[0] != "/v1/messages":
                self.send_error(404)
                return
            try:
                size = int(self.headers["Content-Length"])
                assert 0 < size <= 2**20
                request = json.loads(self.rfile.read(size))
                step = len(results)
                if step == 0:
                    prompt = json.dumps(request["messages"], ensure_ascii=False)
                    assert json.dumps(body_text, ensure_ascii=False)[1:-1] in prompt, (
                        "skill body missing"
                    )
                names = {tool["name"] for tool in request["tools"]}
                assert all(PREFIX + name in names for name, _ in CALLS), (
                    "missing MCP tools"
                )
                if (
                    request["messages"][-1]["role"] == "user"
                    and len(request["messages"]) > 1
                ):
                    tool = next(
                        b
                        for b in request["messages"][-2]["content"]
                        if b["type"] == "tool_use"
                    )
                    name, args = CALLS[step]
                    assert tool["name"] == PREFIX + name and tool["input"] == args, (
                        "unexpected invocation"
                    )
                    blocks = request["messages"][-1]["content"]
                    result = next(b for b in blocks if b["type"] == "tool_result")
                    assert result["tool_use_id"] == f"toolu_test_{step}", (
                        "unexpected result id"
                    )
                    results.append(result)
                    step += 1
                else:
                    assert step == 0
                data = "".join(
                    f"event: {event['type']}\ndata: {json.dumps(event)}\n\n"
                    for event in stream(request["model"], step)
                ).encode()
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
            except Exception as error:
                failures.append(
                    (
                        type(error).__name__,
                        str(error) if isinstance(error, AssertionError) else "",
                    )
                )
                self.send_error(400)

    config = json.dumps(
        {
            "mcpServers": {
                "tgqa": {"type": "stdio", "command": binary, "args": bridge_args}
            }
        }
    )
    with HTTPServer(("127.0.0.1", 0), Handler) as server:
        thread = threading.Thread(
            target=server.serve_forever, args=(0.05,), daemon=True
        )
        thread.start()
        try:
            result = subprocess.run(
                [
                    "claude",
                    "--bare",
                    "--setting-sources",
                    "project",
                    "--add-dir",
                    str(root),
                    "-p",
                    f"/{skill} Check synthetic chats",
                    "--model",
                    "sonnet",
                    "--no-session-persistence",
                    "--strict-mcp-config",
                    "--mcp-config",
                    config,
                    "--tools",
                    "",
                    "--allowedTools",
                    PREFIX + "list_chats",
                    PREFIX + "get_messages",
                    PREFIX + "search_messages",
                ],
                env=dict(
                    env,
                    ANTHROPIC_BASE_URL=f"http://127.0.0.1:{server.server_port}",
                    ANTHROPIC_API_KEY="offline-fixture",
                    ENABLE_TOOL_SEARCH="false",
                ),
                cwd=root,
                capture_output=True,
                timeout=24,
            )
        finally:
            server.shutdown()
            thread.join()
    assert not failures, failures
    assert result.returncode == 0 and b"QA complete" in result.stdout, (
        result.returncode,
        len(results),
    )
    assert len(results) == len(CALLS)
    for item, (tool, args) in zip(results, CALLS):
        body = json.dumps(item["content"], ensure_ascii=False)
        if tool == "list_chats":
            assert not item.get("is_error") and "chats" in body and "c2" not in body
            assert ("c1" in body) == visible
        elif visible and args["chat"] == "c1":
            assert (
                not item.get("is_error")
                and "테스트" in body
                and "Unavailable" not in body
            )
        else:
            assert (
                item.get("is_error") and "Unavailable" in body and "테스트" not in body
            )
    print(
        "Claude Code",
        skill,
        "history, hidden chat and Korean search passed, visible =",
        visible,
    )
