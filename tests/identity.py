"""Real kernel peer credentials. Exercise both denial directions without root."""
import os
import socket
from worker_identity import worker_pin
from platform_support import MAC, add_acl, clear_acl
from pathlib import Path
import subprocess
import sys
import tempfile
from e2e import child, send, call

daemon, bridge, cli = sys.argv[1:]
# Linux cannot pin a build (no code-signing identity): the pin must fail closed.
pin = worker_pin(daemon) if MAC else ["--worker-cdhash", "a"*40]
uid = str(os.geteuid())
other = str(os.geteuid() + 1)
assert os.geteuid() and os.getegid()

def run(*args):
    return subprocess.run(args,timeout=4,input=b"",capture_output=True)

with tempfile.TemporaryDirectory(dir="/tmp") as root:
    directory = Path(root)
    path = str(directory / "ipc")
    isolated = (daemon,"--isolated-simulation",path)
    for invalid in ("0","-1","01","4294967296","1x",uid):
        assert run(*isolated,invalid).returncode == 2
    assert run(*isolated,other).returncode == 1
    os.chown(directory,-1,os.getegid())
    directory.chmod(0o710)
    assert run(daemon,"--synthetic",path).returncode == 1
    with child(*isolated,other) as server:
        assert server.stdout.readline()=="ready\n"
        state = directory / ("state-"+other)
        assert state.stat().st_mode & 0o777 == 0o700
        assert Path(path).stat().st_mode & 0o777 == 0o660
        assert list(state.glob("*.sqlite"))
        assert all(not (f.stat().st_mode & 0o077) for f in state.iterdir())
        result = run(cli,"--socket",path,"--service-uid",uid,"chats")
        assert result.returncode == 1 and not result.stdout
        assert server.poll() is None
    for item in (state,directory/"ipc.lock"):
        add_acl(item)
        try:
            assert run(*isolated,other).returncode==1
        finally:
            clear_acl(item)
    state.chmod(0o750)
    assert run(*isolated,other).returncode == 1
    directory.chmod(0o700)
    # A private POSIX mode can coexist with extra macOS ACL entries.
    for item in (directory, directory/"ipc.lock"):
        add_acl(item)
        try:
            with child(daemon,"--synthetic",path) as blocked:
                assert blocked.stdout.readline() == "", item.name
                assert blocked.wait(timeout=4) == 1
        finally:
            clear_acl(item)
    with child(daemon,"--synthetic",path) as server:
        assert server.stdout.readline()=="ready\n"
        for binary, args in [(bridge,[path]),(cli,["--socket",path])]:
            result=run(binary,*args,"--service-uid",other,*(["chats"] if binary==cli else []))
            assert result.returncode==1 and not result.stdout
        assert run(cli,"--socket",path,"--service-uid",uid,"chats").returncode==0
        alias=directory/"alias"
        alias.symlink_to(path)
        for binary, prefix, command in ((bridge,[],[]),(cli,["--socket"],["chats"])):
            assert run(binary,*prefix,alias,*command).returncode==1
            for invalid in ("","a"*39,"X"*40,"a"*41):
                assert run(binary,*prefix,path,pin[0],invalid,*command).returncode==2
            # Linux refuses build pins as a usage error (exit 2).
            assert run(binary,*prefix,path,pin[0],"0"*40,*command).returncode==(1 if MAC else 2)
            assert run(binary,*prefix,path,"--service-uid",uid,*pin,*command).returncode==(0 if MAC else 2)
        if not MAC:
            # On Linux the worker is identified by its UID only; a same-user
            # impostor cannot be told apart, so run the worker as its own user.
            print("UID mismatch denied on both ends, private state; Linux refuses build pins")
            sys.exit(0)
        with child(bridge,path,"--service-uid",uid,*pin) as agent:
            send(agent,"initialize",{"protocolVersion":"2025-11-25","clientInfo":{},"capabilities":{}})
            send(agent,"notifications/initialized",{},None)
            assert call(agent,"get_messages",chat="c2")["result"]["isError"]
            assert "structuredContent" in call(agent,"get_messages",chat="c1")["result"]
            server.kill()
            server.wait(timeout=3)
            # Replace the stale fixture socket with a different same-user process.
            Path(path).rename(directory/"stale")
            with socket.socket(socket.AF_UNIX,socket.SOCK_STREAM) as impostor:
                impostor.bind(path)
                impostor.listen()
                impostor.settimeout(4)
                agent.stdin.write('{"jsonrpc":"2.0","id":4,"method":"tools/list"}\n')
                agent.stdin.flush()
                conn,_=impostor.accept()
                with conn:
                    conn.settimeout(4)
                    assert conn.recv(1)==b""
                assert agent.wait(timeout=2)==1 and not agent.stdout.read()
print("UID mismatch denied on both ends, private state and pinned same-user clients passed")
