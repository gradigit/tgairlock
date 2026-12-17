#pragma once
#include <cerrno>
#include <sys/acl.h>
#include <sys/stat.h>
namespace ipc {
// Darwin reports ENOENT for a missing extended ACL. Check the path exists
// and still names the object whose owner and mode the caller validated.
inline bool noExtendedAcl(const char *path, const struct stat &expected) {
  auto acl = acl_get_file(path, ACL_TYPE_EXTENDED);
  if (acl) {
    acl_free(acl);
    return false;
  }
  struct stat current{};
  return errno == ENOENT && !lstat(path, &current) &&
         current.st_dev == expected.st_dev &&
         current.st_ino == expected.st_ino &&
         current.st_uid == expected.st_uid &&
         current.st_gid == expected.st_gid &&
         current.st_mode == expected.st_mode;
}
} // namespace ipc
