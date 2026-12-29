#pragma once
#include "access.hpp"
#include "platform.hpp"
#include "upload.hpp"
#include <array>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

namespace tg {
// The worker owns the private root. Never infer ownership from a filename.
// Record both inodes before writing any payload. Hold the file lock until
// TDLib has finished consuming the upload, including uncertain handoffs.
class StagedFile {
#ifdef __APPLE__
  static constexpr auto attribute = "local.tgairlock.staging.v1";
  static int setMarker(int fd, const void *v, size_t n) {
    return fsetxattr(fd, attribute, v, n, 0, XATTR_CREATE);
  }
  static ssize_t getMarker(int fd, void *v, size_t n) {
    return fgetxattr(fd, attribute, v, n, 0, 0);
  }
  static constexpr int noMarker = ENOATTR;
#else
  static constexpr auto attribute = "user.tgairlock.staging.v1";
  static int setMarker(int fd, const void *v, size_t n) {
    return fsetxattr(fd, attribute, v, n, XATTR_CREATE);
  }
  static ssize_t getMarker(int fd, void *v, size_t n) {
    return fgetxattr(fd, attribute, v, n);
  }
  static constexpr int noMarker = ENODATA;
#endif
  using Stamp = std::array<uint64_t, 3>;
  struct Fd {
    int value = -1;
    explicit Fd(int fd = -1) : value(fd) {}
    Fd(const Fd &) = delete;
    ~Fd() {
      if (value >= 0)
        close(value);
    }
  };
  Fd parent, file;
  std::string folder, name;
  static void check(bool ok) {
    if (!ok)
      throw std::runtime_error("private staging unavailable");
  }
  static bool valid(const struct stat &s, mode_t type) {
    return (s.st_mode & S_IFMT) == type && s.st_uid == geteuid() &&
           !(s.st_mode & 0077);
  }
  static Stamp stamp(int dir, int fd) {
    struct stat d{}, f{};
    check(fstat(dir, &d) == 0 && fstat(fd, &f) == 0 && valid(d, S_IFDIR) &&
          valid(f, S_IFREG) && f.st_nlink == 1 && f.st_dev == d.st_dev);
    return {uint64_t(d.st_dev), d.st_ino, f.st_ino};
  }
  static bool removeExact(int dir, int fd, const char *name) noexcept {
    struct stat current{}, held{};
    return fstat(fd, &held) == 0 &&
           fstatat(dir, name, &current, AT_SYMLINK_NOFOLLOW) == 0 &&
           held.st_dev == current.st_dev && held.st_ino == current.st_ino &&
           held.st_nlink == 1 && unlinkat(dir, name, 0) == 0;
  }
  template <class Visit> static void entries(int dir, Visit visit) {
    int copy = dup(dir);
    check(copy >= 0);
    std::unique_ptr<DIR, decltype(&closedir)> stream(fdopendir(copy), closedir);
    if (!stream) {
      close(copy);
      check(false);
    }
    for (;;) {
      errno = 0;
      auto entry = readdir(stream.get());
      if (!entry) {
        check(errno == 0);
        break;
      }
      std::string n = entry->d_name;
      if (n != "." && n != "..")
        visit(n);
    }
  }

public:
  std::string path;
  ~StagedFile() {
    if (file.value >= 0)
      removeExact(parent.value, file.value, name.c_str());
    if (!folder.empty())
      rmdir(folder.c_str());
  }
  static void validateRoot(const std::string &root) {
    struct stat st{};
    check(!root.empty() && root.front() == '/' && !root.contains(char(0)) &&
          lstat(root.c_str(), &st) == 0 && valid(st, S_IFDIR) &&
          (st.st_mode & 07777) == 0700 && ipc::noExtendedAcl(root.c_str(), st));
  }
  void validatePaths(const std::string &root, size_t size) const {
    validateRoot(root);
    struct stat dir{}, data{};
    check(fstat(parent.value, &dir) == 0 && valid(dir, S_IFDIR) &&
          (dir.st_mode & 07777) == 0700 &&
          ipc::noExtendedAcl(folder.c_str(), dir) &&
          fstat(file.value, &data) == 0 && valid(data, S_IFREG) &&
          (data.st_mode & 07777) == 0400 && data.st_nlink == 1 &&
          data.st_size == off_t(size) &&
          ipc::noExtendedAcl(path.c_str(), data));
  }
  void verify(const std::string &root, std::string_view approved) const {
    validatePaths(root, approved.size());
    std::array<char, 65536> buffer;
    size_t offset = 0;
    while (offset < approved.size()) {
      auto n = pread(file.value, buffer.data(), buffer.size(), off_t(offset));
      if (n < 0 && errno == EINTR)
        continue;
      check(n > 0 && approved.substr(offset, size_t(n)) ==
                         std::string_view(buffer.data(), size_t(n)));
      offset += size_t(n);
    }
    validatePaths(root, approved.size());
  }
  void writeBytes(const std::string &root, const std::string &basename,
                  std::string_view data) {
    check(parent.value < 0 && file.value < 0 && Upload::validName(basename) &&
          !data.empty() && data.size() <= 10485760);
    validateRoot(root);
    std::string temp = root + "/stage-XXXXXX";
    check(mkdtemp(temp.data()) != nullptr);
    folder = std::move(temp);
    parent.value =
        open(folder.c_str(), O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC);
    check(parent.value >= 0);
    name = basename;
    path = folder + "/" + name;
    file.value = platform::lockAfterOpen(
        openat(parent.value, name.c_str(),
               O_RDWR | O_CREAT | O_EXCL | platform::exclusiveOpenFlag |
                   O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC,
               0600));
    check(file.value >= 0);
    auto marker = stamp(parent.value, file.value);
    check(setMarker(file.value, marker.data(), sizeof marker) == 0 &&
          fchmod(file.value, 0400) == 0);
    validatePaths(root, 0);
    while (!data.empty()) {
      auto count = write(file.value, data.data(), data.size());
      if (count < 0 && errno == EINTR)
        continue;
      check(count > 0);
      data.remove_prefix(count);
    }
  }
  static void recover(const std::string &root) {
    if (root.empty())
      return;
    validateRoot(root);
    Fd base(
        open(root.c_str(), O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC));
    check(base.value >= 0);
    entries(base.value, [&](const std::string &folder) {
      if (!folder.starts_with("stage-") || folder.size() != 12)
        return;
      struct stat d{};
      if (fstatat(base.value, folder.c_str(), &d, AT_SYMLINK_NOFOLLOW) ||
          !valid(d, S_IFDIR))
        return;
      Fd dir(openat(base.value, folder.c_str(),
                    O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC));
      check(dir.value >= 0);
      bool removed = false;
      entries(dir.value, [&](const std::string &name) {
        struct stat f{};
        if (fstatat(dir.value, name.c_str(), &f, AT_SYMLINK_NOFOLLOW) ||
            !valid(f, S_IFREG) || f.st_nlink != 1)
          return;
        Fd fd(platform::lockAfterOpen(openat(
            dir.value, name.c_str(),
            O_RDONLY | platform::exclusiveOpenFlag | O_NONBLOCK | O_NOFOLLOW |
                O_CLOEXEC)));
        if (fd.value < 0 && (errno == EWOULDBLOCK || errno == ENOENT))
          return;
        check(fd.value >= 0);
        Stamp marker{};
        auto n = getMarker(fd.value, marker.data(), sizeof marker);
        if (n < 0 && errno == noMarker)
          return;
        check(n == sizeof marker && marker == stamp(dir.value, fd.value));
        check(removeExact(dir.value, fd.value, name.c_str()));
        removed = true;
      });
      if (removed && unlinkat(base.value, folder.c_str(), AT_REMOVEDIR))
        check(errno == ENOTEMPTY || errno == ENOENT);
    });
  }
};
} // namespace tg
