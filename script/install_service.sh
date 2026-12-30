#!/bin/sh
# One-time: run the production pilot as a launchd service under the worker
# user, and remember the settings for script/deploy.sh.
#
# Usage: script/install_service.sh WORKER_USER SOCKET OWNER_KEY_PUB_FILE [AGENT_USER]
#   WORKER_USER        separate macOS user that owns the Telegram session
#   SOCKET             absolute socket path in a 0710 folder owned by it
#   OWNER_KEY_PUB_FILE file with your owner public key (from tg-enroll)
#   AGENT_USER         separate non-admin user agents run as (recommended);
#                      without it agents connect as you
#
# The worker must have been set up once in a terminal with the same socket,
# answering "yes" to saving secrets, so it can start without typing.
set -eu
cd "$(dirname "$0")/.."
[ "$#" = 3 ] || [ "$#" = 4 ] || { sed -n '2,12p' "$0" >&2; exit 2; }
case "$2" in /*) ;; *) echo "SOCKET must be absolute" >&2; exit 2 ;; esac
[ -x build/native/td_pilot ] || { echo "Build first: uv run --no-project --with ninja sh native/build.sh" >&2; exit 1; }
id -u "$1" >/dev/null

label=local.tgk.worker
plist=/Library/LaunchDaemons/$label.plist
work=$(mktemp -d)
# Writes the launchd plist and the private deploy settings without shell
# redirection; values are passed as arguments, not interpolated into code.
python3 script/service_files.py "$1" "$2" "$3" "$work/$label.plist" ${4:+"$4"}

sudo install -d -o root -g wheel -m 755 /usr/local/libexec/tgk
sudo install -o root -g wheel -m 755 build/native/td_pilot /usr/local/libexec/tgk/td_pilot
# Root-owned agent tools, usable by a separate agent user.
sudo install -o root -g wheel -m 755 build/release/tgk-mcp build/release/tgk /usr/local/libexec/tgk/
# The control panel runs from a root-owned copy (as deploy.sh installs it).
app="build/app/current/tgk Control Panel.app"
if [ -d "$app" ]; then
  installed="/usr/local/libexec/tgk/tgk Control Panel.app"
  sudo rm -rf "$installed.new"
  sudo ditto "$app" "$installed.new"
  sudo chown -R root:wheel "$installed.new"
  sudo chmod -R go-w "$installed.new"
  sudo rm -rf "$installed"
  sudo mv "$installed.new" "$installed"
fi
sudo install -o root -g wheel -m 644 "$work/$label.plist" "$plist"
# launchd opens the log as the worker user, so it must own the file. It lists
# every chat, hidden ones included, so its group is admin, not staff: a
# separate agent user is in staff but not in admin.
sudo touch /Library/Logs/tgk-worker.log
sudo chown "$1":admin /Library/Logs/tgk-worker.log
sudo chmod 640 /Library/Logs/tgk-worker.log
# Diagnostic events and TDLib's warnings, in a folder the worker owns.
sudo mkdir -p /Library/Logs/tgk
sudo chown "$1":admin /Library/Logs/tgk
sudo chmod 750 /Library/Logs/tgk
sudo launchctl bootout "system/$label" 2>/dev/null || true
sudo launchctl bootstrap system "$plist"
echo "Service $label installed. Log: /Library/Logs/tgk-worker.log"
echo "Deploy updates with: ./script/deploy.sh"
