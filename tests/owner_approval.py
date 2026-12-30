"""tgk-owner approves an agent request only as the owner was shown it: if
the request changed since (for example a new request with the same ID
after a worker restart), nothing is signed. Uses a fake worker that speaks
the owner socket's framing and records what the tool sends."""
import json, os, socket, struct, subprocess, sys, tempfile, threading

if not __debug__:
    raise RuntimeError("assertions required")
tool = sys.argv[1]
SHOWN, CURRENT = "a" * 64, "b" * 64

def frame(conn):
    head = b""
    while len(head) < 4:
        chunk = conn.recv(4 - len(head))
        if not chunk:
            return None
        head += chunk
    n, body = struct.unpack("!I", head)[0], b""
    while len(body) < n:
        chunk = conn.recv(n - len(body))
        if not chunk:
            return None
        body += chunk
    return body.decode()

def put(conn, text):
    data = text.encode()
    conn.sendall(struct.pack("!I", len(data)) + data)

with tempfile.TemporaryDirectory(dir="/tmp") as root:
    key = root + "/owner"
    subprocess.run([tool, "enroll", key], check=True, capture_output=True, timeout=30)
    path = root + "/service"
    server = socket.socket(socket.AF_UNIX)
    server.bind(path + ".owner")
    server.listen(4)
    received = []
    listing = dict(accepted=True, pilot="live", reader=[], items=[], requests=[dict(
        request_id="1", setting="create_group", chat="", value="QA", state="waiting_for_owner",
        digest=CURRENT, title="2 members", reason="r",
        members=[dict(id="101", name="A"), dict(id="666", name="M")])])

    def serve():
        while True:
            try:
                conn, _ = server.accept()
            except OSError:
                return
            with conn:
                put(conn, "%064x" % 0)
                if frame(conn) is None:  # the signed "open"
                    continue
                n = 0
                while (got := frame(conn)) is not None:
                    received.append(got)
                    n += 1
                    reply = dict(listing) if got == "list" else dict(accepted=True)
                    reply["nonce"] = "%064x" % n
                    put(conn, json.dumps(reply))
    threading.Thread(target=serve, daemon=True).start()

    def approve(digest):
        return subprocess.run([tool, f"approve-request 1 {digest}", "--attach-pilot", path, key],
                              capture_output=True, text=True, timeout=30)
    # Shown with other members than it now has: refused, nothing signed.
    stale = approve(SHOWN)
    assert stale.returncode != 0 and "changed since it was shown" in stale.stderr, (stale.stdout, stale.stderr)
    assert not any("request approve" in r for r in received), received
    # As shown: the approval names exactly that digest.
    ok = approve(CURRENT)
    assert ok.returncode == 0, (ok.stdout, ok.stderr)
    signed = [r for r in received if "request approve" in r]
    assert len(signed) == 1 and signed[0].endswith(":request approve 1 " + CURRENT), signed
    server.close()
print("Owner terminal approves agent requests only as shown")
