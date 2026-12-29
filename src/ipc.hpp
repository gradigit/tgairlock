#pragma once
#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <optional>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <unistd.h>
#include "platform.hpp"

namespace ipc {
constexpr size_t limit = 1 << 20;
inline bool transfer(int fd, char *data, size_t n, bool sending) {
  while (n) {
    auto count = sending ? send(fd, data, n, 0) : recv(fd, data, n, 0);
    if (count < 0 && errno == EINTR)
      continue;
    if (count <= 0)
      return false;
    data += count;
    n -= count;
  }
  return true;
}
inline std::optional<std::string> frame(int fd, size_t maximum = limit) {
  uint32_t n;
  if (!transfer(fd, reinterpret_cast<char *>(&n), 4, false))
    return {};
  n = ntohl(n);
  if (!n || n > maximum)
    return {};
  std::string s(n, 0);
  if (!transfer(fd, s.data(), n, false))
    return {};
  return s;
}
// macOS local streams can still block a sendmsg with MSG_DONTWAIT.
// Configure the descriptor once and sleep on idle reads without the barrier.
inline bool nonblocking(int fd) {
  int flags = fcntl(fd, F_GETFL);
  return flags != -1 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) != -1;
}
// Agent sockets accept pipelined requests. Read the common header and
// payload together, retaining any bytes belonging to later requests.
class Requests {
  char bytes[8192];
  size_t begin = 0, end = 0;
  static ssize_t receive(int fd, char *output, size_t size) {
    for (;;) {
      auto n = recv(fd, output, size, 0);
      if (n >= 0)
        return n;
      if (errno == EINTR)
        continue;
      if (errno != EAGAIN && errno != EWOULDBLOCK)
        return -1;
      pollfd peer{fd, POLLIN, 0};
      int rc;
      do {
        rc = poll(&peer, 1, -1);
      } while (rc < 0 && errno == EINTR);
      if (rc <= 0 || !(peer.revents & POLLIN))
        return -1;
    }
  }

public:
  bool read(int fd, std::string &body) {
    if (end - begin < sizeof(uint32_t)) {
      if (begin != end)
        std::memmove(bytes, bytes + begin, end - begin);
      end -= begin;
      begin = 0;
      do {
        auto n = receive(fd, bytes + end, sizeof bytes - end);
        if (n <= 0)
          return false;
        end += size_t(n);
      } while (end < sizeof(uint32_t));
    }
    uint32_t length;
    std::memcpy(&length, bytes + begin, sizeof length);
    begin += sizeof length;
    length = ntohl(length);
    if (!length || length > limit)
      return false;
    size_t copied = std::min<size_t>(length, end - begin);
    body.assign(bytes + begin, copied);
    begin += copied;
    if (copied == length)
      return true;
    body.resize(length);
    while (copied < length) {
      auto n = receive(fd, body.data() + copied, length - copied);
      if (n <= 0)
        return false;
      copied += size_t(n);
    }
    return true;
  }
};

