"""Disposable launchd job for a synthetic daemon, no installed plist."""

import os, plistlib, subprocess, tempfile, time, uuid, re
import json, signal, sys
from contextlib import redirect_stdout
from zoneinfo import ZoneInfo
from hosts import check
from worker_identity import worker_pin
from datetime import datetime
from pathlib import Path
from e2e import child, send, call


def ctl(*args):
    return subprocess.run(
        ["launchctl", *args], capture_output=True, text=True, timeout=10
    )


def exercise(root, log):
    release = root / "release"
    subprocess.run(
        ["sh", "script/stage.sh", release], check=True, stdout=log, timeout=60
    )
    binary = release / "bin"
    pin = worker_pin(binary / "tgairlockd")
    label = "local.tgairlock.qa." + uuid.uuid4().hex
    domain = "gui/" + str(os.getuid())
    job = domain + "/" + label
    path = str(root / "qa.sock")
    jobfile = root / "qa.plist"
    key = root / "owner"

    def sign(*args):
        return subprocess.check_output(
            ["build/release/owner_channel_fixture", *args],
            stderr=subprocess.DEVNULL,
            text=True,
            timeout=8,
        ).strip()

    def owner(command):
        return json.loads(sign(command, "--attach-simulation", path, key))

    public = sign("enroll", key)
    jobfile.write_bytes(
        plistlib.dumps(
            dict(
                Label=label,
                KeepAlive=True,
                ThrottleInterval=1,
                ProgramArguments=[
                    str(binary / "tgairlockd"),
                    "--persistent-simulation",
                    path,
                    public,
                ],
            )
        )
    )
    jobfile.chmod(0o600)

    def ready(old=None, visible=True):
        for _ in range(150):
            match = re.search(r"(?m)^\s*pid = (\d+)", ctl("print", job).stdout)
            if match and match[1] != old and Path(path).is_socket():
                result = subprocess.run(
                    [binary / "tg", "--socket", path, *pin, "chats"],
                    capture_output=True,
                    timeout=5,
                )
                if result.returncode == 0:
                    rows = [{"chat": "c1", "title": "Support"}] if visible else []
                    assert json.loads(result.stdout) == {"chats": rows}
                    return match[1]
            time.sleep(0.1)
        raise TimeoutError("launchd startup")

    assert ctl("bootstrap", domain, str(jobfile)).returncode == 0
    try:
        pid = ready()
        with child(binary / "tgairlock", path, *pin) as client:
            params = {
                "protocolVersion": "2025-11-25",
                "clientInfo": {"name": "supervision", "version": "1"},
                "capabilities": {},
            }
            assert "result" in send(client, "initialize", params)
            send(client, "notifications/initialized", {}, None)
            expected = call(client, "get_messages", chat="c1")["result"]
            assert expected["structuredContent"]["messages"]

            def propose():
                reply = call(
                    client,
                    "propose_action",
                    chat="c1",
                    action_id="71",
                    operation="send",
                    text="Offline",
                )
                return reply["result"]["structuredContent"]["state"]

            assert propose() == "instruction" and len(owner("list")["items"]) == 1

            def restart(revoke):
                nonlocal pid
                if revoke:
                    assert owner("policy c1 1 00000")["accepted"]
                    assert owner("stop")["stopped"]
                    assert call(client, "get_messages", chat="c1")["result"]["isError"]
                start = time.monotonic()
                assert (
                    ctl("kill", "SIGKILL" if revoke else "SIGTERM", job).returncode == 0
                )
                pid = ready(pid, not revoke)
                history = call(client, "get_messages", chat="c1")["result"]
                assert call(client, "get_messages", chat="c2")["result"]["isError"]
                status = owner("list")
                assert not status["items"]
                if revoke:
                    assert history["isError"] and "structuredContent" not in history
                    assert (
                        status["stopped"] and status["policies"][0]["modes"] == [0] * 5
                    )
                else:
                    assert history == expected and propose() == "expired"
                print(
                    "Verified restart in %.3fs, revoked =" % (time.monotonic() - start),
                    revoke,
                    file=log,
                    flush=True,
                )

            transitions = [
                (lambda: restart(False), True),
                (lambda: restart(True), False),
            ]
            if "--hosts" in sys.argv:
                config = root / "hosts"
                config.mkdir(mode=0o700)
                with redirect_stdout(log):
                    check(config, str(binary / "tgairlock"), path, transitions)
            else:
                for transition, _ in transitions:
                    transition()
    finally:
        if ctl("bootout", job).returncode or ctl("print", job).returncode == 0:
            raise RuntimeError("check temporary job", job)
        print("Temporary job unloaded", file=log)


if not __debug__ or sys.argv[1:] not in ([], ["--hosts"]):
    raise SystemExit("Run with assertions and optional --hosts")
signal.signal(signal.SIGALRM, lambda *_: sys.exit(124))
stamp = datetime.now(ZoneInfo("UTC")).strftime("%Y%m%d-%H%M%S")
out = Path("build/runs") / f"supervision-{stamp}-{os.getpid()}"
out.mkdir(mode=0o700, parents=True)
print(out.resolve(), flush=True)
with (out / "results.txt").open("x") as f:
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as d:
            exercise(Path(d).resolve(), f)
        assert not Path(d).exists()
        print("Disposable release, host configuration and state removed", file=f)
    except BaseException as e:
        print("FAILED", type(e).__name__, file=f)
        raise
