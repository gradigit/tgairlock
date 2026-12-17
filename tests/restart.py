import json, os, select, socket, struct, tempfile, sys
from pathlib import Path
from e2e import child, send, call

def start(path):
    return child(sys.argv[1],"--synthetic",str(path))

def lost_response(path):
    # Keep the listener live so an accidental reconnect would be observable.
    with socket.socket(socket.AF_UNIX,socket.SOCK_STREAM) as listener:
        listener.bind(str(path))
        listener.listen()
        listener.settimeout(3)
        with child(sys.argv[2],str(path)) as client:
            connection,_=listener.accept()
            with connection:
                connection.settimeout(3)
                def receive(n):
                    body=b""
                    while len(body)<n:
                        chunk=connection.recv(n-len(body))
                        assert chunk
                        body+=chunk
                    return body
                def request(method,params,reply=None):
                    payload=dict(jsonrpc="2.0",method=method,params=params)
                    if method!="notifications/initialized":
                        payload["id"]=1
                    client.stdin.write(json.dumps(payload)+"\n")
                    client.stdin.flush()
                    size=struct.unpack(">I",receive(4))[0]
                    assert json.loads(receive(size))==payload
                    if reply:
                        connection.sendall(struct.pack(">I",len(reply))+reply)
                request("initialize",{},b'{"id":1,"result":{}}')
                assert json.loads(client.stdout.readline())["id"]==1
                request("notifications/initialized",{},b"+ready")
                request("tools/call",dict(name="propose_action",arguments=dict(
                    chat="c1",action_id="43",operation="send",text="Offline")))
                connection.sendall(struct.pack(">I",80)+b"{")
            assert client.wait(timeout=3)==1
            assert client.stdout.read()==""
            assert not select.select([listener],[],[],0)[0]
    print("Interrupted proposal response produced no replay or reconnect")

def main():
    with tempfile.TemporaryDirectory(dir="/tmp") as d:
        lost_response(Path(d)/"cut.sock")
        path=Path(d)/"service.sock"
        with start(path) as daemon:
            assert daemon.stdout.readline()=="ready\n"
            with child(sys.argv[2],str(path)) as client:
                init={"protocolVersion":"2025-11-25","clientInfo":{"name":"qa","version":"1"},"capabilities":{}}
                assert "result" in send(client,"initialize",init)
                send(client,"notifications/initialized",{},None)
                with start(path) as competing:
                    assert competing.wait(timeout=3)==1
                before=call(client,"get_messages",chat="c1")["result"]
                queued=dict(chat="c1",action_id="42",text="Pending",operation="send")
                assert call(client,"propose_action",**queued)["result"]["structuredContent"]["state"]=="instruction"
                daemon.kill()
                daemon.wait(timeout=3)
                with start(path) as replacement:
                    assert replacement.stdout.readline()=="ready\n"
                    assert before==call(client,"get_messages",chat="c1")["result"]
                    assert call(client,"propose_action",**queued)["result"]["structuredContent"]["state"]=="expired"
                    assert call(client,"get_messages",chat="self")["result"]["isError"]
        record=Path(d)/"foreign.lock"
        record.write_text("untouched")
        record.chmod(0o600)
        with start(Path(d)/"foreign") as refused:
            assert refused.wait(timeout=3)==1
        assert record.read_text()=="untouched"
        other=Path(d)/"unrelated"
        other.write_text("preserve")
        with start(other) as refused:
            assert refused.wait(timeout=3)==1
        assert other.read_text()=="preserve"
        other.rename(Path(d)/"preserved")
        with start(other) as recovered:
            assert recovered.stdout.readline()=="ready\n", "first failure poisoned fresh endpoint"
        occupied=Path(d)/"occupied"
        with socket.socket(socket.AF_UNIX,socket.SOCK_STREAM) as foreign:
            foreign.bind(str(occupied))
            foreign.listen()
            inode=occupied.stat().st_ino
            with start(occupied) as refused:
                assert refused.wait(timeout=3)==1
            assert occupied.stat().st_ino==inode
        with start(occupied) as refused:
            assert refused.wait(timeout=3)==1
        assert occupied.stat().st_ino==inode
        occupied.rename(Path(d)/"preserved-socket")
        with start(occupied) as recovered:
            assert recovered.stdout.readline()=="ready\n"
        empty=Path(d)/"empty.lock"
        empty.touch(mode=0o600)
        with start(Path(d)/"empty") as refused:
            assert refused.wait(timeout=3)==1
        assert empty.stat().st_size==0
    print("Singleton, crash recovery, retained bridge and file preservation passed")

if not __debug__:raise RuntimeError("assertions required")
main()
