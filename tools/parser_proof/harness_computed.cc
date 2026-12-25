// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// crux-llvm harness for what the encoders of an answer compute or decide; a
// field they copy is a test's (fuse_wire_test). An object's device number is
// the kernel's new_encode_dev of it, no 32-bit field loses a value the kernel's
// statx or statfs can say, a finite timeout is its whole seconds and the
// nanoseconds left, passthrough is said exactly with a backing id, and a copy's
// count is whole in either width. Of the three times mtime alone is proved.
// Which values are possible, each check assumes.
#include <linux/fuse.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>

#include <bit>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>

#include "absl/time/time.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/span_of.h"
#include "tools/parser_proof/crucible.h"
#include "tools/parser_proof/harness_common.h"

namespace dcfs {
namespace {

constexpr uint32_t kAny32 = std::numeric_limits<uint32_t>::max();
constexpr uint64_t kLargestNanoseconds = 999'999'999;

uint64_t Any(std::string_view what, uint64_t most) {
  auto value = static_cast<uint64_t>(CrucibleInt64(what.data()));
  Assume(value <= most);
  return value;
}

// include/linux/kdev_t.h:new_encode_dev (Linux v6.12 and v7.3-rc7).
uint32_t NewEncodeDev(uint32_t major, uint32_t minor) {
  constexpr uint32_t kLowMinor = 0xff;
  constexpr int kMajorAt = 8;
  constexpr int kHighMinorBy = 12;
  return (minor & kLowMinor) | (major << kMajorAt) |
         ((minor & ~kLowMinor) << kHighMinorBy);
}

void CheckAttr() {
  // The kernel's own ranges: 12 and 20 bits (MINORBITS), and u32 for nlink and
  // blksize (include/linux/stat.h:struct kstat).
  constexpr uint32_t kLargestMajor = 0xfff;
  constexpr uint32_t kLargestMinor = 0xfffff;
  auto major = static_cast<uint32_t>(Any("major", kLargestMajor));
  auto minor = static_cast<uint32_t>(Any("minor", kLargestMinor));
  struct stat st = {};
  st.st_rdev = makedev(major, minor);
  st.st_nlink = Any("nlink", kAny32);
  st.st_blksize = static_cast<blksize_t>(Any("blksize", kAny32));
  st.st_mtim.tv_nsec =
      static_cast<int64_t>(Any("nanoseconds", kLargestNanoseconds));
  st.st_mtim.tv_sec = CrucibleInt64("seconds");
  auto out = Load<fuse_attr_out>(EncodeAttr(st, absl::ZeroDuration()));
  Check(out.attr.rdev == NewEncodeDev(major, minor), "rdev");
  Check(out.attr.nlink == st.st_nlink, "nlink");
  Check(std::cmp_equal(out.attr.blksize, st.st_blksize), "blksize");
  Check(std::cmp_equal(out.attr.mtimensec, st.st_mtim.tv_nsec), "nanoseconds");
  // A time before 1970 goes as the kernel takes it back (time64_t).
  Check(out.attr.mtime == std::bit_cast<uint64_t>(st.st_mtim.tv_sec),
        "seconds");
  Check(out.attr_valid == 0 && out.attr_valid_nsec == 0, "no-timeout");
}

// Of a finite one, none negative. (An infinite one, and a negative, are a
// test's: FuseWireTimeoutTest.ConvertsExactly.)
void CheckTimeout() {
  uint64_t seconds =
      Any("timeout_seconds", std::numeric_limits<int64_t>::max());
  uint64_t nanoseconds = Any("timeout_nanoseconds", kLargestNanoseconds);
  WireTimeout out =
      ToWireTimeout(absl::Seconds(static_cast<int64_t>(seconds)) +
                    absl::Nanoseconds(static_cast<int64_t>(nanoseconds)));
  Check(out.seconds == seconds && out.nanoseconds == nanoseconds, "timeout");
}

void CheckOpen() {
  OpenReply open;
  open.fh = static_cast<uint64_t>(CrucibleInt64("fh"));
  // What the answer says of it. (Asked of the optional itself, the optimizer
  // reads the value of an empty one too, which is no value: the tool says so.)
  uint32_t flags = 0;
  int32_t id = 0;
  if ((CrucibleInt8("has_id") & 1) != 0) {
    flags = FOPEN_PASSTHROUGH;
    id = static_cast<int32_t>(CrucibleInt64("backing_id"));
    open.backing_id = id;
  }
  auto out = Load<fuse_open_out>(EncodeOpen(open));
  Check(out.fh == open.fh, "fh");
  Check(out.open_flags == flags, "open-flags");
  Check(out.backing_id == id, "backing-id");
}

// Assumed: a block size, a fragment size and a longest name of 32 bits. They
// are longs in the kernel (include/linux/statfs.h:struct kstatfs), and FUSE has
// 32 bits for each: of a larger one the low 32 would go.
void CheckStatfs() {
  struct statvfs stats = {};
  stats.f_bsize = Any("bsize", kAny32);
  stats.f_frsize = Any("frsize", kAny32);
  stats.f_namemax = Any("namemax", kAny32);
  auto out = Load<fuse_statfs_out>(EncodeStatfs(stats));
  Check(out.st.bsize == stats.f_bsize && out.st.frsize == stats.f_frsize &&
            out.st.namelen == stats.f_namemax,
        "statfs");
}

void CheckCopied() {
  auto wide = static_cast<uint64_t>(CrucibleInt64("wide"));
  auto out =
      Load<fuse_copy_file_range_out>(EncodeCopied(CopyWidth::kWide, wide));
  Check(out.bytes_copied == wide, "wide");
  uint64_t narrow = Any("narrow", kNarrowCopyLimit);
  Check(Load<fuse_write_out>(EncodeCopied(CopyWidth::kNarrow, narrow)).size ==
            narrow,
        "narrow");
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::CheckAttr();
  dcfs::CheckTimeout();
  dcfs::CheckOpen();
  dcfs::CheckStatfs();
  dcfs::CheckCopied();
#ifdef VACUITY_ACCEPT
  dcfs::Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  dcfs::Check(false, "vacuity-refuse");
#endif
  return 0;
}
