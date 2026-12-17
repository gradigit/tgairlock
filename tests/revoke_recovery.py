"""Interrupt signed list revocation between SQLite commits. No Telegram login."""
from contextlib import closing
import json
import sqlite3
import subprocess
import sys
import tempfile
from e2e import child, send, call

if not __debug__:
    raise RuntimeError("assertions required")


def exercise(fault, slot):
    with tempfile.TemporaryDirectory(dir="/tmp") as root:
        path = root + "/service"
        key = root + "/owner"
        binary = "build/native/td_pilot"
        public = subprocess.check_output([sys.argv[1], "enroll", key], text=True, timeout=8).strip()
        args = [binary, "--offline-send-list", path, "--owner-key", public]
        primary = path + ".list.offline.sqlite"
        damaged = primary if slot == 1 else primary + "." + str(slot)

        def owner(command, ok=True):
            result = subprocess.run([sys.argv[1], command, "--attach-pilot", path, key],
                                    capture_output=True, text=True, timeout=8)
            if ok:
                assert result.returncode == 0
                return json.loads(result.stdout)
            assert result.returncode != 0

        def ready(server):
            assert server.stdout.readline() == "ready\n"
            server.stdin.write("u")
            server.stdin.flush()
            assert server.stdout.readline() == "applied\n"

        def check_version(expected):
            with closing(sqlite3.connect(primary)) as db:
                assert db.execute("PRAGMA user_version").fetchone() == (expected,)
                assert db.execute("SELECT singleton FROM stopped").fetchall() == [(1,)]

        def install(statement):
            with closing(sqlite3.connect(damaged)) as db, db:
                db.execute(statement)

        with child(*args) as server:
            ready(server)
            assert all(row["visible"] for row in owner("list")["reader"])
        # Synthetic fault only, installed before the worker obtains exclusive locks.
        install(f"""CREATE TRIGGER interrupt_revoke BEFORE INSERT ON {fault}
                  BEGIN SELECT RAISE(ABORT,'offline storage fault'); END""")
        with child(*args) as server:
            ready(server)
            owner("revoke all", ok=False)
            assert server.wait(timeout=5) == 1
        check_version(3)
        # Repeated failure during recovery must prevent worker readiness.
        with child(*args) as blocked:
            assert blocked.wait(timeout=5) == 1
            assert blocked.stdout.read() == ""
        check_version(3)
        install("DROP TRIGGER interrupt_revoke")
        with child(*args) as recovered:
            ready(recovered)
            state = owner("list")
            assert state["stopped"]
            modes = [entry["mode"] for entry in state["reader"]]
            assert modes == ["hidden"] * 3, modes
            with child("build/release/tgairlock", path) as client:
                send(client, "initialize", dict(protocolVersion="2025-11-25",clientInfo={},capabilities={}))
                send(client, "notifications/initialized", {}, None)
                assert call(client,"list_chats")["result"]["structuredContent"]["chats"] == []
                for alias in ("approved","sibling","other"):
                    assert call(client,"get_messages",chat=alias)["result"]["isError"]
                    assert call(client,"search_messages",chat=alias,query="original")["result"]["isError"]
            assert owner("offline restore "+state["policyId"])["accepted"]
        check_version(2)
        with child(*args) as restarted:
            ready(restarted)
            state = owner("list")
            assert state["stopped"]
            assert [r["visible"] for r in state["reader"]] == [True,False,False]
            assert [r["mode"] for r in state["reader"]] == ["readonly","hidden","hidden"]


for index in (1, 2, 3):
    exercise("policy", index)
    if index != 1:
        exercise("stopped", index)
print("Interrupted global revocation recovered before reads and preserved subsequent signed restoration")
