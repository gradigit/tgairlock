import json,subprocess as sp,sys,tempfile
from pathlib import Path
from e2e import child,call,send

def main():
    with tempfile.TemporaryDirectory(dir="/tmp") as folder:
        path=folder+"/qa.sock"
        def tg(*args,text="",code=0):
            r=sp.run([sys.argv[2],"--socket",path,*args],input=text,capture_output=True,text=True,timeout=5)
            assert r.returncode==code,(r.returncode,r.stderr[:100])
            assert "MARKER" not in r.stdout+r.stderr
            if code==0:
                return json.loads(r.stdout)
            assert not r.stdout
        with child(sys.argv[1],"--synthetic",path) as server:
            assert server.stdout.readline()=="ready\n"
            assert tg("chats")=={"chats":[{"chat":"c1","title":"Support"}]}
            history=tg("history","c1","--limit","1")
            assert tg("search-in","c1",text="테스트")==history
            assert tg("search-in","c1",text='"quote"')=={"messages":[]}
            tg("history","c2",code=3)
            tg("history","self",code=3)
            tg("approve","c1","28",code=2)
            tg("history","c1","--limit","101",code=2)
            tg("propose","c1","2",text="A"*4097,code=2)
            f=Path(folder)/"report.bin"
            f.write_bytes(bytes(range(256))*2049)
            import base64
            pic=Path(folder)/"demo.png"
            pic.write_bytes(base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII="))
            args=["propose","c1","41"]
            tg(*args,"--photo",str(f),text="caption",code=3)
            tg(*args,"--photo",str(pic),"--file",str(pic),text="caption",code=2)
            assert tg(*args,"--photo",str(pic),text="caption")["state"]=="instruction"
            assert tg(*args,"--file",str(pic),text="caption")["state"]=="conflict"
            link=Path(folder)/"link"
            link.symlink_to(f)
            tg("propose","c1","28","--file",str(link),text="sample",code=2)
            args=["propose","c1","28","--reply-to","17","--file",str(f)]
            for spec in ("bold:0:6","code:5:1","strike:1:0","bold:0:2,code:1:1","link:0:2","bold:00:1","bold:0:1,"):
                tg("propose","c1","28","--format",spec,text="안녕하세요",code=2)
            r=tg(*args,"--format","bold:0:5",text="안녕하세요")
            assert tg(*args,text="안녕하세요")["state"]=="conflict"
            assert r["simulated"] and r["state"]=="instruction"
            assert tg("status","c1","28")==r
            assert tg(*args,text="changed")["state"]=="conflict"
            with child(sys.argv[3],path) as adapter:
                send(adapter,"initialize",{"protocolVersion":"2025-11-25","clientInfo":{},"capabilities":{}})
                send(adapter,"notifications/initialized",{},None)
                ref=dict(chat="c1",action_id="28")
                assert call(adapter,"get_action",**ref)["result"]["structuredContent"]==r
                call(adapter,"cancel_action",**ref)
                assert tg("status","c1","28")["state"]=="cancelled"
                call(adapter,"propose_action",chat="c1",action_id="29",operation="send",text="example")
                assert tg("cancel","c1","29")["state"]=="cancelled"
        with child(sys.argv[1],"--owner-simulation",path) as server:
            assert server.stdout.readline()=="ready\n"
            def review(command):
                server.stdin.write(command+"\n")
                server.stdin.flush()
                return json.loads(server.stdout.readline())
            tg("react","c1","50","17",code=3)
            tg("react","c1","50","0",code=2)
            tg("react","c1","50","17","--file","x",code=2)
            assert review("policy c1 1 30030")["accepted"]
            assert tg("react","c1","50","17")["state"]=="instruction"
            item=review("list")["items"][0]
            assert item["operation"]=="react" and item["text"]=="👍"
            assert review("instruct "+item["id"])["accepted"]
            assert tg("status","c1","50")["state"]=="sent"
            server.stdin.close()
            assert server.wait(timeout=3)==0
    print("Headless CLI + MCP shared policy, history, search, multipart file and cancellation passed")
if not __debug__:raise RuntimeError()
main()
