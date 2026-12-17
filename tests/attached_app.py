"""Launch the Swift fixture against a separate daemon and keep one MCP session alive."""
import hashlib
import subprocess
import sys
import tempfile
from e2e import child, send, call

if not __debug__:
    raise RuntimeError("assertions required")

app, enroll = sys.argv[1:]
with tempfile.TemporaryDirectory(dir="/tmp") as directory:
    path = directory + "/service.sock"
    key = directory + "/test.key"
    public = subprocess.check_output([enroll, key], text=True, timeout=5).strip()
    with child("build/release/tgairlockd", "--persistent-simulation", path, public) as daemon:
        assert daemon.stdout.readline() == "ready\n"
        with child("build/release/tgairlock", path) as client:
            send(client, "initialize", dict(protocolVersion="2025-11-25", clientInfo={}, capabilities={}))
            send(client, "notifications/initialized", {}, None)
            def tool(name, /, **args):
                return call(client, name, **args)["result"]["structuredContent"]
            data = b"sample QA"
            attachment = tool("stage_file", chat="c1", name="qa.txt", size=len(data),
                              offset=0, sha256=hashlib.sha256(data).hexdigest(), hex=data.hex())
            ref = dict(chat="c1", action_id="73")
            assert tool("propose_action", **ref, file=attachment["file"], operation="send",
                        text="Review QA\u202etxt.exe")["state"] == "instruction"
            subprocess.run(["open", "-n", "-W", app, "--args", "--verify",
                            "--attach-simulation", path, key], check=True, timeout=30)
            assert daemon.poll() is None
            assert tool("get_action", **ref)["state"] == "cancelled"
            assert tool("get_messages", chat="c1")["messages"][0]["id"] == "17"
            print("Attached Swift app verified escaped caption review, signed rejection, exit and continued MCP reads")
