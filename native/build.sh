#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
out="build/runs/td-$(date +%Y%m%d-%H%M%S)-$$"
mkdir -p build/runs build/vendor
mkdir -m 700 "$out"
echo "$PWD/$out"
exec >>"$out/build.log" 2>&1
sha=ba53e6aefe05047ca11c476bfad519c5d580e7d5
archive=build/vendor/td.tar.gz
if [ ! -f "$archive" ]; then
 curl --remove-on-error -fsSL "https://codeload.github.com/tdlib/td/tar.gz/$sha" -o "$archive"
fi
if [ "$(uname)" = Darwin ]; then sum="shasum -a 256"; else sum=sha256sum; fi
echo "5f0ef198035fc81643201d31885194f5bc12fc68a955242887fd81bce249d14c  $archive" | $sum -c -
src="$PWD/build/vendor/td-$sha"
if [ ! -d "$src" ]; then tar -xzf "$archive" -C build/vendor; fi
if [ "$(uname)" = Darwin ]; then
 # Static Homebrew OpenSSL, so the installed worker has no Homebrew dependency.
 cmake -S native -B build/native -G Ninja -DTD_SOURCE="$src" -DOPENSSL_ROOT_DIR=/opt/homebrew/opt/openssl@3 \
  -DOPENSSL_USE_STATIC_LIBS=TRUE \
  -DOPENSSL_SSL_LIBRARY=/opt/homebrew/opt/openssl@3/lib/libssl.a \
  -DOPENSSL_CRYPTO_LIBRARY=/opt/homebrew/opt/openssl@3/lib/libcrypto.a -DCMAKE_BUILD_TYPE=Release
else
 cmake -S native -B build/native -G Ninja -DTD_SOURCE="$src" -DCMAKE_BUILD_TYPE=Release
fi
cmake --build build/native --target td_probe -j 4
build/native/td_probe
cmake --build build/native --target td_projection_test -j 4
build/native/td_projection_test
cmake --build build/native --target td_lifecycle -j 4
build/native/td_lifecycle
build/native/td_lifecycle --interrupt
cmake --build build/native --target td_feed_test -j 4
build/native/td_feed_test
cmake --build build/native --target td_startup_ab -j 4
build/native/td_startup_ab
cmake --build build/native --target td_reader -j 4
cmake --preset release
cmake --build --preset release --target tgk-mcp tgk
python3 tests/slow_reader.py build/native/td_reader build/release/tgk-mcp --native
python3 tests/native_reader.py
cmake --build build/native --target td_dispatch_test -j 4
build/native/td_dispatch_test
cmake --build build/native --target td_delivery_test -j 4
build/native/td_delivery_test
cmake --build build/native --target td_actions_test -j 4
build/native/td_actions_test
cmake --build build/native --target td_daemon_fixture -j 4
python3 tests/native_delivery.py
cmake --build build/native --target td_roster_test -j 4
build/native/td_roster_test "$out/roster"
cmake --build build/native --target td_login_test -j 4
cmake --build build/native --target td_pilot -j 2
if [ "$(uname)" = Darwin ]; then
 python3 script/worker_pins.py --output "$out/WorkerPins.swift" build/native/td_daemon_fixture build/native/td_reader build/native/td_pilot
 swiftc -swift-version 6 -parse-as-library -D TG_OWNER_FIXTURE admin/Models/Proposal.swift admin/Services/OwnerChannel.swift admin/Services/PersistentOwner.swift tests/persistent.swift "$out/WorkerPins.swift" -o "$out/owner-fixture"
else
 # Linux: the owner terminal tool, with software keys, stands in for the app.
 cmake --build --preset release --target owner_tool_fixture
 cp build/release/owner_tool_fixture "$out/owner-fixture"
fi
python3 tests/login.py "$out/owner-fixture"
python3 tests/reader_restart.py "$out/owner-fixture"
python3 tests/split_reader.py "$out/owner-fixture"
python3 tests/signed_delivery.py "$out/owner-fixture"
python3 tests/pilot_storage.py "$out/owner-fixture"
python3 tests/revoke_recovery.py "$out/owner-fixture"
python3 tests/pilot.py "$out/owner-fixture"
python3 tests/autonomous_restart.py "$out/owner-fixture"
python3 tests/actions.py "$out/owner-fixture"
python3 tests/large_reply.py "$out/owner-fixture"
python3 tests/owner_rotation.py "$out/owner-fixture"
