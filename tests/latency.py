"""Measure warm simulator and native replay calls through the stdio adapter."""
from datetime import datetime
from pathlib import Path
import json, tempfile, time
from e2e import child,send
from worker_identity import worker_pin
from read_probe import reads, meets_budget

def test(log,native,reader="build/native/td_reader"):
    misses=0
    binary=Path('build/release')
    with tempfile.TemporaryDirectory(dir="/tmp") as d:
        path=d+'/bench.sock'
        command=(reader,"--offline-replay") if native else (binary/"tgairlockd","--fixture-replay")
        with child(*command,path) as server:
            assert server.stdout.readline()=='ready\n'
            if native:
                server.stdin.write("a")
                server.stdin.flush()
                assert server.stdout.readline()=="applied\n"
            server.stdin.write('b')
            server.stdin.flush()
            assert server.stdout.readline()=='applied\n'
            with child(binary/'tgairlock',path,*worker_pin(command[0])) as client:
                init={"protocolVersion":"2025-11-25","clientInfo":{"name":"latency","version":"1"},"capabilities":{}}
                assert 'result' in send(client,'initialize',init)
                send(client,'notifications/initialized',{},None)
                read=reads(client,"approved" if native else "c1")
                reference,_,prefix_size=read()
                payload=json.loads("{"+reference)["result"]
                data=payload["structuredContent"]
                assert len(data["messages"])==20 and json.loads(payload["content"][0]["text"])==data
                if native:
                    assert data==dict(coverage="partial",messages=[dict(id=str(i),text="x"*112) for i in range(37,18,-1)]+[dict(id="17",text="거래소 check")])
                print("native" if native else "synthetic",file=log)
                print('20 rows, wire bytes',prefix_size+len(reference.encode()),file=log)
                for delay,n in [(0,10000)]*3+[(.01,100)]:
                    samples=[]
                    for _ in range(n):
                        if delay:time.sleep(delay)
                        result,elapsed,_=read()
                        assert result==reference
                        samples.append(elapsed)
                    samples.sort()
                    stats=[samples[n*p//100] for p in [50,95,99]]+[samples[-1]]
                    misses+=int(not delay and not meets_budget(stats))
                    print('delay',delay,'n',n,'p50/p95/p99/max us',*stats,file=log,flush=True)

                if native:
                    for key,event in enumerate("ezr",start=40000):
                        server.stdin.write(event)
                        server.stdin.flush()
                        assert server.stdout.readline()=="applied\n"
                        result=send(client,"tools/call",dict(name="get_messages",arguments=dict(chat="approved")),key)["result"]
                        if event=="r":
                            assert result["isError"]
                            continue
                        data=result["structuredContent"]
                        assert json.loads(result["content"][0]["text"])==data
                        assert data["coverage"]=="partial" and len(data["messages"])==(20 if event=="e" else 19)
                        assert "거래소" not in str(data)
                        if event=="e":
                            assert data["messages"][-1]==dict(id="17",text="Edited")
                    print("edit, deletion and revocation verified",file=log)

    return misses

if not __debug__:raise RuntimeError("assertions required")
if __name__=="__main__":
    out=Path('build/runs')/datetime.now().strftime('latency-%Y%m%d-%H%M%S')
    out.mkdir(parents=True)
    print(out.resolve(),flush=True)
    with (out/'results.txt').open('w') as log:
        try:
            misses=test(log,False)+test(log,True)
            print("warm misses",misses,"of 6",file=log)
            if misses:
                raise SystemExit("Warm latency budget exceeded")
        except Exception as e:
            print("FAILED",type(e).__name__,file=log)
            raise
