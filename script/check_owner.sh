#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
swiftc -swift-version 6 -parse-as-library -O admin/Models/ReviewText.swift tests/review_text.swift -o build/release/review_text_test
build/release/review_text_test
python3 script/worker_pins.py build/release/tgairlockd > build/release/WorkerPins.swift
swiftc -swift-version 6 -parse-as-library -O -D TG_OWNER_FIXTURE admin/Models/Proposal.swift admin/Services/OwnerChannel.swift admin/Services/PersistentOwner.swift tests/persistent.swift build/release/WorkerPins.swift -o build/release/owner_channel_fixture
python3 tests/persistent.py build/release/owner_channel_fixture build/release/tgairlockd build/release/tgairlock
swiftc -swift-version 6 -parse-as-library -O -D TG_OWNER_FIXTURE admin/Models/Proposal.swift admin/Services/OwnerChannel.swift admin/Services/PersistentOwner.swift admin/Stores/ReviewStore.swift tests/reconnect_owner.swift build/release/WorkerPins.swift -o build/release/reconnect_owner
python3 tests/reconnect_owner.py
