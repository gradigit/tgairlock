#pragma once
#include "platform.hpp"
#include "digest.hpp"
#include "login.hpp"
#include <sys/file.h>

namespace tg {
// Each slot is permanent within an owner-bound reader session. Store the
// revocations in its mandatory marker so a missing record never means allow.
class ReaderAccess {
  std::string path, binding, mask;
  int fd = -1;

  bool validFile() const {
    struct stat st{};
    return !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
           st.st_uid == geteuid() && (st.st_mode & 07777) == 0600 &&
           ipc::noExtendedAcl(path.c_str(), st);
  }
  std::string record() const {
    return "signed-reader-v1/" + mask + "/" + sha256(binding + "/" + mask);
  }
  std::string readRecord() const {
    std::array<char, 128> bytes{};
    auto size = pread(fd, bytes.data(), bytes.size(), 0);
    login::requireValid(size == ssize_t(record().size()));
    return std::string(bytes.data(), size);
  }
  void persist() {
    auto data = record();
    login::requireValid(
        pwrite(fd, data.data(), data.size(), 0) == ssize_t(data.size()) &&
        platform::fullSync(fd) && validFile() && readRecord() == data);
  }

public:
  ReaderAccess(const ReaderAccess &) = delete;
  ReaderAccess(const std::string &directory, const std::string &owner,
               int64_t account, int64_t app, uid_t first, uid_t second,
               const std::vector<login::ChatInput> &entries)
      : path(directory + "/.tgairlock-test-v1"), mask(entries.size(), '0') {
    login::requireValid(!owner.empty() && !entries.empty() &&
                        entries.size() <= 16);
    binding = owner + "/" + std::to_string(account) + "/" +
              std::to_string(app) + "/" + std::to_string(first) + "/" +
              std::to_string(second);
    for (const auto &e : entries)
      binding += "/" + e.alias + "/" + std::to_string(e.peer) + "/" +
                 std::to_string(e.topic) + "/" + std::to_string(e.days) + "/" +
                 std::to_string(e.client);
    binding = sha256(binding);
    bool fresh = login::privateDirectory(directory);
    fd = open(path.c_str(),
              O_RDWR | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW |
                  (fresh ? O_CREAT | O_EXCL : 0),
              0600);
    login::requireValid(fd >= 0);
    try {
      login::requireValid(validFile() && !flock(fd, LOCK_EX | LOCK_NB));
      if (fresh) {
        persist();
      } else {
        auto data = readRecord();
        mask = data.substr(std::string_view("signed-reader-v1/").size(),
                           mask.size());
        login::requireValid(mask.find_first_not_of("01") == mask.npos &&
                            data == record());
      }
    } catch (...) {
      close(fd);
      throw;
    }
  }
  ~ReaderAccess() { close(fd); }
  bool hidden(size_t slot) const { return mask.at(slot) == '1'; }
  void revoke(size_t slot) {
    login::requireValid(validFile() && readRecord() == record());
    mask.at(slot) = '1';
    persist();
  }
  void revokeAll() {
    login::requireValid(validFile() && readRecord() == record());
    mask.assign(mask.size(), '1');
    persist();
  }
};
} // namespace tg
