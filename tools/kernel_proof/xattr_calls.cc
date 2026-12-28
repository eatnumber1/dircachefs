// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
#include "tools/kernel_proof/xattr_calls.h"

#include <linux/limits.h>
#include <linux/xattr.h>
#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace dcfs {
namespace {

// A name's prefix, of which each has rules of its own.
constexpr std::string_view kUser = "user.";
constexpr std::string_view kTrusted = "trusted.";
constexpr std::string_view kSecurity = "security.";
constexpr std::string_view kSystem = "system.";

// fs/xattr.c:import_xattr_name
bool IsName(std::string_view name) {
  return !name.empty() && name.size() <= XATTR_NAME_MAX;
}

// What the kernel says where nobody is to know of the xattr: that there is
// none.
int64_t Hidden(bool write) { return write ? -EPERM : -ENODATA; }

// fs/xattr.c:xattr_permission, of a name in "user."
int64_t MayUseUsers(const XattrObject &object, const XattrCaller &caller,
                    bool write) {
  bool directory = S_ISDIR(object.mode);
  bool socket = S_ISSOCK(object.mode) && object.sockets_have_users;
  if (!S_ISREG(object.mode) && !directory && !socket) return Hidden(write);
  bool owners = socket || (directory && (object.mode & S_ISVTX) != 0);
  return write && owners && !caller.owner ? -EPERM : 0;
}

// fs/xattr.c:xattr_permission
int64_t MayUse(const XattrObject &object, const XattrCaller &caller,
               std::string_view name, bool write) {
  if (write && object.unchangeable) return -EPERM;
  if (name.starts_with(kSecurity) || name.starts_with(kSystem)) return 0;
  if (name.starts_with(kTrusted)) return caller.admin ? 0 : Hidden(write);
  if (name.starts_with(kUser)) {
    int64_t refused = MayUseUsers(object, caller, write);
    if (refused != 0) return refused;
  }
  return write ? caller.write_refusal : caller.read_refusal;
}

// fs/xattr.c:xattr_resolve_name
int64_t Resolve(const XattrObject &object, std::string_view name) {
  if (!object.has_xattrs || !object.has_prefix) return -EOPNOTSUPP;
  for (std::string_view prefix : {kUser, kTrusted, kSecurity, kSystem}) {
    if (!name.starts_with(prefix)) continue;
    return name.size() == prefix.size() ? -EINVAL : 0;
  }
  return -EOPNOTSUPP;
}

// What is taken of a file system's own part, as getxattr(2) and listxattr(2)
// have it.
int64_t Read(const XattrBytes &from, size_t room, XattrBytes &to,
             const XattrFate &fate) {
  if (fate.refusal != 0) return fate.refusal;
  if (room != 0 && from.length > room) return -ERANGE;
  if (from.length > 0 && room != 0) to = from;
  return static_cast<int64_t>(from.length);
}

// fs/xattr.c:do_getxattr, listxattr: no caller has room for more than `most`,
// so one that has that much is not told to come with more.
int64_t Told(int64_t answer, size_t room, size_t most) {
  return answer == -ERANGE && room == most ? -E2BIG : answer;
}

// fs/xattr.c:vfs_getxattr
int64_t Get(const XattrObject &object, const XattrCaller &caller,
            std::string_view name, size_t room, XattrBytes &value,
            const XattrFate &fate) {
  int64_t refused = MayUse(object, caller, name, /*write=*/false);
  if (refused != 0) return refused;
  refused = Resolve(object, name);
  if (refused != 0) return refused;
  if (!object.there && fate.refusal == 0) return -ENODATA;
  return Read(object.value, room, value, fate);
}

// The same of setxattr(2) and removexattr(2): `value` is null for the latter.
int64_t Write(XattrObject &object, const XattrBytes *_Nullable value,
              uint32_t flags, const XattrFate &fate) {
  if (fate.refusal != 0) return fate.refusal;
  if (object.there && (flags & XATTR_CREATE) != 0) return -EEXIST;
  if (!object.there && (flags & XATTR_REPLACE) != 0) return -ENODATA;
  object.there = value != nullptr;
  if (value != nullptr) object.value = *value;
  return 0;
}

// Before a change: fs/xattr.c:__vfs_setxattr_locked, __vfs_removexattr_locked,
// security/commoncap.c:cap_inode_setxattr, cap_inode_removexattr
int64_t MayChange(const XattrObject &object, const XattrCaller &caller,
                  std::string_view name) {
  if (object.mount_refusal != 0) return object.mount_refusal;
  int64_t refused = MayUse(object, caller, name, /*write=*/true);
  if (refused != 0) return refused;
  if (name.starts_with(kSecurity) && !caller.admin) return -EPERM;
  return Resolve(object, name);
}

}  // namespace

// fs/xattr.c:do_getxattr
int64_t KernelGetxattr(const XattrObject &object, const XattrCaller &caller,
                       std::string_view name, size_t size, XattrBytes &value,
                       const XattrFate &fate) {
  if (!IsName(name)) return -ERANGE;
  if (size != 0 && fate.no_memory) return -ENOMEM;
  size_t room = std::min(size, size_t{XATTR_SIZE_MAX});
  return Told(Get(object, caller, name, room, value, fate), room,
              XATTR_SIZE_MAX);
}

// fs/xattr.c:setxattr_copy, do_setxattr, __vfs_setxattr_noperm
int64_t KernelSetxattr(XattrObject &object, const XattrCaller &caller,
                       std::string_view name, const XattrBytes &value,
                       uint32_t flags, const XattrFate &fate) {
  constexpr uint32_t kKnown = XATTR_CREATE | XATTR_REPLACE;
  if ((flags & ~kKnown) != 0) return -EINVAL;
  if (!IsName(name)) return -ERANGE;
  if (value.length > XATTR_SIZE_MAX) return -E2BIG;
  if (value.length != 0 && fate.no_memory) return -ENOMEM;
  int64_t refused = MayChange(object, caller, name);
  if (refused != 0) return refused;
  int64_t answer = Write(object, &value, flags, fate);
  // The kernel's own sign for "not here", which it does not tell.
  return answer == -EAGAIN ? -EOPNOTSUPP : answer;
}

// fs/xattr.c:removexattr, vfs_removexattr
int64_t KernelRemovexattr(XattrObject &object, const XattrCaller &caller,
                          std::string_view name, const XattrFate &fate) {
  if (!IsName(name)) return -ERANGE;
  int64_t refused = MayChange(object, caller, name);
  if (refused != 0) return refused;
  return Write(object, nullptr, XATTR_REPLACE, fate);
}

// fs/xattr.c:listxattr, vfs_listxattr
int64_t KernelListxattr(const XattrObject &object, size_t size,
                        XattrBytes &names, const XattrFate &fate) {
  if (size != 0 && fate.no_memory) return -ENOMEM;
  size_t room = std::min(size, size_t{XATTR_LIST_MAX});
  return Told(Read(object.names, room, names, fate), room, XATTR_LIST_MAX);
}

}  // namespace dcfs
