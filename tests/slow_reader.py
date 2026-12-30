"""Exercise the delivery barrier with a stalled synthetic client."""
import errno
import json
import select
import socket
import struct
import sys
import tempfile
import time
from e2e import call, child, send

if not __debug__:
    raise RuntimeError("assertions required")


def request(method, params, key=1):
    message = dict(jsonrpc="2.0", method=method, params=params)
    if key is not None:
        message["id"] = key
    body = json.dumps(message, separators=(",", ":")).encode()
    return struct.pack("!I", len(body)) + body


def exercise():
    with tempfile.TemporaryDirectory(dir="/tmp") as root:
        path = root + "/service"
        native = "--native" in sys.argv
        mode = "--offline-replay" if native else "--fixture-replay"
        chat = "approved" if native else "c1"
        hello = dict(protocolVersion="2025-11-25", clientInfo={}, capabilities={})
        with child(sys.argv[1], mode, path) as server:
            assert server.stdout.readline() == "ready\n"

            def update(op):
                server.stdin.write(op)
                server.stdin.flush()
                assert select.select([server.stdout], [], [], 5)[0]
                assert server.stdout.readline() == "applied\n"

            if native:
                update("a")
            update("b")
            with child(sys.argv[2], path) as healthy, socket.socket(socket.AF_UNIX) as stalled:
                send(healthy, "initialize", hello)
                send(healthy, "notifications/initialized", {}, None)
                assert len(call(healthy, "get_messages", chat=chat)["result"]["structuredContent"]["messages"]) == 20
                stalled.connect(path)
                batch = request("initialize", hello) + request("notifications/initialized", {}, None)
                batch += request("tools/call", dict(name="get_messages", arguments=dict(chat=chat))) * 512
                flood = time.monotonic()
                # Enqueue one socket buffer without waiting for the worker
                # to drain requests. A blocking sendall can race its eviction.
                stalled.setblocking(False)
                assert stalled.send(batch) >= 4096
                assert select.select([stalled], [], [], 1)[0]
                while len(stalled.recv(65536, socket.MSG_PEEK)) <= 4096:
                    assert time.monotonic() - flood < .25
                    time.sleep(.001)
                time.sleep(.02)
                start = time.monotonic()
                update("r")
                end = time.monotonic()
                elapsed = end - start
                assert call(healthy, "get_messages", chat=chat)["result"]["isError"]
                print(f"Revocation with stalled reader {elapsed*1000:.1f} ms, "
                      f"including saturation {(end-flood)*1000:.1f} ms", flush=True)
                assert end - flood < .5
                # The worker must shed a blocked peer even after access is
                # revoked: keep asking without reading. Replies queue until
                # the per-client send buffer (1 MiB) is full, then the worker
                # gives up on the peer instead of waiting for it.
                stalled.setblocking(True)
                stalled.settimeout(5)
                shed = time.monotonic()
                try:
                    while time.monotonic() - shed < 20:
                        stalled.sendall(request("tools/list", {}, 2) * 64)
                except (BrokenPipeError, ConnectionResetError, TimeoutError):
                    pass
                except OSError as e:
                    # macOS may report a peer the worker already dropped
                    # as "not connected" rather than a reset.
                    if e.errno != errno.ENOTCONN:
                        raise
                closed = False
                try:
                    while stalled.recv(1 << 20):
                        pass
                    closed = True
                except ConnectionResetError:
                    closed = True
                except OSError as e:
                    if e.errno != errno.ENOTCONN:
                        raise
                    closed = True
                assert closed, "the worker never dropped a client that does not read"


exercise()
