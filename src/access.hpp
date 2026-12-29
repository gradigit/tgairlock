#pragma once
#include <cerrno>
#include <initializer_list>
#include <sys/stat.h>
#ifdef __APPLE__
#include <sys/acl.h>
#else
#include <sys/xattr.h>
#endif
namespace ipc {
// True when nobody beyond owner, group and other was granted access: no
// extended ACL. Also checks the path still names the object whose owner
// and mode the caller validated.
inline bool noExtendedAcl(const char *path, const struct stat &expected) {
#ifdef __APPLE__
  // Darwin reports ENOENT for a missing extended ACL.
  auto acl = acl_get_file(path, ACL_TYPE_EXTENDED);
  if (acl) {
    acl_free(acl);
    return false;
  }
  if (errno != ENOENT)
    return false;
#else
  // Linux keeps POSIX ACLs in these attributes (default ACLs on folders);
  // any value means extra entries. lgetxattr does not follow a link.
  for (auto name : {"system.posix_acl_access", "system.posix_acl_default"}) {
    auto n = lgetxattr(path, name, nullptr, 0);
    if (n >= 0 || (errno != ENODATA && errno != ENOTSUP))
      return false;
  }
#endif
  struct stat current{};
  return !lstat(path, &current) && current.st_dev == expected.st_dev &&
         current.st_ino == expected.st_ino &&
         current.st_uid == expected.st_uid &&
         current.st_gid == expected.st_gid &&
         current.st_mode == expected.st_mode;
}
} // namespace ipc
