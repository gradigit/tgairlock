"""Actual native reader process, offline typed TDLib events, real MCP bridge."""
from platform_support import add_acl, clear_acl
import tempfile
from e2e import child, send, call, RAW
import signal, time, os, subprocess
from pathlib import Path

def exercise():
    with tempfile.TemporaryDirectory(dir="/tmp") as root:
        path=root+"/td.sock"
        # Diagnostic events go to a private folder for this run.
        logs=root+"/logs"
        os.mkdir(logs,0o750)
        os.environ["TGK_LOG_DIR"]=logs
        with child("build/native/td_reader","--offline-replay",path) as server:
            del os.environ["TGK_LOG_DIR"]  # only the worker writes events
            assert server.stdout.readline()=="ready\n"
            def event(cmd):
                server.stdin.write(cmd)
                server.stdin.flush()
                assert server.stdout.readline()=="applied\n"
            with child("build/release/tgk-mcp",path) as p:
                init={"protocolVersion":"2025-11-25","clientInfo":{"name":"qa","version":"1"},"capabilities":{}}
                send(p,"initialize",init)
                send(p,"notifications/initialized",{},None)
                listing=send(p,"tools/list",{})["result"]["tools"]
                assert [t["name"] for t in listing]==["list_chats","get_messages","search_messages",
                                                      "get_chat_info","list_members","get_photo","search","wait_for_messages","download_media"]
                assert "error" in call(p,"propose_action",chat="approved")
                def chats():
                    return call(p,"list_chats")["result"]["structuredContent"]["chats"]
                def history():
                    return call(p,"get_messages",chat="approved")["result"]
                assert chats()==[]
                event("a")
                event("x")
                assert chats()==[] and history()["isError"]
                event("u")
                assert chats()==[{"chat":"approved"}]
                data=history()["structuredContent"]
                assert data=={"messages":[{"id":"17","text":"거래소 check"}],"coverage":"partial"}
                # Messages carry an ISO date (senders: projection_test); a loaded window reports complete.
                import re
                raw=RAW["last"]
                assert raw["coverage"]=="complete"
                # On-demand chat information through the broker.
                info=call(p,"get_chat_info",chat="approved")["result"]["structuredContent"]
                assert info["title"]=="Fixture group" and info["type"]=="supergroup"
                assert info["description"]=="Fixture description" and info["member_count"]==2
                assert info["unread"]==3 and info["topic"]=="Desk" and "pinned" not in info
                members=call(p,"list_members",chat="approved")["result"]["structuredContent"]
                assert members["total"]==1 and members["members"][0]["user_id"]=="10"
                assert members["members"][0]["role"]=="owner"
                assert call(p,"get_photo",chat="approved")["result"]["structuredContent"]=={"error":"no photo"}
                # A user's photo only for a member of the named chat.
                assert call(p,"get_photo",chat="approved",user_id="10")["result"]["structuredContent"]=={"error":"no photo"}
                assert call(p,"get_photo",chat="approved",user_id="11")["result"]["structuredContent"]=={"error":"user is not a member of this chat"}
                assert call(p,"get_chat_info",chat="hidden")["result"]["isError"]
                # Ranked search across allowed chats, with filters and deep search.
                found=call(p,"search",query="거래소")["result"]["structuredContent"]
                assert found["searched"]==["approved"] and found["count"]==1
                assert found["results"][0]["chat"]=="approved" and found["results"][0]["id"]=="17"
                assert "[거래소]" in found["results"][0]["snippet"]
                none=call(p,"search",query="nonexistent words")["result"]["structuredContent"]
                assert none["count"]==0 and "hint" in none
                deep=call(p,"search",query="거래소",deep=True)["result"]["structuredContent"]
                assert deep["count"]==1 and deep["deep_results"]==0
                assert call(p,"search",chats=["approved"],since="2020-01-01")["result"]["structuredContent"]["count"]==1
                assert "error" in call(p,"search")
                # The CLI exposes the same tools.
                import json as _json
                def tg(*args):
                    out=subprocess.run(["build/release/tgk","--socket",path,*args],capture_output=True,text=True,timeout=30)
                    assert out.returncode==0,out.stderr
                    return _json.loads(out.stdout)
                assert tg("search","거래소","--chat","approved","--limit","5")["results"][0]["id"]=="17"
                assert tg("info","approved")["title"]=="Fixture group"
                assert tg("members","approved")["members"][0]["role"]=="owner"
                assert "search" in [t["name"] for t in tg("tools")["tools"]]
                assert tg("call","get_chat_info",'{"chat":"approved"}')["type"]=="supergroup"
                # Push: wait_for_messages starts at the newest message, skips
                # backfill and own messages, filters, and resumes by cursor.
                import threading
                start=call(p,"wait_for_messages",timeout=0)["result"]["structuredContent"]
                assert start["count"]==0 and start["timed_out"] and start["cursor"]=="approved:17"
                got={}
                def waiter():
                    with child("build/release/tgk-mcp",path) as q:
                        send(q,"initialize",init)
                        send(q,"notifications/initialized",{},None)
                        got["r"]=call(q,"wait_for_messages",cursor=start["cursor"],timeout=20)["result"]["structuredContent"]
                w=threading.Thread(target=waiter); w.start()
                time.sleep(0.5)
                assert w.is_alive()
                t0=time.monotonic(); event("O"); event("N"); w.join(10)
                pushed=got["r"]
                assert time.monotonic()-t0<3 and pushed["count"]==1 and not pushed["timed_out"]
                assert pushed["messages"][0]["text"]=="listing notice 41" and RAW["last"]["messages"][0]["chat"]=="approved"
                assert pushed["cursor"]=="approved:41"
                event("N"); event("N")
                both=call(p,"wait_for_messages",cursor="approved:41",timeout=1)["result"]["structuredContent"]
                assert [m["id"] for m in both["messages"]]==["42","43"] and both["cursor"]=="approved:43"
                paged=call(p,"wait_for_messages",cursor="approved:41",limit=1,timeout=1)["result"]["structuredContent"]
                assert paged["cursor"]=="approved:42"
                own=call(p,"wait_for_messages",cursor="approved:39",include_outgoing=True,query="own",timeout=1)["result"]["structuredContent"]
                assert [m["id"] for m in own["messages"]]==["40"] and own["cursor"]=="approved:43"
                miss=call(p,"wait_for_messages",cursor="approved:41",query="nothing here",timeout=1)["result"]["structuredContent"]
                assert miss["count"]==0 and miss["timed_out"] and miss["cursor"]=="approved:43"
                assert "error" in call(p,"wait_for_messages",cursor="bad cursor")
                assert "error" in call(p,"wait_for_messages",timeout=61)
                with open(root+"/cur","w") as f: f.write("approved:42\n")
                out=subprocess.run(["build/release/tgk","--socket",path,"watch","--once","--cursor-file",root+"/cur"],capture_output=True,text=True,timeout=30)
                assert out.returncode==0,out.stderr
                lines=[_json.loads(x) for x in out.stdout.splitlines()]
                assert [m["id"] for m in lines]==["43"] and open(root+"/cur").read()=="approved:43\n"
                missing=call(p,"download_media",chat="approved",message_id="99")["result"]["structuredContent"]
                assert missing=={"error":"message not found"}
                # Media from before the chat's one-day history window stays out of reach
                # (the old pinned message too: "pinned" is absent above).
                old=call(p,"download_media",chat="approved",message_id="70")["result"]["structuredContent"]
                assert old=={"error":"message not readable"},old
                new=call(p,"download_media",chat="approved",message_id="71")["result"]["structuredContent"]
                assert new=={"error":"message has no downloadable media"},new
                # Every line is JSON with a time and an event; tool calls,
                # connections and broker jobs are there; message text never.
                import json as _j
                raw_log=open(logs+"/events.jsonl",encoding="utf-8").read()
                events=[_j.loads(x) for x in raw_log.splitlines()]
                assert all(e["t"].endswith("Z") and e["ev"] for e in events)
                kinds={e["ev"] for e in events}
                assert {"start","agent_connect","tool","job"}<=kinds,kinds
                tools=[e for e in events if e["ev"]=="tool"]
                assert any(e["name"]=="search" and e["outcome"]=="ok" and e["ms"]>=0 for e in tools)
                assert any(e["name"]=="get_chat_info" and e["chat"]=="hidden" and e["outcome"]=="tool_error" for e in tools)
                assert any(e["ev"]=="job" and e["kind"]=="DownloadMedia" for e in events)
                for private in ("거래소 check","Fixture text","Old pin","listing notice"):
                    assert private not in raw_log,private
                assert re.fullmatch(r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ",raw["messages"][0]["date"])
                assert call(p,"search_messages",chat="approved",query="거래")["result"]["structuredContent"]==data
                event("g")
                assert chats()==[] and history()["isError"]
                assert call(p,"search_messages",chat="approved",query="거래")["result"]["isError"]
                for failure in ("n","w"):
                    event(failure)
                    assert chats()==[] and history()["isError"]
                    for _ in range(9):
                        event("t")
                        assert chats()==[] and history()["isError"]
                        assert call(p,"search_messages",chat="approved",query="거래")["result"]["isError"]
                    event("t")
                    assert history()["structuredContent"]==data
                    event("g")
                event("h")
                assert history()["structuredContent"]==data
                event("E")
                for _ in range(9):
                    event("t")
                    assert history()["structuredContent"]["messages"]==[]
                    assert not call(p,"search_messages",chat="approved",query="거래")["result"]["structuredContent"]["messages"]
                event("t")
                assert history()["structuredContent"]["messages"]==[{"id":"17","text":"Edited"}]
                event("e")
                assert history()["structuredContent"]["messages"][0]["text"]=="Edited"
                event("z")
                assert history()["structuredContent"]["messages"]==[]
                event("d")
                assert chats()==[] and history()["isError"]
                event("u")
                assert chats()==[{"chat":"approved"}] and history()["structuredContent"]["messages"]==[]
                event("g")
                event("h")
                assert history()["structuredContent"]["messages"]==[]
                event("l")
                assert chats()==[{"chat":"approved"}]
                try:
                    server.send_signal(signal.SIGSTOP)
                    time.sleep(2.15)
                finally:
                    server.send_signal(signal.SIGCONT)
                assert chats()==[] and history()["isError"]
                event("h")
                assert chats()==[{"chat":"approved"}]
                assert history()["structuredContent"]["messages"]==[]
                event("r")
                event("u")
                assert chats()==[] and history()["isError"]
            server.stdin.close()
            assert server.wait(timeout=3)==0
    print("Native reader MCP account mismatch, search, edits, deletes, disconnect, polling gap, failed network probe and revocation passed")

def multiple():
    with tempfile.TemporaryDirectory(dir="/tmp") as root:
        path=root+"/multi.sock"
        with child("build/native/td_reader","--offline-replay-list",path) as server:
            assert server.stdout.readline()=="ready\n"
            def events(commands):
                server.stdin.write(commands)
                server.stdin.flush()
                for _ in commands:
                    assert server.stdout.readline()=="applied\n"
            with child("build/release/tgk-mcp",path) as client:
                send(client,"initialize",dict(protocolVersion="2025-11-25",clientInfo={},capabilities={}))
                send(client,"notifications/initialized",{},None)
                def result(name,**args):
                    reply=call(client,name,**args)
                    assert "HIDDEN_MARKER" not in str(reply)
                    return reply["result"]
                def chats():
                    return result("list_chats")["structuredContent"]["chats"]
                def texts(alias,query=None):
                    page=(result("get_messages",chat=alias) if query is None else
                          result("search_messages",chat=alias,query=query))
                    return [m["text"] for m in page["structuredContent"]["messages"]]
                events("ax")
                assert chats()==[]
                events("W")
                # A lost first history page reloads that chat after 90 s.
                for _ in range(89):
                    events("t")
                    assert chats()==[{"chat":"approved"},{"chat":"updates"}]
                    assert texts("updates")==["Topic three"]
                    assert result("get_messages",chat="other")["isError"]
                events("t")
                assert chats()==[{"chat":name} for name in ("approved","updates","other")]
                assert result("get_messages",chat="-42")["isError"]
                assert texts("approved")==["거래소 check"]
                assert texts("updates")==["Topic three"]
                assert texts("other")==["Other group"]
                assert texts("updates","거래")==texts("approved","Topic")==texts("other","Topic")==[]
                events("b")
                assert texts("updates")==["Topic three","Two days old"]
                assert len(texts("approved"))==20
                first=result("get_messages",chat="updates",limit=1)["structuredContent"]
                page=dict(limit=1,cursor=first["cursor"])
                for name in ("approved","other"):
                    assert result("get_messages",chat=name,**page)["isError"]
                assert result("get_messages",chat="updates",**page)["structuredContent"]["messages"][0]["id"]=="16"
                events("du")
                assert result("get_messages",chat="updates",**page)["isError"]
                events("e")
                assert texts("approved")==["Edited"] and texts("other")==["Other group"]
                events("zdu")
                assert texts("approved")==[] and texts("other")==["Other group"]
                assert texts("updates")==["Topic three"]
                events("ru")
                assert chats()==[] and result("get_messages",chat="other")["isError"]
    print("Multiple native chat aliases, topic boundaries and same-ID deletion isolation passed")

def isolated():
    with tempfile.TemporaryDirectory(dir="/tmp") as root:
        path=root+"/reader.sock"
        args=["build/native/td_reader","--offline-replay",path,"--client-uid"]
        uid=str(os.geteuid())
        other=str(os.geteuid()+1)
        def reject(value,code):
            p=subprocess.run([*args,value],capture_output=True,input=b"",timeout=4)
            assert p.returncode==code and not p.stdout
        for invalid in ("0","01","-1","2147483648",uid):
            reject(invalid,2)
        reject(other,1)
        os.chown(root,-1,os.getegid())
        os.chmod(root,0o710)
        add_acl(root)
        try:
            reject(other,1)
        finally:
            clear_acl(root)
        with child(*args,other) as server:
            assert server.stdout.readline()=="ready\n"
            assert Path(path).stat().st_mode&0o777==0o660
            server.stdin.write("au")
            server.stdin.flush()
            assert [server.stdout.readline() for _ in range(2)]==["applied\n"]*2
            result=subprocess.run(["build/release/tgk-mcp",path,"--service-uid",uid],
                                  input=b'{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}\n',
                                  timeout=5,capture_output=True)
            assert result.returncode==1 and not result.stdout
            assert server.poll() is None
    print("Native reader UID pin, socket modes, ACL refusal and same-user denial passed")

if not __debug__:raise RuntimeError()
def timeout(*_):raise TimeoutError()
signal.signal(signal.SIGALRM,timeout)
signal.alarm(60)
exercise()
multiple()
isolated()
