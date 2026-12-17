#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
out="$PWD/build/runs/review-$(date +%Y%m%d-%H%M%S)-$$"
mkdir -p build/runs
mkdir -m 700 "$out"
echo "$out"
app="$out/tgairlock Control Panel.app"
bin="$app/Contents/MacOS"
mkdir -p "$bin"
(
 uv run --no-project --with ninja sh -ec 'cmake --preset release && cmake --build --preset release --target tgairlockd tgairlock'
 swiftc -swift-version 6 -parse-as-library -O admin/Models/Proposal.swift admin/Services/PersistentOwner.swift script/enroll.swift -o build/release/tg-enroll
 cp build/release/tgairlockd "$bin/"
 (
   set -- build/release/tgairlockd
   for target in build/native/td_reader build/native/td_pilot; do
     if test -x "$target"; then set -- "$@" "$target"; fi
   done
   python3 script/worker_pins.py --output "$out/WorkerPins.swift" "$@"
 )
 cp admin/Info.plist "$app/Contents/"
 mkdir -p "$app/Contents/Resources"
 cp admin/Assets/AppIcon.icns "$app/Contents/Resources/"
 swiftc -swift-version 6 -parse-as-library -O -target "$(uname -m)-apple-macos14.0" admin/*/*.swift "$out/WorkerPins.swift" -o "$bin/Review"
 codesign --force --sign - "$bin/tgairlockd"
 codesign --force --sign - "$app"
 codesign --verify --deep --strict "$app"
 # Publish a ready-to-open copy so script/open_review.sh never has to build.
 # Each build gets its own folder; build/app/current points at the newest.
 ready="build/app/$(basename "$out")"
 mkdir -p "$ready"
 ditto "$app" "$ready/tgairlock Control Panel.app"
 cp "$out/WorkerPins.swift" "$ready/"
 ln -sfn "$(basename "$out")" build/app/current
) >>"$out/build.log" 2>&1
case "${1:-}" in
 --build-only) echo "Ready: $PWD/build/app/current/tgairlock Control Panel.app" ;;
 --attach-simulation|--attach-reader|--attach-pilot)
   if [ "$#" = 4 ]; then open -n "$app" --args "$1" "$2" "$3" "$4"; else test "$#" = 3 && open -n "$app" --args "$1" "$2" "$3"; fi ;;
 --verify|--verify-reader)
   (
     swiftc -swift-version 6 -parse-as-library admin/Models/ReviewText.swift admin/Views/ReviewTextView.swift tests/render_review.swift -o "$out/render-review"
     "$out/render-review" "$out"
     python3 tests/review.py "$app"
     fixture="$out/Review QA.app"
     mkdir -p "$fixture/Contents/MacOS"
     cp admin/Info.plist "$fixture/Contents/"
     swiftc -swift-version 6 -parse-as-library -D TG_OWNER_FIXTURE -target "$(uname -m)-apple-macos14.0" admin/*/*.swift "$out/WorkerPins.swift" -o "$fixture/Contents/MacOS/Review"
     codesign --force --sign - "$fixture"
     swiftc -swift-version 6 -parse-as-library -D TG_OWNER_FIXTURE admin/Models/Proposal.swift admin/Services/PersistentOwner.swift script/enroll.swift -o "$out/enroll-fixture"
     python3 tests/attached_app.py "$fixture" "$out/enroll-fixture"
     if [ "$1" = --verify-reader ]; then
       swiftc -swift-version 6 -parse-as-library -D TG_OWNER_FIXTURE admin/Models/Proposal.swift admin/Services/OwnerChannel.swift admin/Services/PersistentOwner.swift tests/persistent.swift "$out/WorkerPins.swift" -o "$out/owner-fixture"
       python3 tests/reader_owner.py "$fixture" "$out/owner-fixture"
       python3 tests/pilot.py "$out/owner-fixture" "$fixture"
     fi
   ) >>"$out/verification.log" 2>&1 ;;
 --debug) lldb "$bin/Review" ;;
 --logs|--telemetry) open "$app"; /usr/bin/log stream --style compact --predicate 'process == "Review"' ;;
 "") open "$app" ;;
 *) exit 2 ;;
esac
