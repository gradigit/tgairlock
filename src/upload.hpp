#pragma once
#include "attachment_budget.hpp"
#include "digest.hpp"
#include "platform.hpp"
#include "policy.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
namespace tg {
// Owned by one connection. No file system or remote URL resolution.
class Upload {
  struct Buffer {
    StagedBytes reservation;
    Scope scope;
    std::string token, name, digest, bytes;
    Id expires, total;
  };
  std::optional<Buffer> active;
  static bool lowercaseHex(std::string_view s) {
    return s.find_first_not_of("0123456789abcdef") == s.npos;
  }

public:
  static bool validName(std::string_view s) {
    if (s.empty() || s.size() > 128 || s.front() == '.' || s.front() == ' ' ||
        s.back() == ' ' || s.back() == '.' || s.find("..") != s.npos)
      return false;
    for (unsigned char c : s)
      if (c < 32 || c == 127 || c == '/' || c == '\\' || c == ':')
        return false;
    // Reject invisible directional controls used to disguise extensions.
    return !s.contains("\xe2\x80") && !s.contains("\xe2\x81") &&
           !s.contains("\xef\xbb\xbf");
  }

private:
  bool matches(Scope scope, Id now, std::string_view token) {
    if (active && active->expires <= now)
      active.reset();
    return active && now && active->scope == scope && active->token == token;
  }

public:
  void sweep(Id now, std::optional<Scope> revoked = {}) {
    if (active && (active->expires <= now || active->scope == revoked))
      active.reset();
  }
  bool buffered() const { return active.has_value(); }
  struct Progress {
    std::string token;
    size_t offset;
    bool complete;
  };
  std::optional<Progress> append(Scope scope, Id now, std::string_view token,
                                 std::string_view name, Id total,
                                 std::string_view digest, Id offset,
                                 std::string_view chunk) {
    if (!now || now > INT64_MAX || !total || total > 10 * 1024 * 1024 ||
        offset >= total || chunk.empty() || chunk.size() > 512 * 1024 ||
        chunk.size() % 2 || chunk.size() / 2 > total - offset ||
        !lowercaseHex(chunk) || !validName(name) || digest.size() != 64 ||
        !lowercaseHex(digest))
      return {};
    if (token.empty()) {
      if (offset)
        return {};
      // Starting a new file replaces this connection's prior token.
      active.reset();
      StagedBytes reservation;
      if (!reservation.acquire(total))
        return {};
      unsigned char random[24];
      platform::randomBytes(random, sizeof random);
      active.emplace(Buffer{std::move(reservation),
                            scope,
                            hexString(random, sizeof random),
                            std::string(name),
                            std::string(digest),
                            {},
                            now + 300,
                            total});
      active->bytes.reserve(total);
    } else if (!matches(scope, now, token) || active->name != name ||
               active->digest != digest || active->total != total ||
               active->bytes.size() != offset)
      return {};
    auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    auto &b = *active;
    for (size_t i = 0; i < chunk.size(); i += 2)
      b.bytes.push_back(char(digit(chunk[i]) * 16 + digit(chunk[i + 1])));
    const bool done = b.bytes.size() == total;
    if (done && sha256(b.bytes) != b.digest) {
      active.reset();
      return {};
    }
    return Progress{b.token, b.bytes.size(), done};
  }
  bool attach(Action &a, std::string_view token, Id now) {
    if (!matches(a.task.scope, now, token) ||
        active->bytes.size() != active->total)
      return false;
    a.task.upload = true;
    a.file_name = active->name;
    a.bytes = active->bytes;
    return true;
  }
};
} // namespace tg
