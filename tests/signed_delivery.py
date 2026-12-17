"""Real Swift software-key decisions and stdio MCP with offline TDLib results."""
import json
import subprocess
import sys
import tempfile
from e2e import child, send, call

if not __debug__:
    raise RuntimeError("assertions required")


def run(*args, ok=True):
    p = subprocess.run([sys.argv[1], *args], text=True, capture_output=True, timeout=10)
    assert p.returncode == (0 if ok else 1)
    return p.stdout.strip()


def exercise(outcome):
    with tempfile.TemporaryDirectory(dir="/tmp") as root:
        path = root + "/ipc"
        key = root + "/owner"
        public = run("enroll", key)
        run("enroll", key + ".wrong")

        def owner(command):
            return json.loads(run(command, "--attach-simulation", path, key))

        with child("build/native/td_daemon_fixture", "--fixture-replay", path, public) as server:
            assert server.stdout.readline() == "ready\n"

            def event(op, expected="applied"):
                server.stdin.write(op)
                server.stdin.flush()
                assert server.stdout.readline().strip() == expected

            with child("build/release/tgairlock", path) as client:
                send(client, "initialize", dict(protocolVersion="2025-11-25",clientInfo={},capabilities={}))
                send(client, "notifications/initialized", {}, None)
                ref = dict(chat="c1", action_id="101")

                def status():
                    return call(client, "get_action", **ref)["result"]["structuredContent"]

                assert owner("policy c1 1 22202")["accepted"]
                draft = dict(**ref, operation="reply", target="17", text="QA sample")
                call(client, "propose_action", **draft)
                event("i", "ignored")
                event("a", "ignored")
                assert status()["state"] == "instruction"
                row = owner("list")["items"][0]
                assert row["replyContext"] == "테스트 update" and row["target"] == "17"
                assert row["text"] == "QA sample" and row["peer"] == "3"
                digest = row["id"]
                assert not owner("confirm " + digest)["accepted"]
                assert owner("instruct " + digest)["items"][0]["stage"] == "confirm"
                run("confirm " + digest, "--attach-simulation", path, key + ".wrong", ok=False)
                assert status()["state"] == "confirmation"
                assert owner("confirm " + digest)["accepted"]
                assert status()["state"] == "checking"
                assert not owner("confirm " + digest)["accepted"]
                if outcome in ("edit","delete"):
                    event("e" if outcome == "edit" else "d")
                    assert status()["state"] == "cancelled"
                elif outcome == "stop":
                    assert owner("stop")["stopped"]
                elif outcome == "revoke":
                    assert owner("policy c1 2 00000")["accepted"]
                event("k")
                if outcome != "success":
                    event("p", "ignored")
                    if outcome == "revoke":
                        assert call(client, "get_action", **ref)["result"]["isError"]
                    else:
                        assert status()["state"] == "cancelled"
                    return
                event("p")
                assert status()["state"] == "pending"
                event("e")
                assert status()["state"] == "pending"
                event("y")
                assert status()["state"] == "sent" and status()["receipt"] == "801"
                event("y", "ignored")
                assert not owner("confirm " + digest)["accepted"]


for case in ("edit","delete","stop","revoke","success"):
    exercise(case)
print("Signed native reply, edit, deletion, stop, policy revocation and final receipt passed offline")
