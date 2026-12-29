// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Concurrent copy_file_range and lseek(SEEK_DATA/SEEK_HOLE) on sparse files
// across both of dcfs's paths (kernel passthrough and declined/stacked
// overlayfs), compared against a native twin (row F4115; idea from OpenZFS
// tests/zfs-tests/tests/functional/cp_files/seekflood.c, rewritten from
// scratch).
//
// Kernel and dcfs semantics (Linux v6.12 and v7.3-rc7): ext4_llseek
// (fs/ext4/file.c) takes inode_lock_shared and btrfs_file_llseek
// (fs/btrfs/file.c) takes BTRFS_ILOCK_SHARED; xfs_file_llseek
// (fs/xfs/xfs_file.c) takes no VFS inode lock, but xfs_seek_iomap_begin
// (fs/xfs/xfs_iomap.c) takes XFS_ILOCK_SHARED, and both XFS copy paths advance
// i_size only after data is visible: reflink maps the extent before
// i_size_write under XFS_ILOCK_EXCL (fs/xfs/xfs_reflink.c:
// xfs_reflink_remap_extent), and the non-reflink buffered-copy fallback inserts
// the delalloc extent under XFS_ILOCK_EXCL (xfs_buffered_write_iomap_begin) and
// populates the folio before i_size_write (fs/iomap/buffered-io.c). FUSE's
// __fuse_copy_file_range (fs/fuse/file.c) holds inode_lock(inode_out). On a
// file that only grows via non-zero copy_file_range blocks during a round, if
// fstat observes st_size > 0 then SEEK_DATA(0) must never answer ENXIO, every
// [data, hole) pair must satisfy at <= data < hole <= kFileSize, and disjoint
// copies must never corrupt bytes. On the declined path with writable_refs > 0,
// DirCacheFS::Lseek reports the whole file as data up to st_size; after unmount
// and cold restart (no writer remaining), Lseek forwards LseekFd and reports
// the exact same ranges as the backing. Verdict holds under every schedule.

// No proof: tried tools/kernel_proof/space_calls.cc and
// tools/parser_proof/proof_only/harness_{space_change,change_data,ask_data}.cc
// (model single requests without concurrent threads or kernel inode locking
// across copy_file_range and lseek).

#include <fcntl.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)

#include <array>
#include <atomic>
#include <barrier>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

// chosen: 64 KiB block is a multiple of every filesystem block and page size
// (matching sparse_copy_test.cc); 8 alternating data/hole slots = 512 KiB.
constexpr size_t kBlockBytes = 65536;
constexpr size_t kSlots = 8;
constexpr size_t kFileBytes = kSlots * kBlockBytes;
constexpr off_t kFileOff = static_cast<off_t>(kFileBytes);
// stat(2): st_blocks counts 512-byte units regardless of filesystem block size.
constexpr int64_t kStatBlockBytes = 512;
// chosen: regular file mode.
constexpr mode_t kFileMode = 0644;
// Even slots hold distinct non-zero bytes; odd slots stay holes.
constexpr std::array<size_t, 2> kSlotsA = {0, 4};
constexpr std::array<size_t, 2> kSlotsB = {2, 6};
constexpr std::array<size_t, 4> kDataSlots = {0, 2, 4, 6};
constexpr std::array<char, 4> kSlotChars = {'A', 'C', 'E', 'G'};
// chosen: 4 destination files x 16 barrier-aligned rounds keeps guest time
// short under software emulation while producing many copy/seek collisions.
constexpr size_t kDstFiles = 4;
constexpr int kRounds = 16;
// chosen: upper bound on seeker passes per round while copiers are active.
constexpr int kMaxSeekPasses = 64;
// chosen: drop kernel caches four times so later stats/seeks/reads hit dcfs.
constexpr int kDropEvery = 4;
// chosen: a walk over an 8-slot sparse file needs at most 8 ranges plus margin.
constexpr int kMaxWalkSteps = 32;
// copier_a, copier_b and seeker.
constexpr int kParticipants = 3;

enum class IoPath { kPassthrough, kDeclined };

std::string_view PathLabel(IoPath path) {
  return path == IoPath::kDeclined ? "declined" : "passthrough";
}

