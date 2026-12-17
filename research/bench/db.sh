#!/bin/sh
set -eu
cd "$(dirname "$0")"
out=db-$(date +%Y%m%d-%H%M%S)
mkdir "$out"; cd "$out"; pwd
exec >results.txt 2>&1
trap 'rm -f testdb s.db* d.db*' EXIT
clang++ -O3 -mcpu=native -std=c++23 -I/opt/homebrew/include ../db.cpp /opt/homebrew/lib/libduckdb.dylib -lsqlite3 -o testdb
./testdb
