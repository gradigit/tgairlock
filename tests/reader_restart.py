"""Restart the signed native reader with synthetic data and a disposable key."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from e2e import child, send, call

if not __debug__:
    raise RuntimeError("assertions required")


def exercise(split):
    with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
        root = Path(tmp)
        private = root / "private"
        private.mkdir(mode=0o700)
        endpoint = str(root / "svc")
        key = private / "key"
        public = subprocess.check_output(
            [sys.argv[1], "enroll", key], text=True, timeout=5
        ).strip()
        args = ["build/native/td_reader", "--offline-replay-list", endpoint]
        if split:
            os.chown(root, -1, os.getegid())
            root.chmod(0o710)
            args.extend(["--client-uids", str(os.geteuid() + 1), str(os.geteuid())])
        args.extend(["--owner-key", public])

        def owner(command):
            return json.loads(
                subprocess.check_output(
                    [sys.argv[1], command, "--attach-reader", endpoint, key], timeout=8
                )
            )

        def ready(server):
            assert server.stdout.readline() == "ready\n"
            server.stdin.write("aub")
            server.stdin.flush()
            for _ in range(3):
                assert server.stdout.readline() == "applied\n"

        # The agent listener binds first. Failure at the second, owner
        # endpoint must preserve that file and allow a later clean startup.
        conflict = root / "svc.owner"
        conflict.write_bytes(b"unrelated")
        with child(*args) as refused:
            assert refused.wait(timeout=4) == 1 and refused.stdout.read() == ""
        assert conflict.read_bytes() == b"unrelated"
        conflict.rename(private / "preserved")
        with child(*args) as server:
            ready(server)
            assert len(owner("list")["reader"]) == 3
            assert owner("revoke 2")["accepted"]
            server.kill()
            server.wait(timeout=4)
        with child(*args) as server:
            ready(server)
            assert [r["id"] for r in owner("list")["reader"]] == ["1", "3"]
            with child("build/release/tgairlock", endpoint) as agent:
                send(
                    agent,
                    "initialize",
                    dict(protocolVersion="2025-11-25", clientInfo={}, capabilities={}),
                )
                send(agent, "notifications/initialized", {}, None)
                names = call(agent, "list_chats")["result"]["structuredContent"][
                    "chats"
                ]
                assert names == (
                    [] if split else [{"chat": "approved"}, {"chat": "other"}]
                )
                assert call(agent, "get_messages", chat="updates")["result"]["isError"]
                assert call(agent, "search_messages", chat="updates", query="Topic")[
                    "result"
                ]["isError"]
            assert owner("revoke all")["accepted"]
            server.kill()
            server.wait(timeout=4)
        with child(*args) as server:
            ready(server)
            assert owner("list")["reader"] == []
            listing = subprocess.check_output(
                ["build/release/tg", "--socket", endpoint, "chats"], timeout=5
            )
            assert json.loads(listing) == {"chats": []}
        marker = root / "svc.offline-owner" / ".tgairlock-test-v1"
        saved = marker.read_bytes()
        # Changing state underneath a running worker must prevent a signed
        # acknowledgment and end the worker before it accepts more requests.
        with child(*args) as server:
            ready(server)
            marker.write_bytes(saved[:-1])
            response = subprocess.run(
                [sys.argv[1], "revoke all", "--attach-reader", endpoint, key],
                capture_output=True,
                timeout=8,
            )
            assert response.returncode == 1 and not response.stdout
            assert server.wait(timeout=4) == 1
        for damaged in (saved[:-1], saved[:-1] + bytes([saved[-1] ^ 1]), b""):
            marker.write_bytes(damaged)
            with child(*args) as server:
                assert server.wait(timeout=4) == 1 and server.stdout.read() == ""
        marker.rename(private / "removed")
        with child(*args) as server:
            assert server.wait(timeout=4) == 1 and server.stdout.read() == ""
        assert not marker.exists()


exercise(False)
exercise(True)
print("Signed reader revocations survived forced restart and rejected damaged state")
