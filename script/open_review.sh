#!/bin/sh
# Open the prebuilt review window without building.
# Usage: script/open_review.sh SOCKET OWNER_KEY [WORKER_UID]
set -eu
cd "$(dirname "$0")/.."
# The root-owned copy deploy.sh and install_service.sh install, which pins
# the installed worker; else the newest build.
app="/usr/local/libexec/tgk/tgk Control Panel.app"
[ -d "$app" ] || app="$PWD/build/app/current/tgk Control Panel.app"
if [ ! -d "$app" ]; then
  echo "No prebuilt app. Build it once with: ./script/build_and_run.sh --build-only" >&2
  exit 1
fi
case "$#" in
  2) exec open -n "$app" --args --attach-pilot "$1" "$2" ;;
  3) exec open -n "$app" --args --attach-pilot "$1" "$2" "$3" ;;
  *) echo "Usage: script/open_review.sh SOCKET OWNER_KEY [WORKER_UID]" >&2; exit 2 ;;
esac
