"""Real peer UID in each position, synthetic account and signed revocation."""

import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

from e2e import call, child, send
from worker_identity import worker_pin

if not __debug__ or not os.geteuid():
    raise RuntimeError("Use assertions and a non-root test account")

reader = "build/native/td_reader"
pin = worker_pin(reader)
me = str(os.geteuid())
other = str(os.geteuid() + 1)
third = str(os.geteuid() + 2)


def exercise(first, second):
    with tempfile.TemporaryDirectory(dir="/tmp") as folder:
        root = Path(folder)
        endpoint = str(root / "reader")
        private = root / "private"
        private.mkdir(mode=0o700)
        key = private / "owner"
        public = subprocess.check_output(
            [sys.argv[1], "enroll", key], text=True, timeout=8
        ).strip()
        os.chown(root, -1, os.getegid())
        root.chmod(0o710)

        def owner(command):
            return json.loads(
                subprocess.check_output(
                    [sys.argv[1], command, "--attach-reader", endpoint, key], timeout=8
                )
            )

        def event(sequence):
            server.stdin.write(sequence)
            server.stdin.flush()
            for _ in sequence:
                assert server.stdout.readline() == "applied\n"

        base = [reader, "--offline-replay-list", endpoint, "--client-uids"]
        for bad in ([first, first], ["0", second], [first, "-1"], [first]):
            result = subprocess.run(
                [*base, *bad], capture_output=True, input=b"", timeout=5
            )
            assert result.returncode == 2
        writer = [
            "build/native/td_pilot",
            "--offline-send-list",
            endpoint,
            "--client-uids",
            first,
            second,
            "--owner-key",
            public,
        ]
        assert (
            subprocess.run(writer, capture_output=True, input=b"", timeout=5).returncode
            == 2
        )
        with child(*base, first, second, "--owner-key", public) as server:
            assert server.stdout.readline() == "ready\n"
            event("aub")
            rows = owner("list")["reader"]
            assert [r["clientUID"] for r in rows] == [first, second, first]
            cli = ["build/release/tg", "--socket", endpoint, *pin, "chats"]
            listing = subprocess.run(cli, capture_output=True, timeout=5)
            if me not in (first, second):
                assert listing.returncode == 1 and not listing.stdout
                return
            aliases = ["approved", "other"] if first == me else ["updates"]
            expected = [{"chat": name} for name in aliases]
            assert json.loads(listing.stdout) == {"chats": expected}
            with child("build/release/tgairlock", endpoint, *pin) as agent:
                # The host's claimed identity has no authority.
                send(
                    agent,
                    "initialize",
                    dict(
                        protocolVersion="2025-11-25",
                        clientInfo={"name": other, "version": "1"},
                        capabilities={},
                    ),
                )
                send(agent, "notifications/initialized", {}, None)

                def result(tool, **args):
                    reply = call(agent, tool, **args)["result"]
                    for forbidden in (
                        ["Topic three", "Two days old"]
                        if first == me
                        else ["거래소 check", "Other group"]
                    ):
                        assert forbidden not in str(reply)
                    return reply

                def check_list():
                    assert result("list_chats")["structuredContent"] == {
                        "chats": expected
                    }

                check_list()
                own = aliases[0]
                denied = "updates" if first == me else "approved"
                page = result("get_messages", chat=own, limit=1)["structuredContent"]
                token = page["cursor"]
                assert result("get_messages", chat=own, limit=1, cursor=token)[
                    "structuredContent"
                ]["messages"]
                assert result(
                    "search_messages",
                    chat=own,
                    query="Topic" if own == "updates" else "거래",
                )["structuredContent"]["messages"]
                assert "error" in call(
                    agent, "get_messages", chat=denied, principal=other
                )
                for forbidden in (
                    "self",
                    denied,
                    "other" if first != me else "unknown",
                ):
                    for tool, extra in (
                        ("get_messages", {}),
                        ("get_messages", dict(limit=1, cursor=token)),
                        ("search_messages", dict(query="Topic")),
                    ):
                        assert result(tool, chat=forbidden, **extra) == dict(
                            isError=True,
                            content=[dict(type="text", text="Unavailable")],
                        )
                event("du")
                check_list()
                assert result("get_messages", chat=own, limit=1, cursor=token)[
                    "isError"
                ]
                assert owner("revoke " + ("1" if first == me else "2"))["accepted"]
                expected.pop(0)
                event("du")
                check_list()
                assert result("get_messages", chat=own)["isError"]
                assert result("search_messages", chat=denied, query="Topic")["isError"]
                assert owner("revoke all")["accepted"]
                expected.clear()
                check_list()


for pair in ((me, other), (other, me), (other, third)):
    exercise(*pair)
print(
    "Split reader checked both UID positions, unlisted rejection, search, pagination and revocation"
)
