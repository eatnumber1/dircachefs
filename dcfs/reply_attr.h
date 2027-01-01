// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_REPLY_ATTR_H_
#define DCFS_REPLY_ATTR_H_

#include <sys/stat.h>
#include <sys/types.h>

#include <cstdint>
#include <ctime>
#include <optional>

#include "absl/time/time.h"

// The attributes as the cache holds them and as a reply carries them. Apart
// from metadata_cache.h so that a Request (context.h) can hold them.
namespace dcfs {

// The FUSE nodeid (metadata_cache.h: the identity model).
using InodeId = int64_t;

// The access, modification and change times as a file system reported them,
// nanoseconds of a second or more included.
struct RawTimes {
  struct timespec atime;
  struct timespec mtime;
  struct timespec ctime;
};

// The attributes of a row other than its times and identity, with
// struct stat's member names. It has no timespecs: the times live in
// CachedAttr::times (or a ReplyAttr's raw_times), and only the reply
// boundary (StatOf) builds a struct stat.
struct StatFields {
  ino_t st_ino = 0;
  mode_t st_mode = 0;
  nlink_t st_nlink = 0;
  uid_t st_uid = 0;
  gid_t st_gid = 0;
  dev_t st_rdev = 0;
  off_t st_size = 0;
  blkcnt_t st_blocks = 0;
  blksize_t st_blksize = 0;
};

// The access, modification and change times of a statx or a row, each a
// time (FromTimespec's, so finite and its nanoseconds under a second).
struct StatxTimeSet {
  absl::Time atime;
  absl::Time mtime;
  absl::Time ctime;

  friend bool operator==(const StatxTimeSet &, const StatxTimeSet &) = default;
};

struct CachedAttr {
  // False when the row's attributes are not known to be current
  // (inodes.attrs_valid = 0); `st` and the times then hold the last cached
  // values, if any, and should not be served.
  bool valid = false;
  // st_ino is the backing inode number; every other field comes from the
  // row. A reply's st_dev is 0 (the FUSE layer does not report it).
  StatFields st;
  // struct stat has no birth time, so it is reported separately. nullopt when
  // the row's birth time is NULL (unknown, schema v7). The writers store
  // only a birth time the backing reported (STATX_BTIME set, the epoch
  // included; KnownBtime) and NULL for one it did not; the writers that
  // keep (kAttrAssignments) bind a reported value only over a known one.
  std::optional<absl::Time> btime;
  // The access, modification and change times: nullopt when the row holds
  // none (its time columns are NULL: never set, or inserted from a statx
  // whose times were not times, BindAttrs), and no reply may then carry
  // them. A stored pair that is no time never becomes one: DecodeAttr
  // refuses it, a corrupt row (design.md: EIO).
  std::optional<StatxTimeSet> times;
  uint32_t fuse_gen = 0;
  uint64_t backing_ino = 0;
  uint64_t backing_gen = 0;
};

// The attributes one reply carries: a row's, or a row's with a statx's
// (WithStatx). Nothing records a ReplyAttr; the cache's writers take a
// statx, and a CachedAttr is what they read back.
struct ReplyAttr {
  CachedAttr attr;
  // Set by WithStatx, for a statx whose times are not all times (a
  // nanosecond field of a second or more): atime, mtime and ctime as the
  // backing reported them, which the reply carries as reported (StatOf)
  // with no attribute timeout (DirCacheFS::ReplyTimeoutFor). `attr`'s
  // times then stay the row's, none if it holds none. Also set for a
  // placeholder whose parent's atime is such (DirCacheFS::PlaceholderAttr).
  std::optional<RawTimes> raw_times = std::nullopt;
};

}  // namespace dcfs

#endif  // DCFS_REPLY_ATTR_H_
