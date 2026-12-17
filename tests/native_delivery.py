"""From a real MCP stdio connection through native TDLib objects and back."""
import tempfile
from e2e import child, send, call

if not __debug__:
    raise RuntimeError("assertions required")
for outcome in ("success", "failure", "crash", "stop", "cancel", "expiry", "timeout", "checking_crash"):
    with tempfile.TemporaryDirectory(dir="/tmp") as root:
        path = root+"/ipc"
        daemon = ["build/native/td_daemon_fixture","--fixture-replay",path]
        with child(*daemon) as server:
            assert server.stdout.readline()=="ready\n"
            def control(command, expected="applied"):
                server.stdin.write(command)
                server.stdin.flush()
                assert server.stdout.readline().strip()==expected
            with child("build/release/tgairlock",path) as client:
                send(client,"initialize",{"protocolVersion":"2025-11-25","clientInfo":{},"capabilities":{}})
                send(client,"notifications/initialized",{},None)
                ref=dict(chat="c1",action_id="101")
                def status():
                    return call(client,"get_action",**ref)["result"]["structuredContent"]
                def propose():
                    return call(client,"propose_action",**ref,text="QA sample",operation="send")["result"]["structuredContent"]
                assert propose()["state"]=="instruction"
                control("i")
                assert status()["state"]=="confirmation"
                control("a")
                assert status()["state"]=="checking"
                control("p","ignored")
                if outcome=="checking_crash":
                    server.kill()
                    server.wait(timeout=5)
                    with child(*daemon) as restarted:
                        assert restarted.stdout.readline()=="ready\n"
                        assert propose()["state"]=="expired"
                    continue
                if outcome=="stop":
                    control("s")
                elif outcome=="cancel":
                    call(client,"cancel_action",**ref)
                control({"expiry":"x","timeout":"z"}.get(outcome,"k"))
                if outcome in ("stop","cancel","expiry","timeout"):
                    control("p","ignored")
                    assert status()["state"]=={"expiry":"expired","timeout":"failed"}.get(outcome,"cancelled")
                    continue
                control("p")
                assert status()["state"]=="pending" and "receipt" not in status()
                if outcome=="crash":
                    server.kill()
                    server.wait(timeout=5)
                    with child(*daemon) as restarted:
                        assert restarted.stdout.readline()=="ready\n"
                        assert propose()["state"]=="unknown"
                elif outcome=="success":
                    control("w")
                    assert propose()["state"]=="unknown"
                    control("y")
                    control("y","ignored")
                    assert status()["state"]=="sent" and propose()["receipt"]=="801"
                else:
                    control("f")
                    assert propose()["state"]=="failed" and "receipt" not in status()
print("MCP to native send request, pending, timeout, final receipt, failure and crash recovery passed")
