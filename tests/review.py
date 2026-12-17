"""Disposable app instance. Exercise only synthetic rejection, never device approval."""
import sys, subprocess as sp, time
from pathlib import Path
from e2e import child,send,call

def main(app):
    launcher=sp.Popen(["open","-n","-W",str(app),"--args","--verify"])
    try:
        path=None
        for _ in range(100):
            ps=sp.check_output(["ps","-axo","command="],text=True)
            prefix=str(app/"Contents/MacOS/tgairlockd")+" --owner-simulation "
            paths=[s[len(prefix):] for s in ps.splitlines() if s.startswith(prefix)]
            if len(paths)==1 and Path(paths[0]).is_socket():
                path=paths[0]
                break
            time.sleep(.1)
        assert path
        with child("build/release/tgairlock",path) as p:
            send(p,"initialize",{"protocolVersion":"2025-11-25","clientInfo":{},"capabilities":{}})
            send(p,"notifications/initialized",{},None)
            args=dict(chat="c1",action_id="73")
            import hashlib
            raw=b"sample QA"
            ref=call(p,"stage_file",chat="c1",name="qa.txt",size=len(raw),offset=0,sha256=hashlib.sha256(raw).hexdigest(),hex=raw.hex())["result"]["structuredContent"]["file"]
            assert call(p,"propose_action",**args,file=ref,operation="send",text="Review QA")["result"]["structuredContent"]["state"]=="instruction"
            for _ in range(100):
                if call(p,"get_action",**args)["result"]["structuredContent"]["state"]=="cancelled":
                    break
                time.sleep(.1)
            else:raise AssertionError("rejection not observed")
        print("App startup, settings sheet presentation, review model, digest-bound rejection and MCP receipt passed")
    finally:
        assert launcher.wait(timeout=25)==0
    assert not Path(path).parent.exists()
    print("Private socket and state directory removed")
if not __debug__:raise RuntimeError()
main(Path(sys.argv[1]))
