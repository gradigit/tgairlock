#pragma once
#include <Security/Security.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
namespace owner {
// Hex digits allowed for a signature on the wire (DER ECDSA P-256).
inline constexpr size_t signatureHexLimit = 160;
template <class T> class Ref {
  T ptr;

public:
  explicit Ref(T value) : ptr(value) {
    if (!ptr)
      throw std::runtime_error("Owner key operation unavailable");
  }
  ~Ref() {
    if (ptr)
      CFRelease(ptr);
  }
  Ref(const Ref &) = delete;
  Ref(Ref &&o) noexcept : ptr(std::exchange(o.ptr, nullptr)) {}
  T get() const { return ptr; }
};
inline Ref<CFMutableDictionaryRef> dictionary() {
  return Ref(CFDictionaryCreateMutable(nullptr, 0,
                                       &kCFTypeDictionaryKeyCallBacks,
                                       &kCFTypeDictionaryValueCallBacks));
}
inline Ref<CFDataRef> cfBytes(std::string_view bytes) {
  return Ref(CFDataCreate(
      nullptr, reinterpret_cast<const UInt8 *>(bytes.data()), bytes.size()));
}
inline std::string hex(CFDataRef d) {
  std::string out;
  for (CFIndex i = 0; i < CFDataGetLength(d); i++) {
    auto v = CFDataGetBytePtr(d)[i];
    out += "0123456789abcdef"[v >> 4];
    out += "0123456789abcdef"[v & 15];
  }
  return out;
}
inline auto decode(std::string_view value) {
  if (value.empty() || value.size() > 160 || value.size() % 2 ||
      value.find_first_not_of("0123456789abcdef") != value.npos)
    throw std::runtime_error("Invalid signature encoding");
  std::string bytes;
  auto digit = [](char c) { return c >= 'a' ? c - 'a' + 10 : c - '0'; };
  for (size_t i = 0; i < value.size(); i += 2)
    bytes.push_back(char(16 * digit(value[i]) + digit(value[i + 1])));
  return cfBytes(bytes);
}
inline auto publicKey(std::string_view encoded) {
  if (encoded.size() != 130 || !encoded.starts_with("04"))
    throw std::runtime_error("Invalid public key");
  auto attributes = dictionary();
  CFDictionarySetValue(attributes.get(), kSecAttrKeyType,
                       kSecAttrKeyTypeECSECPrimeRandom);
  CFDictionarySetValue(attributes.get(), kSecAttrKeyClass,
                       kSecAttrKeyClassPublic);
  return Ref(
      SecKeyCreateWithData(decode(encoded).get(), attributes.get(), nullptr));
}
inline auto signingKey() {
  auto attrs = dictionary();
  int bits = 256;
  Ref size(CFNumberCreate(nullptr, kCFNumberIntType, &bits));
  CFDictionarySetValue(attrs.get(), kSecAttrKeyType,
                       kSecAttrKeyTypeECSECPrimeRandom);
  CFDictionarySetValue(attrs.get(), kSecAttrKeySizeInBits, size.get());
#ifndef TG_OWNER_SOFTWARE_TEST
  auto priv = dictionary();
  Ref access(SecAccessControlCreateWithFlags(
      nullptr, kSecAttrAccessibleWhenUnlockedThisDeviceOnly,
      static_cast<SecAccessControlCreateFlags>(
          kSecAccessControlUserPresence | kSecAccessControlPrivateKeyUsage),
      nullptr));
  CFDictionarySetValue(priv.get(), kSecAttrAccessControl, access.get());
  CFDictionarySetValue(attrs.get(), kSecPrivateKeyAttrs, priv.get());
  CFDictionarySetValue(attrs.get(), kSecAttrTokenID,
                       kSecAttrTokenIDSecureEnclave);
#endif
  return Ref(SecKeyCreateRandomKey(attrs.get(), nullptr));
}
inline std::string encodePublic(SecKeyRef key) {
  Ref pub(SecKeyCopyPublicKey(key));
  Ref bytes(SecKeyCopyExternalRepresentation(pub.get(), nullptr));
  return hex(bytes.get());
}
inline std::string payload(std::string_view nonce, std::string_view command) {
  if (nonce.size() != 64 ||
      nonce.find_first_not_of("0123456789abcdef") != nonce.npos ||
      command.empty() || command.size() > 65000 || // multi-chat roster adds
      command.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz -_") !=
          command.npos)
    throw std::runtime_error("Invalid owner request");
  return "tgairlock.owner.v1\n" + std::string(nonce) + "\n" + std::string(command);
}
inline std::string sign(SecKeyRef key, std::string_view nonce,
                        std::string_view command) {
  auto msg = cfBytes(payload(nonce, command));
  Ref sig(SecKeyCreateSignature(key,
                                kSecKeyAlgorithmECDSASignatureMessageX962SHA256,
                                msg.get(), nullptr));
  return hex(sig.get());
}
// Key rotation: the new key proves possession by signing its own public
// key. The owner authorizes the change separately with the current key.
inline std::string rotationPayload(std::string_view pub) {
  return "tgairlock.owner.rotate.v1\n" + std::string(pub);
}
inline bool verifyRotation(std::string_view pub, std::string_view signature) {
  try {
    auto key = publicKey(pub);
    auto bytes = cfBytes(rotationPayload(pub));
    auto sig = decode(signature);
    return SecKeyVerifySignature(
        key.get(), kSecKeyAlgorithmECDSASignatureMessageX962SHA256,
        bytes.get(), sig.get(), nullptr);
  } catch (const std::runtime_error &) {
    return false;
  }
}
class Verifier {
  Ref<SecKeyRef> key;
  std::string nonce;
  uint64_t issued = 0;

public:
  explicit Verifier(std::string_view encoded) : key(publicKey(encoded)) {}
  std::string challenge(uint64_t now) {
    UInt8 random[32];
    if (SecRandomCopyBytes(kSecRandomDefault, sizeof random, random) != 0)
      throw std::runtime_error("No secure randomness");
    Ref bytes(CFDataCreate(nullptr, random, sizeof random));
    nonce = hex(bytes.get());
    issued = now;
    return nonce;
  }
  bool verify(std::string_view command, std::string_view signature,
              uint64_t now) {
    auto value = std::exchange(nonce, {});
    if (value.empty() || now < issued || now - issued >= 60)
      return false;
    try {
      auto bytes = cfBytes(payload(value, command));
      auto sig = decode(signature);
      return SecKeyVerifySignature(
          key.get(), kSecKeyAlgorithmECDSASignatureMessageX962SHA256,
          bytes.get(), sig.get(), nullptr);
    } catch (const std::runtime_error &) {
      return false;
    }
  }
};
} // namespace owner
