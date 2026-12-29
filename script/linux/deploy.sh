#!/bin/sh
# Install freshly built binaries and restart the worker. Builds nothing.
set -eu
cd "$(dirname "$0")/../.."
for f in build/native/td_pilot build/release/tgairlock build/release/tg build/release/tgairlock-owner; do
  [ -x "$f" ] || { echo "Missing $f. Build first." >&2; exit 1; }
done
sudo install -o root -g root -m 755 build/native/td_pilot build/release/tgairlock \
  build/release/tg build/release/tgairlock-owner /usr/local/libexec/tgairlock/
sudo systemctl restart tgairlock
echo "Restarted. Status: systemctl status tgairlock   Log: journalctl -u tgairlock -f"
