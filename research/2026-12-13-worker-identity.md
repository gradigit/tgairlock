# Owner socket peer identity · 2026-12-13

[Swift verifier](../admin/Services/PersistentOwner.swift) · [build requirements](../script/worker_pins.py) · [software-key checks](../tests/persistent.py)

The Mac SDK's `sys/un.h` exposes `LOCAL_PEERTOKEN` on the connected socket. The client supplies those bytes as [the audit attribute](https://developer.apple.com/documentation/security/ksecguestattributeaudit) and calls [SecCodeCheckValidity](https://developer.apple.com/documentation/security/seccodecheckvalidity(_:_:_:)) with a [code signing requirement](https://developer.apple.com/library/archive/documentation/Security/Conceptual/CodeSigningGuide/RequirementLang/RequirementLang.html) derived from the verified worker's CDHash. The check runs during connection setup before the owner opens a signed session. It adds no work to individual MCP calls.

Before the change, a Python listener on a private same-user socket sent a properly framed synthetic challenge and received response bytes. After the change, that listener received no signature. A Debug daemon speaking the correct protocol also failed when the test signer was compiled for the Release daemon. The Release daemon passed signed approvals, policy changes and persistent stop. The disposable [upgrade drill](../tests/upgrade.py) explicitly admitted both Debug and Release to test switching between builds.

This validates a build match. An attacker who controls the build inputs, replaces the app, launches the approved binary with different state or controls its runtime is outside this check. Ad hoc signing does not authenticate the publisher. A protected deployment still needs a trusted installation and worker identity.
