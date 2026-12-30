"""Offline: replacing the owner key. The old key stops working after the
worker restarts, a bad proof is refused, and a tampered record stops the
worker instead of falling back to the old key."""
import json, os, subprocess, sys, tempfile
from e2e import child

if not __debug__:
    raise RuntimeError("assertions required")
binary = "build/native/td_pilot"

def run(*args, ok=True):
    p = subprocess.run([sys.argv[1], *args], capture_output=True, text=True, timeout=8)
    assert (p.returncode == 0) == ok, (args[:1], p.returncode, p.stderr)
    return p.stdout.strip()

with tempfile.TemporaryDirectory(dir="/tmp") as root:
    path, old, new = root + "/service", root + "/owner", root + "/owner2"
    pub = run("enroll", old)
    run("enroll", new)
    args = [binary, "--offline-send", path, "--owner-key", pub]
    def owner(key, cmd, ok=True):
        out = run(cmd, "--attach-pilot", path, key, ok=ok)
        return json.loads(out) if ok else None
    def started(server):
        assert server.stdout.readline() == "ready\n"
    with child(*args) as server:
        started(server)
        assert owner(old, "list")["accepted"]
        newpub, proof = run("rotate-proof", new).split()
        bad = proof[:-2] + ("00" if not proof.endswith("00") else "11")
        refused = owner(old, f"owner rotate {newpub} {bad}")
        assert not refused["accepted"] and refused["error"] == "the new key could not be verified"
        # The new key cannot authorize its own adoption.
        owner(new, f"owner rotate {newpub} {proof}", ok=False)
        assert owner(old, f"owner rotate {newpub} {proof}")["accepted"]
        server.kill(); server.wait()
    record = path + ".owner-rotation"
    assert oct(os.stat(record).st_mode & 0o777) == "0o600"
    with child(*args) as server:
        started(server)
        owner(old, "list", ok=False)            # the replaced key no longer opens
        assert owner(new, "list")["accepted"]   # the new one does
        server.kill(); server.wait()
    text = open(record).read().split()
    text[2] = text[2][:-2] + ("00" if not text[2].endswith("00") else "11")
    os.chmod(record, 0o600)
    open(record, "w").write(" ".join(text) + "\n")
    p = subprocess.run(args, capture_output=True, text=True, timeout=8, input="")
    # Refused without starting, and exit 0 so launchd and systemd do not
    # restart it in a loop (restarting cannot fix the record).
    assert p.returncode == 0 and "invalid" in p.stderr and "Stopping" in p.stderr, (p.returncode, p.stderr)
print("Owner key rotation: proof required, old key retired, tampered record refused passed")
