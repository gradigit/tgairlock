#pragma once
#include <algorithm>
#include <stdexcept>
#include <string>
#include <string_view>
#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>
#else
#include <openssl/evp.h>
#endif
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
// Streaming SHA-256 (CommonCrypto on macOS, OpenSSL elsewhere).
class Sha256 {
#ifdef __APPLE__
  CC_SHA256_CTX ctx;

public:
  Sha256() { CC_SHA256_Init(&ctx); }
  void update(std::string_view bytes) {
    while (!bytes.empty()) {
      auto n = std::min<size_t>(bytes.size(), 1u << 30);
      CC_SHA256_Update(&ctx, bytes.data(), CC_LONG(n));
      bytes.remove_prefix(n);
    }
  }
  std::string hex() {
    unsigned char out[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256_Final(out, &ctx);
    return hexString(out, sizeof out);
  }
#else
  EVP_MD_CTX *ctx;

public:
  Sha256() : ctx(EVP_MD_CTX_new()) {
    if (!ctx || EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1)
      throw std::runtime_error("sha256 unavailable");
  }
  Sha256(const Sha256 &) = delete;
  ~Sha256() { EVP_MD_CTX_free(ctx); }
  void update(std::string_view bytes) {
    if (EVP_DigestUpdate(ctx, bytes.data(), bytes.size()) != 1)
      throw std::runtime_error("sha256 failed");
  }
  std::string hex() {
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned n = 0;
    if (EVP_DigestFinal_ex(ctx, out, &n) != 1)
      throw std::runtime_error("sha256 failed");
    return hexString(out, n);
  }
#endif
};
inline std::string sha256(std::string_view bytes) {
  Sha256 h;
  h.update(bytes);
  return h.hex();
}
} // namespace tg
