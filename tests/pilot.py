"""No network, credentials or external messages. Same executable as test-DC mode."""
import base64
import hashlib
from pathlib import Path
import json
import subprocess
import sys
import time
import tempfile
from e2e import child, send, call

if not __debug__:
    raise RuntimeError("assertions required")

binary = "build/native/td_pilot"


def run(*args, ok=True):
    p = subprocess.run([sys.argv[1], *args], capture_output=True, text=True, timeout=8)
    assert p.returncode == (0 if ok else 1)
    return p.stdout.strip()


def exercise(case):
    with tempfile.TemporaryDirectory(dir="/tmp") as root:
        path = root + "/service"
        key = root + "/owner"
        pub = run("enroll", key)
        run("enroll", key+".wrong")
        args = [binary, "--offline-send", path, "--owner-key", pub]
        if case in ("multi","pressure"):
            args[1]="--offline-send-list"
        if case == "success":
            for mode, extra in (("--test-dc-send", []), ("--offline-send", []),
                                ("--test-dc-send", args[-2:]), ("--test-dc", args[-2:])):
                p = subprocess.run([binary, mode, path, *extra], input=b"", capture_output=True, timeout=5)
                assert p.returncode == 2

        def owner(cmd):
            return json.loads(run(cmd, "--attach-pilot", path, key))

        with child(*args) as server:
            assert server.stdout.readline() == "ready\n"

            def event(op, reply="applied"):
                server.stdin.write(op)
                server.stdin.flush()
                assert server.stdout.readline().strip() == reply

            with child("build/release/tgairlock", path) as agent:
                send(agent, "initialize", dict(protocolVersion="2025-11-25",clientInfo={},capabilities={}))
                send(agent, "notifications/initialized", {}, None)
                tools = send(agent, "tools/list", {})["result"]["tools"]
                assert [t["name"] for t in tools] == ["list_chats", "get_messages", "search_messages",
                                                     "get_chat_info", "list_members", "get_photo", "search", "wait_for_messages", "download_media",
                                                     "propose_action", "get_action", "cancel_action","stage_file",
                                                     "list_sent","admin_status","admin_list_telegram_chats","admin_add_chat",
                                                     "admin_remove_chat","admin_set_days","admin_set_sending","admin_get_request",
                                                     "admin_join_chat","admin_create_group","list_sticker_sets","get_stickers",
                                                     "search_stickers","view_sticker"]
                # Offline replay has no saved chat list, so agent changes are refused.
                status=call(agent,"admin_status")["result"]["structuredContent"]
                assert status["enabled"] is False and status["editable"] is False and status["restarting"] is False
                assert status["permissions"]==dict.fromkeys(("chats","history","sending","autonomous","edit",
                                                             "delete","forward","schedule","join","groups"),"off")
                for tool,params in (("admin_list_telegram_chats",{}),("admin_add_chat",{"alias":"x","chat_id":"-100","days":1}),
                                    ("admin_remove_chat",{"alias":"x"}),("admin_set_days",{"alias":"x","days":2}),
                                    ("admin_set_sending",{"alias":"x","mode":"approval"})):
                    refused=call(agent,tool,**params)["result"]["structuredContent"]
                    assert refused["accepted"] is False and "turned off" in refused["reason"]
                # A multi-chat add is one long signed line (the Swift client,
                # line framing and signature check once capped it at 330/160
                # bytes and dropped it). It must arrive and be answered with
                # the worker's reason, not a disconnect.
                many = "roster add " + " ".join(f"c{i} -100{2000+i} 0 7" for i in range(20))
                assert len(many) > 330
                refused = owner(many)
                assert refused["accepted"] is False and refused["error"] == "the chat list is fixed in this mode"
                assert "directed" in tools[9]["description"] and "confirmed" in tools[9]["description"]
                for tool in tools[9:12]:
                    assert tool["inputSchema"]["properties"]["action_id"]["pattern"]=="^[1-9][0-9]{0,18}$"
                def manual(**expected):
                    response=call(agent,"list_chats")["result"]
                    rows=[dict(chat=alias,manual=value) for alias,value in expected.items()]
                    assert response["structuredContent"]==dict(chats=rows)
                    assert json.loads(response["content"][0]["text"])==dict(chats=rows)

                ref = dict(chat="approved",action_id="501")
                draft = dict(**ref, operation="send", text="QA sample")

                def status():
                    return call(agent,"get_action",**ref)["result"]["structuredContent"]["state"]

                assert call(agent,"propose_action",**draft)["result"]["isError"]
                event("u")
                if case in ("multi","pressure"):
                    def selected(index,cmd="list"):
                        return json.loads(run("select "+str(index),"--then",cmd,"--attach-pilot",path,key))
                    def propose(chat,**options):
                        return call(agent,"propose_action",**(draft|dict(chat=chat)|options))["result"]
                    def inspect(chat):
                        return call(agent,"get_action",chat=chat,action_id="501")["result"]
                    def activate(index,mode):
                        before=selected(index)
                        assert before["selected"]==str(index)
                        after=selected(index,"offline policy "+mode+" "+before["policyId"])
                        assert after["accepted"] and after["pilotMode"]==mode
                    aliases=["approved","sibling","other"]
                    manual(approved="disabled",sibling="disabled",other="disabled")
                    first=owner("list")
                    assert [r["alias"] for r in first["reader"]]==aliases
                    assert all(r["mode"]=="readonly" and r["visible"] for r in first["reader"])
                    # Rows carry pending counts; the owner app can ask for chat details and the chat directory.
                    assert all(r["pending"]==0 for r in first["reader"])
                    details=owner("details 1")
                    assert details["accepted"] and details["details"]["id"]=="1"
                    assert details["details"]["info"]["title"]=="Fixture group"
                    assert details["details"]["members"]["members"][0]["role"]=="owner"
                    assert "photo" not in details["details"]
                    assert owner("directory")["directory"]==[]
                    assert not owner("details 9")["accepted"]
                    assert not owner("select 4")["accepted"]
                    for alias,text in zip(aliases,["original","sibling","other"]):
                        history=call(agent,"get_messages",chat=alias)["result"]["structuredContent"]["messages"]
                        assert [m["text"] for m in history]==[text],history
                        assert propose(alias)["isError"]
                    assert not selected(2,"offline policy directed "+first["policyId"])["accepted"]
                    activate(1,"confirmed")
                    activate(2,"directed")
                    manual(approved="confirmed",sibling="directed",other="disabled")
                    listing=subprocess.run(["build/release/tg","--socket",path,"chats"],
                                           text=True,capture_output=True,timeout=5,check=True)
                    assert json.loads(listing.stdout)==call(agent,"list_chats")["result"]["structuredContent"]
                    assert propose("other")["isError"]
                    if case=="pressure":
                        # Two queues, one worker. One token can back several
                        # immutable proposals with distinct action IDs.
                        size=8*1024*1024
                        chunk=bytes(262144)
                        digest=hashlib.sha256(bytes(size)).hexdigest()
                        def stage(alias):
                            extra={}
                            for offset in range(0,size,len(chunk)):
                                part=call(agent,"stage_file",chat=alias,name="pressure.bin",size=size,
                                          sha256=digest,hex=chunk.hex(),offset=offset,**extra)["result"]["structuredContent"]
                                extra["file"]=part["file"]
                            assert part["complete"]
                            return extra["file"]
                        for alias in ("approved","sibling"):
                            token=stage(alias)
                            for i in range(8):
                                assert propose(alias,file=token,action_id=str(501+i))["structuredContent"]["state"]=="instruction"
                        assert propose("sibling",file=token)["structuredContent"]["state"]=="instruction"
                        assert propose("sibling",file=token,action_id="509")["isError"]
                        assert propose("sibling",action_id="510")["structuredContent"]["state"]=="instruction"
                        assert call(agent,"cancel_action",**ref)["result"]["structuredContent"]["state"]=="cancelled"
                        assert propose("sibling",file=token,action_id="509")["structuredContent"]["state"]=="instruction"
                        assert propose("sibling",file=token,action_id="511")["isError"]
                        for i in range(20):
                            action=str(601+i)
                            assert propose("approved",action_id=action)["structuredContent"]["state"]=="instruction"
                            assert call(agent,"cancel_action",chat="approved",action_id=action)["result"]["structuredContent"]["state"]=="cancelled"
                        changes=owner("list")["history"]
                        assert len(changes)==32 and changes[0]["action"]=="620" and changes[-1]["action"]=="605"
                        assert inspect("approved")["structuredContent"]["state"]=="cancelled"
                        activate(1,"readonly")
                        assert propose("sibling",file=token,action_id="511")["structuredContent"]["state"]=="instruction"
                        return
                    assert propose("sibling",operation="reply",target="17")["isError"]
                    staged=call(agent,"stage_file",chat="approved",name="sample.bin",size=1,
                                sha256=hashlib.sha256(b"a").hexdigest(),offset=0,hex="61")
                    token=staged["result"]["structuredContent"]["file"]
                    assert propose("sibling",file=token)["isError"]
                    assert propose("approved")["structuredContent"]["state"]=="instruction"
                    assert propose("sibling")["structuredContent"]["state"]=="instruction"
                    one=owner("list")["items"][0]
                    two=selected(2)["items"][0]
                    assert one["topic"]==4 and two["topic"]==5 and one["id"]!=two["id"]
                    assert not selected(2,"offline submit "+one["id"])["accepted"]
                    assert not owner("offline instruct "+two["id"])["accepted"]
                    assert owner("offline instruct "+one["id"])["accepted"]
                    if len(sys.argv)==3:
                        subprocess.run(["open","-n","-W",sys.argv[2],"--args","--verify","--verify-sibling",
                                        "--attach-pilot",path,key],check=True,timeout=30)
                    else:
                        assert selected(2,"offline submit "+two["id"])["accepted"]
                    assert inspect("sibling")["structuredContent"]["state"]=="checking"
                    event("J")
                    event("y")
                    assert inspect("sibling")["structuredContent"]["state"]=="sent"
                    assert selected(2)["history"][0]["state"]=="sent"
                    assert owner("list")["history"][0]["state"]=="confirmation"
                    assert "history" not in inspect("sibling")["structuredContent"]
                    assert inspect("approved")["structuredContent"]["state"]=="confirmation"
                    assert owner("offline confirm "+one["id"])["accepted"]
                    event("k")
                    event("y")
                    assert inspect("approved")["structuredContent"]["state"]=="sent"
                    activate(3,"directed")
                    assert propose("other")["structuredContent"]["state"]=="instruction"
                    three=selected(3)["items"][0]
                    assert three["peer"]=="-8" and three["id"]!=one["id"]
                    assert selected(3,"offline submit "+three["id"])["accepted"]
                    event("K")
                    event("y")
                    assert inspect("other")["structuredContent"]["state"]=="sent"
                    hidden=selected(2,"offline hide "+selected(2)["policyId"])
                    assert hidden["accepted"] and hidden["pilotMode"]=="hidden" and not hidden["reader"][1]["visible"]
                    manual(approved="confirmed",other="directed")
                    assert inspect("sibling")["isError"] and propose("sibling")["isError"]
                    assert call(agent,"get_messages",chat="sibling")["result"]["isError"]
                    assert inspect("other")["structuredContent"]["state"]=="sent"
                    restored=selected(2,"offline restore "+hidden["policyId"])
                    assert restored["accepted"] and not restored["reader"][1]["visible"]
                    assert call(agent,"get_messages",chat="sibling")["result"]["isError"]
                    event("R")
                    manual(approved="confirmed",sibling="disabled",other="directed")
                    fresh=call(agent,"get_messages",chat="sibling")["result"]["structuredContent"]["messages"]
                    assert fresh==[dict(id="18",text="sibling")] and propose("sibling",action_id="502")["isError"]
                    assert not selected(2,"offline submit "+two["id"])["accepted"]
                    assert selected(2,"offline hide "+restored["policyId"])["accepted"]
                    if len(sys.argv)==3:
                        subprocess.run(["open","-n","-W",sys.argv[2],"--args","--verify","--verify-busy-stop",
                                        "--attach-pilot",path,key],check=True,timeout=30)
                        assert selected(3)["stopped"]
                    else:
                        assert selected(3,"offline stop")["stopped"]
                    assert owner("list")["stopped"]
                    manual(approved="disabled",other="disabled")
                    server.kill()
                    server.wait()
                    with child(*args) as restarted:
                        assert restarted.stdout.readline()=="ready\n"
                        assert owner("list")["stopped"] and selected(3)["stopped"]
                        assert selected(2)["pilotMode"]=="hidden"
                        restarted.stdin.write("u")
                        restarted.stdin.flush()
                        assert restarted.stdout.readline()=="applied\n"
                        locked=selected(2)
                        assert locked["pilotMode"]=="hidden" and not locked["reader"][1]["visible"]
                        assert locked["reader"][0]["visible"] and locked["reader"][2]["visible"]
                        assert not selected(2,"offline restore "+locked["reader"][0]["alias"])["accepted"]
                        restored=selected(2,"offline restore "+locked["policyId"])
                        assert restored["accepted"] and restored["pilotMode"]=="readonly" and restored["stopped"]
                    return
                direct = case.startswith("direct")
                def change(mode):
                    before=owner("list")
                    cmd="offline policy "+mode+" "+before["policyId"]
                    after=owner(cmd)
                    assert after["accepted"] and after["pilotMode"]==mode
                    assert before["policyId"]!=after["policyId"] and not after["items"]
                    assert not owner("offline policy confirmed "+before["policyId"])["accepted"]
                if case.startswith("auto_"):
                    rule,trigger,check={"auto_ack":("ack","A","Y"),"auto_status":("status","S","Z")}.get(case,("like","L","X"))
                    initial=owner("list")
                    for invalid in ("like 0","like 1","like 777000","like 042","like 42 extra","anything 42"):
                        assert not owner("offline policy "+invalid+" "+initial["policyId"])["accepted"]
                    event("V" if case=="auto_expire" else "T")
                    if len(sys.argv)==3:
                        subprocess.run(["open","-n","-W",sys.argv[2],"--args","--verify","--verify-rule",
                                        "--attach-pilot",path,key],check=True,timeout=30)
                    else:
                        assert owner("offline policy "+rule+" 42 "+initial["policyId"])["accepted"]
                    live=owner("list")
                    assert live["pilotMode"]=="automatic" and live["automaticRule"]==rule
                    manual(approved="disabled")
                    assert live["automaticSender"]=="42" and 0<live["automaticRemaining"]<=900
                    assert call(agent,"propose_action",**draft)["result"]["isError"]
                    assert call(agent,"propose_action",**(draft|dict(operation="react",target="17",text="👍")))["result"]["isError"]
                    event("U")
                    if case=="auto_expire":
                        assert owner("list")["pilotMode"]=="readonly"
                        return
                    if case=="auto_restart":
                        server.kill()
                        server.wait()
                        with child(*args) as restarted:
                            assert restarted.stdout.readline()=="ready\n"
                            assert owner("list")["pilotMode"]=="readonly"
                        return
                    if case=="auto_disconnect":
                        event("d")
                        event("u")
                        assert owner("list")["pilotMode"]=="readonly"
                        return
                    if case=="auto_like":
                        for bad in "AWOGH":
                            event(bad)
                            event("X","ignored")
                            assert "automaticState" not in owner("list")
                    event(trigger)
                    active=owner("list")
                    assert active.get("automaticSource")=="27" and active["automaticState"]=="checking", active
                    if case=="auto_delete":
                        event("D")
                        assert owner("list")["automaticState"]=="cancelled"
                    if case=="auto_disable":
                        change("readonly")
                    if case in ("auto_stop","auto_revoke"):
                        stopped=owner("offline stop" if case=="auto_stop" else "revoke all")
                        assert stopped["accepted"] and stopped["stopped"] and stopped["pilotMode"]==("hidden" if case=="auto_revoke" else "readonly")
                        assert not owner("offline policy like 42 "+stopped["policyId"])["accepted"]
                        event(check)
                        event("y","ignored")
                        return
                    event("B" if case=="auto_sender" else check)
                    if case in ("auto_delete","auto_disable","auto_sender"):
                        event("y","ignored")
                        if case=="auto_sender":
                            assert owner("list")["automaticState"]=="failed"
                        return
                    assert owner("list")["automaticState"]=="pending"
                    event("y")
                    assert owner("list")["automaticState"]=="sent"
                    if case=="auto_like":
                        event("N")
                        event("X","ignored")
                        assert owner("list")["automaticSource"]=="27"
                    event(trigger)
                    event(check,"ignored")
                    event("y","ignored")
                    return
                if case=="partial_upload":
                    meta=dict(chat="approved",name="sample.bin",size=2,sha256=hashlib.sha256(b"ab").hexdigest())
                    def begin():
                        first=call(agent,"stage_file",**meta,offset=0,hex="61")["result"]["structuredContent"]
                        assert first["offset"]==1 and not first["complete"]
                        return dict(**meta,offset=1,file=first["file"],hex="62")
                    part=begin()
                    with child("build/release/tgairlock",path) as other:
                        send(other,"initialize",dict(protocolVersion="2025-11-25",clientInfo={},capabilities={}))
                        send(other,"notifications/initialized",{},None)
                        assert call(other,"stage_file",**part)["result"]["isError"]
                    change("readonly")
                    change("confirmed")
                    assert call(agent,"stage_file",**part)["result"]["isError"]
                    part=begin()
                    event("d")
                    event("u")
                    assert call(agent,"stage_file",**part)["result"]["isError"]
                    assert call(agent,"stage_file",**begin())["result"]["structuredContent"]["complete"]
                    assert not owner("list")["items"]
                    return
                if case=="policy":
                    initial=owner("list")
                    assert initial["pilotMode"]=="confirmed"
                    for cmd in ("offline policy automatic ","pilot policy directed "):
                        assert not owner(cmd+initial["policyId"])["accepted"]
                    assert "error" in call(agent,"propose_action",**draft,mode="directed")
                    call(agent,"propose_action",**draft)
                    old=owner("list")["items"][0]["id"]
                    assert owner("offline instruct "+old)["accepted"]
                    change("readonly")
                    assert not owner("offline confirm "+old)["accepted"]
                    assert call(agent,"get_action",**ref)["result"]["isError"]
                    assert call(agent,"get_messages",chat="approved")["result"]["structuredContent"]["messages"]
                    for op in (dict(), dict(operation="reply",target="17"),dict(operation="react",text="👍",target="17")):
                        assert call(agent,"propose_action",**(draft|op|dict(action_id="502")))["result"]["isError"]
                    assert call(agent,"stage_file",chat="approved",name="a.bin",size=1,offset=0,
                                sha256=hashlib.sha256(b"a").hexdigest(),hex="61")["result"]["isError"]
                    change("confirmed")
                    assert not owner("offline confirm "+old)["accepted"]
                    assert call(agent,"propose_action",**draft)["result"]["isError"]
                    draft["action_id"]="502"
                    call(agent,"propose_action",**draft)
                    new=owner("list")["items"][0]["id"]
                    assert owner("offline instruct "+new)["accepted"]
                    assert owner("offline confirm "+new)["accepted"]
                    change("readonly")
                    event("k")
                    event("y","ignored")
                    server.kill()
                    server.wait()
                    with child(*args) as restarted:
                        assert restarted.stdout.readline()=="ready\n"
                        assert owner("list")["pilotMode"]=="readonly"
                    return
                if direct and len(sys.argv)==3:
                    subprocess.run(["open","-n","-W",sys.argv[2],"--args","--verify","--verify-directed",
                                    "--attach-pilot",path,key],check=True,timeout=30)
                    assert owner("list")["pilotMode"]=="directed"
                elif direct:
                    change("directed")
                for bad in (dict(operation="react"),dict(media="photo"),dict(target="17"),dict(confirm=True)):
                    assert "error" in call(agent,"propose_action",**(draft|bad))
                assert call(agent,"propose_action",**(draft|dict(chat="self")))["result"]["isError"]
                for invalid in (dict(operation="reply"),dict(operation="reply",target="0"),
                                dict(format=""),dict(format="bold:0:50"),dict(format="link:0:2")):
                    assert "error" in call(agent,"propose_action",**(draft|invalid))
                for target in ("18","19"):
                    hidden=draft|dict(operation="reply",target=target)
                    assert call(agent,"propose_action",**hidden)["result"]["isError"]
                react = case in ("reaction","premium","paid_reaction","no_right","reaction_edit")
                thumbs = draft|dict(operation="react",target="17",text="👍")
                # Any emoji may be proposed (the pre-send check needs it among the
                # chat's free reactions); text that is not an emoji may not.
                for invalid in (dict(text="ok"), dict(text="👍 ok"), dict(format="bold:0:1"),dict(target="0")):
                    assert "error" in call(agent,"propose_action",**(thumbs|invalid))
                assert call(agent,"propose_action",**(thumbs|dict(target="18")))["result"]["isError"]
                if react:
                    draft=thumbs
                if case=="reaction":
                    result=subprocess.run(["build/release/tg","--socket",path,"react","approved","501","17"],
                                          text=True,capture_output=True,timeout=5,check=True)
                    assert json.loads(result.stdout)["state"]=="instruction"
                reply = case in ("direct_reply","direct_edit","reply","edit","delete","mismatch","edit_before_confirm")
                if case=="reply":
                    result=subprocess.run(["build/release/tg","--socket",path,"propose","approved","501",
                                           "--reply-to","17","--format","bold:0:2"],
                                          input="QA sample",text=True,capture_output=True,timeout=5,check=True)
                    assert json.loads(result.stdout)["state"]=="instruction"
                if reply:
                    draft.update(operation="reply",target="17",format="bold:0:2")
                media = case in ("direct_photo","photo","document","deny_photo","deny_document","media_acl","media_close","media_cancel","media_timeout","media_crash","media_policy","media_disconnect")
                photo = case.endswith("photo")
                if media:
                    raw = (base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=")
                           if photo else bytes(range(256))*1025)
                    source = Path(root)/("sample.png" if photo else "sample.bin")
                    staging = Path(path+".offline.sqlite.uploads")
                    source.write_bytes(raw)
                    if case in ("photo","document"):
                        result=subprocess.run(["build/release/tg","--socket",path,"propose","approved","501",
                                               "--photo" if photo else "--file",str(source)],
                                              input="QA sample",text=True,capture_output=True,timeout=8,check=True)
                        assert json.loads(result.stdout)["state"]=="instruction"
                    def stage(data):
                        extra={}
                        for offset in range(0,len(data),262144):
                            part=call(agent,"stage_file",chat="approved",name=source.name,size=len(data),
                                      sha256=hashlib.sha256(data).hexdigest(),offset=offset,
                                      hex=data[offset:offset+262144].hex(),**extra)["result"]["structuredContent"]
                            extra["file"]=part["file"]
                        assert part["complete"]
                        return part["file"]
                    draft.update(file=stage(raw),media="photo" if photo else "document")
                    source.write_bytes(b"replacement")
                    if case in ("media_disconnect","media_policy"):
                        if case=="media_policy":
                            change("readonly")
                            change("confirmed")
                        else:
                            event("d")
                            event("u")
                        assert call(agent,"propose_action",**draft)["result"]["isError"]
                        assert not owner("list")["items"]
                        return
                assert call(agent,"propose_action",**draft)["result"]["structuredContent"]["simulated"]
                assert status()=="instruction"
                snap=owner("list")
                assert snap["pilot"]=="offline" and snap["account"]=="1"
                assert snap["reader"][0]["topic"]=="4" and snap["reader"][0]["peer"]=="-3"
                row=snap["items"][0]
                assert row["text"]==draft["text"]
                if react:
                    assert row["operation"]=="react" and row["replyContext"]=="original" and row["target"]=="17"
                    swapped=draft|dict(operation="reply")
                    assert call(agent,"propose_action",**swapped)["result"]["structuredContent"]["state"]=="conflict"
                if reply:
                    assert row["operation"]=="reply" and row["target"]=="17"
                    assert row["replyContext"]=="original" and row["format"]=="bold:0:2"
                    altered=draft|dict(format="italic:0:2")
                    assert call(agent,"propose_action",**altered)["result"]["structuredContent"]["state"]=="conflict"
                digest=row["id"]
                run("list","--attach-reader",path,key,ok=False)
                run("list","--attach-pilot",path,key+".wrong",ok=False)
                assert not owner("pilot instruct "+digest)["accepted"]
                assert not owner("offline confirm "+digest)["accepted"]
                suffix="file" if media else ""
                if media:
                    assert row["media"]==draft["media"] and row["fileName"]==source.name
                    assert row["digest"]==hashlib.sha256(raw).hexdigest() and row["byteCount"]==len(raw)
                    for offset in (0,len(raw)-1):
                        assert owner(f"preview {digest} {offset}")["preview"]["hex"]==raw[offset:offset+4096].hex()
                    assert not owner(f"preview {digest} {len(raw)}")["accepted"]
                    assert not owner("offline instruct "+digest)["accepted"]
                    if photo:
                        assert call(agent,"propose_action",**(draft|dict(media="document")))["result"]["structuredContent"]["state"]=="conflict"
                    elif case=="document":
                        assert call(agent,"propose_action",**(draft|dict(file=stage(raw+b"x"))))["result"]["structuredContent"]["state"]=="conflict"
                        draft["file"]=stage(raw)
                if direct:
                    assert not owner("offline instruct"+suffix+" "+digest)["accepted"]
                    if media:
                        assert not owner("offline submit "+digest)["accepted"]
                else:
                    assert not owner("offline submit"+suffix+" "+digest)["accepted"]
                if len(sys.argv)==3:
                    capture=["--verify-window"] if case=="document" else []
                    subprocess.run(["open","-n","-W",sys.argv[2],"--args","--verify",*capture,"--attach-pilot",path,key],
                                   check=True,timeout=30)
                    if capture:
                        for height in (600,940):
                            png=Path(sys.argv[2]).parent/f"pilot-{height}.png"
                            assert png.read_bytes().startswith(b"\x89PNG")
                elif direct:
                    assert owner("offline submit"+suffix+" "+digest)["accepted"]
                    assert not owner("offline submit"+suffix+" "+digest)["accepted"]
                else:
                    assert owner("offline instruct"+suffix+" "+digest)["accepted"]
                    assert status()=="confirmation"
                    if case=="edit_before_confirm":
                        event("e")
                        assert not owner("offline confirm "+digest)["accepted"]
                        assert status()=="cancelled"
                        event("y","ignored")
                        return
                    if case=="reject":
                        assert owner("offline reject "+digest)["accepted"]
                        assert status()=="cancelled"
                        return
                    if media:
                        assert not owner("offline confirm "+digest)["accepted"]
                    assert owner("offline confirm"+suffix+" "+digest)["accepted"]
                assert status()=="checking"
                if media:
                    assert not owner(f"preview {digest} 0")["accepted"]
                assert not owner("offline confirm "+digest)["accepted"]
                if case=="closing":
                    event("<")
                    manual()
                    for name,params in (("get_messages",dict(chat="approved")),
                                        ("get_action",ref),("propose_action",draft)):
                        assert call(agent,name,**params)["result"]["isError"]
                    event("k")
                    event("y","ignored")
                    event(">")
                    assert owner("list")["history"][0]["state"]=="failed"
                    return
                if case=="stop":
                    assert owner("offline stop")["stopped"]
                    # The owner can lift a stop; then stop again for the checks below.
                    resumed=owner("offline resume")
                    assert resumed["accepted"] and not resumed["stopped"]
                    assert owner("offline stop")["stopped"]
                elif case=="revoke":
                    assert owner("revoke all")["accepted"]
                elif case in ("cancel","media_cancel"):
                    call(agent,"cancel_action",**ref)
                elif case=="disconnect":
                    event("d")
                    event("u")
                elif case in ("edit","delete","reaction_edit","direct_edit"):
                    event("z" if case=="delete" else "e")
                    history=call(agent,"get_messages",chat="approved")["result"]["structuredContent"]["messages"]
                    assert history==([dict(id="17",text="Edited")] if case!="delete" else [])
                    assert status()=="cancelled"
                if case=="media_acl":
                    # Simulate permission drift after approval but before staging.
                    subprocess.run(["/bin/chmod","+a","everyone deny writeextattr",staging],check=True)
                event({"deny_photo":"j","deny_document":"q","paid":"p","mismatch":"m","premium":"b","paid_reaction":"c","no_right":"f"}.get(
                    case,"i" if photo else "o" if media else "a" if react else "r" if reply else "k"))
                if case=="media_acl":
                    subprocess.run(["/bin/chmod","-N",staging],check=True)
                    assert status()=="failed",status()
                if case in ("success","reply","reaction","photo","document","media_timeout","media_crash","media_close","direct_reply","direct_photo"):
                    if media:
                        files=list(staging.glob("stage-*/*"))
                        assert len(files)==1 and files[0].read_bytes()==raw and files[0].name==source.name
                        assert files[0].stat().st_mode & 0o777 == 0o400
                        if case=="media_close":
                            event("<")
                            manual()
                            assert files[0].exists()
                            event(">")
                            assert not list(staging.iterdir())
                            assert owner("list")["history"][0]["state"]=="unknown"
                            return
                        if case in ("media_timeout","media_crash"):
                            if case=="media_timeout":
                                event("!")
                                start=time.monotonic()
                                server.terminate()
                                time.sleep(0.2)
                                manual()
                                assert call(agent,"get_action",**ref)["result"]["isError"]
                                assert call(agent,"get_messages",chat="approved")["result"]["isError"]
                                assert files[0].exists()
                                # A second request must not restart the clock.
                                time.sleep(4)
                                server.terminate()
                                try:
                                    assert server.wait(timeout=9)==1
                                except subprocess.TimeoutExpired:
                                    raise AssertionError("stalled worker missed shutdown deadline") from None
                                elapsed=time.monotonic()-start
                                print(f"Stalled pilot exited after {elapsed:.2f} seconds", flush=True)
                                assert 9.9 <= elapsed < 13.5
                            else:
                                server.kill()
                                server.wait()
                            assert files[0].exists()
                            with child(*args) as restarted:
                                assert restarted.stdout.readline()=="ready\n"
                                assert owner("list")["history"][0]["state"]=="unknown"
                                assert not list(staging.iterdir())
                            return
                    assert status()=="pending"
                    event("y")
                    assert status()=="sent"
                    # The ledger records delivered agent messages (not reactions).
                    sent=call(agent,"list_sent")["result"]["structuredContent"]["sent"]
                    if react:
                        assert sent==[]
                    else:
                        assert len(sent)==1 and sent[0]["message_id"]=="801" and sent[0]["action_id"]=="501"
                        assert sent[0]["approved_by"]=="you" and sent[0]["chat"]=="approved"
                        assert call(agent,"list_sent",chat="other")["result"]["structuredContent"]["sent"]==[]
                    if media:
                        assert not list(staging.iterdir())
                    event("y","ignored")
                    assert call(agent,"propose_action",**draft)["result"]["structuredContent"]["receipt"]==("17" if react else "801")
                else:
                    event("y","ignored")
                    if media:
                        assert not list(staging.iterdir())
                    if case=="revoke":
                        assert call(agent,"get_action",**ref)["result"]["isError"]
                    else:
                        assert status()==("failed" if case in ("deny_photo","deny_document","media_acl","paid","disconnect","mismatch","premium","paid_reaction","no_right") else "cancelled")
        if case in ("success","cancel","paid"):
            with child(*args) as restarted:
                assert restarted.stdout.readline()=="ready\n"
                changes=owner("list")["history"]
                assert all(set(c)=={"id","time","action","state","receipt"} and c["time"]>0 and
                           c["action"]=="501" and c["receipt"]==("801" if c["state"]=="sent" else "0")
                           for c in changes)
                if case=="success":
                    assert [c["state"] for c in changes]==["sent","pending","dispatching","checking","dispatching","confirmation","instruction"],changes
                else:
                    assert changes[0]["state"]==("failed" if case=="paid" else "cancelled")
        if case=="stop":
            with child(*args) as restarted:
                assert restarted.stdout.readline()=="ready\n"
                assert owner("list")["stopped"]


for outcome in (("multi","success","reply","reaction","photo","document","direct_reply","direct_photo","auto_like") if len(sys.argv)==3 else ("closing","partial_upload","pressure","multi","auto_like","auto_ack","auto_status","auto_sender","auto_delete","auto_disable","auto_expire","auto_disconnect","auto_restart","auto_stop","auto_revoke","policy","direct_reply","direct_photo","direct_edit","photo","document","deny_photo","deny_document","media_acl","media_close","media_cancel","media_policy","media_disconnect","media_timeout","media_crash","success","reply","reaction","premium","paid_reaction","no_right","reaction_edit","edit","delete","mismatch","edit_before_confirm","reject","cancel","stop","revoke","disconnect","paid")):
    exercise(outcome)
if len(sys.argv)==3:
    print("Swift app verified destination selection, one- and two-step offline decisions and MCP received the simulated receipt")
else:
    print("Pilot cross-topic and cross-chat isolation, signed automatic reactions, replies, status, expiry, sender and topic isolation, permission changes, restart, directed sends, multipart documents, photos, crash cleanup, media permissions, text, formatted replies, free reaction, paid and Premium denial, target isolation, edit and deletion races, mode separation, rejection, cancellation, durable stop, revocation, disconnect and cost denial passed offline")
