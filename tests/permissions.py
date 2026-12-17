"""Owner policy changes over persistent MCP sessions and process restart."""
import json,sys,tempfile
from contextlib import contextmanager
from e2e import child,send,call

@contextmanager
def session(path):
    with child(sys.argv[1],"--owner-simulation",path) as daemon:
        assert daemon.stdout.readline()=="ready\n"
        def owner(command):
            daemon.stdin.write(command+"\n")
            daemon.stdin.flush()
            return json.loads(daemon.stdout.readline())
        with child(sys.argv[2],path) as client:
            send(client,"initialize",{"protocolVersion":"2025-11-25","clientInfo":{},"capabilities":{}})
            send(client,"notifications/initialized",{},None)
            yield client,owner
        daemon.stdin.close()
        assert daemon.wait(timeout=3)==0

def main():
    with tempfile.TemporaryDirectory(dir="/tmp") as root:
        path=root+"/permissions.sock"
        with session(path) as (p,owner):
            assert [r["id"] for r in owner("list")["policies"]]==["c1","c2"]
            assert "error" in call(p,"policy",chat="c2")
            assert owner("policy self 1 10000")["accepted"] is False
            assert not owner("policy c2 1 14444")["accepted"]
            args=dict(chat="c1",action_id="44",text="test",operation="send")
            call(p,"propose_action",**args)
            key=owner("list")["items"][0]["id"]
            assert owner("instruct "+key)["accepted"]
            assert owner("policy c1 1 00000")["accepted"]
            assert not owner("confirm "+key)["accepted"]
            assert not owner("policy c1 1 10000")["accepted"]
            assert call(p,"list_chats")["result"]["structuredContent"]["chats"]==[]
            assert call(p,"get_messages",chat="c1")["result"]["isError"]
            assert owner("policy c2 1 10000")["accepted"]
            assert call(p,"list_chats")["result"]["structuredContent"]["chats"]==[{"chat":"c2","title":"Support"}]
            args["chat"]="c2"
            assert call(p,"propose_action",**args)["result"]["isError"]
        with session(path) as (p,owner):
            assert call(p,"list_chats")["result"]["structuredContent"]["chats"]==[{"chat":"c2","title":"Support"}]
            assert not owner("policy c2 1 33303")["accepted"]
            assert owner("policy c2 2 32302")["accepted"]
            assert call(p,"propose_action",**args)["result"]["structuredContent"]["state"]=="instruction"
            row=owner("list")["items"][0]
            assert row["peer"]=="9"
            assert owner("instruct "+row["id"])["items"][0]["stage"]=="confirm"
            assert owner("policy c2 3 00000")["accepted"]
            assert not owner("confirm "+row["id"])["accepted"]
    with tempfile.TemporaryDirectory(dir="/tmp") as root:
        with session(root+"/react.sock") as (p,owner):
            def react(**override):
                args=dict(chat="c1",action_id="51",operation="react",text="👍",target="17")
                args.update(override)
                return call(p,"propose_action",**args)
            assert react()["result"]["isError"]
            assert not owner("policy c1 1 20030")["accepted"]
            assert owner("policy c1 1 20020")["accepted"]
            for invalid in (dict(text="⭐"),dict(format="bold:0:1"),dict(file="x"),dict(target="99")):
                result=react(**invalid)
                assert "error" in result or result["result"].get("isError")
            assert not owner("list")["items"]
            assert react()["result"]["structuredContent"]["state"]=="instruction"
            row=owner("list")["items"][0]
            assert row["operation"]=="react" and row["target"]=="17" and row["replyContext"]=="테스트 update"
            assert not owner("confirm "+row["id"])["accepted"]
            assert owner("instruct "+row["id"])["items"][0]["stage"]=="confirm"
            assert owner("confirm "+row["id"])["accepted"]
            assert react()["result"]["structuredContent"]["state"]=="sent"
            assert not owner("confirm "+row["id"])["accepted"]
            assert owner("policy c1 2 40040")["accepted"]
            assert react(action_id="52")["result"]["isError"]
    with tempfile.TemporaryDirectory(dir="/tmp") as root:
        path=root+"/edits.sock"
        with session(path) as (_,owner):
            assert owner("policy c1 1 20020")["accepted"]
        with child(sys.argv[1],"--fixture-replay",path) as server:
            assert server.stdout.readline()=="ready\n"
            with child(sys.argv[2],path) as p:
                send(p,"initialize",{"protocolVersion":"2025-11-25","clientInfo":{},"capabilities":{}})
                send(p,"notifications/initialized",{},None)
                for action,change in (("53","e"),("54","d")):
                    ref=dict(chat="c1",action_id=action)
                    proposal=call(p,"propose_action",**ref,operation="react",text="👍",target="17")
                    assert proposal["result"]["structuredContent"]["state"]=="instruction"
                    server.stdin.write(change)
                    server.stdin.flush()
                    assert server.stdout.readline()=="applied\n"
                    assert call(p,"get_action",**ref)["result"]["structuredContent"]["state"]=="cancelled"
    for trigger in "tuv":
        with tempfile.TemporaryDirectory(dir="/tmp") as root:
            path=root+"/automation.sock"
            with session(path) as (p,owner):
                assert not owner("policy c1 1 44444")["accepted"]
                assert owner("policy c1 1 44440")["accepted"]
                args=dict(chat="c1",action_id="37",text="Available.",operation="send")
                assert call(p,"propose_action",**args)["result"]["isError"]
                assert "error" in call(p,"propose_action",**args,incoming=True)
            with child(sys.argv[1],"--fixture-replay",path) as daemon:
                assert daemon.stdout.readline()=="ready\n"
                daemon.stdin.write(trigger*2)
                daemon.stdin.flush()
                assert daemon.stdout.readline()=="sent\n"
                assert daemon.stdout.readline()=="denied\n"
    print("Owner-only scoped settings, stale revisions, revocation and restart passed")

if not __debug__: raise RuntimeError()
main()
