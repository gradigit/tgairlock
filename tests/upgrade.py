"""Stage the actual commands. Exercise only offline modes and disposable state."""
from datetime import datetime
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from zoneinfo import ZoneInfo
from e2e import child, send, call
from worker_identity import worker_pin


def exercise(root, previous, log):
    release = root / "candidate"
    stage = ["sh", "script/stage.sh", str(release)]
    subprocess.run(stage, check=True, stdout=log, stderr=log, timeout=60)
    assert subprocess.run(stage, capture_output=True, timeout=5).returncode != 0
    # Simulate a missing native install tree. Core commands alone must
    # never be published as a verified release.
    incomplete = root / "incomplete"
    (incomplete / "build").mkdir(parents=True)
    (incomplete / "build/release").symlink_to(Path("build/release").resolve())
    failed = root / "failed"
    result = subprocess.run(["sh", Path("script/stage.sh").resolve(), failed],
                            cwd=incomplete, capture_output=True, timeout=30)
    assert result.returncode and (failed / "payload/bin/tgairlock").is_file()
    assert not os.path.lexists(failed / "bin")
    current = release / "bin"
    expected = {"tg", "tg-owner", "tgairlockd", "tgairlock", "td_reader", "td_pilot"}
    assert {p.name for p in current.iterdir()} == expected
    assert os.readlink(current) == "payload/bin"
    for item in [release, release/"payload", release/"payload/bin", *current.iterdir()]:
        assert item.lstat().st_uid == os.geteuid() and not item.is_symlink()
        assert item.stat().st_mode & 0o7777 == (0o700 if item.is_dir() else 0o500)
    state = root / "state"
    state.mkdir(mode=0o700)
    path = str(state / "ipc")
    key = state / "key"
    # Only this disposable test signer trusts both sides of the rollback.
    signer = root / "signer"
    pins = root / "WorkerPins.swift"
    with pins.open("x") as output:
        subprocess.run([sys.executable, "script/worker_pins.py", previous / "tgairlockd",
                        current / "tgairlockd"], stdout=output, check=True, timeout=15)
    subprocess.run(["swiftc", "-swift-version", "6", "-parse-as-library",
                    "-D", "TG_OWNER_FIXTURE", "admin/Models/Proposal.swift",
                    "admin/Services/OwnerChannel.swift", "admin/Services/PersistentOwner.swift",
                    "tests/persistent.swift", pins, "-o", signer], check=True, timeout=60)

    def sign(*args):
        return subprocess.check_output([signer, *args], text=True, timeout=8,
                                       stderr=subprocess.DEVNULL).strip()

    public = sign("enroll", key)

    def owner(command):
        return json.loads(sign(command, "--attach-simulation", path, key))

    def connect(agent):
        assert "result" in send(agent, "initialize", dict(protocolVersion="2025-11-25",
                                                         clientInfo={}, capabilities={}))
        send(agent, "notifications/initialized", {}, None)

    def worker(folder):
        return child(folder / "tgairlockd", "--persistent-simulation", path, public)

    def propose(agent, number):
        reply = call(agent, "propose_action", chat="c1", operation="send",
                     action_id=str(number), text="Offline upgrade")
        return reply["result"]["structuredContent"]["state"]

    with worker(previous) as server:
        assert server.stdout.readline() == "ready\n"
        with child(previous / "tgairlock", path) as agent:
            connect(agent)
            assert propose(agent, 71) == "instruction"
            row = owner("list")["items"][0]
            assert owner("instruct " + row["id"])["accepted"]
            assert owner("confirm " + row["id"])["accepted"]
            assert propose(agent, 72) == "instruction"
            server.kill()
            server.wait(timeout=5)
    with worker(current) as server:
        assert server.stdout.readline() == "ready\n"
        with child(current / "tgairlock", path) as agent:
            connect(agent)
            assert propose(agent, 71) == "sent"
            assert propose(agent, 72) == "expired"
            assert owner("list")["items"] == []
            assert owner("policy c1 1 00000")["accepted"]
            assert call(agent, "get_messages", chat="c1")["result"]["isError"]
            assert owner("stop")["stopped"]
    print("Upgrade retained receipt and expired pending approval", file=log)
    for folder in (previous, current):
        with worker(folder) as server:
            assert server.stdout.readline() == "ready\n"
            status = owner("list")
            assert status["stopped"] and status["policies"][0]["modes"] == [0]*5
            with child(folder / "tgairlock", path) as agent:
                connect(agent)
                assert call(agent, "get_messages", chat="c1")["result"]["isError"]
            listing = subprocess.check_output([folder / "tg", "--socket", path, "chats"], timeout=5)
            assert json.loads(listing) == {"chats": []}
    print("Rollback and re-upgrade retained stop and revocation in MCP and CLI", file=log)
    for name, mode in (("td_reader", "--offline-replay"), ("td_pilot", "--offline-send")):
        folder = root / name
        folder.mkdir(mode=0o700)
        endpoint = str(folder / "ipc")
        extra = ["--owner-key", public] if name == "td_pilot" else []
        with child(current / name, mode, endpoint, *extra) as server:
            assert server.stdout.readline() == "ready\n"
            server.stdin.write("au" if not extra else "u")
            server.stdin.flush()
            for _ in range(1 if extra else 2):
                assert server.stdout.readline() == "applied\n"
            pin = worker_pin(current / name)
            wrong = worker_pin(current / ("td_reader" if extra else "td_pilot"))
            cli = [current / "tg", "--socket", endpoint]
            denied = subprocess.run([*cli, *wrong, "chats"], capture_output=True, timeout=5)
            assert denied.returncode == 1 and not denied.stdout
            with child(current / "tgairlock", endpoint, *pin) as agent:
                connect(agent)
                chats = call(agent, "list_chats")["result"]["structuredContent"]["chats"]
                assert len(chats) == 1
                result = subprocess.check_output([*cli, *pin, "chats"], timeout=5)
                assert json.loads(result)["chats"] == chats
                assert call(agent, "get_messages", chat="self")["result"]["isError"]
    print("Staged native reader and pilot served offline MCP", file=log)


if not __debug__ or len(sys.argv) != 2:
    raise SystemExit("Run with assertions and the trusted previous bin directory")
stamp = datetime.now(ZoneInfo("UTC")).strftime("%Y%m%d-%H%M%S")
out = Path("build/runs") / f"upgrade-{stamp}-{os.getpid()}"
out.mkdir(mode=0o700, parents=True)
print(out.resolve(), flush=True)
with (out / "results.txt").open("x") as log:
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
            exercise(Path(tmp).resolve(), Path(sys.argv[1]).resolve(strict=True), log)
        assert not Path(tmp).exists()
        print("Disposable installation and synthetic state removed", file=log)
    except BaseException as error:
        print("FAILED", type(error).__name__, file=log)
        raise
