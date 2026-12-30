#pragma once
#include "ipc.hpp"
#ifdef __APPLE__
#include <Security/Security.h>
#include <bsm/audit.h>
#endif

namespace ipc {
inline bool validHash(std::string_view digest) {
  return digest.size() == 40 &&
         digest.find_first_not_of("0123456789abcdef") == digest.npos;
}

#ifdef __APPLE__
// Validate the connected process before sending even the MCP initialization.
// Do not resolve a reusable PID or ask the server to identify its own build.
inline bool workerCode(int fd, std::string_view digest) {
  audit_token_t token{};
  socklen_t size = sizeof token;
  if (!validHash(digest) ||
      getsockopt(fd, SOL_LOCAL, LOCAL_PEERTOKEN, &token, &size) ||
      size != sizeof token)
    return false;
  auto data =
      CFDataCreate(nullptr, reinterpret_cast<const UInt8 *>(&token), size);
  if (!data)
    return false;
  const void *keys[] = {kSecGuestAttributeAudit};
  const void *values[] = {data};
  auto attributes = CFDictionaryCreate(nullptr, keys, values, 1,
                                       &kCFTypeDictionaryKeyCallBacks,
                                       &kCFTypeDictionaryValueCallBacks);
  CFRelease(data);
  if (!attributes)
    return false;
  SecCodeRef peer = nullptr;
  auto status = SecCodeCopyGuestWithAttributes(nullptr, attributes,
                                               kSecCSDefaultFlags, &peer);
  CFRelease(attributes);
  if (status != errSecSuccess || !peer)
    return false;
  auto expression =
      CFStringCreateWithFormat(nullptr, nullptr, CFSTR("cdhash H\"%.*s\""),
                               int(digest.size()), digest.data());
  SecRequirementRef requirement = nullptr;
  bool valid = expression &&
               SecRequirementCreateWithString(expression, kSecCSDefaultFlags,
                                              &requirement) == errSecSuccess &&
               requirement &&
               SecCodeCheckValidity(peer, kSecCSDefaultFlags, requirement) ==
                   errSecSuccess;
  if (requirement)
    CFRelease(requirement);
  if (expression)
    CFRelease(expression);
  CFRelease(peer);
  return valid;
}
#else
// Linux has no code-signing identity for a socket peer (/proc/PID/exe can be
// changed by the process itself), so a pinned build hash cannot be checked.
// Clients refuse --worker-cdhash when parsing (canPinBuild); the worker's
// UID is the check.
inline bool workerCode(int, std::string_view) { return false; }
#endif
#ifdef __APPLE__
inline constexpr bool canPinBuild = true;
#else
inline constexpr bool canPinBuild = false;
#endif
enum class Connection { ready, unavailable, rejected };
inline Connection connectWorker(int fd, const sockaddr_un &addr, uid_t service,
                                std::string_view digest) {
  struct stat before{}, after{};
  if (lstat(addr.sun_path, &before))
    return errno == ENOENT ? Connection::unavailable : Connection::rejected;
  if (!S_ISSOCK(before.st_mode) || before.st_nlink != 1 ||
      before.st_uid != service)
    return Connection::rejected;
  if (connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof addr))
    return errno == ENOENT || errno == ECONNREFUSED ? Connection::unavailable
                                                    : Connection::rejected;
  if (!peerIs(fd, service) || lstat(addr.sun_path, &after) ||
      before.st_dev != after.st_dev || before.st_ino != after.st_ino ||
      before.st_mode != after.st_mode || after.st_nlink != 1 ||
      after.st_uid != service || (!digest.empty() && !workerCode(fd, digest)))
    return Connection::rejected;
  return Connection::ready;
}
} // namespace ipc
