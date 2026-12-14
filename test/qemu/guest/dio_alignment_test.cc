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
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/proc_file.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Le;

constexpr mode_t kFileMode = 0600;
constexpr std::string_view kDisk = "/dev/vdb";
constexpr size_t kOpBytes = size_t{16} << 20;
constexpr size_t kMiB = size_t{1} << 20;
constexpr size_t kOpMiB = kOpBytes / kMiB;
// chosen: the file's length in MiB, the last offset below plus an op.
constexpr size_t kFileMiB = 60 + kOpMiB;
// chosen: any step that is not a multiple of the 26 letters, so the ops
// differ page by page.
constexpr size_t kPatternStride = 7;
constexpr size_t kLetters = 26;
// Where the six writes start, in MiB: scattered, the second inside the first
// and the fifth beside the fourth, as generic/551's random ones overlap.
constexpr std::array<size_t, 6> kOffsetsMiB = {0, 8, 40, 3, 24, 60};
// /sys/block/<disk>/stat, field 3 (sectors read) and 7 (sectors written),
// counted from 1 (Documentation/block/stat.rst).
constexpr size_t kStatSectorsRead = 2;
constexpr size_t kStatSectorsWritten = 6;
constexpr uint64_t kSectorBytes = 512;
// The sectors a job's counters may differ by between the two sides: btrfs's
// own metadata for a file (its extent items, checksum tree and a transaction
// commit) is not the same bytes for two files that are made and rewritten at
// different times. 1 MiB is 1/96 of the 96 MiB the job writes; a dcfs that did
// not do direct I/O would differ by the job's size, 96 MiB.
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
  absl::StatusOr<FileDescriptor> tmp = backing::Openat(
      DirFd::Cwd(), mount, O_TMPFILE | O_RDWR | O_EXCL, kFileMode);
  if (!tmp.ok()) return 0;
  absl::StatusOr<struct statx> stx =
      backing::Statx(*tmp, "", AT_EMPTY_PATH, STATX_DIOALIGN);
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
  RETURN_IF_ERROR(backing::Ioctl(disk, BLKSSZGET, &logical).status());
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

// The byte of page `page` that op `op` writes: it differs between the ops, so
// a write that landed at the wrong place or not at all is seen.
char Pattern(size_t op, size_t page) {
  return static_cast<char>('a' + (((op * kPatternStride) + page) % kLetters));
}

// The last op that wrote each MiB of the file, or -1 for a hole, and the
// file's length in MiB.
struct Layout {
  std::vector<int> last_op = std::vector<int>(kFileMiB, -1);
  size_t end_mib = 0;
};

// Writes the six ops to `fd`, O_DIRECT.
absl::StatusOr<Layout> WriteOps(const FileDescriptor &fd) {
  AlignedBuffer buf = MakeAlignedBuffer(kOpBytes);
  Layout layout;
  for (size_t op = 0; op < kOffsetsMiB.size(); ++op) {
    size_t first_mib = kOffsetsMiB[op];
    for (size_t at = 0; at < kOpBytes; ++at) {
      buf.get()[at] = Pattern(op, ((first_mib * kMiB) + at) / kPage);
    }
    ASSIGN_OR_RETURN(size_t put,
                     backing::Pwrite(fd, buf.get(), kOpBytes,
                                     static_cast<off_t>(first_mib * kMiB)));
    if (put != kOpBytes) return absl::InternalError("short direct write");
    for (size_t mib = first_mib; mib < first_mib + kOpMiB; ++mib) {
      layout.last_op[mib] = static_cast<int>(op);
    }
    layout.end_mib = std::max(layout.end_mib, first_mib + kOpMiB);
  }
  return layout;
}

// Reads the file back, O_DIRECT, and checks the first and last byte of every
// page against the op that last wrote it.
absl::Status VerifyOps(const FileDescriptor &fd, const Layout &layout) {
  AlignedBuffer buf = MakeAlignedBuffer(kMiB);
  for (size_t mib = 0; mib < layout.end_mib; ++mib) {
    ASSIGN_OR_RETURN(
        size_t got,
        backing::Pread(fd, buf.get(), kMiB, static_cast<off_t>(mib * kMiB)));
    if (got != kMiB) return absl::InternalError("short direct read");
    for (size_t at = 0; at < kMiB; at += kPage) {
      char want = layout.last_op[mib] < 0
                      ? '\0'
                      : Pattern(static_cast<size_t>(layout.last_op[mib]),
                                ((mib * kMiB) + at) / kPage);
      if (buf.get()[at] != want || buf.get()[at + kPage - 1] != want) {
        return absl::DataLossError(
            absl::StrCat("read back differs at ", (mib * kMiB) + at));
      }
    }
  }
  return absl::OkStatus();
}

// The job on `file`, which it creates, in operations of `alignment` bytes.
absl::Status Job(std::string_view file, uint32_t alignment) {
  if (alignment == 0 || kPage % alignment != 0) {
    return absl::InternalError(absl::StrCat("alignment ", alignment));
  }
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      syscalls::open(file, O_CREAT | O_EXCL | O_RDWR | O_DIRECT, kFileMode));
  ASSIGN_OR_RETURN(Layout layout, WriteOps(fd));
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
                   backing::Openat(DirFd::Cwd(), dir, O_RDONLY));
  RETURN_IF_ERROR(backing::Syncfs(fs));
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
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> mount,
                       DcfsMount::Start({.source = served_source,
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
  std::printf(
      "DIO-ALIGNMENT native: read=%lu written=%lu sectors; dcfs: "
      "read=%lu written=%lu sectors\n",
      natively.read, natively.written, served.read, served.written);
  auto distance = [](uint64_t a, uint64_t b) { return a > b ? a - b : b - a; };
  EXPECT_THAT(distance(natively.read, served.read), Le(kToleranceSectors));
  EXPECT_THAT(distance(natively.written, served.written),
              Le(kToleranceSectors));
  // The job was real direct I/O at all: its 96 MiB of writes reached the disk.
  EXPECT_GE(natively.written, 6 * kOpBytes / kSectorBytes / 2);
  ASSERT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
