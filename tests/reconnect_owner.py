"""Keep one owner store alive across forced worker exit and a failed reattach."""
import json
import os
import select
import subprocess
import tempfile
from e2e import child, send, call

if not __debug__:
    raise RuntimeError("assertions required")

def exercise(decision, folder):
    path, key = folder+"/service", folder+"/key"
    attachment = ["--attach-simulation", path, key]
    def owner(*args):
        return subprocess.check_output(["build/release/owner_channel_fixture", *args],
                                       text=True, timeout=8).strip()
    public = owner("enroll", key)
    def worker():
        return child("build/release/tgairlockd", "--persistent-simulation", path, public)
    with worker() as first:
        assert first.stdout.readline()=="ready\n"
        with child("build/release/tgairlock", path) as agent:
            send(agent,"initialize",dict(protocolVersion="2025-11-25",clientInfo={},capabilities={}))
            send(agent,"notifications/initialized",{},None)
            ref=dict(chat="c1",action_id="501")
            call(agent,"propose_action",**ref,operation="send",text="Offline")
            item=json.loads(owner("list", *attachment))["items"][0]
            assert json.loads(owner("instruct "+item["id"], *attachment))["accepted"]
            options=["--decision"] if decision else []
            with child("build/release/reconnect_owner", *options, *attachment) as store:
                def expect(event):
                    assert select.select([store.stdout],[],[],8)[0]
                    assert store.stdout.readline().strip()==event, event
                expect("connected")
                first.kill()
                first.wait(timeout=5)
                if decision:
                    store.stdin.write("confirm\n")
                    store.stdin.flush()
                expect("disconnected")
                with worker() as second:
                    assert second.stdout.readline()=="ready\n"
                    os.chmod(key,0o644)
                    try:
                        store.stdin.write("retry\n")
                        store.stdin.flush()
                        expect("rejected")
                    finally:
                        os.chmod(key,0o600)
                    store.stdin.write("retry\n")
                    store.stdin.flush()
                    expect("reconnected")
                    assert call(agent,"get_action",**ref)["result"]["structuredContent"]["state"]=="expired"
                    assert json.loads(owner("stop", *attachment))["stopped"]
                    assert store.wait(timeout=8)==0
for decision in (False, True):
    with tempfile.TemporaryDirectory(dir="/tmp") as folder:
        exercise(decision, folder)
print("Swift owner cleared stale confirmation, rejected unsafe key, reconnected and observed stop")
