"""Signed Swift owner controls against typed offline updates and a persistent MCP connection."""
import json
import os
import subprocess
import sys
import tempfile
from e2e import child, send, call

if not __debug__:
    raise RuntimeError("assertions required")
app, fixture = sys.argv[1:]
with tempfile.TemporaryDirectory(dir="/tmp") as root:
    path = root + "/reader.sock"
    key = root + "/owner.key"

    def run(*args, ok=True):
        p = subprocess.run([fixture,*args], capture_output=True, text=True, timeout=10)
        assert p.returncode == (0 if ok else 1)
        return p.stdout.strip()

    def owner(cmd):
        return json.loads(run(cmd, "--attach-reader", path, key))

    pub = run("enroll",key)
    run("enroll",key+".wrong")
    with child("build/native/td_reader","--offline-replay-list",path,"--owner-key",pub) as server:
        assert server.stdout.readline()=="ready\n"

        def events(commands):
            server.stdin.write(commands)
            server.stdin.flush()
            for _ in commands:
                assert server.stdout.readline()=="applied\n"

        run("revoke all","--attach-reader",path,key+".wrong",ok=False)
        run("list","--attach-simulation",path,key,ok=False)
        assert not any(e["visible"] for e in owner("list")["reader"])
        events("ab")
        with child("build/release/tgairlock",path) as agent:
            send(agent,"initialize",dict(protocolVersion="2025-11-25",clientInfo={},capabilities={}))
            send(agent,"notifications/initialized",{},None)
            def chats():
                return [c["chat"] for c in call(agent,"list_chats")["result"]["structuredContent"]["chats"]]
            assert chats()==["approved","updates","other"]
            assert "error" in call(agent,"revoke",chat="updates")
            assert not owner("policy c1 1 44444")["accepted"]
            assert not owner("revoke 0")["accepted"]
            page=call(agent,"get_messages",chat="updates",limit=1)["result"]["structuredContent"]
            assert page["messages"][0]["text"]=="Topic three"
            subprocess.run(["open","-n","-W",app,"--args","--verify","--attach-reader",path,key],
                           check=True,timeout=30)
            assert chats()==["approved","other"]
            assert not owner("revoke 2")["accepted"]
            for args in ({},dict(cursor=page["cursor"],limit=1)):
                assert call(agent,"get_messages",chat="updates",**args)["result"]["isError"]
            assert call(agent,"search_messages",chat="updates",query="Topic")["result"]["isError"]
            events("edu")
            assert chats()==["approved","other"]
            assert owner("revoke 1")["accepted"]
            assert chats()==["other"]
            assert owner("list")["reader"]==[dict(id="3",clientUID=str(os.geteuid()),alias="other",peer="-43",topic="1",days=1,visible=True)]
            assert owner("revoke all")["accepted"]
            events("dau")
            assert chats()==[] and owner("list")["reader"]==[]
print("Signed reader UI revoked one topic, preserved sibling reads and stopped all reads across reconnect")
