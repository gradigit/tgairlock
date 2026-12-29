#!/bin/sh
# Install freshly built binaries and restart the worker. Builds nothing.
set -eu
cd "$(dirname "$0")/../.."
for f in build/native/td_pilot build/release/tgk-mcp build/release/tgk build/release/tgk-owner; do
  [ -x "$f" ] || { echo "Missing $f. Build first." >&2; exit 1; }
done
sudo install -o root -g root -m 755 build/native/td_pilot build/release/tgk-mcp \
  build/release/tgk build/release/tgk-owner /usr/local/libexec/tgk/
sudo systemctl restart tgk
echo "Restarted. Status: systemctl status tgk   Log: journalctl -u tgk -f"
