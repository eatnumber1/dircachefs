// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Direct I/O through dcfs does what it does natively, on btrfs (russ,
// 2026-12-14). generic/551 sizes its O_DIRECT operations by
// src/min_dio_alignment:
// natively the disk's logical block size (4096 here, BUILD.bazel block_size),
// through FUSE the page size, as statx has no alignment to report. btrfs does
// real direct I/O only at 4096, so the same fixed job (six 16 MiB O_DIRECT
// writes at 4096-aligned offsets, two overlapping, each read back and checked)
// must make the disk read and write about the same sectors on both sides.
#include <fcntl.h>
#include <linux/fs.h>  // IWYU pragma: keep
#include <linux/magic.h>
#include <linux/stat.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/proc_file.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Le;

constexpr mode_t kFileMode = 0600;
constexpr std::string_view kDisk = "/dev/vdb";
constexpr size_t kMiB = size_t{1} << 20;
constexpr size_t kSectorBytes = 512;
// generic/551's shape: every op's size and offset is an odd multiple of the
// alignment, so it is aligned for direct I/O and a MiB-aligned op never is
// (the 512-byte disk of a native run without block_size makes them 512-odd:
// btrfs does those buffered). An op is a base size and offset in MiB and an
// odd number of alignment units added to each: the sizes' extras cancel, so
// the job writes 96 MiB, and the second op lies inside the first, the fifth
// beside the fourth, as 551's random ones overlap.
struct Op {
  size_t offset_mib;
  size_t size_mib;
  int extra_size_units;
  size_t extra_offset_units;
};
constexpr std::array<Op, 6> kOps = {{{.offset_mib = 0,
                                      .size_mib = 16,
                                      .extra_size_units = 1,
                                      .extra_offset_units = 1},
                                     {.offset_mib = 8,
                                      .size_mib = 16,
                                      .extra_size_units = -1,
                                      .extra_offset_units = 3},
                                     {.offset_mib = 40,
                                      .size_mib = 16,
                                      .extra_size_units = 3,
                                      .extra_offset_units = 5},
                                     {.offset_mib = 3,
                                      .size_mib = 16,
                                      .extra_size_units = -3,
                                      .extra_offset_units = 7},
                                     {.offset_mib = 24,
                                      .size_mib = 16,
                                      .extra_size_units = 5,
                                      .extra_offset_units = 9},
                                     {.offset_mib = 60,
                                      .size_mib = 16,
                                      .extra_size_units = -5,
                                      .extra_offset_units = 11}}};
constexpr size_t kJobBytes = 96 * kMiB;
constexpr size_t kUnionBytesLeast = 70 * kMiB;
// chosen: any step that is not a multiple of the 26 letters, so the ops
// differ sector by sector.
constexpr size_t kPatternStride = 7;
constexpr size_t kLetters = 26;
// /sys/block/<disk>/stat, field 3 (sectors read) and 7 (sectors written),
// counted from 1 (Documentation/block/stat.rst).
constexpr size_t kStatSectorsRead = 2;
constexpr size_t kStatSectorsWritten = 6;
// The sectors a job's counters may differ by between the two sides: btrfs's
// own metadata for a file (its extent items, checksum tree and a transaction
// commit) is not the same bytes for two files that are made and rewritten at
// different times. Measured over six runs of this job the two sides differed
// by 160 to 320 sectors read and 0 to 1360 written, at most 0.67 MiB (a
// MiB-aligned job gave at most 704); 1 MiB is 1/96 of the 96 MiB the job
// writes, and a dcfs that did not do direct I/O would differ by 72 MiB or more.
constexpr uint64_t kToleranceSectors = 1 * kMiB / kSectorBytes;

struct Sectors {
  uint64_t read = 0;
  uint64_t written = 0;
};

absl::StatusOr<Sectors> DiskSectors() {
  ASSIGN_OR_RETURN(std::string text, ReadProcFile("/sys/block/vdb/stat"));
  std::vector<std::string_view> fields =
      absl::StrSplit(text, ' ', absl::SkipEmpty());
  Sectors sectors;
  if (fields.size() <= kStatSectorsWritten ||
      !absl::SimpleAtoi(fields[kStatSectorsRead], &sectors.read) ||
      !absl::SimpleAtoi(fields[kStatSectorsWritten], &sectors.written)) {
    return absl::InternalError(absl::StrCat("unreadable stat: ", text));
  }
  return sectors;
}

