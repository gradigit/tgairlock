"""Check pilot startup against damaged disposable stores without Telegram."""
from pathlib import Path
import json
import shutil
import sqlite3
from contextlib import closing
import subprocess
import sys
import tempfile
from e2e import child

if not __debug__:
    raise RuntimeError("assertions required")


def exercise(fault):
    with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
        root = Path(tmp)
        key = root / "owner"
        public = subprocess.check_output([sys.argv[1], "enroll", key], text=True, timeout=8).strip()
        single = fault in ("single","single-key")
        mode = "--offline-send" if single else "--offline-send-list"
        args = ["build/native/td_pilot", mode, str(root / "service"), "--owner-key", public]
        primary = root / ("service.offline.sqlite" if single else "service.list.offline.sqlite")
        second = Path(str(primary) + ".2")
        quota = root / "automatic-quota.sqlite"
        with child(*args) as server:
            assert server.stdout.readline() == "ready\n"
            if fault in ("missing","list-key"):
                subprocess.run([sys.argv[1], "revoke all", "--attach-pilot", args[2], key],
                               check=True, capture_output=True, timeout=8)
        if fault in ("single-key", "list-key"):
            other = subprocess.check_output([sys.argv[1], "enroll", root/"alternate"],
                                            text=True, timeout=8).strip()
            with child(*args[:-1],other) as rejected:
                assert rejected.stdout.readline() == "", fault
                assert rejected.wait(timeout=5) == 1
            with child(*args) as restored:
                assert restored.stdout.readline() == "ready\n"
                status = json.loads(subprocess.check_output(
                    [sys.argv[1], "list", "--attach-pilot", args[2], key], timeout=8))
                if fault == "list-key":
                    assert status["stopped"]
                    assert [row["mode"] for row in status["reader"]] == ["hidden"] * 3
            return
        missing = None
        if fault in ("missing", "single", "primary", "quota"):
            missing = {"missing": second, "quota": quota}.get(fault, primary)
            missing.rename(root / "saved")
        elif fault in ("policy", "stop-table"):
            with closing(sqlite3.connect(second)) as db, db:
                db.execute("DELETE FROM policy" if fault == "policy" else "DROP TABLE stopped")
        elif fault == "unbound":
            with closing(sqlite3.connect(second)) as db, db:
                changed = db.execute("UPDATE policy SET identity=substr(identity,1,instr(identity,'/owner/')-1) WHERE instr(identity,'/owner/')>0")
                assert changed.rowcount == 1
        elif fault == "empty":
            second.write_bytes(b"")
        elif fault == "copy":
            shutil.copyfile(primary, second)
        elif fault == "permissions":
            primary.chmod(0o644)
        elif fault == "linked":
            (root / "alias").hardlink_to(second)
        elif fault == "all":
            for file in (primary, second, Path(str(primary)+".3"), quota):
                file.rename(root / ("old-" + file.name))
            missing = primary
        with child(*args) as server:
            assert server.stdout.readline() == "", fault
            assert server.wait(timeout=5) != 0, fault
        assert missing is None or not missing.exists(), fault


for case in ("single-key","list-key","missing", "single", "primary", "quota", "empty", "copy", "permissions", "linked", "policy", "stop-table", "unbound", "all"):
    exercise(case)
print("pilot storage rejection passed")
