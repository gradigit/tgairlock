#pragma once
// Owner command signatures: Secure Enclave keys on macOS, OpenSSH signatures
// (normally from a FIDO2 security key) on Linux. Both provide Verifier,
// verifyRotation, payload, rotationPayload and signatureHexLimit.
#ifdef __APPLE__
#include "owner_key_apple.hpp"
#else
#include "owner_key_linux.hpp"
#endif