// The direct I/O offset alignment a regular file of `mount` reports by
// statx(2), 0 when it reports none (an O_TMPFILE the file system cannot make,
// or STATX_DIOALIGN left out of the answer).
uint32_t StatxAlignment(std::string_view mount) {
  absl::StatusOr<FileDescriptor> tmp =
      BackingOpenat(DirFd::kCwd, mount, O_TMPFILE | O_RDWR | O_EXCL, kFileMode);
  if (!tmp.ok()) return 0;
  absl::StatusOr<struct statx> stx =
      BackingStatx(*tmp, "", AT_EMPTY_PATH, STATX_DIOALIGN);
  if (!stx.ok() || (stx->stx_mask & STATX_DIOALIGN) == 0) return 0;
  return stx->stx_dio_offset_align;
}

// The logical block size of the block device `device`; an error if it is no
// block device.
absl::StatusOr<uint32_t> LogicalBlockSize(std::string_view device) {
  ASSIGN_OR_RETURN(struct stat st, syscalls::stat(device));
  if (!S_ISBLK(st.st_mode)) return absl::FailedPreconditionError(device);
  ASSIGN_OR_RETURN(FileDescriptor disk, syscalls::open(device, O_RDONLY));
  int logical = 0;
  RETURN_IF_ERROR(BackingIoctl<BLKSSZGET>(disk, &logical).status());
  return static_cast<uint32_t>(logical);
}

// What xfstests' src/min_dio_alignment prints for `mount` and `device` (the
// same three steps, in its order).
uint32_t MinDioAlignment(std::string_view mount, std::string_view device) {
  if (uint32_t reported = StatxAlignment(mount); reported != 0) {
    return reported;
  }
  absl::StatusOr<uint32_t> logical = LogicalBlockSize(device);
  return logical.ok() ? *logical : kPage;
}

// The byte of sector `sector` that op `op` writes: it differs between the
// ops, so a write that landed at the wrong place or not at all is seen.
char Pattern(size_t op, size_t sector) {
  return static_cast<char>('a' + (((op * kPatternStride) + sector) % kLetters));
}

// Where op `op` is for the alignment `alignment`: byte offset and length.
struct Placed {
  size_t offset;
  size_t length;
};

Placed Place(const Op &op, size_t alignment) {
  size_t units_per_mib = kMiB / alignment;
  size_t size_units =
      (op.size_mib * units_per_mib) + static_cast<size_t>(op.extra_size_units);
  size_t offset_units = (op.offset_mib * units_per_mib) + op.extra_offset_units;
  return {.offset = offset_units * alignment, .length = size_units * alignment};
}

// The last op that wrote each sector of the file, or -1 for a hole, and the
// file's length in bytes.
struct Layout {
  std::vector<int> last_op;
  size_t length = 0;
};

// Writes the ops to `fd`, O_DIRECT.
absl::StatusOr<Layout> WriteOps(const FileDescriptor &fd, size_t alignment) {
  Layout layout;
  size_t longest = 0;
  for (const Op &op : kOps) {
    Placed placed = Place(op, alignment);
    layout.length = std::max(layout.length, placed.offset + placed.length);
    longest = std::max(longest, placed.length);
  }
  layout.last_op.assign(layout.length / kSectorBytes, -1);
  AlignedBuffer buf = MakeAlignedBuffer(longest);
  std::span<char> bytes = SpanOf(buf.get(), longest);
  for (size_t index = 0; index < kOps.size(); ++index) {
    Placed placed = Place(kOps[index], alignment);
    for (size_t at = 0; at < placed.length; at += kSectorBytes) {
      size_t sector = (placed.offset + at) / kSectorBytes;
      std::ranges::fill(bytes.subspan(at, kSectorBytes),
                        Pattern(index, sector));
      layout.last_op[sector] = static_cast<int>(index);
    }
    ASSIGN_OR_RETURN(size_t put,
                     BackingPwrite(fd, buf.get(), placed.length,
                                   static_cast<off_t>(placed.offset)));
    if (put != placed.length) return absl::InternalError("short direct write");
  }
  return layout;
}

// Reads the file back, O_DIRECT, and checks the first and last byte of every
// sector against the op that last wrote it.
absl::Status VerifyOps(const FileDescriptor &fd, const Layout &layout) {
  AlignedBuffer buf = MakeAlignedBuffer(kMiB);
  std::span<char> bytes = SpanOf(buf.get(), kMiB);
  for (size_t pos = 0; pos < layout.length; pos += kMiB) {
    size_t want_bytes = std::min(kMiB, layout.length - pos);
    ASSIGN_OR_RETURN(size_t got, BackingPread(fd, buf.get(), want_bytes,
                                              static_cast<off_t>(pos)));
    if (got != want_bytes) return absl::InternalError("short direct read");
    for (size_t at = 0; at < want_bytes; at += kSectorBytes) {
      size_t sector = (pos + at) / kSectorBytes;
      int op = layout.last_op[sector];
      char want = op < 0 ? '\0' : Pattern(static_cast<size_t>(op), sector);
      if (bytes[at] != want || bytes[at + kSectorBytes - 1] != want) {
        return absl::DataLossError(
            absl::StrCat("read back differs at ", pos + at));
      }
    }
  }
  return absl::OkStatus();
}

