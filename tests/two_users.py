"""Two separate unprivileged terminals, synthetic reader data only."""
from platform_support import TMP
import argparse
from datetime import datetime
import json
import os
from pathlib import Path
import signal
import stat
import subprocess
import tempfile
from zoneinfo import ZoneInfo

from e2e import call, child, send


def worker(agent_uid, log):
    with tempfile.TemporaryDirectory(dir=TMP) as folder:
        root = Path(folder)
        os.chown(root, -1, os.getegid())
        root.chmod(0o710)
        endpoint = root / "reader.sock"
        state = root / f"reader.sock.td-{agent_uid}"
        state.mkdir(mode=0o700)
        marker = state / "synthetic-canary"
        marker.write_bytes(b"offline")
        marker.chmod(0o600)
        with child("build/native/td_reader", "--offline-replay", str(endpoint),
                   "--client-uid", str(agent_uid)) as server:
            assert server.stdout.readline() == "ready\n"
            server.stdin.write("au")
            server.stdin.flush()
            assert [server.stdout.readline() for _ in range(2)] == ["applied\n"] * 2
            assert stat.S_IMODE(endpoint.stat().st_mode) == 0o660
            assert stat.S_IMODE(state.stat().st_mode) == 0o700
            print("Worker ready. Run from the agent checkout, then press Return here.", flush=True)
            print(f"python3 tests/two_users.py agent {os.geteuid()} {endpoint}", flush=True)
            print("Synthetic worker ready", file=log, flush=True)
            input()
            assert server.poll() is None and marker.read_bytes() == b"offline"
            print("Worker fixture remained intact. Check the separate agent report.", file=log)


def agent(service_uid, endpoint, log):
    root = endpoint.parent
    state = root / f"reader.sock.td-{os.geteuid()}"
    for path, mode in ((root, 0o710), (endpoint, 0o660), (state, 0o700)):
        info = path.lstat()
        assert info.st_uid == service_uid and stat.S_IMODE(info.st_mode) == mode
        assert stat.S_ISSOCK(info.st_mode) if path == endpoint else stat.S_ISDIR(info.st_mode)
    for path in (root, state, state / "synthetic-canary", root / "reader.sock.lock"):
        try:
            if path in (root, state):
                os.listdir(path)
            else:
                with path.open("rb"):
                    pass
        except PermissionError:
            continue
        raise AssertionError("Private worker data accessible")
    assert not os.access(root, os.W_OK)
    print("Directory listing, socket replacement rights and private file access denied", file=log)
    args = [str(endpoint), "--service-uid", str(service_uid)]
    with child("build/release/tgairlock", *args) as client:
        init = dict(protocolVersion="2025-11-25", clientInfo={}, capabilities={})
        assert "result" in send(client, "initialize", init)
        send(client, "notifications/initialized", {}, None)
        tools = send(client, "tools/list", {})["result"]["tools"]
        assert {t["name"] for t in tools} == {"list_chats", "get_messages", "search_messages"}
        assert call(client, "get_messages", chat="hidden")["result"]["isError"]
        visible = call(client, "get_messages", chat="approved")["result"]["structuredContent"]
        assert visible["messages"] == [{"id": "17", "text": "거래소 check"}]
        assert "error" in call(client, "propose_action", chat="approved")
    result = subprocess.run(["build/release/tg", "--socket", *args, "history", "approved"],
                            capture_output=True, timeout=5, check=True)
    assert json.loads(result.stdout) == visible
    print("Distinct UIDs, pinned MCP and CLI reads, hidden chat and write denial passed", file=log)


def timeout(*_):
    raise TimeoutError()


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Assertions required")
    parser = argparse.ArgumentParser()
    parser.add_argument("role", choices=("worker", "agent"))
    parser.add_argument("peer_uid", type=int)
    parser.add_argument("socket", nargs="?", type=Path)
    args = parser.parse_args()
    if (not os.geteuid() or not os.getegid() or not 0 < args.peer_uid <= 2147483647
            or args.peer_uid == os.geteuid() or (args.role == "agent") != bool(args.socket)):
        parser.error("Use two distinct non-root users and provide a socket only on the agent side")
    stamp = datetime.now(ZoneInfo("UTC")).strftime("%Y%m%d-%H%M%S")
    out = Path("build/runs") / f"two-users-{args.role}-{stamp}-{os.getpid()}"
    out.mkdir(mode=0o700, parents=True)
    print(out.resolve(), flush=True)
    signal.signal(signal.SIGALRM, timeout)
    signal.alarm(300 if args.role == "worker" else 20)
    with (out / "results.txt").open("x") as log:
        try:
            if args.role == "worker":
                worker(args.peer_uid, log)
            else:
                agent(args.peer_uid, args.socket, log)
        except BaseException as error:
            print("FAILED", type(error).__name__, file=log)
            raise
