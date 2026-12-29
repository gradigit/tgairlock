import json
import os
import socket
import struct
import subprocess
import sys
import tempfile
from e2e import child, call, send
from platform_support import MAC, add_acl, clear_acl

if not __debug__: raise RuntimeError("assertions required")
binary, daemon, adapter = sys.argv[1:]

def run(*args, ok=True):
    result = subprocess.run([binary,*args],capture_output=True,timeout=10)
    assert result.returncode == (0 if ok else 1)
    return result.stdout.decode().strip()

with tempfile.TemporaryDirectory(dir="/tmp") as folder:
    path=folder+"/qa.sock"
    key=folder+"/owner.blob"
    shared=folder+"/shared"
    os.mkdir(shared,0o755)
    os.chmod(shared,0o755)
    run("enroll",shared+"/owner",ok=False)
    assert not os.path.lexists(shared+"/owner")
    os.chmod(shared,0o700)
    os.symlink(shared,folder+"/alias")
    run("enroll",folder+"/alias/owner",ok=False)
    run("enroll",folder+"/alias//owner",ok=False)
    assert not os.path.lexists(shared+"/owner")
    add_acl(shared)
    run("enroll",shared+"/owner",ok=False)
    assert not os.path.lexists(shared+"/owner")
    public=run("enroll",key)
    assert os.stat(key).st_mode & 0o7777 == 0o600
    run("enroll",key,ok=False)
    run("enroll",key+"-other")
    # An untrusted same-UID listener must never receive an opening signature.
    # macOS checks the worker's code signature. Linux identifies the worker
    # by its UID only: a socket not owned by the expected worker user is
    # refused before connecting (real installs run the worker as its own user).
    fake = folder + "/fake"
    if not MAC:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener:
            listener.bind(fake+".owner")
            listener.listen()
            listener.settimeout(1)
            run("list","--attach-simulation",fake,key,str(os.geteuid()+1),ok=False)
            try:
                listener.accept()
                raise AssertionError("connected to a socket of the wrong user")
            except socket.timeout:
                pass
    if MAC:
     with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener:
        listener.bind(fake+".owner")
        listener.listen()
        listener.settimeout(4)
        with child(binary,"list","--attach-simulation",fake,key) as client:
            conn,_=listener.accept()
            with conn:
                conn.settimeout(4)
                try:
                    conn.sendall(struct.pack(">I",64)+b"a"*64)
                    assert conn.recv(1)==b""
                except (ConnectionResetError,BrokenPipeError):
                    pass
            assert client.wait(timeout=4)==1
    # The same daemon name and protocol from a different build must fail too.
    debug = "build/debug/tgkd"
    if MAC and os.path.isfile(debug):
        alternate = folder + "/alternate"
        os.mkdir(alternate, 0o700)
        other_path = alternate + "/ipc"
        with child(debug,"--persistent-simulation",other_path,public) as other_server:
            assert other_server.stdout.readline()=="ready\n"
            run("list","--attach-simulation",other_path,key,ok=False)
            assert other_server.poll() is None
    def owner(command):
        return json.loads(run(command,"--attach-simulation",path,key))
    def start():
        return child(daemon,"--persistent-simulation",path,public)
    with start() as server:
        assert server.stdout.readline()=="ready\n"
        run("list","--attach-simulation",path,key+"-other",ok=False)
        os.symlink(path+".owner",path+".alias.owner")
        run("list","--attach-simulation",path+".alias",key,ok=False)
        os.symlink(key,key+".link")
        run("list","--attach-simulation",path,key+".link",ok=False)
        os.chmod(folder,0o750)
        try:
            run("list","--attach-simulation",path,key,ok=False)
        finally:
            os.chmod(folder,0o700)
        for item in (folder,key):
            add_acl(item)
            try:
                run("list","--attach-simulation",path,key,ok=False)
            finally:
                clear_acl(item)
        os.link(key,key+".hard")
        run("list","--attach-simulation",path,key,ok=False)
        os.remove(key+".hard")
        os.chmod(key,0o644)
        run("list","--attach-simulation",path,key,ok=False)
        os.chmod(key,0o600)
        with socket.socket(socket.AF_UNIX,socket.SOCK_STREAM) as conn:
            conn.settimeout(3)
            conn.connect(path+".owner")
            length=struct.unpack(">I",conn.recv(4))[0]
            assert length==64 and len(conn.recv(length))==64
            conn.sendall(struct.pack(">I",4)+b"list")
            assert conn.recv(1)==b""
        assert owner("list")["items"]==[]
        with child(adapter,path) as agent:
            send(agent,"initialize",dict(protocolVersion="2025-11-25",clientInfo={},capabilities={}))
            send(agent,"notifications/initialized",{},None)
            ref=dict(chat="c1",action_id="501")
            call(agent,"propose_action",**ref,operation="send",text="Offline")
            row=owner("list")["items"][0]
            assert owner("instruct "+row["id"])["items"][0]["stage"]=="confirm"
            assert owner("confirm "+row["id"])["accepted"]
            assert call(agent,"get_action",**ref)["result"]["structuredContent"]["state"]=="sent"
            import base64, hashlib
            raw=base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=")
            digest=hashlib.sha256(raw).hexdigest()
            data=dict(chat="c1",name="proof.png",size=len(raw),sha256=digest,hex=raw.hex(),offset=0)
            proposal=dict(chat="c1",action_id="503",operation="send",text="Proof",format="bold:0:5")
            def stage():
                return call(agent,"stage_file",**data)["result"]["structuredContent"]["file"]
            call(agent,"propose_action",**proposal,media="photo")
            call(agent,"propose_action",**proposal,media="video",file=stage())
            assert owner("list")["items"]==[]
            call(agent,"propose_action",**proposal,media="photo",file=stage())
            row=owner("list")["items"][0]
            assert row["media"]=="photo" and row["digest"]==digest and row["format"]=="bold:0:5"
            assert owner("instruct "+row["id"])["items"][0]["stage"]=="confirm"
            swap=call(agent,"propose_action",**proposal,media="document",file=stage())
            assert swap["result"]["structuredContent"]["state"]=="conflict"
            assert owner("confirm "+row["id"])["accepted"]
            assert call(agent,"get_action",chat="c1",action_id="503")["result"]["structuredContent"]["state"]=="sent"
            assert owner("policy c1 1 20020")["accepted"]
            ref["action_id"]="502"
            call(agent,"propose_action",**ref,operation="react",target="17",text="👍")
            reaction=owner("list")["items"][0]
            assert reaction["operation"]=="react" and reaction["replyContext"]=="테스트 update"
            assert owner("instruct "+reaction["id"])["items"][0]["stage"]=="confirm"
            assert owner("confirm "+reaction["id"])["accepted"]
            assert call(agent,"get_action",**ref)["result"]["structuredContent"]["state"]=="sent"
            assert owner("policy c1 2 10000")["accepted"]
            assert owner("list")["policies"][0]["revision"]==3
            assert server.poll() is None
    with start() as server:
        assert server.stdout.readline()=="ready\n"
        assert owner("list")["policies"][0]["modes"]==[1,0,0,0,0]
        assert not owner("policy c1 1 42302")["accepted"]
        assert owner("stop")["stopped"]
    with start() as server:
        assert server.stdout.readline()=="ready\n"
        assert owner("list")["stopped"]
print(("Swift" if MAC else "Terminal") + " owner reconnect, rejected unpaired clients, signed decisions, retained permissions and stop passed")
