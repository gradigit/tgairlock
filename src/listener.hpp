#pragma once
#include "access.hpp"
#include "ipc.hpp"
#include <fcntl.h>
#include <sys/file.h>
namespace ipc {
// Never remove an unrelated socket. Keep the locked inode record open for the
// listener lifetime. Only isolated listeners allow group traversal of their
// socket directory.
class Listener {
  int lock = -1;
  int fd = -1;
  static constexpr uint64_t magic = 0x74676d6370000001ULL;
  static constexpr uint64_t unbound = 0x74676d6370000002ULL;
  struct Identity {
    uint64_t marker;
    dev_t dev;
    ino_t ino;
  };
  bool persist(const Identity &value) const {
    return pwrite(lock, &value, sizeof value, 0) == sizeof value &&
           !fsync(lock);
  }

public:
  Listener() = default;
  Listener(const Listener &) = delete;
  Listener &operator=(const Listener &) = delete;
  ~Listener() {
    if (fd >= 0)
      close(fd);
    if (lock >= 0)
      close(lock);
  }
  int start(const std::string &path, bool isolated = false) {
    auto addr = address(path);
    struct stat st{};
    auto parent = path.substr(0, path.rfind('/'));
    if (!addr || lstat(parent.c_str(), &st) || !S_ISDIR(st.st_mode) ||
        st.st_uid != geteuid() || !noExtendedAcl(parent.c_str(), st) ||
        (isolated ? ((st.st_mode & 07777) != 0710 || !geteuid() || !getegid() ||
                     st.st_gid != getegid())
                  : (st.st_mode & 07777) != 0700))
      return -1;
    auto record = path + ".lock";
    int flags = O_CLOEXEC | O_NOFOLLOW | O_RDWR | O_NONBLOCK;
    lock = open(record.c_str(), flags | O_CREAT | O_EXCL, 0600);
    const bool created = lock >= 0;
    if (!created && errno == EEXIST)
      lock = open(record.c_str(), flags);
    if (lock < 0 || fstat(lock, &st) || !S_ISREG(st.st_mode) ||
        st.st_uid != geteuid() || st.st_nlink != 1 || (st.st_mode & 0077) ||
        !noExtendedAcl(record.c_str(), st) || flock(lock, LOCK_EX | LOCK_NB))
      return -1;
    // A failed first bind must not leave an empty record that blocks all
    // future starts. An unbound record can never authorize socket removal.
    Identity prev{unbound, 0, 0};
    if (created) {
      if (!persist(prev))
        return -1;
    } else if (st.st_size != sizeof prev ||
               pread(lock, &prev, sizeof prev, 0) != sizeof prev ||
               (prev.marker != magic &&
                (prev.marker != unbound || prev.dev || prev.ino))) {
      return -1;
    }
    if (lstat(path.c_str(), &st) == 0) {
      if (!S_ISSOCK(st.st_mode) || st.st_uid != geteuid() ||
          prev.marker != magic || prev.dev != st.st_dev ||
          prev.ino != st.st_ino)
        return -1;
      int probe = socket(AF_UNIX, SOCK_STREAM, 0);
      if (probe < 0)
        return -1;
      bool stale = connect(probe, (sockaddr *)&*addr, sizeof *addr) < 0 &&
                   errno == ECONNREFUSED;
      close(probe);
      if (!stale || unlink(path.c_str()))
        return -1;
    } else if (errno != ENOENT)
      return -1;
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0 || bind(fd, (sockaddr *)&*addr, sizeof *addr) ||
        lstat(path.c_str(), &st))
      return -1;
    if (!S_ISSOCK(st.st_mode) || st.st_uid != geteuid() ||
        !noExtendedAcl(path.c_str(), st) ||
        (isolated && (st.st_gid != getegid() || chmod(path.c_str(), 0660))))
      return -1;
    Identity now{magic, st.st_dev, st.st_ino};
    if (!persist(now) || listen(fd, 16))
      return -1;
    return fd;
  }
};
} // namespace ipc
