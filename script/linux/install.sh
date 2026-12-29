#!/bin/sh
# One-time Linux install: a `tgairlock` system user that holds the Telegram
# session, root-owned binaries, and a hardened systemd service.
#
# Usage: sudo script/linux/install.sh OWNER_USER OWNER_KEY [AGENT_USER]
#   OWNER_USER  your login; may run tgairlock-owner and approve changes
#   OWNER_KEY   your owner key file (from: tgairlock-owner enroll KEY);
#               KEY.pub next to it is pinned into the service
#   AGENT_USER  separate user agents run as (recommended); without it
#               agents connect as OWNER_USER
# Set TGAIRLOCK_UV=1 if the key was enrolled with --uv (PIN or fingerprint
# on every signature).
#
# Afterwards, log in to Telegram once in a terminal (the script prints the
# command), then start the service.
set -eu
cd "$(dirname "$0")/../.."
[ "$(id -u)" = 0 ] || { echo "Run with sudo." >&2; exit 1; }
[ "$#" = 2 ] || [ "$#" = 3 ] || { sed -n '2,15p' "$0" >&2; exit 2; }
owner_user=$1 key=$2 agent_user=${3:-}
command -v systemctl >/dev/null || { echo "systemd is required." >&2; exit 1; }
for f in build/native/td_pilot build/release/tgairlock build/release/tg build/release/tgairlock-owner; do
  [ -x "$f" ] || { echo "Missing $f. Build first: see docs/setup-linux.md" >&2; exit 1; }
done
owner_uid=$(id -u "$owner_user")
[ "$owner_uid" != 0 ] || { echo "OWNER_USER must not be root." >&2; exit 2; }
client_uid=$owner_uid
if [ -n "$agent_user" ]; then
  client_uid=$(id -u "$agent_user")
  [ "$client_uid" != 0 ] && [ "$client_uid" != "$owner_uid" ] || {
    echo "AGENT_USER must be a separate, non-root user." >&2; exit 2; }
fi
uv=
[ "${TGAIRLOCK_UV:-}" = 1 ] && uv=--uv
# Run your build only as you, never as root.
pin=$(runuser -u "$owner_user" -- build/release/tgairlock-owner pin "$key.pub" $uv)

# The worker user; you (and the agent user) join its group to reach the
# socket. The worker still checks every caller's UID.
if ! id -u tgairlock >/dev/null 2>&1; then
  useradd --system --user-group --home-dir /var/lib/tgairlock --no-create-home \
    --shell /usr/sbin/nologin tgairlock
fi
usermod -a -G tgairlock "$owner_user"
[ -z "$agent_user" ] || usermod -a -G tgairlock "$agent_user"
install -d -o tgairlock -g tgairlock -m 0710 /var/lib/tgairlock

# Root-owned binaries: once installed, agents cannot replace what the service
# runs. What is installed is your build folder: with agents running as you
# (no AGENT_USER), review it before installing, since they could change it.
install -d -o root -g root -m 755 /usr/local/libexec/tgairlock
install -o root -g root -m 755 build/native/td_pilot build/release/tgairlock \
  build/release/tg build/release/tgairlock-owner /usr/local/libexec/tgairlock/

# A whole reply (up to 1 MiB) must fit in a socket's send buffer, which
# Linux caps at net.core.wmem_max.
printf 'net.core.wmem_max = 2097152\n' > /etc/sysctl.d/90-tgairlock.conf
sysctl -q -p /etc/sysctl.d/90-tgairlock.conf

sed -e "s/@CLIENT_UID@/$client_uid/" -e "s/@OWNER_UID@/$owner_uid/" \
    -e "s/@OWNER_KEY@/$pin/" script/linux/tgairlock.service.in \
    > /etc/systemd/system/tgairlock.service
chmod 644 /etc/systemd/system/tgairlock.service
systemctl daemon-reload

# Settings for the owner tool, written as you: root never writes into a
# folder you (or an agent running as you) control.
home=$(getent passwd "$owner_user" | cut -d: -f6)
runuser -u "$owner_user" -- env HOME="$home" sh -c 'umask 077; mkdir -p "$HOME/.config/tgairlock" &&
  tmp=$(mktemp "$HOME/.config/tgairlock/owner.env.XXXXXX") &&
  printf "%s\n" "$@" > "$tmp" && mv -f "$tmp" "$HOME/.config/tgairlock/owner.env"' sh \
  "TGAIRLOCK_SOCKET=/var/lib/tgairlock/worker.sock" \
  "TGAIRLOCK_OWNER_KEY=$(realpath "$key")" \
  "TGAIRLOCK_WORKER_UID=$(id -u tgairlock)" \
  "TGAIRLOCK_AGENT_UID=$client_uid"

args=$(sed -n 's/^ExecStart=//p' /etc/systemd/system/tgairlock.service)
cat <<MSG
Installed. Log out and back in so $owner_user${agent_user:+ and $agent_user} join group tgairlock.

1. Log in to Telegram once, answering "yes" to saving secrets:
   sudo -u tgairlock $args
   Stop it with Ctrl-C after it reports the chats.
2. Start the service:
   sudo systemctl enable --now tgairlock
3. Point agents at it (as ${agent_user:-$owner_user}):
   claude mcp add -s user tgairlock -- /usr/local/libexec/tgairlock/tgairlock /var/lib/tgairlock/worker.sock --service-uid $(id -u tgairlock)
MSG
