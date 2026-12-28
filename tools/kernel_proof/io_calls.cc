// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
#include "tools/kernel_proof/io_calls.h"

#include <fcntl.h>
#include <linux/fs.h>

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
constexpr uint64_t kMostOffset = std::numeric_limits<int64_t>::max();

// fs/read_write.c:rw_verify_area
bool IsRange(uint64_t count, int64_t offset) {
  return count <= kMostOffset - static_cast<uint64_t>(offset);
}

// fs/read_write.c:generic_write_check_limits. How many of `count` bytes may go
// to `place`, or an errno.
int64_t AllowedAt(const IoFile &file, uint64_t limit, uint64_t count,
                  int64_t place, IoDone &done) {
  auto allowed = static_cast<int64_t>(count);
  if (limit != kNoLimit) {
    // (The kernel takes it as signed too: one above 2^63 allows nothing.)
    auto most = static_cast<int64_t>(limit);
    if (place >= most) {
      done.signalled = true;
      return -EFBIG;
    }
    allowed = std::min(allowed, most - place);
  }
  if (place >= file.most) return -EFBIG;
  return std::min(allowed, file.most - place);
}

struct WriteKind {
  bool appends;
  bool syncs;
};

// The file system's part (mm/filemap.c:generic_file_write_iter), of a write
// that is asked for as it may be.
int64_t WriteIter(IoFile &file, uint64_t limit, uint64_t count, int64_t offset,
                  WriteKind kind, const IoFate &fate, IoDone &done) {
  if (file.swap) return -ETXTBSY;
  if (count == 0) return 0;
  done.place = kind.appends ? file.size : offset;
  int64_t allowed = AllowedAt(file, limit, count, done.place, done);
  if (allowed < 0) return allowed;
  if (fate.refusal != 0) return fate.refusal;
  done.bytes = std::min(fate.taken, static_cast<uint64_t>(allowed));
  auto taken = static_cast<int64_t>(done.bytes);
  if (taken == 0) return 0;
  file.size = std::max(file.size, done.place + taken);
  if (!kind.syncs) return taken;
  if (fate.sync_refusal != 0) return fate.sync_refusal;
  done.synced = true;
  return taken;
}

// include/linux/fs.h:iocb_flags, iocb_is_dsync. (O_SYNC has O_DSYNC's bit.)
WriteKind KindOf(const IoFile &file) {
  return {.appends = (file.status & O_APPEND) != 0,
          .syncs = (file.status & O_DSYNC) != 0 || file.written_through};
}

}  // namespace

// fs/read_write.c:ksys_pread64, vfs_read; mm/filemap.c:filemap_read
int64_t KernelPread(const IoFile &file, uint64_t count, int64_t offset,
                    const IoFate &fate, IoDone &done) {
  done = {};
  if (offset < 0) return -EINVAL;
  if (!file.reads) return -EBADF;
  if (!IsRange(count, offset)) return -EINVAL;
  count = std::min(count, kMostAtOnce);
  if (count == 0 || offset >= file.size) return 0;
  if (fate.refusal != 0) return fate.refusal;
  uint64_t there = static_cast<uint64_t>(file.size - offset);
  done.place = offset;
  done.bytes = std::min({fate.taken, count, there});
  return static_cast<int64_t>(done.bytes);
}

// fs/read_write.c:ksys_pwrite64, vfs_write
int64_t KernelPwrite(IoFile &file, uint64_t limit, uint64_t count,
                     int64_t offset, const IoFate &fate, IoDone &done) {
  done = {};
  if (offset < 0) return -EINVAL;
  if (!file.writes) return -EBADF;
  if (!IsRange(count, offset)) return -EINVAL;
  return WriteIter(file, limit, std::min(count, kMostAtOnce), offset,
                   KindOf(file), fate, done);
}

// fs/read_write.c:do_pwritev, vfs_writev
int64_t KernelPwritev2(IoFile &file, uint64_t limit, uint64_t count,
                       int64_t offset, uint32_t flags, const IoFate &fate,
                       IoDone &done) {
  done = {};
  if (offset < 0) return -EINVAL;
  if (!file.writes) return -EBADF;
  count = std::min(count, kMostAtOnce);
  if (count == 0) return 0;
  if (!IsRange(count, offset)) return -EINVAL;
  // include/linux/fs.h:kiocb_set_rw_flags
  bool to_the_end = (flags & RWF_APPEND) != 0;
  bool not_to_the_end = (flags & RWF_NOAPPEND) != 0;
  if (to_the_end && not_to_the_end) return -EINVAL;
  WriteKind kind = KindOf(file);
  if (not_to_the_end && kind.appends) {
    if (file.append_only) return -EPERM;
    kind.appends = false;
  }
  kind.appends |= to_the_end;
  kind.syncs |= (flags & (RWF_DSYNC | RWF_SYNC)) != 0;
  return WriteIter(file, limit, count, offset, kind, fate, done);
}

}  // namespace dcfs