// The job on `file`, which it creates: ops sized and placed by `alignment`,
// as the test of generic/551 sizes its own by min_dio_alignment.
absl::Status Job(std::string_view file, uint32_t alignment) {
  if (alignment == 0 || kMiB % alignment != 0) {
    return absl::InternalError(absl::StrCat("alignment ", alignment));
  }
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      syscalls::open(file, O_CREAT | O_EXCL | O_RDWR | O_DIRECT, kFileMode));
  ASSIGN_OR_RETURN(Layout layout, WriteOps(fd, alignment));
  return VerifyOps(fd, layout);
}

// The sectors the disk counted for `job`, after the disk is quiet before and
// after: the file system synced, the caches dropped.
absl::StatusOr<Sectors> Measured(std::string_view dir, std::string_view file,
                                 uint32_t alignment) {
  RETURN_IF_ERROR(DropCaches(dir));
  ASSIGN_OR_RETURN(Sectors before, DiskSectors());
  RETURN_IF_ERROR(Job(file, alignment));
  ASSIGN_OR_RETURN(FileDescriptor fs,
                   BackingOpenat(DirFd::kCwd, dir, O_RDONLY));
  RETURN_IF_ERROR(BackingSyncfs(fs));
  ASSIGN_OR_RETURN(Sectors after, DiskSectors());
  return Sectors{.read = after.read - before.read,
                 .written = after.written - before.written};
}

TEST(DioAlignmentTest, DcfsDoesTheSameDirectIoAsTheBackingOnBtrfs) {
  ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(TestTmp()));
  ASSERT_EQ(static_cast<uint32_t>(fs.f_type), BTRFS_SUPER_MAGIC);
  std::string root = absl::StrCat(TestTmp(), "/dio");
  std::string native = absl::StrCat(root, "/native");
  std::string served_source = absl::StrCat(root, "/served");
  std::string mnt = absl::StrCat(root, "_mnt");
  ASSERT_THAT(Mkdir(root), IsOk());
  ASSERT_THAT(Mkdir(native), IsOk());
  ASSERT_THAT(Mkdir(served_source), IsOk());
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount({.source = served_source,
                                       .mountpoint = mnt,
                                       .cache_db = "/tmp/dio_alignment.db"}));

  // (a) What generic/551 would size its operations by, on each side. The
  // mount has no device, as the xfstests of dcfs name it.
  uint32_t native_alignment = MinDioAlignment(native, kDisk);
  uint32_t served_alignment = MinDioAlignment(mnt, "dcfs");
  EXPECT_EQ(native_alignment, 4096u);
  EXPECT_EQ(served_alignment, 4096u);

  // (b) The same job on each, and what the disk counted for it.
  ASSERT_OK_AND_ASSIGN(
      Sectors natively,
      Measured(native, absl::StrCat(native, "/job"), native_alignment));
  ASSERT_OK_AND_ASSIGN(
      Sectors served,
      Measured(served_source, absl::StrCat(mnt, "/job"), served_alignment));
  absl::PrintF(
      "DIO-ALIGNMENT native: read=%lu written=%lu sectors; dcfs: "
      "read=%lu written=%lu sectors\n",
      natively.read, natively.written, served.read, served.written);
  auto distance = [](uint64_t a, uint64_t b) { return a > b ? a - b : b - a; };
  EXPECT_THAT(distance(natively.read, served.read), Le(kToleranceSectors));
  EXPECT_THAT(distance(natively.written, served.written),
              Le(kToleranceSectors));
  // The job was direct I/O at all. btrfs writes every op afresh (copy on
  // write), so the disk wrote at least the job's 96 MiB. The read-back came
  // off the disk, the 72 MiB of the ops' union less 2 MiB for layout; run
  // buffered the same job read 48 MiB, the rest from the page cache.
  EXPECT_GE(natively.written, kJobBytes / kSectorBytes);
  EXPECT_GE(natively.read, kUnionBytesLeast / kSectorBytes);
  ASSERT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
