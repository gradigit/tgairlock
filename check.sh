#!/bin/sh
set -eu
cd "$(dirname "$0")"
out="build/runs/$(date +%Y%m%d-%H%M%S)-$$"
mkdir -p build/runs
mkdir -m 700 "$out"
echo "$PWD/$out"
exec >>"$out/check.log" 2>&1
for p in debug release sanitize; do
 cmake --preset "$p"
 cmake --build --preset "$p"
 ctest --preset "$p" -V
done
if command -v uv >/dev/null; then
 uv run --no-project --with mcp==1.30.0 python3 tests/sdk.py build/release
fi
# The Swift owner app exists only on macOS; Linux runs tests/review_text.cpp.
if [ "$(uname)" = Darwin ]; then sh script/check_owner.sh; fi
