import json, tempfile, sys
from e2e import child, send, call

def main():
    with tempfile.TemporaryDirectory(dir="/tmp") as d:
        path=d+"/qa.sock"
        with child(sys.argv[1],"--owner-simulation",path) as server:
            assert server.stdout.readline()=="ready\n"
            def review(line):
                server.stdin.write(line+"\n")
                server.stdin.flush()
                return json.loads(server.stdout.readline())
            with child(sys.argv[2],path) as agent:
                send(agent,"initialize",{"protocolVersion":"2025-11-25","clientInfo":{},"capabilities":{}})
                send(agent,"notifications/initialized",{},None)
                args=dict(chat="c1",action_id="31")
                text='Hi "team"\n확인 👍'
                call(agent,"propose_action",**args,text=text,operation="send")
                row=review("list")["items"][0]
                assert row["text"]==text
                key=row["id"]
                assert "error" in call(agent,"instruct",digest=key)
                assert not review("confirm "+key)["accepted"]
                assert not review("instruct "+"0"*64)["accepted"]
                assert review("instruct "+key)["items"][0]["stage"]=="confirm"
                assert not review("instruct "+key)["accepted"]
                assert review("confirm "+key)["accepted"]
                assert not review("confirm "+key)["accepted"]
                assert call(agent,"get_action",**args)["result"]["structuredContent"]["state"]=="sent"
                args["action_id"]="32"
                call(agent,"propose_action",**args,text=text,operation="send")
                key=review("list")["items"][0]["id"]
                assert review("reject "+key)["items"]==[]
                assert not review("instruct "+key)["accepted"]
                import hashlib
                raw=b"%PDF-1.7\x00"+bytes(range(256))*33
                sha=hashlib.sha256(raw).hexdigest()
                upload=dict(chat="c1",name="proof.pdf",size=len(raw),sha256=sha,hex=raw.hex(),offset=0)
                ref=call(agent,"stage_file",**upload)["result"]["structuredContent"]["file"]
                args.update(action_id="33",operation="reply",target="17",text="Attached")
                call(agent,"propose_action",**args,file=ref)
                row=review("list")["items"][0]
                assert row["digest"]==sha and row["byteCount"]==len(raw) and row["prefixHex"]==raw[:64].hex()
                assert row["replyContext"]=="테스트 update"
                assert row["fileName"]=="proof.pdf"
                digest=row["id"]
                assert "error" in call(agent,"preview",digest=digest,offset=0)
                for offset in (0,4096,8192,len(raw)-1):
                    page=review(f"preview {digest} {offset}")
                    assert page["accepted"] and page["preview"]==dict(id=digest,offset=offset,hex=raw[offset:offset+4096].hex())
                for offset in (-1,len(raw),"bad","18446744073709551616"):
                    assert "preview" not in review(f"preview {digest} {offset}")
                assert review("instruct "+digest)["items"][0]["stage"]=="confirm"
                new=b"changed!!"
                upload.update(hex=new.hex(),size=len(new),sha256=hashlib.sha256(new).hexdigest())
                other=call(agent,"stage_file",**upload)["result"]["structuredContent"]["file"]
                assert call(agent,"propose_action",**args,file=other)["result"]["structuredContent"]["state"]=="conflict"
                assert review("list")["items"][0]["digest"]==sha
                assert review("confirm "+digest)["accepted"]
                assert "preview" not in review(f"preview {digest} 0")
                print("File substitution refused, approval bound to original bytes")
                assert review("stop")["stopped"]
            server.stdin.close()
            assert server.wait(timeout=3)==0
    print("Owner channel separation, digest, ordering, replay, rejection and shutdown passed")
if not __debug__:raise RuntimeError()
main()
