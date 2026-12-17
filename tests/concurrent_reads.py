"""Independent warm stdio clients, synthetic edits, deletion and revocation."""
import json
import platform
import select
import sys
import tempfile
import time
from contextlib import ExitStack
from datetime import datetime
from pathlib import Path
from e2e import child, send
from worker_identity import worker_pin
from read_probe import reads, meets_budget

BINARY = Path("build/release")
N = 10000
NATIVE = "--native" in sys.argv
STATES = [("e","edited"),("v","updated") if NATIVE else ("d","deleted")]
CHAT = "approved" if NATIVE else "c1"

def worker(path):
    binary="build/native/td_reader" if NATIVE else BINARY/"tgairlockd"
    with child(BINARY/"tgairlock",path,*worker_pin(binary)) as client:
        send(client,"initialize",dict(protocolVersion="2025-11-25",clientInfo={},capabilities={}))
        send(client,"notifications/initialized",{},None)
        read=reads(client,CHAT)
        references={}
        for _,state in STATES:
            assert input()==state
            line,_,_=read()
            result=json.loads("{"+line)["result"]
            rows=[dict(id=str(i),text="x"*112) for i in range(36,17,-1)]
            if NATIVE:
                rows=[dict(id=str(i),text="x"*112) for i in range(37,18,-1)]
                rows.append(dict(id="17",text=state.capitalize()))
                expected=dict(messages=rows,coverage="partial")
            else:
                if state=="edited":
                    rows.append(dict(id="17",text="edited BTC-USDT"))
                expected=dict(messages=rows)
            assert result["structuredContent"]==expected
            assert json.loads(result["content"][0]["text"])==result["structuredContent"]
            references[line]=state
            print("ready",flush=True)
        for _ in range(3):
            assert input()=="run"
            elapsed=[]
            counts={state:0 for _,state in STATES}
            for _ in range(N):
                result,duration,_=read()
                elapsed.append(duration)
                assert result in references
                counts[references[result]]+=1
            assert min(counts.values())>0
            elapsed.sort()
            stats=[elapsed[N*p//100] for p in (50,95,99)]+[elapsed[-1]]
            print(json.dumps([counts,stats]),flush=True)
            for _,state in STATES:
                assert input()==state
                assert references[read()[0]]==state
                print("verified",flush=True)
        assert input()=="revoked"
        for key,chat in enumerate((CHAT,"self","c2"),start=40000):
            assert send(client,"tools/call",dict(name="get_messages",arguments=dict(chat=chat)),key)["result"]["isError"]
        assert send(client,"tools/call",dict(name="list_chats",arguments={}),40003)["result"]["structuredContent"]["chats"]==[]
        print("denied",flush=True)

def exercise(count,log):
    misses=0
    with tempfile.TemporaryDirectory(dir="/tmp") as root, ExitStack() as stack:
        path=root+"/batch.sock"
        command=("build/native/td_reader","--offline-replay") if NATIVE else (BINARY/"tgairlockd","--fixture-replay")
        server=stack.enter_context(child(*command,path))
        assert server.stdout.readline()=="ready\n"
        def apply(op):
            server.stdin.write(op)
            server.stdin.flush()
            assert server.stdout.readline()=="applied\n"
        clients=[stack.enter_context(child(sys.executable,__file__,path,*(["--native"] if NATIVE else []))) for _ in range(count)]
        def broadcast(value):
            for client in clients:
                client.stdin.write(value+"\n")
                client.stdin.flush()
        if NATIVE:
            apply("a")
        apply("b")
        for op,state in STATES:
            apply(op)
            broadcast(state)
            for client in clients:
                assert client.stdout.readline()=="ready\n"
        for trial in range(3):
            pending={p.stdout:i for i,p in enumerate(clients)}
            start=time.monotonic()
            broadcast("run")
            updates=0
            while pending:
                assert time.monotonic()-start<30
                apply(STATES[updates%2][0])
                updates+=1
                for stream in select.select(list(pending),[],[],.005)[0]:
                    counts,stats=json.loads(stream.readline())
                    misses+=int(not meets_budget(stats))
                    print(count,trial+1,pending.pop(stream),counts,stats,file=log,flush=True)
            print("updates",updates,"seconds",round(time.monotonic()-start,3),file=log)
            for op,state in STATES:
                apply(op)
                broadcast(state)
                for client in clients:
                    assert client.stdout.readline()=="verified\n"
        apply("r")
        broadcast("revoked")
        for client in clients:
            assert client.stdout.readline()=="denied\n" and client.wait(timeout=5)==0
        print("revocation verified",count,file=log)

    print(count,"clients warm misses",misses,"of",count*3,file=log)
    return misses

if __name__=="__main__":
    if not __debug__:
        raise RuntimeError("assertions required")
    if len(sys.argv)==2+int(NATIVE):
        worker(sys.argv[1])
    else:
        out=Path("build/runs")/datetime.now().strftime("concurrent-native-%Y%m%d-%H%M%S" if NATIVE else "concurrent-%Y%m%d-%H%M%S")
        out.mkdir(parents=True)
        print(out.resolve(),flush=True)
        with (out/"results.txt").open("w") as log:
            print(platform.mac_ver()[0],platform.machine(),"same UID, release, native replay, 20 rows" if NATIVE else "same UID, release, synthetic, 19/20 rows",file=log)
            print("clients trial client response_counts p50/p95/p99/max_us",file=log)
            try:
                if sum(exercise(n,log) for n in [1,4]):
                    raise SystemExit("Warm latency budget exceeded")
            except Exception as e:
                print("FAILED",type(e).__name__,file=log)
                raise
