"""Offline, through the real worker and MCP: edit, delete, forward, sticker,
any reaction and scheduled sends, each approved by a signed owner decision,
checked before sending and settled by the (simulated) Telegram answer."""
import json, subprocess, sys, tempfile, time
from e2e import child, send, call

if not __debug__:
    raise RuntimeError("assertions required")
binary = "build/native/td_pilot"

def run(*args):
    p = subprocess.run([sys.argv[1], *args], capture_output=True, text=True, timeout=8)
    assert p.returncode == 0, p.stderr
    return p.stdout.strip()

with tempfile.TemporaryDirectory(dir="/tmp") as root:
    path, key = root + "/service", root + "/owner"
    pub = run("enroll", key)
    args = [binary, "--offline-send", path, "--owner-key", pub]
    def owner(cmd):
        return json.loads(run(cmd, "--attach-pilot", path, key))
    with child(*args) as server:
        def event(op):
            server.stdin.write(op); server.stdin.flush()
            assert server.stdout.readline().strip() == "applied", op
        assert server.stdout.readline() == "ready\n"
        event("u")
        assert owner("offline policy directed " + owner("list")["policyId"])["accepted"]
        with child("build/release/tgk-mcp", path) as agent:
            send(agent, "initialize", dict(protocolVersion="2025-11-25", clientInfo={}, capabilities={}))
            send(agent, "notifications/initialized", {}, None)
            names = [t["name"] for t in send(agent, "tools/list", {})["result"]["tools"]]
            for tool in ("admin_join_chat", "admin_create_group", "list_sticker_sets",
                         "get_stickers", "search_stickers", "view_sticker"):
                assert tool in names, tool
            status = call(agent, "admin_status")["result"]["structuredContent"]
            assert set(status["permissions"]) == {"chats", "history", "sending", "autonomous", "edit",
                                                  "delete", "forward", "schedule", "join", "groups"}
            # Without a saved chat list (offline) joining and groups are refused.
            for tool, params in (("admin_join_chat", dict(chat="@telegram")),
                                 ("admin_create_group", dict(title="QA"))):
                refused = call(agent, tool, **params)["result"]["structuredContent"]
                assert refused["accepted"] is False and "may not" in refused["reason"], refused
            bad = call(agent, "admin_join_chat", chat="not a link!")["result"]["structuredContent"]
            assert bad["accepted"] is False
            # Stickers come only from the worker's lookups.
            sets = call(agent, "list_sticker_sets")["result"]["structuredContent"]
            assert sets["sets"][0]["title"] == "Fixture stickers"
            found = call(agent, "search_stickers", emoji="😀")["result"]["structuredContent"]["stickers"]
            assert found == [dict(sticker="AgADfixture", emoji="😀", set_id="99", format="webp")], found
            recent = call(agent, "get_stickers")["result"]["structuredContent"]["stickers"]
            assert recent[0]["sticker"] == "AgADfixture"
            def propose(aid, **params):
                return call(agent, "propose_action", chat="approved", action_id=str(aid), **params)["result"]
            unknown = propose(790, operation="send", sticker="CAACremote")["structuredContent"]
            assert unknown["state"] == "refused" and "Unknown sticker" in unknown["reason"]
            # Malformed combinations are rejected outright.
            for params in (dict(operation="delete", target="17", text="x"),
                           dict(operation="forward", target="17"),
                           dict(operation="edit", target="17"),
                           dict(operation="react", target="17", text="ok"),
                           dict(operation="send", text="x", from_chat="approved"),
                           dict(operation="edit", target="17", text="x", schedule_at="2030-01-01T00:00:00Z"),
                           dict(operation="send", sticker="AgADfixture", text="caption")):
                assert "error" in send(agent, "tools/call", dict(name="propose_action",
                    arguments=dict(chat="approved", action_id="791", **params))), params
            past = propose(792, operation="send", text="x", schedule_at="2020-01-01T00:00:00Z")
            assert past["structuredContent"]["state"] == "refused"
            later = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(time.time() + 3600))
            cases = [
                ("1", dict(operation="edit", target="17", text="QA edit"), "17",
                 dict(operation="edit", replyContext="original", text="QA edit")),
                ("2", dict(operation="delete", target="17"), "17",
                 dict(operation="delete", replyContext="original", text="")),
                ("3", dict(operation="forward", target="17", from_chat="approved"), "802",
                 dict(operation="forward", replyContext="original", sourceChat="approved")),
                ("4", dict(operation="send", sticker="AgADfixture"), "803",
                 dict(operation="send", sticker="😀", text="")),
                ("5", dict(operation="react", target="17", text="🔥"), "17",
                 dict(operation="react", text="🔥")),
                ("7", dict(operation="send", text="QA later", schedule_at=later), "6000",
                 dict(operation="send", text="QA later")),
            ]
            for n, (op, params, receipt, shown) in enumerate(cases):
                aid = str(800 + n)
                assert propose(aid, **params)["structuredContent"]["state"] == "instruction", params
                item = [i for i in owner("list")["items"] if i["action"] == aid][0]
                for k, v in shown.items():
                    assert item.get(k) == v, (k, item)
                if op == "7":
                    assert abs(item["scheduleAt"] - (time.time() + 3600)) < 120
                if op == "4":
                    # The picture behind the label, unsigned as for the app.
                    p = subprocess.run([sys.argv[1], "sticker " + item["id"], "--attach-pilot", path, key],
                                       capture_output=True, text=True, timeout=20)
                    assert p.returncode == 0 and "stickerImage" in json.loads(p.stdout), (p.stdout, p.stderr)
                assert owner("offline submit " + item["id"])["accepted"]
                assert propose(aid, **params)["structuredContent"]["state"] == "checking"
                event(op)
                event("y")
                done = call(agent, "get_action", chat="approved", action_id=aid)["result"]["structuredContent"]
                assert done["state"] == "sent" and done["receipt"] == receipt, (params, done)
            # The ledger records new messages (forward, sticker, scheduled), not edits.
            sent = call(agent, "list_sent")["result"]["structuredContent"]["sent"]
            assert sorted(r["message_id"] for r in sent) == ["6000", "802", "803"], sent
    # Bulk mode change: one signed command for several chats, bound to each
    # chat's policy ID; a stale ID refuses the whole change.
    import os
    os.mkdir(root + "/list", 0o700)
    list_path = root + "/list/service"
    list_args = [binary, "--offline-send-list", list_path, "--owner-key", pub]
    def owner_list(cmd):
        return json.loads(run(cmd, "--attach-pilot", list_path, key))
    with child(*list_args) as server:
        assert server.stdout.readline() == "ready\n"
        server.stdin.write("u"); server.stdin.flush()
        assert server.stdout.readline().strip() == "applied"
        rows = owner_list("list")["reader"]
        assert all(r["mode"] == "readonly" and r["policyId"] for r in rows)
        stale = owner_list(f"offline set directed 1 {rows[0]['policyId']} 2 {'0' * 64}")
        assert not stale["accepted"] and "refresh" in stale["error"]
        assert [r["mode"] for r in stale["reader"]] == ["readonly"] * 3
        assert not owner_list(f"offline set directed 1 {rows[0]['policyId']} 1 {rows[0]['policyId']}")["accepted"]
        assert not owner_list(f"pilot set directed 1 {rows[0]['policyId']}")["accepted"]
        done = owner_list(f"offline set directed 1 {rows[0]['policyId']} 3 {rows[2]['policyId']}")
        assert done["accepted"]
        assert [r["mode"] for r in done["reader"]] == ["directed", "readonly", "directed"]
        # The old policy ID no longer works once the policy changed.
        assert not owner_list(f"offline set readonly 1 {rows[0]['policyId']}")["accepted"]
        back = owner_list(f"offline set readonly 1 {done['reader'][0]['policyId']}")
        assert back["accepted"] and back["reader"][0]["mode"] == "readonly"
print("Edit, delete, forward, sticker, any reaction, scheduled sends and bulk mode changes end to end offline passed")
