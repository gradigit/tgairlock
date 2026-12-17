"""Actual stdio adapter and daemon, private disposable synthetic socket."""
import json
import os
import subprocess as sp
import sys
import tempfile
from contextlib import contextmanager, ExitStack

@contextmanager
def child(*args):
    p=sp.Popen(args,stdin=sp.PIPE,stdout=sp.PIPE,text=True,encoding="utf-8")
    try:
        yield p
    finally:
        p.terminate()
        try:
            p.wait(timeout=2)
        except sp.TimeoutExpired:
            p.kill()
            p.wait()

def send(p, method, params, key=1):
    j={"jsonrpc":"2.0","method":method,"params":params}
    if key is not None:
        j["id"]=key
    p.stdin.write(json.dumps(j)+"\n")
    p.stdin.flush()
    if key is None:
        return
    line=p.stdout.readline()
    assert "MARKER" not in line
    reply=json.loads(line)
    assert reply["id"]==key and reply["jsonrpc"]=="2.0"
    return reply

# The last unmodified message page. Tests that predate message metadata
# compare only id and text; new tests inspect RAW["last"] directly.
RAW={}
def call(p,name,/,**args):
    reply=send(p,"tools/call",{"name":name,"arguments":args})
    page=reply.get("result",{}).get("structuredContent")
    if isinstance(page,dict) and isinstance(page.get("messages"),list):
        RAW["last"]=json.loads(json.dumps(page))
        page["messages"]=[{k:m[k] for k in ("id","text") if k in m} for m in page["messages"]]
        if page.get("coverage")=="complete":
            page["coverage"]="partial"
    return reply

