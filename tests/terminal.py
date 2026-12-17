import json
import subprocess
import sys
import tempfile
from e2e import child, send, call

with tempfile.TemporaryDirectory(dir="/tmp") as folder:
    sock = folder + "/qa.sock"
    assert subprocess.run([sys.argv[3], "--simulation", sock], stdin=subprocess.DEVNULL).returncode == 2
    with child(sys.argv[1], "--simulation", sock) as owner:
        def line():
            value = owner.stdout.readline()
            assert value and "\x1b" not in value
            return value
        def write(command):
            owner.stdin.write(command + "\n")
            owner.stdin.flush()
        def decide(command, answer="yes"):
            write(command)
            assert line().strip() == "Type yes to sign " + command
            write(answer)
            return json.loads(line())
        assert line().startswith("Simulation")
        assert json.loads(line())["items"] == []
        with child(sys.argv[2], sock) as agent:
            send(agent,"initialize",{"protocolVersion":"2025-11-25","clientInfo":{},"capabilities":{}})
            send(agent,"notifications/initialized",{},None)
            args = dict(chat="c1",action_id="31")
            assert "error" in call(agent,"propose_action",**args,text="test",operation="send",format="bold:0:5")
            call(agent,"propose_action",**args,text="test",operation="send",format="italic:0:4")
            write("list")
            row = json.loads(line())["items"][0]
            assert row["operation"] == "send" and row["topic"] == 4
            assert row["format"] == "italic:0:4"
            key = row["id"]
            assert decide("instruct "+key,"no")["items"][0]["stage"] == "instruct"
            assert decide("instruct "+key)["items"][0]["stage"] == "confirm"
            write("instruct "+key)
            assert "Invalid" in line()
            assert json.loads(line())["items"][0]["stage"] == "confirm"
            assert decide("confirm "+key)["items"] == []
            assert call(agent,"get_action",**args)["result"]["structuredContent"]["state"] == "sent"
            assert decide("policy c1 1 10000")["accepted"]
            assert decide("stop")["stopped"]
        write("quit")
        assert owner.wait(timeout=5) == 0
