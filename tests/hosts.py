"""Run installed clients with disposable configuration and synthetic data only."""

import json, os, subprocess as sp, tempfile, signal, sys
from pathlib import Path
import shutil
from datetime import datetime
from e2e import child
from worker_identity import worker_pin
from claude_calls import CALLS, verify_claude
from codex_skills import verify_codex
from contextlib import nullcontext


def check(root, binary, endpoint=None, transitions=()):
    skill_names = {
        "telegram-catch-up",
        "telegram-research",
        "telegram-follow-ups",
        "telegram-draft",
    }
    for name in skill_names:
        source = Path(".agents/skills") / name
        link = Path(".claude/skills") / name
        assert link.is_symlink() and link.resolve(strict=True) == source.resolve()
        shutil.copytree(source, root / source)
        (root / link.parent).mkdir(parents=True, exist_ok=True)
        (root / link).symlink_to(os.readlink(link))
    path = endpoint or str(root / "s.sock")
    bridge_args = [path, *worker_pin(Path(binary).with_name("tgairlockd"))]
    env = dict(
        PATH=os.environ["PATH"],
        HOME=str(root),
        CODEX_HOME=str(root),
        CLAUDE_CONFIG_DIR=str(root),
        CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC="1",
    )
    (root / "config.toml").write_text(
        "[mcp_servers.tgqa]\ncommand="
        + json.dumps(binary)
        + "\nargs="
        + json.dumps(bridge_args)
        + "\n"
    )
    (root / ".claude.json").write_text(
        json.dumps(
            {
                "projects": {str(root): {"hasTrustDialogAccepted": True}},
                "mcpServers": {
                    "tgqa": {"type": "stdio", "command": binary, "args": bridge_args}
                },
            }
        )
    )

    def run(*cmd):
        return sp.run(
            cmd, env=env, cwd=root, capture_output=True, text=True, timeout=25
        ).stdout

    print(run("claude", "--version").strip(), run("codex", "--version").strip())

    def connected():
        health = run("claude", "mcp", "get", "tgqa")
        status = next(
            (s.strip() for s in health.splitlines() if "Status:" in s),
            "no health result",
        )
        assert "Connected" in status
        print("Claude connection passed")

    service = (
        nullcontext()
        if endpoint
        else child(str(Path(binary).with_name("tgairlockd")), "--synthetic", path)
    )
    with service as server:
        if server:
            assert server.stdout.readline() == "ready\n"
        connected()
        for skill in sorted(skill_names):
            verify_claude(root, env, binary, bridge_args, True, skill)
        verify_codex(root, env, skill_names)
        # Disable unrelated background marketplace downloads in disposable HOME.
        with sp.Popen(
            ["codex", "app-server", "--disable", "plugins"],
            env=env,
            cwd=root,
            stdin=sp.PIPE,
            stdout=sp.PIPE,
            stderr=sp.DEVNULL,
            text=True,
        ) as app:

            def rpc(method, params, i):
                j = {"method": method, "params": params}
                if i:
                    j["id"] = i
                app.stdin.write(json.dumps(j) + "\n")
                app.stdin.flush()
                if not i:
                    return
                for line in app.stdout:
                    r = json.loads(line)
                    if r.get("id") == i:
                        if "error" in r:
                            raise RuntimeError(method, r["error"]["code"])
                        return r["result"]
                raise RuntimeError("unexpected EOF")

            try:
                signal.alarm(35)
                rpc(
                    "initialize",
                    {"clientInfo": {"name": "tgqa", "version": "1.0.0"}},
                    1,
                )
                rpc("initialized", {}, None)
                catalogs = rpc(
                    "skills/list", {"cwds": [str(root)], "forceReload": True}, 100
                )["data"]
                found = {
                    item["name"]
                    for entry in catalogs
                    for item in entry["skills"]
                    if item["enabled"]
                    and item["name"] in skill_names
                    and Path(item["path"]).resolve()
                    == root / ".agents/skills" / item["name"] / "SKILL.md"
                }
                assert found == skill_names, skill_names - found
                print("Codex discovered all four local Telegram skills")
                data = rpc("mcpServerStatus/list", {}, 2)["data"]
                names = next(x["tools"] for x in data if x["name"] == "tgqa")
                print("Codex discovery", sorted(names))
                assert {"get_messages", "list_chats", "search_messages"} <= set(names)
                thread = rpc("thread/start", {"ephemeral": True, "cwd": str(root)}, 3)[
                    "thread"
                ]["id"]

                def verify(base, visible):
                    for i, (tool, args) in enumerate(CALLS, base):
                        result = rpc(
                            "mcpServer/tool/call",
                            dict(
                                threadId=thread,
                                server="tgqa",
                                tool=tool,
                                arguments=args,
                            ),
                            i,
                        )
                        body = json.dumps(result, ensure_ascii=False)
                        if tool == "list_chats":
                            assert "chats" in body and "c2" not in body
                            assert ("c1" in body) == visible
                        elif visible and args["chat"] == "c1":
                            assert "테스트" in body and "Unavailable" not in body
                        else:
                            assert "Unavailable" in body and "테스트" not in body
                    print(
                        "Codex history, hidden chat and Korean search passed, visible =",
                        visible,
                    )

                verify(4, True)
                for index, (transition, visible) in enumerate(transitions):
                    signal.alarm(0)
                    transition()
                    signal.alarm(35)
                    verify(4 + len(CALLS) * (index + 1), visible)
                    connected()
                    signal.alarm(0)
                    verify_claude(
                        root, env, binary, bridge_args, visible, "telegram-research"
                    )
            finally:
                signal.alarm(0)
                app.terminate()


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("assertions required")
    out = Path("build/runs") / datetime.now().strftime("hosts-%Y%m%d-%H%M%S")
    out.mkdir(parents=True)
    print(out.resolve(), flush=True)
    signal.signal(signal.SIGALRM, lambda *_: sys.exit(124))
    with (
        (out / "results.txt").open("w") as log,
        tempfile.TemporaryDirectory(dir="/tmp") as d,
    ):
        sys.stdout = log
        try:
            check(Path(d).resolve(), str(Path("build/release/tgairlock").resolve()))
        except BaseException as e:
            print("FAILED", type(e).__name__)
            raise
