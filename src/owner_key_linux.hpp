#pragma once
// Owner signatures on Linux: OpenSSH signatures ("sshsig", see OpenSSH
// PROTOCOL.sshsig and PROTOCOL.u2f), verified in-process with OpenSSL.
//
// The owner signs with `ssh-keygen -Y sign -n tgairlock-owner`, normally with
// a FIDO2 security key (sk-ecdsa or sk-ed25519): the key itself requires a
// physical touch, so an agent running as the owner's user cannot sign. The
// worker rejects any security-key signature without the user-presence flag.
//
// The pinned key is the hex of the OpenSSH public key blob, with a prefix:
//   (none)  security key, touch required
//   uv-     security key, touch and PIN or fingerprint required
//   weak-   ordinary key (ssh-ed25519 or ecdsa-sha2-nistp256): no presence
//           check at all. Only for owners who sign on another machine.
// A signature is the hex of the binary sshsig blob.
#include "digest.hpp"
#include "platform.hpp"
#include <cstdint>
#include <memory>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
namespace owner {
inline constexpr std::string_view sshNamespace = "tgairlock-owner";
// Hex digits allowed for a signature on the wire.
inline constexpr size_t signatureHexLimit = 4096;

namespace ssh {
struct Fail : std::runtime_error {
  Fail() : std::runtime_error("Invalid owner key or signature") {}
};
inline void need(bool ok) {
  if (!ok)
    throw Fail();
}
inline std::string unhex(std::string_view v, size_t limit) {
  need(!v.empty() && v.size() <= limit && v.size() % 2 == 0 &&
       v.find_first_not_of("0123456789abcdef") == v.npos);
  std::string out;
  auto d = [](char c) { return c >= 'a' ? c - 'a' + 10 : c - '0'; };
  for (size_t i = 0; i < v.size(); i += 2)
    out.push_back(char(16 * d(v[i]) + d(v[i + 1])));
  return out;
}
inline std::string hex(std::string_view b) {
  return tg::hexString(reinterpret_cast<const unsigned char *>(b.data()),
                       b.size());
}
// SSH wire format reader.
struct Reader {
  std::string_view rest;
  uint32_t u32() {
    need(rest.size() >= 4);
    auto p = reinterpret_cast<const unsigned char *>(rest.data());
    uint32_t v = uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 |
                 uint32_t(p[2]) << 8 | p[3];
    rest.remove_prefix(4);
    return v;
  }
  uint8_t byte() {
    need(!rest.empty());
    auto v = uint8_t(rest.front());
    rest.remove_prefix(1);
    return v;
  }
  std::string_view raw(size_t n) {
    need(rest.size() >= n);
    auto v = rest.substr(0, n);
    rest.remove_prefix(n);
    return v;
  }
  std::string_view string() { return raw(u32()); }
  void end() { need(rest.empty()); }
};
inline void put32(std::string &o, uint32_t v) {
  for (int s = 24; s >= 0; s -= 8)
    o.push_back(char(v >> s));
}
inline void putString(std::string &o, std::string_view v) {
  put32(o, uint32_t(v.size()));
  o += v;
}
inline std::string mpint(std::string_view bigEndian) {
  while (!bigEndian.empty() && bigEndian.front() == 0)
    bigEndian.remove_prefix(1);
  std::string v;
  if (!bigEndian.empty() && (uint8_t(bigEndian.front()) & 0x80))
    v.push_back(0);
  v += bigEndian;
  return v;
}

using Pkey = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
inline Pkey p256(std::string_view point) {
  need(point.size() == 65 && point.front() == 4);
  std::unique_ptr<OSSL_PARAM_BLD, decltype(&OSSL_PARAM_BLD_free)> b(
      OSSL_PARAM_BLD_new(), OSSL_PARAM_BLD_free);
  need(b && OSSL_PARAM_BLD_push_utf8_string(b.get(), OSSL_PKEY_PARAM_GROUP_NAME,
                                            "prime256v1", 0) &&
       OSSL_PARAM_BLD_push_octet_string(b.get(), OSSL_PKEY_PARAM_PUB_KEY,
                                        point.data(), point.size()));
  std::unique_ptr<OSSL_PARAM, decltype(&OSSL_PARAM_free)> params(
      OSSL_PARAM_BLD_to_param(b.get()), OSSL_PARAM_free);
  std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> ctx(
      EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr), EVP_PKEY_CTX_free);
  EVP_PKEY *key = nullptr;
  need(params && ctx && EVP_PKEY_fromdata_init(ctx.get()) == 1 &&
       EVP_PKEY_fromdata(ctx.get(), &key, EVP_PKEY_PUBLIC_KEY, params.get()) ==
           1);
  return Pkey(key, EVP_PKEY_free);
}
inline Pkey ed25519(std::string_view pk) {
  need(pk.size() == 32);
  auto key = EVP_PKEY_new_raw_public_key(
      EVP_PKEY_ED25519, nullptr,
      reinterpret_cast<const unsigned char *>(pk.data()), pk.size());
  need(key);
  return Pkey(key, EVP_PKEY_free);
}
inline bool verifyRaw(EVP_PKEY *key, const EVP_MD *md, std::string_view sig,
                      std::string_view msg) {
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> c(EVP_MD_CTX_new(),
                                                            EVP_MD_CTX_free);
  return c && EVP_DigestVerifyInit(c.get(), nullptr, md, nullptr, key) == 1 &&
         EVP_DigestVerify(
             c.get(), reinterpret_cast<const unsigned char *>(sig.data()),
             sig.size(), reinterpret_cast<const unsigned char *>(msg.data()),
             msg.size()) == 1;
}
// SSH (mpint r, mpint s) to DER, for OpenSSL.
inline std::string ecdsaDer(std::string_view blob) {
  Reader r{blob};
  auto rv = r.string(), sv = r.string();
  r.end();
  // Canonical positive mpints only, as OpenSSH writes them: non-empty, not
  // negative, and no leading zero byte unless the next byte needs it.
  auto canonical = [](std::string_view m) {
    return !m.empty() && m.size() <= 33 && !(uint8_t(m[0]) & 0x80) &&
           (m[0] != 0 || (m.size() > 1 && (uint8_t(m[1]) & 0x80)));
  };
  need(canonical(rv) && canonical(sv));
  std::unique_ptr<ECDSA_SIG, decltype(&ECDSA_SIG_free)> sig(ECDSA_SIG_new(),
                                                             ECDSA_SIG_free);
  auto br = BN_bin2bn(reinterpret_cast<const unsigned char *>(rv.data()),
                      int(rv.size()), nullptr);
  auto bs = BN_bin2bn(reinterpret_cast<const unsigned char *>(sv.data()),
                      int(sv.size()), nullptr);
  if (!sig || !br || !bs || ECDSA_SIG_set0(sig.get(), br, bs) != 1) {
    BN_free(br);
    BN_free(bs);
    throw Fail();
  }
  unsigned char *der = nullptr;
  int n = i2d_ECDSA_SIG(sig.get(), &der);
  need(n > 0);
  std::string out(reinterpret_cast<char *>(der), size_t(n));
  OPENSSL_free(der);
  return out;
}
inline std::string digest(const EVP_MD *md, std::string_view m) {
  unsigned char out[EVP_MAX_MD_SIZE];
  unsigned n = 0;
  need(EVP_Digest(m.data(), m.size(), out, &n, md, nullptr) == 1);
  return std::string(reinterpret_cast<char *>(out), n);
}

// A pinned owner key: its public key blob and what a signature must prove.
struct Key {
  std::string blob, type;
  bool security = false, userVerified = false;
  Pkey pkey{nullptr, EVP_PKEY_free};
  std::string application;
  explicit Key(std::string_view encoded) {
    bool weak = encoded.starts_with("weak-");
    userVerified = encoded.starts_with("uv-");
    encoded.remove_prefix(weak ? 5 : userVerified ? 3 : 0);
    blob = unhex(encoded, 2048);
    Reader r{blob};
    type = std::string(r.string());
    if (type == "sk-ecdsa-sha2-nistp256@openssh.com" ||
        type == "ecdsa-sha2-nistp256") {
      need(r.string() == "nistp256");
      pkey = p256(r.string());
    } else if (type == "sk-ssh-ed25519@openssh.com" || type == "ssh-ed25519") {
      pkey = ed25519(r.string());
    } else {
      throw Fail();
    }
    security = type.starts_with("sk-");
    if (security)
      application = std::string(r.string());
    r.end();
    // A security key must not be pinned as weak, nor an ordinary key
    // without saying so.
    need(security ? !weak : weak && !userVerified);
  }
  // `blob` is the full sshsig blob; true only for a valid signature of
  // `message` by this key under the tgairlock namespace.
  bool verify(std::string_view sshsig, std::string_view message) const {
    Reader r{sshsig};
    need(r.raw(6) == "SSHSIG" && r.u32() == 1);
    need(r.string() == blob && r.string() == sshNamespace);
    auto reserved = r.string();
    auto hashName = r.string();
    auto sig = r.string();
    r.end();
    const EVP_MD *hashMd = hashName == "sha512"   ? EVP_sha512()
                           : hashName == "sha256" ? EVP_sha256()
                                                  : nullptr;
    need(hashMd != nullptr);
    std::string data = "SSHSIG";
    putString(data, sshNamespace);
    putString(data, reserved);
    putString(data, hashName);
    putString(data, digest(hashMd, message));
    Reader s{sig};
    need(s.string() == type);
    auto value = s.string();
    if (!security) {
      s.end();
      if (type == "ssh-ed25519")
        return value.size() == 64 &&
               verifyRaw(pkey.get(), nullptr, value, data);
      return verifyRaw(pkey.get(), EVP_sha256(), ecdsaDer(value), data);
    }
    auto flags = s.byte();
    auto counter = s.raw(4);
    s.end();
    // 0x01: the user touched the key. 0x04: the user was verified.
    if (!(flags & 0x01) || (userVerified && !(flags & 0x04)))
      return false;
    std::string signedBytes = digest(EVP_sha256(), application);
    signedBytes.push_back(char(flags));
    signedBytes += counter;
    signedBytes += digest(EVP_sha256(), data);
    if (type == "sk-ssh-ed25519@openssh.com")
      return value.size() == 64 &&
             verifyRaw(pkey.get(), nullptr, value, signedBytes);
    return verifyRaw(pkey.get(), EVP_sha256(), ecdsaDer(value), signedBytes);
  }
};
} // namespace ssh

