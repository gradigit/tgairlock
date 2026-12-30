#pragma once
// The few calls that differ between macOS and Linux. Everything else in the
// worker is plain POSIX.
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#ifdef __APPLE__
#include <stdlib.h>
#include <sys/un.h>
#else
#include <sys/file.h>
#include <sys/random.h>
#endif

// Real temporary folder (macOS /tmp is a symlink, which state checks refuse).
#ifdef __APPLE__
#define TG_TMP "/private/tmp"
#else
#define TG_TMP "/tmp"
#endif

namespace platform {
// UID of the process at the other end of a connected Unix socket.
inline bool peerUid(int fd, uid_t &uid) {
#ifdef __APPLE__
  gid_t gid;
  return getpeereid(fd, &uid, &gid) == 0;
#else
  ucred cred{};
  socklen_t size = sizeof cred;
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &size) != 0 ||
      size != sizeof cred)
    return false;
  uid = cred.uid;
  return true;
#endif
}

// Process ID at the other end of a connected Unix socket (when it connected).
inline bool peerPid(int fd, pid_t &pid) {
#ifdef __APPLE__
  socklen_t size = sizeof pid;
  return getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &size) == 0 &&
         size == sizeof pid;
#else
  ucred cred{};
  socklen_t size = sizeof cred;
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &size) != 0 ||
      size != sizeof cred)
    return false;
  pid = cred.pid;
  return true;
#endif
}

// Cryptographically secure random bytes; aborts rather than return weak ones.
inline void randomBytes(void *out, size_t n) {
#ifdef __APPLE__
  arc4random_buf(out, n);
#else
  auto p = static_cast<unsigned char *>(out);
  while (n) {
    auto got = getrandom(p, n, 0);
    if (got < 0) {
      if (errno == EINTR)
        continue;
      abort();
    }
    p += got;
    n -= size_t(got);
  }
#endif
}

// Monotonic nanoseconds that keep counting while the machine sleeps, so
// expiry and stale-feed limits include suspended time.
inline uint64_t continuousNanos() {
#ifdef __APPLE__
  return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
#else
  timespec t{};
  clock_gettime(CLOCK_BOOTTIME, &t);
  return uint64_t(t.tv_sec) * 1000000000u + uint64_t(t.tv_nsec);
#endif
}

// Flush a file to stable storage (macOS fsync alone stops at the drive cache).
inline bool fullSync(int fd) {
#ifdef __APPLE__
  return fcntl(fd, F_FULLFSYNC) == 0;
#else
  return fsync(fd) == 0;
#endif
}

// Exclusive, non-blocking lock taken right after open (macOS O_EXLOCK).
// Returns -1 with errno EWOULDBLOCK if someone else holds it.
#ifdef __APPLE__
constexpr int exclusiveOpenFlag = O_EXLOCK;
inline int lockAfterOpen(int fd) { return fd; }
#else
constexpr int exclusiveOpenFlag = 0;
inline int lockAfterOpen(int fd) {
  if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB) == 0)
    return fd;
  int saved = errno;
  close(fd);
  errno = saved;
  return -1;
}
#endif
} // namespace platform
