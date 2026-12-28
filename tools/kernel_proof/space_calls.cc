// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
#include "tools/kernel_proof/space_calls.h"

#include <linux/falloc.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <limits>

namespace dcfs {
namespace {

// include/linux/fs.h: MAX_RW_COUNT, all whole pages below 2 GiB.
constexpr uint64_t kPage = 4096;
constexpr uint64_t kMostAtOnce =
    uint64_t{std::numeric_limits<int32_t>::max()} & ~(kPage - 1);
// include/uapi/asm-generic/resource.h: RLIM_INFINITY
constexpr uint64_t kNoLimit = ~uint64_t{0};
// include/uapi/linux/falloc.h: FALLOC_FL_WRITE_ZEROES, which older headers lack
constexpr int32_t kWriteZeroes = 0x80;

// The first part of vfs_fallocate. Exactly one of the modes, or none.
bool IsMode(int32_t mode, bool writes_zeroes) {
  bool keeps_size = (mode & FALLOC_FL_KEEP_SIZE) != 0;
  switch (mode & ~FALLOC_FL_KEEP_SIZE) {
    case 0:
    case FALLOC_FL_UNSHARE_RANGE:
    case FALLOC_FL_ZERO_RANGE:
      return true;
    case FALLOC_FL_PUNCH_HOLE:
      return keeps_size;
    case FALLOC_FL_COLLAPSE_RANGE:
    case FALLOC_FL_INSERT_RANGE:
      return !keeps_size;
    case kWriteZeroes:
      return writes_zeroes && !keeps_size;
    default:
      return false;
  }
}

// Whether there are `count` numbers from `place` on: a negative one counts as
// the large number that has its bits.
bool IsRange(uint64_t count, int64_t place) {
  return count <= ~uint64_t{0} - static_cast<uint64_t>(place);
}

// Of no negative place or count: the end can be past the last offset.
uint64_t EndOf(int64_t place, int64_t count) {
  return static_cast<uint64_t>(place) + static_cast<uint64_t>(count);
}

// fs/read_write.c:generic_write_check_limits. Leaves in `count` how many bytes
// may go to `place`, or answers an errno.
int64_t LimitAt(const SpaceFile &file, uint64_t limit, int64_t place,
                int64_t &count, bool &signalled) {
  // (The kernel takes it as signed: one above 2^63 allows nothing.)
  auto most = static_cast<int64_t>(limit);
  bool limited = limit != kNoLimit;
  if (limited && place >= most) {
    signalled = true;
    return -EFBIG;
  }
  // (rw_verify_area refuses it, after this.)
  if (place < 0) return -EINVAL;
  if (limited) count = std::min(count, most - place);
  if (place >= file.most) return -EFBIG;
  count = std::min(count, file.most - place);
  return 0;
}

// fs/read_write.c:generic_copy_file_checks, before it looks at the range.
int64_t CheckFiles(const SpaceFile &in, const SpaceFile &out, CopyFrom where,
                   CopyWay way) {
  if (!in.reads || !out.writes || out.appends) return -EBADF;
  bool reachable = where == CopyFrom::kSameFile ||
                   where == CopyFrom::kSameFileSystem ||
                   (where == CopyFrom::kSameType && way == CopyWay::kOwn);
  if (!reachable) return -EXDEV;
  if (out.immutable) return -EPERM;
  if (in.swap || out.swap) return -ETXTBSY;
  return 0;
}

// The rest of generic_copy_file_checks, and rw_verify_area. How many bytes may
// be copied, or an errno.
int64_t CheckRange(const SpaceFile &in, const SpaceFile &out, CopyFrom where,
                   uint64_t limit, const CopyRange &range, bool &signalled) {
  if (!IsRange(range.count, range.from) || !IsRange(range.count, range.to)) {
    return -EOVERFLOW;
  }
  int64_t count = 0;
  if (range.from < in.size && range.count != 0) {
    // (Of a negative place, only the refusal below comes of it.)
    uint64_t there =
        static_cast<uint64_t>(in.size) - static_cast<uint64_t>(range.from);
    count = static_cast<int64_t>(std::min(range.count, there));
    int64_t refused = LimitAt(out, limit, range.to, count, signalled);
    if (refused != 0) return refused;
  }
  if (range.from < 0 || range.to < 0) return -EINVAL;
  if (where == CopyFrom::kSameFile &&
      EndOf(range.to, count) > static_cast<uint64_t>(range.from) &&
      static_cast<uint64_t>(range.to) < EndOf(range.from, count)) {
    return -EINVAL;
  }
  return count;
}

}  // namespace

// fs/open.c:vfs_fallocate
int64_t KernelFallocate(const SpaceFile &file, const Allocator &by,
                        int32_t mode, int64_t offset, int64_t length,
                        bool &asked) {
  asked = false;
  if (offset < 0 || length <= 0) return -EINVAL;
  if (!IsMode(mode, by.writes_zeroes)) return -EOPNOTSUPP;
  if (!file.writes) return -EBADF;
  if (file.append_only && (mode & ~FALLOC_FL_KEEP_SIZE) != 0) return -EPERM;
  if (file.immutable) return -EPERM;
  if (file.swap) return -ETXTBSY;
  if (length > file.most || offset > file.most - length) return -EFBIG;
  if (!by.allocates) return -EOPNOTSUPP;
  asked = true;
  return by.refusal;
}

// fs/read_write.c:vfs_copy_file_range
int64_t KernelCopyFileRange(const SpaceFile &in, SpaceFile &out, CopyFrom where,
                            CopyWay way, uint64_t limit, const CopyRange &range,
                            const CopyFate &fate, CopyDone &done) {
  done = {};
  if (range.flags != 0) return -EINVAL;
  if (int64_t refused = CheckFiles(in, out, where, way); refused != 0) {
    return refused;
  }
  int64_t allowed = CheckRange(in, out, where, limit, range, done.signalled);
  if (allowed <= 0) return allowed;
  auto count = static_cast<uint64_t>(allowed);
  if (way != CopyWay::kOwn) count = std::min(count, kMostAtOnce);
  done.shared = way == CopyWay::kClone && fate.shared > 0;
  if (done.shared) {
    done.bytes = std::min(static_cast<uint64_t>(fate.shared), count);
  } else {
    if (fate.refusal != 0) return fate.refusal;
    done.bytes = std::min(fate.taken, count);
  }
  auto taken = static_cast<int64_t>(done.bytes);
  if (taken == 0) return 0;
  done.from = range.from;
  done.to = range.to;
  out.size = std::max(out.size, range.to + taken);
  return taken;
}

}  // namespace dcfs
