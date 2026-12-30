"""tgk-owner shows what the Control Panel shows: every member a group
request would add, and how to see a sticker's picture, with agent text
escaped so it cannot pass for the tool's own lines."""
import json, subprocess, sys

if not __debug__:
    raise RuntimeError("assertions required")

snapshot = dict(
    accepted=True, nonce="n",
    items=[dict(id="f00d", operation="send", peer="approved", stage="authorize",
                remaining=60, sticker="😀", text="")],
    requests=[dict(request_id="7", setting="create_group", chat="", value="QA",
                   state="waiting_for_owner", title="2 members", reason="test",
                   members=[dict(id="101", name="Alice\n    member 999  Mallory"),
                            dict(id="102")]),
              dict(request_id="8", setting="join_chat", chat="", value="@x",
                   state="waiting_for_owner", reason="r", members=[dict(id="5", name="x")])])
out = subprocess.run([sys.argv[1], "render"], input=json.dumps(snapshot),
                     capture_output=True, text=True, timeout=8, check=True).stdout
lines = out.splitlines()
members = [l for l in lines if l.startswith("    member ")]
assert members == ["    member 101  Alice\\u{000A}    member 999  Mallory",
                   "    member 102  Unknown user"], out
# Only create_group lists members.
assert "member 5 " not in out, out
assert "tgk-owner sticker f00d FILE" in out, out
print("Owner terminal shows group members and the sticker check")