def main():
    with tempfile.TemporaryDirectory(dir="/tmp") as root, ExitStack() as stack:
        path=os.path.join(root,"test.sock")
        server=stack.enter_context(child(sys.argv[1],"--fixture-replay",path))
        assert server.stdout.readline()=="ready\n"
        assert os.stat(path).st_mode & 0o077 == 0
        clients=[stack.enter_context(child(sys.argv[2],path)) for _ in range(4)]
        for p in clients:
            assert "error" in send(p,"tools/list",{})
            init={"protocolVersion":"2025-11-25","clientInfo":{"name":"qa","version":"1"},"capabilities":{}}
            assert send(p,"initialize",init)["result"]["protocolVersion"]==init["protocolVersion"]
            send(p,"notifications/initialized",{},None)
            tools=send(p,"tools/list",{},'a"b')["result"]["tools"]
            assert [t["name"] for t in tools]==["list_chats","get_messages","search_messages","propose_action","get_action","cancel_action","stage_file"]
            chats=call(p,"list_chats")["result"]["structuredContent"]["chats"]
            assert chats==[{"chat":"c1","title":"Support"}]
            data=call(p,"get_messages",chat="c1")["result"]["structuredContent"]
            assert data["messages"]==[{"id":"17","text":"테스트 update"}]
            for term in ("테스트","테","스트","UPDATE","st up"):
                hits=call(p,"search_messages",chat="c1",query=term)["result"]["structuredContent"]
                assert hits["messages"]==([] if term=="st up" else data["messages"])
            assert call(p,"search_messages",chat="c2",query="hidden")["result"]["isError"]
            unknown=call(p,"get_messages",chat="unknown")
            assert unknown["result"]["isError"]
            for ref in ("c2","self","Support","c1\x00x"):
                assert call(p,"get_messages",chat=ref)==unknown
            assert "error" in call(p,"get_messages",chat="c1",principal="owner")
            assert "error" in call(p,"approve")
            for invalid in ('{"id":1,"id":2}', '{', '[]','null','{"method":"ping","jsonrpc":"2.0","id":true}'):
                p.stdin.write(invalid+"\n")
                p.stdin.flush()
                assert "error" in json.loads(p.stdout.readline())
            assert send(p,"ping",{})["result"]=={}
        # One request spanning multiple bridge buffers, then two in a single write.
        ping={"jsonrpc":"2.0","id":21,"method":"ping","params":{"padding":"x"*33000}}
        p.stdin.write(json.dumps(ping)+"\n")
        p.stdin.flush()
        assert json.loads(p.stdout.readline())["id"]==21
        ping["params"]={}
        for key in (22,23):
            ping["id"]=key
            p.stdin.write(json.dumps(ping)+"\n")
        p.stdin.flush()
        assert [json.loads(p.stdout.readline())["id"] for _ in range(2)]==[22,23]
        def apply(op):
            server.stdin.write(op)
            server.stdin.flush()
            assert server.stdout.readline()=="applied\n"
        def action(method,key,**extra):
            result=call(p,method,action_id=str(key),chat="c1",**extra)["result"]["structuredContent"]
            assert result["simulated"] is True
            return result
        msg=dict(operation="send",text="QA sample")
        assert call(p,"propose_action",chat="c2",action_id="101",**msg)==unknown
        assert "error" in call(p,"propose_action",chat="c1",action_id="101",approved=True,**msg)
        assert action("propose_action",101,**msg)["state"]=="instruction"
        apply("a")
        assert action("get_action",101)["state"]=="instruction"
        apply("i")
        assert action("get_action",101)["state"]=="confirmation"
        assert action("propose_action",101,operation="send",text="changed")["state"]=="conflict"
        apply("a")
        assert action("get_action",101)["receipt"]=="101"
        assert action("propose_action",101,**msg)["receipt"]=="101"
        assert action("propose_action",102,operation="reply",text="Acknowledged",target="17")["state"]=="instruction"
        apply("j")
        assert action("get_action",102)["receipt"]=="102"
        assert action("propose_action",103,**msg)["state"]=="instruction"
        assert action("cancel_action",103)["state"]=="cancelled"
        from hashlib import sha256
        data=b"%PDF-1.7\x00test"
        meta=dict(chat="c1",name="report.pdf",size=len(data),sha256=sha256(data).hexdigest())
        assert "error" in call(p,"stage_file",**meta,path="/tmp/foreign",offset=0,hex=data.hex())
        a=call(p,"stage_file",**meta,offset=0,hex=data[:3].hex())["result"]["structuredContent"]
        assert not a["complete"]
        ref=a["file"]
        assert call(p,"propose_action",chat="c1",action_id="303",file=ref,**msg)==unknown
        b=call(p,"stage_file",**meta,file=ref,offset=3,hex=data[3:].hex())["result"]["structuredContent"]
        assert b["complete"]
        assert call(clients[0],"propose_action",chat="c1",action_id="303",file=ref,**msg)==unknown
        assert action("propose_action",303,file=ref,**msg)["state"]=="instruction"
        print("Multipart attachment, no path reads and cross-connection denial passed")
        draft=dict(operation="reply",target="17",text="A reply")
        assert action("propose_action",401,**draft)["state"]=="instruction"
        apply("e")
        assert action("get_action",401)["state"]=="cancelled"
        assert action("propose_action",402,**draft)["state"]=="instruction"
        apply("d")
        assert action("get_action",402)["state"]=="cancelled"
        assert call(p,"propose_action",chat="c1",action_id="403",**draft)==unknown
        apply("s")
        assert call(p,"propose_action",chat="c1",action_id="104",**msg)==unknown
        print("MCP proposals, independent instructions, approval, replay, cancellation and stop passed")
        apply("e")
        for p in clients:
            assert call(p,"search_messages",chat="c1",query="테스트")["result"]["structuredContent"]["messages"]==[]
            assert call(p,"search_messages",chat="c1",query="btc-u")["result"]["structuredContent"]["messages"][0]["id"]=="17"
        apply("d")
        assert call(p,"get_messages",chat="c1")["result"]["structuredContent"]["messages"]==[]
        apply("e")
        apply("b")
        page=call(p,"get_messages",chat="c1",limit=10)["result"]["structuredContent"]
        assert len(page["messages"])==10
        cursor=page["cursor"]
        tail=call(p,"get_messages",chat="c1",limit=10,cursor=cursor)["result"]["structuredContent"]
        assert [int(m["id"]) for m in page["messages"]+tail["messages"]]==list(range(36,16,-1))
        assert call(p,"search_messages",chat="c1",query="xxx",limit=10,cursor=cursor)==unknown
        apply("d")
        assert call(p,"get_messages",chat="c1",limit=10,cursor=cursor)==unknown
        apply("r")
        for p in clients:
            assert call(p,"list_chats")["result"]["structuredContent"]["chats"]==[]
            assert call(p,"get_messages",chat="c1")==unknown
            assert call(p,"search_messages",chat="c1",query="btc")==unknown
        print("Edits, deletion, reindex and revocation passed on warm MCP clients")
        for p in clients:
            p.stdin.close()
            assert p.wait(timeout=2)==0
        assert server.poll() is None
    print("4 client sessions passed")

if __name__=="__main__":
    if not __debug__:
        raise RuntimeError("assertions required")
    main()
