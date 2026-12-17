"""Offline: the autonomous hourly limit survives a forced worker restart."""
import json, subprocess, sys, tempfile
from e2e import child, send, call

if not __debug__:
    raise RuntimeError("assertions required")
binary = "build/native/td_pilot"

def run(*args):
    p = subprocess.run([sys.argv[1], *args], capture_output=True, text=True, timeout=8)
    assert p.returncode == 0, p.stderr
    return p.stdout.strip()

with tempfile.TemporaryDirectory(dir="/tmp") as root:
    path, key = root + "/service", root + "/owner"
    pub = run("enroll", key)
    args = [binary, "--offline-send", path, "--owner-key", pub]
    def owner(cmd):
        return json.loads(run(cmd, "--attach-pilot", path, key))
    def session(server):
        assert server.stdout.readline() == "ready\n"
        server.stdin.write("u"); server.stdin.flush()
        assert server.stdout.readline().strip() == "applied"
    def state(agent, n):
        return call(agent, "get_action", chat="approved", action_id=str(n))["result"]["structuredContent"]["state"]
    def propose(agent, n):
        call(agent, "propose_action", chat="approved", action_id=str(n), operation="send", text=f"note {n}")
        return state(agent, n)
    def open_agent():
        a = child("build/release/tgairlock", path)
        return a
    with child(*args) as server:
        session(server)
        policy = owner("list")["policyId"]
        assert owner("offline policy directed " + policy)["accepted"]
        assert owner("offline auto 1")["accepted"]
        with child("build/release/tgairlock", path) as agent:
            send(agent, "initialize", dict(protocolVersion="2025-11-25", clientInfo={}, capabilities={}))
            send(agent, "notifications/initialized", {}, None)
            assert propose(agent, 601) != "instruction"      # sent by the worker itself
            assert propose(agent, 602) == "instruction"      # over the limit: waits for the owner
        server.kill(); server.wait()
    with child(*args) as server:
        session(server)
        assert owner("offline auto 1")["accepted"]
        with child("build/release/tgairlock", path) as agent:
            send(agent, "initialize", dict(protocolVersion="2025-11-25", clientInfo={}, capabilities={}))
            send(agent, "notifications/initialized", {}, None)
            # Before the fix the in-memory count was empty here and this sent.
            assert propose(agent, 603) == "instruction"
    # Eight agents propose at the same moment: the worker survives and the
    # limit still holds (autonomous approval runs one proposal at a time).
    import threading
    with child(*args) as server:
        session(server)
        assert owner("offline auto 4")["accepted"]
        states = {}
        def agent_burst(n):
            with child("build/release/tgairlock", path) as agent:
                send(agent, "initialize", dict(protocolVersion="2025-11-25", clientInfo={}, capabilities={}))
                send(agent, "notifications/initialized", {}, None)
                states[n] = propose(agent, n)
        threads = [threading.Thread(target=agent_burst, args=(700 + i,)) for i in range(8)]
        for t in threads: t.start()
        for t in threads: t.join(30)
        assert server.poll() is None and len(states) == 8
        # One send is checked at a time: the first goes to checking, the
        # rest wait (never "failed"), queued to go out when the account is
        # free and still within the limit.
        assert sorted(states.values()) == ["checking"] + ["instruction"] * 7, states
print("Autonomous hourly limit survives a forced restart passed")