// The caller holds the delivery barrier through the final byte. Never wait
// indefinitely for a client to drain a partial frame or renew the deadline.
inline bool deliver(int fd, std::string &body) {
  if (body.empty() || body.size() > limit)
    return false;
  using namespace std::chrono;
  auto deadline = steady_clock::now() + milliseconds(50);
  uint32_t header = htonl(uint32_t(body.size()));
  iovec parts[] = {{&header, sizeof header}, {body.data(), body.size()}};
  msghdr msg{};
  msg.msg_iov = parts;
  msg.msg_iovlen = 2;
  for (;;) {
    auto n = sendmsg(fd, &msg, MSG_DONTWAIT);
    if (n > 0) {
      size_t used = size_t(n);
      while (msg.msg_iovlen && used >= msg.msg_iov->iov_len) {
        used -= msg.msg_iov->iov_len;
        ++msg.msg_iov;
        --msg.msg_iovlen;
      }
      if (!msg.msg_iovlen)
        return true;
      msg.msg_iov->iov_base = static_cast<char *>(msg.msg_iov->iov_base) + used;
      msg.msg_iov->iov_len -= used;
    } else if (n == 0 ||
               (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) {
      return false;
    }
    auto remaining = deadline - steady_clock::now();
    if (remaining <= steady_clock::duration::zero())
      return false;
    if (n < 0 && errno != EINTR) {
      pollfd peer{fd, POLLOUT, 0};
      auto rc = poll(&peer, 1, int(ceil<milliseconds>(remaining).count()));
      if (rc < 0 && errno == EINTR)
        continue;
      if (rc <= 0 || !(peer.revents & POLLOUT) ||
          steady_clock::now() >= deadline)
        return false;
    }
  }
}
// Only the bridge has a strict one-request/one-response channel. At a
// request boundary the only healthy result is an empty, still open socket.
// Unexpected queued data, EOF and socket errors require a fresh handshake.
inline bool idleChannel(int fd) {
  char byte;
  ssize_t n;
  do {
    n = recv(fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
  } while (n < 0 && errno == EINTR);
  return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
}
// Bridge only. Exactly one outstanding request allows one receive for
// the common case. The view includes the added stdio newline and is valid
// until the next read. Use frame() on pipelined streams.
class ReplyLine {
  char bytes[16384 + 5];
  std::string large;

public:
  std::string_view read(int fd) {
    ssize_t n;
    do {
      n = recv(fd, bytes, sizeof bytes - 1, 0);
    } while (n < 0 && errno == EINTR);
    if (n <= 0)
      return {};
    size_t used = size_t(n);
    uint32_t size;
    if (used < sizeof size) {
      if (!transfer(fd, bytes + used, sizeof size - used, false))
        return {};
      used = sizeof size;
    }
    std::memcpy(&size, bytes, sizeof size);
    size = ntohl(size);
    used -= sizeof size;
    if (!size || size > limit || used > size)
      return {};
    char *body = bytes + sizeof size;
    if (size > sizeof bytes - sizeof size - 1) {
      large.resize(size + 1);
      std::memcpy(large.data(), body, used);
      body = large.data();
    }
    if (!transfer(fd, body + used, size - used, false))
      return {};
    body[size] = '\n';
    return {body, size + 1};
  }
};
inline bool sendFrame(int fd, std::string &s, size_t maximum = limit) {
  if (s.empty() || s.size() > maximum)
    return false;
  auto n = htonl(static_cast<uint32_t>(s.size()));
  iovec parts[] = {{&n, sizeof n}, {s.data(), s.size()}};
  ssize_t written;
  do {
    written = writev(fd, parts, 2);
  } while (written < 0 && errno == EINTR);
  if (written <= 0)
    return false;
  size_t used = written;
  if (used < sizeof n &&
      !transfer(fd, reinterpret_cast<char *>(&n) + used, sizeof n - used, true))
    return false;
  size_t sent = used < sizeof n ? 0 : used - sizeof n;
  return transfer(fd, s.data() + sent, s.size() - sent, true);
}
inline std::optional<uid_t> parseUid(std::string_view value) {
  uid_t uid{};
  if (value.empty() || value.front() == '0')
    return {};
  auto result = std::from_chars(value.data(), value.data() + value.size(), uid);
  if (result.ec != std::errc{} || result.ptr != value.data() + value.size() ||
      uid > INT32_MAX)
    return {};
  return uid;
}
inline bool peerIs(int fd, uid_t expected) {
  uid_t uid;
  return platform::peerUid(fd, uid) && uid == expected;
}
inline std::optional<sockaddr_un> address(std::string path) {
  sockaddr_un a{};
  if (path.empty() || path.front() != '/' || path.size() >= sizeof a.sun_path)
    return {};
  a.sun_family = AF_UNIX;
  memcpy(a.sun_path, path.c_str(), path.size() + 1);
  return a;
}
} // namespace ipc
