#!/bin/sh
# Open the prebuilt review window without building.
# Usage: script/open_review.sh SOCKET OWNER_KEY [WORKER_UID]
set -eu
cd "$(dirname "$0")/.."
app="$PWD/build/app/current/tgairlock Control Panel.app"
if [ ! -d "$app" ]; then
  echo "No prebuilt app. Build it once with: ./script/build_and_run.sh --build-only" >&2
  exit 1
fi
case "$#" in
  2) exec open -n "$app" --args --attach-pilot "$1" "$2" ;;
  3) exec open -n "$app" --args --attach-pilot "$1" "$2" "$3" ;;
  *) echo "Usage: script/open_review.sh SOCKET OWNER_KEY [WORKER_UID]" >&2; exit 2 ;;
esac
