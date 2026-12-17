#!/bin/sh
# Emergency stop that needs neither the control panel nor its connection:
# unloads the worker service, so nothing can be read or sent until you start
# it again. Needs your admin password (sudo), which agents do not have.
#   ./script/stop.sh          stop now
#   ./script/stop.sh start    start it again
set -eu
label=local.tgairlock.worker
plist=/Library/LaunchDaemons/$label.plist
case "${1:-stop}" in
  stop)
    sudo launchctl bootout "system/$label"
    echo "Stopped. Agents cannot read or send. Start again with: ./script/stop.sh start" ;;
  start)
    sudo launchctl bootstrap system "$plist"
    echo "Started. Reconnect the control panel." ;;
  *) echo "usage: script/stop.sh [stop|start]" >&2; exit 2 ;;
esac
