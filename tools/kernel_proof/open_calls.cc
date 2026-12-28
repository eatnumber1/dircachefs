// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
#include "tools/kernel_proof/open_calls.h"

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstdint>

namespace dcfs {
namespace {

// include/linux/errno.h: EOPENSTALE, which the kernel keeps to itself.
constexpr int64_t kOpenStale = 518;
// include/uapi/asm-generic/fcntl.h: O_LARGEFILE, which the C library has as 0.
constexpr uint32_t kLargeFile = 00100000;
// include/linux/fcntl.h: VALID_OPEN_FLAGS, without the three that are assumed
// not to be there. An O_SYNC is O_DSYNC and one bit more.
constexpr uint32_t kKnown = O_ACCMODE | O_EXCL | O_NOCTTY | O_TRUNC | O_APPEND |
                            O_NONBLOCK | O_SYNC | O_ASYNC | O_DIRECT |
                            kLargeFile | O_DIRECTORY | O_NOFOLLOW | O_NOATIME |
                            O_CLOEXEC | O_PATH;
constexpr uint32_t kOfPath = O_DIRECTORY | O_NOFOLLOW | O_PATH | O_CLOEXEC;

struct Access {
  bool read;
  bool write;
};

// fs/open.c:build_open_how, build_open_flags
uint32_t FlagsOf(uint32_t flags) {
  flags = (flags | kLargeFile) & kKnown;
  if ((flags & O_PATH) != 0) flags &= kOfPath;
  // Of O_SYNC, the bit that is not O_DSYNC's asks for both.
  if ((flags & uint32_t{O_SYNC & ~O_DSYNC}) != 0) flags |= O_DSYNC;
  return flags;
}

// The rights that an open asks for: include/linux/fs.h:ACC_MODE, and
// fs/open.c:build_open_flags. O_ACCMODE itself, 3, asks for both, and gives
// neither.
Access AskedOf(uint32_t flags) {
  uint32_t mode = flags & O_ACCMODE;
  return {.read = mode != O_WRONLY,
          .write = mode != O_RDONLY || (flags & O_TRUNC) != 0};
}

// fs/namei.c:acl_permission_check, generic_permission
bool IsAllowed(const OpenObject &object, const OpenCaller &caller,
               Access asked) {
  uint32_t to_read = S_IROTH;
  uint32_t to_write = S_IWOTH;
  if (caller.fsuid == object.owner) {
    to_read = S_IRUSR;
    to_write = S_IWUSR;
  } else if (caller.fsgid == object.group ||
             caller.other_group == object.group) {
    to_read = S_IRGRP;
    to_write = S_IWGRP;
  }
  bool by_bits = (!asked.read || (object.mode & to_read) != 0) &&
                 (!asked.write || (object.mode & to_write) != 0);
  return by_bits || caller.cap_dac_override ||
         (!asked.write && caller.cap_dac_read_search);
}

// Of what can be opened to write, the only one that is no pipe, socket or
// device.
bool IsFile(const OpenObject &object) {
  return (object.mode & S_IFMT) == S_IFREG;
}

// fs/namei.c:inode_permission
int64_t RefusalOf(const OpenObject &object, const OpenCaller &caller,
                  Access asked) {
  if (asked.write && object.read_only && IsFile(object)) return -EROFS;
  if (asked.write && object.immutable) return -EPERM;
  return IsAllowed(object, caller, asked) ? 0 : -EACCES;
}

// fs/namei.c:may_open, of an object that only grows
int64_t MayOpenToAppend(const OpenObject &object, uint32_t flags) {
  bool writes = (flags & O_ACCMODE) != O_RDONLY;
  if (writes && (flags & O_APPEND) == 0) return -EPERM;
  return (flags & O_TRUNC) != 0 && IsFile(object) ? -EPERM : 0;
}

// fs/namei.c:may_open
int64_t MayOpen(const OpenObject &object, const OpenCaller &caller,
                uint32_t flags) {
  uint32_t type = object.mode & S_IFMT;
  Access asked = AskedOf(flags);
  if (type == S_IFLNK) return -ELOOP;
  if (type == S_IFDIR && asked.write) return -EISDIR;
  if ((type == S_IFBLK || type == S_IFCHR) && object.no_devices) return -EACCES;
  int64_t refusal = RefusalOf(object, caller, asked);
  if (refusal != 0) return refusal;
  if (object.append_only) refusal = MayOpenToAppend(object, flags);
  if (refusal != 0) return refusal;
  if ((flags & O_NOATIME) != 0 && caller.fsuid != object.owner &&
      !caller.cap_fowner) {
    return -EPERM;
  }
  return 0;
}

// fs/open.c:do_dentry_open, and what fs/namei.c:handle_truncate does then.
int64_t Open(OpenObject &object, uint32_t flags, const OpenFate &fate,
             OpenedFile &file, bool &truncated) {
  bool counted = file.writes && IsFile(object);
  if (counted && object.writers < 0) return -ETXTBSY;
  if (counted && object.mount_refusal != 0) return object.mount_refusal;
  if (fate.refusal != 0) return fate.refusal;
  if ((flags & O_DIRECT) != 0 && !fate.direct) return -EINVAL;
  if (IsFile(object) && (flags & O_TRUNC) != 0) {
    if (object.writers < 0) return -ETXTBSY;
    if (fate.truncate_refusal != 0) return fate.truncate_refusal;
    truncated = true;
  }
  if (counted) object.writers++;
  return 0;
}

// fs/namei.c:do_open
int64_t DoOpen(OpenObject &object, const OpenCaller &caller, uint32_t flags,
               const OpenFate &fate, OpenedFile &file, bool &truncated) {
  if ((flags & O_DIRECTORY) != 0 && (object.mode & S_IFMT) != S_IFDIR) {
    return -ENOTDIR;
  }
  if ((flags & O_PATH) != 0) return 0;
  if (IsFile(object) && (flags & O_TRUNC) != 0 && object.mount_refusal != 0) {
    return object.mount_refusal;
  }
  int64_t refusal = MayOpen(object, caller, flags);
  if (refusal != 0) return refusal;
  return Open(object, flags, fate, file, truncated);
}

}  // namespace

// fs/open.c:do_sys_openat2, fs/namei.c:path_openat
int64_t KernelOpenat(OpenObject &object, const OpenCaller &caller,
                     uint32_t flags, const OpenFate &fate, OpenedFile &file,
                     bool &truncated) {
  flags = FlagsOf(flags);
  truncated = false;
  if (caller.descriptor < 0) return caller.descriptor;
  uint32_t mode = flags & O_ACCMODE;
  bool of_path = (flags & O_PATH) != 0;
  OpenedFile opened = {
      .status = flags & ~uint32_t{O_CLOEXEC | O_EXCL | O_NOCTTY | O_TRUNC},
      .close_on_exec = (flags & O_CLOEXEC) != 0,
      .reads = !of_path && (mode == O_RDONLY || mode == O_RDWR),
      .writes = mode == O_WRONLY || mode == O_RDWR};
  int64_t refusal = DoOpen(object, caller, flags, fate, opened, truncated);
  if (refusal == -kOpenStale) return -ESTALE;
  if (refusal != 0) return refusal;
  file = opened;
  return caller.descriptor;
}

}  // namespace dcfs
