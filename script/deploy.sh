#!/bin/sh
# Install the prebuilt worker, restart the service and reopen the review
# window. Builds nothing: run ./script/build_and_run.sh --build-only first.
# Needs one sudo approval (Touch ID if enabled for sudo).
set -eu
cd "$(dirname "$0")/.."
env="$HOME/.config/tgairlock/deploy.env"
[ -f "$env" ] || { echo "Run script/install_service.sh once first." >&2; exit 1; }
. "$env"
app="build/app/current/tgairlock Control Panel.app"
[ -x build/native/td_pilot ] && [ -d "$app" ] || {
  echo "No prebuilt worker or app. Build with: ./script/build_and_run.sh --build-only" >&2; exit 1; }

# The window only trusts the exact worker build it was compiled against.
hash=$(codesign -dvvv build/native/td_pilot 2>&1 | sed -n 's/^CDHash=//p')
grep -q "$hash" build/app/current/WorkerPins.swift || {
  echo "The prebuilt app does not match this worker. Rebuild with: ./script/build_and_run.sh --build-only" >&2; exit 1; }

sudo install -o root -g wheel -m 755 build/native/td_pilot /usr/local/libexec/tgairlock/td_pilot
sudo install -o root -g wheel -m 755 build/release/tgairlock build/release/tg /usr/local/libexec/tgairlock/
log=/Library/Logs/tgairlock-worker.log
before=$(wc -c < "$log" | tr -d ' ')
sudo launchctl kickstart -k system/local.tgairlock.worker

# Ready: agents can read again. With a separate agent user you cannot
# connect as an agent yourself, so watch the worker log instead.
ready() {
  if [ "${TGAIRLOCK_AGENT_UID:-$(id -u)}" = "$(id -u)" ]; then
    ./build/release/tg --socket "$TGAIRLOCK_SOCKET" --service-uid "$TGAIRLOCK_WORKER_UID" chats 2>/dev/null | grep -q '"chat"'
  else
    tail -c +"$((before + 1))" "$log" | grep -q 'Visible test scopes: [1-9]'
  fi
}
printf 'Waiting for the worker'
for _ in $(seq 1 60); do
  if ready; then
    echo " ready."
    pkill -f "tgairlock Control Panel.app/Contents/MacOS/Review" 2>/dev/null || true
    exec ./script/open_review.sh "$TGAIRLOCK_SOCKET" "$TGAIRLOCK_OWNER_KEY" "$TGAIRLOCK_WORKER_UID"
  fi
  printf '.'
  sleep 1
done
echo
echo "The worker did not report ready within 60 seconds. Check: tail -50 /Library/Logs/tgairlock-worker.log" >&2
exit 1
