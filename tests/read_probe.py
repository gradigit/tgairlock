"""Shared stdio read probe. Keep request construction and checks outside timing."""
import json
import time

def reads(client, chat):
    suffix = json.dumps(dict(method="tools/call", params=dict(
        name="get_messages", arguments=dict(chat=chat))), separators=(",", ":"))[1:]
    sequence = 1  # initialize used ID 1
    def read():
        nonlocal sequence
        sequence += 1
        prefix = '{"jsonrpc":"2.0","id":' + str(sequence) + ','
        request = prefix + suffix + '\n'
        start = time.perf_counter_ns()
        client.stdin.write(request)
        client.stdin.flush()
        reply = client.stdout.readline()
        elapsed = time.perf_counter_ns() - start
        if not reply.startswith(prefix):
            raise RuntimeError("Unexpected MCP response ID or framing")
        # Compare the complete remaining payload against verified reference data.
        return reply[len(prefix):], elapsed / 1000, len(prefix)
    return read

def meets_budget(stats):
    median, _, p99, _ = stats
    return median <= 50 and p99 <= 250