inline std::string payload(std::string_view nonce, std::string_view command) {
  if (nonce.size() != 64 ||
      nonce.find_first_not_of("0123456789abcdef") != nonce.npos ||
      command.empty() || command.size() > 65000 || // multi-chat roster adds
      command.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz -_") !=
          command.npos)
    throw std::runtime_error("Invalid owner request");
  return "tgairlock.owner.v1\n" + std::string(nonce) + "\n" +
         std::string(command);
}
inline std::string rotationPayload(std::string_view pub) {
  return "tgairlock.owner.rotate.v1\n" + std::string(pub);
}
inline bool verifyWith(std::string_view key, std::string_view message,
                       std::string_view signature) {
  try {
    ssh::Key k(key);
    return k.verify(ssh::unhex(signature, signatureHexLimit), message);
  } catch (const std::exception &) {
    return false;
  }
}
// Key rotation: the new key proves possession by signing its own public
// key. The owner authorizes the change separately with the current key.
inline bool verifyRotation(std::string_view pub, std::string_view signature) {
  return verifyWith(pub, rotationPayload(pub), signature);
}
class Verifier {
  ssh::Key key;
  std::string nonce;
  uint64_t issued = 0;

public:
  explicit Verifier(std::string_view encoded) : key(encoded) {}
  std::string challenge(uint64_t now) {
    unsigned char random[32];
    platform::randomBytes(random, sizeof random);
    nonce = tg::hexString(random, sizeof random);
    issued = now;
    return nonce;
  }
  bool verify(std::string_view command, std::string_view signature,
              uint64_t now) {
    auto value = std::exchange(nonce, {});
    if (value.empty() || now < issued || now - issued >= 60)
      return false;
    try {
      return key.verify(ssh::unhex(signature, signatureHexLimit),
                        payload(value, command));
    } catch (const std::exception &) {
      return false;
    }
  }
};

