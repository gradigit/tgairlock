#pragma once
#include <CommonCrypto/CommonDigest.h>
#include <string>
#include <string_view>
namespace tg {
inline std::string hexString(const unsigned char *bytes, size_t count) {
  std::string out;
  out.reserve(count * 2);
  for (size_t i = 0; i < count; ++i) {
    out += "0123456789abcdef"[bytes[i] >> 4];
    out += "0123456789abcdef"[bytes[i] & 15];
  }
  return out;
}
inline std::string sha256(std::string_view bytes) {
  unsigned char hash[CC_SHA256_DIGEST_LENGTH];
  CC_SHA256(bytes.data(), static_cast<CC_LONG>(bytes.size()), hash);
  return hexString(hash, sizeof hash);
}
} // namespace tg
