"""Write the launchd plist and ~/.config/tgk/deploy.env for install_service.sh.

Usage: service_files.py WORKER_USER SOCKET OWNER_PUB_FILE PLIST_OUT [AGENT_USER]

Without AGENT_USER, agents connect as you (the owner). With it, only that
macOS user may connect as an agent and you stay the owner.
"""
import os
import plistlib
import pwd
import sys
from pathlib import Path

worker, socket, pub_file, out = sys.argv[1:5]
worker_uid = pwd.getpwnam(worker).pw_uid
owner_uid = os.getuid()
client_uid = pwd.getpwnam(sys.argv[5]).pw_uid if len(sys.argv) > 5 else owner_uid
if client_uid in (0, worker_uid):
    sys.exit("AGENT_USER must be a separate, non-root user")
owner_pub = Path(pub_file).read_text().strip()
if not all(c in "0123456789abcdef" for c in owner_pub) or len(owner_pub) != 130:
    sys.exit("OWNER_KEY_PUB_FILE must contain the 130-character public key")
label = "local.tgk.worker"
plist = {
    "Label": label,
    "UserName": worker,
    "ProgramArguments": [
        "/usr/local/libexec/tgk/td_pilot", "--prod-send-list", socket,
        "--client-uid", str(client_uid), "--owner-uid", str(owner_uid),
        "--owner-key", owner_pub,
    ],
    "RunAtLoad": True,
    # Restart after a crash; a clean exit (for example "log in again") stays down.
    "KeepAlive": {"SuccessfulExit": False},
    "ThrottleInterval": 30,
    # Keep the account loop on time when the Mac is heavily loaded: a loop
    # stalled past 2 s resynchronizes every chat (agents see none meanwhile).
    "ProcessType": "Interactive",
    "Nice": -5,
    "StandardOutPath": "/Library/Logs/tgk-worker.log",
    "StandardErrorPath": "/Library/Logs/tgk-worker.log",
}
with open(out, "wb") as f:
    plistlib.dump(plist, f)

config = Path.home() / ".config" / "tgk"
config.mkdir(parents=True, exist_ok=True)
config.chmod(0o700)
env = config / "deploy.env"
key = Path(pub_file).with_name("owner.key")
fd = os.open(env, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
with os.fdopen(fd, "w") as f:
    f.write(f"TGK_SOCKET='{socket}'\nTGK_WORKER_UID='{worker_uid}'\nTGK_OWNER_KEY='{key}'\n"
            f"TGK_AGENT_UID='{client_uid}'\n")
env.chmod(0o600)
