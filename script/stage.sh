#!/bin/sh
# Run from the project root. Never install over an active release.
set -eu
umask 077
test "$#" = 1 || { echo "Usage: sh script/stage.sh /absolute/new-release" >&2; exit 2; }
case "$1" in
  /*) ;;
  *) echo "Use an absolute destination" >&2; exit 2 ;;
esac
out="build/runs/stage-$(date +%Y%m%d-%H%M%S)-$$"
mkdir -p build/runs
mkdir -m 700 "$out"
echo "$PWD/$out"
exec >>"$out/stage.log" 2>&1
trap 'echo "Exit status $?"' EXIT
unset DESTDIR
mkdir -m 700 "$1"
mkdir -m 700 "$1/payload"
for tree in build/release build/native; do
  cmake --install "$tree" --component tgairlock --prefix "$1/payload"
done
for name in tg tgairlock tg-owner tgairlockd td_reader td_pilot; do
  file="$1/payload/bin/$name"
  test -f "$file" && test ! -L "$file" || exit 1
  chmod 500 "$file"
  /usr/bin/codesign --verify --strict "$file"
  libraries=$(/usr/bin/otool -L "$file")
  printf '%s\n' "$libraries" | awk '
    NR > 1 && $1 !~ /^\/(usr\/lib|System\/Library)\// { exit 1 }
    END { if (NR < 2) exit 1 }
  ' || { echo "Unexpected dependencies in $name" >&2; exit 1; }
done
chmod 700 "$1/payload/bin"
ln -s payload/bin "$1/bin"
echo "Verified staged command directory $1/bin"
