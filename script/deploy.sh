#!/bin/sh
# Install the prebuilt worker, restart the service and reopen the review
# window. Builds nothing: run ./script/build_and_run.sh --build-only first.
# Needs one sudo approval (Touch ID if enabled for sudo).
set -eu
cd "$(dirname "$0")/.."
env="$HOME/.config/tgk/deploy.env"
[ -f "$env" ] || { echo "Run script/install_service.sh once first." >&2; exit 1; }
. "$env"
app="build/app/current/tgk Control Panel.app"
[ -x build/native/td_pilot ] && [ -d "$app" ] || {
  echo "No prebuilt worker or app. Build with: ./script/build_and_run.sh --build-only" >&2; exit 1; }

# The window only trusts the exact worker build it was compiled against.
# Same-user agents: anything running as you can rewrite build/ (and this
# script), so this check guards against mistakes, not against such an agent.
# A separate agent user is the protection (docs/setup.md).
hash=$(codesign -dvvv build/native/td_pilot 2>&1 | sed -n 's/^CDHash=//p')
[ -n "$hash" ] || { echo "Could not read the worker's code hash." >&2; exit 1; }
grep -q "$hash" build/app/current/WorkerPins.swift || {
  echo "The prebuilt app does not match this worker. Rebuild with: ./script/build_and_run.sh --build-only" >&2; exit 1; }

sudo install -o root -g wheel -m 755 build/native/td_pilot /usr/local/libexec/tgk/td_pilot
sudo install -o root -g wheel -m 755 build/release/tgk-mcp build/release/tgk /usr/local/libexec/tgk/
# The window runs from a root-owned copy, so a later change to build/ cannot
# swap the app that holds your owner key.
installed="/usr/local/libexec/tgk/tgk Control Panel.app"
sudo rm -rf "$installed.new"
sudo ditto "$app" "$installed.new"
sudo chown -R root:wheel "$installed.new"
sudo chmod -R go-w "$installed.new"
sudo rm -rf "$installed"
sudo mv "$installed.new" "$installed"
log=/Library/Logs/tgk-worker.log
# Older installs left the log readable by the staff group, which includes a
# separate agent user; it lists every chat, hidden ones included.
sudo chgrp admin "$log"
sudo chmod 640 "$log"
# Diagnostic events and TDLib's warnings: a folder the worker owns, so it
# can rotate them; readable by admins. The worker opens it at start.
sudo mkdir -p /Library/Logs/tgk
sudo chown "$TGK_WORKER_UID":admin /Library/Logs/tgk
sudo chmod 750 /Library/Logs/tgk
before=$(wc -c < "$log" | tr -d ' ')
sudo launchctl kickstart -k system/local.tgk.worker

# Ready: agents can read again. With a separate agent user you cannot
# connect as an agent yourself, so watch the worker log instead.
ready() {
  if [ "${TGK_AGENT_UID:-$(id -u)}" = "$(id -u)" ]; then
    ./build/release/tgk --socket "$TGK_SOCKET" --service-uid "$TGK_WORKER_UID" chats 2>/dev/null | grep -q '"chat"'
  else
    tail -c +"$((before + 1))" "$log" | grep -q 'Visible test scopes: [1-9]'
  fi
}
printf 'Waiting for the worker'
for _ in $(seq 1 60); do
  if ready; then
    echo " ready."
    pkill -f "tgk Control Panel.app/Contents/MacOS/Review" 2>/dev/null || true
    exec ./script/open_review.sh "$TGK_SOCKET" "$TGK_OWNER_KEY" "$TGK_WORKER_UID"
  fi
  printf '.'
  sleep 1
done
echo
echo "The worker did not report ready within 60 seconds. Check: tail -50 /Library/Logs/tgk-worker.log" >&2
exit 1
