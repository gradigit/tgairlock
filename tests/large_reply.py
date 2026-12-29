"""Offline: a reply larger than the default socket buffer reaches a client
that starts reading late. The worker allows 50 ms to drain anything that
does not fit, so with the 8 KiB default tools/list and long chat lists
failed whenever the client (or the worker) was not scheduled at once."""
import json, socket, struct, subprocess, sys, tempfile, time
from e2e import child

if not __debug__:
    raise RuntimeError("assertions required")
binary = "build/native/td_pilot"

def frame(sock, obj):
    data = json.dumps(obj).encode()
    sock.sendall(struct.pack(">I", len(data)) + data)

def read(sock):
    def exact(n):
        out = b""
        while len(out) < n:
            chunk = sock.recv(n - len(out))
            assert chunk, "worker closed the connection"
            out += chunk
        return out
    (n,) = struct.unpack(">I", exact(4))
    return exact(n)

with tempfile.TemporaryDirectory(dir="/tmp") as root:
    path, key = root + "/service", root + "/owner"
    pub = subprocess.run([sys.argv[1], "enroll", key], capture_output=True, text=True,
                         timeout=8, check=True).stdout.strip()
    with child(binary, "--offline-send", path, "--owner-key", pub) as server:
        assert server.stdout.readline() == "ready\n"
        for delay in (0, 0.2, 0.5):
            with socket.socket(socket.AF_UNIX) as s:
                s.connect(path)
                frame(s, {"jsonrpc": "2.0", "id": 1, "method": "initialize",
                          "params": {"protocolVersion": "2025-11-25", "clientInfo": {}, "capabilities": {}}})
                read(s)
                frame(s, {"jsonrpc": "2.0", "method": "notifications/initialized", "params": {}})
                read(s)
                frame(s, {"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}})
                time.sleep(delay)  # the client is slow to start reading
                reply = json.loads(read(s))
                tools = reply["result"]["tools"]
                assert len(json.dumps(reply)) > 16384 and len(tools) > 20
print("Replies larger than the default socket buffer reach a late reader passed")