// In-process software signing, used only by the simulation owner terminal
// and tests. Real owners sign with ssh-keygen and a security key.
using SoftwareKey = ssh::Pkey;
inline SoftwareKey signingKey() {
  auto key = EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256");
  if (!key)
    throw std::runtime_error("Owner key operation unavailable");
  return SoftwareKey(key, EVP_PKEY_free);
}
inline std::string softwareBlob(EVP_PKEY *key) {
  unsigned char point[65];
  size_t n = 0;
  if (EVP_PKEY_get_octet_string_param(key, OSSL_PKEY_PARAM_PUB_KEY, point,
                                      sizeof point, &n) != 1 ||
      n != 65)
    throw std::runtime_error("Owner key operation unavailable");
  std::string blob;
  ssh::putString(blob, "ecdsa-sha2-nistp256");
  ssh::putString(blob, "nistp256");
  ssh::putString(blob, {reinterpret_cast<char *>(point), n});
  return blob;
}
inline std::string encodePublic(EVP_PKEY *key) {
  return "weak-" + ssh::hex(softwareBlob(key));
}
inline std::string signMessage(EVP_PKEY *key, std::string_view message) {
  std::string data = "SSHSIG";
  ssh::putString(data, sshNamespace);
  ssh::putString(data, "");
  ssh::putString(data, "sha512");
  ssh::putString(data, ssh::digest(EVP_sha512(), message));
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> c(EVP_MD_CTX_new(),
                                                            EVP_MD_CTX_free);
  size_t n = 0;
  if (!c ||
      EVP_DigestSignInit(c.get(), nullptr, EVP_sha256(), nullptr, key) != 1 ||
      EVP_DigestSign(c.get(), nullptr, &n,
                     reinterpret_cast<const unsigned char *>(data.data()),
                     data.size()) != 1)
    throw std::runtime_error("Owner key operation unavailable");
  std::string der(n, '\0');
  if (EVP_DigestSign(c.get(), reinterpret_cast<unsigned char *>(der.data()), &n,
                     reinterpret_cast<const unsigned char *>(data.data()),
                     data.size()) != 1)
    throw std::runtime_error("Owner key operation unavailable");
  der.resize(n);
  auto p = reinterpret_cast<const unsigned char *>(der.data());
  std::unique_ptr<ECDSA_SIG, decltype(&ECDSA_SIG_free)> sig(
      d2i_ECDSA_SIG(nullptr, &p, long(der.size())), ECDSA_SIG_free);
  if (!sig)
    throw std::runtime_error("Owner key operation unavailable");
  auto bin = [](const BIGNUM *b) {
    std::string v(size_t(BN_num_bytes(b)), '\0');
    BN_bn2bin(b, reinterpret_cast<unsigned char *>(v.data()));
    return v;
  };
  std::string rs;
  ssh::putString(rs, ssh::mpint(bin(ECDSA_SIG_get0_r(sig.get()))));
  ssh::putString(rs, ssh::mpint(bin(ECDSA_SIG_get0_s(sig.get()))));
  std::string inner;
  ssh::putString(inner, "ecdsa-sha2-nistp256");
  ssh::putString(inner, rs);
  std::string out = "SSHSIG";
  ssh::put32(out, 1);
  ssh::putString(out, softwareBlob(key));
  ssh::putString(out, sshNamespace);
  ssh::putString(out, "");
  ssh::putString(out, "sha512");
  ssh::putString(out, inner);
  return ssh::hex(out);
}
inline std::string sign(EVP_PKEY *key, std::string_view nonce,
                        std::string_view command) {
  return signMessage(key, payload(nonce, command));
}
} // namespace owner