struct ExtentRange {
  off_t start = 0;
  off_t end = 0;
  bool operator==(const ExtentRange &) const = default;
};

struct RaceCounts {
  int64_t copies_a = 0;
  int64_t copies_b = 0;
  int64_t seek_walks = 0;
  int64_t seek_enxio_empty = 0;
  int64_t seek_mid_growth = 0;
  int64_t seek_ranges = 0;
  int64_t seek_holes = 0;
};

std::string MakeExpectedBytes() {
  std::string out(kFileBytes, '\0');
  for (size_t i = 0; i < kDataSlots.size(); ++i) {
    size_t off = kDataSlots[i] * kBlockBytes;
    out.replace(off, kBlockBytes, kBlockBytes, kSlotChars[i]);
  }
  return out;
}

absl::Status CreateSparseSource(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_RDWR | O_CREAT | O_EXCL, kFileMode));
  RETURN_IF_ERROR(BackingFtruncate(fd, kFileOff));
  for (size_t i = 0; i < kDataSlots.size(); ++i) {
    std::string block(kBlockBytes, kSlotChars[i]);
    off_t off = static_cast<off_t>(kDataSlots[i] * kBlockBytes);
    ASSIGN_OR_RETURN(size_t n,
                     BackingPwrite(fd, block.data(), block.size(), off));
    if (n != kBlockBytes) {
      return InternalErrorBuilder()
             << path << " short write " << n << " at " << off;
    }
  }
  return fd.Close();
}

