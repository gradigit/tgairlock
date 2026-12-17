#!/bin/sh
set -eu
cd "$(dirname "$0")"
out=$(date +%Y%m%d-%H%M%S)
mkdir -m 700 "$out"
echo "$PWD/$out"
exec >>"$out/results.txt" 2>&1
trap 'rm -f "$out/bench"' EXIT
sw_vers
sysctl -n hw.model machdep.cpu.brand_string
clang++ --version
clang++ -std=c++20 -O3 -mcpu=native -I/opt/homebrew/include bench.cpp /opt/homebrew/lib/libsimdjson_static.a -lsqlite3 -o "$out/bench"
for i in 1 2 3; do "$out/bench"; done
