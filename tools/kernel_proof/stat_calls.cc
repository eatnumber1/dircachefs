// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
#include "tools/kernel_proof/stat_calls.h"

#include <fcntl.h>
#include <linux/stat.h>

#include <cerrno>
#include <cstdint>

namespace dcfs {
namespace {

// include/linux/stat.h: STATX_CHANGE_COOKIE, which the kernel keeps to itself.
constexpr uint32_t kChangeCookie = 0x40000000;
// include/linux/stat.h: STATX_ATTR_INTERNAL_MASK, the same of the attributes.
constexpr uint64_t kChangeMonotonic = 0x8000000000000000;

// fs/stat.c:do_statx, vfs_statx
bool IsAsked(uint32_t flags, uint32_t mask) {
  constexpr uint32_t kSync = AT_STATX_FORCE_SYNC | AT_STATX_DONT_SYNC;
  constexpr uint32_t kKnown =
      AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT | AT_EMPTY_PATH | kSync;
  return (mask & STATX__RESERVED) == 0 && (flags & kSync) != kSync &&
         (flags & ~kKnown) == 0;
}

struct statx_timestamp Told(const StatTime &time) {
  struct statx_timestamp told = {};
  told.tv_sec = time.seconds;
  told.tv_nsec = time.nanoseconds;
  return told;
}

// fs/stat.c:vfs_getattr_nosec, vfs_statx_path
uint64_t AttributesOf(const StatObject &object) {
  uint64_t all = object.attributes;
  if (object.automount) all |= STATX_ATTR_AUTOMOUNT;
  if (object.verity) all |= STATX_ATTR_VERITY;
  if (object.is_mount_root) all |= STATX_ATTR_MOUNT_ROOT;
  return all & ~kChangeMonotonic;
}

// The same.
uint32_t MaskOf(const StatObject &object, bool unique) {
  uint32_t all = STATX_BASIC_STATS;
  if (object.without_atime) all &= ~uint32_t{STATX_ATIME};
  all |= object.told;
  all |= unique ? STATX_MNT_ID_UNIQUE : STATX_MNT_ID;
  return all & ~kChangeCookie;
}

}  // namespace

// fs/stat.c:cp_statx
int64_t KernelStatx(const StatObject &object, uint32_t flags, uint32_t mask,
                    struct statx &to, int64_t refusal) {
  if (!IsAsked(flags, mask)) return -EINVAL;
  if (refusal != 0) return refusal;
  bool unique = (mask & STATX_MNT_ID_UNIQUE) != 0;
  to = {};
  to.stx_mask = MaskOf(object, unique);
  to.stx_blksize = object.block_size;
  to.stx_attributes = AttributesOf(object);
  to.stx_nlink = object.links;
  to.stx_uid = object.owner;
  to.stx_gid = object.group;
  to.stx_mode = static_cast<uint16_t>(object.mode);
  to.stx_ino = object.number;
  to.stx_size = object.size;
  to.stx_blocks = object.blocks;
  // Of its own the kernel knows STATX_ATTR_DAX too.
  to.stx_attributes_mask =
      (object.known_attributes | STATX_ATTR_AUTOMOUNT | STATX_ATTR_DAX |
       STATX_ATTR_VERITY | STATX_ATTR_MOUNT_ROOT) &
      ~kChangeMonotonic;
  to.stx_atime = Told(object.atime);
  to.stx_btime = Told(object.btime);
  to.stx_ctime = Told(object.ctime);
  to.stx_mtime = Told(object.mtime);
  to.stx_rdev_major = object.rdev_major;
  to.stx_rdev_minor = object.rdev_minor;
  to.stx_dev_major = object.device_major;
  to.stx_dev_minor = object.device_minor;
  to.stx_mnt_id = unique ? object.unique_mount_number : object.mount_number;
  return 0;
}

}  // namespace dcfs