absl::Status CopyBlock(const FileDescriptor &src, const FileDescriptor &dst,
                       off_t off, size_t len) {
  size_t done = 0;
  while (done < len) {
    off_t cur = off + static_cast<off_t>(done);
    ASSIGN_OR_RETURN(size_t n,
                     BackingCopyFileRange(src, cur, dst, cur, len - done, 0));
    if (n == 0) {
      return InternalErrorBuilder()
             << "copy_file_range returned 0 at offset " << cur;
    }
    done += n;
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<ExtentRange>> WalkSeekRanges(
    const FileDescriptor &fd, off_t max_size) {
  std::vector<ExtentRange> ranges;
  off_t at = 0;
  for (int step = 0; step < kMaxWalkSteps; ++step) {
    absl::StatusOr<off_t> data = BackingLseek(fd, at, kSeekData);
    if (!data.ok()) {
      if (StatusToErrno(data.status()) == ENXIO) return ranges;
      return data.status();
    }
    if (*data < at || *data >= max_size) {
      return InternalErrorBuilder()
             << "SEEK_DATA(" << at << ") returned out-of-range offset " << *data
             << " (max " << max_size << ")";
    }
    ASSIGN_OR_RETURN(off_t hole, BackingLseek(fd, *data, kSeekHole));
    if (hole <= *data || hole > max_size) {
      return InternalErrorBuilder()
             << "SEEK_HOLE(" << *data << ") returned invalid offset " << hole
             << " (max " << max_size << ")";
    }
    ranges.push_back(ExtentRange{.start = *data, .end = hole});
    at = hole;
    if (at >= max_size) return ranges;
  }
  return InternalErrorBuilder()
         << "SEEK_DATA/SEEK_HOLE walk exceeded " << kMaxWalkSteps << " steps";
}

bool RangesCoverOffset(const std::vector<ExtentRange> &ranges, off_t off) {
  return absl::c_any_of(ranges, [off](const ExtentRange &r) {
    return r.start <= off && off < r.end;
  });
}

absl::Status VerifySparseContents(const std::string &path,
                                  const std::string &expected) {
  ASSIGN_OR_RETURN(struct stat st, syscalls::stat(path));
  if (st.st_size != kFileOff) {
    return InternalErrorBuilder() << path << " has st_size=" << st.st_size
                                  << ", expected " << kFileOff;
  }
  ASSIGN_OR_RETURN(std::string got, ReadFileToString(path));
  if (got != expected) {
    size_t mismatch = 0;
    while (mismatch < got.size() && mismatch < expected.size() &&
           got[mismatch] == expected[mismatch]) {
      ++mismatch;
    }
    return InternalErrorBuilder() << path << " content mismatch at offset "
                                  << mismatch << " (got size " << got.size()
                                  << ", expected " << expected.size() << ")";
  }
  return absl::OkStatus();
}

std::string FormatRanges(const std::vector<ExtentRange> &ranges) {
  std::string out;
  for (const ExtentRange &r : ranges) {
    absl::StrAppend(&out, out.empty() ? "" : " ", r.start, "-", r.end);
  }
  return out;
}

absl::Status CheckRangesMatchBacking(const std::string &backing_path,
                                     const std::string &served_path) {
  ASSIGN_OR_RETURN(FileDescriptor backing_fd,
                   syscalls::open(backing_path, O_RDONLY));
  ASSIGN_OR_RETURN(std::vector<ExtentRange> backing_ranges,
                   WalkSeekRanges(backing_fd, kFileOff));
  RETURN_IF_ERROR(backing_fd.Close());
  if (backing_ranges.size() <= 1) {
    return InternalErrorBuilder()
           << backing_path << " expected sparse holes on backing, got ["
           << FormatRanges(backing_ranges) << "]";
  }
  ASSIGN_OR_RETURN(FileDescriptor served_fd,
                   syscalls::open(served_path, O_RDONLY));
  ASSIGN_OR_RETURN(std::vector<ExtentRange> served_ranges,
                   WalkSeekRanges(served_fd, kFileOff));
  RETURN_IF_ERROR(served_fd.Close());
  if (served_ranges != backing_ranges) {
    return InternalErrorBuilder()
           << served_path << " SEEK_DATA/SEEK_HOLE ranges ["
           << FormatRanges(served_ranges) << "] differ from backing ["
           << FormatRanges(backing_ranges) << "]";
  }
  return absl::OkStatus();
}

absl::Status CheckPostCloseSparse(const std::string &path,
                                  const std::string &expected) {
  RETURN_IF_ERROR(VerifySparseContents(path, expected));
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  ASSIGN_OR_RETURN(std::vector<ExtentRange> ranges,
                   WalkSeekRanges(fd, kFileOff));
  for (size_t slot : kDataSlots) {
    off_t off = static_cast<off_t>(slot * kBlockBytes);
    if (!RangesCoverOffset(ranges, off)) {
      return InternalErrorBuilder()
             << path << " SEEK_DATA/SEEK_HOLE missed data slot at " << off;
    }
  }
  ASSIGN_OR_RETURN(struct stat st, BackingFstat(fd));
  if (static_cast<int64_t>(st.st_blocks) * kStatBlockBytes >= kFileOff) {
    return InternalErrorBuilder()
           << path << " lost sparseness: st_blocks=" << st.st_blocks
           << " (size " << kFileOff << ")";
  }
  return fd.Close();
}

// Deterministically checks SEEK_DATA/SEEK_HOLE on empty and sparse files,
// sparse copy via copy_file_range, SEEK_DATA/SEEK_HOLE while a writer holds
// the file open, and hole preservation after the writer closes.
void CheckDeterministicCopyAndSeek(std::string_view label,
                                   const std::string &dir,
                                   const std::string &src_path,
                                   const std::string &expected) {
  SCOPED_TRACE(label);
  std::string empty_path = Path(dir, "empty");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor empty_fd,
      syscalls::open(empty_path, O_RDWR | O_CREAT | O_EXCL, kFileMode));
  EXPECT_EQ(StatusToErrno(BackingLseek(empty_fd, 0, kSeekData).status()),
            ENXIO);
  EXPECT_EQ(StatusToErrno(BackingLseek(empty_fd, 0, kSeekHole).status()),
            ENXIO);
  EXPECT_THAT(empty_fd.Close(), IsOk());

  ASSERT_OK_AND_ASSIGN(FileDescriptor src_fd,
                       syscalls::open(src_path, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(std::vector<ExtentRange> src_ranges,
                       WalkSeekRanges(src_fd, kFileOff));
  for (size_t slot : kDataSlots) {
    off_t off = static_cast<off_t>(slot * kBlockBytes);
    EXPECT_TRUE(RangesCoverOffset(src_ranges, off)) << "slot " << slot;
  }
  EXPECT_EQ(StatusToErrno(BackingLseek(src_fd, kFileOff, kSeekData).status()),
            ENXIO);
  EXPECT_EQ(StatusToErrno(BackingLseek(src_fd, kFileOff, kSeekHole).status()),
            ENXIO);

  std::string det_path = Path(dir, "det_dst");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor det_wfd,
      syscalls::open(det_path, O_RDWR | O_CREAT | O_EXCL, kFileMode));
  for (const ExtentRange &r : src_ranges) {
    ASSERT_THAT(CopyBlock(src_fd, det_wfd, r.start,
                          static_cast<size_t>(r.end - r.start)),
                IsOk());
  }
  ASSERT_THAT(BackingFtruncate(det_wfd, kFileOff), IsOk());

  // While det_wfd is open writable (exercises declined writable_refs > 0 path).
  ASSERT_OK_AND_ASSIGN(FileDescriptor det_rfd,
                       syscalls::open(det_path, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(det_rfd));
  EXPECT_EQ(st.st_size, kFileOff);
  ASSERT_OK_AND_ASSIGN(off_t data_off, BackingLseek(det_rfd, 0, kSeekData));
  EXPECT_GE(data_off, 0);
  EXPECT_LT(data_off, kFileOff);
  ASSERT_OK_AND_ASSIGN(off_t hole_off,
                       BackingLseek(det_rfd, data_off, kSeekHole));
  EXPECT_GT(hole_off, data_off);
  EXPECT_LE(hole_off, kFileOff);
  EXPECT_THAT(det_rfd.Close(), IsOk());
  EXPECT_THAT(det_wfd.Close(), IsOk());
  EXPECT_THAT(src_fd.Close(), IsOk());

  ASSERT_THAT(CheckPostCloseSparse(det_path, expected), IsOk());
}

absl::Status CheckQuiescentRound(int round,
                                 const std::vector<std::string> &dst_paths,
                                 const std::vector<FileDescriptor> &dst_wfds,
                                 std::string_view backing_dir,
                                 std::string_view served_dir,
                                 const std::string &expected) {
  for (size_t f = 0; f < kDstFiles; ++f) {
    RETURN_IF_ERROR(BackingFtruncate(dst_wfds[f], kFileOff));
    RETURN_IF_ERROR(VerifySparseContents(dst_paths[f], expected));
  }
  if (round % kDropEvery == 0) {
    RETURN_IF_ERROR(WriteFile("/proc/sys/vm/drop_caches", "3\n"));
    if (!backing_dir.empty()) {
      RETURN_IF_ERROR(CompareTrees(backing_dir, served_dir));
    }
  }
  return absl::OkStatus();
}

absl::Status TruncateAllToZero(const std::vector<FileDescriptor> &dst_wfds) {
  for (size_t f = 0; f < kDstFiles; ++f) {
    RETURN_IF_ERROR(BackingFtruncate(dst_wfds[f], 0));
  }
  return absl::OkStatus();
}

absl::Status CopyRoundSlots(const FileDescriptor &src_fd,
                            const std::vector<FileDescriptor> &dst_wfds,
                            int round, std::span<const size_t> slots,
                            int64_t &copy_count) {
  for (size_t i = 0; i < kDstFiles; ++i) {
    size_t f = (static_cast<size_t>(round) + i) % kDstFiles;
    for (size_t slot : slots) {
      off_t off = static_cast<off_t>(slot * kBlockBytes);
      RETURN_IF_ERROR(CopyBlock(src_fd, dst_wfds[f], off, kBlockBytes));
      ++copy_count;
    }
  }
  return absl::OkStatus();
}

void RunCopierA(const FileDescriptor &src_fd,
                const std::vector<std::string> &dst_paths,
                const std::vector<FileDescriptor> &dst_wfds,
                std::string_view backing_dir, std::string_view served_dir,
                const std::string &expected, std::barrier<> &phase,
                std::atomic<int> &copiers_done, std::atomic<int> &live_copiers,
                RaceCounts &counts, absl::Status &result) {
  for (int round = 0; round < kRounds; ++round) {
    copiers_done.store(0, std::memory_order_relaxed);
    absl::Status truncated = TruncateAllToZero(dst_wfds);
    if (!truncated.ok()) {
      result = std::move(truncated);
      live_copiers.fetch_sub(1, std::memory_order_relaxed);
      phase.arrive_and_drop();
      return;
    }
    phase.arrive_and_wait();
    absl::Status copied =
        CopyRoundSlots(src_fd, dst_wfds, round, kSlotsA, counts.copies_a);
    if (!copied.ok()) {
      result = std::move(copied);
      live_copiers.fetch_sub(1, std::memory_order_relaxed);
      phase.arrive_and_drop();
      return;
    }
    copiers_done.fetch_add(1, std::memory_order_relaxed);
    phase.arrive_and_wait();
    absl::Status checked = CheckQuiescentRound(
        round, dst_paths, dst_wfds, backing_dir, served_dir, expected);
    if (!checked.ok()) {
      result = std::move(checked);
      live_copiers.fetch_sub(1, std::memory_order_relaxed);
      phase.arrive_and_drop();
      return;
    }
    phase.arrive_and_wait();
  }
}

void RunCopierB(const FileDescriptor &src_fd,
                const std::vector<FileDescriptor> &dst_wfds,
                std::barrier<> &phase, std::atomic<int> &copiers_done,
                std::atomic<int> &live_copiers, RaceCounts &counts,
                absl::Status &result) {
  for (int round = 0; round < kRounds; ++round) {
    phase.arrive_and_wait();
    absl::Status copied =
        CopyRoundSlots(src_fd, dst_wfds, round, kSlotsB, counts.copies_b);
    if (!copied.ok()) {
      result = std::move(copied);
      live_copiers.fetch_sub(1, std::memory_order_relaxed);
      phase.arrive_and_drop();
      return;
    }
    copiers_done.fetch_add(1, std::memory_order_relaxed);
    phase.arrive_and_wait();
    phase.arrive_and_wait();
  }
}

absl::Status SeekOneFile(const FileDescriptor &rfd, RaceCounts &counts) {
  ASSIGN_OR_RETURN(struct stat st, BackingFstat(rfd));
  if (st.st_size < 0 || st.st_size > kFileOff) {
    return InternalErrorBuilder() << "unexpected st_size=" << st.st_size;
  }
  ASSIGN_OR_RETURN(std::vector<ExtentRange> ranges,
                   WalkSeekRanges(rfd, kFileOff));
  ++counts.seek_walks;
  if (ranges.empty()) {
    if (st.st_size > 0) {
      return InternalErrorBuilder()
             << "SEEK_DATA(0) returned ENXIO on non-empty file (st_size="
             << st.st_size << ")";
    }
    ++counts.seek_enxio_empty;
    return absl::OkStatus();
  }
  if (st.st_size > 0 && st.st_size < kFileOff) {
    ++counts.seek_mid_growth;
  }
  counts.seek_ranges += static_cast<int64_t>(ranges.size());
  for (const ExtentRange &r : ranges) {
    if (r.end < kFileOff) ++counts.seek_holes;
  }
  return absl::OkStatus();
}

void RunSeeker(const std::vector<FileDescriptor> &dst_rfds,
               std::barrier<> &phase, const std::atomic<int> &copiers_done,
               const std::atomic<int> &live_copiers, RaceCounts &counts,
               absl::Status &result) {
  for (int round = 0; round < kRounds; ++round) {
    phase.arrive_and_wait();
    for (int pass = 0;
         pass < kMaxSeekPasses &&
         (pass == 0 || copiers_done.load(std::memory_order_relaxed) <
                           live_copiers.load(std::memory_order_relaxed));
         ++pass) {
      for (size_t f = 0; f < kDstFiles; ++f) {
        absl::Status sought = SeekOneFile(dst_rfds[f], counts);
        if (!sought.ok()) {
          result = std::move(sought);
          phase.arrive_and_drop();
          return;
        }
      }
    }
    phase.arrive_and_wait();
    phase.arrive_and_wait();
  }
}

void RunScenario(std::string_view label, const std::string &dir,
                 std::string_view backing_dir, const std::string &expected) {
  // Created before dcfs mounted so src never had a writer in dcfs: close(2)
  // does not wait for asynchronous FUSE_RELEASE, which could otherwise leave
  // writable_refs > 0 on the declined path when CheckDeterministicCopyAndSeek
  // walks src.
  std::string src_path = Path(dir, "src");

  CheckDeterministicCopyAndSeek(label, dir, src_path, expected);

  ASSERT_OK_AND_ASSIGN(FileDescriptor src_a,
                       syscalls::open(src_path, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor src_b,
                       syscalls::open(src_path, O_RDONLY));
  std::vector<std::string> dst_paths;
  std::vector<FileDescriptor> dst_a;
  std::vector<FileDescriptor> dst_b;
  std::vector<FileDescriptor> dst_r;
  dst_paths.reserve(kDstFiles);
  dst_a.reserve(kDstFiles);
  dst_b.reserve(kDstFiles);
  dst_r.reserve(kDstFiles);
  for (size_t f = 0; f < kDstFiles; ++f) {
    std::string p = Path(dir, absl::StrCat("dst_", f));
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor w_a,
        syscalls::open(p, O_RDWR | O_CREAT | O_EXCL, kFileMode));
    ASSERT_OK_AND_ASSIGN(FileDescriptor w_b, syscalls::open(p, O_RDWR));
    ASSERT_OK_AND_ASSIGN(FileDescriptor r, syscalls::open(p, O_RDONLY));
    dst_paths.push_back(std::move(p));
    dst_a.push_back(std::move(w_a));
    dst_b.push_back(std::move(w_b));
    dst_r.push_back(std::move(r));
  }

  std::barrier<> phase(kParticipants);
  std::atomic<int> copiers_done{0};
  std::atomic<int> live_copiers{2};
  RaceCounts counts;
  absl::Status status_a = absl::OkStatus();
  absl::Status status_b = absl::OkStatus();
  absl::Status status_s = absl::OkStatus();

  std::thread copier_a([&] {
    RunCopierA(src_a, dst_paths, dst_a, backing_dir, dir, expected, phase,
               copiers_done, live_copiers, counts, status_a);
  });
  std::thread copier_b([&] {
    RunCopierB(src_b, dst_b, phase, copiers_done, live_copiers, counts,
               status_b);
  });
  std::thread seeker([&] {
    RunSeeker(dst_r, phase, copiers_done, live_copiers, counts, status_s);
  });
  copier_a.join();
  copier_b.join();
  seeker.join();

  absl::PrintF(
      "%s race counts: copies_a=%d copies_b=%d seek_walks=%d "
      "seek_enxio_empty=%d seek_mid_growth=%d seek_ranges=%d seek_holes=%d\n",
      label, counts.copies_a, counts.copies_b, counts.seek_walks,
      counts.seek_enxio_empty, counts.seek_mid_growth, counts.seek_ranges,
      counts.seek_holes);

  EXPECT_THAT(status_a, IsOk()) << label << " copier_a";
  EXPECT_THAT(status_b, IsOk()) << label << " copier_b";
  EXPECT_THAT(status_s, IsOk()) << label << " seeker";

  // Schedule-independent progress totals.
  constexpr int64_t kExpectedCopies = static_cast<int64_t>(kRounds) *
                                      static_cast<int64_t>(kDstFiles) *
                                      static_cast<int64_t>(kSlotsA.size());
  constexpr int64_t kMinWalks =
      static_cast<int64_t>(kRounds) * static_cast<int64_t>(kDstFiles);
  EXPECT_EQ(counts.copies_a, kExpectedCopies) << label;
  EXPECT_EQ(counts.copies_b, kExpectedCopies) << label;
  EXPECT_GE(counts.seek_walks, kMinWalks) << label;

  for (size_t f = 0; f < kDstFiles; ++f) {
    EXPECT_THAT(dst_a[f].Close(), IsOk()) << label;
    EXPECT_THAT(dst_b[f].Close(), IsOk()) << label;
    EXPECT_THAT(dst_r[f].Close(), IsOk()) << label;
  }
  EXPECT_THAT(src_a.Close(), IsOk()) << label;
  EXPECT_THAT(src_b.Close(), IsOk()) << label;

  // Closing dst_a/dst_b does not wait for asynchronous FUSE_RELEASE; exact
  // SEEK_DATA/SEEK_HOLE range equality with the backing is checked in RunPath
  // after unmount and cold restart, when no writer can remain.
  for (size_t f = 0; f < kDstFiles; ++f) {
    EXPECT_THAT(CheckPostCloseSparse(dst_paths[f], expected), IsOk())
        << label << " dst_" << f;
  }
}

void ExpectCleanLog(const std::string &log) {
  EXPECT_THAT(log, Not(HasSubstr("out-of-band")));
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    EXPECT_THAT(line, Not(StartsWith("E"))) << log;
  }
}

void RunPath(IoPath path, const std::string &expected) {
  std::string_view label = PathLabel(path);
  bool declined = path == IoPath::kDeclined;
  SCOPED_TRACE(label);

  std::string root = Path(TestTmp(), absl::StrCat("copy_seek_", label));
  ASSERT_THAT(Mkdir(root), IsOk());
  std::string source = Path(root, "base");
  ASSERT_THAT(Mkdir(source), IsOk());
  if (declined) {
    ASSERT_OK_AND_ASSIGN(std::string one, Overlay(root, "one", source));
    ASSERT_OK_AND_ASSIGN(source, Overlay(root, "two", one));
  }
  std::string native_dir = Path(source, "native");
  std::string backing_dir = Path(source, "served");
  std::string mnt = absl::StrCat(root, "_mnt");
  ASSERT_THAT(Mkdir(native_dir), IsOk());
  ASSERT_THAT(Mkdir(backing_dir), IsOk());
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_THAT(CreateSparseSource(Path(native_dir, "src")), IsOk());
  ASSERT_THAT(CreateSparseSource(Path(backing_dir, "src")), IsOk());

  RunScenario(absl::StrCat("native/", label), native_dir, "", expected);
  ASSERT_FALSE(::testing::Test::HasFailure()) << "broken native fixture";

  MountSpec spec = {.source = source,
                    .mountpoint = mnt,
                    .cache_db = absl::StrCat(root, ".db"),
                    .flags = {"stderrthreshold=0"}};
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount(spec));
  std::string served_dir = Path(mnt, "served");

  RunScenario(absl::StrCat("dcfs/", label), served_dir, backing_dir, expected);

  EXPECT_THAT(CompareTrees(backing_dir, served_dir), IsOk()) << "warm";
  ASSERT_THAT(WriteFile("/proc/sys/vm/drop_caches", "3\n"), IsOk());
  EXPECT_THAT(CompareTrees(backing_dir, served_dir), IsOk())
      << "after drop_caches";

  EXPECT_THAT(mount->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string first_log, mount->Log());
  ExpectCleanLog(first_log);
  EXPECT_EQ(first_log.find(kPassthroughOff) != std::string::npos, declined)
      << first_log;

  // Cold restart from the persisted cache database: no writer remains, so
  // dcfs must report the exact same SEEK_DATA/SEEK_HOLE ranges as the backing.
  ASSERT_OK_AND_ASSIGN(mount, StartDcfsMount(spec));
  EXPECT_THAT(CompareTrees(backing_dir, served_dir), IsOk()) << "after restart";
  EXPECT_THAT(CheckRangesMatchBacking(Path(backing_dir, "det_dst"),
                                      Path(served_dir, "det_dst")),
              IsOk())
      << "det_dst ranges after restart";
  for (size_t f = 0; f < kDstFiles; ++f) {
    std::string name = absl::StrCat("dst_", f);
    EXPECT_THAT(CheckRangesMatchBacking(Path(backing_dir, name),
                                        Path(served_dir, name)),
                IsOk())
        << name << " ranges after restart";
  }
  EXPECT_THAT(mount->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string second_log, mount->Log());
  ExpectCleanLog(second_log);
}

TEST(CopySeekRaceTest, ConcurrentCopyFileRangeWithSeekDataAndHoleOnBothPaths) {
  std::string expected = MakeExpectedBytes();
  RunPath(IoPath::kPassthrough, expected);
  RunPath(IoPath::kDeclined, expected);
}

}  // namespace
}  // namespace dcfs
