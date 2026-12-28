// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
#include "tools/kernel_proof/attribute_calls.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <utility>

namespace dcfs {
namespace {

// chown(2): an id of -1 is none.
constexpr uint32_t kNoId = ~uint32_t{0};
// utimensat(2): the nanoseconds of a time are less than this.
constexpr int64_t kNanosecondsPerSecond = 1'000'000'000;

// include/linux/fs.h: struct iattr, and its ATTR_ flags.
struct Change {
  // What changes, and to what.
  bool sets_mode = false;
  bool sets_owner = false;
  bool sets_group = false;
  bool sets_size = false;
  bool sets_atime = false;
  bool sets_mtime = false;
  bool sets_ctime = false;
  uint32_t mode = 0;
  uint32_t owner = 0;
  uint32_t group = 0;
  int64_t size = 0;
  // Now, where the caller gave none.
  AttributeTime atime = {};
  AttributeTime mtime = {};
  // utimensat(2): with times that are not both now, and with both now.
  bool of_times = false;
  bool touches = false;
  // What a change by one who has no right to it takes away.
  bool kills_setuid = false;
  bool kills_setgid = false;
  bool kills_capability = false;
  // A truncate that takes something away: nobody asks who does.
  bool forced = false;
};

// include/linux/cred.h, kernel/groups.c:in_group_p
bool IsIn(const AttributeCaller &caller, uint32_t group) {
  return group == caller.fsgid || group == caller.other_group;
}

// fs/inode.c:in_group_or_capable
bool KeepsSetgid(const AttributeCaller &caller, uint32_t group) {
  return IsIn(caller, group) || caller.cap_fsetid;
}

// fs/inode.c:inode_owner_or_capable
bool MayActAsOwner(const AttributeObject &object,
                   const AttributeCaller &caller) {
  return object.owner == caller.fsuid || caller.cap_fowner;
}

// fs/attr.c:chown_ok, chgrp_ok
bool MayGive(const AttributeObject &object, const AttributeCaller &caller,
             const Change &change) {
  if (caller.cap_chown) return true;
  bool owns = object.owner == caller.fsuid;
  bool to_owner = !change.sets_owner || (owns && change.owner == object.owner);
  bool to_group =
      !change.sets_group ||
      (owns && (change.group == object.group || IsIn(caller, change.group)));
  return to_owner && to_group;
}

// fs/attr.c:setattr_should_drop_sgid
bool LosesSetgid(const AttributeObject &object, const AttributeCaller &caller) {
  if ((object.mode & S_ISGID) == 0) return false;
  return (object.mode & S_IXGRP) != 0 || !KeepsSetgid(caller, object.group);
}

// fs/inode.c:timestamp_truncate
AttributeTime Kept(const AttributeObject &object, const AttributeTime &time) {
  int64_t seconds = std::clamp(time.seconds, object.earliest, object.latest);
  bool whole = object.whole_seconds || seconds != time.seconds;
  return {.seconds = seconds, .nanoseconds = whole ? 0 : time.nanoseconds};
}

// fs/attr.c:may_setattr
int64_t MayChange(const AttributeObject &object, const AttributeCaller &caller,
                  const Change &change) {
  bool fixed = object.immutable || object.append_only;
  bool changes = change.sets_mode || change.sets_owner || change.sets_group ||
                 change.of_times;
  if (changes && fixed) return -EPERM;
  if (!change.touches) return 0;
  if (object.immutable) return -EPERM;
  return MayActAsOwner(object, caller) ? 0 : caller.write_refusal;
}

// fs/attr.c:inode_newsize_ok
int64_t MayResize(const AttributeObject &object, AttributeCaller &caller,
                  int64_t size) {
  if (object.verity) return -EPERM;
  if (size <= object.size) return object.swap ? -ETXTBSY : 0;
  if (std::cmp_greater(size, caller.size_limit)) {
    caller.size_signal = true;
    return -EFBIG;
  }
  return size > object.largest ? -EFBIG : 0;
}

// fs/attr.c:setattr_prepare
int64_t Prepare(AttributeObject &object, AttributeCaller &caller,
                const Change &change) {
  if (change.sets_size) {
    int64_t refused = MayResize(object, caller, change.size);
    if (refused != 0) return refused;
  }
  if (!change.forced) {
    if (!MayGive(object, caller, change)) return -EPERM;
    bool as_owner = change.sets_mode || change.of_times;
    if (as_owner && !MayActAsOwner(object, caller)) return -EPERM;
  }
  if (change.kills_capability) object.has_capability = false;
  return 0;
}

// What is taken of the file system: that it asks setattr_prepare, may then
// refuse, and has what fs/attr.c:setattr_copy sets. A truncate(2) that changes
// the size sets the times too, as POSIX has it; xfs and btrfs do no more, and
// ext4 sets them for the size that the file has too (ext4_setattr).
int64_t Apply(AttributeObject &object, AttributeCaller &caller,
              const Change &change, const AttributeFate &fate) {
  int64_t refused = Prepare(object, caller, change);
  if (refused != 0) return refused;
  if (fate.refusal != 0) return fate.refusal;
  bool resized = change.sets_size && change.size != object.size;
  if (change.sets_size) object.size = change.size;
  if (change.sets_owner) object.owner = change.owner;
  if (change.sets_group) object.group = change.group;
  if (change.sets_mode) {
    object.mode = change.mode;
    if (!KeepsSetgid(caller, object.group)) object.mode &= ~uint32_t{S_ISGID};
  }
  if (change.sets_atime) object.atime = Kept(object, change.atime);
  if (change.sets_mtime) object.mtime = Kept(object, change.mtime);
  if (resized) object.mtime = Kept(object, fate.now);
  if (change.sets_ctime || resized) object.ctime = Kept(object, fate.now);
  return 0;
}

// fs/attr.c:notify_change
int64_t Notify(AttributeObject &object, AttributeCaller &caller, Change change,
               const AttributeFate &fate) {
  int64_t refused = MayChange(object, caller, change);
  if (refused != 0) return refused;
  if (change.sets_mode && S_ISLNK(object.mode)) return -EOPNOTSUPP;
  uint32_t killed = (change.kills_setuid ? uint32_t{S_ISUID} : 0) |
                    (change.kills_setgid ? uint32_t{S_ISGID} : 0);
  if ((object.mode & killed) != 0) {
    change.sets_mode = true;
    change.mode = object.mode & ~killed;
  }
  return Apply(object, caller, change, fate);
}

// fs/open.c:do_truncate, fs/inode.c:dentry_needs_remove_privs
int64_t Resize(AttributeObject &object, AttributeCaller &caller, int64_t size,
               bool by_descriptor, const AttributeFate &fate) {
  bool loses = !caller.cap_fsetid;
  Change change = {
      .sets_size = true,
      .sets_mtime = by_descriptor,
      .sets_ctime = by_descriptor,
      .size = size,
      .mtime = fate.now,
      .kills_setuid = loses && (object.mode & S_ISUID) != 0,
      .kills_setgid = loses && LosesSetgid(object, caller),
      .kills_capability = object.has_capability,
  };
  change.forced =
      change.kills_setuid || change.kills_setgid || change.kills_capability;
  return Notify(object, caller, change, fate);
}

bool AreFlags(uint32_t flags) {
  constexpr uint32_t kKnown = AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH;
  return (flags & ~kKnown) == 0;
}

// fs/utimes.c:nsec_valid
bool IsTime(const AttributeTime &time) {
  return time.nanoseconds == UTIME_OMIT || time.nanoseconds == UTIME_NOW ||
         (time.nanoseconds >= 0 && time.nanoseconds < kNanosecondsPerSecond);
}

// fs/utimes.c:vfs_utimes
Change ChangeOf(const AttributeTime &atime, const AttributeTime &mtime,
                const AttributeTime &now) {
  bool atime_now = atime.nanoseconds == UTIME_NOW;
  bool mtime_now = mtime.nanoseconds == UTIME_NOW;
  bool touches = atime_now && mtime_now;
  return {
      .sets_atime = atime.nanoseconds != UTIME_OMIT,
      .sets_mtime = mtime.nanoseconds != UTIME_OMIT,
      .sets_ctime = true,
      .atime = atime_now ? now : atime,
      .mtime = mtime_now ? now : mtime,
      .of_times = !touches,
      .touches = touches,
  };
}

}  // namespace

// fs/open.c:do_fchmodat, chmod_common
int64_t KernelFchmodat2(AttributeObject &object, const AttributeCaller &caller,
                        uint32_t mode, uint32_t flags,
                        const AttributeFate &fate) {
  if (!AreFlags(flags)) return -EINVAL;
  if (object.mount_refusal != 0) return object.mount_refusal;
  AttributeCaller same = caller;
  return Notify(object, same,
                {.sets_mode = true,
                 .sets_ctime = true,
                 .mode = (mode & ALLPERMS) | (object.mode & S_IFMT)},
                fate);
}

// fs/open.c:do_fchownat, chown_common
int64_t KernelFchownat(AttributeObject &object, const AttributeCaller &caller,
                       uint32_t owner, uint32_t group, uint32_t flags,
                       const AttributeFate &fate) {
  if (!AreFlags(flags)) return -EINVAL;
  if (object.mount_refusal != 0) return object.mount_refusal;
  bool loses = !S_ISDIR(object.mode);
  AttributeCaller same = caller;
  return Notify(object, same,
                {.sets_owner = owner != kNoId,
                 .sets_group = group != kNoId,
                 .sets_ctime = true,
                 .owner = owner,
                 .group = group,
                 .kills_setuid = loses,
                 .kills_setgid = loses && LosesSetgid(object, caller),
                 .kills_capability = loses},
                fate);
}

// fs/utimes.c:utimensat, do_utimes_path, vfs_utimes
int64_t KernelUtimensat(AttributeObject &object, const AttributeCaller &caller,
                        const std::array<AttributeTime, 2> *_Nullable times,
                        uint32_t flags, const AttributeFate &fate) {
  constexpr AttributeTime kNow = {.seconds = 0, .nanoseconds = UTIME_NOW};
  AttributeTime atime = times == nullptr ? kNow : (*times)[0];
  AttributeTime mtime = times == nullptr ? kNow : (*times)[1];
  if (atime.nanoseconds == UTIME_OMIT && mtime.nanoseconds == UTIME_OMIT) {
    return 0;
  }
  if (!AreFlags(flags)) return -EINVAL;
  if (!IsTime(atime) || !IsTime(mtime)) return -EINVAL;
  if (object.mount_refusal != 0) return object.mount_refusal;
  AttributeCaller same = caller;
  return Notify(object, same, ChangeOf(atime, mtime, fate.now), fate);
}

// fs/open.c:ksys_truncate, vfs_truncate
int64_t KernelTruncate(AttributeObject &object, AttributeCaller &caller,
                       int64_t size, const AttributeFate &fate) {
  if (size < 0) return -EINVAL;
  if (S_ISDIR(object.mode)) return -EISDIR;
  if (!S_ISREG(object.mode)) return -EINVAL;
  if (fate.mount_first && object.mount_refusal != 0) {
    return object.mount_refusal;
  }
  if (caller.write_refusal != 0) return caller.write_refusal;
  if (object.mount_refusal != 0) return object.mount_refusal;
  if (object.append_only) return -EPERM;
  if (object.executed) return -ETXTBSY;
  return Resize(object, caller, size, /*by_descriptor=*/false, fate);
}

// fs/open.c:ksys_ftruncate, do_ftruncate
int64_t KernelFtruncate(AttributeObject &object, AttributeCaller &caller,
                        bool writable, int64_t size,
                        const AttributeFate &fate) {
  if (size < 0) return -EINVAL;
  if (!S_ISREG(object.mode) || !writable) return -EINVAL;
  if (object.append_only) return -EPERM;
  return Resize(object, caller, size, /*by_descriptor=*/true, fate);
}

}  // namespace dcfs
